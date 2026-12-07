#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

struct VoxelDetectionResult {
    std::vector<MapObject> objects;
    GridData grid;
};

// 可插拔地图对象与地形检测接口（一期经典几何/LAB，二期无缝切换 ONNX 语义分割/检测）。
class IMapObjectDetector {
public:
    virtual ~IMapObjectDetector() = default;
    virtual std::string name() const = 0;
    virtual Result<VoxelDetectionResult> detect(const ImageView& pano_bgr,
                                                const IslandMeta& meta) const = 0;
};

struct ClassicalDetectorConfig {
    double min_canopy_area_ratio = 0.45;  // < 0.45 * A_tile 视为杂草/花朵/石头丢弃
    double max_single_canopy_ratio = 1.85; // > 1.85 * A_tile 尝试暗树干切分或判为建筑
    double fg_delta_e_thresh = 16.0;      // 相对局部地面 LAB 中位色的前景对比度阈值
    double fruit_delta_e_thresh = 18.0;   // 树冠内缩 ROI 相对中位色的果点色差阈值
    int min_fruit_dots = 2;               // 至少检测到 2 个紧凑离散色差斑点 -> fruit
    double trunk_dark_dl_thresh = -12.0;  // 树干相对树冠亮度差
    double trunk_width_min_ratio = 0.20;
    double trunk_width_max_ratio = 0.62;
    double max_jump_river_tiles = 1.5;    // 宽度 <= 此值的水带判为可跳窄河
    double max_cliff1_height_tiles = 1.4; // 垂直暗带高度 <= 此值判为 1 层矮悬崖
    double ground_block_tiles = 3.0;      // 局部地面背景中值估计算块尺寸（体素格）
    // 实机校准增强阈值（对齐 pr/woodcutting-minimap b05d9d7..3a18916）。
    double fruit_combo_thresh = 2.60;     // DoG(a*) + 0.08 * p95(|Laplacian(L)|) 组合阈值
    double fruit_da_thresh = 1.32;        // DoG(a*) p95 下限
    double single_tier_px = 9.0;          // 单层悬崖像素高度基准（vrun > 1.225 * single_tier_px -> CliffHigh）
    double cliff_dl_thresh = 24.0;        // 双尺度垂直相对亮度骤降阈值（OpenCV L_u8）
    bool enable_seasonal_foliage = true;  // 启用秋黄/樱粉季节树冠分支
};

// 一期零模型检测器：跨季节局部地面 LAB 中值去背 + 树冠/细暗树干/屋脊分离 + 内缩 ROI 果点 DoG 计数。
class ClassicalVoxelObjectDetector final : public IMapObjectDetector {
public:
    explicit ClassicalVoxelObjectDetector(ClassicalDetectorConfig cfg = {}) : cfg_(cfg) {}

    std::string name() const override { return "classical_voxel_v1"; }
    const ClassicalDetectorConfig& config() const { return cfg_; }

    Result<VoxelDetectionResult> detect(const ImageView& pano_bgr,
                                        const IslandMeta& meta) const override;

private:
    ClassicalDetectorConfig cfg_;
};

// 二期 ONNX 语义类别约定。
enum class VoxelSemanticClass : std::uint8_t {
    Walkable = 0,
    Water = 1,
    Cliff1 = 2,
    CliffHigh = 3,
    Bridge = 4,
    TreePlain = 5,
    TreeFruit = 6,
    Building = 7,
};

struct OnnxVoxelRawBox {
    VoxelSemanticClass cls = VoxelSemanticClass::TreePlain;
    double x_px = 0.0;
    double y_px = 0.0;
    double w_px = 0.0;
    double h_px = 0.0;
    double confidence = 0.0;
};

struct OnnxVoxelRawOutput {
    // 可选栅格语义图（尺寸 grid_w * grid_h，元素为 VoxelSemanticClass）。
    int mask_w = 0;
    int mask_h = 0;
    std::vector<std::uint8_t> semantic_mask;
    std::vector<OnnxVoxelRawBox> boxes;
};

// 二期可插拔 ONNX 后端桩：通过推理回调接入 ORT / NPU 引擎，零硬编码模型依赖。
class OnnxVoxelObjectDetector final : public IMapObjectDetector {
public:
    using InferenceCallback =
        std::function<Result<OnnxVoxelRawOutput>(const ImageView& pano_bgr, const IslandMeta& meta)>;

    explicit OnnxVoxelObjectDetector(InferenceCallback cb = nullptr) : cb_(std::move(cb)) {}

    std::string name() const override { return "onnx_voxel_v2"; }
    bool is_ready() const { return static_cast<bool>(cb_); }
    void set_callback(InferenceCallback cb) { cb_ = std::move(cb); }

    Result<VoxelDetectionResult> detect(const ImageView& pano_bgr,
                                        const IslandMeta& meta) const override;

private:
    InferenceCallback cb_;
};

// 带透明回退的体素对象检测器：优先调用可选 ONNX 主检测器；若主检测器为空、抛异常、
// 返回失败或产出空/无效掩膜与对象列表，则无缝回退 ClassicalVoxelObjectDetector。
class FallbackVoxelObjectDetector final : public IMapObjectDetector {
public:
    explicit FallbackVoxelObjectDetector(
        std::unique_ptr<OnnxVoxelObjectDetector> primary = nullptr,
        ClassicalDetectorConfig fallback_cfg = {});

    FallbackVoxelObjectDetector(FallbackVoxelObjectDetector&& other) noexcept;
    FallbackVoxelObjectDetector& operator=(FallbackVoxelObjectDetector&& other) noexcept;
    FallbackVoxelObjectDetector(const FallbackVoxelObjectDetector&) = delete;
    FallbackVoxelObjectDetector& operator=(const FallbackVoxelObjectDetector&) = delete;

    std::string name() const override;
    bool has_primary_onnx() const { return primary_ != nullptr && primary_->is_ready(); }
    bool used_onnx() const { return used_onnx_.load(std::memory_order_relaxed); }
    std::uint64_t onnx_hit_count() const { return onnx_hit_count_.load(std::memory_order_relaxed); }
    std::uint64_t fallback_count() const { return fallback_count_.load(std::memory_order_relaxed); }

    Result<VoxelDetectionResult> detect(const ImageView& pano_bgr,
                                        const IslandMeta& meta) const override;

private:
    std::unique_ptr<OnnxVoxelObjectDetector> primary_;
    ClassicalVoxelObjectDetector fallback_;
    mutable std::atomic<bool> used_onnx_{false};
    mutable std::atomic<std::uint64_t> onnx_hit_count_{0};
    mutable std::atomic<std::uint64_t> fallback_count_{0};
};

// 工厂：仅当 model_path 为非空常规文件且 cb 非空时挂载 ONNX 主检测器，否则零开销直走经典几何检测。
FallbackVoxelObjectDetector make_voxel_object_detector(
    const std::filesystem::path& model_path,
    OnnxVoxelObjectDetector::InferenceCallback cb = nullptr,
    ClassicalDetectorConfig fallback_cfg = {});

// 增量更新对象合并：
// 1. 保留匹配旧对象的稳定 ID（不破坏 user_overrides.json 的 excluded_ids / type_overrides）；
// 2. 摇光果树防退化：已知 fruit 树在 <= fruit_match_radius_tiles 内匹配到 plain 时，
//    保留 species = "fruit" 并置 has_fruit_now = false；
// 3. 新增树点分配不冲突 ID；消失的旧树点标记 removed = true。
std::vector<MapObject> merge_incremental_objects(const std::vector<MapObject>& prev_objects,
                                                 const std::vector<MapObject>& fresh_objects,
                                                 Vec2d shift_tiles = {},
                                                 double fruit_match_radius_tiles = 0.45);

} // namespace petit::nav
