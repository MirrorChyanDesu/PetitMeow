#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coastal_contour.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/virtual_joystick.hpp"
#include "petit/water_vision.hpp"

namespace petit {

namespace {

// 与 VirtualJoystick::push 无障碍单指短步 swipe(260ms) 对齐。
constexpr double kAccessibilityPushDtS = 0.26;

enum class CastReelOutcome {
    Caught,
    Miss,
    StaminaExhausted,
    Stopped,
    CaptureFailed,
};

enum class GuardWalkStatus {
    Done,
    Ocean,
    OceanLost,
    Stalled,
    Stopped,
};

struct NavMotionTracker {
    nav::NavSession* nav = nullptr;
    Image prev_frame;
    double last_t = 0.0;
    bool was_moving = false;
    bool was_pulse = false;
    double move_angle = -VirtualJoystick::kPi * 0.5;
    double move_mag = 0.0;
    double pending_cam_dx = 0.0;
    int recovery_stalls = 0;
    double recovery_cooldown_until = -1e9;
    std::int64_t override_rev = 0;
    bool prev_out_of_zone = false;

    void init(nav::NavSession& session, double start_t) {
        nav = &session;
        last_t = start_t;
        override_rev = session.active() ? session.overrides().revision : 0;
    }

    void flush_yaw() {
        if (nav && nav->active() && pending_cam_dx != 0.0) {
            nav::record_cam_drag_yaw(*nav, pending_cam_dx);
            pending_cam_dx = 0.0;
        }
    }

    void reset(double now_s) {
        flush_yaw();
        prev_frame = {};
        was_moving = false;
        was_pulse = false;
        last_t = now_s;
    }

    void begin_tick(const Image& cur_frame, double now_s) {
        if (!nav || !nav->active()) return;
        if (was_moving) {
            const double dt_s = was_pulse ? kAccessibilityPushDtS : std::clamp(now_s - last_t, 0.0, 2.0);
            if (dt_s > 0.0) {
                nav::MotionCommand cmd{};
                cmd.dt_s = dt_s;
                cmd.moving = true;
                cmd.move_rel_deg = nav::stick_angle_to_rel_deg(move_angle);
                cmd.move_magnitude = move_mag;
                cmd.camera_dx_px = pending_cam_dx;
                pending_cam_dx = 0.0;
                (void)nav->record_motion(prev_frame, cur_frame, cmd);
            } else {
                flush_yaw();
                nav->poll_overrides();
            }
            was_moving = false;
            was_pulse = false;
        } else {
            flush_yaw();
            nav->poll_overrides();
        }
        prev_frame = {};
        if (nav->overrides().revision != override_rev) {
            override_rev = nav->overrides().revision;
            recovery_cooldown_until = -1e9;
            recovery_stalls = 0;
        }
        last_t = now_s;
    }

    void end_tick(const VirtualJoystick& stick,
                  bool discrete_step,
                  bool commanded_walk,
                  double walk_angle,
                  double walk_mag,
                  Image&& cur_frame,
                  double now_s) {
        if (!nav || !nav->active()) return;
        const bool moving_now = stick.is_multitouch() ? stick.is_moving() : commanded_walk;
        if (discrete_step || !moving_now) {
            reset(now_s);
            return;
        }
        was_moving = true;
        was_pulse = !stick.is_multitouch();
        move_angle = stick.is_multitouch() ? stick.current_angle_rad() : walk_angle;
        move_mag = stick.is_multitouch() ? stick.current_magnitude() : walk_mag;
        prev_frame = std::move(cur_frame);
        last_t = now_s;
    }

    void flush_final(double now_s) {
        if (!nav || !nav->active()) return;
        if (was_moving) {
            const double dt_s = was_pulse ? kAccessibilityPushDtS : std::clamp(now_s - last_t, 0.0, 2.0);
            if (dt_s > 0.0) {
                const Image empty;
                nav::MotionCommand cmd{};
                cmd.dt_s = dt_s;
                cmd.moving = true;
                cmd.move_rel_deg = nav::stick_angle_to_rel_deg(move_angle);
                cmd.move_magnitude = move_mag;
                cmd.camera_dx_px = pending_cam_dx;
                pending_cam_dx = 0.0;
                (void)nav->record_motion(empty, empty, cmd);
            }
            was_moving = false;
            was_pulse = false;
        }
        flush_yaw();
        prev_frame = {};
    }
};

// 在背海陆地低纹理区估计 1/8 尺度 2D 视觉平移 (dx, dy)（±6 小像素 SAD，耗时 <0.05ms，零外部依赖）。
std::pair<double, double> estimate_inland_shift_720(const ImageView& prev_bgr,
                                                    const ImageView& cur_bgr,
                                                    OceanSide side) {
    if (prev_bgr.empty() || cur_bgr.empty() || prev_bgr.width() != cur_bgr.width() ||
        prev_bgr.height() != cur_bgr.height() || prev_bgr.channels() < 3 || cur_bgr.channels() < 3) {
        return {0.0, 0.0};
    }
    constexpr int kW = 160;
    constexpr int kH = 90;
    const int src_w = prev_bgr.width();
    const int src_h = prev_bgr.height();
    auto sample_gray = [&](const ImageView& src, std::vector<std::uint8_t>& dst) {
        dst.resize(static_cast<std::size_t>(kW * kH));
        for (int y = 0; y < kH; ++y) {
            const int sy = std::clamp((y * src_h) / kH, 0, src_h - 1);
            const std::uint8_t* row = src.row(sy);
            for (int x = 0; x < kW; ++x) {
                const int sx = std::clamp((x * src_w) / kW, 0, src_w - 1);
                const std::uint8_t* p = row + sx * src.channels();
                dst[static_cast<std::size_t>(y * kW + x)] =
                    static_cast<std::uint8_t>((p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8);
            }
        }
    };
    std::vector<std::uint8_t> gp, gc;
    sample_gray(prev_bgr, gp);
    sample_gray(cur_bgr, gc);

    const int x0 = (side == OceanSide::Left) ? 88 : 16;
    const int x1 = (side == OceanSide::Left) ? 144 : 72;
    const int y0 = 20;
    const int y1 = 70;
    constexpr int kR = 6;

    double best_sad = 1e18;
    int best_dx = 0;
    int best_dy = 0;
    for (int dy = -kR; dy <= kR; ++dy) {
        for (int dx = -kR; dx <= kR; ++dx) {
            double sad = 0.0;
            for (int y = y0; y < y1; y += 2) {
                const std::uint8_t* rp = gp.data() + static_cast<std::size_t>(y * kW);
                const std::uint8_t* rc = gc.data() + static_cast<std::size_t>((y + dy) * kW);
                for (int x = x0; x < x1; x += 2) {
                    sad += std::abs(static_cast<int>(rc[x + dx]) - static_cast<int>(rp[x]));
                }
            }
            if (sad < best_sad) {
                best_sad = sad;
                best_dx = dx;
                best_dy = dy;
            }
        }
    }
    // 160x90 -> 1280x720 缩放倍率 8.0。
    return {static_cast<double>(best_dx) * 8.0, static_cast<double>(best_dy) * 8.0};
}

void append_radiant_summary(PatrolFishingResult& res) {
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (res.radiant_catches > 0) {
        if (!res.summary.empty()) res.summary += "｜";
        res.summary += "【焕彩】×" + std::to_string(res.radiant_catches);
    }
}

bool has_no_stamina_toast(TaskContext& ctx, const ImageView& fv) {
    if (ctx.food != nullptr && ctx.food->inspect(fv, *ctx.mapper).low_stamina_toast) {
        return true;
    }
    if (ctx.ocr != nullptr) {
        std::vector<std::string> texts;
        for (const auto& h : detail::ocr_roi(ctx, fv, ctx.mapper->roi("center_toast"))) {
            texts.push_back(h.text);
        }
        if (is_no_stamina_texts(texts)) return true;
    }
    return false;
}

CastReelOutcome run_one_bite_and_reel(TaskContext& ctx,
                                      const PatrolFishingConfig& cfg,
                                      IlluminantCache& illum_cache,
                                      PatrolFishingResult& out,
                                      double& last_call_check_t,
                                      Image* out_stamina_frame = nullptr) {
    if (!ctx.bite || !ctx.frames || !ctx.clock || !ctx.mapper || !ctx.touch) {
        return CastReelOutcome::CaptureFailed;
    }
    const double wait_start = ctx.clock->now_s();
    double last_stamina_check_t = wait_start - 1.0;
    bool got_bite = false;
    bool got_early_dialogue = false;
    Image early_frame;
    int idle_streak = 0;

    while ((ctx.clock->now_s() - wait_start) < cfg.bite_timeout_s) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) {
            return CastReelOutcome::Stopped;
        }
        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            out.ok = false;
            out.message = "等咬钩期间截屏失败";
            return CastReelOutcome::CaptureFailed;
        }
        const ImageView fv = cap.value.view();
        const double now_t = ctx.clock->now_s();
        if (ctx.bite->detect(fv, *ctx.mapper).has_value()) {
            got_bite = true;
            break;
        }
        if (ctx.dialogue && ctx.dialogue->detect(fv, *ctx.mapper).has_value()) {
            got_early_dialogue = true;
            early_frame = std::move(cap.value);
            break;
        }
        if ((now_t - last_stamina_check_t) >= 0.45) {
            last_stamina_check_t = now_t;
            if (has_no_stamina_toast(ctx, fv)) {
                if (out_stamina_frame) *out_stamina_frame = std::move(cap.value);
                return CastReelOutcome::StaminaExhausted;
            }
        }
        (void)detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5);
        if ((now_t - wait_start) >= 1.8 && ctx.hud_probe &&
            ctx.hud_probe->is_idle_hud(fv, *ctx.mapper)) {
            if (++idle_streak >= 3) {
                if (has_no_stamina_toast(ctx, fv)) {
                    if (out_stamina_frame) *out_stamina_frame = std::move(cap.value);
                    return CastReelOutcome::StaminaExhausted;
                }
                return CastReelOutcome::Miss;
            }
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
                return CastReelOutcome::Miss;
            }
            if (rr.outcome == ReelOutcome::CaptureFailed) {
                out.ok = false;
                out.message = "收线过程中截屏失败";
                return CastReelOutcome::CaptureFailed;
            }
            return CastReelOutcome::Stopped;
        }
    } else {
        detail::emit_warn(ctx, "等待咬钩超时，收竿继续巡逻");
        const Point cp = ctx.mapper->point("cast_button");
        (void)ctx.touch->click(cp.x, cp.y);
        ctx.clock->sleep_s(0.6);
        return CastReelOutcome::Miss;
    }

    ++out.total_catches;
    std::optional<std::string> fish_name;
    bool caught_radiant = false;
    if (rr.outcome == ReelOutcome::NewCatch) {
        ++out.new_catches;
        if (cfg.ocr_catch_name && !rr.dialogue_frame.empty()) {
            std::vector<std::string> texts;
            for (const auto& h : detail::ocr_roi(ctx, rr.dialogue_frame.view(), ctx.mapper->roi("dialogue_text"))) {
                texts.push_back(h.text);
            }
            const auto info = extract_catch_info(texts, /*dialogue_only=*/true);
            fish_name = info.name;
            caught_radiant = caught_radiant || info.is_radiant;
        }
        const Point cont = ctx.mapper->point("dialogue_continue");
        for (int k = 0; k < 6 && !ctx.should_stop(); ++k) {
            (void)ctx.touch->click(cont.x, cont.y);
            ctx.clock->sleep_s(0.4);
            auto c = ctx.frames->capture();
            if (c.ok() && ctx.hud_probe && ctx.hud_probe->is_idle_hud(c.value.view(), *ctx.mapper)) break;
        }
        if (cfg.ocr_catch_name && !fish_name.has_value()) {
            if (auto c = ctx.frames->capture(); c.ok()) {
                std::vector<std::string> texts;
                for (const auto& h : detail::ocr_roi(ctx, c.value.view(), ctx.mapper->roi("catch_toast"))) {
                    texts.push_back(h.text);
                }
                const auto info = extract_catch_info(texts, /*dialogue_only=*/false);
                fish_name = info.name;
                caught_radiant = caught_radiant || info.is_radiant;
            }
        }
    } else if (cfg.ocr_catch_name) {
        ctx.clock->sleep_s(0.25);
        if (auto c = ctx.frames->capture(); c.ok()) {
            std::vector<std::string> texts;
            for (const auto& h : detail::ocr_roi(ctx, c.value.view(), ctx.mapper->roi("catch_toast"))) {
                texts.push_back(h.text);
            }
            const auto info = extract_catch_info(texts, /*dialogue_only=*/false);
            fish_name = info.name;
            caught_radiant = caught_radiant || info.is_radiant;
        }
    }
    if (fish_name.has_value()) {
        out.harvest_counts[*fish_name] += 1;
    }
    if (caught_radiant) {
        ++out.radiant_catches;
    }
    detail::emit_ok(ctx, "巡逻上鱼：" + fish_name.value_or("未知渔获") +
                             (caught_radiant ? "【焕彩】" : "") +
                             (rr.outcome == ReelOutcome::NewCatch ? "（新图鉴！）" : "") +
                             "｜累计上鱼 " + std::to_string(out.total_catches) +
                             " / 抛竿 " + std::to_string(out.casts_attempted) +
                             " / 鱼影 " + std::to_string(out.fish_sighted) +
                             " / 红线 " + std::to_string(out.red_events));
    return CastReelOutcome::Caught;
}

bool ensure_stamina_ok(TaskContext& ctx,
                       VirtualJoystick& stick,
                       const ImageView& fv,
                       bool auto_eat,
                       int& eat_attempts) {
    if (!ctx.food) return true;
    const FoodStatus st = ctx.food->inspect(fv, *ctx.mapper);
    if (!st.hunger_zero && !st.low_stamina_toast) return true;
    if (!auto_eat) return false;
    stick.release_move();
    bool pre_blocked = false;
    const auto er = run_safe_eat_guarded(ctx, AutoEatConfig{}, /*force_attempt=*/false, 2.6, 0.12, &pre_blocked);
    eat_attempts += er.attempts;
    if (pre_blocked) {
        // 界面/弹窗短暂遮挡导致跳过吃食，不下发停机，留待下拍空闲重检。
        return true;
    }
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

// #53 瞄准/抛竿/等咬中体力耗尽时：收竿 -> 安全补食 -> 原地 3 帧 @150ms 重锁 145px 内同品质鱼影并补抛一次。
enum class FishAttemptResult {
    Caught,
    Missed,
    CompetitorAborted,
    StaminaStop,
    Aborted,
};

FishAttemptResult attempt_fish_with_stamina_retry(
    TaskContext& ctx,
    VirtualJoystick& stick,
    const PatrolFishingConfig& cfg,
    IlluminantCache& illum,
    PatrolFishingResult& res,
    double& last_call_check_t,
    FishShadow target,
    bool strict_hit,
    bool cancel_down,
    OceanSide side,
    const std::function<std::vector<FishShadow>(const ImageView&)>& detect_fn,
    bool guard_competitor = false,
    const ImageView& canal_mask_small = {}) {
    bool stamina_retried = false;
    while (!ctx.should_stop()) {
        const AimCastOutcome ar = aim_and_cast_reticle_guarded(
            ctx, {target.cx, target.cy}, 0.35, 5.5, strict_hit, cancel_down,
            side, guard_competitor, canal_mask_small);
        if (ar.status == AimCastStatus::Stopped || ctx.should_stop()) {
            return FishAttemptResult::Aborted;
        }
        if (ar.status == AimCastStatus::CaptureFailed) {
            res.ok = false;
            res.message = "瞄准期间截屏失败";
            return FishAttemptResult::Aborted;
        }
        if (ar.competitor_aborted) {
            return FishAttemptResult::CompetitorAborted;
        }

        bool hit_stamina = ar.stamina_exhausted;
        Image stamina_frame = ar.last_frame;
        if (!hit_stamina) {
            if (!ar.cast_released) {
                return FishAttemptResult::Missed;
            }
            ++res.casts_attempted;
            const CastReelOutcome co = run_one_bite_and_reel(ctx, cfg, illum, res, last_call_check_t, &stamina_frame);
            if (co == CastReelOutcome::Caught) return FishAttemptResult::Caught;
            if (co == CastReelOutcome::Stopped || co == CastReelOutcome::CaptureFailed) {
                return FishAttemptResult::Aborted;
            }
            if (co == CastReelOutcome::Miss) return FishAttemptResult::Missed;
            hit_stamina = (co == CastReelOutcome::StaminaExhausted);
        }

        // 命中体力耗尽：收竿 -> 安全补食 -> 原地重锁同品质鱼影补抛一次。
        stick.release_move();
        if (!cfg.auto_eat || ctx.food == nullptr) {
            return FishAttemptResult::StaminaStop;
        }
        (void)retract_if_line_still_active(ctx, stamina_frame.view(), 0.18);
        bool pre_blocked = false;
        const auto er = run_safe_eat_guarded(ctx, AutoEatConfig{}, /*force_attempt=*/true, 2.6, 0.12, &pre_blocked);
        res.eat_attempts += er.attempts;
        const bool eat_ok = !pre_blocked && (er.outcome == EatOutcome::AteRestored ||
                                             er.outcome == EatOutcome::OvereatDismissed ||
                                             er.outcome == EatOutcome::NotNeeded);
        if (!eat_ok) {
            return FishAttemptResult::StaminaStop;
        }
        if (stamina_retried || !detect_fn) {
            return FishAttemptResult::Missed;
        }
        stamina_retried = true;
        detail::emit_info(ctx, "体力已恢复，原地重锁原鱼影并补抛一次……");
        const auto refreshed = reacquire_nearby_fish(
            ctx, target, detect_fn, nullptr, kReacquireFishRadiusPx720, /*max_frames=*/3, /*interval_s=*/0.15);
        if (!refreshed.has_value()) {
            detail::emit_info(ctx, "补食后原鱼影已游离，恢复巡逻");
            return FishAttemptResult::Missed;
        }
        target = refreshed->fish;
    }
    return FishAttemptResult::Aborted;
}

// 守卫式海岸移动：每 step_s 检查前方海面/岸道/丢海/卡顿，防止绕障冲进深海或远离岸线。
GuardWalkStatus walk_coastal_guarded(TaskContext& ctx,
                                     VirtualJoystick& stick,
                                     nav::NavSession& nav,
                                     double angle_rad,
                                     double duration_s,
                                     OceanSide side,
                                     double desired_offset_px,
                                     bool stop_on_ocean,
                                     bool stop_on_front_ocean,
                                     bool stop_on_shore_lane,
                                     bool stop_if_ocean_lost,
                                     double min_ocean_ratio = 0.075,
                                     double step_s = 0.12,
                                     int stall_confirm_ticks = 3,
                                     double* out_elapsed_s = nullptr) {
    const double t0 = ctx.clock->now_s();
    double elapsed = 0.0;
    int stall_cnt = 0;
    Image prev_f;
    while (elapsed < duration_s && !ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            if (out_elapsed_s) *out_elapsed_s = elapsed;
            return GuardWalkStatus::Stopped;
        }
        const double seg = std::min(step_s, duration_s - elapsed);
        (void)stick.step_move(angle_rad, 1.0, seg, /*release_after=*/false);
        nav::record_kinematic_step(nav, angle_rad, 1.0, seg);
        elapsed = ctx.clock->now_s() - t0;

        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            stick.release_move();
            if (out_elapsed_s) *out_elapsed_s = elapsed;
            return GuardWalkStatus::Stopped;
        }
        const ImageView fv = cap.value.view();
        if (stop_on_ocean || stop_on_front_ocean || stop_on_shore_lane || stop_if_ocean_lost) {
            const auto oc = segment_open_ocean(fv);
            const auto ca = analyze_coastline(oc.mask_small.view(), side, desired_offset_px);
            if (stop_on_front_ocean && ca.ahead_corridor_water_ratio >= 0.22) {
                stick.release_move();
                if (out_elapsed_s) *out_elapsed_s = elapsed;
                return GuardWalkStatus::Ocean;
            }
            if (stop_on_shore_lane && side != OceanSide::None && ca.ocean_ratio >= 0.14 &&
                ca.steer_err_x_720.has_value()) {
                const bool on_lane = (side == OceanSide::Left && *ca.steer_err_x_720 >= -85.0) ||
                                     (side == OceanSide::Right && *ca.steer_err_x_720 <= 85.0);
                if (on_lane) {
                    stick.release_move();
                    if (out_elapsed_s) *out_elapsed_s = elapsed;
                    return GuardWalkStatus::Ocean;
                }
            }
            if (stop_on_ocean && ca.ocean_ratio >= 0.10) {
                stick.release_move();
                if (out_elapsed_s) *out_elapsed_s = elapsed;
                return GuardWalkStatus::Ocean;
            }
            if (stop_if_ocean_lost && ca.ocean_ratio < min_ocean_ratio) {
                stick.release_move();
                if (out_elapsed_s) *out_elapsed_s = elapsed;
                return GuardWalkStatus::OceanLost;
            }
        }
        if (!prev_f.empty()) {
            if (coastal_scene_motion(prev_f.view(), fv, side) < 1.25) {
                if (++stall_cnt >= stall_confirm_ticks) {
                    stick.release_move();
                    if (out_elapsed_s) *out_elapsed_s = elapsed;
                    return GuardWalkStatus::Stalled;
                }
            } else {
                stall_cnt = 0;
            }
        }
        prev_f = std::move(cap.value);
    }
    stick.release_move();
    if (out_elapsed_s) *out_elapsed_s = elapsed;
    return ctx.should_stop() ? GuardWalkStatus::Stopped : GuardWalkStatus::Done;
}

// 绕障成功后斜向/纯向海贴回海岸线（零转镜避免回撞弯壁，深内陆短时丢海时切纯向海走回）。
void return_seaward_after_bypass(TaskContext& ctx,
                                 VirtualJoystick& stick,
                                 nav::NavSession& nav,
                                 OceanSide side,
                                 double desired_offset_px,
                                 double max_duration_s) {
    if (side == OceanSide::None || max_duration_s <= 0.0) return;
    const double seaward_angle = (side == OceanSide::Left) ? VirtualJoystick::kPi : 0.0;
    const double diag_angle = (side == OceanSide::Left) ? (-VirtualJoystick::kPi * 0.75) : (-VirtualJoystick::kPi * 0.25);
    const double t0 = ctx.clock->now_s();
    int stall_cnt = 0;
    Image prev_f;

    while ((ctx.clock->now_s() - t0) < max_duration_s && !ctx.should_stop()) {
        auto cap = ctx.frames->capture();
        if (!cap.ok()) break;
        const ImageView fv = cap.value.view();
        const auto oc = segment_open_ocean(fv);
        const auto ca = analyze_coastline(oc.mask_small.view(), side, desired_offset_px);
        const bool on_lane = ca.steer_err_x_720.has_value() &&
                             ((side == OceanSide::Left && *ca.steer_err_x_720 >= -85.0) ||
                              (side == OceanSide::Right && *ca.steer_err_x_720 <= 85.0));
        if ((ca.ocean_ratio >= 0.14 && on_lane) || ca.front_ocean_ratio >= 0.28 ||
            ca.ahead_corridor_water_ratio >= 0.22) {
            break;
        }
        const double move_ang = (ca.ocean_ratio < 0.05) ? seaward_angle : diag_angle;
        (void)stick.step_move(move_ang, 1.0, 0.12, /*release_after=*/false);
        nav::record_kinematic_step(nav, move_ang, 1.0, 0.12);
        if (!prev_f.empty() && (ctx.clock->now_s() - t0) >= 0.25) {
            if (coastal_scene_motion(prev_f.view(), fv, side) < 1.25) {
                if (++stall_cnt >= 3) break;
            } else {
                stall_cnt = 0;
            }
        }
        prev_f = std::move(cap.value);
    }
    stick.release_move();
}

// 三阶内陆绕障 + 任意中止回退海侧恢复（d9a6185 / a2acbf1 / 686881e）：
// 全程记录 inland_walked_s 与 applied_yaw_dx；任何失败中止时先回正偏航再按 clamp(inland_walked_s, 0.35, 1.6) 退回海侧；
// 成功过障后一律回正偏航，Stage 1 偏离岸线 >85px 时贴岸回归 <=1.2s，Stage>=2 回归 <=2.8s。
int try_inland_bypass_with_recovery(TaskContext& ctx,
                                    VirtualJoystick& stick,
                                    nav::NavSession& nav,
                                    OceanSide side,
                                    double desired_offset_px) {
    if (side == OceanSide::None) return 0;
    stick.release_move();
    const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
    const double seaward_angle = (side == OceanSide::Left) ? VirtualJoystick::kPi : 0.0;
    const double back_inland_angle = (side == OceanSide::Left) ? (VirtualJoystick::kPi * 0.25) : (VirtualJoystick::kPi * 0.75);
    const double fwd_angle = -VirtualJoystick::kPi * 0.5;
    const double inland_yaw = (side == OceanSide::Left) ? 55.0 : -55.0;

    double applied_yaw_dx = 0.0;
    double inland_walked_s = 0.0;

    auto unwind_yaw = [&]() {
        if (std::abs(applied_yaw_dx) > 1e-3 && !ctx.should_stop()) {
            (void)stick.drag_camera(-applied_yaw_dx, 0.0, 3, 0.015, false);
            nav::record_cam_drag_yaw(nav, -applied_yaw_dx);
            applied_yaw_dx = 0.0;
        }
    };

    auto abort_and_recover = [&]() -> int {
        if (ctx.should_stop()) return 0;
        unwind_yaw();
        if (inland_walked_s > 0.0 && !ctx.should_stop()) {
            const double ret_dur = std::clamp(inland_walked_s, 0.35, 1.6);
            (void)walk_coastal_guarded(ctx, stick, nav, seaward_angle, ret_dur, side, desired_offset_px,
                                       /*stop_on_ocean=*/false, /*stop_on_front_ocean=*/true,
                                       /*stop_on_shore_lane=*/true, /*stop_if_ocean_lost=*/false);
        }
        return 0;
    };

    // 初始斜退脱钩。
    double dt_init = 0.0;
    const auto r_init = walk_coastal_guarded(ctx, stick, nav, back_inland_angle, 0.30, side, desired_offset_px,
                                             false, false, false, true, 0.075, 0.10, 3, &dt_init);
    if (r_init == GuardWalkStatus::Stopped) return 0;
    if (r_init == GuardWalkStatus::OceanLost) {
        inland_walked_s += std::clamp(dt_init, 0.15, 0.30);
        return abort_and_recover();
    }
    if (r_init != GuardWalkStatus::Done) return 0;
    inland_walked_s += 0.30;

    constexpr std::array<std::pair<double, double>, 3> kStages = {{{0.35, 0.90}, {0.65, 1.40}, {0.75, 1.70}}};
    for (int idx = 0; idx < 3; ++idx) {
        const auto [inland_dur, fwd_dur] = kStages[static_cast<std::size_t>(idx)];
        if (idx > 0) {
            double dt_b = 0.0;
            const auto rb = walk_coastal_guarded(ctx, stick, nav, back_inland_angle, 0.25, side, desired_offset_px,
                                                 false, false, false, true, 0.075, 0.10, 3, &dt_b);
            if (rb == GuardWalkStatus::Done) inland_walked_s += 0.25;
            else if (rb == GuardWalkStatus::OceanLost) inland_walked_s += std::clamp(dt_b, 0.10, 0.25);
            else if (rb == GuardWalkStatus::Stalled) inland_walked_s += std::clamp(dt_b, 0.0, 0.25);
            if (rb == GuardWalkStatus::Stopped || rb == GuardWalkStatus::OceanLost) return abort_and_recover();
        }

        double dt_in = 0.0;
        const auto rin = walk_coastal_guarded(ctx, stick, nav, inland_angle, inland_dur, side, desired_offset_px,
                                              false, false, false, true, 0.075, 0.10, 3, &dt_in);
        if (rin == GuardWalkStatus::OceanLost) {
            inland_walked_s += std::clamp(dt_in, 0.35 * inland_dur, inland_dur);
            return abort_and_recover();
        }
        if (rin == GuardWalkStatus::Stopped) return abort_and_recover();

        bool inland_blocked_deep = false;
        if (rin != GuardWalkStatus::Done) {
            inland_walked_s += std::clamp(dt_in, 0.0, inland_dur);
            if (idx == 0) return abort_and_recover();
            inland_blocked_deep = true;
        } else {
            inland_walked_s += inland_dur;
        }

        if (idx <= 1) {
            (void)stick.drag_camera(inland_yaw, 0.0, 3, 0.015, false);
            nav::record_cam_drag_yaw(nav, inland_yaw);
            applied_yaw_dx += inland_yaw;
            ctx.clock->sleep_s(0.06);
            if (ctx.should_stop()) return 0;
        }

        const auto rf = walk_coastal_guarded(ctx, stick, nav, fwd_angle, fwd_dur, side, desired_offset_px,
                                             false, true, false, true, 0.075, 0.12, 3);
        if (rf == GuardWalkStatus::Stopped || rf == GuardWalkStatus::OceanLost) return abort_and_recover();
        if (rf == GuardWalkStatus::Done) {
            unwind_yaw();
            if (ctx.should_stop()) return 0;
            bool need_seaward = (idx >= 1);
            if (!need_seaward) {
                if (auto chk = ctx.frames->capture(); chk.ok()) {
                    const auto oc_chk = segment_open_ocean(chk.value.view());
                    const auto ca_chk = analyze_coastline(oc_chk.mask_small.view(), side, desired_offset_px);
                    const bool off_lane_inland =
                        ca_chk.ocean_ratio < 0.14 || !ca_chk.steer_err_x_720.has_value() ||
                        (side == OceanSide::Left && *ca_chk.steer_err_x_720 < -85.0) ||
                        (side == OceanSide::Right && *ca_chk.steer_err_x_720 > 85.0);
                    if (off_lane_inland) need_seaward = true;
                }
            }
            if (need_seaward) {
                return_seaward_after_bypass(ctx, stick, nav, side, desired_offset_px,
                                            (idx >= 1) ? 2.8 : 1.2);
            }
            return idx + 1;
        }
        if (inland_blocked_deep) return abort_and_recover();
    }
    return abort_and_recover();
}

} // namespace

// ---- PetitCoastalFishing（2D 距离场等高线纯追踪 + 凹湾门控 + 远海返岸 + S-curve 掉头） ----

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
    const bool use_contour_2d = (cfg.shore_mode != "legacy_1d");
    const double base_contour_offset = std::clamp(cfg.contour_offset_px_720, 45.0, 220.0);
    double last_hb_t = start_t;
    double last_water_log_t = -1e9;
    double last_call_check_t = -1e9;
    auto side_cn = [](OceanSide sd) -> const char* {
        if (sd == OceanSide::Left) return "左侧";
        if (sd == OceanSide::Right) return "右侧";
        return "探测中";
    };
    detail::emit_info(ctx, "开始海岸巡海钓鱼：模式=" + std::string(one_way ? "单程" : "往返") +
                               "，岸线=" + std::string(use_contour_2d ? "2D等高线" : "1D扫描线") +
                               "，时长=" + std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               "分钟，目标=" + (cfg.max_catches > 0 ? (std::to_string(cfg.max_catches) + "条") : std::string("不限")) +
                               "，ONNX=" + std::string((cfg.use_onnx && ctx.nn_detect != nullptr) ? "就绪" : "纯视觉"));

    OceanSide side = OceanSide::None;
    bool startup_coast_checked = false;
    std::optional<double> prev_ahead_x;
    double last_steer_input = 0.0;
    double contour_bump_boost_until = -1e9;
    double glide_until = -1e9;
    int lost_coast_streak = 0;
    int boulder_streak = 0;
    int stall_ticks = 0;
    int bypass_stage = 0;
    double last_motion_t = start_t;
    double last_turn_t = -1e9;
    double walk_yaw_accum_dx = 0.0;
    int short_turns = 0;
    Image prev_frame;
    NavMotionTracker nav_trk;
    nav_trk.init(nav, start_t);
    std::optional<Point> exclude_xy;

    auto do_turn_around = [&]() {
        stick.release_move();
        nav_trk.flush_yaw();
        const double now = ctx.clock->now_s();
        if (now - last_turn_t < 11.0 && ++short_turns >= 2) {
            detail::emit_warn(ctx, "连续短距掉头，执行内陆乒乓脱困……");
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
        } else if (side != OceanSide::None) {
            // S-curve 平滑 180° 掉头：先直退 0.48s 脱墙，再按 S-curve 阶梯转镜锁定对岸。
            SmoothTurnServo servo(side, SmoothTurnConfig{}, /*close_to_rock=*/true);
            OceanSide locked = OceanSide::None;
            for (int iter = 0; iter < 24 && !ctx.should_stop(); ++iter) {
                OceanSide obs_side = OceanSide::None;
                double oc_ratio = 0.0;
                bool has_ahead = false;
                std::optional<double> steer_err;
                double ahead_w = 0.0;
                if (iter > 0) {
                    if (auto c = ctx.frames->capture(); c.ok()) {
                        const auto oc = segment_open_ocean(c.value.view());
                        obs_side = detect_ocean_side(oc.mask_small.view());
                        const auto ca = analyze_coastline(oc.mask_small.view(), servo.target_side(), cfg.offset_px_720);
                        oc_ratio = ca.ocean_ratio;
                        has_ahead = ca.has_ahead_coast;
                        steer_err = ca.steer_err_x_720;
                        ahead_w = ca.ahead_corridor_water_ratio;
                    }
                }
                const auto step = servo.step(ctx.clock->now_s(), obs_side, oc_ratio, has_ahead, steer_err, ahead_w);
                if (step.action == SmoothTurnAction::Backoff) {
                    (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, step.backoff_s);
                    nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, step.backoff_s);
                    continue;
                }
                if (step.action == SmoothTurnAction::Yaw || step.action == SmoothTurnAction::Rollback) {
                    if (step.yaw_dx != 0) {
                        (void)stick.drag_camera(static_cast<double>(step.yaw_dx), 0.0, 3, 0.014, false);
                        nav::record_cam_drag_yaw(nav, static_cast<double>(step.yaw_dx));
                    }
                    ctx.clock->sleep_s(0.08);
                    continue;
                }
                if (step.action == SmoothTurnAction::Locked) {
                    locked = step.target_side;
                }
                break;
            }
            if (locked != OceanSide::None) {
                side = locked;
            } else {
                side = (side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left;
            }
        }
        ++res.turnarounds;
        detail::emit_info(ctx, "海岸掉头完成（累计 " + std::to_string(res.turnarounds) +
                                   " 次），当前海面在" + side_cn(side));
        last_turn_t = ctx.clock->now_s();
        lost_coast_streak = 0;
        stall_ticks = 0;
        bypass_stage = 0;
        boulder_streak = 0;
        walk_yaw_accum_dx = 0.0;
        nav_trk.recovery_stalls = 0;
        nav_trk.recovery_cooldown_until = -1e9;
        prev_ahead_x.reset();
        nav_trk.reset(ctx.clock->now_s());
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
        nav_trk.begin_tick(cap.value, now);

        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
            stick.release_move();
        }
        if (check_bag_full(ctx, fv)) {
            res.message = "背包已满或工具损坏，停止海岸巡海钓鱼";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (!ensure_stamina_ok(ctx, stick, fv, cfg.auto_eat, res.eat_attempts)) {
            res.message = "体力不足且无法自动补食，停止海岸巡海";
            detail::emit_warn(ctx, res.message);
            break;
        }

        const auto ocean = segment_open_ocean(fv);
        // 首帧若位于内陆（无明显海面）且开启 auto_nav_to_coast，则先自动寻路前往海边（不丢弃已在海边的首帧）。
        if (!startup_coast_checked) {
            startup_coast_checked = true;
            if (cfg.auto_nav_to_coast && ocean.ocean_ratio < 0.10) {
                const double rem_s = std::max(0.0, deadline - ctx.clock->now_s());
                const double coast_timeout_s = std::min(60.0, std::max(1.5, rem_s * 0.55));
                if (nav.active() && cfg.patrol_minutes >= 0.10) {
                    detail::emit_info(ctx, "开局未检测到海面，先使用离线地图自动寻路前往海边……");
                    const auto cn = nav.navigate_to_coast(
                        ctx, stick, coast_timeout_s,
                        /*allow_uncached_map_fallback=*/(cfg.patrol_minutes >= 0.50));
                    detail::emit_info(ctx, cn.arrived ? "已抵达海岸，开始海岸巡海钓鱼"
                                                      : ("自动前往海边未完全抵达，继续巡海：" + cn.message));
                    prev_frame = {};
                    side = OceanSide::None;
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
                if (!nav.active() && cfg.patrol_minutes >= 0.50) {
                    detail::emit_info(ctx, "开局未检测到海面且无地图缓存，先按大地图朝向自动前往海边……");
                    const auto cn = nav::navigate_to_coast_unified(
                        ctx, nav_opt, coast_timeout_s, /*allow_uncached_map_fallback=*/true);
                    detail::emit_info(ctx, cn.arrived ? "已抵达海岸，开始海岸巡海钓鱼"
                                                      : ("自动前往海边未完全抵达，继续巡海：" + cn.message));
                    prev_frame = {};
                    side = OceanSide::None;
                    continue;
                }
            }
        }
        if (side == OceanSide::None) {
            side = detect_ocean_side(ocean.mask_small.view());
            if (side != OceanSide::None) {
                detail::emit_info(ctx, std::string("锁定海岸方向：海面在") + side_cn(side));
            }
        }
        if (now - last_hb_t >= 15.0) {
            last_hb_t = now;
            detail::emit_info(ctx, "巡海推进中（" + std::to_string(static_cast<int>(std::lround(now - start_t))) +
                                       "s｜海面在" + side_cn(side) + "）：上鱼 " + std::to_string(res.total_catches) +
                                       " / 抛竿 " + std::to_string(res.casts_attempted) +
                                       " / 鱼影 " + std::to_string(res.fish_sighted) +
                                       " / 掉头 " + std::to_string(res.turnarounds) +
                                       " / 绕障 " + std::to_string(res.obstacle_bypasses));
        }
        const auto coast = analyze_coastline(ocean.mask_small.view(), side, cfg.offset_px_720);

        // 0. 地图缓存区域约束检查：越界先 A* 回岸。
        bool out_of_zone = false;
        if (nav.active()) {
            const nav::Pose2D pose = nav.pose();
            out_of_zone = nav.has_zone_constraints("coastal_fishing") &&
                          !nav.is_point_allowed(static_cast<float>(pose.x), static_cast<float>(pose.y), "coastal_fishing");
            if (out_of_zone && !nav_trk.prev_out_of_zone) {
                nav_trk.recovery_cooldown_until = -1e9;
                nav_trk.recovery_stalls = 0;
            }
            nav_trk.prev_out_of_zone = out_of_zone;
            if (out_of_zone && now >= nav_trk.recovery_cooldown_until) {
                did_nav_recovery = true;
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_trk.prev_frame, "coastal_fishing",
                                                nav.is_stalled(), lost_coast_streak >= 6,
                                                (lost_coast_streak < 6 && bypass_stage == 0),
                                                nav_trk.recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_coast_streak = 0;
                        bypass_stage = 0;
                        stall_ticks = 0;
                        glide_until = -1e9;
                    }
                    prev_frame = {};
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
                const nav::Pose2D post_p = nav.pose();
                out_of_zone = nav.has_zone_constraints("coastal_fishing") &&
                              !nav.is_point_allowed(static_cast<float>(post_p.x), static_cast<float>(post_p.y), "coastal_fishing");
                if (out_of_zone) nav_trk.recovery_cooldown_until = now + 1.0;
            }
        }

        // 1. 鱼影检测 + 瞄准抛竿（含 #53 体力中断收竿补食原地重锁）。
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
                auto reacquire_fn = [&](const ImageView& rf) {
                    return detect_fish_shadows(rf, *ctx.mapper, nullptr, ctx.nn_detect,
                                               ctx.fish_detector, cfg.use_onnx,
                                               std::nullopt, cfg.target_quality);
                };
                const auto f_res = attempt_fish_with_stamina_retry(
                    ctx, stick, cfg, illum, res, last_call_check_t, target,
                    /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
                    /*cancel_down=*/false, side, reacquire_fn);
                if (f_res == FishAttemptResult::StaminaStop) {
                    res.message = "抛竿中体力耗尽且无法自动补食，停止海岸巡海";
                    detail::emit_warn(ctx, res.message);
                    break;
                }
                if (f_res == FishAttemptResult::Aborted) {
                    if (!res.ok) break;
                    break;
                }
                if (f_res == FishAttemptResult::Caught) {
                    exclude_xy.reset();
                    if (nav.active()) nav.notify_event_completed();
                } else {
                    exclude_xy = Point{target.cx, target.cy};
                }
                last_hb_t = ctx.clock->now_s();
                prev_frame = {};
                nav_trk.reset(ctx.clock->now_s());
                continue;
            }
        }

        // 2. 跳跃提示即时响应。
        if (JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
            (void)stick.tap_slot("jump_button", 0.04);
        }

        // 3. 巨型礁石墙检测（连检 4 拍掉头）。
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

        // 4. 2D 距离场等高线规划 + 丢海远海返岸 / 过桥盲走。
        const double contour_offset = base_contour_offset + ((now < contour_bump_boost_until) ? 65.0 : 0.0);
        const std::optional<Contour2DPlan> contour_plan =
            (use_contour_2d && coast.ocean_ratio >= 0.03 && side != OceanSide::None)
                ? plan_coastal_contour_2d(ocean.mask_small.view(), side, {}, contour_offset)
                : std::nullopt;

        const auto glide = evaluate_bridge_glide(coast, prev_ahead_x);
        const bool contour_or_1d_lost =
            (coast.ocean_ratio < 0.03) || (!contour_plan.has_value() && glide.should_glide);

        if (glide.abort_water_ahead && !contour_plan.has_value()) {
            glide_until = -1e9;
            const double away = (side == OceanSide::Left) ? 185.0 : -185.0;
            (void)stick.drag_camera(away, 0.0, 3, 0.015);
            if (nav.active()) nav_trk.pending_cam_dx += away;
            if (now - last_water_log_t >= 5.0) {
                last_water_log_t = now;
                detail::emit_info(ctx, "前方涉水风险，自动向内陆修正航向");
            }
        } else if (contour_or_1d_lost) {
            ++lost_coast_streak;
            // 远海地平线返岸（686881e / 295341d）：首拍丢失巡逻带海面但顶部远海 >=0.08 时直行贴海，不盲转。
            if (lost_coast_streak == 1 && coast.horizon_ocean_ratio >= 0.08) {
                stick.release_move();
                const auto hr = walk_coastal_guarded(ctx, stick, nav, -VirtualJoystick::kPi * 0.5, 2.2,
                                                     side, cfg.offset_px_720,
                                                     /*stop_on_ocean=*/true, /*stop_on_front_ocean=*/true,
                                                     /*stop_on_shore_lane=*/false, /*stop_if_ocean_lost=*/false);
                if (hr == GuardWalkStatus::Stopped) break;
                if (hr == GuardWalkStatus::Ocean) {
                    lost_coast_streak = 0;
                    glide_until = -1e9;
                    prev_frame = {};
                    const double align_dx = (side == OceanSide::Left) ? 260.0 : -260.0;
                    (void)stick.drag_camera(align_dx, 0.0, 4, 0.015, false);
                    nav::record_cam_drag_yaw(nav, align_dx);
                    detail::emit_info(ctx, "检测到前方远处海面，已直行贴回海岸线继续巡逻");
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
            }
            if (glide_until < now) glide_until = now + 3.0;
            if (nav.active() && !did_nav_recovery && lost_coast_streak >= 6 &&
                now >= nav_trk.recovery_cooldown_until) {
                did_nav_recovery = true;
                nav_trk.flush_yaw();
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_trk.prev_frame, "coastal_fishing",
                                                nav.is_stalled(), /*target_missing=*/true,
                                                /*out_of_zone_only=*/false, nav_trk.recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_coast_streak = 0;
                        bypass_stage = 0;
                        stall_ticks = 0;
                        glide_until = -1e9;
                    }
                    prev_frame = {};
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
                nav_trk.recovery_cooldown_until = now + 1.0;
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
                nav_trk.recovery_stalls = 0;
                nav_trk.recovery_cooldown_until = -1e9;
            }
        }

        if (nav.active() && !did_nav_recovery && bypass_stage >= 1 && now >= nav_trk.recovery_cooldown_until) {
            did_nav_recovery = true;
            nav_trk.flush_yaw();
            bool arrived = false;
            if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_trk.prev_frame, "coastal_fishing",
                                            nav.is_stalled(), lost_coast_streak >= 6,
                                            /*out_of_zone_only=*/false, nav_trk.recovery_stalls, arrived)) {
                if (arrived) {
                    bypass_stage = 0;
                    stall_ticks = 0;
                    lost_coast_streak = 0;
                    glide_until = -1e9;
                }
                prev_frame = {};
                nav_trk.reset(ctx.clock->now_s());
                continue;
            }
            nav_trk.recovery_cooldown_until = now + 1.0;
        }

        if (nav.active()) nav.publish_state("patrol_coast", std::nullopt, {}, false);

        // 5. 2D 距离场等高线纯追踪转向（失败时无缝降级至凹湾门控 1D 岸线转向）。
        if (now >= glide_until && contour_plan.has_value()) {
            const auto st = contour_2d_steer_step(side, contour_plan->bearing_deg, last_steer_input);
            if (st.need_pivot) {
                stick.release_move();
                commanded_walk = false;
                if (st.dx != 0) {
                    (void)stick.drag_camera(static_cast<double>(st.dx), 0.0, 4, 0.015, false);
                    if (nav.active()) nav_trk.pending_cam_dx += static_cast<double>(st.dx);
                }
            } else {
                if (stick.walk_forward(1.0)) {
                    commanded_walk = true;
                    walk_angle = -VirtualJoystick::kPi * 0.5;
                    walk_mag = 1.0;
                }
                if (st.dx != 0) {
                    (void)stick.drag_camera(static_cast<double>(st.dx), 0.0, 3, 0.014, true);
                    if (nav.active()) nav_trk.pending_cam_dx += static_cast<double>(st.dx);
                    walk_yaw_accum_dx += static_cast<double>(st.dx);
                }
            }
            last_steer_input = contour_plan->bearing_deg;
        } else if (now >= glide_until && coast.steer_err_x_720.has_value()) {
            const double eff_err = apply_concave_bay_steering(
                side, *coast.steer_err_x_720,
                coast.front_ocean_ratio, coast.ahead_corridor_water_ratio, coast.inward_bend_px);
            const auto st = legacy_1d_steer_step(side, eff_err, last_steer_input);
            if (st.need_pivot) {
                stick.release_move();
                commanded_walk = false;
                if (st.dx != 0) {
                    (void)stick.drag_camera(static_cast<double>(st.dx), 0.0, 4, 0.015, false);
                    if (nav.active()) nav_trk.pending_cam_dx += static_cast<double>(st.dx);
                }
            } else {
                if (stick.walk_forward(1.0)) {
                    commanded_walk = true;
                    walk_angle = -VirtualJoystick::kPi * 0.5;
                    walk_mag = 1.0;
                }
                if (st.dx != 0) {
                    (void)stick.drag_camera(static_cast<double>(st.dx), 0.0, 3, 0.014, true);
                    if (nav.active()) nav_trk.pending_cam_dx += static_cast<double>(st.dx);
                    walk_yaw_accum_dx += static_cast<double>(st.dx);
                }
            }
            last_steer_input = eff_err;
        } else {
            if (stick.walk_forward(1.0)) {
                commanded_walk = true;
                walk_angle = -VirtualJoystick::kPi * 0.5;
                walk_mag = 1.0;
            }
        }

        // 6. 背海陆地帧差 + 弯道旋转感知卡死检测 + 带海侧中止恢复的阶梯绕障。
        if (!prev_frame.empty() && (now - last_motion_t) >= 0.40) {
            const double mot = coastal_scene_motion(prev_frame.view(), fv, side);
            // 仅基于真实 2D 陆地视觉位移计算半角弧线前向推进，避免贴墙原地甩镜头误清卡死计数。
            double curved_prog_px = 0.0;
            if (mot >= 0.5 && std::abs(walk_yaw_accum_dx) >= 12.0) {
                const auto [sdx, sdy] = estimate_inland_shift_720(prev_frame.view(), fv, side);
                const double deg_per_px = nav.active() ? std::max(0.05, nav.calibration().deg_per_camera_px) : 0.25;
                curved_prog_px = curved_forward_progress_px(sdx, sdy, walk_yaw_accum_dx * deg_per_px);
            }
            walk_yaw_accum_dx = 0.0;
            const double thr = coast.has_ahead_coast ? 1.8 : 2.8;
            const bool curved_moving = (mot >= 0.5 && curved_prog_px >= 6.0);
            if (mot < thr && !curved_moving) {
                if (++stall_ticks >= 5) {
                    if (nav.active()) {
                        nav_trk.flush_yaw();
                        if (!stick.is_multitouch() && commanded_walk) {
                            nav::record_kinematic_step(nav, walk_angle, walk_mag, kAccessibilityPushDtS);
                        }
                    }
                    commanded_walk = false;
                    const int cleared = (side != OceanSide::None)
                                            ? try_inland_bypass_with_recovery(ctx, stick, nav, side, cfg.offset_px_720)
                                            : 0;
                    if (cleared > 0) {
                        ++res.obstacle_bypasses;
                        bypass_stage = cleared;
                        if (use_contour_2d) {
                            contour_bump_boost_until = ctx.clock->now_s() + 3.5;
                        }
                        nav_trk.recovery_cooldown_until = -1e9;
                        detail::emit_info(ctx, "阶梯内陆绕障成功（第 " + std::to_string(cleared) + " 阶），继续巡海");
                        nav_did_discrete_step = true;
                    } else {
                        if (one_way) { res.message = "单程遇阻绕障失败结束"; break; }
                        detail::emit_warn(ctx, "阶梯绕障受阻，已退回海侧并执行 S-curve 掉头");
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

        nav_trk.end_tick(stick, nav_did_discrete_step, commanded_walk, walk_angle, walk_mag,
                         std::move(cap.value), ctx.clock->now_s());
        ctx.clock->sleep_s(0.12);
    }

    nav_trk.flush_final(ctx.clock->now_s());
    stick.release_all();
    append_radiant_summary(res);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "巡海时长到期";
    }
    return res;
}

// ---- PetitRiverFishing（河流巡逻钓鱼，统一接入 NavSession + 全程步行禁疾跑） ----

PatrolFishingResult run_river_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg) {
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
    (void)nav.try_attach(ctx, "river_fishing", nav_opt);
    nav::NavIdleGuard nav_idle_guard{&nav};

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
    NavMotionTracker nav_trk;
    nav_trk.init(nav, start_t);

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
        bool did_nav_recovery = false;
        bool nav_did_discrete_step = false;
        bool commanded_walk = false;
        double walk_angle = -VirtualJoystick::kPi * 0.5;
        double walk_mag = 0.0;
        nav_trk.begin_tick(cap.value, now);

        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
            stick.release_move();
        }
        (void)ema.update(fv);

        if (check_bag_full(ctx, fv)) {
            res.message = "背包已满或工具损坏，停止河流巡逻";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (!ensure_stamina_ok(ctx, stick, fv, cfg.auto_eat, res.eat_attempts)) {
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

        // 0. NavSession 区域护栏（#166）：漂出 river_fishing 允许区时优先 A* 回位。
        bool out_of_zone = false;
        if (nav.active()) {
            const nav::Pose2D pose = nav.pose();
            out_of_zone = nav.has_zone_constraints("river_fishing") &&
                          !nav.is_point_allowed(static_cast<float>(pose.x), static_cast<float>(pose.y), "river_fishing");
            if (out_of_zone && !nav_trk.prev_out_of_zone) {
                nav_trk.recovery_cooldown_until = -1e9;
                nav_trk.recovery_stalls = 0;
            }
            nav_trk.prev_out_of_zone = out_of_zone;
            if (out_of_zone && now >= nav_trk.recovery_cooldown_until) {
                did_nav_recovery = true;
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_trk.prev_frame, "river_fishing",
                                                nav.is_stalled(), lost_streak >= 6,
                                                /*out_of_zone_only=*/(lost_streak < 6),
                                                nav_trk.recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_streak = 0;
                        stall_ticks = 0;
                    }
                    prev_frame = {};
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
                nav_trk.recovery_cooldown_until = now + 1.0;
            }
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
                nav::record_cam_drag_yaw(nav, 220.0);
                beach_streak = 0;
            }
            ctx.clock->sleep_s(0.15);
            continue;
        }
        beach_streak = 0;

        if (rv.river_ratio >= 0.025) {
            lost_streak = 0;
            if (side == OceanSide::None) side = detect_ocean_side(rv.mask_small.view());
            const auto fishes = !out_of_zone
                                    ? detect_river_fish_shadows(fv, *ctx.mapper, &rv, ctx.nn_detect,
                                                                ctx.fish_detector, cfg.use_onnx,
                                                                cfg.target_quality)
                                    : std::vector<FishShadow>{};
            if (!fishes.empty()) {
                if (++fish_confirm_streak >= 2) {
                    res.fish_sighted += static_cast<int>(fishes.size());
                    fish_confirm_streak = 0;
                    stick.release_move();
                    if (nav.active()) nav.publish_state("fishing", std::nullopt, {}, false);
                    detail::emit_info(ctx, "两帧确认 " + std::to_string(fishes.size()) + " 条河鱼影，瞄准 (" +
                                               std::to_string(fishes.front().cx) + "," +
                                               std::to_string(fishes.front().cy) + ")……");
                    auto reacquire_fn = [&](const ImageView& rf) {
                        return detect_river_fish_shadows(rf, *ctx.mapper, nullptr, ctx.nn_detect,
                                                         ctx.fish_detector, cfg.use_onnx, cfg.target_quality);
                    };
                    const auto f_res = attempt_fish_with_stamina_retry(
                        ctx, stick, cfg, illum, res, last_call_check_t, fishes.front(),
                        /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
                        /*cancel_down=*/false, side, reacquire_fn);
                    if (f_res == FishAttemptResult::StaminaStop) {
                        res.message = "河钓体力耗尽且无法自动补食，安全停止";
                        detail::emit_warn(ctx, res.message);
                        break;
                    }
                    if (f_res == FishAttemptResult::Aborted) {
                        if (!res.ok) break;
                        break;
                    }
                    if (f_res == FishAttemptResult::Caught && nav.active()) {
                        nav.notify_event_completed();
                    }
                    last_hb_t = ctx.clock->now_s();
                    prev_frame = {};
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
            } else {
                fish_confirm_streak = 0;
            }

            if (nav.active()) nav.publish_state("patrol_river", std::nullopt, {}, false);
            const auto bank = analyze_coastline(rv.mask_small.view(), side, cfg.offset_px_720);
            if (bank.steer_err_x_720.has_value()) {
                const double err = *bank.steer_err_x_720;
                if (std::abs(err) > 195.0) {
                    stick.release_move();
                    const double dx = std::clamp(err * 0.42, -260.0, 260.0);
                    (void)stick.drag_camera(dx, 0.0, 4, 0.015, false);
                    if (nav.active()) nav_trk.pending_cam_dx += dx;
                } else {
                    if (stick.walk_forward(0.85)) {
                        commanded_walk = true;
                        walk_angle = -VirtualJoystick::kPi * 0.5;
                        walk_mag = 0.85;
                    }
                    if (std::abs(err) > 34.0) {
                        const double dx = std::clamp(err * 0.28, -145.0, 145.0);
                        (void)stick.drag_camera(dx, 0.0, 3, 0.014, true);
                        if (nav.active()) nav_trk.pending_cam_dx += dx;
                    }
                }
            } else if (stick.walk_forward(0.85)) {
                commanded_walk = true;
                walk_angle = -VirtualJoystick::kPi * 0.5;
                walk_mag = 0.85;
            }
        } else {
            ++lost_streak;
            if (nav.active() && !did_nav_recovery && lost_streak >= 6 &&
                now >= nav_trk.recovery_cooldown_until) {
                did_nav_recovery = true;
                nav_trk.flush_yaw();
                bool arrived = false;
                if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_trk.prev_frame, "river_fishing",
                                                nav.is_stalled(), /*target_missing=*/true,
                                                /*out_of_zone_only=*/false, nav_trk.recovery_stalls, arrived)) {
                    if (arrived) {
                        lost_streak = 0;
                        stall_ticks = 0;
                    }
                    prev_frame = {};
                    nav_trk.reset(ctx.clock->now_s());
                    continue;
                }
                nav_trk.recovery_cooldown_until = now + 1.0;
            }
            if (lost_streak >= 10) {
                if (one_way) { res.message = "单程河道结束"; break; }
                stick.release_move();
                (void)stick.drag_camera(220.0, 0.0, 4, 0.015, false);
                nav::record_cam_drag_yaw(nav, 220.0);
                ++res.turnarounds;
                detail::emit_info(ctx, "丢失河面视野，掉头寻河（累计 " + std::to_string(res.turnarounds) + " 次）");
                lost_streak = 0;
                nav_did_discrete_step = true;
            } else if (stick.walk_forward(0.75)) {
                commanded_walk = true;
                walk_angle = -VirtualJoystick::kPi * 0.5;
                walk_mag = 0.75;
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
                    nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 0.9, 0.65);
                    const double turn_dx = (side == OceanSide::Left) ? -240.0 : 240.0;
                    (void)stick.drag_camera(turn_dx, 0.0, 4, 0.015, false);
                    nav::record_cam_drag_yaw(nav, turn_dx);
                    side = (side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left;
                    ++res.turnarounds;
                    detail::emit_info(ctx, "河岸遇阻掉头（累计 " + std::to_string(res.turnarounds) + " 次）");
                    stall_ticks = 0;
                    nav_did_discrete_step = true;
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

        nav_trk.end_tick(stick, nav_did_discrete_step, commanded_walk, walk_angle, walk_mag,
                         std::move(cap.value), ctx.clock->now_s());
        ctx.clock->sleep_s(0.12);
    }

    nav_trk.flush_final(ctx.clock->now_s());
    stick.release_all();
    append_radiant_summary(res);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "河流巡逻时长到期";
    }
    return res;
}

// ---- PetitBazaarBridgeFishing（星空街市绕桥钓鱼 + 被动 NavSession 接入 + 两帧竞争避让） ----

PatrolFishingResult run_bazaar_bridge_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg) {
    PatrolFishingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    // 星空街市采用被动接入（allow_initial_map_open=false），绝不误开/污染家园岛缓存地图。
    nav::NavSession nav;
    nav::NavSessionOptions nav_opt{};
    nav_opt.use_cached_map = cfg.use_cached_map;
    nav_opt.island_id = cfg.island_id;
    nav_opt.allow_initial_map_open = false;
    (void)nav.try_attach(ctx, "bazaar_fishing", nav_opt);
    nav::NavIdleGuard nav_idle_guard{&nav};

    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);
    const double start_t = ctx.clock->now_s();
    const double deadline = start_t + std::max(1.0, cfg.patrol_minutes * 60.0);
    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect safe = ctx.mapper->safe_rect();
    const double center_x720 = (static_cast<double>(safe.w) * 0.5) / s;
    detail::emit_info(ctx, "开始星空街市绕桥钓鱼：时长=" +
                               std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               "分钟，竞争避让=" + std::string(cfg.avoid_competition ? "开" : "关"));

    int spot_idx = 0;
    int catches_at_spot = 0;
    int misses_at_spot = 0;
    double last_call_check_t = -1e9;

    auto step_and_rec = [&](double angle, double mag, double dur) {
        (void)stick.step_move(angle, mag, dur);
        nav::record_kinematic_step(nav, angle, mag, dur);
    };

    auto advance_spot = [&]() {
        stick.release_move();
        if (spot_idx == 0) {
            step_and_rec(0.0, 1.0, 1.8);
        } else if (spot_idx == 1) {
            step_and_rec(VirtualJoystick::kPi, 1.0, 0.9);
            step_and_rec(-VirtualJoystick::kPi * 0.5, 1.0, 2.2);
            (void)stick.drag_camera(360.0, 0.0, 6, 0.015, false);
            nav::record_cam_drag_yaw(nav, 360.0);
            step_and_rec(0.0, 1.0, 0.9);
        } else if (spot_idx == 2) {
            step_and_rec(VirtualJoystick::kPi, 1.0, 1.8);
        } else {
            step_and_rec(0.0, 1.0, 0.9);
            step_and_rec(-VirtualJoystick::kPi * 0.5, 1.0, 2.2);
            (void)stick.drag_camera(360.0, 0.0, 6, 0.015, false);
            nav::record_cam_drag_yaw(nav, 360.0);
            step_and_rec(VirtualJoystick::kPi, 1.0, 0.9);
        }
        spot_idx = (spot_idx + 1) % 4;
        catches_at_spot = 0;
        misses_at_spot = 0;
        ++res.turnarounds;
        if (nav.active()) nav.publish_state("bazaar_fishing", std::nullopt, {}, false);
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
        if (nav.active()) {
            nav.poll_overrides();
            nav.publish_state("bazaar_fishing", std::nullopt, {}, false);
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
        if (!ensure_stamina_ok(ctx, stick, fv, cfg.auto_eat, res.eat_attempts)) {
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
            step_and_rec((x720 > 640.0) ? 0.0 : VirtualJoystick::kPi, 0.8, 0.30);
        }
        if (nav.active()) nav.publish_state("fishing", std::nullopt, {}, false);

        auto reacquire_fn = [&](const ImageView& rf) {
            return detect_bazaar_canal_fish(rf, *ctx.mapper, ctx.nn_detect, ctx.fish_detector, cfg.use_onnx);
        };
        const auto f_res = attempt_fish_with_stamina_retry(
            ctx, stick, cfg, illum, res, last_call_check_t, *chosen,
            /*strict_hit=*/(ctx.vision && ctx.vision->bobber.has_templates()),
            /*cancel_down=*/true, OceanSide::None, reacquire_fn,
            cfg.avoid_competition, canal.view());
        if (f_res == FishAttemptResult::CompetitorAborted) {
            ++res.competitor_switches;
            detail::emit_warn(ctx, "瞄准中检测到竞争玩家浮漂，已取消抛竿并换点（累计 " +
                                       std::to_string(res.competitor_switches) + " 次）");
            advance_spot();
            continue;
        }
        if (f_res == FishAttemptResult::StaminaStop) {
            res.message = "街市钓鱼体力耗尽且无法自动补食，安全停止";
            detail::emit_warn(ctx, res.message);
            break;
        }
        if (f_res == FishAttemptResult::Aborted) {
            if (!res.ok) break;
            break;
        }
        if (f_res == FishAttemptResult::Caught) {
            ++catches_at_spot;
            misses_at_spot = 0;
            if (nav.active()) nav.notify_event_completed();
        } else {
            ++misses_at_spot;
        }

        if (catches_at_spot >= 8 || misses_at_spot >= 3) {
            advance_spot();
        }
    }

    stick.release_all();
    append_radiant_summary(res);
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (res.message.empty()) {
        res.message = "街市绕桥钓鱼时长到期";
    }
    return res;
}

} // namespace petit
