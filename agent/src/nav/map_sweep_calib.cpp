#include "petit/nav/task_nav_actions.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/spherical_stitch.hpp"
#include "petit/virtual_joystick.hpp"
#include "../task_internal.hpp"

namespace petit::nav::detail {

struct SweepCaptureResult {
    std::vector<StitchTileInput> tiles;
    Image center_frame;
    int eff_rows = 1;
    int eff_cols = 1;
    int expanded_tiles = 0;
    std::string south_stop_reason = "fixed_grid";
    OuterBorderLandRatios border_ratios{};
};

namespace {

constexpr int kMaxAdaptiveRows = 12;
constexpr int kMaxAdaptiveCols = 8;
constexpr double kAdaptiveLandThresh = 0.12;
constexpr double kAdaptiveCornerRetryThresh = 0.14;
constexpr int kAdaptiveBandPx = 28;
constexpr double kStripUnchangedMadThresh = 1.5;

std::optional<Rect> player_mask_from_hit(const std::optional<PlayerArrowHit>& hit, int w, int h) {
    if (!hit.has_value()) return std::nullopt;
    const Rect& b = hit->bbox_px;
    return Rect{b.x - 56, b.y - 56, b.w + 112, b.h + 84}.clamped(w, h);
}

Rect viewport_roi_for_border(int fw, int fh) {
    if (fw >= 640 && fh >= 360) {
        const Rect& base = SphericalUnwarpSpec{}.roi;
        const int x0 = std::clamp(static_cast<int>(std::lround(base.x * fw / 1280.0)), 0, std::max(0, fw - 1));
        const int y0 = std::clamp(static_cast<int>(std::lround(base.y * fh / 720.0)), 0, std::max(0, fh - 1));
        const int rw = std::clamp(static_cast<int>(std::lround(base.w * fw / 1280.0)), 1, fw - x0);
        const int rh = std::clamp(static_cast<int>(std::lround(base.h * fh / 720.0)), 1, fh - y0);
        return {x0, y0, rw, rh};
    }
    return {0, 0, fw, fh};
}

bool is_strip_unchanged(const ImageView& prev, const ImageView& cur, const Rect& vp_roi) {
    if (prev.empty() || cur.empty() || prev.width() != cur.width() || prev.height() != cur.height()) return false;
    const Image g0 = to_gray8(prev.subview(vp_roi));
    const Image g1 = to_gray8(cur.subview(vp_roi));
    return mean_absdiff_gray(g0.view(), g1.view()) < kStripUnchangedMadThresh;
}

std::optional<PlayerArrowHit> detect_player_for_mask(const ImageView& frame,
                                                     const NameOcrCallback& name_cb,
                                                     const FullOcrCallback& full_cb,
                                                     std::string& io_self_name,
                                                     double foot_offset_px) {
    const auto loc = locate_player_adaptive(frame, name_cb, full_cb, io_self_name, {}, foot_offset_px);
    if (!loc.found) return std::nullopt;
    if (io_self_name.empty() && !loc.player.matched_name.empty()) {
        io_self_name = loc.player.matched_name;
    }
    return loc.player;
}

void turn_camera_for_calib(TaskContext& ctx,
                           VirtualJoystick& joy,
                           double delta_deg,
                           double deg_per_px) {
    const double dpp = std::clamp(deg_per_px, 0.08, 0.45);
    double rem = normalize_angle_deg(delta_deg);
    for (int i = 0; i < 8 && std::abs(rem) >= 3.0 && !ctx.should_stop(); ++i) {
        const double step = std::clamp(rem / dpp, -180.0, 180.0);
        if (std::abs(step) < 3.0) break;
        (void)joy.drag_camera(step, 0.0, 4, 0.015, false);
        rem -= step * dpp;
        sleep_interruptible(ctx, 0.03);
    }
}

bool walk_leg_guarded_calib(TaskContext& ctx,
                            VirtualJoystick& joy,
                            double duration_s,
                            double stick_mag,
                            bool sprint_tap,
                            double& out_elapsed_s) {
    out_elapsed_s = 0.0;
    VisualOdometry2D vo;
    StallDetector stall(4, 1.0, 0.15);
    auto prev_cap = ctx.frames->capture();
    const double mag = std::clamp(stick_mag, 0.25, 1.0);

    if (sprint_tap && !ctx.should_stop()) {
        (void)joy.tap_slot("sprint_button", 0.04, false);
        sleep_interruptible(ctx, 0.05);
    }

    while (out_elapsed_s < duration_s && !ctx.should_stop()) {
        const double dt = std::min(0.25, duration_s - out_elapsed_s);
        const bool release_now = (out_elapsed_s + dt + 1e-4 >= duration_s);
        (void)joy.step_move(-VirtualJoystick::kPi * 0.5, mag, dt, release_now);
        out_elapsed_s += dt;
        if (ctx.should_stop()) break;
        auto cur_cap = ctx.frames->capture();
        if (prev_cap.ok() && !prev_cap.value.empty() && cur_cap.ok() && !cur_cap.value.empty()) {
            const auto obs = vo.estimate(prev_cap.value.view(), cur_cap.value.view());
            if (stall.update(true, obs)) {
                joy.release_all();
                return true; // stalled
            }
        }
        prev_cap = std::move(cur_cap);
    }
    joy.release_move();
    return false;
}

std::optional<PlayerArrowHit> probe_calib_pose(TaskContext& ctx,
                                               const IslandMeta& meta,
                                               const Pose2D& pred,
                                               const CalibrationData& calib,
                                               bool assume_min_zoom,
                                               double grace_s,
                                               const ImageView& pano_bgr) {
    return reprobe_player_on_map(ctx, meta, pred, calib, assume_min_zoom, grace_s, nullptr, pano_bgr);
}

} // namespace

// 固定网格蛇形拖扫（fixed_grid 回退与 1x1 快速单帧路径）。
Result<SweepCaptureResult> capture_fixed_serpentine_tiles(TaskContext& ctx,
                                                          int cols,
                                                          int rows,
                                                          double overlap_ratio,
                                                          double foot_offset_px,
                                                          std::string& io_self_name) {
    cols = std::clamp(cols, 1, kMaxAdaptiveCols);
    rows = std::clamp(rows, 1, kMaxAdaptiveRows);
    const double overlap = std::clamp(overlap_ratio, 0.35, 0.80);

    auto first = ctx.frames->capture();
    if (!first.ok() || first.value.empty()) {
        return Result<SweepCaptureResult>::failure("抓拍大地图中心帧失败");
    }

    SweepCaptureResult out{};
    out.center_frame = first.value;
    out.eff_rows = rows;
    out.eff_cols = cols;
    out.south_stop_reason = "fixed_grid";

    const int fw = out.center_frame.width();
    const int fh = out.center_frame.height();
    const Rect vp_roi = viewport_roi_for_border(fw, fh);
    const auto name_cb = make_name_ocr_cb(ctx);
    const auto full_cb = make_full_ocr_cb(ctx);

    if (cols == 1 && rows == 1) {
        const auto ahit = detect_player_for_mask(out.center_frame.view(), name_cb, full_cb,
                                                 io_self_name, foot_offset_px);
        out.tiles.push_back({out.center_frame, 0, 0, player_mask_from_hit(ahit, fw, fh)});
        out.border_ratios = compute_outer_border_land_ratios(out.tiles, kAdaptiveBandPx, vp_roi);
        return Result<SweepCaptureResult>::success(std::move(out));
    }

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

    int cur_c = cols / 2;
    int cur_r = rows / 2;
    pan_delta(0 - cur_c, 0 - cur_r);
    cur_c = 0;
    cur_r = 0;

    out.tiles.reserve(static_cast<std::size_t>(cols * rows));
    for (int r = 0; r < rows && !ctx.should_stop(); ++r) {
        const bool rev = (r % 2) != 0;
        for (int step_i = 0; step_i < cols && !ctx.should_stop(); ++step_i) {
            const int c = rev ? (cols - 1 - step_i) : step_i;
            pan_delta(c - cur_c, r - cur_r);
            cur_c = c;
            cur_r = r;

            auto cap = ctx.frames->capture();
            if (!cap.ok() || cap.value.empty()) {
                return Result<SweepCaptureResult>::failure("蛇形扫图截屏失败");
            }
            const auto ahit = detect_player_for_mask(cap.value.view(), name_cb, full_cb,
                                                     io_self_name, foot_offset_px);
            out.tiles.push_back({std::move(cap.value), c, r, player_mask_from_hit(ahit, fw, fh)});
        }
    }
    if (ctx.should_stop()) {
        return Result<SweepCaptureResult>::failure("任务已停止");
    }
    out.border_ratios = compute_outer_border_land_ratios(out.tiles, kAdaptiveBandPx, vp_roi);
    return Result<SweepCaptureResult>::success(std::move(out));
}

// 四边见海自适应全岛蛇形扫图（上限 12x8）：
// 含东侧先外扩防阶梯缺口、球面边角触底回中段列 mid_c 重试与 1 行北侧回滑兜底。
Result<SweepCaptureResult> capture_adaptive_ocean_tiles(TaskContext& ctx,
                                                        int base_cols,
                                                        int base_rows,
                                                        double overlap_ratio,
                                                        double foot_offset_px,
                                                        std::string& io_self_name) {
    if (base_cols <= 1 && base_rows <= 1) {
        return capture_fixed_serpentine_tiles(ctx, 1, 1, overlap_ratio, foot_offset_px, io_self_name);
    }

    const int b_cols = std::clamp(base_cols, 1, kMaxAdaptiveCols);
    const int b_rows = std::clamp(base_rows, 1, kMaxAdaptiveRows);
    const double overlap = std::clamp(overlap_ratio, 0.35, 0.80);

    auto first = ctx.frames->capture();
    if (!first.ok() || first.value.empty()) {
        return Result<SweepCaptureResult>::failure("抓拍大地图中心帧失败");
    }

    SweepCaptureResult out{};
    out.center_frame = first.value;

    const int fw = out.center_frame.width();
    const int fh = out.center_frame.height();
    const Rect vp_roi = viewport_roi_for_border(fw, fh);
    const auto name_cb = make_name_ocr_cb(ctx);
    const auto full_cb = make_full_ocr_cb(ctx);

    const int half_h = std::clamp(static_cast<int>(std::lround(fw * (1.0 - overlap) * 0.45)), 40, fw / 3);
    const int half_v = std::clamp(static_cast<int>(std::lround(fh * (1.0 - overlap) * 0.38)), 30, fh / 3);
    const int big_hv = std::min(fh / 3, half_v + std::max(16, static_cast<int>(std::lround(40.0 * fh / 720.0))));
    const int cx = fw / 2;
    const int cy = static_cast<int>(std::lround(fh * (290.0 / 720.0)));

    auto swipe_dir = [&](int dr, int dc, int hv_px, bool record_step) {
        const int dur = record_step ? 320 : 280;
        const double settle = record_step ? 0.28 : 0.22;
        if (dc > 0) {
            (void)ctx.touch->swipe(cx + half_h, cy, cx - half_h, cy, dur, 0);
        } else if (dc < 0) {
            (void)ctx.touch->swipe(cx - half_h, cy, cx + half_h, cy, dur, 0);
        } else if (dr > 0) {
            (void)ctx.touch->swipe(cx, cy + hv_px, cx, cy - hv_px, dur, 0);
        } else {
            (void)ctx.touch->swipe(cx, cy - hv_px, cx, cy + hv_px, dur, 0);
        }
        sleep_interruptible(ctx, settle);
    };

    // 先从初始居中视野锚定至西北角（最多各推 b_cols/2 + 1、b_rows/2 + 1 步，见海或触顶/左即停）。
    Image cur = out.center_frame;
    for (int s = 0; s < std::max(1, b_cols / 2 + 1) && !ctx.should_stop(); ++s) {
        if (border_land_ratio(cur.subview(vp_roi), /*side=W*/ 2, kAdaptiveBandPx) < kAdaptiveLandThresh) break;
        swipe_dir(0, -1, half_v, false);
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty() || is_strip_unchanged(cur.view(), cap.value.view(), vp_roi)) break;
        cur = std::move(cap.value);
    }
    for (int s = 0; s < std::max(1, b_rows / 2 + 1) && !ctx.should_stop(); ++s) {
        if (border_land_ratio(cur.subview(vp_roi), /*side=N*/ 0, kAdaptiveBandPx) < kAdaptiveLandThresh) break;
        swipe_dir(-1, 0, half_v, false);
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty() || is_strip_unchanged(cur.view(), cap.value.view(), vp_roi)) break;
        cur = std::move(cap.value);
    }
    if (ctx.should_stop()) {
        return Result<SweepCaptureResult>::failure("任务已停止");
    }

    int cur_r = 0, cur_c = 0;
    int min_c = 0, max_c = 0;
    int min_r = 0, max_r = 0;
    std::map<std::pair<int, int>, std::size_t> captured;
    auto record_tile = [&](const Image& img, int r, int c) {
        if (captured.count({r, c}) != 0) return;
        const auto ahit = detect_player_for_mask(img.view(), name_cb, full_cb,
                                                 io_self_name, foot_offset_px);
        captured[{r, c}] = out.tiles.size();
        out.tiles.push_back({img, c, r, player_mask_from_hit(ahit, fw, fh)});
        min_c = std::min(min_c, c);
        max_c = std::max(max_c, c);
        min_r = std::min(min_r, r);
        max_r = std::max(max_r, r);
        if (!(r >= 0 && r < b_rows && c >= 0 && c < b_cols)) ++out.expanded_tiles;
    };
    record_tile(cur, 0, 0);

    bool aborted = false;
    auto move_step = [&](int dr, int dc, bool record, int hv_override = -1) -> bool {
        if (ctx.should_stop()) {
            aborted = true;
            return false;
        }
        const int hv = (hv_override > 0) ? hv_override : half_v;
        swipe_dir(dr, dc, hv, record);
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) {
            aborted = true;
            return false;
        }
        if (is_strip_unchanged(cur.view(), cap.value.view(), vp_roi)) {
            return false;
        }
        cur = std::move(cap.value);
        cur_r += dr;
        cur_c += dc;
        if (record) record_tile(cur, cur_r, cur_c);
        return true;
    };

    auto walk_to_col = [&](int target_c, bool record_new) -> bool {
        while (cur_c != target_c && !aborted) {
            const int sc = (target_c > cur_c) ? 1 : -1;
            const bool rec = record_new && (captured.count({cur_r, cur_c + sc}) == 0);
            bool moved = move_step(0, sc, rec);
            if (aborted) return false;
            if (!moved) {
                const int side = (sc > 0) ? 3 : 2; // 3=E, 2=W
                if (border_land_ratio(cur.subview(vp_roi), side, kAdaptiveBandPx) >= kAdaptiveLandThresh) {
                    moved = move_step(0, sc, rec);
                    if (aborted) return false;
                }
                if (!moved) return false;
            }
        }
        return !aborted;
    };

    auto extend_side = [&](int dc) {
        const int side = (dc > 0) ? 3 : 2;
        while (!aborted && !ctx.should_stop()) {
            const int nxt_c = cur_c + dc;
            if ((nxt_c < min_c || nxt_c > max_c) && (max_c - min_c + 1) >= kMaxAdaptiveCols) break;
            if (border_land_ratio(cur.subview(vp_roi), side, kAdaptiveBandPx) < kAdaptiveLandThresh) break;
            const bool rec = (captured.count({cur_r, nxt_c}) == 0);
            if (!move_step(0, dc, rec)) break;
        }
    };

    auto sweep_row = [&](bool prefer_east, bool skip_init_west) {
        const int lo_c = min_c;
        const int hi_c = std::max(max_c, b_cols - 1);
        if (cur_c <= lo_c) {
            if (!skip_init_west) extend_side(-1);
            if (!aborted && walk_to_col(hi_c, true)) extend_side(1);
        } else if (cur_c >= hi_c) {
            // 岛屿中段宽于北端时先向东扩扫至见海再折返向西，彻底消除东北阶梯缺口。
            extend_side(1);
            if (!aborted && walk_to_col(lo_c, true)) extend_side(-1);
        } else {
            const int d_west = cur_c - lo_c;
            const int d_east = hi_c - cur_c;
            const bool first_east = (d_west == d_east) ? prefer_east : (d_east < d_west);
            const int near_c = first_east ? hi_c : lo_c;
            const int far_c = first_east ? lo_c : hi_c;
            const int near_dc = first_east ? 1 : -1;
            const int far_dc = first_east ? -1 : 1;
            if (!aborted && walk_to_col(near_c, true)) extend_side(near_dc);
            if (!aborted && walk_to_col(far_c, true)) extend_side(far_dc);
        }
    };

    out.south_stop_reason = "ocean_reached";
    while (!aborted && !ctx.should_stop()) {
        sweep_row((cur_r % 2) == 0, cur_r == 0);
        if (aborted || ctx.should_stop()) {
            out.south_stop_reason = "aborted";
            break;
        }

        std::vector<std::pair<int, double>> row_items;
        bool has_south_land = false;
        for (const auto& [rc, idx] : captured) {
            if (rc.first != cur_r) continue;
            const double rv = border_land_ratio(out.tiles[idx].bgr.subview(vp_roi), /*side=S*/ 1, kAdaptiveBandPx);
            row_items.push_back({rc.second, rv});
            if (rv >= kAdaptiveLandThresh) has_south_land = true;
        }

        const bool in_base = (cur_r + 1) < b_rows;
        const int total_rows = max_r - min_r + 1;
        if (!in_base) {
            if (!has_south_land) {
                out.south_stop_reason = "ocean_reached";
                break;
            }
            if (total_rows >= kMaxAdaptiveRows) {
                out.south_stop_reason = "max_rows_limit";
                break;
            }
        }

        bool moved_s = move_step(1, 0, true);
        if (aborted) {
            out.south_stop_reason = "aborted";
            break;
        }
        if (!moved_s) {
            // 球面边角触底防早停：若同行中段底边仍见陆地 (>=0.14)，先横移至最靠近 mid_c 的列再尝试南移。
            double mid_c = static_cast<double>(cur_c);
            if (!row_items.empty()) {
                int lo = row_items.front().first, hi = row_items.front().first;
                for (const auto& it : row_items) {
                    lo = std::min(lo, it.first);
                    hi = std::max(hi, it.first);
                }
                mid_c = 0.5 * static_cast<double>(lo + hi);
            }
            std::optional<int> retry_c;
            for (const auto& [c, rv] : row_items) {
                if (c == cur_c || rv < kAdaptiveCornerRetryThresh) continue;
                if (!retry_c.has_value() || std::abs(c - mid_c) < std::abs(*retry_c - mid_c)) {
                    retry_c = c;
                }
            }
            if (retry_c.has_value()) {
                const int orig_c = cur_c;
                (void)walk_to_col(*retry_c, false);
                if (!aborted && cur_c != orig_c) {
                    moved_s = move_step(1, 0, true);
                    if (!aborted && !moved_s && big_hv > half_v) {
                        moved_s = move_step(1, 0, true, big_hv);
                    }
                }
            } else {
                bool cur_has_land = false;
                for (const auto& [c, rv] : row_items) {
                    if (c == cur_c && rv >= kAdaptiveCornerRetryThresh) cur_has_land = true;
                }
                if (cur_has_land && big_hv > half_v) {
                    moved_s = move_step(1, 0, true, big_hv);
                }
            }
            if (!moved_s) {
                out.south_stop_reason = has_south_land ? "physical_edge" : "ocean_reached";
                break;
            }
        }
    }

    // 北侧 1 行回滑兜底：若最北行顶边仍见陆地且未达 max_rows，回推至最北行后向上再试 1 行。
    bool top_trunc = false;
    for (const auto& [rc, idx] : captured) {
        if (rc.first == min_r &&
            border_land_ratio(out.tiles[idx].bgr.subview(vp_roi), /*side=N*/ 0, kAdaptiveBandPx) >= kAdaptiveLandThresh) {
            top_trunc = true;
            break;
        }
    }
    if (!aborted && !ctx.should_stop() && top_trunc && (max_r - min_r + 1) < kMaxAdaptiveRows) {
        bool back_ok = true;
        while (cur_r > min_r && !ctx.should_stop()) {
            const Image prev_cur = cur;
            swipe_dir(-1, 0, half_v, false);
            auto cap = ctx.frames->capture();
            if (!cap.ok() || cap.value.empty()) {
                back_ok = false;
                break;
            }
            cur = std::move(cap.value);
            --cur_r;
            if (is_strip_unchanged(prev_cur.view(), cur.view(), vp_roi) ||
                is_strip_unchanged(out.tiles.front().bgr.view(), cur.view(), vp_roi)) {
                break;
            }
        }
        if (back_ok && move_step(-1, 0, true)) {
            sweep_row(cur_c <= min_c, false);
        }
    }

    if (ctx.should_stop()) {
        return Result<SweepCaptureResult>::failure("任务已停止");
    }

    // 统一归零 grid_row / grid_col 下标以适配下游拼接器。
    for (auto& t : out.tiles) {
        t.grid_col -= min_c;
        t.grid_row -= min_r;
    }
    out.eff_rows = max_r - min_r + 1;
    out.eff_cols = max_c - min_c + 1;
    out.border_ratios = compute_outer_border_land_ratios(out.tiles, kAdaptiveBandPx, vp_roi);
    return Result<SweepCaptureResult>::success(std::move(out));
}

// 统一球面 / Huber SE(2) IRLS / Voronoi 拼接入口（带 1 次 is_collapsed_stitch 自动重试）。
Result<StitchResult> stitch_island_tiles_with_retry(const std::vector<StitchTileInput>& tiles,
                                                    double overlap_ratio,
                                                    double top_inset_ratio,
                                                    bool use_spherical_unwarp,
                                                    bool* out_used_spherical) {
    if (out_used_spherical != nullptr) *out_used_spherical = false;
    if (tiles.empty()) {
        return Result<StitchResult>::failure("输入瓦片为空");
    }
    const int raw_n = static_cast<int>(tiles.size());
    const bool want_advanced = use_spherical_unwarp && (top_inset_ratio <= 1e-6);
    const bool will_unwarp = want_advanced && (std::min(tiles[0].bgr.width(), tiles[0].bgr.height()) >= 256);

    if (want_advanced) {
        AdvancedStitchConfig acfg{};
        acfg.apply_spherical_unwarp = true;
        acfg.enable_huber_irls = true;
        acfg.enable_affine_6dof = true;
        acfg.enable_gain_comp = true;
        acfg.seam_px = 8.0;

        auto r1 = stitch_panorama_grid_advanced(tiles, acfg);
        if (r1.ok() && !is_collapsed_stitch(raw_n, r1.value.stitched_count)) {
            if (out_used_spherical != nullptr) *out_used_spherical = will_unwarp;
            return r1;
        }
        // 首次拼接折叠或丢块过多：自动放宽重叠阈值重试 1 次，仍失败时尝试经典蛇形回退。
        AdvancedStitchConfig acfg_retry = acfg;
        acfg_retry.min_overlap_ncc = 0.28;
        acfg_retry.enable_affine_6dof = false;
        auto r2 = stitch_panorama_grid_advanced(tiles, acfg_retry);
        if (r2.ok() && !is_collapsed_stitch(raw_n, r2.value.stitched_count)) {
            if (out_used_spherical != nullptr) *out_used_spherical = will_unwarp;
            return r2;
        }
    }

    StitchConfig scfg{};
    scfg.h_rect = default_mobile_map_homography(tiles[0].bgr.width(), tiles[0].bgr.height(), top_inset_ratio);
    scfg.apply_rectify = (top_inset_ratio > 1e-6);
    scfg.expected_overlap_ratio = overlap_ratio;
    scfg.min_pair_ncc = 0.25;
    auto fallback = stitch_panorama_serpentine(tiles, scfg);
    if (!fallback.ok()) return fallback;
    if (is_collapsed_stitch(raw_n, fallback.value.stitched_count)) {
        return Result<StitchResult>::failure("全景拼接发生折叠或严重丢块（已拒绝覆盖旧缓存）");
    }
    return fallback;
}

// 多速度平地走廊自动标定：选址 -> 可选纯平 A* 迁址 -> 正常走 / 冲刺 / 慢走 / 大角度转镜实测 + 标定清洗。
void run_multi_speed_flat_calibration(TaskContext& ctx,
                                      const WeightedTraversableGrid& grid,
                                      const IslandMeta& meta,
                                      const std::vector<MapObject>& obstacles,
                                      const PlayerArrowHit& before_arrow,
                                      CalibrationData& calib,
                                      bool assume_min_zoom,
                                      double grace_s,
                                      const ImageView& pano_bgr) {
    sanitize_calibration(calib);
    Vec2d cur_xy = meta.px_to_tile(before_arrow.foot_px.x, before_arrow.foot_px.y);
    double cur_yaw = before_arrow.yaw_deg;
    bool cur_yk = before_arrow.yaw_known;

    CalibrationCorridor corr = find_open_calibration_corridor(grid, cur_xy, obstacles, 2.0);
    VirtualJoystick joy(*ctx.touch, *ctx.mapper, *ctx.clock);

    if (!corr.valid && !ctx.should_stop()) {
        if (const auto spot = find_nearest_calibration_spot(grid, cur_xy, obstacles, 2.0, 24); spot.has_value()) {
            const Point start_pt{std::clamp(static_cast<int>(std::floor(cur_xy.x)), 0, std::max(0, grid.width() - 1)),
                                 std::clamp(static_cast<int>(std::floor(cur_xy.y)), 0, std::max(0, grid.height() - 1))};
            const Point goal_pt{std::clamp(static_cast<int>(std::floor(spot->x)), 0, std::max(0, grid.width() - 1)),
                                std::clamp(static_cast<int>(std::floor(spot->y)), 0, std::max(0, grid.height() - 1))};
            const auto path = plan_flat_calibration_path(grid, start_pt, goal_pt);
            if (path.found && path.waypoints.size() >= 2u) {
                petit::detail::emit_info(ctx, "原地标定直道不足，沿纯平无跳跃 A* 迁址至开阔平地");
                for (std::size_t i = 1; i < path.waypoints.size() && !ctx.should_stop(); ++i) {
                    const auto& wp = path.waypoints[i];
                    const double seg_d = std::hypot(wp.x - cur_xy.x, wp.y - cur_xy.y);
                    if (seg_d < 0.35) continue;
                    const double seg_yaw = normalize_angle_deg(std::atan2(wp.x - cur_xy.x, -(wp.y - cur_xy.y)) * kRadToDeg);
                    turn_camera_for_calib(ctx, joy, angle_diff_deg(seg_yaw, cur_yaw), calib.deg_per_camera_px);
                    cur_yaw = seg_yaw;
                    double el = 0.0;
                    const double walk_s = std::clamp(seg_d / std::max(0.8, calib.v_walk), 0.25, 2.8);
                    if (walk_leg_guarded_calib(ctx, joy, walk_s, 1.0, false, el)) break;
                    cur_xy = {wp.x, wp.y};
                }
                Pose2D pred{};
                pred.x = spot->x;
                pred.y = spot->y;
                pred.yaw_deg = cur_yaw;
                if (const auto rel = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr); rel.has_value()) {
                    cur_xy = meta.px_to_tile(rel->foot_px.x, rel->foot_px.y);
                    cur_yaw = rel->yaw_deg;
                    cur_yk = rel->yaw_known;
                }
                corr = find_open_calibration_corridor(grid, cur_xy, obstacles, 1.8);
            }
        }
    }

    if (!corr.valid) {
        petit::detail::emit_info(ctx, "自动标定跳过：周边无开阔平地直道，沿用清洗后的默认标定");
        return;
    }

    // 初始航向未知时先短步前探 0.45s 反推真实朝向。
    if (!cur_yk && !ctx.should_stop()) {
        double el_h = 0.0;
        const bool st_h = walk_leg_guarded_calib(ctx, joy, 0.45, 1.0, false, el_h);
        Pose2D pred{};
        pred.x = cur_xy.x;
        pred.y = cur_xy.y;
        if (!st_h && el_h >= 0.20) {
            if (const auto ph = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr); ph.has_value()) {
                const Vec2d p1 = meta.px_to_tile(ph->foot_px.x, ph->foot_px.y);
                if (std::hypot(p1.x - cur_xy.x, p1.y - cur_xy.y) >= 0.40) {
                    cur_yaw = normalize_angle_deg(std::atan2(p1.x - cur_xy.x, -(p1.y - cur_xy.y)) * kRadToDeg);
                    cur_yk = true;
                }
                cur_xy = p1;
                if (const auto c2 = find_open_calibration_corridor(grid, cur_xy, obstacles, 1.6); c2.valid) corr = c2;
            }
        }
    }

    if (cur_yk && !ctx.should_stop()) {
        turn_camera_for_calib(ctx, joy, angle_diff_deg(corr.heading_deg, cur_yaw), calib.deg_per_camera_px);
        cur_yaw = corr.heading_deg;
    }
    joy.release_all();
    if (ctx.should_stop()) return;

    // (1) 正常走速 v_walk 实测。
    double el_w = 0.0;
    const bool st_w = walk_leg_guarded_calib(ctx, joy, 1.4, 1.0, false, el_w);
    joy.release_all();
    if (st_w || el_w < 0.35 || ctx.should_stop()) {
        petit::detail::emit_warn(ctx, "平地标定正常走阶段遇阻，保留默认标定");
        return;
    }
    Pose2D pred{};
    pred.x = cur_xy.x;
    pred.y = cur_xy.y;
    pred.yaw_deg = cur_yaw;
    const auto p_w1 = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr);
    if (!p_w1.has_value()) return;
    const Vec2d xy_w1 = meta.px_to_tile(p_w1->foot_px.x, p_w1->foot_px.y);
    const double dist_w = std::hypot(xy_w1.x - cur_xy.x, xy_w1.y - cur_xy.y);
    const double v_walk_meas = dist_w / std::max(0.35, el_w);
    if (dist_w < 0.35 || v_walk_meas < 0.5 || v_walk_meas > 8.0) {
        sanitize_calibration(calib);
        return;
    }
    double v_walk = v_walk_meas;
    double v_sprint = std::clamp(v_walk * 1.45, v_walk, 12.0);
    double v_slow = std::clamp(v_walk * 0.55, 0.25, v_walk);
    double last_brg = normalize_angle_deg(std::atan2(xy_w1.x - cur_xy.x, -(xy_w1.y - cur_xy.y)) * kRadToDeg);
    double last_dist = dist_w;
    cur_xy = xy_w1;
    cur_yaw = p_w1->yaw_known ? p_w1->yaw_deg : last_brg;
    double active_dir = last_brg;

    // (2) 冲刺 v_sprint 实测（折返 180° 复用洁净直道，起步已冲刺则自动互换）。
    if (!ctx.should_stop()) {
        turn_camera_for_calib(ctx, joy, 180.0, calib.deg_per_camera_px);
        active_dir = normalize_angle_deg(active_dir + 180.0);
        last_dist = 0.0;
        double el_s = 0.0;
        const bool st_s = walk_leg_guarded_calib(ctx, joy, 1.2, 1.0, true, el_s);
        joy.release_all();
        if (!st_s && el_s >= 0.30 && !ctx.should_stop()) {
            pred.x = cur_xy.x;
            pred.y = cur_xy.y;
            if (const auto p_s1 = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr); p_s1.has_value()) {
                const Vec2d xy_s1 = meta.px_to_tile(p_s1->foot_px.x, p_s1->foot_px.y);
                const double dist_s = std::hypot(xy_s1.x - cur_xy.x, xy_s1.y - cur_xy.y);
                const double v_s_meas = dist_s / std::max(0.30, el_s);
                if (dist_s >= 0.40 && v_s_meas >= 0.5 && v_s_meas <= 12.0) {
                    if (v_s_meas < v_walk * 0.90) {
                        v_sprint = v_walk;
                        v_walk = v_s_meas;
                    } else {
                        v_sprint = v_s_meas;
                    }
                    last_brg = normalize_angle_deg(std::atan2(xy_s1.x - cur_xy.x, -(xy_s1.y - cur_xy.y)) * kRadToDeg);
                    last_dist = dist_s;
                    active_dir = last_brg;
                }
                cur_xy = xy_s1;
                cur_yaw = p_s1->yaw_known ? p_s1->yaw_deg : active_dir;
            }
        }
    }

    // (3) 慢走 v_slow_walk 实测（移动端摇杆 0.50 半推幅度）。
    if (!ctx.should_stop()) {
        turn_camera_for_calib(ctx, joy, 180.0, calib.deg_per_camera_px);
        active_dir = normalize_angle_deg(active_dir + 180.0);
        last_dist = 0.0;
        double el_sl = 0.0;
        const bool st_sl = walk_leg_guarded_calib(ctx, joy, 1.2, 0.50, false, el_sl);
        joy.release_all();
        if (!st_sl && el_sl >= 0.30 && !ctx.should_stop()) {
            pred.x = cur_xy.x;
            pred.y = cur_xy.y;
            if (const auto p_sl1 = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr); p_sl1.has_value()) {
                const Vec2d xy_sl1 = meta.px_to_tile(p_sl1->foot_px.x, p_sl1->foot_px.y);
                const double dist_sl = std::hypot(xy_sl1.x - cur_xy.x, xy_sl1.y - cur_xy.y);
                const double v_sl_meas = dist_sl / std::max(0.30, el_sl);
                if (dist_sl >= 0.25 && v_sl_meas >= 0.25 && v_sl_meas <= v_walk) {
                    v_slow = v_sl_meas;
                }
                if (dist_sl >= 0.60) {
                    last_brg = normalize_angle_deg(std::atan2(xy_sl1.x - cur_xy.x, -(xy_sl1.y - cur_xy.y)) * kRadToDeg);
                    last_dist = dist_sl;
                }
                cur_xy = xy_sl1;
                cur_yaw = p_sl1->yaw_known ? p_sl1->yaw_deg : last_brg;
            }
        }
    }

    // (4) 大角度转镜比例 deg_per_camera_px 实测（优先前后步行位移夹角，抗三角锯齿）。
    double dpp_est = calib.deg_per_camera_px;
    if (!ctx.should_stop()) {
        constexpr double kTurnDx720 = 180.0;
        const double yaw_t0 = cur_yaw;
        (void)joy.drag_camera(kTurnDx720, 0.0, 5, 0.015, false);
        sleep_interruptible(ctx, 0.10);
        double el_t = 0.0;
        const bool st_t = walk_leg_guarded_calib(ctx, joy, 0.80, 1.0, false, el_t);
        joy.release_all();
        if (!st_t && el_t >= 0.20 && !ctx.should_stop()) {
            pred.x = cur_xy.x;
            pred.y = cur_xy.y;
            if (const auto p_t1 = probe_calib_pose(ctx, meta, pred, calib, assume_min_zoom, grace_s, pano_bgr); p_t1.has_value()) {
                const Vec2d xy_t1 = meta.px_to_tile(p_t1->foot_px.x, p_t1->foot_px.y);
                const double dist_t = std::hypot(xy_t1.x - cur_xy.x, xy_t1.y - cur_xy.y);
                const double brg_t = normalize_angle_deg(std::atan2(xy_t1.x - cur_xy.x, -(xy_t1.y - cur_xy.y)) * kRadToDeg);
                const double signed_dyaw =
                    (last_dist >= 0.60 && dist_t >= 0.60)
                        ? angle_diff_deg(brg_t, last_brg)
                        : (p_t1->yaw_known ? angle_diff_deg(p_t1->yaw_deg, yaw_t0) : 0.0);
                if (signed_dyaw * kTurnDx720 > 0.0 && std::abs(signed_dyaw) >= 10.0) {
                    const double cand = std::abs(signed_dyaw) / kTurnDx720;
                    if (cand >= 0.08 && cand <= 0.45) {
                        dpp_est = cand;
                        calib.yaw_calibrated = true;
                    }
                }
            }
        }
    }

    calib.v_walk = v_walk;
    calib.v_sprint = v_sprint;
    calib.v_slow_walk = v_slow;
    calib.deg_per_camera_px = dpp_est;
    calib.speed_calibrated = true;
    sanitize_calibration(calib);
}

// 将新拼接全景图按 (reg_dx, reg_dy) 重采样回 prev 画布坐标系，保证零坐标系撕裂。
Image align_panorama_to_prev_frame(const ImageView& prev_bgr,
                                   const ImageView& new_bgr,
                                   double reg_dx,
                                   double reg_dy) {
    if (prev_bgr.empty()) return Image::from_view(new_bgr);
    if (new_bgr.empty()) return Image::from_view(prev_bgr);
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
        if (sy < 0.0f || sy > max_sy) continue;
        const int y0 = static_cast<int>(sy);
        const int y1 = std::min(y0 + 1, nh - 1);
        const float wy = sy - static_cast<float>(y0);
        const float edge_y = std::min(sy, max_sy - sy);
        const std::uint8_t* nr0 = new_owned.row(y0);
        const std::uint8_t* nr1 = new_owned.row(y1);
        std::uint8_t* dr = aligned.row(py);

        for (int px = 0; px < pw; ++px) {
            const float sx = static_cast<float>(px) - fdx;
            if (sx < 0.0f || sx > max_sx) continue;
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

} // namespace petit::nav::detail
