#include "test_framework.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/food_vision.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/probe_runner.hpp"
#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "petit/touch_guard.hpp"
#include "../src/task_internal.hpp"

namespace fs = std::filesystem;

namespace {

struct ProbeTempDir {
    fs::path path;
    explicit ProbeTempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("petit_probe_test_" + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~ProbeTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void append_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

std::uint32_t crc32_ieee(const std::uint8_t* data, std::size_t len) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

std::uint32_t adler32_sum(const std::uint8_t* data, std::size_t len) {
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (std::size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void append_png_chunk(std::vector<std::uint8_t>& out, const char type[4],
                      const std::vector<std::uint8_t>& payload) {
    append_be32(out, static_cast<std::uint32_t>(payload.size()));
    const std::size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    append_be32(out, crc32_ieee(out.data() + start, out.size() - start));
}

// 极简无压缩 stored-block PNG 写出器（支持 Gray8 / BGR24 / BGRA32，供离线单测自生成夹具）。
void save_test_png(const fs::path& path, const petit::Image& img) {
    fs::create_directories(path.parent_path());
    const int w = img.width();
    const int h = img.height();
    const int ch = img.channels();
    std::uint8_t color_type = 2; // RGB
    if (ch == 1) color_type = 0;
    else if (ch == 4) color_type = 6; // RGBA

    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(h) * (1u + static_cast<std::size_t>(w * ch)));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0); // filter None
        const std::uint8_t* row = img.row(y);
        for (int x = 0; x < w; ++x) {
            if (ch == 1) {
                raw.push_back(row[x]);
            } else if (ch == 3) {
                raw.push_back(row[x * 3 + 2]);
                raw.push_back(row[x * 3 + 1]);
                raw.push_back(row[x * 3 + 0]);
            } else {
                raw.push_back(row[x * 4 + 2]);
                raw.push_back(row[x * 4 + 1]);
                raw.push_back(row[x * 4 + 0]);
                raw.push_back(row[x * 4 + 3]);
            }
        }
    }

    // zlib header (0x78 0x01) + stored DEFLATE blocks (max 65535 bytes each) + Adler-32.
    std::vector<std::uint8_t> zdata;
    zdata.push_back(0x78u);
    zdata.push_back(0x01u);
    std::size_t pos = 0;
    while (pos < raw.size() || pos == 0) {
        const std::size_t chunk = std::min<std::size_t>(65535u, raw.size() - pos);
        const bool is_last = (pos + chunk >= raw.size());
        zdata.push_back(is_last ? 0x01u : 0x00u);
        const auto len = static_cast<std::uint16_t>(chunk);
        const auto nlen = static_cast<std::uint16_t>(~len);
        zdata.push_back(static_cast<std::uint8_t>(len & 0xFFu));
        zdata.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
        zdata.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
        zdata.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
        zdata.insert(zdata.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                     raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));
        pos += chunk;
        if (is_last) break;
    }
    append_be32(zdata, adler32_sum(raw.data(), raw.size()));

    std::vector<std::uint8_t> png = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<std::uint8_t> ihdr;
    append_be32(ihdr, static_cast<std::uint32_t>(w));
    append_be32(ihdr, static_cast<std::uint32_t>(h));
    ihdr.push_back(8);
    ihdr.push_back(color_type);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    append_png_chunk(png, "IHDR", ihdr);
    append_png_chunk(png, "IDAT", zdata);
    append_png_chunk(png, "IEND", {});

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    EXPECT_TRUE(ofs.good());
}

void draw_hollow_circle_bgr(petit::Image& img, double cx, double cy, double r_out, double r_in,
                            std::uint8_t b, std::uint8_t g, std::uint8_t r,
                            std::uint8_t hb = 248, std::uint8_t hg = 248, std::uint8_t hr = 248) {
    const int x0 = std::max(0, static_cast<int>(std::floor(cx - r_out - 1)));
    const int x1 = std::min(img.width() - 1, static_cast<int>(std::ceil(cx + r_out + 1)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - r_out - 1)));
    const int y1 = std::min(img.height() - 1, static_cast<int>(std::ceil(cy + r_out + 1)));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const double d = std::hypot(x - cx, y - cy);
            if (d <= r_in) {
                img.set_bgr(x, y, hb, hg, hr);
            } else if (d <= r_out) {
                img.set_bgr(x, y, b, g, r);
            }
        }
    }
}

// 合成含右上角「友邻来电」奶油白胶囊 + 带中心白色听筒镂空的红/绿圆钮（支持 UI 缩放）。
petit::Image make_incoming_call_frame(int fw = 1280, int fh = 720, double ui_scale = 1.0,
                                      bool draw_cream = true, bool swap_buttons = false,
                                      bool paint_dark_gap = false, double dy_offset = 0.0,
                                      double dx_override = -1.0, double right_inset = 0.0) {
    petit::Image img(fw, fh, 3);
    img.fill_bgr(60, 120, 75); // 草坡暗绿背景

    const double s = (static_cast<double>(fh) / 720.0);
    const double anchor_rx = static_cast<double>(fw) - right_inset;
    const double mid_y = 160.0 * s;
    const double dx = ((dx_override > 0.0) ? dx_override : 58.0) * ui_scale * s;
    const double r_out = 21.0 * ui_scale * s;
    const double r_in = 11.0 * ui_scale * s; // 中心听筒镂空，填充率 ~0.56
    const double gcx = anchor_rx - 76.0 * s;
    const double rcx = gcx - dx;

    if (draw_cream) {
        const int cap_x = static_cast<int>(std::lround(rcx - 240.0 * ui_scale * s));
        const int cap_y = static_cast<int>(std::lround(mid_y - 40.0 * ui_scale * s));
        const int cap_w = static_cast<int>(std::lround(350.0 * ui_scale * s));
        const int cap_h = static_cast<int>(std::lround(80.0 * ui_scale * s));
        img.fill_rect_bgr({cap_x, cap_y, cap_w, cap_h}, 235, 244, 248); // 奶油白 S<=15, V=248
    }

    const double left_x = rcx;
    const double right_x = gcx;
    if (!swap_buttons) {
        // 红钮 BGR (65, 70, 238) -> H≈1, S≈185, V=238
        draw_hollow_circle_bgr(img, left_x, mid_y, r_out, r_in, 65, 70, 238);
        // 绿钮 BGR (65, 200, 110) -> H≈45, S≈172, V=200
        draw_hollow_circle_bgr(img, right_x, mid_y + dy_offset * s, r_out, r_in, 65, 200, 110);
    } else {
        draw_hollow_circle_bgr(img, left_x, mid_y, r_out, r_in, 65, 200, 110);
        draw_hollow_circle_bgr(img, right_x, mid_y + dy_offset * s, r_out, r_in, 65, 70, 238);
    }

    if (paint_dark_gap) {
        const int gx0 = static_cast<int>(std::lround(left_x + r_out));
        const int gx1 = static_cast<int>(std::lround(right_x - r_out));
        if (gx1 > gx0) {
            img.fill_rect_bgr({gx0, static_cast<int>(std::lround(mid_y - r_out)),
                               gx1 - gx0 + 1, static_cast<int>(std::lround(r_out * 2.0))},
                              30, 80, 35);
        }
    }
    return img;
}

class ProbeFakeClock final : public petit::IClock {
public:
    double t = 100.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override { if (s > 0.0) t += s; }
};

class ProbeRecTouch final : public petit::ITouchBackend {
public:
    struct ClickEv { int x = 0; int y = 0; int contact = 0; };
    std::vector<ClickEv> clicks;
    bool touch_down(int, int, int, int) override { return true; }
    bool touch_move(int, int, int, int) override { return true; }
    bool touch_up(int) override { return true; }
    bool click(int x, int y, int contact, int) override {
        clicks.push_back({x, y, contact});
        return true;
    }
    bool swipe(int, int, int, int, int, int, int) override { return true; }
};

class ProbeScriptOcr final : public petit::IOcrProvider {
public:
    std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn;
    explicit ProbeScriptOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> f)
        : fn(std::move(f)) {}
    std::vector<petit::OcrHit> recognize(const petit::ImageView&, const petit::Rect& roi) override {
        return fn ? fn(roi) : std::vector<petit::OcrHit>{};
    }
};

class ProbeScriptFrames final : public petit::IFrameSource {
public:
    std::function<petit::Image(int)> fn;
    int idx = 0;
    explicit ProbeScriptFrames(std::function<petit::Image(int)> f) : fn(std::move(f)) {}
    petit::Result<petit::Image> capture() override {
        return petit::Result<petit::Image>::success(fn(idx++));
    }
};

} // namespace

PETIT_TEST(IncomingCallDetectorPositiveAndScales) {
    for (double sc : {0.90, 1.00, 1.12, 1.22}) {
        const petit::Image frame = make_incoming_call_frame(1280, 720, sc);
        const auto hit = petit::detect_incoming_call_popup(frame.view());
        EXPECT_TRUE(hit.has_value());
        EXPECT_TRUE(hit->cream_ratio >= 0.35);
        EXPECT_TRUE(hit->gap_cream >= 0.45);
        EXPECT_TRUE(hit->red_px >= 320 && hit->red_px <= 2400);
        EXPECT_TRUE(hit->green_px >= 320 && hit->green_px <= 2400);
        EXPECT_TRUE(hit->answer.x > hit->hangup.x);
        EXPECT_NEAR(hit->hangup_720.y, 160, 4);
        EXPECT_NEAR(hit->answer_720.x, 1204, 4);
    }

    // 超宽屏 2400x1080 + 右侧安全区 60px：CoordMapper 应准确回算原图坐标与 TopRight 720p 坐标。
    const petit::Image wide = make_incoming_call_frame(2400, 1080, 1.0, true, false, false, 0.0, -1.0, 60.0);
    const petit::CoordMapper mapper(2400, 1080, {0, 0, 60, 0});
    const auto hit = petit::detect_incoming_call_popup(wide.view(), mapper);
    EXPECT_TRUE(hit.has_value());
    EXPECT_NEAR(hit->answer.x, 2400 - 60 - 76 * 1.5, 6);
    EXPECT_NEAR(hit->answer.y, 160 * 1.5, 6);
    EXPECT_NEAR(hit->answer_720.x, 1204, 5);
    EXPECT_NEAR(hit->hangup_720.x, 1146, 5);
}

PETIT_TEST(IncomingCallDetectorRejectsNegatives) {
    // 1. 纯草地背景
    petit::Image blank(1280, 720, 3);
    blank.fill_bgr(60, 130, 75);
    EXPECT_FALSE(petit::detect_incoming_call_popup(blank.view()).has_value());

    // 2. 缺奶油白胶囊背景
    EXPECT_FALSE(petit::detect_incoming_call_popup(
                     make_incoming_call_frame(1280, 720, 1.0, /*draw_cream=*/false).view())
                     .has_value());

    // 3. 红绿钮顺序颠倒（绿左红右）
    EXPECT_FALSE(petit::detect_incoming_call_popup(
                     make_incoming_call_frame(1280, 720, 1.0, true, /*swap_buttons=*/true).view())
                     .has_value());

    // 4. 红绿间隙非奶油白
    EXPECT_FALSE(petit::detect_incoming_call_popup(
                     make_incoming_call_frame(1280, 720, 1.0, true, false, /*paint_dark_gap=*/true).view())
                     .has_value());

    // 5. 垂直错位 > 12px
    EXPECT_FALSE(petit::detect_incoming_call_popup(
                     make_incoming_call_frame(1280, 720, 1.0, true, false, false, /*dy_offset=*/20.0).view())
                     .has_value());

    // 6. 水平间距过大 (> 88px)
    EXPECT_FALSE(petit::detect_incoming_call_popup(
                     make_incoming_call_frame(1280, 720, 1.0, true, false, false, 0.0, /*dx_override=*/110.0).view())
                     .has_value());
}

PETIT_TEST(SharedOverlayAndIncomingCallHelpers) {
    ProbeFakeClock clock;
    ProbeRecTouch backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.touch = &guard;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    // 月卡安全领奖放行
    ProbeScriptOcr safe_ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi == mapper.roi("blocking_modal")) {
            return {{"种星月卡每日福利", {480, 220, 320, 40}, 0.99}};
        }
        if (roi == mapper.roi("blocking_prompt")) {
            return {{"点击任意处领取奖励", {500, 650, 280, 32}, 0.99}};
        }
        return {};
    });
    ctx.ocr = &safe_ocr;
    const petit::Image frame = make_incoming_call_frame();
    std::string kind;
    EXPECT_TRUE(petit::detail::dismiss_blocking_overlay_if_safe(ctx, frame.view(), &kind));
    EXPECT_EQ(kind, std::string("monthly_card"));
    EXPECT_EQ(backend.clicks.size(), std::size_t{1});

    // 含付费词（续费）严格拦截
    ProbeScriptOcr forbid_ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi == mapper.roi("blocking_modal")) {
            return {{"种星月卡续费优惠", {480, 220, 320, 40}, 0.99}};
        }
        if (roi == mapper.roi("blocking_prompt")) {
            return {{"点击任意处领取奖励", {500, 650, 280, 32}, 0.99}};
        }
        return {};
    });
    ctx.ocr = &forbid_ocr;
    EXPECT_FALSE(petit::detail::dismiss_blocking_overlay_if_safe(ctx, frame.view()));
    EXPECT_EQ(backend.clicks.size(), std::size_t{1});

    // 来电挂断：1.5s 节流 + 左手摇杆按住 contact 0 时走 contact 2 并发点击
    EXPECT_TRUE(guard.down(0, 266, 523));
    double last_check_t = -1e9;
    EXPECT_TRUE(petit::detail::dismiss_incoming_call_if_present(ctx, frame.view(), last_check_t, 1.5));
    EXPECT_EQ(backend.clicks.size(), std::size_t{2});
    EXPECT_EQ(backend.clicks.back().contact, 2);
    EXPECT_TRUE(guard.is_pressed(0));
    EXPECT_NEAR(backend.clicks.back().x, 1146, 4);

    // 节流窗口内再次调用不触发
    clock.sleep_s(0.5);
    EXPECT_FALSE(petit::detail::dismiss_incoming_call_if_present(ctx, frame.view(), last_check_t, 1.5));
    EXPECT_EQ(backend.clicks.size(), std::size_t{2});

    // 超过 1.5s 后再次触发
    clock.sleep_s(1.5);
    EXPECT_TRUE(petit::detail::dismiss_incoming_call_if_present(ctx, frame.view(), last_check_t, 1.5));
    EXPECT_EQ(backend.clicks.size(), std::size_t{3});
    guard.release_all();
}

PETIT_TEST(StartGameDismissesMonthlyCardAndBlocksPaidOverlay) {
    ProbeFakeClock clock;
    int stage = 0; // 0=进入游戏, 1=月卡安全领奖, 2=付费续费弹窗(拦截), 3=HUD#1, 4=HUD#2
    int stage2_polls = 0;
    class StageTouch final : public petit::ITouchBackend {
    public:
        int& st;
        int clicks = 0;
        explicit StageTouch(int& s) : st(s) {}
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override {
            ++clicks;
            if (st == 0) st = 1;
            else if (st == 1) st = 2;
            return true;
        }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    };
    StageTouch tb(stage);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    std::vector<std::string> logs;

    petit::Image bg(1280, 720, 3);
    bg.fill_bgr(50, 50, 50);
    ProbeScriptFrames frames([&](int) {
        if (stage == 2 && ++stage2_polls >= 3) {
            stage = 3; // 模拟用户手动跳过付费弹窗后进入主世界
        } else if (stage == 3) {
            stage = 4;
        }
        return bg;
    });
    ProbeScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (stage == 0 && roi == mapper.roi("title_btn")) {
            return {{"进入游戏", {590, 575, 100, 36}, 0.99}};
        }
        if (stage == 1 && roi == mapper.roi("center_dialog")) {
            return {{"种星月卡每日福利", {480, 220, 320, 40}, 0.99}};
        }
        if (stage == 1 && roi == mapper.roi("reward_prompt")) {
            return {{"点击任意处领取奖励", {500, 650, 280, 32}, 0.99}};
        }
        if (stage == 2 && roi == mapper.roi("center_dialog")) {
            return {{"立即充值购买月卡", {480, 220, 320, 40}, 0.99}};
        }
        if (stage == 2 && roi == mapper.roi("reward_prompt")) {
            return {{"点击任意处领取奖励", {500, 650, 280, 32}, 0.99}};
        }
        if (stage >= 3 && roi == mapper.roi("top_right_hud")) {
            return {{"活动中心", {1020, 20, 80, 30}, 0.99}};
        }
        return {};
    });

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    petit::StartGameConfig cfg{};
    cfg.timeout_s = 60.0;
    cfg.hud_confirm_frames = 2;
    const auto res = petit::run_start_game(ctx, cfg);
    EXPECT_TRUE(res.success);
    EXPECT_EQ(res.popups_dismissed, 1); // 仅关闭安全月卡弹窗，绝不误点 stage 2 充值弹窗
    EXPECT_EQ(tb.clicks, 2);            // 1 次进入游戏 + 1 次月卡领取
    bool logged_monthly = false;
    for (const auto& line : logs) {
        if (line.find("种星月卡每日福利") != std::string::npos) {
            logged_monthly = true;
        }
    }
    EXPECT_TRUE(logged_monthly);
}

PETIT_TEST(ProbeRunnerSixOpsAndCliExitCodes) {
    ProbeTempDir tmp("ops");

    // 准备合成图像：含暖奶油对话气泡区、炭棕交互胶囊区、合成模板图案与来电浮窗。
    petit::Image frame = make_incoming_call_frame(1280, 720, 1.0);
    // 左半屏铺一片深蓝海水用于 inspect_water_vision 验证
    frame.fill_rect_bgr({20, 140, 560, 420}, 200, 115, 30);
    // 暖奶油气泡 BGR (212, 234, 236) + 少量墨迹
    frame.fill_rect_bgr({360, 535, 560, 145}, 212, 234, 236);
    frame.fill_rect_bgr({420, 580, 120, 20}, 45, 50, 55);
    // 炭棕胶囊 BGR (43, 47, 54) + 奶白文字
    frame.fill_rect_bgr({680, 390, 220, 52}, 43, 47, 54);
    frame.fill_rect_bgr({740, 408, 80, 16}, 235, 238, 240);
    // 跳跃提示金色 ROI (924,343,136,136)
    frame.fill_rect_bgr({950, 365, 80, 80}, 40, 215, 245);
    // 冲刺光晕 ROI around (962,587)
    frame.fill_rect_bgr({936, 560, 52, 52}, 50, 200, 235);
    // 嵌入 16x16 高纹理模板于 (120, 200)
    petit::Image tpl_bgra(16, 16, 4);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const bool inside = (x >= 2 && x <= 13 && y >= 2 && y <= 13);
            const std::uint8_t b = static_cast<std::uint8_t>((x * 17 + y * 5) % 256);
            const std::uint8_t g = static_cast<std::uint8_t>((x * 7 + y * 23) % 256);
            const std::uint8_t r = static_cast<std::uint8_t>(((x ^ y) * 19) % 256);
            tpl_bgra.set_bgra(x, y, b, g, r, inside ? 255 : 0);
            if (inside) {
                frame.set_bgr(120 + x, 200 + y, b, g, r);
            }
        }
    }

    petit::Image neg_frame(320, 240, 3);
    neg_frame.fill_bgr(90, 90, 90);

    const fs::path frame_png = tmp.path / "frame.png";
    const fs::path neg_png = tmp.path / "neg.png";
    const fs::path tpl_png = tmp.path / "resource" / "image" / "sample_tpl.png";
    save_test_png(frame_png, frame);
    save_test_png(neg_png, neg_frame);
    save_test_png(tpl_png, tpl_bgra);

    petit::ProbeOptions opts{};
    opts.default_pi_root = tmp.path;

    // 1. sample_region_colors（暖奶油区 & 炭棕胶囊区）
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "sample_region_colors");
        req.set("image_path", frame_png.string());
        petit::JsonValue roi = petit::JsonValue::array();
        roi.push_back(360); roi.push_back(535); roi.push_back(40); roi.push_back(40);
        req.set("roi", std::move(roi));
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_TRUE(resp.body.find("ok")->as_bool());
        EXPECT_EQ(resp.body.find("pixel_count")->as_int(), 1600);
        EXPECT_NEAR(resp.body.find("cream_bubble_ratio")->as_double(), 1.0, 1e-4);
        EXPECT_NEAR(resp.body.find("charcoal_pill_ratio")->as_double(), 0.0, 1e-4);
        EXPECT_NEAR(resp.body.find("median_b_minus_g")->as_double(), -22.0, 0.01);
        EXPECT_NEAR(resp.body.find("median_g_minus_r")->as_double(), -2.0, 0.01);
        EXPECT_NEAR(resp.body.find("median_r_over_b")->as_double(), 236.0 / 212.0, 1e-3);
    }
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "sample_region_colors");
        req.set("image_path", frame_png.string());
        petit::JsonValue roi = petit::JsonValue::array();
        roi.push_back(685); roi.push_back(392); roi.push_back(40); roi.push_back(12);
        req.set("roi", std::move(roi));
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_NEAR(resp.body.find("charcoal_pill_ratio")->as_double(), 1.0, 1e-4);
    }

    // 2. match_template_region（auto/rgba + 相对模板路径）
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "match_template_region");
        req.set("image_path", frame_png.string());
        req.set("template_path", "sample_tpl.png");
        req.set("mode", "auto");
        petit::JsonValue roi = petit::JsonValue::array();
        roi.push_back(100); roi.push_back(180); roi.push_back(64); roi.push_back(64);
        req.set("roi", std::move(roi));
        petit::JsonValue scales = petit::JsonValue::array();
        scales.push_back(0.9); scales.push_back(1.0); scales.push_back(1.1);
        req.set("scales", std::move(scales));
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_NEAR(resp.body.find("cc_score")->as_double(), 1.0, 1e-3);
        EXPECT_NEAR(resp.body.find("sq_score")->as_double(), 1.0, 1e-3);
        EXPECT_NEAR(resp.body.find("best_scale")->as_double(), 1.0, 1e-3);
        const auto& box = resp.body.find("box")->as_array();
        EXPECT_EQ(box[0].as_int(), 120);
        EXPECT_EQ(box[1].as_int(), 200);
        EXPECT_EQ(box[2].as_int(), 16);
        EXPECT_EQ(box[3].as_int(), 16);
    }

    // 3. detect_incoming_call（正/负）
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "detect_incoming_call");
        req.set("image_path", frame_png.string());
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_TRUE(resp.body.find("detected")->as_bool());
        EXPECT_TRUE(resp.body.find("hangup_point_720")->is_array());
        EXPECT_TRUE(resp.body.find("answer_point_720")->is_array());
        const auto& cap_roi = resp.body.find("capsule_roi_720")->as_array();
        EXPECT_EQ(cap_roi[0].as_int(), 820);
        EXPECT_EQ(cap_roi[1].as_int(), 95);
        EXPECT_EQ(cap_roi[2].as_int(), 450);
        EXPECT_EQ(cap_roi[3].as_int(), 145);
    }
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "detect_incoming_call");
        req.set("image_path", neg_png.string());
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_FALSE(resp.body.find("detected")->as_bool());
        EXPECT_TRUE(resp.body.find("hangup_point_720")->is_null());
        EXPECT_TRUE(resp.body.find("answer_point_720")->is_null());
    }

    // 4. inspect_water_vision
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "inspect_water_vision");
        req.set("image_path", frame_png.string());
        req.set("mode", "both");
        req.set("use_onnx", false);
        req.set("include_beach_collectibles", true);
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_EQ(resp.body.find("width")->as_int(), 1280);
        EXPECT_EQ(resp.body.find("height")->as_int(), 720);
        EXPECT_TRUE(resp.body.find("ocean")->is_object());
        EXPECT_TRUE(resp.body.find("river")->is_object());
        EXPECT_TRUE(resp.body.find("beach_collectibles")->is_array());
        EXPECT_EQ(resp.body.find("ocean")->find("side")->as_string(), std::string("left"));
    }

    // 5. detect_game_state（全字段核验）
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "detect_game_state");
        req.set("image_path", frame_png.string());
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        const auto& b = resp.body;
        for (const char* key : {
                 "ok", "has_dialogue_bubble", "choice_pill_count", "waiting_dots",
                 "dialogue_hit_kind", "has_text_input_modal", "pickup_hit",
                 "has_jump_prompt", "is_sprinting", "has_bite_icon",
                 "cast_gold_ring_ratio", "has_cast_gold_ring", "yellow_catch",
                 "bobber", "food", "beacon", "incoming_call", "ocean", "river"}) {
            EXPECT_TRUE(b.contains(key));
        }
        EXPECT_TRUE(b.find("has_dialogue_bubble")->as_bool());
        EXPECT_TRUE(b.find("pickup_hit")->is_object());
        EXPECT_TRUE(b.find("pickup_hit")->find("dark_pill_count")->as_int() >= 1);
        EXPECT_TRUE(b.find("has_jump_prompt")->as_bool());
        EXPECT_TRUE(b.find("is_sprinting")->as_bool());
        EXPECT_TRUE(b.find("incoming_call")->find("detected")->as_bool());
    }

    // 6. test_template（正负分离）
    {
        petit::JsonValue req = petit::JsonValue::object();
        req.set("op", "test_template");
        req.set("template_path", tpl_png.string());
        req.set("mode", "rgba");
        petit::JsonValue roi = petit::JsonValue::array();
        roi.push_back(100); roi.push_back(180); roi.push_back(64); roi.push_back(64);
        req.set("roi", std::move(roi));
        petit::JsonValue pos = petit::JsonValue::array();
        pos.push_back(frame_png.string());
        petit::JsonValue neg = petit::JsonValue::array();
        neg.push_back(neg_png.string());
        req.set("positive_frames", std::move(pos));
        req.set("negative_frames", std::move(neg));
        const auto resp = petit::run_probe_request(req, opts);
        EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
        EXPECT_NEAR(resp.body.find("min_positive_cc")->as_double(), 1.0, 1e-3);
        EXPECT_NEAR(resp.body.find("max_negative_cc")->as_double(), 0.0, 1e-3);
        EXPECT_NEAR(resp.body.find("separation_margin")->as_double(), 1.0, 1e-3);
    }

    // 7. CLI stdin / 单行输出 / 异常 exit code (2=invalid_request, 3=io_error)
    auto call_cli = [](std::vector<std::string> args, const std::string& stdin_body, std::string& stdout_body) {
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& a : args) argv.push_back(a.data());
        std::istringstream iss(stdin_body);
        std::ostringstream oss;
        const int rc = petit::run_probe_cli(static_cast<int>(argv.size()), argv.data(), iss, oss);
        stdout_body = oss.str();
        // 严格单行 JSON（仅末尾有一个 '\n'）。
        EXPECT_FALSE(stdout_body.empty());
        EXPECT_EQ(stdout_body.back(), '\n');
        const std::string line = stdout_body.substr(0, stdout_body.size() - 1);
        EXPECT_EQ(line.find('\n'), std::string::npos);
        EXPECT_EQ(line.find("NaN"), std::string::npos);
        EXPECT_EQ(line.find("Inf"), std::string::npos);
        return rc;
    };

    std::string out;
    // stdin 正常请求
    petit::JsonValue sreq = petit::JsonValue::object();
    sreq.set("op", "detect_incoming_call");
    sreq.set("image_path", frame_png.string());
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-", "--pi-root", tmp.path.string()},
                       sreq.dump(), out),
              petit::kProbeExitOk);
    EXPECT_TRUE(petit::parse_json(out).value.find("detected")->as_bool());

    // 缺参数 -> 2
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe"}, "", out), petit::kProbeExitInvalidRequest);
    EXPECT_EQ(petit::parse_json(out).value.find("error_code")->as_string(), std::string("invalid_request"));

    // 非法 JSON -> 2
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, "{broken", out),
              petit::kProbeExitInvalidRequest);

    // 未知 op -> 2
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, R"({"op":"no_such_op"})", out),
              petit::kProbeExitInvalidRequest);

    // 缺必填 roi -> 2
    petit::JsonValue bad_color = petit::JsonValue::object();
    bad_color.set("op", "sample_region_colors");
    bad_color.set("image_path", frame_png.string());
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, bad_color.dump(), out),
              petit::kProbeExitInvalidRequest);

    // 不存在的请求文件 -> 3
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", (tmp.path / "missing.json").string()}, "", out),
              petit::kProbeExitIoError);
    EXPECT_EQ(petit::parse_json(out).value.find("error_code")->as_string(), std::string("io_error"));

    // 非 .png 文件 -> 3
    petit::JsonValue jpg_req = petit::JsonValue::object();
    jpg_req.set("op", "detect_incoming_call");
    jpg_req.set("image_path", (tmp.path / "x.jpg").string());
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, jpg_req.dump(), out),
              petit::kProbeExitIoError);

    // 路径穿越 ..（正/反斜杠、template_path、pi_root、overrides_dir、CLI 参数）-> 3
    for (const char* bad : {"../escape.png", R"(foo\..\escape.png)", R"(a/b\..\c.png)"}) {
        petit::JsonValue r = petit::JsonValue::object();
        r.set("op", "detect_incoming_call");
        r.set("image_path", bad);
        EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, r.dump(), out), petit::kProbeExitIoError);
    }
    {
        petit::JsonValue r = petit::JsonValue::object();
        r.set("op", "detect_incoming_call");
        r.set("image_path", frame_png.string());
        r.set("pi_root", R"(foo\..\bar)");
        EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, r.dump(), out), petit::kProbeExitIoError);
        r.set("pi_root", tmp.path.string());
        r.set("overrides_dir", "../ov");
        EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, r.dump(), out), petit::kProbeExitIoError);
    }
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-", "--pi-root", R"(a\..\b)"}, sreq.dump(), out),
              petit::kProbeExitIoError);
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-", "--overrides-dir=../b"}, sreq.dump(), out),
              petit::kProbeExitIoError);
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", R"(dir\..\req.json)"}, "", out),
              petit::kProbeExitIoError);
    // 合法文件名包含 ".."（非独立路径段）不得误杀
    const fs::path dots_png = tmp.path / "frame..v2.png";
    save_test_png(dots_png, neg_frame);
    {
        petit::JsonValue r = petit::JsonValue::object();
        r.set("op", "detect_incoming_call");
        r.set("image_path", dots_png.string());
        EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, r.dump(), out), petit::kProbeExitOk);
    }

    // 损坏 PNG -> 3
    const fs::path bad_png = tmp.path / "corrupt.png";
    {
        std::ofstream ofs(bad_png, std::ios::binary);
        ofs << "not a png";
    }
    petit::JsonValue bad_png_req = petit::JsonValue::object();
    bad_png_req.set("op", "detect_incoming_call");
    bad_png_req.set("image_path", bad_png.string());
    EXPECT_EQ(call_cli({"libpetit_agent.so", "--probe", "-"}, bad_png_req.dump(), out),
              petit::kProbeExitIoError);
}

PETIT_TEST(MonthlyCardPromoWithoutPromptAndPriceForbidKeywordsBlocked) {
    ProbeFakeClock clock;
    ProbeRecTouch backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::Image bg(1280, 720, 3);
    bg.fill_bgr(45, 45, 45);
    petit::TaskContext ctx{};
    ctx.touch = &guard;
    ctx.clock = &clock;
    ctx.mapper = &mapper;

    // 裸 "种星月卡"（无领取提示词、非 "种星月卡每日福利"）必须拦截，防止月卡推广页误点。
    ProbeScriptOcr bare_promo([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi == mapper.roi("blocking_modal") || roi == mapper.roi("center_dialog")) {
            return {{"种星月卡", {520, 220, 200, 36}, 0.99}};
        }
        return {};
    });
    ctx.ocr = &bare_promo;
    EXPECT_FALSE(petit::detail::dismiss_blocking_overlay_if_safe(ctx, bg.view()));
    EXPECT_EQ(backend.clicks.size(), std::size_t{0});

    // 新增付费禁止词 ¥ / ￥ / 开通 / 订阅 / 商城 即使同框出现领取提示词也必须拦截。
    for (const char* bad_kw : {"¥18", "￥18", "立即开通", "自动订阅", "星布商城"}) {
        ProbeScriptOcr paid_ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (roi == mapper.roi("blocking_modal")) {
                return {{"种星月卡每日福利", {480, 200, 300, 36}, 0.99}, {bad_kw, {560, 420, 120, 36}, 0.99}};
            }
            if (roi == mapper.roi("blocking_prompt")) {
                return {{"点击任意处领取奖励", {500, 650, 280, 32}, 0.99}};
            }
            return {};
        });
        ctx.ocr = &paid_ocr;
        EXPECT_FALSE(petit::detail::dismiss_blocking_overlay_if_safe(ctx, bg.view()));
    }
    EXPECT_EQ(backend.clicks.size(), std::size_t{0});

    // run_start_game PostEntryPopup：裸 "种星月卡"（含价格或无提示词）绝不点击。
    int stage = 0; // 0=进入游戏, 1=裸种星月卡推广页(应跳过), 2=HUD#1, 3=HUD#2
    int promo_polls = 0;
    ProbeScriptFrames frames([&](int) {
        if (stage == 1 && ++promo_polls >= 3) stage = 2;
        else if (stage == 2) stage = 3;
        return bg;
    });
    class StepTouch final : public petit::ITouchBackend {
    public:
        int& st; int clicks = 0;
        explicit StepTouch(int& s) : st(s) {}
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override { ++clicks; if (st == 0) st = 1; return true; }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    } tb(stage);
    petit::TouchGuard guard2(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    ProbeScriptOcr sg_ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (stage == 0 && roi == mapper.roi("title_btn")) return {{"进入游戏", {590, 575, 100, 36}, 0.99}};
        if (stage == 1 && roi == mapper.roi("center_dialog")) return {{"种星月卡", {520, 220, 200, 36}, 0.99}};
        if (stage >= 2 && roi == mapper.roi("top_right_hud")) return {{"活动中心", {1020, 20, 80, 30}, 0.99}};
        return {};
    });
    ctx.frames = &frames;
    ctx.touch = &guard2;
    ctx.ocr = &sg_ocr;
    petit::StartGameConfig cfg{};
    cfg.timeout_s = 40.0;
    cfg.hud_confirm_frames = 2;
    const auto r = petit::run_start_game(ctx, cfg);
    EXPECT_TRUE(r.success);
    EXPECT_EQ(r.popups_dismissed, 0);
    EXPECT_EQ(tb.clicks, 1);
}
