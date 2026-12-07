#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/fish_onnx.hpp"
#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit {

// 端侧神经网络目标检测抽象接口：
// 生产环境优先由 MaaContextRunRecognitionDirect("NeuralNetworkDetect", ...) 实现，
// 复用 MaaFramework v5.16.1 内置 ORT session 缓存，避免手写 OrtApi 大结构体产生 ABI 偏移风险。
class INeuralDetectProvider {
public:
    virtual ~INeuralDetectProvider() = default;
    virtual bool is_available() const = 0;
    virtual std::vector<FishDetection> detect_fish(const ImageView& frame,
                                                   const Rect& roi,
                                                   double conf_threshold) = 0;
};

// 解析 MaaFramework NeuralNetworkDetect 返回的 detail_json（支持 all / filtered 数组）。
std::vector<FishDetection> parse_maa_nn_detect_detail(std::string_view detail_json,
                                                      double conf_threshold = 0.38,
                                                      int fish_class_id = 0);

// 构造 NeuralNetworkDetect 的 direct reco_param JSON。
std::string build_maa_nn_detect_param(const Rect& roi,
                                      std::string_view model_rel_path,
                                      double conf_threshold = 0.38,
                                      int expected_class = 0);

// 轻量 libonnxruntime.so 运行时探测（POSIX/Android dlopen + OrtGetApiBase）：
// 仅访问 OrtApiBase 头部 2 个自 ORT 1.0 起冻结的槽位 (GetApi / GetVersionString)，
// 绝不猜测易变的 OrtApi 偏移；加载失败时安全返回不可用并记录原因。
struct OrtProbeInfo {
    bool loaded = false;
    bool api_ready = false;
    std::uint32_t negotiated_api_version = 0;
    std::string version_string;
    std::string error;
};

OrtProbeInfo probe_onnxruntime_library(const char* lib_name = "libonnxruntime.so");

struct FishOnnxFusionOptions {
    double conf_threshold = 0.40;
    double nms_iou = 0.45;
    int fish_class_id = 0;
    int min_y_720 = 92;
    int max_y_720 = 575;
    int margin_x_720 = 55;
    double max_side_720 = 220.0;
    double min_area_720 = 140.0;
    int water_pad_px_720 = 15;
    double min_box_water_ratio = 0.30;
    int min_water_area_720 = 8000;
    bool normalize_strong_sunset = true;
    std::optional<Point> exclude_xy;
    double exclude_rx_720 = 78.0;
    double exclude_ry_720 = 54.0;
    ImageView water_mask{};
};

// 统一鱼影 ONNX 检测与过滤入口：
// 1) 若强日落且开启 normalize_strong_sunset，先做 Gray-World(max_gain=2.8) 预处理；
// 2) 优先走 INeuralDetectProvider（MaaFramework NeuralNetworkDetect），为空再回退 FishDetector；
// 3) 执行 ROI 边界、尺寸、exclude_xy 椭圆与膨胀水域占比过滤；无引擎时优雅返回空列表。
std::vector<FishDetection> detect_fish_onnx_fused(const ImageView& frame,
                                                  const CoordMapper& mapper,
                                                  INeuralDetectProvider* nn_provider,
                                                  const FishDetector* fallback_detector,
                                                  const FishOnnxFusionOptions& opts = {});

} // namespace petit
