#include "petit/exploration_vision.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "petit/png_loader.hpp"

namespace petit {

namespace {

std::size_t utf8_char_count(std::string_view s) {
    std::size_t cnt = 0;
    for (unsigned char c : s) { if ((c & 0xC0u) != 0x80u) ++cnt; }
    return cnt;
}

bool contains_sv(std::string_view hay, std::string_view needle) {
    return !needle.empty() && hay.find(needle) != std::string_view::npos;
}

std::string trim_ws(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

Image scale_image_if_needed(const Image& src, double ui_scale, InterpMode mode) {
    if (src.empty() || std::abs(ui_scale - 1.0) < 0.02) return src;
    const int w = std::max(2, static_cast<int>(std::lround(src.width() * ui_scale)));
    const int h = std::max(2, static_cast<int>(std::lround(src.height() * ui_scale)));
    return resize(src.view(), w, h, mode);
}

} // namespace

// ---- 5. ClaimVision ----

Result<bool> ClaimVision::load_from_resolver(const ResourceResolver& resolver) {
    int loaded = 0;
    if (auto p = resolver.resolve_image("ui/gift_badge.png"); p) {
        if (auto img = load_png_file(*p); img.ok()) { set_gift_badge(img.value); ++loaded; }
    }
    if (auto p = resolver.resolve_image("ui/close_x.png"); p) {
        if (auto img = load_png_file(*p); img.ok()) { set_close_x(img.value); ++loaded; }
    }
    if (auto p = resolver.resolve_image("ui/phone_mail.png"); p) {
        if (auto img = load_png_file(*p); img.ok()) { set_phone_mail(img.value); ++loaded; }
    }
    if (auto p = resolver.resolve_image("ui/phone_settings.png"); p) {
        if (auto img = load_png_file(*p); img.ok()) { set_phone_settings(img.value); ++loaded; }
    }
    if (auto p = resolver.resolve_image("ui/settings_account.png"); p) {
        if (auto img = load_png_file(*p); img.ok()) { set_settings_account(img.value); ++loaded; }
    }
    if (loaded == 0) return Result<bool>::failure("未加载到 UI 领奖模板");
    return Result<bool>::success(true);
}

void ClaimVision::set_gift_badge(const Image& img) { gift_badge_gray_ = img.empty() ? Image{} : to_gray8(img.view()); }
void ClaimVision::set_close_x(const Image& img) { close_x_gray_ = img.empty() ? Image{} : to_gray8(img.view()); }
void ClaimVision::set_phone_mail(const Image& img) { phone_mail_gray_ = img.empty() ? Image{} : to_gray8(img.view()); }
void ClaimVision::set_phone_settings(const Image& img) { phone_settings_gray_ = img.empty() ? Image{} : to_gray8(img.view()); }
void ClaimVision::set_settings_account(const Image& img) { settings_account_gray_ = img.empty() ? Image{} : to_gray8(img.view()); }

bool ClaimVision::has_red_dot(const ImageView& frame_bgr, const Rect& pill_box, double ui_scale) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3 || pill_box.empty()) return false;
    const double s = std::max(0.25, ui_scale);
    const Rect r = Rect{
        std::max(0, pill_box.x - static_cast<int>(std::lround(25.0 * s))),
        std::max(0, pill_box.y - static_cast<int>(std::lround(22.0 * s))),
        std::min(static_cast<int>(std::lround(250.0 * s)), pill_box.w + static_cast<int>(std::lround(75.0 * s))),
        std::min(static_cast<int>(std::lround(70.0 * s)), pill_box.h + static_cast<int>(std::lround(36.0 * s))),
    }.clamped(frame_bgr.width(), frame_bgr.height());
    int cnt = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if ((h <= 15 || h >= 165) && sat >= 145 && v >= 165) ++cnt;
        }
    }
    const int min_px = std::max(8, static_cast<int>(std::lround(kRedDotMinPixels720 * s * s)));
    return cnt >= min_px;
}

bool ClaimVision::is_seven_day_card_claimed(const ImageView& frame_bgr, const Point& card_center, double ui_scale) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const double s = std::max(0.25, ui_scale);
    const Rect r = Rect{
        card_center.x - static_cast<int>(std::lround(35.0 * s)),
        card_center.y - static_cast<int>(std::lround(42.0 * s)),
        std::max(1, static_cast<int>(std::lround(70.0 * s))),
        std::max(1, static_cast<int>(std::lround(30.0 * s))),
    }.clamped(frame_bgr.width(), frame_bgr.height());
    if (r.empty()) return false;
    int hit = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if (sat >= 65 && v <= 205) ++hit;
        }
    }
    return static_cast<double>(hit) / r.area() >= kSevenDayClaimedRatio;
}

bool ClaimVision::has_orange_jump_arrow(const ImageView& frame_bgr, const Rect& roi, double ui_scale) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3 || roi.empty()) return false;
    const Rect r = roi.clamped(frame_bgr.width(), frame_bgr.height());
    int cnt = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if (h >= 3 && h <= 16 && sat >= 150 && v >= 180) ++cnt;
        }
    }
    const double s = std::max(0.25, ui_scale);
    return cnt >= std::max(24, static_cast<int>(std::lround(kOrangeArrowMinPixels720 * s * s)));
}

bool ClaimVision::has_redeem_inline_error_red(const ImageView& frame_bgr, const Rect& roi, double ui_scale) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3 || roi.empty()) return false;
    const Rect r = roi.clamped(frame_bgr.width(), frame_bgr.height());
    int cnt = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if ((h <= 15 || h >= 165) && sat >= 100 && v >= 140) ++cnt;
        }
    }
    const double s = std::max(0.25, ui_scale);
    return cnt >= std::max(40, static_cast<int>(std::lround(kRedeemInlineErrMinPixels720 * s * s)));
}

std::vector<BadgeHit> ClaimVision::find_gift_badges(const ImageView& frame_bgr,
                                                    const Rect& roi,
                                                    double ui_scale,
                                                    double threshold) const {
    std::vector<BadgeHit> out;
    if (gift_badge_gray_.empty() || frame_bgr.empty() || frame_bgr.channels() < 3 || roi.empty()) return out;
    const Rect r = roi.clamped(frame_bgr.width(), frame_bgr.height());
    if (r.w < 10 || r.h < 10) return out;
    const double s = std::max(0.25, ui_scale);

    // 0.5x HSV 橙色预筛，大幅降低大区域模板匹配耗时。
    const int hw = std::max(4, r.w / 2);
    const int hh = std::max(4, r.h / 2);
    Image omask(hw, hh, 1, 0);
    int nz = 0;
    for (int y = 0; y < hh; ++y) {
        for (int x = 0; x < hw; ++x) {
            const std::uint8_t* p = frame_bgr.ptr(r.x + x * 2, r.y + y * 2);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if (h >= 2 && h <= 20 && sat >= 130 && v >= 160) {
                omask.row(y)[x] = 255;
                ++nz;
            }
        }
    }
    if (nz < std::max(4, static_cast<int>(std::lround(14.0 * s * s)))) return out;

    const Image tpl_base = scale_image_if_needed(gift_badge_gray_, s, s > 1.0 ? InterpMode::Bilinear : InterpMode::Area);
    static constexpr std::array<double, 4> kBadgeFallbackMults = {1.15, 1.22, 1.08, 0.90};
    std::vector<Image> fallback_tpls;
    const int pad = std::max(tpl_base.width(), tpl_base.height()) + static_cast<int>(std::lround(14.0 * s));
    const double dedup_dist = 16.0 * s;

    for (const auto& st : connected_components(omask.view())) {
        if (st.area < 4) continue;
        const Rect sub = Rect{r.x + st.x * 2 - pad, r.y + st.y * 2 - pad,
                              st.w * 2 + pad * 2, st.h * 2 + pad * 2}
                             .clamped(frame_bgr.width(), frame_bgr.height());
        if (tpl_base.width() > sub.w || tpl_base.height() > sub.h) continue;
        const Image sg = to_gray8(frame_bgr.subview(sub));
        MatchResult best = match_template_best(sg.view(), tpl_base.view(), MatchMethod::CCoeffNormed);
        int best_w = tpl_base.width();
        int best_h = tpl_base.height();
        if (!best.valid || best.score < threshold) {
            if (fallback_tpls.empty()) {
                fallback_tpls.reserve(kBadgeFallbackMults.size());
                for (double m : kBadgeFallbackMults) {
                    const double eff = s * m;
                    fallback_tpls.push_back(scale_image_if_needed(
                        gift_badge_gray_, eff, eff > 1.0 ? InterpMode::Bilinear : InterpMode::Area));
                }
            }
            for (const auto& ft : fallback_tpls) {
                if (ft.width() > sub.w || ft.height() > sub.h) continue;
                const MatchResult mr = match_template_best(sg.view(), ft.view(), MatchMethod::CCoeffNormed);
                if (mr.valid && (!best.valid || mr.score > best.score)) {
                    best = mr;
                    best_w = ft.width();
                    best_h = ft.height();
                }
            }
        }
        if (!best.valid || best.score < threshold) continue;
        const Rect box{sub.x + best.location.x, sub.y + best.location.y, best_w, best_h};
        const Point ctr = box.center();
        bool dup = false;
        for (auto& ex : out) {
            if (std::hypot(ex.center.x - ctr.x, ex.center.y - ctr.y) <= dedup_dist) {
                if (best.score > ex.score) ex = BadgeHit{ctr, box, best.score};
                dup = true;
                break;
            }
        }
        if (!dup) out.push_back({ctr, box, best.score});
    }
    std::sort(out.begin(), out.end(), [](const BadgeHit& a, const BadgeHit& b) {
        return a.score > b.score;
    });
    return out;
}

std::optional<Point> ClaimVision::match_gray_center(const ImageView& frame_bgr,
                                                    const Rect& roi,
                                                    const Image& tpl_gray,
                                                    double ui_scale,
                                                    double threshold) {
    if (tpl_gray.empty() || frame_bgr.empty() || roi.empty()) return std::nullopt;
    const Rect r = roi.clamped(frame_bgr.width(), frame_bgr.height());
    const double base_scale = std::max(0.25, ui_scale);
    const Image cg = to_gray8(frame_bgr.subview(r));

    auto eval_scale = [&](double mult, double& out_score, Point& out_center) -> bool {
        const double eff = base_scale * mult;
        const InterpMode mode = (eff > 1.0) ? InterpMode::Bilinear : InterpMode::Area;
        const Image tpl = scale_image_if_needed(tpl_gray, eff, mode);
        if (tpl.width() > r.w || tpl.height() > r.h) return false;
        const MatchResult mr = match_template_best(cg.view(), tpl.view(), MatchMethod::CCoeffNormed);
        if (!mr.valid) return false;
        out_score = mr.score;
        out_center = Point{r.x + mr.location.x + tpl.width() / 2, r.y + mr.location.y + tpl.height() / 2};
        return true;
    };

    // 快速路径：1.0x（PC 720p 基准）命中直接返回，避免无谓缩放开销。
    double best_score = -2.0;
    Point best_pt{};
    if (eval_scale(1.0, best_score, best_pt) && best_score >= threshold) {
        return best_pt;
    }

    // 手机端 720p 实测 UI 图标相对 PC 统一放大约 1.15x（实测 0.94~0.98），未命中时做轻量多尺度回退。
    static constexpr std::array<double, 4> kFallbackMults = {1.15, 1.22, 1.08, 0.90};
    for (double mult : kFallbackMults) {
        double sc = -2.0;
        Point pt{};
        if (eval_scale(mult, sc, pt) && sc > best_score) {
            best_score = sc;
            best_pt = pt;
        }
    }
    if (best_score >= threshold) {
        return best_pt;
    }
    return std::nullopt;
}

std::optional<Point> ClaimVision::find_close_x(const ImageView& frame_bgr, const CoordMapper& mapper, double threshold) const {
    return match_gray_center(frame_bgr, mapper.roi("close_x"), close_x_gray_, mapper.scale(), threshold);
}

std::optional<Point> ClaimVision::find_phone_mail(const ImageView& frame_bgr, const CoordMapper& mapper, double thr) const {
    return match_gray_center(frame_bgr, mapper.roi("phone_dock"), phone_mail_gray_, mapper.scale(), thr);
}

std::optional<Point> ClaimVision::find_phone_settings(const ImageView& frame_bgr, const CoordMapper& mapper, double thr) const {
    return match_gray_center(frame_bgr, mapper.roi("phone_dock"), phone_settings_gray_, mapper.scale(), thr);
}

std::optional<Point> ClaimVision::find_settings_account(const ImageView& frame_bgr, const Rect& roi, double ui_scale, double thr) const {
    return match_gray_center(frame_bgr, roi, settings_account_gray_, ui_scale, thr);
}

Image ClaimVision::header_signature(const ImageView& frame_bgr, const Rect& header_roi) {
    if (frame_bgr.empty() || header_roi.empty()) return {};
    const Image g = to_gray8(frame_bgr.subview(header_roi));
    if (g.empty()) return {};
    return resize(g.view(), 32, 12, InterpMode::Area);
}

double ClaimVision::signature_l1(const ImageView& a, const ImageView& b) {
    if (a.empty() || b.empty() || a.width() != b.width() || a.height() != b.height()) return 255.0;
    return mean_absdiff_gray(a, b);
}

bool ClaimVision::is_same_header(const ImageView& a, const ImageView& b) {
    return signature_l1(a, b) < kHeaderSigSameL1;
}

bool ClaimVision::is_forbidden_claim_text(std::string_view text) {
    static const std::array<std::string_view, 8> kForbid = {
        "购买", "充值", "前往", "去完成", "解锁", "兑换", "抽取", "祈愿",
    };
    for (const auto kw : kForbid) {
        if (contains_sv(text, kw)) return true;
    }
    return false;
}

bool ClaimVision::is_safe_claim_text(std::string_view text) {
    const std::string t = trim_ws(text);
    if (t.empty() || is_forbidden_claim_text(t)) return false;
    static const std::array<std::string_view, 7> kSafe = {
        "一键领取", "全部领取", "领取全部", "领取奖励", "领奖", "签到", "领取",
    };
    const std::size_t chars = utf8_char_count(t);
    for (const auto kw : kSafe) {
        if (t == kw || (chars <= 6 && contains_sv(t, kw))) return true;
    }
    return false;
}

bool ClaimVision::is_reward_popup_prompt(const std::vector<OcrHit>& hits) {
    static const std::array<std::string_view, 4> kPrompts = {
        "点击屏幕继续", "点击空白处继续", "点击任意位置继续", "点击继续",
    };
    for (const auto& h : hits) {
        for (const auto kw : kPrompts) {
            if (contains_sv(h.text, kw)) return true;
        }
    }
    return false;
}

bool ClaimVision::is_reward_popup_title(const std::vector<OcrHit>& hits) {
    for (const auto& h : hits) {
        if (contains_sv(h.text, "获得物品") || contains_sv(h.text, "恭喜获得")) return true;
    }
    return false;
}

RedeemStatus ClaimVision::classify_redeem_result(std::string_view text) {
    const std::string t = trim_ws(text);
    if (t.empty()) return RedeemStatus::Unknown;
    // 非终态优先豁免（特别是「未成功/不成功/未开启」避免误命中「成功」）。
    static const std::array<std::string_view, 19> kRetry = {
        "未开启", "尚未开启", "暂未开启", "未成功", "不成功",
        "频繁", "冷却", "网络", "服务器", "连接", "超时",
        "繁忙", "重试", "稍后再试", "稍候再试",
        "系统错误", "系统繁忙", "系统异常", "系统维护",
    };
    for (const auto kw : kRetry) {
        if (contains_sv(t, kw)) return RedeemStatus::Retryable;
    }
    if (contains_sv(t, "兑换成功") || contains_sv(t, "成功")) {
        return RedeemStatus::Success;
    }
    static const std::array<std::string_view, 20> kTerm = {
        "已被使用", "已使用", "已兑换", "已领取", "已被领完", "已领完", "已用完",
        "重复兑换", "过期", "失效", "不存在", "上限", "兑换码错误",
        "格式错误", "输入错误", "有误", "不匹配", "重复", "无效", "已达上限",
    };
    for (const auto kw : kTerm) {
        if (contains_sv(t, kw)) return RedeemStatus::TerminalFailed;
    }
    return RedeemStatus::Unknown;
}

std::array<Point, 7> ClaimVision::seven_day_card_points_720() {
    return {{
        {816, 483}, {936, 483}, {1056, 483},
        {816, 620}, {936, 620}, {1056, 620},
        {1176, 551},
    }};
}

// ---- 6. BeaconDetector ----

void BeaconDetector::set_template(const Image& img) {
    tpl_bgr_ = {};
    circle_mask_ = {};
    if (img.empty()) return;
    tpl_bgr_ = to_bgr24(img.view());
    circle_mask_ = make_ellipse_kernel(tpl_bgr_.width(), tpl_bgr_.height());
    if (img.channels() == 4) {
        const Image alpha = extract_alpha_channel(img.view());
        for (int y = 0; y < circle_mask_.height(); ++y) {
            for (int x = 0; x < circle_mask_.width(); ++x) {
                if (alpha.row(y)[x] < 128) circle_mask_.row(y)[x] = 0;
            }
        }
    }
}

Result<bool> BeaconDetector::load_from_resolver(const ResourceResolver& resolver) {
    auto p = resolver.resolve_image("nav/beacon_bullseye.png");
    if (!p) return Result<bool>::failure("未找到 nav/beacon_bullseye.png");
    auto img = load_png_file(*p);
    if (!img.ok()) return Result<bool>::failure(img.error);
    set_template(img.value);
    return Result<bool>::success(true);
}

std::optional<BeaconHit> BeaconDetector::detect(const ImageView& frame_bgr, const CoordMapper& mapper) const {
    if (tpl_bgr_.empty() || frame_bgr.empty() || frame_bgr.channels() < 3) return std::nullopt;
    const Rect roi = mapper.roi("beacon_search").clamped(frame_bgr.width(), frame_bgr.height());
    const double s = std::max(0.25, mapper.scale());
    const Image tpl = scale_image_if_needed(tpl_bgr_, s, InterpMode::Area);
    const Image mask = scale_image_if_needed(circle_mask_, s, InterpMode::Nearest);
    if (tpl.width() > roi.w || tpl.height() > roi.h) return std::nullopt;

    const Image crop = to_bgr24(frame_bgr.subview(roi));
    // 大搜索区先 0.5x 粗定位再局部 1.0x 精配，避免全帧逐像素掩膜相关性过慢。
    Rect local_search{0, 0, crop.width(), crop.height()};
    if (crop.width() >= 600 && tpl.width() >= 16) {
        const Image hcrop = resize(crop.view(), crop.width() / 2, crop.height() / 2, InterpMode::Area);
        const Image htpl = resize(tpl.view(), std::max(6, tpl.width() / 2), std::max(6, tpl.height() / 2), InterpMode::Area);
        const Image hmask = resize(mask.view(), htpl.width(), htpl.height(), InterpMode::Nearest);
        const MatchResult cm = match_template_best(hcrop.view(), htpl.view(), MatchMethod::CCoeffNormed, hmask.view());
        if (!cm.valid || cm.score < 0.60) return std::nullopt;
        const int pad = std::max(16, tpl.width());
        local_search = Rect{cm.location.x * 2 - pad, cm.location.y * 2 - pad,
                            tpl.width() + pad * 2, tpl.height() + pad * 2}
                           .clamped(crop.width(), crop.height());
    }
    if (tpl.width() > local_search.w || tpl.height() > local_search.h) return std::nullopt;

    const Image sub = Image::from_view(crop.subview(local_search));
    const MatchResult mr = match_template_best(sub.view(), tpl.view(), MatchMethod::CCoeffNormed, mask.view());
    if (!mr.valid || mr.score < kMatchThreshold) return std::nullopt;

    const Rect abs_box{roi.x + local_search.x + mr.location.x,
                       roi.y + local_search.y + mr.location.y,
                       tpl.width(),
                       tpl.height()};
    const Image pgray = to_gray8(frame_bgr.subview(abs_box));
    const double pstd = patch_gray_std(pgray.view());
    // 抑制纯蓝天空低方差假阳性。
    if (pstd < kMinPatchStd) return std::nullopt;
    return BeaconHit{abs_box.center(), abs_box, mr.score, pstd};
}

void VisionBundle::load_from_resolver(const ResourceResolver& resolver,
                                      std::vector<std::string>* warnings) {
    auto rec = [&](const Result<bool>& r) {
        if (!r.ok() && warnings) warnings->push_back(r.error);
    };
    rec(bobber.load_from_resolver(resolver));
    rec(cooking.load_from_resolver(resolver));
    rec(pickup.load_from_resolver(resolver));
    rec(yellow_catch.load_from_resolver(resolver));
    rec(claim.load_from_resolver(resolver));
    rec(beacon.load_from_resolver(resolver));
    rec(rhythm.load_from_resolver(resolver));
}

} // namespace petit
