#include "test_framework.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "petit/bite_detector.hpp"
#include "petit/coord_mapper.hpp"
#include "petit/illuminant.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/redline_detector.hpp"
#include "petit/tasks.hpp"
#include "petit/thermal_policy.hpp"
#include "petit/water_vision.hpp"

namespace fs = std::filesystem;

namespace {

struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("petit_v3_test_" + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_file_utf8(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

double ref_patch_score_double(const petit::ImageView& src,
                              int ox,
                              int oy,
                              const petit::ImageView& templ,
                              petit::MatchMethod method) {
    const int w = templ.width();
    const int h = templ.height();
    const int c = templ.channels();
    const int sc = src.channels();
    const double n = static_cast<double>(w * h);
    double sum_i[3] = {0.0, 0.0, 0.0};
    double sum_t[3] = {0.0, 0.0, 0.0};
    double sq_i[3] = {0.0, 0.0, 0.0};
    double sq_t[3] = {0.0, 0.0, 0.0};
    double dot[3] = {0.0, 0.0, 0.0};
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = src.row(oy + y) + ox * sc;
        const std::uint8_t* tr = templ.row(y);
        for (int x = 0; x < w; ++x) {
            for (int k = 0; k < c; ++k) {
                const double iv = static_cast<double>(sr[x * sc + k]);
                const double tv = static_cast<double>(tr[x * c + k]);
                sum_i[k] += iv;
                sum_t[k] += tv;
                sq_i[k] += iv * iv;
                sq_t[k] += tv * tv;
                dot[k] += iv * tv;
            }
        }
    }
    if (method == petit::MatchMethod::CCoeffNormed) {
        double num = 0.0, vi = 0.0, vt = 0.0;
        for (int k = 0; k < c; ++k) {
            const double mi = sum_i[k] / n;
            const double mt = sum_t[k] / n;
            num += dot[k] - sum_i[k] * mt;
            vi += std::max(0.0, sq_i[k] - sum_i[k] * mi);
            vt += std::max(0.0, sq_t[k] - sum_t[k] * mt);
        }
        const double min_var = 1e-4 * n * static_cast<double>(c);
        if (vi <= min_var || vt <= min_var) return 0.0;
        const double den = std::sqrt(vi * vt);
        return (den <= 1e-12) ? 0.0 : std::clamp(num / den, -1.0, 1.0);
    }
    double sqd = 0.0, ni = 0.0, nt = 0.0;
    for (int k = 0; k < c; ++k) {
        sqd += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
        ni += sq_i[k];
        nt += sq_t[k];
    }
    const double den = std::sqrt(ni * nt);
    if (den <= 1e-12) return (sqd <= 1e-12) ? 1.0 : 0.0;
    return std::clamp(1.0 - sqd / den, -1.0, 1.0);
}

petit::Image make_smooth_textured_image(int w, int h, int c, std::uint32_t seed) {
    petit::Image img(w, h, c);
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> noise(-18, 18);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = 0; x < w; ++x) {
            for (int k = 0; k < c; ++k) {
                const double wave =
                    128.0 + 48.0 * std::sin((x + k * 13) * 0.11) + 42.0 * std::cos((y + k * 21) * 0.09);
                const int val = std::clamp(static_cast<int>(std::lround(wave)) + noise(rng), 0, 255);
                row[x * c + k] = static_cast<std::uint8_t>(val);
            }
        }
    }
    return img;
}

petit::Image make_v3_bite_tpl(double scale_v = 1.0) {
    petit::Image tpl(21, 22, 3);
    auto sc = [&](int v) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v * scale_v)), 0, 255));
    };
    tpl.fill_bgr(sc(25), sc(35), sc(50));
    for (int y = 2; y < 20; ++y) {
        for (int x = 2; x < 19; ++x) {
            const int d2 = (x - 10) * (x - 10) + (y - 11) * (y - 11);
            if (d2 <= 64 && d2 >= 16) tpl.set_bgr(x, y, sc(25), sc(200), sc(252));
        }
    }
    tpl.fill_rect_bgr({8, 3, 5, 9}, sc(80), sc(230), sc(255));
    return tpl;
}

void draw_seg_bgr(petit::Image& img, int x1, int y1, int x2, int y2, int half_t,
                  std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    const int steps = std::max(std::abs(x2 - x1), std::abs(y2 - y1)) * 2 + 1;
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const int cx = static_cast<int>(std::lround(x1 + (x2 - x1) * t));
        const int cy = static_cast<int>(std::lround(y1 + (y2 - y1) * t));
        for (int dy = -half_t; dy <= half_t; ++dy) {
            for (int dx = -half_t; dx <= half_t; ++dx) {
                img.set_bgr(cx + dx, cy + dy, b, g, r);
            }
        }
    }
}

class V3SimClock final : public petit::IClock {
public:
    double t = 0.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override { if (s > 0.0) t += s; }
};

class V3TouchBackend final : public petit::ITouchBackend {
public:
    bool down = false;
    int downs = 0;
    bool touch_down(int, int, int, int) override { down = true; ++downs; return true; }
    bool touch_move(int, int, int, int) override { return true; }
    bool touch_up(int) override { down = false; return true; }
    bool click(int, int, int, int) override { return true; }
    bool swipe(int, int, int, int, int, int, int) override { return true; }
};

class V3FrameSource final : public petit::IFrameSource {
public:
    std::function<petit::Result<petit::Image>()> fn;
    explicit V3FrameSource(std::function<petit::Result<petit::Image>()> f) : fn(std::move(f)) {}
    petit::Result<petit::Image> capture() override { return fn(); }
};

class V3TagHud final : public petit::IHudProbe {
public:
    bool is_idle_hud(const petit::ImageView& f, const petit::CoordMapper&) override {
        return !f.empty() && f.ptr(0, 0)[2] == 1;
    }
    bool is_rod_equipped(const petit::ImageView&, const petit::CoordMapper&) override { return true; }
};

class InspectingNeuralProvider final : public petit::INeuralDetectProvider {
public:
    bool saw_call = false;
    bool bl_all_zero = false;
    bool br_all_zero = false;
    bool mid_nonzero = false;

    bool is_available() const override { return true; }
    std::vector<petit::FishDetection> detect_fish(const petit::ImageView& frame,
                                                  const petit::Rect&,
                                                  double) override {
        saw_call = true;
        auto is_zero = [&](int x, int y) {
            const auto* p = frame.ptr(x, y);
            return p[0] == 0 && p[1] == 0 && p[2] == 0;
        };
        bl_all_zero = is_zero(0, 719) && is_zero(390, 405) && is_zero(200, 560);
        br_all_zero = is_zero(960, 520) && is_zero(1279, 719) && is_zero(1136, 546);
        mid_nonzero = !is_zero(391, 405) && !is_zero(390, 404) &&
                      !is_zero(959, 520) && !is_zero(960, 519) && !is_zero(640, 300);
        return {};
    }
};

} // namespace

PETIT_TEST(V3ImageMatchSolidWhiteZeroAndParityWithDoubleRef) {
    const petit::Image tpl_bgr = make_v3_bite_tpl(1.0);
    const petit::Image tpl_gray = petit::to_gray8(tpl_bgr.view());

    // 1. 纯白 255 / 纯黑 0 / 纯灰 128（含小图穷举与大图 2x 金字塔）CCoeffNormed 必须严格返回 0.0。
    for (std::uint8_t fill : {std::uint8_t{0}, std::uint8_t{128}, std::uint8_t{255}}) {
        petit::Image small_bgr(80, 60, 3, fill);
        petit::Image small_gray(80, 60, 1, fill);
        petit::Image large_bgr(320, 200, 3, fill);
        petit::Image large_gray(320, 200, 1, fill);
        EXPECT_NEAR(petit::match_template_best(small_bgr.view(), tpl_bgr.view(), petit::MatchMethod::CCoeffNormed).score, 0.0, 1e-12);
        EXPECT_NEAR(petit::match_template_best(small_gray.view(), tpl_gray.view(), petit::MatchMethod::CCoeffNormed).score, 0.0, 1e-12);
        EXPECT_NEAR(petit::match_template_best(large_bgr.view(), tpl_bgr.view(), petit::MatchMethod::CCoeffNormed).score, 0.0, 1e-12);
        EXPECT_NEAR(petit::match_template_best(large_gray.view(), tpl_gray.view(), petit::MatchMethod::CCoeffNormed).score, 0.0, 1e-12);
    }

    // 常量模板返回 0.0；全黑-全黑 OneMinusSqDiffNormed 返回 1.0。
    const petit::Image const_tpl(20, 20, 3, 255);
    const petit::Image textured_small = make_smooth_textured_image(72, 54, 3, 101u);
    EXPECT_NEAR(petit::match_template_best(textured_small.view(), const_tpl.view(), petit::MatchMethod::CCoeffNormed).score, 0.0, 1e-12);
    const petit::Image black_src(200, 150, 1, 0);
    const petit::Image black_tpl(16, 16, 1, 0);
    EXPECT_NEAR(petit::match_template_best(black_src.view(), black_tpl.view(), petit::MatchMethod::OneMinusSqDiffNormed).score, 1.0, 1e-12);

    // 2. 小 ROI 穷举与 double 参考实现严格对齐 (<= 1e-4)，覆盖 Gray8 / BGR24 / BGRA32。
    for (int ch : {1, 3}) {
        const petit::Image src = make_smooth_textured_image(64, 48, ch, static_cast<std::uint32_t>(200 + ch));
        const petit::Image tpl = make_smooth_textured_image(15, 13, ch, static_cast<std::uint32_t>(300 + ch));
        for (auto method : {petit::MatchMethod::CCoeffNormed, petit::MatchMethod::OneMinusSqDiffNormed}) {
            double ref_best = -std::numeric_limits<double>::infinity();
            for (int y = 0; y <= src.height() - tpl.height(); ++y) {
                for (int x = 0; x <= src.width() - tpl.width(); ++x) {
                    ref_best = std::max(ref_best, ref_patch_score_double(src.view(), x, y, tpl.view(), method));
                }
            }
            const auto got = petit::match_template_best(src.view(), tpl.view(), method);
            EXPECT_TRUE(got.valid);
            EXPECT_NEAR(got.score, ref_best, 1e-4);
            const double pscore = petit::match_patch_score(
                src.subview({got.location.x, got.location.y, tpl.width(), tpl.height()}), tpl.view(), method);
            EXPECT_NEAR(pscore, got.score, 1e-9);
        }
    }

    // 3. 大 ROI 触发 2x 粗到精金字塔 (360x240, templ 24x24, span=72576 >= 16000)，精确找回植入的独特目标（含奇数坐标偏移）。
    for (int ch : {1, 3}) {
        petit::Image big = make_smooth_textured_image(360, 240, ch, static_cast<std::uint32_t>(500 + ch));
        petit::Image patch(24, 24, ch, 20);
        for (int y = 0; y < 24; ++y) {
            std::uint8_t* row = patch.row(y);
            for (int x = 0; x < 24; ++x) {
                const bool ring = ((x - 12) * (x - 12) + (y - 12) * (y - 12) <= 81) &&
                                  ((x - 12) * (x - 12) + (y - 12) * (y - 12) >= 25);
                const bool bar = (x >= 9 && x <= 14 && y >= 4 && y <= 14);
                const bool dot = (x >= 4 && x <= 8 && y >= 16 && y <= 20);
                for (int k = 0; k < ch; ++k) {
                    std::uint8_t v = static_cast<std::uint8_t>(28 + k * 14);
                    if (ring) v = static_cast<std::uint8_t>(k == 0 ? 45 : (k == 1 ? 205 : 248));
                    if (bar) v = static_cast<std::uint8_t>(k == 2 ? 255 : (k == 1 ? 235 : 95));
                    if (dot) v = static_cast<std::uint8_t>(k == 0 ? 235 : 65);
                    row[x * ch + k] = v;
                }
            }
        }
        const int gx = 213;
        const int gy = 137;
        for (int y = 0; y < patch.height(); ++y) {
            std::copy_n(patch.row(y), patch.width() * ch, big.ptr(gx, gy + y));
        }
        for (auto method : {petit::MatchMethod::CCoeffNormed, petit::MatchMethod::OneMinusSqDiffNormed}) {
            const auto res = petit::match_template_best(big.view(), patch.view(), method);
            EXPECT_TRUE(res.valid);
            EXPECT_EQ(res.location.x, gx);
            EXPECT_EQ(res.location.y, gy);
            EXPECT_NEAR(res.score, 1.0, 1e-4);
        }
    }

    // 4. 高频 1px 棋盘格模板（2x 下采样退化为纯灰 128）自动回退全分辨率穷举并精确命中。
    petit::Image chk_src(192, 144, 1, 128);
    petit::Image chk_tpl(16, 16, 1, 0);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const std::uint8_t v = ((x + y) & 1) ? 240 : 16;
            chk_tpl.row(y)[x] = v;
            chk_src.row(83 + y)[119 + x] = v;
        }
    }
    const auto chk_res = petit::match_template_best(chk_src.view(), chk_tpl.view(), petit::MatchMethod::CCoeffNormed);
    EXPECT_TRUE(chk_res.valid);
    EXPECT_EQ(chk_res.location.x, 119);
    EXPECT_EQ(chk_res.location.y, 83);
    EXPECT_NEAR(chk_res.score, 1.0, 1e-4);
}

PETIT_TEST(V3ThermalPolicyDecision5RatesAndHysteresis) {
    EXPECT_NEAR(petit::ThermalPolicy::kFpsIdle, 2.5, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kFpsDialogue, 2.5, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kFpsWaitBite, 18.0, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kFpsReel, 26.0, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kThrottleTempC, 44.0, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kPauseTempC, 47.0, 1e-9);
    EXPECT_NEAR(petit::ThermalPolicy::kRecoverTempC, 41.5, 1e-9);

    ScopedTempDir tmp("thermal_v3");
    const fs::path tf = tmp.path / "thermal.json";
    petit::ThermalPolicy tp(tf, 0.2);

    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 18.0, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 26.0, 1e-6);

    // >= 44.0C -> Throttle (fps_scale=0.5 -> 9.0 / 13.0)
    write_file_utf8(tf, R"({"level":"throttle","temp_c":44.2,"fps_scale":0.5,"updated_ms":1})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.is_throttled());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 9.0, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 13.0, 1e-6);

    // 迟滞区 (41.5 < 42.6 < 44.0)：仍保持 Throttle，不抖回 Normal。
    write_file_utf8(tf, R"({"level":"normal","temp_c":42.6,"fps_scale":1.0,"updated_ms":2})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.is_throttled());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 9.0, 1e-6);

    // 降至 <= 41.5C：恢复 Normal。
    write_file_utf8(tf, R"({"level":"normal","temp_c":41.5,"fps_scale":1.0,"updated_ms":3})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_FALSE(tp.is_throttled());
    EXPECT_FALSE(tp.should_pause());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 18.0, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 26.0, 1e-6);

    // >= 47.0C -> Pause；降到 43.0C 退回 Throttle，降到 41.0C 恢复 Normal。
    write_file_utf8(tf, R"({"level":"pause","temp_c":47.1,"fps_scale":0.0,"updated_ms":4})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.should_pause());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 0.0, 1e-6);

    write_file_utf8(tf, R"({"level":"normal","temp_c":43.0,"updated_ms":5})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.is_throttled());

    write_file_utf8(tf, R"({"level":"normal","temp_c":41.0,"updated_ms":6})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_FALSE(tp.is_throttled());
}

PETIT_TEST(V3BiteGateBudgetLatencyAndFishingTelemetry) {
    petit::CoordMapper mapper(1280, 720);
    petit::Image calm_sea(1280, 720, 3);
    calm_sea.fill_bgr(165, 130, 60);

    // 1. 空海（有/无 bobber_hint）：均不触发且严格 < 2,000 px。
    const auto g_none = petit::evaluate_bite_gate(calm_sea.view(), mapper);
    EXPECT_FALSE(g_none.triggered);
    EXPECT_TRUE(g_none.sampled_pixels > 0);
    EXPECT_TRUE(g_none.sampled_pixels < 2000);

    const auto g_hint = petit::evaluate_bite_gate(calm_sea.view(), mapper, petit::Point{610, 335});
    EXPECT_FALSE(g_hint.triggered);
    EXPECT_TRUE(g_hint.sampled_pixels > 0);
    EXPECT_TRUE(g_hint.sampled_pixels < 2000);

    // 2. 满屏亮金沙滩：门控拒绝每帧触发（交给 3Hz safety refine）。
    petit::Image solid_gold(1280, 720, 3);
    solid_gold.fill_bgr(40, 215, 255);
    const auto g_solid = petit::evaluate_bite_gate(solid_gold.view(), mapper);
    EXPECT_FALSE(g_solid.triggered);
    EXPECT_FALSE(g_solid.ring_confirmed);
    EXPECT_TRUE(g_solid.sampled_pixels < 2000);

    // 3. 浮标上方亮金咬钩图标：有 hint 与无 hint 均立即触发。
    const petit::Image tpl = make_v3_bite_tpl(1.0);
    petit::Image bite_img = calm_sea.clone();
    for (int y = 0; y < tpl.height(); ++y) {
        for (int x = 0; x < tpl.width(); ++x) {
            const auto* p = tpl.ptr(x, y);
            bite_img.set_bgr(600 + x, 300 + y, p[0], p[1], p[2]);
        }
    }
    const auto g_bite_hint = petit::evaluate_bite_gate(bite_img.view(), mapper, petit::Point{610, 335});
    EXPECT_TRUE(g_bite_hint.triggered);
    EXPECT_TRUE(g_bite_hint.bobber_triggered);
    EXPECT_TRUE(g_bite_hint.sampled_pixels < 2000);

    const auto g_bite_global = petit::evaluate_bite_gate(bite_img.view(), mapper);
    EXPECT_TRUE(g_bite_global.triggered);
    EXPECT_TRUE(g_bite_global.sampled_pixels < 2000);

    // 4. Cast button 外圈半环金光 (>=0.25 预触发门控，但 <0.55 不直接兜底确认)。
    petit::Image half_ring = calm_sea.clone();
    const int rcx = 1132, rcy = 526;
    for (int y = rcy - 90; y <= rcy + 90; ++y) {
        for (int x = rcx; x <= rcx + 90; ++x) { // 仅右半圆，约 0.45 占比
            const double d = std::hypot(x - rcx, y - rcy);
            if (d >= 71.0 && d <= 80.0) {
                half_ring.set_bgr(x, y, 60, 225, 252);
            }
        }
    }
    const auto g_half = petit::evaluate_bite_gate(half_ring.view(), mapper);
    EXPECT_TRUE(g_half.ring_triggered);
    EXPECT_TRUE(g_half.triggered);
    EXPECT_FALSE(g_half.ring_confirmed);

    // 5. task_fishing WaitBite + Reel 遥测 @@PETIT:METRIC@@ JSON 结构校验。
    V3SimClock clock;
    V3TouchBackend tb;
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::ThermalPolicy thermal;
    petit::BiteDetector bite;
    EXPECT_TRUE(bite.set_template(tpl, 1.0));
    V3TagHud hud;

    int stage = 0;
    V3FrameSource frames([&]() -> petit::Result<petit::Image> {
        petit::Image f = calm_sea.clone();
        if (stage == 0) {
            if (tb.downs > 0) { stage = 1; f.set_bgr(0, 0, 0, 0, 0); return petit::Result<petit::Image>::success(std::move(f)); }
            f.set_bgr(0, 0, 0, 0, 1);
            return petit::Result<petit::Image>::success(std::move(f));
        }
        if (stage <= 3) {
            ++stage;
            f.set_bgr(0, 0, 0, 0, 0);
            return petit::Result<petit::Image>::success(std::move(f));
        }
        if (stage == 4) {
            ++stage;
            petit::Image bi = bite_img.clone();
            bi.set_bgr(0, 0, 0, 0, 0);
            return petit::Result<petit::Image>::success(std::move(bi));
        }
        f.set_bgr(0, 0, 0, 0, (clock.now_s() >= 3.0) ? 1 : 0);
        return petit::Result<petit::Image>::success(std::move(f));
    });

    std::vector<std::string> logs;
    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.thermal = &thermal;
    ctx.bite = &bite;
    ctx.hud_probe = &hud;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    petit::FixedFishingConfig cfg{};
    cfg.max_casts = 1;
    cfg.auto_aim = false;
    cfg.auto_eat = false;
    cfg.ocr_catch_name = false;
    const auto fres = petit::run_fixed_fishing(ctx, cfg);
    EXPECT_EQ(fres.total_catches, 1);

    bool saw_wait_metric = false;
    for (const auto& line : logs) {
        const std::string prefix = "@@PETIT:METRIC@@ ";
        if (line.rfind(prefix, 0) == 0) {
            auto parsed = petit::parse_json(line.substr(prefix.size()));
            EXPECT_TRUE(parsed.ok());
            const auto* ph = parsed.value.find("phase");
            if (ph && ph->as_string() == "wait_bite") {
                saw_wait_metric = true;
                EXPECT_TRUE(parsed.value.find("gate_ms") != nullptr);
                EXPECT_TRUE(parsed.value.find("gold_ratio") != nullptr);
                EXPECT_TRUE(parsed.value.find("bite_cc") != nullptr);
                EXPECT_NEAR(parsed.value.find("fps")->as_double(), 18.0, 0.1);
            }
        }
    }
    EXPECT_TRUE(saw_wait_metric);
}

PETIT_TEST(V3RedLineDynamicWindowTracksMovingLineAndFallsBack) {
    EXPECT_NEAR(petit::RoundLineLock::kPadX720, 96.0, 1e-9);
    EXPECT_NEAR(petit::RoundLineLock::kPadY720, 64.0, 1e-9);

    petit::CoordMapper mapper(1280, 720);
    const petit::Rect full_roi = mapper.roi("red_line");
    petit::RoundLineLock lock(full_roi, 1.0);
    petit::IlluminantEstimate normal{};
    normal.is_strong_sunset = false;

    auto make_line_frame = [](int x0) {
        petit::Image img(1280, 720, 3);
        img.fill_bgr(160, 130, 55);
        draw_seg_bgr(img, x0, 220, x0 + 60, 380, 1, 25, 25, 238);
        return img;
    };

    // 第 1、2 帧兼容锁定，窗口围绕线段 (±96, ±64)，面积远小于全 ROI (1120x480=537600)。
    auto h1 = petit::RedLineDetector::detect(make_line_frame(300).view(), mapper, normal, &lock);
    EXPECT_TRUE(h1.has_value());
    EXPECT_FALSE(lock.region().has_value());

    auto h2 = petit::RedLineDetector::detect(make_line_frame(304).view(), mapper, normal, &lock);
    EXPECT_TRUE(h2.has_value());
    EXPECT_TRUE(lock.region().has_value());
    const int initial_x = lock.region()->x;
    EXPECT_TRUE(lock.region()->area() < full_roi.area() / 4);

    // 连续向右缓慢横移 5 步（共 +200 px，超出静态 ±96 窗口），动态窗必须全程锁定跟随！
    for (int step = 1; step <= 5; ++step) {
        const auto hk = petit::RedLineDetector::detect(
            make_line_frame(304 + step * 40).view(), mapper, normal, &lock);
        EXPECT_TRUE(hk.has_value());
        EXPECT_TRUE(hk->from_lock_region);
        EXPECT_TRUE(lock.region().has_value());
    }
    EXPECT_TRUE(lock.region()->x > initial_x + 150);

    // 突然大跳回左侧 (x=150)：锁定窗漏检 -> 当帧自动回退全 ROI 并重置锁定。
    auto hj = petit::RedLineDetector::detect(make_line_frame(150).view(), mapper, normal, &lock);
    EXPECT_TRUE(hj.has_value());
    EXPECT_FALSE(hj->from_lock_region);
    EXPECT_FALSE(lock.region().has_value());
}

PETIT_TEST(V3OrtFishEngineEpParserHudMaskAndParamCompat) {
    EXPECT_EQ(petit::parse_inference_ep("auto"), petit::InferenceEp::Auto);
    EXPECT_EQ(petit::parse_inference_ep("AUTO"), petit::InferenceEp::Auto);
    EXPECT_EQ(petit::parse_inference_ep("cpu"), petit::InferenceEp::Cpu);
    EXPECT_EQ(petit::parse_inference_ep("  Cpu "), petit::InferenceEp::Cpu);
    EXPECT_EQ(petit::parse_inference_ep("ncnn"), petit::InferenceEp::Ncnn);
    EXPECT_EQ(petit::parse_inference_ep("NCNN"), petit::InferenceEp::Ncnn);
    EXPECT_EQ(petit::parse_inference_ep("unknown_ep"), petit::InferenceEp::Auto);

    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Auto)), "auto");
    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Cpu)), "cpu");
    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Ncnn)), "ncnn");
    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Auto), 0);
    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Cpu), 1);
    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Ncnn), 6);

    // 向后兼容：默认 Auto 不添加额外键；显式 Cpu/Ncnn 附带 inference_ep。
    const std::string p_auto = petit::build_maa_nn_detect_param({32, 92, 1216, 493}, "fishing/fish_n_640.onnx", 0.40, 0);
    EXPECT_TRUE(p_auto.find("inference_ep") == std::string::npos);
    const std::string p_ncnn = petit::build_maa_nn_detect_param(
        {32, 92, 1216, 493}, "fishing/fish_n_640.onnx", 0.40, 0, petit::InferenceEp::Ncnn);
    EXPECT_TRUE(p_ncnn.find("\"inference_ep\":\"ncnn\"") != std::string::npos);
    const std::string p_cpu = petit::build_maa_nn_detect_param(
        {32, 92, 1216, 493}, "fishing/fish_n_640.onnx", 0.40, 0, petit::InferenceEp::Cpu);
    EXPECT_TRUE(p_cpu.find("\"inference_ep\":\"cpu\"") != std::string::npos);

    // 1280x720 精确边界清零：(x<=390, y>=405) 与 (x>=960, y>=520)。
    petit::CoordMapper m720(1280, 720);
    petit::Image img720(1280, 720, 3);
    img720.fill_bgr(180, 120, 40);
    petit::mask_hud_for_fish_detect(img720, m720);
    EXPECT_EQ(img720.ptr(390, 405)[0], std::uint8_t{0});
    EXPECT_EQ(img720.ptr(0, 719)[0], std::uint8_t{0});
    EXPECT_EQ(img720.ptr(391, 405)[0], std::uint8_t{180});
    EXPECT_EQ(img720.ptr(390, 404)[0], std::uint8_t{180});
    EXPECT_EQ(img720.ptr(960, 520)[0], std::uint8_t{0});
    EXPECT_EQ(img720.ptr(1279, 719)[0], std::uint8_t{0});
    EXPECT_EQ(img720.ptr(959, 520)[0], std::uint8_t{180});
    EXPECT_EQ(img720.ptr(960, 519)[0], std::uint8_t{180});

    // 2400x1080 + safe_insets(60,0,60,0), scale=1.5：bl_x1 = 60 + 585 = 645, bl_y0 = 1080 - 473 = 607。
    petit::CoordMapper m_wide(2400, 1080, {60, 0, 60, 0});
    petit::Image img_wide(2400, 1080, 3);
    img_wide.fill_bgr(150, 100, 30);
    petit::mask_hud_for_fish_detect(img_wide, m_wide);
    EXPECT_EQ(img_wide.ptr(645, 608)[0], std::uint8_t{0});
    EXPECT_EQ(img_wide.ptr(10, 900)[0], std::uint8_t{0});
    EXPECT_EQ(img_wide.ptr(646, 608)[0], std::uint8_t{150});
    EXPECT_EQ(img_wide.ptr(2340 - 480, 1080 - 300)[0], std::uint8_t{0});
    EXPECT_EQ(img_wide.ptr(2340 - 481, 1080 - 300)[0], std::uint8_t{150});

    // detect_fish_onnx_fused 默认自动对送入推理引擎的帧清零 HUD。
    petit::Image raw(1280, 720, 3);
    raw.fill_bgr(190, 130, 50);
    InspectingNeuralProvider prov;
    (void)petit::detect_fish_onnx_fused(raw.view(), m720, &prov, nullptr);
    EXPECT_TRUE(prov.saw_call);
    EXPECT_TRUE(prov.bl_all_zero);
    EXPECT_TRUE(prov.br_all_zero);
    EXPECT_TRUE(prov.mid_nonzero);
}

PETIT_TEST(V3BeachCollectiblesWarmCoolCloseUpAndZeroUiFp) {
    // 1. 暖黄晴天沙滩 + 近景大珊瑚 (72x72 = 5184 px > 旧上限 3800) + 小白贝壳 + 低色度暗脚印。
    {
        petit::Image warm(1280, 720, 3);
        warm.fill_bgr(134, 188, 214); // 暖黄沙滩 RGB(214,188,134)
        warm.fill_rect_bgr({0, 0, 1280, 180}, 220, 135, 30); // 上方深海
        warm.fill_rect_bgr({400, 340, 72, 72}, 92, 108, 238); // 近景饱和珊瑚红 RGB(238,108,92)
        warm.fill_rect_bgr({760, 440, 20, 20}, 232, 246, 250); // 远景小白贝壳
        warm.fill_rect_bgr({520, 460, 20, 16}, 102, 146, 168); // 低色度暗脚印（应忽略）

        const auto hits = petit::detect_beach_collectibles(warm.view(), {});
        bool saw_coral = false, saw_shell = false, saw_footprint = false;
        for (const auto& h : hits) {
            if (std::hypot(h.center.x - 436, h.center.y - 376) <= 24.0 && h.area_px_720 >= 4200) saw_coral = true;
            if (std::hypot(h.center.x - 770, h.center.y - 450) <= 20.0) saw_shell = true;
            if (std::hypot(h.center.x - 530, h.center.y - 468) <= 20.0) saw_footprint = true;
        }
        EXPECT_TRUE(saw_coral);
        EXPECT_TRUE(saw_shell);
        EXPECT_FALSE(saw_footprint);
    }

    // 2. 冷紫灰月光沙滩（模拟 66a_coral_near 与 66a2_after_pickup）。
    {
        petit::Image cool(1280, 720, 3);
        cool.fill_bgr(118, 106, 113); // 冷紫灰沙滩 RGB(113,106,118)
        cool.fill_rect_bgr({0, 0, 1280, 330}, 252, 198, 146); // 上方晴蓝海天
        EXPECT_TRUE(petit::detect_beach_collectibles(cool.view(), {}).empty());

        cool.fill_rect_bgr({560, 404, 40, 36}, 190, 205, 208); // 玩家左脚边近景珊瑚
        const auto hits = petit::detect_beach_collectibles(cool.view(), {});
        EXPECT_TRUE(!hits.empty());
        EXPECT_TRUE(std::hypot(hits.front().center.x - 580, hits.front().center.y - 422) <= 24.0);
    }

    // 3. 负样本零误报：手机奶白菜单、底部对话气泡、无海面室内暖壁纸。
    {
        petit::Image phone_ui(1280, 720, 3);
        phone_ui.fill_bgr(185, 222, 236); // 奶白 UI
        phone_ui.fill_rect_bgr({480, 360, 28, 28}, 90, 220, 250); // 图标色块
        EXPECT_TRUE(petit::detect_beach_collectibles(phone_ui.view(), {}).empty());

        petit::Image dlg(1280, 720, 3);
        dlg.fill_bgr(134, 188, 214);
        dlg.fill_rect_bgr({0, 0, 1280, 180}, 220, 135, 30);
        dlg.fill_rect_bgr({360, 535, 560, 145}, 205, 232, 240); // 底部奶白对话气泡
        dlg.fill_rect_bgr({760, 380, 24, 24}, 235, 248, 252);
        EXPECT_TRUE(petit::detect_beach_collectibles(dlg.view(), {}).empty());

        petit::Image indoor(1280, 720, 3);
        indoor.fill_bgr(130, 180, 212); // 无海面暖墙
        indoor.fill_rect_bgr({500, 340, 32, 32}, 240, 248, 255);
        EXPECT_TRUE(petit::detect_beach_collectibles(indoor.view(), {}).empty());
    }
}
