#include "petit/nav/voxel_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <set>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace petit::nav {

namespace {

struct PixelComp {
    Rect bbox{};
    std::vector<Point> pixels;
};

struct TrunkPeak {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    int dark_count = 0;
};

float fast_median_inplace(std::vector<float>& vals) {
    if (vals.empty()) {
        return 0.0f;
    }
    const std::size_t mid = vals.size() / 2u;
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
    return vals[mid];
}

std::vector<PixelComp> extract_components_with_pixels(const ImageView& mask) {
    std::vector<PixelComp> out;
    if (mask.empty() || mask.channels() != 1) {
        return out;
    }
    const int w = mask.width();
    const int h = mask.height();
    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = mask.row(y);
        for (int x = 0; x < w; ++x) {
            const auto idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                             static_cast<std::size_t>(x);
            if (row[x] == 0 || visited[idx] != 0) {
                continue;
            }
            visited[idx] = 1;
            PixelComp comp{};
            comp.pixels.push_back({x, y});
            int min_x = x, max_x = x, min_y = y, max_y = y;

            for (std::size_t head = 0; head < comp.pixels.size(); ++head) {
                const Point p = comp.pixels[head];
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx[d];
                    const int ny = p.y + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                        continue;
                    }
                    const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(nx);
                    if (visited[nidx] == 0 && mask.row(ny)[nx] != 0) {
                        visited[nidx] = 1;
                        comp.pixels.push_back({nx, ny});
                    }
                }
            }
            comp.bbox = {min_x, min_y, max_x - min_x + 1, max_y - min_y + 1};
            out.push_back(std::move(comp));
        }
    }
    return out;
}

bool is_water_hsv(std::uint8_t h, std::uint8_t s, std::uint8_t v) {
    return h >= 85 && h <= 130 && s >= 55 && v >= 45;
}

bool is_wood_bridge_hsv(std::uint8_t h, std::uint8_t s, std::uint8_t v) {
    return h >= 8 && h <= 28 && s >= 45 && s <= 210 && v >= 85 && v <= 220;
}

std::string format_id(const char* prefix, int index) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%s_%04d", prefix, index);
    return std::string(buf);
}

struct LabField {
    int w = 0;
    int h = 0;
    std::vector<float> l;
    std::vector<float> a;
    std::vector<float> b;
    std::vector<std::uint8_t> h_u8;
    std::vector<std::uint8_t> s_u8;
    std::vector<std::uint8_t> v_u8;
    std::vector<std::uint8_t> water;
    std::vector<std::uint8_t> bridge;
};

LabField compute_lab_hsv(const ImageView& bgr) {
    LabField f{};
    f.w = bgr.width();
    f.h = bgr.height();
    const std::size_t n = static_cast<std::size_t>(f.w) * static_cast<std::size_t>(f.h);
    f.l.resize(n);
    f.a.resize(n);
    f.b.resize(n);
    f.h_u8.resize(n);
    f.s_u8.resize(n);
    f.v_u8.resize(n);
    f.water.assign(n, 0);
    f.bridge.assign(n, 0);

    for (int y = 0; y < f.h; ++y) {
        const std::uint8_t* row = bgr.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        for (int x = 0; x < f.w; ++x) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * 3u;
            double dl = 0.0, da = 0.0, db = 0.0;
            bgr_to_lab_pixel(p[0], p[1], p[2], dl, da, db);
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            const auto idx = off + static_cast<std::size_t>(x);
            f.l[idx] = static_cast<float>(dl);
            f.a[idx] = static_cast<float>(da);
            f.b[idx] = static_cast<float>(db);
            f.h_u8[idx] = hh;
            f.s_u8[idx] = ss;
            f.v_u8[idx] = vv;
            if (is_water_hsv(hh, ss, vv)) {
                f.water[idx] = 1;
            } else if (is_wood_bridge_hsv(hh, ss, vv)) {
                f.bridge[idx] = 1;
            }
        }
    }
    return f;
}

// 粗网格局部地面中值 + 双线性插值：对冬季雪地/春夏绿草/秋季黄地/沙滩跨季节自适应，且 O(W*H)。
void estimate_local_ground_lab(const LabField& f,
                               double block_px,
                               std::vector<float>& bg_l,
                               std::vector<float>& bg_a,
                               std::vector<float>& bg_b) {
    const int step = std::max(16, static_cast<int>(std::lround(block_px)));
    const int gw = std::max(1, (f.w + step - 1) / step + 1);
    const int gh = std::max(1, (f.h + step - 1) / step + 1);

    // 全局非水像素中值作为纯水块兜底。
    std::vector<float> gl, ga, gb;
    const int gstride = std::max(1, std::min(f.w, f.h) / 64);
    for (int y = 0; y < f.h; y += gstride) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        for (int x = 0; x < f.w; x += gstride) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (f.water[idx] == 0) {
                gl.push_back(f.l[idx]);
                ga.push_back(f.a[idx]);
                gb.push_back(f.b[idx]);
            }
        }
    }
    const float fallback_l = gl.empty() ? 50.0f : fast_median_inplace(gl);
    const float fallback_a = ga.empty() ? 0.0f : fast_median_inplace(ga);
    const float fallback_b = gb.empty() ? 0.0f : fast_median_inplace(gb);

    const std::size_t gn = static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh);
    std::vector<float> nl(gn, fallback_l);
    std::vector<float> na(gn, fallback_a);
    std::vector<float> nb(gn, fallback_b);

    const int rad = std::max(step, static_cast<int>(std::lround(step * 1.25)));
    const int sstride = std::max(1, rad / 12);
    std::vector<float> sl, sa, sb;
    sl.reserve(700);
    sa.reserve(700);
    sb.reserve(700);

    for (int gy = 0; gy < gh; ++gy) {
        const int cy = std::min(f.h - 1, gy * step);
        const int y0 = std::max(0, cy - rad);
        const int y1 = std::min(f.h - 1, cy + rad);
        for (int gx = 0; gx < gw; ++gx) {
            const int cx = std::min(f.w - 1, gx * step);
            const int x0 = std::max(0, cx - rad);
            const int x1 = std::min(f.w - 1, cx + rad);
            sl.clear();
            sa.clear();
            sb.clear();
            for (int y = y0; y <= y1; y += sstride) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
                for (int x = x0; x <= x1; x += sstride) {
                    const auto idx = off + static_cast<std::size_t>(x);
                    if (f.water[idx] == 0) {
                        sl.push_back(f.l[idx]);
                        sa.push_back(f.a[idx]);
                        sb.push_back(f.b[idx]);
                    }
                }
            }
            const auto gidx = static_cast<std::size_t>(gy) * static_cast<std::size_t>(gw) +
                              static_cast<std::size_t>(gx);
            if (sl.size() >= 12u) {
                nl[gidx] = fast_median_inplace(sl);
                na[gidx] = fast_median_inplace(sa);
                nb[gidx] = fast_median_inplace(sb);
            }
        }
    }

    const std::size_t n = static_cast<std::size_t>(f.w) * static_cast<std::size_t>(f.h);
    bg_l.resize(n);
    bg_a.resize(n);
    bg_b.resize(n);
    const float inv_step = 1.0f / static_cast<float>(step);

    for (int y = 0; y < f.h; ++y) {
        const float fy = static_cast<float>(y) * inv_step;
        const int gy0 = std::clamp(static_cast<int>(fy), 0, gh - 1);
        const int gy1 = std::min(gy0 + 1, gh - 1);
        const float wy = fy - static_cast<float>(gy0);
        const auto roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        const auto goff0 = static_cast<std::size_t>(gy0) * static_cast<std::size_t>(gw);
        const auto goff1 = static_cast<std::size_t>(gy1) * static_cast<std::size_t>(gw);

        for (int x = 0; x < f.w; ++x) {
            const float fx = static_cast<float>(x) * inv_step;
            const int gx0 = std::clamp(static_cast<int>(fx), 0, gw - 1);
            const int gx1 = std::min(gx0 + 1, gw - 1);
            const float wx = fx - static_cast<float>(gx0);
            const float w00 = (1.0f - wx) * (1.0f - wy);
            const float w10 = wx * (1.0f - wy);
            const float w01 = (1.0f - wx) * wy;
            const float w11 = wx * wy;
            const auto i00 = goff0 + static_cast<std::size_t>(gx0);
            const auto i10 = goff0 + static_cast<std::size_t>(gx1);
            const auto i01 = goff1 + static_cast<std::size_t>(gx0);
            const auto i11 = goff1 + static_cast<std::size_t>(gx1);
            const auto idx = roff + static_cast<std::size_t>(x);
            bg_l[idx] = w00 * nl[i00] + w10 * nl[i10] + w01 * nl[i01] + w11 * nl[i11];
            bg_a[idx] = w00 * na[i00] + w10 * na[i10] + w01 * na[i01] + w11 * na[i11];
            bg_b[idx] = w00 * nb[i00] + w10 * nb[i10] + w01 * nb[i01] + w11 * nb[i11];
        }
    }
}

std::vector<TrunkPeak> find_dark_trunk_peaks_in_band(const LabField& f,
                                                     const std::vector<float>& bg_l,
                                                     int x0,
                                                     int x1,
                                                     int y0,
                                                     int y1,
                                                     float ref_canopy_l,
                                                     double tile_px,
                                                     const ClassicalDetectorConfig& cfg) {
    std::vector<TrunkPeak> peaks;
    x0 = std::clamp(x0, 0, f.w - 1);
    x1 = std::clamp(x1, 0, f.w - 1);
    y0 = std::clamp(y0, 0, f.h - 1);
    y1 = std::clamp(y1, 0, f.h - 1);
    if (x1 <= x0 || y1 <= y0) {
        return peaks;
    }
    const int min_col_h = std::max(2, static_cast<int>(std::lround(tile_px * 0.12)));
    const double min_w = std::max(2.0, tile_px * 0.12);
    const double max_w = std::max(min_w + 1.0, tile_px * cfg.trunk_width_max_ratio);
    const float dark_thr_canopy = ref_canopy_l + static_cast<float>(cfg.trunk_dark_dl_thresh);

    const int bw = x1 - x0 + 1;
    std::vector<int> col_cnt(static_cast<std::size_t>(bw), 0);
    std::vector<double> col_ysum(static_cast<std::size_t>(bw), 0.0);

    for (int y = y0; y <= y1; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        for (int x = x0; x <= x1; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (f.water[idx] != 0) {
                continue;
            }
            const bool darker_than_canopy = f.l[idx] <= dark_thr_canopy;
            const bool darker_than_bg = f.l[idx] <= bg_l[idx] - 10.0f;
            if (darker_than_canopy && darker_than_bg && f.v_u8[idx] < 135) {
                const auto ci = static_cast<std::size_t>(x - x0);
                ++col_cnt[ci];
                col_ysum[ci] += static_cast<double>(y);
            }
        }
    }

    int x = 0;
    while (x < bw) {
        while (x < bw && col_cnt[static_cast<std::size_t>(x)] < min_col_h) {
            ++x;
        }
        if (x >= bw) {
            break;
        }
        const int r0 = x;
        int sum_cnt = 0;
        double sum_x = 0.0;
        double sum_y = 0.0;
        while (x < bw && col_cnt[static_cast<std::size_t>(x)] >= min_col_h) {
            const int c = col_cnt[static_cast<std::size_t>(x)];
            sum_cnt += c;
            sum_x += static_cast<double>(x0 + x) * static_cast<double>(c);
            sum_y += col_ysum[static_cast<std::size_t>(x)];
            ++x;
        }
        const double rw = static_cast<double>(x - r0);
        if (rw >= min_w && rw <= max_w && sum_cnt > 0) {
            peaks.push_back({sum_x / sum_cnt, sum_y / sum_cnt, rw, sum_cnt});
        }
    }
    return peaks;
}

std::vector<TrunkPeak> find_cluster_trunk_peaks(const LabField& f,
                                                const std::vector<float>& bg_l,
                                                const Rect& bbox,
                                                float canopy_med_l,
                                                double tile_px,
                                                const ClassicalDetectorConfig& cfg) {
    std::vector<TrunkPeak> all;
    const int ext_bottom = std::min(f.h - 1, bbox.bottom() + static_cast<int>(std::lround(tile_px * 0.55)));
    if (bbox.h > static_cast<int>(std::lround(tile_px * 1.55))) {
        const int band_step = std::max(8, static_cast<int>(std::lround(tile_px * 0.65)));
        const int band_h = std::max(6, static_cast<int>(std::lround(tile_px * 0.55)));
        for (int yb = bbox.y + band_step / 2; yb <= ext_bottom; yb += band_step) {
            auto bp = find_dark_trunk_peaks_in_band(f, bg_l, bbox.x, bbox.right() - 1,
                                                    yb, std::min(ext_bottom, yb + band_h),
                                                    canopy_med_l, tile_px, cfg);
            all.insert(all.end(), bp.begin(), bp.end());
        }
    }
    const int bot_y0 = std::max(bbox.y, bbox.bottom() - static_cast<int>(std::lround(tile_px * 0.28)));
    auto bottom_peaks = find_dark_trunk_peaks_in_band(f, bg_l, bbox.x, bbox.right() - 1,
                                                      bot_y0, ext_bottom,
                                                      canopy_med_l, tile_px, cfg);
    all.insert(all.end(), bottom_peaks.begin(), bottom_peaks.end());

    // 合并距离过近的重复树干峰，优先保留暗像素更多的峰。
    std::sort(all.begin(), all.end(), [](const TrunkPeak& a, const TrunkPeak& b) {
        return a.dark_count > b.dark_count;
    });
    const double merge_dist = tile_px * 0.62;
    std::vector<TrunkPeak> merged;
    for (const auto& p : all) {
        bool dup = false;
        for (const auto& q : merged) {
            if (std::hypot(p.x - q.x, p.y - q.y) < merge_dist) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            merged.push_back(p);
        }
    }
    return merged;
}

// 检测绿顶屋坡屋顶常见的长水平/垂直屋脊亮度突变线。
bool has_long_roof_ridge(const LabField& f, const Rect& bbox) {
    if (bbox.w < 12 || bbox.h < 12) {
        return false;
    }
    const int mx = std::max(2, bbox.w / 8);
    const int my = std::max(2, bbox.h / 8);
    const int x0 = bbox.x + mx;
    const int x1 = bbox.right() - 1 - mx;
    const int y0 = bbox.y + my;
    const int y1 = bbox.bottom() - 1 - my;
    if (x1 - x0 < 6 || y1 - y0 < 6) {
        return false;
    }

    int max_h_run = 0;
    for (int y = y0; y <= y1; ++y) {
        int cur = 0;
        for (int x = x0; x <= x1; ++x) {
            const float up = f.l[static_cast<std::size_t>(y - 1) * static_cast<std::size_t>(f.w) +
                                 static_cast<std::size_t>(x)];
            const float dn = f.l[static_cast<std::size_t>(y + 1) * static_cast<std::size_t>(f.w) +
                                 static_cast<std::size_t>(x)];
            if (std::abs(dn - up) >= 8.0f) {
                ++cur;
                max_h_run = std::max(max_h_run, cur);
            } else {
                cur = 0;
            }
        }
    }
    int max_v_run = 0;
    for (int x = x0; x <= x1; ++x) {
        int cur = 0;
        for (int y = y0; y <= y1; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
            const float lt = f.l[off + static_cast<std::size_t>(x - 1)];
            const float rt = f.l[off + static_cast<std::size_t>(x + 1)];
            if (std::abs(rt - lt) >= 8.0f) {
                ++cur;
                max_v_run = std::max(max_v_run, cur);
            } else {
                cur = 0;
            }
        }
    }
    const double h_ratio = static_cast<double>(max_h_run) / static_cast<double>(x1 - x0 + 1);
    const double v_ratio = static_cast<double>(max_v_run) / static_cast<double>(y1 - y0 + 1);
    return h_ratio >= 0.65 || v_ratio >= 0.65;
}

// 树冠内缩 ROI 相对中位色的 ΔE_LAB + DoG 离散果点计数（跨果实颜色兼容）。
int count_canopy_fruit_dots(const LabField& f,
                            const PixelComp& comp,
                            double tile_px,
                            const ClassicalDetectorConfig& cfg) {
    const Rect& b = comp.bbox;
    if (b.w < 8 || b.h < 8) {
        return 0;
    }
    const int ix = std::max(1, static_cast<int>(std::lround(b.w * 0.14)));
    const int iy = std::max(1, static_cast<int>(std::lround(b.h * 0.14)));
    const Rect inner{b.x + ix, b.y + iy, b.w - 2 * ix, b.h - 2 * iy};
    if (inner.w < 5 || inner.h < 5) {
        return 0;
    }

    const std::size_t in_n = static_cast<std::size_t>(inner.w) * static_cast<std::size_t>(inner.h);
    std::vector<std::uint8_t> in_canopy(in_n, 0);
    std::vector<float> ls, as, bs;
    ls.reserve(in_n);
    as.reserve(in_n);
    bs.reserve(in_n);

    for (const Point& p : comp.pixels) {
        if (p.x < inner.x || p.x >= inner.right() || p.y < inner.y || p.y >= inner.bottom()) {
            continue;
        }
        const auto lidx = static_cast<std::size_t>(p.y - inner.y) * static_cast<std::size_t>(inner.w) +
                          static_cast<std::size_t>(p.x - inner.x);
        const auto fidx = static_cast<std::size_t>(p.y) * static_cast<std::size_t>(f.w) +
                          static_cast<std::size_t>(p.x);
        in_canopy[lidx] = 1;
        ls.push_back(f.l[fidx]);
        as.push_back(f.a[fidx]);
        bs.push_back(f.b[fidx]);
    }
    if (ls.size() < 16u) {
        return 0;
    }

    const float med_l = fast_median_inplace(ls);
    const float med_a = fast_median_inplace(as);
    const float med_b = fast_median_inplace(bs);

    std::vector<float> de(in_n, 0.0f);
    for (int y = 0; y < inner.h; ++y) {
        const auto foff = static_cast<std::size_t>(inner.y + y) * static_cast<std::size_t>(f.w);
        const auto loff = static_cast<std::size_t>(y) * static_cast<std::size_t>(inner.w);
        for (int x = 0; x < inner.w; ++x) {
            const auto lidx = loff + static_cast<std::size_t>(x);
            if (in_canopy[lidx] == 0) {
                continue;
            }
            const auto fidx = foff + static_cast<std::size_t>(inner.x + x);
            const float dl = f.l[fidx] - med_l;
            const float da = f.a[fidx] - med_a;
            const float db = f.b[fidx] - med_b;
            de[lidx] = std::sqrt(dl * dl + da * da + db * db);
        }
    }

    const double s1 = std::clamp(tile_px * 0.03, 0.5, 1.6);
    const double s2 = s1 * 2.6;
    const auto g1 = gaussian_blur_1d_sep(de, inner.w, inner.h, s1);
    const auto g2 = gaussian_blur_1d_sep(de, inner.w, inner.h, s2);

    Image dot_mask(inner.w, inner.h, PixelFormat::Gray8, 0);
    const float de_thr = static_cast<float>(cfg.fruit_delta_e_thresh);
    const float dog_thr = de_thr * 0.12f;
    for (int y = 0; y < inner.h; ++y) {
        std::uint8_t* dr = dot_mask.row(y);
        const auto loff = static_cast<std::size_t>(y) * static_cast<std::size_t>(inner.w);
        for (int x = 0; x < inner.w; ++x) {
            const auto lidx = loff + static_cast<std::size_t>(x);
            if (in_canopy[lidx] != 0 && de[lidx] >= de_thr && (g1[lidx] - g2[lidx]) >= dog_thr) {
                dr[x] = 255;
            }
        }
    }

    const auto stats = connected_components(dot_mask.view());
    const int max_dot_area = std::max(6, static_cast<int>(std::lround(static_cast<double>(ls.size()) * 0.22)));
    int dots = 0;
    for (const auto& st : stats) {
        if (st.area >= 2 && st.area <= max_dot_area) {
            const double ar = static_cast<double>(std::max(st.w, st.h)) /
                              static_cast<double>(std::max(1, std::min(st.w, st.h)));
            if (ar <= 3.2) {
                ++dots;
            }
        }
    }
    return dots;
}

int parse_numeric_suffix(std::string_view id) {
    const auto pos = id.rfind('_');
    if (pos == std::string_view::npos || pos + 1 >= id.size()) {
        return 0;
    }
    int val = 0;
    for (std::size_t i = pos + 1; i < id.size(); ++i) {
        const char c = id[i];
        if (c < '0' || c > '9') {
            return 0;
        }
        val = val * 10 + (c - '0');
        if (val > 999999) {
            break;
        }
    }
    return val;
}

} // namespace

Result<VoxelDetectionResult> ClassicalVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                                  const IslandMeta& meta) const {
    if (pano_bgr.empty()) {
        return Result<VoxelDetectionResult>::failure("ClassicalVoxelObjectDetector: 全景图为空");
    }
    Image bgr_owned;
    ImageView view = pano_bgr;
    if (pano_bgr.channels() != 3) {
        bgr_owned = to_bgr24(pano_bgr);
        view = bgr_owned.view();
    }

    const double tile_px = (meta.tile_size_px > 4.0) ? meta.tile_size_px : 32.0;
    const double a_tile = tile_px * tile_px;
    const int w = view.width();
    const int h = view.height();

    const LabField f = compute_lab_hsv(view);
    std::vector<float> bg_l, bg_a, bg_b;
    estimate_local_ground_lab(f, tile_px * cfg_.ground_block_tiles, bg_l, bg_a, bg_b);

    // 1. 构建基础地形栅格（平地 / 木桥 / 窄河 / 深水 / 1层矮崖 / 陡崖）。
    VoxelDetectionResult res{};
    const int gw = (meta.grid_w > 0) ? meta.grid_w : std::max(1, static_cast<int>(std::ceil(w / tile_px)));
    const int gh = (meta.grid_h > 0) ? meta.grid_h : std::max(1, static_cast<int>(std::ceil(h / tile_px)));
    res.grid.width = gw;
    res.grid.height = gh;
    res.grid.tile_size_px = tile_px;
    res.grid.cells.assign(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh),
                          static_cast<std::uint8_t>(GridCellKind::Walkable));

    std::vector<std::uint8_t> raw_water(res.grid.cells.size(), 0);
    std::vector<std::uint8_t> raw_cliff(res.grid.cells.size(), 0);

    for (int gy = 0; gy < gh; ++gy) {
        const int py0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_y + gy * tile_px)), 0, h);
        const int py1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_y + (gy + 1) * tile_px)), 0, h);
        for (int gx = 0; gx < gw; ++gx) {
            const int px0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_x + gx * tile_px)), 0, w);
            const int px1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_x + (gx + 1) * tile_px)), 0, w);
            int total = 0, cnt_water = 0, cnt_bridge = 0, cnt_cliff = 0;
            for (int y = py0; y < py1; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = px0; x < px1; ++x) {
                    const auto idx = off + static_cast<std::size_t>(x);
                    ++total;
                    if (f.water[idx] != 0) {
                        ++cnt_water;
                    } else if (f.bridge[idx] != 0) {
                        ++cnt_bridge;
                    } else if (f.s_u8[idx] < 42 && (f.l[idx] - bg_l[idx]) < -14.0f) {
                        ++cnt_cliff;
                    }
                }
            }
            if (total == 0) {
                continue;
            }
            const auto gidx = static_cast<std::size_t>(gy) * static_cast<std::size_t>(gw) +
                              static_cast<std::size_t>(gx);
            const double inv_t = 1.0 / static_cast<double>(total);
            if (cnt_bridge * inv_t >= 0.35 && (cnt_water * inv_t >= 0.05 || cnt_bridge * inv_t >= 0.55)) {
                res.grid.cells[gidx] = static_cast<std::uint8_t>(GridCellKind::Bridge);
            } else if (cnt_water * inv_t >= 0.50) {
                raw_water[gidx] = 1;
            } else if (cnt_cliff * inv_t >= 0.45) {
                raw_cliff[gidx] = 1;
            }
        }
    }

    // 根据局部最小跨度区分可跳窄河与深海/宽河，根据垂直暗带高度区分 1 层矮悬崖与陡崖。
    for (int gy = 0; gy < gh; ++gy) {
        for (int gx = 0; gx < gw; ++gx) {
            const auto gidx = static_cast<std::size_t>(gy) * static_cast<std::size_t>(gw) +
                              static_cast<std::size_t>(gx);
            if (raw_water[gidx] != 0) {
                int hx = 1;
                for (int x = gx - 1; x >= 0 && raw_water[static_cast<std::size_t>(gy) * gw + x]; --x) ++hx;
                for (int x = gx + 1; x < gw && raw_water[static_cast<std::size_t>(gy) * gw + x]; ++x) ++hx;
                int vy = 1;
                for (int y = gy - 1; y >= 0 && raw_water[static_cast<std::size_t>(y) * gw + gx]; --y) ++vy;
                for (int y = gy + 1; y < gh && raw_water[static_cast<std::size_t>(y) * gw + gx]; ++y) ++vy;
                const int min_span = std::min(hx, vy);
                const bool jumpable = static_cast<double>(min_span) <= cfg_.max_jump_river_tiles + 1e-6;
                res.grid.set(gx, gy, jumpable ? GridCellKind::NarrowRiver : GridCellKind::WaterDeep);
            } else if (raw_cliff[gidx] != 0) {
                int vy = 1;
                for (int y = gy - 1; y >= 0 && raw_cliff[static_cast<std::size_t>(y) * gw + gx]; --y) ++vy;
                for (int y = gy + 1; y < gh && raw_cliff[static_cast<std::size_t>(y) * gw + gx]; ++y) ++vy;
                const bool cliff1 = static_cast<double>(vy) <= cfg_.max_cliff1_height_tiles + 1e-6;
                res.grid.set(gx, gy, cliff1 ? GridCellKind::Cliff1 : GridCellKind::CliffHigh);
            }
        }
    }

    // 2. 前景树冠/建筑候选掩膜（剔除水域、低饱和灰色悬崖与深暗细树干，避免树干粘连相邻树冠）。
    Image fg_mask(w, h, PixelFormat::Gray8, 0);
    const float de_thr = static_cast<float>(cfg_.fg_delta_e_thresh);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* mr = fg_mask.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (f.water[idx] != 0) {
                continue;
            }
            const float dl = f.l[idx] - bg_l[idx];
            const float da = f.a[idx] - bg_a[idx];
            const float db = f.b[idx] - bg_b[idx];
            // 排除灰色悬崖与低亮度细暗树干（保留树冠及果点）。
            if (f.s_u8[idx] < 42 && dl < -14.0f) {
                continue;
            }
            if (f.v_u8[idx] < 95 && dl < -18.0f && f.h_u8[idx] >= 5 && f.h_u8[idx] <= 32) {
                continue;
            }
            const float de = std::sqrt(dl * dl + da * da + db * db);
            if (de >= de_thr) {
                mr[x] = 255;
            }
        }
    }

    // 若像素被标为木桥且横跨水格，避免把木桥误检为树/建筑。
    for (int gy = 0; gy < gh; ++gy) {
        for (int gx = 0; gx < gw; ++gx) {
            if (res.grid.get(gx, gy) != GridCellKind::Bridge) {
                continue;
            }
            const int py0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_y + gy * tile_px)), 0, h);
            const int py1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_y + (gy + 1) * tile_px)), 0, h);
            const int px0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_x + gx * tile_px)), 0, w);
            const int px1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_x + (gx + 1) * tile_px)), 0, w);
            for (int y = py0; y < py1; ++y) {
                std::uint8_t* mr = fg_mask.row(y);
                for (int x = px0; x < px1; ++x) {
                    mr[x] = 0;
                }
            }
        }
    }

    const auto raw_comps = extract_components_with_pixels(fg_mask.view());
    int tree_seq = 1;
    int bldg_seq = 1;

    auto emit_building = [&](const PixelComp& comp, double conf) {
        MapObject obj{};
        obj.id = format_id("bldg", bldg_seq++);
        obj.species = "building";
        obj.has_fruit_now = false;
        const double cx = comp.bbox.x + comp.bbox.w * 0.5;
        const double cy = comp.bbox.y + comp.bbox.h * 0.5;
        const Vec2d txy = meta.px_to_tile(cx, cy);
        obj.x = txy.x;
        obj.y = txy.y;
        obj.trunk_x = txy.x;
        obj.trunk_y = txy.y;
        obj.approach_x = txy.x;
        obj.approach_y = txy.y;
        obj.confidence = conf;
        obj.detector = name();
        obj.bbox_px = comp.bbox;
        res.objects.push_back(std::move(obj));

        const Vec2d t0 = meta.px_to_tile(comp.bbox.x, comp.bbox.y);
        const Vec2d t1 = meta.px_to_tile(comp.bbox.right() - 1, comp.bbox.bottom() - 1);
        const int gx0 = std::clamp(static_cast<int>(std::floor(t0.x)), 0, gw - 1);
        const int gy0 = std::clamp(static_cast<int>(std::floor(t0.y)), 0, gh - 1);
        const int gx1 = std::clamp(static_cast<int>(std::floor(t1.x)), 0, gw - 1);
        const int gy1 = std::clamp(static_cast<int>(std::floor(t1.y)), 0, gh - 1);
        for (int gy = gy0; gy <= gy1; ++gy) {
            for (int gx = gx0; gx <= gx1; ++gx) {
                res.grid.set(gx, gy, GridCellKind::Building);
            }
        }
    };

    auto emit_single_canopy = [&](const PixelComp& comp, const TrunkPeak* forced_trunk) {
        const double area = static_cast<double>(comp.pixels.size());
        if (area < cfg_.min_canopy_area_ratio * a_tile) {
            return;
        }
        std::vector<float> ls;
        ls.reserve(comp.pixels.size());
        for (const Point& p : comp.pixels) {
            ls.push_back(f.l[static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
                             static_cast<std::size_t>(p.x)]);
        }
        const float med_l = fast_median_inplace(ls);
        const double cx = comp.bbox.x + comp.bbox.w * 0.5;
        const double cy = comp.bbox.y + comp.bbox.h * 0.5;

        bool has_centered_trunk = false;
        double trunk_px_x = cx;
        double trunk_px_y = comp.bbox.bottom() + tile_px * 0.15;

        if (forced_trunk != nullptr) {
            has_centered_trunk = true;
            trunk_px_x = forced_trunk->x;
            trunk_px_y = forced_trunk->y;
        } else {
            const int by0 = std::max(comp.bbox.y, comp.bbox.bottom() - static_cast<int>(std::lround(tile_px * 0.25)));
            const int by1 = std::min(h - 1, comp.bbox.bottom() + static_cast<int>(std::lround(tile_px * 0.55)));
            const auto tpeaks = find_dark_trunk_peaks_in_band(f, bg_l, comp.bbox.x, comp.bbox.right() - 1,
                                                              by0, by1, med_l, tile_px, cfg_);
            double best_dx = 1e18;
            for (const auto& tp : tpeaks) {
                const double w_ratio = tp.width / static_cast<double>(std::max(1, comp.bbox.w));
                const double dx = std::abs(tp.x - cx);
                if (w_ratio >= cfg_.trunk_width_min_ratio * 0.65 &&
                    w_ratio <= cfg_.trunk_width_max_ratio &&
                    dx <= comp.bbox.w * 0.36 && dx < best_dx) {
                    best_dx = dx;
                    has_centered_trunk = true;
                    trunk_px_x = tp.x;
                    trunk_px_y = tp.y;
                }
            }
        }

        const double ar = static_cast<double>(std::max(comp.bbox.w, comp.bbox.h)) /
                          static_cast<double>(std::max(1, std::min(comp.bbox.w, comp.bbox.h)));
        const double solidity = area / static_cast<double>(std::max(1, comp.bbox.area()));
        const bool ridge = has_long_roof_ridge(f, comp.bbox);

        if (!has_centered_trunk &&
            (area > cfg_.max_single_canopy_ratio * a_tile ||
             (ar > 1.75 && ridge) ||
             (area > 1.45 * a_tile && ridge))) {
            emit_building(comp, 0.85);
            return;
        }
        if (!has_centered_trunk && (solidity < 0.48 || ar > 1.95)) {
            return;
        }

        const int dots = count_canopy_fruit_dots(f, comp, tile_px, cfg_);
        const bool is_fruit = dots >= cfg_.min_fruit_dots;

        MapObject obj{};
        obj.id = format_id("tree", tree_seq++);
        obj.species = is_fruit ? "fruit" : "plain";
        obj.has_fruit_now = is_fruit;
        const Vec2d t_center = meta.px_to_tile(cx, cy);
        const Vec2d t_trunk = meta.px_to_tile(trunk_px_x, trunk_px_y);
        obj.x = t_center.x;
        obj.y = t_center.y;
        obj.trunk_x = t_trunk.x;
        obj.trunk_y = t_trunk.y;
        obj.approach_x = t_trunk.x;
        obj.approach_y = std::min(static_cast<double>(gh) - 0.5, t_trunk.y + 1.0);
        obj.face_yaw_deg = 0.0;
        obj.dot_count = dots;
        obj.confidence = std::clamp((has_centered_trunk ? 0.78 : 0.58) +
                                        (is_fruit ? 0.12 : 0.05) * std::min(dots, 3) / 3.0,
                                    0.1, 0.99);
        obj.detector = name();
        obj.bbox_px = comp.bbox;
        res.objects.push_back(std::move(obj));

        const int tgx = std::clamp(static_cast<int>(std::floor(t_trunk.x)), 0, gw - 1);
        const int tgy = std::clamp(static_cast<int>(std::floor(t_trunk.y)), 0, gh - 1);
        if (res.grid.get(tgx, tgy) == GridCellKind::Walkable) {
            res.grid.set(tgx, tgy, GridCellKind::Trunk);
        }
    };

    for (const auto& comp : raw_comps) {
        const double area = static_cast<double>(comp.pixels.size());
        if (area < cfg_.min_canopy_area_ratio * a_tile) {
            continue;
        }
        if (area <= cfg_.max_single_canopy_ratio * a_tile) {
            emit_single_canopy(comp, nullptr);
            continue;
        }

        // > 1.85 * A_tile：尝试基于细暗树干距离峰切分双排/簇状树；切分失败则归为建筑障碍。
        std::vector<float> ls;
        ls.reserve(comp.pixels.size());
        for (const Point& p : comp.pixels) {
            ls.push_back(f.l[static_cast<std::size_t>(p.y) * static_cast<std::size_t>(w) +
                             static_cast<std::size_t>(p.x)]);
        }
        const float med_l = fast_median_inplace(ls);
        const auto peaks = find_cluster_trunk_peaks(f, bg_l, comp.bbox, med_l, tile_px, cfg_);

        if (peaks.size() >= 2u) {
            std::vector<PixelComp> subs(peaks.size());
            std::vector<int> minx(peaks.size(), w), maxx(peaks.size(), -1);
            std::vector<int> miny(peaks.size(), h), maxy(peaks.size(), -1);

            for (const Point& p : comp.pixels) {
                std::size_t best_k = 0;
                double best_d2 = 1e18;
                for (std::size_t k = 0; k < peaks.size(); ++k) {
                    const double dx = p.x - peaks[k].x;
                    const double dy = p.y - (peaks[k].y - tile_px * 0.48);
                    const double d2 = dx * dx + dy * dy;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        best_k = k;
                    }
                }
                subs[best_k].pixels.push_back(p);
                minx[best_k] = std::min(minx[best_k], p.x);
                maxx[best_k] = std::max(maxx[best_k], p.x);
                miny[best_k] = std::min(miny[best_k], p.y);
                maxy[best_k] = std::max(maxy[best_k], p.y);
            }
            int valid_trees = 0;
            for (std::size_t k = 0; k < peaks.size(); ++k) {
                if (subs[k].pixels.empty()) {
                    continue;
                }
                subs[k].bbox = {minx[k], miny[k], maxx[k] - minx[k] + 1, maxy[k] - miny[k] + 1};
                const double sa = static_cast<double>(subs[k].pixels.size());
                if (sa >= cfg_.min_canopy_area_ratio * a_tile &&
                    sa <= cfg_.max_single_canopy_ratio * a_tile * 1.15) {
                    emit_single_canopy(subs[k], &peaks[k]);
                    ++valid_trees;
                }
            }
            if (valid_trees >= 2) {
                continue;
            }
        }

        emit_building(comp, has_long_roof_ridge(f, comp.bbox) ? 0.92 : 0.80);
    }

    return Result<VoxelDetectionResult>::success(std::move(res));
}

Result<VoxelDetectionResult> OnnxVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                             const IslandMeta& meta) const {
    if (!cb_) {
        return Result<VoxelDetectionResult>::failure(
            "OnnxVoxelObjectDetector: 未注入 ONNX 推理回调（Phase 2 占位后端）");
    }
    if (pano_bgr.empty()) {
        return Result<VoxelDetectionResult>::failure("OnnxVoxelObjectDetector: 输入全景图为空");
    }
    auto raw = cb_(pano_bgr, meta);
    if (!raw.ok()) {
        return Result<VoxelDetectionResult>::failure(raw.error);
    }

    const bool has_mask_payload =
        !raw.value.semantic_mask.empty() || raw.value.mask_w != 0 || raw.value.mask_h != 0;
    if (has_mask_payload) {
        if (raw.value.mask_w <= 0 || raw.value.mask_h <= 0 ||
            raw.value.semantic_mask.size() !=
                static_cast<std::size_t>(raw.value.mask_w) *
                    static_cast<std::size_t>(raw.value.mask_h)) {
            return Result<VoxelDetectionResult>::failure(
                "OnnxVoxelObjectDetector: semantic_mask 尺寸与 mask_w*mask_h 不匹配");
        }
    }

    const double tile_px = (meta.tile_size_px > 4.0) ? meta.tile_size_px : 32.0;
    VoxelDetectionResult out{};
    const int gw = (raw.value.mask_w > 0)
                       ? raw.value.mask_w
                       : ((meta.grid_w > 0) ? meta.grid_w
                                            : std::max(1, static_cast<int>(std::ceil(pano_bgr.width() / tile_px))));
    const int gh = (raw.value.mask_h > 0)
                       ? raw.value.mask_h
                       : ((meta.grid_h > 0) ? meta.grid_h
                                            : std::max(1, static_cast<int>(std::ceil(pano_bgr.height() / tile_px))));
    out.grid.width = gw;
    out.grid.height = gh;
    out.grid.tile_size_px = tile_px;
    out.grid.cells.assign(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh),
                          static_cast<std::uint8_t>(GridCellKind::Walkable));

    if (raw.value.mask_w == gw && raw.value.mask_h == gh &&
        raw.value.semantic_mask.size() == out.grid.cells.size()) {
        for (std::size_t i = 0; i < out.grid.cells.size(); ++i) {
            const auto cls = static_cast<VoxelSemanticClass>(raw.value.semantic_mask[i]);
            GridCellKind kind = GridCellKind::Walkable;
            switch (cls) {
            case VoxelSemanticClass::Walkable: kind = GridCellKind::Walkable; break;
            case VoxelSemanticClass::Bridge: kind = GridCellKind::Bridge; break;
            case VoxelSemanticClass::Cliff1: kind = GridCellKind::Cliff1; break;
            case VoxelSemanticClass::CliffHigh: kind = GridCellKind::CliffHigh; break;
            case VoxelSemanticClass::Water: kind = GridCellKind::WaterDeep; break;
            case VoxelSemanticClass::Building: kind = GridCellKind::Building; break;
            case VoxelSemanticClass::TreePlain:
            case VoxelSemanticClass::TreeFruit: kind = GridCellKind::Trunk; break;
            default: kind = GridCellKind::Blocked; break;
            }
            out.grid.cells[i] = static_cast<std::uint8_t>(kind);
        }
    }

    int tree_seq = 1;
    int bldg_seq = 1;
    for (const auto& box : raw.value.boxes) {
        if (box.cls != VoxelSemanticClass::TreePlain &&
            box.cls != VoxelSemanticClass::TreeFruit &&
            box.cls != VoxelSemanticClass::Building) {
            continue;
        }
        MapObject obj{};
        const bool is_bldg = (box.cls == VoxelSemanticClass::Building);
        const bool is_fruit = (box.cls == VoxelSemanticClass::TreeFruit);
        obj.id = is_bldg ? format_id("bldg", bldg_seq++) : format_id("tree", tree_seq++);
        obj.species = is_bldg ? "building" : (is_fruit ? "fruit" : "plain");
        obj.has_fruit_now = is_fruit;
        const Vec2d t = meta.px_to_tile(box.x_px + box.w_px * 0.5, box.y_px + box.h_px * 0.5);
        obj.x = t.x;
        obj.y = t.y;
        obj.trunk_x = t.x;
        obj.trunk_y = t.y;
        obj.approach_x = t.x;
        obj.approach_y = is_bldg ? t.y : std::min(static_cast<double>(gh) - 0.5, t.y + 1.0);
        obj.confidence = box.confidence;
        obj.detector = name();
        obj.bbox_px = {static_cast<int>(std::lround(box.x_px)),
                       static_cast<int>(std::lround(box.y_px)),
                       static_cast<int>(std::lround(box.w_px)),
                       static_cast<int>(std::lround(box.h_px))};
        out.objects.push_back(std::move(obj));
    }

    return Result<VoxelDetectionResult>::success(std::move(out));
}

FallbackVoxelObjectDetector::FallbackVoxelObjectDetector(
    std::unique_ptr<OnnxVoxelObjectDetector> primary,
    ClassicalDetectorConfig fallback_cfg)
    : primary_(std::move(primary)), fallback_(fallback_cfg) {}

FallbackVoxelObjectDetector::FallbackVoxelObjectDetector(
    FallbackVoxelObjectDetector&& other) noexcept
    : primary_(std::move(other.primary_)),
      fallback_(other.fallback_),
      used_onnx_(other.used_onnx_.load(std::memory_order_relaxed)),
      onnx_hit_count_(other.onnx_hit_count_.load(std::memory_order_relaxed)),
      fallback_count_(other.fallback_count_.load(std::memory_order_relaxed)) {}

FallbackVoxelObjectDetector& FallbackVoxelObjectDetector::operator=(
    FallbackVoxelObjectDetector&& other) noexcept {
    if (this != &other) {
        primary_ = std::move(other.primary_);
        fallback_ = other.fallback_;
        used_onnx_.store(other.used_onnx_.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
        onnx_hit_count_.store(other.onnx_hit_count_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
        fallback_count_.store(other.fallback_count_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
    }
    return *this;
}

std::string FallbackVoxelObjectDetector::name() const {
    return has_primary_onnx() ? "onnx_voxel_v2+classical_fallback" : fallback_.name();
}

Result<VoxelDetectionResult> FallbackVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                                 const IslandMeta& meta) const {
    if (primary_ != nullptr && primary_->is_ready()) {
        try {
            auto res = primary_->detect(pano_bgr, meta);
            if (res.ok()) {
                const auto& g = res.value.grid;
                const bool grid_ok =
                    g.width > 0 && g.height > 0 &&
                    g.cells.size() ==
                        static_cast<std::size_t>(g.width) * static_cast<std::size_t>(g.height);
                const bool has_non_walkable =
                    grid_ok &&
                    std::any_of(g.cells.begin(), g.cells.end(), [](std::uint8_t c) {
                        return c != static_cast<std::uint8_t>(GridCellKind::Walkable);
                    });
                if (grid_ok && (!res.value.objects.empty() || has_non_walkable)) {
                    used_onnx_.store(true, std::memory_order_relaxed);
                    onnx_hit_count_.fetch_add(1, std::memory_order_relaxed);
                    return res;
                }
            }
        } catch (...) {
            // 主 ONNX 回调抛异常时透明回退经典几何检测，避免中断岛图构建。
        }
    }
    used_onnx_.store(false, std::memory_order_relaxed);
    fallback_count_.fetch_add(1, std::memory_order_relaxed);
    return fallback_.detect(pano_bgr, meta);
}

FallbackVoxelObjectDetector make_voxel_object_detector(
    const std::filesystem::path& model_path,
    OnnxVoxelObjectDetector::InferenceCallback cb,
    ClassicalDetectorConfig fallback_cfg) {
    if (!model_path.empty() && static_cast<bool>(cb)) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(model_path, ec) && !ec) {
            const auto sz = std::filesystem::file_size(model_path, ec);
            if (!ec && sz > 0) {
                return FallbackVoxelObjectDetector(
                    std::make_unique<OnnxVoxelObjectDetector>(std::move(cb)), fallback_cfg);
            }
        }
    }
    return FallbackVoxelObjectDetector(nullptr, fallback_cfg);
}

std::vector<MapObject> merge_incremental_objects(const std::vector<MapObject>& prev_objects,
                                                 const std::vector<MapObject>& fresh_objects,
                                                 Vec2d shift_tiles,
                                                 double fruit_match_radius_tiles) {
    const double tree_r = std::max(0.05, fruit_match_radius_tiles);
    const double bldg_r = std::max(0.90, tree_r * 2.0);

    std::vector<MapObject> shifted_fresh = fresh_objects;
    for (auto& f : shifted_fresh) {
        f.x += shift_tiles.x;
        f.y += shift_tiles.y;
        f.trunk_x += shift_tiles.x;
        f.trunk_y += shift_tiles.y;
        f.approach_x += shift_tiles.x;
        f.approach_y += shift_tiles.y;
    }

    auto is_tree = [](const MapObject& o) {
        return o.species == "fruit" || o.species == "plain";
    };

    struct PairCand {
        double dist;
        std::size_t pi;
        std::size_t fi;
    };
    std::vector<PairCand> cands;
    for (std::size_t pi = 0; pi < prev_objects.size(); ++pi) {
        const auto& p = prev_objects[pi];
        const bool pt = is_tree(p);
        for (std::size_t fi = 0; fi < shifted_fresh.size(); ++fi) {
            const auto& f = shifted_fresh[fi];
            if (f.removed) {
                continue;
            }
            const bool ft = is_tree(f);
            if (pt != ft && p.species != f.species) {
                continue;
            }
            const double d = std::hypot(f.x - p.x, f.y - p.y);
            const double max_r = pt ? tree_r : bldg_r;
            if (d <= max_r + 1e-9) {
                cands.push_back({d, pi, fi});
            }
        }
    }

    std::sort(cands.begin(), cands.end(), [](const PairCand& a, const PairCand& b) {
        return a.dist < b.dist;
    });

    std::vector<bool> prev_matched(prev_objects.size(), false);
    std::vector<bool> fresh_matched(shifted_fresh.size(), false);
    std::vector<MapObject> merged;
    merged.reserve(prev_objects.size() + shifted_fresh.size());

    std::set<std::string> used_ids;
    int max_tree_num = 0;
    int max_bldg_num = 0;
    for (const auto& p : prev_objects) {
        used_ids.insert(p.id);
        if (p.id.rfind("tree_", 0) == 0) {
            max_tree_num = std::max(max_tree_num, parse_numeric_suffix(p.id));
        } else if (p.id.rfind("bldg_", 0) == 0) {
            max_bldg_num = std::max(max_bldg_num, parse_numeric_suffix(p.id));
        }
    }

    std::vector<int> prev_to_fresh(prev_objects.size(), -1);
    for (const auto& c : cands) {
        if (prev_matched[c.pi] || fresh_matched[c.fi]) {
            continue;
        }
        prev_matched[c.pi] = true;
        fresh_matched[c.fi] = true;
        prev_to_fresh[c.pi] = static_cast<int>(c.fi);
    }

    for (std::size_t pi = 0; pi < prev_objects.size(); ++pi) {
        const auto& p = prev_objects[pi];
        if (prev_to_fresh[pi] < 0) {
            MapObject gone = p;
            gone.removed = true;
            gone.has_fruit_now = false;
            merged.push_back(std::move(gone));
            continue;
        }
        MapObject updated = shifted_fresh[static_cast<std::size_t>(prev_to_fresh[pi])];
        updated.id = p.id;
        updated.removed = false;

        // 摇光果树防退化规则：已知 fruit 树在 <= 0.45 格内新检测呈 plain（果已摇落），
        // 必须保留 species = "fruit" 且置 has_fruit_now = false，防止「只砍普通树」误砍。
        if (p.species == "fruit" && updated.species == "plain") {
            updated.species = "fruit";
            updated.has_fruit_now = false;
            updated.confidence = std::max(updated.confidence, p.confidence * 0.95);
        } else if (updated.species == "fruit") {
            updated.has_fruit_now = true;
        }
        merged.push_back(std::move(updated));
    }

    for (std::size_t fi = 0; fi < shifted_fresh.size(); ++fi) {
        if (fresh_matched[fi] || shifted_fresh[fi].removed) {
            continue;
        }
        MapObject added = shifted_fresh[fi];
        if (added.id.empty() || used_ids.count(added.id) > 0) {
            const bool is_b = (added.species == "building");
            do {
                added.id = is_b ? format_id("bldg", ++max_bldg_num)
                                : format_id("tree", ++max_tree_num);
            } while (used_ids.count(added.id) > 0);
        }
        used_ids.insert(added.id);
        merged.push_back(std::move(added));
    }

    return merged;
}

} // namespace petit::nav
