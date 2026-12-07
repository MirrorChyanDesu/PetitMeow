#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "petit/tasks.hpp"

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
    int rounds = 3; // [1, 20]（兼容 0 表示无限直至停止）
    bool prefer_gold_choice = true;
    std::string nav_mode = "auto"; // "auto" | "nearby_only"
    double nav_timeout_s = 65.0;
    double round_timeout_s = 90.0;
    bool use_cached_map = true;
    std::string island_id;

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

// ---- 3. 手动抛竿·自动收线 ----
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
    int max_catches = 20;        // [1, 200] (0=不限)
    double patrol_minutes = 15.0;// [1, 180] (单测允许小数)
    std::string patrol_mode = "loop"; // "loop" | "one_way" | "single_pass"
    std::string target_quality = "all";
    bool avoid_competition = true;
    bool auto_eat = true;
    bool ocr_catch_name = true;
    bool gentle_redline = true;
    bool use_onnx = true;
    double bite_timeout_s = 18.0;
    double reel_timeout_s = 45.0;
    double offset_px_720 = 165.0;
    bool use_cached_map = true;
    std::string island_id;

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
