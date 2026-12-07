#pragma once

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/food_vision.hpp"
#include "petit/tasks.hpp"

namespace petit::detail {

inline void emit_info(TaskContext& ctx, std::string_view msg) {
    ctx.emit_log(msg);
}

inline void emit_ok(TaskContext& ctx, std::string_view msg) {
    ctx.emit_log(std::string("[ok] ") + std::string(msg));
}

inline void emit_warn(TaskContext& ctx, std::string_view msg) {
    ctx.emit_log(std::string("[warn] ") + std::string(msg));
}

inline void emit_err(TaskContext& ctx, std::string_view msg) {
    ctx.emit_log(std::string("[err] ") + std::string(msg));
}

inline const char* fishing_stop_reason_cn(FishingStopReason reason) {
    switch (reason) {
    case FishingStopReason::CompletedMaxCasts: return "已达目标次数";
    case FishingStopReason::Stopped: return "已手动停止";
    case FishingStopReason::ThermalPaused: return "温控暂停";
    case FishingStopReason::BagFullOrToolBroken: return "背包已满或工具损坏";
    case FishingStopReason::OutOfStaminaNoFood: return "体力耗尽且无食物";
    case FishingStopReason::EatCircuitBroken: return "补食失败触发熔断";
    case FishingStopReason::RejectCastSpot: return "当前位置无法钓鱼";
    case FishingStopReason::CaptureFailed: return "截屏失败";
    case FishingStopReason::LoopLimitReached: return "达到安全循环上限";
    default: return "已结束";
    }
}

inline const char* eat_outcome_cn(EatOutcome outcome) {
    switch (outcome) {
    case EatOutcome::AteRestored: return "已补食恢复";
    case EatOutcome::NotNeeded: return "体力充足无需补食";
    case EatOutcome::OvereatDismissed: return "过饱弹窗已取消";
    case EatOutcome::NoFoodConfigured: return "快捷食物槽为空";
    case EatOutcome::CircuitBroken: return "连续补食未恢复触发熔断";
    case EatOutcome::ThermalPaused: return "温控暂停";
    case EatOutcome::Stopped: return "已手动停止";
    case EatOutcome::CaptureFailed: return "截屏失败";
    default: return "已结束";
    }
}

inline const char* dialogue_stop_reason_cn(DialogueStopReason reason) {
    switch (reason) {
    case DialogueStopReason::Completed: return "对话已结束";
    case DialogueStopReason::PausedOnChoice: return "遇到选项胶囊已暂停";
    case DialogueStopReason::MaxStepsReached: return "达到最大推进步数";
    case DialogueStopReason::ThermalPaused: return "温控暂停";
    case DialogueStopReason::Stopped: return "已手动停止";
    case DialogueStopReason::CaptureFailed: return "截屏失败";
    default: return "已结束";
    }
}

inline std::string join_codes_preview(const std::vector<std::string>& items, std::size_t max_show = 6) {
    if (items.empty()) return {};
    std::string out;
    const std::size_t n = std::min(items.size(), max_show);
    for (std::size_t i = 0; i < n; ++i) {
        if (i > 0) out += ", ";
        out += items[i];
    }
    if (items.size() > max_show) {
        out += " 等共" + std::to_string(items.size()) + "个";
    }
    return out;
}

inline bool poll_thermal_and_check_pause(TaskContext& ctx) {
    if (ctx.thermal == nullptr || ctx.clock == nullptr) {
        return false;
    }
    std::string err;
    (void)ctx.thermal->poll_if_due(ctx.clock->now_s(), &err);
    if (!err.empty()) {
        ctx.emit_log("[thermal] " + err);
    }
    return ctx.thermal->should_pause();
}

inline std::vector<OcrHit> ocr_roi(TaskContext& ctx, const ImageView& frame, const Rect& roi) {
    if (ctx.ocr == nullptr || frame.empty() || roi.empty()) {
        return {};
    }
    return ctx.ocr->recognize(frame, roi.clamped(frame.width(), frame.height()));
}

inline std::optional<OcrHit> find_ocr_any(const std::vector<OcrHit>& hits,
                                          std::initializer_list<std::string_view> keywords,
                                          bool exact = false) {
    for (const auto kw : keywords) {
        for (const auto& h : hits) {
            if (exact ? (h.text == kw) : (h.text.find(kw) != std::string::npos)) {
                return h;
            }
        }
    }
    return std::nullopt;
}

inline std::optional<OcrHit> find_ocr_roi(TaskContext& ctx,
                                          const ImageView& frame,
                                          const Rect& roi,
                                          std::initializer_list<std::string_view> keywords,
                                          bool exact = false) {
    return find_ocr_any(ocr_roi(ctx, frame, roi), keywords, exact);
}

inline Rect map_720(const CoordMapper& mapper, double x, double y, double w, double h) {
    return mapper.map_roi({Anchor::TopLeft, x, y, w, h});
}

inline Point map_pt_720(const CoordMapper& mapper, double x, double y) {
    return mapper.map_point({Anchor::TopLeft, x, y});
}

inline void click_hit_or(TaskContext& ctx, const std::optional<OcrHit>& hit, const Point& fallback) {
    if (!ctx.touch) return;
    const Point pt = (hit.has_value() && !hit->box.empty()) ? hit->box.center() : fallback;
    (void)ctx.touch->click(pt.x, pt.y);
}

// 手机端赶海钳/捕虫网瞬点 (1136,546) 无法触发挥夹，需长按 ~0.42s 潜行蓄力再松手捕获；
// 保持期间分段轮询 should_stop()，退出前始终保证释放 up(0)。
inline bool hold_click_action(TaskContext& ctx, const Point& pt, double hold_s = 0.42) {
    if (!ctx.touch || !ctx.clock) return false;
    if (!ctx.touch->down(0, pt.x, pt.y)) return false;
    const double dur = std::clamp(hold_s, 0.05, 1.5);
    const double deadline = ctx.clock->now_s() + dur;
    while (!ctx.should_stop()) {
        const double rem = deadline - ctx.clock->now_s();
        if (rem <= 1e-4) break;
        ctx.clock->sleep_s(std::min(0.05, rem));
    }
    return ctx.touch->up(0);
}

inline bool is_main_world_hud(TaskContext& ctx, const ImageView& frame) {
    if (!ctx.mapper || frame.empty()) return false;
    if (ctx.hud_probe && ctx.hud_probe->is_idle_hud(frame, *ctx.mapper)) {
        return true;
    }
    const auto tr = ocr_roi(ctx, frame, ctx.mapper->roi("top_right_hud"));
    if (find_ocr_any(tr, {"活动中心", "星海唤舟", "星湾", "络米足迹", "背包", "街市导览"}).has_value()) {
        return true;
    }
    const auto apps = ocr_roi(ctx, frame, ctx.mapper->roi("phone_apps"));
    if (find_ocr_any(apps, {"奇物商城", "星海唤舟", "络米足迹", "万象收藏", "星订单", "小栖地"}).has_value()) {
        return true;
    }
    return false;
}

inline bool is_phone_menu_open(TaskContext& ctx, const ImageView& frame) {
    if (!ctx.mapper || frame.empty()) return false;
    if (ctx.vision) {
        if (ctx.vision->claim.find_phone_mail(frame, *ctx.mapper, 0.78).has_value() ||
            ctx.vision->claim.find_phone_settings(frame, *ctx.mapper, 0.78).has_value()) {
            return true;
        }
    }
    const auto apps = ocr_roi(ctx, frame, ctx.mapper->roi("phone_apps"));
    return find_ocr_any(
               apps,
               {"奇物商城", "星海唤舟", "络米足迹", "万象收藏", "星订单", "小栖地", "活动中心", "备忘录", "穿搭", "友呼"},
               /*exact=*/true)
        .has_value();
}

inline bool open_phone_menu(TaskContext& ctx) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (ctx.should_stop()) return false;
        auto cap = ctx.frames->capture();
        if (!cap.ok()) return false;
        if (is_phone_menu_open(ctx, cap.value.view())) return true;
        const Point btn = ctx.mapper->point("phone_button");
        (void)ctx.touch->click(btn.x, btn.y);
        // 手机端 30 FPS 手机滑入动画约 0.8~1.3s，轮询等待避免在过渡帧重复点击误触。
        for (int poll = 0; poll < 6; ++poll) {
            if (ctx.should_stop()) return false;
            ctx.clock->sleep_s(0.30);
            auto pc = ctx.frames->capture();
            if (pc.ok() && is_phone_menu_open(ctx, pc.value.view())) return true;
        }
    }
    return false;
}

inline bool close_phone_menu(TaskContext& ctx) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return false;
    const Point close_pt = map_pt_720(*ctx.mapper, 80.0, 69.0);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (ctx.should_stop()) return false;
        auto cap = ctx.frames->capture();
        if (!cap.ok()) return false;
        if (!is_phone_menu_open(ctx, cap.value.view())) return true;
        (void)ctx.touch->click(close_pt.x, close_pt.y);
        for (int poll = 0; poll < 4; ++poll) {
            if (ctx.should_stop()) return false;
            ctx.clock->sleep_s(0.30);
            auto pc = ctx.frames->capture();
            if (pc.ok() && !is_phone_menu_open(ctx, pc.value.view())) return true;
        }
    }
    return false;
}

inline int dismiss_reward_popup(TaskContext& ctx, int max_taps = 4) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return 0;
    int dismissed = 0;
    const Point pt = ctx.mapper->point("reward_dismiss");
    for (int i = 0; i < max_taps; ++i) {
        if (ctx.should_stop()) break;
        auto cap = ctx.frames->capture();
        if (!cap.ok()) break;
        const auto p_hits = ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("reward_prompt"));
        const auto t_hits = ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("reward_title"));
        if (!ClaimVision::is_reward_popup_prompt(p_hits) && !ClaimVision::is_reward_popup_title(t_hits)) {
            break;
        }
        (void)ctx.touch->click(pt.x, pt.y);
        ++dismissed;
        ctx.clock->sleep_s(0.45);
    }
    return dismissed;
}

inline bool is_monthly_card_overlay_texts(const std::vector<std::string>& texts) {
    // 仅匹配完整福利标题或明确领取提示词，拒绝裸 "种星月卡" 推广页误触发。
    static const std::vector<std::string_view> kMonthlyKeywords = {
        "种星月卡每日福利", "点击任意处领取奖励",
        "点击任意位置领取奖励", "点击任意处领取", "点击屏幕领取",
    };
    return contains_any_keyword(texts, kMonthlyKeywords);
}

// 关闭安全领奖/月卡遮挡弹窗（命中付费/续费/充值/消耗/前往/退出关键词时严禁自动点击）。
inline bool dismiss_blocking_overlay_if_safe(TaskContext& ctx,
                                             const ImageView& frame,
                                             std::string* out_kind = nullptr) {
    if (!ctx.ocr || !ctx.mapper || !ctx.touch || !ctx.clock || frame.empty()) {
        return false;
    }
    auto collect_texts = [&](const Rect& roi) {
        std::vector<std::string> texts;
        const auto hits = ocr_roi(ctx, frame, roi);
        texts.reserve(hits.size());
        for (const auto& h : hits) {
            if (!h.text.empty()) {
                texts.push_back(h.text);
            }
        }
        return texts;
    };
    const auto prompt_texts = collect_texts(ctx.mapper->roi("blocking_prompt"));
    const auto modal_texts = collect_texts(ctx.mapper->roi("blocking_modal"));
    std::vector<std::string> combined = prompt_texts;
    combined.insert(combined.end(), modal_texts.begin(), modal_texts.end());

    if (contains_any_keyword(combined, blocking_overlay_forbid_keywords())) {
        return false;
    }
    const bool has_prompt = contains_any_keyword(prompt_texts, blocking_overlay_prompt_keywords());
    const bool has_title = contains_any_keyword(modal_texts, blocking_overlay_title_keywords());
    if (!has_prompt && !has_title) {
        return false;
    }

    const bool is_monthly = is_monthly_card_overlay_texts(combined);
    if (out_kind != nullptr) {
        *out_kind = is_monthly ? "monthly_card" : "reward_overlay";
    } else {
        emit_info(ctx, is_monthly
                           ? "检测到「种星月卡每日福利」安全领奖弹窗，已点击任意处领取"
                           : "检测到安全奖励遮挡弹窗，已点击继续关闭");
    }
    const Point pt = ctx.mapper->point("blocking_dismiss");
    (void)ctx.touch->click(pt.x, pt.y);
    ctx.clock->sleep_s(0.45);
    return true;
}

// 按 interval_s 节流检测右上角「友邻来电」胶囊并自动点击红色挂断钮。
// 多指后端在左手摇杆按住 contact 0 时走 contact 2 并发点击，避免中断移动。
inline bool dismiss_incoming_call_if_present(TaskContext& ctx,
                                             const ImageView& frame,
                                             double& last_check_t,
                                             double interval_s = 1.5) {
    if (!ctx.mapper || !ctx.touch || !ctx.clock || frame.empty()) {
        return false;
    }
    const double now = ctx.clock->now_s();
    if ((now - last_check_t) < interval_s) {
        return false;
    }
    last_check_t = now;
    const auto hit = detect_incoming_call_popup(frame, *ctx.mapper);
    if (!hit.has_value()) {
        return false;
    }
    const int contact = (ctx.touch->is_pressed(0) && ctx.touch->capability().max_contacts > 2) ? 2 : 0;
    if (!ctx.touch->click(hit->hangup.x, hit->hangup.y, contact)) {
        return false;
    }
    emit_info(ctx, "检测到右上角「友邻来电」浮窗，已自动点击红钮挂断 (" +
                       std::to_string(hit->hangup.x) + "," + std::to_string(hit->hangup.y) + ")");
    ctx.clock->sleep_s(0.25);
    return true;
}

inline void click_close_x_or_fallback(TaskContext& ctx, const ImageView& frame, double thr = 0.78) {
    if (!ctx.touch || !ctx.mapper) return;
    if (ctx.vision) {
        if (const auto pt = ctx.vision->claim.find_close_x(frame, *ctx.mapper, thr); pt.has_value()) {
            (void)ctx.touch->click(pt->x, pt->y);
            return;
        }
    }
    const Point fb = ctx.mapper->point("close_button");
    (void)ctx.touch->click(fb.x, fb.y);
}

// 闭环浮标瞄准抛竿（供定点/海岸/河流/街市钓鱼复用）。
struct AimCastResult {
    bool cast_released = false;
    bool hit_fish = false;
    bool clamped = false;
    bool cancelled = false;
    bool competitor_aborted = false;
    Point final_bobber{};
};

bool two_frame_competitor_check(TaskContext& ctx,
                                const ImageView& frame1,
                                const ImageView& canal_small,
                                double interval_s,
                                std::optional<Point> self_bobber = std::nullopt);

AimCastResult aim_and_cast_reticle(TaskContext& ctx,
                                   Point target_xy,
                                   double fallback_hold_s,
                                   double timeout_s,
                                   bool strict_hit,
                                   bool cancel_down,
                                   OceanSide coast_side = OceanSide::None,
                                   bool guard_competitor = false,
                                   const ImageView& canal_mask_small = {});

} // namespace petit::detail
