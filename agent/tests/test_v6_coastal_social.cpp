#include "test_framework.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/coastal_contour.hpp"
#include "petit/coord_mapper.hpp"
#include "petit/dialogue_detector.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/image.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/resident_catalog.hpp"
#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "petit/touch_guard.hpp"
#include "petit/water_vision.hpp"

namespace fs = std::filesystem;
namespace nav = petit::nav;

namespace {

struct V6SocialTempDir {
    fs::path path;
    explicit V6SocialTempDir(const std::string& tag) {
        static std::atomic<std::uint64_t> g_seq{1};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto seq = g_seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::temp_directory_path() /
               ("petit_v6_soc_" + tag + "_" + std::to_string(stamp) + "_" + std::to_string(seq));
        fs::create_directories(path);
    }
    ~V6SocialTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class V6SocialClock final : public petit::IClock {
public:
    double t = 300.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override { if (s > 0.0) t += s; }
};

class V6SocialTouch final : public petit::ITouchBackend {
public:
    std::vector<petit::Point> clicks;
    int ops = 0, phone_clicks = 0, map_app_clicks = 0, map_close_clicks = 0;
    bool map_open = false;

    static bool near_pt(int x, int y, int tx, int ty) { return std::abs(x - tx) <= 8 && std::abs(y - ty) <= 8; }
    bool touch_down(int, int, int, int) override { ++ops; return true; }
    bool touch_move(int, int, int, int) override { ++ops; return true; }
    bool touch_up(int) override { ++ops; return true; }
    bool swipe(int, int, int, int, int, int, int) override { ++ops; return true; }
    bool click(int x, int y, int, int) override {
        ++ops;
        clicks.push_back({x, y});
        if (near_pt(x, y, 62, 34)) { ++phone_clicks; map_open = true; }
        else if (near_pt(x, y, 282, 570)) { ++map_app_clicks; }
        else if (near_pt(x, y, 1212, 46)) { ++map_close_clicks; map_open = false; }
        return true;
    }
};

class V6SocialFrames final : public petit::IFrameSource {
public:
    explicit V6SocialFrames(std::function<petit::Image(int)> fn) : fn_(std::move(fn)) {}
    petit::Result<petit::Image> capture() override { return petit::Result<petit::Image>::success(fn_(idx_++)); }
private:
    std::function<petit::Image(int)> fn_;
    int idx_ = 0;
};

class V6SocialOcr final : public petit::IOcrProvider {
public:
    explicit V6SocialOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn) : fn_(std::move(fn)) {}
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

void fill_rect(petit::Image& img, int x0, int y0, int w, int h, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    const int rx0 = std::max(0, x0), ry0 = std::max(0, y0);
    const int rx1 = std::min(img.width(), x0 + w), ry1 = std::min(img.height(), y0 + h);
    for (int y = ry0; y < ry1; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = rx0; x < rx1; ++x) { row[x * 3 + 0] = b; row[x * 3 + 1] = g; row[x * 3 + 2] = r; }
    }
}

void fill_mask_rect(petit::Image& mask, int x0, int y0, int w, int h, std::uint8_t val = 255) {
    const int rx0 = std::max(0, x0), ry0 = std::max(0, y0);
    const int rx1 = std::min(mask.width(), x0 + w), ry1 = std::min(mask.height(), y0 + h);
    for (int y = ry0; y < ry1; ++y) {
        std::uint8_t* row = mask.row(y);
        for (int x = rx0; x < rx1; ++x) row[x] = val;
    }
}

petit::Image make_dialogue_bubble_frame(const petit::CoordMapper& mapper) {
    petit::Image img = make_solid_bgr(1280, 720, 62, 118, 66);
    const petit::Rect bi = mapper.roi("bubble_interior");
    fill_rect(img, bi.x, bi.y, bi.w, bi.h, 212, 234, 236);
    fill_rect(img, bi.x + 12, bi.y + 12, std::min(bi.w - 24, 160), 10, 52, 52, 52);
    return img;
}

petit::Image make_text_input_modal_frame() {
    petit::Image img = make_solid_bgr(1280, 720, 48, 80, 52);
    fill_rect(img, 410, 220, 460, 210, 200, 235, 246);
    return img;
}

void draw_player_arrow_bgr(petit::Image& img, double cx, double cy) {
    // 朝正北 (yaw=0°) 等腰亮橙三角，质心位于 (cx, cy)。
    const nav::Vec2d v0{cx, cy - 16.0}, v1{cx + 8.0, cy + 8.0}, v2{cx - 8.0, cy + 8.0};
    auto cross = [](nav::Vec2d a, nav::Vec2d c, nav::Vec2d p) {
        return (c.x - a.x) * (p.y - a.y) - (c.y - a.y) * (p.x - a.x);
    };
    const int x0 = std::max(0, static_cast<int>(cx) - 9), x1 = std::min(img.width() - 1, static_cast<int>(cx) + 9);
    const int y0 = std::max(0, static_cast<int>(cy) - 17), y1 = std::min(img.height() - 1, static_cast<int>(cy) + 9);
    for (int y = y0; y <= y1; ++y) {
        std::uint8_t* row = img.row(y);
        for (int x = x0; x <= x1; ++x) {
            const nav::Vec2d p{static_cast<double>(x), static_cast<double>(y)};
            const double c0 = cross(v0, v1, p), c1 = cross(v1, v2, p), c2 = cross(v2, v0, p);
            if ((c0 >= 0.0 && c1 >= 0.0 && c2 >= 0.0) || (c0 <= 0.0 && c1 <= 0.0 && c2 <= 0.0)) {
                row[x * 3 + 0] = 15; row[x * 3 + 1] = 135; row[x * 3 + 2] = 250;
            }
        }
    }
}

fs::path create_cached_island(const fs::path& pi_root,
                              const std::string& island_id,
                              const nav::GridData& grid) {
    const auto dir_res = nav::island_dir_path(pi_root, island_id);
    EXPECT_TRUE(dir_res.ok());
    const fs::path idir = dir_res.value;
    fs::create_directories(idir);

    nav::IslandMeta meta{};
    meta.island_id = island_id;
    meta.display_name = "SynthSocialIsle";
    meta.tile_size_px = grid.tile_size_px;
    meta.grid_w = grid.width;
    meta.grid_h = grid.height;
    meta.pano_w = static_cast<int>(std::lround(grid.width * grid.tile_size_px));
    meta.pano_h = static_cast<int>(std::lround(grid.height * grid.tile_size_px));
    meta.updated_at = 1770002222;

    nav::CalibrationData calib{};
    calib.arrow_foot_offset_px = 0.0;
    calib.v_walk = 3.2;
    calib.deg_per_camera_px = 0.25;

    EXPECT_TRUE(nav::save_island_meta(idir / "pano_meta.json", meta).ok());
    EXPECT_TRUE(nav::save_grid_bin(idir / "grid.bin", grid, true).ok());
    EXPECT_TRUE(nav::save_calibration(idir / "calibration.json", calib).ok());
    nav::MapObject tree{};
    tree.id = "tree_0001";
    tree.species = "plain";
    tree.x = 6.5;
    tree.y = 6.5;
    tree.trunk_x = 6.5;
    tree.trunk_y = 6.5;
    EXPECT_TRUE(nav::save_map_objects(idir / "objects.json", {tree}).ok());
    nav::UserMapOverrides ov{};
    ov.island_id = island_id;
    ov.revision = 1;
    EXPECT_TRUE(nav::save_user_overrides(idir / "user_overrides.json", ov).ok());
    return idir;
}

} // namespace

// ============================================================================
// 1. 精确 L2 EDT、2D 等高线海岸纯追踪（过滤内陆水洼）与转向律
// ============================================================================

PETIT_TEST(V6EdtL2AndCoastalContour2D) {
    // 1. compute_edt_l2 与暴力 O(W^2*H^2) 精确 L2 逐像素误差 < 1e-4。
    constexpr int kW = 36;
    constexpr int kH = 28;
    petit::Image blocked(kW, kH, petit::PixelFormat::Gray8, 0);
    fill_mask_rect(blocked, 0, 0, 4, kH, 255);
    fill_mask_rect(blocked, 18, 10, 5, 4, 255);
    blocked.row(22)[30] = 255;

    const std::vector<float> edt = petit::compute_edt_l2(blocked.view());
    EXPECT_EQ(edt.size(), static_cast<std::size_t>(kW * kH));

    std::vector<std::pair<int, int>> obs;
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            if (blocked.row(y)[x] != 0) obs.emplace_back(x, y);
        }
    }
    double max_err = 0.0;
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            double best = 1e18;
            for (const auto& [ox, oy] : obs) {
                const double d = std::hypot(static_cast<double>(x - ox), static_cast<double>(y - oy));
                if (d < best) best = d;
            }
            max_err = std::max(max_err, std::abs(static_cast<double>(edt[static_cast<std::size_t>(y * kW + x)]) - best));
        }
    }
    EXPECT_TRUE(max_err < 1e-4);

    // 2. plan_coastal_contour_2d：左侧触边外海 + 右侧近距内陆水洼 -> 仅沿触边外海规划有向巡逻轨。
    petit::Image ocean(320, 180, petit::PixelFormat::Gray8, 0);
    fill_mask_rect(ocean, 0, 0, 82, 180, 255);     // 左侧触边外海 (x_720 = 0..328)
    fill_mask_rect(ocean, 165, 85, 28, 28, 255);   // 未触屏边的内陆孤立水洼（更接近角色 x=640）
    const auto plan = petit::plan_coastal_contour_2d(
        ocean.view(), petit::OceanSide::Left, {}, 55.0, 165.0, 280.0, 640.0, 420.0);
    EXPECT_TRUE(plan.has_value());
    EXPECT_EQ(plan->ocean_side, petit::OceanSide::Left);
    // 巡逻轨应落在左侧外海向右偏置 ~55px 处 (328 + 55 ≈ 383)，绝不被 x_720≈660..772 的内陆水洼吸走。
    EXPECT_TRUE(plan->nearest_x_720 > 330.0 && plan->nearest_x_720 < 440.0);
    EXPECT_TRUE(plan->target_y_720 < 420.0);
    EXPECT_TRUE(plan->arc_ahead_px > 40.0);

    // 3. contour_2d_steer_step：死区、>55° 原地转向、反号阻尼 vs 同号持续过弯增益。
    const auto dead = petit::contour_2d_steer_step(petit::OceanSide::Left, 4.0, 3.0);
    EXPECT_FALSE(dead.need_pivot);
    EXPECT_EQ(dead.dx, 0);

    const auto pivot = petit::contour_2d_steer_step(petit::OceanSide::Left, -68.0, -30.0);
    EXPECT_TRUE(pivot.need_pivot);
    EXPECT_TRUE(pivot.turning_seaward);
    EXPECT_TRUE(pivot.dx < -150);

    const auto osc = petit::contour_2d_steer_step(petit::OceanSide::Left, 24.0, -18.0);
    const auto sus = petit::contour_2d_steer_step(petit::OceanSide::Left, 24.0, 20.0);
    EXPECT_FALSE(osc.need_pivot);
    EXPECT_FALSE(sus.need_pivot);
    EXPECT_TRUE(std::abs(sus.dx) > std::abs(osc.dx));
}

// ============================================================================
// 2. 半岛对岸海面过滤、凹湾转向门控、弧线前向位移、远海地平线与 S-curve 掉头
// ============================================================================

PETIT_TEST(V6ShorelineEdgeConcaveBayHorizonAndSmoothTurn) {
    // 1. row_shoreline_edge_720（通过 analyze_coastline 公开接口测试）：
    // 左海巡逻时，半岛对岸从右侧绕入甚至越过画面中线的海面必须被忽略，仍紧跟左侧海岸。
    petit::Image pen_mask(320, 180, petit::PixelFormat::Gray8, 0);
    fill_mask_rect(pen_mask, 0, 25, 70, 125, 255);    // 左侧巡逻海面 (edge_720 ≈ 276)
    fill_mask_rect(pen_mask, 145, 25, 175, 125, 255); // 半岛右侧对岸绕入过中线的海面（距左海 >= sep_px）
    const auto ca = petit::analyze_coastline(pen_mask.view(), petit::OceanSide::Left, 165.0);
    EXPECT_TRUE(ca.ahead_edge_x_720.has_value());
    EXPECT_TRUE(*ca.ahead_edge_x_720 >= 250.0 && *ca.ahead_edge_x_720 <= 310.0);

    // 2. apply_concave_bay_steering：脚前走廊+前方海面双受阻输出 >=230 原地过弯；仅远海顶带温和偏航 165。
    const double hard_bay = petit::apply_concave_bay_steering(
        petit::OceanSide::Left, 20.0, /*front=*/0.62, /*corridor=*/0.50, /*inward_bend=*/80.0);
    EXPECT_TRUE(hard_bay >= 230.0);
    const double soft_far = petit::apply_concave_bay_steering(
        petit::OceanSide::Left, 20.0, /*front=*/0.72, /*corridor=*/0.05, /*inward_bend=*/20.0);
    EXPECT_NEAR(soft_far, 165.0, 1e-6);
    const double unchanged = petit::apply_concave_bay_steering(
        petit::OceanSide::Left, 20.0, /*front=*/0.20, /*corridor=*/0.05, /*inward_bend=*/10.0);
    EXPECT_NEAR(unchanged, 20.0, 1e-6);

    // 3. curved_forward_progress_px 半角弧线前向位移还原。
    EXPECT_NEAR(petit::curved_forward_progress_px(0.0, 10.0, 0.0), 10.0, 1e-6);
    // angle=60° -> half=30°, dx=-5, dy=10*cos(30°)=8.660254 -> 10.0。
    EXPECT_NEAR(petit::curved_forward_progress_px(-5.0, 8.6602540378, 60.0), 10.0, 1e-4);

    // 4. ahead_horizon_ocean_ratio 顶部 30% 远海带占比。
    petit::Image hor_mask(320, 180, petit::PixelFormat::Gray8, 0);
    EXPECT_NEAR(petit::ahead_horizon_ocean_ratio(hor_mask.view()), 0.0, 1e-6);
    fill_mask_rect(hor_mask, 38, 0, 244, 54, 255);
    EXPECT_TRUE(petit::ahead_horizon_ocean_ratio(hor_mask.view()) > 0.95);

    // 5. SmoothTurnServo：首拍 0.48s 后退脱墙 + 过冲后自动 Rollback 回退至最佳目标并锁定。
    petit::SmoothTurnConfig tcfg{};
    petit::SmoothTurnServo servo(petit::OceanSide::Left, tcfg, /*close_to_rock=*/true);
    double now = 10.0;
    const auto s0 = servo.step(now, petit::OceanSide::Left, 0.20, true, 0.0, 0.0);
    EXPECT_EQ(s0.action, petit::SmoothTurnAction::Backoff);
    EXPECT_NEAR(s0.backoff_s, 0.48, 1e-6);

    bool recorded_good = false;
    bool saw_rollback = false;
    bool locked = false;
    for (int i = 0; i < 40; ++i) {
        now += 0.15;
        const int prog = std::abs(servo.net_yaw_dx());
        petit::SmoothTurnStep st{};
        if (!recorded_good && prog >= tcfg.min_turn_dx) {
            // 在达标角给出一次对岸合法候选（偏航略大未直接锁定），随后模拟丢海超预算触发 Rollback。
            recorded_good = true;
            st = servo.step(now, petit::OceanSide::Right, 0.25, true, 160.0, 0.05);
        } else if (recorded_good && !saw_rollback) {
            st = servo.step(now, petit::OceanSide::None, 0.0, false, std::nullopt, 0.0);
        } else {
            st = servo.step(now, petit::OceanSide::Right, 0.25, true, 160.0, 0.05);
        }
        if (st.action == petit::SmoothTurnAction::Rollback) {
            saw_rollback = true;
            EXPECT_TRUE(st.yaw_dx > 0); // old=Left 时 turn_sign=-1，回退增量必须反号为正
        }
        if (st.action == petit::SmoothTurnAction::Locked) {
            locked = true;
            EXPECT_EQ(st.target_side, petit::OceanSide::Right);
            break;
        }
    }
    EXPECT_TRUE(recorded_good);
    EXPECT_TRUE(saw_rollback);
    EXPECT_TRUE(locked);
}

// ============================================================================
// 3. 日落沙滩顶帽红圈、防吞食预检、烹饪槽品质拦截与【焕彩】词条区分
// ============================================================================

PETIT_TEST(V6BobberTophatSunsetRedRingCookingAndRadiant) {
    // 1. red_prominence_tophat_13x13 与日落暖红沙滩细红瞄准环检出。
    petit::Image sunset = make_solid_bgr(1280, 720, 95, 125, 190); // 大片暖红背景 R-max(G,B)=65
    constexpr double kCx = 640.0;
    constexpr double kCy = 340.0;
    constexpr double kRx = 42.0;
    constexpr double kRy = 30.0;
    for (int y = 290; y <= 390; ++y) {
        std::uint8_t* row = sunset.row(y);
        for (int x = 580; x <= 700; ++x) {
            const double norm = std::hypot((x - kCx) / kRx, (y - kCy) / kRy);
            if (std::abs(norm - 1.0) <= 0.085) {
                row[x * 3 + 0] = 20;
                row[x * 3 + 1] = 28;
                row[x * 3 + 2] = 248;
            }
        }
    }
    const petit::Image tophat = petit::BobberDetector::red_prominence_tophat_13x13(sunset.view());
    EXPECT_EQ(tophat.width(), 1280);
    EXPECT_EQ(tophat.height(), 720);
    EXPECT_EQ(tophat.row(180)[300], std::uint8_t{0}); // 均匀暖红沙滩完全归零
    EXPECT_TRUE(tophat.row(static_cast<int>(kCy))[static_cast<int>(kCx + kRx)] > 100);

    petit::CoordMapper mapper(1280, 720);
    const auto red_hit = petit::BobberDetector::detect_red_land_ring(sunset.view(), mapper);
    EXPECT_TRUE(red_hit.has_value());
    EXPECT_EQ(red_hit->state, petit::BobberState::Red);
    EXPECT_NEAR(red_hit->center.x, kCx, 10.0);
    EXPECT_NEAR(red_hit->center.y, kCy, 10.0);

    // 2. 防吞食空闲守卫 is_pre_eat_hud_ready：对话气泡期间拒绝补食，纯大世界画面放行。
    V6SocialClock clk;
    V6SocialTouch tb;
    petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::TaskContext ctx{};
    ctx.touch = &guard;
    ctx.clock = &clk;
    ctx.mapper = &mapper;
    const petit::Image bubble_frame = make_dialogue_bubble_frame(mapper);
    const petit::Image clean_world = make_solid_bgr(1280, 720, 62, 118, 66);
    EXPECT_FALSE(petit::is_pre_eat_hud_ready(ctx, bubble_frame.view(), false));
    EXPECT_TRUE(petit::is_pre_eat_hud_ready(ctx, clean_world.view(), false));

    // 3. CookingDetector 食材槽分级（Normal/Blue 放行，Purple/Gold 拦截）与中性继续点 (590, 660)。
    using PxVec = std::vector<std::array<double, 3>>;
    const auto r_norm = petit::CookingDetector::classify_slot_bg_pixels(
        PxVec(20, petit::CookingDetector::kSlotSwatchNormalBgr));
    const auto r_blue = petit::CookingDetector::classify_slot_bg_pixels(
        PxVec(20, petit::CookingDetector::kSlotSwatchBlueBgr));
    const auto r_purp = petit::CookingDetector::classify_slot_bg_pixels(
        PxVec(20, petit::CookingDetector::kSlotSwatchPurpleBgr));
    const auto r_gold = petit::CookingDetector::classify_slot_bg_pixels(
        PxVec(20, petit::CookingDetector::kSlotSwatchGoldBgr));
    EXPECT_EQ(r_norm.rarity, petit::CookSlotRarity::Normal);
    EXPECT_EQ(r_blue.rarity, petit::CookSlotRarity::Blue);
    EXPECT_EQ(r_purp.rarity, petit::CookSlotRarity::Purple);
    EXPECT_EQ(r_gold.rarity, petit::CookSlotRarity::Gold);

    const petit::Point cont_pt = petit::CookingDetector::safe_continue_point(mapper);
    EXPECT_EQ(cont_pt.x, 590);
    EXPECT_EQ(cont_pt.y, 660);

    // 4. 【焕彩】个体解析绝不把「薄荷炫彩灯鱼」误判为焕彩。
    EXPECT_TRUE(petit::is_radiant_catch_text({"获得了【焕彩】锦鲤"}));
    EXPECT_FALSE(petit::is_radiant_catch_text({"获得了薄荷炫彩灯鱼"}));
    EXPECT_FALSE(petit::is_radiant_catch_text({"薄荷炫彩灯鱼"}));
    const auto info_rad = petit::extract_catch_info({"钓到了【焕彩】薄荷炫彩灯鱼"});
    EXPECT_TRUE(info_rad.is_radiant);
}

// ============================================================================
// 4. 友邻 4 对双向异体字别名 & PR #33 NPC 聊天安全护栏与严格零 PII
// ============================================================================

PETIT_TEST(V6ResidentCatalogAliasesAndNpcChatPr33) {
    // 1. 全部 4 对双向异体字别名校验。
    const std::array<std::pair<std::string_view, std::string_view>, 4> kPairs = {{
        {"萨飞里", "萨菲里"},
        {"绵朵莉", "棉朵莉"},
        {"缇卡", "媞卡"},
        {"热贝尔", "热贝儿"},
    }};
    for (const auto& [canon, var] : kPairs) {
        const auto c1 = nav::resident_name_candidates(canon);
        const auto c2 = nav::resident_name_candidates(var);
        EXPECT_EQ(c1.size(), std::size_t{2});
        EXPECT_EQ(c2.size(), std::size_t{2});
        EXPECT_TRUE(nav::text_matches_resident_name(var, canon));
        EXPECT_TRUE(nav::text_matches_resident_name(canon, var));
        EXPECT_FALSE(nav::text_matches_resident_name("无关文本", canon));
    }

    // 2. NpcChatConfig：target_preset、rounds=0 持续模式与显式名覆盖优先级。
    const auto cfg_preset = petit::NpcChatConfig::from_json(R"({"target_preset":"萨飞里","rounds":0})");
    EXPECT_EQ(cfg_preset.target_preset, std::string("萨飞里"));
    EXPECT_EQ(cfg_preset.target_name, std::string("萨飞里"));
    EXPECT_EQ(cfg_preset.rounds, 0);

    const auto cfg_ovr = petit::NpcChatConfig::from_json(
        R"({"target_preset":"萨飞里","target_name":"SynthExplicit01","rounds":"4"})");
    EXPECT_EQ(cfg_ovr.target_name, std::string("SynthExplicit01"));
    EXPECT_EQ(cfg_ovr.rounds, 4);

    petit::CoordMapper mapper(1280, 720);
    const petit::Image dlg_frame = make_dialogue_bubble_frame(mapper);
    const petit::Image modal_frame = make_text_input_modal_frame();
    const petit::Image world_frame = make_solid_bgr(1280, 720, 62, 118, 66);
    const petit::Rect speaker_roi{330, 488, 250, 52};
    const petit::Rect choice_roi = mapper.roi("dialogue_choice");
    const petit::Rect modal_btns_roi{380, 450, 520, 85};
    const petit::Point cont_pt = mapper.point("dialogue_continue");

    // 3a. PR #33 误入非目标友邻对话：至多点击 1 次退出胶囊，绝不盲点 cont_pt，绝不计轮次。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        V6SocialFrames frames([&](int) { return dlg_frame; });
        const petit::Rect exit_box{900, 420, 140, 40};
        V6SocialOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (rects_overlap(roi, speaker_roi)) return {{"莫白", {360, 498, 70, 30}, 0.98}};
            if (rects_overlap(roi, choice_roi)) return {{"现在没事了", exit_box, 0.98}};
            return {};
        });
        std::vector<std::string> logs;
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::NpcChatConfig ncfg{};
        ncfg.target_name = "SynthPrivacyTarget888";
        ncfg.rounds = 2;
        ncfg.use_cached_map = false;
        ncfg.nav_mode = "nearby_only";
        const auto res = petit::run_npc_chat(ctx, ncfg);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.rounds_completed, 0);
        EXPECT_EQ(tb.clicks.size(), std::size_t{1});
        EXPECT_EQ(tb.clicks.front().x, exit_box.center().x);
        EXPECT_FALSE(tb.clicks.front().x == cont_pt.x && tb.clicks.front().y == cont_pt.y);
        for (const auto& l : logs) {
            EXPECT_TRUE(l.find("SynthPrivacyTarget888") == std::string::npos);
        }
    }

    // 3b. PR #33 自由输入弹窗连续 3 次取消无响应立即停机（3-strike cap），且日志零 PII。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        V6SocialFrames frames([&](int) { return modal_frame; });
        const petit::Rect cancel_box{480, 470, 90, 36};
        V6SocialOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (rects_overlap(roi, modal_btns_roi)) return {{"取消", cancel_box, 0.99}};
            return {};
        });
        std::vector<std::string> logs;
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::NpcChatConfig ncfg{};
        ncfg.target_name = "SynthModalTarget999";
        ncfg.rounds = 1;
        ncfg.use_cached_map = false;
        ncfg.nav_mode = "nearby_only";
        const auto res = petit::run_npc_chat(ctx, ncfg);
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.text_modals_cancelled, 3);
        EXPECT_EQ(res.rounds_completed, 0);
        for (const auto& l : logs) {
            EXPECT_TRUE(l.find("SynthModalTarget999") == std::string::npos);
        }
    }

    // 3c. PR #33 偏好非输入优先级：跳过「最近看过一本书」，优先「对，我听了」与「最近没看书」。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        int step = 0;
        V6SocialFrames frames([&](int) {
            ++step;
            return (step <= 4) ? dlg_frame : world_frame;
        });
        const petit::Rect chat_box{900, 340, 140, 36};
        const petit::Rect trig_box{900, 300, 140, 36};
        const petit::Rect gen_box{900, 380, 140, 36};
        const petit::Rect mem_box{900, 440, 140, 36};
        const petit::Rect dec_box{900, 490, 140, 36};
        V6SocialOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (rects_overlap(roi, speaker_roi)) return {{"萨菲里", {360, 498, 80, 30}, 0.99}};
            if (!rects_overlap(roi, choice_roi)) return {};
            if (step == 1) return {{"找你聊天", chat_box, 0.99}};
            if (step == 2) {
                return {
                    {"最近看过一本书", trig_box, 0.99},
                    {"今天风很轻", gen_box, 0.99},
                    {"对，我听了", mem_box, 0.99},
                };
            }
            if (step == 3) {
                return {
                    {"最近读过……", trig_box, 0.99},
                    {"今天天气真好", gen_box, 0.99},
                    {"最近没看书", dec_box, 0.99},
                };
            }
            if (step == 4) return {{"找你聊天", chat_box, 0.99}};
            return {};
        });
        std::vector<std::string> logs;
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.ocr = &ocr;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        petit::NpcChatConfig ncfg{};
        ncfg.target_name = "萨飞里"; // 匹配名牌「萨菲里」异体字
        ncfg.rounds = 1;
        ncfg.use_cached_map = false;
        ncfg.nav_mode = "nearby_only";
        const auto res = petit::run_npc_chat(ctx, ncfg);
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.rounds_completed, 1);
        EXPECT_TRUE(tb.clicks.size() >= std::size_t{3});
        EXPECT_EQ(tb.clicks[0].y, chat_box.center().y);
        EXPECT_EQ(tb.clicks[1].y, mem_box.center().y); // 优先记忆确认而非触发词/普通回复
        EXPECT_EQ(tb.clicks[2].y, dec_box.center().y); // 优先安全否定而非触发词/普通回复
        for (const auto& l : logs) {
            EXPECT_TRUE(l.find("萨飞里") == std::string::npos);
            EXPECT_TRUE(l.find("萨菲里") == std::string::npos);
            EXPECT_TRUE(l.find("对，我听了") == std::string::npos);
        }
    }
}

// ============================================================================
// 5. AutoNavigate(coast)、移动端 M 图友邻追踪与 River / Bazaar NavSession 接线
// ============================================================================

PETIT_TEST(V6AutoNavigateCoastMobileTrackingAndFishingNavWiring) {
    // 1. AutoNavigateConfig::from_json。
    const auto acfg_def = petit::AutoNavigateConfig::from_json("{}");
    EXPECT_EQ(acfg_def.target_type, std::string("npc"));
    EXPECT_TRUE(acfg_def.use_cached_map);
    EXPECT_TRUE(acfg_def.auto_open_map_track);

    const auto acfg = petit::AutoNavigateConfig::from_json(
        R"({"target_type":"coast","use_cached_map":false,"island_id":"synth_isle_77","auto_open_map_track":false})");
    EXPECT_EQ(acfg.target_type, std::string("coast"));
    EXPECT_FALSE(acfg.use_cached_map);
    EXPECT_EQ(acfg.island_id, std::string("synth_isle_77"));
    EXPECT_FALSE(acfg.auto_open_map_track);

    petit::CoordMapper mapper(1280, 720);

    // 2. run_auto_navigate(target_type="coast") 在已见海画面下直判到位。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        const petit::Image ocean_frame = make_solid_bgr(1280, 720, 215, 115, 25);
        V6SocialFrames frames([&](int) { return ocean_frame; });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.clock = &clk;
        ctx.mapper = &mapper;

        petit::AutoNavigateConfig ccfg{};
        ccfg.target_type = "coast";
        ccfg.use_cached_map = false;
        ccfg.timeout_s = 15.0;
        const auto res = petit::run_auto_navigate(ctx, ccfg);
        EXPECT_TRUE(res.ok);
        EXPECT_TRUE(res.arrived);
        EXPECT_EQ(tb.ops, 0);
        EXPECT_EQ(guard.active_count(), 0);
    }

    // 3. start_mobile_map_tracking：开图 -> 友邻页签 -> 扫描 9 头像槽（命中双向别名「萨菲里」）-> 点追踪 -> RAII 关图。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        const petit::Image world_frame = make_solid_bgr(1280, 720, 62, 118, 66);
        // 地图底部条背景浅米色 (205, 215, 220)，在第 2 个头像槽 (260, 602) 绘高对比棋盘头像通过 slot_has_portrait。
        petit::Image map_roster = make_solid_bgr(1280, 720, 205, 215, 220);
        for (int dy = -20; dy < 20; dy += 4) {
            for (int dx = -20; dx < 20; dx += 4) {
                const bool dark = (((dx + dy) / 4) % 2) == 0;
                fill_rect(map_roster, 260 + dx, 602 + dy, 4, 4,
                          dark ? 35 : 235, dark ? 45 : 210, dark ? 140 : 120);
            }
        }
        bool slot2_clicked = false;
        V6SocialFrames frames([&](int) { return tb.map_open ? map_roster : world_frame; });
        const petit::Rect tabs_roi{50, 465, 440, 95};
        const petit::Rect name_roi{960, 260, 310, 240};
        const petit::Rect track_roi{960, 475, 310, 115};
        const petit::Rect phone_apps = mapper.roi("phone_apps");
        V6SocialOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (!tb.map_open) return {};
            if (rects_overlap(roi, phone_apps)) return {{"地图", {252, 550, 60, 40}, 0.99}};
            if (rects_overlap(roi, tabs_roi)) return {{"友邻", {130, 480, 60, 32}, 0.99}};
            for (const auto& pt : tb.clicks) {
                if (std::abs(pt.x - 260) <= 10 && std::abs(pt.y - 602) <= 10) slot2_clicked = true;
            }
            if (slot2_clicked && rects_overlap(roi, name_roi)) {
                return {{"萨菲里", {1020, 310, 100, 34}, 0.98}};
            }
            if (slot2_clicked && rects_overlap(roi, track_roi)) {
                return {{"寻找友邻", {1040, 510, 120, 40}, 0.98}};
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
        ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

        const bool tracked = petit::start_mobile_map_tracking(ctx, "萨飞里");
        EXPECT_TRUE(tracked);
        EXPECT_EQ(tb.phone_clicks, 1);
        EXPECT_EQ(tb.map_close_clicks, 1);
        EXPECT_FALSE(tb.map_open);
        EXPECT_EQ(guard.active_count(), 0);
        for (const auto& l : logs) {
            EXPECT_TRUE(l.find("keyevent 4") == std::string::npos);
            EXPECT_TRUE(l.find("萨飞里") == std::string::npos);
        }
    }

    // 4. PetitRiverFishing & PetitBazaarBridgeFishing 统一 NavSession 接线验证。
    V6SocialTempDir tmp("fishing_nav");
    nav::GridData grid{};
    grid.width = 16;
    grid.height = 12;
    grid.tile_size_px = 32.0;
    grid.cells.assign(static_cast<std::size_t>(grid.width * grid.height),
                      static_cast<std::uint8_t>(nav::GridCellKind::Walkable));
    const std::string island_id = "synth_v6_fish_isle";
    const fs::path idir = create_cached_island(tmp.path, island_id, grid);

    petit::Image map_frame = make_solid_bgr(1280, 720, 225, 225, 225);
    draw_player_arrow_bgr(map_frame, 6.5 * 32.0, 5.5 * 32.0);
    const petit::Image world_frame = make_solid_bgr(1280, 720, 62, 118, 66);

    // 4a. RiverFishing：开图挂载 NavSession("river_fishing")，退出经 NavIdleGuard 恢复 idle。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        V6SocialFrames frames([&](int) { return tb.map_open ? map_frame : world_frame; });
        V6SocialOcr ocr([&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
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

        petit::PatrolFishingConfig rcfg{};
        rcfg.patrol_minutes = 0.02;
        rcfg.auto_eat = false;
        rcfg.use_cached_map = true;
        rcfg.island_id = island_id;
        const auto rres = petit::run_river_fishing(ctx, rcfg);
        EXPECT_TRUE(rres.ok);
        EXPECT_EQ(tb.phone_clicks, 1);
        EXPECT_EQ(tb.map_close_clicks, 1);
        EXPECT_EQ(guard.active_count(), 0);
        const auto snap = nav::load_minimap_state(idir / "minimap_state.json");
        EXPECT_TRUE(snap.ok());
        EXPECT_EQ(snap.value.status, std::string("idle"));
    }

    // 4b. BazaarBridgeFishing：被动接入 NavSession("bazaar_fishing", allow_initial_map_open=false)，绝不开图。
    {
        V6SocialClock clk;
        V6SocialTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        V6SocialFrames frames([&](int) { return world_frame; });
        petit::TaskContext ctx{};
        ctx.frames = &frames;
        ctx.touch = &guard;
        ctx.clock = &clk;
        ctx.mapper = &mapper;
        ctx.debug_root = tmp.path;

        petit::PatrolFishingConfig bcfg{};
        bcfg.patrol_minutes = 0.02;
        bcfg.auto_eat = false;
        bcfg.avoid_competition = false;
        bcfg.use_cached_map = true;
        bcfg.island_id = island_id;
        const auto bres = petit::run_bazaar_bridge_fishing(ctx, bcfg);
        EXPECT_TRUE(bres.ok);
        EXPECT_EQ(tb.phone_clicks, 0);
        EXPECT_EQ(tb.map_close_clicks, 0);
        EXPECT_EQ(guard.active_count(), 0);
        const auto snap = nav::load_minimap_state(idir / "minimap_state.json");
        EXPECT_TRUE(snap.ok());
        EXPECT_EQ(snap.value.status, std::string("idle"));
    }
}
