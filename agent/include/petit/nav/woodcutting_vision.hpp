#pragma once

#include <optional>
#include <string>

#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 3D 主画面树干圆柱候选（坐标单位为输入帧像素，offset_x_norm ∈ [-1, 1]）。
struct TrunkCandidate {
    double cx = 0.0;
    double cy = 0.0;
    double base_y = 0.0;
    double width = 0.0;
    double height = 0.0;
    double score = 0.0;
    double offset_x_norm = 0.0;
    std::string kind; // "warm_bark" | "cool_bark" | "dark_bark"
    Rect bbox{};
};

// 单次挥斧命中反馈（综合树冠/树干晃动脉冲、树干金色砍痕增量与拾取提示）。
struct ChopFeedback {
    bool hit = false;
    double canopy_motion = 0.0;
    double scar_delta = 0.0;
    bool pickup_seen = false;
};

// 夜间与昼间通用的 3D 树干圆柱检测器：
// 支持向光暖棕树皮（V>=24）、背光冷灰树皮（V>=22）与相对背景暗树皮（V<=bg_v-10），
// 自适应暗夜亮度缩放 lum_scale=clamp(med_v/135, 0.35, 1.0) 与上半 60% 核心柱体垂直各向异性复核。
std::optional<TrunkCandidate> detect_3d_tree_trunk(const ImageView& frame,
                                                   std::optional<Rect> roi = std::nullopt,
                                                   bool ignore_center_player = true);

// 估算树干区域金色砍痕像素占比（HSV H∈[14,24], S>=48, V>=132）。
double detect_gold_scar_ratio(const ImageView& frame,
                              std::optional<Rect> trunk_box = std::nullopt);

// 综合前后帧晃动脉冲、金色砍痕增量与拾取提示判断单次挥斧是否命中树干。
ChopFeedback detect_chop_hit_feedback(const ImageView& before_frame,
                                      const ImageView& after_frame,
                                      std::optional<Rect> trunk_box = std::nullopt,
                                      bool pickup_hit = false);

} // namespace petit::nav
