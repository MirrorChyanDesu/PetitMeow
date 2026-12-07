#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/types.hpp"

namespace petit {

inline constexpr int kMaxEatAttempts = 2;
inline constexpr double kEatSettleTimeoutS = 3.6;
inline constexpr double kEatPollIntervalS = 0.45;
inline constexpr double kOvereatToastCooldownS = 1.2;

// 关键词表（精确对齐 MaaPetit fishing_vision.py & food_vision.py）。
const std::vector<std::string_view>& no_stamina_keywords();
const std::vector<std::string_view>& bag_full_keywords();
const std::vector<std::string_view>& reject_cast_keywords();
const std::vector<std::string_view>& overeat_confirm_keywords();
const std::vector<std::string_view>& overeat_continue_keywords();
const std::vector<std::string_view>& overeat_cancel_keywords();
const std::vector<std::string_view>& blocking_overlay_prompt_keywords();
const std::vector<std::string_view>& blocking_overlay_title_keywords();
const std::vector<std::string_view>& blocking_overlay_forbid_keywords();

bool contains_any_keyword(const std::vector<std::string>& texts,
                          const std::vector<std::string_view>& keywords);
bool is_no_stamina_texts(const std::vector<std::string>& texts);
bool is_bag_full_texts(const std::vector<std::string>& texts);
bool is_reject_cast_texts(const std::vector<std::string>& texts);
bool is_overeat_confirm_texts(const std::vector<std::string>& texts);
bool is_overeat_continue_texts(const std::vector<std::string>& texts);
bool is_overeat_cancel_text(std::string_view text);

struct IncomingCallHit {
    Point hangup{};      // 映射回原图物理像素的红色挂断钮中心
    Point answer{};      // 映射回原图物理像素的绿色接听钮中心
    Point hangup_720{};  // 归一化 1280x720 (TopRight 锚点) 红色挂断钮中心
    Point answer_720{};  // 归一化 1280x720 (TopRight 锚点) 绿色接听钮中心
    double cream_ratio = 0.0;
    double gap_cream = 0.0;
    int red_px = 0;
    int green_px = 0;
};

// 右上角「友邻来电」胶囊柔性检测 ROI（1280x720 下为 (820, 95, 450, 145)）。
inline constexpr RoiSpec kIncomingCallRoiSpec{Anchor::TopRight, -460.0, 95.0, 450.0, 145.0};
inline constexpr int kIncomingCallNormW = 450;
inline constexpr int kIncomingCallNormH = 145;

// 零延迟柔性连通域检测右上角「友邻来电」浮窗（适配 PC/移动端 UI 缩放与偏移，实机负样本 0 误报）。
std::optional<IncomingCallHit> detect_incoming_call_popup(const ImageView& frame_bgr,
                                                          const CoordMapper& mapper);
std::optional<IncomingCallHit> detect_incoming_call_popup(const ImageView& frame_bgr);

struct FoodStatus {
    bool hud_visible = false;
    bool hunger_zero = false;
    bool low_stamina_toast = false;
    bool food_configured = false;
    bool zero_geometry_ok = false;
    double zero_score = 0.0;
    double toast_score = 0.0;
    double empty_score = 0.0;
};

// 移动端零饥饿与低体力检测器。
// 注意：严禁加载或依赖 PC 键帽模板 food_z_key.png，移动端直接结合橙色空心 "0"、
// 低体力暗条吐司与 food_empty.png 区分已配置食物 vs 空槽。
class FoodVision {
public:
    static constexpr double kZeroMaskCcThreshold = 0.76;
    static constexpr double kEmptySlotGrayCcThreshold = 0.78;
    static constexpr double kLowStaminaToastCcThreshold = 0.78;

    FoodVision() = default;

    Result<bool> load_from_resolver(const ResourceResolver& resolver);
    void set_zero_mask_template(const Image& gray_mask);
    void set_empty_slot_template(const Image& image);
    void set_no_stamina_template(const Image& image);

    bool has_zero_mask() const { return !zero_mask_.empty(); }
    bool has_empty_template() const { return !empty_gray_.empty(); }
    bool has_no_stamina_template() const { return !no_stamina_gray_.empty(); }

    // 单独检测橙色空心 "0"：返回 geometry 是否通过及模板相关分数（无模板时几何通过返回 1.0）。
    double match_hunger_zero(const ImageView& frame,
                             const CoordMapper& mapper,
                             bool* out_geometry_ok = nullptr) const;
    double match_low_stamina_toast(const ImageView& frame, const CoordMapper& mapper) const;
    double match_empty_slot(const ImageView& frame, const CoordMapper& mapper) const;

    FoodStatus inspect(const ImageView& frame, const CoordMapper& mapper) const;

private:
    static Image scaled_template(const Image& base_gray, double ui_scale);

    Image zero_mask_;
    Image empty_gray_;
    Image no_stamina_gray_;
};

} // namespace petit
