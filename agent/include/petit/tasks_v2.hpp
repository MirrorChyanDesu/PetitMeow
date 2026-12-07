#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/tasks.hpp"
#include "petit/water_vision.hpp"

namespace petit {

namespace nav {
class NavSession;
} // namespace nav

// ---- 1. PetitStartGame（完整进服状态机：连续 2 帧主世界 HUD 才返回成功） ----
struct StartGameConfig {
    std::string package = "com.miHoYo.Planet";
    double timeout_s = 300.0;      // [60, 900]
    bool auto_relaunch = true;
    int hud_confirm_frames = 2;    // 连续确认帧数，默认 2
    double poll_interval_s = 1.0;

    static StartGameConfig from_json(std::string_view json_text);
};

enum class StartGameStage {
    WaitingLaunch,
    TitleStart,
    TitleEnter,
    HotUpdate,
    RestartDialog,
    ManualLoginGuard,
    PostEntryPopup,
    ReadyHud,
    TimedOut,
    Stopped,
    CaptureFailed,
};

const char* start_game_stage_to_string(StartGameStage stage);

struct StartGameResult {
    bool success = false;
    StartGameStage last_stage = StartGameStage::WaitingLaunch;
    int start_clicks = 0;
    int enter_clicks = 0;
    int update_confirms = 0;
    int restart_confirms = 0;
    int relaunches = 0;
    int popups_dismissed = 0;
    bool login_guard_triggered = false;
    bool stop_requested = false;
    double elapsed_s = 0.0;
    std::string message;
};

StartGameResult run_start_game(TaskContext& ctx, const StartGameConfig& cfg);

// ---- 2. 日常领奖 / 兑换码 / NPC 聊天 ----
struct ClaimMailConfig {
    bool delete_read_mail = false;
    static ClaimMailConfig from_json(std::string_view json_text);
};

struct ClaimEventsConfig {
    int max_rounds = 6; // [1, 30]
    static ClaimEventsConfig from_json(std::string_view json_text);
};

struct ClaimFootprintsConfig {
    int max_rounds = 40; // [1, 100]
    static ClaimFootprintsConfig from_json(std::string_view json_text);
};

struct ClaimEncyclopediaConfig {
    int max_rounds = 30; // [1, 100]
    static ClaimEncyclopediaConfig from_json(std::string_view json_text);
};

struct ClaimBazaarDailyConfig {
    int max_rounds = 12; // [1, 40]
    static ClaimBazaarDailyConfig from_json(std::string_view json_text);
};

struct ClaimTaskResult {
    bool ok = true;
    int claimed_count = 0;
    int popups_dismissed = 0;
    int skipped_forbidden = 0;
    int tabs_visited = 0;
    std::string message;
};

ClaimTaskResult run_claim_mail(TaskContext& ctx, const ClaimMailConfig& cfg);
ClaimTaskResult run_claim_events(TaskContext& ctx, const ClaimEventsConfig& cfg);
ClaimTaskResult run_claim_footprints(TaskContext& ctx, const ClaimFootprintsConfig& cfg);
ClaimTaskResult run_claim_encyclopedia(TaskContext& ctx, const ClaimEncyclopediaConfig& cfg);
ClaimTaskResult run_claim_bazaar_daily(TaskContext& ctx, const ClaimBazaarDailyConfig& cfg);

struct RedeemCodesConfig {
    bool use_builtin = true;
    std::string custom_codes;
    static RedeemCodesConfig from_json(std::string_view json_text);
};

struct RedeemCodesResult {
    bool ok = true;
    int total_attempted = 0;
    int succeeded = 0;
    int already_or_invalid = 0;
    int retryable_errors = 0;
    std::vector<std::string> succeeded_codes;
    std::vector<std::string> terminal_codes;
    std::vector<std::string> retryable_codes;
    std::string message;
};

std::vector<std::string> load_builtin_redeem_codes(const ResourceResolver* resolver);
std::vector<std::string> merge_redeem_codes(const RedeemCodesConfig& cfg, const ResourceResolver* resolver);
RedeemCodesResult run_redeem_codes(TaskContext& ctx, const RedeemCodesConfig& cfg);

struct NpcChatConfig {
    std::string target_name;
    int rounds = 3; // [0, 50]（0 表示持续循环直至手动停止，默认 3）
    bool prefer_gold_choice = true;
    std::string nav_mode = "auto"; // "auto" | "nearby_only"
    double nav_timeout_s = 65.0;
    double round_timeout_s = 90.0;
    bool use_cached_map = true;
    std::string island_id;
    std::string target_preset; // 快捷预设友邻；target_name / custom_name 非空时优先生效

    static NpcChatConfig from_json(std::string_view json_text);
};

struct NpcChatResult {
    bool ok = true;
    int rounds_completed = 0;
    int text_modals_cancelled = 0;
    int nav_attempts = 0;
    std::string message;
};

NpcChatResult run_npc_chat(TaskContext& ctx, const NpcChatConfig& cfg);

// ---- 3. 手动抛竿·自动收线 & 防吞食/体力中断重瞄/焕彩解析共享工具 ----

struct CatchOcrInfo {
    std::optional<std::string> name;
    bool is_radiant = false;
};

// 解析【焕彩】个体标记（严格区分「焕彩」与鱼种固有词「炫彩」，如薄荷炫彩灯鱼不误判）。
bool is_radiant_catch_text(const std::vector<std::string>& texts);
CatchOcrInfo extract_catch_info(const std::vector<std::string>& texts, bool dialogue_only = false);

// 进食前零 OCR 空闲守卫（#52）：确认非大地图、无友邻来电、无对话气泡、非活跃抛线/收线。
bool is_pre_eat_hud_ready(TaskContext& ctx, const ImageView& frame, bool require_idle_hud = true);

// 体力中断时二次核验鱼线是否仍在水中，仅确认激活时才轻点收竿（避免零体力空挥二次误抛）。
bool retract_if_line_still_active(TaskContext& ctx,
                                  const ImageView& ref_frame,
                                  double settle_s = 0.18,
                                  Image* out_live_frame = nullptr);

// 带空闲预检与 0.12s 稳定复查的防吞食补食入口（#52）。
AutoEatResult run_safe_eat_guarded(TaskContext& ctx,
                                   const AutoEatConfig& cfg,
                                   bool force_attempt = false,
                                   double pre_eat_timeout_s = 2.6,
                                   double pre_eat_settle_s = 0.12,
                                   bool* out_pre_check_blocked = nullptr);

enum class AimCastStatus {
    HitCast,
    Released,
    Clamped,
    Cancelled,
    CompetitorAborted,
    StaminaExhausted,
    Stopped,
    CaptureFailed,
};

struct AimCastOutcome {
    AimCastStatus status = AimCastStatus::Cancelled;
    bool cast_released = false;
    bool hit_fish = false;
    bool clamped = false;
    bool cancelled = false;
    bool competitor_aborted = false;
    bool stamina_exhausted = false;
    Point final_bobber{};
    Image last_frame;
};

// 闭环浮标瞄准抛竿（v0.2.0 增强：显式回报瞄准中体力耗尽，供原地补食后重锁鱼影）。
AimCastOutcome aim_and_cast_reticle_guarded(TaskContext& ctx,
                                            Point target_xy,
                                            double fallback_hold_s,
                                            double timeout_s,
                                            bool strict_hit,
                                            bool cancel_down,
                                            OceanSide coast_side = OceanSide::None,
                                            bool guard_competitor = false,
                                            const ImageView& canal_mask_small = {});

inline constexpr double kReacquireFishRadiusPx720 = 145.0;

struct ReacquiredFish {
    FishShadow fish{};
    Image frame;
};

// 补食/收竿后在原地最多 3 帧 @ 150ms 内重锁距原鱼影中心 <=145px 且品质匹配的鱼影（#53）。
std::optional<ReacquiredFish> reacquire_nearby_fish(
    TaskContext& ctx,
    const FishShadow& original_target,
    const std::function<std::vector<FishShadow>(const ImageView&)>& detect_fn,
    const Image* first_frame = nullptr,
    double search_radius_px_720 = kReacquireFishRadiusPx720,
    int max_frames = 3,
    double interval_s = 0.15);

struct AutoReelConfig {
    int max_catches = 0; // [0, 200], 0=持续监听直至停止
    bool auto_eat = true;
    bool ocr_catch_name = true;
    bool gentle_redline = true;
    double reel_timeout_s = 45.0;
    double max_idle_s = 0.0; // 单测可用，0=无上限

    static AutoReelConfig from_json(std::string_view json_text);
};

FixedFishingResult run_auto_reel(TaskContext& ctx, const AutoReelConfig& cfg);

// ---- 4. 巡逻钓鱼 / 赶海 / 自动信标寻路 ----
struct PatrolFishingConfig {
    int max_catches = 20;              // [1, 200] (0=不限)
    double patrol_minutes = 15.0;      // [1, 180] (单测允许小数)
    std::string patrol_mode = "loop";  // "loop" | "one_way" | "single_pass"
    std::string shore_mode = "contour_2d"; // "contour_2d" (默认 2D 等高线纯追踪) | "legacy_1d"
    std::string target_quality = "all";
    bool avoid_competition = true;
    bool auto_eat = true;
    bool ocr_catch_name = true;
    bool gentle_redline = true;
    bool use_onnx = true;
    double bite_timeout_s = 18.0;
    double reel_timeout_s = 45.0;
    double offset_px_720 = 165.0;
    double contour_offset_px_720 = 55.0; // 2D 等高线模式基准离岸距离（默认 55px，障碍撞击后 +65px）
    bool use_cached_map = true;
    std::string island_id;
    bool auto_nav_to_coast = true; // 非海边开局时先自动寻路前往海边再开始巡海

    static PatrolFishingConfig from_json(std::string_view json_text, double default_offset = 165.0);
};

struct PatrolFishingResult {
    bool ok = true;
    int total_catches = 0;
    int new_catches = 0;
    int fish_sighted = 0;
    int casts_attempted = 0;
    int turnarounds = 0;
    int obstacle_bypasses = 0;
    int competitor_switches = 0;
    int red_events = 0;
    int eat_attempts = 0;
    std::map<std::string, int> harvest_counts;
    std::string summary;
    std::string message;
    int radiant_catches = 0;
};

PatrolFishingResult run_coastal_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg);
PatrolFishingResult run_river_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg);
PatrolFishingResult run_bazaar_bridge_fishing(TaskContext& ctx, const PatrolFishingConfig& cfg);

struct CoastalPickupConfig {
    std::string filter_mode = "shell_coral"; // "all"|"shell_coral"|"shell"|"coral"
    bool block_snowball = true;
    std::string patrol_mode = "loop";        // "loop"|"one_way"
    double patrol_minutes = 5.0;
    double interval_minutes = 30.0;
    int max_cycles = 1;                      // [0, 50], 0=循环直至停止
    bool enable_tongs = true;
    bool auto_eat = true;
    double beach_offset_px_720 = 225.0;
    bool use_cached_map = true;
    std::string island_id;
    bool auto_nav_to_coast = true; // 非海边开局时先自动寻路前往海边再开始赶海

    static CoastalPickupConfig from_json(std::string_view json_text);
};

struct CoastalPickupResult {
    bool ok = true;
    int cycles_completed = 0;
    int items_picked = 0;
    int tongs_caught = 0;
    int snowballs_blocked = 0;
    int pier_npc_avoided = 0;
    int water_evades = 0;
    int turnarounds = 0;
    std::string message;
};

CoastalPickupResult run_coastal_pickup(TaskContext& ctx, const CoastalPickupConfig& cfg);

struct AutoNavigateConfig {
    std::string target_name;
    double timeout_s = 120.0; // [15, 600]
    bool allow_sprint = true;
    bool allow_jump = true;
    std::string target_type = "npc"; // "npc" | "coast"
    bool use_cached_map = true;
    std::string island_id;
    bool auto_open_map_track = true; // NPC 寻路且屏幕上无交互/信标时自动开 M 图追踪

    static AutoNavigateConfig from_json(std::string_view json_text);
};

struct AutoNavigateResult {
    bool arrived = false;
    bool ok = true;
    int jumps = 0;
    int flank_unsticks = 0;
    int pitch_inversions = 0;
    int beacon_hits = 0;
    double elapsed_s = 0.0;
    std::string message;
};

// 移动端 M 图友邻追踪：开图 -> 友邻页签 -> 扫描 9 个头像槽匹配名称/别名 -> 点追踪 -> RAII 关闭地图（禁 keyevent 4）。
bool start_mobile_map_tracking(TaskContext& ctx, std::string_view target_name);

AutoNavigateResult run_auto_navigate(TaskContext& ctx, const AutoNavigateConfig& cfg);
AutoNavigateResult run_auto_navigate_with_nav(TaskContext& ctx,
                                              const AutoNavigateConfig& cfg,
                                              nav::NavSession* nav_session);

// ---- 5. 常驻探索辅助 / 烹饪 / 拾取 / 捕虫 / 钳子 / 节拍演奏 / UI 诊断 ----
struct ExplorationAssistConfig {
    bool enable_rhythm = true;
    bool enable_dialogue = true;
    bool enable_auto_eat = true;
    bool enable_auto_reel = true;
    bool enable_pickup = true;
    bool enable_auto_jump = true;
    bool enable_tongs = true;
    bool enable_bug_catch = true;
    bool enable_cooking = true;
    bool enable_footprints = false;
    bool enable_encyclopedia = false;
    bool block_snowball = true;
    std::string pickup_whitelist;
    std::string pickup_blacklist;
    bool pause_on_choice = true;
    double max_minutes = 0.0; // [0, 480], 0=持续
    int max_ticks = 0;        // 仅离线单测限制轮次，0=不限

    static ExplorationAssistConfig from_json(std::string_view json_text);
};

struct ExplorationAssistResult {
    bool ok = true;
    int rhythm_songs = 0;
    int dialogue_actions = 0;
    int eat_actions = 0;
    int fish_caught = 0;
    int pickups = 0;
    int pickups_rejected = 0;
    int jumps = 0;
    int tongs_caught = 0;
    int bugs_caught = 0;
    int cook_actions = 0;
    int footprints_claimed = 0;
    int encyclopedia_claimed = 0;
    std::string message;
};

ExplorationAssistResult run_exploration_assist(TaskContext& ctx, const ExplorationAssistConfig& cfg);

struct AutoCookingConfig {
    int max_dishes = 20; // [0, 200]
    bool skip_animation = true;
    bool auto_confirm = true;
    double idle_timeout_s = 0.0; // 单测可选

    static AutoCookingConfig from_json(std::string_view json_text);
};

struct AutoCookingResult {
    bool ok = true;
    int dishes_completed = 0;
    int skips = 0;
    int rewards = 0;
    int showcases = 0;
    std::string message;
};

AutoCookingResult run_auto_cooking(TaskContext& ctx, const AutoCookingConfig& cfg);

struct AutoPickupConfig {
    bool block_snowball = true;
    std::string whitelist;
    std::string blacklist;
    double max_minutes = 0.0; // [0, 480]
    int max_ticks = 0;

    static AutoPickupConfig from_json(std::string_view json_text);
};

ExplorationAssistResult run_auto_pickup(TaskContext& ctx, const AutoPickupConfig& cfg);

struct YellowCatchTaskConfig {
    int max_catches = 0; // [0, 200]
    bool auto_eat = true;
    double max_minutes = 0.0;
    int max_ticks = 0;
    bool use_cached_map = true;
    std::string island_id;

    static YellowCatchTaskConfig from_json(std::string_view json_text);
};

ExplorationAssistResult run_auto_bug_catch(TaskContext& ctx, const YellowCatchTaskConfig& cfg);
ExplorationAssistResult run_auto_tongs(TaskContext& ctx, const YellowCatchTaskConfig& cfg);

struct AutoRhythmConfig {
    int max_songs = 0;          // [0, 50]
    int replay_bias_ms = -15;   // [-100, 100]
    double max_wait_s = 0.0;    // 单测可选

    static AutoRhythmConfig from_json(std::string_view json_text);
};

struct AutoRhythmResult {
    bool ok = true;
    int songs_completed = 0;
    int bars_replayed = 0;
    int notes_played = 0;
    std::string message;
};

AutoRhythmResult run_auto_rhythm(TaskContext& ctx, const AutoRhythmConfig& cfg);

struct InspectUiConfig {
    std::string tag = "manual";
    static InspectUiConfig from_json(std::string_view json_text);
};

struct InspectUiResult {
    bool ok = false;
    std::filesystem::path image_path;
    std::filesystem::path report_path;
    int ocr_hits_total = 0;
    std::string message;
};

InspectUiResult run_inspect_ui(TaskContext& ctx, const InspectUiConfig& cfg);

} // namespace petit
