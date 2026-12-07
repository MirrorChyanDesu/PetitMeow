#include "petit/touch_guard.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace petit {

BackendMode parse_backend_mode(std::string_view value) {
    std::string lower;
    lower.reserve(value.size());
    for (unsigned char ch : value) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            lower.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (lower == "root") {
        return BackendMode::Root;
    }
    if (lower == "accessibility") {
        return BackendMode::Accessibility;
    }
    return BackendMode::Shizuku;
}

const char* backend_mode_to_string(BackendMode mode) {
    switch (mode) {
    case BackendMode::Shizuku: return "shizuku";
    case BackendMode::Root: return "root";
    case BackendMode::Accessibility: return "accessibility";
    }
    return "shizuku";
}

BackendCapability capability_for_backend(BackendMode mode) {
    BackendCapability cap{};
    cap.mode = mode;
    if (mode == BackendMode::Accessibility) {
        // Android AccessibilityService.dispatchGesture 单次调度存在异步排队开销，
        // 放宽脉冲至 85ms 按住 / 195ms 松开并限制单指，避免手势堆积导致拉线失控。
        cap.max_contacts = 1;
        cap.high_freq_touch = false;
        cap.red_tap_pulse_s = 0.085;
        cap.red_release_s = 0.195;
        cap.red_initial_delay_s = 0.090;
        cap.red_tap_interval_s = 0.280;
        cap.min_gesture_gap_ms = 25;
        return cap;
    }
    // Shizuku / Root 原生 5 指高频注入，对齐 MaaPetit 45ms/115ms 温和点按参数。
    cap.max_contacts = 5;
    cap.high_freq_touch = true;
    cap.red_tap_pulse_s = 0.045;
    cap.red_release_s = 0.115;
    cap.red_initial_delay_s = 0.060;
    cap.red_tap_interval_s = 0.160;
    cap.min_gesture_gap_ms = 0;
    return cap;
}

TouchGuard::TouchGuard(ITouchBackend& backend, BackendCapability capability)
    : backend_(backend), capability_(capability) {
    capability_.max_contacts = std::clamp(capability_.max_contacts, 1, kMaxContacts);
}

TouchGuard::~TouchGuard() noexcept {
    release_all();
}

bool TouchGuard::valid_contact(int contact) const {
    return contact >= 0 && contact < capability_.max_contacts && contact < kMaxContacts;
}

bool TouchGuard::down(int contact, int x, int y, int pressure) {
    if (emergency_stopped_ || !valid_contact(contact)) {
        return false;
    }
    if (active_[static_cast<std::size_t>(contact)]) {
        // 同一触点重复 down 前先安全释放，避免内核多点协议状态错乱。
        up(contact);
    }
    // 先置位再调用：即便底层 touch_down 内部抛异常，析构/急停也会尝试补发 touch_up。
    active_[static_cast<std::size_t>(contact)] = true;
    if (!backend_.touch_down(contact, x, y, pressure)) {
        active_[static_cast<std::size_t>(contact)] = false;
        return false;
    }
    return true;
}

bool TouchGuard::move(int contact, int x, int y, int pressure) {
    if (emergency_stopped_ || !valid_contact(contact) || !active_[static_cast<std::size_t>(contact)]) {
        return false;
    }
    return backend_.touch_move(contact, x, y, pressure);
}

bool TouchGuard::up(int contact) {
    if (contact < 0 || contact >= kMaxContacts) {
        return false;
    }
    if (!active_[static_cast<std::size_t>(contact)]) {
        return true;
    }
    active_[static_cast<std::size_t>(contact)] = false;
    return backend_.touch_up(contact);
}

bool TouchGuard::click(int x, int y, int contact, int pressure) {
    if (emergency_stopped_ || !valid_contact(contact)) {
        return false;
    }
    if (active_[static_cast<std::size_t>(contact)]) {
        up(contact);
    }
    return backend_.click(x, y, contact, pressure);
}

bool TouchGuard::swipe(int x1, int y1, int x2, int y2, int duration_ms, int contact, int pressure) {
    if (emergency_stopped_ || !valid_contact(contact)) {
        return false;
    }
    if (active_[static_cast<std::size_t>(contact)]) {
        up(contact);
    }
    const int safe_dur = std::max(1, duration_ms);
    return backend_.swipe(x1, y1, x2, y2, safe_dur, contact, pressure);
}

void TouchGuard::release_all() noexcept {
    for (int i = 0; i < kMaxContacts; ++i) {
        if (!active_[static_cast<std::size_t>(i)]) {
            continue;
        }
        active_[static_cast<std::size_t>(i)] = false;
        try {
            (void)backend_.touch_up(i);
        } catch (...) {
            // 析构与急停路径严禁抛异常，继续释放剩余触点。
        }
    }
}

void TouchGuard::emergency_stop() noexcept {
    emergency_stopped_ = true;
    release_all();
}

bool TouchGuard::is_pressed(int contact) const {
    if (contact < 0 || contact >= kMaxContacts) {
        return false;
    }
    return active_[static_cast<std::size_t>(contact)];
}

int TouchGuard::active_count() const {
    int n = 0;
    for (bool pressed : active_) {
        n += pressed ? 1 : 0;
    }
    return n;
}

} // namespace petit
