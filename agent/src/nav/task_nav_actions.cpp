#include "petit/nav/task_nav_actions.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/voxel_detector.hpp"
#include "petit/png_loader.hpp"
#include "petit/virtual_joystick.hpp"
#include "../task_internal.hpp"

namespace petit {

namespace nav {

namespace {

namespace fs = std::filesystem;

std::int64_t current_epoch_sec() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
}

std::int64_t current_epoch_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

fs::path resolve_pi_root(const TaskContext& ctx, const fs::path& explicit_root) {
    if (!explicit_root.empty()) {
        return explicit_root;
    }
    if (const char* env_p = std::getenv("PETIT_PI_ROOT"); env_p != nullptr && env_p[0] != '\0') {
        return fs::path(env_p);
    }
    if (ctx.resolver != nullptr && !ctx.resolver->resource_root().empty()) {
        const fs::path rr = ctx.resolver->resource_root();
        return rr.has_parent_path() ? rr.parent_path() : rr;
    }
    if (!ctx.debug_root.empty()) {
        return ctx.debug_root;
    }
    return fs::current_path();
}

void emit_nav_metric(TaskContext& ctx,
                     const std::string& island_id,
                     std::int64_t revision,
                     int targets_total,
                     int targets_done,
                     int active_zone_count,
                     double sigma_xy,
                     int reprobes,
                     double fps) {
    JsonValue o = JsonValue::object();
    o.set("island_id", island_id);
    o.set("revision", revision);
    o.set("targets_total", targets_total);
    o.set("targets_done", targets_done);
    o.set("active_zone_count", active_zone_count);
    o.set("sigma_xy", sigma_xy);
    o.set("reprobes", reprobes);
    o.set("fps", fps);
    ctx.emit_log("@@PETIT:METRIC@@ " + o.dump());
}

void sleep_interruptible(TaskContext& ctx, double seconds) {
    if (!ctx.clock || seconds <= 0.0) {
        return;
    }
    const double deadline = ctx.clock->now_s() + seconds;
    while (!ctx.should_stop()) {
        const double rem = deadline - ctx.clock->now_s();
        if (rem <= 1e-4) {
            break;
        }
        ctx.clock->sleep_s(std::min(0.10, rem));
    }
}

// 移动端大地图入口：phone_button (62,34) -> 滚动 -> map (282,570) 等待 2.0s。
// 严禁发送 Android keyevent 4！
bool open_mobile_map(TaskContext& ctx) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        return false;
    }
    const Point phone_pt = ctx.mapper->has_point("phone_button")
                               ? ctx.mapper->point("phone_button")
                               : detail::map_pt_720(*ctx.mapper, kMobilePhoneBtnX, kMobilePhoneBtnY);
    if (!ctx.touch->click(phone_pt.x, phone_pt.y)) {
        return false;
    }
    sleep_interruptible(ctx, 0.85);
    if (ctx.should_stop()) {
        return false;
    }

    auto cap = ctx.frames->capture();
    std::optional<OcrHit> map_hit;
    if (cap.ok()) {
        map_hit = detail::find_ocr_roi(ctx, cap.value.view(),
                                       ctx.mapper->roi("phone_apps"),
                                       {"地图", "星球地图", "岛屿地图"});
    }
    if (!map_hit.has_value()) {
        // 手机 App 网格向上轻滑一页以露出第二屏「地图」图标。
        const Point s_from = detail::map_pt_720(*ctx.mapper, 320.0, 500.0);
        const Point s_to = detail::map_pt_720(*ctx.mapper, 320.0, 220.0);
        (void)ctx.touch->swipe(s_from.x, s_from.y, s_to.x, s_to.y, 260, 0);
        sleep_interruptible(ctx, 0.45);
        if (ctx.should_stop()) {
            return false;
        }
        auto cap2 = ctx.frames->capture();
        if (cap2.ok()) {
            map_hit = detail::find_ocr_roi(ctx, cap2.value.view(),
                                           ctx.mapper->roi("phone_apps"),
                                           {"地图", "星球地图", "岛屿地图"});
        }
    }

    const Point map_fallback = detail::map_pt_720(*ctx.mapper, kMobileMapAppX, kMobileMapAppY);
    detail::click_hit_or(ctx, map_hit, map_fallback);
    sleep_interruptible(ctx, kMobileMapOpenWaitS);
    return !ctx.should_stop();
}

// 关闭大地图：严格点击右上角 X (1212, 46)，严禁使用 keyevent 4！
void close_mobile_map(TaskContext& ctx) {
    if (!ctx.touch || !ctx.mapper || !ctx.clock) {
        return;
    }
    const Point close_pt = detail::map_pt_720(*ctx.mapper, kMobileMapCloseX, kMobileMapCloseY);
    (void)ctx.touch->click(close_pt.x, close_pt.y);
    sleep_interruptible(ctx, 0.55);
}

// 缩放到最小地图档：Shizuku/Root (max_contacts >= 2) 执行受控双指捏合；
// Accessibility (max_contacts == 1) 发射明确 WARN 引导并等待宽限期（或 assume_min_zoom 直接继续）。
bool ensure_min_map_zoom(TaskContext& ctx,
                         bool assume_min_zoom,
                         double manual_zoom_grace_s,
                         int pinch_steps) {
    if (!ctx.touch || !ctx.clock || !ctx.mapper) {
        return false;
    }
    if (ctx.touch->capability().max_contacts >= 2) {
        const int steps = std::clamp(pinch_steps, 3, 16);
        const Point a0 = detail::map_pt_720(*ctx.mapper, 400.0, 230.0);
        const Point b0 = detail::map_pt_720(*ctx.mapper, 880.0, 490.0);
        const Point a1 = detail::map_pt_720(*ctx.mapper, 600.0, 340.0);
        const Point b1 = detail::map_pt_720(*ctx.mapper, 680.0, 380.0);

        for (int round = 0; round < 2 && !ctx.should_stop(); ++round) {
            const bool d0 = ctx.touch->down(0, a0.x, a0.y);
            const bool d1 = d0 && ctx.touch->down(1, b0.x, b0.y);
            if (d0 && d1) {
                for (int s = 1; s <= steps && !ctx.should_stop(); ++s) {
                    const double t = static_cast<double>(s) / static_cast<double>(steps);
                    const int ax = static_cast<int>(std::lround(a0.x + (a1.x - a0.x) * t));
                    const int ay = static_cast<int>(std::lround(a0.y + (a1.y - a0.y) * t));
                    const int bx = static_cast<int>(std::lround(b0.x + (b1.x - b0.x) * t));
                    const int by = static_cast<int>(std::lround(b0.y + (b1.y - b0.y) * t));
                    (void)ctx.touch->move(0, ax, ay);
                    (void)ctx.touch->move(1, bx, by);
                    ctx.clock->sleep_s(0.03);
                }
            }
            (void)ctx.touch->up(1);
            (void)ctx.touch->up(0);
            sleep_interruptible(ctx, 0.25);
        }
        return !ctx.should_stop();
    }

    // Accessibility 单指模式降级提示。
    if (assume_min_zoom) {
        detail::emit_warn(ctx,
                          "无障碍单指模式不支持双指捏合缩放，已按 assume_min_zoom=true 假定地图处于最小档继续");
        return true;
    }
    const double grace = std::clamp(manual_zoom_grace_s, 0.0, 30.0);
    detail::emit_warn(ctx,
                      "无障碍单指模式不支持双指捏合，请在 " +
                          std::to_string(static_cast<int>(std::lround(grace))) +
                          "s 内手动双指将大地图缩至最小档（也可开启 assume_min_zoom 跳过等待）");
    sleep_interruptible(ctx, grace);
    return !ctx.should_stop();
}

std::string ocr_planet_name(TaskContext& ctx, const ImageView& map_frame, std::string_view fallback) {
    if (!ctx.ocr || !ctx.mapper || map_frame.empty()) {
        return std::string(fallback);
    }
    const Rect title_roi = detail::map_720(*ctx.mapper, 28.0, 16.0, 360.0, 72.0);
    const auto hits = detail::ocr_roi(ctx, map_frame, title_roi);
    for (const auto& h : hits) {
        if (!h.text.empty() && h.text.size() >= 2u) {
            return h.text;
        }
    }
    return std::string(fallback);
}

NameOcrCallback make_name_ocr_cb(TaskContext& ctx) {
    if (!ctx.ocr) {
        return {};
    }
    return [&ctx](const ImageView& frame, const Rect& roi) -> std::string {
        const auto hits = ctx.ocr->recognize(frame, roi.clamped(frame.width(), frame.height()));
        return hits.empty() ? std::string{} : hits.front().text;
    };
}

std::optional<Rect> player_mask_from_hit(const std::optional<PlayerArrowHit>& hit, int w, int h) {
    if (!hit.has_value()) {
        return std::nullopt;
    }
    const Rect& b = hit->bbox_px;
    return Rect{b.x - 56, b.y - 56, b.w + 112, b.h + 84}.clamped(w, h);
}

// 蛇形拖扫 grid_rows x grid_cols 瓦片（假定初始位于中心格 (cols/2, rows/2)）。
Result<std::vector<StitchTileInput>> capture_serpentine_tiles(TaskContext& ctx,
                                                              int cols,
                                                              int rows,
                                                              double overlap_ratio,
                                                              double foot_offset_px,
                                                              std::string& io_self_name,
                                                              Image& out_center_frame) {
    cols = std::clamp(cols, 1, 4);
    rows = std::clamp(rows, 1, 4);
    const double overlap = std::clamp(overlap_ratio, 0.35, 0.80);
    const int center_c = cols / 2;
    const int center_r = rows / 2;

    auto first = ctx.frames->capture();
    if (!first.ok() || first.value.empty()) {
        return Result<std::vector<StitchTileInput>>::failure("抓拍大地图中心帧失败");
    }
    out_center_frame = first.value;

    const int fw = out_center_frame.width();
    const int fh = out_center_frame.height();
    const int step_x = static_cast<int>(std::lround(fw * (1.0 - overlap) * 0.5));
    const int step_y = static_cast<int>(std::lround(fh * (1.0 - overlap) * 0.5));
    const int cx = fw / 2;
    const int cy = fh / 2;

    auto pan_delta = [&](int dc, int dr) {
        while (dc != 0 && !ctx.should_stop()) {
            const int s = (dc > 0) ? 1 : -1;
            (void)ctx.touch->swipe(cx + s * step_x, cy, cx - s * step_x, cy, 260, 0);
            sleep_interruptible(ctx, 0.32);
            dc -= s;
        }
        while (dr != 0 && !ctx.should_stop()) {
            const int s = (dr > 0) ? 1 : -1;
            (void)ctx.touch->swipe(cx, cy + s * step_y, cx, cy - s * step_y, 260, 0);
            sleep_interruptible(ctx, 0.32);
            dr -= s;
        }
    };

    const auto name_cb = make_name_ocr_cb(ctx);
    std::vector<StitchTileInput> tiles;
    tiles.reserve(static_cast<std::size_t>(cols * rows));

    if (cols == 1 && rows == 1) {
        const auto ahit = detect_map_player_arrow(out_center_frame.view(), name_cb,
                                                  io_self_name, foot_offset_px);
        if (ahit.has_value() && io_self_name.empty() && !ahit->matched_name.empty()) {
            io_self_name = ahit->matched_name;
        }
        tiles.push_back({out_center_frame, 0, 0, player_mask_from_hit(ahit, fw, fh)});
        return Result<std::vector<StitchTileInput>>::success(std::move(tiles));
    }

    // 先从中心格移动到左上角 (0, 0)，再蛇形遍历全岛。
    int cur_c = center_c;
    int cur_r = center_r;
    pan_delta(0 - cur_c, 0 - cur_r);
    cur_c = 0;
    cur_r = 0;

    for (int r = 0; r < rows && !ctx.should_stop(); ++r) {
        const bool rev = (r % 2) != 0;
        for (int step_i = 0; step_i < cols && !ctx.should_stop(); ++step_i) {
            const int c = rev ? (cols - 1 - step_i) : step_i;
            pan_delta(c - cur_c, r - cur_r);
            cur_c = c;
            cur_r = r;

            auto cap = ctx.frames->capture();
            if (!cap.ok() || cap.value.empty()) {
                return Result<std::vector<StitchTileInput>>::failure("蛇形扫图截屏失败");
            }
            const auto ahit = detect_map_player_arrow(cap.value.view(), name_cb,
                                                      io_self_name, foot_offset_px);
            if (ahit.has_value() && io_self_name.empty() && !ahit->matched_name.empty()) {
                io_self_name = ahit->matched_name;
            }
            tiles.push_back({std::move(cap.value), c, r,
                             player_mask_from_hit(ahit, fw, fh)});
        }
    }
    if (ctx.should_stop()) {
        return Result<std::vector<StitchTileInput>>::failure("任务已停止");
    }
    return Result<std::vector<StitchTileInput>>::success(std::move(tiles));
}

// 在刚建好的栅格上选取玩家四周直线空旷距离最长（>= 4 格）的方向执行安全短距自动标定。
void try_safe_auto_calibration(TaskContext& ctx,
                               const WeightedTraversableGrid& grid,
                               const IslandMeta& meta,
                               const PlayerArrowHit& before_arrow,
                               CalibrationData& calib,
                               bool assume_min_zoom,
                               double grace_s,
                               int pinch_steps) {
    const Vec2d start_t = meta.px_to_tile(before_arrow.foot_px.x, before_arrow.foot_px.y);
    const int sgx = std::clamp(static_cast<int>(std::floor(start_t.x)), 0, std::max(0, grid.width() - 1));
    const int sgy = std::clamp(static_cast<int>(std::floor(start_t.y)), 0, std::max(0, grid.height() - 1));

    static constexpr int kDx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static constexpr int kDy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    static constexpr double kYaw[8] = {0.0, 45.0, 90.0, 135.0, 180.0, -135.0, -90.0, -45.0};

    int best_dir = -1;
    int best_clear = 0;
    for (int d = 0; d < 8; ++d) {
        int clear = 0;
        for (int s = 1; s <= 10; ++s) {
            const int nx = sgx + kDx[d] * s;
            const int ny = sgy + kDy[d] * s;
            if (!grid.in_bounds(nx, ny) || grid.cell_cost(nx, ny) > 1.0 + 1e-6) {
                break;
            }
            ++clear;
        }
        if (clear > best_clear) {
            best_clear = clear;
            best_dir = d;
        }
    }
    if (best_dir < 0 || best_clear < 4) {
        detail::emit_info(ctx, "自动标定跳过：四周无 >=4 格直线空旷通道，沿用默认标定并在线 EMA 微调");
        return;
    }

    VirtualJoystick joy(*ctx.touch, *ctx.mapper, *ctx.clock);
    VisualOdometry2D vo;
    StallDetector stall(4, 1.0, 0.15);

    const double move_rel_deg = angle_diff_deg(kYaw[best_dir], before_arrow.yaw_deg);
    const double stick_angle = (-kNavPi * 0.5) + move_rel_deg * kDegToRad;
    constexpr double kWalkSec = 1.4;
    constexpr double kCamDx720 = 90.0;

    auto prev_cap = ctx.frames->capture();
    const int slices = 4;
    for (int i = 0; i < slices && !ctx.should_stop(); ++i) {
        (void)joy.step_move(stick_angle, 1.0, kWalkSec / slices, /*release_after=*/(i + 1 == slices));
        auto cur_cap = ctx.frames->capture();
        if (prev_cap.ok() && cur_cap.ok()) {
            const auto obs = vo.estimate(prev_cap.value.view(), cur_cap.value.view());
            if (stall.update(true, obs)) {
                joy.release_all();
                detail::emit_warn(ctx, "自动标定检测到卡墙，已丢弃本次样本并沿用默认比例尺");
                return;
            }
        }
        prev_cap = std::move(cur_cap);
    }
    (void)joy.drag_camera(kCamDx720, 0.0, 4, 0.02, false);
    joy.release_all();

    if (ctx.should_stop() || !open_mobile_map(ctx)) {
        return;
    }
    (void)ensure_min_map_zoom(ctx, assume_min_zoom, grace_s, pinch_steps);
    auto after_cap = ctx.frames->capture();
    close_mobile_map(ctx);
    if (!after_cap.ok()) {
        return;
    }

    const auto after_arrow = detect_map_player_arrow(after_cap.value.view(),
                                                     make_name_ocr_cb(ctx),
                                                     calib.self_player_name,
                                                     calib.arrow_foot_offset_px);
    if (!after_arrow.has_value()) {
        return;
    }
    const Vec2d end_t = meta.px_to_tile(after_arrow->foot_px.x, after_arrow->foot_px.y);
    const double measured_dist = std::hypot(end_t.x - start_t.x, end_t.y - start_t.y);
    const double expected_dist = calib.v_walk * kWalkSec;
    const double expected_dyaw = kCamDx720 * calib.deg_per_camera_px;
    const double measured_dyaw = angle_diff_deg(after_arrow->yaw_deg, before_arrow.yaw_deg);
    ema_update_calibration(calib, expected_dist, measured_dist, expected_dyaw, measured_dyaw, 0.50);
}

std::optional<std::pair<std::string, double>> locate_cached_island(
    const fs::path& pi_root,
    std::string_view preferred_id,
    std::string_view fingerprint_id,
    const ImageView& center_frame,
    double match_ncc_thresh) {
    if (!preferred_id.empty() && is_safe_island_id(preferred_id)) {
        auto dir = island_dir_path(pi_root, preferred_id);
        std::error_code ec;
        if (dir.ok() && fs::exists(dir.value / "pano_meta.json", ec)) {
            double ncc = 1.0;
            if (!center_frame.empty() && fs::exists(dir.value / "pano_rect.png", ec)) {
                if (auto p = load_png_file(dir.value / "pano_rect.png"); p.ok()) {
                    ncc = compute_center_frame_ncc(center_frame, p.value.view());
                }
            }
            return std::make_pair(std::string(preferred_id), ncc);
        }
    }

    if (!fingerprint_id.empty() && is_safe_island_id(fingerprint_id)) {
        auto dir = island_dir_path(pi_root, fingerprint_id);
        std::error_code ec;
        if (dir.ok() && fs::exists(dir.value / "pano_meta.json", ec)) {
            double ncc = 1.0;
            if (!center_frame.empty() && fs::exists(dir.value / "pano_rect.png", ec)) {
                if (auto p = load_png_file(dir.value / "pano_rect.png"); p.ok()) {
                    ncc = compute_center_frame_ncc(center_frame, p.value.view());
                }
            }
            return std::make_pair(std::string(fingerprint_id), ncc);
        }
    }

    if (center_frame.empty()) {
        return std::nullopt;
    }
    std::vector<std::pair<std::string, Image>> cands;
    for (const auto& id : list_cached_island_ids(pi_root)) {
        auto dir = island_dir_path(pi_root, id);
        if (!dir.ok()) continue;
        auto p = load_png_file(dir.value / "pano_rect.png");
        if (p.ok()) {
            cands.emplace_back(id, std::move(p.value));
        }
    }
    return match_cached_island_by_ncc(center_frame, cands, match_ncc_thresh);
}

// 定向开 M 图闭环纠偏：中心帧优先 -> 0~2 次定向拖拽 -> 螺旋兜底搜索。
std::optional<PlayerArrowHit> reprobe_player_on_map(TaskContext& ctx,
                                                    const IslandMeta& meta,
                                                    const Pose2D& predicted_pose,
                                                    const CalibrationData& calib,
                                                    bool assume_min_zoom,
                                                    double grace_s) {
    if (!open_mobile_map(ctx)) {
        return std::nullopt;
    }
    (void)ensure_min_map_zoom(ctx, assume_min_zoom, grace_s, 5);
    const auto name_cb = make_name_ocr_cb(ctx);
    const Vec2d pred_px = meta.tile_to_px(predicted_pose.x, predicted_pose.y);

    auto try_cap = [&]() -> std::optional<PlayerArrowHit> {
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) {
            return std::nullopt;
        }
        return detect_map_player_arrow(cap.value.view(), name_cb, calib.self_player_name,
                                       calib.arrow_foot_offset_px, pred_px);
    };

    if (auto hit = try_cap(); hit.has_value()) {
        close_mobile_map(ctx);
        return hit;
    }

    const int fw = ctx.mapper->frame_width();
    const int fh = ctx.mapper->frame_height();
    const auto directed = plan_directed_map_swipes({predicted_pose.x, predicted_pose.y}, meta, fw, fh);
    for (const auto& sw : directed) {
        if (ctx.should_stop()) break;
        (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
        sleep_interruptible(ctx, 0.30);
        if (auto hit = try_cap(); hit.has_value()) {
            close_mobile_map(ctx);
            return hit;
        }
    }

    const auto spiral = plan_spiral_map_swipes(1, fw, fh);
    for (const auto& sw : spiral) {
        if (ctx.should_stop()) break;
        (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
        sleep_interruptible(ctx, 0.28);
        if (auto hit = try_cap(); hit.has_value()) {
            close_mobile_map(ctx);
            return hit;
        }
    }

    close_mobile_map(ctx);
    return std::nullopt;
}

bool check_bag_full_toast(TaskContext& ctx, const ImageView& frame) {
    if (!ctx.ocr || !ctx.mapper || frame.empty()) {
        return false;
    }
    return detail::find_ocr_roi(ctx, frame, ctx.mapper->roi("center_toast"),
                                {"背包已满", "背包空间不足", "行囊已满"})
        .has_value();
}

// 将新拼接全景图按 register_tile_pair(prev, cur) 返回的 (reg_dx, reg_dy) 重采样回 prev 画布坐标系：
// 符号约定为 cur(cx, cy) 对应 prev(cx + reg_dx, cy + reg_dy)，故 prev(px, py) 采样 cur(px - reg_dx, py - reg_dy)。
// 未被新图覆盖的边界像素保留 prev 原像素，避免边缘出现黑边伪障碍或误删边界老树。
Image align_panorama_to_prev_frame(const ImageView& prev_bgr,
                                   const ImageView& new_bgr,
                                   double reg_dx,
                                   double reg_dy) {
    if (prev_bgr.empty()) {
        return Image::from_view(new_bgr);
    }
    if (new_bgr.empty()) {
        return Image::from_view(prev_bgr);
    }
    Image prev_owned = (prev_bgr.channels() == 3) ? Image::from_view(prev_bgr) : to_bgr24(prev_bgr);
    Image new_owned = (new_bgr.channels() == 3) ? Image::from_view(new_bgr) : to_bgr24(new_bgr);

    const int pw = prev_owned.width();
    const int ph = prev_owned.height();
    const int nw = new_owned.width();
    const int nh = new_owned.height();
    if (pw == nw && ph == nh && std::abs(reg_dx) < 1e-3 && std::abs(reg_dy) < 1e-3) {
        return new_owned;
    }

    Image aligned = std::move(prev_owned);
    const float fdx = static_cast<float>(reg_dx);
    const float fdy = static_cast<float>(reg_dy);
    const float max_sx = static_cast<float>(nw - 1);
    const float max_sy = static_cast<float>(nh - 1);
    constexpr float kBlendEdgePx = 4.0f;

    auto clamp_u8 = [](float v) -> std::uint8_t {
        if (!std::isfinite(v) || v <= 0.0f) return 0;
        if (v >= 255.0f) return 255;
        return static_cast<std::uint8_t>(v + 0.5f);
    };

    for (int py = 0; py < ph; ++py) {
        const float sy = static_cast<float>(py) - fdy;
        if (sy < 0.0f || sy > max_sy) {
            continue;
        }
        const int y0 = static_cast<int>(sy);
        const int y1 = std::min(y0 + 1, nh - 1);
        const float wy = sy - static_cast<float>(y0);
        const float edge_y = std::min(sy, max_sy - sy);
        const std::uint8_t* nr0 = new_owned.row(y0);
        const std::uint8_t* nr1 = new_owned.row(y1);
        std::uint8_t* dr = aligned.row(py);

        for (int px = 0; px < pw; ++px) {
            const float sx = static_cast<float>(px) - fdx;
            if (sx < 0.0f || sx > max_sx) {
                continue;
            }
            const int x0 = static_cast<int>(sx);
            const int x1 = std::min(x0 + 1, nw - 1);
            const float wx = sx - static_cast<float>(x0);
            const float w00 = (1.0f - wx) * (1.0f - wy);
            const float w10 = wx * (1.0f - wy);
            const float w01 = (1.0f - wx) * wy;
            const float w11 = wx * wy;
            const std::uint8_t* p00 = nr0 + static_cast<std::size_t>(x0) * 3u;
            const std::uint8_t* p10 = nr0 + static_cast<std::size_t>(x1) * 3u;
            const std::uint8_t* p01 = nr1 + static_cast<std::size_t>(x0) * 3u;
            const std::uint8_t* p11 = nr1 + static_cast<std::size_t>(x1) * 3u;
            std::uint8_t* dp = dr + static_cast<std::size_t>(px) * 3u;

            const float edge_d = std::min(edge_y, std::min(sx, max_sx - sx));
            const float alpha = (edge_d < kBlendEdgePx) ? std::clamp((edge_d + 0.5f) / kBlendEdgePx, 0.2f, 1.0f) : 1.0f;
            for (int k = 0; k < 3; ++k) {
                const float nv = w00 * p00[k] + w10 * p10[k] + w01 * p01[k] + w11 * p11[k];
                const float out_v = (alpha >= 0.999f) ? nv : (alpha * nv + (1.0f - alpha) * static_cast<float>(dp[k]));
                dp[k] = clamp_u8(out_v);
            }
        }
    }
    return aligned;
}

struct SweepPickupCounts {
    int shake_clicks = 0;
    int pickup_clicks = 0;
};

SweepPickupCounts sweep_pickups(TaskContext& ctx, bool allow_shake) {
    SweepPickupCounts counts{};
    if (!ctx.frames || !ctx.touch || !ctx.mapper || !ctx.clock) {
        return counts;
    }
    for (int i = 0; i < 4 && !ctx.should_stop(); ++i) {
        auto cap = ctx.frames->capture();
        if (!cap.ok()) break;
        const auto pills = PickupDetector::detect_dark_interact_pills(cap.value.view(), *ctx.mapper);
        bool clicked = false;
        for (const Rect& box : pills) {
            const auto hits = detail::ocr_roi(ctx, cap.value.view(), box);
            const bool has_snowball = detail::find_ocr_any(hits, {"雪球"}).has_value();
            if (has_snowball) {
                continue;
            }
            const bool is_shake = allow_shake && detail::find_ocr_any(hits, {"摇树"}).has_value();
            const bool is_pickup = detail::find_ocr_any(hits, {"拾取"}).has_value();
            if (is_shake || is_pickup) {
                const Point c = box.center();
                if (ctx.touch->click(c.x, c.y)) {
                    if (is_shake) {
                        ++counts.shake_clicks;
                    } else {
                        ++counts.pickup_clicks;
                    }
                    clicked = true;
                }
                sleep_interruptible(ctx, 0.35);
                break;
            }
        }
        if (!clicked) {
            break;
        }
    }
    return counts;
}

} // namespace

IslandMapInitConfig IslandMapInitConfig::from_json(std::string_view json_text) {
    IslandMapInitConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return c;
    }
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("grid_cols")) c.grid_cols = std::clamp(f->as_int(c.grid_cols), 1, 4);
    if (const auto* f = o.find("grid_rows")) c.grid_rows = std::clamp(f->as_int(c.grid_rows), 1, 4);
    if (const auto* f = o.find("overlap_ratio")) {
        c.overlap_ratio = std::clamp(f->as_double(c.overlap_ratio), 0.35, 0.80);
    }
    if (const auto* f = o.find("top_inset_ratio")) {
        c.top_inset_ratio = std::clamp(f->as_double(c.top_inset_ratio), 0.0, 0.25);
    }
    if (const auto* f = o.find("tile_size_px")) {
        c.tile_size_px = std::clamp(f->as_double(c.tile_size_px), 8.0, 256.0);
    }
    if (const auto* f = o.find("preserve_overrides")) c.preserve_overrides = f->as_bool(c.preserve_overrides);
    if (const auto* f = o.find("run_auto_calibration")) {
        c.run_auto_calibration = f->as_bool(c.run_auto_calibration);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("pinch_steps")) c.pinch_steps = std::clamp(f->as_int(c.pinch_steps), 3, 16);
    if (const auto* f = o.find("fallback_island_name"); f && f->is_string() && !f->as_string().empty()) {
        c.fallback_island_name = f->as_string();
    }
    return c;
}

IslandMapUpdateConfig IslandMapUpdateConfig::from_json(std::string_view json_text) {
    IslandMapUpdateConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return c;
    }
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("island_id"); f && f->is_string()) c.island_id = f->as_string();
    if (const auto* f = o.find("grid_cols")) c.grid_cols = std::clamp(f->as_int(c.grid_cols), 1, 4);
    if (const auto* f = o.find("grid_rows")) c.grid_rows = std::clamp(f->as_int(c.grid_rows), 1, 4);
    if (const auto* f = o.find("overlap_ratio")) {
        c.overlap_ratio = std::clamp(f->as_double(c.overlap_ratio), 0.35, 0.80);
    }
    if (const auto* f = o.find("top_inset_ratio")) {
        c.top_inset_ratio = std::clamp(f->as_double(c.top_inset_ratio), 0.0, 0.25);
    }
    if (const auto* f = o.find("tile_size_px")) {
        c.tile_size_px = std::clamp(f->as_double(c.tile_size_px), 8.0, 256.0);
    }
    if (const auto* f = o.find("fruit_match_radius_tiles")) {
        c.fruit_match_radius_tiles = std::clamp(f->as_double(c.fruit_match_radius_tiles), 0.1, 2.0);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("pinch_steps")) c.pinch_steps = std::clamp(f->as_int(c.pinch_steps), 3, 16);
    return c;
}

AutoWoodcuttingConfig AutoWoodcuttingConfig::from_json(std::string_view json_text) {
    AutoWoodcuttingConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return c;
    }
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("island_id"); f && f->is_string()) c.island_id = f->as_string();
    if (const auto* f = o.find("species_mode"); f && f->is_string()) c.species_mode = f->as_string();
    if (const auto* f = o.find("max_trees")) c.max_trees = std::clamp(f->as_int(c.max_trees), 0, 500);
    if (const auto* f = o.find("hits_per_tree")) {
        c.hits_per_tree = std::clamp(f->as_int(c.hits_per_tree), 1, 8);
    }
    if (const auto* f = o.find("targets_per_reprobe")) {
        c.targets_per_reprobe = std::clamp(f->as_int(c.targets_per_reprobe),
                                           ReprobePolicy::kMinTargetsPerReprobe,
                                           ReprobePolicy::kMaxTargetsPerReprobe);
    }
    if (const auto* f = o.find("sigma_reprobe_thresh")) {
        c.sigma_reprobe_thresh = std::clamp(f->as_double(c.sigma_reprobe_thresh), 0.4, 6.0);
    }
    if (const auto* f = o.find("auto_init_if_missing")) {
        c.auto_init_if_missing = f->as_bool(c.auto_init_if_missing);
    }
    if (const auto* f = o.find("auto_update_on_low_ncc")) {
        c.auto_update_on_low_ncc = f->as_bool(c.auto_update_on_low_ncc);
    }
    if (const auto* f = o.find("low_ncc_warn_thresh")) {
        c.low_ncc_warn_thresh = std::clamp(f->as_double(c.low_ncc_warn_thresh), 0.2, 0.99);
    }
    if (const auto* f = o.find("match_ncc_thresh")) {
        c.match_ncc_thresh = std::clamp(f->as_double(c.match_ncc_thresh), 0.2, 0.99);
    }
    if (const auto* f = o.find("auto_eat")) c.auto_eat = f->as_bool(c.auto_eat);
    if (const auto* f = o.find("reset_daily_progress")) {
        c.reset_daily_progress = f->as_bool(c.reset_daily_progress);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("nav_timeout_per_tree_s")) {
        c.nav_timeout_per_tree_s = std::clamp(f->as_double(c.nav_timeout_per_tree_s), 5.0, 180.0);
    }
    if (const auto* f = o.find("max_total_minutes")) {
        c.max_total_minutes = std::clamp(f->as_double(c.max_total_minutes), 0.1, 360.0);
    }
    return c;
}

} // namespace nav

bool run_island_map_init(TaskContext& ctx) {
    return run_island_map_init(ctx, nav::IslandMapInitConfig{});
}

bool run_island_map_init(TaskContext& ctx, const nav::IslandMapInitConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        detail::emit_err(ctx, "岛屿地图初始化失败：TaskContext 缺少核心依赖");
        return false;
    }
    const double t0 = ctx.clock->now_s();
    detail::emit_info(ctx, "开始岛屿地图初始化/重建：打开大地图并切换至最小缩放");

    if (!open_mobile_map(ctx)) {
        detail::emit_err(ctx, "打开移动端大地图失败或已停止");
        return false;
    }
    if (!ensure_min_map_zoom(ctx, cfg.assume_min_zoom, cfg.manual_zoom_grace_s, cfg.pinch_steps)) {
        close_mobile_map(ctx);
        detail::emit_warn(ctx, "地图缩放阶段已中止");
        return false;
    }

    CalibrationData calib{};
    Image center_frame;
    auto tiles_res = capture_serpentine_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                              cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                              calib.self_player_name, center_frame);
    if (!tiles_res.ok()) {
        close_mobile_map(ctx);
        detail::emit_err(ctx, "扫图失败：" + tiles_res.error);
        return false;
    }

    const std::string planet_name = ocr_planet_name(ctx, center_frame.view(), cfg.fallback_island_name);
    const std::string dhash_hex = dhash64_to_hex(compute_dhash64(center_frame.view()));
    const std::string island_id = make_island_id(planet_name, dhash_hex);
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);
    auto dir_res = island_dir_path(pi_root, island_id);
    if (!dir_res.ok()) {
        close_mobile_map(ctx);
        detail::emit_err(ctx, dir_res.error);
        return false;
    }
    const std::filesystem::path island_dir = dir_res.value;

    const auto center_arrow = detect_map_player_arrow(center_frame.view(),
                                                      make_name_ocr_cb(ctx),
                                                      calib.self_player_name,
                                                      calib.arrow_foot_offset_px);

    StitchConfig scfg{};
    scfg.h_rect = default_mobile_map_homography(center_frame.width(), center_frame.height(),
                                                cfg.top_inset_ratio);
    scfg.apply_rectify = (cfg.top_inset_ratio > 1e-6);
    scfg.expected_overlap_ratio = cfg.overlap_ratio;
    scfg.min_pair_ncc = 0.25;

    auto stitch_res = stitch_panorama_serpentine(tiles_res.value, scfg);
    close_mobile_map(ctx);
    if (!stitch_res.ok()) {
        detail::emit_err(ctx, "全景拼接失败（已拒绝覆盖旧缓存）：" + stitch_res.error);
        return false;
    }

    IslandMeta meta{};
    meta.island_id = island_id;
    meta.display_name = planet_name;
    meta.center_dhash = dhash_hex;
    meta.tile_size_px = cfg.tile_size_px;
    meta.origin_px_x = 0.0;
    meta.origin_px_y = 0.0;
    meta.pano_w = stitch_res.value.panorama_bgr.width();
    meta.pano_h = stitch_res.value.panorama_bgr.height();
    meta.grid_w = std::max(1, static_cast<int>(std::ceil(meta.pano_w / meta.tile_size_px)));
    meta.grid_h = std::max(1, static_cast<int>(std::ceil(meta.pano_h / meta.tile_size_px)));
    meta.h_rect = scfg.h_rect;
    meta.updated_at = current_epoch_sec();

    ClassicalVoxelObjectDetector detector;
    auto det_res = detector.detect(stitch_res.value.panorama_bgr.view(), meta);
    if (!det_res.ok()) {
        detail::emit_err(ctx, "体素对象检测失败：" + det_res.error);
        return false;
    }

    WeightedTraversableGrid wgrid(det_res.value.grid);
    auto objects = std::move(det_res.value.objects);
    int tree_count = 0;
    int fruit_count = 0;
    for (auto& obj : objects) {
        if (obj.species == "fruit" || obj.species == "plain") {
            ++tree_count;
            if (obj.species == "fruit") ++fruit_count;
            if (const auto spot = select_approach_xy(wgrid, obj); spot.has_value()) {
                obj.approach_x = spot->x;
                obj.approach_y = spot->y;
                obj.face_yaw_deg = spot->face_yaw_deg;
            }
        }
    }

    if (cfg.run_auto_calibration && center_arrow.has_value() && !ctx.should_stop()) {
        try_safe_auto_calibration(ctx, wgrid, meta, *center_arrow, calib,
                                  cfg.assume_min_zoom, cfg.manual_zoom_grace_s, cfg.pinch_steps);
    }

    UserMapOverrides ov{};
    ov.schema_version = 1;
    ov.revision = 1;
    ov.island_id = island_id;
    ov.zone_mode = "include_only_if_nonempty";
    if (cfg.preserve_overrides) {
        if (auto prev_ov = load_user_overrides(island_dir / "user_overrides.json"); prev_ov.ok()) {
            ov = std::move(prev_ov.value);
            ov.island_id = island_id;
        }
    }

    auto sp = save_png_file(island_dir / "pano_rect.png", stitch_res.value.panorama_bgr.view());
    auto sm = save_island_meta(island_dir / "pano_meta.json", meta);
    auto sg = save_grid_bin(island_dir / "grid.bin", wgrid.data(), true);
    auto so = save_map_objects(island_dir / "objects.json", objects);
    auto sc = save_calibration(island_dir / "calibration.json", calib);
    auto su = save_user_overrides(island_dir / "user_overrides.json", ov);
    if (!sp.ok() || !sm.ok() || !sg.ok() || !so.ok() || !sc.ok() || !su.ok()) {
        detail::emit_err(ctx, "写入岛屿缓存文件失败");
        return false;
    }

    MinimapStateSnapshot snap{};
    snap.island_id = island_id;
    snap.revision = ov.revision;
    snap.targets_total = tree_count;
    snap.status = "ready";
    snap.updated_at_ms = current_epoch_ms();
    if (center_arrow.has_value()) {
        const Vec2d pt = meta.px_to_tile(center_arrow->foot_px.x, center_arrow->foot_px.y);
        snap.player_x = pt.x;
        snap.player_y = pt.y;
        snap.player_yaw_deg = center_arrow->yaw_deg;
    }
    (void)save_minimap_state(island_dir / "minimap_state.json", snap);

    const double elapsed = std::max(1e-3, ctx.clock->now_s() - t0);
    emit_nav_metric(ctx, island_id, ov.revision, tree_count, 0,
                    static_cast<int>(ov.include_zones.size() + ov.exclude_zones.size()),
                    0.15, 1, static_cast<double>(stitch_res.value.stitched_count) / elapsed);
    detail::emit_ok(ctx, "岛屿地图初始化完成：id=" + island_id +
                             "，尺寸 " + std::to_string(meta.pano_w) + "x" + std::to_string(meta.pano_h) +
                             "，树木 " + std::to_string(tree_count) + "（果树 " +
                             std::to_string(fruit_count) + "），平均 NCC=" +
                             std::to_string(stitch_res.value.mean_pair_ncc));
    return true;
}

bool run_island_map_update(TaskContext& ctx) {
    return run_island_map_update(ctx, nav::IslandMapUpdateConfig{});
}

bool run_island_map_update(TaskContext& ctx, const nav::IslandMapUpdateConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        detail::emit_err(ctx, "岛屿地图更新失败：TaskContext 缺少核心依赖");
        return false;
    }
    const double t0 = ctx.clock->now_s();
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);

    if (!open_mobile_map(ctx)) {
        detail::emit_err(ctx, "打开移动端大地图失败或已停止");
        return false;
    }
    if (!ensure_min_map_zoom(ctx, cfg.assume_min_zoom, cfg.manual_zoom_grace_s, cfg.pinch_steps)) {
        close_mobile_map(ctx);
        return false;
    }

    CalibrationData calib{};
    Image center_frame;
    auto tiles_res = capture_serpentine_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                              cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                              calib.self_player_name, center_frame);
    close_mobile_map(ctx);
    if (!tiles_res.ok()) {
        detail::emit_err(ctx, "增量扫图失败：" + tiles_res.error);
        return false;
    }

    const std::string planet_name = ocr_planet_name(ctx, center_frame.view(), "island");
    const std::string dhash_hex = dhash64_to_hex(compute_dhash64(center_frame.view()));
    const std::string fp_id = make_island_id(planet_name, dhash_hex);
    const auto matched = locate_cached_island(pi_root, cfg.island_id, fp_id, center_frame.view(), 0.78);
    if (!matched.has_value()) {
        detail::emit_err(ctx, "未找到可更新的岛屿缓存，请先执行 PetitIslandMapInit");
        return false;
    }
    const std::string island_id = matched->first;
    auto dir_res = island_dir_path(pi_root, island_id);
    if (!dir_res.ok()) {
        detail::emit_err(ctx, dir_res.error);
        return false;
    }
    const std::filesystem::path island_dir = dir_res.value;

    auto prev_meta_res = load_island_meta(island_dir / "pano_meta.json");
    auto prev_objs_res = load_map_objects(island_dir / "objects.json");
    const double tile_px = prev_meta_res.ok() ? prev_meta_res.value.tile_size_px : cfg.tile_size_px;

    StitchConfig scfg{};
    scfg.h_rect = default_mobile_map_homography(center_frame.width(), center_frame.height(),
                                                cfg.top_inset_ratio);
    scfg.apply_rectify = (cfg.top_inset_ratio > 1e-6);
    scfg.expected_overlap_ratio = cfg.overlap_ratio;
    scfg.min_pair_ncc = 0.25;
    auto stitch_res = stitch_panorama_serpentine(tiles_res.value, scfg);
    if (!stitch_res.ok()) {
        detail::emit_err(ctx, "增量拼接失败（旧缓存完好未覆盖）：" + stitch_res.error);
        return false;
    }

    // 与旧全景配准并将新全景重采样回旧画布坐标系，确保 pano_rect.png / grid.bin / objects.json /
    // select_approach_xy 与既有 user_overrides.json 始终共享同一像素与 tile 原点（零坐标系撕裂）。
    Image aligned_pano = std::move(stitch_res.value.panorama_bgr);
    bool aligned_to_prev = false;
    if (auto prev_pano = load_png_file(island_dir / "pano_rect.png"); prev_pano.ok() && !prev_pano.value.empty()) {
        const int search_rad = std::clamp(static_cast<int>(std::ceil(tile_px * 1.25)), 24, 64);
        const auto reg = register_tile_pair(prev_pano.value.view(),
                                            aligned_pano.view(),
                                            {0.0, 0.0}, search_rad);
        if (reg.ok && reg.ncc >= 0.35 && tile_px > 1e-6) {
            aligned_pano = align_panorama_to_prev_frame(prev_pano.value.view(),
                                                        aligned_pano.view(),
                                                        reg.dx, reg.dy);
            aligned_to_prev = true;
        }
    }

    IslandMeta meta = prev_meta_res.ok() ? prev_meta_res.value : IslandMeta{};
    meta.island_id = island_id;
    meta.center_dhash = dhash_hex;
    meta.tile_size_px = tile_px;
    meta.pano_w = aligned_pano.width();
    meta.pano_h = aligned_pano.height();
    if (!aligned_to_prev || meta.grid_w <= 0 || meta.grid_h <= 0) {
        meta.grid_w = std::max(1, static_cast<int>(std::ceil(meta.pano_w / tile_px)));
        meta.grid_h = std::max(1, static_cast<int>(std::ceil(meta.pano_h / tile_px)));
    }
    meta.updated_at = current_epoch_sec();

    ClassicalVoxelObjectDetector detector;
    auto det_res = detector.detect(aligned_pano.view(), meta);
    if (!det_res.ok()) {
        detail::emit_err(ctx, "增量对象检测失败：" + det_res.error);
        return false;
    }

    const std::vector<MapObject> prev_objs = prev_objs_res.ok()
                                                 ? prev_objs_res.value
                                                 : std::vector<MapObject>{};
    // aligned_pano 已对齐至 prev_pano 坐标系，直接以 {0, 0} 偏移增量合并对象。
    auto merged = merge_incremental_objects(prev_objs, det_res.value.objects,
                                            {0.0, 0.0}, cfg.fruit_match_radius_tiles);

    WeightedTraversableGrid wgrid(det_res.value.grid);
    int active_trees = 0;
    int preserved_shaken_fruits = 0;
    for (auto& obj : merged) {
        if (!obj.removed && (obj.species == "fruit" || obj.species == "plain")) {
            ++active_trees;
            if (obj.species == "fruit" && !obj.has_fruit_now) {
                ++preserved_shaken_fruits;
            }
            if (const auto spot = select_approach_xy(wgrid, obj); spot.has_value()) {
                obj.approach_x = spot->x;
                obj.approach_y = spot->y;
                obj.face_yaw_deg = spot->face_yaw_deg;
            }
        }
    }

    // 保留已有 user_overrides.json 与 calibration.json，绝不覆盖用户手动排除/框选！
    auto sp = save_png_file(island_dir / "pano_rect.png", aligned_pano.view());
    auto sm = save_island_meta(island_dir / "pano_meta.json", meta);
    auto sg = save_grid_bin(island_dir / "grid.bin", wgrid.data(), true);
    auto so = save_map_objects(island_dir / "objects.json", merged);
    if (!sp.ok() || !sm.ok() || !sg.ok() || !so.ok()) {
        detail::emit_err(ctx, "增量更新写盘失败");
        return false;
    }

    std::int64_t rev = 0;
    int zones = 0;
    if (auto ov = load_user_overrides(island_dir / "user_overrides.json"); ov.ok()) {
        rev = ov.value.revision;
        zones = static_cast<int>(ov.value.include_zones.size() + ov.value.exclude_zones.size());
    }
    const double elapsed = std::max(1e-3, ctx.clock->now_s() - t0);
    emit_nav_metric(ctx, island_id, rev, active_trees, 0, zones, 0.15, 1,
                    static_cast<double>(stitch_res.value.stitched_count) / elapsed);
    detail::emit_ok(ctx, "岛屿地图更新完成：id=" + island_id + "，有效树木 " +
                             std::to_string(active_trees) + "，保留已摇果树 " +
                             std::to_string(preserved_shaken_fruits) + " 棵（用户框选/排除已完好保留）");
    return true;
}

bool run_auto_woodcutting(TaskContext& ctx) {
    return run_auto_woodcutting(ctx, nav::AutoWoodcuttingConfig{});
}

bool run_auto_woodcutting(TaskContext& ctx, const nav::AutoWoodcuttingConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        detail::emit_err(ctx, "自动砍树失败：TaskContext 缺少核心依赖");
        return false;
    }

    const double run_t0 = ctx.clock->now_s();
    const double run_deadline = run_t0 + cfg.max_total_minutes * 60.0;
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);

    std::string island_id = cfg.island_id;
    std::optional<PlayerArrowHit> init_arrow;
    int reprobes = 0;

    // 1. 启动开图识别当前岛屿指纹（若未显式指定或需要初始定位）。
    if (open_mobile_map(ctx)) {
        (void)ensure_min_map_zoom(ctx, cfg.assume_min_zoom, cfg.manual_zoom_grace_s, 5);
        auto map_cap = ctx.frames->capture();
        close_mobile_map(ctx);
        if (map_cap.ok() && !map_cap.value.empty()) {
            ++reprobes;
            const std::string name = ocr_planet_name(ctx, map_cap.value.view(), "island");
            const std::string dh = dhash64_to_hex(compute_dhash64(map_cap.value.view()));
            const std::string fp = make_island_id(name, dh);
            const auto found = locate_cached_island(pi_root, island_id, fp,
                                                    map_cap.value.view(), cfg.match_ncc_thresh);
            if (found.has_value()) {
                island_id = found->first;
                if (found->second < cfg.low_ncc_warn_thresh) {
                    detail::emit_warn(ctx, "当前中心帧与缓存 NCC=" + std::to_string(found->second) +
                                               " 低于阈值（疑似改建或换季）");
                    if (cfg.auto_update_on_low_ncc) {
                        IslandMapUpdateConfig ucfg{};
                        ucfg.pi_root = pi_root;
                        ucfg.island_id = island_id;
                        ucfg.assume_min_zoom = cfg.assume_min_zoom;
                        ucfg.manual_zoom_grace_s = cfg.manual_zoom_grace_s;
                        (void)run_island_map_update(ctx, ucfg);
                    }
                }
            } else if (cfg.auto_init_if_missing) {
                detail::emit_info(ctx, "未命中当前岛屿缓存，自动触发 PetitIslandMapInit");
                IslandMapInitConfig icfg{};
                icfg.pi_root = pi_root;
                icfg.assume_min_zoom = cfg.assume_min_zoom;
                icfg.manual_zoom_grace_s = cfg.manual_zoom_grace_s;
                if (!run_island_map_init(ctx, icfg)) {
                    return false;
                }
                island_id = fp;
            } else {
                detail::emit_err(ctx, "未找到岛屿缓存且 auto_init_if_missing=false");
                return false;
            }
            init_arrow = detect_map_player_arrow(map_cap.value.view(), make_name_ocr_cb(ctx));
        }
    }

    auto dir_res = island_dir_path(pi_root, island_id);
    if (!dir_res.ok()) {
        detail::emit_err(ctx, "自动砍树：无法定位合法岛屿缓存目录");
        return false;
    }
    const std::filesystem::path island_dir = dir_res.value;

    auto meta_res = load_island_meta(island_dir / "pano_meta.json");
    auto grid_res = load_grid_bin(island_dir / "grid.bin");
    auto objs_res = load_map_objects(island_dir / "objects.json");
    if (!meta_res.ok() || !grid_res.ok() || !objs_res.ok()) {
        detail::emit_err(ctx, "加载岛屿缓存失败（缺少 pano_meta / grid.bin / objects.json）");
        return false;
    }
    const IslandMeta meta = std::move(meta_res.value);
    const GridData base_grid = std::move(grid_res.value);
    const std::vector<MapObject> base_objects = std::move(objs_res.value);

    CalibrationData calib{};
    if (auto cr = load_calibration(island_dir / "calibration.json"); cr.ok()) {
        calib = std::move(cr.value);
    }

    UserMapOverrides overrides{};
    overrides.island_id = island_id;
    std::int64_t override_rev = 0;
    if (auto ovr = load_user_overrides(island_dir / "user_overrides.json"); ovr.ok()) {
        overrides = std::move(ovr.value);
        override_rev = overrides.revision;
    }

    const std::int64_t epoch_now =
        (cfg.now_epoch_sec_override > 0) ? cfg.now_epoch_sec_override : current_epoch_sec();
    const std::string game_day = compute_game_day_key_utc8(epoch_now);
    DailyProgress progress{};
    progress.game_day = game_day;
    if (!cfg.reset_daily_progress) {
        if (auto pr = load_daily_progress(island_dir / "daily_progress.json", game_day); pr.ok()) {
            progress = std::move(pr.value);
        }
    }
    std::set<std::string> completed_set(progress.completed_ids.begin(), progress.completed_ids.end());

    WeightedTraversableGrid grid(base_grid);
    grid.apply_cell_overrides(overrides.cell_overrides);

    PoseEstimator2D pose;
    if (init_arrow.has_value()) {
        const Vec2d p = meta.px_to_tile(init_arrow->foot_px.x, init_arrow->foot_px.y);
        pose.reset(p.x, p.y, init_arrow->yaw_deg, 0.15, 3.0);
    } else {
        pose.reset(meta.grid_w * 0.5, meta.grid_h * 0.5, 0.0, 0.8, 12.0);
    }

    ReprobePolicy reprobe_policy(cfg.targets_per_reprobe, cfg.sigma_reprobe_thresh, 2);
    VisualOdometry2D vo;
    StallDetector stall(5, 1.2, 0.15);
    VirtualJoystick joy(*ctx.touch, *ctx.mapper, *ctx.clock);
    MinimapStateWriter state_writer(island_dir / "minimap_state.json", kDefaultMinimapMaxHz);

    auto recompute_plan = [&](TargetFilterResult& out_filt, TspPlanResult& out_tsp) {
        out_filt = filter_targets_with_overrides(base_objects, overrides, "woodcutting",
                                                 completed_set, cfg.species_mode);
        const int remain_cap = (cfg.max_trees > 0) ? std::max(0, cfg.max_trees) : 0;
        out_tsp = plan_partitioned_tsp(grid, {pose.pose().x, pose.pose().y},
                                       out_filt.active_targets, remain_cap);
    };

    TargetFilterResult filt{};
    TspPlanResult tsp{};
    recompute_plan(filt, tsp);

    int done_this_run = 0;
    int targets_since_reprobe = 0;
    int frame_counter = 0;
    std::map<std::string, int> miss_counts;
    double last_metric_t = run_t0;
    double last_call_check_t = run_t0;
    std::string stop_reason = "全部目标已完成";

    auto publish_state = [&](const std::string& target_id,
                             const std::vector<Waypoint>& wps,
                             const std::string& status,
                             bool force) {
        MinimapStateSnapshot s{};
        s.island_id = island_id;
        s.revision = override_rev;
        s.player_x = pose.pose().x;
        s.player_y = pose.pose().y;
        s.player_yaw_deg = pose.pose().yaw_deg;
        s.sigma_xy = pose.pose().sigma_xy;
        s.w_vo = pose.pose().w_vo;
        s.target_id = target_id;
        s.active_path.reserve(wps.size());
        for (const auto& w : wps) {
            s.active_path.push_back({w.x, w.y});
        }
        s.tsp_order = tsp.ordered_ids;
        s.targets_total = filt.total_trees;
        s.targets_done = static_cast<int>(completed_set.size());
        s.status = status;
        s.updated_at_ms = current_epoch_ms();
        (void)state_writer.publish(s, ctx.clock->now_s(), force);
    };

    publish_state("", {}, "running", true);

    std::size_t cursor = 0;
    while (cursor < tsp.ordered_indices.size()) {
        if (ctx.should_stop()) {
            stop_reason = "已手动停止";
            break;
        }
        if (detail::poll_thermal_and_check_pause(ctx)) {
            stop_reason = "温控暂停";
            break;
        }
        if (ctx.clock->now_s() >= run_deadline) {
            stop_reason = "达到最长运行时长";
            break;
        }
        if (cfg.max_trees > 0 && done_this_run >= cfg.max_trees) {
            stop_reason = "已达 max_trees 上限";
            break;
        }

        // 每棵树切换前零重启热重载 user_overrides.json。
        if (poll_overrides_if_updated(island_dir, override_rev, overrides)) {
            grid = WeightedTraversableGrid(base_grid);
            grid.apply_cell_overrides(overrides.cell_overrides);
            recompute_plan(filt, tsp);
            cursor = 0;
            detail::emit_info(ctx, "热重载 user_overrides.json (rev=" +
                                       std::to_string(override_rev) + ")，剩余目标 " +
                                       std::to_string(tsp.ordered_ids.size()) + " 棵");
            if (tsp.ordered_indices.empty()) {
                break;
            }
        }

        const std::size_t tidx = tsp.ordered_indices[cursor];
        const MapObject target = filt.active_targets[tidx];
        const auto spot_opt = select_approach_xy(grid, target);
        const Point goal_g = spot_opt.has_value()
                                 ? Point{spot_opt->gx, spot_opt->gy}
                                 : Point{std::clamp(static_cast<int>(std::floor(target.approach_x)),
                                                    0, std::max(0, grid.width() - 1)),
                                         std::clamp(static_cast<int>(std::floor(target.approach_y)),
                                                    0, std::max(0, grid.height() - 1))};
        const Vec2d anchor_xy = spot_opt.has_value()
                                    ? Vec2d{spot_opt->x, spot_opt->y}
                                    : Vec2d{goal_g.x + 0.5, goal_g.y + 0.5};

        // 2. 加权 A* 寻路 + 沿路点运动学/VO 融合推进。
        const double nav_deadline = ctx.clock->now_s() + cfg.nav_timeout_per_tree_s;
        int consecutive_jump_fails = 0;
        bool arrived = false;
        Image prev_frame;
        if (auto fc = ctx.frames->capture(); fc.ok()) {
            prev_frame = std::move(fc.value);
            ++frame_counter;
        }

        while (!ctx.should_stop() && ctx.clock->now_s() < nav_deadline) {
            const Point start_g{
                std::clamp(static_cast<int>(std::floor(pose.pose().x)), 0, std::max(0, grid.width() - 1)),
                std::clamp(static_cast<int>(std::floor(pose.pose().y)), 0, std::max(0, grid.height() - 1)),
            };
            const auto path = plan_path_astar(grid, start_g, goal_g, true);
            if (!path.found || path.waypoints.empty()) {
                detail::emit_warn(ctx, "目标 " + target.id + " 无可达路径，跳过");
                break;
            }
            publish_state(target.id, path.waypoints, "navigating", false);

            const double dist_to_goal = std::hypot(anchor_xy.x - pose.pose().x,
                                                   anchor_xy.y - pose.pose().y);
            if (dist_to_goal <= 0.85) {
                arrived = true;
                break;
            }

            const Waypoint& next_wp = (path.waypoints.size() >= 2u) ? path.waypoints[1] : path.waypoints[0];
            const double desired_yaw = normalize_angle_deg(
                std::atan2(next_wp.x - pose.pose().x, -(next_wp.y - pose.pose().y)) * kRadToDeg);
            const double yaw_err = angle_diff_deg(desired_yaw, pose.pose().yaw_deg);
            const bool turn_cam = std::abs(yaw_err) > 18.0;
            const double applied_cam_dx =
                turn_cam ? std::clamp(yaw_err / std::max(0.05, calib.deg_per_camera_px), -80.0, 80.0) : 0.0;
            if (turn_cam) {
                (void)joy.drag_camera(applied_cam_dx, 0.0, 3, 0.015, true);
            }
            // 镜头平滑转向期间用全向虚拟摇杆直接对准路点，并按剩余距离限幅步长避免过冲。
            const double post_yaw = normalize_angle_deg(
                pose.pose().yaw_deg + applied_cam_dx * calib.deg_per_camera_px);
            const double move_rel_deg = angle_diff_deg(desired_yaw, post_yaw);
            const double stick_angle = (-kNavPi * 0.5) + move_rel_deg * kDegToRad;
            const double step_dt = std::clamp(dist_to_goal / std::max(0.5, calib.v_walk), 0.08, 0.25);
            (void)joy.step_move(stick_angle, 1.0, step_dt, false);
            if (next_wp.jump) {
                (void)joy.tap_slot("jump_button", 0.05, true);
            }

            VoObservation vo_obs{};
            auto cur_cap = ctx.frames->capture();
            if (cur_cap.ok() && !cur_cap.value.empty()) {
                ++frame_counter;
                (void)detail::dismiss_incoming_call_if_present(ctx, cur_cap.value.view(), last_call_check_t);
                if (!prev_frame.empty()) {
                    vo_obs = vo.estimate(prev_frame.view(), cur_cap.value.view());
                }
                prev_frame = std::move(cur_cap.value);
            }

            MotionCommand mcmd{};
            mcmd.dt_s = step_dt;
            mcmd.moving = true;
            mcmd.move_rel_deg = move_rel_deg;
            mcmd.move_magnitude = 1.0;
            mcmd.camera_dx_px = applied_cam_dx;
            pose.predict_and_fuse(mcmd, vo_obs.valid ? &vo_obs : nullptr, calib);

            const bool stalled = stall.update(true, vo_obs);
            if (next_wp.jump && stalled) {
                ++consecutive_jump_fails;
                const GridEdge jedge{start_g.x, start_g.y, next_wp.gx, next_wp.gy};
                if (grid.record_jump_failure(jedge)) {
                    detail::emit_warn(ctx, "跳跃边连续失败 2 次，已动态封边并触发 A* 重规划");
                }
                stall.reset();
            } else if (!stalled && next_wp.jump) {
                consecutive_jump_fails = 0;
                grid.record_jump_success({start_g.x, start_g.y, next_wp.gx, next_wp.gy});
            }

            const ReprobeSignals sig{
                pose.pose().sigma_xy,
                targets_since_reprobe,
                consecutive_jump_fails,
                stalled,
                false,
            };
            if (reprobe_policy.should_reprobe(sig)) {
                joy.release_all();
                const Pose2D before_p = pose.pose();
                ++reprobes;
                if (auto hit = reprobe_player_on_map(ctx, meta, before_p, calib,
                                                     cfg.assume_min_zoom, cfg.manual_zoom_grace_s);
                    hit.has_value()) {
                    const Vec2d real_t = meta.px_to_tile(hit->foot_px.x, hit->foot_px.y);
                    pose.apply_map_anchor(real_t.x, real_t.y, hit->yaw_deg);
                    targets_since_reprobe = 0;
                    consecutive_jump_fails = 0;
                    stall.reset();
                }
            }

            const double now_t = ctx.clock->now_s();
            if (now_t - last_metric_t >= 2.0) {
                const double fps = static_cast<double>(frame_counter) / std::max(1e-3, now_t - run_t0);
                emit_nav_metric(ctx, island_id, override_rev, filt.total_trees,
                                static_cast<int>(completed_set.size()),
                                filt.active_include_zone_count + filt.active_exclude_zone_count,
                                pose.pose().sigma_xy, reprobes, fps);
                last_metric_t = now_t;
            }
        }
        joy.release_all();

        if (ctx.should_stop()) {
            stop_reason = "已手动停止";
            break;
        }

        // 3. 到达粗路点 -> 摇果 / 挥斧确认 / 软锚定 / 拾取 / 误标自愈。
        bool confirmed_hit = false;
        const bool want_shake = (cfg.species_mode == "shake_then_chop" || cfg.species_mode == "shake_only") &&
                                target.species == "fruit" && target.has_fruit_now;
        const bool want_chop = (cfg.species_mode != "shake_only");

        if (arrived) {
            if (want_shake) {
                const SweepPickupCounts sc = sweep_pickups(ctx, /*allow_shake=*/true);
                // 仅在实际点击到「摇树」胶囊时确认命中，避免空果树误触发软锚定、误记完成或绕过 2-miss 误标黑名单。
                if (sc.shake_clicks > 0) {
                    confirmed_hit = true;
                }
            }
            if (want_chop) {
                const Point act_pt = ctx.mapper->point("cast_button");
                const Rect canopy_roi = detail::map_720(*ctx.mapper, 480.0, 180.0, 320.0, 260.0);
                for (int h = 0; h < cfg.hits_per_tree && !ctx.should_stop(); ++h) {
                    auto before_c = ctx.frames->capture();
                    (void)ctx.touch->click(act_pt.x, act_pt.y);
                    sleep_interruptible(ctx, 0.45);
                    auto after_c = ctx.frames->capture();
                    if (after_c.ok()) {
                        ++frame_counter;
                        if (check_bag_full_toast(ctx, after_c.value.view())) {
                            stop_reason = "背包已满安全停止";
                            ctx.post_stop();
                            break;
                        }
                        if (cfg.auto_eat && ctx.food) {
                            const FoodStatus fs = ctx.food->inspect(after_c.value.view(), *ctx.mapper);
                            if (fs.hunger_zero || fs.low_stamina_toast) {
                                const auto er = run_auto_eat(ctx, AutoEatConfig{}, true);
                                if (er.outcome == EatOutcome::NoFoodConfigured ||
                                    er.outcome == EatOutcome::CircuitBroken) {
                                    stop_reason = "体力耗尽且无可用食物";
                                    ctx.post_stop();
                                    break;
                                }
                            }
                        }
                        if (before_c.ok()) {
                            const double diff = mean_absdiff_gray(
                                to_gray8(before_c.value.subview(canopy_roi)).view(),
                                to_gray8(after_c.value.subview(canopy_roi)).view());
                            if (diff >= 2.5) {
                                confirmed_hit = true;
                            }
                        }
                    }
                }
            }
            (void)sweep_pickups(ctx, /*allow_shake=*/false);
        }

        if (confirmed_hit) {
            // 严格守卫 sigma_xy < 0.45 * min_neighbor_dist 的软锚定。
            const double min_nb = min_neighbor_tree_distance(filt.active_targets, tidx);
            (void)pose.try_soft_anchor(anchor_xy, min_nb, PoseEstimator2D::kDefaultSoftAnchorAlpha);
            completed_set.insert(target.id);
            progress.completed_ids.assign(completed_set.begin(), completed_set.end());
            (void)save_daily_progress(island_dir / "daily_progress.json", progress);
            ++done_this_run;
            ++targets_since_reprobe;
            ++cursor;
        } else if (!ctx.should_stop()) {
            // 未确认命中：先记 miss_count，累计 2 次写入 runtime_false_positives（用户可手动恢复）。
            const int mc = ++miss_counts[target.id];
            if (mc >= 2) {
                if (std::find(overrides.runtime_false_positives.begin(),
                              overrides.runtime_false_positives.end(),
                              target.id) == overrides.runtime_false_positives.end()) {
                    overrides.runtime_false_positives.push_back(target.id);
                    overrides.revision = ++override_rev;
                    (void)save_user_overrides(island_dir / "user_overrides.json", overrides);
                    detail::emit_warn(ctx, "目标 " + target.id + " 连续 2 次未确认树木，已加入误标黑名单");
                }
            }
            ++cursor;
        }
    }

    joy.release_all();
    publish_state("", {}, "idle", true);
    const double total_s = std::max(1e-3, ctx.clock->now_s() - run_t0);
    emit_nav_metric(ctx, island_id, override_rev, filt.total_trees,
                    static_cast<int>(completed_set.size()),
                    filt.active_include_zone_count + filt.active_exclude_zone_count,
                    pose.pose().sigma_xy, reprobes,
                    static_cast<double>(frame_counter) / total_s);
    detail::emit_ok(ctx, "自动砍树结束（" + stop_reason + "）：本次完成 " +
                             std::to_string(done_this_run) + " 棵，今日累计 " +
                             std::to_string(completed_set.size()) + "/" +
                             std::to_string(filt.total_trees) + "，M 图纠偏 " +
                             std::to_string(reprobes) + " 次");
    return true;
}

std::string nav_probe_detect_json(const ImageView& img, const std::string& mode) {
    using namespace nav;
    JsonValue root = JsonValue::object();
    if (img.empty()) {
        root.set("ok", false);
        root.set("error", "empty image");
        return root.dump();
    }
    root.set("ok", true);
    root.set("mode", mode);
    root.set("width", img.width());
    root.set("height", img.height());

    const bool want_all = (mode.empty() || mode == "all");
    if (want_all || mode == "dhash") {
        root.set("dhash64", dhash64_to_hex(compute_dhash64(img)));
    }
    if (want_all || mode == "arrow") {
        const auto arrows = detect_all_map_player_arrows(img);
        JsonValue arr = JsonValue::array();
        for (const auto& a : arrows) {
            JsonValue item = JsonValue::object();
            item.set("cx", a.centroid_px.x);
            item.set("cy", a.centroid_px.y);
            item.set("foot_x", a.foot_px.x);
            item.set("foot_y", a.foot_px.y);
            item.set("yaw_deg", a.yaw_deg);
            item.set("confidence", a.confidence);
            item.set("area_px", a.area_px);
            arr.push_back(std::move(item));
        }
        root.set("arrows", std::move(arr));
    }
    if (want_all || mode == "objects") {
        IslandMeta meta{};
        meta.tile_size_px = 32.0;
        meta.pano_w = img.width();
        meta.pano_h = img.height();
        ClassicalVoxelObjectDetector det;
        const auto r = det.detect(img, meta);
        if (r.ok()) {
            JsonValue oarr = JsonValue::array();
            for (const auto& o : r.value.objects) {
                JsonValue item = JsonValue::object();
                item.set("id", o.id);
                item.set("species", o.species);
                item.set("has_fruit_now", o.has_fruit_now);
                item.set("x", o.x);
                item.set("y", o.y);
                item.set("dot_count", o.dot_count);
                item.set("confidence", o.confidence);
                oarr.push_back(std::move(item));
            }
            root.set("objects", std::move(oarr));
            root.set("grid_w", r.value.grid.width);
            root.set("grid_h", r.value.grid.height);
        } else {
            root.set("ok", false);
            root.set("error", r.error);
        }
    }
    return root.dump();
}

} // namespace petit
