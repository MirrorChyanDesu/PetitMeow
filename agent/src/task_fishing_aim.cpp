#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>

#include "petit/json_lite.hpp"
#include "petit/water_vision.hpp"

namespace petit {

AimCastOutcome aim_and_cast_reticle_guarded(TaskContext& ctx,
                                            Point target_xy,
                                            double fallback_hold_s,
                                            double timeout_s,
                                            bool strict_hit,
                                            bool cancel_down,
                                            OceanSide coast_side,
                                            bool guard_competitor,
                                            const ImageView& canal_mask_small) {
    AimCastOutcome res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return res;

    (void)cancel_down;
    (void)coast_side;

    const Point cast_pt = ctx.mapper->point("cast_button");
    const double s = std::max(0.25, ctx.mapper->scale());
    const int frame_w = std::max(1, ctx.mapper->frame_width());
    const int frame_h = std::max(1, ctx.mapper->frame_height());

    auto check_stamina_toast = [&](const ImageView& fv, bool allow_ocr) -> bool {
        if (ctx.food != nullptr && ctx.food->inspect(fv, *ctx.mapper).low_stamina_toast) {
            return true;
        }
        if (allow_ocr && ctx.ocr != nullptr) {
            std::vector<std::string> texts;
            for (const auto& h : detail::ocr_roi(ctx, fv, ctx.mapper->roi("center_toast"))) {
                texts.push_back(h.text);
            }
            if (is_no_stamina_texts(texts)) {
                return true;
            }
        }
        return false;
    };

    // 无浮标模板时退回稳定蓄力直抛；单指浮标摇杆仅占 contact 0，原生与无障碍模式均可闭环瞄准。
    if (!ctx.vision || !ctx.vision->bobber.has_templates()) {
        (void)ctx.touch->down(0, cast_pt.x, cast_pt.y);
        ctx.clock->sleep_s(std::clamp(fallback_hold_s, 0.12, 1.2));
        (void)ctx.touch->up(0);
        res.cast_released = true;
        res.status = AimCastStatus::Released;
        return res;
    }

    // 手机端长按 (1136,546) 后该按钮直接变为单指浮标瞄准摇杆（非双指 drag_camera）：
    // 在安全半径 <= 85*s 内 move(0, ax, ay) 即可同向微调浮标落点，下滑至 (1136,661) 松手取消。
    constexpr double kMaxStickRadius720 = 85.0;
    constexpr double kMaxStep720 = 28.0;
    constexpr double kCancelOffsetY720 = 115.0;
    constexpr double kInitialStickGain = 1.0 / 4.4; // 实机测得约 1 摇杆px ≈ 4.4 画面px

    if (!ctx.touch->down(0, cast_pt.x, cast_pt.y)) return res;
    ctx.clock->sleep_s(std::clamp(fallback_hold_s, 0.18, 0.25));

    const double started = ctx.clock->now_s();
    double last_stamina_ocr_t = started - 1.0;
    double gain_x = kInitialStickGain;
    double gain_y = kInitialStickGain;
    double stick_x = 0.0; // 相对 cast_pt 的 720p 归一化偏移
    double stick_y = 0.0;
    int cur_ax = std::clamp(cast_pt.x, 0, frame_w - 1);
    int cur_ay = std::clamp(cast_pt.y, 0, frame_h - 1);
    std::optional<Point> prev_bobber;
    double last_sent_dx = 0.0;
    double last_sent_dy = 0.0;
    int clamp_streak = 0;
    int micro_idx = 0;
    constexpr std::array<std::pair<double, double>, 6> kHexOffsets = {{
        {22, 0}, {11, 19}, {-11, 19}, {-22, 0}, {-11, -19}, {11, -19},
    }};

    auto cancel_cast = [&]() {
        // 下滑至取消区 (1136, min(frame_h-10, 546+115*s)) 等待 0.20s 后松手取消抛竿。
        if (!ctx.should_stop()) {
            const int cancel_x = std::clamp(cast_pt.x, 0, frame_w - 1);
            const int cancel_y = std::clamp(
                static_cast<int>(std::lround(cast_pt.y + kCancelOffsetY720 * s)),
                0,
                std::max(0, frame_h - 10));
            const int mid_x = (cur_ax + cancel_x) / 2;
            const int mid_y = (cur_ay + cancel_y) / 2;
            (void)ctx.touch->move(0, mid_x, mid_y);
            ctx.clock->sleep_s(0.02);
            (void)ctx.touch->move(0, cancel_x, cancel_y);
            cur_ax = cancel_x;
            cur_ay = cancel_y;
            ctx.clock->sleep_s(0.20);
        }
        (void)ctx.touch->up(0);
        if (!ctx.should_stop()) {
            ctx.clock->sleep_s(0.45);
        }
        res.cancelled = true;
        res.cast_released = false;
    };

    bool capture_aborted = false;
    while ((ctx.clock->now_s() - started) < timeout_s && !ctx.should_stop()) {
        auto cap = ctx.frames->capture();
        if (!cap.ok()) { capture_aborted = true; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();

        const BobberHit bh = ctx.vision->bobber.detect(fv, *ctx.mapper, prev_bobber);
        const bool allow_ocr = (bh.state == BobberState::None) || ((now - last_stamina_ocr_t) >= 0.35);
        if (allow_ocr) {
            last_stamina_ocr_t = now;
        }
        if (check_stamina_toast(fv, allow_ocr)) {
            res.stamina_exhausted = true;
            res.status = AimCastStatus::StaminaExhausted;
            res.last_frame = cap.value.clone();
            (void)ctx.touch->up(0);
            res.cancelled = true;
            res.cast_released = false;
            return res;
        }

        if (guard_competitor && !canal_mask_small.empty()) {
            const std::optional<Point> self_pt =
                (bh.state != BobberState::None) ? std::optional<Point>(bh.center) : std::nullopt;
            if (detail::two_frame_competitor_check(ctx, fv, canal_mask_small, 0.09, self_pt)) {
                res.competitor_aborted = true;
                res.status = AimCastStatus::CompetitorAborted;
                cancel_cast();
                return res;
            }
        }

        if (bh.state == BobberState::Hit) {
            (void)ctx.touch->up(0);
            res.cast_released = true;
            res.hit_fish = true;
            res.status = AimCastStatus::HitCast;
            res.final_bobber = bh.center;
            res.last_frame = std::move(cap.value);
            return res;
        }
        if (bh.state == BobberState::None) {
            ctx.clock->sleep_s(0.06);
            continue;
        }

        // 自校准单指摇杆增益（仅接受同号响应防噪声反转）与卡限位 (clamped) 检测。
        if (prev_bobber.has_value()) {
            const double drx = (bh.center.x - prev_bobber->x) / s;
            const double dry = (bh.center.y - prev_bobber->y) / s;
            if (std::abs(last_sent_dx) >= 6.0 && std::abs(drx) >= 12.0 && (last_sent_dx * drx) > 0.0) {
                gain_x = std::clamp(0.55 * gain_x + 0.45 * (last_sent_dx / drx), 0.08, 0.85);
            }
            if (std::abs(last_sent_dy) >= 6.0 && std::abs(dry) >= 12.0 && (last_sent_dy * dry) > 0.0) {
                gain_y = std::clamp(0.55 * gain_y + 0.45 * (last_sent_dy / dry), 0.08, 0.85);
            }
            const double sent = std::hypot(last_sent_dx, last_sent_dy);
            const double moved = std::hypot(drx, dry);
            if (sent >= 12.0 && moved < 6.0) {
                if (++clamp_streak >= 3) {
                    res.clamped = true;
                    break;
                }
            } else {
                clamp_streak = 0;
            }
        }
        prev_bobber = bh.center;
        res.final_bobber = bh.center;

        double ex = (target_xy.x - bh.center.x) / s;
        double ey = (target_xy.y - bh.center.y) / s;
        const double dist = std::hypot(ex, ey);
        if (dist <= 34.0 && bh.state == BobberState::Miss) {
            // 近距六边形微扫锁鱼。
            const auto [ox, oy] = kHexOffsets[static_cast<std::size_t>(micro_idx++ % 6)];
            ex += ox;
            ey += oy;
        }

        const bool on_red = (bh.state == BobberState::Red);
        const double damping = on_red ? 0.90 : 0.78;
        double step_x = std::clamp(ex * gain_x * damping, -kMaxStep720, kMaxStep720);
        double step_y = std::clamp(ey * gain_y * damping, -kMaxStep720, kMaxStep720);
        if (std::abs(ex) >= 8.0 && std::abs(step_x) < 2.5) step_x = std::copysign(2.5, ex);
        if (std::abs(ey) >= 8.0 && std::abs(step_y) < 2.5) step_y = std::copysign(2.5, ey);

        double next_sx = stick_x + step_x;
        double next_sy = stick_y + step_y;
        const double nr = std::hypot(next_sx, next_sy);
        if (nr > kMaxStickRadius720) {
            const double k = kMaxStickRadius720 / nr;
            next_sx *= k;
            next_sy *= k;
        }
        const double actual_dx = next_sx - stick_x;
        const double actual_dy = next_sy - stick_y;
        if (std::hypot(step_x, step_y) >= 8.0 && std::hypot(actual_dx, actual_dy) < 1.5) {
            if (++clamp_streak >= 3) {
                res.clamped = true;
                break;
            }
        }

        stick_x = next_sx;
        stick_y = next_sy;
        last_sent_dx = actual_dx;
        last_sent_dy = actual_dy;

        const int ax = std::clamp(static_cast<int>(std::lround(cast_pt.x + stick_x * s)), 0, frame_w - 1);
        const int ay = std::clamp(static_cast<int>(std::lround(cast_pt.y + stick_y * s)), 0, frame_h - 1);
        if (std::hypot(actual_dx, actual_dy) > 12.0) {
            (void)ctx.touch->move(0, (cur_ax + ax) / 2, (cur_ay + ay) / 2);
            ctx.clock->sleep_s(0.012);
        }
        (void)ctx.touch->move(0, ax, ay);
        cur_ax = ax;
        cur_ay = ay;
        ctx.clock->sleep_s(0.05);
    }

    if (ctx.should_stop()) {
        (void)ctx.touch->up(0);
        res.cancelled = true;
        res.cast_released = false;
        res.status = AimCastStatus::Stopped;
    } else if (capture_aborted) {
        (void)ctx.touch->up(0);
        res.cancelled = true;
        res.cast_released = false;
        res.status = AimCastStatus::CaptureFailed;
    } else if (strict_hit) {
        cancel_cast();
        res.status = res.clamped ? AimCastStatus::Clamped : AimCastStatus::Cancelled;
    } else {
        (void)ctx.touch->up(0);
        res.cast_released = true;
        res.status = AimCastStatus::Released;
    }
    return res;
}

std::optional<ReacquiredFish> reacquire_nearby_fish(
    TaskContext& ctx,
    const FishShadow& original_target,
    const std::function<std::vector<FishShadow>(const ImageView&)>& detect_fn,
    const Image* first_frame,
    double search_radius_px_720,
    int max_frames,
    double interval_s) {
    if (!ctx.frames || !ctx.clock || !ctx.mapper || !detect_fn) {
        return std::nullopt;
    }
    const double s = std::max(0.25, ctx.mapper->scale());
    const int attempts = std::max(1, max_frames);

    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0 && interval_s > 0.0) {
            ctx.clock->sleep_s(interval_s);
        }
        if (ctx.should_stop()) {
            return std::nullopt;
        }
        Image frame;
        if (attempt == 0 && first_frame != nullptr && !first_frame->empty()) {
            frame = first_frame->clone();
        } else {
            auto cap = ctx.frames->capture();
            if (!cap.ok()) return std::nullopt;
            frame = std::move(cap.value);
        }

        const auto cands = detect_fn(frame.view());
        const FishShadow* best = nullptr;
        double best_dist = search_radius_px_720 + 1.0;
        for (const auto& f : cands) {
            if (f.is_gold != original_target.is_gold) {
                continue;
            }
            const double d_720 = std::hypot(static_cast<double>(f.cx - original_target.cx),
                                            static_cast<double>(f.cy - original_target.cy)) / s;
            if (d_720 <= search_radius_px_720 && d_720 < best_dist) {
                best_dist = d_720;
                best = &f;
            }
        }
        if (best != nullptr) {
            return ReacquiredFish{*best, std::move(frame)};
        }
    }
    return std::nullopt;
}

namespace detail {

bool two_frame_competitor_check(TaskContext& ctx,
                                const ImageView& frame1,
                                const ImageView& canal_small,
                                double interval_s,
                                std::optional<Point> self_bobber) {
    const auto h1 = detect_bazaar_competitor(frame1, canal_small, self_bobber);
    if (!h1.detected) return false;
    ctx.clock->sleep_s(interval_s);
    auto c2 = ctx.frames->capture();
    if (!c2.ok()) return false;
    const auto h2 = detect_bazaar_competitor(c2.value.view(), canal_small, self_bobber);
    if (!h2.detected || h2.is_bobber != h1.is_bobber) return false;
    const double s = std::max(0.25, ctx.mapper->scale());
    return std::hypot(h2.center.x - h1.center.x, h2.center.y - h1.center.y) <= 120.0 * s;
}

AimCastResult aim_and_cast_reticle(TaskContext& ctx,
                                   Point target_xy,
                                   double fallback_hold_s,
                                   double timeout_s,
                                   bool strict_hit,
                                   bool cancel_down,
                                   OceanSide coast_side,
                                   bool guard_competitor,
                                   const ImageView& canal_mask_small) {
    const AimCastOutcome o = aim_and_cast_reticle_guarded(
        ctx, target_xy, fallback_hold_s, timeout_s, strict_hit, cancel_down,
        coast_side, guard_competitor, canal_mask_small);
    AimCastResult r{};
    r.cast_released = o.cast_released;
    r.hit_fish = o.hit_fish;
    r.clamped = o.clamped;
    r.cancelled = o.cancelled;
    r.competitor_aborted = o.competitor_aborted;
    r.final_bobber = o.final_bobber;
    return r;
}

} // namespace detail

// ---- AutoReel（手动抛竿·自动提竿收线） ----

AutoReelConfig AutoReelConfig::from_json(std::string_view json_text) {
    AutoReelConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("max_catches"); v && v->is_number()) {
        cfg.max_catches = std::clamp(v->as_int(0), 0, 200);
    }
    if (const auto* v = obj.find("auto_eat"); v && v->is_bool()) cfg.auto_eat = v->as_bool();
    if (const auto* v = obj.find("ocr_catch_name"); v && v->is_bool()) cfg.ocr_catch_name = v->as_bool();
    if (const auto* v = obj.find("gentle_redline"); v && v->is_bool()) cfg.gentle_redline = v->as_bool();
    if (const auto* v = obj.find("reel_timeout_s"); v && v->is_number()) {
        cfg.reel_timeout_s = std::clamp(v->as_double(45.0), 15.0, 60.0);
    }
    return cfg;
}

FixedFishingResult run_auto_reel(TaskContext& ctx, const AutoReelConfig& cfg) {
    FixedFishingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || !ctx.bite) {
        res.reason = FishingStopReason::CaptureFailed;
        res.message = "缺少必要依赖";
        return res;
    }

    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);
    const double start_t = ctx.clock->now_s();
    double last_activity = start_t;
    double last_hb = start_t;
    int radiant_catches = 0;
    const Point cont_pt = ctx.mapper->point("dialogue_continue");
    detail::emit_info(ctx, "开始自动提竿收线监听（目标=" +
                               (cfg.max_catches > 0 ? (std::to_string(cfg.max_catches) + " 条") : std::string("持续")) +
                               "，请手动抛竿）");

    while (!ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.reason = FishingStopReason::ThermalPaused;
            res.message = "温控暂停";
            break;
        }
        if (cfg.max_catches > 0 && res.total_catches >= cfg.max_catches) {
            res.reason = FishingStopReason::CompletedMaxCasts;
            res.message = "已达目标上鱼数";
            break;
        }
        const double now_t = ctx.clock->now_s();
        if (cfg.max_idle_s > 0.0 && (now_t - last_activity) >= cfg.max_idle_s) {
            res.reason = FishingStopReason::Stopped;
            res.message = "长时间未检测到咬钩，空闲自动结束";
            break;
        }
        if (now_t - last_hb >= 20.0) {
            last_hb = now_t;
            detail::emit_info(ctx, "等待咬钩中（已上鱼 " + std::to_string(res.total_catches) +
                                       " 条，脱钩超时 " + std::to_string(res.reel_timeouts) + " 次）……");
        }
        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            res.reason = FishingStopReason::CaptureFailed;
            res.message = cap.error;
            break;
        }
        const ImageView fv = cap.value.view();
        // 咬钩检测优先于补食，避免鱼已上钩时强行点食物槽既吞食又错过提竿。
        if (ctx.bite->detect(fv, *ctx.mapper).has_value()) {
            last_activity = ctx.clock->now_s();
            last_hb = last_activity;
            detail::emit_info(ctx, "检测到咬钩！开始自动收线控线……");
            FixedFishingConfig fcfg{};
            fcfg.reel_timeout_s = cfg.reel_timeout_s;
            fcfg.gentle_redline = cfg.gentle_redline;
            fcfg.ocr_catch_name = cfg.ocr_catch_name;
            ReelResult rr = run_reel_loop(ctx, fcfg, illum);
            res.red_events += rr.red_events;
            res.pulse_taps += rr.pulse_taps;
            if (rr.outcome == ReelOutcome::Caught || rr.outcome == ReelOutcome::NewCatch) {
                ++res.total_catches;
                std::optional<std::string> fish_name;
                bool caught_radiant = false;
                if (rr.outcome == ReelOutcome::NewCatch) {
                    ++res.new_catches;
                    if (cfg.ocr_catch_name && !rr.dialogue_frame.empty()) {
                        std::vector<std::string> texts;
                        for (const auto& h : detail::ocr_roi(ctx, rr.dialogue_frame.view(), ctx.mapper->roi("dialogue_text"))) {
                            texts.push_back(h.text);
                        }
                        const auto info = extract_catch_info(texts, /*dialogue_only=*/true);
                        fish_name = info.name;
                        caught_radiant = caught_radiant || info.is_radiant;
                    }
                    for (int k = 0; k < 6 && !ctx.should_stop(); ++k) {
                        (void)ctx.touch->click(cont_pt.x, cont_pt.y);
                        ctx.clock->sleep_s(0.4);
                        auto cc = ctx.frames->capture();
                        if (cc.ok() && ctx.hud_probe && ctx.hud_probe->is_idle_hud(cc.value.view(), *ctx.mapper)) break;
                    }
                } else if (cfg.ocr_catch_name) {
                    ctx.clock->sleep_s(0.25);
                    if (auto cc = ctx.frames->capture(); cc.ok()) {
                        std::vector<std::string> texts;
                        for (const auto& h : detail::ocr_roi(ctx, cc.value.view(), ctx.mapper->roi("catch_toast"))) {
                            texts.push_back(h.text);
                        }
                        const auto info = extract_catch_info(texts, /*dialogue_only=*/false);
                        fish_name = info.name;
                        caught_radiant = caught_radiant || info.is_radiant;
                    }
                }
                if (fish_name.has_value()) res.harvest_counts[*fish_name] += 1;
                if (caught_radiant) ++radiant_catches;
                detail::emit_ok(ctx, "上鱼：" + fish_name.value_or("未知渔获") +
                                         (caught_radiant ? "【焕彩】" : "") +
                                         (rr.outcome == ReelOutcome::NewCatch ? "（新图鉴！）" : "") +
                                         "｜累计 " + std::to_string(res.total_catches) + " 条（红线 " +
                                         std::to_string(res.red_events) + "）");
            } else if (rr.outcome == ReelOutcome::Stopped) {
                res.reason = FishingStopReason::Stopped;
                res.message = "已手动停止";
                break;
            } else if (rr.outcome == ReelOutcome::ThermalPaused) {
                res.reason = FishingStopReason::ThermalPaused;
                res.message = "温控暂停";
                break;
            } else if (rr.outcome == ReelOutcome::CaptureFailed) {
                res.reason = FishingStopReason::CaptureFailed;
                res.message = "收线过程中截屏失败";
                break;
            } else if (rr.outcome == ReelOutcome::Timeout) {
                ++res.reel_timeouts;
                detail::emit_warn(ctx, "收线超时脱钩（累计脱钩 " + std::to_string(res.reel_timeouts) + " 次）");
            }
            ctx.clock->sleep_s(0.35);
            continue;
        }
        if (cfg.auto_eat && ctx.food && is_pre_eat_hud_ready(ctx, fv, /*require_idle_hud=*/true)) {
            const auto fst = ctx.food->inspect(fv, *ctx.mapper);
            if (fst.hunger_zero || fst.low_stamina_toast) {
                bool pre_blocked = false;
                const auto er = run_safe_eat_guarded(ctx, AutoEatConfig{}, false, 2.6, 0.12, &pre_blocked);
                res.eat_attempts += er.attempts;
                if (!pre_blocked) {
                    if (er.outcome == EatOutcome::Stopped) {
                        res.reason = FishingStopReason::Stopped;
                        res.message = er.message;
                        break;
                    }
                    if (er.outcome == EatOutcome::ThermalPaused) {
                        res.reason = FishingStopReason::ThermalPaused;
                        res.message = er.message;
                        break;
                    }
                    if (er.outcome == EatOutcome::NoFoodConfigured) {
                        res.reason = FishingStopReason::OutOfStaminaNoFood;
                        res.message = er.message;
                        break;
                    }
                    if (er.outcome == EatOutcome::CircuitBroken) {
                        res.reason = FishingStopReason::EatCircuitBroken;
                        res.message = er.message;
                        break;
                    }
                    if (er.outcome == EatOutcome::CaptureFailed) {
                        res.reason = FishingStopReason::CaptureFailed;
                        res.message = er.message;
                        break;
                    }
                }
            }
        }
        const double poll_s = ctx.thermal ? ctx.thermal->frame_interval_s(ActivityPhase::WaitBite) : 0.06;
        ctx.clock->sleep_s(std::max(0.02, poll_s));
    }
    if (ctx.should_stop()) {
        res.reason = FishingStopReason::Stopped;
        res.message = "已手动停止";
    }
    if (res.message.empty()) {
        res.message = detail::fishing_stop_reason_cn(res.reason);
    }
    ctx.touch->release_all();
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (radiant_catches > 0) {
        if (!res.summary.empty()) res.summary += "｜";
        res.summary += "【焕彩】×" + std::to_string(radiant_catches);
    }
    return res;
}

// ---- PatrolFishingConfig ----

PatrolFishingConfig PatrolFishingConfig::from_json(std::string_view json_text, double default_offset) {
    PatrolFishingConfig cfg{};
    cfg.offset_px_720 = default_offset;
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("max_catches"); v && v->is_number()) {
        cfg.max_catches = std::clamp(v->as_int(20), 0, 200);
    }
    if (const auto* v = obj.find("patrol_minutes"); v && v->is_number()) {
        cfg.patrol_minutes = std::clamp(v->as_double(15.0), 0.1, 180.0);
    }
    if (const auto* v = obj.find("patrol_mode"); v && v->is_string() && !v->as_string().empty()) {
        cfg.patrol_mode = v->as_string();
    }
    auto normalize_shore = [](std::string_view raw) -> std::string {
        if (raw == "legacy_1d" || raw == "current" || raw == "no_sprint" ||
            raw == "v0118" || raw == "v0117") {
            return "legacy_1d";
        }
        return "contour_2d";
    };
    if (const auto* v = obj.find("shore_mode"); v && v->is_string() && !v->as_string().empty()) {
        cfg.shore_mode = normalize_shore(v->as_string());
    } else if (const auto* v2 = obj.find("contour_mode"); v2 && v2->is_string() && !v2->as_string().empty()) {
        cfg.shore_mode = normalize_shore(v2->as_string());
    } else if (const auto* v3 = obj.find("patrol_profile"); v3 && v3->is_string() && !v3->as_string().empty()) {
        cfg.shore_mode = normalize_shore(v3->as_string());
    }
    if (const auto* v = obj.find("contour_offset_px"); v && v->is_number()) {
        cfg.contour_offset_px_720 = std::clamp(v->as_double(55.0), 45.0, 220.0);
    }
    if (const auto* v = obj.find("target_quality"); v && v->is_string() && !v->as_string().empty()) {
        cfg.target_quality = v->as_string();
    }
    if (const auto* v = obj.find("avoid_competition"); v && v->is_bool()) cfg.avoid_competition = v->as_bool();
    if (const auto* v = obj.find("auto_eat"); v && v->is_bool()) cfg.auto_eat = v->as_bool();
    if (const auto* v = obj.find("ocr_catch_name"); v && v->is_bool()) cfg.ocr_catch_name = v->as_bool();
    if (const auto* v = obj.find("gentle_redline"); v && v->is_bool()) cfg.gentle_redline = v->as_bool();
    if (const auto* v = obj.find("use_onnx"); v && v->is_bool()) cfg.use_onnx = v->as_bool();
    if (const auto* v = obj.find("use_cached_map"); v && v->is_bool()) cfg.use_cached_map = v->as_bool();
    if (const auto* v = obj.find("island_id"); v && v->is_string()) cfg.island_id = v->as_string();
    if (const auto* v = obj.find("auto_nav_to_coast"); v && v->is_bool()) cfg.auto_nav_to_coast = v->as_bool();
    return cfg;
}

} // namespace petit
