#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace petit::nav {

namespace {

inline std::uint8_t clamp_u8_f(float v) {
    if (!std::isfinite(v) || v <= 0.0f) {
        return 0;
    }
    if (v >= 255.0f) {
        return 255;
    }
    return static_cast<std::uint8_t>(v + 0.5f);
}

int next_pow2(int v) {
    int p = 1;
    while (p < v && p < (1 << 20)) {
        p <<= 1;
    }
    return p;
}

// 原地 1D radix-2 Cooley-Tukey FFT（inverse=true 时执行 1/N 归一化逆变换）。
void fft_1d(std::vector<std::complex<float>>& a, bool inverse) {
    const std::size_t n = a.size();
    if (n <= 1) {
        return;
    }
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }

    const double sign = inverse ? 2.0 : -2.0;
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = sign * kNavPi / static_cast<double>(len);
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
        for (auto& x : a) {
            x *= inv_n;
        }
    }
}

void fft_2d(std::vector<std::complex<float>>& buf, int w, int h, bool inverse) {
    std::vector<std::complex<float>> row(static_cast<std::size_t>(w));
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        std::copy_n(buf.begin() + static_cast<std::ptrdiff_t>(off), w, row.begin());
        fft_1d(row, inverse);
        std::copy_n(row.begin(), w, buf.begin() + static_cast<std::ptrdiff_t>(off));
    }
    std::vector<std::complex<float>> col(static_cast<std::size_t>(h));
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            col[static_cast<std::size_t>(y)] =
                buf[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                    static_cast<std::size_t>(x)];
        }
        fft_1d(col, inverse);
        for (int y = 0; y < h; ++y) {
            buf[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                static_cast<std::size_t>(x)] = col[static_cast<std::size_t>(y)];
        }
    }
}

// Hartley 点集归一化，避免大像素坐标导致 8x8 单应方程病态。
Mat3 normalize_points_4(const std::array<Vec2d, 4>& pts, std::array<Vec2d, 4>& out) {
    double cx = 0.0;
    double cy = 0.0;
    for (const auto& p : pts) {
        cx += p.x;
        cy += p.y;
    }
    cx *= 0.25;
    cy *= 0.25;
    double mean_dist = 0.0;
    for (const auto& p : pts) {
        mean_dist += std::hypot(p.x - cx, p.y - cy);
    }
    mean_dist *= 0.25;
    const double s = (mean_dist > 1e-9) ? (std::sqrt(2.0) / mean_dist) : 1.0;
    for (std::size_t i = 0; i < 4; ++i) {
        out[i] = {(pts[i].x - cx) * s, (pts[i].y - cy) * s};
    }
    Mat3 t{};
    t.m = {s, 0.0, -s * cx,
           0.0, s, -s * cy,
           0.0, 0.0, 1.0};
    return t;
}

Image ensure_gray8(const ImageView& view) {
    if (view.empty()) {
        return {};
    }
    if (view.channels() == 1) {
        return Image::from_view(view);
    }
    return to_gray8(view);
}

// 计算两张灰度图在给定 shift (cur 左上角相对 ref 左上角) 重叠区的 ZNCC。
double overlap_zncc(const ImageView& ref_gray,
                    const ImageView& cur_gray,
                    int shift_x,
                    int shift_y,
                    int stride,
                    int min_samples) {
    const int rx0 = std::max(0, shift_x);
    const int ry0 = std::max(0, shift_y);
    const int rx1 = std::min(ref_gray.width(), shift_x + cur_gray.width());
    const int ry1 = std::min(ref_gray.height(), shift_y + cur_gray.height());
    if (rx1 <= rx0 || ry1 <= ry0) {
        return -1.0;
    }
    const int st = std::max(1, stride);
    double sum_r = 0.0;
    double sum_c = 0.0;
    double sum_rr = 0.0;
    double sum_cc = 0.0;
    double sum_rc = 0.0;
    int count = 0;

    for (int ry = ry0; ry < ry1; ry += st) {
        const std::uint8_t* rrow = ref_gray.row(ry);
        const std::uint8_t* crow = cur_gray.row(ry - shift_y);
        for (int rx = rx0; rx < rx1; rx += st) {
            const double rv = static_cast<double>(rrow[rx]);
            const double cv = static_cast<double>(crow[rx - shift_x]);
            sum_r += rv;
            sum_c += cv;
            sum_rr += rv * rv;
            sum_cc += cv * cv;
            sum_rc += rv * cv;
            ++count;
        }
    }
    if (count < min_samples) {
        return -1.0;
    }
    const double n = static_cast<double>(count);
    const double var_r = sum_rr - (sum_r * sum_r) / n;
    const double var_c = sum_cc - (sum_c * sum_c) / n;
    if (var_r <= 1e-6 || var_c <= 1e-6) {
        return 0.0;
    }
    const double cov = sum_rc - (sum_r * sum_c) / n;
    return std::clamp(cov / std::sqrt(var_r * var_c), -1.0, 1.0);
}

double subpixel_parabola(float v_prev, float v_curr, float v_next) {
    const double denom = static_cast<double>(v_prev) - 2.0 * static_cast<double>(v_curr) +
                         static_cast<double>(v_next);
    if (std::abs(denom) < 1e-9) {
        return 0.0;
    }
    return std::clamp(0.5 * (static_cast<double>(v_prev) - static_cast<double>(v_next)) / denom,
                      -0.5, 0.5);
}

std::uint32_t fnv1a_32(std::string_view data) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : data) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

std::string u32_to_hex(std::uint32_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(8, '0');
    for (int i = 7; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[v & 0xFu];
        v >>= 4;
    }
    return out;
}

} // namespace

bool invert_mat3(const Mat3& h, Mat3& out_inv) {
    const double a = h.m[0], b = h.m[1], c = h.m[2];
    const double d = h.m[3], e = h.m[4], f = h.m[5];
    const double g = h.m[6], k = h.m[7], l = h.m[8];

    const double c00 = e * l - f * k;
    const double c01 = -(d * l - f * g);
    const double c02 = d * k - e * g;
    const double det = a * c00 + b * c01 + c * c02;
    if (!std::isfinite(det) || std::abs(det) <= 1e-12) {
        return false;
    }
    const double inv_det = 1.0 / det;
    out_inv.m[0] = c00 * inv_det;
    out_inv.m[1] = -(b * l - c * k) * inv_det;
    out_inv.m[2] = (b * f - c * e) * inv_det;
    out_inv.m[3] = c01 * inv_det;
    out_inv.m[4] = (a * l - c * g) * inv_det;
    out_inv.m[5] = -(a * f - c * d) * inv_det;
    out_inv.m[6] = c02 * inv_det;
    out_inv.m[7] = -(a * k - b * g) * inv_det;
    out_inv.m[8] = (a * e - b * d) * inv_det;
    return true;
}

Result<Mat3> solve_homography_4pt(const std::array<Vec2d, 4>& src,
                                  const std::array<Vec2d, 4>& dst) {
    std::array<Vec2d, 4> sn{};
    std::array<Vec2d, 4> dn{};
    const Mat3 t_src = normalize_points_4(src, sn);
    const Mat3 t_dst = normalize_points_4(dst, dn);
    Mat3 t_dst_inv{};
    if (!invert_mat3(t_dst, t_dst_inv)) {
        return Result<Mat3>::failure("solve_homography_4pt: 目标点集退化");
    }

    // 8x9 增广矩阵求解 A * h = b（令 h[8] = 1）。
    std::array<std::array<double, 9>, 8> aug{};
    for (std::size_t i = 0; i < 4; ++i) {
        const double x = sn[i].x;
        const double y = sn[i].y;
        const double u = dn[i].x;
        const double v = dn[i].y;
        aug[2 * i] = {x, y, 1.0, 0.0, 0.0, 0.0, -u * x, -u * y, u};
        aug[2 * i + 1] = {0.0, 0.0, 0.0, x, y, 1.0, -v * x, -v * y, v};
    }

    for (std::size_t col = 0; col < 8; ++col) {
        std::size_t pivot = col;
        double best = std::abs(aug[col][col]);
        for (std::size_t r = col + 1; r < 8; ++r) {
            const double val = std::abs(aug[r][col]);
            if (val > best) {
                best = val;
                pivot = r;
            }
        }
        if (!std::isfinite(best) || best <= 1e-12) {
            return Result<Mat3>::failure("solve_homography_4pt: 四点共线或方程奇异");
        }
        if (pivot != col) {
            std::swap(aug[pivot], aug[col]);
        }
        const double diag = aug[col][col];
        for (std::size_t c = col; c < 9; ++c) {
            aug[col][c] /= diag;
        }
        for (std::size_t r = 0; r < 8; ++r) {
            if (r == col) {
                continue;
            }
            const double factor = aug[r][col];
            if (factor == 0.0) {
                continue;
            }
            for (std::size_t c = col; c < 9; ++c) {
                aug[r][c] -= factor * aug[col][c];
            }
        }
    }

    Mat3 hn{};
    hn.m = {aug[0][8], aug[1][8], aug[2][8],
            aug[3][8], aug[4][8], aug[5][8],
            aug[6][8], aug[7][8], 1.0};
    Mat3 h = t_dst_inv * hn * t_src;
    if (std::abs(h.m[8]) > 1e-12) {
        const double inv = 1.0 / h.m[8];
        for (double& v : h.m) {
            v *= inv;
        }
    }
    return Result<Mat3>::success(h);
}

Mat3 make_trapezoid_rect_homography(int width, int height, double top_inset_px) {
    if (width <= 2 || height <= 2 || !std::isfinite(top_inset_px) || std::abs(top_inset_px) < 1e-6) {
        return Mat3::identity();
    }
    const double max_inset = static_cast<double>(width) * 0.40;
    const double inset = std::clamp(top_inset_px, -max_inset, max_inset);
    const double wm = static_cast<double>(width - 1);
    const double hm = static_cast<double>(height - 1);
    const std::array<Vec2d, 4> src{
        Vec2d{inset, 0.0},
        Vec2d{wm - inset, 0.0},
        Vec2d{wm, hm},
        Vec2d{0.0, hm},
    };
    const std::array<Vec2d, 4> dst{
        Vec2d{0.0, 0.0},
        Vec2d{wm, 0.0},
        Vec2d{wm, hm},
        Vec2d{0.0, hm},
    };
    const auto solved = solve_homography_4pt(src, dst);
    return solved.ok() ? solved.value : Mat3::identity();
}

Mat3 default_mobile_map_homography(int width, int height, double top_inset_ratio) {
    const double ratio = std::clamp(top_inset_ratio, 0.0, 0.25);
    return make_trapezoid_rect_homography(width, height, static_cast<double>(width) * ratio);
}

Image warp_perspective_bgr(const ImageView& src,
                           const Mat3& h_src_to_dst,
                           int dst_w,
                           int dst_h,
                           Vec3f border_bgr) {
    if (src.empty() || dst_w <= 0 || dst_h <= 0) {
        return {};
    }
    Mat3 h_inv{};
    if (!invert_mat3(h_src_to_dst, h_inv)) {
        return {};
    }
    const int ch = src.channels();
    const int sw = src.width();
    const int sh = src.height();
    Image dst(dst_w, dst_h, ch, 0);

    const std::uint8_t border[4] = {
        clamp_u8_f(static_cast<float>(border_bgr.b)),
        clamp_u8_f(static_cast<float>(border_bgr.g)),
        clamp_u8_f(static_cast<float>(border_bgr.r)),
        255,
    };

    const float h0 = static_cast<float>(h_inv.m[0]);
    const float h1 = static_cast<float>(h_inv.m[1]);
    const float h2 = static_cast<float>(h_inv.m[2]);
    const float h3 = static_cast<float>(h_inv.m[3]);
    const float h4 = static_cast<float>(h_inv.m[4]);
    const float h5 = static_cast<float>(h_inv.m[5]);
    const float h6 = static_cast<float>(h_inv.m[6]);
    const float h7 = static_cast<float>(h_inv.m[7]);
    const float h8 = static_cast<float>(h_inv.m[8]);
    const float max_x = static_cast<float>(sw - 1);
    const float max_y = static_cast<float>(sh - 1);

    for (int y = 0; y < dst_h; ++y) {
        const float fy = static_cast<float>(y);
        float num_x = h1 * fy + h2;
        float num_y = h4 * fy + h5;
        float den = h7 * fy + h8;
        std::uint8_t* drow = dst.row(y);

        for (int x = 0; x < dst_w; ++x) {
            std::uint8_t* dp = drow + static_cast<std::size_t>(x) * static_cast<std::size_t>(ch);
            if (std::abs(den) < 1e-7f) {
                for (int k = 0; k < ch; ++k) {
                    dp[k] = border[k & 3];
                }
            } else {
                const float inv_w = 1.0f / den;
                const float sx = num_x * inv_w;
                const float sy = num_y * inv_w;
                if (sx < 0.0f || sy < 0.0f || sx > max_x || sy > max_y) {
                    for (int k = 0; k < ch; ++k) {
                        dp[k] = border[k & 3];
                    }
                } else {
                    const int x0 = static_cast<int>(sx);
                    const int y0 = static_cast<int>(sy);
                    const int x1 = std::min(x0 + 1, sw - 1);
                    const int y1 = std::min(y0 + 1, sh - 1);
                    const float wx = sx - static_cast<float>(x0);
                    const float wy = sy - static_cast<float>(y0);
                    const float w00 = (1.0f - wx) * (1.0f - wy);
                    const float w10 = wx * (1.0f - wy);
                    const float w01 = (1.0f - wx) * wy;
                    const float w11 = wx * wy;
                    const std::uint8_t* r0 = src.row(y0);
                    const std::uint8_t* r1 = src.row(y1);
                    const std::uint8_t* p00 = r0 + static_cast<std::size_t>(x0) * static_cast<std::size_t>(ch);
                    const std::uint8_t* p10 = r0 + static_cast<std::size_t>(x1) * static_cast<std::size_t>(ch);
                    const std::uint8_t* p01 = r1 + static_cast<std::size_t>(x0) * static_cast<std::size_t>(ch);
                    const std::uint8_t* p11 = r1 + static_cast<std::size_t>(x1) * static_cast<std::size_t>(ch);
                    for (int k = 0; k < ch; ++k) {
                        const float v = w00 * p00[k] + w10 * p10[k] + w01 * p01[k] + w11 * p11[k];
                        dp[k] = clamp_u8_f(v);
                    }
                }
            }
            num_x += h0;
            num_y += h3;
            den += h6;
        }
    }
    return dst;
}

PhaseCorrelateResult phase_correlate(const ImageView& ref_in, const ImageView& cur_in) {
    PhaseCorrelateResult out{};
    if (ref_in.empty() || cur_in.empty()) {
        return out;
    }
    const int cw = std::min(ref_in.width(), cur_in.width());
    const int ch = std::min(ref_in.height(), cur_in.height());
    if (cw < 8 || ch < 8) {
        return out;
    }

    Image ref_g = ensure_gray8(ref_in.subview({0, 0, cw, ch}));
    Image cur_g = ensure_gray8(cur_in.subview({0, 0, cw, ch}));

    // 限制 FFT 单边 <= 256，保证 ARM64 实时帧率；超限时先 INTER_AREA 缩放并按比例回算位移。
    constexpr int kMaxSide = 256;
    double scale_x = 1.0;
    double scale_y = 1.0;
    if (cw > kMaxSide || ch > kMaxSide) {
        const double ratio = static_cast<double>(kMaxSide) / static_cast<double>(std::max(cw, ch));
        const int rw = std::max(8, static_cast<int>(std::lround(cw * ratio)));
        const int rh = std::max(8, static_cast<int>(std::lround(ch * ratio)));
        ref_g = resize(ref_g.view(), rw, rh, InterpMode::Area);
        cur_g = resize(cur_g.view(), rw, rh, InterpMode::Area);
        scale_x = static_cast<double>(cw) / static_cast<double>(rw);
        scale_y = static_cast<double>(ch) / static_cast<double>(rh);
    }

    const int w = ref_g.width();
    const int h = ref_g.height();
    const int fw = std::max(16, next_pow2(w));
    const int fh = std::max(16, next_pow2(h));

    double mean_r = 0.0;
    double mean_c = 0.0;
    const std::size_t pix = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* rr = ref_g.row(y);
        const std::uint8_t* cr = cur_g.row(y);
        for (int x = 0; x < w; ++x) {
            mean_r += rr[x];
            mean_c += cr[x];
        }
    }
    mean_r /= static_cast<double>(pix);
    mean_c /= static_cast<double>(pix);

    std::vector<float> hx(static_cast<std::size_t>(w), 1.0f);
    std::vector<float> hy(static_cast<std::size_t>(h), 1.0f);
    if (w > 1) {
        for (int x = 0; x < w; ++x) {
            hx[static_cast<std::size_t>(x)] = static_cast<float>(
                0.5 * (1.0 - std::cos(2.0 * kNavPi * static_cast<double>(x) / static_cast<double>(w - 1))));
        }
    }
    if (h > 1) {
        for (int y = 0; y < h; ++y) {
            hy[static_cast<std::size_t>(y)] = static_cast<float>(
                0.5 * (1.0 - std::cos(2.0 * kNavPi * static_cast<double>(y) / static_cast<double>(h - 1))));
        }
    }

    const std::size_t fsz = static_cast<std::size_t>(fw) * static_cast<std::size_t>(fh);
    std::vector<std::complex<float>> fr(fsz, {0.0f, 0.0f});
    std::vector<std::complex<float>> fc(fsz, {0.0f, 0.0f});
    double energy_r = 0.0;
    double energy_c = 0.0;

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* rr = ref_g.row(y);
        const std::uint8_t* cr = cur_g.row(y);
        const float wy = hy[static_cast<std::size_t>(y)];
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(fw);
        for (int x = 0; x < w; ++x) {
            const float win = wy * hx[static_cast<std::size_t>(x)];
            const float vr = static_cast<float>(rr[x] - mean_r) * win;
            const float vc = static_cast<float>(cr[x] - mean_c) * win;
            fr[off + static_cast<std::size_t>(x)] = {vr, 0.0f};
            fc[off + static_cast<std::size_t>(x)] = {vc, 0.0f};
            energy_r += static_cast<double>(vr) * vr;
            energy_c += static_cast<double>(vc) * vc;
        }
    }

    if (energy_r < 1e-3 || energy_c < 1e-3) {
        return out;
    }

    fft_2d(fr, fw, fh, false);
    fft_2d(fc, fw, fh, false);

    // CPS = conj(F_ref) * F_cur / (|...| + eps)：当 cur(x,y) = ref(x-dx, y-dy) 时，
    // IFFT 峰值精确位于 (dx mod fw, dy mod fh)。
    constexpr float kEps = 1e-6f;
    for (std::size_t i = 0; i < fsz; ++i) {
        const auto cross = std::conj(fr[i]) * fc[i];
        const float mag = std::abs(cross);
        fr[i] = (mag > kEps) ? (cross / mag) : std::complex<float>{0.0f, 0.0f};
    }

    fft_2d(fr, fw, fh, true);

    int peak_x = 0;
    int peak_y = 0;
    float peak_val = -1e30f;
    for (int y = 0; y < fh; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(fw);
        for (int x = 0; x < fw; ++x) {
            const float v = fr[off + static_cast<std::size_t>(x)].real();
            if (v > peak_val) {
                peak_val = v;
                peak_x = x;
                peak_y = y;
            }
        }
    }

    auto sample_real = [&](int x, int y) {
        const int wx = (x % fw + fw) % fw;
        const int wy = (y % fh + fh) % fh;
        return fr[static_cast<std::size_t>(wy) * static_cast<std::size_t>(fw) +
                  static_cast<std::size_t>(wx)]
            .real();
    };

    const double sub_x = subpixel_parabola(sample_real(peak_x - 1, peak_y),
                                           peak_val,
                                           sample_real(peak_x + 1, peak_y));
    const double sub_y = subpixel_parabola(sample_real(peak_x, peak_y - 1),
                                           peak_val,
                                           sample_real(peak_x, peak_y + 1));

    double dx = static_cast<double>(peak_x) + sub_x;
    double dy = static_cast<double>(peak_y) + sub_y;
    if (dx > static_cast<double>(fw) * 0.5) {
        dx -= static_cast<double>(fw);
    }
    if (dy > static_cast<double>(fh) * 0.5) {
        dy -= static_cast<double>(fh);
    }

    // 累加主峰 5x5 邻域正能量作为稳健响应强度（对齐 cv::phaseCorrelate response）。
    double peak_sum = 0.0;
    for (int oy = -2; oy <= 2; ++oy) {
        for (int ox = -2; ox <= 2; ++ox) {
            const float v = sample_real(peak_x + ox, peak_y + oy);
            if (v > 0.0f) {
                peak_sum += static_cast<double>(v);
            }
        }
    }

    out.dx = dx * scale_x;
    out.dy = dy * scale_y;
    out.response = std::clamp(peak_sum, 0.0, 1.0);
    out.valid = std::isfinite(out.dx) && std::isfinite(out.dy) && peak_val > 0.0f;
    return out;
}

TileRegResult register_tile_pair(const ImageView& ref_bgr,
                                 const ImageView& cur_bgr,
                                 Vec2d hint_shift,
                                 int refine_radius_px,
                                 const FeatureMatchCallback& feature_cb) {
    TileRegResult res{};
    if (ref_bgr.empty() || cur_bgr.empty()) {
        return res;
    }
    const Image ref_g = ensure_gray8(ref_bgr);
    const Image cur_g = ensure_gray8(cur_bgr);

    const int hx = static_cast<int>(std::lround(hint_shift.x));
    const int hy = static_cast<int>(std::lround(hint_shift.y));
    const int min_ov_samples = 64;

    double best_dx = hint_shift.x;
    double best_dy = hint_shift.y;
    double best_ncc = overlap_zncc(ref_g.view(), cur_g.view(), hx, hy, 2, min_ov_samples);

    // 1. 在初始预测重叠区内执行 Hann 相位相关。
    const int rx0 = std::max(0, hx);
    const int ry0 = std::max(0, hy);
    const int rx1 = std::min(ref_g.width(), hx + cur_g.width());
    const int ry1 = std::min(ref_g.height(), hy + cur_g.height());
    const int ov_w = rx1 - rx0;
    const int ov_h = ry1 - ry0;
    if (ov_w >= 24 && ov_h >= 24) {
        const ImageView rov = ref_g.subview({rx0, ry0, ov_w, ov_h});
        const ImageView cov = cur_g.subview({rx0 - hx, ry0 - hy, ov_w, ov_h});
        const auto pc = phase_correlate(rov, cov);
        if (pc.valid) {
            // cur_ov(x,y) = ref_ov(x + ex, y + ey) => pc = (-ex, -ey)
            const double cand_x = static_cast<double>(hx) - pc.dx;
            const double cand_y = static_cast<double>(hy) - pc.dy;
            const double ncc = overlap_zncc(ref_g.view(), cur_g.view(),
                                            static_cast<int>(std::lround(cand_x)),
                                            static_cast<int>(std::lround(cand_y)),
                                            2, min_ov_samples);
            if (ncc > best_ncc) {
                best_ncc = ncc;
                best_dx = cand_x;
                best_dy = cand_y;
            }
        }
    }

    // 2. 低置信度或大偏移时尝试外部特征匹配回调（例如 MaaFramework FeatureMatch）。
    bool used_feat = false;
    if (feature_cb && best_ncc < 0.60) {
        if (const auto feat = feature_cb(ref_bgr, cur_bgr); feat.has_value()) {
            const double ncc = overlap_zncc(ref_g.view(), cur_g.view(),
                                            static_cast<int>(std::lround(feat->x)),
                                            static_cast<int>(std::lround(feat->y)),
                                            2, min_ov_samples);
            if (ncc > best_ncc) {
                best_ncc = ncc;
                best_dx = feat->x;
                best_dy = feat->y;
                used_feat = true;
            }
        }
    }

    // 3. 由粗到精局部 ZNCC 精化（stride 2 -> stride 1）。
    const int rad = std::clamp(refine_radius_px, 0, 64);
    int cx = static_cast<int>(std::lround(best_dx));
    int cy = static_cast<int>(std::lround(best_dy));
    if (rad > 0) {
        const int eval_stride = (std::min(ref_g.width(), cur_g.width()) >= 320) ? 4 : 2;
        int coarse_x = cx;
        int coarse_y = cy;
        double coarse_ncc = best_ncc;
        for (int dy = -rad; dy <= rad; dy += 2) {
            for (int dx = -rad; dx <= rad; dx += 2) {
                const double s = overlap_zncc(ref_g.view(), cur_g.view(),
                                              cx + dx, cy + dy, eval_stride, min_ov_samples);
                if (s > coarse_ncc) {
                    coarse_ncc = s;
                    coarse_x = cx + dx;
                    coarse_y = cy + dy;
                }
            }
        }
        int fine_x = coarse_x;
        int fine_y = coarse_y;
        double fine_ncc = overlap_zncc(ref_g.view(), cur_g.view(), fine_x, fine_y, 1, min_ov_samples);
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0) {
                    continue;
                }
                const double s = overlap_zncc(ref_g.view(), cur_g.view(),
                                              coarse_x + dx, coarse_y + dy, 1, min_ov_samples);
                if (s > fine_ncc) {
                    fine_ncc = s;
                    fine_x = coarse_x + dx;
                    fine_y = coarse_y + dy;
                }
            }
        }
        best_dx = static_cast<double>(fine_x);
        best_dy = static_cast<double>(fine_y);
        best_ncc = fine_ncc;
    } else {
        best_ncc = overlap_zncc(ref_g.view(), cur_g.view(), cx, cy, 1, min_ov_samples);
    }

    res.dx = best_dx;
    res.dy = best_dy;
    res.ncc = best_ncc;
    res.used_feature_cb = used_feat;
    res.ok = best_ncc > 0.0;
    return res;
}

Result<StitchResult> stitch_panorama_serpentine(const std::vector<StitchTileInput>& tiles,
                                                const StitchConfig& cfg) {
    if (tiles.empty()) {
        return Result<StitchResult>::failure("stitch_panorama_serpentine: 输入瓦片为空");
    }
    if (cfg.use_advanced_graph_stitch || cfg.apply_spherical_unwarp) {
        AdvancedStitchConfig acfg{};
        acfg.apply_spherical_unwarp = cfg.apply_spherical_unwarp;
        acfg.min_overlap_ncc = std::clamp(cfg.min_pair_ncc, 0.25, 0.85);
        return stitch_panorama_grid_advanced(tiles, acfg);
    }

    std::vector<Image> prepped(tiles.size());
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        if (tiles[i].bgr.empty()) {
            return Result<StitchResult>::failure("stitch_panorama_serpentine: 存在空瓦片");
        }
        Image bgr = (tiles[i].bgr.channels() == 3) ? tiles[i].bgr : to_bgr24(tiles[i].bgr.view());
        if (cfg.apply_rectify) {
            bgr = warp_perspective_bgr(bgr.view(), cfg.h_rect, bgr.width(), bgr.height());
            if (bgr.empty()) {
                return Result<StitchResult>::failure("stitch_panorama_serpentine: 透视拉正矩阵奇异");
            }
        }
        prepped[i] = std::move(bgr);
    }

    // 按蛇形顺序排列待拼接瓦片（偶数行从左到右，奇数行从右到左）。
    std::vector<std::size_t> order(tiles.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (tiles[a].grid_row != tiles[b].grid_row) {
            return tiles[a].grid_row < tiles[b].grid_row;
        }
        const bool rev = (tiles[a].grid_row % 2) != 0;
        return rev ? (tiles[a].grid_col > tiles[b].grid_col)
                   : (tiles[a].grid_col < tiles[b].grid_col);
    });

    const double overlap = std::clamp(cfg.expected_overlap_ratio, 0.10, 0.85);
    std::vector<Vec2d> pos(tiles.size(), {0.0, 0.0});
    std::vector<bool> placed(tiles.size(), false);
    placed[order[0]] = true;

    double min_ncc = 1.0;
    double sum_ncc = 0.0;
    int pair_count = 0;

    for (std::size_t oi = 1; oi < order.size(); ++oi) {
        const std::size_t idx = order[oi];
        const auto& cur_in = tiles[idx];

        // 优先收集曼哈顿距离为 1 的已放置邻居；若无则退化到最近已放置瓦片。
        std::vector<std::size_t> neighbors;
        int best_mdist = std::numeric_limits<int>::max();
        for (std::size_t prev_oi = 0; prev_oi < oi; ++prev_oi) {
            const std::size_t pidx = order[prev_oi];
            if (!placed[pidx]) {
                continue;
            }
            const int md = std::abs(cur_in.grid_col - tiles[pidx].grid_col) +
                           std::abs(cur_in.grid_row - tiles[pidx].grid_row);
            if (md == 1) {
                neighbors.push_back(pidx);
            } else if (neighbors.empty() && md < best_mdist) {
                best_mdist = md;
            }
        }
        if (neighbors.empty()) {
            for (std::size_t prev_oi = 0; prev_oi < oi; ++prev_oi) {
                const std::size_t pidx = order[prev_oi];
                const int md = std::abs(cur_in.grid_col - tiles[pidx].grid_col) +
                               std::abs(cur_in.grid_row - tiles[pidx].grid_row);
                if (md == best_mdist) {
                    neighbors.push_back(pidx);
                    break;
                }
            }
        }

        double w_sum = 0.0;
        double acc_x = 0.0;
        double acc_y = 0.0;
        double local_best_ncc = -1.0;

        for (std::size_t nidx : neighbors) {
            const double step_x = static_cast<double>(prepped[nidx].width()) * (1.0 - overlap);
            const double step_y = static_cast<double>(prepped[nidx].height()) * (1.0 - overlap);
            const Vec2d hint{
                static_cast<double>(cur_in.grid_col - tiles[nidx].grid_col) * step_x,
                static_cast<double>(cur_in.grid_row - tiles[nidx].grid_row) * step_y,
            };
            const auto reg = register_tile_pair(prepped[nidx].view(), prepped[idx].view(),
                                                hint, cfg.refine_radius_px, cfg.feature_cb);
            local_best_ncc = std::max(local_best_ncc, reg.ncc);
            if (reg.ncc >= cfg.min_pair_ncc) {
                const double w = std::max(0.01, reg.ncc);
                acc_x += (pos[nidx].x + reg.dx) * w;
                acc_y += (pos[nidx].y + reg.dy) * w;
                w_sum += w;
                min_ncc = std::min(min_ncc, reg.ncc);
                sum_ncc += reg.ncc;
                ++pair_count;
            }
        }

        if (w_sum <= 0.0) {
            return Result<StitchResult>::failure(
                "stitch_panorama_serpentine: 瓦片配准 NCC 低于阈值 (" +
                std::to_string(local_best_ncc) + " < " + std::to_string(cfg.min_pair_ncc) + ")");
        }
        pos[idx] = {acc_x / w_sum, acc_y / w_sum};
        placed[idx] = true;
    }

    double min_x = 1e18;
    double min_y = 1e18;
    double max_x = -1e18;
    double max_y = -1e18;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        min_x = std::min(min_x, pos[i].x);
        min_y = std::min(min_y, pos[i].y);
        max_x = std::max(max_x, pos[i].x + static_cast<double>(prepped[i].width()));
        max_y = std::max(max_y, pos[i].y + static_cast<double>(prepped[i].height()));
    }

    const int ox_shift = static_cast<int>(std::floor(min_x));
    const int oy_shift = static_cast<int>(std::floor(min_y));
    const int out_w = static_cast<int>(std::ceil(max_x)) - ox_shift;
    const int out_h = static_cast<int>(std::ceil(max_y)) - oy_shift;
    constexpr int kMaxPanoDim = 8192;
    if (out_w <= 0 || out_h <= 0 || out_w > kMaxPanoDim || out_h > kMaxPanoDim) {
        return Result<StitchResult>::failure("stitch_panorama_serpentine: 拼接画布尺寸越界");
    }

    const std::size_t npix = static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h);
    std::vector<float> acc_b(npix, 0.0f);
    std::vector<float> acc_g(npix, 0.0f);
    std::vector<float> acc_r(npix, 0.0f);
    std::vector<float> acc_w(npix, 0.0f);
    // 玩家掩膜像素写入兜底缓冲，仅当该处无其他重叠瓦片覆盖时使用。
    std::vector<float> fb_b;
    std::vector<float> fb_g;
    std::vector<float> fb_r;
    std::vector<float> fb_w;

    bool has_any_mask = false;
    for (const auto& t : tiles) {
        if (t.player_mask_rect.has_value() && !t.player_mask_rect->empty()) {
            has_any_mask = true;
            break;
        }
    }
    if (has_any_mask) {
        fb_b.assign(npix, 0.0f);
        fb_g.assign(npix, 0.0f);
        fb_r.assign(npix, 0.0f);
        fb_w.assign(npix, 0.0f);
    }

    const float feather = static_cast<float>(std::max(1, cfg.feather_px));
    StitchResult result{};
    result.tile_origins_px.resize(tiles.size());

    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const int tx0 = static_cast<int>(std::lround(pos[i].x)) - ox_shift;
        const int ty0 = static_cast<int>(std::lround(pos[i].y)) - oy_shift;
        result.tile_origins_px[i] = {static_cast<double>(tx0), static_cast<double>(ty0)};

        const Image& im = prepped[i];
        const int tw = im.width();
        const int th = im.height();
        const Rect mask_r = tiles[i].player_mask_rect.value_or(Rect{});

        std::vector<float> wx_tab(static_cast<std::size_t>(tw));
        for (int x = 0; x < tw; ++x) {
            const int d = std::min(x, tw - 1 - x) + 1;
            wx_tab[static_cast<std::size_t>(x)] = std::clamp(static_cast<float>(d) / feather, 0.01f, 1.0f);
        }

        for (int y = 0; y < th; ++y) {
            const int dy = ty0 + y;
            if (dy < 0 || dy >= out_h) {
                continue;
            }
            const int d_edge_y = std::min(y, th - 1 - y) + 1;
            const float wy = std::clamp(static_cast<float>(d_edge_y) / feather, 0.01f, 1.0f);
            const std::uint8_t* srow = im.row(y);
            const auto dst_row_off = static_cast<std::size_t>(dy) * static_cast<std::size_t>(out_w);
            const bool y_in_mask = !mask_r.empty() && y >= mask_r.y && y < mask_r.bottom();

            for (int x = 0; x < tw; ++x) {
                const int dx = tx0 + x;
                if (dx < 0 || dx >= out_w) {
                    continue;
                }
                const float w = wy * wx_tab[static_cast<std::size_t>(x)];
                const std::uint8_t* sp = srow + static_cast<std::size_t>(x) * 3u;
                const auto didx = dst_row_off + static_cast<std::size_t>(dx);
                if (y_in_mask && x >= mask_r.x && x < mask_r.right()) {
                    fb_b[didx] += static_cast<float>(sp[0]) * w;
                    fb_g[didx] += static_cast<float>(sp[1]) * w;
                    fb_r[didx] += static_cast<float>(sp[2]) * w;
                    fb_w[didx] += w;
                } else {
                    acc_b[didx] += static_cast<float>(sp[0]) * w;
                    acc_g[didx] += static_cast<float>(sp[1]) * w;
                    acc_r[didx] += static_cast<float>(sp[2]) * w;
                    acc_w[didx] += w;
                }
            }
        }
    }

    Image pano(out_w, out_h, PixelFormat::BGR24, 0);
    for (int y = 0; y < out_h; ++y) {
        std::uint8_t* drow = pano.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w);
        for (int x = 0; x < out_w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            std::uint8_t* dp = drow + static_cast<std::size_t>(x) * 3u;
            if (acc_w[idx] > 0.0f) {
                const float inv = 1.0f / acc_w[idx];
                dp[0] = clamp_u8_f(acc_b[idx] * inv);
                dp[1] = clamp_u8_f(acc_g[idx] * inv);
                dp[2] = clamp_u8_f(acc_r[idx] * inv);
            } else if (has_any_mask && fb_w[idx] > 0.0f) {
                const float inv = 1.0f / fb_w[idx];
                dp[0] = clamp_u8_f(fb_b[idx] * inv);
                dp[1] = clamp_u8_f(fb_g[idx] * inv);
                dp[2] = clamp_u8_f(fb_r[idx] * inv);
            }
        }
    }

    result.panorama_bgr = std::move(pano);
    result.origin_px_x = static_cast<double>(-ox_shift);
    result.origin_px_y = static_cast<double>(-oy_shift);
    result.min_pair_ncc = (pair_count > 0) ? min_ncc : 1.0;
    result.mean_pair_ncc = (pair_count > 0) ? (sum_ncc / static_cast<double>(pair_count)) : 1.0;
    result.stitched_count = static_cast<int>(tiles.size());
    return Result<StitchResult>::success(std::move(result));
}

std::uint64_t compute_dhash64(const ImageView& img) {
    if (img.empty()) {
        return 0;
    }
    const Image gray = ensure_gray8(img);
    const Image small = resize(gray.view(), 9, 8, InterpMode::Area);
    std::uint64_t hash = 0;
    int bit = 0;
    for (int y = 0; y < 8; ++y) {
        const std::uint8_t* row = small.row(y);
        for (int x = 0; x < 8; ++x) {
            if (row[x] < row[x + 1]) {
                hash |= (std::uint64_t{1} << bit);
            }
            ++bit;
        }
    }
    return hash;
}

std::string dhash64_to_hex(std::uint64_t hash) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[hash & 0xFu];
        hash >>= 4;
    }
    return out;
}

int hamming_distance64(std::uint64_t a, std::uint64_t b) {
    std::uint64_t x = a ^ b;
    int count = 0;
    while (x != 0) {
        x &= (x - 1);
        ++count;
    }
    return count;
}

std::string slugify_island_name(std::string_view name) {
    std::string slug;
    slug.reserve(std::min<std::size_t>(name.size(), 48));
    bool prev_sep = false;
    bool has_non_ascii = false;
    for (unsigned char c : name) {
        if (c >= 'a' && c <= 'z') {
            slug.push_back(static_cast<char>(c));
            prev_sep = false;
        } else if (c >= 'A' && c <= 'Z') {
            slug.push_back(static_cast<char>(c - 'A' + 'a'));
            prev_sep = false;
        } else if (c >= '0' && c <= '9') {
            slug.push_back(static_cast<char>(c));
            prev_sep = false;
        } else if (c >= 0x80) {
            has_non_ascii = true;
        } else if (!slug.empty() && !prev_sep) {
            slug.push_back('_');
            prev_sep = true;
        }
        if (slug.size() >= 40) {
            break;
        }
    }
    while (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }
    if (slug.empty()) {
        if (has_non_ascii) {
            return "isle_" + u32_to_hex(fnv1a_32(name));
        }
        return "island";
    }
    if (has_non_ascii && slug.size() <= 32) {
        slug += "_" + u32_to_hex(fnv1a_32(name)).substr(0, 4);
    }
    return slug;
}

std::string make_island_id(std::string_view planet_name_ocr, std::string_view center_dhash_hex) {
    const std::string slug = slugify_island_name(planet_name_ocr);
    std::string clean_hex;
    clean_hex.reserve(16);
    for (unsigned char c : center_dhash_hex) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
            clean_hex.push_back(static_cast<char>(c));
        } else if (c >= 'A' && c <= 'F') {
            clean_hex.push_back(static_cast<char>(c - 'A' + 'a'));
        }
        if (clean_hex.size() >= 12) {
            break;
        }
    }
    if (clean_hex.empty()) {
        clean_hex = "00000000";
    }
    std::string id = slug + "_" + clean_hex;
    if (id.size() > 96) {
        id.resize(96);
    }
    return id;
}

double compute_center_frame_ncc(const ImageView& a, const ImageView& b) {
    if (a.empty() || b.empty()) {
        return -1.0;
    }
    // 裁掉四周 10% HUD 边距后比较中心有效区域。
    auto crop_center = [](const ImageView& v) {
        const int mx = v.width() / 10;
        const int my = v.height() / 10;
        const int cw = std::max(1, v.width() - 2 * mx);
        const int ch = std::max(1, v.height() - 2 * my);
        return v.subview({mx, my, cw, ch});
    };
    Image ga = ensure_gray8(crop_center(a));
    Image gb = ensure_gray8(crop_center(b));
    if (ga.width() != gb.width() || ga.height() != gb.height()) {
        const int tw = std::min(ga.width(), gb.width());
        const int th = std::min(ga.height(), gb.height());
        if (ga.width() != tw || ga.height() != th) {
            ga = resize(ga.view(), tw, th, InterpMode::Area);
        }
        if (gb.width() != tw || gb.height() != th) {
            gb = resize(gb.view(), tw, th, InterpMode::Area);
        }
    }
    return overlap_zncc(ga.view(), gb.view(), 0, 0, 1, 4);
}

std::optional<std::pair<std::string, double>> match_cached_island_by_ncc(
    const ImageView& center_frame,
    const std::vector<std::pair<std::string, Image>>& candidates,
    double min_ncc) {
    if (center_frame.empty() || candidates.empty()) {
        return std::nullopt;
    }
    std::optional<std::pair<std::string, double>> best;
    for (const auto& [id, img] : candidates) {
        if (img.empty()) {
            continue;
        }
        const double score = compute_center_frame_ncc(center_frame, img.view());
        if (score >= min_ncc && (!best.has_value() || score > best->second)) {
            best = std::make_pair(id, score);
        }
    }
    return best;
}

namespace {

Image crop_center_gray72(const ImageView& v) {
    if (v.empty()) {
        return {};
    }
    const int w = v.width();
    const int h = v.height();
    if (std::min(w, h) < 24) {
        return ensure_gray8(v);
    }
    const int cw = std::max(8, static_cast<int>(std::lround(static_cast<double>(w) * 0.72)));
    const int ch = std::max(8, static_cast<int>(std::lround(static_cast<double>(h) * 0.72)));
    const int x0 = (w - cw) / 2;
    const int y0 = (h - ch) / 2;
    return ensure_gray8(v.subview({x0, y0, cw, ch}));
}

double buf_std_f32_local(const std::vector<float>& v) {
    if (v.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    for (float x : v) sum += static_cast<double>(x);
    const double m = sum / static_cast<double>(v.size());
    double acc = 0.0;
    for (float x : v) {
        const double d = static_cast<double>(x) - m;
        acc += d * d;
    }
    return std::sqrt(std::max(0.0, acc / static_cast<double>(v.size())));
}

double slide_ncc_angles_f32(const std::vector<float>& pano,
                            int pw,
                            int ph,
                            const std::vector<float>& query,
                            int qw,
                            int qh,
                            const std::vector<double>& angles_deg) {
    if (qw > pw || qh > ph || std::min(qw, qh) < 8) {
        return -1.0;
    }
    double best = -1.0;
    for (double ang : angles_deg) {
        const float* tpl_ptr = query.data();
        int tw = qw;
        int th = qh;
        std::vector<float> cropped;
        if (std::abs(ang) >= 1e-4) {
            const double rad = (-ang) * kDegToRad;
            const double c = std::cos(rad);
            const double s = std::sin(rad);
            const double cx = qw * 0.5;
            const double cy = qh * 0.5;
            Affine2x3 m_rot{};
            m_rot.a = {c, s, (1.0 - c) * cx - s * cy, -s, c, s * cx + (1.0 - c) * cy};
            const auto rot = detail::warp_affine_f32(query.data(), qw, qh, m_rot, qw, qh, 0.0f, false);
            const int px = std::max(2, static_cast<int>(std::ceil(qh * 0.5 * std::abs(std::sin(ang * kDegToRad)))));
            const int py = std::max(2, static_cast<int>(std::ceil(qw * 0.5 * std::abs(std::sin(ang * kDegToRad)))));
            if (qw - 2 * px < 12 || qh - 2 * py < 12) {
                continue;
            }
            tw = qw - 2 * px;
            th = qh - 2 * py;
            cropped.resize(static_cast<std::size_t>(tw * th));
            for (int y = 0; y < th; ++y) {
                std::memcpy(cropped.data() + static_cast<std::size_t>(y * tw),
                            rot.data() + static_cast<std::size_t>((py + y) * qw + px),
                            static_cast<std::size_t>(tw) * sizeof(float));
            }
            tpl_ptr = cropped.data();
        }
        if (tw > pw || th > ph) {
            continue;
        }
        int rw = 0, rh = 0;
        const auto resp = detail::match_template_ccoeff_normed_f32(
            pano.data(), pw, ph, tpl_ptr, tw, th, &rw, &rh);
        for (float val : resp) {
            if (std::isfinite(val)) {
                best = std::max(best, static_cast<double>(val));
            }
        }
    }
    return best;
}

std::optional<std::uint64_t> parse_dhash_hex64(std::string_view hex) {
    if (hex.size() != 16) {
        return std::nullopt;
    }
    std::uint64_t out = 0;
    for (unsigned char c : hex) {
        out <<= 4;
        if (c >= '0' && c <= '9') {
            out |= static_cast<std::uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            out |= static_cast<std::uint64_t>(10 + (c - 'a'));
        } else if (c >= 'A' && c <= 'F') {
            out |= static_cast<std::uint64_t>(10 + (c - 'A'));
        } else {
            return std::nullopt;
        }
    }
    return out;
}

std::string trim_ascii_ws(std::string_view sv) {
    std::size_t a = 0;
    std::size_t b = sv.size();
    while (a < b && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n')) ++a;
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n')) --b;
    return std::string(sv.substr(a, b - a));
}

} // namespace

double compute_highpass_center_ncc(const ImageView& a,
                                   const ImageView& b,
                                   double max_angle_deg) {
    if (a.empty() || b.empty()) {
        return -1.0;
    }
    const Image qa = crop_center_gray72(a);
    const Image gb_full = ensure_gray8(b);
    if (qa.empty() || gb_full.empty() || std::min(qa.width(), qa.height()) < 8 ||
        std::min(gb_full.width(), gb_full.height()) < 8) {
        return -1.0;
    }

    const double lim = std::max(0.0, max_angle_deg);
    double best = -1.0;

    // 1. 同尺度缩略图比对（原始灰度 + 去暗角对数同态高通，含小角度补偿）。
    auto eval_thumb_pair = [&](const Image& ref_g) {
        constexpr int kTw = 160;
        constexpr int kTh = 96;
        const Image qs = resize(qa.view(), kTw, kTh, InterpMode::Area);
        const Image rs = resize(ref_g.view(), kTw, kTh, InterpMode::Area);
        const double raw_ncc = overlap_zncc(rs.view(), qs.view(), 0, 0, 1, 16);
        if (std::isfinite(raw_ncc)) {
            best = std::max(best, raw_ncc);
        }
        const auto q_hp = compute_homomorphic_highpass(qs.view());
        const auto r_hp = compute_homomorphic_highpass(rs.view());
        if (buf_std_f32_local(q_hp) >= 0.12 && buf_std_f32_local(r_hp) >= 0.12) {
            best = std::max(best, detail::zncc_f32(r_hp.data(), q_hp.data(), q_hp.size(), nullptr, 16));
            if (lim >= 1.0) {
                std::vector<double> angs{-lim, lim};
                if (lim >= 3.0) {
                    angs.push_back(-lim * 0.5);
                    angs.push_back(lim * 0.5);
                }
                best = std::max(best, slide_ncc_angles_f32(r_hp, kTw, kTh, q_hp, kTw, kTh, angs));
            }
        }
    };

    const bool b_is_thumb = (gb_full.width() <= 200 && gb_full.height() <= 140);
    eval_thumb_pair(b_is_thumb ? gb_full : crop_center_gray72(b));

    // 2. 若 b 为更大全景图（pano_rect.png），在降采样全景上执行去暗角高通 ±max_angle_deg 滑窗匹配。
    if (gb_full.width() >= qa.width() && gb_full.height() >= qa.height() &&
        (gb_full.width() > qa.width() * 11 / 10 || gb_full.height() > qa.height() * 11 / 10)) {
        const double scale = std::min(1.0, 320.0 / static_cast<double>(std::max(gb_full.width(), gb_full.height())));
        const int pw = std::max(16, static_cast<int>(gb_full.width() * scale));
        const int ph = std::max(16, static_cast<int>(gb_full.height() * scale));
        const int qw = std::max(12, static_cast<int>(qa.width() * scale));
        const int qh = std::max(12, static_cast<int>(qa.height() * scale));
        if (qw <= pw && qh <= ph) {
            const Image ps = resize(gb_full.view(), pw, ph, InterpMode::Area);
            const Image qs = resize(qa.view(), qw, qh, InterpMode::Area);
            std::vector<double> angles{0.0};
            if (lim >= 1.0 && std::min(qw, qh) >= 28) {
                angles = {-lim, 0.0, lim};
            }
            const auto p_hp = compute_homomorphic_highpass(ps.view());
            const auto q_hp = compute_homomorphic_highpass(qs.view());
            if (buf_std_f32_local(p_hp) >= 0.12 && buf_std_f32_local(q_hp) >= 0.12) {
                best = std::max(best, slide_ncc_angles_f32(p_hp, pw, ph, q_hp, qw, qh, angles));
            }
            std::vector<float> p_raw(static_cast<std::size_t>(pw * ph));
            std::vector<float> q_raw(static_cast<std::size_t>(qw * qh));
            for (int y = 0; y < ph; ++y) {
                const std::uint8_t* r = ps.row(y);
                for (int x = 0; x < pw; ++x) p_raw[static_cast<std::size_t>(y * pw + x)] = static_cast<float>(r[x]);
            }
            for (int y = 0; y < qh; ++y) {
                const std::uint8_t* r = qs.row(y);
                for (int x = 0; x < qw; ++x) q_raw[static_cast<std::size_t>(y * qw + x)] = static_cast<float>(r[x]);
            }
            if (buf_std_f32_local(p_raw) >= 1.0 && buf_std_f32_local(q_raw) >= 1.0) {
                best = std::max(best, slide_ncc_angles_f32(p_raw, pw, ph, q_raw, qw, qh, {0.0}));
            }
        }
    }
    return best;
}

std::optional<std::pair<std::string, double>> match_existing_island_id_highpass(
    const ImageView& center_frame,
    std::string_view planet_name,
    const std::vector<IslandMatchCandidate>& candidates,
    const HighpassIslandMatchOptions& opts) {
    if (center_frame.empty() || candidates.empty()) {
        return std::nullopt;
    }
    const std::string trimmed_name = trim_ascii_ws(planet_name);
    const std::string target_slug = slugify_island_name(trimmed_name);
    const bool has_distinct_name =
        !trimmed_name.empty() && target_slug != "home" && target_slug != "island";
    const std::uint64_t query_dhash = compute_dhash64(center_frame);

    std::optional<std::pair<std::string, double>> best;
    double best_rank = -1.0;
    std::vector<std::pair<std::string, double>> same_name_entries;
    std::optional<std::pair<int, std::string>> dhash_fallback;

    for (const auto& cand : candidates) {
        if (cand.island_id.empty()) {
            continue;
        }
        const bool same_name = (slugify_island_name(trim_ascii_ws(cand.display_name)) == target_slug);
        double ncc = -1.0;
        if (!cand.center_thumb.empty()) {
            ncc = std::max(ncc, compute_highpass_center_ncc(center_frame, cand.center_thumb.view(), opts.max_angle_deg));
        }
        if (!cand.pano_image.empty()) {
            ncc = std::max(ncc, compute_highpass_center_ncc(center_frame, cand.pano_image.view(), opts.max_angle_deg));
        }
        if (same_name) {
            same_name_entries.emplace_back(cand.island_id, ncc);
        }
        if (ncc >= opts.ncc_thresh) {
            const double rank = ncc + (same_name ? 0.02 : 0.0);
            if (rank > best_rank) {
                best_rank = rank;
                best = std::make_pair(cand.island_id, ncc);
            }
            continue;
        }
        // 仅有元数据无底图/缩略图时，允许同名且低 dHash 汉明距离 (<=8) 兜底复用。
        if (same_name && ncc < 0.0) {
            if (const auto ch = parse_dhash_hex64(cand.center_dhash); ch.has_value()) {
                const int hd = hamming_distance64(query_dhash, *ch);
                if (hd <= opts.dhash_max_hamming &&
                    (!dhash_fallback.has_value() || hd < dhash_fallback->first)) {
                    dhash_fallback = std::make_pair(hd, cand.island_id);
                }
            }
        }
    }

    if (best.has_value()) {
        return best;
    }
    if (has_distinct_name && same_name_entries.size() == 1 &&
        same_name_entries[0].second >= opts.unique_same_name_thresh) {
        return same_name_entries[0];
    }
    if (dhash_fallback.has_value()) {
        return std::make_pair(dhash_fallback->second,
                              1.0 - static_cast<double>(dhash_fallback->first) / 64.0);
    }
    return std::nullopt;
}

} // namespace petit::nav
