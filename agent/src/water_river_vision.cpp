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

namespace {

// 提取单行内属于当前巡逻海侧 (ocean_side) 的陆海交界点（归一化到 1280 宽基准）：
// 先合并 < bridge_px 的碎浪空隙得到连续海面区段，再以画面中心列 center_x 为参考，
// 屏蔽半岛/岬角对岸绕过来的海面防止镜头抖动，同时保留 90° 内凹深水墙的转向信号。
std::optional<double> row_shoreline_edge_720(const std::uint8_t* row, int w, OceanSide ocean_side) {
    if (row == nullptr || w <= 0 || ocean_side == OceanSide::None) {
        return std::nullopt;
    }
    const double scale = static_cast<double>(w) / 1280.0;
    const int bridge_px = std::max(1, static_cast<int>(std::lround(48.0 * scale)));
    const int min_run_px = std::max(1, static_cast<int>(std::lround(25.0 * scale)));
    const int sep_px = std::max(1, static_cast<int>(std::lround(100.0 * scale)));
    const int edge_margin = std::max(1, static_cast<int>(std::lround(120.0 * scale)));
    const int center_x = w / 2;

    std::vector<int> xs;
    xs.reserve(static_cast<std::size_t>(w));
    for (int x = 0; x < w; ++x) {
        if (row[x] != 0) {
            xs.push_back(x);
        }
    }
    if (static_cast<int>(xs.size()) < min_run_px) {
        return std::nullopt;
    }

    std::vector<std::pair<int, int>> runs;
    int r0 = xs.front();
    int prev = xs.front();
    for (std::size_t i = 1; i < xs.size(); ++i) {
        if (xs[i] - prev >= bridge_px) {
            if ((prev - r0 + 1) >= min_run_px) {
                runs.emplace_back(r0, prev);
            }
            r0 = xs[i];
        }
        prev = xs[i];
    }
    if ((prev - r0 + 1) >= min_run_px) {
        runs.emplace_back(r0, prev);
    }
    if (runs.empty()) {
        return std::nullopt;
    }

    const double to_720 = 1280.0 / static_cast<double>(w);
    if (ocean_side == OceanSide::Right) {
        for (std::size_t idx = 0; idx < runs.size(); ++idx) {
            const auto [a, b] = runs[idx];
            if (a <= center_x && center_x <= b) {
                if (idx + 1 < runs.size() && (runs[idx + 1].first - b) >= sep_px && a <= edge_margin) {
                    return static_cast<double>(runs[idx + 1].first) * to_720;
                }
                return static_cast<double>(a) * to_720;
            }
        }
        for (const auto& [a, b] : runs) {
            (void)b;
            if (a > center_x) {
                return static_cast<double>(a) * to_720;
            }
        }
        return std::nullopt;
    }

    for (std::size_t idx = 0; idx < runs.size(); ++idx) {
        const auto [a, b] = runs[idx];
        if (a <= center_x && center_x <= b) {
            if (idx > 0 && (a - runs[idx - 1].second) >= sep_px && b >= (w - edge_margin)) {
                return static_cast<double>(runs[idx - 1].second) * to_720;
            }
            return static_cast<double>(b) * to_720;
        }
    }
    for (auto it = runs.rbegin(); it != runs.rend(); ++it) {
        if (it->second < center_x) {
            return static_cast<double>(it->second) * to_720;
        }
    }
    return std::nullopt;
}

} // namespace

double ahead_horizon_ocean_ratio(const ImageView& mask_small) {
    if (mask_small.empty() || mask_small.channels() != 1) return 0.0;
    const int w = mask_small.width();
    const int h = mask_small.height();
    const int y1 = static_cast<int>(std::lround(h * 0.30));
    const int x0 = static_cast<int>(std::lround(w * 0.12));
    const int x1 = static_cast<int>(std::lround(w * 0.88));
    if (y1 <= 0 || x1 <= x0) return 0.0;
    const Rect r{x0, 0, x1 - x0, y1};
    return static_cast<double>(count_nonzero(mask_small, r)) / static_cast<double>(std::max(1, r.area()));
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

    // 正前方脚前走廊 (540..740, 230..410)、前方海面 (480..800, 110..260)、脚下 (560..720, 390..510) 与顶部远海带。
    const Rect ahead_r{w * 540 / 1280, h * 230 / 720, std::max(1, w * 200 / 1280), std::max(1, h * 180 / 720)};
    const Rect front_r{w * 480 / 1280, h * 110 / 720, std::max(1, w * 320 / 1280), std::max(1, h * 150 / 720)};
    const Rect feet_r{w * 560 / 1280, h * 390 / 720, std::max(1, w * 160 / 1280), std::max(1, h * 120 / 720)};
    out.ahead_water_ratio = static_cast<double>(count_nonzero(mask_small, ahead_r)) / ahead_r.area();
    out.ahead_corridor_water_ratio = out.ahead_water_ratio;
    out.front_ocean_ratio = static_cast<double>(count_nonzero(mask_small, front_r)) / front_r.area();
    out.feet_water_ratio = static_cast<double>(count_nonzero(mask_small, feet_r)) / feet_r.area();
    out.horizon_ocean_ratio = ahead_horizon_ocean_ratio(mask_small);
    if (out.side == OceanSide::None) return out;

    std::vector<double> ahead_xs, side_xs;
    for (int y720 = 140; y720 <= 500; y720 += 10) {
        const int y = std::clamp(y720 * h / 720, 0, h - 1);
        const auto edge_x720 = row_shoreline_edge_720(mask_small.row(y), w, out.side);
        if (!edge_x720.has_value()) continue;
        if (y720 <= 330) ahead_xs.push_back(*edge_x720);
        if (y720 >= 360) side_xs.push_back(*edge_x720);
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
        out.inward_bend_px = (*out.ahead_edge_x_720 - *out.side_edge_x_720) * sign;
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
    if (is_map_overlay_frame(frame_bgr)) return out;

    const Image small = downsample_work(frame_bgr);
    const Image hsv = bgr_to_hsv(small.view());
    const Image gray = to_gray8(small.view());
    Image valid = build_hud_valid_mask_small(kWorkW, kWorkH, false);

    // 补充遮蔽手机端冲刺钮 (920,545,84x84)、主动作钮上半弧 (1044,454) 与右侧食物/工具竖列 (x>=1100,y>=200)。
    const int sprint_x = kWorkW * 912 / 1280;
    const int sprint_y = kWorkH * 536 / 720;
    const int cast_x = kWorkW * 1040 / 1280;
    const int cast_y = kWorkH * 448 / 720;
    const int rcol_x = kWorkW * 1100 / 1280;
    const int rcol_y = kWorkH * 200 / 720;
    for (int y = 0; y < kWorkH; ++y) {
        std::uint8_t* vr = valid.row(y);
        for (int x = 0; x < kWorkW; ++x) {
            if ((x >= sprint_x && y >= sprint_y) ||
                (x >= cast_x && y >= cast_y) ||
                (x >= rcol_x && y >= rcol_y)) {
                vr[x] = 0;
            }
        }
    }

    // 1. 拒绝底部奶白对话气泡 (360..920, 535..680)，防止对话框场景误报。
    {
        int bub_tot = 0, bub_cream = 0;
        for (int y = kWorkH * 535 / 720; y < kWorkH * 680 / 720; ++y) {
            const std::uint8_t* br = small.row(y);
            for (int x = kWorkW * 360 / 1280; x < kWorkW * 920 / 1280; ++x) {
                ++bub_tot;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
                if (r >= 215 && g >= 205 && b >= 175 && r >= b) ++bub_cream;
            }
        }
        if (bub_tot > 0 && static_cast<double>(bub_cream) / bub_tot >= 0.48) {
            return out;
        }
    }

    // 1b. 地图底栏快速兜底（兼容 55_map_npc 等弹出 NPC 侧栏导致局部方差微升的场景）。
    {
        int bar_tot = 0, bar_hit = 0;
        const int by0 = kWorkH * 91 / 100;
        const int by1 = std::max(by0 + 1, kWorkH * 98 / 100);
        const int bx0 = kWorkW * 8 / 100;
        const int bx1 = std::max(bx0 + 1, kWorkW * 85 / 100);
        for (int y = by0; y < by1; ++y) {
            const std::uint8_t* br = small.row(y);
            for (int x = bx0; x < bx1; ++x) {
                ++bar_tot;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
                if (std::abs(b - 59) <= 10 && std::abs(g - 64) <= 10 && std::abs(r - 65) <= 10 && r >= b) {
                    ++bar_hit;
                }
            }
        }
        if (bar_tot > 0 && static_cast<double>(bar_hit) / bar_tot >= 0.72) {
            return out;
        }
    }

    const bool has_om = !ocean_mask_small.empty() && ocean_mask_small.channels() == 1 &&
                        ocean_mask_small.width() == kWorkW && ocean_mask_small.height() == kWorkH;
    const int valid_total = std::max(1, count_nonzero(valid.view()));
    const int ocean_px = has_om ? count_nonzero(ocean_mask_small) : 0;
    const bool has_ocean = (ocean_px >= area_from_720(2880));

    // 2. 拒绝手机菜单/商店/百科等高亮度奶白平涂 UI 面板（海边打开手机菜单时右侧仍可见海面，故不以 ocean_ratio 豁免）。
    {
        int pa_tot = 0, pa_flat = 0;
        for (int y = kWorkH * 140 / 720; y < kWorkH * 590 / 720; ++y) {
            const std::uint8_t* br = small.row(y);
            for (int x = kWorkW * 90 / 1280; x < kWorkW * 595 / 1280; ++x) {
                ++pa_tot;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
                if (r >= 220 && g >= 210 && b >= 170) ++pa_flat;
            }
        }
        int dk_tot = 0, dk_cream = 0;
        for (int y = kWorkH * 565 / 720; y < kWorkH * 705 / 720; ++y) {
            const std::uint8_t* br = small.row(y);
            for (int x = kWorkW * 100 / 1280; x < kWorkW * 570 / 1280; ++x) {
                ++dk_tot;
                const int b = br[x * 3 + 0], g = br[x * 3 + 1], r = br[x * 3 + 2];
                if (r >= 205 && g >= 195 && b >= 160) ++dk_cream;
            }
        }
        if (pa_tot > 0 && dk_tot > 0 &&
            (static_cast<double>(pa_flat) / pa_tot) >= 0.30 &&
            (static_cast<double>(dk_cream) / dk_tot) >= 0.25) {
            return out;
        }
    }

    // 3. 320x180 局部拉普拉斯平滑度，用于剔除草地/建筑/UI 文字纹理，不腐蚀外环 raw_sand。
    std::vector<float> lap(static_cast<std::size_t>(kWorkW * kWorkH), 0.0f);
    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* rm = gray.row(std::max(0, y - 1));
        const std::uint8_t* rc = gray.row(y);
        const std::uint8_t* rp = gray.row(std::min(kWorkH - 1, y + 1));
        for (int x = 0; x < kWorkW; ++x) {
            const int xm = std::max(0, x - 1);
            const int xp = std::min(kWorkW - 1, x + 1);
            const int v = 4 * static_cast<int>(rc[x]) - rm[x] - rp[x] - rc[xm] - rc[xp];
            lap[static_cast<std::size_t>(y * kWorkW + x)] = static_cast<float>(std::abs(v));
        }
    }
    auto is_smooth_3x3 = [&](int x, int y) -> bool {
        float sum = 0.0f;
        for (int dy = -1; dy <= 1; ++dy) {
            const int yy = std::clamp(y + dy, 0, kWorkH - 1);
            for (int dx = -1; dx <= 1; ++dx) {
                const int xx = std::clamp(x + dx, 0, kWorkW - 1);
                sum += lap[static_cast<std::size_t>(yy * kWorkW + xx)];
            }
        }
        return (sum / 9.0f) <= 7.0f;
    };

    Image raw_warm(kWorkW, kWorkH, 1, 0);
    Image raw_cool(kWorkW, kWorkH, 1, 0);
    Image sm_warm(kWorkW, kWorkH, 1, 0);
    Image sm_cool(kWorkW, kWorkH, 1, 0);
    std::vector<float> lf(static_cast<std::size_t>(kWorkW * kWorkH), 0.0f);
    std::vector<float> af(static_cast<std::size_t>(kWorkW * kWorkH), 0.0f);
    std::vector<float> bf(static_cast<std::size_t>(kWorkW * kWorkH), 0.0f);
    int blue_ctx_cnt = 0;

    for (int y = 0; y < kWorkH; ++y) {
        const std::uint8_t* vr = valid.row(y);
        const std::uint8_t* br = small.row(y);
        const std::uint8_t* hr = hsv.row(y);
        const std::uint8_t* om = has_om ? ocean_mask_small.row(y) : nullptr;
        for (int x = 0; x < kWorkW; ++x) {
            const std::uint8_t bv = br[x * 3 + 0];
            const std::uint8_t gv = br[x * 3 + 1];
            const std::uint8_t rv = br[x * 3 + 2];
            double l = 0.0, a = 0.0, lb = 0.0;
            bgr_to_lab_pixel(bv, gv, rv, l, a, lb);
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            lf[idx] = static_cast<float>(l);
            af[idx] = static_cast<float>(a);
            bf[idx] = static_cast<float>(lb);

            if (vr[x] == 0) continue;
            const int h = hr[x * 3 + 0], s = hr[x * 3 + 1], v = hr[x * 3 + 2];
            if (h >= 80 && h <= 122 && s >= 55 && v >= 45 && static_cast<int>(bv) >= static_cast<int>(rv) + 15) {
                ++blue_ctx_cnt;
            }
            if (om && om[x] != 0) continue;

            // 显式排除高饱和珊瑚红/粉/鲜橙像素，避免珊瑚混入 sand_mask 污染局部 LAB 背景估计。
            const bool is_coral_tint = ((h <= 11 || h >= 164) && s >= 65 && v >= 95);
            if (is_coral_tint) continue;

            const bool warm_ok = (h >= 12 && h <= 34 && s >= 22 && s <= 130 && v >= 105 && v <= 240 &&
                                  (static_cast<int>(rv) - static_cast<int>(bv)) >= 16);
            // 兼容黄昏/月光/冬季冷紫灰沙滩（实机 64a..73b 实测 RGB≈72..130, H∈[112,162], S∈[14,50]）。
            const bool cool_ok = (h >= 112 && h <= 162 && s >= 14 && s <= 50 && v >= 62 && v <= 155 &&
                                  std::abs(static_cast<int>(rv) - static_cast<int>(bv)) <= 24 &&
                                  std::abs(static_cast<int>(rv) - static_cast<int>(gv)) <= 18);
            if (warm_ok) {
                raw_warm.row(y)[x] = 255;
                if (is_smooth_3x3(x, y)) sm_warm.row(y)[x] = 255;
            } else if (cool_ok) {
                raw_cool.row(y)[x] = 255;
                if (is_smooth_3x3(x, y)) sm_cool.row(y)[x] = 255;
            }
        }
    }

    const double blue_ratio = static_cast<double>(blue_ctx_cnt) / valid_total;
    const Image open_warm = morph_open_binary(sm_warm.view(), 3);
    const Image open_cool = morph_open_binary(sm_cool.view(), 3);
    const int w_cnt = count_nonzero(open_warm.view());
    const int c_cnt = count_nonzero(open_cool.view());

    Image sand_bg;
    const Image* sand_ring = nullptr;
    if (c_cnt >= w_cnt && c_cnt >= area_from_720(22400)) {
        if (!has_ocean && blue_ratio < 0.08) return out;
        sand_bg = filter_components_custom(open_cool.view(), [](const ComponentStat& st, const std::vector<int>& pts) {
            if (st.area < area_from_720(9600)) return false;
            double sum_y = 0.0;
            for (int p : pts) sum_y += static_cast<double>(p / kWorkW);
            return (sum_y / static_cast<double>(pts.size())) >= (kWorkH * 300.0 / 720.0);
        });
        if (count_nonzero(sand_bg.view()) < area_from_720(22400)) return out;
        sand_ring = &raw_cool;
    } else if (w_cnt >= area_from_720(15000)) {
        if (!has_ocean && blue_ratio < 0.08) return out;
        const int top_h = kWorkH * 288 / 720;
        const int top_valid = std::max(1, count_nonzero(valid.view(), {0, 0, kWorkW, top_h}));
        const double top_warm =
            static_cast<double>(count_nonzero(open_warm.view(), {0, 0, kWorkW, top_h})) / top_valid;
        if (top_warm > 0.55 && !has_ocean && blue_ratio < 0.12) return out;
        sand_bg = filter_components_custom(open_warm.view(), [](const ComponentStat& st, const std::vector<int>&) {
            return st.area >= area_from_720(8000);
        });
        if (count_nonzero(sand_bg.view()) < area_from_720(15000)) return out;
        sand_ring = &raw_warm;
    } else {
        return out;
    }

    const auto bg_l = masked_gaussian_blur(lf, sand_bg.view(), kWorkW, kWorkH, 6.0);
    const auto bg_a = masked_gaussian_blur(af, sand_bg.view(), kWorkW, kWorkH, 6.0);
    const auto bg_b = masked_gaussian_blur(bf, sand_bg.view(), kWorkW, kWorkH, 6.0);

    // 紧凑玩家躯干/头部排除盒 (720p: x∈[604,676), y∈[300,464))，避免误切脚边近景珊瑚。
    const int px0 = kWorkW * 604 / 1280;
    const int px1 = kWorkW * 676 / 1280;
    const int py0 = kWorkH * 300 / 720;
    const int py1 = kWorkH * 464 / 720;
    auto in_player_core = [&](int x, int y) -> bool {
        return x >= px0 && x < px1 && y >= py0 && y < py1;
    };

    Image cand(kWorkW, kWorkH, 1, 0);
    for (int y = kWorkH * 150 / 720; y < kWorkH * 560 / 720; ++y) {
        const std::uint8_t* vr = valid.row(y);
        const std::uint8_t* sr = sand_ring->row(y);
        const std::uint8_t* om = has_om ? ocean_mask_small.row(y) : nullptr;
        for (int x = kWorkW * 120 / 1280; x < kWorkW * 1160 / 1280; ++x) {
            if (vr[x] == 0 || sr[x] != 0 || (om && om[x] != 0) || in_player_core(x, y)) continue;
            const auto idx = static_cast<std::size_t>(y * kWorkW + x);
            const double dl = lf[idx] - bg_l[idx];
            const double dab = std::hypot(af[idx] - bg_a[idx], bf[idx] - bg_b[idx]);
            const double sal = std::hypot(std::max(0.0, dl), dab);
            // 保留亮白贝壳/标签、高色度珊瑚（含亮沙滩上偏深饱和红/粉珊瑚），仍拒绝低色度暗脚印。
            const bool bright_pop = (dl >= 15.0);
            const bool chroma_pop = (dab >= 17.0 && dl >= -5.0);
            const bool deep_coral_pop = (dab >= 26.0 && dl >= -26.0);
            if ((bright_pop || chroma_pop || deep_coral_pop) && sal >= 25.0) {
                cand.row(y)[x] = 255;
            }
        }
    }

    const double sx = static_cast<double>(frame_bgr.width()) / kWorkW;
    const double sy = static_cast<double>(frame_bgr.height()) / kWorkH;
    (void)filter_components_custom(cand.view(), [&](const ComponentStat& st, const std::vector<int>& pts) {
        const int a720 = static_cast<int>(std::lround(st.area * kAreaTo720));
        // 放宽近景大珊瑚/连带白标签上限至 9600 (原 3800 过紧)。
        if (a720 < 64 || a720 > 9600) return false;

        // 使用未腐蚀的 sand_ring 统计 5px 外环沙滩占比（分母排除 HUD 与玩家躯干），阈值 0.56 兼容湿沙/近身边缘。
        int ring = 0, sand_on = 0;
        const int rx0 = std::max(0, st.x - 5), ry0 = std::max(0, st.y - 5);
        const int rx1 = std::min(kWorkW - 1, st.x + st.w + 4), ry1 = std::min(kWorkH - 1, st.y + st.h + 4);
        for (int y = ry0; y <= ry1; ++y) {
            const std::uint8_t* vr = valid.row(y);
            const std::uint8_t* sr = sand_ring->row(y);
            for (int x = rx0; x <= rx1; ++x) {
                if (x >= st.x && x < st.x + st.w && y >= st.y && y < st.y + st.h) continue;
                if (vr[x] == 0 || in_player_core(x, y)) continue;
                ++ring;
                if (sr[x] != 0) ++sand_on;
            }
        }
        if (ring < 12 || static_cast<double>(sand_on) / ring < 0.56) return false;

        // 取连通域内 85 分位显著度，避免单中心像素恰好落在空心/暗色文字处导致显著度失真。
        std::vector<double> sals;
        sals.reserve(pts.size());
        for (int p : pts) {
            const auto idx = static_cast<std::size_t>(p);
            const double dl = lf[idx] - bg_l[idx];
            const double dab = std::hypot(af[idx] - bg_a[idx], bf[idx] - bg_b[idx]);
            sals.push_back(std::hypot(std::max(0.0, dl), dab));
        }
        const std::size_t p85_idx = std::min(sals.size() - 1, (sals.size() * 85u) / 100u);
        std::nth_element(sals.begin(), sals.begin() + static_cast<std::ptrdiff_t>(p85_idx), sals.end());
        const double sal = sals[p85_idx];

        const int cx = static_cast<int>(std::lround((st.x + st.w * 0.5) * sx));
        const int cy = static_cast<int>(std::lround((st.y + st.h * 0.5) * sy));
        out.push_back({{cx, cy},
                       {static_cast<int>(st.x * sx), static_cast<int>(st.y * sy),
                        std::max(1, static_cast<int>(st.w * sx)), std::max(1, static_cast<int>(st.h * sy))},
                       sal,
                       a720});
        return false;
    });

    std::sort(out.begin(), out.end(), [](const BeachCollectible& a, const BeachCollectible& b) {
        return a.saliency > b.saliency;
    });
    return out;
}

} // namespace petit
