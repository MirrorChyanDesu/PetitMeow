#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

namespace petit::nav {

namespace {

inline std::uint8_t clamp_u8_f(float v) {
    if (!std::isfinite(v) || v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return static_cast<std::uint8_t>(v + 0.5f);
}

void edt_1d_sq(const float* f, float* d, int n, std::vector<int>& v, std::vector<float>& z) {
    int k = 0;
    v[0] = 0;
    z[0] = -1e30f;
    z[1] = 1e30f;
    for (int q = 1; q < n; ++q) {
        float s = 0.0f;
        while (true) {
            const int vk = v[static_cast<std::size_t>(k)];
            s = ((f[q] + static_cast<float>(q) * static_cast<float>(q)) -
                 (f[vk] + static_cast<float>(vk) * static_cast<float>(vk))) /
                static_cast<float>(2 * (q - vk));
            if (s <= z[static_cast<std::size_t>(k)]) {
                if (k == 0) break;
                --k;
            } else {
                break;
            }
        }
        ++k;
        v[static_cast<std::size_t>(k)] = q;
        z[static_cast<std::size_t>(k)] = s;
        z[static_cast<std::size_t>(k + 1)] = 1e30f;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[static_cast<std::size_t>(k + 1)] < static_cast<float>(q)) ++k;
        const int vk = v[static_cast<std::size_t>(k)];
        const float diff = static_cast<float>(q - vk);
        d[q] = diff * diff + f[vk];
    }
}

std::vector<float> smooth_mask_penalty(const Image& mask, float peak, float feather_px) {
    const int w = mask.width(), h = mask.height();
    const auto npix = static_cast<std::size_t>(w * h);
    std::vector<float> out(npix, 0.0f);
    if (mask.empty()) return out;
    if (feather_px <= 0.5f) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (mask.row(y)[x] != 0) out[static_cast<std::size_t>(y * w + x)] = peak;
            }
        }
        return out;
    }
    std::vector<std::uint8_t> inv_m(npix, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) inv_m[static_cast<std::size_t>(y * w + x)] = (mask.row(y)[x] == 0) ? 1 : 0;
    }
    const auto dist_out = detail::compute_edt_l2(inv_m.data(), w, h);
    const float inv_f = 1.0f / feather_px;
    for (std::size_t i = 0; i < npix; ++i) {
        const float ramp = std::clamp(1.0f - dist_out[i] * inv_f, 0.0f, 1.0f);
        out[i] = peak * ramp * ramp;
    }
    return out;
}

} // namespace

namespace detail {

std::vector<float> compute_edt_l2(const std::uint8_t* binary_nonzero, int w, int h) {
    const auto npix = static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h));
    std::vector<float> out(npix, 0.0f);
    if (binary_nonzero == nullptr || w <= 0 || h <= 0) return out;

    constexpr float kInfSq = 1e9f;
    bool has_zero = false;
    for (std::size_t i = 0; i < npix; ++i) {
        if (binary_nonzero[i] == 0) { out[i] = 0.0f; has_zero = true; }
        else out[i] = kInfSq;
    }
    if (!has_zero) {
        std::fill(out.begin(), out.end(), static_cast<float>(std::hypot(w, h)));
        return out;
    }

    const int max_dim = std::max(w, h);
    std::vector<int> v(static_cast<std::size_t>(max_dim), 0);
    std::vector<float> z(static_cast<std::size_t>(max_dim + 1), 0.0f);
    std::vector<float> f(static_cast<std::size_t>(max_dim), 0.0f), d(static_cast<std::size_t>(max_dim), 0.0f);
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) f[static_cast<std::size_t>(y)] = out[static_cast<std::size_t>(y * w + x)];
        edt_1d_sq(f.data(), d.data(), h, v, z);
        for (int y = 0; y < h; ++y) out[static_cast<std::size_t>(y * w + x)] = d[static_cast<std::size_t>(y)];
    }
    for (int y = 0; y < h; ++y) {
        float* row = out.data() + static_cast<std::size_t>(y * w);
        edt_1d_sq(row, d.data(), w, v, z);
        for (int x = 0; x < w; ++x) row[x] = std::sqrt(std::max(0.0f, d[static_cast<std::size_t>(x)]));
    }
    return out;
}

std::vector<float> warp_affine_f32(const float* src,
                                   int sw,
                                   int sh,
                                   const Affine2x3& m_src_to_dst,
                                   int dw,
                                   int dh,
                                   float border_val,
                                   bool replicate_border) {
    std::vector<float> dst(static_cast<std::size_t>(std::max(0, dw)) * static_cast<std::size_t>(std::max(0, dh)), border_val);
    if (src == nullptr || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return dst;
    const auto inv_opt = Affine2x3::invert_affine(m_src_to_dst);
    if (!inv_opt.has_value()) return dst;
    const Affine2x3 inv = *inv_opt;

    for (int y = 0; y < dh; ++y) {
        float* dr = dst.data() + static_cast<std::size_t>(y * dw);
        for (int x = 0; x < dw; ++x) {
            double sx = inv.a[0] * x + inv.a[1] * y + inv.a[2];
            double sy = inv.a[3] * x + inv.a[4] * y + inv.a[5];
            if (replicate_border) {
                sx = std::clamp(sx, 0.0, static_cast<double>(sw - 1));
                sy = std::clamp(sy, 0.0, static_cast<double>(sh - 1));
            } else if (sx < 0.0 || sy < 0.0 || sx > sw - 1 || sy > sh - 1) {
                continue;
            }
            const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
            const double fx = sx - ix, fy = sy - iy;
            const int cx0 = std::clamp(ix, 0, sw - 1), cx1 = std::clamp(ix + 1, 0, sw - 1);
            const int cy0 = std::clamp(iy, 0, sh - 1), cy1 = std::clamp(iy + 1, 0, sh - 1);
            const double top = src[static_cast<std::size_t>(cy0 * sw + cx0)] * (1.0 - fx) +
                               src[static_cast<std::size_t>(cy0 * sw + cx1)] * fx;
            const double bot = src[static_cast<std::size_t>(cy1 * sw + cx0)] * (1.0 - fx) +
                               src[static_cast<std::size_t>(cy1 * sw + cx1)] * fx;
            dr[x] = static_cast<float>(top * (1.0 - fy) + bot * fy);
        }
    }
    return dst;
}

double buf_std_f32(const float* data, std::size_t n) {
    if (data == nullptr || n == 0) return 0.0;
    double s = 0.0;
    for (std::size_t i = 0; i < n; ++i) s += static_cast<double>(data[i]);
    const double m = s / static_cast<double>(n);
    double v = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(data[i]) - m;
        v += d * d;
    }
    return std::sqrt(std::max(0.0, v / static_cast<double>(n)));
}

std::vector<float> resize_f32_area(const float* src, int sw, int sh, int dw, int dh) {
    std::vector<float> dst(static_cast<std::size_t>(std::max(0, dw)) * static_cast<std::size_t>(std::max(0, dh)), 0.0f);
    if (src == nullptr || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return dst;
    const double sx = static_cast<double>(sw) / static_cast<double>(dw);
    const double sy = static_cast<double>(sh) / static_cast<double>(dh);
    for (int y = 0; y < dh; ++y) {
        const double y0f = y * sy, y1f = std::min(static_cast<double>(sh), (y + 1) * sy);
        const int iy0 = std::clamp(static_cast<int>(std::floor(y0f)), 0, sh - 1);
        const int iy1 = std::clamp(static_cast<int>(std::ceil(y1f)), iy0 + 1, sh);
        for (int x = 0; x < dw; ++x) {
            const double x0f = x * sx, x1f = std::min(static_cast<double>(sw), (x + 1) * sx);
            const int ix0 = std::clamp(static_cast<int>(std::floor(x0f)), 0, sw - 1);
            const int ix1 = std::clamp(static_cast<int>(std::ceil(x1f)), ix0 + 1, sw);
            double acc = 0.0, wsum = 0.0;
            for (int syi = iy0; syi < iy1; ++syi) {
                const double wy = std::max(0.0, std::min(y1f, static_cast<double>(syi + 1)) -
                                                    std::max(y0f, static_cast<double>(syi)));
                const float* sr = src + static_cast<std::size_t>(syi * sw);
                for (int sxi = ix0; sxi < ix1; ++sxi) {
                    const double wx = std::max(0.0, std::min(x1f, static_cast<double>(sxi + 1)) -
                                                        std::max(x0f, static_cast<double>(sxi)));
                    acc += static_cast<double>(sr[sxi]) * (wx * wy);
                    wsum += wx * wy;
                }
            }
            dst[static_cast<std::size_t>(y * dw + x)] = (wsum > 1e-9) ? static_cast<float>(acc / wsum) : 0.0f;
        }
    }
    return dst;
}

std::vector<std::uint8_t> warp_mask_nearest(const std::uint8_t* src,
                                            int sw,
                                            int sh,
                                            const Affine2x3& m_src_to_dst,
                                            int dw,
                                            int dh) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(std::max(0, dw)) * static_cast<std::size_t>(std::max(0, dh)), 0);
    if (src == nullptr || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return out;
    const auto inv_opt = Affine2x3::invert_affine(m_src_to_dst);
    if (!inv_opt.has_value()) return out;
    const Affine2x3 inv = *inv_opt;
    for (int y = 0; y < dh; ++y) {
        for (int x = 0; x < dw; ++x) {
            const int sx = static_cast<int>(std::lround(inv.a[0] * x + inv.a[1] * y + inv.a[2]));
            const int sy = static_cast<int>(std::lround(inv.a[3] * x + inv.a[4] * y + inv.a[5]));
            if (sx >= 0 && sx < sw && sy >= 0 && sy < sh) {
                out[static_cast<std::size_t>(y * dw + x)] = src[static_cast<std::size_t>(sy * sw + sx)];
            }
        }
    }
    return out;
}

} // namespace detail

// ---------- Tight-ROI Voronoi Narrow-Seam Blending ----------

VoronoiBlendResult blend_rigid_tiles_voronoi(const std::vector<Image>& strips,
                                             const std::vector<int>& used_indices,
                                             const std::vector<Affine2x3>& transforms,
                                             const std::vector<Image>& dyn_masks,
                                             const std::vector<Image>& player_masks,
                                             int max_canvas_w,
                                             int max_canvas_h,
                                             double seam_px,
                                             bool gain_comp,
                                             const ImageView& tile_valid_mask) {
    VoronoiBlendResult out{};
    if (strips.empty() || used_indices.empty() || used_indices.size() != transforms.size()) return out;
    const int tw = strips[0].width(), th = strips[0].height();
    const auto tpix = static_cast<std::size_t>(tw * th);
    const std::array<Vec2d, 4> corners{{{0.0, 0.0}, {static_cast<double>(tw), 0.0},
                                        {static_cast<double>(tw), static_cast<double>(th)}, {0.0, static_cast<double>(th)}}};

    double min_x = 1e18, min_y = 1e18, max_x = -1e18, max_y = -1e18;
    for (const auto& m : transforms) {
        for (const auto& c : corners) {
            const Vec2d p = m.apply(c.x, c.y);
            min_x = std::min(min_x, p.x); min_y = std::min(min_y, p.y);
            max_x = std::max(max_x, p.x); max_y = std::max(max_y, p.y);
        }
    }
    const int cw = std::max(tw, std::min(max_canvas_w, static_cast<int>(std::ceil(max_x - min_x))));
    const int ch = std::max(th, std::min(max_canvas_h, static_cast<int>(std::ceil(max_y - min_y))));
    out.min_x = min_x;
    out.min_y = min_y;

    // 归一化径向距离场 + C1 连续二次边带渐变（消除北/东外海硬切细条）。
    std::vector<float> dist_norm(tpix, 0.0f), base_dist(tpix, 0.0f);
    const float inv_hx = 1.0f / std::max(1.0f, tw * 0.5f), inv_hy = 1.0f / std::max(1.0f, th * 0.5f);
    const float hxm = (tw - 1) * 0.5f, hym = (th - 1) * 0.5f;
    for (int y = 0; y < th; ++y) {
        const float uy = (y - hym) * inv_hy;
        for (int x = 0; x < tw; ++x) {
            const float d = std::hypot((x - hxm) * inv_hx, uy);
            dist_norm[static_cast<std::size_t>(y * tw + x)] = base_dist[static_cast<std::size_t>(y * tw + x)] = d;
        }
    }
    const int top_band = std::min(42, std::max(2, static_cast<int>(std::lround(th * 0.11))));
    const int bot_band = std::min(24, std::max(2, static_cast<int>(std::lround(th * 0.06))));
    const int side_band = std::min(78, std::max(2, static_cast<int>(std::lround(tw * 0.075))));
    for (int y = 0; y < top_band; ++y) {
        const float r = static_cast<float>(top_band - y) / static_cast<float>(top_band);
        for (int x = 0; x < tw; ++x) base_dist[static_cast<std::size_t>(y * tw + x)] += 0.42f * r * r;
    }
    for (int i = 0; i < bot_band; ++i) {
        const float r = static_cast<float>(i + 1) / static_cast<float>(bot_band);
        for (int x = 0; x < tw; ++x) base_dist[static_cast<std::size_t>((th - bot_band + i) * tw + x)] += 0.24f * r * r;
    }
    for (int y = 0; y < th; ++y) {
        for (int x = 0; x < side_band; ++x) {
            const float r = static_cast<float>(side_band - x) / static_cast<float>(side_band);
            base_dist[static_cast<std::size_t>(y * tw + x)] += 0.36f * r * r;
            base_dist[static_cast<std::size_t>(y * tw + (tw - 1 - x))] += 0.36f * r * r;
        }
    }

    std::vector<std::uint8_t> val_bin(tpix, 1);
    for (int y = 0; y < th; ++y) {
        for (int x = 0; x < tw; ++x) {
            if ((th >= 24 && tw >= 24 && (y < 2 || y >= th - 2 || x < 2 || x >= tw - 2)) ||
                (!tile_valid_mask.empty() && tile_valid_mask.width() == tw && tile_valid_mask.height() == th && tile_valid_mask.row(y)[x] == 0)) {
                val_bin[static_cast<std::size_t>(y * tw + x)] = 0;
            }
        }
    }
    const float fade_px = static_cast<float>(std::min(20.0, std::max({4.0, seam_px * 1.8, std::min(tw, th) * 0.05})));
    const auto v_dist = detail::compute_edt_l2(val_bin.data(), tw, th);
    std::vector<float> edge_fade_src(tpix, 0.0f);
    for (std::size_t i = 0; i < tpix; ++i) {
        const float tf = std::clamp(v_dist[i] / std::max(1.0f, fade_px), 0.0f, 1.0f);
        base_dist[i] += 0.72f * (1.0f - tf) * (1.0f - tf);
        // 保留 1e-4 下限，确保单瓦片区归一化后亮度恒为 1.0。
        if (val_bin[i] != 0) edge_fade_src[i] = std::max(1e-4f, tf * tf * (3.0f - 2.0f * tf));
    }

    struct TileRoi { int x0 = 0, y0 = 0, rw = 0, rh = 0; Affine2x3 m_loc_inv{}; bool valid = false; };
    const std::size_t nk = used_indices.size();
    out.shifted_transforms.resize(nk);
    std::vector<TileRoi> rois(nk);
    std::vector<std::vector<float>> dist_srcs(nk), grays(nk);
    const auto cpix = static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch);
    std::vector<float> min_dist(cpix, 99.0f), prim_gray(gain_comp ? cpix : 0u, 0.0f);
    std::vector<std::int16_t> best_idx(cpix, -1);

    auto sample_bl = [tw, th](const std::vector<float>& buf, double sx, double sy) -> float {
        const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
        const float fx = static_cast<float>(sx - ix), fy = static_cast<float>(sy - iy);
        const int x0 = std::clamp(ix, 0, tw - 1), x1 = std::clamp(ix + 1, 0, tw - 1);
        const int y0 = std::clamp(iy, 0, th - 1), y1 = std::clamp(iy + 1, 0, th - 1);
        const float top = buf[static_cast<std::size_t>(y0 * tw + x0)] * (1.0f - fx) + buf[static_cast<std::size_t>(y0 * tw + x1)] * fx;
        const float bot = buf[static_cast<std::size_t>(y1 * tw + x0)] * (1.0f - fx) + buf[static_cast<std::size_t>(y1 * tw + x1)] * fx;
        return top * (1.0f - fy) + bot * fy;
    };

    // Pass 1：局部 tight-ROI 计算每个像素的 Voronoi 主瓦片与最小罚分距离。
    for (std::size_t k = 0; k < nk; ++k) {
        const int s_idx = used_indices[k];
        Affine2x3 ms = transforms[k];
        ms.a[2] -= min_x; ms.a[5] -= min_y;
        out.shifted_transforms[k] = ms;

        double bx0 = 1e18, by0 = 1e18, bx1 = -1e18, by1 = -1e18;
        for (const auto& c : corners) {
            const Vec2d p = ms.apply(c.x, c.y);
            bx0 = std::min(bx0, p.x); by0 = std::min(by0, p.y); bx1 = std::max(bx1, p.x); by1 = std::max(by1, p.y);
        }
        const int rx0 = std::max(0, static_cast<int>(std::floor(bx0)) - 1), ry0 = std::max(0, static_cast<int>(std::floor(by0)) - 1);
        const int rx1 = std::min(cw, static_cast<int>(std::ceil(bx1)) + 2), ry1 = std::min(ch, static_cast<int>(std::ceil(by1)) + 2);

        auto d_src = base_dist;
        auto add_pen = [&](const std::vector<Image>& masks, float peak, float feather) {
            if (s_idx >= 0 && s_idx < static_cast<int>(masks.size()) &&
                !masks[static_cast<std::size_t>(s_idx)].empty() &&
                count_nonzero(masks[static_cast<std::size_t>(s_idx)].view()) > 0) {
                const auto pen = smooth_mask_penalty(masks[static_cast<std::size_t>(s_idx)], peak, feather);
                for (std::size_t i = 0; i < tpix; ++i) d_src[i] += pen[i];
            }
        };
        add_pen(dyn_masks, 2.8f, 10.0f);
        add_pen(player_masks, 4.0f, 22.0f);
        dist_srcs[k] = std::move(d_src);

        if (gain_comp) {
            grays[k].resize(tpix);
            const Image& im = strips[static_cast<std::size_t>(s_idx)];
            const int sc = im.channels();
            for (int y = 0; y < th; ++y) {
                const std::uint8_t* sr = im.row(y);
                for (int x = 0; x < tw; ++x) {
                    const std::uint8_t* p = sr + static_cast<std::size_t>(x * sc);
                    grays[k][static_cast<std::size_t>(y * tw + x)] =
                        (sc >= 3) ? (0.114f * p[0] + 0.587f * p[1] + 0.299f * p[2]) : static_cast<float>(p[0]);
                }
            }
        }
        if (rx1 <= rx0 || ry1 <= ry0) continue;
        Affine2x3 m_loc = ms;
        m_loc.a[2] -= rx0; m_loc.a[5] -= ry0;
        const auto inv_opt = Affine2x3::invert_affine(m_loc);
        if (!inv_opt.has_value()) continue;
        rois[k] = {rx0, ry0, rx1 - rx0, ry1 - ry0, *inv_opt, true};

        const auto& inv = rois[k].m_loc_inv;
        for (int y = 0; y < rois[k].rh; ++y) {
            const auto coff = static_cast<std::size_t>(ry0 + y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(rx0);
            for (int x = 0; x < rois[k].rw; ++x) {
                const double sx = inv.a[0] * x + inv.a[1] * y + inv.a[2];
                const double sy = inv.a[3] * x + inv.a[4] * y + inv.a[5];
                const int nsx = static_cast<int>(std::lround(sx)), nsy = static_cast<int>(std::lround(sy));
                if (nsx < 0 || nsx >= tw || nsy < 0 || nsy >= th || val_bin[static_cast<std::size_t>(nsy * tw + nsx)] == 0) continue;
                if (sx < 0.0 || sy < 0.0 || sx > tw - 1 || sy > th - 1) continue;
                const float dw = sample_bl(dist_srcs[k], sx, sy);
                const auto ci = coff + static_cast<std::size_t>(x);
                if (dw < min_dist[ci]) {
                    min_dist[ci] = dw;
                    best_idx[ci] = static_cast<std::int16_t>(k);
                    if (gain_comp) prim_gray[ci] = sample_bl(grays[k], sx, sy);
                }
            }
        }
    }

    // 径向增益 + 单跳阻尼瓦片标量增益 [0.88, 1.14]。
    std::vector<float> gain_map;
    std::vector<double> tile_gains(nk, 1.0);
    if (gain_comp && nk >= 2) {
        constexpr int kNBins = 11;
        std::array<std::vector<double>, kNBins> bin_meds;
        for (std::size_t k = 0; k < nk; ++k) {
            if (!rois[k].valid) continue;
            std::array<std::vector<double>, kNBins> local_bins;
            int ov_cnt = 0;
            const auto& r = rois[k];
            for (int y = 0; y < r.rh; ++y) {
                const auto coff = static_cast<std::size_t>(r.y0 + y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(r.x0);
                for (int x = 0; x < r.rw; ++x) {
                    const auto ci = coff + static_cast<std::size_t>(x);
                    if (best_idx[ci] == static_cast<std::int16_t>(k) || best_idx[ci] < 0 ||
                        min_dist[ci] >= 0.60f || prim_gray[ci] <= 55.0f) continue;
                    const double sx = r.m_loc_inv.a[0] * x + r.m_loc_inv.a[1] * y + r.m_loc_inv.a[2];
                    const double sy = r.m_loc_inv.a[3] * x + r.m_loc_inv.a[4] * y + r.m_loc_inv.a[5];
                    const int nsx = static_cast<int>(std::lround(sx)), nsy = static_cast<int>(std::lround(sy));
                    if (nsx < 0 || nsx >= tw || nsy < 0 || nsy >= th || val_bin[static_cast<std::size_t>(nsy * tw + nsx)] == 0) continue;
                    const float kg = sample_bl(grays[k], sx, sy);
                    if (kg <= 22.0f) continue;
                    ++ov_cnt;
                    const int bi = static_cast<int>(std::floor(sample_bl(dist_norm, sx, sy) / (1.35f / kNBins)));
                    if (bi >= 0 && bi < kNBins) local_bins[static_cast<std::size_t>(bi)].push_back(prim_gray[ci] / std::max(kg, 10.0f));
                }
            }
            if (ov_cnt < 180) continue;
            for (int b = 0; b < kNBins; ++b) {
                if (local_bins[static_cast<std::size_t>(b)].size() > 20) {
                    bin_meds[static_cast<std::size_t>(b)].push_back(median(std::move(local_bins[static_cast<std::size_t>(b)])));
                }
            }
        }
        std::vector<double> rx2, ry_log;
        for (int b = 0; b < kNBins; ++b) {
            if (!bin_meds[static_cast<std::size_t>(b)].empty()) {
                const double rc = (b + 0.5) * (1.35 / kNBins);
                rx2.push_back(rc * rc);
                ry_log.push_back(std::log(std::clamp(median(std::move(bin_meds[static_cast<std::size_t>(b)])), 0.70, 3.60)));
            }
        }
        if (rx2.size() >= 4) {
            const double mx = std::accumulate(rx2.begin(), rx2.end(), 0.0) / static_cast<double>(rx2.size());
            const double my = std::accumulate(ry_log.begin(), ry_log.end(), 0.0) / static_cast<double>(ry_log.size());
            double num = 0.0, den = 0.0;
            for (std::size_t i = 0; i < rx2.size(); ++i) { num += (rx2[i] - mx) * (ry_log[i] - my); den += (rx2[i] - mx) * (rx2[i] - mx); }
            if (den > 1e-9 && std::isfinite(num / den) && std::abs(num / den) >= 0.02) {
                const double c_v = std::clamp(num / den, -0.25, 0.45);
                gain_map.resize(tpix);
                for (std::size_t i = 0; i < tpix; ++i) {
                    gain_map[i] = static_cast<float>(std::clamp(std::exp(c_v * dist_norm[i] * dist_norm[i]), 0.65, 1.55));
                }
            }
        }

        auto corr_grays = grays;
        auto prim_c = prim_gray;
        if (!gain_map.empty()) {
            for (std::size_t k = 0; k < nk; ++k) {
                for (std::size_t i = 0; i < tpix; ++i) {
                    const float g = gain_map[i], lum = grays[k][i];
                    const float roll = std::clamp((244.0f - lum) / 84.0f, 0.0f, 1.0f);
                    corr_grays[k][i] = std::clamp(lum * ((g > 1.0f) ? (1.0f + (g - 1.0f) * roll) : g), 0.0f, 255.0f);
                }
            }
            std::fill(prim_c.begin(), prim_c.end(), 0.0f);
            for (std::size_t k = 0; k < nk; ++k) {
                if (!rois[k].valid) continue;
                const auto& r = rois[k];
                for (int y = 0; y < r.rh; ++y) {
                    const auto coff = static_cast<std::size_t>(r.y0 + y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(r.x0);
                    for (int x = 0; x < r.rw; ++x) {
                        const auto ci = coff + static_cast<std::size_t>(x);
                        if (best_idx[ci] != static_cast<std::int16_t>(k)) continue;
                        const double sx = r.m_loc_inv.a[0] * x + r.m_loc_inv.a[1] * y + r.m_loc_inv.a[2];
                        const double sy = r.m_loc_inv.a[3] * x + r.m_loc_inv.a[4] * y + r.m_loc_inv.a[5];
                        if (sx >= 0.0 && sy >= 0.0 && sx <= tw - 1 && sy <= th - 1) prim_c[ci] = sample_bl(corr_grays[k], sx, sy);
                    }
                }
            }
        }
        for (std::size_t k = 0; k < nk; ++k) {
            if (!rois[k].valid) continue;
            const auto& r = rois[k];
            std::vector<double> ratios;
            for (int y = 0; y < r.rh; ++y) {
                const auto coff = static_cast<std::size_t>(r.y0 + y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(r.x0);
                for (int x = 0; x < r.rw; ++x) {
                    const auto ci = coff + static_cast<std::size_t>(x);
                    if (best_idx[ci] == static_cast<std::int16_t>(k) || best_idx[ci] < 0) continue;
                    const float pc = prim_c[ci];
                    if (pc <= 28.0f || pc >= 228.0f) continue;
                    const double sx = r.m_loc_inv.a[0] * x + r.m_loc_inv.a[1] * y + r.m_loc_inv.a[2];
                    const double sy = r.m_loc_inv.a[3] * x + r.m_loc_inv.a[4] * y + r.m_loc_inv.a[5];
                    const int nsx = static_cast<int>(std::lround(sx)), nsy = static_cast<int>(std::lround(sy));
                    if (nsx < 0 || nsx >= tw || nsy < 0 || nsy >= th || val_bin[static_cast<std::size_t>(nsy * tw + nsx)] == 0) continue;
                    const float kg = sample_bl(corr_grays[k], sx, sy);
                    if (kg > 28.0f && kg < 228.0f) ratios.push_back(pc / std::max(kg, 1.0f));
                }
            }
            if (ratios.size() >= 200) {
                const double rat = median(std::move(ratios));
                if (std::isfinite(rat)) tile_gains[k] = std::clamp(1.0 + 0.65 * (rat - 1.0), 0.88, 1.14);
            }
        }
        const double med_g = median(tile_gains);
        if (med_g > 1e-4) {
            for (double& g : tile_gains) g = std::clamp(g / med_g, 0.88, 1.14);
        }
    }

    // Pass 2：局部 tight-ROI 沿 Voronoi 接缝窄带高斯羽化融合（seam_px=8, dd<=3.5）。
    const float inv_sig = 1.0f / static_cast<float>(std::max(1e-3, seam_px / std::max(1.0, 0.5 * std::min(tw, th))));
    std::vector<float> acc_b(cpix, 0.0f), acc_g(cpix, 0.0f), acc_r(cpix, 0.0f), w_acc(cpix, 0.0f);
    std::vector<float> sb(tpix), sg(tpix), sr(tpix);

    for (std::size_t k = 0; k < nk; ++k) {
        if (!rois[k].valid) continue;
        const Image& im = strips[static_cast<std::size_t>(used_indices[k])];
        const int sc = im.channels();
        const float tg = static_cast<float>(tile_gains[k]);
        const bool apply_g = !gain_map.empty() || std::abs(tg - 1.0f) > 1e-3f;
        for (int y = 0; y < th; ++y) {
            const std::uint8_t* row = im.row(y);
            for (int x = 0; x < tw; ++x) {
                const std::uint8_t* p = row + static_cast<std::size_t>(x * sc);
                const auto i = static_cast<std::size_t>(y * tw + x);
                float b = p[0], g = (sc >= 3) ? p[1] : p[0], r = (sc >= 3) ? p[2] : p[0];
                if (apply_g) {
                    const float roll = std::clamp((242.0f - std::max({b, g, r})) / 84.0f, 0.0f, 1.0f);
                    const float raw_g = gain_map.empty() ? tg : (gain_map[i] * tg);
                    const float eff = (raw_g > 1.0f) ? (1.0f + (raw_g - 1.0f) * roll) : raw_g;
                    b = std::clamp(b * eff, 0.0f, 255.0f);
                    g = std::clamp(g * eff, 0.0f, 255.0f);
                    r = std::clamp(r * eff, 0.0f, 255.0f);
                }
                sb[i] = b; sg[i] = g; sr[i] = r;
            }
        }
        const auto& r = rois[k];
        for (int y = 0; y < r.rh; ++y) {
            const auto coff = static_cast<std::size_t>(r.y0 + y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(r.x0);
            for (int x = 0; x < r.rw; ++x) {
                const double sx = r.m_loc_inv.a[0] * x + r.m_loc_inv.a[1] * y + r.m_loc_inv.a[2];
                const double sy = r.m_loc_inv.a[3] * x + r.m_loc_inv.a[4] * y + r.m_loc_inv.a[5];
                const int nsx = static_cast<int>(std::lround(sx)), nsy = static_cast<int>(std::lround(sy));
                if (nsx < 0 || nsx >= tw || nsy < 0 || nsy >= th || val_bin[static_cast<std::size_t>(nsy * tw + nsx)] == 0) continue;
                if (sx < 0.0 || sy < 0.0 || sx > tw - 1 || sy > th - 1) continue;
                const auto ci = coff + static_cast<std::size_t>(x);
                const float dd = std::max(0.0f, sample_bl(dist_srcs[k], sx, sy) - min_dist[ci]) * inv_sig;
                if (dd > 3.5f) continue;
                const float wt = std::exp(-(dd * dd)) * std::max(1e-4f, sample_bl(edge_fade_src, sx, sy));
                acc_b[ci] += sample_bl(sb, sx, sy) * wt;
                acc_g[ci] += sample_bl(sg, sx, sy) * wt;
                acc_r[ci] += sample_bl(sr, sx, sy) * wt;
                w_acc[ci] += wt;
            }
        }
    }

    Image pano(cw, ch, PixelFormat::BGR24, 0);
    for (int y = 0; y < ch; ++y) {
        std::uint8_t* dr = pano.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
        for (int x = 0; x < cw; ++x) {
            const auto ci = off + static_cast<std::size_t>(x);
            if (w_acc[ci] > 1e-6f) {
                const float inv = 1.0f / w_acc[ci];
                std::uint8_t* dp = dr + static_cast<std::size_t>(x * 3);
                dp[0] = clamp_u8_f(acc_b[ci] * inv);
                dp[1] = clamp_u8_f(acc_g[ci] * inv);
                dp[2] = clamp_u8_f(acc_r[ci] * inv);
            }
        }
    }
    out.panorama_bgr = std::move(pano);
    return out;
}

} // namespace petit::nav
