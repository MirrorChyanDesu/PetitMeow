#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 3x3 单应矩阵求逆（行列式绝对值 <= 1e-12 视为奇异并返回 false）。
bool invert_mat3(const Mat3& h, Mat3& out_inv);

// 4 点对应求解单应矩阵 H（满足 dst ~ H * src），采用 8x8 列主元高斯-约旦消去。
Result<Mat3> solve_homography_4pt(const std::array<Vec2d, 4>& src,
                                  const std::array<Vec2d, 4>& dst);

// 构造将上底向内收拢 top_inset_px 的等腰梯形拉正为矩形的单应矩阵。
Mat3 make_trapezoid_rect_homography(int width, int height, double top_inset_px);

// 移动端 1280x720 大地图默认透视拉正矩阵（top_inset_ratio = 0 返回恒等阵）。
Mat3 default_mobile_map_homography(int width = 1280,
                                   int height = 720,
                                   double top_inset_ratio = 0.0);

// 透视变换（支持 Gray8 / BGR24），内部反向映射 + 双线性插值，零 OpenCV 依赖。
Image warp_perspective_bgr(const ImageView& src,
                           const Mat3& h_src_to_dst,
                           int dst_w,
                           int dst_h,
                           Vec3f border_bgr = {});

struct PhaseCorrelateResult {
    // 符号约定：cur(x, y) ≈ ref(x - dx, y - dy)，即 cur 相对 ref 的像素平移量。
    double dx = 0.0;
    double dy = 0.0;
    double response = 0.0; // 主峰归一化强度（越高越锐利）
    bool valid = false;
};

// 基于 Hann 窗与 2D 可分离 radix-2 FFT 的相位相关平移估计（含 3x3 亚像素精化）。
PhaseCorrelateResult phase_correlate(const ImageView& ref_gray, const ImageView& cur_gray);

// 可选特征匹配回调（用于在跨季节/低频/大偏移场景接入 MaaFramework FeatureMatch）。
// 返回 cur 原点在 ref 坐标系下的平移估计 (dx, dy)。
using FeatureMatchCallback =
    std::function<std::optional<Vec2d>(const ImageView& ref_bgr, const ImageView& cur_bgr)>;

struct TileRegResult {
    // cur 左上角相对 ref 左上角在全景画布中的位移 (dx, dy)。
    double dx = 0.0;
    double dy = 0.0;
    double ncc = 0.0;
    bool used_feature_cb = false;
    bool ok = false;
};

// 相邻瓦片配准：Hann 相位相关 + 由粗到精局部 ZNCC 精化，低置信时回退可选 feature_cb。
TileRegResult register_tile_pair(const ImageView& ref_bgr,
                                 const ImageView& cur_bgr,
                                 Vec2d hint_shift = {},
                                 int refine_radius_px = 16,
                                 const FeatureMatchCallback& feature_cb = {});

struct StitchTileInput {
    Image bgr;
    int grid_col = 0;
    int grid_row = 0;
    // 可选玩家自身框（箭头+头顶名字）：融合时优先使用其他重叠瓦片的无玩家像素。
    std::optional<Rect> player_mask_rect;
};

struct StitchConfig {
    Mat3 h_rect = Mat3::identity();
    bool apply_rectify = false;
    double expected_overlap_ratio = 0.35; // 最小期望重叠率 >= 35%
    double min_pair_ncc = 0.30;           // 低于此阈值拒绝拼接以防覆盖旧缓存
    int feather_px = 48;
    int refine_radius_px = 20;
    FeatureMatchCallback feature_cb;
    // 默认关闭以保持既有单测行为一致；Wave 2 建图流程按需开启球面展平与多父节点图拼接。
    bool apply_spherical_unwarp = false;
    bool use_advanced_graph_stitch = false;
};

struct StitchResult {
    Image panorama_bgr;
    std::vector<Vec2d> tile_origins_px; // 与输入 tiles 同序的画布左上角坐标
    double origin_px_x = 0.0;
    double origin_px_y = 0.0;
    double min_pair_ncc = 0.0;
    double mean_pair_ncc = 0.0;
    int stitched_count = 0;
};

// 3x3 ~ 4x4 重叠蛇形拖扫全景拼接（支持单帧梯形拉正 + 距离边缘羽化融合 + 玩家掩膜剔除）。
Result<StitchResult> stitch_panorama_serpentine(const std::vector<StitchTileInput>& tiles,
                                                const StitchConfig& cfg = {});

// 岛屿指纹：9x8 INTER_AREA 64-bit dHash、岛屿 ID 生成与中心帧 ZNCC 二次匹配。
std::uint64_t compute_dhash64(const ImageView& img);
std::string dhash64_to_hex(std::uint64_t hash);
int hamming_distance64(std::uint64_t a, std::uint64_t b);
std::string slugify_island_name(std::string_view name);
std::string make_island_id(std::string_view planet_name_ocr, std::string_view center_dhash_hex);

// 计算两帧中心有效区的 ZNCC ∈ [-1, 1]（尺寸不同时自动双线性对齐到较小尺寸）。
double compute_center_frame_ncc(const ImageView& a, const ImageView& b);

// 在已缓存候选中心帧中检索 ZNCC >= min_ncc（默认 0.78）的最佳匹配岛屿 ID。
std::optional<std::pair<std::string, double>> match_cached_island_by_ncc(
    const ImageView& center_frame,
    const std::vector<std::pair<std::string, Image>>& candidates,
    double min_ncc = 0.78);

// 去暗角对数同态高通中心帧 NCC（支持 ±max_angle_deg 小角度与全景图滑窗比对）。
double compute_highpass_center_ncc(const ImageView& a,
                                   const ImageView& b,
                                   double max_angle_deg = 6.0);

struct IslandMatchCandidate {
    std::string island_id;
    std::string display_name;
    std::string center_dhash;
    Image center_thumb;
    Image pano_image;
};

struct HighpassIslandMatchOptions {
    double ncc_thresh = 0.58;
    double unique_same_name_thresh = 0.42;
    int dhash_max_hamming = 8;
    double max_angle_deg = 6.0;
};

// 高通 + dHash + 唯一同名降阈联合岛屿匹配：
// 主阈值 >= 0.58（同名 +0.02 排序加成），唯一同名可降阈至 >= 0.42，无图时允许同名 dHash 汉明距 <= 8 兜底。
std::optional<std::pair<std::string, double>> match_existing_island_id_highpass(
    const ImageView& center_frame,
    std::string_view planet_name,
    const std::vector<IslandMatchCandidate>& candidates,
    const HighpassIslandMatchOptions& opts = {});

} // namespace petit::nav
