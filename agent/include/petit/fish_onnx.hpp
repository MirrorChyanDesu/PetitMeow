#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit {

struct LetterboxInfo {
    int input_size = 640;
    int resized_w = 0;
    int resized_h = 0;
    int pad_x = 0;
    int pad_y = 0;
    double scale = 1.0;
    int src_w = 0;
    int src_h = 0;
};

struct RawYoloTensor {
    int dim0 = 1;
    int dim1 = 0;
    int dim2 = 0;
    std::vector<float> data;
};

// M5 9 类统一检测标签（索引 0..2 与旧 3 类 fish_n_640.onnx 完全兼容）。
inline constexpr std::array<std::string_view, 9> kDefaultMultiClassLabels = {
    "fish",
    "bobber_idle",
    "bobber_bite",
    "coral",
    "shell",
    "bug",
    "tree_plain",
    "tree_fruit",
    "building",
};

inline constexpr std::array<std::string_view, 3> kLegacyFishLabels = {
    "fishA",
    "yupiao",
    "yupiao2",
};

inline std::vector<std::string> default_multiclass_label_list() {
    std::vector<std::string> out;
    out.reserve(kDefaultMultiClassLabels.size());
    for (std::string_view sv : kDefaultMultiClassLabels) {
        out.emplace_back(sv);
    }
    return out;
}

inline std::vector<std::string> legacy_fish_label_list() {
    std::vector<std::string> out;
    out.reserve(kLegacyFishLabels.size());
    for (std::string_view sv : kLegacyFishLabels) {
        out.emplace_back(sv);
    }
    return out;
}

struct MultiClassDetection {
    int class_id = -1;
    std::string label;
    Rect box{};
    float score = 0.0f;
};

struct FishDetection {
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;
    double score = 0.0;
    int class_id = 0;

    double width() const { return x2 - x1; }
    double height() const { return y2 - y1; }
    double area() const { return (x2 > x1 && y2 > y1) ? (x2 - x1) * (y2 - y1) : 0.0; }
    Point center() const {
        return {static_cast<int>(std::lround((x1 + x2) * 0.5)),
                static_cast<int>(std::lround((y1 + y2) * 0.5))};
    }
};

struct FishDetectOptions {
    double conf_threshold = 0.38;
    double nms_iou = 0.45;
    int fish_class_id = 0;
    double max_box_side_720 = 220.0;
    double min_box_area_720 = 140.0;
    double min_water_ratio = 0.22;
    int water_dilate_px = 15;
    // 可选外部水域掩膜；严禁在本模块内硬编码晴天深海 `B - G >= 12` 过滤，
    // 否则清晨翡翠海、黄昏晚霞、强日落、热带浅海与河道会整片漏检。
    ImageView water_mask{};
};

// 可插拔 ONNX 推理后端接口（未配置或模型缺失时优雅降级返回空列表）。
class IFishInferenceEngine {
public:
    virtual ~IFishInferenceEngine() = default;
    virtual bool is_loaded() const = 0;
    virtual Result<RawYoloTensor> run(const std::vector<float>& nchw_rgb_input,
                                      int input_w,
                                      int input_h) = 0;
};

// 生成 640x640 letterbox (灰值 114) BGR->RGB 并归一化 /255.0 的 NCHW float32 张量。
std::vector<float> preprocess_fish_letterbox(const ImageView& bgr,
                                             int input_size,
                                             LetterboxInfo& out_info,
                                             Image* out_letterbox_bgr = nullptr);

// 解码 YOLOv8/v11 两类输出：(1, N, 6) end2end 与 (1, 4+C, N) / (1, N, 4+C) 标准 Ultralytics + NMS。
std::vector<FishDetection> decode_yolo_fish_output(const RawYoloTensor& tensor,
                                                   const LetterboxInfo& info,
                                                   double conf_threshold = 0.38,
                                                   double nms_iou = 0.45,
                                                   int fish_class_id = 0);

// 解码多类别 YOLOv8/v11 输出：支持 (1, N, 6) end2end、(1, 4+C, N) 与 (1, N, 4+C) 布局，
// 按类别隔离执行 NMS（class-aware NMS），可选 allowed_classes 过滤并逆映射回原图坐标。
// labels 为空时默认按 kDefaultMultiClassLabels 映射，越界索引回退为 "class_<id>"。
std::vector<MultiClassDetection> decode_multiclass_yolo_output(
    const RawYoloTensor& tensor,
    const LetterboxInfo& info,
    double score_thresh = 0.38,
    double iou_thresh = 0.45,
    const std::vector<std::string>& labels = {},
    const std::vector<int>& allowed_classes = {});

std::vector<int> nms_boxes(const std::vector<FishDetection>& boxes, double iou_threshold);

class FishDetector {
public:
    static constexpr int kInputSize = 640;

    FishDetector() = default;
    explicit FishDetector(std::shared_ptr<IFishInferenceEngine> engine);

    void set_engine(std::shared_ptr<IFishInferenceEngine> engine);
    bool available() const;

    // 若引擎未挂载或模型未就绪，直接返回空列表（优雅降级）。
    std::vector<FishDetection> detect(const ImageView& frame,
                                      const CoordMapper& mapper,
                                      const FishDetectOptions& opts = {}) const;

private:
    std::shared_ptr<IFishInferenceEngine> engine_;
};

} // namespace petit
