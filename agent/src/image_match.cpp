#include "petit/image.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace petit {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 精确整数常量判定：热路径用乘法 inv_n，仅在近常量窗口 (v <= 1.0) 触发整数精确校验，
// 保证纯色 0..255（含纯白 255）方差严格返回 0.0 且消除每窗口 64-bit 除法开销。
inline double exact_channel_variance(std::uint64_t sum, std::uint64_t sq, std::uint64_t n, double inv_n) {
    if (n == 0) {
        return 0.0;
    }
    const double s_d = static_cast<double>(sum);
    const double sq_d = static_cast<double>(sq);
    const double v = sq_d - (s_d * s_d) * inv_n;
    if (v <= 1.0) {
        if (sum % n == 0) {
            const std::uint64_t mean = sum / n;
            if (mean <= 255u && sq == mean * sum) {
                return 0.0;
            }
        }
    }
    return (v > 0.0) ? v : 0.0;
}

// 基线 ARMv8-A NEON 连续 uint8 点积（vmull_u8 + vpadalq_u16 避免 uint16 累加溢出）。
inline std::uint64_t dot_u8_flat(const std::uint8_t* a, const std::uint8_t* b, int len) {
    std::uint64_t total = 0;
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t acc0 = vdupq_n_u32(0);
    uint32x4_t acc1 = vdupq_n_u32(0);
    for (; i + 32 <= len; i += 32) {
        const uint8x16_t va0 = vld1q_u8(a + i);
        const uint8x16_t vb0 = vld1q_u8(b + i);
        const uint8x16_t va1 = vld1q_u8(a + i + 16);
        const uint8x16_t vb1 = vld1q_u8(b + i + 16);
        acc0 = vpadalq_u16(acc0, vmull_u8(vget_low_u8(va0), vget_low_u8(vb0)));
        acc0 = vpadalq_u16(acc0, vmull_u8(vget_high_u8(va0), vget_high_u8(vb0)));
        acc1 = vpadalq_u16(acc1, vmull_u8(vget_low_u8(va1), vget_low_u8(vb1)));
        acc1 = vpadalq_u16(acc1, vmull_u8(vget_high_u8(va1), vget_high_u8(vb1)));
    }
    for (; i + 16 <= len; i += 16) {
        const uint8x16_t va = vld1q_u8(a + i);
        const uint8x16_t vb = vld1q_u8(b + i);
        acc0 = vpadalq_u16(acc0, vmull_u8(vget_low_u8(va), vget_low_u8(vb)));
        acc0 = vpadalq_u16(acc0, vmull_u8(vget_high_u8(va), vget_high_u8(vb)));
    }
    for (; i + 8 <= len; i += 8) {
        const uint8x8_t va = vld1_u8(a + i);
        const uint8x8_t vb = vld1_u8(b + i);
        acc0 = vpadalq_u16(acc0, vmull_u8(va, vb));
    }
    total += static_cast<std::uint64_t>(vaddvq_u32(acc0)) +
             static_cast<std::uint64_t>(vaddvq_u32(acc1));
#endif
    std::uint32_t tail = 0;
    for (; i < len; ++i) {
        tail += static_cast<std::uint32_t>(a[i]) * static_cast<std::uint32_t>(b[i]);
    }
    return total + static_cast<std::uint64_t>(tail);
}

// 预拆平面的 BGR24 模板分通道点积（ARM64 NEON 使用 vld3q_u8 / vld4q_u8 解交错）。
inline void dot_bgr_planar_row(const std::uint8_t* srow,
                               int sc,
                               const std::uint8_t* tb,
                               const std::uint8_t* tg,
                               const std::uint8_t* tr,
                               int w,
                               std::uint64_t dot[3]) {
    int x = 0;
#if defined(__aarch64__)
    if (sc == 3) {
        uint32x4_t ab = vdupq_n_u32(0);
        uint32x4_t ag = vdupq_n_u32(0);
        uint32x4_t ar = vdupq_n_u32(0);
        for (; x + 16 <= w; x += 16) {
            const uint8x16x3_t sv = vld3q_u8(srow + x * 3);
            const uint8x16_t vb = vld1q_u8(tb + x);
            const uint8x16_t vg = vld1q_u8(tg + x);
            const uint8x16_t vr = vld1q_u8(tr + x);
            ab = vpadalq_u16(ab, vmull_u8(vget_low_u8(sv.val[0]), vget_low_u8(vb)));
            ab = vpadalq_u16(ab, vmull_u8(vget_high_u8(sv.val[0]), vget_high_u8(vb)));
            ag = vpadalq_u16(ag, vmull_u8(vget_low_u8(sv.val[1]), vget_low_u8(vg)));
            ag = vpadalq_u16(ag, vmull_u8(vget_high_u8(sv.val[1]), vget_high_u8(vg)));
            ar = vpadalq_u16(ar, vmull_u8(vget_low_u8(sv.val[2]), vget_low_u8(vr)));
            ar = vpadalq_u16(ar, vmull_u8(vget_high_u8(sv.val[2]), vget_high_u8(vr)));
        }
        for (; x + 8 <= w; x += 8) {
            const uint8x8x3_t sv = vld3_u8(srow + x * 3);
            const uint8x8_t vb = vld1_u8(tb + x);
            const uint8x8_t vg = vld1_u8(tg + x);
            const uint8x8_t vr = vld1_u8(tr + x);
            ab = vpadalq_u16(ab, vmull_u8(sv.val[0], vb));
            ag = vpadalq_u16(ag, vmull_u8(sv.val[1], vg));
            ar = vpadalq_u16(ar, vmull_u8(sv.val[2], vr));
        }
        dot[0] += static_cast<std::uint64_t>(vaddvq_u32(ab));
        dot[1] += static_cast<std::uint64_t>(vaddvq_u32(ag));
        dot[2] += static_cast<std::uint64_t>(vaddvq_u32(ar));
    } else if (sc == 4) {
        uint32x4_t ab = vdupq_n_u32(0);
        uint32x4_t ag = vdupq_n_u32(0);
        uint32x4_t ar = vdupq_n_u32(0);
        for (; x + 16 <= w; x += 16) {
            const uint8x16x4_t sv = vld4q_u8(srow + x * 4);
            const uint8x16_t vb = vld1q_u8(tb + x);
            const uint8x16_t vg = vld1q_u8(tg + x);
            const uint8x16_t vr = vld1q_u8(tr + x);
            ab = vpadalq_u16(ab, vmull_u8(vget_low_u8(sv.val[0]), vget_low_u8(vb)));
            ab = vpadalq_u16(ab, vmull_u8(vget_high_u8(sv.val[0]), vget_high_u8(vb)));
            ag = vpadalq_u16(ag, vmull_u8(vget_low_u8(sv.val[1]), vget_low_u8(vg)));
            ag = vpadalq_u16(ag, vmull_u8(vget_high_u8(sv.val[1]), vget_high_u8(vg)));
            ar = vpadalq_u16(ar, vmull_u8(vget_low_u8(sv.val[2]), vget_low_u8(vr)));
            ar = vpadalq_u16(ar, vmull_u8(vget_high_u8(sv.val[2]), vget_high_u8(vr)));
        }
        dot[0] += static_cast<std::uint64_t>(vaddvq_u32(ab));
        dot[1] += static_cast<std::uint64_t>(vaddvq_u32(ag));
        dot[2] += static_cast<std::uint64_t>(vaddvq_u32(ar));
    }
#endif
    std::uint32_t lb = 0, lg = 0, lr = 0;
    for (; x < w; ++x) {
        const std::uint8_t* sp = srow + x * sc;
        lb += static_cast<std::uint32_t>(sp[0]) * static_cast<std::uint32_t>(tb[x]);
        lg += static_cast<std::uint32_t>(sp[1]) * static_cast<std::uint32_t>(tg[x]);
        lr += static_cast<std::uint32_t>(sp[2]) * static_cast<std::uint32_t>(tr[x]);
    }
    dot[0] += lb;
    dot[1] += lg;
    dot[2] += lr;
}

inline void sum_sq_u8_flat(const std::uint8_t* a, int len, std::uint64_t& sum, std::uint64_t& sq) {
    int i = 0;
#if defined(__aarch64__)
    uint32x4_t vs = vdupq_n_u32(0);
    uint32x4_t vq = vdupq_n_u32(0);
    for (; i + 16 <= len; i += 16) {
        const uint8x16_t va = vld1q_u8(a + i);
        vs = vpadalq_u16(vs, vpaddlq_u8(va));
        const uint8x8_t lo = vget_low_u8(va);
        const uint8x8_t hi = vget_high_u8(va);
        vq = vpadalq_u16(vq, vmull_u8(lo, lo));
        vq = vpadalq_u16(vq, vmull_u8(hi, hi));
    }
    sum += static_cast<std::uint64_t>(vaddvq_u32(vs));
    sq += static_cast<std::uint64_t>(vaddvq_u32(vq));
#endif
    std::uint32_t ts = 0;
    std::uint32_t tq = 0;
    for (; i < len; ++i) {
        const std::uint32_t v = a[i];
        ts += v;
        tq += v * v;
    }
    sum += ts;
    sq += tq;
}

inline void sum_sq_dot_bgr_row(const std::uint8_t* srow,
                               int sc,
                               const std::uint8_t* trow,
                               int w,
                               std::uint64_t sum_i[3],
                               std::uint64_t sq_i[3],
                               std::uint64_t dot[3]) {
    int x = 0;
#if defined(__aarch64__)
    if (sc == 3) {
        uint32x4_t sb = vdupq_n_u32(0), sg = vdupq_n_u32(0), sr = vdupq_n_u32(0);
        uint32x4_t qb = vdupq_n_u32(0), qg = vdupq_n_u32(0), qr = vdupq_n_u32(0);
        uint32x4_t db = vdupq_n_u32(0), dg = vdupq_n_u32(0), dr = vdupq_n_u32(0);
        for (; x + 16 <= w; x += 16) {
            const uint8x16x3_t sv = vld3q_u8(srow + x * 3);
            const uint8x16x3_t tv = vld3q_u8(trow + x * 3);
            sb = vpadalq_u16(sb, vpaddlq_u8(sv.val[0]));
            sg = vpadalq_u16(sg, vpaddlq_u8(sv.val[1]));
            sr = vpadalq_u16(sr, vpaddlq_u8(sv.val[2]));

            const uint8x8_t sb_l = vget_low_u8(sv.val[0]), sb_h = vget_high_u8(sv.val[0]);
            const uint8x8_t sg_l = vget_low_u8(sv.val[1]), sg_h = vget_high_u8(sv.val[1]);
            const uint8x8_t sr_l = vget_low_u8(sv.val[2]), sr_h = vget_high_u8(sv.val[2]);
            qb = vpadalq_u16(qb, vmull_u8(sb_l, sb_l));
            qb = vpadalq_u16(qb, vmull_u8(sb_h, sb_h));
            qg = vpadalq_u16(qg, vmull_u8(sg_l, sg_l));
            qg = vpadalq_u16(qg, vmull_u8(sg_h, sg_h));
            qr = vpadalq_u16(qr, vmull_u8(sr_l, sr_l));
            qr = vpadalq_u16(qr, vmull_u8(sr_h, sr_h));

            db = vpadalq_u16(db, vmull_u8(sb_l, vget_low_u8(tv.val[0])));
            db = vpadalq_u16(db, vmull_u8(sb_h, vget_high_u8(tv.val[0])));
            dg = vpadalq_u16(dg, vmull_u8(sg_l, vget_low_u8(tv.val[1])));
            dg = vpadalq_u16(dg, vmull_u8(sg_h, vget_high_u8(tv.val[1])));
            dr = vpadalq_u16(dr, vmull_u8(sr_l, vget_low_u8(tv.val[2])));
            dr = vpadalq_u16(dr, vmull_u8(sr_h, vget_high_u8(tv.val[2])));
        }
        sum_i[0] += vaddvq_u32(sb); sum_i[1] += vaddvq_u32(sg); sum_i[2] += vaddvq_u32(sr);
        sq_i[0]  += vaddvq_u32(qb); sq_i[1]  += vaddvq_u32(qg); sq_i[2]  += vaddvq_u32(qr);
        dot[0]   += vaddvq_u32(db); dot[1]   += vaddvq_u32(dg); dot[2]   += vaddvq_u32(dr);
    }
#endif
    std::uint32_t lb = 0, lg = 0, lr = 0;
    std::uint32_t qb_s = 0, qg_s = 0, qr_s = 0;
    std::uint32_t db_s = 0, dg_s = 0, dr_s = 0;
    for (; x < w; ++x) {
        const std::uint8_t* sp = srow + x * sc;
        const std::uint8_t* tp = trow + x * 3;
        const std::uint32_t b = sp[0], g = sp[1], r = sp[2];
        lb += b; lg += g; lr += r;
        qb_s += b * b; qg_s += g * g; qr_s += r * r;
        db_s += b * tp[0]; dg_s += g * tp[1]; dr_s += r * tp[2];
    }
    sum_i[0] += lb; sum_i[1] += lg; sum_i[2] += lr;
    sq_i[0] += qb_s; sq_i[1] += qg_s; sq_i[2] += qr_s;
    dot[0] += db_s; dot[1] += dg_s; dot[2] += dr_s;
}

struct PreparedTemplate {
    int w = 0;
    int h = 0;
    int c = 0;
    std::uint64_t n = 0;
    double inv_n = 0.0;
    std::uint64_t sum_t[3] = {0, 0, 0};
    std::uint64_t sq_t[3] = {0, 0, 0};
    double mean_t[3] = {0.0, 0.0, 0.0};
    double sq_t_total = 0.0;
    double var_t_total = 0.0;
    double min_var = 0.0;
    // 紧凑行主序原数据（用于 flat dot 与精搜）+ BGR 分离平面（用于 CCoeffNormed NEON）。
    std::vector<std::uint8_t> packed;
    std::vector<std::uint8_t> plane[3];
};

PreparedTemplate prepare_template(const ImageView& templ) {
    PreparedTemplate pt{};
    pt.w = templ.width();
    pt.h = templ.height();
    pt.c = templ.channels();
    pt.n = static_cast<std::uint64_t>(pt.w) * static_cast<std::uint64_t>(pt.h);
    const std::size_t pix = static_cast<std::size_t>(pt.n);
    pt.packed.resize(pix * static_cast<std::size_t>(pt.c));
    if (pt.c == 3) {
        pt.plane[0].resize(pix);
        pt.plane[1].resize(pix);
        pt.plane[2].resize(pix);
    }

    for (int ty = 0; ty < pt.h; ++ty) {
        const std::uint8_t* trow = templ.row(ty);
        std::uint8_t* dst = pt.packed.data() + static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w * pt.c);
        std::copy_n(trow, pt.w * pt.c, dst);
        if (pt.c == 1) {
            sum_sq_u8_flat(trow, pt.w, pt.sum_t[0], pt.sq_t[0]);
        } else {
            const std::size_t row_off = static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
            std::uint8_t* pb = pt.plane[0].data() + row_off;
            std::uint8_t* pg = pt.plane[1].data() + row_off;
            std::uint8_t* pr = pt.plane[2].data() + row_off;
            std::uint32_t sb = 0, sg = 0, sr = 0;
            std::uint32_t qb = 0, qg = 0, qr = 0;
            for (int tx = 0; tx < pt.w; ++tx) {
                const std::uint32_t b = trow[tx * 3 + 0];
                const std::uint32_t g = trow[tx * 3 + 1];
                const std::uint32_t r = trow[tx * 3 + 2];
                pb[tx] = static_cast<std::uint8_t>(b);
                pg[tx] = static_cast<std::uint8_t>(g);
                pr[tx] = static_cast<std::uint8_t>(r);
                sb += b; sg += g; sr += r;
                qb += b * b; qg += g * g; qr += r * r;
            }
            pt.sum_t[0] += sb; pt.sum_t[1] += sg; pt.sum_t[2] += sr;
            pt.sq_t[0] += qb; pt.sq_t[1] += qg; pt.sq_t[2] += qr;
        }
    }

    pt.inv_n = (pt.n > 0) ? (1.0 / static_cast<double>(pt.n)) : 0.0;
    pt.min_var = 1e-4 * static_cast<double>(pt.n) * static_cast<double>(pt.c);
    for (int k = 0; k < pt.c; ++k) {
        pt.mean_t[k] = static_cast<double>(pt.sum_t[k]) * pt.inv_n;
        pt.sq_t_total += static_cast<double>(pt.sq_t[k]);
        pt.var_t_total += exact_channel_variance(pt.sum_t[k], pt.sq_t[k], pt.n, pt.inv_n);
    }
    return pt;
}

double score_from_moments(const PreparedTemplate& pt,
                          const std::uint64_t sum_i[3],
                          const std::uint64_t sq_i[3],
                          const std::uint64_t dot[3],
                          MatchMethod method) {
    if (method == MatchMethod::CCoeffNormed) {
        double var_i = 0.0;
        double num = 0.0;
        for (int k = 0; k < pt.c; ++k) {
            var_i += exact_channel_variance(sum_i[k], sq_i[k], pt.n, pt.inv_n);
            num += static_cast<double>(dot[k]) - static_cast<double>(sum_i[k]) * pt.mean_t[k];
        }
        if (var_i <= pt.min_var || pt.var_t_total <= pt.min_var) {
            return 0.0;
        }
        const double den = std::sqrt(var_i * pt.var_t_total);
        if (den <= 1e-12) {
            return 0.0;
        }
        return std::clamp(num / den, -1.0, 1.0);
    }

    double sq_i_total = 0.0;
    double dot_total = 0.0;
    for (int k = 0; k < pt.c; ++k) {
        sq_i_total += static_cast<double>(sq_i[k]);
        dot_total += static_cast<double>(dot[k]);
    }
    const double sq_diff = std::max(0.0, sq_i_total - 2.0 * dot_total + pt.sq_t_total);
    const double den = std::sqrt(sq_i_total * pt.sq_t_total);
    if (den <= 1e-12) {
        return (sq_diff <= 1e-12) ? 1.0 : 0.0;
    }
    return std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
}

double eval_patch_prepared(const ImageView& src, int ox, int oy, const PreparedTemplate& pt, MatchMethod method) {
    const int sc = src.channels();
    std::uint64_t sum_i[3] = {0, 0, 0};
    std::uint64_t sq_i[3] = {0, 0, 0};
    std::uint64_t dot[3] = {0, 0, 0};

    if (pt.c == 1) {
        for (int ty = 0; ty < pt.h; ++ty) {
            const std::uint8_t* srow = src.row(oy + ty) + ox * sc;
            const std::uint8_t* trow = pt.packed.data() + static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
            if (sc == 1) {
                sum_sq_u8_flat(srow, pt.w, sum_i[0], sq_i[0]);
                dot[0] += dot_u8_flat(srow, trow, pt.w);
            } else {
                std::uint32_t ts = 0, tq = 0, td = 0;
                for (int tx = 0; tx < pt.w; ++tx) {
                    const std::uint32_t iv = srow[tx * sc];
                    ts += iv;
                    tq += iv * iv;
                    td += iv * trow[tx];
                }
                sum_i[0] += ts;
                sq_i[0] += tq;
                dot[0] += td;
            }
        }
    } else {
        for (int ty = 0; ty < pt.h; ++ty) {
            const std::uint8_t* srow = src.row(oy + ty) + ox * sc;
            const std::uint8_t* trow = pt.packed.data() + static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w * 3);
            sum_sq_dot_bgr_row(srow, sc, trow, pt.w, sum_i, sq_i, dot);
        }
    }
    return score_from_moments(pt, sum_i, sq_i, dot, method);
}

// 精确 2x2 盒式降采样（保留前 keep_c 通道，无浮点漂移）。
Image downsample_2x_box(const ImageView& src, int keep_c) {
    const int cw = src.width() / 2;
    const int ch = src.height() / 2;
    const int sc = src.channels();
    if (cw <= 0 || ch <= 0 || keep_c <= 0 || sc < keep_c) {
        return {};
    }
    Image out(cw, ch, keep_c, 0);
    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* r0 = src.row(y * 2);
        const std::uint8_t* r1 = src.row(y * 2 + 1);
        std::uint8_t* dst = out.row(y);
        if (keep_c == 1 && sc == 1) {
            for (int x = 0; x < cw; ++x) {
                const int sx = x * 2;
                const unsigned sum = static_cast<unsigned>(r0[sx]) + r0[sx + 1] + r1[sx] + r1[sx + 1];
                dst[x] = static_cast<std::uint8_t>((sum + 2u) >> 2);
            }
        } else {
            for (int x = 0; x < cw; ++x) {
                const std::uint8_t* p00 = r0 + (x * 2) * sc;
                const std::uint8_t* p01 = p00 + sc;
                const std::uint8_t* p10 = r1 + (x * 2) * sc;
                const std::uint8_t* p11 = p10 + sc;
                std::uint8_t* dp = dst + x * keep_c;
                for (int k = 0; k < keep_c; ++k) {
                    const unsigned sum = static_cast<unsigned>(p00[k]) + p01[k] + p10[k] + p11[k];
                    dp[k] = static_cast<std::uint8_t>((sum + 2u) >> 2);
                }
            }
        }
    }
    return out;
}

struct CoarsePeak {
    double score = -std::numeric_limits<double>::infinity();
    int x = 0;
    int y = 0;
    bool valid = false;
};

template <typename SumT>
MatchResult match_unmasked_sat_impl(const ImageView& src,
                                    const PreparedTemplate& pt,
                                    MatchMethod method,
                                    std::vector<CoarsePeak>* out_tile_peaks,
                                    int tile_size) {
    MatchResult best{};
    const int sw = src.width();
    const int sh = src.height();
    const int sc = src.channels();
    const int out_w = sw - pt.w + 1;
    const int out_h = sh - pt.h + 1;
    best.score = -std::numeric_limits<double>::infinity();

    if (method == MatchMethod::CCoeffNormed && pt.var_t_total <= pt.min_var) {
        best.score = 0.0;
        best.location = {0, 0};
        best.valid = true;
        if (out_tile_peaks != nullptr) {
            out_tile_peaks->assign(1, CoarsePeak{0.0, 0, 0, true});
        }
        return best;
    }

    // 整数积分图 (SAT of I and I*I)：完全消除浮点前缀和累加漂移。
    const int iw = sw + 1;
    const int ih = sh + 1;
    const auto plane_size = static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih);
    std::vector<SumT> sat_sum(plane_size * static_cast<std::size_t>(pt.c), SumT{0});
    std::vector<std::uint64_t> sat_sq(plane_size * static_cast<std::size_t>(pt.c), 0u);

    for (int y = 0; y < sh; ++y) {
        const std::uint8_t* srow = src.row(y);
        SumT row_sum[3] = {0, 0, 0};
        std::uint64_t row_sq[3] = {0, 0, 0};
        const auto row_top = static_cast<std::size_t>(y) * static_cast<std::size_t>(iw);
        const auto row_cur = static_cast<std::size_t>(y + 1) * static_cast<std::size_t>(iw);
        for (int x = 0; x < sw; ++x) {
            const std::uint8_t* sp = srow + x * sc;
            for (int k = 0; k < pt.c; ++k) {
                const std::uint32_t v = sp[k];
                row_sum[k] += static_cast<SumT>(v);
                row_sq[k] += static_cast<std::uint64_t>(v * v);
                const auto off = static_cast<std::size_t>(k) * plane_size;
                const auto col = static_cast<std::size_t>(x + 1);
                sat_sum[off + row_cur + col] = sat_sum[off + row_top + col] + row_sum[k];
                sat_sq[off + row_cur + col] = sat_sq[off + row_top + col] + row_sq[k];
            }
        }
    }

    auto box_sum = [&](int k, int x, int y) -> std::uint64_t {
        const auto off = static_cast<std::size_t>(k) * plane_size;
        const auto r0 = off + static_cast<std::size_t>(y) * static_cast<std::size_t>(iw);
        const auto r1 = off + static_cast<std::size_t>(y + pt.h) * static_cast<std::size_t>(iw);
        const auto c0 = static_cast<std::size_t>(x);
        const auto c1 = static_cast<std::size_t>(x + pt.w);
        return static_cast<std::uint64_t>(sat_sum[r1 + c1] - sat_sum[r1 + c0] - sat_sum[r0 + c1] + sat_sum[r0 + c0]);
    };
    auto box_sq = [&](int k, int x, int y) -> std::uint64_t {
        const auto off = static_cast<std::size_t>(k) * plane_size;
        const auto r0 = off + static_cast<std::size_t>(y) * static_cast<std::size_t>(iw);
        const auto r1 = off + static_cast<std::size_t>(y + pt.h) * static_cast<std::size_t>(iw);
        const auto c0 = static_cast<std::size_t>(x);
        const auto c1 = static_cast<std::size_t>(x + pt.w);
        return sat_sq[r1 + c1] - sat_sq[r1 + c0] - sat_sq[r0 + c1] + sat_sq[r0 + c0];
    };

    const int tiles_x = (out_tile_peaks != nullptr) ? ((out_w + tile_size - 1) / tile_size) : 0;
    const int tiles_y = (out_tile_peaks != nullptr) ? ((out_h + tile_size - 1) / tile_size) : 0;
    if (out_tile_peaks != nullptr) {
        out_tile_peaks->assign(static_cast<std::size_t>(tiles_x) * static_cast<std::size_t>(tiles_y), CoarsePeak{});
    }

    const int flat_row_bytes = pt.w * pt.c;
    const bool use_flat_sqdiff = (method == MatchMethod::OneMinusSqDiffNormed && sc == pt.c);

    for (int y = 0; y < out_h; ++y) {
        const int ty_tile = (out_tile_peaks != nullptr) ? (y / tile_size) : 0;
        for (int x = 0; x < out_w; ++x) {
            double score = 0.0;
            if (method == MatchMethod::CCoeffNormed) {
                std::uint64_t si[3] = {0, 0, 0};
                double var_i_total = 0.0;
                for (int k = 0; k < pt.c; ++k) {
                    si[k] = box_sum(k, x, y);
                    const std::uint64_t sqi = box_sq(k, x, y);
                    var_i_total += exact_channel_variance(si[k], sqi, pt.n, pt.inv_n);
                }
                // 纯色/近常量窗口 O(1) 跳过点积，并严格输出 0.0。
                if (var_i_total > pt.min_var) {
                    std::uint64_t dot[3] = {0, 0, 0};
                    if (pt.c == 1) {
                        for (int ty = 0; ty < pt.h; ++ty) {
                            const std::uint8_t* srow = src.row(y + ty) + x * sc;
                            const std::uint8_t* trow =
                                pt.packed.data() + static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
                            if (sc == 1) {
                                dot[0] += dot_u8_flat(srow, trow, pt.w);
                            } else {
                                std::uint32_t td = 0;
                                for (int tx = 0; tx < pt.w; ++tx) {
                                    td += static_cast<std::uint32_t>(srow[tx * sc]) * trow[tx];
                                }
                                dot[0] += td;
                            }
                        }
                    } else {
                        for (int ty = 0; ty < pt.h; ++ty) {
                            const std::size_t roff = static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
                            const std::uint8_t* srow = src.row(y + ty) + x * sc;
                            dot_bgr_planar_row(srow, sc,
                                               pt.plane[0].data() + roff,
                                               pt.plane[1].data() + roff,
                                               pt.plane[2].data() + roff,
                                               pt.w, dot);
                        }
                    }
                    double num = 0.0;
                    for (int k = 0; k < pt.c; ++k) {
                        num += static_cast<double>(dot[k]) - static_cast<double>(si[k]) * pt.mean_t[k];
                    }
                    const double den = std::sqrt(var_i_total * pt.var_t_total);
                    score = (den <= 1e-12) ? 0.0 : std::clamp(num / den, -1.0, 1.0);
                }
            } else {
                std::uint64_t sq_i_total_u = 0;
                for (int k = 0; k < pt.c; ++k) {
                    sq_i_total_u += box_sq(k, x, y);
                }
                const double sq_i_total = static_cast<double>(sq_i_total_u);
                const double den = std::sqrt(sq_i_total * pt.sq_t_total);
                if (den <= 1e-12) {
                    const double sq_diff = sq_i_total + pt.sq_t_total;
                    score = (sq_diff <= 1e-12) ? 1.0 : 0.0;
                } else {
                    std::uint64_t dot_total_u = 0;
                    if (use_flat_sqdiff) {
                        for (int ty = 0; ty < pt.h; ++ty) {
                            const std::uint8_t* srow = src.row(y + ty) + x * sc;
                            const std::uint8_t* trow =
                                pt.packed.data() +
                                static_cast<std::size_t>(ty) * static_cast<std::size_t>(flat_row_bytes);
                            dot_total_u += dot_u8_flat(srow, trow, flat_row_bytes);
                        }
                    } else if (pt.c == 1) {
                        for (int ty = 0; ty < pt.h; ++ty) {
                            const std::uint8_t* srow = src.row(y + ty) + x * sc;
                            const std::uint8_t* trow =
                                pt.packed.data() + static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
                            std::uint32_t td = 0;
                            for (int tx = 0; tx < pt.w; ++tx) {
                                td += static_cast<std::uint32_t>(srow[tx * sc]) * trow[tx];
                            }
                            dot_total_u += td;
                        }
                    } else {
                        std::uint64_t dot[3] = {0, 0, 0};
                        for (int ty = 0; ty < pt.h; ++ty) {
                            const std::size_t roff = static_cast<std::size_t>(ty) * static_cast<std::size_t>(pt.w);
                            const std::uint8_t* srow = src.row(y + ty) + x * sc;
                            dot_bgr_planar_row(srow, sc,
                                               pt.plane[0].data() + roff,
                                               pt.plane[1].data() + roff,
                                               pt.plane[2].data() + roff,
                                               pt.w, dot);
                        }
                        dot_total_u = dot[0] + dot[1] + dot[2];
                    }
                    const double sq_diff = std::max(
                        0.0, sq_i_total - 2.0 * static_cast<double>(dot_total_u) + pt.sq_t_total);
                    score = std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
                }
            }

            if (score > best.score) {
                best.score = score;
                best.location = {x, y};
                best.valid = true;
            }
            if (out_tile_peaks != nullptr) {
                const auto tidx = static_cast<std::size_t>(ty_tile) * static_cast<std::size_t>(tiles_x) +
                                  static_cast<std::size_t>(x / tile_size);
                CoarsePeak& cell = (*out_tile_peaks)[tidx];
                if (!cell.valid || score > cell.score) {
                    cell.score = score;
                    cell.x = x;
                    cell.y = y;
                    cell.valid = true;
                }
            }
        }
    }
    return best;
}

MatchResult match_unmasked_sat(const ImageView& src,
                               const PreparedTemplate& pt,
                               MatchMethod method,
                               std::vector<CoarsePeak>* out_tile_peaks = nullptr,
                               int tile_size = 4) {
    const std::uint64_t pixels = static_cast<std::uint64_t>(src.width()) * static_cast<std::uint64_t>(src.height());
    // pixels <= 16M 时 sum(I) <= 4.08e9 < UINT32_MAX，使用 uint32_t SAT 减半缓存占用。
    if (pixels <= 16000000ULL) {
        return match_unmasked_sat_impl<std::uint32_t>(src, pt, method, out_tile_peaks, tile_size);
    }
    return match_unmasked_sat_impl<std::uint64_t>(src, pt, method, out_tile_peaks, tile_size);
}

double match_patch_unmasked(const ImageView& patch, const ImageView& templ, MatchMethod method) {
    const PreparedTemplate pt = prepare_template(templ);
    return eval_patch_prepared(patch, 0, 0, pt, method);
}

double match_patch_masked(const ImageView& patch,
                          const ImageView& templ,
                          const ImageView& mask,
                          MatchMethod method) {
    const int w = templ.width();
    const int h = templ.height();
    const int c = templ.channels();
    const int sc = patch.channels();

    double w_sum = 0.0;
    double sum_i[3] = {0.0, 0.0, 0.0};
    double sum_t[3] = {0.0, 0.0, 0.0};
    double sq_i[3] = {0.0, 0.0, 0.0};
    double sq_t[3] = {0.0, 0.0, 0.0};
    double dot[3] = {0.0, 0.0, 0.0};

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* prow = patch.row(y);
        const std::uint8_t* trow = templ.row(y);
        const std::uint8_t* mrow = mask.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t mv = mrow[x];
            if (mv == 0) {
                continue;
            }
            const double weight = static_cast<double>(mv) / 255.0;
            w_sum += weight;
            const std::uint8_t* pp = prow + x * sc;
            const std::uint8_t* tp = trow + x * c;
            for (int k = 0; k < c; ++k) {
                const double iv = static_cast<double>(pp[k]);
                const double tv = static_cast<double>(tp[k]);
                sum_i[k] += weight * iv;
                sum_t[k] += weight * tv;
                sq_i[k] += weight * iv * iv;
                sq_t[k] += weight * tv * tv;
                dot[k] += weight * iv * tv;
            }
        }
    }

    if (w_sum <= 1e-12) {
        return 0.0;
    }

    if (method == MatchMethod::CCoeffNormed) {
        double num = 0.0;
        double var_i = 0.0;
        double var_t = 0.0;
        for (int k = 0; k < c; ++k) {
            const double mi = sum_i[k] / w_sum;
            const double mt = sum_t[k] / w_sum;
            num += dot[k] - sum_i[k] * mt - sum_t[k] * mi + w_sum * mi * mt;
            var_i += std::max(0.0, sq_i[k] - 2.0 * mi * sum_i[k] + w_sum * mi * mi);
            var_t += std::max(0.0, sq_t[k] - 2.0 * mt * sum_t[k] + w_sum * mt * mt);
        }
        const double min_var = 1e-4 * w_sum * static_cast<double>(c);
        if (var_i <= min_var || var_t <= min_var) {
            return 0.0;
        }
        const double den = std::sqrt(var_i * var_t);
        if (den <= 1e-12) {
            return 0.0;
        }
        return std::clamp(num / den, -1.0, 1.0);
    }

    double sq_diff = 0.0;
    double norm_i = 0.0;
    double norm_t = 0.0;
    for (int k = 0; k < c; ++k) {
        sq_diff += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
        norm_i += sq_i[k];
        norm_t += sq_t[k];
    }
    const double den = std::sqrt(norm_i * norm_t);
    if (den <= 1e-12) {
        return (sq_diff <= 1e-12) ? 1.0 : 0.0;
    }
    return std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
}

} // namespace

double match_patch_score(const ImageView& patch,
                         const ImageView& templ,
                         MatchMethod method,
                         const ImageView& mask) {
    if (patch.empty() || templ.empty()) {
        return 0.0;
    }
    if (patch.width() != templ.width() || patch.height() != templ.height()) {
        return 0.0;
    }
    if (templ.channels() != 1 && templ.channels() != 3) {
        return 0.0;
    }
    if (patch.channels() < templ.channels()) {
        return 0.0;
    }
    if (!mask.empty()) {
        if (mask.width() != templ.width() || mask.height() != templ.height() || mask.channels() != 1) {
            return 0.0;
        }
        return match_patch_masked(patch, templ, mask, method);
    }
    return match_patch_unmasked(patch, templ, method);
}

MatchResult match_template_best(const ImageView& src,
                                const ImageView& templ,
                                MatchMethod method,
                                const ImageView& mask) {
    MatchResult best;
    if (src.empty() || templ.empty()) {
        return best;
    }
    const int sw = src.width();
    const int sh = src.height();
    const int tw = templ.width();
    const int th = templ.height();
    const int c = templ.channels();
    if (sw < tw || sh < th || (c != 1 && c != 3) || src.channels() < c) {
        return best;
    }

    const int out_w = sw - tw + 1;
    const int out_h = sh - th + 1;
    best.score = -std::numeric_limits<double>::infinity();

    if (!mask.empty()) {
        if (mask.width() != tw || mask.height() != th || mask.channels() != 1) {
            return {};
        }
        // 预提取非零掩膜像素，减少透明区无效乘法。
        struct MaskedTap {
            int x;
            int y;
            double w;
            double t[3];
        };
        std::vector<MaskedTap> taps;
        taps.reserve(static_cast<std::size_t>(tw * th));
        double w_sum = 0.0;
        double sum_t[3] = {0.0, 0.0, 0.0};
        double sq_t[3] = {0.0, 0.0, 0.0};
        for (int ty = 0; ty < th; ++ty) {
            const std::uint8_t* trow = templ.row(ty);
            const std::uint8_t* mrow = mask.row(ty);
            for (int tx = 0; tx < tw; ++tx) {
                if (mrow[tx] == 0) {
                    continue;
                }
                const double wv = static_cast<double>(mrow[tx]) / 255.0;
                MaskedTap tap{tx, ty, wv, {0.0, 0.0, 0.0}};
                for (int k = 0; k < c; ++k) {
                    const double tv = static_cast<double>(trow[tx * c + k]);
                    tap.t[k] = tv;
                    sum_t[k] += wv * tv;
                    sq_t[k] += wv * tv * tv;
                }
                w_sum += wv;
                taps.push_back(tap);
            }
        }
        if (w_sum <= 1e-12) {
            return {};
        }
        double mean_t[3] = {0.0, 0.0, 0.0};
        double var_t_total = 0.0;
        double norm_t_total = 0.0;
        for (int k = 0; k < c; ++k) {
            mean_t[k] = sum_t[k] / w_sum;
            var_t_total += std::max(0.0, sq_t[k] - 2.0 * mean_t[k] * sum_t[k] + w_sum * mean_t[k] * mean_t[k]);
            norm_t_total += sq_t[k];
        }
        const int sc = src.channels();
        for (int y = 0; y < out_h; ++y) {
            for (int x = 0; x < out_w; ++x) {
                double sum_i[3] = {0.0, 0.0, 0.0};
                double sq_i[3] = {0.0, 0.0, 0.0};
                double dot[3] = {0.0, 0.0, 0.0};
                for (const MaskedTap& tap : taps) {
                    const std::uint8_t* sp = src.row(y + tap.y) + (x + tap.x) * sc;
                    for (int k = 0; k < c; ++k) {
                        const double iv = static_cast<double>(sp[k]);
                        const double wiv = tap.w * iv;
                        sum_i[k] += wiv;
                        sq_i[k] += wiv * iv;
                        dot[k] += wiv * tap.t[k];
                    }
                }
                double score = 0.0;
                if (method == MatchMethod::CCoeffNormed) {
                    double num = 0.0;
                    double var_i = 0.0;
                    for (int k = 0; k < c; ++k) {
                        const double mi = sum_i[k] / w_sum;
                        num += dot[k] - sum_i[k] * mean_t[k] - sum_t[k] * mi + w_sum * mi * mean_t[k];
                        var_i += std::max(0.0, sq_i[k] - 2.0 * mi * sum_i[k] + w_sum * mi * mi);
                    }
                    const double min_var = 1e-4 * w_sum * static_cast<double>(c);
                    if (var_i <= min_var || var_t_total <= min_var) {
                        score = 0.0;
                    } else {
                        const double den = std::sqrt(var_i * var_t_total);
                        score = (den <= 1e-12) ? 0.0 : std::clamp(num / den, -1.0, 1.0);
                    }
                } else {
                    double sq_diff = 0.0;
                    double norm_i = 0.0;
                    for (int k = 0; k < c; ++k) {
                        sq_diff += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
                        norm_i += sq_i[k];
                    }
                    const double den = std::sqrt(norm_i * norm_t_total);
                    score = (den <= 1e-12) ? ((sq_diff <= 1e-12) ? 1.0 : 0.0)
                                           : std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
                }
                if (score > best.score) {
                    best.score = score;
                    best.location = {x, y};
                    best.valid = true;
                }
            }
        }
        return best;
    }

    // 无掩膜路径：整数 SAT + ARM64 NEON 点积；大 ROI 自动走 2x 粗到精金字塔 (Top-6 spaced peaks + ±3px 精搜)。
    const PreparedTemplate pt = prepare_template(templ);
    if (method == MatchMethod::CCoeffNormed && pt.var_t_total <= pt.min_var) {
        best.score = 0.0;
        best.location = {0, 0};
        best.valid = true;
        return best;
    }

    const std::int64_t search_span =
        static_cast<std::int64_t>(sw - tw) * static_cast<std::int64_t>(sh - th);
    const bool allow_pyramid =
        (sw >= 160 && sh >= 120 && tw >= 16 && th >= 16 && search_span >= 16000);
    if (allow_pyramid) {
        const Image src_half = downsample_2x_box(src, c);
        const Image templ_half = downsample_2x_box(templ, c);
        if (!src_half.empty() && !templ_half.empty() &&
            src_half.width() >= templ_half.width() && src_half.height() >= templ_half.height()) {
            const PreparedTemplate pt_half = prepare_template(templ_half.view());
            // 若高频纹理（如 1px 棋盘格）在 2x 下采样后退化为近常量，自动回退全分辨率精确穷举。
            const bool coarse_degenerate =
                (pt_half.var_t_total <= pt_half.min_var) && (pt.var_t_total > pt.min_var);
            if (!coarse_degenerate) {
                constexpr int kTileSize = 4;
                constexpr int kTopK = 6;
                constexpr int kMinPeakDist = 3;
                constexpr int kRefineRadius = 3;

                std::vector<CoarsePeak> tile_peaks;
                (void)match_unmasked_sat(src_half.view(), pt_half, method, &tile_peaks, kTileSize);

                std::vector<CoarsePeak> candidates;
                candidates.reserve(tile_peaks.size());
                for (const CoarsePeak& pk : tile_peaks) {
                    if (pk.valid) {
                        candidates.push_back(pk);
                    }
                }
                std::sort(candidates.begin(), candidates.end(), [](const CoarsePeak& a, const CoarsePeak& b) {
                    if (a.score != b.score) return a.score > b.score;
                    if (a.y != b.y) return a.y < b.y;
                    return a.x < b.x;
                });

                std::vector<CoarsePeak> chosen;
                chosen.reserve(kTopK);
                for (const CoarsePeak& pk : candidates) {
                    bool spaced = true;
                    for (const CoarsePeak& prev : chosen) {
                        if (std::abs(pk.x - prev.x) < kMinPeakDist &&
                            std::abs(pk.y - prev.y) < kMinPeakDist) {
                            spaced = false;
                            break;
                        }
                    }
                    if (spaced) {
                        chosen.push_back(pk);
                        if (static_cast<int>(chosen.size()) >= kTopK) {
                            break;
                        }
                    }
                }
                if (chosen.empty()) {
                    chosen.push_back({0.0, 0, 0, true});
                }

                // 在 Top-K 粗峰的 ±3px 全分辨率邻域精确评估，并对重叠坐标去重。
                std::vector<std::uint64_t> visited;
                visited.reserve(chosen.size() * 49u);
                for (const CoarsePeak& pk : chosen) {
                    const int cx = pk.x * 2;
                    const int cy = pk.y * 2;
                    const int x0 = std::max(0, cx - kRefineRadius);
                    const int y0 = std::max(0, cy - kRefineRadius);
                    const int x1 = std::min(out_w - 1, cx + kRefineRadius);
                    const int y1 = std::min(out_h - 1, cy + kRefineRadius);
                    for (int ry = y0; ry <= y1; ++ry) {
                        for (int rx = x0; rx <= x1; ++rx) {
                            const std::uint64_t key =
                                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ry)) << 32) |
                                static_cast<std::uint64_t>(static_cast<std::uint32_t>(rx));
                            if (std::find(visited.begin(), visited.end(), key) != visited.end()) {
                                continue;
                            }
                            visited.push_back(key);
                            const double score = eval_patch_prepared(src, rx, ry, pt, method);
                            if (score > best.score) {
                                best.score = score;
                                best.location = {rx, ry};
                                best.valid = true;
                            }
                        }
                    }
                }
                return best;
            }
        }
    }

    return match_unmasked_sat(src, pt, method);
}

std::vector<Segment> hough_lines_p(const ImageView& binary_mask,
                                   double rho,
                                   double theta,
                                   int threshold,
                                   double min_line_length,
                                   double max_line_gap) {
    std::vector<Segment> lines;
    if (binary_mask.empty() || binary_mask.channels() != 1 || rho <= 0.0 || theta <= 0.0 || threshold <= 0) {
        return lines;
    }

    const int width = binary_mask.width();
    const int height = binary_mask.height();
    const int num_angle = std::max(1, static_cast<int>(std::lround(kPi / theta)));
    const int num_rho = std::max(1, static_cast<int>(std::lround(((width + height) * 2 + 1) / rho)));
    const double irho = 1.0 / rho;
    const int rho_half = (num_rho - 1) / 2;

    std::vector<double> trig_cos(static_cast<std::size_t>(num_angle));
    std::vector<double> trig_sin(static_cast<std::size_t>(num_angle));
    for (int n = 0; n < num_angle; ++n) {
        const double ang = n * theta;
        trig_cos[static_cast<std::size_t>(n)] = std::cos(ang) * irho;
        trig_sin[static_cast<std::size_t>(n)] = std::sin(ang) * irho;
    }

    std::vector<std::uint8_t> active(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    std::vector<Point> nonzeros;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = binary_mask.row(y);
        for (int x = 0; x < width; ++x) {
            if (row[x] != 0) {
                active[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                       static_cast<std::size_t>(x)] = 1;
                nonzeros.push_back({x, y});
            }
        }
    }
    if (static_cast<int>(nonzeros.size()) < threshold) {
        return lines;
    }

    // 使用固定种子打乱顺序，兼顾 Matas 概率霍夫早退性能与单元测试 100% 确定性。
    std::mt19937 rng(0x50455449u);
    std::shuffle(nonzeros.begin(), nonzeros.end(), rng);

    std::vector<int> accum(static_cast<std::size_t>(num_angle) * static_cast<std::size_t>(num_rho), 0);
    std::vector<std::uint8_t> voted(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    const int max_gap = std::max(0, static_cast<int>(std::lround(max_line_gap)));
    constexpr int kShift = 16;
    constexpr int kMaxLines = 512;

    for (const Point pt : nonzeros) {
        const auto p_idx = static_cast<std::size_t>(pt.y) * static_cast<std::size_t>(width) +
                           static_cast<std::size_t>(pt.x);
        if (active[p_idx] == 0) {
            continue;
        }
        voted[p_idx] = 1;

        int max_val = threshold - 1;
        int max_n = -1;
        for (int n = 0; n < num_angle; ++n) {
            const int r = static_cast<int>(std::lround(pt.x * trig_cos[static_cast<std::size_t>(n)] +
                                                       pt.y * trig_sin[static_cast<std::size_t>(n)])) +
                          rho_half;
            if (r < 0 || r >= num_rho) {
                continue;
            }
            const auto a_idx = static_cast<std::size_t>(n) * static_cast<std::size_t>(num_rho) +
                               static_cast<std::size_t>(r);
            const int val = ++accum[a_idx];
            if (val > max_val) {
                max_val = val;
                max_n = n;
            }
        }
        if (max_n < 0) {
            continue;
        }

        // 沿垂直于法向 (cos, sin) 的切向做双向像素步进（同 cv::HoughLinesProbabilistic）。
        const double a = -trig_sin[static_cast<std::size_t>(max_n)] * rho;
        const double b = trig_cos[static_cast<std::size_t>(max_n)] * rho;
        int x0 = pt.x;
        int y0 = pt.y;
        int dx0 = 0;
        int dy0 = 0;
        bool xflag = false;
        if (std::abs(a) > std::abs(b)) {
            xflag = true;
            dx0 = (a > 0.0) ? 1 : -1;
            dy0 = static_cast<int>(std::lround(b * (1 << kShift) / std::abs(a)));
            y0 = (y0 << kShift) + (1 << (kShift - 1));
        } else {
            xflag = false;
            dy0 = (b > 0.0) ? 1 : -1;
            dx0 = static_cast<int>(std::lround(a * (1 << kShift) / std::abs(b)));
            x0 = (x0 << kShift) + (1 << (kShift - 1));
        }

        Point line_end[2] = {pt, pt};
        for (int k = 0; k < 2; ++k) {
            int gap = 0;
            int x = x0;
            int y = y0;
            const int dx = (k == 0) ? dx0 : -dx0;
            const int dy = (k == 0) ? dy0 : -dy0;
            while (true) {
                const int i1 = xflag ? x : (x >> kShift);
                const int j1 = xflag ? (y >> kShift) : y;
                if (i1 < 0 || i1 >= width || j1 < 0 || j1 >= height) {
                    break;
                }
                const auto idx = static_cast<std::size_t>(j1) * static_cast<std::size_t>(width) +
                                 static_cast<std::size_t>(i1);
                if (active[idx] != 0) {
                    gap = 0;
                    line_end[k] = {i1, j1};
                } else if (++gap > max_gap) {
                    break;
                }
                x += dx;
                y += dy;
            }
        }

        const double seg_len = std::hypot(static_cast<double>(line_end[1].x - line_end[0].x),
                                          static_cast<double>(line_end[1].y - line_end[0].y));
        const bool good_line = seg_len >= min_line_length;

        for (int k = 0; k < 2; ++k) {
            int x = x0;
            int y = y0;
            const int dx = (k == 0) ? dx0 : -dx0;
            const int dy = (k == 0) ? dy0 : -dy0;
            while (true) {
                const int i1 = xflag ? x : (x >> kShift);
                const int j1 = xflag ? (y >> kShift) : y;
                if (i1 < 0 || i1 >= width || j1 < 0 || j1 >= height) {
                    break;
                }
                const auto idx = static_cast<std::size_t>(j1) * static_cast<std::size_t>(width) +
                                 static_cast<std::size_t>(i1);
                if (active[idx] != 0) {
                    if (good_line && voted[idx] != 0) {
                        for (int n = 0; n < num_angle; ++n) {
                            const int r = static_cast<int>(std::lround(
                                              i1 * trig_cos[static_cast<std::size_t>(n)] +
                                              j1 * trig_sin[static_cast<std::size_t>(n)])) +
                                          rho_half;
                            if (r >= 0 && r < num_rho) {
                                auto& cell = accum[static_cast<std::size_t>(n) * static_cast<std::size_t>(num_rho) +
                                                   static_cast<std::size_t>(r)];
                                if (cell > 0) {
                                    --cell;
                                }
                            }
                        }
                    }
                    if (good_line) {
                        active[idx] = 0;
                    }
                }
                if (i1 == line_end[k].x && j1 == line_end[k].y) {
                    break;
                }
                x += dx;
                y += dy;
            }
        }

        if (good_line) {
            lines.push_back({line_end[0].x, line_end[0].y, line_end[1].x, line_end[1].y});
            if (static_cast<int>(lines.size()) >= kMaxLines) {
                break;
            }
        }
    }
    return lines;
}

} // namespace petit
