#pragma once

#include <string>

#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit {

enum class IlluminantCast {
    Neutral,
    WarmSunset,
    PinkDusk,
    CoolTwilight,
    DarkNight,
};

struct IlluminantEstimate {
    Vec3f mean_bgr{128.0, 128.0, 128.0};
    Vec3f bright_bgr{128.0, 128.0, 128.0};
    IlluminantCast cast = IlluminantCast::Neutral;
    double cast_strength = 0.0;
    bool is_strong_sunset = false;
};

const char* illuminant_cast_to_string(IlluminantCast cast);

// 对齐 MaaPetit illuminant.py：8x INTER_AREA 下采样中央区域并识别强日落色偏。
IlluminantEstimate estimate_scene_illuminant(const ImageView& bgr,
                                             const ImageView& exclude_mask = {});

// Von Kries 对角增益白平衡（对齐 MaaPetit illuminant.py:128-186）。
Image apply_von_kries_gains(const ImageView& bgr,
                            const Vec3f& ref_bgr,
                            double max_gain = 2.6,
                            double strength = 1.0,
                            Vec3f* out_gains = nullptr);

// Bright-Patch 色温归一化：纯单色深夜深海会被保护，避免洗成中性灰。
Image normalize_illuminant_bgr(const ImageView& bgr,
                               bool* out_applied = nullptr,
                               const IlluminantEstimate* estimate = nullptr,
                               const Vec3f* ref_bgr = nullptr,
                               const ImageView& exclude_mask = {},
                               double max_gain = 2.8,
                               double min_cast_strength = 0.14);

// Gray-World 归一化：专用于强橘红日落/朝霞下把暖海面分离为冷蓝。
Image normalize_gray_world_bgr(const ImageView& bgr,
                               const IlluminantEstimate* estimate = nullptr,
                               double max_gain = 2.8,
                               Vec3f* out_gains = nullptr);

// 跨小时巡逻色温 EMA 跟踪器（限制单帧跳变防道具干扰）。
class TemporalIlluminantEMA {
public:
    explicit TemporalIlluminantEMA(double alpha = 0.08, double max_step_ratio = 0.15);

    bool has_ref() const { return has_ref_; }
    const Vec3f& ref_bgr() const { return ref_; }
    void reset() { has_ref_ = false; }
    IlluminantEstimate update(const ImageView& bgr, const ImageView& exclude_mask = {});

private:
    double alpha_ = 0.08;
    double max_step_ratio_ = 0.15;
    bool has_ref_ = false;
    Vec3f ref_{128.0, 128.0, 128.0};
};

// 带 2.0s TTL 缓存的光照估计器（对齐 _REEL_ILLUM_REFRESH_S = 2.0）。
class IlluminantCache {
public:
    static constexpr double kDefaultRefreshIntervalS = 2.0;

    explicit IlluminantCache(double refresh_interval_s = kDefaultRefreshIntervalS);

    const IlluminantEstimate& get(const ImageView& bgr, double now_s,
                                  const ImageView& exclude_mask = {});
    void invalidate();

    int compute_count() const { return compute_count_; }
    bool has_value() const { return has_value_; }

private:
    double refresh_interval_s_ = kDefaultRefreshIntervalS;
    double last_refresh_s_ = -1e9;
    bool has_value_ = false;
    int compute_count_ = 0;
    IlluminantEstimate cached_{};
};

} // namespace petit
