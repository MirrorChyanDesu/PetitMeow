#include "petit/virtual_joystick.hpp"

#include <algorithm>
#include <cmath>

#include "petit/tasks.hpp"

namespace petit {

VirtualJoystick::VirtualJoystick(TouchGuard& touch,
                                 const CoordMapper& mapper,
                                 IClock& clock,
                                 double radius_720)
    : touch_(touch),
      mapper_(mapper),
      clock_(clock),
      radius_720_(std::clamp(radius_720, 24.0, 220.0)) {}

VirtualJoystick::~VirtualJoystick() noexcept {
    release_all();
}

bool VirtualJoystick::is_multitouch() const {
    const auto& cap = touch_.capability();
    return cap.mode != BackendMode::Accessibility && cap.high_freq_touch && cap.max_contacts >= 3;
}

Point VirtualJoystick::center() const {
    return mapper_.point("joystick_center");
}

double VirtualJoystick::radius_px() const {
    return std::max(12.0, radius_720_ * mapper_.scale());
}

Point VirtualJoystick::stick_target(double angle_rad, double magnitude) const {
    const Point c = center();
    const double m = std::clamp(magnitude, 0.0, 1.0);
    const double r = radius_px() * m;
    const int tx = std::clamp(static_cast<int>(std::lround(c.x + std::cos(angle_rad) * r)),
                              0,
                              mapper_.frame_width());
    const int ty = std::clamp(static_cast<int>(std::lround(c.y + std::sin(angle_rad) * r)),
                              0,
                              mapper_.frame_height());
    return {tx, ty};
}

void VirtualJoystick::wait_accessibility_gap() {
    const int gap_ms = touch_.capability().min_gesture_gap_ms;
    if (gap_ms > 0) {
        clock_.sleep_s(static_cast<double>(gap_ms) / 1000.0);
    }
}

double VirtualJoystick::angle_diff_abs(double a, double b) {
    double d = std::fmod(a - b, 2.0 * kPi);
    if (d > kPi) d -= 2.0 * kPi;
    if (d < -kPi) d += 2.0 * kPi;
    return std::abs(d);
}

bool VirtualJoystick::push(double angle_rad, double magnitude) {
    const double mag = std::clamp(magnitude, 0.0, 1.0);
    if (mag < 0.02) {
        release_move();
        return true;
    }

    const Point c = center();
    const Point tgt = stick_target(angle_rad, mag);

    if (!is_multitouch()) {
        // 无障碍模式仅允许单指短步，避免长按不释放阻塞 dispatchGesture 队列。
        wait_accessibility_gap();
        const bool ok = touch_.swipe(c.x, c.y, tgt.x, tgt.y, 260, kMoveContact);
        moving_ = false;
        current_angle_ = angle_rad;
        current_mag_ = mag;
        return ok;
    }

    if (!moving_ || !touch_.is_pressed(kMoveContact)) {
        if (!touch_.down(kMoveContact, c.x, c.y)) {
            moving_ = false;
            return false;
        }
        // 先经中点推出，确保游戏摇杆死区平滑激活。
        const Point mid{(c.x + tgt.x) / 2, (c.y + tgt.y) / 2};
        (void)touch_.move(kMoveContact, mid.x, mid.y);
        clock_.sleep_s(0.012);
        const bool ok = touch_.move(kMoveContact, tgt.x, tgt.y);
        moving_ = ok;
        if (ok) {
            current_angle_ = angle_rad;
            current_mag_ = mag;
        }
        return ok;
    }

    // 掉头角度 > 110° 时先回中再推向新方向，避免角色动画锁死或原地抖动。
    constexpr double kSmoothTurnRad = 110.0 * kPi / 180.0;
    if (current_mag_ > 0.25 && angle_diff_abs(angle_rad, current_angle_) > kSmoothTurnRad) {
        (void)touch_.move(kMoveContact, c.x, c.y);
        clock_.sleep_s(0.015);
        const Point mid{(c.x + tgt.x) / 2, (c.y + tgt.y) / 2};
        (void)touch_.move(kMoveContact, mid.x, mid.y);
        clock_.sleep_s(0.012);
    }

    const bool ok = touch_.move(kMoveContact, tgt.x, tgt.y);
    if (ok) {
        current_angle_ = angle_rad;
        current_mag_ = mag;
    }
    return ok;
}

bool VirtualJoystick::push_direction(double dx_norm, double dy_norm) {
    const double mag = std::hypot(dx_norm, dy_norm);
    if (mag < 0.02) {
        release_move();
        return true;
    }
    return push(std::atan2(dy_norm, dx_norm), std::min(1.0, mag));
}

void VirtualJoystick::release_move() noexcept {
    moving_ = false;
    current_mag_ = 0.0;
    try {
        (void)touch_.up(kMoveContact);
    } catch (...) {
    }
}

void VirtualJoystick::release_all() noexcept {
    moving_ = false;
    current_mag_ = 0.0;
    try {
        (void)touch_.up(kMoveContact);
        (void)touch_.up(kCameraContact);
        (void)touch_.up(kActionContact);
    } catch (...) {
    }
}

bool VirtualJoystick::step_move(double angle_rad, double magnitude, double duration_s, bool release_after) {
    const double dur = std::max(0.0, duration_s);
    const double mag = std::clamp(magnitude, 0.0, 1.0);
    if (dur <= 0.0 || mag < 0.02) {
        if (release_after) release_move();
        return true;
    }

    if (!is_multitouch()) {
        // 无障碍模式：拆分为 <= 450ms 的分段单指短步走，绝不占用并发触点。
        const Point c = center();
        const Point tgt = stick_target(angle_rad, mag);
        double remaining = dur;
        bool all_ok = true;
        while (remaining > 1e-4 && !touch_.is_stopped()) {
            const double seg = std::min(remaining, 0.45);
            const int seg_ms = std::clamp(static_cast<int>(std::lround(seg * 1000.0)), 60, 450);
            wait_accessibility_gap();
            if (!touch_.swipe(c.x, c.y, tgt.x, tgt.y, seg_ms, kMoveContact)) {
                all_ok = false;
                break;
            }
            clock_.sleep_s(seg);
            remaining -= seg;
        }
        moving_ = false;
        current_angle_ = angle_rad;
        current_mag_ = 0.0;
        return all_ok;
    }

    if (!push(angle_rad, mag)) {
        return false;
    }
    clock_.sleep_s(dur);
    if (release_after) {
        release_move();
    }
    return true;
}

bool VirtualJoystick::drag_camera(double dx_720,
                                  double dy_720,
                                  int steps,
                                  double step_delay_s,
                                  bool resume_move) {
    if (std::abs(dx_720) < 1.0 && std::abs(dy_720) < 1.0) {
        return true;
    }
    const double s = mapper_.scale();
    const Rect safe = mapper_.safe_rect();
    const Point origin = mapper_.point("camera_drag_center");

    // 实机虚拟屏 (1280x720) 测得水平视角拖拽灵敏度约 ~5.0 px/deg；
    // 单段位移严格限幅在 |dx| <= 220*s, |dy| <= 130*s，超出时自动拆分为多段回中滑动，
    // 防止从 (660,290) 拖入左下摇杆 (x<=390) 或右侧动作键/边缘返回手势区。
    constexpr double kMaxSegDx720 = 220.0;
    constexpr double kMaxSegDy720 = 130.0;
    const int seg_count = std::max(
        1,
        static_cast<int>(std::ceil(std::max(std::abs(dx_720) / kMaxSegDx720,
                                            std::abs(dy_720) / kMaxSegDy720))));
    const int max_px_x = std::max(1, static_cast<int>(std::floor(kMaxSegDx720 * s)));
    const int max_px_y = std::max(1, static_cast<int>(std::floor(kMaxSegDy720 * s)));
    const int seg_dx = std::clamp(static_cast<int>(std::lround((dx_720 / seg_count) * s)), -max_px_x, max_px_x);
    const int seg_dy = std::clamp(static_cast<int>(std::lround((dy_720 / seg_count) * s)), -max_px_y, max_px_y);

    // 限制单次滑动起终点在安全区内，防止触边触发系统返回手势。
    const int x0 = std::clamp(origin.x, safe.x + 8, std::max(safe.x + 8, safe.right() - 8));
    const int y0 = std::clamp(origin.y, safe.y + 8, std::max(safe.y + 8, safe.bottom() - 8));
    const int x1 = std::clamp(x0 + seg_dx, safe.x + 8, std::max(safe.x + 8, safe.right() - 8));
    const int y1 = std::clamp(y0 + seg_dy, safe.y + 8, std::max(safe.y + 8, safe.bottom() - 8));
    const int n_steps = std::clamp(steps, 1, 20);
    const double delay = std::clamp(step_delay_s, 0.004, 0.08);

    if (!is_multitouch()) {
        // 无障碍降级：停步 -> 单指 contact 0 分段回中滑动 -> 必要时继续短步（不发 contact 1）。
        const bool was_moving = moving_;
        const double saved_angle = current_angle_;
        const double saved_mag = current_mag_;
        if (was_moving || touch_.is_pressed(kMoveContact)) {
            release_move();
        }
        const int dur_ms = std::clamp(static_cast<int>(std::lround(n_steps * delay * 1000.0)) + 80, 90, 420);
        bool ok = true;
        for (int seg = 0; seg < seg_count && !touch_.is_stopped(); ++seg) {
            wait_accessibility_gap();
            if (!touch_.swipe(x0, y0, x1, y1, dur_ms, kMoveContact)) {
                ok = false;
                break;
            }
        }
        wait_accessibility_gap();
        if (ok && resume_move && was_moving && saved_mag >= 0.02) {
            (void)push(saved_angle, saved_mag);
        }
        return ok;
    }

    bool ok = true;
    for (int seg = 0; seg < seg_count && !touch_.is_stopped(); ++seg) {
        if (!touch_.down(kCameraContact, x0, y0)) {
            return false;
        }
        for (int i = 1; i <= n_steps; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(n_steps);
            const int mx = static_cast<int>(std::lround(x0 + (x1 - x0) * t));
            const int my = static_cast<int>(std::lround(y0 + (y1 - y0) * t));
            if (!touch_.move(kCameraContact, mx, my)) {
                ok = false;
                break;
            }
            clock_.sleep_s(delay);
        }
        (void)touch_.up(kCameraContact);
        if (!ok) break;
        if (seg + 1 < seg_count) {
            clock_.sleep_s(0.02);
        }
    }
    return ok;
}

bool VirtualJoystick::tap_action(const Point& pt, double hold_s, bool resume_move) {
    const double hold = std::clamp(hold_s, 0.01, 0.5);
    if (!is_multitouch()) {
        const bool was_moving = moving_;
        const double saved_angle = current_angle_;
        const double saved_mag = current_mag_;
        if (was_moving || touch_.is_pressed(kMoveContact)) {
            release_move();
        }
        wait_accessibility_gap();
        const bool ok = touch_.click(pt.x, pt.y, kMoveContact);
        wait_accessibility_gap();
        if (ok && resume_move && was_moving && saved_mag >= 0.02) {
            (void)push(saved_angle, saved_mag);
        }
        return ok;
    }

    if (!touch_.down(kActionContact, pt.x, pt.y)) {
        return false;
    }
    clock_.sleep_s(hold);
    return touch_.up(kActionContact);
}

bool VirtualJoystick::tap_slot(std::string_view point_slot, double hold_s, bool resume_move) {
    return tap_action(mapper_.point(point_slot), hold_s, resume_move);
}

} // namespace petit
