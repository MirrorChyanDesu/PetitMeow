#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 全画幅 1280x720 零盲区玩家定位视口（保留左下 x<54 离屏 ◀、顶部 y≈80 与南滩 y=470..569）。
inline constexpr Rect kAdaptiveMapViewport1280{0, 8, 1280, 562};

// 三级在屏与四向离屏玩家定位层级。
enum class PlayerLocateTier {
    None,
    Arrow,       // 大橙朝向三角（area >= 35，精确航向）
    MicroOrange, // 缩远微型亮橙点（6 <= area < 35，粗航向）
    NameOnly,    // 纯浮动白字描边昵称 + 下方 3D 小人兜底（yaw_known = false）
    Offscreen,   // 视口四边离屏指示小箭头
};

// 四向（含斜角）离屏箭头指示方向。
enum class OffscreenDirection {
    None,
    North,
    South,
    West,
    East,
    Corner,
};

// 视口四边离屏小箭头（◀/▶/▲/▼）检测结果（输入图像原生像素坐标）。
struct OffscreenArrowHit {
    OffscreenDirection direction = OffscreenDirection::None;
    Vec2d edge_px{};          // 边缘小箭头（或贴边标签）中心坐标
    Vec2d dir_xy{};           // 归一化单位指向向量：东(+1,0) 西(-1,0) 北(0,-1) 南(0,+1)
    double confidence = 0.0;
    Rect arrow_bbox_px{};
    Rect name_bbox_px{};
    std::string matched_name;
    bool from_ocr = false;
};

// 亮橙等腰朝向三角 / 自适应玩家检测结果（M 图 3-DOF 玩家位姿锚点）。
struct PlayerArrowHit {
    Vec2d centroid_px{};
    Vec2d apex_px{};
    Vec2d foot_px{};
    double yaw_deg = 0.0;     // 0° = 正北 (-y), +90° = 正东 (+x)
    double confidence = 0.0;
    int area_px = 0;
    Rect bbox_px{};
    std::string matched_name;
    PlayerLocateTier tier = PlayerLocateTier::Arrow;
    bool yaw_known = true;
};

// 全画幅自适应玩家定位统一返回结果（含三级在屏候选与四向离屏小箭头）。
struct AdaptivePlayerLocateResult {
    bool found = false;
    bool offscreen = false;
    PlayerLocateTier tier = PlayerLocateTier::None;
    PlayerArrowHit player{};
    std::vector<PlayerArrowHit> candidates;
    std::vector<OffscreenArrowHit> offscreen_hits;
};

// 好友岛多人场景：对箭头上方白字描边名字 ROI 执行 OCR 的可选回调。
using NameOcrCallback = std::function<std::string(const ImageView& map_bgr, const Rect& name_roi)>;

// 全视口 OCR 盒回调：用于三级在屏（micro_orange / name_only）与带昵称四向离屏箭头检测。
using FullOcrCallback = std::function<std::vector<OcrHit>(const ImageView& map_bgr, const Rect& roi)>;

// 枚举画面中全部满足亮橙等腰三角阈值的候选（area>=35, H∈[6,22], S>=110, V>=170, LAB_a>=138, LAB_b>=160；
// 航向由凸包最大内接三角最长底边对顶点求解，兼顾扁宽透视三角与瘦长等腰三角）。
// arrow_foot_offset_px < 0 时按 0.330 * sqrt(area) 自适应回退脚底偏移。
std::vector<PlayerArrowHit> detect_all_map_player_arrows(const ImageView& map_bgr,
                                                         double arrow_foot_offset_px = 18.0,
                                                         std::optional<bool> apply_ui_mask = std::nullopt);

// 检测自身玩家亮橙三角：多人同屏时优先 OCR 匹配 self_player_name，次选距 predicted_px 最近。
std::optional<PlayerArrowHit> detect_map_player_arrow(
    const ImageView& map_bgr,
    const NameOcrCallback& name_ocr_cb = {},
    std::string_view self_player_name = {},
    double arrow_foot_offset_px = 18.0,
    std::optional<Vec2d> predicted_px = std::nullopt);

// 检测视口四边离屏玩家小箭头（纯视觉 + 可选 OCR 联合，含 ey_lo=90*scale 与 edge_band_y=max(56,0.16*H) 顶边修复）。
std::vector<OffscreenArrowHit> detect_offscreen_arrows(
    const ImageView& map_bgr,
    const FullOcrCallback& full_ocr_cb = {},
    std::string_view self_player_name = {},
    std::string_view planet_name = {},
    std::optional<bool> apply_ui_mask = std::nullopt);

// 全画幅零盲区三级在屏（arrow -> micro_orange -> name_only）+ 四向离屏小箭头统一玩家定位。
AdaptivePlayerLocateResult locate_player_adaptive(
    const ImageView& map_bgr,
    const NameOcrCallback& name_ocr_cb = {},
    const FullOcrCallback& full_ocr_cb = {},
    std::string_view self_player_name = {},
    std::string_view planet_name = {},
    double arrow_foot_offset_px = 18.0,
    std::optional<Vec2d> predicted_px = std::nullopt,
    std::optional<bool> apply_ui_mask = std::nullopt);

// 根据离屏箭头指向向量生成反向单指拖拽命令（将视口拉向玩家所在侧）。
struct MapSwipeCmd {
    Point from{};
    Point to{};
    int duration_ms = 260;
};

MapSwipeCmd compute_offscreen_follow_swipe(Vec2d dir_xy,
                                           int view_w_px = 1280,
                                           int view_h_px = 720,
                                           double h_swipe_ratio = 0.265,
                                           double v_swipe_ratio = 0.222);

// 校验投影到全景图的点是否落在有效非黑区域（3x3 邻域最大通道值 > 4），拒绝落入黑角/边界外。
bool is_projected_pt_in_valid_pano(const ImageView& pano, Vec2d px);

// 将扩扫重定位网格钳位至 rows∈[3..8], cols∈[3..6]，避免大岛漏扫或过度拖图。
std::pair<int, int> clamp_reprobe_grid(int rows, int cols);

// 在 M 图帧中提取与视口外缘连通的 360° 外海蓝/深暗海掩膜（排除内陆湖泊/小溪），
// 计算从 player_px 指向最近外海岸线的罗盘方位角（[-180, 180)，0°=正北, +90°=正东）。
std::optional<double> find_nearest_map_coast_bearing(const ImageView& map_bgr, Vec2d player_px);

struct VoConfig {
    int grid_cols = 4;
    int grid_rows = 3;
    int patch_radius = 12;
    int search_radius = 14;
    double hud_margin_x_ratio = 0.12;
    double hud_margin_y_ratio = 0.14;
    double center_char_w_ratio = 0.18;
    double center_char_h_ratio = 0.24;
    double low_tex_laplacian = 2.0;   // 低于此纹理度判定纯白雪地，w_vo -> 0
    double high_tex_laplacian = 12.0; // 高于此纹理度达到满额纹理置信
    double max_weight = 0.85;
    double max_step_px = 180.0;       // 超限跳变判为失配（绝不累加卡死计数）
    int bucket_cell_640 = 32;         // 640x360 等效空间分桶格边长
    int max_patches_per_bucket = 3;   // 每格最多保留 3 个高纹理块，防浮动图标垄断 RANSAC
    int min_inlier_cells_48 = 4;      // 有效内点须覆盖 >= 4 个 48x48 等效分格
    double min_inlier_span_640 = 120.0; // 有效内点跨度须 >= 120px（按分辨率缩放）
};

struct VoObservation {
    double dx_px = 0.0;       // cur 相对 prev 的画面像素平移
    double dy_px = 0.0;
    double d_yaw_deg = 0.0;
    double texture_score = 0.0; // [0, 1]
    double inlier_ratio = 0.0;  // [0, 1]
    double response = 0.0;      // phase_correlate 主峰强度
    double w_vo = 0.0;          // 自适应融合权重 ∈ [0, 0.85]，纯白雪地平滑降至 0
    int inliers = 0;
    int total_patches = 0;
    int inlier_cells = 0;
    double inlier_span_px = 0.0;
    bool valid = false;
    bool match_failed = false;  // 失配/超限跳变/空间聚团被拒，StallDetector 严禁计卡死
};

// 俯视 3D 视觉里程计：屏蔽 HUD / 中心角色 / 动态水面，32x32 空间分桶 + 48x48 内点跨度门控 + RANSAC + 相位相关。
class VisualOdometry2D {
public:
    explicit VisualOdometry2D(VoConfig cfg = {}) : cfg_(cfg) {}

    VoObservation estimate(const ImageView& prev_frame, const ImageView& cur_frame) const;
    const VoConfig& config() const { return cfg_; }

private:
    Image build_valid_mask(const ImageView& frame) const;
    VoConfig cfg_;
};

// 撞墙/卡死检测器（失配 / !vo.valid / 超限跳变严禁递增 stuck_count_，防止低纹理雪地 1.2s 内误判卡死）。
class StallDetector {
public:
    explicit StallDetector(int trigger_frames = 5,
                           double min_motion_px = 1.2,
                           double min_texture_for_vo = 0.15,
                           double max_step_px = 180.0)
        : trigger_frames_(trigger_frames),
          min_motion_px_(min_motion_px),
          min_texture_for_vo_(min_texture_for_vo),
          max_step_px_(max_step_px) {}

    void reset() { stuck_count_ = 0; }
    bool update(bool commanding_move, const VoObservation& vo);
    bool is_stalled() const { return stuck_count_ >= trigger_frames_; }
    int stuck_count() const { return stuck_count_; }

private:
    int trigger_frames_ = 5;
    double min_motion_px_ = 1.2;
    double min_texture_for_vo_ = 0.15;
    double max_step_px_ = 180.0;
    int stuck_count_ = 0;
};

struct MotionCommand {
    double dt_s = 0.0;
    bool moving = false;
    bool sprinting = false;
    double move_rel_deg = 0.0;  // 相对当前镜头朝向的移动角（0=前进, +90=右平移, 180=后退）
    double move_magnitude = 1.0; // [0, 1]
    double camera_dx_px = 0.0;  // 720p 基准水平转镜像素增量（向右滑为正）
};

// 多源融合 2D 位姿估计器：R(cam_yaw) 运动学 + 跨 min_dt 窗口累计 + 转镜防污染 + 雪地自适应 VO + 位移反推 W 航向。
class PoseEstimator2D {
public:
    static constexpr double kSoftAnchorGuardRatio = 0.45;
    static constexpr double kDefaultSoftAnchorAlpha = 0.60;

    void reset(double x, double y, double yaw_deg,
               double sigma_xy = 0.25, double sigma_yaw_deg = 5.0,
               bool yaw_known = true);

    const Pose2D& pose() const { return pose_; }
    bool last_yaw_inferred() const noexcept { return last_yaw_inferred_; }

    Pose2D predict_and_fuse(const MotionCommand& cmd,
                            const VoObservation* vo,
                            const CalibrationData& calib);

    // 清空未核销的 VO 预测累计窗口（不改当前位姿），用于大角度原地转向/砍树/重开图后重新起算。
    void reset_visual_window() noexcept;
    void mark_stalled() noexcept { had_stall_ = true; }
    void mark_target_completed() noexcept { ++targets_since_anchor_; }

    // 树点命中软锚定：严格守卫 sigma_xy < 0.45 * min_neighbor_dist，防止密植果园误吸邻树。
    bool try_soft_anchor(Vec2d anchor_xy,
                         double min_neighbor_dist_tiles,
                         double alpha = kDefaultSoftAnchorAlpha);

    // M 图亮橙三角硬闭环：清零位置与朝向漂移；当 !pose_.yaw_known 或直行位移与航向偏差 >= 55° 时，
    // 由真实位移反推 W 航向 bearing(prev_anchor, new) + 0.5*walk_dyaw + post_walk_dyaw 并置 yaw_known=true。
    void apply_map_anchor(double x, double y, double yaw_deg,
                          double sigma_xy = 0.15, double sigma_yaw_deg = 3.0,
                          bool yaw_known = true);

private:
    void reset_inference_accumulators() noexcept;

    Pose2D pose_{};
    bool has_anchor_ = false;
    Vec2d anchor_xy_{};
    bool last_yaw_inferred_ = false;

    // 跨 min_dt 节流的运动学预测累计窗口。
    double win_pred_dx_ = 0.0;
    double win_pred_dy_ = 0.0;
    double win_pred_dyaw_ = 0.0;
    bool win_has_pred_ = false;

    // 锚点间直行位移航向反推统计量。
    double walk_sec_ = 0.0;
    double sprint_sec_ = 0.0;
    double cmd_dx_ = 0.0;
    double cmd_dy_ = 0.0;
    double cmd_path_len_ = 0.0;
    double walk_dyaw_deg_ = 0.0;
    double post_walk_dyaw_deg_ = 0.0;
    double walk_after_turn_tiles_ = 0.0;
    double max_abs_move_rel_deg_ = 0.0;
    bool had_stall_ = false;
    int targets_since_anchor_ = 0;
};

enum class ReprobeReason {
    None,
    Stalled,
    JumpFailures,
    TargetMissing,
    SigmaExceeded,
    TargetInterval,
};

struct ReprobeSignals {
    double sigma_xy = 0.0;
    int targets_since_reprobe = 0;
    int consecutive_jump_fails = 0;
    bool stalled = false;
    bool target_missing = false;
};

// 移动端调优的自适应事件驱动 M 图闭环纠偏策略。
class ReprobePolicy {
public:
    static constexpr int kDefaultTargetsPerReprobe = 7;
    static constexpr int kMinTargetsPerReprobe = 3;
    static constexpr int kMaxTargetsPerReprobe = 15;
    static constexpr double kDefaultSigmaThresh = 1.6;

    ReprobePolicy(int targets_per_reprobe = kDefaultTargetsPerReprobe,
                  double sigma_reprobe_thresh = kDefaultSigmaThresh,
                  int jump_fail_thresh = 2);

    int targets_per_reprobe() const { return targets_per_reprobe_; }
    double sigma_reprobe_thresh() const { return sigma_reprobe_thresh_; }
    int jump_fail_thresh() const { return jump_fail_thresh_; }

    ReprobeReason evaluate(const ReprobeSignals& s) const;
    bool should_reprobe(const ReprobeSignals& s) const {
        return evaluate(s) != ReprobeReason::None;
    }

private:
    int targets_per_reprobe_ = kDefaultTargetsPerReprobe;
    double sigma_reprobe_thresh_ = kDefaultSigmaThresh;
    int jump_fail_thresh_ = 2;
};

// 从 M 图默认中心格 (1, 1) 出发，规划 0~2 次定向拖拽直达预测坐标所在视野。
std::vector<MapSwipeCmd> plan_directed_map_swipes(Vec2d predicted_tile_xy,
                                                  const IslandMeta& meta,
                                                  int view_w_px = 1280,
                                                  int view_h_px = 720,
                                                  double safe_margin_ratio = 0.35);

// 定向拖拽未命中时的由内向外螺旋兜底搜索拖拽序列。
std::vector<MapSwipeCmd> plan_spiral_map_swipes(int max_rings = 1,
                                                int view_w_px = 1280,
                                                int view_h_px = 720,
                                                double step_ratio = 0.55);

// 清洗并钳位可能损坏的标定参数：v_walk∈[0.5,8.0]、v_slow_walk∈[0.25,v_walk]、
// v_sprint∈[v_walk,12.0]、deg_per_camera_px∈[0.08,0.45]（非正/非有限回退默认标定）。
void sanitize_calibration(CalibrationData& calib);

// 利用 M 图闭环实测位移/转角对 v_walk 与 deg_per_camera_px 做限幅 EMA 在线微调。
void ema_update_calibration(CalibrationData& calib,
                            double expected_dist_tiles,
                            double measured_dist_tiles,
                            double expected_dyaw_deg,
                            double measured_dyaw_deg,
                            double alpha = 0.25,
                            bool sprinting = false);

} // namespace petit::nav
