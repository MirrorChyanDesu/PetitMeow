#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <queue>
#include <vector>

#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit::water_detail {

inline constexpr int kWorkW = 320;
inline constexpr int kWorkH = 180;
// 1280*720 / (320*180) = 16.0
inline constexpr double kAreaTo720 = 16.0;

inline int area_from_720(int area_720) {
    return std::max(4, static_cast<int>(std::lround(static_cast<double>(area_720) / kAreaTo720)));
}

inline int ksize_from_720(int k720) {
    const int k = std::max(1, static_cast<int>(std::lround(static_cast<double>(k720) / 4.0)));
    return (k % 2 == 0) ? (k + 1) : k;
}

inline Image downsample_work(const ImageView& frame_bgr) {
    const Image bgr = to_bgr24(frame_bgr);
    if (bgr.empty()) return {};
    if (bgr.width() == kWorkW && bgr.height() == kWorkH) {
        return bgr;
    }
    return resize(bgr.view(), kWorkW, kWorkH, InterpMode::Area);
}

inline bool component_touches_border(const ComponentStat& c, int w, int h, int margin = 2) {
    return c.x <= margin || c.y <= margin || (c.x + c.w) >= (w - margin) || (c.y + c.h) >= (h - margin);
}

template <typename Pred>
inline Image filter_components_custom(const ImageView& mask, Pred&& pred) {
    if (mask.empty() || mask.channels() != 1) return {};
    const int w = mask.width();
    const int h = mask.height();
    Image out(w, h, 1, 0);
    std::vector<std::uint8_t> vis(static_cast<std::size_t>(w * h), 0);
    std::vector<int> pts;
    std::queue<int> q;
    constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int s = y * w + x;
            if (vis[static_cast<std::size_t>(s)] != 0 || mask.row(y)[x] == 0) continue;
            pts.clear();
            int x0 = x, x1 = x, y0 = y, y1 = y;
            vis[static_cast<std::size_t>(s)] = 1;
            q.push(s);
            while (!q.empty()) {
                const int idx = q.front();
                q.pop();
                pts.push_back(idx);
                const int cx = idx % w;
                const int cy = idx / w;
                x0 = std::min(x0, cx);
                x1 = std::max(x1, cx);
                y0 = std::min(y0, cy);
                y1 = std::max(y1, cy);
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                    const int nidx = ny * w + nx;
                    if (vis[static_cast<std::size_t>(nidx)] == 0 && mask.row(ny)[nx] != 0) {
                        vis[static_cast<std::size_t>(nidx)] = 1;
                        q.push(nidx);
                    }
                }
            }
            ComponentStat st{x0, y0, x1 - x0 + 1, y1 - y0 + 1, static_cast<int>(pts.size())};
            if (pred(st, pts)) {
                for (int idx : pts) {
                    out.row(idx / w)[idx % w] = 255;
                }
            }
        }
    }
    return out;
}

inline Image or_binary(const ImageView& a, const ImageView& b) {
    if (a.empty()) return Image::from_view(b);
    if (b.empty()) return Image::from_view(a);
    const int w = std::min(a.width(), b.width());
    const int h = std::min(a.height(), b.height());
    Image out(w, h, 1, 0);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* ra = a.row(y);
        const std::uint8_t* rb = b.row(y);
        std::uint8_t* ro = out.row(y);
        for (int x = 0; x < w; ++x) {
            ro[x] = (ra[x] != 0 || rb[x] != 0) ? 255 : 0;
        }
    }
    return out;
}

inline void compute_mask_color_stats(const ImageView& small_bgr,
                                     const ImageView& small_hsv,
                                     const ImageView& mask,
                                     double& med_v,
                                     double& med_r_over_b,
                                     double* out_med_h = nullptr,
                                     double* out_med_s = nullptr,
                                     double* out_med_bg = nullptr) {
    std::vector<double> vs, rbs, hs, ss, bgs;
    const int w = small_bgr.width();
    const int h = small_bgr.height();
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* mr = mask.row(y);
        const std::uint8_t* br = small_bgr.row(y);
        const std::uint8_t* hr = small_hsv.row(y);
        for (int x = 0; x < w; ++x) {
            if (mr[x] == 0) continue;
            const double b = br[x * 3 + 0];
            const double g = br[x * 3 + 1];
            const double r = br[x * 3 + 2];
            vs.push_back(hr[x * 3 + 2]);
            rbs.push_back(r / std::max(b, 1.0));
            if (out_med_h) hs.push_back(hr[x * 3 + 0]);
            if (out_med_s) ss.push_back(hr[x * 3 + 1]);
            if (out_med_bg) bgs.push_back(b - g);
        }
    }
    med_v = median(std::move(vs));
    med_r_over_b = median(std::move(rbs));
    if (out_med_h) *out_med_h = median(std::move(hs));
    if (out_med_s) *out_med_s = median(std::move(ss));
    if (out_med_bg) *out_med_bg = median(std::move(bgs));
}

inline double mask_v_std(const ImageView& small_hsv, const std::vector<int>& pts, int w) {
    if (pts.empty()) return 0.0;
    double sum = 0.0;
    double sum_sq = 0.0;
    for (int idx : pts) {
        const double v = small_hsv.row(idx / w)[(idx % w) * 3 + 2];
        sum += v;
        sum_sq += v * v;
    }
    const double inv = 1.0 / static_cast<double>(pts.size());
    const double mean = sum * inv;
    return std::sqrt(std::max(0.0, sum_sq * inv - mean * mean));
}

inline Image clean_water_mask(const ImageView& raw, int open_720, int min_area_720, int close_720, int max_hole_720) {
    Image m = (open_720 > 1) ? morph_open_binary(raw, ksize_from_720(open_720)) : Image::from_view(raw);
    m = filter_components_by_area(m.view(), area_from_720(min_area_720));
    if (close_720 > 1) {
        m = morph_close_binary(m.view(), ksize_from_720(close_720));
    }
    if (max_hole_720 > 0) {
        m = fill_small_holes_binary(m.view(), area_from_720(max_hole_720));
    }
    return m;
}

inline double ring_water_ratio(const ImageView& water_mask, const ComponentStat& st, int pad = 3) {
    const int w = water_mask.width();
    const int h = water_mask.height();
    const int x0 = std::max(0, st.x - pad);
    const int y0 = std::max(0, st.y - pad);
    const int x1 = std::min(w - 1, st.x + st.w + pad - 1);
    const int y1 = std::min(h - 1, st.y + st.h + pad - 1);
    int total = 0, on = 0;
    for (int y = y0; y <= y1; ++y) {
        const std::uint8_t* r = water_mask.row(y);
        for (int x = x0; x <= x1; ++x) {
            if (x >= st.x && x < st.x + st.w && y >= st.y && y < st.y + st.h) continue;
            ++total;
            if (r[x] != 0) ++on;
        }
    }
    return (total > 0) ? (static_cast<double>(on) / total) : 0.0;
}

} // namespace petit::water_detail
