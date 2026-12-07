#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 球面星球 + 针孔相机逆投影展平标定参数（1280x720 归一化坐标系）。
struct SphericalUnwarpSpec {
    double R_px = 4200.0;
    double phi0_deg = -40.0;
    double h_rel = 0.35;
    double cam_pitch_deg = 24.0;
    double cx = 640.0;
    double cy = 360.0;
    Rect roi{90, 72, 1120, 398};
    double margin_px = 1.5;
};

// 球面展平预计算查找表（map_x/map_y 索引源图坐标，valid_mask 为 Gray8 0/255）。
struct SphericalRemapLut {
    int width = 0;
    int height = 0;
    int src_width = 0;
    int src_height = 0;
    double sx = 1.0;
    double sy = 1.0;
    bool src_is_full_frame = false;
    std::vector<float> map_x;
    std::vector<float> map_y;
    Image valid_mask;

    bool empty() const {
        const auto expected =
            static_cast<std::size_t>(std::max(0, width)) * static_cast<std::size_t>(std::max(0, height));
        return width <= 0 || height <= 0 || map_x.size() != expected || map_y.size() != expected;
    }
};

// 构建球面逆投影 LUT：传入 1280x720 全画幅时直接输出 spec.roi 尺寸并映射全画幅坐标；
// 传入已裁剪视口条（如 1120x398 或缩放条）时按比例映射回条内坐标。
SphericalRemapLut build_spherical_remap_lut(int src_w,
                                            int src_h,
                                            const SphericalUnwarpSpec& spec = {});

// 纯 C++20 LUT 重采样（有效内区 Keys 三次插值，对齐 cv::INTER_CUBIC，无效区置黑防 UI 渗入）。
Image unwarp_spherical_bgr(const ImageView& src_bgr,
                           const SphericalRemapLut& lut,
                           Image* out_valid_mask = nullptr);

// 闭式光线-单位球求交：1280x720 帧坐标 (fx, fy) -> 展平视口坐标 (ux, uy)。
// 支持 y=470..565 南滩区外推，与 unwarped_pt_to_frame_pt 往返误差 < 1e-6 px。
std::optional<Vec2d> project_frame_pt_to_unwarped(double fx,
                                                  double fy,
                                                  const SphericalRemapLut& lut,
                                                  const SphericalUnwarpSpec& spec = {});

// 逆向解析映射：展平视口坐标 (ux, uy) -> 1280x720 原始帧坐标 (fx, fy)。
std::optional<Vec2d> unwarped_pt_to_frame_pt(double ux,
                                             double uy,
                                             const SphericalRemapLut& lut,
                                             const SphericalUnwarpSpec& spec = {});

// 四边外露瓦片最大陆地占比（供自适应扫图判断是否四边见海）。
struct OuterBorderLandRatios {
    double north = 0.0;
    double south = 0.0;
    double west = 0.0;
    double east = 0.0;
};

// 计算视口外边沿 band_px 有效非黑像素中的陆地占比（side: 0=北, 1=南, 2=西, 3=东）。
// 兼容强径向暗角深暗外海（H∈[85,126], V<=48, S>=100），避免误判为陆地。
double border_land_ratio(const ImageView& bgr, int side, int band_px = 28);

// 按逐行 min_c/max_c 与逐列 min_r/max_r 真实外露瓦片统计四边最大陆地占比。
// viewport_roi 非空且落在瓦片范围内时自动先裁出纯地图视口。
OuterBorderLandRatios compute_outer_border_land_ratios(const std::vector<StitchTileInput>& tiles,
                                                       int band_px = 28,
                                                       Rect viewport_roi = {});

// 对数同态高通：log(blur(I, 0.8) + 10) - blur(log, clamp(0.09*min(h,w), 7, 28))，
// 经 max(std, 0.04) 归一化，O(W*H) 抵消实机 ~5x 乘性径向暗角。
std::vector<float> compute_homomorphic_highpass(const ImageView& bgr,
                                                int* out_w = nullptr,
                                                int* out_h = nullptr,
                                                double sigma_ratio = 0.09);

// 屏蔽动态前景标签（带深描边外环的浮空白字昵称、>=18px 玩家亮橙三角与四边离屏标签条），
// 保护冬季果园纯白雪地与树冠 2..12px 红橙果实小点不被误挖。返回 Gray8（255=屏蔽）。
Image build_dynamic_label_mask(const ImageView& bgr);

// 2D 刚体位姿（瓦片中心在画布中的位置与顺时针转角，单位 px / deg）。
struct RigidPose2D {
    double x = 0.0;
    double y = 0.0;
    double angle_deg = 0.0;
};

// 行优先 2x3 仿射矩阵 [a0, a1, a2; a3, a4, a5]。
struct Affine2x3 {
    std::array<double, 6> a{1.0, 0.0, 0.0, 0.0, 1.0, 0.0};

    static Affine2x3 identity() { return {}; }

    Vec2d apply(double x, double y) const {
        return {a[0] * x + a[1] * y + a[2], a[3] * x + a[4] * y + a[5]};
    }

    static Affine2x3 from_rigid_pose(const RigidPose2D& pose, double cx = 0.0, double cy = 0.0);
    static Affine2x3 invert_rigid(const Affine2x3& m);
    static std::optional<Affine2x3> invert_affine(const Affine2x3& m);
    static Affine2x3 compose(const Affine2x3& left, const Affine2x3& right);
    static Affine2x3 compose_rigid(const Affine2x3& left, const Affine2x3& right);
};

// 刚体位姿图有向边：描述 to 瓦片中心相对 from 瓦片中心在 from 局部系下的位移 (dx, dy) 与转角差。
struct RigidEdge {
    int from = 0;
    int to = 0;
    double dx = 0.0;
    double dy = 0.0;
    double d_angle_deg = 0.0;
    double weight = 1.0;
    double ncc = 0.0;
};

// 按同向 H/V 步长与转角中位数先验剪枝离群边（含反号旋转拦截），并用 BFS 保护连通桥边（桥边降权保留）。
// grid_coords[i] 约定为 {grid_row, grid_col}。
std::vector<RigidEdge> prune_rigid_graph_edges(const std::vector<RigidEdge>& edges,
                                               int num_nodes,
                                               const std::vector<std::pair<int, int>>& grid_coords);

// 全局 Huber SE(2) Gauss-Newton IRLS 闭环平差（huber_ang=0.75°, huber_trans=3.5px, ang_scale=600px,
// 3 外轮 × 12 内轮 + 桥边保护离群剪枝 ea>2.5° / et>18px）。
std::vector<RigidPose2D> optimize_rigid_pose_graph_huber(
    int num_nodes,
    const std::vector<RigidEdge>& edges,
    std::vector<RigidPose2D> init_poses,
    double* out_p90_err_px = nullptr,
    int root_node = 0,
    std::vector<RigidEdge>* out_kept_edges = nullptr);

// 6-DOF 仿射 D2 精配参数与诊断统计。
struct AffineRefineConfig {
    int grid_rows = 4;
    int grid_cols = 5;
    int patch_px = 44;
    int search_px = 24;
    double min_patch_ncc = 0.55;
    double min_patch_std = 0.24;
    double reg_linear = 8.0;
    double reg_trans = 0.08;
    double min_scale = 0.96;
    double max_scale = 1.04;
    double max_shear = 0.035;
    double max_angle_delta_deg = 3.0;
    double max_shift_px = 22.0;
    int max_extra_pairs = 40;
};

struct AffineRefineStats {
    bool applied = false;
    int correspondences = 0;
    int extra_pairs = 0;
    int accepted_tiles = 0;
    int rejected_tiles = 0;
    double ncc_before = 0.0;
    double ncc_after = 0.0;
};

// 重叠非海高纹理 4x5 块 ZNCC + 外海礁石质心锚点 + 2..3 跳补充重叠对 + Tikhonov IRLS 6-DOF 精配，
// 带 5 门仿射越界检查与均值 ov_ncc 增益门控，无增益自动回退刚体解。
std::vector<Affine2x3> refine_tiles_affine_6dof(
    const std::vector<Image>& strips,
    const std::vector<Affine2x3>& rigid_transforms,
    const std::vector<std::pair<int, int>>& edges,
    int root_idx = 0,
    const ImageView& tile_valid_mask = {},
    const std::vector<Image>& dyn_masks = {},
    const std::vector<Image>& player_masks = {},
    const AffineRefineConfig& cfg = {},
    AffineRefineStats* out_stats = nullptr);

// 局部 ROI 加速版 Voronoi 窄缝羽化融合（消除北/东外海硬切细条，保持单瓦片区亮度 1.0）。
struct VoronoiBlendResult {
    Image panorama_bgr;
    std::vector<Affine2x3> shifted_transforms;
    double min_x = 0.0;
    double min_y = 0.0;
};

VoronoiBlendResult blend_rigid_tiles_voronoi(const std::vector<Image>& strips,
                                             const std::vector<int>& used_indices,
                                             const std::vector<Affine2x3>& transforms,
                                             const std::vector<Image>& dyn_masks,
                                             const std::vector<Image>& player_masks,
                                             int max_canvas_w = 8192,
                                             int max_canvas_h = 8192,
                                             double seam_px = 8.0,
                                             bool gain_comp = true,
                                             const ImageView& tile_valid_mask = {});

// 高级球面 3-DOF/6-DOF 全景拼接配置。
struct AdvancedStitchConfig {
    bool apply_spherical_unwarp = true; // 全画幅默认展平；<256px 小合成瓦片自动跳过
    SphericalUnwarpSpec unwarp_spec{};
    double work_scale = 1.0;            // 保持与输入瓦片像素尺度一致，可选 0.5 提速
    double max_angle_deg = 10.5;
    double min_overlap_ncc = 0.36;
    double inner_margin_ratio = 0.14;
    double zero_ncc_dup_thresh = 0.94;
    double min_step_px = 0.0;           // <=0 时按瓦片尺寸自动缩放
    double max_step_px = 0.0;           // <=0 时按瓦片尺寸自动缩放
    double max_cross_px = 0.0;          // <=0 时按瓦片尺寸自动缩放
    int max_canvas_w = 8192;
    int max_canvas_h = 8192;
    bool enable_huber_irls = true;
    bool enable_affine_6dof = true;
    bool enable_gain_comp = true;
    double seam_px = 8.0;
    AffineRefineConfig affine_cfg{};
};

// 端到端球面展平 + 同态高通 3-DOF 多角配准 + 多父节点刚体图 + Huber SE(2) IRLS +
// 6-DOF 仿射 D2（含外海礁石锚点）+ Tight-ROI Voronoi 窄缝融合。
Result<StitchResult> stitch_panorama_grid_advanced(const std::vector<StitchTileInput>& tiles,
                                                   const AdvancedStitchConfig& cfg = {});

// 叠糊/严重丢块残图守卫（raw_tc>=3 时拒绝 stitched<max(2,(raw_tc+1)/3)，以及单屏 0 树拦截）。
bool is_collapsed_stitch(int raw_tile_count, int stitched_count, int tree_count = -1);

namespace detail {

inline bool is_ocean_bgr_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    std::uint8_t h = 0;
    std::uint8_t s = 0;
    std::uint8_t v = 0;
    bgr_to_hsv_pixel(b, g, r, h, s, v);
    return (h >= 80 && h <= 126 && s >= 135) ||
           (h >= 85 && h <= 126 && v <= 48 && s >= 100);
}

// 精确 O(W*H) Felzenszwalb-Huttenlocher 2D L2 欧氏距离变换（计算非零像素到最近零像素的距离）。
std::vector<float> compute_edt_l2(const std::uint8_t* binary_nonzero, int w, int h);

// 2D 零均值归一化互相关模板匹配（对标 cv::TM_CCOEFF_NORMED，FFT+积分图加速，小窗直接空间求积）。
// 返回尺寸 (sw - tw + 1) * (sh - th + 1) 的 float 响应图。
std::vector<float> match_template_ccoeff_normed_f32(const float* src,
                                                    int sw,
                                                    int sh,
                                                    const float* tpl,
                                                    int tw,
                                                    int th,
                                                    int* out_rw = nullptr,
                                                    int* out_rh = nullptr);

// 对称正定 Cholesky 线性方程求解（支持多右端项；遇非正定枢轴自动回退列主元高斯消去）。
bool solve_linear_system(int n,
                         const std::vector<double>& a_in,
                         const std::vector<double>& b_in,
                         int nrhs,
                         std::vector<double>& x_out);

// 2D 浮点数组快速可分离高斯模糊（sigma<=3.0 精确核，sigma>3.0 三次 O(W*H) reflect101 盒式逼近）。
std::vector<float> gaussian_blur_f32_reflect(const std::vector<float>& src,
                                             int w,
                                             int h,
                                             double sigma);

// 对浮点单通道图像执行 2x3 仿射正向变换（dst(x,y) = src(inv(M)*(x,y))，双线性插值）。
std::vector<float> warp_affine_f32(const float* src,
                                   int sw,
                                   int sh,
                                   const Affine2x3& m_src_to_dst,
                                   int dw,
                                   int dh,
                                   float border_val = 0.0f,
                                   bool replicate_border = false);

// 计算两个同尺寸浮点缓冲区在可选掩膜上的 ZNCC ∈ [-1, 1]。
double zncc_f32(const float* a,
                const float* b,
                std::size_t n,
                const std::uint8_t* mask = nullptr,
                int min_samples = 64);

// 积分图过滤低覆盖/零方差滑窗（防止 TM_CCOEFF_NORMED 除零在黑角产生 1.0 假峰）。
std::vector<std::uint8_t> valid_template_window_mask(const float* hp,
                                                     const float* valid_f,
                                                     int w,
                                                     int h,
                                                     int sw,
                                                     int sh,
                                                     double min_cov = 0.35,
                                                     double min_var = 4e-4);

double buf_std_f32(const float* data, std::size_t n);
std::vector<float> resize_f32_area(const float* src, int sw, int sh, int dw, int dh);
std::vector<std::uint8_t> warp_mask_nearest(const std::uint8_t* src,
                                            int sw,
                                            int sh,
                                            const Affine2x3& m_src_to_dst,
                                            int dw,
                                            int dh);

} // namespace detail

} // namespace petit::nav
