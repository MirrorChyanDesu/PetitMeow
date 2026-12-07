#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/virtual_joystick.hpp"
#include "petit/water_vision.hpp"

namespace petit {

namespace {

bool run_one_bite_and_reel(TaskContext& ctx,
                           const PatrolFishingConfig& cfg,
                           IlluminantCache& illum_cache,
                           PatrolFishingResult& out,
                           double& last_call_check_t) {
    if (!ctx.bite || !ctx.frames || !ctx.clock || !ctx.mapper || !ctx.touch) return false;
    const double wait_start = ctx.clock->now_s();
    bool got_bite = false;
    bool got_early_dialogue = false;
    Image early_frame;
    int idle_streak = 0;

    while ((ctx.clock->now_s() - wait_start) < cfg.bite_timeout_s) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) return false;
        auto cap = ctx.frames->capture();
        if (!cap.ok()) return false;
        const ImageView fv = cap.value.view();
        if (ctx.bite->detect(fv, *ctx.mapper).has_value()) {
            got_bite = true;
            break;
        }
        if (ctx.dialogue && ctx.dialogue->detect(fv, *ctx.mapper).has_value()) {
            got_early_dialogue = true;
            early_frame = std::move(cap.value);
            break;
        }
        (void)detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5);
        if ((ctx.clock->now_s() - wait_start) >= 1.8 && ctx.hud_probe &&
            ctx.hud_probe->is_idle_hud(fv, *ctx.mapper)) {
            if (++idle_streak >= 3) return false;
        } else {
            idle_streak = 0;
        }
        const double poll_s = ctx.thermal ? ctx.thermal->frame_interval_s(ActivityPhase::WaitBite) : 0.06;
        ctx.clock->sleep_s(std::max(0.02, poll_s));
    }

    ReelResult rr{};
    if (got_early_dialogue) {
        rr.outcome = ReelOutcome::NewCatch;
        rr.dialogue_frame = std::move(early_frame);
    } else if (got_bite) {
        detail::emit_info(ctx, "检测到咬钩！开始收线控线……");
        FixedFishingConfig fcfg{};
        fcfg.reel_timeout_s = cfg.reel_timeout_s;
        fcfg.gentle_redline = cfg.gentle_redline;
        fcfg.ocr_catch_name = cfg.ocr_catch_name;
        rr = run_reel_loop(ctx, fcfg, illum_cache);
        out.red_events += rr.red_events;
        if (rr.outcome != ReelOutcome::Caught && rr.outcome != ReelOutcome::NewCatch) {
            if (rr.outcome == ReelOutcome::Timeout) {
                detail::emit_warn(ctx, "收线超时脱钩（累计上鱼 " + std::to_string(out.total_catches) + " 条）");
            } else if (rr.outcome == ReelOutcome::CaptureFailed) {
                out.ok = false;
                out.message = "收线过程中截屏失败";
            }
            return false;
        }
    } else {
        // 等咬钩超时：轻点抛竿键收竿。
        detail::emit_warn(ctx, "等待咬钩超时，收竿继续巡逻");
        const Point cp = ctx.mapper->point("cast_button");
        (void)ctx.touch->click(cp.x, cp.y);
        ctx.clock->sleep_s(0.6);
        return false;
    }

    ++out.total_catches;
    std::optional<std::string> fish_name;
    if (rr.outcome == ReelOutcome::NewCatch) {
        ++out.new_catches;
        if (cfg.ocr_catch_name && !rr.dialogue_frame.empty()) {
            std::vector<std::string> texts;
            for (const auto& h : detail::ocr_roi(ctx, rr.dialogue_frame.view(), ctx.mapper->roi("dialogue_text"))) {
                texts.push_back(h.text);
            }
            fish_name = extract_catch_name(texts, /*dialogue_only=*/true);
        }
        const Point cont = ctx.mapper->point("dialogue_continue");
        for (int k = 0; k < 6 && !ctx.should_stop(); ++k) {
            (void)ctx.touch->click(cont.x, cont.y);
            ctx.clock->sleep_s(0.4);
            auto c = ctx.frames->capture();
            if (c.ok() && ctx.hud_probe && ctx.hud_probe->is_idle_hud(c.value.view(), *ctx.mapper)) break;
        }
    } else if (cfg.ocr_catch_name) {
        ctx.clock->sleep_s(0.25);
        if (auto c = ctx.frames->capture(); c.ok()) {
            std::vector<std::string> texts;
            for (const auto& h : detail::ocr_roi(ctx, c.value.view(), ctx.mapper->roi("catch_toast"))) {
                texts.push_back(h.text);
            }
            fish_name = extract_catch_name(texts, /*dialogue_only=*/false);
        }
    }
    if (fish_name.has_value()) {
        out.harvest_counts[*fish_name] += 1;
    }
    detail::emit_ok(ctx, "巡逻上鱼：" + fish_name.value_or("未知渔获") +
                             (rr.outcome == ReelOutcome::NewCatch ? "（新图鉴！）" : "") +
                             "｜累计上鱼 " + std::to_string(out.total_catches) +
                             " / 抛竿 " + std::to_string(out.casts_attempted) +
                             " / 鱼影 " + std::to_string(out.fish_sighted) +
                             " / 红线 " + std::to_string(out.red_events));
    return true;
}

bool ensure_stamina_ok(TaskContext& ctx, const ImageView& fv, bool auto_eat, int& eat_attempts) {
    if (!ctx.food) return true;
    const FoodStatus st = ctx.food->inspect(fv, *ctx.mapper);
    if (!st.hunger_zero && !st.low_stamina_toast) return true;
    if (!auto_eat) return false;
    AutoEatConfig ecfg{};
    const auto er = run_auto_eat(ctx, ecfg, /*force_attempt=*/false);
    eat_attempts += er.attempts;
    return er.outcome == EatOutcome::AteRestored ||
           er.outcome == EatOutcome::OvereatDismissed ||
           er.outcome == EatOutcome::NotNeeded;
}

bool check_bag_full(TaskContext& ctx, const ImageView& fv) {
    std::vector<std::string> texts;
    for (const auto& h : detail::ocr_roi(ctx, fv, ctx.mapper->roi("center_toast"))) {
        texts.push_back(h.text);
    }
    return is_bag_full_texts(texts);
}

// 与 VirtualJoystick::push 无障碍单指短步 swipe(260ms) 对齐。
constexpr double kAccessibilityPushDtS = 0.26;

} // namespace

// ---- PetitCoastalFishing（海岸巡逻海钓） ----

PatrolFishingResult run_coastal_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg) {
    PatrolFishingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    nav::NavSession nav;
    nav::NavSessionOptions nav_opt{};
    nav_opt.use_cached_map = cfg.use_cached_map;
    nav_opt.island_id = cfg.island_id;
    (void)nav.try_attach(ctx, "coastal_fishing", nav_opt);
    nav::NavIdleGuard nav_idle_guard{&nav};

    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);
    const double start_t = ctx.clock->now_s();
    const double deadline = start_t + std::max(1.0, cfg.patrol_minutes * 60.0);
    const bool one_way = (cfg.patrol_mode == "one_way" || cfg.patrol_mode == "single_pass");
    double last_hb_t = start_t;
    double last_water_log_t = -1e9;
    double last_call_check_t = -1e9;
    auto side_cn = [](OceanSide sd) -> const char* {
        if (sd == OceanSide::Left) return "左侧";
        if (sd == OceanSide::Right) return "右侧";
        return "探测中";
    };
    detail::emit_info(ctx, "开始海岸巡海钓鱼：模式=" + std::string(one_way ? "单程" : "往返") +
                               "，时长=" + std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               "分钟，目标=" + (cfg.max_catches > 0 ? (std::to_string(cfg.max_catches) + "条") : std::string("不限")) +
                               "，ONNX=" + std::string((cfg.use_onnx && ctx.nn_detect != nullptr) ? "就绪" : "纯视觉"));

    OceanSide side = OceanSide::None;
    std::optional<double> prev_ahead_x;
    double last_steer_dx = 0.0;
    double glide_until = -1e9;
    int lost_coast_streak = 0;
    int boulder_streak = 0;
    int stall_ticks = 0;
    int bypass_stage = 0;
    double last_motion_t = start_t;
    double last_turn_t = -1e9;
    int short_turns = 0;
    Image prev_frame;
    Image nav_prev_frame;
    double nav_last_t = start_t;
    bool nav_was_moving = false;
    bool nav_was_pulse = false;
    double nav_move_angle = -VirtualJoystick::kPi * 0.5;
    double nav_move_mag = 0.0;
    double nav_pending_cam_dx = 0.0;
    int nav_recovery_stalls = 0;
    double nav_recovery_cooldown_until = -1e9;
    std::int64_t nav_recovery_rev = nav.active() ? nav.overrides().revision : 0;
    bool prev_out_of_zone = false;
    std::optional<Point> exclude_xy;

    auto flush_pending_yaw = [&]() {
        if (nav.active() && nav_pending_cam_dx != 0.0) {
            nav::record_cam_drag_yaw(nav, nav_pending_cam_dx);
            nav_pending_cam_dx = 0.0;
        }
    };

    auto reset_nav_track = [&]() {
        flush_pending_yaw();
        nav_prev_frame = {};
        nav_was_moving = false;
        nav_was_pulse = false;
        nav_last_t = ctx.clock->now_s();
    };

    auto flush_pending_motion = [&]() {
        if (!nav.active()) return;
        if (nav_was_moving) {
            const double dt_s = nav_was_pulse
                                    ? kAccessibilityPushDtS
                                    : std::clamp(ctx.clock->now_s() - nav_last_t, 0.0, 2.0);
            if (dt_s > 0.0) {
                const Image empty;
                nav::MotionCommand cmd{};
                cmd.dt_s = dt_s;
                cmd.moving = true;
                cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                cmd.move_magnitude = nav_move_mag;
                cmd.camera_dx_px = nav_pending_cam_dx;
                nav_pending_cam_dx = 0.0;
                (void)nav.record_motion(empty, empty, cmd);
            }
            nav_was_moving = false;
            nav_was_pulse = false;
        }
        flush_pending_yaw();
        nav_prev_frame = {};
    };

    auto do_turn_around = [&]() {
        stick.release_move();
        flush_pending_yaw();
        const double now = ctx.clock->now_s();
        if (now - last_turn_t < 11.0 && ++short_turns >= 2) {
            detail::emit_warn(ctx, "连续短距掉头，执行内陆乒乓脱困……");
            // 乒乓脱困：向内陆深度绕离。
            const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
            if (!ctx.should_stop()) {
                (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.95);
                nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.95);
            }
            if (!ctx.should_stop()) {
                (void)stick.step_move(inland_angle, 1.0, 0.55);
                nav::record_kinematic_step(nav, inland_angle, 1.0, 0.55);
            }
            if (!ctx.should_stop()) {
                const double yaw_dx = (side == OceanSide::Left) ? 260.0 : -260.0;
                (void)stick.drag_camera(yaw_dx, 0.0, 4, 0.015, false);
                nav::record_cam_drag_yaw(nav, yaw_dx);
            }
            if (!ctx.should_stop()) {
                (void)stick.step_move(-VirtualJoystick::kPi * 0.5, 1.0, 1.1);
                nav::record_kinematic_step(nav, -VirtualJoystick::kPi * 0.5, 1.0, 1.1);
            }
            short_turns = 0;
        } else {
            (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.85);
            nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.85);
            const double turn_dir = (side == OceanSide::Left) ? -210.0 : 210.0;
            for (int step = 1; step <= 8 && !ctx.should_stop(); ++step) {
                (void)stick.drag_camera(turn_dir, 0.0, 4, 0.015, false);
                nav::record_cam_drag_yaw(nav, turn_dir);
                ctx.clock->sleep_s(0.12);
                if (step >= 4) {
                    if (auto c = ctx.frames->capture(); c.ok()) {
                        const auto oc = segment_open_ocean(c.value.view());
                        const OceanSide flipped = (side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left;
                        const auto ca = analyze_coastline(oc.mask_small.view(), flipped, cfg.offset_px_720);
                        if (ca.has_ahead_coast && ca.steer_err_x_720.has_value() &&
                            std::abs(*ca.steer_err_x_720) <= 155.0 && ca.ahead_water_ratio <= 0.30) {
                            side = flipped;
                            break;
                        }
                    }
                }
            }
            if (side == OceanSide::Left) side = OceanSide::Right;
            else if (side == OceanSide::Right) side = OceanSide::Left;
        }
        ++res.turnarounds;
        detail::emit_info(ctx, "海岸掉头完成（累计 " + std::to_string(res.turnarounds) +
                                   " 次），当前海面在" + side_cn(side));
        last_turn_t = ctx.clock->now_s();
        lost_coast_streak = 0;
        stall_ticks = 0;
        bypass_stage = 0;
        boulder_streak = 0;
        nav_recovery_stalls = 0;
        nav_recovery_cooldown_until = -1e9;
        prev_ahead_x.reset();
        if (nav.active()) reset_nav_track();
    };

    while (ctx.clock->now_s() < deadline && !ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.ok = false;
            res.message = "温控暂停，停止海岸巡海钓鱼";
            break;
        }
        if (cfg.max_catches > 0 && res.total_catches >= cfg.max_catches) {
            res.message = "已达目标上鱼数（" + std::to_string(res.total_catches) + " 条）";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();
        bool did_nav_recovery = false;
        bool nav_did_discrete_step = false;
        bool commanded_walk = false;
        double walk_angle = -VirtualJoystick::kPi * 0.5;
        double walk_mag = 0.0;
        if (nav.active()) {
            if (nav_was_moving) {
                const double dt_s = nav_was_pulse
                                        ? kAccessibilityPushDtS
                                        : std::clamp(now - nav_last_t, 0.0, 2.0);
                if (dt_s > 0.0) {
                    nav::MotionCommand cmd{};
                    cmd.dt_s = dt_s;
                    cmd.moving = true;
                    cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                    cmd.move_magnitude = nav_move_mag;
                    cmd.camera_dx_px = nav_pending_cam_dx;
                    nav_pending_cam_dx = 0.0;
                    (void)nav.record_motion(nav_prev_frame, cap.value, cmd);
                } else {
                    flush_pending_yaw();
                    nav.poll_overrides();
                }
                nav_was_moving = false;
                nav_was_pulse = false;
            } else {
                flush_pending_yaw();
                nav.poll_overrides();
            }
            nav_prev_frame = {};
            if (nav.overrides().revision != nav_recovery_rev) {
                nav_recovery_rev = nav.overrides().revision;
                nav_recovery_cooldown_until = -1e9;
                nav_recovery_stalls = 0;
            }
            nav_last_t = now;
        }
        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
            stick.release_move();
        }

        if (check_bag_full(ctx, fv)) {
            res.message = "背包已满或工具损坏，停止海岸巡海钓鱼";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (!ensure_stamina_ok(ctx, fv, cfg.auto_eat, res.eat_attempts)) {
            res.message = "体力不足且无法自动补食，停止海岸巡海";
            detail::emit_warn(ctx, res.message);
            break;
        }

        const auto ocean = segment_open_ocean(fv);
        if (side == OceanSide::None) {
            side = detect_ocean_side(ocean.mask_small.view());
            if (side != OceanSide::None) {
                detail::emit_info(ctx, std::string("锁定海岸方向：海面在") + side_cn(side));
            }
        }
        if (now - last_hb_t >= 15.0) {
            last_hb_t = now;
            const int elapsed_s = static_cast<int>(std::lround(now - start_t));
            detail::emit_info(ctx, "巡海推进中（" + std::to_string(elapsed_s) + "s｜海面在" + side_cn(side) +
                                       "）：上鱼 " + std::to_string(res.total_catches) +
                                       " / 抛竿 " + std::to_string(res.casts_attempted) +
                                       " / 鱼影 " + std::to_string(res.fish_sighted) +
                                       " / 掉头 " + std::to_string(res.turnarounds) +
                                       " / 绕障 " + std::to_string(res.obstacle_bypasses));
        }
        const auto coast = analyze_coastline(ocean.mask_small.view(), side, cfg.offset_px_720);

        // 0. 地图缓存区域约束检查：漂移出允许区时先 A* 回归最近允许岸边格，不在禁区抛竿。
        bool out_of_zone = false;
        if (nav.active()) {
            const nav::Pose2D pose = nav.pose();
            out_of_zone = nav.has_zone_constraints("coastal_fishing") &&
                          !nav.is_point_allowed(static_cast<float>(pose.x), static_cast<float>(pose.y), "coastal_fishing");
            if (out_of_zone && !prev_out_of_zone) {
                nav_recovery_cooldown_until = -1e9;
                nav_recovery_stalls = 0;
            }
            prev_out_of_zone = out_of_zone;
            if (out_of_zone && now >= nav_recovery_cooldown_until) {
                did_nav_recovery = true;
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_prev_frame, "coastal_fishing",
                                                nav.is_stalled(), lost_coast_streak >= 6,
                                                /*out_of_zone_only=*/(lost_coast_streak < 6 && bypass_stage == 0),
                                                nav_recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_coast_streak = 0;
                        bypass_stage = 0;
                        stall_ticks = 0;
                        glide_until = -1e9;
                    }
                    prev_frame = {};
                    nav_was_moving = false;
                    nav_last_t = ctx.clock->now_s();
                    continue;
                }
                const nav::Pose2D post_p = nav.pose();
                out_of_zone = nav.has_zone_constraints("coastal_fishing") &&
                              !nav.is_point_allowed(static_cast<float>(post_p.x), static_cast<float>(post_p.y), "coastal_fishing");
                if (out_of_zone) nav_recovery_cooldown_until = now + 1.0;
            }
        }

        // 1. 鱼影检测（多光照双掩膜 + ONNX 融合 + 品质筛选）。
        if (!out_of_zone && ocean.ocean_ratio >= 0.04) {
            const auto fishes = detect_fish_shadows(fv, *ctx.mapper, &ocean, ctx.nn_detect,
                                                    ctx.fish_detector, cfg.use_onnx,
                                                    exclude_xy, cfg.target_quality);
            if (!fishes.empty()) {
                res.fish_sighted += static_cast<int>(fishes.size());
                stick.release_move();
                if (nav.active()) nav.publish_state("fishing", std::nullopt, {}, false);
                const FishShadow& target = fishes.front();
                detail::emit_info(ctx, "发现 " + std::to_string(fishes.size()) + " 条海鱼影，停步瞄准 (" +
                                           std::to_string(target.cx) + "," + std::to_string(target.cy) + ")……");
                const auto ar = detail::aim_and_cast_reticle(
                    ctx, {target.cx, target.cy}, 0.35, 5.5,
                    /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
                    /*cancel_down=*/false, side);
                if (ar.cast_released) {
                    ++res.casts_attempted;
                    if (!run_one_bite_and_reel(ctx, cfg, illum, res, last_call_check_t)) {
                        if (!res.ok) break;
                        exclude_xy = Point{target.cx, target.cy};
                    } else {
                        exclude_xy.reset();
                        if (nav.active()) nav.notify_event_completed();
                    }
                } else if (!ctx.should_stop()) {
                    detail::emit_warn(ctx, "瞄准未命中鱼影，已取消蓄力并跳过该点");
                    exclude_xy = Point{target.cx, target.cy};
                }
                last_hb_t = ctx.clock->now_s();
                prev_frame = {};
                if (nav.active()) reset_nav_track();
                continue;
            }
        }

        // 2. 跳跃提示即时响应。
        if (JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
            (void)stick.tap_slot("jump_button", 0.04);
        }

        // 3. 巨型礁石墙检测（连检 4 拍直接掉头）。
        if (has_ahead_boulder_wall(fv, ocean.mask_small.view())) {
            if (++boulder_streak >= 4) {
                if (one_way) { res.message = "单程到达礁石尽头"; break; }
                do_turn_around();
                prev_frame = {};
                continue;
            }
        } else {
            boulder_streak = 0;
        }

        // 4. 过桥盲走 & 丢海掉头（有地图缓存时 >=6 拍或进入绕障阶段优先温和 A* 回岸）。
        const auto glide = evaluate_bridge_glide(coast, prev_ahead_x);
        if (glide.abort_water_ahead) {
            glide_until = -1e9;
            const double away = (side == OceanSide::Left) ? 185.0 : -185.0;
            (void)stick.drag_camera(away, 0.0, 3, 0.015);
            if (nav.active()) nav_pending_cam_dx += away;
            if (now - last_water_log_t >= 5.0) {
                last_water_log_t = now;
                detail::emit_info(ctx, "前方涉水风险，自动向内陆修正航向");
            }
        } else if (glide.should_glide) {
            ++lost_coast_streak;
            if (glide_until < now) glide_until = now + 3.0;
            if (nav.active() && !did_nav_recovery && lost_coast_streak >= 6 && now >= nav_recovery_cooldown_until) {
                did_nav_recovery = true;
                flush_pending_yaw();
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_prev_frame, "coastal_fishing",
                                                nav.is_stalled(), /*target_missing=*/true,
                                                /*out_of_zone_only=*/false, nav_recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_coast_streak = 0;
                        bypass_stage = 0;
                        stall_ticks = 0;
                        glide_until = -1e9;
                    }
                    prev_frame = {};
                    nav_was_moving = false;
                    nav_was_pulse = false;
                    nav_last_t = ctx.clock->now_s();
                    continue;
                }
                nav_recovery_cooldown_until = now + 1.0;
            }
            if (lost_coast_streak >= 14) {
                if (one_way) { res.message = "单程海岸线结束"; break; }
                do_turn_around();
                prev_frame = {};
                continue;
            }
        } else {
            lost_coast_streak = 0;
            glide_until = -1e9;
            prev_ahead_x = coast.ahead_edge_x_720;
            if (bypass_stage == 0 && !out_of_zone) {
                nav_recovery_stalls = 0;
                nav_recovery_cooldown_until = -1e9;
            }
        }

        if (nav.active() && !did_nav_recovery && bypass_stage >= 1 && now >= nav_recovery_cooldown_until) {
            did_nav_recovery = true;
            flush_pending_yaw();
            bool arrived = false;
            if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_prev_frame, "coastal_fishing",
                                            nav.is_stalled(), lost_coast_streak >= 6,
                                            /*out_of_zone_only=*/false, nav_recovery_stalls, arrived)) {
                if (arrived) {
                    bypass_stage = 0;
                    stall_ticks = 0;
                    lost_coast_streak = 0;
                    glide_until = -1e9;
                }
                prev_frame = {};
                nav_was_moving = false;
                nav_was_pulse = false;
                nav_last_t = ctx.clock->now_s();
                continue;
            }
            nav_recovery_cooldown_until = now + 1.0;
        }

        if (nav.active()) nav.publish_state("patrol_coast", std::nullopt, {}, false);

        // 5. Pure-pursuit 循迹转向（同拍行走+转向时将 dx 累计至下拍 record_motion 与 VO 融合，避免偏航重复计入）。
        if (now >= glide_until && coast.steer_err_x_720.has_value()) {
            const double err = *coast.steer_err_x_720;
            if (std::abs(err) > 215.0) {
                stick.release_move();
                commanded_walk = false;
                const double dx = std::clamp(err * 0.40, -260.0, 260.0);
                (void)stick.drag_camera(dx, 0.0, 4, 0.015, false);
                if (nav.active()) nav_pending_cam_dx += dx;
                last_steer_dx = dx;
            } else {
                if (stick.walk_forward(1.0)) {
                    commanded_walk = true;
                    walk_angle = -VirtualJoystick::kPi * 0.5;
                    walk_mag = 1.0;
                }
                if (std::abs(err) > 38.0) {
                    const bool reversed = (err * last_steer_dx < 0.0 && std::abs(last_steer_dx) < 180.0);
                    const double gain = reversed ? 0.20 : 0.28;
                    const double dx = std::clamp(err * gain, -145.0, 145.0);
                    if (std::abs(dx) >= 12.0) {
                        (void)stick.drag_camera(dx, 0.0, 3, 0.014, true);
                        if (nav.active()) nav_pending_cam_dx += dx;
                        last_steer_dx = dx;
                    }
                }
            }
        } else {
            if (stick.walk_forward(1.0)) {
                commanded_walk = true;
                walk_angle = -VirtualJoystick::kPi * 0.5;
                walk_mag = 1.0;
            }
        }

        // 6. 背海陆地帧差卡死检测 + 两阶绕障。
        if (!prev_frame.empty() && (now - last_motion_t) >= 0.40) {
            const double mot = coastal_scene_motion(prev_frame.view(), fv, side);
            const double thr = coast.has_ahead_coast ? 1.8 : 2.8;
            if (mot < thr) {
                if (++stall_ticks >= 5) {
                    if (nav.active()) {
                        flush_pending_yaw();
                        if (!stick.is_multitouch() && commanded_walk) {
                            nav::record_kinematic_step(nav, walk_angle, walk_mag, kAccessibilityPushDtS);
                        }
                    }
                    commanded_walk = false;
                    const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
                    if (bypass_stage == 0) {
                        detail::emit_info(ctx, "检测到卡顿阻挡，执行一阶内陆绕障");
                        (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.42);
                        nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.42);
                        (void)stick.step_move(inland_angle, 1.0, 1.30);
                        nav::record_kinematic_step(nav, inland_angle, 1.0, 1.30);
                        glide_until = ctx.clock->now_s() + 2.4;
                        ++bypass_stage;
                        ++res.obstacle_bypasses;
                        nav_recovery_cooldown_until = -1e9;
                        nav_did_discrete_step = true;
                    } else if (bypass_stage == 1) {
                        detail::emit_warn(ctx, "一阶绕障未脱困，执行二阶深度绕障");
                        (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.55);
                        nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.55);
                        (void)stick.step_move(inland_angle, 1.0, 2.10);
                        nav::record_kinematic_step(nav, inland_angle, 1.0, 2.10);
                        glide_until = ctx.clock->now_s() + 3.6;
                        ++bypass_stage;
                        ++res.obstacle_bypasses;
                        nav_recovery_cooldown_until = -1e9;
                        nav_did_discrete_step = true;
                    } else {
                        if (one_way) { res.message = "单程两阶绕障失败结束"; break; }
                        detail::emit_warn(ctx, "两阶绕障失败，掉头换向继续巡海");
                        do_turn_around();
                        nav_did_discrete_step = true;
                    }
                    stall_ticks = 0;
                }
            } else {
                stall_ticks = 0;
                if (mot > 4.0) bypass_stage = 0;
            }
            prev_frame = cap.value.clone();
            last_motion_t = now;
        } else if (prev_frame.empty()) {
            prev_frame = cap.value.clone();
            last_motion_t = now;
        }

        if (nav.active()) {
            const bool moving_now = stick.is_multitouch() ? stick.is_moving() : commanded_walk;
            if (nav_did_discrete_step || !moving_now) {
                reset_nav_track();
            } else {
                nav_was_moving = true;
                nav_was_pulse = !stick.is_multitouch();
                nav_move_angle = stick.is_multitouch() ? stick.current_angle_rad() : walk_angle;
                nav_move_mag = stick.is_multitouch() ? stick.current_magnitude() : walk_mag;
                nav_prev_frame = std::move(cap.value);
                nav_last_t = ctx.clock->now_s();
            }
        }

        ctx.clock->sleep_s(0.12);
    }

    flush_pending_motion();
    stick.release_all();
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "巡海时长到期";
    }
    return res;
}

// ---- PetitRiverFishing（河流巡逻钓鱼，全程步行禁疾跑） ----

PatrolFishingResult run_river_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg) {
    PatrolFishingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);
    TemporalIlluminantEMA ema(0.08, 0.15);
    const double start_t = ctx.clock->now_s();
    const double deadline = start_t + std::max(1.0, cfg.patrol_minutes * 60.0);
    const bool one_way = (cfg.patrol_mode == "one_way" || cfg.patrol_mode == "single_pass");
    double last_hb_t = start_t;
    double last_call_check_t = -1e9;
    detail::emit_info(ctx, "开始河流巡逻钓鱼（步行禁疾跑）：模式=" + std::string(one_way ? "单程" : "往返") +
                               "，时长=" + std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               "分钟，目标=" + (cfg.max_catches > 0 ? (std::to_string(cfg.max_catches) + "条") : std::string("不限")));

    OceanSide side = OceanSide::None;
    int lost_streak = 0;
    int beach_streak = 0;
    int stall_ticks = 0;
    int fish_confirm_streak = 0;
    double last_pitch_t = start_t;
    double last_motion_t = start_t;
    Image prev_frame;

    while (ctx.clock->now_s() < deadline && !ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.ok = false;
            res.message = "温控暂停";
            break;
        }
        if (cfg.max_catches > 0 && res.total_catches >= cfg.max_catches) {
            res.message = "已达目标上鱼数（" + std::to_string(res.total_catches) + " 条）";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();
        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
            stick.release_move();
        }
        (void)ema.update(fv);

        if (check_bag_full(ctx, fv)) {
            res.message = "背包已满或工具损坏，停止河流巡逻";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (!ensure_stamina_ok(ctx, fv, cfg.auto_eat, res.eat_attempts)) {
            res.message = "体力不足且无法自动补食，停止河流巡逻";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (now - last_hb_t >= 15.0) {
            last_hb_t = now;
            detail::emit_info(ctx, "沿河巡逻中（" + std::to_string(static_cast<int>(std::lround(now - start_t))) +
                                       "s）：上鱼 " + std::to_string(res.total_catches) +
                                       " / 抛竿 " + std::to_string(res.casts_attempted) +
                                       " / 鱼影 " + std::to_string(res.fish_sighted) +
                                       " / 掉头 " + std::to_string(res.turnarounds));
        }

        // 每 6s 轻压俯角保持清晰河面视野。
        if (now - last_pitch_t >= 6.0) {
            (void)stick.drag_camera(0.0, 110.0, 3, 0.015);
            last_pitch_t = now;
        }

        const Vec3f* ref_ptr = ema.has_ref() ? &ema.ref_bgr() : nullptr;
        const auto rv = segment_river_water(fv, ref_ptr);
        if (rv.rejected_map_overlay) {
            ctx.clock->sleep_s(0.4);
            continue;
        }
        if (rv.rejected_coastal_beach) {
            if (++beach_streak >= 4) {
                detail::emit_info(ctx, "检测到前方偏向海滩水域，转向回找河岸");
                (void)stick.drag_camera(220.0, 0.0, 4, 0.015, false);
                beach_streak = 0;
            }
            ctx.clock->sleep_s(0.15);
            continue;
        }
        beach_streak = 0;

        if (rv.river_ratio >= 0.025) {
            lost_streak = 0;
            if (side == OceanSide::None) side = detect_ocean_side(rv.mask_small.view());
            const auto fishes = detect_river_fish_shadows(fv, *ctx.mapper, &rv, ctx.nn_detect,
                                                          ctx.fish_detector, cfg.use_onnx,
                                                          cfg.target_quality);
            if (!fishes.empty()) {
                if (++fish_confirm_streak >= 2) {
                    res.fish_sighted += static_cast<int>(fishes.size()); // 两帧确认后再计数，避免双倍累加
                    fish_confirm_streak = 0;
                    stick.release_move();
                    detail::emit_info(ctx, "两帧确认 " + std::to_string(fishes.size()) + " 条河鱼影，瞄准 (" +
                                               std::to_string(fishes.front().cx) + "," +
                                               std::to_string(fishes.front().cy) + ")……");
                    auto ar = detail::aim_and_cast_reticle(
                        ctx, {fishes.front().cx, fishes.front().cy}, 0.35, 6.0,
                        /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
                        /*cancel_down=*/false, side);
                    if (ar.clamped && !ctx.should_stop()) {
                        detail::emit_info(ctx, "浮标触及限位，轻步靠岸后二次瞄准");
                        const double toward_river = (side == OceanSide::Left) ? VirtualJoystick::kPi : 0.0;
                        (void)stick.step_move(toward_river, 0.85, 0.28);
                        ar = detail::aim_and_cast_reticle(
                            ctx, {fishes.front().cx, fishes.front().cy}, 0.35, 6.0,
                            /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
                            /*cancel_down=*/false, side);
                    }
                    if (ar.cast_released) {
                        ++res.casts_attempted;
                        (void)run_one_bite_and_reel(ctx, cfg, illum, res, last_call_check_t);
                        if (!res.ok) break;
                    }
                    last_hb_t = ctx.clock->now_s();
                    prev_frame = {};
                    continue;
                }
            } else {
                fish_confirm_streak = 0;
            }

            const auto bank = analyze_coastline(rv.mask_small.view(), side, cfg.offset_px_720);
            if (bank.steer_err_x_720.has_value()) {
                const double err = *bank.steer_err_x_720;
                if (std::abs(err) > 195.0) {
                    stick.release_move();
                    (void)stick.drag_camera(std::clamp(err * 0.42, -260.0, 260.0), 0.0, 4, 0.015, false);
                } else {
                    (void)stick.walk_forward(0.85);
                    if (std::abs(err) > 34.0) {
                        (void)stick.drag_camera(std::clamp(err * 0.28, -145.0, 145.0), 0.0, 3, 0.014, true);
                    }
                }
            } else {
                (void)stick.walk_forward(0.85);
            }
        } else {
            if (++lost_streak >= 10) {
                if (one_way) { res.message = "单程河道结束"; break; }
                stick.release_move();
                (void)stick.drag_camera(220.0, 0.0, 4, 0.015, false);
                ++res.turnarounds;
                detail::emit_info(ctx, "丢失河面视野，掉头寻河（累计 " + std::to_string(res.turnarounds) + " 次）");
                lost_streak = 0;
            } else {
                (void)stick.walk_forward(0.75);
            }
        }

        if (JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
            (void)stick.tap_slot("jump_button", 0.04);
        }

        if (!prev_frame.empty() && (now - last_motion_t) >= 0.40) {
            if (coastal_scene_motion(prev_frame.view(), fv, side) < 1.8) {
                if (++stall_ticks >= 5) {
                    if (one_way) { res.message = "单程遇阻结束"; break; }
                    (void)stick.step_move(VirtualJoystick::kPi * 0.5, 0.9, 0.65);
                    (void)stick.drag_camera((side == OceanSide::Left) ? -240.0 : 240.0, 0.0, 4, 0.015, false);
                    side = (side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left;
                    ++res.turnarounds;
                    detail::emit_info(ctx, "河岸遇阻掉头（累计 " + std::to_string(res.turnarounds) + " 次）");
                    stall_ticks = 0;
                }
            } else {
                stall_ticks = 0;
            }
            prev_frame = cap.value.clone();
            last_motion_t = now;
        } else if (prev_frame.empty()) {
            prev_frame = cap.value.clone();
            last_motion_t = now;
        }
        ctx.clock->sleep_s(0.12);
    }

    stick.release_all();
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "河流巡逻时长到期";
    }
    return res;
}

// ---- PetitBazaarBridgeFishing（星空街市绕桥钓鱼 + 两帧竞争避让） ----

PatrolFishingResult run_bazaar_bridge_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg) {
    PatrolFishingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);
    const double start_t = ctx.clock->now_s();
    const double deadline = start_t + std::max(1.0, cfg.patrol_minutes * 60.0);
    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect safe = ctx.mapper->safe_rect();
    const double center_x720 = (static_cast<double>(safe.w) * 0.5) / s;
    detail::emit_info(ctx, "开始星空街市绕桥钓鱼：时长=" +
                               std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               "分钟，竞争避让=" + std::string(cfg.avoid_competition ? "开" : "关"));

    // 4 个桥角 H 形轮转（南左 -> 南右 -> 过桥北右 -> 北左 -> 过桥回南）。
    int spot_idx = 0;
    int catches_at_spot = 0;
    int misses_at_spot = 0;
    double last_call_check_t = -1e9;

    auto advance_spot = [&]() {
        stick.release_move();
        if (spot_idx == 0) {
            (void)stick.step_move(0.0, 1.0, 1.8); // 南岸向右桥角
        } else if (spot_idx == 1) {
            (void)stick.step_move(VirtualJoystick::kPi, 1.0, 0.9);
            (void)stick.step_move(-VirtualJoystick::kPi * 0.5, 1.0, 2.2); // 过桥北上
            (void)stick.drag_camera(360.0, 0.0, 6, 0.015, false);
            (void)stick.step_move(0.0, 1.0, 0.9);
        } else if (spot_idx == 2) {
            (void)stick.step_move(VirtualJoystick::kPi, 1.0, 1.8); // 北岸向左桥角
        } else {
            (void)stick.step_move(0.0, 1.0, 0.9);
            (void)stick.step_move(-VirtualJoystick::kPi * 0.5, 1.0, 2.2); // 过桥回南
            (void)stick.drag_camera(360.0, 0.0, 6, 0.015, false);
            (void)stick.step_move(VirtualJoystick::kPi, 1.0, 0.9);
        }
        spot_idx = (spot_idx + 1) % 4;
        catches_at_spot = 0;
        misses_at_spot = 0;
        ++res.turnarounds;
        detail::emit_info(ctx, "切换至街市桥角点位 " + std::to_string(spot_idx + 1) + "/4（累计换点 " +
                                   std::to_string(res.turnarounds) + " 次）");
    };

    while (ctx.clock->now_s() < deadline && !ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.ok = false;
            res.message = "温控暂停";
            break;
        }
        if (cfg.max_catches > 0 && res.total_catches >= cfg.max_catches) {
            res.message = "已达目标上鱼数（" + std::to_string(res.total_catches) + " 条）";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
            stick.release_move();
        }

        if (check_bag_full(ctx, fv)) {
            res.message = "背包已满或工具损坏，停止街市钓鱼";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (!ensure_stamina_ok(ctx, fv, cfg.auto_eat, res.eat_attempts)) {
            res.message = "体力不足且无法自动补食，停止街市钓鱼";
            detail::emit_warn(ctx, res.message);
            break;
        }

        double ratio = 0.0;
        const Image canal = segment_bazaar_canal(fv, &ratio);
        if (ratio < 0.04) {
            advance_spot();
            continue;
        }

        // 空闲两帧防抖检测竞争玩家（他人珊瑚红浮漂 / 纯白细鱼线）。
        if (cfg.avoid_competition && detail::two_frame_competitor_check(ctx, fv, canal.view(), 0.11)) {
            ++res.competitor_switches;
            detail::emit_warn(ctx, "检测到同侧河道有其他玩家下竿，换点避让（累计 " +
                                       std::to_string(res.competitor_switches) + " 次）");
            advance_spot();
            continue;
        }

        const auto fishes = detect_bazaar_canal_fish(fv, *ctx.mapper, ctx.nn_detect,
                                                     ctx.fish_detector, cfg.use_onnx);
        std::optional<FishShadow> chosen;
        for (const auto& f : fishes) {
            // 归一化到 1280 基准中心，修复原先误传常数 640.0 丢弃横向椭圆筛选的 bug。
            const double x720 = 640.0 + ((f.cx - safe.x) / s - center_x720);
            const double y720 = (f.cy - safe.y) / s;
            if (bazaar_cast_ellipse_ratio(x720, y720) <= 1.12 &&
                std::hypot(x720 - 640.0, y720 - 445.0) <= 540.0) {
                chosen = f;
                break;
            }
        }
        if (!chosen.has_value()) {
            if (++misses_at_spot >= 3) advance_spot();
            else ctx.clock->sleep_s(0.25);
            continue;
        }

        res.fish_sighted += static_cast<int>(fishes.size());
        const double x720 = 640.0 + ((chosen->cx - safe.x) / s - center_x720);
        const double y720 = (chosen->cy - safe.y) / s;
        if (bazaar_cast_ellipse_ratio(x720, y720) > 0.95 && std::abs(x720 - 640.0) > 165.0) {
            (void)stick.step_move((x720 > 640.0) ? 0.0 : VirtualJoystick::kPi, 0.8, 0.30);
        }

        const auto ar = detail::aim_and_cast_reticle(
            ctx, {chosen->cx, chosen->cy}, 0.35, 5.0,
            /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
            /*cancel_down=*/true, OceanSide::None, cfg.avoid_competition, canal.view());
        if (ar.competitor_aborted) {
            ++res.competitor_switches;
            detail::emit_warn(ctx, "瞄准中检测到竞争玩家浮漂，已取消抛竿并换点（累计 " +
                                       std::to_string(res.competitor_switches) + " 次）");
            advance_spot();
            continue;
        }
        if (ar.cast_released) {
            ++res.casts_attempted;
            if (run_one_bite_and_reel(ctx, cfg, illum, res, last_call_check_t)) {
                ++catches_at_spot;
                misses_at_spot = 0;
            } else {
                if (!res.ok) break;
                ++misses_at_spot;
            }
        } else {
            ++misses_at_spot;
        }

        if (catches_at_spot >= 8 || misses_at_spot >= 3) {
            advance_spot();
        }
    }

    stick.release_all();
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "街市绕桥钓鱼时长到期";
    }
    return res;
}

} // namespace petit
