#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include "petit/types.hpp"

namespace petit {

enum class BackendMode {
    Shizuku,
    Root,
    Accessibility,
};

struct BackendCapability {
    BackendMode mode = BackendMode::Shizuku;
    int max_contacts = 5;            // 触点索引 0..max_contacts-1
    bool high_freq_touch = true;     // Shizuku/Root 原生低延迟多指注入
    double red_tap_pulse_s = 0.045;  // 红线温和点按按住时长
    double red_release_s = 0.115;    // 红线温和点按松开时长
    double red_initial_delay_s = 0.060;
    double red_tap_interval_s = 0.160;
    int min_gesture_gap_ms = 0;      // Accessibility 防止 dispatchGesture 队列堆积
};

BackendMode parse_backend_mode(std::string_view value);
const char* backend_mode_to_string(BackendMode mode);
BackendCapability capability_for_backend(BackendMode mode);

// 触控后端纯接口（对接 MaaController 或离线单元测试 Mock）。
class ITouchBackend {
public:
    virtual ~ITouchBackend() = default;

    virtual bool touch_down(int contact, int x, int y, int pressure = 1) = 0;
    virtual bool touch_move(int contact, int x, int y, int pressure = 1) = 0;
    virtual bool touch_up(int contact) = 0;
    virtual bool click(int x, int y, int contact = 0, int pressure = 1) = 0;
    virtual bool swipe(int x1, int y1, int x2, int y2, int duration_ms,
                       int contact = 0, int pressure = 1) = 0;
};

// RAII 触控安全守卫：严格追踪活跃触点 0..4，析构/异常/急停时强制全部释放，防止卡键断线。
class TouchGuard {
public:
    static constexpr int kMaxContacts = 5;

    TouchGuard(ITouchBackend& backend, BackendCapability capability);
    ~TouchGuard() noexcept;

    TouchGuard(const TouchGuard&) = delete;
    TouchGuard& operator=(const TouchGuard&) = delete;

    const BackendCapability& capability() const { return capability_; }

    bool down(int contact, int x, int y, int pressure = 1);
    bool move(int contact, int x, int y, int pressure = 1);
    bool up(int contact);
    bool click(int x, int y, int contact = 0, int pressure = 1);
    bool swipe(int x1, int y1, int x2, int y2, int duration_ms,
               int contact = 0, int pressure = 1);

    // 急停或任务退出时释放所有仍处于按下状态的触点，不抛异常。
    void release_all() noexcept;
    void emergency_stop() noexcept;

    bool is_pressed(int contact) const;
    int active_count() const;
    bool is_stopped() const { return emergency_stopped_; }
    void clear_emergency_stop() { emergency_stopped_ = false; }

private:
    bool valid_contact(int contact) const;

    ITouchBackend& backend_;
    BackendCapability capability_;
    std::array<bool, kMaxContacts> active_{};
    bool emergency_stopped_ = false;
};

} // namespace petit
