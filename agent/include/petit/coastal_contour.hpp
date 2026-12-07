#pragma once

#include <optional>
#include <string>
#include <vector>

#include "petit/image.hpp"
#include "petit/types.hpp"
#include "petit/water_vision.hpp"

namespace petit {

// 2D 欧氏距离场等高线纯追踪规划结果（坐标均归一化到 1280x720 基准）。
struct Contour2DPlan {
    OceanSide ocean_side = OceanSide::None;
    double bearing_deg = 0.0;         // [-180, +180]：>0 右转，<0 左转
    double preview_bearing_deg = 0.0; // 远处 280px 弯道前瞻偏角
    double dist_to_lane_px = 0.0;     // 角色到等高线巡逻轨最近欧氏距离（720p 像素）
    double player_ocean_dist_px = 0.0;// 角色到最近海面/木码头边界欧氏距离（720p 像素）
    double target_x_720 = 640.0;
    double target_y_720 = 420.0;
    double nearest_x_720 = 640.0;
    double nearest_y_720 = 420.0;
    double preview_x_720 = 640.0;
    double preview_y_720 = 420.0;
    double arc_ahead_px = 0.0;
};

struct Contour2DSteerStep {
    bool need_pivot = false;
    bool turning_seaward = false;
    int dx = 0;
};

// 纯 C++20 Felzenszwalb 两遍精确 L2 欧氏距离变换（O(W*H)）。
// 输入二值障碍掩膜（非 0 为障碍/水域，0 为可通行陆地），返回每像素到最近障碍像素的精确欧氏距离。
std::vector<float> compute_edt_l2(const ImageView& blocked_mask);

// 基于 2D 距离场等高线与有向弧长纯追踪计算海岸巡逻目标（兼容 320x180 工作掩膜或 1280x720 全尺寸掩膜）。
// 自动过滤未触屏边的内陆孤立水洼/蓝礁假海面；若等高线为空自动降级至 0.55*d_target。
std::optional<Contour2DPlan> plan_coastal_contour_2d(
    const ImageView& ocean_mask,
    OceanSide ocean_side,
    const ImageView& pier_mask = {},
    double desired_offset_px_720 = 55.0,
    double lookahead_px_720 = 165.0,
    double preview_px_720 = 280.0,
    double player_x_720 = 640.0,
    double player_y_720 = 420.0);

// 2D 等高线纯追踪转向律（|b|>55° 原地转向；|b|<=5.5° 死区；抗摆动与持续过弯增益自适应）。
Contour2DSteerStep contour_2d_steer_step(OceanSide ocean_side,
                                         double bearing_deg,
                                         double last_bearing_deg);

// 传统 1D 海岸偏移转向律（海侧急弯 >165px 提前原地转向；持续过弯 0.42 增益；反号抖动 0.20 阻尼）。
Contour2DSteerStep legacy_1d_steer_step(OceanSide ocean_side,
                                        double err_x,
                                        double last_err_x);

// 脚前直行走廊门控的 90° 内凹海湾转向覆盖：仅在脚前直行走廊与前方海面同时受阻时输出 ±230px 原地过弯，
// 常规远海 fr>=0.68 仅温和偏航 ±165px（不中断步行）。
double apply_concave_bay_steering(OceanSide ocean_side,
                                  double err_x,
                                  double front_ocean_ratio,
                                  double ahead_corridor_water_ratio,
                                  double inward_bend_px);

// 视角旋转半角弧线前向位移还原（防止沿弯岸平滑弧线巡逻被误判原地停滞）。
double curved_forward_progress_px(double dx_px, double dy_px, double angle_deg);

// ---- S-curve 平滑 180° 掉头伺服（纯状态机，零 I/O） ----

enum class SmoothTurnAction {
    Backoff,
    Yaw,
    Rollback,
    Locked,
    Fallback,
};

struct SmoothTurnConfig {
    double backoff_s = 0.48; // 长于角色原地转身动画，确保真正退离岩壁/弯角
    int ramp_end_dx = 180;
    int ramp_min_dx = 75;
    int ramp_max_dx = 95;
    int cruise_end_dx = 620;
    int cruise_dx = 130;
    int late_search_dx = 110;
    int converge_start_dx = 560;
    int fine_min_dx = 35;
    int fine_max_dx = 85;
    double fine_kp = 0.30;
    int reverse_min_dx = 35;
    int reverse_max_dx = 55;
    int max_reverse_adjusts = 3;
    int min_turn_dx = 580;
    int max_total_dx = 2100;
    double max_duration_s = 4.8;
    double min_ocean_ratio = 0.04;
    double tight_err_px = 95.0;
    double edge_err_px = 125.0;
    int edge_confirm_frames = 2;
    double max_ahead_water = 0.28;
    int rollback_max_step_dx = 105;
};

struct SmoothTurnStep {
    SmoothTurnAction action = SmoothTurnAction::Fallback;
    int yaw_dx = 0;
    double backoff_s = 0.0;
    OceanSide target_side = OceanSide::None;
    int net_yaw_dx = 0;
};

class SmoothTurnServo {
public:
    explicit SmoothTurnServo(OceanSide old_ocean_side,
                             SmoothTurnConfig cfg = {},
                             bool close_to_rock = true);

    int net_yaw_dx() const noexcept { return net_yaw_dx_; }
    OceanSide target_side() const noexcept { return new_side_; }

    SmoothTurnStep step(double now_s,
                        OceanSide obs_side,
                        double ocean_ratio,
                        bool has_ahead_coast,
                        std::optional<double> steer_err_x,
                        double ahead_water_ratio);

private:
    SmoothTurnStep enter_rollback();
    SmoothTurnStep step_rollback();
    std::optional<int> compute_s_curve_dx(OceanSide obs_side,
                                          bool has_ahead_coast,
                                          std::optional<double> steer_err_x);

    OceanSide old_side_ = OceanSide::None;
    OceanSide new_side_ = OceanSide::None;
    int turn_sign_ = -1;
    SmoothTurnConfig cfg_{};

    SmoothTurnAction stage_ = SmoothTurnAction::Yaw;
    int net_yaw_dx_ = 0;
    int max_progress_dx_ = 0;
    int total_abs_dx_ = 0;
    int reverse_adjusts_ = 0;
    int edge_confirm_streak_ = 0;
    std::optional<double> start_s_;
    bool has_best_target_ = false;
    double best_target_score_ = -1e18;
    int best_target_yaw_ = 0;
    OceanSide best_target_side_ = OceanSide::None;
    int rollback_goal_yaw_ = 0;
    OceanSide rollback_goal_side_ = OceanSide::None;
    OceanSide locked_side_ = OceanSide::None;
};

} // namespace petit
