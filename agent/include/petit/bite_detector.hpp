#pragma once

#include <array>
#include <optional>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/types.hpp"

namespace petit {

struct BiteHit {
    Rect box;
    double cc_score = 0.0;
    double sq_score = 0.0;
    double scale = 1.0;
    bool from_dim_mode = false;
    bool from_pyramid = false;
};

// 诊断统计：供性能监控与单测验证「亮金铺屏绝不触发全分辨率全图回退」。
struct BiteDetectStats {
    bool used_dim_mode = false;
    bool used_pyramid_fallback = false;
    bool used_full_frame_full_res = false;
    int candidate_boxes = 0;
    int coarse_peaks = 0;
    int searched_area_px = 0;
};

// 超快 HSV 等咬钩门控结果（总采样严格 < 2,000 px，目标耗时 < 0.2 ms/frame）。
struct BiteGateResult {
    bool triggered = false;
    bool ring_triggered = false;
    bool ring_confirmed = false;
    bool bobber_triggered = false;
    double gold_ring_ratio = 0.0;
    double bobber_gold_ratio = 0.0;
    double bobber_bright_ratio = 0.0;
    int bobber_gold_hits = 0;
    int sampled_pixels = 0;
    double elapsed_ms = 0.0;
};

class BiteDetector {
public:
    static constexpr double kCcThreshold = 0.78;
    static constexpr double kSqThreshold = 0.70;
    static constexpr double kCoarseMargin = 0.14; // coarse_thresh = 0.64
    static constexpr double kGoldRingRatioThreshold = 0.55;
    static constexpr double kGoldRingGateThreshold = 0.25;
    static constexpr double kGoldRingMaxInnerRatio = 0.35;
    static constexpr int kGateMaxSampledPixels = 1999;
    static constexpr std::array<double, 8> kScales = {0.72, 0.80, 0.88, 0.96, 1.00, 1.08, 1.18, 1.30};

    BiteDetector() = default;

    // 设置原始 1280x720 基准 bite_icon.png (21x22 BGR24) 并预构建多尺度及 0.5x 金字塔模板。
    bool set_template(const Image& template_bgr, double ui_scale = 1.0);
    Result<bool> load_from_resolver(const ResourceResolver& resolver, double ui_scale = 1.0);

    // 若屏幕缩放因子变化则自动重建模板金字塔。
    void ensure_ui_scale(double ui_scale);
    bool ready() const { return !base_template_.empty() && !templates_full_.empty(); }
    int max_template_dim() const { return max_bite_dim_; }

    std::optional<BiteHit> detect(const ImageView& frame,
                                  const CoordMapper& mapper,
                                  BiteDetectStats* out_stats = nullptr);

    // WaitBite 超快 HSV 门控：采样主动作钮外圈亮金环 + 紧凑浮标邻域（或无 hint 时稀疏网格），总计 < 2,000 px。
    static BiteGateResult evaluate_bite_gate(const ImageView& frame_bgr,
                                             const CoordMapper& mapper,
                                             std::optional<Point> bobber_hint = std::nullopt);

    // 手机端等咬钩兜底判据：检测主动作大圆钮外圈亮金脉冲环占比（36 点采样，排除实心亮金铺屏）。
    static double cast_button_gold_ring_ratio(const ImageView& frame_bgr, const CoordMapper& mapper);
    static bool detect_cast_button_gold_ring(const ImageView& frame_bgr, const CoordMapper& mapper);

private:
    struct ScaledTemplate {
        double scale = 1.0;
        Image bgr;
    };

    void rebuild_pyramid(double ui_scale);
    std::optional<BiteHit> match_in_crop(const ImageView& crop,
                                         int offset_x,
                                         int offset_y,
                                         std::optional<BiteHit> current_best,
                                         bool from_dim,
                                         bool from_pyramid) const;

    Image base_template_;
    double built_ui_scale_ = 0.0;
    int max_bite_dim_ = 0;
    Image ellipse_kernel_15_;
    std::vector<ScaledTemplate> templates_full_;
    std::vector<ScaledTemplate> templates_half_;
};

// 自由函数便捷入口：直接转发至 BiteDetector::evaluate_bite_gate。
inline BiteGateResult evaluate_bite_gate(const ImageView& frame_bgr,
                                         const CoordMapper& mapper,
                                         std::optional<Point> bobber_hint = std::nullopt) {
    return BiteDetector::evaluate_bite_gate(frame_bgr, mapper, bobber_hint);
}

} // namespace petit
