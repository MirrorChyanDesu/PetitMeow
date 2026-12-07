#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include "petit/json_lite.hpp"
#include "petit/water_vision.hpp"

namespace petit {

namespace {

double round_metric(double v, int digits) {
    if (!std::isfinite(v)) return 0.0;
    double scale = 1.0;
    for (int i = 0; i < digits; ++i) scale *= 10.0;
    const double r = std::round(v * scale) / scale;
    return (r == 0.0) ? 0.0 : r;
}

void emit_wait_bite_metric(TaskContext& ctx,
                           double gate_ms,
                           double gold_ratio,
                           double bite_cc,
                           double fps,
                           bool gate_triggered,
                           bool safety_refine) {
    if (!ctx.log) return;
    JsonValue obj = JsonValue::object();
    obj.set("task", "fixed_fishing");
    obj.set("phase", "wait_bite");
    obj.set("gate_ms", round_metric(gate_ms, 3));
    obj.set("gold_ratio", round_metric(gold_ratio, 4));
    obj.set("bite_cc", round_metric(bite_cc, 4));
    obj.set("fps", round_metric(fps, 1));
    obj.set("gate", gate_triggered);
    obj.set("safety", safety_refine);
    ctx.emit_log(std::string("@@PETIT:METRIC@@ ") + obj.dump());
}

void emit_reel_metric(TaskContext& ctx,
                      bool locked,
                      int roi_px,
                      bool has_red,
                      double fps) {
    if (!ctx.log) return;
    JsonValue obj = JsonValue::object();
    obj.set("task", "fixed_fishing");
    obj.set("phase", "reel");
    obj.set("locked", locked);
    obj.set("roi_px", roi_px);
    obj.set("red", has_red);
    obj.set("fps", round_metric(fps, 1));
    ctx.emit_log(std::string("@@PETIT:METRIC@@ ") + obj.dump());
}

std::vector<std::string> ocr_texts(TaskContext& ctx, const ImageView& frame, const Rect& roi) {
    std::vector<std::string> texts;
    if (ctx.ocr == nullptr || frame.empty() || roi.empty()) {
        return texts;
    }
    const auto hits = ctx.ocr->recognize(frame, roi);
    texts.reserve(hits.size());
    for (const auto& h : hits) {
        if (!h.text.empty()) {
            texts.push_back(h.text);
        }
    }
    return texts;
}

bool is_idle_hud(TaskContext& ctx, const ImageView& frame) {
    if (ctx.hud_probe == nullptr || ctx.mapper == nullptr) {
        return false;
    }
    return ctx.hud_probe->is_idle_hud(frame, *ctx.mapper);
}

void ensure_rod_equipped(TaskContext& ctx, const ImageView& frame) {
    if (ctx.hud_probe == nullptr || ctx.mapper == nullptr || ctx.touch == nullptr || ctx.clock == nullptr) {
        return;
    }
    if (ctx.hud_probe->is_rod_equipped(frame, *ctx.mapper)) {
        return;
    }
    if (ctx.frames == nullptr) {
        detail::emit_warn(ctx, "无法抓帧校验右侧工具栏展开状态，跳过点击钓竿以防误触「星湾」");
        return;
    }

    // 实机风险护栏：未展开工具栏时盲点 wheel_rod (1038,63) 会误触右上角「星湾」(1032..1088, 11..92)。
    // 仅当右侧工具胶囊区 (960,40,150,220) 帧差 >= 18.0（实测展开 63~131，未展开≈0）或 OCR 识出钓竿时才点击。
    constexpr double kExpandDiffThreshold = 18.0;
    constexpr int kMaxAttempts = 2;
    const Point wheel = ctx.mapper->point("tool_wheel");
    const Rect panel_roi = ctx.mapper->map_roi({Anchor::TopRight, -320.0, 40.0, 150.0, 220.0});
    const Rect bar_roi = ctx.mapper->map_roi({Anchor::TopRight, -400.0, 15.0, 310.0, 630.0});

    Image before_gray = to_gray8(frame.subview(panel_roi));
    detail::emit_info(ctx, "当前未手持钓竿，正在打开右侧工具栏切换「钓竿」……");

    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        if (ctx.should_stop()) return;
        if (attempt > 1) {
            if (auto bc = ctx.frames->capture(); bc.ok()) {
                if (ctx.hud_probe->is_rod_equipped(bc.value.view(), *ctx.mapper)) return;
                before_gray = to_gray8(bc.value.view().subview(panel_roi));
            }
        }
        (void)ctx.touch->click(wheel.x, wheel.y);
        ctx.clock->sleep_s(0.65);
        if (ctx.should_stop()) return;

        auto wc = ctx.frames->capture();
        if (!wc.ok()) {
            detail::emit_warn(ctx, "打开工具栏后截屏失败，放弃点击以防误触「星湾」");
            return;
        }
        const ImageView wv = wc.value.view();
        if (ctx.hud_probe->is_rod_equipped(wv, *ctx.mapper)) {
            return;
        }

        Point rod = ctx.mapper->point("wheel_rod");
        bool ocr_found = false;
        if (ctx.ocr != nullptr) {
            if (auto hit = detail::find_ocr_roi(ctx, wv, bar_roi, {"钓竿", "鱼竿"}); hit.has_value()) {
                rod = hit->box.center();
                ocr_found = true;
            }
        }

        const Image after_gray = to_gray8(wv.subview(panel_roi));
        double diff = 0.0;
        if (!before_gray.empty() && before_gray.width() == after_gray.width() &&
            before_gray.height() == after_gray.height()) {
            diff = mean_absdiff_gray(before_gray.view(), after_gray.view());
        }

        if (ocr_found || diff >= kExpandDiffThreshold) {
            detail::emit_info(ctx, ocr_found
                                       ? "OCR 已识别工具栏「钓竿」，点击切换"
                                       : ("已确认工具栏展开（帧差=" +
                                          std::to_string(static_cast<int>(std::lround(diff))) +
                                          "），点击回退坐标切换「钓竿」"));
            (void)ctx.touch->click(rod.x, rod.y);
            ctx.clock->sleep_s(0.75);
            return;
        }

        detail::emit_warn(ctx, "第 " + std::to_string(attempt) + "/" + std::to_string(kMaxAttempts) +
                                   " 次未确认右侧工具栏展开（帧差=" +
                                   std::to_string(static_cast<int>(std::lround(diff))) +
                                   " < 18，且未识出钓竿），拒绝盲点以防误触「星湾」");
        before_gray = after_gray;
    }
}

bool retract_cast_and_wait(TaskContext& ctx) {
    if (ctx.frames == nullptr || ctx.touch == nullptr || ctx.clock == nullptr || ctx.mapper == nullptr) {
        return false;
    }
    const Point cast_pt = ctx.mapper->point("cast_button");
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) {
            return false;
        }
        (void)ctx.touch->down(0, cast_pt.x, cast_pt.y);
        ctx.clock->sleep_s(0.08);
        (void)ctx.touch->up(0);

        const double deadline = ctx.clock->now_s() + 2.4;
        while (ctx.clock->now_s() < deadline) {
            if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) {
                return false;
            }
            ctx.clock->sleep_s(0.15);
            auto cap = ctx.frames->capture();
            if (cap.ok() && is_idle_hud(ctx, cap.value.view())) {
                return true;
            }
        }
    }
    return false;
}

std::string strip_radiant_markers(std::string_view raw) {
    std::string s(raw);
    static constexpr std::array<std::string_view, 12> kMarkers = {
        "的焕彩个体", "焕彩个体", "（焕彩）", "(焕彩)", "【焕彩】", "[焕彩]",
        "（焕彩", "(焕彩", "【焕彩", "[焕彩", "·焕彩", "•焕彩",
    };
    std::size_t cut = s.size();
    for (std::string_view mk : kMarkers) {
        if (const std::size_t pos = s.find(mk); pos != std::string::npos && pos < cut) {
            cut = pos;
        }
    }
    // 兜底剥离尾部裸「焕彩」（如 "青鱼 焕彩" / "青鱼焕彩"），但绝不触碰「炫彩」。
    if (const std::size_t pos = s.find("焕彩"); pos != std::string::npos && pos < cut) {
        cut = pos;
    }
    s.resize(cut);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    return s;
}

std::optional<std::string> extract_descriptive_dialogue_name(std::string_view core) {
    static constexpr std::array<std::string_view, 7> kCues = {
        "第一次钓到了", "钓到了", "钓上了", "捕获了", "竟然是少见的", "是少见的", "……是",
    };
    std::size_t after_cue = std::string_view::npos;
    for (std::string_view cue : kCues) {
        if (const std::size_t p = core.rfind(cue); p != std::string_view::npos) {
            const std::size_t end = p + cue.size();
            if (after_cue == std::string_view::npos || end > after_cue) {
                after_cue = end;
            }
        }
    }
    if (after_cue == std::string_view::npos || after_cue >= core.size()) {
        return std::nullopt;
    }

    std::string_view tail = core.substr(after_cue);
    static constexpr std::array<std::string_view, 6> kStops = {"。", "！", "？", "!", "?", "\n"};
    std::size_t stop_pos = tail.size();
    for (std::string_view st : kStops) {
        if (const std::size_t p = tail.find(st); p != std::string_view::npos && p < stop_pos) {
            stop_pos = p;
        }
    }
    tail = tail.substr(0, stop_pos);

    // 形容词修饰句（如 "喜欢啃食螺蛳的青鱼" / "神秘的星海荧光鱼"）取最后一个「的」或「是」后的鱼种名。
    std::size_t split_after = 0;
    if (const std::size_t p_de = tail.rfind("的"); p_de != std::string_view::npos) {
        split_after = std::max(split_after, p_de + std::string_view("的").size());
    }
    if (const std::size_t p_shi = tail.rfind("是"); p_shi != std::string_view::npos) {
        split_after = std::max(split_after, p_shi + std::string_view("是").size());
    }
    if (split_after > 0 && split_after < tail.size()) {
        const std::string cand(tail.substr(split_after));
        if (auto name = extract_catch_name({cand}, /*dialogue_only=*/false); name.has_value()) {
            return name;
        }
    }
    const std::string whole(tail);
    return extract_catch_name({whole}, /*dialogue_only=*/false);
}

} // namespace

bool is_radiant_catch_text(const std::vector<std::string>& texts) {
    std::string joined;
    for (const auto& t : texts) {
        joined += t;
    }
    if (joined.empty()) return false;
    // 严格匹配「焕彩」，绝不将鱼种名「薄荷炫彩灯鱼」中的「炫彩」误判为焕彩个体。
    return joined.find("焕彩个体") != std::string::npos ||
           joined.find("焕发了新光彩") != std::string::npos ||
           joined.find("焕彩") != std::string::npos;
}

CatchOcrInfo extract_catch_info(const std::vector<std::string>& texts, bool dialogue_only) {
    CatchOcrInfo info{};
    if (texts.empty()) return info;
    info.is_radiant = is_radiant_catch_text(texts);

    std::vector<std::string> cleaned_lines;
    cleaned_lines.reserve(texts.size());
    std::string joined;
    for (const auto& t : texts) {
        const std::string stripped = strip_radiant_markers(t);
        if (!stripped.empty()) {
            cleaned_lines.push_back(stripped);
            joined += stripped;
        }
    }
    if (cleaned_lines.empty()) {
        return info;
    }

    if (dialogue_only) {
        // 1. 优先保留显式括号渔获名（如「星光鲤」），兼容既有单测与常规句式。
        const bool has_bracket =
            joined.find("「") != std::string::npos || joined.find("『") != std::string::npos ||
            joined.find("【") != std::string::npos || joined.find("《") != std::string::npos;
        if (has_bracket) {
            if (auto bracket = extract_catch_name(cleaned_lines, /*dialogue_only=*/true);
                bracket.has_value() && bracket->find("焕彩") == std::string::npos) {
                info.name = std::move(bracket);
                return info;
            }
        }
        // 2. 形容词修饰句与焕彩句式（如 "钓到了喜欢啃食螺蛳的青鱼的焕彩个体"）优先取尾句鱼种名。
        if (auto tail = extract_descriptive_dialogue_name(joined);
            tail.has_value() && tail->find("焕彩") == std::string::npos) {
            info.name = std::move(tail);
            return info;
        }
        // 3. 回退通用前缀剥离（如 "+1 虹鳟鱼" / "获得 蓝鳍金枪鱼 1条"）。
        if (auto direct = extract_catch_name(cleaned_lines, /*dialogue_only=*/true);
            direct.has_value() && direct->find("焕彩") == std::string::npos) {
            info.name = std::move(direct);
            return info;
        }
        return info;
    }

    if (auto toast_name = extract_catch_name(cleaned_lines, /*dialogue_only=*/false);
        toast_name.has_value() && toast_name->find("焕彩") == std::string::npos) {
        info.name = std::move(toast_name);
    }
    return info;
}

bool is_pre_eat_hud_ready(TaskContext& ctx, const ImageView& frame, bool require_idle_hud) {
    if (frame.empty() || ctx.mapper == nullptr) {
        return false;
    }
    if (is_map_overlay_frame(frame)) {
        return false;
    }
    if (detect_incoming_call_popup(frame, *ctx.mapper).has_value()) {
        return false;
    }
    if (ctx.dialogue != nullptr && ctx.dialogue->detect(frame, *ctx.mapper).has_value()) {
        return false;
    }
    if (DialogueDetector::has_cream_bubble_body(frame, *ctx.mapper)) {
        return false;
    }
    if (require_idle_hud && ctx.hud_probe != nullptr && !ctx.hud_probe->is_idle_hud(frame, *ctx.mapper)) {
        return false;
    }
    if (ctx.bite != nullptr && ctx.bite->detect(frame, *ctx.mapper).has_value()) {
        return false;
    }
    return true;
}

bool retract_if_line_still_active(TaskContext& ctx,
                                  const ImageView& ref_frame,
                                  double settle_s,
                                  Image* out_live_frame) {
    if (ctx.frames == nullptr || ctx.touch == nullptr || ctx.clock == nullptr ||
        ctx.mapper == nullptr || ctx.hud_probe == nullptr || ref_frame.empty()) {
        return false;
    }
    if (ctx.hud_probe->is_idle_hud(ref_frame, *ctx.mapper)) {
        return false;
    }
    if (settle_s > 0.0) {
        ctx.clock->sleep_s(settle_s);
    }
    if (ctx.should_stop()) {
        return false;
    }
    auto live = ctx.frames->capture();
    if (!live.ok()) {
        return false;
    }
    if (out_live_frame != nullptr) {
        *out_live_frame = live.value.clone();
    }
    if (!ctx.hud_probe->is_idle_hud(live.value.view(), *ctx.mapper)) {
        (void)retract_cast_and_wait(ctx);
        if (out_live_frame != nullptr && !ctx.should_stop()) {
            if (auto after = ctx.frames->capture(); after.ok()) {
                *out_live_frame = std::move(after.value);
            }
        }
        return true;
    }
    return false;
}

AutoEatResult run_safe_eat_guarded(TaskContext& ctx,
                                   const AutoEatConfig& cfg,
                                   bool force_attempt,
                                   double pre_eat_timeout_s,
                                   double pre_eat_settle_s,
                                   bool* out_pre_check_blocked) {
    if (out_pre_check_blocked != nullptr) {
        *out_pre_check_blocked = false;
    }
    AutoEatResult res{};
    if (ctx.frames == nullptr || ctx.touch == nullptr || ctx.clock == nullptr ||
        ctx.mapper == nullptr || ctx.food == nullptr) {
        res.outcome = EatOutcome::CaptureFailed;
        res.message = "TaskContext 缺少必要依赖";
        return res;
    }

    const double deadline = ctx.clock->now_s() + std::max(0.0, pre_eat_timeout_s);
    const double poll_step = std::clamp(cfg.poll_interval_s, 0.10, 0.20);
    bool hud_ready = false;

    while (!ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.outcome = EatOutcome::ThermalPaused;
            res.message = "温控暂停，停止补食";
            return res;
        }
        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            res.outcome = EatOutcome::CaptureFailed;
            res.message = cap.error;
            return res;
        }
        const ImageView fv = cap.value.view();
        if (is_pre_eat_hud_ready(ctx, fv, /*require_idle_hud=*/true)) {
            if (pre_eat_settle_s > 0.0) {
                ctx.clock->sleep_s(pre_eat_settle_s);
                if (ctx.should_stop()) {
                    res.outcome = EatOutcome::Stopped;
                    res.message = "已手动停止补食";
                    return res;
                }
                auto rechk = ctx.frames->capture();
                if (!rechk.ok()) {
                    res.outcome = EatOutcome::CaptureFailed;
                    res.message = rechk.error;
                    return res;
                }
                if (is_pre_eat_hud_ready(ctx, rechk.value.view(), /*require_idle_hud=*/true)) {
                    hud_ready = true;
                    break;
                }
            } else {
                hud_ready = true;
                break;
            }
        } else if (dismiss_overeat_confirm(ctx, fv)) {
            res.outcome = EatOutcome::OvereatDismissed;
            res.overeat_cancelled = true;
            res.message = "进食前清理过饱确认弹窗";
            return res;
        }

        const double rem = deadline - ctx.clock->now_s();
        if (rem <= 0.0) {
            break;
        }
        ctx.clock->sleep_s(std::min(poll_step, rem));
    }

    if (ctx.should_stop()) {
        res.outcome = EatOutcome::Stopped;
        res.message = "已手动停止补食";
        return res;
    }
    if (!hud_ready) {
        if (out_pre_check_blocked != nullptr) {
            *out_pre_check_blocked = true;
        }
        res.outcome = EatOutcome::NotNeeded;
        res.message = "进食前等待空闲主界面超时（仍在使用工具或存在界面遮挡），本次跳过补食";
        detail::emit_warn(ctx, res.message);
        return res;
    }
    return run_auto_eat(ctx, cfg, force_attempt);
}

ReelResult run_reel_loop(TaskContext& ctx,
                         const FixedFishingConfig& cfg,
                         IlluminantCache& illum_cache) {
    ReelResult res{};
    if (ctx.frames == nullptr || ctx.touch == nullptr || ctx.clock == nullptr || ctx.mapper == nullptr) {
        res.outcome = ReelOutcome::CaptureFailed;
        return res;
    }

    const Point cast_pt = ctx.mapper->point("cast_button");
    const double start_s = ctx.clock->now_s();
    RedLinePulser pulser(ctx.touch->capability());
    RoundLineLock line_lock(ctx.mapper->roi("red_line"), ctx.mapper->scale());

    bool holding = false;
    auto ensure_hold = [&]() {
        if (!holding) {
            if (ctx.touch->down(0, cast_pt.x, cast_pt.y)) {
                holding = true;
            }
        }
    };
    auto ensure_release = [&]() {
        if (holding || ctx.touch->is_pressed(0)) {
            (void)ctx.touch->up(0);
            holding = false;
        }
    };

    // 咬钩后立即按住起竿。
    ensure_hold();
    int idle_streak = 0;
    double last_reel_metric_t = start_s;
    const int full_red_roi_px = ctx.mapper->roi("red_line").area();

    while (true) {
        const double now_s = ctx.clock->now_s();
        const double elapsed = now_s - start_s;
        if (ctx.should_stop()) {
            ensure_release();
            res.outcome = ReelOutcome::Stopped;
            res.red_events = pulser.red_event_count();
            return res;
        }
        if (detail::poll_thermal_and_check_pause(ctx)) {
            ensure_release();
            res.outcome = ReelOutcome::ThermalPaused;
            res.red_events = pulser.red_event_count();
            return res;
        }
        if (elapsed >= cfg.reel_timeout_s) {
            ensure_release();
            res.outcome = ReelOutcome::Timeout;
            res.red_events = pulser.red_event_count();
            return res;
        }

        // 不变量：进入红线控线态后，每次抓帧期间全程保持松键，避免抓帧耗时导致拉断鱼线。
        if (pulser.should_be_released_for_capture()) {
            ensure_release();
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            ensure_release();
            res.outcome = ReelOutcome::CaptureFailed;
            res.red_events = pulser.red_event_count();
            return res;
        }
        const ImageView fv = cap.value.view();
        const double post_cap_s = ctx.clock->now_s();
        const double post_elapsed = post_cap_s - start_s;

        // 优先级 1：新图鉴/特殊渔获对话气泡。
        if (ctx.dialogue != nullptr && ctx.dialogue->detect(fv, *ctx.mapper).has_value()) {
            ensure_release();
            res.outcome = ReelOutcome::NewCatch;
            res.red_events = pulser.red_event_count();
            res.dialogue_frame = std::move(cap.value);
            return res;
        }

        // 优先级 2：起竿 0.80s 后连续 2 帧恢复空闲 HUD -> 已上鱼。
        if (post_elapsed >= cfg.idle_confirm_min_s && is_idle_hud(ctx, fv)) {
            ++idle_streak;
            if (idle_streak >= 2) {
                ensure_release();
                res.outcome = ReelOutcome::Caught;
                res.red_events = pulser.red_event_count();
                return res;
            }
        } else {
            idle_streak = 0;
        }

        // 优先级 3：起竿保护期 (1.10s) 后启用红线防断线脉冲控线（动态窗口 ±96*s, ±64*s 追踪）。
        if (cfg.gentle_redline && post_elapsed >= cfg.initial_lift_hold_s) {
            const auto& illum = illum_cache.get(fv, post_cap_s);
            const auto pre_lock = line_lock.region();
            const auto red_hit = RedLineDetector::detect(fv, *ctx.mapper, illum, &line_lock);
            const PulseAction act = pulser.update(red_hit.has_value(), post_cap_s);
            const bool emit_event = (act == PulseAction::PulseTapNow) ||
                                    (red_hit.has_value() && !pre_lock.has_value() && line_lock.region().has_value());
            if (emit_event || (post_cap_s - last_reel_metric_t) >= 2.0) {
                last_reel_metric_t = post_cap_s;
                const double fps = ctx.thermal ? ctx.thermal->target_fps(ActivityPhase::Reel)
                                               : ThermalPolicy::kFpsReel;
                const int active_px = pre_lock.has_value() ? pre_lock->area() : full_red_roi_px;
                emit_reel_metric(ctx, line_lock.region().has_value(), active_px, red_hit.has_value(), fps);
            }
            if (act == PulseAction::HoldContinuous) {
                ensure_hold();
            } else if (act == PulseAction::ReleaseAndWait) {
                ensure_release();
            } else if (act == PulseAction::PulseTapNow) {
                ensure_hold();
                ctx.clock->sleep_s(pulser.pulse_duration_s());
                ensure_release();
                pulser.mark_pulse_finished(ctx.clock->now_s());
                ++res.pulse_taps;
            }
        } else {
            ensure_hold();
        }

        const double interval = ctx.thermal ? ctx.thermal->frame_interval_s(ActivityPhase::Reel)
                                            : (1.0 / ThermalPolicy::kFpsReel);
        if (interval > 0.0) {
            ctx.clock->sleep_s(interval);
        }
    }
}

FixedFishingResult run_fixed_fishing(TaskContext& ctx, const FixedFishingConfig& cfg) {
    FixedFishingResult res{};
    if (ctx.frames == nullptr || ctx.touch == nullptr || ctx.clock == nullptr ||
        ctx.mapper == nullptr || ctx.bite == nullptr) {
        res.reason = FishingStopReason::CaptureFailed;
        res.message = "TaskContext 缺少必要依赖";
        return res;
    }

    const int max_casts = std::clamp(cfg.max_casts, 1, 200);
    const int max_loop_steps = max_casts * 2 + 8;
    const Point cast_pt = ctx.mapper->point("cast_button");
    const Point cont_pt = ctx.mapper->point("dialogue_continue");
    IlluminantCache illum_cache(IlluminantCache::kDefaultRefreshIntervalS);
    int consecutive_eat_failures = 0;
    int radiant_catches = 0;
    double last_call_check_t = -1e9;
    detail::emit_info(ctx, "开始定点钓鱼：目标 " + std::to_string(max_casts) + " 竿，自动瞄准=" +
                               std::string(cfg.auto_aim ? "开" : "关") + "，ONNX=" +
                               std::string((cfg.use_onnx && ctx.nn_detect != nullptr) ? "就绪" : "纯视觉") +
                               "，自动补食=" + std::string(cfg.auto_eat ? "开" : "关"));

    auto try_fallback_eat = [&](bool force, const ImageView& ref_frame = {}) -> std::optional<FishingStopReason> {
        if (!cfg.auto_eat || ctx.food == nullptr) {
            return FishingStopReason::OutOfStaminaNoFood;
        }
        if (consecutive_eat_failures >= cfg.max_eat_attempts) {
            return FishingStopReason::EatCircuitBroken;
        }
        ctx.touch->release_all();
        if (!ref_frame.empty()) {
            (void)retract_if_line_still_active(ctx, ref_frame, 0.18);
        }
        AutoEatConfig ecfg{};
        ecfg.max_eat_attempts = cfg.max_eat_attempts;
        bool pre_blocked = false;
        const AutoEatResult er = run_safe_eat_guarded(ctx, ecfg, force, 2.6, 0.12, &pre_blocked);
        res.eat_attempts += er.attempts;
        if (pre_blocked) {
            if (force) {
                ++consecutive_eat_failures;
            }
            return std::nullopt;
        }
        switch (er.outcome) {
        case EatOutcome::AteRestored:
        case EatOutcome::OvereatDismissed:
        case EatOutcome::NotNeeded:
            consecutive_eat_failures = 0;
            return std::nullopt;
        case EatOutcome::NoFoodConfigured:
            return FishingStopReason::OutOfStaminaNoFood;
        case EatOutcome::CircuitBroken:
            ++consecutive_eat_failures;
            return FishingStopReason::EatCircuitBroken;
        case EatOutcome::ThermalPaused:
            return FishingStopReason::ThermalPaused;
        case EatOutcome::Stopped:
            return FishingStopReason::Stopped;
        case EatOutcome::CaptureFailed:
            return FishingStopReason::CaptureFailed;
        }
        return std::nullopt;
    };

    auto record_catch = [&](const ReelResult& rr) {
        ++res.total_catches;
        std::optional<std::string> fish_name;
        bool caught_radiant = false;
        if (rr.outcome == ReelOutcome::NewCatch) {
            ++res.new_catches;
            if (cfg.ocr_catch_name && !rr.dialogue_frame.empty()) {
                const auto dtexts = ocr_texts(ctx, rr.dialogue_frame.view(), ctx.mapper->roi("dialogue_text"));
                const CatchOcrInfo info = extract_catch_info(dtexts, /*dialogue_only=*/true);
                fish_name = info.name;
                caught_radiant = caught_radiant || info.is_radiant;
            }
            // 至多点击 8 次关闭新图鉴气泡，直到空闲 HUD 恢复或对话连续两次消失。
            int clear_cnt = 0;
            for (int k = 0; k < 8; ++k) {
                if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
                (void)ctx.touch->click(cont_pt.x, cont_pt.y);
                ctx.clock->sleep_s(0.45);
                auto c = ctx.frames->capture();
                if (!c.ok()) break;
                if (is_idle_hud(ctx, c.value.view())) {
                    break;
                }
                if (ctx.dialogue == nullptr || !ctx.dialogue->detect(c.value.view(), *ctx.mapper).has_value()) {
                    ++clear_cnt;
                    if (clear_cnt >= 2) break;
                    ctx.clock->sleep_s(0.35);
                } else {
                    clear_cnt = 0;
                }
            }
            if (cfg.ocr_catch_name && !fish_name.has_value()) {
                auto c = ctx.frames->capture();
                if (c.ok()) {
                    const auto ttexts = ocr_texts(ctx, c.value.view(), ctx.mapper->roi("catch_toast"));
                    const CatchOcrInfo info = extract_catch_info(ttexts, /*dialogue_only=*/false);
                    fish_name = info.name;
                    caught_radiant = caught_radiant || info.is_radiant;
                }
            }
        } else {
            ctx.clock->sleep_s(0.25);
            if (cfg.ocr_catch_name) {
                auto c = ctx.frames->capture();
                if (c.ok()) {
                    const auto ttexts = ocr_texts(ctx, c.value.view(), ctx.mapper->roi("catch_toast"));
                    const CatchOcrInfo info = extract_catch_info(ttexts, /*dialogue_only=*/false);
                    fish_name = info.name;
                    caught_radiant = caught_radiant || info.is_radiant;
                }
            }
        }
        if (fish_name.has_value()) {
            res.harvest_counts[*fish_name] += 1;
        }
        if (caught_radiant) {
            ++radiant_catches;
        }
        const std::string tag_new = (rr.outcome == ReelOutcome::NewCatch) ? "（新图鉴！）" : "";
        const std::string tag_rad = caught_radiant ? "【焕彩】" : "";
        const std::string fname = fish_name.value_or("未知渔获");
        detail::emit_ok(ctx, "第 " + std::to_string(res.casts_attempted) + "/" + std::to_string(max_casts) +
                                 " 竿上鱼：" + fname + tag_rad + tag_new + "｜累计上鱼 " +
                                 std::to_string(res.total_catches) +
                                 " / 咬钩超时 " + std::to_string(res.bite_timeouts) +
                                 " / 脱钩超时 " + std::to_string(res.reel_timeouts) +
                                 " / 红线 " + std::to_string(res.red_events) +
                                 " / 补食 " + std::to_string(res.eat_attempts));
    };

    for (int step = 0; step < max_loop_steps && res.casts_attempted < max_casts; ++step) {
        if (ctx.should_stop()) {
            res.reason = FishingStopReason::Stopped;
            break;
        }
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.reason = FishingStopReason::ThermalPaused;
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            res.reason = FishingStopReason::CaptureFailed;
            res.message = cap.error;
            break;
        }
        const ImageView fv = cap.value.view();

        // Pre-cast 0：节流挂断右上角「友邻来电」浮窗，防止遮挡 HUD 与干扰抛竿。
        if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5)) {
            continue;
        }

        // Pre-cast 1：背包满 / 工具损坏直接停机。
        const auto center_texts = ocr_texts(ctx, fv, ctx.mapper->roi("center_toast"));
        if (is_bag_full_texts(center_texts)) {
            res.reason = FishingStopReason::BagFullOrToolBroken;
            res.message = "检测到背包已满或鱼竿耐久/鱼饵不足";
            break;
        }

        // Pre-cast 2：清理残留对话/过饱弹窗。
        if (ctx.dialogue != nullptr) {
            if (const auto dhit = ctx.dialogue->detect(fv, *ctx.mapper); dhit.has_value()) {
                if (dhit->kind == DialogueKind::Choice) {
                    (void)dismiss_overeat_confirm(ctx, fv);
                } else {
                    (void)ctx.touch->click(cont_pt.x, cont_pt.y);
                    ctx.clock->sleep_s(0.5);
                }
                continue;
            }
        }

        // Pre-cast 3：非空闲 HUD 时尝试关闭安全奖励/月卡遮挡弹窗。
        bool idle_now = is_idle_hud(ctx, fv);
        if (!idle_now && detail::dismiss_blocking_overlay_if_safe(ctx, fv)) {
            continue;
        }

        // Pre-cast 4：首次抛竿前确认手持鱼竿。
        if (res.casts_attempted == 0) {
            ensure_rod_equipped(ctx, fv);
        }

        // Pre-cast 5：零饥饿/低体力检查与自动补食。
        bool zero_stamina = false;
        if (ctx.food != nullptr) {
            const FoodStatus fst = ctx.food->inspect(fv, *ctx.mapper);
            zero_stamina = fst.hunger_zero || fst.low_stamina_toast;
            if (zero_stamina) {
                if (const auto stop_r = try_fallback_eat(/*force=*/false); stop_r.has_value()) {
                    res.reason = *stop_r;
                    break;
                }
                continue;
            }
        }

        // Stage 1：抛竿（若已在抛竿等待态且非零体力则直接续接 Stage 2）。
        std::optional<Point> bobber_hint;
        bool cast_confirmed = (!idle_now && !zero_stamina && ctx.hud_probe != nullptr);
        if (!cast_confirmed) {
            bool aimed_released = false;
            const int next_cast = res.casts_attempted + 1;
            if (cfg.auto_aim && ctx.vision != nullptr) {
                const auto shadows = detect_fish_shadows(fv, *ctx.mapper, nullptr, ctx.nn_detect,
                                                         ctx.fish_detector, cfg.use_onnx,
                                                         std::nullopt, cfg.target_quality);
                if (!shadows.empty() && ctx.vision->bobber.has_templates()) {
                    detail::emit_info(ctx, "第 " + std::to_string(next_cast) + "/" + std::to_string(max_casts) +
                                               " 竿：发现 " + std::to_string(shadows.size()) +
                                               " 条鱼影，瞄准 (" + std::to_string(shadows.front().cx) + "," +
                                               std::to_string(shadows.front().cy) + ")……");
                    const auto ar = detail::aim_and_cast_reticle(
                        ctx, {shadows.front().cx, shadows.front().cy},
                        cfg.cast_hold_s, /*timeout_s=*/4.5,
                        /*strict_hit=*/false, /*cancel_down=*/true);
                    if (ctx.should_stop()) {
                        res.reason = FishingStopReason::Stopped;
                        break;
                    }
                    aimed_released = ar.cast_released;
                    if (aimed_released) {
                        if (ar.final_bobber.x > 0 || ar.final_bobber.y > 0) {
                            bobber_hint = ar.final_bobber;
                        }
                        detail::emit_info(ctx, "第 " + std::to_string(next_cast) + " 竿：" +
                                                   std::string(ar.hit_fish ? "浮标锁鱼抛竿" : "瞄准超时直接落竿"));
                    }
                } else {
                    detail::emit_info(ctx, "第 " + std::to_string(next_cast) + "/" + std::to_string(max_casts) +
                                               " 竿：未发现目标鱼影，默认方向直抛");
                }
            } else {
                detail::emit_info(ctx, "第 " + std::to_string(next_cast) + "/" + std::to_string(max_casts) +
                                           " 竿：正在蓄力抛竿……");
            }
            if (!aimed_released) {
                (void)ctx.touch->down(0, cast_pt.x, cast_pt.y);
                ctx.clock->sleep_s(cfg.cast_hold_s);
                (void)ctx.touch->up(0);
            }

            const double confirm_deadline = ctx.clock->now_s() + cfg.cast_confirm_timeout_s;
            bool need_retry_loop = false;
            bool should_abort = false;
            while (ctx.clock->now_s() <= confirm_deadline) {
                if (ctx.should_stop()) {
                    res.reason = FishingStopReason::Stopped;
                    should_abort = true;
                    break;
                }
                ctx.clock->sleep_s(cfg.cast_confirm_poll_s);
                auto c = ctx.frames->capture();
                if (!c.ok()) {
                    res.reason = FishingStopReason::CaptureFailed;
                    res.message = c.error;
                    should_abort = true;
                    break;
                }
                const auto ttexts = ocr_texts(ctx, c.value.view(), ctx.mapper->roi("center_toast"));
                if (is_bag_full_texts(ttexts)) {
                    res.reason = FishingStopReason::BagFullOrToolBroken;
                    should_abort = true;
                    break;
                }
                if (is_reject_cast_texts(ttexts)) {
                    res.reason = FishingStopReason::RejectCastSpot;
                    res.message = "当前位置无法钓鱼，已停机";
                    should_abort = true;
                    break;
                }
                if (is_no_stamina_texts(ttexts)) {
                    if (const auto stop_r = try_fallback_eat(/*force=*/true, c.value.view()); stop_r.has_value()) {
                        res.reason = *stop_r;
                        should_abort = true;
                    } else {
                        need_retry_loop = true;
                    }
                    break;
                }
                if (ctx.hud_probe == nullptr || !is_idle_hud(ctx, c.value.view())) {
                    cast_confirmed = true;
                    break;
                }
            }
            if (should_abort) {
                break;
            }
            if (need_retry_loop) {
                continue;
            }
            if (!cast_confirmed) {
                ++res.cancelled_casts;
                detail::emit_warn(ctx, "抛竿未确认生效（已取消/未离手，累计 " +
                                           std::to_string(res.cancelled_casts) + " 次），检查体力后重试");
                auto after = ctx.frames->capture();
                if (after.ok() && ctx.food != nullptr) {
                    const auto fst = ctx.food->inspect(after.value.view(), *ctx.mapper);
                    if (fst.hunger_zero || fst.low_stamina_toast) {
                        if (const auto stop_r = try_fallback_eat(/*force=*/true, after.value.view()); stop_r.has_value()) {
                            res.reason = *stop_r;
                            break;
                        }
                    }
                }
                continue;
            }
        }

        ++res.casts_attempted;

        // Stage 2：等咬钩（18 FPS 超快 HSV 门控 + 尖峰即时精搜 + 每 6 帧 ~3 Hz 安全兜底精搜）。
        constexpr int kSafetyRefineStride = 6;
        const double wait_start = ctx.clock->now_s();
        double last_wait_metric_t = wait_start;
        int wait_frame_idx = 0;
        int idle_reappear_streak = 0;
        bool got_bite = false;
        bool got_early_dialogue = false;
        bool cast_cancelled = false;
        Image early_dialogue_frame;
        bool fatal_stop = false;

        while ((ctx.clock->now_s() - wait_start) < cfg.bite_timeout_s) {
            if (ctx.should_stop()) {
                res.reason = FishingStopReason::Stopped;
                fatal_stop = true;
                break;
            }
            if (detail::poll_thermal_and_check_pause(ctx)) {
                res.reason = FishingStopReason::ThermalPaused;
                fatal_stop = true;
                break;
            }
            auto c = ctx.frames->capture();
            if (!c.ok()) {
                res.reason = FishingStopReason::CaptureFailed;
                res.message = c.error;
                fatal_stop = true;
                break;
            }
            const ImageView wv = c.value.view();
            const BiteGateResult gate = BiteDetector::evaluate_bite_gate(wv, *ctx.mapper, bobber_hint);
            const bool safety_refine = ((wait_frame_idx % kSafetyRefineStride) == 0);
            ++wait_frame_idx;

            std::optional<BiteHit> bite_hit;
            if (gate.triggered || safety_refine) {
                bite_hit = ctx.bite->detect(wv, *ctx.mapper);
            }
            const bool bite_by_icon = bite_hit.has_value();
            const bool bite_by_ring = !bite_by_icon && gate.ring_confirmed && !is_idle_hud(ctx, wv);
            const double cur_fps = ctx.thermal ? ctx.thermal->target_fps(ActivityPhase::WaitBite)
                                               : ThermalPolicy::kFpsWaitBite;
            const double now_wait_t = ctx.clock->now_s();
            if (bite_by_icon || bite_by_ring) {
                emit_wait_bite_metric(ctx,
                                      gate.elapsed_ms,
                                      std::max(gate.gold_ring_ratio, gate.bobber_gold_ratio),
                                      bite_hit ? bite_hit->cc_score : 0.0,
                                      cur_fps,
                                      gate.triggered,
                                      safety_refine);
                got_bite = true;
                if (bite_by_ring) {
                    detail::emit_info(ctx, "第 " + std::to_string(res.casts_attempted) +
                                               " 竿由主按钮外圈金环兜底命中咬钩");
                }
                break;
            }
            if ((now_wait_t - last_wait_metric_t) >= 2.0) {
                last_wait_metric_t = now_wait_t;
                emit_wait_bite_metric(ctx,
                                      gate.elapsed_ms,
                                      std::max(gate.gold_ring_ratio, gate.bobber_gold_ratio),
                                      0.0,
                                      cur_fps,
                                      gate.triggered,
                                      safety_refine);
            }
            if (ctx.dialogue != nullptr && ctx.dialogue->detect(wv, *ctx.mapper).has_value()) {
                got_early_dialogue = true;
                early_dialogue_frame = std::move(c.value);
                break;
            }
            (void)detail::dismiss_incoming_call_if_present(ctx, wv, last_call_check_t, 1.5);
            if ((ctx.clock->now_s() - wait_start) >= cfg.bite_cancel_grace_s && is_idle_hud(ctx, wv)) {
                ++idle_reappear_streak;
                if (idle_reappear_streak >= 3) {
                    cast_cancelled = true;
                    break;
                }
            } else {
                idle_reappear_streak = 0;
            }

            const double poll_s = ctx.thermal ? ctx.thermal->frame_interval_s(ActivityPhase::WaitBite)
                                              : (1.0 / ThermalPolicy::kFpsWaitBite);
            ctx.clock->sleep_s(std::max(0.02, poll_s));
        }

        if (fatal_stop) {
            break;
        }
        if (cast_cancelled) {
            ++res.cancelled_casts;
            detail::emit_warn(ctx, "第 " + std::to_string(res.casts_attempted) +
                                       " 竿提前回到空闲态（累计取消 " + std::to_string(res.cancelled_casts) + " 次）");
            auto c = ctx.frames->capture();
            if (c.ok() && ctx.food != nullptr) {
                const auto fst = ctx.food->inspect(c.value.view(), *ctx.mapper);
                if (fst.hunger_zero || fst.low_stamina_toast) {
                    if (const auto stop_r = try_fallback_eat(/*force=*/true, c.value.view()); stop_r.has_value()) {
                        res.reason = *stop_r;
                        break;
                    }
                }
            }
            continue;
        }
        if (got_early_dialogue) {
            ReelResult rr{};
            rr.outcome = ReelOutcome::NewCatch;
            rr.dialogue_frame = std::move(early_dialogue_frame);
            record_catch(rr);
            consecutive_eat_failures = 0;
            continue;
        }
        if (!got_bite) {
            ++res.bite_timeouts;
            detail::emit_warn(ctx, "第 " + std::to_string(res.casts_attempted) +
                                       " 竿等待咬钩超时，收竿重试（累计咬钩超时 " +
                                       std::to_string(res.bite_timeouts) + " 次）");
            (void)retract_cast_and_wait(ctx);
            continue;
        }

        // Stage 3：收竿与红线控线。
        detail::emit_info(ctx, "第 " + std::to_string(res.casts_attempted) + " 竿检测到咬钩，开始收线控线……");
        ReelResult rr = run_reel_loop(ctx, cfg, illum_cache);
        res.red_events += rr.red_events;
        res.pulse_taps += rr.pulse_taps;
        if (rr.outcome == ReelOutcome::Stopped) {
            res.reason = FishingStopReason::Stopped;
            break;
        }
        if (rr.outcome == ReelOutcome::ThermalPaused) {
            res.reason = FishingStopReason::ThermalPaused;
            break;
        }
        if (rr.outcome == ReelOutcome::CaptureFailed) {
            res.reason = FishingStopReason::CaptureFailed;
            res.message = "收线过程中截屏失败";
            break;
        }
        if (rr.outcome == ReelOutcome::Timeout) {
            ++res.reel_timeouts;
            detail::emit_warn(ctx, "第 " + std::to_string(res.casts_attempted) +
                                       " 竿收线超时脱钩（累计脱钩 " + std::to_string(res.reel_timeouts) +
                                       " 次，成功 " + std::to_string(res.total_catches) + " 条）");
            continue;
        }

        // Stage 4：新图鉴关闭与渔获名统计。
        record_catch(rr);
        consecutive_eat_failures = 0;
    }

    if (res.reason == FishingStopReason::CompletedMaxCasts && res.casts_attempted < max_casts) {
        res.reason = FishingStopReason::LoopLimitReached;
    }
    ctx.touch->release_all();
    res.summary = format_harvest_summary(res.harvest_counts, res.total_catches);
    if (radiant_catches > 0) {
        if (!res.summary.empty()) res.summary += "｜";
        res.summary += "【焕彩】×" + std::to_string(radiant_catches);
    }
    if (res.message.empty()) {
        res.message = detail::fishing_stop_reason_cn(res.reason);
    }
    return res;
}

} // namespace petit
