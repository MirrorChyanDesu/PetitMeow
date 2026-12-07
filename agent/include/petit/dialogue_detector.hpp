#pragma once

#include <optional>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/types.hpp"

namespace petit {

enum class DialogueKind {
    Choice,   // 出现金色任务或炭黑选项胶囊 -> 暂停等待用户或由过饱取消逻辑处理
    Teardrop, // 底部泪滴继续图标就绪 -> 点击推进
    Typing,   // 对话气泡正在逐字显示且无三点等待波浪 -> 可选点击加速
};

struct DialogueHit {
    DialogueKind kind = DialogueKind::Typing;
    std::string label;
    double sq_score = 0.0;
    double cc_score = 0.0;
    Rect box{};
    std::vector<Rect> choice_boxes;
};

struct MaskedTemplate {
    std::string name;
    Image bgr;
    Image alpha;
};

// 自动对话推进检测器（对齐 MaaPetit exploration.py DialogueDetector）。
class DialogueDetector {
public:
    static constexpr double kMinCreamRatio = 0.62;
    static constexpr double kMinInkRatio = 0.003;
    static constexpr double kQuoteSqThreshold = 0.95;
    static constexpr double kQuoteCcThreshold = 0.88;
    static constexpr double kDotsSqThreshold = 0.91;
    static constexpr double kDotsCcThreshold = 0.75;
    static constexpr double kArrowSqThreshold = 0.91;
    static constexpr double kArrowCcThreshold = 0.72;

    DialogueDetector() = default;

    Result<bool> load_from_resolver(const ResourceResolver& resolver);
    void set_quote_template(const Image& bgra_or_bgr, std::string name = "bubble_quote.png");
    void add_arrow_template(const Image& bgra_or_bgr, std::string name);
    void add_dots_template(const Image& bgra_or_bgr, std::string name = "continue_dots.png");

    bool has_quote_template() const { return !quote_template_.bgr.empty(); }

    static bool has_cream_bubble_body(const ImageView& frame, const CoordMapper& mapper);
    static std::vector<Rect> find_choice_pills(const ImageView& frame, const CoordMapper& mapper);
    bool has_waiting_dots(const ImageView& frame, const CoordMapper& mapper) const;

    // 若未检测到对话气泡或正处于三点波浪 `○ ○ ○` 等待状态，返回 std::nullopt。
    std::optional<DialogueHit> detect(const ImageView& frame, const CoordMapper& mapper) const;

private:
    static MaskedTemplate make_masked_template(const Image& raw, std::string name);
    static std::pair<double, double> match_masked_scaled(const ImageView& crop,
                                                         const MaskedTemplate& tpl,
                                                         double ui_scale);

    MaskedTemplate quote_template_{};
    std::vector<MaskedTemplate> arrow_templates_;
    std::vector<MaskedTemplate> dots_templates_;
};

} // namespace petit
