#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace petit::nav {

namespace {

inline std::uint8_t clamp_u8_d(double v) {
    if (!std::isfinite(v) || v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return static_cast<std::uint8_t>(std::lround(v));
}

inline int reflect101(int i, int len) {
    if (len <= 1) return 0;
    const int period = 2 * (len - 1);
    int m = i % period;
    if (m < 0) m += period;
    return (m < len) ? m : (period - m);
}

// Keys 三次卷积核（a = -0.75，与 OpenCV INTER_CUBIC 一致）。
inline double keys_cubic_weight(double x) {
    constexpr double kA = -0.75;
    const double ax = std::abs(x);
    if (ax <= 1.0) return ((kA + 2.0) * ax - (kA + 3.0)) * ax * ax + 1.0;
    if (ax < 2.0) return ((kA * ax - 5.0 * kA) * ax + 8.0 * kA) * ax - 4.0 * kA;
    return 0.0;
}

struct UnwarpConsts {
    double r_px = 4200.0;
    double phi0 = 0.0;
    double h_rel = 0.35;
    double cos_p = 1.0;
    double sin_p = 0.0;
    double cos_c = 1.0;
    double sin_c = 0.0;
    double f_px = 1000.0;
    double v_off = 0.0;
    double cx = 640.0;
    double cy = 360.0;
};

UnwarpConsts make_unwarp_consts(const SphericalUnwarpSpec& spec) {
    UnwarpConsts c{};
    c.r_px = std::max(200.0, spec.R_px);
    c.phi0 = spec.phi0_deg * kDegToRad;
    c.h_rel = std::max(0.02, spec.h_rel);
    const double cp = spec.cam_pitch_deg * kDegToRad;
    c.cos_p = std::cos(c.phi0);
    c.sin_p = std::sin(c.phi0);
    c.cos_c = std::cos(cp);
    c.sin_c = std::sin(cp);
    c.f_px = c.r_px * c.h_rel * c.cos_c;
    c.v_off = c.f_px * std::tan(cp);
    c.cx = spec.cx;
    c.cy = spec.cy;
    return c;
}

void box_blur_1d_h(const float* src, float* dst, int w, int h, int radius) {
    if (radius <= 0) {
        std::memcpy(dst, src, static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * sizeof(float));
        return;
    }
    const double inv_k = 1.0 / static_cast<double>(2 * radius + 1);
    for (int y = 0; y < h; ++y) {
        const float* sr = src + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        float* dr = dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        double acc = 0.0;
        for (int k = -radius; k <= radius; ++k) acc += static_cast<double>(sr[reflect101(k, w)]);
        for (int x = 0; x < w; ++x) {
            dr[x] = static_cast<float>(acc * inv_k);
            acc += static_cast<double>(sr[reflect101(x + radius + 1, w)]) -
                   static_cast<double>(sr[reflect101(x - radius, w)]);
        }
    }
}

void box_blur_1d_v(const float* src, float* dst, int w, int h, int radius) {
    if (radius <= 0) {
        std::memcpy(dst, src, static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * sizeof(float));
        return;
    }
    const double inv_k = 1.0 / static_cast<double>(2 * radius + 1);
    const auto ws = static_cast<std::size_t>(w);
    std::vector<double> acc(ws, 0.0);
    for (int k = -radius; k <= radius; ++k) {
        const float* sr = src + static_cast<std::size_t>(reflect101(k, h)) * ws;
        for (int x = 0; x < w; ++x) acc[static_cast<std::size_t>(x)] += static_cast<double>(sr[x]);
    }
    for (int y = 0; y < h; ++y) {
        float* dr = dst + static_cast<std::size_t>(y) * ws;
        const float* s_add = src + static_cast<std::size_t>(reflect101(y + radius + 1, h)) * ws;
        const float* s_sub = src + static_cast<std::size_t>(reflect101(y - radius, h)) * ws;
        for (int x = 0; x < w; ++x) {
            const auto ux = static_cast<std::size_t>(x);
            dr[x] = static_cast<float>(acc[ux] * inv_k);
            acc[ux] += static_cast<double>(s_add[x]) - static_cast<double>(s_sub[x]);
        }
    }
}

} // namespace

// ---------- Affine2x3 ----------

Affine2x3 Affine2x3::from_rigid_pose(const RigidPose2D& pose, double cx, double cy) {
    const double rad = pose.angle_deg * kDegToRad;
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    Affine2x3 m{};
    m.a = {c, -s, pose.x - (c * cx - s * cy),
           s,  c, pose.y - (s * cx + c * cy)};
    return m;
}

Affine2x3 Affine2x3::invert_rigid(const Affine2x3& m) {
    // 解析刚体逆 (R^T, -R^T t)，避免数值求逆漂移引入非单位缩放。
    Affine2x3 inv{};
    inv.a[0] = m.a[0];
    inv.a[1] = m.a[3];
    inv.a[3] = m.a[1];
    inv.a[4] = m.a[4];
    inv.a[2] = -(inv.a[0] * m.a[2] + inv.a[1] * m.a[5]);
    inv.a[5] = -(inv.a[3] * m.a[2] + inv.a[4] * m.a[5]);
    return inv;
}

std::optional<Affine2x3> Affine2x3::invert_affine(const Affine2x3& m) {
    const double det = m.a[0] * m.a[4] - m.a[1] * m.a[3];
    if (!std::isfinite(det) || std::abs(det) < 1e-10) return std::nullopt;
    const double id = 1.0 / det;
    Affine2x3 inv{};
    inv.a[0] = m.a[4] * id;
    inv.a[1] = -m.a[1] * id;
    inv.a[3] = -m.a[3] * id;
    inv.a[4] = m.a[0] * id;
    inv.a[2] = -(inv.a[0] * m.a[2] + inv.a[1] * m.a[5]);
    inv.a[5] = -(inv.a[3] * m.a[2] + inv.a[4] * m.a[5]);
    return inv;
}

Affine2x3 Affine2x3::compose(const Affine2x3& left, const Affine2x3& right) {
    Affine2x3 out{};
    out.a[0] = left.a[0] * right.a[0] + left.a[1] * right.a[3];
    out.a[1] = left.a[0] * right.a[1] + left.a[1] * right.a[4];
    out.a[2] = left.a[0] * right.a[2] + left.a[1] * right.a[5] + left.a[2];
    out.a[3] = left.a[3] * right.a[0] + left.a[4] * right.a[3];
    out.a[4] = left.a[3] * right.a[1] + left.a[4] * right.a[4];
    out.a[5] = left.a[3] * right.a[2] + left.a[4] * right.a[5] + left.a[5];
    return out;
}

Affine2x3 Affine2x3::compose_rigid(const Affine2x3& left, const Affine2x3& right) {
    Affine2x3 out = compose(left, right);
    const double ang = std::atan2(out.a[3], out.a[0]);
    const double c = std::cos(ang);
    const double s = std::sin(ang);
    out.a[0] = c;
    out.a[1] = -s;
    out.a[3] = s;
    out.a[4] = c;
    return out;
}

// ---------- detail primitives ----------

namespace detail {

bool solve_linear_system(int n,
                         const std::vector<double>& a_in,
                         const std::vector<double>& b_in,
                         int nrhs,
                         std::vector<double>& x_out) {
    if (n <= 0 || nrhs <= 0 ||
        a_in.size() != static_cast<std::size_t>(n) * static_cast<std::size_t>(n) ||
        b_in.size() != static_cast<std::size_t>(n) * static_cast<std::size_t>(nrhs)) {
        return false;
    }
    const auto ns = static_cast<std::size_t>(n);
    const auto rs = static_cast<std::size_t>(nrhs);

    // 1. 优先对称正定 Cholesky 分解；遇到非正定枢轴自动回退列主元高斯消去。
    std::vector<double> l(ns * ns, 0.0);
    bool spd_ok = true;
    for (std::size_t i = 0; i < ns && spd_ok; ++i) {
        for (std::size_t j = 0; j <= i; ++j) {
            double sum = a_in[i * ns + j];
            for (std::size_t k = 0; k < j; ++k) sum -= l[i * ns + k] * l[j * ns + k];
            if (i == j) {
                if (!std::isfinite(sum) || sum <= 1e-14) {
                    spd_ok = false;
                    break;
                }
                l[i * ns + j] = std::sqrt(sum);
            } else {
                l[i * ns + j] = sum / l[j * ns + j];
            }
        }
    }
    if (spd_ok) {
        x_out.assign(ns * rs, 0.0);
        for (std::size_t r = 0; r < rs; ++r) {
            for (std::size_t i = 0; i < ns; ++i) {
                double sum = b_in[i * rs + r];
                for (std::size_t k = 0; k < i; ++k) sum -= l[i * ns + k] * x_out[k * rs + r];
                x_out[i * rs + r] = sum / l[i * ns + i];
            }
            for (std::size_t ii = ns; ii > 0; --ii) {
                const std::size_t i = ii - 1;
                double sum = x_out[i * rs + r];
                for (std::size_t k = i + 1; k < ns; ++k) sum -= l[k * ns + i] * x_out[k * rs + r];
                x_out[i * rs + r] = sum / l[i * ns + i];
            }
        }
        return true;
    }

    std::vector<double> a = a_in;
    std::vector<double> b = b_in;
    for (std::size_t col = 0; col < ns; ++col) {
        std::size_t piv = col;
        double max_abs = std::abs(a[col * ns + col]);
        for (std::size_t row = col + 1; row < ns; ++row) {
            const double v = std::abs(a[row * ns + col]);
            if (v > max_abs) {
                max_abs = v;
                piv = row;
            }
        }
        if (!std::isfinite(max_abs) || max_abs < 1e-13) return false;
        if (piv != col) {
            for (std::size_t k = col; k < ns; ++k) std::swap(a[col * ns + k], a[piv * ns + k]);
            for (std::size_t r = 0; r < rs; ++r) std::swap(b[col * rs + r], b[piv * rs + r]);
        }
        const double inv_piv = 1.0 / a[col * ns + col];
        for (std::size_t row = col + 1; row < ns; ++row) {
            const double f = a[row * ns + col] * inv_piv;
            if (f == 0.0) continue;
            for (std::size_t k = col + 1; k < ns; ++k) a[row * ns + k] -= f * a[col * ns + k];
            for (std::size_t r = 0; r < rs; ++r) b[row * rs + r] -= f * b[col * rs + r];
        }
    }
    x_out.assign(ns * rs, 0.0);
    for (std::size_t ii = ns; ii > 0; --ii) {
        const std::size_t i = ii - 1;
        const double inv_d = 1.0 / a[i * ns + i];
        for (std::size_t r = 0; r < rs; ++r) {
            double sum = b[i * rs + r];
            for (std::size_t k = i + 1; k < ns; ++k) sum -= a[i * ns + k] * x_out[k * rs + r];
            x_out[i * rs + r] = sum * inv_d;
        }
    }
    return true;
}

std::vector<float> gaussian_blur_f32_reflect(const std::vector<float>& src,
                                             int w,
                                             int h,
                                             double sigma) {
    const auto npix = static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h));
    if (w <= 0 || h <= 0 || src.size() < npix) return {};
    if (sigma <= 0.1) return std::vector<float>(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(npix));

    if (sigma <= 3.0) {
        const int radius = std::max(1, static_cast<int>(std::ceil(sigma * 3.0)));
        std::vector<float> k(static_cast<std::size_t>(2 * radius + 1));
        double sum = 0.0;
        const double inv_2s2 = 1.0 / (2.0 * sigma * sigma);
        for (int i = -radius; i <= radius; ++i) {
            const double val = std::exp(-static_cast<double>(i * i) * inv_2s2);
            k[static_cast<std::size_t>(i + radius)] = static_cast<float>(val);
            sum += val;
        }
        for (float& v : k) v = static_cast<float>(v / sum);
        std::vector<float> tmp(npix, 0.0f);
        for (int y = 0; y < h; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = 0; x < w; ++x) {
                float acc = 0.0f;
                for (int i = -radius; i <= radius; ++i) {
                    acc += src[off + static_cast<std::size_t>(reflect101(x + i, w))] *
                           k[static_cast<std::size_t>(i + radius)];
                }
                tmp[off + static_cast<std::size_t>(x)] = acc;
            }
        }
        std::vector<float> out(npix, 0.0f);
        for (int y = 0; y < h; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = 0; x < w; ++x) {
                float acc = 0.0f;
                for (int i = -radius; i <= radius; ++i) {
                    acc += tmp[static_cast<std::size_t>(reflect101(y + i, h)) * static_cast<std::size_t>(w) +
                               static_cast<std::size_t>(x)] *
                           k[static_cast<std::size_t>(i + radius)];
                }
                out[off + static_cast<std::size_t>(x)] = acc;
            }
        }
        return out;
    }

    // 3 轮 Kovesi O(W*H) 滑动盒式逼近，复杂度与 sigma 无关。
    const double w_ideal = std::sqrt((12.0 * sigma * sigma / 3.0) + 1.0);
    int wl = static_cast<int>(std::floor(w_ideal));
    if ((wl % 2) == 0) --wl;
    wl = std::max(1, wl);
    const int wu = wl + 2;
    const double m_ideal =
        (12.0 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9.0) / (-4.0 * wl - 4.0);
    const int m = std::clamp(static_cast<int>(std::lround(m_ideal)), 0, 3);

    std::vector<float> cur(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(npix));
    std::vector<float> tmp(npix, 0.0f);
    for (int pass = 0; pass < 3; ++pass) {
        const int r = ((pass < m) ? wl : wu) / 2;
        box_blur_1d_h(cur.data(), tmp.data(), w, h, r);
        box_blur_1d_v(tmp.data(), cur.data(), w, h, r);
    }
    return cur;
}

double zncc_f32(const float* a,
                const float* b,
                std::size_t n,
                const std::uint8_t* mask,
                int min_samples) {
    if (a == nullptr || b == nullptr || n == 0) return 0.0;
    double sa = 0.0, sb = 0.0;
    std::size_t cnt = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (mask != nullptr && mask[i] == 0) continue;
        sa += static_cast<double>(a[i]);
        sb += static_cast<double>(b[i]);
        ++cnt;
    }
    if (static_cast<int>(cnt) < std::max(2, min_samples)) return 0.0;
    const double inv_n = 1.0 / static_cast<double>(cnt);
    const double ma = sa * inv_n, mb = sb * inv_n;
    double va = 0.0, vb = 0.0, cov = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        if (mask != nullptr && mask[i] == 0) continue;
        const double da = static_cast<double>(a[i]) - ma;
        const double db = static_cast<double>(b[i]) - mb;
        va += da * da;
        vb += db * db;
        cov += da * db;
    }
    const double den = std::sqrt(va * vb);
    if (!std::isfinite(den) || den <= 1e-6) return 0.0;
    const double val = cov / den;
    return std::isfinite(val) ? std::clamp(val, -1.0, 1.0) : 0.0;
}

} // namespace detail

// ---------- Spherical Unwarp & Exact Ray-Sphere Projection ----------

SphericalRemapLut build_spherical_remap_lut(int src_w,
                                            int src_h,
                                            const SphericalUnwarpSpec& spec) {
    SphericalRemapLut lut{};
    if (src_w <= 0 || src_h <= 0) return lut;

    const Rect& roi = spec.roi;
    const bool has_roi = (roi.w > 0 && roi.h > 0);
    // 全画幅输入（如 1280x720）直接输出 ROI 尺寸并映射原画幅像素；已裁剪视口条按 sx/sy 映射回条内。
    const bool full_frame =
        has_roi && src_w >= roi.right() && src_h >= roi.bottom() &&
        (roi.x > 0 || roi.y > 0 || roi.w < src_w || roi.h < src_h);

    const int out_w = full_frame ? roi.w : src_w;
    const int out_h = full_frame ? roi.h : src_h;
    const double rx = has_roi ? static_cast<double>(roi.x) : 0.0;
    const double ry = has_roi ? static_cast<double>(roi.y) : 0.0;
    const double rw = has_roi ? static_cast<double>(roi.w) : static_cast<double>(src_w);
    const double rh = has_roi ? static_cast<double>(roi.h) : static_cast<double>(src_h);
    const double sx = rw / static_cast<double>(std::max(1, out_w));
    const double sy = rh / static_cast<double>(std::max(1, out_h));

    lut.width = out_w;
    lut.height = out_h;
    lut.src_width = src_w;
    lut.src_height = src_h;
    lut.sx = sx;
    lut.sy = sy;
    lut.src_is_full_frame = full_frame;

    const auto npix = static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h);
    lut.map_x.assign(npix, -10.0f);
    lut.map_y.assign(npix, -10.0f);
    lut.valid_mask = Image(out_w, out_h, PixelFormat::Gray8, 0);

    const UnwarpConsts c = make_unwarp_consts(spec);
    const double inv_r_cosp = 1.0 / std::max(1e-6, c.r_px * c.cos_p);
    const double inv_r = 1.0 / c.r_px;
    const double margin = (std::min(out_w, out_h) >= 12) ? spec.margin_px : std::min(spec.margin_px, 0.5);
    const double min_mx = full_frame ? std::max(margin, rx + margin) : margin;
    const double max_mx = full_frame ? std::min(static_cast<double>(src_w - 1) - margin, rx + rw - 1.0 - margin)
                                     : (static_cast<double>(src_w - 1) - margin);
    const double min_my = full_frame ? std::max(margin, ry + margin) : margin;
    const double max_my = full_frame ? std::min(static_cast<double>(src_h - 1) - margin, ry + rh - 1.0 - margin)
                                     : (static_cast<double>(src_h - 1) - margin);

    std::vector<double> sin_lon(static_cast<std::size_t>(out_w));
    std::vector<double> cos_lon(static_cast<std::size_t>(out_w));
    for (int x = 0; x < out_w; ++x) {
        const double lon = (static_cast<double>(x) * sx + rx - c.cx) * inv_r_cosp;
        sin_lon[static_cast<std::size_t>(x)] = std::sin(lon);
        cos_lon[static_cast<std::size_t>(x)] = std::cos(lon);
    }
    for (int y = 0; y < out_h; ++y) {
        const double lat = c.phi0 - (static_cast<double>(y) * sy + ry - c.cy) * inv_r;
        const double cos_lat = std::cos(lat);
        const double sin_lat = std::sin(lat);
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w);
        std::uint8_t* vrow = lut.valid_mask.row(y);
        for (int x = 0; x < out_w; ++x) {
            const auto ux = static_cast<std::size_t>(x);
            const double x_w = cos_lat * sin_lon[ux];
            const double y_w = sin_lat;
            const double z_w = cos_lat * cos_lon[ux];
            const double dy = -(y_w * c.cos_p - z_w * c.sin_p);
            const double dz = (1.0 + c.h_rel) - (y_w * c.sin_p + z_w * c.cos_p);
            const double y_p = dy * c.cos_c + dz * c.sin_c;
            const double z_p = -dy * c.sin_c + dz * c.cos_c;
            if (z_p <= 1e-4) continue;
            const double fx = c.f_px * (x_w / z_p) + c.cx;
            const double fy = (c.f_px * (y_p / z_p) - c.v_off) * c.cos_c + c.cy;
            const double mx = full_frame ? fx : ((fx - rx) / std::max(1e-6, sx));
            const double my = full_frame ? fy : ((fy - ry) / std::max(1e-6, sy));
            lut.map_x[row_off + ux] = static_cast<float>(mx);
            lut.map_y[row_off + ux] = static_cast<float>(my);
            if (mx >= min_mx && mx <= max_mx && my >= min_my && my <= max_my) vrow[x] = 255;
        }
    }
    return lut;
}

Image unwarp_spherical_bgr(const ImageView& src_bgr,
                           const SphericalRemapLut& lut,
                           Image* out_valid_mask) {
    if (src_bgr.empty() || lut.empty()) {
        if (out_valid_mask != nullptr) *out_valid_mask = {};
        return {};
    }
    const int sw = src_bgr.width(), sh = src_bgr.height(), sc = src_bgr.channels();
    const int out_c = (sc >= 3) ? 3 : 1;
    Image dst(lut.width, lut.height, out_c, 0);

    for (int y = 0; y < lut.height; ++y) {
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(lut.width);
        const std::uint8_t* vrow = lut.valid_mask.empty() ? nullptr : lut.valid_mask.row(y);
        std::uint8_t* drow = dst.row(y);
        for (int x = 0; x < lut.width; ++x) {
            if (vrow != nullptr && vrow[x] == 0) continue;
            const float mx = lut.map_x[row_off + static_cast<std::size_t>(x)];
            const float my = lut.map_y[row_off + static_cast<std::size_t>(x)];
            if (mx < 0.0f || my < 0.0f || mx > static_cast<float>(sw - 1) || my > static_cast<float>(sh - 1)) continue;
            const int ix = static_cast<int>(std::floor(mx));
            const int iy = static_cast<int>(std::floor(my));
            const double fx = static_cast<double>(mx) - ix;
            const double fy = static_cast<double>(my) - iy;
            std::uint8_t* dp = drow + static_cast<std::size_t>(x * out_c);

            if (ix >= 1 && ix + 2 < sw && iy >= 1 && iy + 2 < sh) {
                double wx[4], wy[4], acc[3] = {0.0, 0.0, 0.0};
                for (int k = 0; k < 4; ++k) {
                    wx[k] = keys_cubic_weight(fx - (k - 1));
                    wy[k] = keys_cubic_weight(fy - (k - 1));
                }
                for (int j = 0; j < 4; ++j) {
                    const std::uint8_t* sr = src_bgr.row(iy + j - 1);
                    for (int i = 0; i < 4; ++i) {
                        const double w = wy[j] * wx[i];
                        const std::uint8_t* sp = sr + static_cast<std::size_t>((ix + i - 1) * sc);
                        for (int ch = 0; ch < out_c; ++ch) acc[ch] += static_cast<double>(sp[ch]) * w;
                    }
                }
                for (int ch = 0; ch < out_c; ++ch) dp[ch] = clamp_u8_d(acc[ch]);
            } else {
                const int cx0 = std::clamp(ix, 0, sw - 1), cx1 = std::clamp(ix + 1, 0, sw - 1);
                const int cy0 = std::clamp(iy, 0, sh - 1), cy1 = std::clamp(iy + 1, 0, sh - 1);
                const std::uint8_t* p00 = src_bgr.ptr(cx0, cy0);
                const std::uint8_t* p10 = src_bgr.ptr(cx1, cy0);
                const std::uint8_t* p01 = src_bgr.ptr(cx0, cy1);
                const std::uint8_t* p11 = src_bgr.ptr(cx1, cy1);
                for (int ch = 0; ch < out_c; ++ch) {
                    const double top = p00[ch] * (1.0 - fx) + p10[ch] * fx;
                    const double bot = p01[ch] * (1.0 - fx) + p11[ch] * fx;
                    dp[ch] = clamp_u8_d(top * (1.0 - fy) + bot * fy);
                }
            }
        }
    }
    if (out_valid_mask != nullptr) *out_valid_mask = lut.valid_mask.clone();
    return dst;
}

std::optional<Vec2d> project_frame_pt_to_unwarped(double fx,
                                                  double fy,
                                                  const SphericalRemapLut& lut,
                                                  const SphericalUnwarpSpec& spec) {
    if (!std::isfinite(fx) || !std::isfinite(fy)) return std::nullopt;
    const UnwarpConsts c = make_unwarp_consts(spec);
    if (std::abs(c.cos_c) < 1e-6 || std::abs(c.f_px) < 1e-6) return std::nullopt;

    const double rx_p = (fx - c.cx) / c.f_px;
    const double ry_p = ((fy - c.cy) / c.cos_c + c.v_off) / c.f_px;
    const double uy_d = ry_p * c.cos_c - c.sin_c;
    const double uz_d = ry_p * c.sin_c + c.cos_c;
    const double dist_c = 1.0 + c.h_rel;
    const double a_q = rx_p * rx_p + ry_p * ry_p + 1.0;
    const double b_q = -2.0 * dist_c * uz_d;
    const double c_q = dist_c * dist_c - 1.0;
    const double disc = b_q * b_q - 4.0 * a_q * c_q;
    if (!std::isfinite(disc) || disc < 0.0) return std::nullopt;
    const double s = (-b_q - std::sqrt(disc)) / (2.0 * a_q);
    if (!std::isfinite(s) || s <= 1e-6) return std::nullopt;

    const double x_c0 = s * rx_p;
    const double y_c0 = s * uy_d;
    const double z_c0 = dist_c - s * uz_d;
    const double y_w = -y_c0 * c.cos_p + z_c0 * c.sin_p;
    const double z_w = y_c0 * c.sin_p + z_c0 * c.cos_p;
    const double lat = std::asin(std::clamp(y_w, -1.0, 1.0));
    const double lon = std::atan2(x_c0, z_w);

    const double rx = (spec.roi.w > 0) ? static_cast<double>(spec.roi.x) : 0.0;
    const double ry = (spec.roi.h > 0) ? static_cast<double>(spec.roi.y) : 0.0;
    const double sx = (!lut.empty() && lut.sx > 1e-6) ? lut.sx : 1.0;
    const double sy = (!lut.empty() && lut.sy > 1e-6) ? lut.sy : 1.0;
    const double ux = (lon * c.r_px * c.cos_p + c.cx - rx) / sx;
    const double uy = ((c.phi0 - lat) * c.r_px + c.cy - ry) / sy;
    if (!std::isfinite(ux) || !std::isfinite(uy)) return std::nullopt;
    return Vec2d{ux, uy};
}

std::optional<Vec2d> unwarped_pt_to_frame_pt(double ux,
                                             double uy,
                                             const SphericalRemapLut& lut,
                                             const SphericalUnwarpSpec& spec) {
    if (!std::isfinite(ux) || !std::isfinite(uy)) return std::nullopt;
    const UnwarpConsts c = make_unwarp_consts(spec);
    const double rx = (spec.roi.w > 0) ? static_cast<double>(spec.roi.x) : 0.0;
    const double ry = (spec.roi.h > 0) ? static_cast<double>(spec.roi.y) : 0.0;
    const double sx = (!lut.empty() && lut.sx > 1e-6) ? lut.sx : 1.0;
    const double sy = (!lut.empty() && lut.sy > 1e-6) ? lut.sy : 1.0;

    const double lon = ((ux * sx + rx) - c.cx) / std::max(1e-6, c.r_px * c.cos_p);
    const double lat = c.phi0 - ((uy * sy + ry) - c.cy) / c.r_px;
    const double cos_lat = std::cos(lat), sin_lat = std::sin(lat);
    const double x_w = cos_lat * std::sin(lon);
    const double y_w = sin_lat;
    const double z_w = cos_lat * std::cos(lon);
    const double dy = -(y_w * c.cos_p - z_w * c.sin_p);
    const double dz = (1.0 + c.h_rel) - (y_w * c.sin_p + z_w * c.cos_p);
    const double y_p = dy * c.cos_c + dz * c.sin_c;
    const double z_p = -dy * c.sin_c + dz * c.cos_c;
    if (!std::isfinite(z_p) || z_p <= 1e-6) return std::nullopt;
    return Vec2d{c.f_px * (x_w / z_p) + c.cx, (c.f_px * (y_p / z_p) - c.v_off) * c.cos_c + c.cy};
}

// ---------- 4-Edge Ocean Border Analyzer ----------

double border_land_ratio(const ImageView& bgr, int side, int band_px) {
    if (bgr.empty() || bgr.channels() < 3) return 0.0;
    const int w = bgr.width(), h = bgr.height();
    if (std::min(w, h) < 16) return 0.0;
    const int bp = std::max(4, std::min(band_px, std::min(w, h) / 3));
    const int pad = (std::min(w, h) >= 32) ? 2 : 0;

    Rect roi{};
    if (side == 0) roi = {pad, pad, w - 2 * pad, bp};
    else if (side == 1) roi = {pad, std::max(0, h - pad - bp), w - 2 * pad, bp};
    else if (side == 2) roi = {pad, pad, bp, h - 2 * pad};
    else if (side == 3) roi = {std::max(0, w - pad - bp), pad, bp, h - 2 * pad};
    else return 0.0;
    roi = roi.clamped(w, h);
    if (roi.empty()) return 0.0;

    const int sc = bgr.channels();
    int n_val = 0, n_land = 0;
    for (int y = roi.y; y < roi.bottom(); ++y) {
        const std::uint8_t* row = bgr.row(y);
        for (int x = roi.x; x < roi.right(); ++x) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x * sc);
            if (std::max({p[0], p[1], p[2]}) <= 8) continue;
            ++n_val;
            if (!detail::is_ocean_bgr_pixel(p[0], p[1], p[2])) ++n_land;
        }
    }
    return (n_val < 32) ? 0.0 : (static_cast<double>(n_land) / static_cast<double>(n_val));
}

OuterBorderLandRatios compute_outer_border_land_ratios(const std::vector<StitchTileInput>& tiles,
                                                       int band_px,
                                                       Rect viewport_roi) {
    OuterBorderLandRatios out{};
    if (tiles.empty()) return out;
    std::map<int, std::pair<int, std::size_t>> row_min_c, row_max_c, col_min_r, col_max_r;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        if (tiles[i].bgr.empty()) continue;
        const int r = tiles[i].grid_row, c = tiles[i].grid_col;
        if (auto it = row_min_c.find(r); it == row_min_c.end() || c < it->second.first) row_min_c[r] = {c, i};
        if (auto it = row_max_c.find(r); it == row_max_c.end() || c > it->second.first) row_max_c[r] = {c, i};
        if (auto it = col_min_r.find(c); it == col_min_r.end() || r < it->second.first) col_min_r[c] = {r, i};
        if (auto it = col_max_r.find(c); it == col_max_r.end() || r > it->second.first) col_max_r[c] = {r, i};
    }
    auto tile_view = [&](std::size_t idx) -> ImageView {
        const ImageView v = tiles[idx].bgr.view();
        if (!viewport_roi.empty() && v.width() >= viewport_roi.right() && v.height() >= viewport_roi.bottom()) {
            return v.subview(viewport_roi);
        }
        return v;
    };
    for (const auto& [_, rec] : col_min_r) out.north = std::max(out.north, border_land_ratio(tile_view(rec.second), 0, band_px));
    for (const auto& [_, rec] : col_max_r) out.south = std::max(out.south, border_land_ratio(tile_view(rec.second), 1, band_px));
    for (const auto& [_, rec] : row_min_c) out.west = std::max(out.west, border_land_ratio(tile_view(rec.second), 2, band_px));
    for (const auto& [_, rec] : row_max_c) out.east = std::max(out.east, border_land_ratio(tile_view(rec.second), 3, band_px));
    return out;
}

// ---------- Homomorphic Highpass & Collapsed Guard ----------

std::vector<float> compute_homomorphic_highpass(const ImageView& bgr,
                                                int* out_w,
                                                int* out_h,
                                                double sigma_ratio) {
    if (bgr.empty()) {
        if (out_w != nullptr) *out_w = 0;
        if (out_h != nullptr) *out_h = 0;
        return {};
    }
    const int w = bgr.width(), h = bgr.height();
    if (out_w != nullptr) *out_w = w;
    if (out_h != nullptr) *out_h = h;
    const auto npix = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<float> gray(npix, 0.0f);
    const int sc = bgr.channels();
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = bgr.row(y);
        const auto off = static_cast<std::size_t>(y * w);
        if (sc == 1) {
            for (int x = 0; x < w; ++x) gray[off + static_cast<std::size_t>(x)] = static_cast<float>(sr[x]);
        } else {
            for (int x = 0; x < w; ++x) {
                const std::uint8_t* p = sr + static_cast<std::size_t>(x * sc);
                gray[off + static_cast<std::size_t>(x)] = 0.114f * p[0] + 0.587f * p[1] + 0.299f * p[2];
            }
        }
    }
    const std::vector<float> smooth =
        (std::min(w, h) >= 24) ? detail::gaussian_blur_f32_reflect(gray, w, h, 0.8) : std::move(gray);
    std::vector<float> log_img(npix);
    for (std::size_t i = 0; i < npix; ++i) log_img[i] = std::log(std::max(smooth[i], 0.0f) + 10.0f);
    const double sigma_big = std::clamp(static_cast<double>(std::min(w, h)) * sigma_ratio, 7.0, 28.0);
    const std::vector<float> low = detail::gaussian_blur_f32_reflect(log_img, w, h, sigma_big);

    std::vector<float> hp(npix);
    double sum = 0.0;
    for (std::size_t i = 0; i < npix; ++i) {
        hp[i] = log_img[i] - low[i];
        sum += static_cast<double>(hp[i]);
    }
    const double mean = sum / static_cast<double>(npix);
    double var = 0.0;
    for (std::size_t i = 0; i < npix; ++i) {
        const double d = static_cast<double>(hp[i]) - mean;
        var += d * d;
    }
    const float inv_sd = static_cast<float>(1.0 / std::max(std::sqrt(var / static_cast<double>(npix)), 0.04));
    for (float& v : hp) v *= inv_sd;
    return hp;
}

bool is_collapsed_stitch(int raw_tile_count, int stitched_count, int tree_count) {
    if (stitched_count <= 0) return true;
    if (raw_tile_count >= 3 && stitched_count < std::max(2, (raw_tile_count + 1) / 3)) return true;
    if (stitched_count <= 1 && tree_count == 0) return true;
    return false;
}

} // namespace petit::nav
