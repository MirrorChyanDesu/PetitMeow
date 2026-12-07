#include "test_framework.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/spherical_stitch.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/nav/woodcutting_vision.hpp"
#include "petit/png_loader.hpp"
#include "petit/tasks.hpp"
#include "petit/touch_guard.hpp"
#include "petit/virtual_joystick.hpp"

namespace fs = std::filesystem;
namespace nav = petit::nav;

namespace {

struct V6PoseTempDir {
    fs::path path;
    explicit V6PoseTempDir(const std::string& tag) {
        static std::atomic<std::uint64_t> g_seq{1};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = g_seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::temp_directory_path() /
               ("petit_v6_pose_" + tag + "_" + std::to_string(stamp) + "_" + std::to_string(seq));
        fs::create_directories(path);
    }
    ~V6PoseTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class V6FakeClock final : public petit::IClock {
public:
    double t = 200.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override {
        if (s > 0.0) t += s;
    }
};

class V6MockTouch final : public petit::ITouchBackend {
public:
    int ops = 0;
    int phone_clicks = 0;
    int map_close_clicks = 0;
    int joystick_ops = 0;
    bool map_open = false;

    static bool near_pt(int x, int y, int tx, int ty, int tol = 8) {
        return std::abs(x - tx) <= tol && std::abs(y - ty) <= tol;
    }
    static bool is_joystick(int x, int y) {
        return std::hypot(static_cast<double>(x - 266), static_cast<double>(y - 523)) <= 135.0;
    }

    bool touch_down(int, int x, int y, int) override {
        ++ops;
        if (!map_open && is_joystick(x, y)) ++joystick_ops;
        return true;
    }
    bool touch_move(int, int x, int y, int) override {
        ++ops;
        if (!map_open && is_joystick(x, y)) ++joystick_ops;
        return true;
    }
    bool touch_up(int) override { ++ops; return true; }
    bool click(int x, int y, int, int) override {
        ++ops;
        if (near_pt(x, y, 62, 34)) {
            ++phone_clicks;
            map_open = true;
        } else if (near_pt(x, y, 1212, 46)) {
            ++map_close_clicks;
            map_open = false;
        }
        return true;
    }
    bool swipe(int x1, int y1, int, int, int, int, int) override {
        ++ops;
        if (!map_open && is_joystick(x1, y1)) ++joystick_ops;
        return true;
    }
};

class V6ScriptFrames final : public petit::IFrameSource {
public:
    explicit V6ScriptFrames(std::function<petit::Image(int)> fn) : fn_(std::move(fn)) {}
    petit::Result<petit::Image> capture() override {
        return petit::Result<petit::Image>::success(fn_(idx_++));
    }

private:
    std::function<petit::Image(int)> fn_;
    int idx_ = 0;
};

class V6ScriptOcr final : public petit::IOcrProvider {
public:
    explicit V6ScriptOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn)
        : fn_(std::move(fn)) {}
    std::vector<petit::OcrHit> recognize(const petit::ImageView&, const petit::Rect& roi) override {
        return fn_ ? fn_(roi) : std::vector<petit::OcrHit>{};
    }

private:
    std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn_;
};

petit::Image make_solid(int w, int h, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    petit::Image img(w, h, petit::PixelFormat::BGR24, 0);
    img.fill_bgr(b, g, r);
    return img;
}

void fill_rect_bgr(petit::Image& img, int x0, int y0, int w, int h,
                   std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    const int rx0 = std::max(0, x0);
    const int ry0 = std::max(0, y0);
    const int rx1 = std::min(img.width(), x0 + w);
    const int ry1 = std::min(img.height(), y0 + h);
    for (int y = ry0; y < ry1; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = rx0; x < rx1; ++x) {
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
    }
}

void draw_orange_arrow(petit::Image& img, double cx, double cy, double yaw_deg = 0.0) {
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
        std::uint8_t* row = img.row(y);
        for (int x = x0; x <= x1; ++x) {
            const nav::Vec2d p{static_cast<double>(x), static_cast<double>(y)};
            const double c0 = cross(v0, v1, p);
            const double c1 = cross(v1, v2, p);
            const double c2 = cross(v2, v0, p);
            if ((c0 >= 0.0 && c1 >= 0.0 && c2 >= 0.0) || (c0 <= 0.0 && c1 <= 0.0 && c2 <= 0.0)) {
                row[x * 3 + 0] = 15;
                row[x * 3 + 1] = 135;
                row[x * 3 + 2] = 250;
            }
        }
    }
}

void draw_outlined_white_badge(petit::Image& img, const petit::Rect& box) {
    fill_rect_bgr(img, box.x - 2, box.y - 2, box.w + 4, box.h + 4, 24, 24, 24);
    for (int x = box.x + 3; x < box.right() - 3; x += 6) {
        fill_rect_bgr(img, x, box.y + 3, 2, std::max(4, box.h - 6), 248, 248, 248);
    }
}

fs::path write_synthetic_island(const fs::path& pi_root,
                                const std::string& island_id,
                                const nav::GridData& grid,
                                const nav::CalibrationData& calib) {
    const auto dir_res = nav::island_dir_path(pi_root, island_id);
    EXPECT_TRUE(dir_res.ok());
    const fs::path idir = dir_res.value;
    fs::create_directories(idir);

    nav::IslandMeta meta{};
    meta.island_id = island_id;
    meta.display_name = "SynthIslandV6";
    meta.tile_size_px = grid.tile_size_px;
    meta.grid_w = grid.width;
    meta.grid_h = grid.height;
    meta.pano_w = static_cast<int>(std::lround(grid.width * grid.tile_size_px));
    meta.pano_h = static_cast<int>(std::lround(grid.height * grid.tile_size_px));
    meta.updated_at = 1770000000;

    EXPECT_TRUE(nav::save_island_meta(idir / "pano_meta.json", meta).ok());
    EXPECT_TRUE(nav::save_grid_bin(idir / "grid.bin", grid, true).ok());
    EXPECT_TRUE(nav::save_calibration(idir / "calibration.json", calib).ok());
    nav::MapObject tree{};
    tree.id = "tree_0001";
    tree.species = "plain";
    tree.x = tree.trunk_x = 6.5;
    tree.y = tree.trunk_y = 6.5;
    EXPECT_TRUE(nav::save_map_objects(idir / "objects.json", {tree}).ok());
    nav::UserMapOverrides ov{};
    ov.island_id = island_id;
    ov.revision = 1;
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());
    return idir;
}

} // namespace

// ============================================================================
// 全画幅玩家定位、VO/位姿、统一 NavSession 返海与夜间 3D 树干
// ============================================================================

PETIT_TEST(V6PlayerLocatorFullScreenOffscreenAndCoastBearing) {
    // 1. 全画幅 1280x720 含南滩 y=520 亮橙三角检测。
    petit::Image map_img = make_solid(1280, 720, 75, 140, 82);
    draw_orange_arrow(map_img, 640.0, 520.0, 45.0);
    draw_orange_arrow(map_img, 320.0, 260.0, -90.0);
    const auto arrows = nav::detect_all_map_player_arrows(map_img.view(), 0.0, true);
    EXPECT_EQ(arrows.size(), std::size_t{2});
    bool saw_south = false;
    bool saw_west = false;
    for (const auto& a : arrows) {
        if (std::hypot(a.centroid_px.x - 640.0, a.centroid_px.y - 520.0) < 6.0) {
            saw_south = true;
            EXPECT_TRUE(std::abs(nav::angle_diff_deg(a.yaw_deg, 45.0)) < 12.0);
        }
        if (std::hypot(a.centroid_px.x - 320.0, a.centroid_px.y - 260.0) < 6.0) {
            saw_west = true;
            EXPECT_TRUE(std::abs(nav::angle_diff_deg(a.yaw_deg, -90.0)) < 12.0);
        }
    }
    EXPECT_TRUE(saw_south);
    EXPECT_TRUE(saw_west);

    // 2. 离屏小箭头：顶边 by=81（▲）与左下 x<54（◀）。
    petit::Image off_img = make_solid(1280, 720, 75, 140, 82);
    const petit::Rect top_name{600, 81, 64, 22};
    draw_outlined_white_badge(off_img, top_name);
    fill_rect_bgr(off_img, 623, 65, 15, 11, 22, 22, 22);
    for (int dy = 0; dy < 5; ++dy) {
        fill_rect_bgr(off_img, 630 - dy, 68 + dy, dy * 2 + 1, 1, 250, 250, 250);
    }
    // 左下 x<54 处 (22, 524) 深描边白色竖三角 ◀ (5x9，紧邻左下标签栏外侧 x<54 放行带) + 内侧浮空白字昵称条。
    fill_rect_bgr(off_img, 19, 517, 11, 15, 22, 22, 22);
    for (int dx = 0; dx < 5; ++dx) {
        fill_rect_bgr(off_img, 22 + dx, 524 - dx, 1, dx * 2 + 1, 250, 250, 250);
    }
    const petit::Rect left_name{34, 516, 44, 16};
    draw_outlined_white_badge(off_img, left_name);

    const nav::FullOcrCallback ocr_cb = [&](const petit::ImageView&, const petit::Rect&) {
        return std::vector<petit::OcrHit>{{"SynthNorth", top_name, 0.96}};
    };
    const auto offs = nav::detect_offscreen_arrows(off_img.view(), ocr_cb, "", "", true);
    bool saw_top_north = false;
    bool saw_bl_west = false;
    for (const auto& h : offs) {
        if (h.direction == nav::OffscreenDirection::North && h.dir_xy.y < -0.9) saw_top_north = true;
        if (h.direction == nav::OffscreenDirection::West && h.dir_xy.x < -0.9 && h.edge_px.x < 54.0) {
            saw_bl_west = true;
        }
    }
    EXPECT_TRUE(saw_top_north);
    EXPECT_TRUE(saw_bl_west);

    // 3. 投影有效区校验与扩扫网格钳位。
    petit::Image pano = make_solid(120, 80, 0, 0, 0);
    fill_rect_bgr(pano, 20, 20, 60, 40, 50, 120, 60);
    EXPECT_TRUE(nav::is_projected_pt_in_valid_pano(pano.view(), {45.0, 35.0}));
    EXPECT_FALSE(nav::is_projected_pt_in_valid_pano(pano.view(), {5.0, 5.0}));
    EXPECT_FALSE(nav::is_projected_pt_in_valid_pano(pano.view(), {-1.0, 35.0}));
    EXPECT_FALSE(nav::is_projected_pt_in_valid_pano(pano.view(), {std::numeric_limits<double>::quiet_NaN(), 35.0}));

    const auto c_lo = nav::clamp_reprobe_grid(1, 1);
    const auto c_hi = nav::clamp_reprobe_grid(15, 12);
    const auto c_ok = nav::clamp_reprobe_grid(5, 4);
    EXPECT_EQ(c_lo.first, 3);
    EXPECT_EQ(c_lo.second, 3);
    EXPECT_EQ(c_hi.first, 8);
    EXPECT_EQ(c_hi.second, 6);
    EXPECT_EQ(c_ok.first, 5);
    EXPECT_EQ(c_ok.second, 4);

    // 4. 外海方位角：内陆南侧有近距蓝色水潭，东侧边沿有重暗角外海 -> 必须忽略内陆潭指向正东 (+90°)。
    petit::Image coast_map = make_solid(1280, 720, 75, 145, 85);
    fill_rect_bgr(coast_map, 580, 330, 120, 90, 220, 110, 25);  // 更近但未触边的内陆水潭
    fill_rect_bgr(coast_map, 1080, 30, 200, 485, 42, 24, 10);   // 东侧触边重暗角深海
    const auto bearing = nav::find_nearest_map_coast_bearing(coast_map.view(), {640.0, 270.0});
    EXPECT_TRUE(bearing.has_value());
    EXPECT_TRUE(std::abs(nav::angle_diff_deg(*bearing, 90.0)) < 15.0);
}

PETIT_TEST(V6StallDetectorPoseInferenceAndSanitizeCalib) {
    // 1. StallDetector 绝不因 !vo.valid、match_failed 或超限跳变误判卡死。
    nav::StallDetector sd(5, 1.2, 0.15, 180.0);
    nav::VoObservation invalid_vo{};
    invalid_vo.valid = false;
    invalid_vo.texture_score = 0.8;
    for (int i = 0; i < 8; ++i) EXPECT_FALSE(sd.update(true, invalid_vo));
    EXPECT_EQ(sd.stuck_count(), 0);

    nav::VoObservation overstep_vo{};
    overstep_vo.valid = true;
    overstep_vo.texture_score = 0.8;
    overstep_vo.dx_px = 240.0;
    for (int i = 0; i < 8; ++i) EXPECT_FALSE(sd.update(true, overstep_vo));
    EXPECT_EQ(sd.stuck_count(), 0);

    nav::VoObservation stuck_vo{};
    stuck_vo.valid = true;
    stuck_vo.texture_score = 0.7;
    stuck_vo.dx_px = 0.2;
    stuck_vo.dy_px = 0.1;
    for (int i = 0; i < 4; ++i) EXPECT_FALSE(sd.update(true, stuck_vo));
    EXPECT_TRUE(sd.update(true, stuck_vo));

    // 2. PoseEstimator2D：!yaw_known 状态下直行后由真实位移反推 W 航向。
    nav::PoseEstimator2D est;
    nav::CalibrationData calib{};
    calib.v_walk = 3.0;
    est.reset(10.0, 10.0, 0.0, 0.25, 25.0, /*yaw_known=*/false);
    const nav::MotionCommand walk_cmd{0.5, true, false, 0.0, 1.0, 0.0};
    (void)est.predict_and_fuse(walk_cmd, nullptr, calib);
    (void)est.predict_and_fuse(walk_cmd, nullptr, calib);
    est.apply_map_anchor(13.0, 10.0, 0.0, 0.15, 3.0, /*yaw_known=*/false);
    EXPECT_TRUE(est.last_yaw_inferred());
    EXPECT_TRUE(est.pose().yaw_known);
    EXPECT_TRUE(std::abs(nav::angle_diff_deg(est.pose().yaw_deg, 90.0)) < 1.0);

    // 3. sanitize_calibration 清洗越界与 NaN 参数。
    nav::CalibrationData bad{};
    bad.v_walk = -3.0;
    bad.v_slow_walk = 99.0;
    bad.v_sprint = std::numeric_limits<double>::quiet_NaN();
    bad.deg_per_camera_px = 4.2;
    nav::sanitize_calibration(bad);
    EXPECT_TRUE(bad.v_walk >= 0.5 && bad.v_walk <= 8.0);
    EXPECT_TRUE(bad.v_slow_walk >= 0.25 && bad.v_slow_walk <= bad.v_walk + 1e-9);
    EXPECT_TRUE(bad.v_sprint >= bad.v_walk - 1e-9 && bad.v_sprint <= 12.0);
    EXPECT_TRUE(bad.deg_per_camera_px >= 0.08 && bad.deg_per_camera_px <= 0.45);
}

PETIT_TEST(V6NavProfilesPatrolWaypointsAndCoastNav) {
    // 1. 全部 10 种 NavTaskProfile 精确映射校验。
    EXPECT_EQ(nav::nav_profile_from_tag("woodcutting"), nav::NavTaskProfile::Woodcutting);
    EXPECT_EQ(nav::nav_profile_from_tag("coastal_fishing"), nav::NavTaskProfile::CoastalFishing);
    EXPECT_EQ(nav::nav_profile_from_tag("river_fishing"), nav::NavTaskProfile::RiverFishing);
    EXPECT_EQ(nav::nav_profile_from_tag("bazaar_fishing"), nav::NavTaskProfile::BazaarFishing);
    EXPECT_EQ(nav::nav_profile_from_tag("coastal_pickup"), nav::NavTaskProfile::CoastalPickup);
    EXPECT_EQ(nav::nav_profile_from_tag("bug_catch"), nav::NavTaskProfile::BugCatch);
    EXPECT_EQ(nav::nav_profile_from_tag("tongs"), nav::NavTaskProfile::TongsCatch);
    EXPECT_EQ(nav::nav_profile_from_tag("npc_chat"), nav::NavTaskProfile::NpcChat);
    EXPECT_EQ(nav::nav_profile_from_tag("navigate_to_coast"), nav::NavTaskProfile::NavigateToCoast);
    EXPECT_EQ(nav::nav_profile_from_tag("auto_navigate"), nav::NavTaskProfile::AutoNavigate);

    // 2. 合成岛屿：西侧外海 (gx<3) + 内陆窄河 (gx=12, gy=4..13, 木桥于 (12,8))。
    V6PoseTempDir tmp("profiles_coast");
    nav::GridData grid{};
    grid.width = 20;
    grid.height = 16;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int gy = 0; gy < grid.height; ++gy) {
        for (int gx = 0; gx < 3; ++gx) grid.set(gx, gy, nav::GridCellKind::WaterDeep);
    }
    for (int gy = 4; gy <= 13; ++gy) grid.set(12, gy, nav::GridCellKind::NarrowRiver);
    grid.set(12, 8, nav::GridCellKind::Bridge);

    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;
    const std::string island_id = "synth_v6_coast_isle";
    (void)write_synthetic_island(tmp.path, island_id, grid, calib);

    V6FakeClock clk;
    V6MockTouch tb;
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);

    // 3. 对比 coastal_fishing / tongs（外海岸环带）vs river_fishing（内陆河岸+木桥优先）。
    {
        V6ScriptFrames dummy_frames([](int) { return make_solid(1280, 720, 60, 120, 65); });
        petit::TaskContext ctx{};
        ctx.frames = &dummy_frames;
        ctx.touch = &guard;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;

        nav::NavSession ns;
        nav::NavSessionOptions opt{};
        opt.island_id = island_id;
        opt.allow_initial_map_open = false;
        EXPECT_TRUE(ns.try_attach(ctx, "coastal_fishing", opt));

        const auto coastal_wps = ns.build_patrol_waypoints("coastal_fishing", 3, 24);
        const auto tongs_wps = ns.build_patrol_waypoints("tongs", 3, 24);
        const auto river_wps = ns.build_patrol_waypoints("river_fishing", 3, 24);
        EXPECT_TRUE(coastal_wps.size() >= std::size_t{2});
        EXPECT_TRUE(tongs_wps.size() >= std::size_t{2});
        EXPECT_TRUE(river_wps.size() >= std::size_t{2});
        for (const auto& wp : coastal_wps) EXPECT_EQ(wp.gx, 3);
        for (const auto& wp : tongs_wps) EXPECT_EQ(wp.gx, 3);
        for (const auto& wp : river_wps) EXPECT_TRUE(wp.gx >= 11 && wp.gx <= 13);
        EXPECT_TRUE(std::hypot(river_wps.front().center_x() - 12.5, river_wps.front().center_y() - 8.5) <= 1.6);
    }

    // 4a. navigate_to_coast_unified：当前画面已在海边 -> 零触摸直接到位。
    {
        const petit::Image beach_frame = make_solid(1280, 720, 215, 115, 25);
        V6ScriptFrames beach_frames([&](int) { return beach_frame; });
        tb.ops = 0;
        petit::TaskContext ctx{};
        ctx.frames = &beach_frames;
        ctx.touch = &guard;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;

        nav::NavSessionOptions opt{};
        opt.use_cached_map = false;
        const auto cres = nav::navigate_to_coast_unified(ctx, opt, 15.0, false);
        EXPECT_TRUE(cres.ok);
        EXPECT_TRUE(cres.arrived);
        EXPECT_EQ(tb.ops, 0);
        EXPECT_EQ(guard.active_count(), 0);
    }

    // 4b. NavSession::navigate_to_coast：内陆开局经缓存岛图外海 A* 抵达岸边。
    {
        petit::Image map_frame = make_solid(1280, 720, 225, 225, 225);
        draw_orange_arrow(map_frame, 6.5 * 32.0, 6.5 * 32.0, 0.0);
        const petit::Image inland_frame = make_solid(1280, 720, 58, 128, 62);
        V6ScriptFrames coast_frames([&](int) { return tb.map_open ? map_frame : inland_frame; });
        V6ScriptOcr ocr([&](const petit::Rect&) -> std::vector<petit::OcrHit> {
            if (tb.map_open) {
                return {{"地图", {252, 550, 60, 40}, 0.99}};
            }
            return {};
        });
        tb.ops = 0;
        tb.phone_clicks = 0;
        tb.map_close_clicks = 0;
        tb.joystick_ops = 0;
        tb.map_open = false;

        petit::TaskContext ctx{};
        ctx.frames = &coast_frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;

        nav::NavSession ns;
        nav::NavSessionOptions opt{};
        opt.use_cached_map = true;
        opt.island_id = island_id;
        EXPECT_TRUE(ns.try_attach(ctx, "navigate_to_coast", opt));
        petit::VirtualJoystick joy(guard, mapper, clk);
        const auto cres = ns.navigate_to_coast(ctx, joy, 25.0, false);
        EXPECT_TRUE(cres.ok);
        EXPECT_TRUE(cres.arrived);
        EXPECT_TRUE(cres.used_cached_map);
        EXPECT_TRUE(tb.joystick_ops >= 1);
        EXPECT_EQ(guard.active_count(), 0);
    }
}

PETIT_TEST(V6NightTreeTrunkAndMapInitConfig) {
    // 1. 昼间向光暖棕树干（满足 H∈[5,26], S∈[20,145], V∈[24,198] 与强垂直边界梯度）。
    petit::Image day_img = make_solid(640, 360, 125, 195, 130);
    for (int y = 75; y < 295; ++y) {
        std::uint8_t* row = day_img.row(y);
        for (int x = 296; x < 344; ++x) {
            const int shade = ((x - 296) % 6 < 3) ? 0 : 12;
            row[x * 3 + 0] = static_cast<std::uint8_t>(56 + shade / 2);
            row[x * 3 + 1] = static_cast<std::uint8_t>(92 + shade);
            row[x * 3 + 2] = static_cast<std::uint8_t>(128 + shade);
        }
    }
    const auto day_hit = nav::detect_3d_tree_trunk(day_img.view());
    EXPECT_TRUE(day_hit.has_value());
    EXPECT_EQ(day_hit->kind, std::string("warm_bark"));
    EXPECT_NEAR(day_hit->cx, 320.0, 12.0);

    // 2. 暗夜低照度背光冷灰/暗树皮（中位亮度低，触发 lum_scale 暗夜自适应阈值）。
    petit::Image night_img = make_solid(640, 360, 86, 82, 74);
    for (int y = 75; y < 295; ++y) {
        std::uint8_t* row = night_img.row(y);
        for (int x = 296; x < 344; ++x) {
            const int grain = ((x - 296) % 6 < 3) ? 0 : 5;
            row[x * 3 + 0] = static_cast<std::uint8_t>(38 + grain);
            row[x * 3 + 1] = static_cast<std::uint8_t>(34 + grain);
            row[x * 3 + 2] = static_cast<std::uint8_t>(28 + grain);
        }
    }
    const auto night_hit = nav::detect_3d_tree_trunk(night_img.view());
    EXPECT_TRUE(night_hit.has_value());
    EXPECT_TRUE(night_hit->kind == "cool_bark" || night_hit->kind == "dark_bark");
    EXPECT_NEAR(night_hit->cx, 320.0, 12.0);

    // 3. IslandMapInitConfig / IslandMapUpdateConfig 默认值与 JSON 覆盖。
    const auto init_def = nav::IslandMapInitConfig::from_json("{}");
    EXPECT_EQ(init_def.sweep_mode, std::string("adaptive_ocean"));
    EXPECT_TRUE(init_def.use_spherical_unwarp);

    const auto init_ovr = nav::IslandMapInitConfig::from_json(
        R"({"sweep_mode":"fixed_grid","use_spherical_unwarp":false,"grid_cols":4,"grid_rows":4})");
    EXPECT_EQ(init_ovr.sweep_mode, std::string("fixed_grid"));
    EXPECT_FALSE(init_ovr.use_spherical_unwarp);
    EXPECT_EQ(init_ovr.grid_cols, 4);

    const auto upd_ovr = nav::IslandMapUpdateConfig::from_json(
        R"({"sweep_mode":"fixed_grid","use_spherical_unwarp":false})");
    EXPECT_EQ(upd_ovr.sweep_mode, std::string("fixed_grid"));
    EXPECT_FALSE(upd_ovr.use_spherical_unwarp);
}

PETIT_TEST(V6RoundedMobileArrowMinEnclosingTriangleYaw) {
    // 1. 模拟实机 1280x720 略圆角东西向橙色三角（顶点略磨圆导致 hull/inscribed > 1.42，
    //    且最长边 e0 > e1 > e2 满足 r_short > r_long），验证最小外接三角与对称边比规则精确恢复 +90° / -90°。
    auto draw_rounded_arrow = [](petit::Image& img, double cx, double cy, double yaw_deg) {
        const double rad = yaw_deg * nav::kDegToRad;
        const double ux = std::sin(rad), uy = -std::cos(rad);
        const double rx = -uy, ry = ux;
        const double x0 = cx + ux * 14.0, y0 = cy + uy * 14.0;
        const double x1 = cx - ux * 10.0 - rx * 8.0, y1 = cy - uy * 10.0 - ry * 8.0;
        const double x2 = cx - ux * 10.0 + rx * 8.0, y2 = cy - uy * 10.0 + ry * 8.0;
        auto cross = [](double px, double py, double ax, double ay, double bx, double by) {
            return (px - bx) * (ay - by) - (ax - bx) * (py - by);
        };
        for (int y = static_cast<int>(cy) - 20; y <= static_cast<int>(cy) + 20; ++y) {
            if (y < 0 || y >= img.height()) continue;
            std::uint8_t* row = img.row(y);
            for (int x = static_cast<int>(cx) - 20; x <= static_cast<int>(cx) + 20; ++x) {
                if (x < 0 || x >= img.width()) continue;
                const double px = x + 0.5, py = y + 0.5;
                // 切去尖端 2.8px 圆角以复现实机锯齿圆角轮廓。
                if (std::hypot(px - x0, py - y0) < 2.8) continue;
                if (std::hypot(px - x1, py - y1) < 2.2) continue;
                if (std::hypot(px - x2, py - y2) < 2.2) continue;
                const double d1 = cross(px, py, x0, y0, x1, y1);
                const double d2 = cross(px, py, x1, y1, x2, y2);
                const double d3 = cross(px, py, x2, y2, x0, y0);
                const bool has_neg = (d1 < 0.0) || (d2 < 0.0) || (d3 < 0.0);
                const bool has_pos = (d1 > 0.0) || (d2 > 0.0) || (d3 > 0.0);
                if (!(has_neg && has_pos)) {
                    row[x * 3 + 0] = 15;
                    row[x * 3 + 1] = 128;
                    row[x * 3 + 2] = 255;
                }
            }
        }
    };

    petit::Image east_img = make_solid(1280, 720, 120, 185, 115);
    draw_rounded_arrow(east_img, 640.0, 320.0, 90.0);
    const auto ehits = nav::detect_all_map_player_arrows(east_img.view());
    EXPECT_EQ(ehits.size(), std::size_t{1});
    EXPECT_TRUE(std::abs(nav::angle_diff_deg(ehits[0].yaw_deg, 90.0)) < 12.0);

    petit::Image west_img = make_solid(1280, 720, 120, 185, 115);
    draw_rounded_arrow(west_img, 640.0, 320.0, -90.0);
    const auto whits = nav::detect_all_map_player_arrows(west_img.view());
    EXPECT_EQ(whits.size(), std::size_t{1});
    EXPECT_TRUE(std::abs(nav::angle_diff_deg(whits[0].yaw_deg, -90.0)) < 12.0);

    // 正方形（min_enc/hull = 2.00）与正圆（1.654）仍被 1.45 门限严格拒绝。
    petit::Image decoys = make_solid(1280, 720, 120, 185, 115);
    fill_rect_bgr(decoys, 400, 260, 20, 20, 15, 128, 255);
    for (int y = 260; y <= 284; ++y) {
        for (int x = 700; x <= 724; ++x) {
            if (std::hypot(x - 712.0, y - 272.0) <= 11.0) {
                std::uint8_t* p = decoys.ptr(x, y);
                p[0] = 15;
                p[1] = 128;
                p[2] = 255;
            }
        }
    }
    EXPECT_TRUE(nav::detect_all_map_player_arrows(decoys.view()).empty());
}

PETIT_TEST(V6MultiTilePanoViewportProjectionAndPannedReprobe) {
    // 1. 构造 2200x1500 多瓦片富纹理全景画布（非周期空间纹理，模拟真实岛屿地貌）。
    auto fill_island_texture = [](petit::Image& img) {
        for (int y = 0; y < img.height(); ++y) {
            std::uint8_t* row = img.row(y);
            for (int x = 0; x < img.width(); ++x) {
                const double fx = static_cast<double>(x);
                const double fy = static_cast<double>(y);
                const double v = 120.0 + 36.0 * std::sin(fx * 0.031 + fy * 0.017) +
                                 28.0 * std::cos(fx * 0.013 - fy * 0.043) +
                                 22.0 * std::sin((fx * fx * 1e-5) + fy * 0.029);
                const double g = std::clamp(v + 32.0, 20.0, 240.0);
                const double r = std::clamp(v - 10.0 + 18.0 * std::sin(fx * 0.007), 20.0, 240.0);
                const double b = std::clamp(v - 18.0 + 16.0 * std::cos(fy * 0.009), 20.0, 240.0);
                row[x * 3 + 0] = static_cast<std::uint8_t>(b);
                row[x * 3 + 1] = static_cast<std::uint8_t>(g);
                row[x * 3 + 2] = static_cast<std::uint8_t>(r);
            }
        }
        // 在画布各象限散布独特非重复地标色块，确保全图配准唯一。
        const struct Landmark { int x, y, w, h; std::uint8_t b, g, r; } lms[] = {
            {320, 240, 74, 46, 205, 165, 60},
            {1180, 260, 62, 58, 70, 210, 150},
            {440, 960, 88, 52, 85, 110, 200},
            {1540, 980, 76, 54, 65, 205, 160},
            {1720, 1140, 68, 48, 195, 145, 75},
            {1380, 820, 56, 66, 95, 140, 210},
        };
        for (const auto& lm : lms) {
            fill_rect_bgr(img, lm.x, lm.y, lm.w, lm.h, lm.b, lm.g, lm.r);
        }
    };

    petit::Image pano(2200, 1500, petit::PixelFormat::BGR24, 0);
    fill_island_texture(pano);

    // 2. 东南平移后视口 reprobe_player_on_map：第 1 帧位于中心无玩家，拖图后第 2 帧位于 (1020, 720) 视口，
    //    屏幕局部坐标 (520, 340) 的玩家脚底必须被精确配准回全景画布 (1540, 1060)！
    constexpr int kPanOx = 1020;
    constexpr int kPanOy = 720;
    petit::Image center_view = petit::Image::from_view(pano.subview({460, 390, 1280, 720}));
    petit::Image se_view = petit::Image::from_view(pano.subview({kPanOx, kPanOy, 1280, 720}));
    draw_orange_arrow(se_view, 520.0, 322.0, 0.0); // yaw=0° -> foot_px ≈ (520, 340)

    nav::IslandMeta meta{};
    meta.island_id = "multi_tile_se_test";
    meta.tile_size_px = 32.0;
    meta.pano_w = pano.width();
    meta.pano_h = pano.height();
    meta.grid_w = pano.width() / 32;
    meta.grid_h = pano.height() / 32;
    meta.use_spherical_unwarp = false;

    V6FakeClock clk;
    V6MockTouch tb;
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
    petit::CoordMapper mapper(1280, 720);
    V6ScriptOcr ocr([&](const petit::Rect&) -> std::vector<petit::OcrHit> {
        if (tb.map_open) {
            return {{"地图", {252, 550, 60, 40}, 0.99}};
        }
        return {};
    });
    int map_captures = 0;
    V6ScriptFrames frames([&](int) {
        // open_mobile_map 占 1 次截屏，随后 inspect_frame 第 1 帧给中心无玩家，拖图后给东南视口。
        const int c = map_captures++;
        return (c <= 1) ? center_view : se_view;
    });
    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clk;
    ctx.mapper = &mapper;

    nav::Pose2D pred{};
    pred.x = static_cast<double>(kPanOx + 520) / 32.0;
    pred.y = static_cast<double>(kPanOy + 340) / 32.0;
    nav::CalibrationData calib{};
    bool opened = false;
    const auto hit = nav::reprobe_player_on_map(ctx, meta, pred, calib, true, 0.0, &opened, pano.view());
    EXPECT_TRUE(opened);
    EXPECT_TRUE(hit.has_value());
    EXPECT_EQ(tb.map_close_clicks, 1);
    EXPECT_NEAR(hit->foot_px.x, static_cast<double>(kPanOx + 520), 6.0);
    EXPECT_NEAR(hit->foot_px.y, static_cast<double>(kPanOy + 340), 6.0);

    // 3. 球面反投影模式（use_spherical_unwarp=true）：验证 project_map_hit_to_pano_px 叠加球面投影 + 视口平移。
    petit::Image raw1280(1280, 720, petit::PixelFormat::BGR24, 0);
    fill_island_texture(raw1280);
    const nav::SphericalUnwarpSpec spec{};
    const nav::SphericalRemapLut lut = nav::build_spherical_remap_lut(1280, 720, spec);
    const petit::Image unwarped = nav::unwarp_spherical_bgr(raw1280.view(), lut);
    constexpr int kSphOx = 480;
    constexpr int kSphOy = 310;
    petit::Image sph_pano(2048, 1200, petit::PixelFormat::BGR24, 0);
    fill_island_texture(sph_pano);
    for (int y = 0; y < unwarped.height(); ++y) {
        const std::uint8_t* sr = unwarped.row(y);
        std::uint8_t* dr = sph_pano.row(kSphOy + y) + static_cast<std::size_t>(kSphOx) * 3u;
        for (int x = 0; x < unwarped.width(); ++x) {
            if (sr[x * 3 + 0] > 4 || sr[x * 3 + 1] > 4 || sr[x * 3 + 2] > 4) {
                dr[x * 3 + 0] = sr[x * 3 + 0];
                dr[x * 3 + 1] = sr[x * 3 + 1];
                dr[x * 3 + 2] = sr[x * 3 + 2];
            }
        }
    }
    petit::Image raw_with_arrow = raw1280.clone();
    draw_orange_arrow(raw_with_arrow, 640.0, 290.0, 0.0);
    const auto screen_hits = nav::detect_all_map_player_arrows(raw_with_arrow.view());
    EXPECT_EQ(screen_hits.size(), std::size_t{1});
    const auto exp_u = nav::project_frame_pt_to_unwarped(
        screen_hits[0].foot_px.x, screen_hits[0].foot_px.y, lut, spec);
    EXPECT_TRUE(exp_u.has_value());

    nav::IslandMeta sph_meta = meta;
    sph_meta.pano_w = sph_pano.width();
    sph_meta.pano_h = sph_pano.height();
    sph_meta.use_spherical_unwarp = true;
    const auto proj = nav::project_map_hit_to_pano_px(
        raw_with_arrow.view(), screen_hits[0], sph_pano.view(), sph_meta);
    EXPECT_TRUE(proj.has_value());
    EXPECT_NEAR(proj->foot_px.x, exp_u->x + kSphOx, 4.0);
    EXPECT_NEAR(proj->foot_px.y, exp_u->y + kSphOy, 4.0);
}

PETIT_TEST(V6PoseAnchorRejectsNonForwardStrafeAndBackoffYawOverwrite) {
    nav::CalibrationData calib{};
    nav::sanitize_calibration(calib);

    // 1. 倒退脱困（move_rel_deg = 180°）后开图纠偏：严禁把正确地图箭头朝向 5° 覆写为 180°！
    {
        nav::PoseEstimator2D pe;
        pe.reset(10.0, 10.0, 0.0, 0.2, 3.0, /*yaw_known=*/true);
        for (int i = 0; i < 6; ++i) {
            nav::MotionCommand cmd{};
            cmd.dt_s = 0.25;
            cmd.moving = true;
            cmd.move_rel_deg = 180.0;
            cmd.move_magnitude = 1.0;
            pe.predict_and_fuse(cmd, nullptr, calib);
        }
        pe.apply_map_anchor(10.0, 12.4, 5.0, 0.15, 3.0, /*yaw_known=*/true);
        EXPECT_FALSE(pe.last_yaw_inferred());
        EXPECT_TRUE(pe.pose().yaw_known);
        EXPECT_NEAR(pe.pose().yaw_deg, 5.0, 1e-6);
    }

    // 2. 横移绕障（move_rel_deg = +90°）后开图纠偏：严禁覆写地图箭头朝向 3° 为 +90°！
    {
        nav::PoseEstimator2D pe;
        pe.reset(10.0, 10.0, 0.0, 0.2, 3.0, /*yaw_known=*/true);
        for (int i = 0; i < 6; ++i) {
            nav::MotionCommand cmd{};
            cmd.dt_s = 0.25;
            cmd.moving = true;
            cmd.move_rel_deg = 90.0;
            cmd.move_magnitude = 1.0;
            pe.predict_and_fuse(cmd, nullptr, calib);
        }
        pe.apply_map_anchor(12.4, 10.0, 3.0, 0.15, 3.0, /*yaw_known=*/true);
        EXPECT_FALSE(pe.last_yaw_inferred());
        EXPECT_TRUE(pe.pose().yaw_known);
        EXPECT_NEAR(pe.pose().yaw_deg, 3.0, 1e-6);
    }

    // 3. 航向未知 + 横移（move_rel_deg = -90°）：禁止把横移轨迹角误当相机 W 朝向。
    {
        nav::PoseEstimator2D pe;
        pe.reset(10.0, 10.0, 0.0, 0.2, 35.0, /*yaw_known=*/false);
        for (int i = 0; i < 6; ++i) {
            nav::MotionCommand cmd{};
            cmd.dt_s = 0.25;
            cmd.moving = true;
            cmd.move_rel_deg = -90.0;
            cmd.move_magnitude = 1.0;
            pe.predict_and_fuse(cmd, nullptr, calib);
        }
        pe.apply_map_anchor(7.6, 10.0, 0.0, 0.15, 35.0, /*yaw_known=*/false);
        EXPECT_FALSE(pe.last_yaw_inferred());
        EXPECT_FALSE(pe.pose().yaw_known);
    }
}

PETIT_TEST(V6MapUpdateRefusesOverwriteOnAlignmentFailure) {
    V6PoseTempDir tmp("upd_align_guard");
    const std::string island_id = "align_guard_isle";
    const fs::path idir = nav::island_dir_path(tmp.path, island_id).value;
    fs::create_directories(idir);

    // 写入既有有效缓存（带独特纹理 pano_rect.png + 哨兵像素 + rev=9 user_overrides.json）。
    petit::Image old_pano = make_solid(320, 180, 238, 240, 242);
    fill_rect_bgr(old_pano, 40, 30, 80, 60, 45, 165, 55);
    fill_rect_bgr(old_pano, 190, 90, 70, 50, 195, 150, 55);
    old_pano.ptr(10, 10)[0] = 77;
    old_pano.ptr(10, 10)[1] = 88;
    old_pano.ptr(10, 10)[2] = 99;
    EXPECT_TRUE(nav::save_png_file(idir / "pano_rect.png", old_pano.view()).ok());

    nav::IslandMeta old_meta{};
    old_meta.island_id = island_id;
    old_meta.tile_size_px = 32.0;
    old_meta.pano_w = 320;
    old_meta.pano_h = 180;
    old_meta.grid_w = 10;
    old_meta.grid_h = 6;
    old_meta.updated_at = 1700000123LL;
    EXPECT_TRUE(nav::save_island_meta(idir / "pano_meta.json", old_meta).ok());

    nav::GridData gd{};
    gd.width = 10;
    gd.height = 6;
    gd.tile_size_px = 32.0;
    gd.cells.assign(60u, static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    EXPECT_TRUE(nav::save_grid_bin(idir / "grid.bin", gd, true).ok());
    EXPECT_TRUE(nav::save_map_objects(idir / "objects.json", {}).ok());

    nav::UserMapOverrides old_ov{};
    old_ov.revision = 9;
    old_ov.island_id = island_id;
    old_ov.excluded_ids = {"protect_me"};
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", old_ov).ok());

    // 喂入完全无关且无纹理纯色帧（配准必失败）：必须返回 false 且完整保留既有缓存与 user_overrides！
    petit::Image unrelated = make_solid(320, 180, 120, 120, 120);
    V6FakeClock clk;
    V6MockTouch tb;
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
    petit::CoordMapper mapper(1280, 720);
    V6ScriptFrames frames([&](int) { return unrelated; });
    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.clock = &clk;
    ctx.mapper = &mapper;

    nav::IslandMapUpdateConfig ucfg{};
    ucfg.pi_root = tmp.path;
    ucfg.island_id = island_id;
    ucfg.grid_cols = 1;
    ucfg.grid_rows = 1;
    ucfg.assume_min_zoom = true;
    EXPECT_FALSE(petit::run_island_map_update(ctx, ucfg));

    const auto pano_after = petit::load_png_file(idir / "pano_rect.png");
    const auto meta_after = nav::load_island_meta(idir / "pano_meta.json");
    const auto ov_after = nav::load_user_overrides(idir / "user_overrides.json");
    EXPECT_TRUE(pano_after.ok() && meta_after.ok() && ov_after.ok());
    EXPECT_EQ(pano_after.value.ptr(10, 10)[0], static_cast<std::uint8_t>(77));
    EXPECT_EQ(pano_after.value.ptr(10, 10)[1], static_cast<std::uint8_t>(88));
    EXPECT_EQ(pano_after.value.ptr(10, 10)[2], static_cast<std::uint8_t>(99));
    EXPECT_EQ(meta_after.value.updated_at, std::int64_t{1700000123LL});
    EXPECT_EQ(ov_after.value.revision, std::int64_t{9});
}
