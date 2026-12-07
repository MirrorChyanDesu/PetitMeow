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

// 推理执行后端选项（映射 MaaFramework v5.16.1 MaaInferenceExecutionProviderEnum: Auto=0, CPU=1, NCNN=6）。
enum class InferenceEp {
    Auto,
    Cpu,
    Ncnn,
};

// 解析 "auto" / "cpu" / "ncnn"（大小写不敏感；未知值回退 InferenceEp::Auto）。
InferenceEp parse_inference_ep(std::string_view text);
const char* inference_ep_to_string(InferenceEp ep);
std::int32_t inference_ep_to_maa_value(InferenceEp ep);

// YOLO 推理前遮蔽移动端左下摇杆 (x<=390, y>=405) 与右下动作按钮簇 (x>=960, y>=520)（按 mapper 720p 基准缩放），
// 消除 HUD 控件引起的鱼影假阳性。
void mask_hud_for_fish_detect(Image& bgr_frame, const CoordMapper& mapper);

// 解析 MaaFramework NeuralNetworkDetect 返回的 detail_json（保留全部允许类别及标签）。
std::vector<MultiClassDetection> parse_maa_multiclass_detect_detail(
    std::string_view detail_json,
    const std::vector<std::string>& labels = {},
    const std::vector<int>& allowed_class_ids = {},
    double conf_threshold = 0.0);

// 解析 MaaFramework NeuralNetworkDetect 返回的 detail_json（支持 all / filtered 数组）。
std::vector<FishDetection> parse_maa_nn_detect_detail(std::string_view detail_json,
                                                      double conf_threshold = 0.38,
                                                      int fish_class_id = 0);

// 构造多类别 NeuralNetworkDetect 的 direct reco_param JSON。
// labels 为空时回退 kDefaultMultiClassLabels；ep != Auto 时附带 "inference_ep" 提示字段。
std::string build_maa_multiclass_detect_param(
    std::string_view model_rel_path,
    const std::vector<std::string>& labels,
    const std::vector<int>& expected_class_ids,
    double threshold,
    const Rect& roi,
    InferenceEp ep = InferenceEp::Auto);

// 构造 NeuralNetworkDetect 的 direct reco_param JSON（向后兼容默认参数 ep = Auto）。
// 注：MaaFramework v5.16.1 的 EP 在 MaaResourceSetOption(MaaResOption_InferenceExecutionProvider) 设置；
// 当显式指定 Cpu / Ncnn 时附带 "inference_ep" 提示字段便于诊断与宿主读取。
std::string build_maa_nn_detect_param(const Rect& roi,
                                      std::string_view model_rel_path,
                                      double conf_threshold = 0.38,
                                      int expected_class = 0,
                                      InferenceEp ep = InferenceEp::Auto);

// 轻量 ONNX 文件描述符检查（零 protobuf 依赖，仅返回 basename，绝不暴露绝对路径）。
struct OnnxModelDescriptor {
    bool exists = false;
    std::uint64_t size_bytes = 0;
    bool has_magic_ok = false;
    std::string filename;
};

OnnxModelDescriptor inspect_onnx_model_descriptor(const std::filesystem::path& model_path);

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
    bool mask_hud = true;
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
