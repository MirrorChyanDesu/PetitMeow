#include "petit/food_vision.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "petit/png_loader.hpp"

namespace petit {

namespace {

std::string join_trimmed(const std::vector<std::string>& texts) {
    std::string out;
    for (const auto& t : texts) {
        std::size_t a = 0;
        std::size_t b = t.size();
        while (a < b && (t[a] == ' ' || t[a] == '\t' || t[a] == '\r' || t[a] == '\n')) ++a;
        while (b > a && (t[b - 1] == ' ' || t[b - 1] == '\t' || t[b - 1] == '\r' || t[b - 1] == '\n')) --b;
        if (b > a) {
            out.append(t.data() + a, b - a);
        }
    }
    return out;
}

} // namespace

const std::vector<std::string_view>& no_stamina_keywords() {
    static const std::vector<std::string_view> kList = {
        "没有力气", "无法使用工具", "食用食物", "体力不足", "饱食度不足",
    };
    return kList;
}

const std::vector<std::string_view>& bag_full_keywords() {
    static const std::vector<std::string_view> kList = {
        "背包已满", "背包空间不足", "背包满了", "鱼竿损坏", "工具耐久", "鱼饵不足", "没有鱼饵",
    };
    return kList;
}

const std::vector<std::string_view>& reject_cast_keywords() {
    static const std::vector<std::string_view> kList = {
        "离水面近一点", "无法钓鱼", "不可钓鱼", "不能钓鱼", "太远",
    };
    return kList;
}

const std::vector<std::string_view>& overeat_confirm_keywords() {
    // 精确对齐 MaaPetit agent/food_vision.py:48-63 的 14 个关键词。
    static const std::vector<std::string_view> kList = {
        "还不是很饿", "不是很饿", "需要吃饭吗", "无法恢复", "无法完全恢复",
        "不会恢复", "溢出", "继续食用", "确定食用", "是否食用",
        "确认食用", "饱食度已满", "体力已满", "力气已满",
    };
    return kList;
}

const std::vector<std::string_view>& overeat_continue_keywords() {
    static const std::vector<std::string_view> kList = {
        "继续食用", "确定食用", "确认食用",
    };
    return kList;
}

const std::vector<std::string_view>& overeat_cancel_keywords() {
    static const std::vector<std::string_view> kList = {
        "取消",
    };
    return kList;
}

const std::vector<std::string_view>& blocking_overlay_prompt_keywords() {
    static const std::vector<std::string_view> kList = {
        "点击任意处领取奖励", "点击任意位置领取奖励", "点击任意处领取",
        "点击屏幕领取", "点击屏幕继续", "点击空白处继续",
        "点击任意位置继续", "点击任意处继续", "点击继续",
    };
    return kList;
}

const std::vector<std::string_view>& blocking_overlay_title_keywords() {
    // 严禁放入裸 "种星月卡"，避免月卡推广/续费弹窗在无领取提示词时触发误点。
    static const std::vector<std::string_view> kList = {
        "种星月卡每日福利", "每日福利", "获得物品", "恭喜获得",
    };
    return kList;
}

const std::vector<std::string_view>& blocking_overlay_forbid_keywords() {
    static const std::vector<std::string_view> kList = {
        "购买", "续费", "充值", "消耗", "前往", "退出游戏", "确定退出",
        "¥", "￥", "开通", "订阅", "商城",
    };
    return kList;
}

bool contains_any_keyword(const std::vector<std::string>& texts,
                          const std::vector<std::string_view>& keywords) {
    const std::string joined = join_trimmed(texts);
    if (joined.empty()) {
        return false;
    }
    for (std::string_view kw : keywords) {
        if (joined.find(kw) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool is_no_stamina_texts(const std::vector<std::string>& texts) {
    return contains_any_keyword(texts, no_stamina_keywords());
}

bool is_bag_full_texts(const std::vector<std::string>& texts) {
    return contains_any_keyword(texts, bag_full_keywords());
}

bool is_reject_cast_texts(const std::vector<std::string>& texts) {
    return contains_any_keyword(texts, reject_cast_keywords());
}

bool is_overeat_confirm_texts(const std::vector<std::string>& texts) {
    return contains_any_keyword(texts, overeat_confirm_keywords());
}

bool is_overeat_continue_texts(const std::vector<std::string>& texts) {
    return contains_any_keyword(texts, overeat_continue_keywords());
}

bool is_overeat_cancel_text(std::string_view text) {
    for (std::string_view kw : overeat_cancel_keywords()) {
        if (text.find(kw) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

Result<bool> FoodVision::load_from_resolver(const ResourceResolver& resolver) {
    // 严禁加载 exploration/food_z_key.png（含 PC [Z] 键帽，移动端不存在）。
    bool loaded_any = false;
    if (const auto p = resolver.resolve_image("exploration/food_zero_mask.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (!img.ok()) {
            return Result<bool>::failure("加载 food_zero_mask.png 失败: " + img.error);
        }
        set_zero_mask_template(img.value);
        loaded_any = true;
    }
    if (const auto p = resolver.resolve_image("exploration/food_empty.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (!img.ok()) {
            return Result<bool>::failure("加载 food_empty.png 失败: " + img.error);
        }
        set_empty_slot_template(img.value);
        loaded_any = true;
    }
    if (const auto p = resolver.resolve_image("exploration/food_no_stamina.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (!img.ok()) {
            return Result<bool>::failure("加载 food_no_stamina.png 失败: " + img.error);
        }
        set_no_stamina_template(img.value);
        loaded_any = true;
    }
    return Result<bool>::success(loaded_any);
}

void FoodVision::set_zero_mask_template(const Image& gray_mask) {
    zero_mask_ = to_gray8(gray_mask.view());
}

void FoodVision::set_empty_slot_template(const Image& image) {
    empty_gray_ = to_gray8(image.view());
}

void FoodVision::set_no_stamina_template(const Image& image) {
    no_stamina_gray_ = to_gray8(image.view());
}

Image FoodVision::scaled_template(const Image& base_gray, double ui_scale) {
    if (base_gray.empty()) {
        return {};
    }
    if (std::abs(ui_scale - 1.0) < 1e-3) {
        return base_gray;
    }
    const int tw = std::max(4, static_cast<int>(std::lround(base_gray.width() * ui_scale)));
    const int th = std::max(4, static_cast<int>(std::lround(base_gray.height() * ui_scale)));
    return resize(base_gray.view(), tw, th, ui_scale < 1.0 ? InterpMode::Area : InterpMode::Bilinear);
}

double FoodVision::match_hunger_zero(const ImageView& frame,
                                     const CoordMapper& mapper,
                                     bool* out_geometry_ok) const {
    if (out_geometry_ok != nullptr) {
        *out_geometry_ok = false;
    }
    if (frame.empty() || frame.channels() < 3) {
        return 0.0;
    }
    const Rect roi = mapper.roi("hunger_zero").clamped(frame.width(), frame.height());
    if (roi.empty()) {
        return 0.0;
    }
    const double s = std::max(0.25, mapper.scale());
    const ImageView crop = frame.subview(roi);
    const int w = crop.width();
    const int h = crop.height();
    const int sc = crop.channels();

    Image mask(w, h, 1, 0);
    int px_count = 0;
    int min_x = w;
    int max_x = -1;
    int min_y = h;
    int max_y = -1;
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = crop.row(y);
        std::uint8_t* mrow = mask.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = row + x * sc;
            std::uint8_t hv = 0, sv = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hv, sv, vv);
            if (hv >= 4 && hv <= 22 && sv >= 135 && vv >= 135) {
                mrow[x] = 255;
                ++px_count;
                min_x = std::min(min_x, x);
                max_x = std::max(max_x, x);
                min_y = std::min(min_y, y);
                max_y = std::max(max_y, y);
            }
        }
    }

    // 1280x720 下单个橙色空心 "0" 约 85 像素，严格范围 45..135。
    const int min_px = std::max(12, static_cast<int>(std::lround(45.0 * s * s)));
    const int max_px = std::max(min_px + 1, static_cast<int>(std::lround(135.0 * s * s)));
    if (px_count < min_px || px_count > max_px || max_x < min_x || max_y < min_y) {
        return 0.0;
    }

    const int bw = max_x - min_x + 1;
    const int bh = max_y - min_y + 1;
    const int min_bw = std::max(4, static_cast<int>(std::lround(7.0 * s)));
    const int max_bw = std::max(min_bw, static_cast<int>(std::lround(16.0 * s)));
    const int min_bh = std::max(6, static_cast<int>(std::lround(11.0 * s)));
    const int max_bh = std::max(min_bh, static_cast<int>(std::lround(21.0 * s)));
    // 拒绝两位数（如 "10" / "20" 宽 >= 18px）或扁长噪点。
    if (bw < min_bw || bw > max_bw || bh < min_bh || bh > max_bh) {
        return 0.0;
    }

    // 校验 "0" 中心空心，拒绝实心橙色色块或非零数字。
    const int cx0 = min_x + std::max(1, bw / 3);
    const int cx1 = max_x - std::max(1, bw / 3) + 1;
    const int cy0 = min_y + std::max(2, bh / 3);
    const int cy1 = max_y - std::max(2, bh / 3) + 1;
    if (cx1 > cx0 && cy1 > cy0) {
        const int inner_area = (cx1 - cx0) * (cy1 - cy0);
        const int inner_orange = count_nonzero(mask.view(), {cx0, cy0, cx1 - cx0, cy1 - cy0});
        if (static_cast<double>(inner_orange) / static_cast<double>(inner_area) > 0.35) {
            return 0.0;
        }
    }

    if (out_geometry_ok != nullptr) {
        *out_geometry_ok = true;
    }
    if (zero_mask_.empty()) {
        // 未提供模板文件时，仅凭橙色空心几何通过给出 0.85 兜底分（高于 0.76）。
        return 0.85;
    }

    const Image tpl = scaled_template(zero_mask_, s);
    if (mask.width() < tpl.width() || mask.height() < tpl.height()) {
        return 0.0;
    }
    const MatchResult res = match_template_best(mask.view(), tpl.view(), MatchMethod::CCoeffNormed);
    return (res.valid && std::isfinite(res.score) && res.score <= 1.01) ? std::max(0.0, res.score) : 0.0;
}

double FoodVision::match_low_stamina_toast(const ImageView& frame, const CoordMapper& mapper) const {
    if (no_stamina_gray_.empty() || frame.empty() || frame.channels() < 3) {
        return 0.0;
    }
    const Rect strip_roi = mapper.roi("low_stamina_strip").clamped(frame.width(), frame.height());
    if (strip_roi.empty()) {
        return 0.0;
    }
    const ImageView strip = frame.subview(strip_roi);
    const int sc = strip.channels();
    int dark_cnt = 0;
    const int total = strip.width() * strip.height();
    for (int y = 0; y < strip.height(); ++y) {
        const std::uint8_t* row = strip.row(y);
        for (int x = 0; x < strip.width(); ++x) {
            const int b = row[x * sc + 0];
            const int g = row[x * sc + 1];
            const int r = row[x * sc + 2];
            if (b < 118 && g < 118 && r < 122 && std::abs(r - b) < 35) {
                ++dark_cnt;
            }
        }
    }
    if (total == 0 || static_cast<double>(dark_cnt) / static_cast<double>(total) < 0.45) {
        return 0.0;
    }

    const Rect toast_roi = mapper.roi("low_stamina_toast").clamped(frame.width(), frame.height());
    if (toast_roi.empty()) {
        return 0.0;
    }
    const double s = std::max(0.25, mapper.scale());
    const Image crop_gray = to_gray8(frame.subview(toast_roi));
    const Image tpl = scaled_template(no_stamina_gray_, s);
    if (crop_gray.width() < tpl.width() || crop_gray.height() < tpl.height()) {
        return 0.0;
    }

    const MatchResult res = match_template_best(crop_gray.view(), tpl.view(), MatchMethod::CCoeffNormed);
    if (!res.valid || !std::isfinite(res.score) || res.score < kLowStaminaToastCcThreshold) {
        return res.valid ? std::max(0.0, res.score) : 0.0;
    }

    const ImageView patch = crop_gray.subview({res.location.x, res.location.y, tpl.width(), tpl.height()});
    const int margin_rows = std::min(std::max(1, static_cast<int>(std::lround(3.0 * s))), patch.height());
    std::vector<double> margin_vals;
    std::vector<double> all_vals;
    all_vals.reserve(static_cast<std::size_t>(patch.width() * patch.height()));
    for (int y = 0; y < patch.height(); ++y) {
        const std::uint8_t* row = patch.row(y);
        const bool is_margin = (y < margin_rows) || (y >= patch.height() - margin_rows);
        for (int x = 0; x < patch.width(); ++x) {
            const double gv = static_cast<double>(row[x]);
            all_vals.push_back(gv);
            if (is_margin) {
                margin_vals.push_back(gv);
            }
        }
    }
    if (median(std::move(margin_vals)) > 115.0) {
        return 0.0;
    }
    if ((percentile(all_vals, 96.0) - percentile(all_vals, 15.0)) < 65.0) {
        return 0.0;
    }
    return res.score;
}

double FoodVision::match_empty_slot(const ImageView& frame, const CoordMapper& mapper) const {
    if (empty_gray_.empty() || frame.empty() || frame.channels() < 3) {
        return 0.0;
    }
    const Rect slot_roi = mapper.roi("food_slot").clamped(frame.width(), frame.height());
    if (slot_roi.empty()) {
        return 0.0;
    }
    const double s = std::max(0.25, mapper.scale());
    const Image crop_gray = to_gray8(frame.subview(slot_roi));
    const Image tpl = scaled_template(empty_gray_, s);
    if (crop_gray.width() < tpl.width() || crop_gray.height() < tpl.height()) {
        return 0.0;
    }
    const MatchResult res = match_template_best(crop_gray.view(), tpl.view(), MatchMethod::CCoeffNormed);
    return (res.valid && std::isfinite(res.score) && res.score <= 1.01) ? std::max(0.0, res.score) : 0.0;
}

FoodStatus FoodVision::inspect(const ImageView& frame, const CoordMapper& mapper) const {
    FoodStatus st{};
    if (frame.empty() || frame.channels() < 3) {
        return st;
    }

    // 双轨检测：先橙色空心 "0"，再顶部暗条 "没有力气" 吐司。
    st.zero_score = match_hunger_zero(frame, mapper, &st.zero_geometry_ok);
    st.hunger_zero = (st.zero_score >= kZeroMaskCcThreshold);
    if (!st.hunger_zero) {
        st.toast_score = match_low_stamina_toast(frame, mapper);
        st.low_stamina_toast = (st.toast_score >= kLowStaminaToastCcThreshold);
    }
    if (!st.hunger_zero && !st.low_stamina_toast) {
        return st;
    }

    // 移动端无 PC `[Z]` 键帽，命中双轨低体力/零饥饿即视为需要检查食物槽。
    st.hud_visible = true;
    st.empty_score = match_empty_slot(frame, mapper);
    st.food_configured = empty_gray_.empty() ? true : (st.empty_score < kEmptySlotGrayCcThreshold);
    return st;
}

std::optional<IncomingCallHit> detect_incoming_call_popup(const ImageView& frame_bgr,
                                                          const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3 ||
        frame_bgr.width() < 160 || frame_bgr.height() < 120) {
        return std::nullopt;
    }

    const Rect roi = mapper.map_roi(kIncomingCallRoiSpec).clamped(frame_bgr.width(), frame_bgr.height());
    if (roi.w < 40 || roi.h < 20) {
        return std::nullopt;
    }

    Image norm_bgr;
    ImageView norm_view = frame_bgr.subview(roi);
    if (roi.w != kIncomingCallNormW || roi.h != kIncomingCallNormH || norm_view.channels() != 3) {
        if (norm_view.channels() != 3) {
            Image bgr_crop = to_bgr24(norm_view);
            norm_bgr = (roi.w == kIncomingCallNormW && roi.h == kIncomingCallNormH)
                           ? std::move(bgr_crop)
                           : resize(bgr_crop.view(), kIncomingCallNormW, kIncomingCallNormH, InterpMode::Area);
        } else {
            norm_bgr = resize(norm_view, kIncomingCallNormW, kIncomingCallNormH, InterpMode::Area);
        }
        norm_view = norm_bgr.view();
    }
    if (norm_view.empty()) {
        return std::nullopt;
    }

    const Image hsv = bgr_to_hsv(norm_view);
    Image red_mask(kIncomingCallNormW, kIncomingCallNormH, 1, 0);
    Image green_mask(kIncomingCallNormW, kIncomingCallNormH, 1, 0);
    Image cream_mask(kIncomingCallNormW, kIncomingCallNormH, 1, 0);

    for (int y = 0; y < kIncomingCallNormH; ++y) {
        const std::uint8_t* hrow = hsv.row(y);
        std::uint8_t* rrow = red_mask.row(y);
        std::uint8_t* grow = green_mask.row(y);
        std::uint8_t* crow = cream_mask.row(y);
        for (int x = 0; x < kIncomingCallNormW; ++x) {
            const int h = hrow[x * 3 + 0];
            const int s = hrow[x * 3 + 1];
            const int v = hrow[x * 3 + 2];
            if ((h <= 12 || h >= 172) && s >= 115 && v >= 175) {
                rrow[x] = 255;
            } else if (h >= 28 && h <= 58 && s >= 115 && v >= 130) {
                grow[x] = 255;
            } else if (s <= 48 && v >= 205) {
                crow[x] = 255;
            }
        }
    }

    struct ButtonCand {
        ComponentStat stat;
        double cx = 0.0;
        double cy = 0.0;
    };

    auto collect_buttons = [](const Image& mask) -> std::vector<ButtonCand> {
        std::vector<ButtonCand> cands;
        for (const auto& st : connected_components(mask.view())) {
            // 按钮中心含白色电话听筒镂空，实测填充率约 0.46/0.50，允许 [0.36, 0.90]。
            if (st.area < 320 || st.area > 2400) continue;
            if (st.w < 20 || st.w > 66 || st.h < 20 || st.h > 66) continue;
            const int long_side = std::max(st.w, st.h);
            const int short_side = std::min(st.w, st.h);
            if (static_cast<double>(long_side) / static_cast<double>(short_side) > 1.35) continue;
            const double fill = static_cast<double>(st.area) / static_cast<double>(st.w * st.h);
            if (fill < 0.36 || fill > 0.90) continue;

            double sum_x = 0.0;
            double sum_y = 0.0;
            int cnt = 0;
            for (int y = st.y; y < st.y + st.h; ++y) {
                const std::uint8_t* mrow = mask.row(y);
                for (int x = st.x; x < st.x + st.w; ++x) {
                    if (mrow[x] != 0) {
                        sum_x += static_cast<double>(x);
                        sum_y += static_cast<double>(y);
                        ++cnt;
                    }
                }
            }
            const double cx = (cnt > 0) ? (sum_x / cnt) : (st.x + st.w * 0.5);
            const double cy = (cnt > 0) ? (sum_y / cnt) : (st.y + st.h * 0.5);
            cands.push_back({st, cx, cy});
        }
        return cands;
    };

    const auto reds = collect_buttons(red_mask);
    if (reds.empty()) {
        return std::nullopt;
    }
    const auto greens = collect_buttons(green_mask);
    if (greens.empty()) {
        return std::nullopt;
    }

    auto mask_ratio = [](const Image& mask, int x0, int y0, int x1, int y1) -> double {
        x0 = std::clamp(x0, 0, kIncomingCallNormW);
        y0 = std::clamp(y0, 0, kIncomingCallNormH);
        x1 = std::clamp(x1, 0, kIncomingCallNormW);
        y1 = std::clamp(y1, 0, kIncomingCallNormH);
        if (x1 <= x0 || y1 <= y0) return 0.0;
        const int area = (x1 - x0) * (y1 - y0);
        return static_cast<double>(count_nonzero(mask.view(), {x0, y0, x1 - x0, y1 - y0})) /
               static_cast<double>(area);
    };

    const double sx = static_cast<double>(roi.w) / static_cast<double>(kIncomingCallNormW);
    const double sy = static_cast<double>(roi.h) / static_cast<double>(kIncomingCallNormH);
    const double ui_s = std::max(0.25, mapper.scale());
    const Rect safe = mapper.safe_rect();

    std::optional<IncomingCallHit> best;
    double best_score = -1.0;

    for (const auto& rc : reds) {
        for (const auto& gc : greens) {
            const double dx = gc.cx - rc.cx;
            if (dx < 38.0 || dx > 88.0) continue;
            if (std::abs(gc.cy - rc.cy) > 12.0) continue;
            const double area_ratio =
                static_cast<double>(std::max(rc.stat.area, gc.stat.area)) /
                static_cast<double>(std::min(rc.stat.area, gc.stat.area));
            if (area_ratio > 1.7) continue;

            // 红绿钮间隙奶油白校验（防止两块恰好相邻的红绿场景色块误报）。
            const int gap_x0 = rc.stat.x + rc.stat.w;
            const int gap_x1 = gc.stat.x;
            if (gap_x1 - gap_x0 < 2) continue;
            const int gap_y0 = std::min(rc.stat.y, gc.stat.y);
            const int gap_y1 = std::max(rc.stat.y + rc.stat.h, gc.stat.y + gc.stat.h);
            const double gap_cream = mask_ratio(cream_mask, gap_x0, gap_y0, gap_x1, gap_y1);
            if (gap_cream < 0.45) continue;

            // 以红绿钮间距 dx 推导胶囊奶油白主体框，保持 0.90x~1.22x 缩放不变性。
            const double mid_y = 0.5 * (rc.cy + gc.cy);
            const int cap_x0 = static_cast<int>(std::lround(rc.cx - 3.9 * dx));
            const int cap_x1 = static_cast<int>(std::lround(gc.cx + 0.55 * dx));
            const int cap_y0 = static_cast<int>(std::lround(mid_y - 0.65 * dx));
            const int cap_y1 = static_cast<int>(std::lround(mid_y + 0.65 * dx));
            const double cream_ratio = mask_ratio(cream_mask, cap_x0, cap_y0, cap_x1, cap_y1);
            if (cream_ratio < 0.35) continue;

            const double pair_score = cream_ratio + gap_cream;
            if (pair_score <= best_score) continue;
            best_score = pair_score;

            const double hx = static_cast<double>(roi.x) + rc.cx * sx;
            const double hy = static_cast<double>(roi.y) + rc.cy * sy;
            const double ax = static_cast<double>(roi.x) + gc.cx * sx;
            const double ay = static_cast<double>(roi.y) + gc.cy * sy;

            IncomingCallHit hit{};
            hit.hangup = {
                std::clamp(static_cast<int>(std::lround(hx)), 0, frame_bgr.width() - 1),
                std::clamp(static_cast<int>(std::lround(hy)), 0, frame_bgr.height() - 1),
            };
            hit.answer = {
                std::clamp(static_cast<int>(std::lround(ax)), 0, frame_bgr.width() - 1),
                std::clamp(static_cast<int>(std::lround(ay)), 0, frame_bgr.height() - 1),
            };
            // 反算 TopRight 锚点 1280x720 归一化坐标（16:9 零安全区下与 820+cx, 95+cy 一致）。
            hit.hangup_720 = {
                static_cast<int>(std::lround(1280.0 + (hx - static_cast<double>(safe.right())) / ui_s)),
                static_cast<int>(std::lround((hy - static_cast<double>(safe.y)) / ui_s)),
            };
            hit.answer_720 = {
                static_cast<int>(std::lround(1280.0 + (ax - static_cast<double>(safe.right())) / ui_s)),
                static_cast<int>(std::lround((ay - static_cast<double>(safe.y)) / ui_s)),
            };
            hit.cream_ratio = cream_ratio;
            hit.gap_cream = gap_cream;
            hit.red_px = rc.stat.area;
            hit.green_px = gc.stat.area;
            best = hit;
        }
    }
    return best;
}

std::optional<IncomingCallHit> detect_incoming_call_popup(const ImageView& frame_bgr) {
    if (frame_bgr.empty()) {
        return std::nullopt;
    }
    CoordMapper mapper(frame_bgr.width(), frame_bgr.height());
    return detect_incoming_call_popup(frame_bgr, mapper);
}

} // namespace petit
