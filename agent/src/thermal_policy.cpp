#include "petit/thermal_policy.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#include "petit/json_lite.hpp"

namespace petit {

ThermalPolicy::ThermalPolicy(std::filesystem::path state_file, double refresh_interval_s)
    : state_file_(std::move(state_file)),
      refresh_interval_s_(std::max(0.05, refresh_interval_s)) {}

ThermalPolicy ThermalPolicy::from_environment() {
    std::filesystem::path path;
    if (const char* env_path = std::getenv("PETIT_THERMAL_STATE_FILE");
        env_path != nullptr && env_path[0] != '\0') {
        path = std::filesystem::path(env_path);
    }
    return ThermalPolicy(std::move(path));
}

bool ThermalPolicy::poll_now(std::string* out_error) {
    if (state_file_.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(state_file_, ec) || ec) {
        return false;
    }
    std::ifstream ifs(state_file_, std::ios::binary);
    if (!ifs.is_open()) {
        if (out_error) {
            *out_error = "无法打开温控状态文件: " + state_file_.string();
        }
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto parsed = parse_json(oss.str());
    if (!parsed.ok() || !parsed.value.is_object()) {
        // App 侧并发覆写时可能出现短暂半写入，保留上次有效状态避免误停机。
        if (out_error) {
            *out_error = "解析温控状态文件失败: " + parsed.error;
        }
        return false;
    }

    const JsonValue& root = parsed.value;
    ThermalState next{};
    next.valid = true;
    bool has_temp = false;
    if (const auto* tv = root.find("temp_c"); tv && tv->is_number()) {
        next.temp_c = tv->as_double();
        has_temp = true;
    }
    if (const auto* uv = root.find("updated_ms"); uv && uv->is_number()) {
        next.updated_ms = uv->as_int64();
    }
    const std::string level_str = root.find("level") ? root.find("level")->as_string_or("normal") : "normal";
    if (level_str == "pause" || next.temp_c >= kPauseTempC) {
        next.level = ThermalLevel::Pause;
        next.fps_scale = 0.0;
    } else if (level_str == "throttle" || next.temp_c >= kThrottleTempC) {
        next.level = ThermalLevel::Throttle;
        double fs = 0.5;
        if (const auto* fv = root.find("fps_scale"); fv && fv->is_number()) {
            fs = std::clamp(fv->as_double(), 0.1, 1.0);
        }
        next.fps_scale = fs;
    } else if (has_temp && state_.valid && state_.level != ThermalLevel::Normal &&
               next.temp_c > kRecoverTempC) {
        // 迟滞恢复：处于 Throttle/Pause 后需降至 <= 41.5°C 才恢复全速 Normal，避免 44°C 附近抖动。
        next.level = ThermalLevel::Throttle;
        double fs = 0.5;
        if (const auto* fv = root.find("fps_scale"); fv && fv->is_number()) {
            fs = std::clamp(fv->as_double(), 0.1, 0.5);
        } else if (state_.level == ThermalLevel::Throttle && state_.fps_scale > 0.0) {
            fs = std::clamp(state_.fps_scale, 0.1, 0.5);
        }
        next.fps_scale = fs;
    } else {
        next.level = ThermalLevel::Normal;
        double fs = 1.0;
        if (const auto* fv = root.find("fps_scale"); fv && fv->is_number()) {
            fs = std::clamp(fv->as_double(), 0.1, 1.0);
        }
        next.fps_scale = fs;
    }

    state_ = next;
    return true;
}

bool ThermalPolicy::poll_if_due(double now_s, std::string* out_error) {
    if (now_s - last_poll_s_ < refresh_interval_s_) {
        return false;
    }
    last_poll_s_ = now_s;
    return poll_now(out_error);
}

double ThermalPolicy::base_fps(ActivityPhase phase) {
    switch (phase) {
    case ActivityPhase::Idle: return kFpsIdle;
    case ActivityPhase::Dialogue: return kFpsDialogue;
    case ActivityPhase::WaitBite: return kFpsWaitBite;
    case ActivityPhase::Reel: return kFpsReel;
    }
    return kFpsIdle;
}

double ThermalPolicy::target_fps(ActivityPhase phase) const {
    if (state_.level == ThermalLevel::Pause) {
        return 0.0;
    }
    const double base = base_fps(phase);
    const double scale = (state_.level == ThermalLevel::Throttle)
                             ? std::clamp(state_.fps_scale, 0.1, 1.0)
                             : std::clamp(state_.fps_scale > 0.0 ? state_.fps_scale : 1.0, 0.1, 1.0);
    return std::max(0.5, base * scale);
}

double ThermalPolicy::frame_interval_s(ActivityPhase phase) const {
    const double fps = target_fps(phase);
    if (fps <= 0.0) {
        return 0.0;
    }
    return 1.0 / fps;
}

} // namespace petit
