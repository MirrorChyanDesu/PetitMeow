#include "petit/water_vision.hpp"
#include "water_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace petit {

using namespace water_detail;

namespace {

bool in_exclude_ellipse(double cx, double cy, const std::optional<Point>& ex, double rx, double ry) {
    if (!ex.has_value()) return false;
    const double nx = (cx - ex->x) / std::max(1.0, rx);
    const double ny = (cy - ex->y) / std::max(1.0, ry);
    return (nx * nx + ny * ny) <= 1.0;
}

void push_or_merge_shadow(std::vector<FishShadow>& list, FishShadow cand, double merge_dist_px) {
    for (auto& existing : list) {
        const double d = std::hypot(existing.cx - cand.cx, existing.cy - cand.cy);
        if (d <= merge_dist_px) {
            if (cand.is_gold) {
                existing.is_gold = true;
                existing.quality = FishQuality::Golden;
            }
            if (cand.score > existing.score) {
                existing.score = cand.score;
                existing.peak_contrast = std::max(existing.peak_contrast, cand.peak_contrast);
                existing.area_px_720 = std::max(existing.area_px_720, cand.area_px_720);
                if (!existing.is_gold) {
                    existing.quality = classify_fish_quality(existing);
                }
            }
            return;
        }
    }
    cand.quality = classify_fish_quality(cand);
    list.push_back(std::move(cand));
}

} // namespace

FishQuality classify_fish_quality(const FishShadow& fish) {
    if (fish.is_gold) return FishQuality::Golden;
    // MaaPetit 源码以 is_gold + area_px 排序；此处按 720p 归一化面积映射 #19 体型档位。
    if (fish.area_px_720 >= 420) return FishQuality::Large;
    if (fish.area_px_720 >= 180) return FishQuality::Medium;
    return FishQuality::Small;
}

bool matches_target_quality(const FishShadow& fish, std::string_view target_quality) {
    if (target_quality.empty() || target_quality == "all" || target_quality == "gold_priority") {
        return true;
    }
    if (target_quality == "golden" || target_quality == "gold_only") {
        return fish.is_gold || fish.quality == FishQuality::Golden;
    }
    const FishQuality q = classify_fish_quality(fish);
    if (target_quality == "small") return q == FishQuality::Small;
    if (target_quality == "medium") return q == FishQuality::Medium;
    if (target_quality == "large") return q == FishQuality::Large;
    return true;
}

void sort_fish_shadows(std::vector<FishShadow>& list,
                       const Point& player_pt,
                       std::string_view target_quality) {
    const bool gold_first = (target_quality == "gold_priority" || target_quality == "golden" ||
                             target_quality == "gold_only");
    std::sort(list.begin(), list.end(), [&](const FishShadow& a, const FishShadow& b) {
        if (gold_first && a.is_gold != b.is_gold) {
            return a.is_gold > b.is_gold;
        }
        // 对齐 MaaPetit coastal_vision.py:3653：dist_to_player - min(area_px, 1800) * 0.04
        const double ka = std::hypot(a.cx - player_pt.x, a.cy - player_pt.y) -
                          std::min(a.area_px_720, 1800) * 0.04;
        const double kb = std::hypot(b.cx - player_pt.x, b.cy - player_pt.y) -
                          std::min(b.area_px_720, 1800) * 0.04;
        return ka < kb;
    });
}

std::vector<FishShadow> merge_fish_shadows(std::vector<FishShadow> primary,
                                           const std::vector<FishDetection>& onnx_dets,
                                           double dist_px,
                                           double scale) {
    const double s = std::max(0.25, scale);
    for (const auto& d : onnx_dets) {
        const Point c = d.center();
        FishShadow fs{};
        fs.cx = c.x;
        fs.cy = c.y;
        fs.box = {static_cast<int>(std::floor(d.x1)),
                  static_cast<int>(std::floor(d.y1)),
                  std::max(1, static_cast<int>(std::ceil(d.width()))),
                  std::max(1, static_cast<int>(std::ceil(d.height())))};
        fs.area_px_720 = static_cast<int>(std::lround(d.area() / (s * s)));
        fs.score = d.score;
        fs.peak_contrast = d.score * 60.0;
        fs.from_onnx = true;
        fs.branch = "onnx";
        push_or_merge_shadow(primary, std::move(fs), dist_px * s);
    }
    return primary;
}

std::vector<FishShadow> detect_fish_shadows(const ImageView& frame_bgr,
                                            const CoordMapper& mapper,
                                            const OceanSegmentResult* cached_ocean,
                                            INeuralDetectProvider* nn_provider,
                                            const FishDetector* fallback_detector,
                                            bool use_onnx,
                                            std::optional<Point> exclude_xy,
                                            std::string_view target_quality) {
    std::vector<FishShadow> out;
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return out;

    OceanSegmentResult owned;
    const OceanSegmentResult& ocean = cached_ocean ? *cached_ocean : (owned = segment_open_ocean(frame_bgr));
    const Image fish_water = segment_fish_water_candidates(frame_bgr, &ocean);
    if (count_nonzero(fish_water.view()) < 150) {
        return out;
    }

    // 在 320x180 掩膜归一化背景下执行多分支鱼影检测（主暗鱼 / 中性暗鱼 / 金边鱼 / 黄昏 / 暗夜亮青）。
    const Image small = resize(to_bgr24(frame_bgr).view(), kWorkW, kWorkH, InterpMode::Area);
    const Image hsv = bgr_to_hsv(small.view());
    // 距岸 >= 8px (720p -> 2px small)
    const Image inner_water = erode_binary(fish_water.view(), make_rect_kernel(5, 5).view());
    const std::size_t n = kWorkW * kWorkH;
    std::vector<float> vf(n), gf(n), bf(n), rf(n), hf(n), sf(n);
    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            bf[idx] = br[x * 3 + 0];
            gf[idx] = br[x * 3 + 1];
            rf[idx] = br[x * 3 + 2];
            hf[idx] = hr[x * 3 + 0];
            sf[idx] = hr[x * 3 + 1];
            vf[idx] = hr[x * 3 + 2];
        }
    }

    const auto bg_v = masked_gaussian_blur(vf, fish_water.view(), kWorkW, kWorkH, 7.5);
    const auto bg_g = masked_gaussian_blur(gf, fish_water.view(), kWorkW, kWorkH, 7.5);
    const auto bg_b = masked_gaussian_blur(bf, fish_water.view(), kWorkW, kWorkH, 7.5);
    const auto bg_r = masked_gaussian_blur(rf, fish_water.view(), kWorkW, kWorkH, 7.5);
    const auto bg_h = masked_gaussian_blur(hf, fish_water.view(), kWorkW, kWorkH, 7.5);
    const auto bg_s = masked_gaussian_blur(sf, fish_water.view(), kWorkW, kWorkH, 7.5);

    const double ocean_v_med = (ocean.med_v > 1.0) ? ocean.med_v : 110.0;
    const double ocean_r_med = ocean.med_r_over_b;
    const double dark_scale = std::clamp(ocean_v_med / 110.0, 0.55, 1.0);

    Image m_dark(kWorkW, kWorkH, 1, 0);
    Image m_neutral(kWorkW, kWorkH, 1, 0);
    Image m_gold(kWorkW, kWorkH, 1, 0);
    Image m_dusk(kWorkW, kWorkH, 1, 0);
    Image m_night_cyan(kWorkW, kWorkH, 1, 0);

    const int y0 = kWorkH * 105 / 720;
    const int y1 = kWorkH * 575 / 720;
    const int x0 = kWorkW * 55 / 1280;
    const int x1 = kWorkW * 1225 / 1280;
    const int px_s = kWorkW / 2;
    const int py_s = kWorkH * 395 / 720;

    for (int y = y0; y < y1; ++y) {
        const std::uint8_t* iwr = inner_water.row(y);
        for (int x = x0; x < x1; ++x) {
            if (iwr[x] == 0) continue;
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            const double b = bf[idx], g = gf[idx], r = rf[idx];
            const double h = hf[idx], s = sf[idx], v = vf[idx];
            const double g_drop = bg_g[idx] - g;
            const double v_drop = bg_v[idx] - v;
            const double h_shift = h - bg_h[idx];

            // 主分支：暗色鱼影
            if (g_drop >= 8.5 * dark_scale && g_drop >= 0.17 * bg_g[idx] &&
                v_drop >= 7.0 * dark_scale && h_shift >= 2.2 &&
                h >= 99.0 && h <= 130.0 &&
                (b - g) >= std::max(10.0 * dark_scale, 0.17 * bg_v[idx]) &&
                r >= 2.0 && r <= 0.44 * b) {
                m_dark.row(y)[x] = 255;
            }
            // 辅分支 A：白天中性色暗鱼（覆盖翡翠/浅青水域）
            if (v_drop >= 16.0 * dark_scale && v_drop >= 0.15 * bg_v[idx] &&
                g_drop >= 10.0 * dark_scale && g_drop >= 0.14 * bg_g[idx] &&
                h >= 78.0 && h <= 130.0 && (b - r) >= 18.0 && r <= 0.48 * b) {
                m_neutral.row(y)[x] = 255;
            }
            // 辅分支 B：金边高品质鱼（挖除角色及头顶矩形）
            const bool in_player_box = (x >= px_s - 12 && x <= px_s + 12 && y >= py_s - 36 && y <= py_s + 12);
            if (!in_player_box && h >= 10.0 && h <= 56.0 && s >= 22.0 &&
                v >= std::max(static_cast<double>(bg_v[idx]) + 28.0, 115.0) &&
                (r - b) >= 8.0 && (g - b) >= 12.0) {
                m_gold.row(y)[x] = 255;
            }
            // 辅分支 C：黄昏/晚霞水域鱼影
            if (ocean_r_med >= 0.48) {
                const double s_boost = s - bg_s[idx];
                const double br_boost = (b - r) - (bg_b[idx] - bg_r[idx]);
                if ((s_boost >= 16.0 && br_boost >= 7.0) || (ocean_r_med >= 0.68 && v_drop >= 10.0)) {
                    m_dusk.row(y)[x] = 255;
                }
            }
            // 分支 3：暗夜亮青鱼
            if (ocean_v_med <= 105.0) {
                const double g_rise = g - bg_g[idx];
                const double b_rise = b - bg_b[idx];
                const double r_rise = r - bg_r[idx];
                if (g_rise >= 8.5 && b_rise >= 10.5 && (b_rise + g_rise) >= 22.0 &&
                    r <= 36.0 && r_rise <= 12.0 && h >= 98.0 && h <= 112.0 && s >= 155.0 &&
                    (b - g) >= 22.0 && (b - r) >= 42.0) {
                    m_night_cyan.row(y)[x] = 255;
                }
            }
        }
    }

    const double sx = static_cast<double>(frame_bgr.width()) / kWorkW;
    const double sy = static_cast<double>(frame_bgr.height()) / kWorkH;
    const double ui_s = std::max(0.25, mapper.scale());

    auto collect_branch = [&](const ImageView& raw,
                              const char* name,
                              int min_a720,
                              int max_a720,
                              double min_ring,
                              bool is_gold) {
        const Image grouped = dilate_binary(raw, make_rect_kernel(3, 3).view());
        for (const auto& st : connected_components(grouped.view())) {
            const int raw_px = count_nonzero(raw, {st.x, st.y, st.w, st.h});
            const int a720 = static_cast<int>(std::lround(raw_px * kAreaTo720));
            if (a720 < min_a720 || a720 > max_a720) continue;
            if (ring_water_ratio(fish_water.view(), st, 3) < min_ring) continue;

            double peak = 0.0;
            std::vector<double> rbs, gbs;
            for (int y = st.y; y < st.y + st.h; ++y) {
                for (int x = st.x; x < st.x + st.w; ++x) {
                    if (raw.row(y)[x] == 0) continue;
                    const auto idx = static_cast<std::size_t>(y * kWorkW + x);
                    peak = std::max(peak, std::abs(static_cast<double>(bg_v[idx] - vf[idx])));
                    if (is_gold) {
                        rbs.push_back(rf[idx] - bf[idx]);
                        gbs.push_back(gf[idx] - bf[idx]);
                    }
                }
            }
            if (is_gold && (percentile(std::move(rbs), 90.0) < 22.0 || percentile(std::move(gbs), 90.0) < 28.0)) {
                continue;
            }
            const int cx = static_cast<int>(std::lround((st.x + st.w * 0.5) * sx));
            const int cy = static_cast<int>(std::lround((st.y + st.h * 0.5) * sy));
            if (in_exclude_ellipse(cx, cy, exclude_xy, 78.0 * ui_s, 54.0 * ui_s)) continue;

            FishShadow fs{};
            fs.cx = cx;
            fs.cy = cy;
            fs.box = {static_cast<int>(st.x * sx), static_cast<int>(st.y * sy),
                      std::max(1, static_cast<int>(st.w * sx)), std::max(1, static_cast<int>(st.h * sy))};
            fs.area_px_720 = a720;
            fs.peak_contrast = peak;
            fs.score = std::clamp(peak / 50.0, 0.25, 0.99);
            fs.is_gold = is_gold;
            fs.branch = name;
            push_or_merge_shadow(out, std::move(fs), (is_gold ? 55.0 : 42.0) * ui_s);
        }
    };

    collect_branch(m_dark.view(), "dark", 75, 4500, 0.50, false);
    collect_branch(m_neutral.view(), "neutral", 75, 4500, 0.58, false);
    collect_branch(m_dusk.view(), "dusk", 75, 4500, 0.52, false);
    collect_branch(m_night_cyan.view(), "night_cyan", 90, 3500, 0.80, false);
    collect_branch(m_gold.view(), "gold", 36, 4500, 0.65, true);

    if (use_onnx && (nn_provider != nullptr || fallback_detector != nullptr)) {
        const Image up_water = upscale_water_mask(fish_water.view(), frame_bgr.width(), frame_bgr.height());
        FishOnnxFusionOptions fopts{};
        fopts.conf_threshold = 0.40;
        fopts.min_box_water_ratio = 0.30;
        fopts.exclude_xy = exclude_xy;
        fopts.water_mask = up_water.view();
        const auto dets = detect_fish_onnx_fused(frame_bgr, mapper, nn_provider, fallback_detector, fopts);
        out = merge_fish_shadows(std::move(out), dets, 42.0, ui_s);
    }

    std::erase_if(out, [&](const FishShadow& f) { return !matches_target_quality(f, target_quality); });
    const Point player_pt{frame_bgr.width() / 2, static_cast<int>(frame_bgr.height() * (410.0 / 720.0))};
    sort_fish_shadows(out, player_pt, target_quality);
    return out;
}

std::vector<FishShadow> detect_river_fish_shadows(const ImageView& frame_bgr,
                                                  const CoordMapper& mapper,
                                                  const RiverSegmentResult* cached_river,
                                                  INeuralDetectProvider* nn_provider,
                                                  const FishDetector* fallback_detector,
                                                  bool use_onnx,
                                                  std::string_view target_quality) {
    std::vector<FishShadow> out;
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return out;
    RiverSegmentResult owned;
    const RiverSegmentResult& rv = cached_river ? *cached_river : (owned = segment_river_water(frame_bgr));
    if (rv.mask_small.empty() || count_nonzero(rv.mask_small.view()) < 100) return out;

    const bool has_yolo = use_onnx && ((nn_provider && nn_provider->is_available()) ||
                                       (fallback_detector && fallback_detector->available()));
    const bool is_green_water = (rv.med_h > 0.0 && rv.med_h < 68.0);
    const double ui_s = std::max(0.25, mapper.scale());

    if (!(is_green_water && has_yolo)) {
        const Image small = resize(to_bgr24(frame_bgr).view(), kWorkW, kWorkH, InterpMode::Area);
        const Image hsv = bgr_to_hsv(small.view());
        const Image inner = erode_binary(rv.mask_small.view(), make_rect_kernel(3, 3).view());
        const std::size_t n = kWorkW * kWorkH;
        std::vector<float> gf(n), vf(n), hf(n);
        for (int y = 0; y < kWorkH; ++y) {
            const std::uint8_t* br = small.row(y);
            const std::uint8_t* hr = hsv.row(y);
            for (int x = 0; x < kWorkW; ++x) {
                const auto idx = static_cast<std::size_t>(y * kWorkW + x);
                gf[idx] = br[x * 3 + 1];
                hf[idx] = hr[x * 3 + 0];
                vf[idx] = hr[x * 3 + 2];
            }
        }
        const auto bg_g = masked_gaussian_blur(gf, rv.mask_small.view(), kWorkW, kWorkH, 6.0);
        const auto bg_h = masked_gaussian_blur(hf, rv.mask_small.view(), kWorkW, kWorkH, 6.0);
        Image m_dark(kWorkW, kWorkH, 1, 0);
        Image m_gold(kWorkW, kWorkH, 1, 0);
        for (int y = kWorkH * 95 / 720; y < kWorkH * 575 / 720; ++y) {
            for (int x = kWorkW * 55 / 1280; x < kWorkW * 1225 / 1280; ++x) {
                if (inner.row(y)[x] == 0) continue;
                const auto idx = static_cast<std::size_t>(y * kWorkW + x);
                const std::uint8_t* bp = small.row(y) + x * 3;
                const std::uint8_t* hp = hsv.row(y) + x * 3;
                const double b = bp[0], g = bp[1], r = bp[2];
                const double h = hp[0], s = hp[1];
                const double gd = bg_g[idx] - g;
                const double hs = h - bg_h[idx];
                if (is_green_water) {
                    if (gd >= 28.0 && gd >= 0.34 * bg_g[idx] && hs >= 8.0 && b / std::max(g, 1.0) >= 0.56) {
                        m_dark.row(y)[x] = 255;
                    }
                } else {
                    if (gd >= 14.0 && gd >= 0.22 * bg_g[idx] && hs >= 4.0 &&
                        h >= 78.0 && h <= 128.0 && s >= 100.0 && r / std::max(b, 1.0) <= 0.42) {
                        m_dark.row(y)[x] = 255;
                    }
                }
                if (h >= 12.0 && h <= 34.0 && s >= 115.0 && (r - b) >= 35.0 && (g - b) >= 16.0) {
                    m_gold.row(y)[x] = 255;
                }
            }
        }
        const double sx = static_cast<double>(frame_bgr.width()) / kWorkW;
        const double sy = static_cast<double>(frame_bgr.height()) / kWorkH;
        auto push_m = [&](const ImageView& m, bool gold) {
            for (const auto& st : connected_components(m)) {
                const int a720 = static_cast<int>(std::lround(st.area * kAreaTo720));
                if (a720 < (gold ? 36 : 64) || a720 > 4500) continue;
                FishShadow fs{};
                fs.cx = static_cast<int>(std::lround((st.x + st.w * 0.5) * sx));
                fs.cy = static_cast<int>(std::lround((st.y + st.h * 0.5) * sy));
                fs.box = {static_cast<int>(st.x * sx), static_cast<int>(st.y * sy),
                          std::max(1, static_cast<int>(st.w * sx)), std::max(1, static_cast<int>(st.h * sy))};
                fs.area_px_720 = a720;
                fs.score = gold ? 0.85 : 0.65;
                fs.peak_contrast = gold ? 50.0 : 30.0;
                fs.is_gold = gold;
                fs.branch = gold ? "river_gold" : "river_dark";
                push_or_merge_shadow(out, std::move(fs), 42.0 * ui_s);
            }
        };
        push_m(m_dark.view(), false);
        push_m(m_gold.view(), true);
    }

    if (has_yolo) {
        const Image up = upscale_water_mask(rv.mask_small.view(), frame_bgr.width(), frame_bgr.height());
        FishOnnxFusionOptions fopts{};
        fopts.conf_threshold = 0.38;
        fopts.min_y_720 = 95;
        fopts.min_box_water_ratio = 0.22;
        fopts.min_water_area_720 = 3200;
        fopts.water_mask = up.view();
        const auto dets = detect_fish_onnx_fused(frame_bgr, mapper, nn_provider, fallback_detector, fopts);
        out = merge_fish_shadows(std::move(out), dets, 42.0, ui_s);
    }

    std::erase_if(out, [&](const FishShadow& f) { return !matches_target_quality(f, target_quality); });
    const Point player_pt{frame_bgr.width() / 2, static_cast<int>(frame_bgr.height() * (410.0 / 720.0))};
    sort_fish_shadows(out, player_pt, target_quality);
    return out;
}

std::vector<FishShadow> detect_bazaar_canal_fish(const ImageView& frame_bgr,
                                                 const CoordMapper& mapper,
                                                 INeuralDetectProvider* nn_provider,
                                                 const FishDetector* fallback_detector,
                                                 bool use_onnx) {
    std::vector<FishShadow> out;
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return out;
    const Image canal = segment_bazaar_canal(frame_bgr);
    if (count_nonzero(canal.view()) < 150) return out;
    const Image small = resize(to_bgr24(frame_bgr).view(), kWorkW, kWorkH, InterpMode::Area);
    const Image hsv = bgr_to_hsv(small.view());

    std::vector<double> floor_v, floor_h;
    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* cr = canal.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            if (cr[x] == 0) continue;
            const double h = hr[x * 3 + 0], v = hr[x * 3 + 2];
            if (h >= 97.0 && h <= 104.0 && v >= 105.0 && v <= 165.0) {
                floor_h.push_back(h);
                floor_v.push_back(v);
            }
        }
    }
    const double bg_v = floor_v.empty() ? 135.0 : median(std::move(floor_v));
    const double water_h = floor_h.empty() ? 101.0 : median(std::move(floor_h));

    Image m_dark(kWorkW, kWorkH, 1, 0);
    Image m_gold(kWorkW, kWorkH, 1, 0);
    for (int y = kWorkH * 100 / 720; y < kWorkH * 600 / 720; ++y) {
        const std::uint8_t* cr = canal.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = kWorkW * 50 / 1280; x < kWorkW * 1230 / 1280; ++x) {
            if (cr[x] == 0) continue;
            const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            // 剔除亮黄玩家头顶名牌。
            if (r >= 185 && g >= 185 && b <= 175) continue;
            const double v_drop = bg_v - v;
            const double h_teal = water_h - h;
            if (v_drop >= 14.0 && h_teal >= 1.0 && h_teal <= 6.0 && s >= 195 && r <= 18) {
                m_dark.row(y)[x] = 255;
            }
            if (h >= 24 && h <= 56 && s >= 24 && s <= 105 && v >= std::max(bg_v + 24.0, 145.0) &&
                (r - b) >= 8 && (g - b) >= 12) {
                m_gold.row(y)[x] = 255;
            }
        }
    }
    const double sx = static_cast<double>(frame_bgr.width()) / kWorkW;
    const double sy = static_cast<double>(frame_bgr.height()) / kWorkH;
    const double ui_s = std::max(0.25, mapper.scale());
    auto push_c = [&](const ImageView& m, bool gold) {
        for (const auto& st : connected_components(m)) {
            const int a720 = static_cast<int>(std::lround(st.area * kAreaTo720));
            if (a720 < 55 || a720 > 4500) continue;
            FishShadow fs{};
            fs.cx = static_cast<int>(std::lround((st.x + st.w * 0.5) * sx));
            fs.cy = static_cast<int>(std::lround((st.y + st.h * 0.5) * sy));
            fs.box = {static_cast<int>(st.x * sx), static_cast<int>(st.y * sy),
                      std::max(1, static_cast<int>(st.w * sx)), std::max(1, static_cast<int>(st.h * sy))};
            fs.area_px_720 = a720;
            fs.is_gold = gold;
            fs.score = gold ? 0.85 : 0.70;
            fs.peak_contrast = 28.0;
            fs.branch = gold ? "bazaar_gold" : "bazaar_dark";
            push_or_merge_shadow(out, std::move(fs), 42.0 * ui_s);
        }
    };
    push_c(m_dark.view(), false);
    push_c(m_gold.view(), true);

    if (use_onnx && (nn_provider != nullptr || fallback_detector != nullptr)) {
        const Image up = upscale_water_mask(canal.view(), frame_bgr.width(), frame_bgr.height());
        FishOnnxFusionOptions fopts{};
        fopts.conf_threshold = 0.40;
        fopts.min_box_water_ratio = 0.25;
        fopts.water_mask = up.view();
        const auto dets = detect_fish_onnx_fused(frame_bgr, mapper, nn_provider, fallback_detector, fopts);
        out = merge_fish_shadows(std::move(out), dets, 42.0, ui_s);
    }
    const Point origin{frame_bgr.width() / 2, static_cast<int>(frame_bgr.height() * (445.0 / 720.0))};
    sort_fish_shadows(out, origin, "all");
    return out;
}

} // namespace petit
