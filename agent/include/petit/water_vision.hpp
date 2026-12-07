#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/fish_onnx.hpp"
#include "petit/image.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/types.hpp"

namespace petit {

enum class OceanLightingMode {
    None,
    DeepOcean,
    SunnyExt,
    DarkHaze,
    WarmCyanEmerald,
    DuskBlue,
    PlumTwilight,
    StrongSunsetGrayWorld,
    TropicalTeal,
    CoffeeMirror,
};

const char* ocean_lighting_mode_to_string(OceanLightingMode mode);

enum class RiverSeasonMode {
    None,
    CoolNight,
    WinterSnow,
    SpringSummerTeal,
    AutumnTeal,
    WhiteBalanced,
};

enum class OceanSide {
    None,
    Left,
    Right,
};

enum class FishQuality {
    Small,
    Medium,
    Large,
    Golden,
};

const char* fish_quality_to_string(FishQuality q);

struct OceanSegmentResult {
    // 320x180 工作分辨率二值掩膜（255=水域），兼顾移动端 30FPS 吞吐。
    Image mask_small;
    OceanLightingMode mode = OceanLightingMode::None;
    int strict_area_720 = 0;
    int ocean_area_720 = 0;
    double ocean_ratio = 0.0;
    double med_v = 0.0;
    double med_r_over_b = 0.0;
    double warm_ctx_ratio = 0.0;
    bool used_gray_world = false;
};

struct RiverSegmentResult {
    Image mask_small;
    RiverSeasonMode mode = RiverSeasonMode::None;
    int river_area_720 = 0;
    double river_ratio = 0.0;
    double med_h = 0.0;
    double med_v = 0.0;
    bool rejected_map_overlay = false;
    bool rejected_coastal_beach = false;
};

struct CoastlineAnalysis {
    OceanSide side = OceanSide::None;
    double ocean_ratio = 0.0;
    double ahead_water_ratio = 0.0;
    double feet_water_ratio = 0.0;
    bool has_ahead_coast = false;
    std::optional<double> ahead_edge_x_720;
    std::optional<double> side_edge_x_720;
    std::optional<double> steer_err_x_720;
    // v0.2.0 凹湾门控与远海地平线回岸指标（均带安全 0.0 默认值）。
    double ahead_corridor_water_ratio = 0.0; // 720p x=540..740, y=230..410
    double front_ocean_ratio = 0.0;          // 720p x=480..800, y=110..260
    double horizon_ocean_ratio = 0.0;        // 720p x=12%..88%, y=0..30%
    double inward_bend_px = 0.0;             // (ahead_edge_x - side_edge_x) * inland_sign
};

struct BridgeGlideDecision {
    bool should_glide = false;
    bool abort_water_ahead = false;
    bool coast_lost = false;
    bool inland_jump = false;
};

struct FishShadow {
    int cx = 0;            // 原始帧坐标
    int cy = 0;
    Rect box{};            // 原始帧外接框
    int area_px_720 = 0;   // 归一化到 1280x720 的面积
    double peak_contrast = 0.0;
    double score = 0.0;
    bool is_gold = false;
    bool from_onnx = false;
    std::string branch;
    FishQuality quality = FishQuality::Medium;
};

enum class BobberState {
    None,
    Hit,   // 亮白实心/连续环：命中鱼影可松手抛竿
    Miss,  // 虚线/断环：在水面但未锁中鱼影
    Red,   // 陆地空心红圈：不可抛竿区（亦用于取消抛竿）
};

struct BobberHit {
    BobberState state = BobberState::None;
    Point center{};
    double score = 0.0;
    double scale = 1.0;
    double ring_cov = 0.0;
    int ring_transitions = 0;
};

struct CompetitorHit {
    bool detected = false;
    bool is_bobber = false; // true=珊瑚红浮漂, false=纯白细鱼线
    Point center{};
    int area_px_720 = 0;
};

struct BeachCollectible {
    Point center{};
    Rect box{};
    double saliency = 0.0;
    int area_px_720 = 0;
};

// 构建 320x180 通用 HUD 遮蔽掩膜（255=可分析区域, 0=HUD 屏蔽区）。
Image build_hud_valid_mask_small(int w = 320, int h = 180, bool bazaar_layout = false);

// 将 320x180 水域掩膜放大到原始帧尺寸。
Image upscale_water_mask(const ImageView& mask_small, int dst_w, int dst_h);

// ---- 海岸多光照水域分割（完整覆盖 #18 晴天/暗夜/清晨翡翠/黄昏晚霞/强日落/热带浅海/咖啡镜面） ----
OceanSegmentResult segment_open_ocean(const ImageView& frame_bgr);

// 鱼影专用双掩膜：合并 open_ocean 与平滑青绿/翡翠浅水（不污染巡逻导航掩膜）。
Image segment_fish_water_candidates(const ImageView& frame_bgr,
                                    const OceanSegmentResult* cached_ocean = nullptr);

// ---- 河道与星空街市运河分割 ----
bool is_map_overlay_frame(const ImageView& frame_bgr);
bool is_coastal_beach_scene(const ImageView& frame_bgr);
RiverSegmentResult segment_river_water(const ImageView& frame_bgr,
                                       const Vec3f* temporal_ref_bgr = nullptr);

Image segment_bazaar_canal(const ImageView& frame_bgr, double* out_ratio = nullptr,
                           double* out_med_h = nullptr, double* out_med_s = nullptr,
                           double* out_med_r = nullptr);
bool is_bazaar_canal_water(const ImageView& frame_bgr);
Image segment_bazaar_bridge(const ImageView& frame_bgr);
double bazaar_cast_ellipse_ratio(double x_720, double y_720);

// ---- 水岸线估计、过桥盲走、障碍检测与陆地帧差 ----
OceanSide detect_ocean_side(const ImageView& mask_small);
double ahead_horizon_ocean_ratio(const ImageView& mask_small);
CoastlineAnalysis analyze_coastline(const ImageView& mask_small,
                                    OceanSide active_side,
                                    double desired_offset_px_720 = 165.0);
BridgeGlideDecision evaluate_bridge_glide(const CoastlineAnalysis& cur,
                                          std::optional<double> prev_ahead_edge_x_720,
                                          double ahead_water_abort = 0.35,
                                          double jump_threshold_px = 165.0);

// 仅在背海陆地低饱和固体/绿草上计算帧差，抑制海浪与角色自身晃动。
double coastal_scene_motion(const ImageView& prev_bgr,
                            const ImageView& cur_bgr,
                            OceanSide ocean_side);

// 信标寻路陆地帧差（屏蔽高饱和海面）。
double beacon_scene_motion(const ImageView& prev_bgr, const ImageView& cur_bgr);

// 前方走廊阻挡（巨型礁石墙 / 崖壁）检测。
bool has_ahead_boulder_wall(const ImageView& frame_bgr, const ImageView& mask_small);

// 沙滩 LAB 局部显著度可拾取物候选。
std::vector<BeachCollectible> detect_beach_collectibles(const ImageView& frame_bgr,
                                                        const ImageView& ocean_mask_small);

// ---- 品质分级与鱼影检测（纯视觉多分支 + ONNX 融合） ----
FishQuality classify_fish_quality(const FishShadow& fish);
bool matches_target_quality(const FishShadow& fish, std::string_view target_quality);
void sort_fish_shadows(std::vector<FishShadow>& list,
                       const Point& player_pt,
                       std::string_view target_quality = "all");
std::vector<FishShadow> merge_fish_shadows(std::vector<FishShadow> primary,
                                           const std::vector<FishDetection>& onnx_dets,
                                           double dist_px = 42.0,
                                           double scale = 1.0);

std::vector<FishShadow> detect_fish_shadows(const ImageView& frame_bgr,
                                            const CoordMapper& mapper,
                                            const OceanSegmentResult* cached_ocean = nullptr,
                                            INeuralDetectProvider* nn_provider = nullptr,
                                            const FishDetector* fallback_detector = nullptr,
                                            bool use_onnx = true,
                                            std::optional<Point> exclude_xy = std::nullopt,
                                            std::string_view target_quality = "all");

std::vector<FishShadow> detect_river_fish_shadows(const ImageView& frame_bgr,
                                                  const CoordMapper& mapper,
                                                  const RiverSegmentResult* cached_river = nullptr,
                                                  INeuralDetectProvider* nn_provider = nullptr,
                                                  const FishDetector* fallback_detector = nullptr,
                                                  bool use_onnx = true,
                                                  std::string_view target_quality = "all");

std::vector<FishShadow> detect_bazaar_canal_fish(const ImageView& frame_bgr,
                                                 const CoordMapper& mapper,
                                                 INeuralDetectProvider* nn_provider = nullptr,
                                                 const FishDetector* fallback_detector = nullptr,
                                                 bool use_onnx = true);

// 星空街市避让竞争玩家：检测他人珊瑚红浮漂或纯白细鱼线。
CompetitorHit detect_bazaar_competitor(const ImageView& frame_bgr,
                                       const ImageView& canal_mask_small,
                                       std::optional<Point> self_bobber = std::nullopt);

// ---- 瞄准浮标检测（cast_bobber_hit.png / cast_bobber_miss.png + 环连续性 + 陆地红圈） ----
class BobberDetector {
public:
    static constexpr double kMatchThreshold = 0.56;

    Result<bool> load_from_resolver(const ResourceResolver& resolver);
    void set_templates(const Image& hit_tpl, const Image& miss_tpl);
    bool has_templates() const { return !hit_hp_.empty() || !miss_hp_.empty(); }

    BobberHit detect(const ImageView& frame_bgr,
                     const CoordMapper& mapper,
                     std::optional<Point> predicted_xy = std::nullopt) const;

    static std::optional<BobberHit> detect_red_land_ring(const ImageView& frame_bgr,
                                                         const CoordMapper& mapper);
    // 纯 C++20 可分离 13x13 灰度顶帽滤波：从日落暖红沙滩中分离细红色瞄准环。
    static Image red_prominence_tophat_13x13(const ImageView& bgr);

private:
    static Image make_whiteness_highpass(const ImageView& bgr);
    static BobberState classify_ring(const ImageView& bgr,
                                     const Point& center,
                                     double scale,
                                     double* out_cov,
                                     int* out_trans);

    Image hit_hp_;
    Image miss_hp_;
};

} // namespace petit
