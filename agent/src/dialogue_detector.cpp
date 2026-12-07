#include "petit/dialogue_detector.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

#include "petit/png_loader.hpp"

namespace petit {

MaskedTemplate DialogueDetector::make_masked_template(const Image& raw, std::string name) {
    MaskedTemplate out;
    out.name = std::move(name);
    if (raw.empty() || raw.channels() < 3) {
        return out;
    }
    out.bgr = to_bgr24(raw.view());
    out.alpha = extract_alpha_channel(raw.view());
    return out;
}

Result<bool> DialogueDetector::load_from_resolver(const ResourceResolver& resolver) {
    bool loaded_any = false;
    if (const auto p = resolver.resolve_image("dialogue/bubble_quote.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (!img.ok()) {
            return Result<bool>::failure("加载 bubble_quote.png 失败: " + img.error);
        }
        set_quote_template(img.value, "bubble_quote.png");
        loaded_any = true;
    }
    arrow_templates_.clear();
    for (const char* name : {"continue_cream.png", "continue_gold.png"}) {
        if (const auto p = resolver.resolve_image(std::string("dialogue/") + name); p.has_value()) {
            auto img = load_png_file(*p);
            if (!img.ok()) {
                return Result<bool>::failure(std::string("加载 ") + name + " 失败: " + img.error);
            }
            add_arrow_template(img.value, name);
            loaded_any = true;
        }
    }
    dots_templates_.clear();
    if (const auto p = resolver.resolve_image("dialogue/continue_dots.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (!img.ok()) {
            return Result<bool>::failure("加载 continue_dots.png 失败: " + img.error);
        }
        add_dots_template(img.value, "continue_dots.png");
        loaded_any = true;
    }
    return Result<bool>::success(loaded_any);
}

void DialogueDetector::set_quote_template(const Image& bgra_or_bgr, std::string name) {
    quote_template_ = make_masked_template(bgra_or_bgr, std::move(name));
}

void DialogueDetector::add_arrow_template(const Image& bgra_or_bgr, std::string name) {
    auto tpl = make_masked_template(bgra_or_bgr, std::move(name));
    if (!tpl.bgr.empty()) {
        arrow_templates_.push_back(std::move(tpl));
    }
}

void DialogueDetector::add_dots_template(const Image& bgra_or_bgr, std::string name) {
    auto tpl = make_masked_template(bgra_or_bgr, std::move(name));
    if (!tpl.bgr.empty()) {
        dots_templates_.push_back(std::move(tpl));
    }
}

std::pair<double, double> DialogueDetector::match_masked_scaled(const ImageView& crop,
                                                                const MaskedTemplate& tpl,
                                                                double ui_scale) {
    if (crop.empty() || tpl.bgr.empty()) {
        return {0.0, 0.0};
    }
    Image bgr_scaled;
    Image alpha_scaled;
    ImageView bgr_v = tpl.bgr.view();
    ImageView alpha_v = tpl.alpha.view();
    if (std::abs(ui_scale - 1.0) >= 1e-3) {
        const int tw = std::max(4, static_cast<int>(std::lround(tpl.bgr.width() * ui_scale)));
        const int th = std::max(4, static_cast<int>(std::lround(tpl.bgr.height() * ui_scale)));
        const InterpMode mode = ui_scale < 1.0 ? InterpMode::Area : InterpMode::Bilinear;
        bgr_scaled = resize(tpl.bgr.view(), tw, th, mode);
        alpha_scaled = resize(tpl.alpha.view(), tw, th, mode);
        bgr_v = bgr_scaled.view();
        alpha_v = alpha_scaled.view();
    }
    if (crop.width() < bgr_v.width() || crop.height() < bgr_v.height()) {
        return {0.0, 0.0};
    }
    const MatchResult sq = match_template_best(crop, bgr_v, MatchMethod::OneMinusSqDiffNormed, alpha_v);
    const MatchResult cc = match_template_best(crop, bgr_v, MatchMethod::CCoeffNormed, alpha_v);
    const double sq_val = (sq.valid && std::isfinite(sq.score)) ? sq.score : 0.0;
    const double cc_val = (cc.valid && std::isfinite(cc.score)) ? cc.score : 0.0;
    return {sq_val, cc_val};
}

bool DialogueDetector::has_cream_bubble_body(const ImageView& frame, const CoordMapper& mapper) {
    if (frame.empty() || frame.channels() < 3) {
        return false;
    }
    const Rect roi = mapper.roi("bubble_interior").clamped(frame.width(), frame.height());
    if (roi.empty()) {
        return false;
    }
    const ImageView box = frame.subview(roi);
    const int sc = box.channels();
    const int total = box.width() * box.height();
    if (total == 0) {
        return false;
    }
    int cream_cnt = 0;
    int ink_cnt = 0;
    for (int y = 0; y < box.height(); ++y) {
        const std::uint8_t* row = box.row(y);
        for (int x = 0; x < box.width(); ++x) {
            const int b = row[x * sc + 0];
            const int g = row[x * sc + 1];
            const int r = row[x * sc + 2];
            // 暖奶油底色（中位 BGR ≈ [212, 234, 236]）。
            if (b >= 190 && b <= 238 && g >= 215 && g <= 252 && r >= 220 && r <= 254 && r >= b + 10) {
                ++cream_cnt;
            }
            const int diff = std::max({std::abs(b - 212), std::abs(g - 234), std::abs(r - 236)});
            if (diff > 35) {
                ++ink_cnt;
            }
        }
    }
    if (static_cast<double>(cream_cnt) / static_cast<double>(total) < kMinCreamRatio) {
        return false;
    }
    return static_cast<double>(ink_cnt) / static_cast<double>(total) >= kMinInkRatio;
}

std::vector<Rect> DialogueDetector::find_choice_pills(const ImageView& frame, const CoordMapper& mapper) {
    std::vector<Rect> out;
    if (frame.empty() || frame.channels() < 3) {
        return out;
    }
    const Rect roi = mapper.roi("dialogue_choice").clamped(frame.width(), frame.height());
    if (roi.empty()) {
        return out;
    }
    const double s = std::max(0.25, mapper.scale());
    const int min_w = std::max(24, static_cast<int>(std::lround(85.0 * s)));
    const int min_h = std::max(10, static_cast<int>(std::lround(30.0 * s)));
    const int max_h = std::max(min_h, static_cast<int>(std::lround(96.0 * s)));

    const ImageView crop = frame.subview(roi);
    const int cw = crop.width();
    const int ch = crop.height();
    const int sc = crop.channels();
    Image gold_mask(cw, ch, 1, 0);
    Image charcoal_mask(cw, ch, 1, 0);
    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* row = crop.row(y);
        std::uint8_t* gr = gold_mask.row(y);
        std::uint8_t* cr = charcoal_mask.row(y);
        for (int x = 0; x < cw; ++x) {
            const int b = row[x * sc + 0];
            const int g = row[x * sc + 1];
            const int r = row[x * sc + 2];
            // 金色任务胶囊使用 ±4 紧容差，避免与身后 3D 黄色木门等场景粘连。
            if (std::abs(b - 106) <= 4 && std::abs(g - 211) <= 4 && std::abs(r - 244) <= 4) {
                gr[x] = 255;
            }
            if (std::abs(b - 42) <= 14 && std::abs(g - 46) <= 14 && std::abs(r - 53) <= 14) {
                cr[x] = 255;
            }
        }
    }

    struct PillItem {
        int priority; // 0 = 金色任务胶囊，1 = 炭黑普通胶囊
        Rect box;
    };
    std::vector<PillItem> found;

    for (const auto& st : connected_components(gold_mask.view())) {
        if (st.w < min_w || st.h < min_h || st.h > max_h) {
            continue;
        }
        if (static_cast<double>(st.area) / static_cast<double>(st.w * st.h) < 0.50) {
            continue;
        }
        int dark_cnt = 0;
        for (int y = st.y; y < st.y + st.h; ++y) {
            const std::uint8_t* row = crop.row(y);
            for (int x = st.x; x < st.x + st.w; ++x) {
                const std::uint8_t* p = row + x * sc;
                if (p[0] < 120 && p[1] < 120 && p[2] < 130) {
                    ++dark_cnt;
                }
            }
        }
        if (static_cast<double>(dark_cnt) / static_cast<double>(st.w * st.h) >= 0.015) {
            found.push_back({0, {roi.x + st.x, roi.y + st.y, st.w, st.h}});
        }
    }

    for (const auto& st : connected_components(charcoal_mask.view())) {
        if (st.w < min_w || st.h < min_h || st.h > max_h) {
            continue;
        }
        if (static_cast<double>(st.area) / static_cast<double>(st.w * st.h) < 0.50) {
            continue;
        }
        int white_cnt = 0;
        for (int y = st.y; y < st.y + st.h; ++y) {
            const std::uint8_t* row = crop.row(y);
            for (int x = st.x; x < st.x + st.w; ++x) {
                const std::uint8_t* p = row + x * sc;
                if (p[0] > 190 && p[1] > 190 && p[2] > 190) {
                    ++white_cnt;
                }
            }
        }
        if (static_cast<double>(white_cnt) / static_cast<double>(st.w * st.h) >= 0.015) {
            found.push_back({1, {roi.x + st.x, roi.y + st.y, st.w, st.h}});
        }
    }

    std::sort(found.begin(), found.end(), [](const PillItem& a, const PillItem& b) {
        return std::tie(a.priority, a.box.y) < std::tie(b.priority, b.box.y);
    });
    out.reserve(found.size());
    for (const auto& item : found) {
        out.push_back(item.box);
    }
    return out;
}

bool DialogueDetector::has_waiting_dots(const ImageView& frame, const CoordMapper& mapper) const {
    if (frame.empty() || frame.channels() < 3) {
        return false;
    }
    const double s = std::max(0.25, mapper.scale());
    const Rect geom_roi = mapper.roi("dialogue_dots_geom").clamped(frame.width(), frame.height());
    if (!geom_roi.empty()) {
        const ImageView crop = frame.subview(geom_roi);
        const int sc = crop.channels();
        Image diff_mask(crop.width(), crop.height(), 1, 0);
        for (int y = 0; y < crop.height(); ++y) {
            const std::uint8_t* row = crop.row(y);
            std::uint8_t* mrow = diff_mask.row(y);
            for (int x = 0; x < crop.width(); ++x) {
                const int b = row[x * sc + 0];
                const int g = row[x * sc + 1];
                const int r = row[x * sc + 2];
                const int d = std::max({std::abs(b - 212), std::abs(g - 234), std::abs(r - 236)});
                if (d > 25) {
                    mrow[x] = 255;
                }
            }
        }
        const int min_d = std::max(3, static_cast<int>(std::lround(8.0 * s)));
        const int max_d = std::max(min_d, static_cast<int>(std::lround(18.0 * s)));
        const int min_area = std::max(10, static_cast<int>(std::lround(50.0 * s * s)));
        const int max_dy = std::max(2, static_cast<int>(std::lround(4.0 * s)));

        std::vector<int> ys;
        for (const auto& st : connected_components(diff_mask.view())) {
            if (st.w >= min_d && st.w <= max_d && st.h >= min_d && st.h <= max_d && st.area >= min_area) {
                ys.push_back(st.y);
            }
        }
        if (ys.size() >= 3) {
            const auto [mn, mx] = std::minmax_element(ys.begin(), ys.end());
            if ((*mx - *mn) <= max_dy) {
                return true;
            }
        }
    }

    const Rect dots_roi = mapper.roi("dialogue_dots").clamped(frame.width(), frame.height());
    if (!dots_roi.empty()) {
        const ImageView crop = frame.subview(dots_roi);
        for (const auto& tpl : dots_templates_) {
            const auto [sq, cc] = match_masked_scaled(crop, tpl, s);
            if (sq >= kDotsSqThreshold && cc >= kDotsCcThreshold) {
                return true;
            }
        }
    }
    return false;
}

std::optional<DialogueHit> DialogueDetector::detect(const ImageView& frame,
                                                    const CoordMapper& mapper) const {
    if (frame.empty() || frame.channels() < 3) {
        return std::nullopt;
    }
    if (!has_cream_bubble_body(frame, mapper)) {
        return std::nullopt;
    }

    const double s = std::max(0.25, mapper.scale());
    double quote_sq = 1.0;
    double quote_cc = 1.0;
    if (!quote_template_.bgr.empty()) {
        const Rect qroi = mapper.roi("bubble_quote").clamped(frame.width(), frame.height());
        const auto [sq, cc] = match_masked_scaled(frame.subview(qroi), quote_template_, s);
        if (sq < kQuoteSqThreshold || cc < kQuoteCcThreshold) {
            return std::nullopt;
        }
        quote_sq = sq;
        quote_cc = cc;
    }

    const auto pills = find_choice_pills(frame, mapper);
    if (!pills.empty()) {
        DialogueHit hit{};
        hit.kind = DialogueKind::Choice;
        hit.label = "choice_" + std::to_string(pills.size());
        hit.sq_score = 1.0;
        hit.cc_score = 1.0;
        hit.box = pills.front();
        hit.choice_boxes = pills;
        return hit;
    }

    // 三点等待波浪 `○ ○ ○` 表示剧情等待/动画演出，无法加速跳过，直接返回 nullopt 暂停。
    if (has_waiting_dots(frame, mapper)) {
        return std::nullopt;
    }

    const Rect aroi = mapper.roi("dialogue_arrow").clamped(frame.width(), frame.height());
    if (!aroi.empty() && !arrow_templates_.empty()) {
        const ImageView acrop = frame.subview(aroi);
        std::optional<DialogueHit> best_arrow;
        for (const auto& tpl : arrow_templates_) {
            const auto [sq, cc] = match_masked_scaled(acrop, tpl, s);
            if (sq >= kArrowSqThreshold && cc >= kArrowCcThreshold) {
                DialogueHit cand{DialogueKind::Teardrop, tpl.name, sq, cc, aroi, {}};
                if (!best_arrow.has_value() ||
                    std::tie(cand.cc_score, cand.sq_score) >
                        std::tie(best_arrow->cc_score, best_arrow->sq_score)) {
                    best_arrow = std::move(cand);
                }
            }
        }
        if (best_arrow.has_value()) {
            return best_arrow;
        }
    }

    DialogueHit typing{};
    typing.kind = DialogueKind::Typing;
    typing.label = "typing";
    typing.sq_score = quote_sq;
    typing.cc_score = quote_cc;
    typing.box = mapper.roi("bubble_interior").clamped(frame.width(), frame.height());
    return typing;
}

} // namespace petit
