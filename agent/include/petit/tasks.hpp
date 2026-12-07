#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/bite_detector.hpp"
#include "petit/coord_mapper.hpp"
#include "petit/dialogue_detector.hpp"
#include "petit/food_vision.hpp"
#include "petit/illuminant.hpp"
#include "petit/image.hpp"
#include "petit/redline_detector.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/thermal_policy.hpp"
#include "petit/touch_guard.hpp"
#include "petit/types.hpp"

namespace petit {

// 纯接口解耦：便于生产环境对接 MaaAgentServer，离线单元测试注入确定性 Mock。
class IFrameSource {
public:
    virtual ~IFrameSource() = default;
    virtual Result<Image> capture() = 0;
};

class IOcrProvider {
public:
    virtual ~IOcrProvider() = default;
    virtual std::vector<OcrHit> recognize(const ImageView& frame, const Rect& roi) = 0;
};

class IClock {
public:
    virtual ~IClock() = default;
    virtual double now_s() const = 0;
    virtual void sleep_s(double seconds) = 0;
};

class IInputTextProvider {
public:
    virtual ~IInputTextProvider() = default;
    virtual bool input_text(std::string_view text) = 0;
};

class IAppLauncher {
public:
    virtual ~IAppLauncher() = default;
    virtual bool start_app(std::string_view package_or_intent) = 0;
};

class INeuralDetectProvider;
class FishDetector;
struct VisionBundle;

// 可选 HUD 状态探针：移动端严禁使用 PC `tool_tab.png`，
// 默认由 `rod_action_icon.png` (CC >= 0.62) 判定持竿/空闲 HUD，单测亦可注入自定义探针。
class IHudProbe {
public:
    virtual ~IHudProbe() = default;
    virtual bool is_idle_hud(const ImageView& frame, const CoordMapper& mapper) = 0;
    virtual bool is_rod_equipped(const ImageView& frame, const CoordMapper& mapper) = 0;
};

class TemplateHudProbe : public IHudProbe {
public:
    static constexpr double kRodCcThreshold = 0.62;

    Result<bool> load_from_resolver(const ResourceResolver& resolver);
    void set_rod_action_template(const Image& img);
    bool has_rod_template() const { return !rod_gray_.empty(); }

    double rod_match_score(const ImageView& frame, const CoordMapper& mapper) const;
    bool is_idle_hud(const ImageView& frame, const CoordMapper& mapper) override;
    bool is_rod_equipped(const ImageView& frame, const CoordMapper& mapper) override;

private:
    Image rod_gray_;
};

struct TaskContext {
    IFrameSource* frames = nullptr;
    TouchGuard* touch = nullptr;
    IOcrProvider* ocr = nullptr;
    IClock* clock = nullptr;
    CoordMapper* mapper = nullptr;
    ThermalPolicy* thermal = nullptr;
    BiteDetector* bite = nullptr;
    FoodVision* food = nullptr;
    DialogueDetector* dialogue = nullptr;
    IHudProbe* hud_probe = nullptr;
    // v0.2 可选扩展依赖（默认 nullptr，保持既有单测零破坏）。
    IInputTextProvider* text_input = nullptr;
    IAppLauncher* app_launcher = nullptr;
    INeuralDetectProvider* nn_detect = nullptr;
    const FishDetector* fish_detector = nullptr;
    const ResourceResolver* resolver = nullptr;
    VisionBundle* vision = nullptr;
    std::filesystem::path debug_root;
    std::function<void()> request_task_stop;
    std::function<bool()> is_stopping;
    std::function<void(std::string_view)> log;

    bool should_stop() const;
    void emit_log(std::string_view msg) const;
    void post_stop() const {
        if (request_task_stop) {
            request_task_stop();
        }
    }
};

// 渔获名提取与统计汇总（对齐 MaaPetit fishing_vision.py:87-124，UTF-8 安全）。
std::optional<std::string> extract_catch_name(const std::vector<std::string>& texts,
                                              bool dialogue_only = false);
std::string format_harvest_summary(const std::map<std::string, int>& counts, int total_catches);

// ---- PetitAutoEat ----

struct AutoEatConfig {
    int max_eat_attempts = kMaxEatAttempts; // 裁剪到 [1, 5]
    double settle_timeout_s = kEatSettleTimeoutS;
    double poll_interval_s = kEatPollIntervalS;
    double overeat_cooldown_s = kOvereatToastCooldownS;

    static AutoEatConfig from_json(std::string_view json_text);
};

enum class EatOutcome {
    NotNeeded,
    AteRestored,
    OvereatDismissed,
    NoFoodConfigured,
    CircuitBroken, // 达到 max_eat_attempts 仍未恢复
    ThermalPaused,
    Stopped,
    CaptureFailed,
};

struct AutoEatResult {
    EatOutcome outcome = EatOutcome::NotNeeded;
    int attempts = 0;
    bool overeat_cancelled = false;
    std::string message;
};

bool dismiss_overeat_confirm(TaskContext& ctx, const ImageView& initial_frame = {});
AutoEatResult run_auto_eat(TaskContext& ctx, const AutoEatConfig& cfg, bool force_attempt = false);

// ---- PetitAutoDialogue ----

struct AutoDialogueConfig {
    bool pause_on_choice = true;
    bool tap_while_typing = true;
    int max_steps = 400;
    double step_delay_s = 0.45;
    double clear_confirm_delay_s = 0.35;
    int clear_confirm_frames = 2;

    static AutoDialogueConfig from_json(std::string_view json_text);
};

enum class DialogueStopReason {
    Completed,
    PausedOnChoice,
    WaitingDotsLimit,
    MaxStepsReached,
    ThermalPaused,
    Stopped,
    CaptureFailed,
};

struct AutoDialogueResult {
    DialogueStopReason reason = DialogueStopReason::Completed;
    int taps = 0;
    int waiting_dots_polls = 0;
    std::string message;
};

AutoDialogueResult run_auto_dialogue(TaskContext& ctx, const AutoDialogueConfig& cfg);

// ---- PetitFixedFishing ----

struct FixedFishingConfig {
    int max_casts = 20;           // [1, 200]
    double cast_hold_s = 0.35;    // [0.08, 1.5]
    double bite_timeout_s = 18.0; // [8.0, 40.0]
    double reel_timeout_s = 45.0; // [15.0, 60.0]
    bool auto_eat = true;
    bool ocr_catch_name = true;
    bool gentle_redline = true;
    bool auto_aim = false;            // 兼容 v0.1 单测直抛默认；from_json 按 #19 默认 true
    std::string target_quality = "all";
    bool use_onnx = true;
    int max_eat_attempts = kMaxEatAttempts;
    double initial_lift_hold_s = 1.10;
    double idle_confirm_min_s = 0.80;
    double cast_confirm_timeout_s = 2.2;
    double cast_confirm_poll_s = 0.12;
    double bite_cancel_grace_s = 1.8;

    static FixedFishingConfig from_json(std::string_view json_text);
};

enum class FishingStopReason {
    CompletedMaxCasts,
    BagFullOrToolBroken,
    RejectCastSpot,
    OutOfStaminaNoFood,
    EatCircuitBroken,
    ThermalPaused,
    Stopped,
    LoopLimitReached,
    CaptureFailed,
};

enum class ReelOutcome {
    Caught,
    NewCatch,
    Timeout,
    ThermalPaused,
    Stopped,
    CaptureFailed,
};

struct ReelResult {
    ReelOutcome outcome = ReelOutcome::Timeout;
    int red_events = 0;
    int pulse_taps = 0;
    Image dialogue_frame;
};

struct FixedFishingResult {
    FishingStopReason reason = FishingStopReason::CompletedMaxCasts;
    int casts_attempted = 0;
    int total_catches = 0;
    int new_catches = 0;
    int bite_timeouts = 0;
    int reel_timeouts = 0;
    int cancelled_casts = 0;
    int eat_attempts = 0;
    int red_events = 0;
    int pulse_taps = 0;
    std::map<std::string, int> harvest_counts;
    std::string summary;
    std::string message;
};

ReelResult run_reel_loop(TaskContext& ctx,
                         const FixedFishingConfig& cfg,
                         IlluminantCache& illum_cache);

FixedFishingResult run_fixed_fishing(TaskContext& ctx, const FixedFishingConfig& cfg);

} // namespace petit
