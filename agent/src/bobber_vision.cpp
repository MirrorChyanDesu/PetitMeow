#include "petit/water_vision.hpp"
#include "water_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "petit/png_loader.hpp"

namespace petit {

using namespace water_detail;

namespace {
constexpr double kPi = 3.14159265358979323846;
} // namespace

CompetitorHit detect_bazaar_competitor(const ImageView& frame_bgr,
                                       const ImageView& canal_mask_small,
                                       std::optional<Point> self_bobber) {
    CompetitorHit hit{};
    if (frame_bgr.empty() || frame_bgr.channels() < 3 || canal_mask_small.empty()) return hit;
    // 在 640x360 半分辨率保留细鱼线与浮漂细节。
    const int hw = 640, hh = 360;
    const Image half = resize(to_bgr24(frame_bgr).view(), hw, hh, InterpMode::Area);
    const Image hsv = bgr_to_hsv(half.view());
    const Image canal = resize(canal_mask_small, hw, hh, InterpMode::Nearest);
    const double sx = static_cast<double>(frame_bgr.width()) / hw;
    const double sy = static_cast<double>(frame_bgr.height()) / hh;

    Image red_bob(hw, hh, 1, 0);
    Image white_line(hw, hh, 1, 0);
    for (int y = hh * 110 / 720; y < hh * 620 / 720; ++y) {
        const std::uint8_t* br = half.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = hw * 60 / 1280; x < hw * 1220 / 1280; ++x) {
            if (self_bobber.has_value()) {
                const double dx = x * sx - self_bobber->x;
                const double dy = y * sy - self_bobber->y;
                if (dx * dx + dy * dy <= 48.0 * 48.0) continue;
            }
            const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
            const int s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            // ① 他人珊瑚红浮漂
            if (r >= 150 && (r - b) >= 45 && (r - g) >= 15 && v >= 150) {
                red_bob.row(y)[x] = 255;
            }
            // ② 他人纯白细鱼线
            if (v >= 200 && s <= 85 && r >= 165 && g >= 175 && b >= 175) {
                white_line.row(y)[x] = 255;
            }
        }
    }

    for (const auto& st : connected_components(red_bob.view())) {
        const int a720 = st.area * 4;
        if (a720 < 12 || a720 > 500) continue;
        if (ring_water_ratio(canal.view(), st, 14) >= 0.70) {
            hit.detected = true;
            hit.is_bobber = true;
            hit.center = {static_cast<int>((st.x + st.w * 0.5) * sx),
                          static_cast<int>((st.y + st.h * 0.5) * sy)};
            hit.area_px_720 = a720;
            return hit;
        }
    }
    for (const auto& st : connected_components(white_line.view())) {
        const int a720 = st.area * 4;
        const double diag_720 = std::hypot(st.w * 2.0, st.h * 2.0);
        if (a720 < 36 || a720 > 2600 || diag_720 < 48.0 || st.h * 2 < 28) continue;
        // 细线填充率低（宽胖色块排除）。
        if (static_cast<double>(st.area) / std::max(1, st.w * st.h) > 0.35) continue;
        if (ring_water_ratio(canal.view(), st, 8) >= 0.58) {
            hit.detected = true;
            hit.is_bobber = false;
            hit.center = {static_cast<int>((st.x + st.w * 0.5) * sx),
                          static_cast<int>((st.y + st.h * 0.5) * sy)};
            hit.area_px_720 = a720;
            return hit;
        }
    }
    return hit;
}

Image BobberDetector::make_whiteness_highpass(const ImageView& bgr) {
    if (bgr.empty() || bgr.channels() < 3) return {};
    const int w = bgr.width();
    const int h = bgr.height();
    const Image hsv = bgr_to_hsv(bgr);
    std::vector<float> raw(static_cast<std::size_t>(w * h), 0.0f);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < w; ++x) {
            const float s = hr[x * 3 + 1];
            const float v = hr[x * 3 + 2];
            raw[static_cast<std::size_t>(y * w + x)] = std::max(0.0f, v - 0.45f * s);
        }
    }
    const auto blur = gaussian_blur_1d_sep(raw, w, h, 2.5);
    Image out(w, h, 1, 0);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* dr = out.row(y);
        for (int x = 0; x < w; ++x) {
            const auto idx = static_cast<std::size_t>(y * w + x);
            const int val = static_cast<int>(std::lround(raw[idx] - blur[idx]));
            dr[x] = static_cast<std::uint8_t>(std::clamp(val, 0, 255));
        }
    }
    return out;
}

Result<bool> BobberDetector::load_from_resolver(const ResourceResolver& resolver) {
    int loaded = 0;
    if (const auto p = resolver.resolve_image("fishing/cast_bobber_hit.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (img.ok()) {
            hit_hp_ = make_whiteness_highpass(to_bgr24(img.value.view()).view());
            ++loaded;
        }
    }
    if (const auto p = resolver.resolve_image("fishing/cast_bobber_miss.png"); p.has_value()) {
        auto img = load_png_file(*p);
        if (img.ok()) {
            miss_hp_ = make_whiteness_highpass(to_bgr24(img.value.view()).view());
            ++loaded;
        }
    }
    if (loaded == 0) {
        return Result<bool>::failure("未加载到 cast_bobber_hit/miss.png");
    }
    return Result<bool>::success(true);
}

void BobberDetector::set_templates(const Image& hit_tpl, const Image& miss_tpl) {
    hit_hp_ = hit_tpl.empty() ? Image{} : make_whiteness_highpass(to_bgr24(hit_tpl.view()).view());
    miss_hp_ = miss_tpl.empty() ? Image{} : make_whiteness_highpass(to_bgr24(miss_tpl.view()).view());
}

BobberState BobberDetector::classify_ring(const ImageView& bgr,
                                          const Point& center,
                                          double scale,
                                          double* out_cov,
                                          int* out_trans) {
    const int w = bgr.width();
    const int h = bgr.height();
    const double s = std::max(0.25, scale);
    double best_cov = 0.0;
    int best_tr = 72;
    double best_p50 = 0.0;

    auto sample_ring_val = [&](double fx, double fy) -> double {
        const int ix = std::clamp(static_cast<int>(std::lround(fx)), 0, w - 1);
        const int iy = std::clamp(static_cast<int>(std::lround(fy)), 0, h - 1);
        const std::uint8_t* p = bgr.ptr(ix, iy);
        std::uint8_t hh = 0, ss = 0, vv = 0;
        bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
        return std::max(0.0, static_cast<double>(vv) - 0.35 * static_cast<double>(ss));
    };

    for (double rx_base : {48.0, 56.0, 64.0, 72.0}) {
        const double rx = rx_base * s;
        for (double ar : {0.52, 0.64, 0.76}) {
            const double ry = rx * ar;
            std::uint8_t on[72]{};
            std::vector<double> contrasts;
            contrasts.reserve(72);
            int hits = 0;
            for (int i = 0; i < 72; ++i) {
                const double ang = (2.0 * kPi * i) / 72.0;
                const double ca = std::cos(ang), sa = std::sin(ang);
                const double v_on = sample_ring_val(center.x + rx * ca, center.y + ry * sa);
                const double v_bg = 0.5 * (sample_ring_val(center.x + (rx - 7.0 * s) * ca, center.y + (ry - 7.0 * s) * sa) +
                                           sample_ring_val(center.x + (rx + 7.0 * s) * ca, center.y + (ry + 7.0 * s) * sa));
                const double ct = v_on - v_bg;
                contrasts.push_back(ct);
                if (ct >= 32.0 && v_on >= 145.0) {
                    on[i] = 1;
                    ++hits;
                }
            }
            int tr = 0;
            for (int i = 0; i < 72; ++i) {
                if (on[i] != on[(i + 1) % 72]) ++tr;
            }
            const double cov = static_cast<double>(hits) / 72.0;
            if (cov > best_cov || (std::abs(cov - best_cov) < 0.02 && tr < best_tr)) {
                best_cov = cov;
                best_tr = tr;
                best_p50 = median(std::move(contrasts));
            }
        }
    }

    int inner_bright = 0;
    const int r_in = std::max(4, static_cast<int>(std::lround(12.0 * s)));
    for (int y = std::max(0, center.y - r_in); y <= std::min(h - 1, center.y + r_in); ++y) {
        for (int x = std::max(0, center.x - r_in); x <= std::min(w - 1, center.x + r_in); ++x) {
            const std::uint8_t* p = bgr.ptr(x, y);
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            if (vv >= 200 && ss <= 130) ++inner_bright;
        }
    }
    const double inner_720 = static_cast<double>(inner_bright) / (s * s);
    if (out_cov) *out_cov = best_cov;
    if (out_trans) *out_trans = best_tr;

    if ((best_cov >= 0.82 && best_tr <= 10) ||
        (best_tr <= 10 && inner_720 >= 170.0 && best_p50 >= 65.0)) {
        return BobberState::Hit;
    }
    return BobberState::Miss;
}

namespace {

// O(n) 单调队列滑动窗口极值（BORDER_REPLICATE 语义），用于纯 C++20 可分离灰度腐蚀/膨胀。
template <bool IsMax>
void sliding_extrema_1d(const std::uint8_t* src,
                        std::uint8_t* dst,
                        int n,
                        int radius,
                        std::vector<int>& dq) {
    dq.resize(static_cast<std::size_t>(n));
    int head = 0;
    int tail = 0;
    for (int j = 0; j < n + radius; ++j) {
        if (j < n) {
            const std::uint8_t val = src[j];
            while (tail > head) {
                const std::uint8_t back_val = src[dq[static_cast<std::size_t>(tail - 1)]];
                if constexpr (IsMax) {
                    if (back_val <= val) --tail;
                    else break;
                } else {
                    if (back_val >= val) --tail;
                    else break;
                }
            }
            dq[static_cast<std::size_t>(tail++)] = j;
        }
        const int i = j - radius;
        if (i >= 0) {
            while (head < tail && dq[static_cast<std::size_t>(head)] < i - radius) {
                ++head;
            }
            dst[i] = src[dq[static_cast<std::size_t>(head)]];
        }
    }
}

template <bool IsMax>
Image morph_gray_box_sep(const ImageView& gray, int radius) {
    const int w = gray.width();
    const int h = gray.height();
    Image tmp(w, h, 1, 0);
    Image out(w, h, 1, 0);
    std::vector<int> dq;
    dq.reserve(static_cast<std::size_t>(std::max(w, h)));

    for (int y = 0; y < h; ++y) {
        sliding_extrema_1d<IsMax>(gray.row(y), tmp.row(y), w, radius, dq);
    }

    std::vector<std::uint8_t> col_in(static_cast<std::size_t>(h), 0);
    std::vector<std::uint8_t> col_out(static_cast<std::size_t>(h), 0);
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            col_in[static_cast<std::size_t>(y)] = tmp.row(y)[x];
        }
        sliding_extrema_1d<IsMax>(col_in.data(), col_out.data(), h, radius, dq);
        for (int y = 0; y < h; ++y) {
            out.row(y)[x] = col_out[static_cast<std::size_t>(y)];
        }
    }
    return out;
}

} // namespace

Image BobberDetector::red_prominence_tophat_13x13(const ImageView& bgr) {
    if (bgr.empty() || bgr.channels() < 3) return {};
    const int w = bgr.width();
    const int h = bgr.height();
    Image red_prom(w, h, 1, 0);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* br = bgr.row(y);
        std::uint8_t* pr = red_prom.row(y);
        for (int x = 0; x < w; ++x) {
            const int b = br[x * 3 + 0];
            const int g = br[x * 3 + 1];
            const int r = br[x * 3 + 2];
            const int prom = r - std::max(g, b);
            pr[x] = static_cast<std::uint8_t>(std::clamp(prom, 0, 255));
        }
    }
    // 13x13（radius=6）灰度开运算 = 腐蚀后再膨胀，顶帽 = 原图 - 开运算，
    // 消除大片暖红日落沙滩背景而完整保留 2~4px 细红瞄准环。
    const Image eroded = morph_gray_box_sep<false>(red_prom.view(), 6);
    const Image opened = morph_gray_box_sep<true>(eroded.view(), 6);
    Image tophat(w, h, 1, 0);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* pr = red_prom.row(y);
        const std::uint8_t* op = opened.row(y);
        std::uint8_t* dst = tophat.row(y);
        for (int x = 0; x < w; ++x) {
            dst[x] = (pr[x] > op[x]) ? static_cast<std::uint8_t>(pr[x] - op[x]) : 0;
        }
    }
    return tophat;
}

std::optional<BobberHit> BobberDetector::detect_red_land_ring(const ImageView& frame_bgr,
                                                              const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return std::nullopt;
    const int hw = std::max(160, frame_bgr.width() / 2);
    const int hh = std::max(90, frame_bgr.height() / 2);
    const Image half = resize(to_bgr24(frame_bgr).view(), hw, hh, InterpMode::Area);
    const Image hsv = bgr_to_hsv(half.view());
    const Image hud_valid = build_hud_valid_mask_small(hw, hh, /*bazaar_layout=*/false);

    const double s_ui = std::max(0.25, mapper.scale());
    const double to_720 = (static_cast<double>(frame_bgr.width()) / static_cast<double>(hw)) / s_ui;
    const double v_scale = (static_cast<double>(hh) / static_cast<double>(std::max(1, hw))) * (16.0 / 9.0);
    const double min_red_px_720 = 90.0 * v_scale;
    const double max_red_px_720 = 2200.0 * v_scale;
    const Image dil_kernel = make_ellipse_kernel(5, 5);

    auto scan_red_mask = [&](const ImageView& red_mask,
                             bool strict_continuity,
                             bool& out_had_oversized) -> std::optional<BobberHit> {
        out_had_oversized = false;
        const double total_px_720 = static_cast<double>(count_nonzero(red_mask)) * to_720 * to_720;
        if (total_px_720 < min_red_px_720) {
            return std::nullopt;
        }
        const Image dil = dilate_binary(red_mask, dil_kernel.view());
        for (const auto& st : connected_components(dil.view())) {
            const double bw = static_cast<double>(st.w) * to_720;
            const double bh = static_cast<double>(st.h) * to_720;
            const int px_sub = count_nonzero(red_mask, {st.x, st.y, st.w, st.h});
            const double px_720 = static_cast<double>(px_sub) * to_720 * to_720;
            if (bw > 130.0 || (bh / v_scale) > 115.0 || px_720 > max_red_px_720) {
                out_had_oversized = true;
                continue;
            }
            if (bw < 42.0 || (bh / v_scale) < 32.0) continue;
            const double aspect = (bw * v_scale) / std::max(1.0, bh);
            if (aspect < 0.85 || aspect > 1.68) continue;
            const double fill = static_cast<double>(px_sub) / std::max(1, st.w * st.h);
            if (px_720 < min_red_px_720 || fill < 0.042 || fill > 0.42) continue;

            const double cx = st.x + st.w * 0.5;
            const double cy = st.y + st.h * 0.5;
            const double rx = st.w * 0.43;
            const double ry = st.h * 0.43;
            std::uint8_t ring_on[36]{};
            int ring_hits = 0;
            int mid_hits = 0;
            for (int i = 0; i < 36; ++i) {
                const double ang = (2.0 * kPi * i) / 36.0;
                const double ca = std::cos(ang);
                const double sa = std::sin(ang);
                const int rx_i = std::clamp(static_cast<int>(std::lround(cx + rx * ca)), 0, hw - 1);
                const int ry_i = std::clamp(static_cast<int>(std::lround(cy + ry * sa)), 0, hh - 1);
                bool hit_ring = false;
                for (int dy = -2; dy <= 2 && !hit_ring; ++dy) {
                    const int yy = std::clamp(ry_i + dy, 0, hh - 1);
                    const std::uint8_t* rr = red_mask.row(yy);
                    for (int dx = -2; dx <= 2; ++dx) {
                        const int xx = std::clamp(rx_i + dx, 0, hw - 1);
                        if (rr[xx] != 0) {
                            hit_ring = true;
                            break;
                        }
                    }
                }
                if (hit_ring) {
                    ring_on[i] = 1;
                    ++ring_hits;
                }
                const int mx = std::clamp(static_cast<int>(std::lround(cx + rx * 0.50 * ca)), 0, hw - 1);
                const int my = std::clamp(static_cast<int>(std::lround(cy + ry * 0.50 * sa)), 0, hh - 1);
                if (red_mask.row(my)[mx] != 0) ++mid_hits;
            }

            int transitions = 0;
            int longest_arc = 0;
            int cur_arc = 0;
            for (int i = 0; i < 36; ++i) {
                if (ring_on[i] != ring_on[(i + 1) % 36]) ++transitions;
            }
            for (int i = 0; i < 72; ++i) {
                if (ring_on[i % 36] != 0) {
                    ++cur_arc;
                    longest_arc = std::max(longest_arc, std::min(36, cur_arc));
                } else {
                    cur_arc = 0;
                }
            }

            const bool ok_ring = strict_continuity
                                     ? (ring_hits >= 18 && mid_hits <= 6 && transitions <= 10 && longest_arc >= 8)
                                     : (ring_hits >= 16 && mid_hits <= 6);
            if (ok_ring) {
                BobberHit hit{};
                hit.state = BobberState::Red;
                hit.center = {static_cast<int>(std::lround(cx * frame_bgr.width() / hw)),
                              static_cast<int>(std::lround(cy * frame_bgr.height() / hh))};
                hit.score = static_cast<double>(ring_hits) / 36.0;
                hit.ring_cov = hit.score;
                hit.ring_transitions = transitions;
                return hit;
            }
        }
        return std::nullopt;
    };

    Image red(hw, hh, 1, 0);
    for (int y = 0; y < hh; ++y) {
        const std::uint8_t* hr = hsv.row(y);
        const std::uint8_t* vr = hud_valid.row(y);
        std::uint8_t* dr = red.row(y);
        for (int x = 0; x < hw; ++x) {
            if (vr[x] == 0) continue;
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            if ((h <= 8 || h >= 172) && s >= 120 && v >= 150) {
                dr[x] = 255;
            }
        }
    }

    bool had_oversized = false;
    if (auto primary = scan_red_mask(red.view(), /*strict_continuity=*/false, had_oversized); primary.has_value()) {
        return primary;
    }

    // 日落暖红沙滩兜底：当大片暖沙滩触发超大红连通域时，改用 13x13 红通道显著度顶帽滤波分离细红环，
    // 叠加环覆盖率与弧段连续性校验，杜绝暖色沙滩误触发。
    if (had_oversized) {
        const Image red_th = red_prominence_tophat_13x13(half.view());
        Image red_local(hw, hh, 1, 0);
        for (int y = 0; y < hh; ++y) {
            const std::uint8_t* tr = red_th.row(y);
            const std::uint8_t* hr = hsv.row(y);
            const std::uint8_t* vr = hud_valid.row(y);
            std::uint8_t* dr = red_local.row(y);
            for (int x = 0; x < hw; ++x) {
                if (vr[x] == 0 || tr[x] < 22) continue;
                const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
                if ((h <= 10 || h >= 170) && s >= 100 && v >= 130) {
                    dr[x] = 255;
                }
            }
        }
        bool dummy_over = false;
        if (auto fallback = scan_red_mask(red_local.view(), /*strict_continuity=*/true, dummy_over);
            fallback.has_value()) {
            return fallback;
        }
    }
    return std::nullopt;
}

BobberHit BobberDetector::detect(const ImageView& frame_bgr,
                                 const CoordMapper& mapper,
                                 std::optional<Point> predicted_xy) const {
    BobberHit best{};
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return best;

    const double ui_s = std::max(0.25, mapper.scale());
    if (has_templates()) {
        Rect search = mapper.roi("fish_detect");
        if (predicted_xy.has_value()) {
            const int rx = static_cast<int>(std::lround(190.0 * ui_s));
            const int ry = static_cast<int>(std::lround(150.0 * ui_s));
            search = Rect{predicted_xy->x - rx, predicted_xy->y - ry, rx * 2, ry * 2}
                         .clamped(frame_bgr.width(), frame_bgr.height());
        }
        const Image crop_hp = make_whiteness_highpass(to_bgr24(frame_bgr.subview(search)).view());
        // 全帧搜索走 0.5x 降采样提速，局部窗口直接 1.0x 精配。
        const bool coarse = !predicted_xy.has_value() && crop_hp.width() > 480;
        const double ds = coarse ? 0.5 : 1.0;
        const Image work_hp = coarse
                                  ? resize(crop_hp.view(), std::max(16, crop_hp.width() / 2),
                                           std::max(16, crop_hp.height() / 2), InterpMode::Area)
                                  : crop_hp;

        constexpr double kScales[6] = {0.80, 0.88, 0.96, 1.00, 1.08, 1.16};
        bool best_is_hit_tpl = false;
        for (const auto& [tpl, is_hit] : std::vector<std::pair<const Image*, bool>>{
                 {&hit_hp_, true}, {&miss_hp_, false}}) {
            if (tpl->empty()) continue;
            for (double sc : kScales) {
                const int tw = std::max(6, static_cast<int>(std::lround(tpl->width() * sc * ui_s * ds)));
                const int th = std::max(6, static_cast<int>(std::lround(tpl->height() * sc * ui_s * ds)));
                if (tw > work_hp.width() || th > work_hp.height()) continue;
                const Image stpl = resize(tpl->view(), tw, th, InterpMode::Area);
                const MatchResult mr = match_template_best(work_hp.view(), stpl.view(), MatchMethod::CCoeffNormed);
                if (mr.valid && mr.score > best.score) {
                    best.score = mr.score;
                    best.scale = sc;
                    best.center = {search.x + static_cast<int>(std::lround((mr.location.x + tw * 0.5) / ds)),
                                   search.y + static_cast<int>(std::lround((mr.location.y + th * 0.5) / ds))};
                    best_is_hit_tpl = is_hit;
                }
            }
        }
        const double floor_thr = coarse ? 0.40 : kMatchThreshold;
        if (best.score >= floor_thr) {
            const BobberState ring_st = classify_ring(frame_bgr, best.center, best.scale * ui_s,
                                                      &best.ring_cov, &best.ring_transitions);
            best.state = (ring_st == BobberState::Hit || (best_is_hit_tpl && best.score >= 0.72))
                             ? BobberState::Hit
                             : BobberState::Miss;
            return best;
        }
    }

    if (const auto red = detect_red_land_ring(frame_bgr, mapper); red.has_value()) {
        return *red;
    }
    return {};
}

} // namespace petit
