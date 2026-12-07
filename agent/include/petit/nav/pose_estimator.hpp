#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 亮橙等腰朝向三角检测结果（M 图 3-DOF 玩家位姿锚点）。
struct PlayerArrowHit {
    Vec2d centroid_px{};
    Vec2d apex_px{};
    Vec2d foot_px{};
    double yaw_deg = 0.0;     // 0° = 正北 (-y), +90° = 正东 (+x)
    double confidence = 0.0;
    int area_px = 0;
    Rect bbox_px{};
    std::string matched_name;
};

// 好友岛多人场景：对箭头上方白字描边名字 ROI 执行 OCR 的可选回调。
using NameOcrCallback = std::function<std::string(const ImageView& map_bgr, const Rect& name_roi)>;

// 枚举画面中全部满足亮橙等腰三角阈值的候选（H∈[6,21], S>=160, V>=175, LAB_a>=139, LAB_b>=162）。
std::vector<PlayerArrowHit> detect_all_map_player_arrows(const ImageView& map_bgr,
                                                         double arrow_foot_offset_px = 18.0);

// 检测自身玩家亮橙三角：多人同屏时优先 OCR 匹配 self_player_name，次选距 predicted_px 最近。
std::optional<PlayerArrowHit> detect_map_player_arrow(
    const ImageView& map_bgr,
    const NameOcrCallback& name_ocr_cb = {},
    std::string_view self_player_name = {},
    double arrow_foot_offset_px = 18.0,
    std::optional<Vec2d> predicted_px = std::nullopt);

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
    bool valid = false;
};

// 俯视 3D 视觉里程计：屏蔽 HUD / 中心角色 / 动态水面，Hann 相位相关 + 多块匹配 RANSAC。
class VisualOdometry2D {
public:
    explicit VisualOdometry2D(VoConfig cfg = {}) : cfg_(cfg) {}

    VoObservation estimate(const ImageView& prev_frame, const ImageView& cur_frame) const;
    const VoConfig& config() const { return cfg_; }

private:
    Image build_valid_mask(const ImageView& frame) const;
    VoConfig cfg_;
};

// 撞墙/卡死检测器（区分高纹理真卡墙与纯白雪地低纹理 VO 归零，避免雪地误判）。
class StallDetector {
public:
    explicit StallDetector(int trigger_frames = 5,
                           double min_motion_px = 1.2,
                           double min_texture_for_vo = 0.15)
        : trigger_frames_(trigger_frames),
          min_motion_px_(min_motion_px),
          min_texture_for_vo_(min_texture_for_vo) {}

    void reset() { stuck_count_ = 0; }
    bool update(bool commanding_move, const VoObservation& vo);
    bool is_stalled() const { return stuck_count_ >= trigger_frames_; }
    int stuck_count() const { return stuck_count_; }

private:
    int trigger_frames_ = 5;
    double min_motion_px_ = 1.2;
    double min_texture_for_vo_ = 0.15;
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

// 多源融合 2D 位姿估计器：R(cam_yaw) 运动学 + 雪地自适应 VO 融合 + 树点软锚定守卫。
class PoseEstimator2D {
public:
    static constexpr double kSoftAnchorGuardRatio = 0.45;
    static constexpr double kDefaultSoftAnchorAlpha = 0.60;

    void reset(double x, double y, double yaw_deg,
               double sigma_xy = 0.25, double sigma_yaw_deg = 5.0);

    const Pose2D& pose() const { return pose_; }

    Pose2D predict_and_fuse(const MotionCommand& cmd,
                            const VoObservation* vo,
                            const CalibrationData& calib);

    // 树点命中软锚定：严格守卫 sigma_xy < 0.45 * min_neighbor_dist，防止密植果园误吸邻树。
    bool try_soft_anchor(Vec2d anchor_xy,
                         double min_neighbor_dist_tiles,
                         double alpha = kDefaultSoftAnchorAlpha);

    // M 图亮橙三角硬闭环：清零位置与朝向漂移。
    void apply_map_anchor(double x, double y, double yaw_deg,
                          double sigma_xy = 0.15, double sigma_yaw_deg = 3.0);

private:
    Pose2D pose_{};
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

struct MapSwipeCmd {
    Point from{};
    Point to{};
    int duration_ms = 260;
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

// 利用 M 图闭环实测位移/转角对 v_walk 与 deg_per_camera_px 做限幅 EMA 在线微调。
void ema_update_calibration(CalibrationData& calib,
                            double expected_dist_tiles,
                            double measured_dist_tiles,
                            double expected_dyaw_deg,
                            double measured_dyaw_deg,
                            double alpha = 0.25,
                            bool sprinting = false);

} // namespace petit::nav
