#include "test_framework.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/nav/voxel_detector.hpp"
#include "petit/png_loader.hpp"
#include "petit/tasks.hpp"
#include "petit/touch_guard.hpp"

namespace fs = std::filesystem;
namespace nav = petit::nav;

namespace {

struct NavTempDir {
    fs::path path;
    explicit NavTempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("petit_nav_test_" + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~NavTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class NavFakeClock final : public petit::IClock {
public:
    double t = 100.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override {
        if (s > 0.0) t += s;
    }
};

class NavMockTouch final : public petit::ITouchBackend {
public:
    struct Op {
        std::string kind;
        int contact = 0;
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    };
    std::vector<Op> ops;
    int max_contact_seen = -1;

    bool touch_down(int c, int x, int y, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"down", c, x, y, 0, 0});
        return true;
    }
    bool touch_move(int c, int x, int y, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"move", c, x, y, 0, 0});
        return true;
    }
    bool touch_up(int c) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"up", c, 0, 0, 0, 0});
        return true;
    }
    bool click(int x, int y, int c, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"click", c, x, y, 0, 0});
        return true;
    }
    bool swipe(int x1, int y1, int x2, int y2, int, int c, int) override {
        max_contact_seen = std::max(max_contact_seen, c);
        ops.push_back({"swipe", c, x1, y1, x2, y2});
        return true;
    }
};

class NavScriptFrames final : public petit::IFrameSource {
public:
    explicit NavScriptFrames(std::function<petit::Image(int)> fn) : fn_(std::move(fn)) {}
    petit::Result<petit::Image> capture() override {
        return petit::Result<petit::Image>::success(fn_(idx_++));
    }

private:
    std::function<petit::Image(int)> fn_;
    int idx_ = 0;
};

class NavScriptOcr final : public petit::IOcrProvider {
public:
    explicit NavScriptOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn)
        : fn_(std::move(fn)) {}
    std::vector<petit::OcrHit> recognize(const petit::ImageView&, const petit::Rect& roi) override {
        return fn_ ? fn_(roi) : std::vector<petit::OcrHit>{};
    }

private:
    std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn_;
};

// 生成确定性丰富纹理 BGR24 画布（多频正弦 + 伪随机方块，适合测试相位相关 / 拼接 / VO）。
petit::Image make_textured_canvas(int w, int h) {
    petit::Image img(w, h, petit::PixelFormat::BGR24, 0);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x);
            const double fy = static_cast<double>(y);
            const double wave = 120.0 + 48.0 * std::sin(fx * 0.083 + fy * 0.041) +
                                36.0 * std::cos(fx * 0.17 - fy * 0.13) +
                                24.0 * std::sin((fx + fy) * 0.31);
            const std::uint32_t cell = static_cast<std::uint32_t>((x / 11) * 73856093u ^ (y / 11) * 19349663u);
            const double block = static_cast<double>(cell % 45u) - 22.0;
            const auto v0 = static_cast<std::uint8_t>(std::clamp(wave + block, 10.0, 245.0));
            const auto v1 = static_cast<std::uint8_t>(std::clamp(wave - block * 0.5, 10.0, 245.0));
            const auto v2 = static_cast<std::uint8_t>(std::clamp(wave + block * 0.3 + 10.0, 10.0, 245.0));
            row[x * 3 + 0] = v0;
            row[x * 3 + 1] = v1;
            row[x * 3 + 2] = v2;
        }
    }
    // 叠加若干唯一地标避免周期性歧义。
    for (int i = 0; i < 18; ++i) {
        const int rx = (i * 97 + 19) % std::max(1, w - 24);
        const int ry = (i * 61 + 13) % std::max(1, h - 24);
        const int rw = 10 + (i % 4) * 4;
        const int rh = 10 + ((i * 3) % 4) * 4;
        img.fill_rect_bgr({rx, ry, rw, rh},
                          static_cast<std::uint8_t>((i * 53) & 255),
                          static_cast<std::uint8_t>((i * 97 + 40) & 255),
                          static_cast<std::uint8_t>((i * 31 + 120) & 255));
    }
    return img;
}

// 在 BGR 图像上绘制实心等腰三角形（正北 yaw=0° 朝 -y，顺时针为正）。
void draw_isosceles_triangle(petit::Image& img,
                             double cx,
                             double cy,
                             double yaw_deg,
                             double tip_len,
                             double back_len,
                             double half_base,
                             std::uint8_t b,
                             std::uint8_t g,
                             std::uint8_t r) {
    const double rad = yaw_deg * nav::kDegToRad;
    const double ux = std::sin(rad);
    const double uy = -std::cos(rad);
    const double px = -uy;
    const double py = ux;

    const nav::Vec2d v0{cx + ux * tip_len, cy + uy * tip_len};
    const nav::Vec2d v1{cx - ux * back_len + px * half_base, cy - uy * back_len + py * half_base};
    const nav::Vec2d v2{cx - ux * back_len - px * half_base, cy - uy * back_len - py * half_base};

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
                img.set_bgr(x, y, b, g, r);
            }
        }
    }
}

void draw_synthetic_tree(petit::Image& img,
                         int cx,
                         int cy,
                         int size_px,
                         bool with_fruit,
                         std::uint8_t cb = 65,
                         std::uint8_t cg = 185,
                         std::uint8_t cr = 135) {
    const int half = size_px / 2;
    img.fill_rect_bgr({cx - half, cy - half, size_px, size_px}, cb, cg, cr);
    // 居中细暗棕色树干（宽约 0.32 * size_px）。
    const int tw = std::max(4, size_px / 3);
    const int th = std::max(6, size_px / 3);
    img.fill_rect_bgr({cx - tw / 2, cy + half, tw, th}, 22, 42, 72);
    if (with_fruit) {
        // 3 个高对比度红橙果实斑点（位于内缩 ROI 内）。
        img.fill_rect_bgr({cx - half / 2, cy - half / 3, 4, 4}, 30, 50, 240);
        img.fill_rect_bgr({cx + half / 5, cy - half / 4, 4, 4}, 30, 50, 240);
        img.fill_rect_bgr({cx - 2, cy + half / 6, 4, 4}, 30, 50, 240);
    }
}

} // namespace

PETIT_TEST(NavHomographyAndTrapezoidWarp) {
    // 退化共线四点应拒绝。
    const std::array<nav::Vec2d, 4> colinear{{{0, 0}, {10, 0}, {20, 0}, {30, 0}}};
    const std::array<nav::Vec2d, 4> square{{{0, 0}, {100, 0}, {100, 100}, {0, 100}}};
    EXPECT_FALSE(nav::solve_homography_4pt(colinear, square).ok());

    const int w = 200;
    const int h = 120;
    const nav::Mat3 h_rect = nav::make_trapezoid_rect_homography(w, h, 30.0);
    nav::Mat3 h_inv{};
    EXPECT_TRUE(nav::invert_mat3(h_rect, h_inv));

    // 先生成正交棋盘，再反向投成梯形，最后用 h_rect 拉正验证还原精度。
    petit::Image ortho(w, h, petit::PixelFormat::BGR24, 240);
    ortho.fill_rect_bgr({40, 20, 120, 80}, 40, 180, 90);
    ortho.fill_rect_bgr({85, 45, 30, 30}, 20, 40, 220);

    const petit::Image trap = nav::warp_perspective_bgr(ortho.view(), h_inv, w, h, {240, 240, 240});
    const petit::Image restored = nav::warp_perspective_bgr(trap.view(), h_rect, w, h, {240, 240, 240});
    EXPECT_EQ(restored.width(), w);
    EXPECT_EQ(restored.height(), h);
    const double ncc = nav::compute_center_frame_ncc(ortho.view(), restored.view());
    EXPECT_TRUE(ncc >= 0.94);

    // 默认 1280x720 top_inset_ratio=0 返回恒等矩阵。
    const nav::Mat3 id = nav::default_mobile_map_homography(1280, 720, 0.0);
    EXPECT_NEAR(id.m[0], 1.0, 1e-9);
    EXPECT_NEAR(id.m[4], 1.0, 1e-9);
    EXPECT_NEAR(id.m[8], 1.0, 1e-9);
}

PETIT_TEST(NavPhaseCorrelateAndSerpentineStitch) {
    const petit::Image world = make_textured_canvas(420, 320);

    // 验证 phase_correlate 符号约定：cur(x,y) = ref(x - dx, y - dy)。
    const petit::Image ref = world.crop({40, 40, 128, 128});
    const petit::Image cur = world.crop({40 - 11, 40 - 7, 128, 128}); // cur 向 (+11, +7) 平移
    const auto pc = nav::phase_correlate(ref.view(), cur.view());
    EXPECT_TRUE(pc.valid);
    EXPECT_NEAR(pc.dx, 11.0, 0.6);
    EXPECT_NEAR(pc.dy, 7.0, 0.6);

    // 3x3 蛇形瓦片（tile 160x120，步长 96x72 => 重叠 40% >= 35%）。
    std::vector<nav::StitchTileInput> tiles;
    const int tw = 160, th = 120;
    const int sx = 96, sy = 72;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const int jitter_x = (r == 1 && c == 1) ? 3 : ((r == 2 && c == 0) ? -2 : 0);
            const int jitter_y = (r == 1 && c == 2) ? -3 : 0;
            petit::Image crop = world.crop({16 + c * sx + jitter_x, 16 + r * sy + jitter_y, tw, th});
            std::optional<petit::Rect> pmask;
            // 在 (1,1) 重叠区涂一个亮品红伪玩家块并标记 player_mask_rect，验证被重叠帧剔除。
            if (r == 1 && c == 1) {
                crop.fill_rect_bgr({10, 10, 18, 18}, 255, 0, 255);
                pmask = petit::Rect{8, 8, 22, 22};
            }
            tiles.push_back({std::move(crop), c, r, pmask});
        }
    }

    nav::StitchConfig scfg{};
    scfg.expected_overlap_ratio = 0.40;
    scfg.min_pair_ncc = 0.70;
    scfg.feather_px = 20;
    scfg.refine_radius_px = 12;
    auto st = nav::stitch_panorama_serpentine(tiles, scfg);
    EXPECT_TRUE(st.ok());
    EXPECT_EQ(st.value.stitched_count, 9);
    EXPECT_TRUE(st.value.min_pair_ncc >= 0.90);

    // 验证中心瓦片被掩膜的品红区域已被邻帧真实纹理替代（不再是 (255,0,255)）。
    const nav::Vec2d mid_org = st.value.tile_origins_px[4];
    const int check_x = static_cast<int>(std::lround(mid_org.x)) + 18;
    const int check_y = static_cast<int>(std::lround(mid_org.y)) + 18;
    const std::uint8_t* p = st.value.panorama_bgr.ptr(check_x, check_y);
    EXPECT_FALSE(p[0] > 240 && p[1] < 15 && p[2] > 240);

    // 验证可选 FeatureMatchCallback 在大偏移/错误先验（hint 无重叠，phase_correlate 不可用）时触发并精准对齐。
    bool cb_called = false;
    petit::Image noise_world(260, 220, petit::PixelFormat::BGR24, 0);
    for (int y = 0; y < noise_world.height(); ++y) {
        std::uint8_t* row = noise_world.row(y);
        for (int x = 0; x < noise_world.width(); ++x) {
            std::uint32_t h = static_cast<std::uint32_t>(x * 374761393u + y * 668265263u);
            h = (h ^ (h >> 13u)) * 1274126177u;
            const auto v = static_cast<std::uint8_t>((h >> 16u) & 255u);
            row[x * 3 + 0] = v;
            row[x * 3 + 1] = v;
            row[x * 3 + 2] = v;
        }
    }
    const petit::Image fa = noise_world.crop({10, 10, 120, 100});
    const petit::Image fb = noise_world.crop({94, 58, 120, 100}); // 真实 shift (+84, +48)，36x52 重叠
    auto reg = nav::register_tile_pair(
        fa.view(), fb.view(), {-40.0, 0.0}, 4,
        [&](const petit::ImageView&, const petit::ImageView&) -> std::optional<nav::Vec2d> {
            cb_called = true;
            return nav::Vec2d{84.0, 48.0};
        });
    EXPECT_TRUE(cb_called);
    EXPECT_TRUE(reg.used_feature_cb);
    EXPECT_NEAR(reg.dx, 84.0, 1.0);
    EXPECT_NEAR(reg.dy, 48.0, 1.0);
    EXPECT_TRUE(reg.ncc >= 0.95);
}

PETIT_TEST(NavIslandFingerprintAndCacheRoundTrip) {
    NavTempDir tmp("cache");

    // 路径穿越严格拒绝。
    EXPECT_FALSE(nav::is_safe_island_id(""));
    EXPECT_FALSE(nav::is_safe_island_id("."));
    EXPECT_FALSE(nav::is_safe_island_id(".."));
    EXPECT_FALSE(nav::is_safe_island_id("../evil"));
    EXPECT_FALSE(nav::is_safe_island_id("foo..bar"));
    EXPECT_FALSE(nav::is_safe_island_id("a/b"));
    EXPECT_FALSE(nav::is_safe_island_id("a\\b"));
    EXPECT_FALSE(nav::is_safe_island_id("c:evil"));
    EXPECT_FALSE(nav::is_safe_island_id(std::string_view("a\0b", 3)));
    EXPECT_FALSE(nav::is_safe_island_id(std::string(97, 'a')));
    EXPECT_TRUE(nav::is_safe_island_id(std::string(96, 'a')));
    EXPECT_FALSE(nav::island_dir_path(tmp.path, "../escape").ok());

    // dHash + island_id + 中心帧 NCC 匹配。
    const petit::Image c1 = make_textured_canvas(160, 90);
    const std::uint64_t h1 = nav::compute_dhash64(c1.view());
    const std::string hex1 = nav::dhash64_to_hex(h1);
    EXPECT_EQ(hex1.size(), std::size_t{16});
    const std::string id1 = nav::make_island_id("星光小岛/Test!", hex1);
    EXPECT_TRUE(nav::is_safe_island_id(id1));

    const auto match = nav::match_cached_island_by_ncc(
        c1.view(), {{"other", petit::Image(160, 90, petit::PixelFormat::BGR24, 128)}, {id1, c1}}, 0.78);
    EXPECT_TRUE(match.has_value());
    EXPECT_EQ(match->first, id1);
    EXPECT_TRUE(match->second >= 0.99);

    auto dir_res = nav::island_dir_path(tmp.path, id1);
    EXPECT_TRUE(dir_res.ok());
    const fs::path idir = dir_res.value;

    // 纯 C++ PNG 编码 -> 现有 load_png_file 逐像素无损校验。
    EXPECT_TRUE(nav::save_png_file(idir / "pano_rect.png", c1.view()).ok());
    auto loaded_png = petit::load_png_file(idir / "pano_rect.png");
    EXPECT_TRUE(loaded_png.ok());
    EXPECT_EQ(loaded_png.value.width(), c1.width());
    EXPECT_EQ(loaded_png.value.height(), c1.height());
    EXPECT_EQ(loaded_png.value.byte_size(), c1.byte_size());
    EXPECT_TRUE(std::equal(c1.data(), c1.data() + c1.byte_size(), loaded_png.value.data()));

    // grid.bin (zlib flag + raw) round-trip。
    nav::GridData g{};
    g.width = 24;
    g.height = 18;
    g.tile_size_px = 32.5;
    g.cells.assign(static_cast<std::size_t>(g.width * g.height),
                   static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    g.set(3, 4, nav::GridCellKind::Cliff1);
    g.set(5, 6, nav::GridCellKind::NarrowRiver);
    g.set(7, 8, nav::GridCellKind::Bridge);
    g.set(9, 10, nav::GridCellKind::Building);

    auto zbytes = nav::encode_grid_bin(g, true);
    EXPECT_TRUE(zbytes.ok());
    EXPECT_EQ(zbytes.value[0], static_cast<std::uint8_t>('P'));
    EXPECT_EQ(zbytes.value[1], static_cast<std::uint8_t>('M'));
    EXPECT_EQ(zbytes.value[2], static_cast<std::uint8_t>('G'));
    EXPECT_EQ(zbytes.value[3], static_cast<std::uint8_t>('D'));
    EXPECT_TRUE((zbytes.value[6] & nav::kGridBinFlagZlib) != 0);

    EXPECT_TRUE(nav::save_grid_bin(idir / "grid.bin", g, true).ok());
    auto gload = nav::load_grid_bin(idir / "grid.bin");
    EXPECT_TRUE(gload.ok());
    EXPECT_EQ(gload.value.width, 24);
    EXPECT_EQ(gload.value.height, 18);
    EXPECT_NEAR(gload.value.tile_size_px, 32.5, 1e-4);
    EXPECT_EQ(gload.value.cells, g.cells);

    auto rbytes = nav::encode_grid_bin(g, false);
    EXPECT_TRUE(rbytes.ok());
    auto rdec = nav::decode_grid_bin(rbytes.value.data(), rbytes.value.size());
    EXPECT_TRUE(rdec.ok());
    EXPECT_EQ(rdec.value.cells, g.cells);

    // 破坏 magic 拒绝。
    rbytes.value[0] = 'X';
    EXPECT_FALSE(nav::decode_grid_bin(rbytes.value.data(), rbytes.value.size()).ok());

    // user_overrides.json 1:1 schema + 零重启热重载 + 损坏 JSON 保护。
    const std::string kotlin_json = R"({
      "schema_version": 1,
      "revision": 2,
      "island_id": "test_island",
      "zone_mode": "include_only_if_nonempty",
      "include_zones": [{"id":"z1","label":"Orchard","x":12.0,"y":8.0,"w":18.5,"h":11.0,"tasks":["woodcutting"]}],
      "exclude_zones": [{"id":"z2","label":"Deco","x":40.0,"y":22.0,"w":6.0,"h":6.0,"tasks":["*"]}],
      "excluded_ids": ["tree_014"],
      "force_included_ids": ["tree_003"],
      "custom_nodes": [{"id":"user_001","species":"fruit","x":19.2,"y":13.4,"note":"custom"}],
      "type_overrides": {"tree_009": "fruit"},
      "cell_overrides": [{"gx":21,"gy":15,"kind":"blocked"}],
      "runtime_false_positives": ["tree_041"]
    })";
    EXPECT_TRUE(nav::atomic_write_text(idir / "user_overrides.json", kotlin_json).ok());

    std::int64_t rev = 1;
    nav::UserMapOverrides ov{};
    EXPECT_TRUE(nav::poll_overrides_if_updated(idir, rev, ov));
    EXPECT_EQ(rev, std::int64_t{2});
    EXPECT_EQ(ov.include_zones.size(), std::size_t{1});
    EXPECT_NEAR(ov.include_zones[0].w, 18.5, 1e-6);
    EXPECT_EQ(ov.type_overrides.at("tree_009"), std::string("fruit"));
    EXPECT_EQ(ov.cell_overrides[0].gx, 21);
    EXPECT_EQ(ov.runtime_false_positives[0], std::string("tree_041"));

    // 同 revision 不重复触发。
    EXPECT_FALSE(nav::poll_overrides_if_updated(idir, rev, ov));

    // 半写入损坏 JSON 保持旧状态。
    EXPECT_TRUE(nav::atomic_write_text(idir / "user_overrides.json", R"({"revision":99,"bad)").ok());
    EXPECT_FALSE(nav::poll_overrides_if_updated(idir, rev, ov));
    EXPECT_EQ(rev, std::int64_t{2});

    // 写回 revision=3 再次热重载成功。
    ov.revision = 3;
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());
    EXPECT_TRUE(nav::poll_overrides_if_updated(idir, rev, ov));
    EXPECT_EQ(rev, std::int64_t{3});

    // 06:00 UTC+8 每日重置边界测试：
    // 2026-12-06 21:59:59 UTC == 2026-12-07 05:59:59 UTC+8 => "2026-12-06"
    // 2026-12-06 22:00:00 UTC == 2026-12-07 06:00:00 UTC+8 => "2026-12-07"
    constexpr std::int64_t k2026_12_06_22_00_Utc = 1796594400LL;
    EXPECT_EQ(nav::compute_game_day_key_utc8(k2026_12_06_22_00_Utc - 1), std::string("2026-12-06"));
    EXPECT_EQ(nav::compute_game_day_key_utc8(k2026_12_06_22_00_Utc), std::string("2026-12-07"));

    nav::DailyProgress dp{"2026-12-06", {"tree_0001", "tree_0002"}, {}};
    EXPECT_TRUE(nav::save_daily_progress(idir / "daily_progress.json", dp).ok());
    auto dp_same = nav::load_daily_progress(idir / "daily_progress.json", "2026-12-06");
    EXPECT_TRUE(dp_same.ok());
    EXPECT_EQ(dp_same.value.completed_ids.size(), std::size_t{2});
    auto dp_next = nav::load_daily_progress(idir / "daily_progress.json", "2026-12-07");
    EXPECT_TRUE(dp_next.ok());
    EXPECT_TRUE(dp_next.value.completed_ids.empty());
    EXPECT_EQ(dp_next.value.game_day, std::string("2026-12-07"));

    // MinimapStateWriter <= 12 Hz 限频校验。
    nav::MinimapStateWriter writer(idir / "minimap_state.json", 12.0);
    nav::MinimapStateSnapshot snap{};
    snap.island_id = id1;
    snap.player_x = 4.5;
    snap.player_y = 6.2;
    snap.active_path = {{4.5, 6.2}, {5.5, 6.2}};
    bool wrote = false;
    EXPECT_TRUE(writer.publish(snap, 10.00, false, &wrote).ok());
    EXPECT_TRUE(wrote);
    EXPECT_TRUE(writer.publish(snap, 10.03, false, &wrote).ok()); // 30ms < 83.3ms -> 跳过
    EXPECT_FALSE(wrote);
    EXPECT_TRUE(writer.publish(snap, 10.09, false, &wrote).ok()); // 90ms >= 83.3ms -> 写入
    EXPECT_TRUE(wrote);
    EXPECT_EQ(writer.write_count(), 2);
}

PETIT_TEST(NavVoxelDetectorCrossSeasonAndShakenFruit) {
    // 冬季白雪底图（384x256, tile=32 -> 12x8 格）。
    petit::Image snow(384, 256, petit::PixelFormat::BGR24, 0);
    snow.fill_bgr(242, 240, 238);

    // 杂草（面积 10x10 = 100 < 0.45 * 1024 = 460 -> 应丢弃）。
    snow.fill_rect_bgr({20, 20, 10, 10}, 60, 180, 110);
    // 普通树 @ (80, 72)
    draw_synthetic_tree(snow, 80, 72, 30, false);
    // 果树 @ (176, 72)
    draw_synthetic_tree(snow, 176, 72, 30, true);
    // 同色绿顶屋（宽 90x56 = 5040 > 1.85*1024，带水平屋脊线，无居中细树干）@ (260..350, 32..88)
    snow.fill_rect_bgr({260, 32, 90, 28}, 60, 195, 145);
    snow.fill_rect_bgr({260, 60, 90, 28}, 50, 152, 112);
    // 粘连双树簇（2 棵紧挨树冠 + 2 根细暗树干峰）@ (80, 180) & (112, 180)
    snow.fill_rect_bgr({64, 164, 66, 32}, 65, 185, 135);
    snow.fill_rect_bgr({75, 196, 10, 11}, 22, 42, 72);
    snow.fill_rect_bgr({107, 196, 10, 11}, 22, 42, 72);

    // 1 格宽窄河 (gx=6, x=192..224, y=128..256) + 木桥 (gx=6, gy=5, y=160..192)。
    snow.fill_rect_bgr({192, 128, 32, 128}, 215, 175, 50);
    snow.fill_rect_bgr({192, 160, 32, 32}, 75, 125, 175);

    nav::IslandMeta meta{};
    meta.tile_size_px = 32.0;
    meta.pano_w = 384;
    meta.pano_h = 256;
    meta.grid_w = 12;
    meta.grid_h = 8;

    nav::ClassicalVoxelObjectDetector det;
    auto res = det.detect(snow.view(), meta);
    EXPECT_TRUE(res.ok());

    int plain_cnt = 0, fruit_cnt = 0, bldg_cnt = 0;
    for (const auto& o : res.value.objects) {
        if (o.species == "plain") ++plain_cnt;
        else if (o.species == "fruit") ++fruit_cnt;
        else if (o.species == "building") ++bldg_cnt;
    }
    EXPECT_EQ(fruit_cnt, 1);
    EXPECT_EQ(plain_cnt, 3); // 1 单普通树 + 2 切分双树
    EXPECT_EQ(bldg_cnt, 1);
    EXPECT_EQ(res.value.grid.get(6, 4), nav::GridCellKind::NarrowRiver);
    EXPECT_EQ(res.value.grid.get(6, 5), nav::GridCellKind::Bridge);
    EXPECT_EQ(res.value.grid.get(9, 1), nav::GridCellKind::Building);

    // 夏季绿草底图跨季节验证（不依赖冬季白雪硬阈值）。
    petit::Image grass(256, 192, petit::PixelFormat::BGR24, 0);
    grass.fill_bgr(70, 165, 95);
    draw_synthetic_tree(grass, 80, 80, 30, true, 160, 140, 235); // 樱花果树相对绿草高 ΔE
    nav::IslandMeta gmeta{};
    gmeta.tile_size_px = 32.0;
    gmeta.grid_w = 8;
    gmeta.grid_h = 6;
    auto gres = det.detect(grass.view(), gmeta);
    EXPECT_TRUE(gres.ok());
    EXPECT_EQ(gres.value.objects.size(), std::size_t{1});
    EXPECT_EQ(gres.value.objects[0].species, std::string("fruit"));

    // Phase 2 OnnxVoxelObjectDetector 桩接口验证。
    nav::OnnxVoxelObjectDetector onnx_empty;
    EXPECT_FALSE(onnx_empty.is_ready());
    EXPECT_FALSE(onnx_empty.detect(snow.view(), meta).ok());

    nav::OnnxVoxelObjectDetector onnx_stub(
        [](const petit::ImageView&, const nav::IslandMeta&) {
            nav::OnnxVoxelRawOutput raw{};
            raw.mask_w = 4;
            raw.mask_h = 4;
            raw.semantic_mask.assign(16, static_cast<std::uint8_t>(nav::VoxelSemanticClass::Walkable));
            raw.semantic_mask[5] = static_cast<std::uint8_t>(nav::VoxelSemanticClass::Cliff1);
            raw.boxes.push_back({nav::VoxelSemanticClass::TreeFruit, 64.0, 64.0, 32.0, 32.0, 0.96});
            return petit::Result<nav::OnnxVoxelRawOutput>::success(std::move(raw));
        });
    EXPECT_TRUE(onnx_stub.is_ready());
    auto ores = onnx_stub.detect(snow.view(), meta);
    EXPECT_TRUE(ores.ok());
    EXPECT_EQ(ores.value.objects.size(), std::size_t{1});
    EXPECT_EQ(ores.value.objects[0].species, std::string("fruit"));
    EXPECT_EQ(ores.value.grid.get(1, 1), nav::GridCellKind::Cliff1);

    // 摇光果树防退化合并（shift=+0.2, 距离 <= 0.45 格）。
    nav::MapObject prev_fruit{};
    prev_fruit.id = "tree_0007";
    prev_fruit.species = "fruit";
    prev_fruit.has_fruit_now = true;
    prev_fruit.x = 10.0;
    prev_fruit.y = 8.0;

    nav::MapObject prev_gone{};
    prev_gone.id = "tree_0008";
    prev_gone.species = "plain";
    prev_gone.x = 2.0;
    prev_gone.y = 2.0;

    nav::MapObject fresh_shaken{};
    fresh_shaken.id = "tree_0001";
    fresh_shaken.species = "plain"; // 果已摇光，斑点消失
    fresh_shaken.has_fruit_now = false;
    fresh_shaken.x = 9.95; // + shift (0.2, 0.0) => 10.15, dist = 0.15 <= 0.45
    fresh_shaken.y = 8.05;

    nav::MapObject fresh_new{};
    fresh_new.id = "tree_0002";
    fresh_new.species = "plain";
    fresh_new.x = 15.0;
    fresh_new.y = 12.0;

    const auto merged = nav::merge_incremental_objects(
        {prev_fruit, prev_gone}, {fresh_shaken, fresh_new}, {0.2, 0.0}, 0.45);
    EXPECT_EQ(merged.size(), std::size_t{3});
    EXPECT_EQ(merged[0].id, std::string("tree_0007"));
    EXPECT_EQ(merged[0].species, std::string("fruit"));
    EXPECT_FALSE(merged[0].has_fruit_now);
    EXPECT_FALSE(merged[0].removed);
    EXPECT_EQ(merged[1].id, std::string("tree_0008"));
    EXPECT_TRUE(merged[1].removed);
    EXPECT_EQ(merged[2].species, std::string("plain"));
    EXPECT_TRUE(merged[2].id != "tree_0007" && merged[2].id != "tree_0008");
}

PETIT_TEST(NavOrangeArrowSnowVoAndSoftAnchor) {
    // 亮橙色像素 BGR=(15, 128, 255): H≈14 ∈ [6,21], S≈240, V=255, LAB_a_u8>155, LAB_b_u8>185。
    for (double target_yaw : {0.0, 90.0, -90.0, 180.0}) {
        petit::Image img(240, 200, petit::PixelFormat::BGR24, 220);
        // 放一个橙色正方形干扰物，验证等腰三角几何过滤掉它。
        img.fill_rect_bgr({16, 16, 20, 20}, 15, 128, 255);
        draw_isosceles_triangle(img, 120.0, 100.0, target_yaw, 22.0, 10.0, 11.0, 15, 128, 255);
        const auto hit = nav::detect_map_player_arrow(img.view(), {}, "", 18.0);
        EXPECT_TRUE(hit.has_value());
        EXPECT_NEAR(nav::angle_diff_deg(hit->yaw_deg, target_yaw), 0.0, 6.0);
        const double rad = hit->yaw_deg * nav::kDegToRad;
        EXPECT_NEAR(hit->foot_px.x, hit->centroid_px.x - std::sin(rad) * 18.0, 0.5);
        EXPECT_NEAR(hit->foot_px.y, hit->centroid_px.y + std::cos(rad) * 18.0, 0.5);
    }

    // 好友岛双橙三角 OCR 消歧。
    petit::Image multi(320, 200, petit::PixelFormat::BGR24, 220);
    draw_isosceles_triangle(multi, 80.0, 110.0, 0.0, 20.0, 10.0, 10.0, 15, 128, 255);
    draw_isosceles_triangle(multi, 230.0, 110.0, 90.0, 20.0, 10.0, 10.0, 15, 128, 255);
    auto ocr_cb = [](const petit::ImageView&, const petit::Rect& roi) -> std::string {
        return (roi.center().x > 150) ? "PLAYER_SELF" : "FRIEND_OTHER";
    };
    const auto picked = nav::detect_map_player_arrow(multi.view(), ocr_cb, "PLAYER_SELF", 16.0);
    EXPECT_TRUE(picked.has_value());
    EXPECT_TRUE(picked->centroid_px.x > 180.0);
    EXPECT_EQ(picked->matched_name, std::string("PLAYER_SELF"));

    // 纯白雪地低纹理 VO 权重平滑归 0，且 StallDetector 不误判撞墙。
    nav::VisualOdometry2D vo;
    petit::Image blank_snow(240, 180, petit::PixelFormat::BGR24, 245);
    const auto snow_obs = vo.estimate(blank_snow.view(), blank_snow.view());
    EXPECT_NEAR(snow_obs.w_vo, 0.0, 1e-6);
    EXPECT_FALSE(snow_obs.valid);

    nav::StallDetector stall(4, 1.2, 0.15);
    for (int i = 0; i < 8; ++i) {
        EXPECT_FALSE(stall.update(true, snow_obs));
    }

    // 高纹理平移帧 VO 有效且 w_vo ∈ (0.15, 0.85]。
    const petit::Image world = make_textured_canvas(320, 240);
    const petit::Image f0 = world.crop({30, 30, 240, 180});
    const petit::Image f1 = world.crop({22, 26, 240, 180}); // 画面内容平移 (+8, +4)
    const auto tex_obs = vo.estimate(f0.view(), f1.view());
    EXPECT_TRUE(tex_obs.valid);
    EXPECT_TRUE(tex_obs.w_vo > 0.15 && tex_obs.w_vo <= 0.85);
    EXPECT_NEAR(tex_obs.dx_px, 8.0, 1.5);
    EXPECT_NEAR(tex_obs.dy_px, 4.0, 1.5);

    // 高纹理静止帧连续触发 StallDetector。
    const auto static_obs = vo.estimate(f0.view(), f0.view());
    EXPECT_TRUE(static_obs.valid);
    for (int i = 0; i < 3; ++i) EXPECT_FALSE(stall.update(true, static_obs));
    EXPECT_TRUE(stall.update(true, static_obs));

    // PoseEstimator2D 运动学 + 软锚定 0.45 * min_neighbor_dist 硬门限守卫。
    nav::CalibrationData calib{};
    calib.v_walk = 4.0;
    nav::PoseEstimator2D pe_snow, pe_tex;
    pe_snow.reset(10.0, 10.0, 90.0, 0.5, 5.0); // 朝东 (+x)
    pe_tex.reset(10.0, 10.0, 90.0, 0.5, 5.0);
    nav::MotionCommand cmd{0.5, true, false, 0.0, 1.0, 0.0};
    pe_snow.predict_and_fuse(cmd, &snow_obs, calib);
    EXPECT_NEAR(pe_snow.pose().x, 12.0, 1e-6);
    EXPECT_NEAR(pe_snow.pose().y, 10.0, 1e-6);

    nav::VoObservation good_vo{};
    good_vo.valid = true;
    good_vo.w_vo = 0.80;
    good_vo.dy_px = 2.0 / calib.px_to_tile_vo; // 相机前进 2 tiles
    pe_tex.predict_and_fuse(cmd, &good_vo, calib);
    EXPECT_TRUE(pe_snow.pose().sigma_xy > pe_tex.pose().sigma_xy);

    // min_neighbor_dist = 2.0 => 门限 = 0.45 * 2.0 = 0.90。
    nav::PoseEstimator2D pe;
    pe.reset(10.0, 10.0, 0.0, 0.92, 5.0); // 0.92 >= 0.90 -> 必须拒绝！
    EXPECT_FALSE(pe.try_soft_anchor({11.0, 10.0}, 2.0, 0.6));
    EXPECT_NEAR(pe.pose().x, 10.0, 1e-9);

    pe.reset(10.0, 10.0, 0.0, 0.88, 5.0); // 0.88 < 0.90 -> 允许软锚定 α=0.6
    EXPECT_TRUE(pe.try_soft_anchor({11.0, 10.0}, 2.0, 0.6));
    EXPECT_NEAR(pe.pose().x, 10.6, 1e-9);
    EXPECT_TRUE(pe.pose().sigma_xy < 0.88);

    // ReprobePolicy 默认值与定向 0~2 次拖拽 + EMA 标定。
    nav::ReprobePolicy pol;
    EXPECT_EQ(pol.targets_per_reprobe(), 7);
    EXPECT_NEAR(pol.sigma_reprobe_thresh(), 1.6, 1e-9);
    EXPECT_EQ(pol.evaluate({0.5, 6, 0, false, false}), nav::ReprobeReason::None);
    EXPECT_EQ(pol.evaluate({0.5, 7, 0, false, false}), nav::ReprobeReason::TargetInterval);
    EXPECT_EQ(pol.evaluate({1.6, 0, 0, false, false}), nav::ReprobeReason::SigmaExceeded);
    EXPECT_EQ(pol.evaluate({0.2, 0, 2, false, false}), nav::ReprobeReason::JumpFailures);
    EXPECT_EQ(pol.evaluate({0.2, 0, 0, true, false}), nav::ReprobeReason::Stalled);
    EXPECT_EQ(pol.evaluate({0.2, 0, 0, false, true}), nav::ReprobeReason::TargetMissing);

    nav::IslandMeta mmeta{};
    mmeta.tile_size_px = 32.0;
    mmeta.pano_w = 3000;
    mmeta.pano_h = 1800;
    EXPECT_EQ(nav::plan_directed_map_swipes(mmeta.px_to_tile(1500, 900), mmeta).size(), std::size_t{0});
    const auto sw1 = nav::plan_directed_map_swipes(mmeta.px_to_tile(2100, 900), mmeta);
    EXPECT_EQ(sw1.size(), std::size_t{1});
    EXPECT_TRUE(sw1[0].from.x > sw1[0].to.x); // 向东看 -> 手指向左滑
    const auto sw2 = nav::plan_directed_map_swipes(mmeta.px_to_tile(2900, 1700), mmeta);
    EXPECT_EQ(sw2.size(), std::size_t{2});

    const double old_v = calib.v_walk;
    nav::ema_update_calibration(calib, 4.0, 5.0, 20.0, 24.0, 0.5);
    EXPECT_TRUE(calib.v_walk > old_v && calib.v_walk < 5.0);
    EXPECT_TRUE(calib.deg_per_camera_px > 0.25);
}

PETIT_TEST(NavRoutePlannerAStarBlacklistFilterAndTsp) {
    // 10x7 栅格：x=5 处宽河阻断，y=2 为窄河（可跳 cost=3.5），y=6 为木桥（cost=1.0）。
    nav::GridData gd{};
    gd.width = 10;
    gd.height = 7;
    gd.cells.assign(70, static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int y = 0; y < 7; ++y) {
        gd.set(5, y, nav::GridCellKind::WaterDeep);
    }
    gd.set(5, 2, nav::GridCellKind::NarrowRiver);
    gd.set(5, 6, nav::GridCellKind::Bridge);

    nav::WeightedTraversableGrid wgrid(gd);
    // cell_overrides 封堵一个无关格再恢复。
    wgrid.apply_cell_overrides({{1, 1, "blocked"}});
    EXPECT_FALSE(wgrid.is_walkable(1, 1));
    wgrid.apply_cell_overrides({{1, 1, "walkable"}});
    EXPECT_TRUE(wgrid.is_walkable(1, 1));

    // 从 (4,2) 到 (6,2)：直接跳窄河 (4,2)->(5,2)->(6,2) 代价 4.5 < 绕桥 y=6。
    const auto p1 = nav::plan_path_astar(wgrid, {4, 2}, {6, 2}, false);
    EXPECT_TRUE(p1.found);
    EXPECT_NEAR(p1.total_cost, 4.5, 1e-6);
    EXPECT_TRUE(p1.waypoints[1].jump);

    // 连续 2 次跳跃失败动态封边 -> 迫使 A* 自动绕走木桥 y=6！
    const nav::GridEdge jedge{4, 2, 5, 2};
    EXPECT_FALSE(wgrid.record_jump_failure(jedge));
    EXPECT_FALSE(wgrid.is_edge_blacklisted(jedge));
    EXPECT_TRUE(wgrid.record_jump_failure(jedge));
    EXPECT_TRUE(wgrid.is_edge_blacklisted(jedge));

    const auto p2 = nav::plan_path_astar(wgrid, {4, 2}, {6, 2}, false);
    EXPECT_TRUE(p2.found);
    bool crossed_bridge = false;
    for (const auto& wp : p2.waypoints) {
        if (wp.gx == 5 && wp.gy == 6) crossed_bridge = true;
        EXPECT_FALSE(wp.gx == 5 && wp.gy == 2);
    }
    EXPECT_TRUE(crossed_bridge);

    // select_approach_xy 避开双树夹缝挑选开放通道格。
    nav::GridData og{};
    og.width = 7;
    og.height = 7;
    og.cells.assign(49, static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    og.set(3, 3, nav::GridCellKind::Trunk);
    og.set(1, 3, nav::GridCellKind::Trunk);
    og.set(2, 2, nav::GridCellKind::Building);
    og.set(2, 4, nav::GridCellKind::Building);
    nav::WeightedTraversableGrid owg(og);
    nav::MapObject tree{};
    tree.id = "tree_c";
    tree.x = 3.5;
    tree.y = 3.5;
    tree.trunk_x = 3.5;
    tree.trunk_y = 3.5;
    const auto spot = nav::select_approach_xy(owg, tree);
    EXPECT_TRUE(spot.has_value());
    EXPECT_FALSE(spot->gx == 2 && spot->gy == 3); // 避开 (2,3) 夹缝

    // filter_targets_with_overrides 严格优先级验证（含 "只砍框选区域"）。
    std::vector<nav::MapObject> objs = {
        {"t_in", "plain", false, 15.0, 10.0, 15.0, 10.0, 15.0, 11.0},
        {"t_out", "plain", false, 2.0, 2.0, 2.0, 2.0, 2.0, 3.0},
        {"t_done", "plain", false, 16.0, 10.0, 16.0, 10.0, 16.0, 11.0},
        {"t_excl", "plain", false, 17.0, 10.0, 17.0, 10.0, 17.0, 11.0},
        {"t_force", "plain", false, 1.0, 1.0, 1.0, 1.0, 1.0, 2.0},     // 框外+误标但 force_included
        {"t_excl_zone", "plain", false, 20.0, 10.0, 20.0, 10.0, 20.0, 11.0},
        {"t_fp", "plain", false, 14.0, 10.0, 14.0, 10.0, 14.0, 11.0},
        {"t_retype", "plain", false, 13.0, 10.0, 13.0, 10.0, 13.0, 11.0},
        {"b_house", "building", false, 15.0, 12.0, 15.0, 12.0, 15.0, 12.0},
    };
    nav::UserMapOverrides ov{};
    ov.include_zones = {
        {"z1", "Orchard", 10.0, 8.0, 15.0, 6.0, {"woodcutting"}},
        {"z_fish", "OtherTask", 0.0, 0.0, 5.0, 5.0, {"fishing"}}, // 不匹配 woodcutting
    };
    ov.exclude_zones = {{"z2", "Deco", 19.0, 9.0, 3.0, 3.0, {"*"}}};
    ov.excluded_ids = {"t_excl"};
    ov.force_included_ids = {"t_force"};
    ov.custom_nodes = {{"user_001", "fruit", 18.0, 10.0, ""}};
    ov.type_overrides = {{"t_retype", "fruit"}};
    ov.runtime_false_positives = {"t_fp", "t_force"};

    const auto f_all = nav::filter_targets_with_overrides(objs, ov, "woodcutting", {"t_done"}, "all");
    const std::set<std::string> got(f_all.active_ids.begin(), f_all.active_ids.end());
    EXPECT_TRUE(got.count("t_in") == 1);
    EXPECT_TRUE(got.count("t_force") == 1);
    EXPECT_TRUE(got.count("user_001") == 1);
    EXPECT_TRUE(got.count("t_retype") == 1);
    EXPECT_TRUE(got.count("t_out") == 0);
    EXPECT_TRUE(got.count("t_done") == 0);
    EXPECT_TRUE(got.count("t_excl") == 0);
    EXPECT_TRUE(got.count("t_excl_zone") == 0);
    EXPECT_TRUE(got.count("t_fp") == 0);
    EXPECT_TRUE(got.count("b_house") == 0);

    // 验证 type_overrides 生效（fruit_only 仅保留 user_001 与 t_retype）。
    const auto f_fruit = nav::filter_targets_with_overrides(objs, ov, "woodcutting", {"t_done"}, "fruit_only");
    EXPECT_EQ(f_fruit.active_ids.size(), std::size_t{2});

    // 分区 TSP + 2-opt：跨窄河两侧聚类应先清完左侧再跨河。
    nav::GridData tg{};
    tg.width = 12;
    tg.height = 8;
    tg.cells.assign(96, static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    for (int y = 0; y < 8; ++y) tg.set(6, y, nav::GridCellKind::NarrowRiver);
    nav::WeightedTraversableGrid twg(tg);
    std::vector<nav::MapObject> tsp_targets = {
        {"R1", "plain", false, 8.5, 1.5, 8.5, 1.5, 8.5, 1.5},
        {"L1", "plain", false, 1.5, 6.5, 1.5, 6.5, 1.5, 6.5},
        {"L2", "plain", false, 4.5, 1.5, 4.5, 1.5, 4.5, 1.5},
        {"L3", "plain", false, 1.5, 1.5, 1.5, 1.5, 1.5, 1.5},
        {"R2", "plain", false, 10.5, 6.5, 10.5, 6.5, 10.5, 6.5},
    };
    const auto plan = nav::plan_partitioned_tsp(twg, {1.5, 0.5}, tsp_targets);
    EXPECT_EQ(plan.cluster_count, 2);
    EXPECT_EQ(plan.ordered_ids.size(), std::size_t{5});
    // 前 3 个必全在左侧（L*），后 2 个全在右侧（R*）。
    for (int i = 0; i < 3; ++i) EXPECT_EQ(plan.ordered_ids[static_cast<std::size_t>(i)][0], 'L');
    for (int i = 3; i < 5; ++i) EXPECT_EQ(plan.ordered_ids[static_cast<std::size_t>(i)][0], 'R');

    // max_targets 截断。
    const auto cut = nav::plan_partitioned_tsp(twg, {1.5, 0.5}, tsp_targets, 2);
    EXPECT_EQ(cut.ordered_ids.size(), std::size_t{2});
}

PETIT_TEST(NavActionsInitUpdateWoodcuttingAndProbe) {
    NavTempDir tmp("actions");

    // 合成 320x180 地图帧（含 1 棵果树与 1 个亮橙三角），快速跑完单瓦片 init -> update -> woodcutting。
    auto build_map_frame = [](bool has_fruit) {
        petit::Image img(320, 180, petit::PixelFormat::BGR24, 0);
        img.fill_bgr(242, 240, 238);
        draw_synthetic_tree(img, 120, 80, 30, has_fruit);
        draw_isosceles_triangle(img, 200.0, 90.0, 0.0, 16.0, 8.0, 8.0, 15, 128, 255);
        return img;
    };

    const petit::Image map_with_fruit = build_map_frame(true);
    const petit::Image map_shaken = build_map_frame(false);

    // 1. Shizuku 多指模式执行 PetitIslandMapInit：验证双指捏合 contact 0 & 1 且退出 0 残留。
    NavFakeClock clk;
    NavMockTouch touch_be;
    petit::TouchGuard tg_shizuku(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    NavScriptFrames frames_init([&](int) { return map_with_fruit; });
    NavScriptOcr ocr_init([](const petit::Rect&) -> std::vector<petit::OcrHit> {
        return {{"TestIsle", {40, 24, 120, 30}, 0.99}};
    });
    std::vector<std::string> logs;
    petit::TaskContext ctx{};
    ctx.frames = &frames_init;
    ctx.touch = &tg_shizuku;
    ctx.ocr = &ocr_init;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    nav::IslandMapInitConfig icfg{};
    icfg.pi_root = tmp.path;
    icfg.grid_cols = 1;
    icfg.grid_rows = 1;
    icfg.run_auto_calibration = false;
    EXPECT_TRUE(petit::run_island_map_init(ctx, icfg));
    EXPECT_EQ(tg_shizuku.active_count(), 0);
    EXPECT_TRUE(touch_be.max_contact_seen >= 1); // 执行了双指捏合

    // 检查是否点击了 (62,34) 与 (1212,46) 且发出了 @@PETIT:METRIC@@。
    bool saw_phone = false, saw_close = false, saw_metric = false;
    for (const auto& op : touch_be.ops) {
        if (op.kind == "click" && op.x1 == 62 && op.y1 == 34) saw_phone = true;
        if (op.kind == "click" && op.x1 == 1212 && op.y1 == 46) saw_close = true;
    }
    for (const auto& line : logs) {
        if (line.rfind("@@PETIT:METRIC@@ ", 0) == 0) {
            auto jp = petit::parse_json(line.substr(17));
            EXPECT_TRUE(jp.ok() && jp.value.is_object());
            EXPECT_TRUE(jp.value.contains("island_id"));
            EXPECT_TRUE(jp.value.contains("revision"));
            EXPECT_TRUE(jp.value.contains("targets_total"));
            EXPECT_TRUE(jp.value.contains("targets_done"));
            EXPECT_TRUE(jp.value.contains("active_zone_count"));
            EXPECT_TRUE(jp.value.contains("sigma_xy"));
            EXPECT_TRUE(jp.value.contains("reprobes"));
            EXPECT_TRUE(jp.value.contains("fps"));
            saw_metric = true;
        }
    }
    EXPECT_TRUE(saw_phone);
    EXPECT_TRUE(saw_close);
    EXPECT_TRUE(saw_metric);

    const auto ids = nav::list_cached_island_ids(tmp.path);
    EXPECT_EQ(ids.size(), std::size_t{1});
    const fs::path idir = nav::island_dir_path(tmp.path, ids[0]).value;

    // 写入用户框选，验证 Accessibility 单指模式下 PetitIslandMapUpdate：
    // ① 绝不发送 contact >= 1；② 发出 WARN 引导；③ 保留 user_overrides；④ 保留摇光果树！
    nav::UserMapOverrides user_ov{};
    user_ov.revision = 5;
    user_ov.island_id = ids[0];
    user_ov.excluded_ids = {"keep_me_excluded"};
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", user_ov).ok());

    NavMockTouch touch_a11y;
    petit::TouchGuard tg_a11y(touch_a11y, petit::capability_for_backend(petit::BackendMode::Accessibility));
    NavScriptFrames frames_upd([&](int) { return map_shaken; });
    std::vector<std::string> upd_logs;
    ctx.touch = &tg_a11y;
    ctx.frames = &frames_upd;
    ctx.log = [&](std::string_view m) { upd_logs.emplace_back(m); };

    nav::IslandMapUpdateConfig ucfg{};
    ucfg.pi_root = tmp.path;
    ucfg.island_id = ids[0];
    ucfg.grid_cols = 1;
    ucfg.grid_rows = 1;
    ucfg.assume_min_zoom = true;
    EXPECT_TRUE(petit::run_island_map_update(ctx, ucfg));
    EXPECT_TRUE(touch_a11y.max_contact_seen <= 0); // 严格单指！

    bool saw_warn = false;
    for (const auto& l : upd_logs) {
        if (l.rfind("[warn] ", 0) == 0) saw_warn = true;
    }
    EXPECT_TRUE(saw_warn);

    auto ov_after = nav::load_user_overrides(idir / "user_overrides.json");
    EXPECT_TRUE(ov_after.ok());
    EXPECT_EQ(ov_after.value.revision, std::int64_t{5});
    EXPECT_EQ(ov_after.value.excluded_ids[0], std::string("keep_me_excluded"));

    auto objs_after = nav::load_map_objects(idir / "objects.json");
    EXPECT_TRUE(objs_after.ok());
    EXPECT_EQ(objs_after.value.size(), std::size_t{1});
    EXPECT_EQ(objs_after.value[0].species, std::string("fruit")); // 摇光果树防退化！
    EXPECT_FALSE(objs_after.value[0].has_fruit_now);

    // 3. nav_probe_detect_json 输出合法 JSON 且检出对象、箭头与 dhash。
    const std::string pj = petit::nav_probe_detect_json(map_with_fruit.view(), "all");
    auto pjp = petit::parse_json(pj);
    EXPECT_TRUE(pjp.ok() && pjp.value.is_object());
    EXPECT_TRUE(pjp.value.find("ok")->as_bool());
    EXPECT_EQ(pjp.value.find("arrows")->as_array().size(), std::size_t{1});
    EXPECT_EQ(pjp.value.find("objects")->as_array().size(), std::size_t{1});
    EXPECT_EQ(pjp.value.find("dhash64")->as_string().size(), std::size_t{16});

    // 4. PetitAutoWoodcutting 快速跑完（通过 alternating canopy 帧差确认挥斧命中 + 写入 daily_progress）。
    petit::Image alt_a(1280, 720, petit::PixelFormat::BGR24, 240);
    petit::Image alt_b(1280, 720, petit::PixelFormat::BGR24, 240);
    alt_b.fill_rect_bgr({540, 220, 200, 180}, 40, 140, 60);
    NavScriptFrames frames_chop([&](int idx) {
        if (idx <= 2) return map_shaken;
        return (idx % 2 == 0) ? alt_a : alt_b;
    });
    ctx.frames = &frames_chop;
    ctx.touch = &tg_shizuku;
    nav::AutoWoodcuttingConfig wcfg{};
    wcfg.pi_root = tmp.path;
    wcfg.island_id = ids[0];
    wcfg.max_trees = 1;
    wcfg.hits_per_tree = 1;
    wcfg.auto_eat = false;
    wcfg.nav_timeout_per_tree_s = 10.0;
    wcfg.now_epoch_sec_override = 1796594400LL; // 2026-12-07 06:00:00 UTC+8
    EXPECT_TRUE(petit::run_auto_woodcutting(ctx, wcfg));
    EXPECT_EQ(tg_shizuku.active_count(), 0);

    auto dp_res = nav::load_daily_progress(idir / "daily_progress.json", "2026-12-07");
    EXPECT_TRUE(dp_res.ok());
    EXPECT_EQ(dp_res.value.completed_ids.size(), std::size_t{1});
}

PETIT_TEST(NavShiftedUpdateFrameAlignmentAndShakeMissGuard) {
    NavTempDir tmp("review_fixes");

    // --- (a) 增量更新偏移 (+32, -16) px 时，pano_rect / grid / objects / approach_xy 保持同一坐标系 ---
    auto make_world = [](bool with_fruit) {
        petit::Image w(448, 288, petit::PixelFormat::BGR24, 0);
        w.fill_bgr(242, 240, 238);
        // 果树 @ world (160, 120) -> prev crop(32,32) 内位于 (128, 88) = tile (4.0, 2.75)
        draw_synthetic_tree(w, 160, 120, 30, with_fruit);
        // 普通树 @ world (288, 120) -> prev crop(32,32) 内位于 (256, 88) = tile (8.0, 2.75)
        draw_synthetic_tree(w, 288, 120, 30, false);
        // 绿顶屋地标 @ world (192..282, 168..224) -> prev crop(32,32) 内位于 (160..250, 136..192)
        w.fill_rect_bgr({192, 168, 90, 28}, 60, 195, 145);
        w.fill_rect_bgr({192, 196, 90, 28}, 50, 152, 112);
        return w;
    };

    const petit::Image world_init = make_world(true);
    const petit::Image world_shaken = make_world(false);
    const petit::Image prev_crop = world_init.crop({32, 32, 320, 224});
    // 视口相对 prev_crop 平移 (+32, -16) px：new_crop(x,y) == world(x+64, y+16) == prev(x+32, y-16)
    const petit::Image shifted_new_crop = world_shaken.crop({64, 16, 320, 224});

    NavFakeClock clk;
    NavMockTouch touch_be;
    petit::TouchGuard tg(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    NavScriptOcr ocr_isle([](const petit::Rect&) -> std::vector<petit::OcrHit> {
        return {{"ShiftIsle", {40, 24, 120, 30}, 0.99}};
    });
    NavScriptFrames frames_init([&](int) { return prev_crop; });

    petit::TaskContext ctx{};
    ctx.frames = &frames_init;
    ctx.touch = &tg;
    ctx.ocr = &ocr_isle;
    ctx.clock = &clk;
    ctx.mapper = &mapper;

    nav::IslandMapInitConfig icfg{};
    icfg.pi_root = tmp.path;
    icfg.grid_cols = 1;
    icfg.grid_rows = 1;
    icfg.tile_size_px = 32.0;
    icfg.run_auto_calibration = false;
    EXPECT_TRUE(petit::run_island_map_init(ctx, icfg));

    const auto ids = nav::list_cached_island_ids(tmp.path);
    EXPECT_EQ(ids.size(), std::size_t{1});
    const fs::path idir = nav::island_dir_path(tmp.path, ids[0]).value;

    auto meta_before = nav::load_island_meta(idir / "pano_meta.json");
    auto objs_before = nav::load_map_objects(idir / "objects.json");
    EXPECT_TRUE(meta_before.ok() && objs_before.ok());

    const nav::MapObject* fruit_before = nullptr;
    for (const auto& o : objs_before.value) {
        if (o.species == "fruit") fruit_before = &o;
    }
    EXPECT_TRUE(fruit_before != nullptr);
    const std::string fruit_id = fruit_before->id;
    const double fruit_x0 = fruit_before->x;
    const double fruit_y0 = fruit_before->y;

    // 写入框住旧坐标系果树的 include_zone，确保更新后坐标系一致仍能命中。
    nav::UserMapOverrides ov{};
    ov.revision = 2;
    ov.island_id = ids[0];
    ov.include_zones = {{"z_fruit", "F", fruit_x0 - 0.6, fruit_y0 - 0.6, 1.2, 1.2, {"woodcutting"}}};
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());

    // 执行偏移 (+32, -16) px 的增量更新。
    NavScriptFrames frames_upd([&](int) { return shifted_new_crop; });
    ctx.frames = &frames_upd;
    nav::IslandMapUpdateConfig ucfg{};
    ucfg.pi_root = tmp.path;
    ucfg.island_id = ids[0];
    ucfg.grid_cols = 1;
    ucfg.grid_rows = 1;
    ucfg.tile_size_px = 32.0;
    EXPECT_TRUE(petit::run_island_map_update(ctx, ucfg));

    auto meta_after = nav::load_island_meta(idir / "pano_meta.json");
    auto pano_after = petit::load_png_file(idir / "pano_rect.png");
    auto grid_after = nav::load_grid_bin(idir / "grid.bin");
    auto objs_after = nav::load_map_objects(idir / "objects.json");
    EXPECT_TRUE(meta_after.ok() && pano_after.ok() && grid_after.ok() && objs_after.ok());

    // 1) pano_meta 原点与画布尺寸保持不变。
    EXPECT_NEAR(meta_after.value.origin_px_x, meta_before.value.origin_px_x, 1e-6);
    EXPECT_NEAR(meta_after.value.origin_px_y, meta_before.value.origin_px_y, 1e-6);
    EXPECT_EQ(pano_after.value.width(), prev_crop.width());
    EXPECT_EQ(pano_after.value.height(), prev_crop.height());
    EXPECT_EQ(meta_after.value.grid_w, meta_before.value.grid_w);
    EXPECT_EQ(meta_after.value.grid_h, meta_before.value.grid_h);

    // 2) pano_rect.png 在旧果树像素位置 (128, 88) 仍为树冠绿（未发生 (+32,-16) 撕裂），且红果斑点已更新为摇光绿。
    const std::uint8_t* gp = pano_after.value.ptr(128, 88);
    EXPECT_TRUE(gp[1] > gp[0] + 50 && gp[1] > 150);

    // 3) objects.json 保持稳定 ID、摇光果树 species="fruit"/has_fruit_now=false、tile 坐标未漂移、approach_xy 与 grid.bin 对齐。
    const nav::MapObject* fruit_after = nullptr;
    for (const auto& o : objs_after.value) {
        if (o.id == fruit_id) fruit_after = &o;
    }
    EXPECT_TRUE(fruit_after != nullptr);
    EXPECT_FALSE(fruit_after->removed);
    EXPECT_EQ(fruit_after->species, std::string("fruit"));
    EXPECT_FALSE(fruit_after->has_fruit_now);
    EXPECT_NEAR(fruit_after->x, fruit_x0, 0.25);
    EXPECT_NEAR(fruit_after->y, fruit_y0, 0.25);

    const nav::WeightedTraversableGrid wg_after(grid_after.value);
    const int tgx = static_cast<int>(std::floor(fruit_after->trunk_x));
    const int tgy = static_cast<int>(std::floor(fruit_after->trunk_y));
    EXPECT_EQ(wg_after.cell_kind(tgx, tgy), nav::GridCellKind::Trunk);
    const int agx = static_cast<int>(std::floor(fruit_after->approach_x));
    const int agy = static_cast<int>(std::floor(fruit_after->approach_y));
    EXPECT_TRUE(wg_after.is_walkable(agx, agy));
    EXPECT_TRUE(std::hypot(fruit_after->approach_x - fruit_after->trunk_x,
                           fruit_after->approach_y - fruit_after->trunk_y) <= 1.8);

    // 4) 既有 user_overrides include_zone 依然精准选中该果树。
    const auto filt = nav::filter_targets_with_overrides(objs_after.value, ov, "woodcutting", {}, "all");
    EXPECT_EQ(filt.active_ids.size(), std::size_t{1});
    EXPECT_EQ(filt.active_ids[0], fruit_id);

    // --- (b) want_shake=true 但零「摇树」胶囊点击时，confirmed_hit 必须保持 false ---
    // 将果树标记 has_fruit_now=true 供 shake_only / shake_then_chop 选中。
    auto objs_fruit_ready = objs_after.value;
    for (auto& o : objs_fruit_ready) {
        if (o.id == fruit_id) o.has_fruit_now = true;
    }
    EXPECT_TRUE(nav::save_map_objects(idir / "objects.json", objs_fruit_ready).ok());

    // 构造地图帧：玩家橙三角直接站在果树站位格附近，随后主画面始终为纯静态空白帧（无暗棕摇树胶囊，无树冠帧差）。
    petit::Image map_near(320, 224, petit::PixelFormat::BGR24, 0);
    map_near.fill_bgr(242, 240, 238);
    const nav::Vec2d app_px = meta_after.value.tile_to_px(fruit_after->approach_x, fruit_after->approach_y);
    // 朝北 yaw=0° 时 foot_y = cy + 18 => cy = app_px.y - 18
    draw_isosceles_triangle(map_near, app_px.x, app_px.y - 18.0, 0.0, 16.0, 8.0, 8.0, 15, 128, 255);
    const petit::Image empty_world(1280, 720, petit::PixelFormat::BGR24, 240);

    NavScriptOcr ocr_empty([](const petit::Rect&) { return std::vector<petit::OcrHit>{}; });
    ctx.ocr = &ocr_empty;

    for (const std::string mode : {"shake_only", "shake_then_chop"}) {
        std::error_code ec;
        fs::remove(idir / "daily_progress.json", ec);
        NavScriptFrames frames_miss([&](int idx) {
            return (idx <= 2) ? map_near : empty_world;
        });
        ctx.frames = &frames_miss;

        nav::AutoWoodcuttingConfig wcfg{};
        wcfg.pi_root = tmp.path;
        wcfg.island_id = ids[0];
        wcfg.species_mode = mode;
        wcfg.max_trees = 1;
        wcfg.hits_per_tree = 1;
        wcfg.auto_eat = false;
        wcfg.nav_timeout_per_tree_s = 6.0;
        wcfg.now_epoch_sec_override = 1796594400LL;
        EXPECT_TRUE(petit::run_auto_woodcutting(ctx, wcfg));

        // 未点击到任何摇树胶囊（且静态帧无砍树抖动）=> 不得误记为已完成！
        auto dp = nav::load_daily_progress(idir / "daily_progress.json", "2026-12-07");
        EXPECT_TRUE(!dp.ok() || dp.value.completed_ids.empty());
    }
}
