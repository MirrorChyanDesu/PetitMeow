#pragma once

#include <cmath>
#include <string_view>

#include "petit/coord_mapper.hpp"
#include "petit/touch_guard.hpp"
#include "petit/types.hpp"

namespace petit {

class IClock;

// 多指并发虚拟摇杆与视角控制器（基于 TouchGuard RAII 安全守卫）：
// - Native (Shizuku / Root): contact 0 左手摇杆持续推杆、contact 1 右手视角平滑滑动、contact 2 动作点击并发。
// - Accessibility (无障碍): 自动降级为分段单指短步走 / 停步转视角，绝不发出冲突的 contact >= 1。
class VirtualJoystick {
public:
    static constexpr int kMoveContact = 0;
    static constexpr int kCameraContact = 1;
    static constexpr int kActionContact = 2;
    static constexpr double kDefaultRadius720 = 96.0;
    static constexpr double kPi = 3.14159265358979323846;

    VirtualJoystick(TouchGuard& touch,
                    const CoordMapper& mapper,
                    IClock& clock,
                    double radius_720 = kDefaultRadius720);
    ~VirtualJoystick() noexcept;

    VirtualJoystick(const VirtualJoystick&) = delete;
    VirtualJoystick& operator=(const VirtualJoystick&) = delete;

    bool is_multitouch() const;
    bool is_moving() const { return moving_; }
    double current_angle_rad() const { return current_angle_; }
    double current_magnitude() const { return current_mag_; }
    Point center() const;
    double radius_px() const;

    // 推杆至任意屏幕角 (angle_rad: 0=右, +PI/2=下, -PI/2=上, PI=左; magnitude ∈ [0, 1])。
    // 大角度掉头 (>110°) 时自动经由圆心平滑过渡，避免角色原地顿挫。
    bool push(double angle_rad, double magnitude = 1.0);
    bool push_direction(double dx_norm, double dy_norm);
    bool walk_forward(double magnitude = 1.0) { return push(-kPi * 0.5, magnitude); }
    bool walk_backward(double magnitude = 1.0) { return push(kPi * 0.5, magnitude); }
    bool strafe_left(double magnitude = 1.0) { return push(kPi, magnitude); }
    bool strafe_right(double magnitude = 1.0) { return push(0.0, magnitude); }

    // 释放左手摇杆；release_all 同时释放 contact 0/1/2。
    void release_move() noexcept;
    void release_all() noexcept;

    // 固定时长移动：Native 持续推杆，Accessibility 拆分为 <= 0.45s 单指短步 swipe。
    bool step_move(double angle_rad, double magnitude, double duration_s, bool release_after = true);

    // 右手视角滑动（dx_720 / dy_720 为 720p 基准像素增量），步进插值防视角跳变。
    // Accessibility 模式下自动先松开摇杆，用 contact 0 滑动后再按 resume_move 决定是否恢复。
    bool drag_camera(double dx_720,
                     double dy_720,
                     int steps = 4,
                     double step_delay_s = 0.015,
                     bool resume_move = true);

    // 动作/跳跃/冲刺/拾取点击：Native 走 contact 2 并发，Accessibility 暂释摇杆后走 contact 0。
    bool tap_action(const Point& pt, double hold_s = 0.04, bool resume_move = true);
    bool tap_slot(std::string_view point_slot, double hold_s = 0.04, bool resume_move = true);

private:
    Point stick_target(double angle_rad, double magnitude) const;
    void wait_accessibility_gap();
    static double angle_diff_abs(double a, double b);

    TouchGuard& touch_;
    const CoordMapper& mapper_;
    IClock& clock_;
    double radius_720_ = kDefaultRadius720;

    bool moving_ = false;
    double current_angle_ = -kPi * 0.5;
    double current_mag_ = 0.0;
};

} // namespace petit
