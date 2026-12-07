#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <map>
#include <numeric>
#include <queue>
#include <utility>
#include <vector>

namespace petit::nav {

namespace {

inline double wrap_pi(double rad) {
    if (!std::isfinite(rad)) return 0.0;
    double r = std::fmod(rad + kNavPi, 2.0 * kNavPi);
    if (r < 0.0) r += 2.0 * kNavPi;
    r -= kNavPi;
    return (r >= kNavPi) ? -kNavPi : r;
}

int next_pow2_i(int v) {
    int p = 1;
    while (p < v && p < (1 << 16)) p <<= 1;
    return p;
}

// D65 sRGB -> OpenCV 8-bit LAB L ∈ [0, 255]（256 项查找表避免逐像素 pow）。
std::uint8_t bgr_to_lab_l_u8(std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    static const std::array<double, 256> kLin = []() {
        std::array<double, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const double c = static_cast<double>(i) / 255.0;
            t[static_cast<std::size_t>(i)] =
                (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
        }
        return t;
    }();
    const double y = 0.212671 * kLin[r] + 0.715160 * kLin[g] + 0.072169 * kLin[b];
    constexpr double kDelta = 6.0 / 29.0;
    constexpr double kDelta3 = kDelta * kDelta * kDelta;
    const double fy = (y > kDelta3) ? std::cbrt(y) : (y / (3.0 * kDelta * kDelta) + 4.0 / 29.0);
    return static_cast<std::uint8_t>(std::clamp(std::lround((116.0 * fy - 16.0) * 2.55), 0L, 255L));
}

struct LabeledComponents {
    std::vector<int> labels;
    std::vector<ComponentStat> stats;
};

LabeledComponents label_cc8(const std::uint8_t* mask, int w, int h) {
    LabeledComponents out{};
    const auto npix = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out.labels.assign(npix, 0);
    std::vector<int> q;
    q.reserve(256);
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    int next_id = 1;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto idx = static_cast<std::size_t>(y * w + x);
            if (mask[idx] == 0 || out.labels[idx] != 0) continue;
            const int cid = next_id++;
            out.labels[idx] = cid;
            q.clear();
            q.push_back(y * w + x);
            int x0 = x, x1 = x, y0 = y, y1 = y;
            for (std::size_t head = 0; head < q.size(); ++head) {
                const int cx = q[head] % w, cy = q[head] / w;
                x0 = std::min(x0, cx); x1 = std::max(x1, cx);
                y0 = std::min(y0, cy); y1 = std::max(y1, cy);
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d], ny = cy + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const auto ni = static_cast<std::size_t>(ny * w + nx);
                    if (mask[ni] != 0 && out.labels[ni] == 0) {
                        out.labels[ni] = cid;
                        q.push_back(ny * w + nx);
                    }
                }
            }
            out.stats.push_back({x0, y0, x1 - x0 + 1, y1 - y0 + 1, static_cast<int>(q.size())});
        }
    }
    return out;
}

void fft_1d_c(std::vector<std::complex<float>>& a, bool inverse) {
    const std::size_t n = a.size();
    if (n <= 1) return;
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    const double sgn = inverse ? 2.0 : -2.0;
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = sgn * kNavPi / static_cast<double>(len);
        const std::complex<float> wlen(static_cast<float>(std::cos(ang)),
                                       static_cast<float>(std::sin(ang)));
        const std::size_t half = len >> 1;
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (std::size_t j = 0; j < half; ++j) {
                const auto u = a[i + j];
                const auto v = a[i + j + half] * w;
                a[i + j] = u + v;
                a[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }
    if (inverse) {
        const float inv_n = 1.0f / static_cast<float>(n);
        for (auto& x : a) x *= inv_n;
    }
}

void fft_2d_c(std::vector<std::complex<float>>& buf, int w, int h, bool inverse) {
    const auto ws = static_cast<std::size_t>(w), hs = static_cast<std::size_t>(h);
    std::vector<std::complex<float>> row(ws);
    for (std::size_t y = 0; y < hs; ++y) {
        std::copy_n(buf.begin() + static_cast<std::ptrdiff_t>(y * ws), ws, row.begin());
        fft_1d_c(row, inverse);
        std::copy_n(row.begin(), ws, buf.begin() + static_cast<std::ptrdiff_t>(y * ws));
    }
    std::vector<std::complex<float>> col(hs);
    for (std::size_t x = 0; x < ws; ++x) {
        for (std::size_t y = 0; y < hs; ++y) col[y] = buf[y * ws + x];
        fft_1d_c(col, inverse);
        for (std::size_t y = 0; y < hs; ++y) buf[y * ws + x] = col[y];
    }
}

bool is_component_connected_without(const std::vector<int>& comp_nodes,
                                    const std::vector<std::pair<int, int>>& active_pairs,
                                    std::size_t skip_idx,
                                    int num_nodes) {
    if (comp_nodes.size() <= 1) return true;
    std::vector<std::uint8_t> in_comp(static_cast<std::size_t>(num_nodes), 0);
    for (int u : comp_nodes) {
        if (u >= 0 && u < num_nodes) in_comp[static_cast<std::size_t>(u)] = 1;
    }
    std::vector<std::vector<int>> adj(static_cast<std::size_t>(num_nodes));
    for (std::size_t i = 0; i < active_pairs.size(); ++i) {
        if (i == skip_idx) continue;
        const int u = active_pairs[i].first, v = active_pairs[i].second;
        if (u >= 0 && u < num_nodes && v >= 0 && v < num_nodes &&
            in_comp[static_cast<std::size_t>(u)] && in_comp[static_cast<std::size_t>(v)]) {
            adj[static_cast<std::size_t>(u)].push_back(v);
            adj[static_cast<std::size_t>(v)].push_back(u);
        }
    }
    std::vector<std::uint8_t> seen(static_cast<std::size_t>(num_nodes), 0);
    std::queue<int> q;
    q.push(comp_nodes.front());
    seen[static_cast<std::size_t>(comp_nodes.front())] = 1;
    std::size_t visited = 1;
    while (!q.empty()) {
        const int u = q.front();
        q.pop();
        for (int nb : adj[static_cast<std::size_t>(u)]) {
            if (!seen[static_cast<std::size_t>(nb)]) {
                seen[static_cast<std::size_t>(nb)] = 1;
                ++visited;
                q.push(nb);
            }
        }
    }
    return visited == comp_nodes.size();
}

} // namespace

// ---------- detail FFT ZNCC & Valid Window Mask ----------

namespace detail {

std::vector<float> match_template_ccoeff_normed_f32(const float* src,
                                                    int sw,
                                                    int sh,
                                                    const float* tpl,
                                                    int tw,
                                                    int th,
                                                    int* out_rw,
                                                    int* out_rh) {
    if (src == nullptr || tpl == nullptr || tw <= 0 || th <= 0 || sw < tw || sh < th) {
        if (out_rw != nullptr) *out_rw = 0;
        if (out_rh != nullptr) *out_rh = 0;
        return {};
    }
    const int rw = sw - tw + 1, rh = sh - th + 1;
    if (out_rw != nullptr) *out_rw = rw;
    if (out_rh != nullptr) *out_rh = rh;
    std::vector<float> out(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh), 0.0f);

    const std::size_t nt = static_cast<std::size_t>(tw) * static_cast<std::size_t>(th);
    double sum_t = 0.0;
    for (std::size_t i = 0; i < nt; ++i) sum_t += static_cast<double>(tpl[i]);
    const double mean_t = sum_t / static_cast<double>(nt);
    std::vector<float> t0(nt);
    double var_t = 0.0;
    for (std::size_t i = 0; i < nt; ++i) {
        const double d = static_cast<double>(tpl[i]) - mean_t;
        t0[i] = static_cast<float>(d);
        var_t += d * d;
    }
    if (!std::isfinite(var_t) || var_t <= 1e-10) return out;

    const std::size_t ns = static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh);
    double sum_all = 0.0;
    for (std::size_t i = 0; i < ns; ++i) sum_all += static_cast<double>(src[i]);
    const double mean_all = sum_all / static_cast<double>(ns);
    std::vector<float> s0(ns);
    const auto iw = static_cast<std::size_t>(sw + 1);
    std::vector<double> ii1(iw * static_cast<std::size_t>(sh + 1), 0.0);
    std::vector<double> ii2(iw * static_cast<std::size_t>(sh + 1), 0.0);
    for (int y = 0; y < sh; ++y) {
        double r1 = 0.0, r2 = 0.0;
        const auto soff = static_cast<std::size_t>(y * sw);
        const auto pio = static_cast<std::size_t>(y) * iw;
        const auto cio = static_cast<std::size_t>(y + 1) * iw;
        for (int x = 0; x < sw; ++x) {
            const double v = static_cast<double>(src[soff + static_cast<std::size_t>(x)]) - mean_all;
            s0[soff + static_cast<std::size_t>(x)] = static_cast<float>(v);
            r1 += v;
            r2 += v * v;
            ii1[cio + static_cast<std::size_t>(x + 1)] = ii1[pio + static_cast<std::size_t>(x + 1)] + r1;
            ii2[cio + static_cast<std::size_t>(x + 1)] = ii2[pio + static_cast<std::size_t>(x + 1)] + r2;
        }
    }

    const std::int64_t ops = static_cast<std::int64_t>(rw) * rh * tw * th;
    std::vector<double> corr(static_cast<std::size_t>(rw * rh), 0.0);
    if (ops <= 200000) {
        for (int ry = 0; ry < rh; ++ry) {
            for (int rx = 0; rx < rw; ++rx) {
                double acc = 0.0;
                for (int ty = 0; ty < th; ++ty) {
                    const float* sr = s0.data() + static_cast<std::size_t>((ry + ty) * sw + rx);
                    const float* tr = t0.data() + static_cast<std::size_t>(ty * tw);
                    for (int tx = 0; tx < tw; ++tx) acc += static_cast<double>(sr[tx]) * tr[tx];
                }
                corr[static_cast<std::size_t>(ry * rw + rx)] = acc;
            }
        }
    } else {
        // 0 <= rx <= sw - tw 时 rx + tx < sw <= fw，无循环混叠，fw = next_pow2(sw) 即可精确互相关。
        const int fw = next_pow2_i(sw), fh = next_pow2_i(sh);
        const auto fsz = static_cast<std::size_t>(fw) * static_cast<std::size_t>(fh);
        std::vector<std::complex<float>> fa(fsz, {0.0f, 0.0f}), fb(fsz, {0.0f, 0.0f});
        for (int y = 0; y < sh; ++y) {
            for (int x = 0; x < sw; ++x) fa[static_cast<std::size_t>(y * fw + x)] = {s0[static_cast<std::size_t>(y * sw + x)], 0.0f};
        }
        for (int y = 0; y < th; ++y) {
            for (int x = 0; x < tw; ++x) fb[static_cast<std::size_t>(y * fw + x)] = {t0[static_cast<std::size_t>(y * tw + x)], 0.0f};
        }
        fft_2d_c(fa, fw, fh, false);
        fft_2d_c(fb, fw, fh, false);
        for (std::size_t i = 0; i < fsz; ++i) fa[i] *= std::conj(fb[i]);
        fft_2d_c(fa, fw, fh, true);
        for (int ry = 0; ry < rh; ++ry) {
            for (int rx = 0; rx < rw; ++rx) {
                corr[static_cast<std::size_t>(ry * rw + rx)] =
                    static_cast<double>(fa[static_cast<std::size_t>(ry * fw + rx)].real());
            }
        }
    }

    const double inv_nt = 1.0 / static_cast<double>(nt);
    for (int ry = 0; ry < rh; ++ry) {
        const auto r0 = static_cast<std::size_t>(ry) * iw;
        const auto r1 = static_cast<std::size_t>(ry + th) * iw;
        const auto roff = static_cast<std::size_t>(ry * rw);
        for (int rx = 0; rx < rw; ++rx) {
            const auto c0 = static_cast<std::size_t>(rx), c1 = static_cast<std::size_t>(rx + tw);
            const double s1 = ii1[r1 + c1] - ii1[r0 + c1] - ii1[r1 + c0] + ii1[r0 + c0];
            const double s2 = ii2[r1 + c1] - ii2[r0 + c1] - ii2[r1 + c0] + ii2[r0 + c0];
            const double var_s = s2 - s1 * s1 * inv_nt;
            if (var_s > 1e-8) {
                const double v = corr[roff + static_cast<std::size_t>(rx)] / std::sqrt(var_s * var_t);
                out[roff + static_cast<std::size_t>(rx)] =
                    std::isfinite(v) ? static_cast<float>(std::clamp(v, -1.0, 1.0)) : 0.0f;
            }
        }
    }
    return out;
}

std::vector<std::uint8_t> valid_template_window_mask(const float* hp,
                                                     const float* valid_f,
                                                     int w,
                                                     int h,
                                                     int sw,
                                                     int sh,
                                                     double min_cov,
                                                     double min_var) {
    if (hp == nullptr || valid_f == nullptr || sw <= 0 || sh <= 0 || w < sw || h < sh) return {};
    const int rw = w - sw + 1, rh = h - sh + 1;
    const auto iw = static_cast<std::size_t>(w + 1), ih = static_cast<std::size_t>(h + 1);
    std::vector<double> iv(iw * ih, 0.0), i1(iw * ih, 0.0), i2(iw * ih, 0.0);
    for (int y = 0; y < h; ++y) {
        double rv = 0.0, r1 = 0.0, r2 = 0.0;
        const auto soff = static_cast<std::size_t>(y * w);
        const auto pio = static_cast<std::size_t>(y) * iw, cio = static_cast<std::size_t>(y + 1) * iw;
        for (int x = 0; x < w; ++x) {
            const auto si = soff + static_cast<std::size_t>(x);
            const double vf = valid_f[si], hv = hp[si];
            rv += vf; r1 += hv; r2 += hv * hv;
            const auto xi = static_cast<std::size_t>(x + 1);
            iv[cio + xi] = iv[pio + xi] + rv;
            i1[cio + xi] = i1[pio + xi] + r1;
            i2[cio + xi] = i2[pio + xi] + r2;
        }
    }
    const double inv = 1.0 / static_cast<double>(std::max(1, sw * sh));
    std::vector<std::uint8_t> mask(static_cast<std::size_t>(rw * rh), 0);
    for (int ry = 0; ry < rh; ++ry) {
        const auto r0 = static_cast<std::size_t>(ry) * iw, r1 = static_cast<std::size_t>(ry + sh) * iw;
        const auto roff = static_cast<std::size_t>(ry * rw);
        for (int rx = 0; rx < rw; ++rx) {
            const auto c0 = static_cast<std::size_t>(rx), c1 = static_cast<std::size_t>(rx + sw);
            const double cov = (iv[r1 + c1] - iv[r0 + c1] - iv[r1 + c0] + iv[r0 + c0]) * inv;
            const double ex = (i1[r1 + c1] - i1[r0 + c1] - i1[r1 + c0] + i1[r0 + c0]) * inv;
            const double ex2 = (i2[r1 + c1] - i2[r0 + c1] - i2[r1 + c0] + i2[r0 + c0]) * inv;
            if (cov >= min_cov && (ex2 - ex * ex) >= min_var) mask[roff + static_cast<std::size_t>(rx)] = 1;
        }
    }
    return mask;
}

} // namespace detail

// ---------- Dynamic Label Mask ----------

Image build_dynamic_label_mask(const ImageView& bgr) {
    if (bgr.empty()) return {};
    const int w = bgr.width(), h = bgr.height();
    Image mask(w, h, PixelFormat::Gray8, 0);
    if (bgr.channels() < 3 || h < 24 || w < 32) return mask;

    const auto npix = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> s_arr(npix, 0), v_arr(npix, 0), l_arr(npix, 0);
    std::vector<std::uint8_t> white_hi(npix, 0), orange_hi(npix, 0);
    const int sc = bgr.channels();
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = bgr.row(y);
        const auto off = static_cast<std::size_t>(y * w);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = sr + static_cast<std::size_t>(x * sc);
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            const auto idx = off + static_cast<std::size_t>(x);
            s_arr[idx] = ss;
            v_arr[idx] = vv;
            l_arr[idx] = bgr_to_lab_l_u8(p[0], p[1], p[2]);
            if (ss <= 42 && vv >= 232) white_hi[idx] = 255;
            if (hh >= 6 && hh <= 21 && ss >= 165 && vv >= 175) orange_hi[idx] = 255;
        }
    }

    const int max_area = std::max(90, static_cast<int>(static_cast<double>(w * h) * 0.006));
    const int max_bh = std::max(12, static_cast<int>(h * 0.14));
    const int max_bw = std::max(24, static_cast<int>(w * 0.16));
    const Image k5 = make_rect_kernel(5, 5), k7 = make_rect_kernel(7, 7);

    // 1. 白字必须紧邻深色描边外环 (L_u8<=145 占比 >=0.25)，防止冬季果园纯白雪地被误挖。
    bool any_mask = false;
    const auto w_cc = label_cc8(white_hi.data(), w, h);
    for (std::size_t ci = 0; ci < w_cc.stats.size(); ++ci) {
        const auto& st = w_cc.stats[ci];
        if (st.area < 4 || st.area > max_area || st.h > max_bh || st.w > max_bw) continue;
        const int cid = static_cast<int>(ci) + 1;
        const int x0 = std::max(0, st.x - 2), y0 = std::max(0, st.y - 2);
        const int x1 = std::min(w, st.x + st.w + 2), y1 = std::min(h, st.y + st.h + 2);
        const int rw = x1 - x0, rh = y1 - y0;
        Image cm(rw, rh, PixelFormat::Gray8, 0);
        for (int yy = 0; yy < rh; ++yy) {
            for (int xx = 0; xx < rw; ++xx) {
                if (w_cc.labels[static_cast<std::size_t>((y0 + yy) * w + (x0 + xx))] == cid) cm.row(yy)[xx] = 255;
            }
        }
        const Image dil = dilate_binary(cm.view(), k5.view(), 1);
        int ring_cnt = 0, dark_cnt = 0;
        for (int yy = 0; yy < rh; ++yy) {
            for (int xx = 0; xx < rw; ++xx) {
                if (dil.row(yy)[xx] != 0 && cm.row(yy)[xx] == 0) {
                    ++ring_cnt;
                    if (l_arr[static_cast<std::size_t>((y0 + yy) * w + (x0 + xx))] <= 145) ++dark_cnt;
                }
            }
        }
        if (ring_cnt > 0 && static_cast<double>(dark_cnt) / static_cast<double>(ring_cnt) >= 0.25) {
            for (int yy = 0; yy < rh; ++yy) {
                for (int xx = 0; xx < rw; ++xx) {
                    if (cm.row(yy)[xx] != 0) {
                        mask.row(y0 + yy)[x0 + xx] = 255;
                        any_mask = true;
                    }
                }
            }
        }
    }

    // 2. 亮橙前景仅屏蔽 >=18px 玩家橙三角，保留树冠 2..12px 红橙果实小点。
    const auto o_cc = label_cc8(orange_hi.data(), w, h);
    for (std::size_t ci = 0; ci < o_cc.stats.size(); ++ci) {
        const auto& st = o_cc.stats[ci];
        if (st.area < 18 || st.area > max_area || st.h > max_bh || st.w > max_bw) continue;
        const int cid = static_cast<int>(ci) + 1;
        for (int yy = st.y; yy < st.y + st.h; ++yy) {
            for (int xx = st.x; xx < st.x + st.w; ++xx) {
                if (o_cc.labels[static_cast<std::size_t>(yy * w + xx)] == cid) {
                    mask.row(yy)[xx] = 255;
                    any_mask = true;
                }
            }
        }
    }

    if (any_mask) {
        const Image nt = dilate_binary(mask.view(), k7.view(), 1);
        const Image d5 = dilate_binary(mask.view(), k5.view(), 1);
        for (int y = 0; y < h; ++y) {
            std::uint8_t* mr = mask.row(y);
            for (int x = 0; x < w; ++x) {
                if (d5.row(y)[x] != 0 || (nt.row(y)[x] != 0 && l_arr[static_cast<std::size_t>(y * w + x)] <= 145)) {
                    mr[x] = 255;
                }
            }
        }
    }

    // 3. 四边离屏带（顶/底 45px，左/右 80px）掩蔽亮白字+深描边离屏提示框。
    if (h >= 120 && w >= 240) {
        const int by_b = std::min(45, std::max(12, h / 7)), bx_b = std::min(80, std::max(18, w / 10));
        Image md_img(w, h, PixelFormat::Gray8, 0), mw_img(w, h, PixelFormat::Gray8, 0);
        bool has_mw = false;
        for (int y = 0; y < h; ++y) {
            const bool yb = (y < by_b || y >= h - by_b);
            for (int x = 0; x < w; ++x) {
                if (!yb && x >= bx_b && x < w - bx_b) continue;
                const auto idx = static_cast<std::size_t>(y * w + x);
                if (s_arr[idx] <= 55 && v_arr[idx] >= 210) { mw_img.row(y)[x] = 255; has_mw = true; }
                if (l_arr[idx] <= 145 && s_arr[idx] <= 70) md_img.row(y)[x] = 255;
            }
        }
        if (has_mw) {
            const Image md_dil = dilate_binary(md_img.view(), k5.view(), 1);
            Image mw_out(w, h, PixelFormat::Gray8, 0);
            bool has_out = false;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    if (mw_img.row(y)[x] != 0 && md_dil.row(y)[x] != 0) {
                        mw_out.row(y)[x] = 255;
                        has_out = true;
                    }
                }
            }
            if (has_out) {
                const Image mw_dil = dilate_binary(mw_out.view(), make_rect_kernel(13, 7).view(), 1);
                const auto b_cc = label_cc8(mw_dil.data(), w, h);
                const int area_cap = std::min(4000, static_cast<int>(static_cast<double>(w * h) * 0.012));
                Image band_sel(w, h, PixelFormat::Gray8, 0);
                bool any_band = false;
                for (std::size_t ci = 0; ci < b_cc.stats.size(); ++ci) {
                    const auto& st = b_cc.stats[ci];
                    if (st.area < 20 || st.area > area_cap || st.w > 125 || st.h > 40) continue;
                    int md_cnt = 0;
                    for (int yy = st.y; yy < st.y + st.h; ++yy) {
                        for (int xx = st.x; xx < st.x + st.w; ++xx) md_cnt += (md_img.row(yy)[xx] != 0) ? 1 : 0;
                    }
                    if (static_cast<double>(md_cnt) / static_cast<double>(std::max(1, st.w * st.h)) < 0.14) continue;
                    const int cid = static_cast<int>(ci) + 1;
                    for (int yy = st.y; yy < st.y + st.h; ++yy) {
                        for (int xx = st.x; xx < st.x + st.w; ++xx) {
                            if (b_cc.labels[static_cast<std::size_t>(yy * w + xx)] == cid) {
                                band_sel.row(yy)[xx] = 255;
                                any_band = true;
                            }
                        }
                    }
                }
                if (any_band) {
                    const Image bd = dilate_binary(band_sel.view(), k7.view(), 1);
                    for (int y = 0; y < h; ++y) {
                        for (int x = 0; x < w; ++x) {
                            if (bd.row(y)[x] != 0) mask.row(y)[x] = 255;
                        }
                    }
                }
            }
        }
    }
    return mask;
}

// ---------- Rigid Edge Pruning (with BFS Bridge Protection) ----------

std::vector<RigidEdge> prune_rigid_graph_edges(
    const std::vector<RigidEdge>& edges,
    int num_nodes,
    const std::vector<std::pair<int, int>>& grid_coords) {
    if (edges.empty() || num_nodes <= 1 || static_cast<int>(grid_coords.size()) < num_nodes) return edges;

    struct EdgeMeta { char kind = 'O'; int dr = 0, dc = 0; double dx = 0, dy = 0, ang = 0; };
    std::vector<double> hx, hy, ha, vx, vy, va;
    std::vector<EdgeMeta> info(edges.size());
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const auto& e = edges[i];
        if (e.from < 0 || e.from >= num_nodes || e.to < 0 || e.to >= num_nodes) continue;
        const int dr = grid_coords[static_cast<std::size_t>(e.to)].first - grid_coords[static_cast<std::size_t>(e.from)].first;
        const int dc = grid_coords[static_cast<std::size_t>(e.to)].second - grid_coords[static_cast<std::size_t>(e.from)].second;
        if (dr == 0 && std::abs(dc) == 1) {
            const double s = (dc > 0) ? 1.0 : -1.0;
            info[i] = {'H', dr, dc, e.dx * s, e.dy * s, e.d_angle_deg * s};
            hx.push_back(info[i].dx); hy.push_back(info[i].dy); ha.push_back(info[i].ang);
        } else if (dc == 0 && std::abs(dr) == 1) {
            const double s = (dr > 0) ? 1.0 : -1.0;
            info[i] = {'V', dr, dc, e.dx * s, e.dy * s, e.d_angle_deg * s};
            vx.push_back(info[i].dx); vy.push_back(info[i].dy); va.push_back(info[i].ang);
        } else if (std::abs(dr) == 1 && std::abs(dc) == 1) {
            info[i] = {'D', dr, dc, e.dx, e.dy, e.d_angle_deg};
        }
    }

    const bool has_h = hx.size() >= 3, has_v = vx.size() >= 3;
    if (!has_h && !has_v) return edges;
    const double mhx = has_h ? median(hx) : 0.0, mhy = has_h ? median(hy) : 0.0, mha = has_h ? median(ha) : 0.0;
    const double mvx = has_v ? median(vx) : 0.0, mvy = has_v ? median(vy) : 0.0, mva = has_v ? median(va) : 0.0;

    std::vector<std::pair<double, std::size_t>> bad_scores;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const auto& m = info[i];
        double sev = 0.0;
        if (m.kind == 'H' && has_h) {
            const double tol_x = std::max(58.0, 0.24 * std::abs(mhx));
            const double ex = std::abs(m.dx - mhx), ey = std::abs(m.dy - mhy), ea = std::abs(m.ang - mha);
            const bool sf = std::abs(mha) >= 1.0 && (m.ang * mha < -0.4) && ea > 2.6;
            if (ex > tol_x || ey > 62.0 || ea > 4.2 || sf) sev = std::max({ex / tol_x, ey / 62.0, ea / (sf ? 2.6 : 4.2)});
        } else if (m.kind == 'V' && has_v) {
            const double tol_y = std::max(55.0, 0.28 * std::abs(mvy));
            const double ex = std::abs(m.dx - mvx), ey = std::abs(m.dy - mvy), ea = std::abs(m.ang - mva);
            const bool sf = std::abs(mva) >= 1.0 && (m.ang * mva < -0.4) && ea > 2.6;
            if (ex > 118.0 || ey > tol_y || ea > 4.2 || sf) sev = std::max({ex / 118.0, ey / tol_y, ea / (sf ? 2.6 : 4.2)});
        } else if (m.kind == 'D' && has_h && has_v) {
            const double et = std::hypot(m.dx - (m.dc * mhx + m.dr * mvx), m.dy - (m.dc * mhy + m.dr * mvy));
            const double ea = std::abs(m.ang - (m.dc * mha + m.dr * mva));
            if (et > 80.0 || ea > 4.8) sev = std::max(et / 80.0, ea / 4.8);
        }
        if (sev > 0.0) bad_scores.emplace_back(sev, i);
    }
    if (bad_scores.empty()) return edges;

    std::vector<int> parent(static_cast<std::size_t>(num_nodes));
    std::iota(parent.begin(), parent.end(), 0);
    auto dsu_find = [&](int x) {
        while (parent[static_cast<std::size_t>(x)] != x) {
            parent[static_cast<std::size_t>(x)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(x)])];
            x = parent[static_cast<std::size_t>(x)];
        }
        return x;
    };
    std::vector<std::uint8_t> touched(static_cast<std::size_t>(num_nodes), 0);
    for (const auto& e : edges) {
        if (e.from < 0 || e.from >= num_nodes || e.to < 0 || e.to >= num_nodes) continue;
        touched[static_cast<std::size_t>(e.from)] = touched[static_cast<std::size_t>(e.to)] = 1;
        const int ru = dsu_find(e.from), rv = dsu_find(e.to);
        if (ru != rv) parent[static_cast<std::size_t>(rv)] = ru;
    }
    std::map<int, std::vector<int>> comp_nodes;
    for (int u = 0; u < num_nodes; ++u) {
        if (touched[static_cast<std::size_t>(u)]) comp_nodes[dsu_find(u)].push_back(u);
    }

    std::vector<RigidEdge> kept = edges;
    std::vector<std::uint8_t> alive(kept.size(), 1);
    std::sort(bad_scores.begin(), bad_scores.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [_, idx] : bad_scores) {
        const int u = kept[idx].from;
        if (u < 0 || u >= num_nodes) continue;
        std::vector<std::pair<int, int>> pairs;
        std::size_t pos_in_pairs = 0;
        for (std::size_t j = 0; j < kept.size(); ++j) {
            if (!alive[j]) continue;
            if (j == idx) pos_in_pairs = pairs.size();
            pairs.emplace_back(kept[j].from, kept[j].to);
        }
        if (is_component_connected_without(comp_nodes[dsu_find(u)], pairs, pos_in_pairs, num_nodes)) {
            alive[idx] = 0;
        } else {
            kept[idx].weight = std::min(kept[idx].weight, 0.08);
        }
    }
    std::vector<RigidEdge> out;
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (alive[i]) out.push_back(kept[i]);
    }
    return out;
}

// ---------- Huber SE(2) Gauss-Newton IRLS ----------

std::vector<RigidPose2D> optimize_rigid_pose_graph_huber(
    int num_nodes,
    const std::vector<RigidEdge>& edges,
    std::vector<RigidPose2D> init_poses,
    double* out_p90_err_px,
    int root_node,
    std::vector<RigidEdge>* out_kept_edges) {
    if (num_nodes <= 0) {
        if (out_p90_err_px != nullptr) *out_p90_err_px = 0.0;
        if (out_kept_edges != nullptr) out_kept_edges->clear();
        return {};
    }
    if (static_cast<int>(init_poses.size()) != num_nodes) init_poses.resize(static_cast<std::size_t>(num_nodes));

    std::vector<RigidEdge> active;
    for (const auto& e : edges) {
        if (e.from >= 0 && e.from < num_nodes && e.to >= 0 && e.to < num_nodes && e.from != e.to &&
            std::isfinite(e.dx) && std::isfinite(e.dy) && std::isfinite(e.d_angle_deg)) {
            RigidEdge clean = e;
            clean.weight = std::max(0.05, std::isfinite(e.weight) ? e.weight : 0.05);
            active.push_back(clean);
        }
    }
    if (num_nodes == 1 || active.empty()) {
        if (out_p90_err_px != nullptr) *out_p90_err_px = 0.0;
        if (out_kept_edges != nullptr) *out_kept_edges = active;
        return init_poses;
    }

    const int root = std::clamp(root_node, 0, num_nodes - 1);
    std::vector<int> idx_map(static_cast<std::size_t>(num_nodes), -1);
    int nf = 0;
    for (int u = 0; u < num_nodes; ++u) {
        if (u != root) idx_map[static_cast<std::size_t>(u)] = nf++;
    }
    std::vector<double> theta(static_cast<std::size_t>(num_nodes), 0.0);
    std::vector<Vec2d> pos(static_cast<std::size_t>(num_nodes));
    for (int u = 0; u < num_nodes; ++u) {
        theta[static_cast<std::size_t>(u)] = wrap_pi(init_poses[static_cast<std::size_t>(u)].angle_deg * kDegToRad);
        pos[static_cast<std::size_t>(u)] = {init_poses[static_cast<std::size_t>(u)].x,
                                            init_poses[static_cast<std::size_t>(u)].y};
    }

    std::vector<int> dsu_p(static_cast<std::size_t>(num_nodes));
    std::iota(dsu_p.begin(), dsu_p.end(), 0);
    auto dsu_find = [&](int x) {
        while (dsu_p[static_cast<std::size_t>(x)] != x) {
            dsu_p[static_cast<std::size_t>(x)] = dsu_p[static_cast<std::size_t>(dsu_p[static_cast<std::size_t>(x)])];
            x = dsu_p[static_cast<std::size_t>(x)];
        }
        return x;
    };
    std::vector<std::uint8_t> touched(static_cast<std::size_t>(num_nodes), 0);
    for (const auto& e : active) {
        touched[static_cast<std::size_t>(e.from)] = touched[static_cast<std::size_t>(e.to)] = 1;
        const int ru = dsu_find(e.from), rv = dsu_find(e.to);
        if (ru != rv) dsu_p[static_cast<std::size_t>(rv)] = ru;
    }
    std::map<int, std::vector<int>> comp_nodes;
    for (int u = 0; u < num_nodes; ++u) {
        if (touched[static_cast<std::size_t>(u)]) comp_nodes[dsu_find(u)].push_back(u);
    }

    constexpr double kHuberAng = 0.75 * kDegToRad, kHuberTrans = 3.5;
    constexpr double kAngScaleSq = 600.0 * 600.0, kMaxAngResDeg = 2.5, kMaxTransResPx = 18.0;

    auto solve_angles = [&]() {
        const auto nfs = static_cast<std::size_t>(nf);
        std::vector<double> h_m(nfs * nfs), rhs(nfs), step;
        for (int it = 0; it < 6; ++it) {
            std::fill(h_m.begin(), h_m.end(), 0.0);
            std::fill(rhs.begin(), rhs.end(), 0.0);
            for (std::size_t i = 0; i < nfs; ++i) h_m[i * nfs + i] = 1e-5;
            for (const auto& e : active) {
                const double r = wrap_pi((theta[static_cast<std::size_t>(e.to)] -
                                          theta[static_cast<std::size_t>(e.from)]) - e.d_angle_deg * kDegToRad);
                const double ar = std::abs(r);
                const double w = e.weight * e.weight * ((ar <= kHuberAng) ? 1.0 : (kHuberAng / ar));
                const int iu = idx_map[static_cast<std::size_t>(e.from)], iv = idx_map[static_cast<std::size_t>(e.to)];
                if (iu >= 0) { const auto u = static_cast<std::size_t>(iu); h_m[u * nfs + u] += w; rhs[u] += w * r; }
                if (iv >= 0) { const auto v = static_cast<std::size_t>(iv); h_m[v * nfs + v] += w; rhs[v] -= w * r; }
                if (iu >= 0 && iv >= 0) {
                    h_m[static_cast<std::size_t>(iu) * nfs + static_cast<std::size_t>(iv)] -= w;
                    h_m[static_cast<std::size_t>(iv) * nfs + static_cast<std::size_t>(iu)] -= w;
                }
            }
            if (!detail::solve_linear_system(nf, h_m, rhs, 1, step)) break;
            double max_s = 0.0;
            for (int u = 0; u < num_nodes; ++u) {
                const int k = idx_map[static_cast<std::size_t>(u)];
                if (k >= 0) {
                    theta[static_cast<std::size_t>(u)] = wrap_pi(theta[static_cast<std::size_t>(u)] + step[static_cast<std::size_t>(k)]);
                    max_s = std::max(max_s, std::abs(step[static_cast<std::size_t>(k)]));
                }
            }
            if (max_s < 1e-5) break;
        }
    };

    auto solve_se2 = [&]() {
        const int dim = 3 * nf;
        const auto dims = static_cast<std::size_t>(dim);
        std::vector<double> h_m(dims * dims), rhs(dims), step;
        for (int it = 0; it < 12; ++it) {
            std::fill(h_m.begin(), h_m.end(), 0.0);
            std::fill(rhs.begin(), rhs.end(), 0.0);
            for (std::size_t i = 0; i < dims; ++i) h_m[i * dims + i] = 1e-4;
            for (const auto& e : active) {
                const double wc = e.weight * e.weight;
                const double tu = theta[static_cast<std::size_t>(e.from)];
                const double cu = std::cos(tu), su = std::sin(tu);
                const double qx = cu * e.dx - su * e.dy, qy = su * e.dx + cu * e.dy;
                const double rx = (pos[static_cast<std::size_t>(e.to)].x - pos[static_cast<std::size_t>(e.from)].x) - qx;
                const double ry = (pos[static_cast<std::size_t>(e.to)].y - pos[static_cast<std::size_t>(e.from)].y) - qy;
                const double rt = std::hypot(rx, ry);
                const double wt = wc * ((rt <= kHuberTrans) ? 1.0 : (kHuberTrans / rt));
                const double rth = wrap_pi((theta[static_cast<std::size_t>(e.to)] - tu) - e.d_angle_deg * kDegToRad);
                const double arth = std::abs(rth);
                const double wa = wc * kAngScaleSq * ((arth <= kHuberAng) ? 1.0 : (kHuberAng / arth));
                const int iu = idx_map[static_cast<std::size_t>(e.from)], iv = idx_map[static_cast<std::size_t>(e.to)];

                std::pair<std::size_t, double> jx[3], jy[3];
                int nx = 0, ny = 0;
                if (iu >= 0) {
                    const auto bu = static_cast<std::size_t>(3 * iu);
                    jx[nx++] = {bu, -1.0}; jx[nx++] = {bu + 2, qy};
                    jy[ny++] = {bu + 1, -1.0}; jy[ny++] = {bu + 2, -qx};
                    h_m[(bu + 2) * dims + (bu + 2)] += wa;
                    rhs[bu + 2] += wa * rth;
                }
                if (iv >= 0) {
                    const auto bv = static_cast<std::size_t>(3 * iv);
                    jx[nx++] = {bv, 1.0}; jy[ny++] = {bv + 1, 1.0};
                    h_m[(bv + 2) * dims + (bv + 2)] += wa;
                    rhs[bv + 2] -= wa * rth;
                }
                if (iu >= 0 && iv >= 0) {
                    const auto bu2 = static_cast<std::size_t>(3 * iu + 2), bv2 = static_cast<std::size_t>(3 * iv + 2);
                    h_m[bu2 * dims + bv2] -= wa;
                    h_m[bv2 * dims + bu2] -= wa;
                }
                for (int a = 0; a < nx; ++a) {
                    rhs[jx[a].first] -= wt * jx[a].second * rx;
                    for (int b = 0; b < nx; ++b) h_m[jx[a].first * dims + jx[b].first] += wt * jx[a].second * jx[b].second;
                }
                for (int a = 0; a < ny; ++a) {
                    rhs[jy[a].first] -= wt * jy[a].second * ry;
                    for (int b = 0; b < ny; ++b) h_m[jy[a].first * dims + jy[b].first] += wt * jy[a].second * jy[b].second;
                }
            }
            if (!detail::solve_linear_system(dim, h_m, rhs, 1, step)) break;
            double max_dp = 0.0;
            for (int u = 0; u < num_nodes; ++u) {
                const int k = idx_map[static_cast<std::size_t>(u)];
                if (k >= 0) {
                    const auto b = static_cast<std::size_t>(3 * k);
                    pos[static_cast<std::size_t>(u)].x += step[b];
                    pos[static_cast<std::size_t>(u)].y += step[b + 1];
                    theta[static_cast<std::size_t>(u)] = wrap_pi(theta[static_cast<std::size_t>(u)] + step[b + 2]);
                    max_dp = std::max({max_dp, std::abs(step[b]), std::abs(step[b + 1]), std::abs(step[b + 2]) * 500.0});
                }
            }
            if (max_dp < 1e-3) break;
        }
    };

    auto compute_residuals = [&]() {
        std::vector<std::pair<double, double>> res;
        res.reserve(active.size());
        for (const auto& e : active) {
            const double tu = theta[static_cast<std::size_t>(e.from)];
            const double cu = std::cos(tu), su = std::sin(tu);
            const double et = std::hypot((pos[static_cast<std::size_t>(e.to)].x - pos[static_cast<std::size_t>(e.from)].x) - (cu * e.dx - su * e.dy),
                                         (pos[static_cast<std::size_t>(e.to)].y - pos[static_cast<std::size_t>(e.from)].y) - (su * e.dx + cu * e.dy));
            const double ea = std::abs(wrap_pi((theta[static_cast<std::size_t>(e.to)] - tu) - e.d_angle_deg * kDegToRad) * kRadToDeg);
            res.emplace_back(ea, et);
        }
        return res;
    };

    for (int rnd = 0; rnd < 3; ++rnd) {
        solve_angles();
        solve_se2();
        const auto res = compute_residuals();
        std::vector<std::pair<double, std::size_t>> cand_a, cand_t;
        for (std::size_t i = 0; i < res.size(); ++i) {
            if (res[i].first > kMaxAngResDeg) cand_a.emplace_back(res[i].first, i);
            else if (res[i].second > kMaxTransResPx) cand_t.emplace_back(res[i].second, i);
        }
        std::sort(cand_a.begin(), cand_a.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::sort(cand_t.begin(), cand_t.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

        auto try_drop = [&](const std::vector<std::pair<double, std::size_t>>& cands) {
            if (cands.empty()) return false;
            std::vector<std::pair<int, int>> pairs;
            pairs.reserve(active.size());
            for (const auto& e : active) pairs.emplace_back(e.from, e.to);
            for (const auto& [_, idx] : cands) {
                if (idx < active.size() &&
                    is_component_connected_without(comp_nodes[dsu_find(active[idx].from)], pairs, idx, num_nodes)) {
                    active.erase(active.begin() + static_cast<std::ptrdiff_t>(idx));
                    return true;
                }
            }
            return false;
        };
        if (!try_drop(cand_a) && !try_drop(cand_t)) break;
    }

    if (out_p90_err_px != nullptr) {
        const auto final_res = compute_residuals();
        std::vector<double> tr_errs;
        for (const auto& [_, et] : final_res) tr_errs.push_back(et);
        *out_p90_err_px = tr_errs.empty() ? 0.0 : percentile(std::move(tr_errs), 90.0);
    }
    if (out_kept_edges != nullptr) *out_kept_edges = active;

    std::vector<RigidPose2D> out(static_cast<std::size_t>(num_nodes));
    for (int u = 0; u < num_nodes; ++u) {
        const auto ui = static_cast<std::size_t>(u);
        out[ui] = {pos[ui].x, pos[ui].y, normalize_angle_deg(theta[ui] * kRadToDeg)};
    }
    return out;
}

} // namespace petit::nav
