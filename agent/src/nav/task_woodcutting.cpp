#include "petit/nav/task_nav_actions.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/woodcutting_vision.hpp"
#include "petit/virtual_joystick.hpp"
#include "../task_internal.hpp"

namespace petit {

namespace nav {

namespace {

bool check_bag_full_toast(TaskContext& ctx, const ImageView& frame) {
    if (!ctx.ocr || !ctx.mapper || frame.empty()) return false;
    return petit::detail::find_ocr_roi(ctx, frame, ctx.mapper->roi("center_toast"),
                                       {"背包已满", "背包空间不足", "行囊已满"})
        .has_value();
}

struct SweepPickupCounts {
    int shake_clicks = 0;
    int pickup_clicks = 0;
};

SweepPickupCounts sweep_pickups(TaskContext& ctx, bool allow_shake) {
    SweepPickupCounts counts{};
    if (!ctx.frames || !ctx.touch || !ctx.mapper || !ctx.clock) return counts;
    for (int i = 0; i < 4 && !ctx.should_stop(); ++i) {
        auto cap = ctx.frames->capture();
        if (!cap.ok()) break;
        const auto pills = PickupDetector::detect_dark_interact_pills(cap.value.view(), *ctx.mapper);
        bool clicked = false;
        for (const Rect& box : pills) {
            const auto hits = petit::detail::ocr_roi(ctx, cap.value.view(), box);
            if (petit::detail::find_ocr_any(hits, {"雪球"}).has_value()) continue;
            const bool is_shake = allow_shake && petit::detail::find_ocr_any(hits, {"摇树"}).has_value();
            const bool is_pickup = petit::detail::find_ocr_any(hits, {"拾取"}).has_value();
            if (is_shake || is_pickup) {
                const Point c = box.center();
                if (ctx.touch->click(c.x, c.y)) {
                    if (is_shake) ++counts.shake_clicks;
                    else ++counts.pickup_clicks;
                    clicked = true;
                }
                sleep_interruptible(ctx, 0.35);
                break;
            }
        }
        if (!clicked) break;
    }
    return counts;
}

// 初始朝向未知（微标/姓名兜底）时，执行 0.55s 短距前走 + 强纠偏位移反推朝向；不足 10px 时右转 90° 重试一次。
void calibrate_unknown_heading(TaskContext& ctx, VirtualJoystick& joy, NavSession& nav) {
    if (!nav.active() || nav.pose().yaw_known || ctx.should_stop()) return;
    petit::detail::emit_info(ctx, "初始朝向未知，执行 0.55s 前向探测位移反推朝向");
    const double min_disp_tiles = 10.0 / std::max(8.0, nav.meta().tile_size_px);

    for (int attempt = 0; attempt < 2 && !ctx.should_stop() && !nav.pose().yaw_known; ++attempt) {
        if (attempt > 0) {
            const double dpp = std::max(0.08, nav.calibration().deg_per_camera_px);
            const double turn_dx = std::clamp(90.0 / dpp, -240.0, 240.0);
            (void)joy.drag_camera(turn_dx, 0.0, 4, 0.015, false);
            (void)nav.record_yaw_delta(static_cast<float>(turn_dx * dpp));
            sleep_interruptible(ctx, 0.08);
        }

        const Pose2D p0 = nav.pose();
        Image prev_f;
        if (auto fc = ctx.frames->capture(); fc.ok()) prev_f = std::move(fc.value);

        constexpr double kProbeWalkS = 0.55;
        constexpr int kSlices = 3;
        for (int i = 0; i < kSlices && !ctx.should_stop(); ++i) {
            const double dt = kProbeWalkS / kSlices;
            (void)joy.step_move(-kNavPi * 0.5, 1.0, dt, (i + 1 == kSlices));
            Image cur_f;
            if (auto fc = ctx.frames->capture(); fc.ok()) cur_f = std::move(fc.value);
            MotionCommand cmd{};
            cmd.dt_s = dt;
            cmd.moving = true;
            cmd.move_rel_deg = 0.0;
            cmd.move_magnitude = 1.0;
            (void)nav.record_motion(prev_f, cur_f, cmd);
            if (!cur_f.empty()) prev_f = std::move(cur_f);
        }
        joy.release_all();
        if (ctx.should_stop()) break;

        if (nav.maybe_reprobe(ctx, false, false, /*force=*/true)) {
            const Pose2D p1 = nav.pose();
            const double disp = std::hypot(p1.x - p0.x, p1.y - p0.y);
            if (p1.yaw_known) {
                petit::detail::emit_info(ctx, "位移反推初始朝向成功");
                break;
            }
            if (disp >= min_disp_tiles) {
                const double inferred = normalize_angle_deg(
                    std::atan2(p1.x - p0.x, -(p1.y - p0.y)) * kRadToDeg);
                nav.pose_estimator_mut().reset(p1.x, p1.y, inferred, 0.20, 8.0, true);
                petit::detail::emit_info(ctx, "位移反推初始朝向成功");
                break;
            }
        }
    }
    joy.release_all();
}

std::vector<TileCoord> to_tile_coords(const std::vector<Waypoint>& wps) {
    std::vector<TileCoord> out;
    out.reserve(wps.size());
    for (const auto& w : wps) {
        out.push_back(TileCoord{w.gx, w.gy});
    }
    return out;
}

} // namespace

} // namespace nav

bool run_auto_woodcutting(TaskContext& ctx) {
    return run_auto_woodcutting(ctx, nav::AutoWoodcuttingConfig{});
}

bool run_auto_woodcutting(TaskContext& ctx, const nav::AutoWoodcuttingConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        petit::detail::emit_err(ctx, "自动砍树失败：TaskContext 缺少核心依赖");
        return false;
    }

    const double run_t0 = ctx.clock->now_s();
    const double run_deadline = run_t0 + cfg.max_total_minutes * 60.0;
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);

    NavSessionOptions nopt{};
    nopt.use_cached_map = true;
    nopt.island_id = cfg.island_id;
    nopt.allow_initial_map_open = true;
    nopt.sigma_reprobe_thresh = static_cast<float>(cfg.sigma_reprobe_thresh);
    nopt.reprobe_every_n_events = cfg.targets_per_reprobe;
    nopt.min_reprobe_interval_s = 3.0;
    nopt.pi_root = pi_root;
    nopt.assume_min_zoom = cfg.assume_min_zoom;
    nopt.manual_zoom_grace_s = cfg.manual_zoom_grace_s;
    nopt.match_ncc_thresh = cfg.match_ncc_thresh;

    // 1. 统一挂载规范 NavSession（退化残图或缺失缓存按策略自动重建；低 NCC 按策略触发增量更新）。
    NavSession nav;
    NavIdleGuard idle_guard{&nav};
    auto trigger_auto_init_and_reattach = [&]() -> bool {
        if (!cfg.auto_init_if_missing) return false;
        petit::detail::emit_info(ctx, "未命中有效岛屿缓存，自动触发 PetitIslandMapInit");
        IslandMapInitConfig icfg{};
        icfg.pi_root = pi_root;
        icfg.assume_min_zoom = cfg.assume_min_zoom;
        icfg.manual_zoom_grace_s = cfg.manual_zoom_grace_s;
        if (!run_island_map_init(ctx, icfg)) return false;
        nopt.island_id.clear();
        return nav.try_attach(ctx, "woodcutting", nopt);
    };

    if (!nav.try_attach(ctx, "woodcutting", nopt)) {
        if (!trigger_auto_init_and_reattach()) {
            petit::detail::emit_err(ctx, "自动砍树：未能挂载有效岛屿缓存");
            return false;
        }
    }
    if (is_degenerate_island_cache(nav.meta(), nav.objects())) {
        petit::detail::emit_warn(ctx, "检测到退化残图缓存，尝试自动重建");
        if (!trigger_auto_init_and_reattach() || is_degenerate_island_cache(nav.meta(), nav.objects())) {
            petit::detail::emit_err(ctx, "自动砍树：岛屿缓存退化且未能重建");
            return false;
        }
    }
    if (nav.attach_ncc() < cfg.low_ncc_warn_thresh) {
        petit::detail::emit_warn(ctx, "当前中心帧与缓存 NCC=" + std::to_string(nav.attach_ncc()) +
                                          " 低于阈值（疑似改建或换季）");
        if (cfg.auto_update_on_low_ncc) {
            IslandMapUpdateConfig ucfg{};
            ucfg.pi_root = pi_root;
            ucfg.island_id = nav.island_id();
            ucfg.assume_min_zoom = cfg.assume_min_zoom;
            ucfg.manual_zoom_grace_s = cfg.manual_zoom_grace_s;
            if (run_island_map_update(ctx, ucfg)) {
                nopt.island_id = nav.island_id();
                (void)nav.try_attach(ctx, "woodcutting", nopt);
            }
        }
    }

    const std::int64_t epoch_now =
        (cfg.now_epoch_sec_override > 0) ? cfg.now_epoch_sec_override : current_epoch_sec();
    const std::string game_day = compute_game_day_key_utc8(epoch_now);
    DailyProgress progress{};
    progress.game_day = game_day;
    if (!cfg.reset_daily_progress) {
        if (auto pr = load_daily_progress(nav.island_dir() / "daily_progress.json", game_day); pr.ok()) {
            progress = std::move(pr.value);
        }
    }
    std::set<std::string> completed_set(progress.completed_ids.begin(), progress.completed_ids.end());

    VirtualJoystick joy(*ctx.touch, *ctx.mapper, *ctx.clock);
    if (!nav.pose().yaw_known) {
        calibrate_unknown_heading(ctx, joy, nav);
    }

    auto recompute_plan = [&](TargetFilterResult& out_filt, TspPlanResult& out_tsp) {
        out_filt = filter_targets_with_overrides(nav.objects(), nav.overrides(), "woodcutting",
                                                 completed_set, cfg.species_mode);
        const int remain_cap = (cfg.max_trees > 0) ? std::max(0, cfg.max_trees) : 0;
        out_tsp = plan_partitioned_tsp(nav.grid(), {nav.pose().x, nav.pose().y},
                                       out_filt.active_targets, remain_cap);
        nav.set_progress_counts(out_filt.total_trees, static_cast<int>(completed_set.size()), out_tsp.ordered_ids);
    };

    TargetFilterResult filt{};
    TspPlanResult tsp{};
    recompute_plan(filt, tsp);

    if (!filt.active_targets.empty() && tsp.ordered_indices.empty()) {
        nav.publish_state("unreachable", std::nullopt, {}, true, "", "unreachable");
        petit::detail::emit_warn(ctx, "剩余树木目标均不可达");
        return true;
    }

    int done_this_run = 0;
    int frame_counter = 0;
    std::map<std::string, int> miss_counts;
    double last_metric_t = run_t0;
    double last_call_check_t = run_t0;
    std::string stop_reason = "全部目标已完成";

    nav.publish_state("running", std::nullopt, {}, true, "", "running");

    std::size_t cursor = 0;
    while (cursor < tsp.ordered_indices.size()) {
        if (ctx.should_stop()) { stop_reason = "已手动停止"; break; }
        if (petit::detail::poll_thermal_and_check_pause(ctx)) { stop_reason = "温控暂停"; break; }
        if (ctx.clock->now_s() >= run_deadline) { stop_reason = "达到最长运行时长"; break; }
        if (cfg.max_trees > 0 && done_this_run >= cfg.max_trees) { stop_reason = "已达 max_trees 上限"; break; }

        if (nav.poll_overrides()) {
            recompute_plan(filt, tsp);
            cursor = 0;
            petit::detail::emit_info(ctx, "热重载 user_overrides.json (rev=" +
                                              std::to_string(nav.override_revision()) + ")，剩余目标 " +
                                              std::to_string(tsp.ordered_ids.size()) + " 棵");
            if (tsp.ordered_indices.empty()) break;
        }

        const std::size_t tidx = tsp.ordered_indices[cursor];
        const MapObject target = filt.active_targets[tidx];
        const auto spot_opt = select_approach_xy(nav.grid(), target);
        const Point goal_g = spot_opt.has_value()
                                 ? Point{spot_opt->gx, spot_opt->gy}
                                 : Point{std::clamp(static_cast<int>(std::floor(target.approach_x)),
                                                    0, std::max(0, nav.grid().width() - 1)),
                                         std::clamp(static_cast<int>(std::floor(target.approach_y)),
                                                    0, std::max(0, nav.grid().height() - 1))};
        const Vec2d anchor_xy = spot_opt.has_value()
                                    ? Vec2d{spot_opt->x, spot_opt->y}
                                    : Vec2d{goal_g.x + 0.5, goal_g.y + 0.5};

        // 2. 加权 A* 寻路 + 统一 NavSession 运动学/VO 融合推进（|yaw_err|>42° 松杆原地转向并重置 VO 窗口）。
        const double nav_deadline = ctx.clock->now_s() + cfg.nav_timeout_per_tree_s;
        bool arrived = false;
        Image prev_frame;
        if (auto fc = ctx.frames->capture(); fc.ok()) {
            prev_frame = std::move(fc.value);
            ++frame_counter;
        }

        while (!ctx.should_stop() && ctx.clock->now_s() < nav_deadline) {
            const Pose2D cur_p = nav.pose();
            const Point start_g{
                std::clamp(static_cast<int>(std::floor(cur_p.x)), 0, std::max(0, nav.grid().width() - 1)),
                std::clamp(static_cast<int>(std::floor(cur_p.y)), 0, std::max(0, nav.grid().height() - 1)),
            };
            const auto path = plan_path_astar(nav.grid(), start_g, goal_g, true);
            if (!path.found || path.waypoints.empty()) {
                petit::detail::emit_warn(ctx, "目标 " + target.id + " 无可达路径，跳过");
                break;
            }
            nav.publish_state("navigating", TileCoord{goal_g.x, goal_g.y},
                              to_tile_coords(path.waypoints), false, target.id, "running");

            const double dist_to_goal = std::hypot(anchor_xy.x - cur_p.x, anchor_xy.y - cur_p.y);
            if (dist_to_goal <= 0.85) {
                arrived = true;
                break;
            }

            const Waypoint& next_wp = (path.waypoints.size() >= 2u) ? path.waypoints[1] : path.waypoints[0];
            const double desired_yaw = normalize_angle_deg(
                std::atan2(next_wp.x - cur_p.x, -(next_wp.y - cur_p.y)) * kRadToDeg);
            const double yaw_err = angle_diff_deg(desired_yaw, cur_p.yaw_deg);
            const double dpp = std::max(0.08, nav.calibration().deg_per_camera_px);

            if (std::abs(yaw_err) > 42.0) {
                joy.release_move();
                double rem = yaw_err;
                for (int ti = 0; ti < 6 && std::abs(rem) > 22.0 && !ctx.should_stop(); ++ti) {
                    const double dx = std::clamp(rem / dpp, -120.0, 120.0);
                    if (std::abs(dx) < 3.0) break;
                    (void)joy.drag_camera(dx, 0.0, 4, 0.015, false);
                    (void)nav.record_yaw_delta(static_cast<float>(dx * dpp));
                    rem = angle_diff_deg(desired_yaw, nav.pose().yaw_deg);
                    sleep_interruptible(ctx, 0.03);
                }
                nav.pose_estimator_mut().reset_visual_window();
                nav.stall_detector_mut().reset();
                prev_frame = Image{};
                if (auto fc = ctx.frames->capture(); fc.ok()) {
                    prev_frame = std::move(fc.value);
                    ++frame_counter;
                }
                continue;
            }

            const bool turn_cam = std::abs(yaw_err) > 18.0;
            const double applied_cam_dx = turn_cam ? std::clamp(yaw_err / dpp, -80.0, 80.0) : 0.0;
            if (turn_cam) {
                (void)joy.drag_camera(applied_cam_dx, 0.0, 3, 0.015, true);
            }
            const double post_yaw = normalize_angle_deg(cur_p.yaw_deg + applied_cam_dx * dpp);
            const double move_rel_deg = angle_diff_deg(desired_yaw, post_yaw);
            const double stick_angle = (-kNavPi * 0.5) + move_rel_deg * kDegToRad;
            const double step_dt = std::clamp(dist_to_goal / std::max(0.5, nav.calibration().v_walk), 0.08, 0.25);
            (void)joy.step_move(stick_angle, 1.0, step_dt, false);
            if (next_wp.jump) {
                (void)joy.tap_slot("jump_button", 0.05, true);
            }

            Image cur_frame;
            if (auto cur_cap = ctx.frames->capture(); cur_cap.ok() && !cur_cap.value.empty()) {
                ++frame_counter;
                (void)petit::detail::dismiss_incoming_call_if_present(ctx, cur_cap.value.view(), last_call_check_t);
                cur_frame = std::move(cur_cap.value);
            }

            MotionCommand mcmd{};
            mcmd.dt_s = step_dt;
            mcmd.moving = true;
            mcmd.move_rel_deg = move_rel_deg;
            mcmd.move_magnitude = 1.0;
            mcmd.camera_dx_px = applied_cam_dx;
            (void)nav.record_motion(prev_frame, cur_frame, mcmd);
            if (!cur_frame.empty()) prev_frame = std::move(cur_frame);

            const bool stalled = nav.is_stalled();
            if (next_wp.jump && stalled) {
                const GridEdge jedge{start_g.x, start_g.y, next_wp.gx, next_wp.gy};
                const bool edge_blk = nav.grid_mut().record_jump_failure(jedge);
                const bool cell_blk = nav.record_jump_fail_at_cell(next_wp.gx, next_wp.gy);
                if (edge_blk || cell_blk) {
                    petit::detail::emit_warn(ctx, "跳跃格连续失败 2 次，已动态封锁邻接跳跃边并触发 A* 重规划");
                }
                nav.stall_detector_mut().reset();
            } else if (!stalled && next_wp.jump) {
                nav.reset_jump_fail_at_cell(next_wp.gx, next_wp.gy);
                nav.grid_mut().record_jump_success({start_g.x, start_g.y, next_wp.gx, next_wp.gy});
            }

            if (stalled || nav.pose().sigma_xy >= cfg.sigma_reprobe_thresh) {
                joy.release_all();
                if (nav.maybe_reprobe(ctx, stalled, false, false)) {
                    prev_frame = Image{};
                }
            }

            const double now_t = ctx.clock->now_s();
            if (now_t - last_metric_t >= 2.0) {
                const double fps = static_cast<double>(frame_counter) / std::max(1e-3, now_t - run_t0);
                emit_nav_metric(ctx, nav.opaque_island_key(), nav.override_revision(), filt.total_trees,
                                static_cast<int>(completed_set.size()),
                                filt.active_include_zone_count + filt.active_exclude_zone_count,
                                nav.pose().sigma_xy, nav.reprobe_count(), fps);
                last_metric_t = now_t;
            }
        }
        joy.release_all();
        if (ctx.should_stop()) { stop_reason = "已手动停止"; break; }

        // 3. 到达树边 -> 摇果 / 昼夜 3D 树干精瞄 + 暗夜俯视角单斧探测挥砍 -> 软锚定 -> 拾取 -> 误标自愈。
        bool confirmed_hit = false;
        const bool want_shake = (cfg.species_mode == "shake_then_chop" || cfg.species_mode == "shake_only") &&
                                target.species == "fruit" && target.has_fruit_now;
        const bool want_chop = (cfg.species_mode != "shake_only");

        if (arrived) {
            if (want_shake) {
                const SweepPickupCounts sc = sweep_pickups(ctx, /*allow_shake=*/true);
                if (sc.shake_clicks > 0) confirmed_hit = true;
            }
            if (want_chop && !ctx.should_stop()) {
                if (spot_opt.has_value()) {
                    const double face_err = angle_diff_deg(spot_opt->face_yaw_deg, nav.pose().yaw_deg);
                    if (std::abs(face_err) > 18.0) {
                        const double dpp = std::max(0.08, nav.calibration().deg_per_camera_px);
                        const double fdx = std::clamp(face_err / dpp, -120.0, 120.0);
                        (void)joy.drag_camera(fdx, 0.0, 3, 0.015, false);
                        (void)nav.record_yaw_delta(static_cast<float>(fdx * dpp));
                    }
                }

                std::optional<TrunkCandidate> trunk;
                if (auto fc = ctx.frames->capture(); fc.ok() && !fc.value.empty()) {
                    ++frame_counter;
                    trunk = detect_3d_tree_trunk(fc.value.view());
                }
                if (trunk.has_value() && std::abs(trunk->offset_x_norm) > 0.22 && !ctx.should_stop()) {
                    const double fine_dx = std::clamp(trunk->offset_x_norm * 140.0, -90.0, 90.0);
                    (void)joy.drag_camera(fine_dx, 0.0, 3, 0.015, false);
                    (void)nav.record_yaw_delta(static_cast<float>(fine_dx * nav.calibration().deg_per_camera_px));
                    if (auto fc2 = ctx.frames->capture(); fc2.ok() && !fc2.value.empty()) {
                        ++frame_counter;
                        trunk = detect_3d_tree_trunk(fc2.value.view());
                    }
                }

                const double dist_to_trunk = std::hypot(target.trunk_x - nav.pose().x,
                                                        target.trunk_y - nav.pose().y);
                const bool probe_chop_mode = !trunk.has_value() && dist_to_trunk <= 1.5;
                if (trunk.has_value() || probe_chop_mode) {
                    const std::optional<Rect> trunk_box =
                        trunk.has_value() ? std::optional<Rect>(trunk->bbox) : std::nullopt;
                    const Point act_pt = ctx.mapper->point("cast_button");
                    const Rect canopy_roi = petit::detail::map_720(*ctx.mapper, 480.0, 180.0, 320.0, 260.0);
                    for (int h = 0; h < cfg.hits_per_tree && !ctx.should_stop(); ++h) {
                        auto before_c = ctx.frames->capture();
                        (void)ctx.touch->click(act_pt.x, act_pt.y);
                        sleep_interruptible(ctx, 0.45);
                        auto after_c = ctx.frames->capture();
                        if (!after_c.ok()) continue;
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
                        bool hit_now = false;
                        if (before_c.ok()) {
                            const ChopFeedback fb = detect_chop_hit_feedback(
                                before_c.value.view(), after_c.value.view(), trunk_box, false);
                            const double legacy_diff = mean_absdiff_gray(
                                to_gray8(before_c.value.subview(canopy_roi)).view(),
                                to_gray8(after_c.value.subview(canopy_roi)).view());
                            if (fb.hit || legacy_diff >= 2.5) hit_now = true;
                        }
                        if (hit_now) {
                            confirmed_hit = true;
                        } else if (h == 0 && probe_chop_mode) {
                            break;
                        }
                    }
                }
            }
            (void)sweep_pickups(ctx, /*allow_shake=*/false);
        }

        if (confirmed_hit) {
            const double min_nb = min_neighbor_tree_distance(filt.active_targets, tidx);
            (void)nav.pose_estimator_mut().try_soft_anchor(anchor_xy, min_nb, PoseEstimator2D::kDefaultSoftAnchorAlpha);
            completed_set.insert(target.id);
            progress.completed_ids.assign(completed_set.begin(), completed_set.end());
            (void)save_daily_progress(nav.island_dir() / "daily_progress.json", progress);
            ++done_this_run;
            nav.notify_event_completed();
            nav.set_progress_counts(filt.total_trees, static_cast<int>(completed_set.size()), tsp.ordered_ids);
            (void)nav.maybe_reprobe(ctx, false, false, false);
            ++cursor;
        } else if (!ctx.should_stop()) {
            const int mc = ++miss_counts[target.id];
            if (mc >= 2) {
                auto& ov = nav.overrides_mut();
                if (std::find(ov.runtime_false_positives.begin(), ov.runtime_false_positives.end(), target.id) ==
                    ov.runtime_false_positives.end()) {
                    ov.runtime_false_positives.push_back(target.id);
                    ov.revision = nav.override_revision() + 1;
                    (void)save_user_overrides(nav.island_dir() / "user_overrides.json", ov);
                    petit::detail::emit_warn(ctx, "目标 " + target.id + " 连续 2 次未确认树木，已加入误标黑名单");
                }
            }
            ++cursor;
        }
    }

    joy.release_all();
    nav.publish_state("idle", std::nullopt, {}, true, "", "idle");
    const double total_s = std::max(1e-3, ctx.clock->now_s() - run_t0);
    emit_nav_metric(ctx, nav.opaque_island_key(), nav.override_revision(), filt.total_trees,
                    static_cast<int>(completed_set.size()),
                    filt.active_include_zone_count + filt.active_exclude_zone_count,
                    nav.pose().sigma_xy, nav.reprobe_count(),
                    static_cast<double>(frame_counter) / total_s);
    petit::detail::emit_ok(ctx, "自动砍树结束（" + stop_reason + "）：本次完成 " +
                                    std::to_string(done_this_run) + " 棵，今日累计 " +
                                    std::to_string(completed_set.size()) + "/" +
                                    std::to_string(filt.total_trees) + "，M 图纠偏 " +
                                    std::to_string(nav.reprobe_count()) + " 次");
    return true;
}

} // namespace petit
