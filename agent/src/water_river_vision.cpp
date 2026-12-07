#include "petit/water_vision.hpp"
#include "water_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "petit/illuminant.hpp"

namespace petit {

using namespace water_detail;

bool is_map_overlay_frame(const ImageView& frame_bgr) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const int w = frame_bgr.width();
    const int h = frame_bgr.height();
    const int y0 = static_cast<int>(h * 0.91);
    const int y1 = std::max(y0 + 1, static_cast<int>(h * 0.98));
    const int x0 = static_cast<int>(w * 0.08);
    const int x1 = std::max(x0 + 1, static_cast<int>(w * 0.85));
    const Image crop = to_bgr24(frame_bgr.subview({x0, y0, x1 - x0, y1 - y0}));
    if (crop.width() < 8 || crop.height() < 4) return false;
    const Image small = resize(crop.view(), std::min(crop.width(), 160), std::min(crop.height(), 24), InterpMode::Area);
    const Image hsv = bgr_to_hsv(small.view());
    const Image gray = to_gray8(small.view());

    int total = 0, dark_flat = 0, bar_color = 0;
    double sum_v = 0.0, sum_v2 = 0.0;
    for (int y = 0; y < small.height(); ++y) {
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < small.width(); ++x) {
            ++total;
            const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
            const int s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            sum_v += v;
            sum_v2 += v * v;
            if (s <= 55 && v >= 25 && v <= 88) ++dark_flat;
            if (std::abs(b - 59) <= 8 && std::abs(g - 64) <= 8 && std::abs(r - 65) <= 8 && r >= b) {
                ++bar_color;
            }
        }
    }
    if (total == 0) return false;
    const double mean_v = sum_v / total;
    const double std_v = std::sqrt(std::max(0.0, sum_v2 / total - mean_v * mean_v));
    if (static_cast<double>(dark_flat) / total < 0.68) return false;
    if (static_cast<double>(bar_color) / total < 0.72) return false;
    if (std_v >= 3.5) return false;
    return median_laplacian_abs(gray.view()) <= 2.5;
}

bool is_coastal_beach_scene(const ImageView& frame_bgr) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const Image valid = build_hud_valid_mask_small(kWorkW, kWorkH, false);
    int total = 0, sand = 0, deep_blue = 0, foam = 0;
    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* vr = valid.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            if (vr[x] == 0) continue;
            ++total;
            const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            if (h >= 12 && h <= 30 && s >= 28 && s <= 135 && v >= 130 && (r - b) >= 18) ++sand;
            if (h >= 95 && h <= 122 && s >= 165 && v >= 95 && (b - g) >= 18 && r <= b * 0.30) ++deep_blue;
            if (s <= 45 && v >= 205) ++foam;
        }
    }
    if (total == 0) return false;
    const double sr = static_cast<double>(sand) / total;
    const double dr = static_cast<double>(deep_blue) / total;
    const double fr = static_cast<double>(foam) / total;
    return (dr >= 0.14 && sr >= 0.12) || (dr >= 0.22 && fr >= 0.03);
}

RiverSegmentResult segment_river_water(const ImageView& frame_bgr, const Vec3f* temporal_ref_bgr) {
    RiverSegmentResult res{};
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return res;
    if (is_map_overlay_frame(frame_bgr)) {
        res.rejected_map_overlay = true;
        return res;
    }
    if (is_coastal_beach_scene(frame_bgr)) {
        res.rejected_coastal_beach = true;
        return res;
    }

    auto run_once = [&](const Image& small) -> RiverSegmentResult {
        RiverSegmentResult r{};
        const Image hsv = bgr_to_hsv(small.view());
        const Image gray = to_gray8(small.view());
        const Image valid = build_hud_valid_mask_small(kWorkW, kWorkH, false);
        const int total = std::max(1, count_nonzero(valid.view()));

        int snow_cnt = 0, grass_cnt = 0, autumn_cnt = 0;
        std::vector<double> snow_l;
        std::vector<double> cool_v;
        for (int y = 0; y < kWorkH; ++y) {
            const std::uint8_t* vr = valid.row(y);
            const std::uint8_t* br = small.row(y);
            const std::uint8_t* hr = hsv.row(y);
            for (int x = 0; x < kWorkW; ++x) {
                if (vr[x] == 0) continue;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], rv = br[x * 3 + 2];
                const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
                if (s <= 48 && v >= 165) {
                    ++snow_cnt;
                    double l = 0, a = 0, lb = 0;
                    bgr_to_lab_pixel(br[x * 3 + 0], br[x * 3 + 1], br[x * 3 + 2], l, a, lb);
                    snow_l.push_back(l);
                }
                if (h >= 34 && h <= 72 && s >= 65 && v >= 55 && g >= rv + 10) ++grass_cnt;
                if (h >= 8 && h <= 30 && s >= 75 && v >= 70 && rv >= b + 28) ++autumn_cnt;
                if (h >= 97 && h <= 122 && s >= 140 && v >= 28 && rv <= b * 0.30 && (b - g) >= 18) {
                    cool_v.push_back(v);
                }
            }
        }
        const double snow_r = static_cast<double>(snow_cnt) / total;
        const double grass_r = static_cast<double>(grass_cnt) / total;
        const double autumn_r = static_cast<double>(autumn_cnt) / total;
        const double snow_med_l = snow_l.empty() ? 85.0 : median(std::move(snow_l));
        const double cool_floor = cool_v.empty() ? 28.0 : std::max(28.0, std::min(95.0, median(std::move(cool_v)) * 0.62));

        Image m_cool(kWorkW, kWorkH, 1, 0);
        Image m_winter(kWorkW, kWorkH, 1, 0);
        Image m_day(kWorkW, kWorkH, 1, 0);
        Image m_autumn(kWorkW, kWorkH, 1, 0);

        for (int y = 0; y < kWorkH; ++y) {
            const std::uint8_t* vr = valid.row(y);
            const std::uint8_t* br = small.row(y);
            const std::uint8_t* hr = hsv.row(y);
            for (int x = 0; x < kWorkW; ++x) {
                if (vr[x] == 0) continue;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], rv = br[x * 3 + 2];
                const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
                const double rb = static_cast<double>(rv) / std::max(b, 1);
                const double rg = static_cast<double>(rv) / std::max(g, 1);
                const double bg_ratio = static_cast<double>(b) / std::max(g, 1);
                // ① 冷色/夜间
                if (h >= 97 && h <= 122 && s >= 140 && v >= cool_floor && rb <= 0.30 && (b - g) >= 18) {
                    m_cool.row(y)[x] = 255;
                }
                // ② 冬季雪地河
                if (snow_r >= 0.24 && h >= 38 && h <= 96 && s >= 55 && s <= 185 && v >= 38 && v <= 195 &&
                    (g - rv) >= 14 && (g - b) >= -12 && rg <= 0.80) {
                    double l = 0, a = 0, lb = 0;
                    bgr_to_lab_pixel(br[x * 3 + 0], br[x * 3 + 1], br[x * 3 + 2], l, a, lb);
                    if (a <= -9.5 && l <= snow_med_l - 22.0) {
                        m_winter.row(y)[x] = 255;
                    }
                }
                // ③ 春夏河
                if (grass_r >= 0.04 && h >= 54 && h <= 92 && s >= 72 && s <= 170 && v >= 70 && v <= 220 &&
                    (g - rv) >= 28 && (b - rv) >= -14 && bg_ratio >= 0.44) {
                    m_day.row(y)[x] = 255;
                }
                // ④ 秋季河
                if (autumn_r >= 0.22 && h >= 52 && h <= 96 && s >= 65 && s <= 185 && v >= 45 && v <= 205 &&
                    (g - rv) >= 22) {
                    double l = 0, a = 0, lb = 0;
                    bgr_to_lab_pixel(br[x * 3 + 0], br[x * 3 + 1], br[x * 3 + 2], l, a, lb);
                    if (a <= -12.0) {
                        m_autumn.row(y)[x] = 255;
                    }
                }
            }
        }

        auto reject_pine = [&](const ImageView& raw, int min_a) {
            Image cleaned = clean_water_mask(raw, 5, min_a, 25, 16000);
            return filter_components_custom(cleaned.view(), [&](const ComponentStat& st, const std::vector<int>& pts) {
                if (st.area < area_from_720(min_a)) return false;
                Image cm(kWorkW, kWorkH, 1, 0);
                for (int idx : pts) cm.row(idx / kWorkW)[idx % kWorkW] = 255;
                // 剔除高纹理松树林误报。
                return median_laplacian_abs(gray.view(), cm.view()) < 7.5;
            });
        };

        m_cool = clean_water_mask(m_cool.view(), 5, 3200, 25, 16000);
        m_winter = reject_pine(m_winter.view(), 4000);
        m_day = reject_pine(m_day.view(), 3200);
        m_autumn = reject_pine(m_autumn.view(), 3200);

        struct Cand { RiverSeasonMode m; Image img; int cnt; };
        Cand cands[] = {
            {RiverSeasonMode::WinterSnow, std::move(m_winter), 0},
            {RiverSeasonMode::SpringSummerTeal, std::move(m_day), 0},
            {RiverSeasonMode::AutumnTeal, std::move(m_autumn), 0},
            {RiverSeasonMode::CoolNight, std::move(m_cool), 0},
        };
        int best_i = -1;
        int best_cnt = 0;
        for (int i = 0; i < 4; ++i) {
            cands[i].cnt = count_nonzero(cands[i].img.view());
            if (cands[i].cnt > best_cnt) {
                best_cnt = cands[i].cnt;
                best_i = i;
            }
        }
        if (best_i >= 0 && best_cnt >= area_from_720(3200)) {
            r.mode = cands[best_i].m;
            r.mask_small = std::move(cands[best_i].img);
            r.river_area_720 = static_cast<int>(std::lround(best_cnt * kAreaTo720));
            r.river_ratio = static_cast<double>(best_cnt) / total;
            double dummy_rb = 0.0;
            compute_mask_color_stats(small.view(), hsv.view(), r.mask_small.view(),
                                     r.med_v, dummy_rb, &r.med_h);
        } else {
            r.mask_small = Image(kWorkW, kWorkH, 1, 0);
        }
        return r;
    };

    const Image small = downsample_work(frame_bgr);
    res = run_once(small);

    // 色温自适应兜底：原始水占比 < 2.5% 且色偏显著时做 Von Kries 归一化重跑。
    if (res.river_ratio < 0.025) {
        const IlluminantEstimate est = estimate_scene_illuminant(small.view());
        if (est.cast_strength >= 0.14 || temporal_ref_bgr != nullptr) {
            bool applied = false;
            const Image wb = normalize_illuminant_bgr(small.view(), &applied, &est, temporal_ref_bgr, {}, 2.8, 0.14);
            if (applied) {
                auto wb_res = run_once(wb);
                if (wb_res.river_ratio >= 0.025 && wb_res.river_ratio > res.river_ratio * 1.5) {
                    wb_res.mode = RiverSeasonMode::WhiteBalanced;
                    res = std::move(wb_res);
                }
            }
        }
    }
    return res;
}

Image segment_bazaar_canal(const ImageView& frame_bgr,
                           double* out_ratio,
                           double* out_med_h,
                           double* out_med_s,
                           double* out_med_r) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return {};
    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const Image valid = build_hud_valid_mask_small(kWorkW, kWorkH, /*bazaar_layout=*/true);
    const int min_y = static_cast<int>(std::lround(72.0 / 4.0));

    Image raw(kWorkW, kWorkH, 1, 0);
    for (int y = min_y; y < kWorkH; ++y) {
        const std::uint8_t* vr = valid.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        std::uint8_t* dr = raw.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            if (vr[x] == 0) continue;
            const int r = br[x * 3 + 2];
            const int h = hr[x * 3 + 0];
            const int s = hr[x * 3 + 1];
            const int v = hr[x * 3 + 2];
            if (h >= 92 && h <= 110 && s >= 190 && r <= 22 && v >= 48) {
                dr[x] = 255;
            }
        }
    }
    Image mask = clean_water_mask(raw.view(), 7, 5500, 21, 22000);
    const int total_valid = std::max(1, count_nonzero(valid.view()));
    const int cnt = count_nonzero(mask.view());
    if (out_ratio) *out_ratio = static_cast<double>(cnt) / total_valid;
    if (cnt > 0 && (out_med_h || out_med_s || out_med_r)) {
        std::vector<double> hs, ss, rs;
        for (int y = 0; y < kWorkH; ++y) {
            const std::uint8_t* mr = mask.row(y);
            const std::uint8_t* br = small.row(y);
            const std::uint8_t* hr = hsv.row(y);
            for (int x = 0; x < kWorkW; ++x) {
                if (mr[x] == 0) continue;
                hs.push_back(hr[x * 3 + 0]);
                ss.push_back(hr[x * 3 + 1]);
                rs.push_back(br[x * 3 + 2]);
            }
        }
        if (out_med_h) *out_med_h = median(std::move(hs));
        if (out_med_s) *out_med_s = median(std::move(ss));
        if (out_med_r) *out_med_r = median(std::move(rs));
    }
    return mask;
}

bool is_bazaar_canal_water(const ImageView& frame_bgr) {
    double ratio = 0.0, mh = 0.0, ms = 0.0, mr = 255.0;
    (void)segment_bazaar_canal(frame_bgr, &ratio, &mh, &ms, &mr);
    return ratio >= 0.12 && mh >= 99.5 && ms >= 230.0 && mr < 10.0;
}

Image segment_bazaar_bridge(const ImageView& frame_bgr) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return {};
    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const int min_y = static_cast<int>(std::lround(85.0 / 4.0));
    Image raw(kWorkW, kWorkH, 1, 0);
    for (int y = min_y; y < kWorkH; ++y) {
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            const int r = br[x * 3 + 2];
            const int h = hr[x * 3 + 0];
            const int s = hr[x * 3 + 1];
            const int v = hr[x * 3 + 2];
            if (h >= 112 && h <= 123 && s >= 68 && s <= 208 && v >= 142 && r >= 48) {
                raw.row(y)[x] = 255;
            }
        }
    }
    return filter_components_custom(raw.view(), [](const ComponentStat& st, const std::vector<int>&) {
        const int cy_720 = (st.y + st.h / 2) * 4;
        const int min_a = (cy_720 >= 470) ? area_from_720(15000) : area_from_720(6000);
        return st.area >= min_a;
    });
}

double bazaar_cast_ellipse_ratio(double x_720, double y_720) {
    const double dx = (x_720 - 640.0) / 345.0;
    const double dy = (y_720 - 445.0) / 248.0;
    return std::hypot(dx, dy);
}

OceanSide detect_ocean_side(const ImageView& mask_small) {
    if (mask_small.empty() || mask_small.channels() != 1) return OceanSide::None;
    const int w = mask_small.width();
    const int h = mask_small.height();
    const int y0 = static_cast<int>(std::lround(h * (110.0 / 720.0)));
    const int y1 = static_cast<int>(std::lround(h * (600.0 / 720.0)));
    const int mid = w / 2;
    const int half_area = std::max(1, mid * std::max(1, y1 - y0));
    const int left_cnt = count_nonzero(mask_small, {0, y0, mid, y1 - y0});
    const int right_cnt = count_nonzero(mask_small, {mid, y0, w - mid, y1 - y0});
    const double lr = static_cast<double>(left_cnt) / half_area;
    const double rr = static_cast<double>(right_cnt) / half_area;
    if (std::max(lr, rr) < 0.04) return OceanSide::None;
    return (lr >= rr) ? OceanSide::Left : OceanSide::Right;
}

CoastlineAnalysis analyze_coastline(const ImageView& mask_small,
                                    OceanSide active_side,
                                    double desired_offset_px_720) {
    CoastlineAnalysis out{};
    if (mask_small.empty() || mask_small.channels() != 1) return out;
    const int w = mask_small.width();
    const int h = mask_small.height();
    out.side = (active_side == OceanSide::None) ? detect_ocean_side(mask_small) : active_side;
    out.ocean_ratio = static_cast<double>(count_nonzero(mask_small)) / std::max(1, w * h);

    // 正前方走廊 (540..740, 230..410) 与脚下 (560..720, 390..510) 水占比。
    const Rect ahead_r{w * 540 / 1280, h * 230 / 720, std::max(1, w * 200 / 1280), std::max(1, h * 180 / 720)};
    const Rect feet_r{w * 560 / 1280, h * 390 / 720, std::max(1, w * 160 / 1280), std::max(1, h * 120 / 720)};
    out.ahead_water_ratio = static_cast<double>(count_nonzero(mask_small, ahead_r)) / ahead_r.area();
    out.feet_water_ratio = static_cast<double>(count_nonzero(mask_small, feet_r)) / feet_r.area();
    if (out.side == OceanSide::None) return out;

    std::vector<double> ahead_xs, side_xs;
    for (int y720 = 140; y720 <= 500; y720 += 10) {
        const int y = std::clamp(y720 * h / 720, 0, h - 1);
        const std::uint8_t* r = mask_small.row(y);
        int edge_x = -1;
        if (out.side == OceanSide::Left) {
            for (int x = w - 1; x >= 0; --x) {
                if (r[x] != 0) {
                    edge_x = x;
                    break;
                }
            }
        } else {
            for (int x = 0; x < w; ++x) {
                if (r[x] != 0) {
                    edge_x = x;
                    break;
                }
            }
        }
        if (edge_x < 0) continue;
        const double x720 = static_cast<double>(edge_x) * (1280.0 / w);
        if (y720 <= 330) ahead_xs.push_back(x720);
        if (y720 >= 360) side_xs.push_back(x720);
    }

    if (ahead_xs.size() >= 3) {
        out.ahead_edge_x_720 = median(ahead_xs);
        out.has_ahead_coast = (ahead_xs.size() >= 4);
    }
    if (!side_xs.empty()) {
        out.side_edge_x_720 = median(side_xs);
    }
    const double sign = (out.side == OceanSide::Left) ? 1.0 : -1.0;
    const double target_edge = 640.0 - sign * desired_offset_px_720;
    if (out.ahead_edge_x_720.has_value() && out.side_edge_x_720.has_value()) {
        out.steer_err_x_720 = (0.72 * *out.ahead_edge_x_720 + 0.28 * *out.side_edge_x_720) - target_edge;
    } else if (out.ahead_edge_x_720.has_value()) {
        out.steer_err_x_720 = *out.ahead_edge_x_720 - target_edge;
    } else if (out.side_edge_x_720.has_value()) {
        out.steer_err_x_720 = *out.side_edge_x_720 - target_edge;
    }
    return out;
}

BridgeGlideDecision evaluate_bridge_glide(const CoastlineAnalysis& cur,
                                          std::optional<double> prev_ahead_edge_x_720,
                                          double ahead_water_abort,
                                          double jump_threshold_px) {
    BridgeGlideDecision dec{};
    if (cur.ahead_water_ratio > ahead_water_abort) {
        dec.abort_water_ahead = true;
        return dec;
    }
    dec.coast_lost = (cur.ocean_ratio < 0.03) || !cur.steer_err_x_720.has_value();
    if (prev_ahead_edge_x_720.has_value() && cur.ahead_edge_x_720.has_value()) {
        const double delta = *cur.ahead_edge_x_720 - *prev_ahead_edge_x_720;
        const bool toward_inland = (cur.side == OceanSide::Left) ? (delta < -jump_threshold_px)
                                                                 : (delta > jump_threshold_px);
        dec.inland_jump = toward_inland;
    }
    dec.should_glide = dec.coast_lost || dec.inland_jump;
    return dec;
}

double coastal_scene_motion(const ImageView& prev_bgr, const ImageView& cur_bgr, OceanSide ocean_side) {
    if (prev_bgr.empty() || cur_bgr.empty() || prev_bgr.channels() < 3 || cur_bgr.channels() < 3) {
        return 0.0;
    }
    const Image sp = downsample_work(prev_bgr);
    const Image sc = downsample_work(cur_bgr);
    const Image hsv = bgr_to_hsv(sc.view());
    const Image gp = to_gray8(sp.view());
    const Image gc = to_gray8(sc.view());

    const int y0 = kWorkH * 130 / 720;
    const int y1 = kWorkH * 580 / 720;
    const int x0 = (ocean_side == OceanSide::Left) ? (kWorkW * 700 / 1280) : (kWorkW * 100 / 1280);
    const int x1 = (ocean_side == OceanSide::Left) ? (kWorkW * 1180 / 1280) : (kWorkW * 580 / 1280);

    double sum = 0.0;
    int cnt = 0;
    for (int y = y0; y < y1; ++y) {
        const std::uint8_t* hr = hsv.row(y);
        const std::uint8_t* rp = gp.row(y);
        const std::uint8_t* rc = gc.row(y);
        for (int x = x0; x < x1; ++x) {
            const int h = hr[x * 3 + 0];
            const int s = hr[x * 3 + 1];
            const bool low_sat_solid = (s <= 105);
            const bool green_grass = (h >= 34 && h <= 78 && s >= 55);
            if (!low_sat_solid && !green_grass) continue;
            sum += std::abs(static_cast<int>(rp[x]) - static_cast<int>(rc[x]));
            ++cnt;
        }
    }
    return (cnt >= 32) ? (sum / cnt) : mean_absdiff_gray(gp.subview({x0, y0, x1 - x0, y1 - y0}),
                                                         gc.subview({x0, y0, x1 - x0, y1 - y0}));
}

double beacon_scene_motion(const ImageView& prev_bgr, const ImageView& cur_bgr) {
    if (prev_bgr.empty() || cur_bgr.empty() || prev_bgr.channels() < 3 || cur_bgr.channels() < 3) {
        return 0.0;
    }
    const Image sp = downsample_work(prev_bgr);
    const Image sc = downsample_work(cur_bgr);
    const Image hsv = bgr_to_hsv(sc.view());
    const Image gp = to_gray8(sp.view());
    const Image gc = to_gray8(sc.view());
    Image mask(kWorkW, kWorkH, 1, 0);
    for (int y = kWorkH * 140 / 720; y < kWorkH * 580 / 720; ++y) {
        const std::uint8_t* hr = hsv.row(y);
        std::uint8_t* mr = mask.row(y);
        for (int x = kWorkW * 80 / 1280; x < kWorkW * 1200 / 1280; ++x) {
            // 排除屏幕中央角色躯干与高饱和海面。
            if (x >= kWorkW * 520 / 1280 && x <= kWorkW * 760 / 1280) continue;
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            if (h >= 94 && h <= 114 && s >= 145 && v >= 95) continue;
            mr[x] = 255;
        }
    }
    return mean_absdiff_gray(gp.view(), gc.view(), mask.view());
}

bool has_ahead_boulder_wall(const ImageView& frame_bgr, const ImageView& mask_small) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const int y0 = static_cast<int>(kWorkH * 0.30);
    const int y1 = static_cast<int>(kWorkH * 0.54);
    const int x0 = static_cast<int>(kWorkW * 0.36);
    const int x1 = static_cast<int>(kWorkW * 0.64);
    int total = 0, blocked = 0;
    for (int y = y0; y < y1; ++y) {
        const std::uint8_t* hr = hsv.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* mr = (!mask_small.empty() && mask_small.width() == kWorkW &&
                                  mask_small.height() == kWorkH)
                                     ? mask_small.row(y)
                                     : nullptr;
        for (int x = x0; x < x1; ++x) {
            ++total;
            if (mr && mr[x] != 0) continue;
            const int b = br[x * 3 + 0], r = br[x * 3 + 2];
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            const bool walkable_sand = (h >= 12 && h <= 32 && s >= 24 && s <= 135 && v >= 130 && (r - b) >= 14);
            const bool walkable_snow = (s <= 45 && v >= 175);
            const bool walkable_grass = (h >= 34 && h <= 76 && s >= 55 && v >= 85);
            if (!walkable_sand && !walkable_snow && !walkable_grass) {
                ++blocked;
            }
        }
    }
    return total > 0 && (static_cast<double>(blocked) / total >= 0.62);
}

std::vector<BeachCollectible> detect_beach_collectibles(const ImageView& frame_bgr,
                                                        const ImageView& ocean_mask_small) {
    std::vector<BeachCollectible> out;
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return out;
    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const Image valid = build_hud_valid_mask_small(kWorkW, kWorkH, false);

    Image sand_mask(kWorkW, kWorkH, 1, 0);
    std::vector<float> lf(kWorkW * kWorkH, 0.0f);
    std::vector<float> af(kWorkW * kWorkH, 0.0f);
    std::vector<float> bf(kWorkW * kWorkH, 0.0f);
    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* vr = valid.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        const std::uint8_t* om = (!ocean_mask_small.empty() && ocean_mask_small.width() == kWorkW)
                                     ? ocean_mask_small.row(y)
                                     : nullptr;
        for (int x = 0; x < kWorkW; ++x) {
            double l = 0, a = 0, lb = 0;
            bgr_to_lab_pixel(br[x * 3 + 0], br[x * 3 + 1], br[x * 3 + 2], l, a, lb);
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            lf[idx] = static_cast<float>(l);
            af[idx] = static_cast<float>(a);
            bf[idx] = static_cast<float>(lb);
            if (vr[x] == 0 || (om && om[x] != 0)) continue;
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            if (h >= 10 && h <= 34 && s >= 20 && s <= 145 && v >= 105) {
                sand_mask.row(y)[x] = 255;
            }
        }
    }
    if (count_nonzero(sand_mask.view()) < area_from_720(15000)) return out;

    const auto bg_l = masked_gaussian_blur(lf, sand_mask.view(), kWorkW, kWorkH, 6.0);
    const auto bg_a = masked_gaussian_blur(af, sand_mask.view(), kWorkW, kWorkH, 6.0);
    const auto bg_b = masked_gaussian_blur(bf, sand_mask.view(), kWorkW, kWorkH, 6.0);

    Image cand(kWorkW, kWorkH, 1, 0);
    for (int y = kWorkH * 150 / 720; y < kWorkH * 560 / 720; ++y) {
        for (int x = kWorkW * 120 / 1280; x < kWorkW * 1160 / 1280; ++x) {
            if (valid.row(y)[x] == 0) continue;
            // 排除玩家自身位置附近。
            if (std::abs(x - kWorkW / 2) <= 16 && std::abs(y - kWorkH * 410 / 720) <= 22) continue;
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            const double dl = lf[idx] - bg_l[idx];
            const double dab = std::hypot(af[idx] - bg_a[idx], bf[idx] - bg_b[idx]);
            const double sal = std::hypot(std::max(0.0, dl), dab);
            if ((dl >= 16.0 || (dab >= 18.0 && dl >= -4.0)) && sal >= 26.0) {
                cand.row(y)[x] = 255;
            }
        }
    }

    const double sx = static_cast<double>(frame_bgr.width()) / kWorkW;
    const double sy = static_cast<double>(frame_bgr.height()) / kWorkH;
    for (const auto& st : connected_components(cand.view())) {
        const int a720 = static_cast<int>(std::lround(st.area * kAreaTo720));
        if (a720 < 48 || a720 > 3800) continue;
        // 外环沙滩占比 >= 0.72，过滤非沙滩边缘杂物与暗脚印。
        int ring = 0, sand_on = 0;
        const int rx0 = std::max(0, st.x - 4), ry0 = std::max(0, st.y - 4);
        const int rx1 = std::min(kWorkW - 1, st.x + st.w + 3), ry1 = std::min(kWorkH - 1, st.y + st.h + 3);
        for (int y = ry0; y <= ry1; ++y) {
            for (int x = rx0; x <= rx1; ++x) {
                if (x >= st.x && x < st.x + st.w && y >= st.y && y < st.y + st.h) continue;
                ++ring;
                if (sand_mask.row(y)[x] != 0) ++sand_on;
            }
        }
        if (ring < 12 || static_cast<double>(sand_on) / ring < 0.72) continue;
        const int cx = static_cast<int>(std::lround((st.x + st.w * 0.5) * sx));
        const int cy = static_cast<int>(std::lround((st.y + st.h * 0.5) * sy));
        const auto cidx = static_cast<std::size_t>((st.y + st.h / 2) * kWorkW + (st.x + st.w / 2));
        const double sal = std::hypot(std::max(0.0f, lf[cidx] - bg_l[cidx]),
                                      std::hypot(af[cidx] - bg_a[cidx], bf[cidx] - bg_b[cidx]));
        out.push_back({{cx, cy},
                       {static_cast<int>(st.x * sx), static_cast<int>(st.y * sy),
                        std::max(1, static_cast<int>(st.w * sx)), std::max(1, static_cast<int>(st.h * sy))},
                       sal,
                       a720});
    }
    std::sort(out.begin(), out.end(), [](const BeachCollectible& a, const BeachCollectible& b) {
        return a.saliency > b.saliency;
    });
    return out;
}

} // namespace petit
