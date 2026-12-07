#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/tasks.hpp"

namespace petit {

class VirtualJoystick;

namespace nav {

// 栅格瓦片整型坐标（tile 中心位于 (gx + 0.5, gy + 0.5)）。
struct TileCoord {
    int gx = 0;
    int gy = 0;

    double center_x() const noexcept { return static_cast<double>(gx) + 0.5; }
    double center_y() const noexcept { return static_cast<double>(gy) + 0.5; }
    Point to_point() const noexcept { return Point{gx, gy}; }

    bool operator==(const TileCoord& other) const = default;
};

// 全任务规范化导航画像（决定路点拓扑、岸线/河岸偏好与区域约束作用域）。
enum class NavTaskProfile {
    Woodcutting,
    CoastalFishing,
    RiverFishing,
    BazaarFishing,
    CoastalPickup,
    BugCatch,
    TongsCatch,
    NpcChat,
    AutoNavigate,
    NavigateToCoast,
};

NavTaskProfile nav_profile_from_tag(std::string_view task_tag) noexcept;

// 自动寻路至海边结果（与 @builder-nav-social 冻结共享契约）。
struct CoastNavResult {
    bool ok = true;
    bool arrived = false;
    bool used_cached_map = false;
    bool used_uncached_map_fallback = false;
    double elapsed_s = 0.0;
    std::string message;
};

// ---- 共享导航基础工具（从 task_nav_actions.cpp 提升） ----

std::int64_t current_epoch_sec();
std::int64_t current_epoch_ms();
std::filesystem::path resolve_pi_root(const TaskContext& ctx,
                                      const std::filesystem::path& explicit_root = {});

void emit_nav_metric(TaskContext& ctx,
                     std::string_view island_id,
                     std::int64_t revision,
                     int targets_total,
                     int targets_done,
                     int active_zone_count,
                     double sigma_xy,
                     int reprobes,
                     double fps);

void sleep_interruptible(TaskContext& ctx, double seconds);

// 移动端大地图入口/关闭/最小缩放：严禁发送 Android keyevent 4；
// 双指捏合仅在非 Accessibility 且 max_contacts >= 2 时执行。
bool open_mobile_map(TaskContext& ctx, double settle_s = 1.35);
bool close_mobile_map(TaskContext& ctx, double settle_s = 0.45);
bool ensure_min_map_zoom(TaskContext& ctx,
                         bool assume_min_zoom = false,
                         double manual_zoom_grace_s = 8.0,
                         int pinch_steps = 6);

// 读取大地图标题栏 OCR（隐私红线：调用方严禁将原始名称写入日志、METRIC 或 minimap_state.json）。
std::string ocr_planet_name(TaskContext& ctx,
                            const ImageView& map_frame,
                            std::string_view fallback = "island");
NameOcrCallback make_name_ocr_cb(TaskContext& ctx);
FullOcrCallback make_full_ocr_cb(TaskContext& ctx);

std::optional<std::pair<std::string, double>> locate_cached_island(
    const std::filesystem::path& pi_root,
    std::string_view preferred_id,
    std::string_view fingerprint_id,
    const ImageView& center_frame,
    double match_ncc_thresh = 0.78,
    std::string_view planet_name = {});

// 将当前大地图视口帧检出的屏幕像素 PlayerArrowHit 统一球面反投影并配准到 pano_rect.png 全景画布坐标系；
// 未启用球面展平且尺寸与全景一致（或无全景图）时零偏移直通兼容；落点须通过 is_projected_pt_in_valid_pano 校验。
std::optional<PlayerArrowHit> project_map_hit_to_pano_px(
    const ImageView& frame_bgr,
    const PlayerArrowHit& screen_hit,
    const ImageView& pano_bgr,
    const IslandMeta& meta,
    std::optional<Vec2d> predicted_pano_px = std::nullopt,
    double* out_reg_ncc = nullptr);

// 同态高通降采样粗配准（cur 相对 prev 的像素偏移 reg_dx/reg_dy），供增量更新在初始 phase_correlate 失败时二次配准。
std::optional<Vec2d> estimate_coarse_highpass_shift(const ImageView& prev_pano_bgr,
                                                    const ImageView& new_pano_bgr,
                                                    double* out_ncc = nullptr);

// 定向开 M 图闭环纠偏：中心帧优先 -> 四向离屏小箭头顺向追踪 -> 0~2 次定向拖拽 -> 钳位螺旋兜底；
// 传入非空 pano_bgr 时自动将实际捕获视口帧中的屏幕坐标投影配准回全景画布坐标；
// 只要成功打开大地图，退出前通过 RAII 守卫确保关闭地图浮层。
std::optional<PlayerArrowHit> reprobe_player_on_map(TaskContext& ctx,
                                                    const IslandMeta& meta,
                                                    const Pose2D& predicted_pose,
                                                    const CalibrationData& calib,
                                                    bool assume_min_zoom = true,
                                                    double grace_s = 0.0,
                                                    bool* out_map_opened = nullptr,
                                                    const ImageView& pano_bgr = {});

// ---- 非 PII 不透明目标键与进程内线程安全会话锚点缓存 ----

// 64-bit FNV-1a 哈希：将目标键映射为不透明整型键，避免日志或内存表留存原始玩家/好友/岛屿名。
std::uint64_t hash_target_key_fnv1a(std::string_view raw) noexcept;

void remember_session_anchor(std::string_view island_id,
                             std::uint64_t key_hash,
                             TileCoord tile);
std::optional<TileCoord> lookup_session_anchor(std::string_view island_id,
                                               std::uint64_t key_hash);
void clear_session_anchors();

// ---- 共享任务级地图导航会话 ----

struct NavSessionOptions {
    bool use_cached_map = true;
    std::string island_id;                 // 可选显式覆盖；空则开图指纹匹配
    bool allow_initial_map_open = true;
    float sigma_reprobe_thresh = 1.6f;
    int reprobe_every_n_events = 7;
    double min_reprobe_interval_s = 12.0;
    std::filesystem::path pi_root;         // 可选显式覆盖；空则走 resolve_pi_root(ctx)
    bool assume_min_zoom = true;           // 无障碍单指模式默认跳过 8s 手动捏合等待
    double manual_zoom_grace_s = 0.0;
    double match_ncc_thresh = 0.78;
};

// 生命周期约束：try_attach 会缓存 ctx.clock 指针用于 <= 12 Hz 限频，ctx.clock 需长于本会话存活。
class NavSession {
public:
    NavSession() = default;

    // 开关关闭、无缓存或开图无法匹配任何缓存岛屿时返回 false（active() == false）；
    // 开关关闭或无缓存时保证零次开图点击，完全回退旧逻辑。
    bool try_attach(TaskContext& ctx,
                    std::string_view task_tag,
                    const NavSessionOptions& opt = {});

    bool active() const noexcept { return active_; }
    NavTaskProfile profile() const noexcept { return profile_; }
    const std::string& island_id() const noexcept { return island_id_; }
    const std::string& opaque_island_key() const noexcept { return opaque_island_key_; }
    const std::filesystem::path& island_dir() const noexcept { return island_dir_; }
    const std::string& task_tag() const noexcept { return task_tag_; }
    Pose2D pose() const noexcept { return pose_.pose(); }
    PoseEstimator2D& pose_estimator_mut() noexcept { return pose_; }
    StallDetector& stall_detector_mut() noexcept { return stall_; }
    const IslandMeta& meta() const noexcept { return meta_; }
    const CalibrationData& calibration() const noexcept { return calib_; }
    CalibrationData& calibration_mut() noexcept { return calib_; }
    const WeightedTraversableGrid& grid() const noexcept { return grid_; }
    WeightedTraversableGrid& grid_mut() noexcept { return grid_; }
    const UserMapOverrides& overrides() const noexcept { return overrides_; }
    UserMapOverrides& overrides_mut() noexcept { return overrides_; }
    std::int64_t override_revision() const noexcept { return override_rev_; }
    const std::vector<MapObject>& objects() const noexcept { return objects_; }
    int map_open_count() const noexcept { return map_open_count_; }
    int reprobe_count() const noexcept { return reprobe_count_; }
    int frame_counter() const noexcept { return frame_counter_; }
    double attach_ncc() const noexcept { return attach_ncc_; }
    int minimap_write_count() const noexcept;
    bool is_stalled() const noexcept { return stall_.is_stalled(); }
    int count_active_zones_for(std::string_view task_tag = {}) const noexcept {
        return count_active_zones(effective_task_tag(task_tag));
    }

    // 热重载 user_overrides.json；revision 递增时重载 grid.bin 基座并重新应用 cell_overrides；返回是否发生更新。
    bool poll_overrides();

    // 更新 VO + PoseEstimator2D + StallDetector，轮询 overrides 并限频写入 minimap_state.json。
    Pose2D record_motion(const Image& prev_frame,
                         const Image& cur_frame,
                         const MotionCommand& cmd);

    // 原地转镜（无位移）时的朝向角增量记录。
    Pose2D record_yaw_delta(float delta_deg);

    // 按 ReprobePolicy 与 min_reprobe_interval_s 限频触发 M 图闭环纠偏；
    // 仅发射不透明 @@PETIT:METRIC@@ 字段（零 PII），并刷新 minimap_state.json。
    // 返回 true 表示成功命中玩家箭头并完成硬闭环锚定。
    bool maybe_reprobe(TaskContext& ctx,
                       bool stalled,
                       bool target_missing,
                       bool force = false);

    void notify_event_completed();

    // 同步当前任务总目标/已完成数与 TSP 规划序（供 publish_state 落盘给 Android 小地图与状态栏）。
    void set_progress_counts(int targets_total,
                             int targets_done,
                             std::vector<std::string> tsp_order = {});

    // 记录某跳跃格连续失败；累计 >= 2 次时调用 grid_.block_jump_cell_edges(gx, gy) 封锁 8 邻接边并返回 true。
    bool record_jump_fail_at_cell(int gx, int gy);
    void reset_jump_fail_at_cell(int gx, int gy);

    // 写出 MinimapStateSnapshot（默认 <= 12 Hz，force=true 立即写出）；
    // 写入 pano_w / pano_h / pano_updated_at / phase / targets_total / targets_done；绝不含 PII。
    void publish_state(std::string_view status,
                       std::optional<TileCoord> goal = std::nullopt,
                       const std::vector<TileCoord>& path = {},
                       bool force = false,
                       std::string_view custom_target_id = {},
                       std::string_view phase_override = {});

    // 校验 (tx, ty) 处于可通行格内，且满足 task_tag 对应的 include_zones / exclude_zones（遵循 MapZone::matches_task 约定）。
    bool is_point_allowed(float tx, float ty, std::string_view task_tag = {}) const;
    bool has_zone_constraints(std::string_view task_tag = {}) const;

    // 查找距 (tx, ty) 最近且允许通行的 Walkable 岸边格（优先外海 WaterDeep，避免误选内陆小水潭）。
    std::optional<TileCoord> find_nearest_shore_tile(float tx,
                                                     float ty,
                                                     std::string_view task_tag = {}) const;

    // 查找距 (tx, ty) 最近的允许通行格（用于回归 include_zones 或脱离 exclude_zones）。
    std::optional<TileCoord> find_nearest_allowed_tile(float tx,
                                                       float ty,
                                                       std::string_view task_tag = {}) const;

    // 查找距 near 最近的建筑/地标可站立接近格（优先 objects.json，其次 grid.bin Building 格）。
    std::optional<TileCoord> find_nearest_building_approach_tile(TileCoord near) const;

    // 按 NavTaskProfile 生成巡逻路点：
    // - CoastalFishing / CoastalPickup / TongsCatch：外海沿岸 Walkable 环带（避内陆塘与悬崖）；
    // - RiverFishing：内陆河/窄河岸边环带（优先木桥落点）；
    // - BugCatch / Woodcutting / 其他：平地蛇形安全巡逻网。
    std::vector<TileCoord> build_patrol_waypoints(std::string_view task_tag = {},
                                                  int stride_tiles = 6,
                                                  int max_points = 32) const;

    // 加权 A* 寻路；有区域约束且目标在允许区内时优先绕开禁区，无法绕开（如已漂移入禁区）时回退全图脱困。
    std::vector<TileCoord> plan_path_to(TileCoord goal, bool allow_cliff_jump = true) const;

    // 复用 VirtualJoystick 单指安全步进沿 path 推进最多 max_steps 步；
    // 到达终点（<= 0.85 tile）返回 true；步数耗尽、should_stop() 或跳跃边被封边返回 false。
    bool step_along_path(TaskContext& ctx,
                         VirtualJoystick& joy,
                         const Image& prev_frame,
                         Image& out_cur_frame,
                         const std::vector<TileCoord>& path,
                         int max_steps,
                         std::string_view status);

    // 三级自动寻路至海边：
    // 1) 实拍直判（ocean_ratio >= 0.14 即到位；远海地平线 >= 0.08 守卫直走 <= 2.2s）；
    // 2) 缓存岛图快路径（外海 flood-fill -> 最近可达平地岸格 -> A* + VO + 纠偏 + 2×跳败封边，见海早停）；
    // 3) 无缓存 M 图 360° 外海方位兜底（开图 RAII 关图 -> 玩家定位 -> 外海方位角 -> 分段守卫行进+侧绕脱困）。
    CoastNavResult navigate_to_coast(TaskContext& ctx,
                                     VirtualJoystick& joy,
                                     double timeout_s = 60.0,
                                     bool allow_uncached_map_fallback = true);

private:
    void reset_state();
    std::string_view effective_task_tag(std::string_view task_tag) const noexcept;
    int count_active_zones(std::string_view task_tag) const noexcept;
    double current_time_s(const IClock* clock_override = nullptr) const noexcept;
    std::optional<TileCoord> find_center_walkable_tile() const;
    WeightedTraversableGrid build_planning_grid(bool allow_cliff_jump,
                                                bool mask_disallowed_zones) const;

    bool active_ = false;
    NavTaskProfile profile_ = NavTaskProfile::AutoNavigate;
    std::string task_tag_;
    std::string island_id_;
    std::string opaque_island_key_;
    std::filesystem::path island_dir_;
    NavSessionOptions options_{};

    IslandMeta meta_{};
    Image pano_bgr_{};
    GridData base_grid_{};
    WeightedTraversableGrid grid_{};
    std::vector<MapObject> objects_{};
    UserMapOverrides overrides_{};
    std::int64_t override_rev_ = 0;
    CalibrationData calib_{};

    VisualOdometry2D vo_{};
    StallDetector stall_{5, 1.2, 0.15};
    PoseEstimator2D pose_{};
    ReprobePolicy reprobe_policy_{};
    std::optional<MinimapStateWriter> state_writer_;

    const IClock* clock_ = nullptr;
    double run_start_s_ = 0.0;
    double last_reprobe_s_ = -1e18;
    int map_open_count_ = 0;
    int reprobe_count_ = 0;
    int events_since_reprobe_ = 0;
    int events_total_ = 0;
    int targets_total_ = 0;
    int targets_done_override_ = -1;
    std::vector<std::string> tsp_order_;
    int consecutive_jump_fails_ = 0;
    std::map<std::pair<int, int>, int> jump_cell_fails_;
    int frame_counter_ = 0;
    double attach_ncc_ = 1.0;

    std::string last_status_ = "idle";
    std::optional<TileCoord> last_goal_;
    std::vector<TileCoord> last_path_;
};

// 统一独立自动寻路至海边入口（内部自动挂载 NavSession 并安装 RAII idle 守卫，无缓存时平滑走 M 图 360° 兜底）。
CoastNavResult navigate_to_coast_unified(TaskContext& ctx,
                                         const NavSessionOptions& opt,
                                         double timeout_s = 60.0,
                                         bool allow_uncached_map_fallback = true);

// ---- 巡逻/赶海任务共享导航辅助（去重 task_patrol.cpp 与 task_patrol_pickup.cpp） ----

struct NavIdleGuard {
    NavSession* session = nullptr;
    ~NavIdleGuard() noexcept {
        if (session != nullptr && session->active()) {
            try { session->publish_state("idle", std::nullopt, {}, true); } catch (...) {}
        }
    }
};

double stick_angle_to_rel_deg(double stick_angle_rad) noexcept;
void record_cam_drag_yaw(NavSession& nav, double dx_720);
void record_kinematic_step(NavSession& nav, double stick_angle_rad, double mag, double dur_s);
bool try_nav_shore_recovery(TaskContext& ctx, VirtualJoystick& stick, NavSession& nav,
                            const Image& cur_frame, Image& out_frame,
                            std::string_view task_tag, bool stalled, bool target_missing,
                            bool out_of_zone_only, int& io_stall_attempts, bool& out_arrived);

} // namespace nav
} // namespace petit
