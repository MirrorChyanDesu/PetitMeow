#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace petit {

enum class ThermalLevel {
    Normal,
    Throttle,
    Pause,
};

enum class ActivityPhase {
    Idle,
    Dialogue,
    WaitBite,
    Reel,
};

struct ThermalState {
    ThermalLevel level = ThermalLevel::Normal;
    double temp_c = 0.0;
    double fps_scale = 1.0;
    std::int64_t updated_ms = 0;
    bool valid = false;
};

// 读取 PETIT_THERMAL_STATE_FILE 并输出动态帧率与停机建议。
// 遵循 Decision 5：>=44°C throttle (fps_scale=0.5)，>=47°C pause，<=41.5°C recover。
class ThermalPolicy {
public:
    static constexpr double kFpsIdle = 2.5;
    static constexpr double kFpsDialogue = 2.5;
    static constexpr double kFpsWaitBite = 18.0;
    static constexpr double kFpsReel = 26.0;
    static constexpr double kThrottleTempC = 44.0;
    static constexpr double kPauseTempC = 47.0;
    static constexpr double kRecoverTempC = 41.5;

    explicit ThermalPolicy(std::filesystem::path state_file = {},
                           double refresh_interval_s = 1.0);

    static ThermalPolicy from_environment();

    // 强制读取一次状态文件；文件不存在时保持 Normal，格式损坏时保留上次有效状态并记录错误。
    bool poll_now(std::string* out_error = nullptr);
    // 节流刷新：距上次读取超过 refresh_interval_s 才访问磁盘。
    bool poll_if_due(double now_s, std::string* out_error = nullptr);

    void set_state_for_test(const ThermalState& state) { state_ = state; }
    const ThermalState& state() const { return state_; }
    const std::filesystem::path& state_file() const { return state_file_; }

    bool should_pause() const { return state_.level == ThermalLevel::Pause; }
    bool is_throttled() const { return state_.level == ThermalLevel::Throttle; }

    static double base_fps(ActivityPhase phase);
    double target_fps(ActivityPhase phase) const;
    double frame_interval_s(ActivityPhase phase) const;

private:
    std::filesystem::path state_file_;
    double refresh_interval_s_ = 1.0;
    double last_poll_s_ = -1e9;
    ThermalState state_{};
};

} // namespace petit
