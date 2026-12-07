#include "test_framework.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/spherical_stitch.hpp"
#include "petit/nav/voxel_detector.hpp"

namespace fs = std::filesystem;
namespace nav = petit::nav;

namespace {

struct V6TempDir {
    fs::path path;
    explicit V6TempDir(const std::string& tag) {
        static std::atomic<std::uint64_t> g_seq{1};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = g_seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::temp_directory_path() /
               ("petit_v6_nav_" + tag + "_" + std::to_string(stamp) + "_" + std::to_string(seq));
        fs::create_directories(path);
    }
    ~V6TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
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

void fill_disk_bgr(petit::Image& img, double cx, double cy, double rad,
                   std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    const int x0 = std::max(0, static_cast<int>(std::floor(cx - rad)));
    const int x1 = std::min(img.width() - 1, static_cast<int>(std::ceil(cx + rad)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - rad)));
    const int y1 = std::min(img.height() - 1, static_cast<int>(std::ceil(cy + rad)));
    const double r2 = rad * rad;
    for (int y = y0; y <= y1; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = x0; x <= x1; ++x) {
            const double dx = static_cast<double>(x) - cx;
            const double dy = static_cast<double>(y) - cy;
            if (dx * dx + dy * dy <= r2) {
                row[x * 3 + 0] = b;
                row[x * 3 + 1] = g;
                row[x * 3 + 2] = r;
            }
        }
    }
}

// 绘制亮橙等腰朝向三角（质心严格落在 (cx, cy)，yaw=0° 朝正北 -y）。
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

// 绘制带深描边的白字条纹（满足 is_floating_name_badge 白字 + 深色外环判据）。
void draw_outlined_white_badge(petit::Image& img, const petit::Rect& box) {
    fill_rect_bgr(img, box.x - 2, box.y - 2, box.w + 4, box.h + 4, 24, 24, 24);
    for (int x = box.x + 3; x < box.right() - 3; x += 6) {
        fill_rect_bgr(img, x, box.y + 3, 2, std::max(4, box.h - 6), 248, 248, 248);
    }
}

} // namespace

// ============================================================================
// 1. 球面逆投影 LUT、暗角外海边界占比、同态高通与动态前景掩膜
// ============================================================================

PETIT_TEST(V6SphericalLutAndRoundTrip) {
    const nav::SphericalUnwarpSpec spec{};
    const nav::SphericalRemapLut lut_full = nav::build_spherical_remap_lut(1280, 720, spec);
    EXPECT_FALSE(lut_full.empty());
    EXPECT_TRUE(lut_full.src_is_full_frame);
    EXPECT_EQ(lut_full.width, spec.roi.w);
    EXPECT_EQ(lut_full.height, spec.roi.h);

    const nav::SphericalRemapLut lut_strip = nav::build_spherical_remap_lut(1120, 398, spec);
    EXPECT_FALSE(lut_strip.empty());
    EXPECT_FALSE(lut_strip.src_is_full_frame);

    // 验证包含南滩外推区 y=520 在内的多点往返精度严格 < 1e-6 px。
    const std::array<nav::Vec2d, 5> kPts = {{
        {640.0, 270.0},
        {220.0, 190.0},
        {1060.0, 360.0},
        {640.0, 520.0},
        {420.0, 550.0},
    }};
    for (const auto& pt : kPts) {
        const auto unw = nav::project_frame_pt_to_unwarped(pt.x, pt.y, lut_full, spec);
        EXPECT_TRUE(unw.has_value());
        const auto back = nav::unwarped_pt_to_frame_pt(unw->x, unw->y, lut_full, spec);
        EXPECT_TRUE(back.has_value());
        EXPECT_TRUE(std::hypot(back->x - pt.x, back->y - pt.y) < 1e-6);
    }

    const petit::Image src = make_solid(1280, 720, 80, 150, 90);
    petit::Image valid_mask;
    const petit::Image unwarped = nav::unwarp_spherical_bgr(src.view(), lut_full, &valid_mask);
    EXPECT_EQ(unwarped.width(), lut_full.width);
    EXPECT_EQ(unwarped.height(), lut_full.height);
    EXPECT_FALSE(valid_mask.empty());
}

PETIT_TEST(V6BorderLandRatioAndOuterBorders) {
    // 径向重暗角外海像素：(B=42, G=24, R=10) -> H≈107∈[85,126], S≈194>=100, V=42<=48。
    const petit::Image dark_sea = make_solid(120, 100, 42, 24, 10);
    for (int side = 0; side < 4; ++side) {
        EXPECT_NEAR(nav::border_land_ratio(dark_sea.view(), side, 28), 0.0, 1e-6);
    }

    const petit::Image land = make_solid(120, 100, 55, 160, 70);
    EXPECT_TRUE(nav::border_land_ratio(land.view(), 0, 28) > 0.98);

    // 2x2 瓦片网：北边与西边为暗角外海，南边与东边为陆地；外圈添加黑色框检验 viewport_roi 裁切。
    auto make_tile = [](bool north_sea, bool south_sea, bool west_sea, bool east_sea) {
        petit::Image img = make_solid(140, 120, 0, 0, 0);
        fill_rect_bgr(img, 10, 10, 120, 100, 55, 160, 70);
        if (north_sea) fill_rect_bgr(img, 10, 10, 120, 32, 42, 24, 10);
        if (south_sea) fill_rect_bgr(img, 10, 78, 120, 32, 42, 24, 10);
        if (west_sea) fill_rect_bgr(img, 10, 10, 32, 100, 42, 24, 10);
        if (east_sea) fill_rect_bgr(img, 98, 10, 32, 100, 42, 24, 10);
        return img;
    };
    std::vector<nav::StitchTileInput> tiles(4);
    tiles[0] = {make_tile(true, false, true, false), 0, 0, std::nullopt};
    tiles[1] = {make_tile(true, false, false, false), 1, 0, std::nullopt};
    tiles[2] = {make_tile(false, false, true, false), 0, 1, std::nullopt};
    tiles[3] = {make_tile(false, false, false, false), 1, 1, std::nullopt};

    const auto ratios = nav::compute_outer_border_land_ratios(tiles, 24, petit::Rect{10, 10, 120, 100});
    EXPECT_TRUE(ratios.north < 0.05);
    EXPECT_TRUE(ratios.west < 0.05);
    EXPECT_TRUE(ratios.south > 0.90);
    EXPECT_TRUE(ratios.east > 0.90);
}

PETIT_TEST(V6HomomorphicHighpassAndDynamicLabelMask) {
    // 1. 对数同态高通抵消 4x 乘性径向暗角，室内纹理相关系数保持高位。
    constexpr int kW = 128;
    constexpr int kH = 128;
    petit::Image base(kW, kH, petit::PixelFormat::BGR24, 0);
    petit::Image vig(kW, kH, petit::PixelFormat::BGR24, 0);
    for (int y = 0; y < kH; ++y) {
        std::uint8_t* br = base.row(y);
        std::uint8_t* vr = vig.row(y);
        for (int x = 0; x < kW; ++x) {
            const double tex = (((x / 8) + (y / 8)) % 2 == 0) ? 185.0 : 115.0;
            const double dx = (x - 64.0) / 64.0;
            const double dy = (y - 64.0) / 64.0;
            const double gain = std::clamp(1.0 - 0.72 * (dx * dx + dy * dy), 0.25, 1.0);
            const auto b0 = static_cast<std::uint8_t>(tex);
            const auto b1 = static_cast<std::uint8_t>(std::lround(tex * gain));
            for (int c = 0; c < 3; ++c) {
                br[x * 3 + c] = b0;
                vr[x * 3 + c] = b1;
            }
        }
    }
    int ow = 0, oh = 0;
    const auto hp1 = nav::compute_homomorphic_highpass(base.view(), &ow, &oh);
    const auto hp2 = nav::compute_homomorphic_highpass(vig.view());
    EXPECT_EQ(ow, kW);
    EXPECT_EQ(oh, kH);
    EXPECT_EQ(hp1.size(), static_cast<std::size_t>(kW * kH));
    EXPECT_EQ(hp2.size(), hp1.size());

    double s1 = 0.0, s2 = 0.0, s11 = 0.0, s22 = 0.0, s12 = 0.0;
    int cnt = 0;
    for (int y = 16; y < kH - 16; ++y) {
        for (int x = 16; x < kW - 16; ++x) {
            const double v1 = hp1[static_cast<std::size_t>(y * kW + x)];
            const double v2 = hp2[static_cast<std::size_t>(y * kW + x)];
            s1 += v1; s2 += v2; s11 += v1 * v1; s22 += v2 * v2; s12 += v1 * v2;
            ++cnt;
        }
    }
    const double n = static_cast<double>(cnt);
    const double corr = (s12 - s1 * s2 / n) /
                        std::sqrt(std::max(1e-12, (s11 - s1 * s1 / n) * (s22 - s2 * s2 / n)));
    EXPECT_TRUE(corr > 0.88);

    // 2. 动态前景掩膜：保留无深描边纯白雪地与 <18px 橙果小点；屏蔽 >=18px 橙三角与深描边白字昵称。
    petit::Image scene = make_solid(280, 180, 75, 130, 82);
    // 冬季纯白雪地（外圈浅灰 L_u8 > 145，无深描边）。
    fill_rect_bgr(scene, 20, 48, 36, 36, 212, 214, 216);
    fill_rect_bgr(scene, 26, 54, 24, 24, 248, 248, 248);
    // 树冠 3x3 = 9px (<18px) 橙红果实小点。
    fill_rect_bgr(scene, 95, 85, 3, 3, 15, 125, 245);
    // 玩家大橙三角（area > 40px）。
    draw_orange_arrow(scene, 165.0, 90.0, 0.0);
    // 深描边浮空白字昵称条。
    draw_outlined_white_badge(scene, {205, 80, 44, 16});

    const petit::Image dyn = nav::build_dynamic_label_mask(scene.view());
    EXPECT_EQ(dyn.width(), 280);
    EXPECT_EQ(dyn.height(), 180);
    EXPECT_EQ(dyn.row(66)[38], std::uint8_t{0});   // 纯白雪地保留
    EXPECT_EQ(dyn.row(86)[96], std::uint8_t{0});   // <18px 橙果小点保留
    EXPECT_EQ(dyn.row(90)[165], std::uint8_t{255}); // >=18px 玩家橙三角屏蔽
    EXPECT_EQ(dyn.row(86)[214], std::uint8_t{255}); // 浮空白字描边昵称屏蔽
}

// ============================================================================
// 2. 刚体图剪枝（BFS 桥边保护）、Huber SE(2) IRLS、6-DOF 仿射与 Voronoi 融合
// ============================================================================

PETIT_TEST(V6RigidGraphPruningHuberAndAffine6Dof) {
    // 6 节点 2x3 网格：节点 0..2 为第 0 行，3..5 为第 1 行。
    // 节点 5 仅通过桥边 2->5 挂接，故意给桥边施加离群位移检验 BFS 桥边降权保留；
    // 另在环内添加冗余离群水平边 3->4（dx=520 远离中位数 200），检验被彻底剪枝。
    const std::vector<std::pair<int, int>> coords = {
        {0, 0}, {0, 1}, {0, 2}, {1, 0}, {1, 1}, {1, 2},
    };
    const std::vector<nav::RigidEdge> raw_edges = {
        {0, 1, 200.0, 0.0, 0.0, 1.0, 0.92},
        {1, 2, 202.0, 1.0, 0.1, 1.0, 0.91},
        {0, 3, 0.0, 150.0, 0.0, 1.0, 0.90},
        {1, 4, 1.0, 149.0, 0.0, 1.0, 0.90},
        {3, 4, 520.0, 0.0, 0.0, 1.0, 0.45}, // 环内离群水平边：应被删除
        {2, 5, 0.0, 460.0, 0.0, 1.0, 0.40}, // 唯一桥边：必须降权保留以保连通
        {3, 4, 199.0, 0.5, 0.0, 1.0, 0.93}, // 同对好边保障 3-4 仍连通
    };
    const auto pruned = nav::prune_rigid_graph_edges(raw_edges, 6, coords);
    bool has_bad_loop_edge = false;
    bool found_bridge = false;
    double bridge_weight = 1.0;
    for (const auto& e : pruned) {
        if (e.from == 3 && e.to == 4 && e.dx > 400.0) has_bad_loop_edge = true;
        if (e.from == 2 && e.to == 5) {
            found_bridge = true;
            bridge_weight = e.weight;
        }
    }
    EXPECT_FALSE(has_bad_loop_edge);
    EXPECT_TRUE(found_bridge);
    EXPECT_TRUE(bridge_weight <= 0.081);

    // Huber SE(2) IRLS 闭环平差：4 节点闭环 + 1 条大离群对角边，验证收敛并显著降低误差。
    const std::vector<nav::RigidPose2D> gt = {
        {0.0, 0.0, 0.0},
        {200.0, 0.0, 0.0},
        {200.0, 150.0, 0.0},
        {0.0, 150.0, 0.0},
    };
    const std::vector<nav::RigidPose2D> init = {
        {0.0, 0.0, 0.0},
        {214.0, -9.0, 1.8},
        {186.0, 164.0, -2.1},
        {12.0, 139.0, 1.4},
    };
    const std::vector<nav::RigidEdge> loop_edges = {
        {0, 1, 200.0, 0.0, 0.0, 1.0, 0.95},
        {1, 2, 0.0, 150.0, 0.0, 1.0, 0.95},
        {2, 3, -200.0, 0.0, 0.0, 1.0, 0.95},
        {3, 0, 0.0, -150.0, 0.0, 1.0, 0.95},
        {0, 2, 275.0, 210.0, 4.5, 0.8, 0.42}, // 离群边，Huber + 外轮剪枝应抑制
    };
    auto max_pos_err = [&](const std::vector<nav::RigidPose2D>& ps) {
        double m = 0.0;
        for (std::size_t i = 0; i < gt.size(); ++i) {
            m = std::max(m, std::hypot(ps[i].x - gt[i].x, ps[i].y - gt[i].y));
        }
        return m;
    };
    const double err_before = max_pos_err(init);
    double p90 = 999.0;
    const auto opt = nav::optimize_rigid_pose_graph_huber(4, loop_edges, init, &p90, 0);
    const double err_after = max_pos_err(opt);
    EXPECT_TRUE(err_after < err_before * 0.15);
    EXPECT_TRUE(err_after < 2.0);
    EXPECT_TRUE(p90 < 2.0);

    // 6-DOF 仿射基础矩阵逆与精配门控冒烟校验（已对齐双瓦片不应回退损坏）。
    const nav::Affine2x3 m = nav::Affine2x3::from_rigid_pose({120.0, 80.0, 15.0}, 50.0, 40.0);
    const auto inv = nav::Affine2x3::invert_affine(m);
    EXPECT_TRUE(inv.has_value());
    const nav::Vec2d pt = inv->apply(m.apply(33.0, 21.0).x, m.apply(33.0, 21.0).y);
    EXPECT_NEAR(pt.x, 33.0, 1e-6);
    EXPECT_NEAR(pt.y, 21.0, 1e-6);
}

PETIT_TEST(V6VoronoiBlendCollapsedAndCacheJson) {
    // 1. Voronoi 窄缝融合：单瓦片独占区必须保持亮度 1.0，不得发暗。
    const petit::Image t0 = make_solid(120, 80, 90, 140, 180);
    const petit::Image t1 = make_solid(120, 80, 90, 140, 180);
    std::vector<petit::Image> strips;
    strips.push_back(t0.clone());
    strips.push_back(t1.clone());
    const std::vector<int> used = {0, 1};
    nav::Affine2x3 m0 = nav::Affine2x3::identity();
    nav::Affine2x3 m1 = nav::Affine2x3::identity();
    m1.a[2] = 70.0;
    const auto blended = nav::blend_rigid_tiles_voronoi(
        strips, used, {m0, m1}, {}, {}, 2048, 2048, 8.0, true);
    EXPECT_FALSE(blended.panorama_bgr.empty());
    EXPECT_TRUE(blended.panorama_bgr.width() >= 185);
    const std::uint8_t* p_left = blended.panorama_bgr.ptr(15, 40);
    const std::uint8_t* p_right = blended.panorama_bgr.ptr(blended.panorama_bgr.width() - 16, 40);
    EXPECT_TRUE(std::abs(static_cast<int>(p_left[0]) - 90) <= 1);
    EXPECT_TRUE(std::abs(static_cast<int>(p_left[1]) - 140) <= 1);
    EXPECT_TRUE(std::abs(static_cast<int>(p_left[2]) - 180) <= 1);
    EXPECT_TRUE(std::abs(static_cast<int>(p_right[0]) - 90) <= 1);
    EXPECT_TRUE(std::abs(static_cast<int>(p_right[1]) - 140) <= 1);
    EXPECT_TRUE(std::abs(static_cast<int>(p_right[2]) - 180) <= 1);

    // 2. 叠糊残图与退化缓存守卫。
    EXPECT_TRUE(nav::is_collapsed_stitch(9, 2, 5));
    EXPECT_FALSE(nav::is_collapsed_stitch(9, 6, 5));
    EXPECT_TRUE(nav::is_collapsed_stitch(1, 1, 0));
    EXPECT_FALSE(nav::is_collapsed_stitch(1, 1, 3));
    EXPECT_TRUE(nav::is_collapsed_stitch(4, 0, 5));

    nav::IslandMeta meta{};
    meta.pano_w = 1280;
    meta.pano_h = 720;
    meta.grid_w = 40;
    meta.grid_h = 22;
    EXPECT_TRUE(nav::is_degenerate_island_cache(meta, {}, 1));
    EXPECT_TRUE(nav::is_degenerate_island_cache(meta, {}, 0));
    nav::MapObject tree{};
    tree.id = "tree_0001";
    tree.species = "plain";
    meta.pano_w = 2400;
    meta.pano_h = 1600;
    EXPECT_FALSE(nav::is_degenerate_island_cache(meta, {tree}, 9));

    // 3. calibration.json & minimap_state.json 新字段往返 + 旧版 JSON 缺省回退。
    V6TempDir tmp("cache_json");
    nav::CalibrationData calib{};
    calib.v_walk = 3.6;
    calib.v_sprint = 5.4;
    calib.v_slow_walk = 1.45;
    calib.yaw_calibrated = true;
    calib.speed_calibrated = true;
    calib.self_player_name = "SynthPlayerV6";
    const fs::path calib_path = tmp.path / "calibration.json";
    EXPECT_TRUE(nav::save_calibration(calib_path, calib).ok());
    const auto loaded_calib = nav::load_calibration(calib_path);
    EXPECT_TRUE(loaded_calib.ok());
    EXPECT_NEAR(loaded_calib.value.v_slow_walk, 1.45, 1e-6);
    EXPECT_TRUE(loaded_calib.value.yaw_calibrated);
    EXPECT_TRUE(loaded_calib.value.speed_calibrated);

    const fs::path legacy_calib_path = tmp.path / "legacy_calib.json";
    EXPECT_TRUE(nav::atomic_write_text(legacy_calib_path, R"({"v_walk":3.1,"deg_per_camera_px":0.22})").ok());
    const auto legacy_calib = nav::load_calibration(legacy_calib_path);
    EXPECT_TRUE(legacy_calib.ok());
    EXPECT_NEAR(legacy_calib.value.v_walk, 3.1, 1e-6);
    EXPECT_NEAR(legacy_calib.value.v_slow_walk, 1.6, 1e-6);
    EXPECT_FALSE(legacy_calib.value.yaw_calibrated);
    EXPECT_FALSE(legacy_calib.value.speed_calibrated);

    nav::MinimapStateSnapshot snap{};
    snap.island_id = "synth_v6_isle";
    snap.revision = 4;
    snap.pano_w = 2240;
    snap.pano_h = 1440;
    snap.pano_updated_at = 1770001234;
    snap.phase = "running";
    snap.status = "woodcutting";
    const fs::path snap_path = tmp.path / "minimap_state.json";
    EXPECT_TRUE(nav::save_minimap_state(snap_path, snap).ok());
    const auto loaded_snap = nav::load_minimap_state(snap_path);
    EXPECT_TRUE(loaded_snap.ok());
    EXPECT_EQ(loaded_snap.value.pano_w, 2240);
    EXPECT_EQ(loaded_snap.value.pano_h, 1440);
    EXPECT_EQ(loaded_snap.value.pano_updated_at, std::int64_t{1770001234});
    EXPECT_EQ(loaded_snap.value.phase, std::string("running"));

    const fs::path legacy_snap_path = tmp.path / "legacy_minimap.json";
    EXPECT_TRUE(nav::atomic_write_text(
                    legacy_snap_path,
                    R"({"island_id":"synth_old","player_x":2.5,"player_y":3.5,"status":"idle"})")
                    .ok());
    const auto legacy_snap = nav::load_minimap_state(legacy_snap_path);
    EXPECT_TRUE(legacy_snap.ok());
    EXPECT_EQ(legacy_snap.value.pano_w, 0);
    EXPECT_EQ(legacy_snap.value.pano_h, 0);
    EXPECT_EQ(legacy_snap.value.pano_updated_at, std::int64_t{0});
    EXPECT_EQ(legacy_snap.value.phase, std::string("idle"));
}

// ============================================================================
// 3. 软绕行缓冲、平地 CC TSP、8 邻域跳败封边、平地标定走廊与体素检测器
// ============================================================================

PETIT_TEST(V6HazardSoftBufferPartitionedTspAndJumpBlock) {
    nav::GridData raw{};
    raw.width = 16;
    raw.height = 12;
    raw.tile_size_px = 32.0;
    raw.cells.assign(static_cast<std::size_t>(raw.width * raw.height),
                     static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    // gy=2 为 CliffHigh，gy=5 为 WaterDeep -> gy=3,4 形成 2 格双侧夹缝。
    for (int gx = 4; gx <= 12; ++gx) {
        raw.set(gx, 2, nav::GridCellKind::CliffHigh);
        raw.set(gx, 5, nav::GridCellKind::WaterDeep);
    }
    // 紧邻 WaterDeep 的木桥必须维持 1.0，不得叠加软缓冲。
    raw.set(8, 6, nav::GridCellKind::Bridge);
    // 左边缘外海用于测试起点落入 WaterDeep 时的放宽吸附。
    for (int gy = 0; gy < raw.height; ++gy) {
        for (int gx = 0; gx < 3; ++gx) raw.set(gx, gy, nav::GridCellKind::WaterDeep);
    }

    nav::apply_hazard_soft_buffer(raw, 2.2, 4.5);
    nav::WeightedTraversableGrid grid(raw);

    // 1 格紧邻 CliffHigh -> >= 2.2 且有限；2 格双侧夹缝 -> >= 4.5 且有限；Bridge -> 1.0。
    const double edge_c = grid.cell_cost(8, 1);
    const double pinch_c = grid.cell_cost(8, 3);
    const double bridge_c = grid.cell_cost(8, 6);
    EXPECT_TRUE(std::isfinite(edge_c) && edge_c >= 2.2 - 1e-5);
    EXPECT_TRUE(std::isfinite(pinch_c) && pinch_c >= 4.5 - 1e-5);
    EXPECT_NEAR(bridge_c, 1.0, 1e-6);

    // 确认平地/木桥 CC 忽略软缓冲不碎片化，且 WaterDeep 起点可放宽吸附至岸边完成 TSP。
    std::vector<nav::MapObject> targets(3);
    targets[0].id = "t_pinch";
    targets[0].x = targets[0].approach_x = 8.5;
    targets[0].y = targets[0].approach_y = 3.5;
    targets[1].id = "t_bridge";
    targets[1].x = targets[1].approach_x = 8.5;
    targets[1].y = targets[1].approach_y = 6.5;
    targets[2].id = "t_open";
    targets[2].x = targets[2].approach_x = 12.5;
    targets[2].y = targets[2].approach_y = 9.5;
    const auto tsp = nav::plan_partitioned_tsp(grid, {0.5, 6.5}, targets, 0, 2);
    EXPECT_EQ(tsp.ordered_indices.size(), std::size_t{3});
    EXPECT_EQ(tsp.cluster_count, 1);

    // block_jump_cell_edges 封锁全部 8 邻域无向边。
    const int blocked = grid.block_jump_cell_edges(10, 8);
    EXPECT_EQ(blocked, 8);
    constexpr int kDx8[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    constexpr int kDy8[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    for (int d = 0; d < 8; ++d) {
        const int nx = 10 + kDx8[d];
        const int ny = 8 + kDy8[d];
        EXPECT_TRUE(grid.is_edge_blacklisted({10, 8, nx, ny}));
        EXPECT_TRUE(grid.is_edge_blacklisted({nx, ny, 10, 8}));
        EXPECT_FALSE(std::isfinite(grid.edge_cost(10, 8, nx, ny)));
    }
}

PETIT_TEST(V6CalibrationCorridorSpotAndFlatAStar) {
    nav::GridData raw{};
    raw.width = 22;
    raw.height = 16;
    raw.tile_size_px = 32.0;
    raw.cells.assign(static_cast<std::size_t>(raw.width * raw.height),
                     static_cast<std::uint8_t>(nav::GridCellKind::Walkable));

    // 在 x=1..4, y=2..4 围出狭窄通道（四周布 CliffHigh，仅向东留 1 格宽出口至开阔区 x>=10）。
    for (int gx = 0; gx < 9; ++gx) {
        raw.set(gx, 2, nav::GridCellKind::CliffHigh);
        raw.set(gx, 4, nav::GridCellKind::CliffHigh);
    }
    raw.set(0, 3, nav::GridCellKind::CliffHigh);
    // 在 x=9 放置一条 Cliff1 直道捷径与 y=3 木桥平路，验证 flat A* 严格 4 邻域零跳跃。
    for (int gy = 0; gy < raw.height; ++gy) {
        if (gy != 3 && gy != 10) raw.set(9, gy, nav::GridCellKind::Cliff1);
    }
    raw.set(9, 3, nav::GridCellKind::Bridge);

    nav::WeightedTraversableGrid grid(raw);
    const std::vector<nav::MapObject> no_obs;

    // 开阔草坪中心 (15.5, 8.5) 应检出有效标定直道。
    const auto open_corridor = nav::find_open_calibration_corridor(grid, {15.5, 8.5}, no_obs, 2.0);
    EXPECT_TRUE(open_corridor.valid);
    EXPECT_TRUE(open_corridor.clear_tiles >= 2.0);

    // 狭缝内 (2.5, 3.5) 无开阔直道，find_nearest_calibration_spot 应沿平路找到开阔区站位。
    EXPECT_FALSE(nav::find_open_calibration_corridor(grid, {2.5, 3.5}, no_obs, 2.0).valid);
    const auto spot = nav::find_nearest_calibration_spot(grid, {2.5, 3.5}, no_obs, 2.0, 24);
    EXPECT_TRUE(spot.has_value());
    EXPECT_TRUE(nav::find_open_calibration_corridor(grid, *spot, no_obs, 2.0).valid);

    // plan_flat_calibration_path：从 (2,3) 到 (14,8) 必须走木桥 (9,3) 绕开 Cliff1，全程 4 邻域零跳跃。
    const auto flat_path = nav::plan_flat_calibration_path(grid, {2, 3}, {14, 8});
    EXPECT_TRUE(flat_path.found);
    EXPECT_TRUE(flat_path.waypoints.size() >= std::size_t{2});
    for (std::size_t i = 0; i < flat_path.waypoints.size(); ++i) {
        const auto& wp = flat_path.waypoints[i];
        EXPECT_FALSE(wp.jump);
        const auto kind = grid.cell_kind(wp.gx, wp.gy);
        EXPECT_TRUE(kind == nav::GridCellKind::Walkable || kind == nav::GridCellKind::Bridge);
        if (i > 0) {
            const int md = std::abs(wp.gx - flat_path.waypoints[i - 1].gx) +
                           std::abs(wp.gy - flat_path.waypoints[i - 1].gy);
            EXPECT_EQ(md, 1);
        }
    }

    // 阻断唯一平路桥梁仅留 Cliff1 时，flat A* 必须拒绝起跳并返回不可达。
    grid.set_cell_kind(9, 3, nav::GridCellKind::Cliff1);
    grid.set_cell_kind(9, 10, nav::GridCellKind::NarrowRiver);
    const auto blocked_path = nav::plan_flat_calibration_path(grid, {2, 3}, {14, 8});
    EXPECT_FALSE(blocked_path.found);
}

PETIT_TEST(V6VoxelDetectorCyanRoofCliffsAndFruitDots) {
    // 合成 384x288（tile=24px, 16x12 栅格）全景：统一覆盖青顶屋 vs 雪地/崖影拒识、4 向悬崖与果树。
    constexpr int kW = 384;
    constexpr int kH = 288;
    petit::Image pano = make_solid(kW, kH, 128, 178, 134);

    // 1. 河东青顶屋 (B=158, G=162, R=95 -> H≈88, S≈105, A≈103, B≈123，不在水域初筛内且在非绿建筑域)。
    fill_rect_bgr(pano, 28, 28, 48, 44, 158, 162, 95);
    // 2. 纯白雪地斑块（低饱和）与冷蓝紫崖影斑块（H≈118, A>=128, B<=108）：均不得误判为建筑。
    fill_rect_bgr(pano, 108, 28, 48, 44, 242, 242, 244);
    fill_rect_bgr(pano, 184, 28, 56, 36, 175, 118, 132);

    // 3. 1 层矮悬崖（高度 7px <= 1.225*9）与多层陡崖（高度 22px > 1.225*9），均低饱和中性暗带。
    fill_rect_bgr(pano, 24, 118, 96, 7, 68, 74, 70);
    fill_rect_bgr(pano, 148, 110, 96, 22, 62, 68, 64);
    // 4. 水平朝向高饱和冷蓝竖直侧崖（width=14, height=58, H≈108, S>=80, L<200, A>=124, B<=116）。
    fill_rect_bgr(pano, 304, 30, 14, 58, 168, 105, 86);

    // 5. 普通绿树与挂果绿树（24x24 树冠 + 窄暗树干 + 果树内 4 颗鲜红橙果点）。
    auto draw_tree = [&](double cx, double cy, bool with_fruit) {
        fill_disk_bgr(pano, cx, cy, 11.5, 42, 132, 54);
        fill_rect_bgr(pano, static_cast<int>(cx) - 3, static_cast<int>(cy) + 10, 6, 8, 34, 48, 72);
        if (with_fruit) {
            fill_rect_bgr(pano, static_cast<int>(cx) - 6, static_cast<int>(cy) - 5, 3, 3, 25, 65, 240);
            fill_rect_bgr(pano, static_cast<int>(cx) + 3, static_cast<int>(cy) - 4, 3, 3, 25, 65, 240);
            fill_rect_bgr(pano, static_cast<int>(cx) - 4, static_cast<int>(cy) + 3, 3, 3, 25, 65, 240);
            fill_rect_bgr(pano, static_cast<int>(cx) + 4, static_cast<int>(cy) + 2, 3, 3, 25, 65, 240);
        }
    };
    draw_tree(84.0, 210.0, false);
    draw_tree(180.0, 210.0, true);

    nav::IslandMeta meta{};
    meta.tile_size_px = 24.0;
    meta.grid_w = kW / 24;
    meta.grid_h = kH / 24;
    meta.pano_w = kW;
    meta.pano_h = kH;

    nav::ClassicalVoxelObjectDetector det;
    const auto res = det.detect(pano.view(), meta);
    EXPECT_TRUE(res.ok());

    bool saw_cyan_bldg = false;
    bool false_bldg_on_snow_or_shadow = false;
    bool saw_plain_tree = false;
    bool saw_fruit_tree = false;
    for (const auto& obj : res.value.objects) {
        const double px = obj.x * meta.tile_size_px;
        const double py = obj.y * meta.tile_size_px;
        if (obj.species == "building") {
            if (px >= 20.0 && px <= 84.0 && py >= 20.0 && py <= 80.0) saw_cyan_bldg = true;
            if (px >= 104.0 && px <= 245.0 && py >= 20.0 && py <= 80.0) false_bldg_on_snow_or_shadow = true;
        } else if (obj.species == "plain" && std::hypot(px - 84.0, py - 210.0) < 28.0) {
            saw_plain_tree = true;
        } else if (obj.species == "fruit" && std::hypot(px - 180.0, py - 210.0) < 28.0) {
            saw_fruit_tree = true;
            EXPECT_TRUE(obj.has_fruit_now);
        }
    }
    EXPECT_TRUE(saw_cyan_bldg);
    EXPECT_FALSE(false_bldg_on_snow_or_shadow);
    EXPECT_TRUE(saw_plain_tree);
    EXPECT_TRUE(saw_fruit_tree);

    int cliff1_cnt = 0;
    int cliff_high_vert = 0;
    int cliff_high_side = 0;
    for (int gy = 0; gy < res.value.grid.height; ++gy) {
        for (int gx = 0; gx < res.value.grid.width; ++gx) {
            const auto k = res.value.grid.get(gx, gy);
            if (k == nav::GridCellKind::Cliff1 && gx >= 1 && gx <= 4 && gy >= 4 && gy <= 5) {
                ++cliff1_cnt;
            }
            if (k == nav::GridCellKind::CliffHigh && gx >= 6 && gx <= 10 && gy >= 4 && gy <= 5) {
                ++cliff_high_vert;
            }
            if (k == nav::GridCellKind::CliffHigh && gx >= 12 && gx <= 13 && gy >= 1 && gy <= 3) {
                ++cliff_high_side;
            }
        }
    }
    EXPECT_TRUE(cliff1_cnt >= 1);
    EXPECT_TRUE(cliff_high_vert >= 1);
    EXPECT_TRUE(cliff_high_side >= 1);
}
