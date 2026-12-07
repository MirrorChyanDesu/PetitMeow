#include "test_framework.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "petit/touch_guard.hpp"

namespace fs = std::filesystem;
namespace nav = petit::nav;

namespace {

struct M4TempDir {
    fs::path path;
    explicit M4TempDir(const std::string& tag) {
        static std::atomic<std::uint64_t> g_seq{1};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = g_seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::temp_directory_path() /
               ("petit_m4_test_" + tag + "_" + std::to_string(stamp) + "_" + std::to_string(seq));
        fs::create_directories(path);
    }
    ~M4TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct SessionAnchorCleanup {
    SessionAnchorCleanup() { nav::clear_session_anchors(); }
    ~SessionAnchorCleanup() { nav::clear_session_anchors(); }
};

class M4FakeClock final : public petit::IClock {
public:
    double t = 100.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override {
        if (s > 0.0) t += s;
    }
};

class M4MockTouch final : public petit::ITouchBackend {
public:
    struct Op {
        std::string kind;
        int contact = 0;
        int x1 = 0;
        int y1 = 0;
        int x2 = 0;
        int y2 = 0;
        double t = 0.0;
    };
    struct HoldSpan {
        int contact = 0;
        int x = 0;
        int y = 0;
        double down_t = 0.0;
        double up_t = 0.0;
    };

    explicit M4MockTouch(const M4FakeClock* clk = nullptr) : clk_(clk) {}

    std::vector<Op> ops;
    std::vector<HoldSpan> holds;
    int max_contact_seen = -1;
    bool map_open = false;
    int phone_clicks = 0;
    int phone_close_clicks = 0;
    int map_app_clicks = 0;
    int map_close_clicks = 0;
    int map_swipes_current_open = 0;
    int joystick_ops = 0;
    double cam_drag_dx_total = 0.0;
    std::function<void(int, int)> on_click;

    double now() const { return clk_ ? clk_->now_s() : 0.0; }

    static bool near_pt(int x, int y, int tx, int ty, int tol = 6) {
        return std::abs(x - tx) <= tol && std::abs(y - ty) <= tol;
    }

    static bool is_joystick_pt(int x, int y) {
        return std::hypot(static_cast<double>(x - 266), static_cast<double>(y - 523)) <= 130.0;
    }

    bool touch_down(int c, int x, int y, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        const double ts = now();
        ops.push_back({"down", c, x, y, 0, 0, ts});
        if (c >= 0 && c < 5) {
            active_down_[static_cast<std::size_t>(c)] = {true, x, y, x, ts};
        }
        if (!map_open && is_joystick_pt(x, y)) ++joystick_ops;
        return true;
    }

    bool touch_move(int c, int x, int y, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"move", c, x, y, 0, 0, now()});
        if (c >= 0 && c < 5 && active_down_[static_cast<std::size_t>(c)].active) {
            active_down_[static_cast<std::size_t>(c)].last_x = x;
        }
        if (!map_open && is_joystick_pt(x, y)) ++joystick_ops;
        return true;
    }

    bool touch_up(int c) override {
        max_contact_seen = std::max(max_contact_seen, c);
        const double ts = now();
        ops.push_back({"up", c, 0, 0, 0, 0, ts});
        if (c >= 0 && c < 5) {
            auto& slot = active_down_[static_cast<std::size_t>(c)];
            if (slot.active) {
                if (!map_open && c == 1) {
                    cam_drag_dx_total += static_cast<double>(slot.last_x - slot.x);
                }
                holds.push_back({c, slot.x, slot.y, slot.t, ts});
                slot.active = false;
            }
        }
        return true;
    }

    bool click(int x, int y, int c, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"click", c, x, y, 0, 0, now()});
        if (near_pt(x, y, 62, 34)) {
            ++phone_clicks;
            map_open = true;
            map_swipes_current_open = 0;
        } else if (near_pt(x, y, 80, 69)) {
            ++phone_close_clicks;
            map_open = false;
        } else if (near_pt(x, y, 282, 570)) {
            ++map_app_clicks;
        } else if (near_pt(x, y, 1212, 46)) {
            ++map_close_clicks;
            map_open = false;
        }
        if (on_click) on_click(x, y);
        return true;
    }

    bool swipe(int x1, int y1, int x2, int y2, int, int c, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"swipe", c, x1, y1, x2, y2, now()});
        if (map_open) {
            ++map_swipes_current_open;
        } else if (is_joystick_pt(x1, y1)) {
            ++joystick_ops;
        }
        return true;
    }

    void reset_counters() {
        ops.clear();
        holds.clear();
        max_contact_seen = -1;
        map_open = false;
        phone_clicks = 0;
        phone_close_clicks = 0;
        map_app_clicks = 0;
        map_close_clicks = 0;
        map_swipes_current_open = 0;
        joystick_ops = 0;
        cam_drag_dx_total = 0.0;
    }

private:
    struct DownSlot {
        bool active = false;
        int x = 0;
        int y = 0;
        int last_x = 0;
        double t = 0.0;
    };
    const M4FakeClock* clk_ = nullptr;
    DownSlot active_down_[5]{};
};

class M4ScriptFrames final : public petit::IFrameSource {
public:
    explicit M4ScriptFrames(std::function<petit::Image(int)> fn) : fn_(std::move(fn)) {}
    petit::Result<petit::Image> capture() override {
        return petit::Result<petit::Image>::success(fn_(idx_++));
    }

private:
    std::function<petit::Image(int)> fn_;
    int idx_ = 0;
};

class M4ScriptOcr final : public petit::IOcrProvider {
public:
    explicit M4ScriptOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn)
        : fn_(std::move(fn)) {}
    std::vector<petit::OcrHit> recognize(const petit::ImageView&, const petit::Rect& roi) override {
        return fn_ ? fn_(roi) : std::vector<petit::OcrHit>{};
    }

private:
    std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn_;
};

bool rects_overlap(const petit::Rect& a, const petit::Rect& b) {
    return a.x < b.right() && a.right() > b.x && a.y < b.bottom() && a.bottom() > b.y;
}

petit::Image make_solid_bgr(int w, int h, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    petit::Image img(w, h, petit::PixelFormat::BGR24, 0);
    img.fill_bgr(b, g, r);
    return img;
}

// 绘制亮橙等腰朝向三角（质心严格落在 (cx, cy)，yaw=0° 朝正北 -y）。
void draw_player_arrow(petit::Image& img, double cx, double cy, double yaw_deg = 0.0) {
    constexpr double kTip = 16.0;
    constexpr double kBack = 8.0;
    constexpr double kHalfBase = 8.0;
    const double rad = yaw_deg * nav::kDegToRad;
    const double ux = std::sin(rad);
    const double uy = -std::cos(rad);
    const double px = -uy;
    const double py = ux;

    const nav::Vec2d v0{cx + ux * kTip, cy + uy * kTip};
    const nav::Vec2d v1{cx - ux * kBack + px * kHalfBase, cy - uy * kBack + py * kHalfBase};
    const nav::Vec2d v2{cx - ux * kBack - px * kHalfBase, cy - uy * kBack - py * kHalfBase};

    auto cross = [](nav::Vec2d a, nav::Vec2d c, nav::Vec2d p) {
        return (c.x - a.x) * (p.y - a.y) - (c.y - a.y) * (p.x - a.x);
    };
    const int x0 = std::max(0, static_cast<int>(std::floor(std::min({v0.x, v1.x, v2.x}))));
    const int x1 = std::min(img.width() - 1, static_cast<int>(std::ceil(std::max({v0.x, v1.x, v2.x}))));
    const int y0 = std::max(0, static_cast<int>(std::floor(std::min({v0.y, v1.y, v2.y}))));
    const int y1 = std::min(img.height() - 1, static_cast<int>(std::ceil(std::max({v0.y, v1.y, v2.y}))));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const nav::Vec2d p{static_cast<double>(x), static_cast<double>(y)};
            const double c1 = cross(v0, v1, p);
            const double c2 = cross(v1, v2, p);
            const double c3 = cross(v2, v0, p);
            const bool has_neg = (c1 < 0.0) || (c2 < 0.0) || (c3 < 0.0);
            const bool has_pos = (c1 > 0.0) || (c2 > 0.0) || (c3 > 0.0);
            if (!(has_neg && has_pos)) {
                img.set_bgr(x, y, 15, 128, 255);
            }
        }
    }
}

// 合成 40x40 高对比度黄色捕虫标模板（外框满足 HSV H∈[18,35],S>=110,V>=160，内含深棕条纹保证 CCoeffNormed 方差）。
petit::Image make_synthetic_yellow_bug_icon() {
    petit::Image tpl(40, 40, petit::PixelFormat::BGR24, 0);
    tpl.fill_bgr(15, 225, 245);
    tpl.fill_rect_bgr({12, 12, 6, 16}, 30, 50, 70);
    tpl.fill_rect_bgr({22, 14, 6, 12}, 30, 50, 70);
    tpl.fill_rect_bgr({16, 18, 8, 4}, 25, 40, 60);
    return tpl;
}

petit::Image make_synthetic_beacon_icon() {
    petit::Image tpl(36, 36, petit::PixelFormat::BGR24, 0);
    tpl.fill_bgr(245, 245, 245);
    tpl.fill_rect_bgr({0, 0, 18, 36}, 20, 40, 235);
    tpl.fill_rect_bgr({12, 12, 12, 12}, 15, 20, 25);
    return tpl;
}

petit::Image make_textured_world_bgr(int w, int h) {
    petit::Image img(w, h, petit::PixelFormat::BGR24, 0);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x);
            const double fy = static_cast<double>(y);
            const double wave = 115.0 + 46.0 * std::sin(fx * 0.071 + fy * 0.039) +
                                34.0 * std::cos(fx * 0.13 - fy * 0.11) +
                                22.0 * std::sin((fx - fy) * 0.23);
            const std::uint32_t cell =
                static_cast<std::uint32_t>((x / 17) * 73856093u ^ (y / 17) * 19349663u);
            const double block = static_cast<double>(cell % 49u) - 24.0;
            row[x * 3 + 0] = static_cast<std::uint8_t>(std::clamp(wave + block, 15.0, 235.0));
            row[x * 3 + 1] = static_cast<std::uint8_t>(std::clamp(wave - block * 0.5 + 12.0, 15.0, 235.0));
            row[x * 3 + 2] = static_cast<std::uint8_t>(std::clamp(wave + block * 0.3, 15.0, 235.0));
        }
    }
    return img;
}

nav::Mat3 make_rotation_about_px(double cx, double cy, double angle_deg) {
    const double rad = angle_deg * nav::kDegToRad;
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    nav::Mat3 h = nav::Mat3::identity();
    h.at(0, 0) = c;
    h.at(0, 1) = -s;
    h.at(0, 2) = cx - c * cx + s * cy;
    h.at(1, 0) = s;
    h.at(1, 1) = c;
    h.at(1, 2) = cy - s * cx - c * cy;
    return h;
}

void blit_bgr(petit::Image& dst, const petit::Image& src, int ox, int oy) {
    for (int y = 0; y < src.height(); ++y) {
        for (int x = 0; x < src.width(); ++x) {
            const std::uint8_t* p = src.ptr(x, y);
            dst.set_bgr(ox + x, oy + y, p[0], p[1], p[2]);
        }
    }
}

fs::path create_synthetic_island(const fs::path& pi_root,
                                 const std::string& island_id,
                                 const nav::GridData& grid,
                                 const std::string& display_name = "SyntheticIsle",
                                 const nav::CalibrationData& calib = {},
                                 const nav::UserMapOverrides* overrides = nullptr) {
    const auto dir_res = nav::island_dir_path(pi_root, island_id);
    EXPECT_TRUE(dir_res.ok());
    const fs::path idir = dir_res.value;
    fs::create_directories(idir);

    nav::IslandMeta meta{};
    meta.island_id = island_id;
    meta.display_name = display_name;
    meta.center_dhash = "0123456789abcdef";
    meta.tile_size_px = grid.tile_size_px;
    meta.grid_w = grid.width;
    meta.grid_h = grid.height;
    meta.pano_w = static_cast<int>(std::lround(grid.width * grid.tile_size_px));
    meta.pano_h = static_cast<int>(std::lround(grid.height * grid.tile_size_px));
    meta.updated_at = 1796594400LL;
    EXPECT_TRUE(nav::save_island_meta(idir / "pano_meta.json", meta).ok());
    EXPECT_TRUE(nav::save_grid_bin(idir / "grid.bin", grid, /*compress=*/false).ok());
    EXPECT_TRUE(nav::save_calibration(idir / "calibration.json", calib).ok());
    if (overrides != nullptr) {
        EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", *overrides).ok());
    }
    return idir;
}

std::string read_file_text(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void expect_no_keyevent4(const std::vector<std::string>& logs) {
    for (const auto& l : logs) {
        EXPECT_TRUE(l.find("keyevent 4") == std::string::npos);
        EXPECT_TRUE(l.find("keyevent") == std::string::npos);
    }
}

} // namespace

// 1. 无缓存时 4 个任务静默回退旧逻辑：零开图点击、零 keyevent 4，并核验 4 个 Config::from_json 默认值与覆盖解析。
PETIT_TEST(M4NoCacheGracefulFallbackAllFourTasks) {
    // 校验 4 个配置结构体的 use_cached_map / island_id 默认与显式覆盖解析。
    {
        const auto fd = petit::PatrolFishingConfig::from_json("{}");
        EXPECT_TRUE(fd.use_cached_map);
        EXPECT_EQ(fd.island_id, std::string(""));
        const auto fo = petit::PatrolFishingConfig::from_json(
            R"({"use_cached_map":false,"island_id":"synth_fish_cfg"})");
        EXPECT_FALSE(fo.use_cached_map);
        EXPECT_EQ(fo.island_id, std::string("synth_fish_cfg"));

        const auto pd = petit::CoastalPickupConfig::from_json("{}");
        EXPECT_TRUE(pd.use_cached_map);
        EXPECT_EQ(pd.island_id, std::string(""));
        const auto po = petit::CoastalPickupConfig::from_json(
            R"({"use_cached_map":false,"island_id":"synth_pickup_cfg"})");
        EXPECT_FALSE(po.use_cached_map);
        EXPECT_EQ(po.island_id, std::string("synth_pickup_cfg"));

        const auto yd = petit::YellowCatchTaskConfig::from_json("{}");
        EXPECT_TRUE(yd.use_cached_map);
        EXPECT_EQ(yd.island_id, std::string(""));
        const auto yo = petit::YellowCatchTaskConfig::from_json(
            R"({"use_cached_map":false,"island_id":"synth_bug_cfg"})");
        EXPECT_FALSE(yo.use_cached_map);
        EXPECT_EQ(yo.island_id, std::string("synth_bug_cfg"));

        const auto nd = petit::NpcChatConfig::from_json("{}");
        EXPECT_TRUE(nd.use_cached_map);
        EXPECT_EQ(nd.island_id, std::string(""));
        const auto no = petit::NpcChatConfig::from_json(
            R"({"use_cached_map":false,"island_id":"synth_npc_cfg"})");
        EXPECT_FALSE(no.use_cached_map);
        EXPECT_EQ(no.island_id, std::string("synth_npc_cfg"));
    }

    M4TempDir tmp("nocache");
    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::VisionBundle vb;
    const petit::Image grass = make_solid_bgr(1280, 720, 45, 165, 55);
    M4ScriptFrames frames([&](int) { return grass; });
    M4ScriptOcr ocr([](const petit::Rect&) { return std::vector<petit::OcrHit>{}; });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.vision = &vb;
    ctx.debug_root = tmp.path;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    // 1) PetitCoastalFishing
    petit::PatrolFishingConfig fcfg{};
    fcfg.patrol_minutes = 0.02;
    fcfg.auto_eat = false;
    fcfg.use_onnx = false;
    fcfg.use_cached_map = true;
    const auto fr = petit::run_coastal_fishing(ctx, fcfg);
    EXPECT_TRUE(fr.ok);
    EXPECT_EQ(guard.active_count(), 0);

    // 2) PetitCoastalPickup
    petit::CoastalPickupConfig pcfg{};
    pcfg.patrol_minutes = 0.01;
    pcfg.max_cycles = 1;
    pcfg.auto_eat = false;
    pcfg.enable_tongs = false;
    pcfg.use_cached_map = true;
    const auto pr = petit::run_coastal_pickup(ctx, pcfg);
    EXPECT_TRUE(pr.ok);
    EXPECT_EQ(guard.active_count(), 0);
    EXPECT_EQ(tb.phone_clicks, 0);
    EXPECT_EQ(tb.map_app_clicks, 0);
    EXPECT_EQ(tb.map_close_clicks, 0);

    // 3) PetitAutoBugCatch（无缓存保持 100% 原位监听，零触控）
    tb.reset_counters();
    petit::YellowCatchTaskConfig bcfg{};
    bcfg.max_ticks = 4;
    bcfg.auto_eat = false;
    bcfg.use_cached_map = true;
    const auto br = petit::run_auto_bug_catch(ctx, bcfg);
    EXPECT_TRUE(br.ok);
    EXPECT_TRUE(tb.ops.empty());
    EXPECT_EQ(guard.active_count(), 0);

    // 4) PetitNpcChat
    petit::NpcChatConfig ncfg{};
    ncfg.rounds = 1;
    ncfg.nav_mode = "nearby_only";
    ncfg.use_cached_map = true;
    const auto nr = petit::run_npc_chat(ctx, ncfg);
    EXPECT_TRUE(nr.ok);
    EXPECT_EQ(guard.active_count(), 0);

    EXPECT_EQ(tb.phone_clicks, 0);
    EXPECT_EQ(tb.map_app_clicks, 0);
    EXPECT_EQ(tb.map_close_clicks, 0);
    EXPECT_TRUE(nav::list_cached_island_ids(tmp.path).empty());
    expect_no_keyevent4(logs);
}

// 2. NavSession 限频（minimap <= 12 Hz、maybe_reprobe 间隔限频 + 0~2 次定向拖拽）、无障碍单指守卫与热重载。
PETIT_TEST(M4NavSessionReprobeRateLimitAndAccessibilityGuard) {
    M4TempDir tmp("reprobe");
    nav::GridData grid{};
    grid.width = 120;
    grid.height = 80;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    const std::string island_id = "synth_reprobe_isle_02";
    const fs::path idir = create_synthetic_island(tmp.path, island_id, grid, "SyntheticReprobe", calib);

    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
    petit::CoordMapper mapper(1280, 720);
    const petit::Image map_blank = make_solid_bgr(1280, 720, 240, 240, 240);
    petit::Image map_arrow = make_solid_bgr(1280, 720, 240, 240, 240);
    draw_player_arrow(map_arrow, 640.0, 360.0, 90.0);

    M4ScriptFrames frames([&](int) {
        // 首次中心帧无箭头，第 1 次定向拖拽后立刻出现亮橙三角。
        return (tb.map_open && tb.map_swipes_current_open >= 1) ? map_arrow : map_blank;
    });
    M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
            return {{"地图", {252, 550, 60, 40}, 0.99}};
        }
        return {};
    });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.debug_root = tmp.path;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    // use_cached_map=false 时零开图、直接返回 false。
    nav::NavSession nav;
    {
        nav::NavSessionOptions off{};
        off.use_cached_map = false;
        off.island_id = island_id;
        EXPECT_FALSE(nav.try_attach(ctx, "coastal_pickup", off));
        EXPECT_FALSE(nav.active());
        EXPECT_TRUE(tb.ops.empty());
    }

    nav::NavSessionOptions opt{};
    opt.use_cached_map = true;
    opt.island_id = island_id;
    opt.allow_initial_map_open = false;
    opt.min_reprobe_interval_s = 12.0;
    opt.sigma_reprobe_thresh = 1.6f;
    opt.assume_min_zoom = true;
    EXPECT_TRUE(nav.try_attach(ctx, "coastal_pickup", opt));
    EXPECT_TRUE(nav.active());

    // 验证 MinimapStateWriter <= 12 Hz 限频（0.50s 内连续 publish 25 次，写入次数应 <= 7）。
    const int writes_before = nav.minimap_write_count();
    for (int i = 0; i < 25; ++i) {
        clk.sleep_s(0.02);
        nav.publish_state("running", std::nullopt, {}, /*force=*/false);
    }
    const int writes_delta = nav.minimap_write_count() - writes_before;
    EXPECT_TRUE(writes_delta >= 4 && writes_delta <= 7);

    // 推演位姿远离中心视野，验证定向拖拽计划为 1~2 次并在第 1 次定向拖拽命中。
    const petit::Image empty_img;
    for (int i = 0; i < 30; ++i) {
        (void)nav.record_motion(empty_img, empty_img, nav::MotionCommand{0.3, true, false, 90.0, 1.0, 0.0});
    }
    const auto planned = nav::plan_directed_map_swipes({nav.pose().x, nav.pose().y}, nav.meta(), 1280, 720);
    EXPECT_TRUE(!planned.empty() && planned.size() <= std::size_t{2});

    EXPECT_TRUE(nav.maybe_reprobe(ctx, /*stalled=*/true, /*target_missing=*/false));
    EXPECT_EQ(nav.reprobe_count(), 1);
    EXPECT_EQ(nav.map_open_count(), 1);
    EXPECT_TRUE(tb.map_swipes_current_open >= 1 && tb.map_swipes_current_open <= 2);

    // 间隔不足 12s 时必须被限频拦截。
    clk.sleep_s(5.0);
    EXPECT_FALSE(nav.maybe_reprobe(ctx, /*stalled=*/true, /*target_missing=*/true));
    EXPECT_EQ(nav.reprobe_count(), 1);
    EXPECT_EQ(nav.map_open_count(), 1);

    // 跨过 12s 冷却后允许再次纠偏。
    clk.sleep_s(8.0);
    EXPECT_TRUE(nav.maybe_reprobe(ctx, /*stalled=*/false, /*target_missing=*/true));
    EXPECT_EQ(nav.reprobe_count(), 2);
    EXPECT_EQ(nav.map_open_count(), 2);
    EXPECT_TRUE(tb.map_swipes_current_open >= 1 && tb.map_swipes_current_open <= 2);

    // 严格 Accessibility 单指守卫：全程不得出现 contact > 0，地图开合严格配对，零 keyevent 4。
    EXPECT_TRUE(tb.max_contact_seen <= 0);
    EXPECT_EQ(tb.phone_clicks, 2);
    EXPECT_EQ(tb.map_close_clicks, 2);
    EXPECT_EQ(guard.active_count(), 0);
    expect_no_keyevent4(logs);

    // 验证 poll_overrides() 按 revision 增量热重载 exclude_zones 与 cell_overrides。
    EXPECT_TRUE(nav.is_point_allowed(10.5f, 10.5f, "coastal_pickup"));
    nav::UserMapOverrides ov{};
    ov.revision = 3;
    ov.island_id = island_id;
    ov.exclude_zones = {{"z_exc", "NoPickup", 8.0, 8.0, 6.0, 6.0, {"coastal_pickup"}}};
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());
    nav.poll_overrides();
    EXPECT_EQ(nav.overrides().revision, std::int64_t{3});
    EXPECT_FALSE(nav.is_point_allowed(10.5f, 10.5f, "coastal_pickup"));
    EXPECT_TRUE(nav.is_point_allowed(20.5f, 10.5f, "coastal_pickup"));
    EXPECT_TRUE(nav.is_point_allowed(10.5f, 10.5f, "bug_catch"));

    ov.revision = 4;
    ov.exclude_zones.clear();
    ov.cell_overrides = {{20, 10, "blocked"}};
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());
    nav.poll_overrides();
    EXPECT_EQ(nav.overrides().revision, std::int64_t{4});
    EXPECT_TRUE(nav.is_point_allowed(10.5f, 10.5f, "coastal_pickup"));
    EXPECT_FALSE(nav.is_point_allowed(20.5f, 10.5f, "coastal_pickup"));
}

// 3. 海岸钓鱼丢海时通过缓存栅格 A* 朝最近岸边格回退，不刷屏开图，退出写出 idle。
PETIT_TEST(M4CoastalFishingCachedShoreRecovery) {
    M4TempDir tmp("fish_shore");
    nav::GridData grid{};
    grid.width = 20;
    grid.height = 16;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int gy = 0; gy < grid.height; ++gy) {
        grid.set(0, gy, nav::GridCellKind::WaterDeep);
        grid.set(1, gy, nav::GridCellKind::WaterDeep);
    }
    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    const std::string island_id = "synth_fish_isle_03";
    const fs::path idir = create_synthetic_island(tmp.path, island_id, grid, "SyntheticFish", calib);

    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);

    // 初始锚定于内陆 (14.5, 8.5)，最近岸边格位于 gx=2（西侧 -x 方向）。
    petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
    draw_player_arrow(map_frame, 14.5 * 32.0, 8.5 * 32.0, 0.0);
    // 可通行亮绿草地：ocean_ratio==0（触发 lost_coast_streak>=6）且不误触发礁石墙。
    const petit::Image land_frame = make_solid_bgr(1280, 720, 45, 165, 55);

    int cap_count = 0;
    M4ScriptFrames frames([&](int) {
        ++cap_count;
        return tb.map_open ? map_frame : land_frame;
    });
    M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
            return {{"地图", {252, 550, 60, 40}, 0.99}};
        }
        return {};
    });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.debug_root = tmp.path;
    ctx.is_stopping = [&]() { return cap_count >= 160; };
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    petit::PatrolFishingConfig cfg{};
    cfg.patrol_minutes = 0.14; // 8.4s：足够触发 lost_coast_streak>=6 恢复，且不刷屏重开图
    cfg.patrol_mode = "one_way";
    cfg.auto_eat = false;
    cfg.use_onnx = false;
    cfg.use_cached_map = true;
    cfg.island_id = island_id;

    const auto res = petit::run_coastal_fishing(ctx, cfg);
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(guard.active_count(), 0);
    EXPECT_TRUE(tb.phone_clicks >= 1 && tb.phone_clicks <= 2);
    EXPECT_EQ(tb.map_close_clicks, tb.phone_clicks);
    expect_no_keyevent4(logs);

    const fs::path state_path = idir / "minimap_state.json";
    EXPECT_TRUE(fs::exists(state_path));
    const auto snap = nav::load_minimap_state(state_path);
    EXPECT_TRUE(snap.ok());
    EXPECT_EQ(snap.value.island_id, island_id);
    EXPECT_EQ(snap.value.status, std::string("idle"));
    EXPECT_TRUE(snap.value.player_x < 13.0); // 已沿 A* 朝西侧岸边 gx=2 明显移动
}

// 4. 海岸赶海区域过滤（include_zones / exclude_zones 任务作用域）+ 越界/丢海 A* 回归最近允许岸边格。
PETIT_TEST(M4CoastalPickupZoneFilterAndStallAStar) {
    M4TempDir tmp("pickup_zone");
    nav::GridData grid{};
    grid.width = 20;
    grid.height = 16;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int gy = 0; gy < grid.height; ++gy) {
        grid.set(0, gy, nav::GridCellKind::WaterDeep);
        grid.set(1, gy, nav::GridCellKind::WaterDeep);
    }
    nav::UserMapOverrides ov{};
    ov.revision = 2;
    ov.island_id = "synth_pickup_isle_04";
    ov.include_zones = {{"inc_south", "SouthBeach", 0.0, 8.0, 12.0, 8.0, {"coastal_pickup"}}};
    ov.exclude_zones = {
        {"exc_pier", "PierNoGo", 0.0, 8.0, 5.0, 3.0, {"coastal_pickup"}},
        {"exc_other", "OtherTask", 0.0, 11.0, 5.0, 5.0, {"woodcutting"}},
    };
    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    const fs::path idir =
        create_synthetic_island(tmp.path, ov.island_id, grid, "SyntheticPickup", calib, &ov);

    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
    draw_player_arrow(map_frame, 14.5 * 32.0, 4.5 * 32.0, 0.0);
    const petit::Image land_frame = make_solid_bgr(1280, 720, 45, 165, 55);

    int cap_count = 0;
    M4ScriptFrames frames([&](int) {
        ++cap_count;
        return tb.map_open ? map_frame : land_frame;
    });
    M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
            return {{"地图", {252, 550, 60, 40}, 0.99}};
        }
        return {};
    });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.debug_root = tmp.path;
    ctx.is_stopping = [&]() { return cap_count >= 160; };
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    // 4a. 直接校验 is_point_allowed 与 find_nearest_shore_tile 任务作用域过滤。
    {
        nav::NavSession check_nav;
        nav::NavSessionOptions opt{};
        opt.island_id = ov.island_id;
        opt.allow_initial_map_open = false;
        EXPECT_TRUE(check_nav.try_attach(ctx, "coastal_pickup", opt));
        EXPECT_TRUE(check_nav.has_zone_constraints("coastal_pickup"));
        EXPECT_FALSE(check_nav.is_point_allowed(2.5f, 4.5f, "coastal_pickup"));  // include_zones 外
        EXPECT_FALSE(check_nav.is_point_allowed(2.5f, 9.5f, "coastal_pickup"));  // exclude_zones 内
        EXPECT_TRUE(check_nav.is_point_allowed(2.5f, 11.5f, "coastal_pickup"));  // 允许岸边且不受 woodcutting 影响
        const auto shore = check_nav.find_nearest_shore_tile(14.5f, 4.5f, "coastal_pickup");
        EXPECT_TRUE(shore.has_value());
        EXPECT_EQ(*shore, (nav::TileCoord{2, 11}));
    }

    // 4b. 端到端 run_coastal_pickup：从越界点 (14.5, 4.5) 触发 A* 朝最近允许岸边格 (2.5, 11.5) 回归。
    const double init_dist = std::hypot(14.5 - 2.5, 4.5 - 11.5);
    petit::CoastalPickupConfig cfg{};
    cfg.patrol_minutes = 0.14;
    cfg.max_cycles = 1;
    cfg.patrol_mode = "one_way";
    cfg.auto_eat = false;
    cfg.enable_tongs = false;
    cfg.use_cached_map = true;
    cfg.island_id = ov.island_id;

    const auto res = petit::run_coastal_pickup(ctx, cfg);
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(guard.active_count(), 0);
    EXPECT_TRUE(tb.phone_clicks >= 1 && tb.phone_clicks <= 2);
    EXPECT_EQ(tb.map_close_clicks, tb.phone_clicks);
    expect_no_keyevent4(logs);

    const auto snap = nav::load_minimap_state(idir / "minimap_state.json");
    EXPECT_TRUE(snap.ok());
    EXPECT_EQ(snap.value.status, std::string("idle"));
    EXPECT_EQ(snap.value.revision, std::int64_t{2});
    const double final_dist = std::hypot(snap.value.player_x - 2.5, snap.value.player_y - 11.5);
    EXPECT_TRUE(final_dist < init_dist - 1.0);
}

// 5. 自动捕虫安全巡逻严格避开障碍与禁区、响应热重载、检出合成黄标立即停步长按捕获；赶海钳保持 100% 原位。
PETIT_TEST(M4AutoBugCatchCachedPatrolAvoidsBlockedAndZones) {
    M4TempDir tmp("bug_patrol");
    nav::GridData grid{};
    grid.width = 24;
    grid.height = 18;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int gy = 0; gy < grid.height; ++gy) {
        for (int gx = 0; gx < 3; ++gx) grid.set(gx, gy, nav::GridCellKind::WaterDeep);
    }
    for (int gy = 5; gy <= 9; ++gy) {
        for (int gx = 9; gx <= 13; ++gx) grid.set(gx, gy, nav::GridCellKind::Building);
    }
    for (int gy = 10; gy <= 13; ++gy) {
        for (int gx = 18; gx <= 20; ++gx) grid.set(gx, gy, nav::GridCellKind::CliffHigh);
    }
    grid.set(15, 6, nav::GridCellKind::Trunk);
    grid.set(16, 6, nav::GridCellKind::Trunk);

    nav::UserMapOverrides ov{};
    ov.revision = 1;
    ov.island_id = "synth_bug_isle_05";
    ov.include_zones = {{"bug_meadow", "Meadow", 3.0, 2.0, 18.0, 14.0, {"bug_catch"}}};
    ov.exclude_zones = {{"bug_excl", "Fountain", 5.0, 10.0, 6.0, 5.0, {"bug_catch"}}};

    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    const fs::path idir =
        create_synthetic_island(tmp.path, ov.island_id, grid, "SyntheticBug", calib, &ov);

    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::VisionBundle vb;
    const petit::Image bug_tpl = make_synthetic_yellow_bug_icon();
    vb.yellow_catch.set_bug_template(bug_tpl);

    petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
    draw_player_arrow(map_frame, 4.5 * 32.0, 3.5 * 32.0, 0.0);
    const petit::Image plain_world = make_solid_bgr(1280, 720, 50, 85, 50);
    petit::Image bug_world = make_solid_bgr(1280, 720, 50, 85, 50);
    blit_bgr(bug_world, bug_tpl, 560, 280); // 位于 catch_search (240,100,800,460) 内

    bool ov_bumped = false;
    int world_caps = 0;
    M4ScriptFrames frames([&](int) {
        if (tb.map_open) return map_frame;
        ++world_caps;
        if (world_caps == 2 && !ov_bumped) {
            ov_bumped = true;
            nav::UserMapOverrides ov2 = ov;
            ov2.revision = 2;
            ov2.exclude_zones.push_back({"bug_excl_2", "Bench", 14.0, 11.0, 3.0, 3.0, {"bug_catch"}});
            (void)nav::save_user_overrides(idir / "user_overrides.json", ov2);
        }
        // 先巡逻移动至少 1~2 步，随后呈现合成黄色捕虫标触发停步长按捕获。
        return (tb.joystick_ops >= 2) ? bug_world : plain_world;
    });
    M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
            return {{"地图", {252, 550, 60, 40}, 0.99}};
        }
        return {};
    });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.vision = &vb;
    ctx.debug_root = tmp.path;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    // 5a. 校验 build_patrol_waypoints("bug_catch") 全部落在安全 Walkable 且允许区内。
    {
        nav::NavSession check_nav;
        nav::NavSessionOptions opt{};
        opt.island_id = ov.island_id;
        opt.allow_initial_map_open = false;
        EXPECT_TRUE(check_nav.try_attach(ctx, "bug_catch", opt));
        const auto wps = check_nav.build_patrol_waypoints("bug_catch", 6, 32);
        EXPECT_TRUE(wps.size() >= std::size_t{2});
        for (const auto& wp : wps) {
            EXPECT_EQ(check_nav.grid().cell_kind(wp.gx, wp.gy), nav::GridCellKind::Walkable);
            EXPECT_TRUE(check_nav.is_point_allowed(static_cast<float>(wp.center_x()),
                                                   static_cast<float>(wp.center_y()),
                                                   "bug_catch"));
        }
    }

    // 5b. 端到端 run_auto_bug_catch：巡逻位移 + 热重载 revision=2 + 命中黄标长按 cast_button 0.42s。
    petit::YellowCatchTaskConfig bcfg{};
    bcfg.max_catches = 1;
    bcfg.max_ticks = 10;
    bcfg.auto_eat = false;
    bcfg.use_cached_map = true;
    bcfg.island_id = ov.island_id;
    const auto bres = petit::run_auto_bug_catch(ctx, bcfg);
    EXPECT_TRUE(bres.ok);
    EXPECT_EQ(bres.bugs_caught, 1);
    EXPECT_TRUE(tb.joystick_ops >= 2);
    EXPECT_EQ(tb.phone_clicks, 1);
    EXPECT_EQ(tb.map_close_clicks, 1);
    EXPECT_EQ(guard.active_count(), 0);
    expect_no_keyevent4(logs);

    bool saw_cast_hold = false;
    for (const auto& h : tb.holds) {
        if (h.contact == 0 && h.x == 1136 && h.y == 546 && (h.up_t - h.down_t) >= 0.419) {
            saw_cast_hold = true;
            break;
        }
    }
    EXPECT_TRUE(saw_cast_hold);

    const auto snap = nav::load_minimap_state(idir / "minimap_state.json");
    EXPECT_TRUE(snap.ok());
    EXPECT_EQ(snap.value.status, std::string("idle"));
    EXPECT_EQ(snap.value.revision, std::int64_t{2});
    EXPECT_TRUE(snap.value.targets_done >= 1);
    EXPECT_TRUE(std::hypot(snap.value.player_x - 4.5, snap.value.player_y - 3.5) > 0.25);

    // 5c. 规范化后的 PetitAutoTongs：(i) use_cached_map=false 时必须保持 100% 原位（零开图、零移动、零点击）；
    // (ii) use_cached_map=true 时接入 NavSession("tongs")，遵守 include_zones/exclude_zones 并干净释放触摸。
    tb.reset_counters();
    M4ScriptFrames plain_frames([&](int) { return plain_world; });
    ctx.frames = &plain_frames;
    petit::YellowCatchTaskConfig tcfg_off{};
    tcfg_off.max_ticks = 4;
    tcfg_off.auto_eat = false;
    tcfg_off.use_cached_map = false;
    tcfg_off.island_id = ov.island_id;
    const auto tres_off = petit::run_auto_tongs(ctx, tcfg_off);
    EXPECT_TRUE(tres_off.ok);
    EXPECT_EQ(tres_off.tongs_caught, 0);
    EXPECT_TRUE(tb.ops.empty());
    EXPECT_EQ(guard.active_count(), 0);

    // 写入 revision=3 含 tongs 专属允许/禁止区的 user_overrides.json，校验 NavSession("tongs") 区域约束与巡逻接线。
    {
        nav::UserMapOverrides ov3 = ov;
        ov3.revision = 3;
        ov3.include_zones.push_back({"tongs_shore", "Shore", 3.0, 2.0, 6.0, 12.0, {"tongs"}});
        ov3.exclude_zones.push_back({"tongs_excl", "Reef", 3.0, 8.0, 4.0, 4.0, {"tongs"}});
        EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov3).ok());

        nav::NavSession tongs_nav;
        nav::NavSessionOptions topt{};
        topt.island_id = ov.island_id;
        topt.allow_initial_map_open = false;
        EXPECT_TRUE(tongs_nav.try_attach(ctx, "tongs", topt));
        EXPECT_EQ(tongs_nav.profile(), nav::NavTaskProfile::TongsCatch);
        const auto twps = tongs_nav.build_patrol_waypoints("tongs", 3, 32);
        EXPECT_TRUE(twps.size() >= std::size_t{2});
        for (const auto& wp : twps) {
            EXPECT_EQ(tongs_nav.grid().cell_kind(wp.gx, wp.gy), nav::GridCellKind::Walkable);
            EXPECT_TRUE(tongs_nav.is_point_allowed(static_cast<float>(wp.center_x()),
                                                   static_cast<float>(wp.center_y()),
                                                   "tongs"));
        }
        EXPECT_FALSE(tongs_nav.is_point_allowed(3.5f, 9.5f, "tongs"));
        EXPECT_FALSE(tongs_nav.is_point_allowed(15.5f, 5.5f, "tongs"));
    }

    tb.reset_counters();
    M4ScriptFrames tongs_frames([&](int) { return tb.map_open ? map_frame : plain_world; });
    ctx.frames = &tongs_frames;
    petit::YellowCatchTaskConfig tcfg_on{};
    tcfg_on.max_ticks = 4;
    tcfg_on.auto_eat = false;
    tcfg_on.use_cached_map = true;
    tcfg_on.island_id = ov.island_id;
    const auto tres_on = petit::run_auto_tongs(ctx, tcfg_on);
    EXPECT_TRUE(tres_on.ok);
    EXPECT_EQ(tres_on.tongs_caught, 0);
    EXPECT_EQ(tb.phone_clicks, 1);
    EXPECT_EQ(tb.map_close_clicks, 1);
    EXPECT_TRUE(tb.joystick_ops >= 1);
    EXPECT_EQ(guard.active_count(), 0);
    expect_no_keyevent4(logs);

    const auto tongs_snap = nav::load_minimap_state(idir / "minimap_state.json");
    EXPECT_TRUE(tongs_snap.ok());
    EXPECT_EQ(tongs_snap.value.status, std::string("idle"));
    EXPECT_EQ(tongs_snap.value.revision, std::int64_t{3});
}

// 6. NPC 聊天不透明 FNV-1a 会话锚点预接近 + 锚点刷新 + 严格零 PII（日志 / METRIC / minimap_state.json）。
PETIT_TEST(M4NpcChatAnchorPreApproachAndZeroPii) {
    SessionAnchorCleanup anchor_guard;
    M4TempDir tmp("npc_pii");

    const std::string kSentinelNpc = "SyntheticNpcSentinel999";
    const std::string kSentinelIslandRaw = "SyntheticRawIslandName777";
    const std::string kSentinelIslandCn = "合成隐私岛哨兵九九九";
    const std::string kSentinelPlayer = "SyntheticPlayerSentinel888";
    const std::string island_id = nav::make_island_id(kSentinelIslandCn, "a1b2c3d4e5f6");
    EXPECT_TRUE(island_id.find(kSentinelIslandCn) == std::string::npos);

    nav::GridData grid{};
    grid.width = 20;
    grid.height = 16;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    calib.self_player_name = kSentinelPlayer;
    const fs::path idir =
        create_synthetic_island(tmp.path, island_id, grid, kSentinelIslandRaw, calib);

    const std::uint64_t target_key = nav::hash_target_key_fnv1a(kSentinelNpc);
    EXPECT_TRUE(target_key != 0ULL);
    nav::remember_session_anchor(island_id, target_key, nav::TileCoord{12, 8});

    M4FakeClock clk;
    M4MockTouch tb(&clk);
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);

    // 玩家起点位于 (4.5, 8.5)，目标会话锚点位于 (12, 8)（东侧 +7.5 格）。
    petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
    draw_player_arrow(map_frame, 4.5 * 32.0, 8.5 * 32.0, 90.0);
    const petit::Image world_frame = make_solid_bgr(1280, 720, 50, 95, 55);
    petit::Image dlg_frame = make_solid_bgr(1280, 720, 30, 30, 30);
    dlg_frame.fill_rect_bgr({360, 535, 560, 145}, 215, 242, 248);
    dlg_frame.fill_rect_bgr({410, 575, 180, 18}, 42, 48, 56);

    int dlg_stage = 0; // 0=大世界, 1=主菜单(找你聊天), 2=回复胶囊, 3=回到主菜单(完成1轮)
    tb.on_click = [&](int x, int y) {
        if (tb.map_open) return;
        if (dlg_stage == 0 && x >= 700 && x <= 900 && y >= 380 && y <= 450) {
            dlg_stage = 1;
        } else if (dlg_stage == 1 && x >= 850 && y >= 220 && y <= 270) {
            dlg_stage = 2;
        } else if (dlg_stage == 2 && x >= 850 && y >= 200 && y <= 260) {
            dlg_stage = 3;
        }
    };

    M4ScriptFrames frames([&](int) {
        if (tb.map_open) return map_frame;
        return (dlg_stage > 0) ? dlg_frame : world_frame;
    });
    M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (tb.map_open) {
            if (rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            if (roi.y < 100 && roi.x < 400) {
                return {{kSentinelIslandRaw, {40, 24, 180, 30}, 0.99}};
            }
            return {{kSentinelPlayer, roi, 0.99}};
        }
        if (dlg_stage == 0 && tb.joystick_ops >= 2 && roi == mapper.roi("pickup_prompt")) {
            return {{kSentinelNpc, {760, 405, 120, 30}, 0.99}};
        }
        if (dlg_stage > 0 && roi.y >= 480 && roi.h <= 60) {
            return {{kSentinelNpc, {350, 495, 160, 30}, 0.99}};
        }
        if (roi == mapper.roi("dialogue_choice")) {
            if (dlg_stage == 1 || dlg_stage >= 3) {
                return {{"找你聊天", {900, 240, 120, 30}, 0.99},
                        {"再见", {900, 300, 80, 30}, 0.99}};
            }
            if (dlg_stage == 2) {
                return {{"今天天气真好", {900, 220, 160, 30}, 0.99}};
            }
        }
        return {};
    });
    std::vector<std::string> logs;

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.debug_root = tmp.path;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    petit::NpcChatConfig cfg{};
    cfg.target_name = kSentinelNpc;
    cfg.rounds = 1;
    cfg.nav_mode = "auto";
    cfg.use_cached_map = true;
    cfg.island_id = island_id;

    const auto res = petit::run_npc_chat(ctx, cfg);
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(res.rounds_completed, 1);
    EXPECT_EQ(res.nav_attempts, 0); // 预接近直接抵达交互胶囊，无需回退信标寻路
    EXPECT_TRUE(tb.joystick_ops >= 2);
    EXPECT_EQ(guard.active_count(), 0);

    // 验证会话锚点已用不透明 FNV-1a 键更新为预接近后的新瓦片坐标。
    const auto updated_anchor = nav::lookup_session_anchor(island_id, target_key);
    EXPECT_TRUE(updated_anchor.has_value());
    EXPECT_TRUE(updated_anchor->gx > 4);

    auto assert_no_raw_pii = [&](std::string_view text, bool forbid_island_id) {
        EXPECT_TRUE(text.find(kSentinelNpc) == std::string_view::npos);
        EXPECT_TRUE(text.find(kSentinelIslandRaw) == std::string_view::npos);
        EXPECT_TRUE(text.find(kSentinelIslandCn) == std::string_view::npos);
        EXPECT_TRUE(text.find(kSentinelPlayer) == std::string_view::npos);
        if (forbid_island_id) {
            EXPECT_TRUE(text.find(island_id) == std::string_view::npos);
        }
    };

    // 先校验 run_npc_chat 退出后落盘的 minimap_state.json（避免被后续 metric_nav 覆盖）。
    const fs::path state_path = idir / "minimap_state.json";
    const std::string npc_state_raw = read_file_text(state_path);
    EXPECT_FALSE(npc_state_raw.empty());
    const auto npc_snap = nav::load_minimap_state(state_path);
    EXPECT_TRUE(npc_snap.ok());
    EXPECT_EQ(npc_snap.value.status, std::string("idle"));
    EXPECT_TRUE(npc_snap.value.targets_done >= 1);
    EXPECT_TRUE(npc_snap.value.player_x > 5.0);
    assert_no_raw_pii(npc_state_raw, /*forbid_island_id=*/false);

    // 再触发一次 NavSession::maybe_reprobe 产生 @@PETIT:METRIC@@ 行并纳入零 PII 审查。
    {
        nav::NavSession metric_nav;
        nav::NavSessionOptions mopt{};
        mopt.island_id = island_id;
        mopt.allow_initial_map_open = false;
        mopt.min_reprobe_interval_s = 0.0;
        EXPECT_TRUE(metric_nav.try_attach(ctx, "npc_chat", mopt));
        EXPECT_TRUE(metric_nav.maybe_reprobe(ctx, /*stalled=*/true, /*target_missing=*/false, /*force=*/true));
        metric_nav.publish_state("idle", std::nullopt, {}, true);
    }

    const std::string state_raw = read_file_text(state_path);
    EXPECT_FALSE(state_raw.empty());
    const auto snap = nav::load_minimap_state(state_path);
    EXPECT_TRUE(snap.ok());
    EXPECT_EQ(snap.value.status, std::string("idle"));

    bool saw_metric = false;
    for (const auto& line : logs) {
        assert_no_raw_pii(line, /*forbid_island_id=*/true);
        if (line.rfind("@@PETIT:METRIC@@ ", 0) == 0) {
            const auto jp = petit::parse_json(line.substr(17));
            EXPECT_TRUE(jp.ok() && jp.value.is_object());
            const auto* id_val = jp.value.find("island_id");
            EXPECT_TRUE(id_val != nullptr && id_val->is_string());
            EXPECT_TRUE(id_val->as_string().rfind("isle_", 0) == 0);
            saw_metric = true;
        }
    }
    EXPECT_TRUE(saw_metric);
    assert_no_raw_pii(state_raw, /*forbid_island_id=*/false);
    expect_no_keyevent4(logs);

    // 6b. target_name 为空时拦截自由输入弹窗也绝不回显原始 OCR 选项文本（Low #2 回归）。
    {
        const std::string kSentinelReply = "SyntheticReplyPill666";
        std::vector<std::string> modal_logs;
        int step = 0; // 0=主菜单, 1=含哨兵文本的回复, 2=自由输入弹窗, 3=回主菜单完成
        M4MockTouch mtb(&clk);
        mtb.on_click = [&](int, int) { ++step; };
        petit::TouchGuard mguard(mtb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::Image modal_frame = make_solid_bgr(1280, 720, 30, 30, 30);
        modal_frame.fill_rect_bgr({410, 220, 460, 210}, 190, 225, 240);
        M4ScriptFrames mframes([&](int) { return (step == 2) ? modal_frame : dlg_frame; });
        M4ScriptOcr mocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (step == 2 && roi.y >= 445 && roi.h <= 90) {
                return {{"取消", {460, 480, 80, 32}, 0.99}};
            }
            if (roi == mapper.roi("dialogue_choice")) {
                if (step == 0 || step >= 3) {
                    return {{"找你聊天", {900, 240, 120, 30}, 0.99},
                            {"再见", {900, 300, 80, 30}, 0.99}};
                }
                if (step == 1) {
                    return {{kSentinelReply, {900, 220, 180, 30}, 0.99}};
                }
            }
            return {};
        });
        petit::TaskContext mctx{};
        mctx.frames = &mframes;
        mctx.touch = &mguard;
        mctx.ocr = &mocr;
        mctx.clock = &clk;
        mctx.mapper = &mapper;
        mctx.log = [&](std::string_view m) { modal_logs.emplace_back(m); };

        petit::NpcChatConfig mcfg{};
        mcfg.target_name.clear();
        mcfg.rounds = 1;
        mcfg.nav_mode = "nearby_only";
        mcfg.use_cached_map = false;
        const auto mres = petit::run_npc_chat(mctx, mcfg);
        EXPECT_TRUE(mres.ok);
        EXPECT_EQ(mres.text_modals_cancelled, 1);
        for (const auto& l : modal_logs) {
            EXPECT_TRUE(l.find(kSentinelReply) == std::string::npos);
        }
    }
}

// 7. Accessibility 单指模式下连续 walk_forward（260ms swipe）必须更新位姿、触发区域护栏并写入非陈旧 NPC 锚点。
PETIT_TEST(M4AccessibilityWalkUpdatesPoseAndZoneGuard) {
    SessionAnchorCleanup anchor_guard;
    M4TempDir tmp("a11y_walk");
    nav::GridData grid{};
    grid.width = 20;
    grid.height = 16;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int gy = 0; gy < grid.height; ++gy) {
        grid.set(0, gy, nav::GridCellKind::WaterDeep);
        grid.set(1, gy, nav::GridCellKind::WaterDeep);
    }
    nav::UserMapOverrides ov{};
    ov.revision = 1;
    ov.island_id = "synth_a11y_isle_07";
    ov.include_zones = {
        {"z_fish", "SouthFish", 0.0, 9.0, 20.0, 7.0, {"coastal_fishing"}},
        {"z_pick", "SouthPick", 0.0, 9.0, 20.0, 7.0, {"coastal_pickup"}},
    };
    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    const fs::path idir =
        create_synthetic_island(tmp.path, ov.island_id, grid, "SyntheticA11y", calib, &ov);
    const fs::path state_path = idir / "minimap_state.json";

    const petit::Image land_frame = make_solid_bgr(1280, 720, 45, 165, 55);
    petit::CoordMapper mapper(1280, 720);
    std::vector<std::string> logs;

    // 7a. run_coastal_fishing：从 (10.5, 10.5) 朝北 walk_forward 越过 y=9.0 边界并触发区域护栏向西回岸。
    {
        M4FakeClock clk;
        M4MockTouch tb(&clk);
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
        draw_player_arrow(map_frame, 10.5 * 32.0, 10.5 * 32.0, 0.0);
        double min_y_seen = 10.5;
        int caps = 0;
        M4ScriptFrames frames([&](int) {
            ++caps;
            if (!tb.map_open && fs::exists(state_path)) {
                if (const auto s = nav::load_minimap_state(state_path); s.ok()) {
                    min_y_seen = std::min(min_y_seen, s.value.player_y);
                }
            }
            return tb.map_open ? map_frame : land_frame;
        });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;
        ctx.is_stopping = [&]() { return caps >= 120; };
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::PatrolFishingConfig fcfg{};
        fcfg.patrol_minutes = 0.08; // 4.8s
        fcfg.patrol_mode = "one_way";
        fcfg.auto_eat = false;
        fcfg.use_onnx = false;
        fcfg.use_cached_map = true;
        fcfg.island_id = ov.island_id;
        const auto fr = petit::run_coastal_fishing(ctx, fcfg);
        EXPECT_TRUE(fr.ok);
        EXPECT_TRUE(tb.max_contact_seen <= 0);
        EXPECT_EQ(guard.active_count(), 0);
        const auto snap = nav::load_minimap_state(state_path);
        EXPECT_TRUE(snap.ok());
        EXPECT_EQ(snap.value.status, std::string("idle"));
        EXPECT_TRUE(min_y_seen < 10.0);
        EXPECT_TRUE(snap.value.player_x < 10.0);
    }

    // 7b. run_coastal_pickup：同样在 Accessibility 单指下推进位姿并触发区域护栏回岸。
    {
        M4FakeClock clk;
        M4MockTouch tb(&clk);
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
        draw_player_arrow(map_frame, 10.5 * 32.0, 10.5 * 32.0, 0.0);
        double min_y_seen = 10.5;
        int caps = 0;
        M4ScriptFrames frames([&](int) {
            ++caps;
            if (!tb.map_open && fs::exists(state_path)) {
                if (const auto s = nav::load_minimap_state(state_path); s.ok()) {
                    min_y_seen = std::min(min_y_seen, s.value.player_y);
                }
            }
            return tb.map_open ? map_frame : land_frame;
        });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;
        ctx.is_stopping = [&]() { return caps >= 120; };
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::CoastalPickupConfig pcfg{};
        pcfg.patrol_minutes = 0.08;
        pcfg.max_cycles = 1;
        pcfg.patrol_mode = "one_way";
        pcfg.auto_eat = false;
        pcfg.enable_tongs = false;
        pcfg.use_cached_map = true;
        pcfg.island_id = ov.island_id;
        const auto pr = petit::run_coastal_pickup(ctx, pcfg);
        EXPECT_TRUE(pr.ok);
        EXPECT_TRUE(tb.max_contact_seen <= 0);
        EXPECT_EQ(guard.active_count(), 0);
        const auto snap = nav::load_minimap_state(state_path);
        EXPECT_TRUE(snap.ok());
        EXPECT_EQ(snap.value.status, std::string("idle"));
        EXPECT_TRUE(min_y_seen < 10.0);
        EXPECT_TRUE(snap.value.player_x < 10.0);
    }

    // 7c. run_npc_chat -> run_auto_navigate_with_nav：无初始锚点、无建筑，Accessibility 跟随居中信标前进后保存非陈旧锚点。
    {
        const std::string kNpc = "SyntheticA11yNpc707";
        const std::uint64_t key = nav::hash_target_key_fnv1a(kNpc);
        M4FakeClock clk;
        M4MockTouch tb(&clk);
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::VisionBundle vb;
        const petit::Image beacon_tpl = make_synthetic_beacon_icon();
        vb.beacon.set_template(beacon_tpl);

        petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
        draw_player_arrow(map_frame, 10.5 * 32.0, 12.5 * 32.0, 0.0);
        petit::Image beacon_world = make_solid_bgr(1280, 720, 50, 95, 55);
        blit_bgr(beacon_world, beacon_tpl, 622, 260); // 水平居中 x=640，触发连续 walk_forward
        petit::Image dlg_frame = make_solid_bgr(1280, 720, 30, 30, 30);
        dlg_frame.fill_rect_bgr({360, 535, 560, 145}, 215, 242, 248);
        dlg_frame.fill_rect_bgr({410, 575, 180, 18}, 42, 48, 56);

        int dlg_stage = 0;
        tb.on_click = [&](int x, int y) {
            if (tb.map_open) return;
            if (dlg_stage == 0 && x >= 700 && x <= 900 && y >= 380 && y <= 450) dlg_stage = 1;
            else if (dlg_stage == 1 && x >= 850 && y >= 220 && y <= 270) dlg_stage = 2;
            else if (dlg_stage == 2 && x >= 850 && y >= 200 && y <= 260) dlg_stage = 3;
        };
        int caps = 0;
        M4ScriptFrames frames([&](int) {
            ++caps;
            if (tb.map_open) return map_frame;
            return (dlg_stage > 0) ? dlg_frame : beacon_world;
        });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            if (!tb.map_open && dlg_stage == 0 && tb.joystick_ops >= 3 &&
                roi == mapper.roi("pickup_prompt")) {
                return {{kNpc, {760, 405, 120, 30}, 0.99}};
            }
            if (dlg_stage > 0 && roi.y >= 480 && roi.h <= 60) {
                return {{kNpc, {350, 495, 160, 30}, 0.99}};
            }
            if (roi == mapper.roi("dialogue_choice")) {
                if (dlg_stage == 1 || dlg_stage >= 3) {
                    return {{"找你聊天", {900, 240, 120, 30}, 0.99},
                            {"再见", {900, 300, 80, 30}, 0.99}};
                }
                if (dlg_stage == 2) {
                    return {{"今天天气真好", {900, 220, 160, 30}, 0.99}};
                }
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.vision = &vb;
        ctx.debug_root = tmp.path;
        ctx.is_stopping = [&]() { return caps >= 120; };
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::NpcChatConfig ncfg{};
        ncfg.target_name = kNpc;
        ncfg.rounds = 1;
        ncfg.nav_mode = "auto";
        ncfg.nav_timeout_s = 15.0;
        ncfg.use_cached_map = true;
        ncfg.island_id = ov.island_id;
        const auto nr = petit::run_npc_chat(ctx, ncfg);
        EXPECT_TRUE(nr.ok);
        EXPECT_EQ(nr.rounds_completed, 1);
        EXPECT_EQ(nr.nav_attempts, 1);
        EXPECT_TRUE(tb.joystick_ops >= 3);
        EXPECT_TRUE(tb.max_contact_seen <= 0);
        EXPECT_EQ(guard.active_count(), 0);

        const auto saved = nav::lookup_session_anchor(ov.island_id, key);
        EXPECT_TRUE(saved.has_value());
        EXPECT_TRUE(saved->gy < 12); // 非陈旧起点 (10, 12)，已随北向单指步进更新
        for (const auto& l : logs) {
            EXPECT_TRUE(l.find(kNpc) == std::string::npos);
        }
    }

    expect_no_keyevent4(logs);
}

// 8. 零标定偏航回退 + 同拍转向步进不重复累加 VO 偏航 + open_mobile_map 中途停止清理浮层 + 捕虫 10 拍卡死跳过路点。
PETIT_TEST(M4SameTickSteerYawNoDoubleCountAndZeroCalib) {
    M4TempDir tmp("yaw_stop_stall");
    nav::GridData grid{};
    grid.width = 24;
    grid.height = 18;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));

    petit::CoordMapper mapper(1280, 720);
    std::vector<std::string> logs;

    // 8a. calib.deg_per_camera_px == 0.0 时，record_yaw_delta 与 record_motion 均按 0.25°/px 回退生效。
    {
        nav::CalibrationData zero_calib{};
        zero_calib.deg_per_camera_px = 0.0;
        const std::string zid = "synth_zero_calib_08";
        (void)create_synthetic_island(tmp.path, zid, grid, "SyntheticZeroCalib", zero_calib);

        M4FakeClock clk;
        petit::TaskContext ctx{};
        ctx.clock = &clk;
        ctx.debug_root = tmp.path;
        nav::NavSession nav;
        nav::NavSessionOptions opt{};
        opt.island_id = zid;
        opt.allow_initial_map_open = false;
        EXPECT_TRUE(nav.try_attach(ctx, "coastal_fishing", opt));
        EXPECT_NEAR(nav.pose().yaw_deg, 0.0, 1e-6);

        (void)nav.record_yaw_delta(30.0f);
        EXPECT_NEAR(nav.pose().yaw_deg, 30.0, 1e-3);

        const petit::Image empty_img;
        (void)nav.record_motion(empty_img, empty_img, nav::MotionCommand{0.0, false, false, 0.0, 0.0, 40.0});
        EXPECT_NEAR(nav.pose().yaw_deg, 40.0, 1e-3);
    }

    // 8b. 同拍转向 + 前进通过 camera_dx_px 融合 VO 旋转，不重复累加（对比 1.0x vs 1.425x），并端到端核验 run_auto_navigate_with_nav。
    const petit::Image tex_ref = make_textured_world_bgr(1280, 720);
    {
        nav::CalibrationData cal{};
        cal.deg_per_camera_px = 0.25;
        cal.v_walk = 3.2;
        cal.arrow_foot_offset_px = 0.0;
        const std::string yid = "synth_yaw_fuse_08";
        (void)create_synthetic_island(tmp.path, yid, grid, "SyntheticYawFuse", cal);

        M4FakeClock clk;
        petit::TaskContext ctx{};
        ctx.clock = &clk;
        ctx.debug_root = tmp.path;
        nav::NavSession nav_fused;
        nav::NavSessionOptions opt{};
        opt.island_id = yid;
        opt.allow_initial_map_open = false;
        EXPECT_TRUE(nav_fused.try_attach(ctx, "npc_chat", opt));

        // 镜头顺时针转 +2.4° (camera_dx_px = 9.6) 对应画面内容逆时针转 -2.4°。
        const petit::Image tex_rot = nav::warp_perspective_bgr(
            tex_ref.view(), make_rotation_about_px(640.0, 360.0, -2.4), 1280, 720, {115.0f, 120.0f, 115.0f});
        const nav::Pose2D p_fused = nav_fused.record_motion(
            tex_ref, tex_rot, nav::MotionCommand{0.2, true, false, 0.0, 1.0, 9.6});
        EXPECT_TRUE(p_fused.w_vo > 0.25);
        EXPECT_NEAR(p_fused.yaw_deg, 2.4, 0.45);

        // 端到端 run_auto_navigate_with_nav：err_x=+74px ∈ (34, 95] 触发同拍 walk_forward + drag_camera(≈+25px)，
        // 验证最终偏航贴近 1.0x 而非 1.425x 双重计数。
        nav::CalibrationData small_cal{};
        small_cal.deg_per_camera_px = 0.09; // ~25px 拖拽对应 ~2.26° 旋转，稳落 VO 搜索半径内
        small_cal.v_walk = 3.2;
        small_cal.arrow_foot_offset_px = 0.0;
        const std::string eid = "synth_yaw_e2e_08";
        (void)create_synthetic_island(tmp.path, eid, grid, "SyntheticYawE2E", small_cal);

        M4MockTouch tb(&clk);
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::VisionBundle vb;
        const petit::Image beacon_tpl = make_synthetic_beacon_icon();
        vb.beacon.set_template(beacon_tpl);
        int world_idx = 0;
        M4ScriptFrames frames([&](int) {
            ++world_idx;
            const double screen_rot = std::clamp(-tb.cam_drag_dx_total * small_cal.deg_per_camera_px, -2.8, 2.8);
            petit::Image img = (std::abs(screen_rot) > 0.05)
                                   ? nav::warp_perspective_bgr(
                                         tex_ref.view(),
                                         make_rotation_about_px(640.0, 360.0, screen_rot),
                                         1280, 720, {115.0f, 120.0f, 115.0f})
                                   : tex_ref.clone();
            // 第 1 帧放置右偏信标 (696+18=714, err_x=+74px <= 95px)，同拍触发 walk_forward + drag_camera；后续居中。
            blit_bgr(img, beacon_tpl, (world_idx == 1) ? 696 : 622, 270);
            return img;
        });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (world_idx >= 3 && roi == mapper.roi("pickup_prompt")) {
                return {{"SyntheticYawTarget", {760, 405, 140, 30}, 0.99}};
            }
            return {};
        });
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.mapper = &mapper;
        ctx.vision = &vb;
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        nav::NavSession nav_e2e;
        opt.island_id = eid;
        EXPECT_TRUE(nav_e2e.try_attach(ctx, "npc_chat", opt));
        petit::AutoNavigateConfig acfg{};
        acfg.target_name = "SyntheticYawTarget";
        acfg.timeout_s = 15.0;
        const auto ares = petit::run_auto_navigate_with_nav(ctx, acfg, &nav_e2e);
        EXPECT_TRUE(ares.ok);
        EXPECT_TRUE(ares.arrived);
        EXPECT_TRUE(tb.joystick_ops >= 2);
        EXPECT_TRUE(tb.cam_drag_dx_total >= 15.0 && tb.cam_drag_dx_total <= 40.0);
        const double expected_yaw = tb.cam_drag_dx_total * small_cal.deg_per_camera_px;
        EXPECT_TRUE(std::abs(nav_e2e.pose().yaw_deg - expected_yaw) <= 0.55);
        EXPECT_EQ(guard.active_count(), 0);
    }

    // 8c. open_mobile_map 在点击地图 App 后 / 点击手机钮后的 stop 窗口内必须主动关闭浮层（零 keyevent 4）。
    {
        // 点击地图图标后进入 2.0s 等待期间触发 stop -> 必须点右上角 X (1212, 46) 关闭地图。
        M4FakeClock clk;
        M4MockTouch tb(&clk);
        bool stop_now = false;
        tb.on_click = [&](int x, int y) {
            if (M4MockTouch::near_pt(x, y, 282, 570)) stop_now = true;
        };
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        const petit::Image blank = make_solid_bgr(1280, 720, 220, 220, 220);
        M4ScriptFrames frames([&](int) { return blank; });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.is_stopping = [&]() { return stop_now; };
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        EXPECT_FALSE(nav::open_mobile_map(ctx));
        EXPECT_EQ(tb.phone_clicks, 1);
        EXPECT_EQ(tb.map_app_clicks, 1);
        EXPECT_TRUE(tb.map_close_clicks >= 1);
        EXPECT_FALSE(tb.map_open);
        EXPECT_TRUE(tb.max_contact_seen <= 0);
    }
    {
        // 刚点击手机按钮 (62, 34) 即触发 stop -> 必须关闭手机菜单 (80, 69)，不点击地图图标。
        M4FakeClock clk;
        M4MockTouch tb(&clk);
        bool stop_now = false;
        tb.on_click = [&](int x, int y) {
            if (M4MockTouch::near_pt(x, y, 62, 34)) stop_now = true;
        };
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        const petit::Image blank = make_solid_bgr(1280, 720, 220, 220, 220);
        M4ScriptFrames frames([&](int) { return blank; });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"友呼", {200, 200, 60, 40}, 0.99}};
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.is_stopping = [&]() { return stop_now; };
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        EXPECT_FALSE(nav::open_mobile_map(ctx));
        EXPECT_EQ(tb.phone_clicks, 1);
        EXPECT_EQ(tb.map_app_clicks, 0);
        EXPECT_TRUE(tb.phone_close_clicks >= 1);
        EXPECT_TRUE(tb.max_contact_seen <= 0);
    }

    // 8d. PetitAutoBugCatch：静态高纹理帧模拟未建图动态障碍卡死，纠偏冷却期内连续 10 拍后自动切换下一路点。
    {
        nav::CalibrationData cal{};
        cal.arrow_foot_offset_px = 0.0;
        cal.v_walk = 3.2;
        cal.deg_per_camera_px = 0.25;
        const std::string bid = "synth_bug_stall_08";
        const fs::path idir = create_synthetic_island(tmp.path, bid, grid, "SyntheticBugStall", cal);
        const fs::path state_path = idir / "minimap_state.json";

        M4FakeClock clk;
        M4MockTouch tb(&clk);
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::VisionBundle vb; // 不加载模板，纯测巡逻卡死跳点
        petit::Image map_frame = make_solid_bgr(1280, 720, 240, 240, 240);
        draw_player_arrow(map_frame, 18.5 * 32.0, 14.5 * 32.0, 0.0);

        std::vector<std::string> target_order;
        int world_steps = 0;
        int switch_step = -1;
        M4ScriptFrames frames([&](int) {
            if (tb.map_open) return map_frame;
            if (fs::exists(state_path)) {
                if (const auto s = nav::load_minimap_state(state_path);
                    s.ok() && !s.value.target_id.empty()) {
                    if (target_order.empty() || target_order.back() != s.value.target_id) {
                        target_order.push_back(s.value.target_id);
                        if (target_order.size() == std::size_t{2}) switch_step = world_steps;
                    }
                }
            }
            ++world_steps;
            return tex_ref;
        });
        M4ScriptOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (tb.map_open && rects_overlap(roi, mapper.roi("phone_apps"))) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            return {};
        });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.vision = &vb;
        ctx.debug_root = tmp.path;
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::YellowCatchTaskConfig bcfg{};
        bcfg.max_catches = 0;
        bcfg.max_ticks = 16;
        bcfg.auto_eat = false;
        bcfg.use_cached_map = true;
        bcfg.island_id = bid;
        const auto bres = petit::run_auto_bug_catch(ctx, bcfg);
        EXPECT_TRUE(bres.ok);
        EXPECT_EQ(tb.phone_clicks, 1); // 全程仍在 12s 纠偏冷却期内
        EXPECT_TRUE(target_order.size() >= std::size_t{2});
        EXPECT_TRUE(switch_step >= 18); // 每拍 2 次截屏，确保满 10 拍卡死前未误切路点
        EXPECT_EQ(guard.active_count(), 0);

        const auto snap = nav::load_minimap_state(state_path);
        EXPECT_TRUE(snap.ok());
        EXPECT_EQ(snap.value.status, std::string("idle"));
        EXPECT_TRUE(std::hypot(snap.value.player_x - 2.5, snap.value.player_y - 2.5) > 5.0);
    }

    expect_no_keyevent4(logs);
}
