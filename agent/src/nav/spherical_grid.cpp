#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <queue>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace petit::nav {

namespace {

inline int sign_i(int v) { return (v > 0) ? 1 : ((v < 0) ? -1 : 0); }

inline double wrap_pi(double rad) {
    if (!std::isfinite(rad)) return 0.0;
    double r = std::fmod(rad + kNavPi, 2.0 * kNavPi);
    if (r < 0.0) r += 2.0 * kNavPi;
    r -= kNavPi;
    return (r >= kNavPi) ? -kNavPi : r;
}

Affine2x3 make_rotation_2x3(double cx, double cy, double angle_deg_ccw) {
    const double rad = angle_deg_ccw * kDegToRad;
    const double c = std::cos(rad), s = std::sin(rad);
    Affine2x3 m{};
    m.a = {c, s, (1.0 - c) * cx - s * cy, -s, c, s * cx + (1.0 - c) * cy};
    return m;
}

bool step_allowed_scalar(double sx,
                         double sy,
                         std::optional<std::pair<int, int>> expected_sign,
                         double min_step_px,
                         double max_step_px,
                         double max_cross_px,
                         double ncc_zero) {
    const double mag = std::hypot(sx, sy);
    if (expected_sign.has_value()) {
        const int esx = expected_sign->first, esy = expected_sign->second;
        if (esx != 0 && esy == 0) return (sx * esx >= min_step_px) && (std::abs(sx) <= max_step_px) && (std::abs(sy) <= max_cross_px);
        if (esy != 0 && esx == 0) return (sy * esy >= min_step_px) && (std::abs(sy) <= max_step_px) && (std::abs(sx) <= max_cross_px);
        if (esx != 0 && esy != 0) return (sx * esx >= min_step_px * 0.5) && (sy * esy >= min_step_px * 0.5) && (mag <= max_step_px);
        return (mag >= 2.0) && (mag <= max_step_px);
    }
    return (mag >= ((ncc_zero < 0.72) ? min_step_px : 2.0)) && (mag <= max_step_px);
}

struct OverlapRigidStats { double ov_all = 0.0; int area = 0; double ov_blur = 0.0; double best_half = 0.0; };

OverlapRigidStats eval_overlap_rigid_ncc(const std::vector<float>& prev_hp,
                                         const std::vector<std::uint8_t>& prev_safe,
                                         const std::vector<float>& curr_hp,
                                         const std::vector<std::uint8_t>& curr_safe,
                                         int w,
                                         int h,
                                         const Affine2x3& m_prev_to_curr,
                                         double margin_ratio,
                                         bool need_coastal_stats) {
    OverlapRigidStats out{};
    const int mx = std::max(0, static_cast<int>(w * margin_ratio));
    const int my = std::max(0, static_cast<int>(h * std::min(0.10, margin_ratio)));
    const auto npix = static_cast<std::size_t>(w * h);
    std::vector<std::uint8_t> mp(npix, 0), mc(npix, 0);
    for (int y = my; y < h - my; ++y) {
        for (int x = mx; x < w - mx; ++x) {
            const auto i = static_cast<std::size_t>(y * w + x);
            mp[i] = prev_safe[i]; mc[i] = curr_safe[i];
        }
    }
    const auto warped = detail::warp_affine_f32(prev_hp.data(), w, h, m_prev_to_curr, w, h, 0.0f, false);
    const auto wm = detail::warp_mask_nearest(mp.data(), w, h, m_prev_to_curr, w, h);
    std::vector<std::uint8_t> valid(npix, 0);
    int y_min = h, y_max = -1, x_min = w, x_max = -1;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto i = static_cast<std::size_t>(y * w + x);
            if (wm[i] != 0 && mc[i] != 0) {
                valid[i] = 1; ++out.area;
                y_min = std::min(y_min, y); y_max = std::max(y_max, y);
                x_min = std::min(x_min, x); x_max = std::max(x_max, x);
            }
        }
    }
    if (out.area < 64) return out;
    out.ov_all = detail::zncc_f32(warped.data(), curr_hp.data(), npix, valid.data(), 64);
    if (!need_coastal_stats) return out;
    const auto wb = detail::gaussian_blur_f32_reflect(warped, w, h, 2.5);
    const auto cb = detail::gaussian_blur_f32_reflect(curr_hp, w, h, 2.5);
    out.ov_blur = detail::zncc_f32(wb.data(), cb.data(), npix, valid.data(), 64);
    const int min_half = std::max(256, out.area / 3);
    if (out.area >= 512) {
        const int ym = (y_min + y_max) / 2, xm = (x_min + x_max) / 2;
        std::vector<std::uint8_t> hm(npix, 0);
        for (int q = 0; q < 4; ++q) {
            int cnt = 0;
            for (int y = y_min; y <= y_max; ++y) {
                for (int x = x_min; x <= x_max; ++x) {
                    const auto i = static_cast<std::size_t>(y * w + x);
                    const bool keep = valid[i] != 0 && ((q == 0 && y <= ym) || (q == 1 && y > ym) ||
                                                        (q == 2 && x <= xm) || (q == 3 && x > xm));
                    hm[i] = keep ? 1 : 0; cnt += keep ? 1 : 0;
                }
            }
            if (cnt >= min_half) out.best_half = std::max(out.best_half, detail::zncc_f32(warped.data(), curr_hp.data(), npix, hm.data(), 64));
        }
    }
    return out;
}

struct RigidPairMatch { bool ok = false; Affine2x3 mat_prev_to_curr{}; double bg_dx = 0, bg_dy = 0, angle_deg = 0, conf = 0; };
struct PreppedTileFeat { int w = 0, h = 0; std::vector<float> hp, hp_clean, safe_f; std::vector<std::uint8_t> safe_mask; };

RigidPairMatch estimate_tile_rigid_pair(const PreppedTileFeat& pf,
                                        const PreppedTileFeat& cf,
                                        std::optional<std::pair<int, int>> expected_sign,
                                        double min_step_px,
                                        double max_step_px,
                                        double max_cross_px,
                                        double max_angle_deg,
                                        double inner_margin_ratio,
                                        double zero_ncc_dup_thresh,
                                        double min_overlap_ncc) {
    RigidPairMatch res{};
    const int w = pf.w, h = pf.h;
    if (w != cf.w || h != cf.h || std::min(w, h) < 32) return res;
    const int mx = std::max(2, static_cast<int>(w * inner_margin_ratio));
    const int my = std::max(2, static_cast<int>(h * std::min(0.14, inner_margin_ratio)));
    const int iw = w - 2 * mx, ih = h - 2 * my;
    if (iw < 12 || ih < 12) return res;

    std::vector<float> pi, ci;
    std::vector<std::uint8_t> zm;
    pi.reserve(static_cast<std::size_t>(iw * ih));
    ci.reserve(static_cast<std::size_t>(iw * ih));
    zm.reserve(static_cast<std::size_t>(iw * ih));
    for (int y = my; y < h - my; ++y) {
        for (int x = mx; x < w - mx; ++x) {
            const auto idx = static_cast<std::size_t>(y * w + x);
            pi.push_back(pf.hp[idx]); ci.push_back(cf.hp[idx]);
            zm.push_back((pf.safe_mask[idx] != 0 && cf.safe_mask[idx] != 0) ? 1 : 0);
        }
    }
    if (detail::buf_std_f32(pi.data(), pi.size()) < 0.18 || detail::buf_std_f32(ci.data(), ci.size()) < 0.18) return res;
    const double ncc_zero = detail::zncc_f32(pi.data(), ci.data(), pi.size(), zm.data(), 32);
    if (ncc_zero >= zero_ncc_dup_thresh) { res.conf = ncc_zero; return res; }

    const bool use_ds = (std::max(w, h) >= 520 && std::min(w, h) >= 120);
    const double ds = use_ds ? 0.5 : 1.0;
    const int dw = use_ds ? std::max(32, static_cast<int>(std::lround(w * ds))) : w;
    const int dh = use_ds ? std::max(32, static_cast<int>(std::lround(h * ds))) : h;
    const auto p_s = use_ds ? detail::resize_f32_area(pf.hp_clean.data(), w, h, dw, dh) : pf.hp_clean;
    const auto pv_s = use_ds ? detail::resize_f32_area(pf.safe_f.data(), w, h, dw, dh) : pf.safe_f;
    const auto c_s = use_ds ? detail::resize_f32_area(cf.hp_clean.data(), w, h, dw, dh) : cf.hp_clean;
    const auto cv_s = use_ds ? detail::resize_f32_area(cf.safe_f.data(), w, h, dw, dh) : cf.safe_f;

    const int ex = expected_sign.has_value() ? expected_sign->first : 0;
    const int ey = expected_sign.has_value() ? expected_sign->second : 0;
    const double w_cap = (ex != 0) ? 0.30 : 0.40;
    const double h_cap = (ey != 0) ? 0.30 : 0.52;
    const int sub_w = std::max(20, std::min({static_cast<int>(std::lround((ex != 0 ? 280.0 : 320.0) * ds)),
                                             static_cast<int>(std::lround(dw * w_cap)), dw - 2}));
    const int sub_h = std::max(20, std::min({static_cast<int>(std::lround((ey != 0 ? 130.0 : 200.0) * ds)),
                                             static_cast<int>(std::lround(dh * h_cap)), dh - 2}));
    if (sub_w < 20 || sub_h < 20 || sub_w >= dw || sub_h >= dh) return res;

    // 沿预期重叠侧放置模板，支持高达 ~65% 步长（35% 重叠）的横/纵/对角大跨步；
    // 若靠边区域落入球面黑角或动态掩膜（有效率 <0.65 或低纹理），自动向内退步。
    int tx0 = (dw - sub_w) / 2, ty0 = (dh - sub_h) / 2;
    const auto pick_tpl_origin = [&](double edge_frac) -> std::pair<int, int> {
        int x0 = (dw - sub_w) / 2;
        int y0 = (dh - sub_h) / 2;
        if (ex > 0) x0 = std::clamp(static_cast<int>(std::lround(dw * edge_frac)), 2, std::max(2, (dw - sub_w) / 2));
        else if (ex < 0) x0 = std::clamp(dw - sub_w - static_cast<int>(std::lround(dw * edge_frac)), (dw - sub_w) / 2, std::max(0, dw - sub_w - 2));
        if (ey > 0) y0 = std::clamp(static_cast<int>(std::lround(dh * edge_frac)), 2, std::max(2, (dh - sub_h) / 2));
        else if (ey < 0) y0 = std::clamp(dh - sub_h - static_cast<int>(std::lround(dh * edge_frac)), (dh - sub_h) / 2, std::max(0, dh - sub_h - 2));
        return {std::clamp(x0, 0, dw - sub_w), std::clamp(y0, 0, dh - sub_h)};
    };
    for (double frac : {0.07, 0.14, 0.22, 0.35}) {
        const auto [cx_try, cy_try] = pick_tpl_origin(frac);
        double vsum = 0.0;
        std::vector<float> probe;
        probe.reserve(static_cast<std::size_t>(sub_w * sub_h));
        for (int y = 0; y < sub_h; ++y) {
            for (int x = 0; x < sub_w; ++x) {
                const auto idx = static_cast<std::size_t>((cy_try + y) * dw + (cx_try + x));
                vsum += static_cast<double>(cv_s[idx]);
                probe.push_back(c_s[idx]);
            }
        }
        tx0 = cx_try;
        ty0 = cy_try;
        if (vsum / static_cast<double>(sub_w * sub_h) >= 0.65 && detail::buf_std_f32(probe.data(), probe.size()) >= 0.08) {
            break;
        }
    }

    const auto win_valid = detail::valid_template_window_mask(p_s.data(), pv_s.data(), dw, dh, sub_w, sub_h, 0.35, 4e-4);
    const double lim = std::max(0.0, max_angle_deg);
    std::vector<double> coarse_angles;
    if (lim < 1.5) coarse_angles.push_back(0.0);
    else {
        const double step_a = (lim <= 9.5) ? 3.0 : std::max(3.0, lim / 3.0);
        for (int k = -3; k <= 3; ++k) {
            const double a = std::round(k * step_a * 100.0) / 100.0;
            if (std::abs(a) <= lim + 0.1) coarse_angles.push_back(a);
        }
    }

    struct CoarseHit { double score, ang, sh_x, sh_y; };
    auto eval_angle_coarse = [&](double ang_deg) -> std::optional<CoarseHit> {
        const auto rot_c = (std::abs(ang_deg) < 1e-4)
                               ? c_s
                               : detail::warp_affine_f32(c_s.data(), dw, dh, make_rotation_2x3(dw * 0.5, dh * 0.5, ang_deg), dw, dh, 0.0f, false);
        std::vector<float> tpl(static_cast<std::size_t>(sub_w * sub_h));
        for (int y = 0; y < sub_h; ++y) {
            std::memcpy(tpl.data() + static_cast<std::size_t>(y * sub_w),
                        rot_c.data() + static_cast<std::size_t>((ty0 + y) * dw + tx0),
                        static_cast<std::size_t>(sub_w) * sizeof(float));
        }
        if (detail::buf_std_f32(tpl.data(), tpl.size()) < 0.08) return std::nullopt;
        int rw = 0, rh = 0;
        const auto resp = detail::match_template_ccoeff_normed_f32(p_s.data(), dw, dh, tpl.data(), sub_w, sub_h, &rw, &rh);
        if (resp.empty()) return std::nullopt;
        double best_v = -2.0;
        int bx = -1, by = -1;
        for (int ry = 0; ry < rh; ++ry) {
            for (int rx = 0; rx < rw; ++rx) {
                const auto idx = static_cast<std::size_t>(ry * rw + rx);
                if (win_valid[idx] == 0) continue;
                if (!step_allowed_scalar(rx - tx0, ry - ty0, expected_sign, min_step_px * ds, max_step_px * ds, max_cross_px * ds, ncc_zero)) continue;
                if (std::isfinite(resp[idx]) && resp[idx] > best_v) { best_v = resp[idx]; bx = rx; by = ry; }
            }
        }
        if (bx < 0 || best_v < 0.28) return std::nullopt;
        double dx_sub = 0.0, dy_sub = 0.0;
        if (bx > 0 && bx + 1 < rw) {
            const double den = 2.0 * resp[static_cast<std::size_t>(by * rw + bx)] -
                               resp[static_cast<std::size_t>(by * rw + bx - 1)] - resp[static_cast<std::size_t>(by * rw + bx + 1)];
            if (den > 1e-6) dx_sub = std::clamp(0.5 * (resp[static_cast<std::size_t>(by * rw + bx + 1)] - resp[static_cast<std::size_t>(by * rw + bx - 1)]) / den, -0.5, 0.5);
        }
        if (by > 0 && by + 1 < rh) {
            const double den = 2.0 * resp[static_cast<std::size_t>(by * rw + bx)] -
                               resp[static_cast<std::size_t>((by - 1) * rw + bx)] - resp[static_cast<std::size_t>((by + 1) * rw + bx)];
            if (den > 1e-6) dy_sub = std::clamp(0.5 * (resp[static_cast<std::size_t>((by + 1) * rw + bx)] - resp[static_cast<std::size_t>((by - 1) * rw + bx)]) / den, -0.5, 0.5);
        }
        return CoarseHit{best_v, ang_deg, (static_cast<double>(bx - tx0) + dx_sub) / ds, (static_cast<double>(by - ty0) + dy_sub) / ds};
    };

    std::vector<CoarseHit> hits;
    for (double ang : coarse_angles) {
        if (auto h_opt = eval_angle_coarse(ang); h_opt.has_value()) hits.push_back(*h_opt);
    }
    if (hits.empty()) return res;
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
    if (lim >= 1.5) {
        const double ca = hits[0].ang;
        for (double da : {-1.5, -0.75, 0.75, 1.5}) {
            const double a = std::clamp(ca + da, -lim, lim);
            if (std::abs(a - ca) >= 0.2) {
                if (auto h_opt = eval_angle_coarse(a); h_opt.has_value()) hits.push_back(*h_opt);
            }
        }
        std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
    }

    const int fsw = static_cast<int>(std::lround(sub_w / ds)), fsh = static_cast<int>(std::lround(sub_h / ds));
    const int ftx0 = static_cast<int>(std::lround(tx0 / ds)), fty0 = static_cast<int>(std::lround(ty0 / ds));
    const double cx0 = w * 0.5, cy0 = h * 0.5;
    const double ov_margin = std::min(0.09, inner_margin_ratio * 0.72);
    const int min_ov_area = std::max(256, static_cast<int>(iw * ih * 0.14));
    const double coast_floor = std::max(0.30, min_overlap_ncc - 0.06);
    const double blur_req = std::max(0.39, min_overlap_ncc + 0.01);
    const double half_req = std::max(0.45, min_overlap_ncc + 0.07);

    for (std::size_t k = 0; k < std::min<std::size_t>(3, hits.size()); ++k) {
        const auto& ch = hits[k];
        double sh_x = ch.sh_x, sh_y = ch.sh_y;
        if (use_ds && ftx0 + fsw <= w && fty0 + fsh <= h) {
            const auto rc = (std::abs(ch.ang) < 1e-4)
                                ? cf.hp_clean
                                : detail::warp_affine_f32(cf.hp_clean.data(), w, h, make_rotation_2x3(cx0, cy0, ch.ang), w, h, 0.0f, false);
            std::vector<float> ftpl(static_cast<std::size_t>(fsw * fsh));
            for (int y = 0; y < fsh; ++y) {
                std::memcpy(ftpl.data() + static_cast<std::size_t>(y * fsw),
                            rc.data() + static_cast<std::size_t>((fty0 + y) * w + ftx0),
                            static_cast<std::size_t>(fsw) * sizeof(float));
            }
            const int px0 = std::max(0, static_cast<int>(std::lround(ftx0 + sh_x)) - 6);
            const int py0 = std::max(0, static_cast<int>(std::lround(fty0 + sh_y)) - 6);
            const int px1 = std::min(w, px0 + fsw + 12), py1 = std::min(h, py0 + fsh + 12);
            if (px1 - px0 > fsw && py1 - py0 > fsh && detail::buf_std_f32(ftpl.data(), ftpl.size()) >= 0.08) {
                const int srw = px1 - px0, srh = py1 - py0;
                std::vector<float> srch(static_cast<std::size_t>(srw * srh));
                for (int y = 0; y < srh; ++y) {
                    std::memcpy(srch.data() + static_cast<std::size_t>(y * srw),
                                pf.hp_clean.data() + static_cast<std::size_t>((py0 + y) * w + px0),
                                static_cast<std::size_t>(srw) * sizeof(float));
                }
                int rw = 0, rh = 0;
                const auto rr = detail::match_template_ccoeff_normed_f32(srch.data(), srw, srh, ftpl.data(), fsw, fsh, &rw, &rh);
                double fmv = -2.0;
                int fx = 0, fy = 0;
                for (int y = 0; y < rh; ++y) {
                    for (int x = 0; x < rw; ++x) {
                        const double v = rr[static_cast<std::size_t>(y * rw + x)];
                        if (std::isfinite(v) && v > fmv) { fmv = v; fx = x; fy = y; }
                    }
                }
                if (fmv >= 0.30) {
                    double dx_s = 0.0, dy_s = 0.0;
                    if (fx > 0 && fx + 1 < rw) {
                        const double den = 2.0 * rr[static_cast<std::size_t>(fy * rw + fx)] -
                                           rr[static_cast<std::size_t>(fy * rw + fx - 1)] - rr[static_cast<std::size_t>(fy * rw + fx + 1)];
                        if (den > 1e-6) dx_s = std::clamp(0.5 * (rr[static_cast<std::size_t>(fy * rw + fx + 1)] - rr[static_cast<std::size_t>(fy * rw + fx - 1)]) / den, -0.5, 0.5);
                    }
                    if (fy > 0 && fy + 1 < rh) {
                        const double den = 2.0 * rr[static_cast<std::size_t>(fy * rw + fx)] -
                                           rr[static_cast<std::size_t>((fy - 1) * rw + fx)] - rr[static_cast<std::size_t>((fy + 1) * rw + fx)];
                        if (den > 1e-6) dy_s = std::clamp(0.5 * (rr[static_cast<std::size_t>((fy + 1) * rw + fx)] - rr[static_cast<std::size_t>((fy - 1) * rw + fx)]) / den, -0.5, 0.5);
                    }
                    sh_x = static_cast<double>(px0 + fx - ftx0) + dx_s;
                    sh_y = static_cast<double>(py0 + fy - fty0) + dy_s;
                }
            }
        }
        const double rad = ch.ang * kDegToRad;
        const double ca = std::cos(rad), sa = std::sin(rad);
        Affine2x3 m_pc{};
        m_pc.a = {ca, -sa, cx0 - (ca * (cx0 + sh_x) - sa * (cy0 + sh_y)),
                  sa,  ca, cy0 - (sa * (cx0 + sh_x) + ca * (cy0 + sh_y))};
        const Vec2d mc = m_pc.apply(cx0, cy0);
        const double bdx = mc.x - cx0, bdy = mc.y - cy0;
        if (!step_allowed_scalar(-bdx, -bdy, expected_sign, min_step_px, max_step_px, max_cross_px, ncc_zero)) continue;
        auto ov = eval_overlap_rigid_ncc(pf.hp, pf.safe_mask, cf.hp, cf.safe_mask, w, h, m_pc, ov_margin, false);
        if (ov.area < min_ov_area) continue;
        bool coast_ok = false;
        if (ov.ov_all < min_overlap_ncc && ov.ov_all >= coast_floor) {
            ov = eval_overlap_rigid_ncc(pf.hp, pf.safe_mask, cf.hp, cf.safe_mask, w, h, m_pc, ov_margin, true);
            coast_ok = (ov.ov_blur >= blur_req) || (ov.best_half >= half_req);
        }
        if (ov.ov_all < min_overlap_ncc && !coast_ok) continue;
        if (expected_sign.has_value() && ncc_zero < 0.85 && ov.ov_all < 0.50 && ov.ov_all <= ncc_zero + 0.08) continue;
        if (!res.ok || ov.ov_all > res.conf) {
            res = {true, m_pc, bdx, bdy, ch.ang, std::min(1.0, ov.ov_all)};
        }
    }
    return res;
}

} // namespace

// ---------- End-to-End Advanced Grid Stitcher ----------

Result<StitchResult> stitch_panorama_grid_advanced(const std::vector<StitchTileInput>& tiles,
                                                   const AdvancedStitchConfig& cfg) {
    if (tiles.empty()) return Result<StitchResult>::failure("stitch_panorama_grid_advanced: 输入瓦片为空");
    const int n = static_cast<int>(tiles.size());
    for (int i = 0; i < n; ++i) {
        if (tiles[static_cast<std::size_t>(i)].bgr.empty()) {
            return Result<StitchResult>::failure("stitch_panorama_grid_advanced: 存在空瓦片");
        }
    }

    const int raw_w = tiles[0].bgr.width(), raw_h = tiles[0].bgr.height();
    // 对 <256px 小合成测试瓦片自动旁路球面展平，避免默认 1280x720 参数畸变小图。
    const bool do_unwarp = cfg.apply_spherical_unwarp && (std::min(raw_w, raw_h) >= 256);
    SphericalRemapLut lut = do_unwarp ? build_spherical_remap_lut(raw_w, raw_h, cfg.unwarp_spec) : SphericalRemapLut{};

    std::vector<Image> strips(static_cast<std::size_t>(n)), dyn_masks(static_cast<std::size_t>(n)), player_masks(static_cast<std::size_t>(n));
    Image tile_vm;
    const double sc = std::clamp(cfg.work_scale, 0.25, 1.0);
    for (int i = 0; i < n; ++i) {
        const auto ui = static_cast<std::size_t>(i);
        Image bgr = (tiles[ui].bgr.channels() == 3) ? tiles[ui].bgr.clone() : to_bgr24(tiles[ui].bgr.view());
        if (do_unwarp && !lut.empty()) {
            Image vm;
            bgr = unwarp_spherical_bgr(bgr.view(), lut, &vm);
            if (tile_vm.empty()) tile_vm = std::move(vm);
        }
        if (sc < 0.999) {
            bgr = resize(bgr.view(), std::max(16, static_cast<int>(std::lround(bgr.width() * sc))),
                         std::max(16, static_cast<int>(std::lround(bgr.height() * sc))), InterpMode::Area);
        }
        dyn_masks[ui] = build_dynamic_label_mask(bgr.view());
        if (tiles[ui].player_mask_rect.has_value() && !tiles[ui].player_mask_rect->empty()) {
            Image pm(bgr.width(), bgr.height(), PixelFormat::Gray8, 0);
            Rect r = *tiles[ui].player_mask_rect;
            if (do_unwarp && !lut.empty() && lut.src_is_full_frame) {
                const auto p0 = project_frame_pt_to_unwarped(r.x, r.y, lut, cfg.unwarp_spec);
                const auto p1 = project_frame_pt_to_unwarped(r.right(), r.bottom(), lut, cfg.unwarp_spec);
                if (p0.has_value() && p1.has_value()) {
                    const double x0 = std::min(p0->x, p1->x) * sc, y0 = std::min(p0->y, p1->y) * sc;
                    const double x1 = std::max(p0->x, p1->x) * sc, y1 = std::max(p0->y, p1->y) * sc;
                    r = {static_cast<int>(std::floor(x0)), static_cast<int>(std::floor(y0)),
                         static_cast<int>(std::ceil(x1 - x0)), static_cast<int>(std::ceil(y1 - y0))};
                }
            } else if (sc < 0.999) {
                r = {static_cast<int>(std::floor(r.x * sc)), static_cast<int>(std::floor(r.y * sc)),
                     static_cast<int>(std::ceil(r.w * sc)), static_cast<int>(std::ceil(r.h * sc))};
            }
            const Rect cl = r.clamped(pm.width(), pm.height());
            for (int y = cl.y; y < cl.bottom(); ++y) std::memset(pm.row(y) + cl.x, 255, static_cast<std::size_t>(cl.w));
            player_masks[ui] = std::move(pm);
        }
        strips[ui] = std::move(bgr);
    }

    const int tw = strips[0].width(), th = strips[0].height();
    for (int i = 1; i < n; ++i) {
        const auto ui = static_cast<std::size_t>(i);
        if (strips[ui].width() != tw || strips[ui].height() != th) {
            strips[ui] = resize(strips[ui].view(), tw, th, InterpMode::Bilinear);
            dyn_masks[ui] = build_dynamic_label_mask(strips[ui].view());
        }
    }
    if (!tile_vm.empty() && (tile_vm.width() != tw || tile_vm.height() != th)) {
        tile_vm = resize(tile_vm.view(), tw, th, InterpMode::Nearest);
    }
    if (n == 1) {
        StitchResult res{};
        res.panorama_bgr = std::move(strips[0]);
        res.tile_origins_px = {{0.0, 0.0}};
        res.min_pair_ncc = res.mean_pair_ncc = 1.0;
        res.stitched_count = 1;
        return Result<StitchResult>::success(std::move(res));
    }

    // 7x7 腐蚀屏蔽球面展平黑色楔角边缘 2.1x 高通尖刺。
    const Image eroded_vm = tile_vm.empty() ? Image{} : erode_binary(tile_vm.view(), make_rect_kernel(7, 7).view(), 1);
    const auto tpix = static_cast<std::size_t>(tw * th);
    std::vector<PreppedTileFeat> feats(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const auto ui = static_cast<std::size_t>(i);
        auto& f = feats[ui];
        f.w = tw; f.h = th;
        f.hp = compute_homomorphic_highpass(strips[ui].view());
        f.hp_clean = f.hp;
        f.safe_mask.assign(tpix, 1); f.safe_f.assign(tpix, 1.0f);
        for (int y = 0; y < th; ++y) {
            for (int x = 0; x < tw; ++x) {
                const bool ok = (eroded_vm.empty() || eroded_vm.row(y)[x] != 0) &&
                                (dyn_masks[ui].empty() || dyn_masks[ui].row(y)[x] == 0) &&
                                (player_masks[ui].empty() || player_masks[ui].row(y)[x] == 0);
                if (!ok) {
                    const auto idx = static_cast<std::size_t>(y * tw + x);
                    f.safe_mask[idx] = 0; f.safe_f[idx] = 0.0f; f.hp_clean[idx] = 0.0f;
                }
            }
        }
    }

    std::vector<std::pair<int, int>> grid_coords(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) grid_coords[static_cast<std::size_t>(i)] = {tiles[static_cast<std::size_t>(i)].grid_row, tiles[static_cast<std::size_t>(i)].grid_col};
    const double max_dim = static_cast<double>(std::max(tw, th));
    const double min_step = (cfg.min_step_px > 0.0) ? cfg.min_step_px : std::max(4.0, std::min(tw, th) * 0.04);
    const double max_step = (cfg.max_step_px > 0.0) ? cfg.max_step_px : (max_dim * 0.80);
    const double max_cross = (cfg.max_cross_px > 0.0) ? cfg.max_cross_px : (max_dim * 0.35);
    const double max_chord = std::hypot(static_cast<double>(tw), static_cast<double>(th)) * 0.90;
    const double agree_tol = std::max(28.0, max_chord * 0.10);
    const Vec2d t_center{tw * 0.5, th * 0.5};

    struct RawEdge { int u, v; Affine2x3 m_uv; double conf; };
    std::vector<RawEdge> raw_edges;
    std::vector<int> deg_card(static_cast<std::size_t>(n), 0);
    for (int u = 0; u < n; ++u) {
        const auto [ru, cu] = grid_coords[static_cast<std::size_t>(u)];
        for (int v = u + 1; v < n; ++v) {
            const auto [rv, cv] = grid_coords[static_cast<std::size_t>(v)];
            if (std::abs(rv - ru) + std::abs(cv - cu) != 1) continue;
            const auto reg = estimate_tile_rigid_pair(
                feats[static_cast<std::size_t>(u)], feats[static_cast<std::size_t>(v)],
                std::make_pair(sign_i(cv - cu), sign_i(rv - ru)),
                min_step, max_step, max_cross, cfg.max_angle_deg,
                cfg.inner_margin_ratio, cfg.zero_ncc_dup_thresh, cfg.min_overlap_ncc);
            if (reg.ok && std::hypot(-reg.bg_dx, -reg.bg_dy) >= 2.0) {
                raw_edges.push_back({u, v, reg.mat_prev_to_curr, reg.conf});
                ++deg_card[static_cast<std::size_t>(u)]; ++deg_card[static_cast<std::size_t>(v)];
            }
        }
    }
    if (cfg.enable_huber_irls) {
        const double s_diag = std::min(max_chord, max_step * 1.45);
        const double c_diag = std::min(max_chord, std::max(max_cross * 2.2, max_step * 1.15));
        for (int u = 0; u < n; ++u) {
            const auto [ru, cu] = grid_coords[static_cast<std::size_t>(u)];
            for (int v = u + 1; v < n; ++v) {
                if (deg_card[static_cast<std::size_t>(u)] >= 2 && deg_card[static_cast<std::size_t>(v)] >= 2) continue;
                const auto [rv, cv] = grid_coords[static_cast<std::size_t>(v)];
                if (std::abs(rv - ru) == 1 && std::abs(cv - cu) == 1) {
                    const auto reg = estimate_tile_rigid_pair(
                        feats[static_cast<std::size_t>(u)], feats[static_cast<std::size_t>(v)],
                        std::make_pair(sign_i(cv - cu), sign_i(rv - ru)),
                        min_step, s_diag, c_diag, cfg.max_angle_deg * 1.30,
                        cfg.inner_margin_ratio, cfg.zero_ncc_dup_thresh, cfg.min_overlap_ncc);
                    if (reg.ok && std::hypot(-reg.bg_dx, -reg.bg_dy) >= 2.0) {
                        raw_edges.push_back({u, v, reg.mat_prev_to_curr, reg.conf * 0.82});
                    }
                }
            }
        }
    }

    auto to_rigid_edge = [&](const RawEdge& re) -> RigidEdge {
        const Affine2x3 m_vu = Affine2x3::invert_rigid(re.m_uv);
        const Vec2d dv = m_vu.apply(t_center.x, t_center.y);
        return {re.u, re.v, dv.x - t_center.x, dv.y - t_center.y, std::atan2(m_vu.a[3], m_vu.a[0]) * kRadToDeg, re.conf, re.conf};
    };
    if (cfg.enable_huber_irls && raw_edges.size() >= 3) {
        std::vector<RigidEdge> r_in;
        for (const auto& re : raw_edges) r_in.push_back(to_rigid_edge(re));
        const auto pruned = prune_rigid_graph_edges(r_in, n, grid_coords);
        raw_edges.clear();
        for (const auto& pe : pruned) {
            const Affine2x3 m_vu = Affine2x3::from_rigid_pose({t_center.x + pe.dx, t_center.y + pe.dy, pe.d_angle_deg}, t_center.x, t_center.y);
            raw_edges.push_back({pe.from, pe.to, Affine2x3::invert_rigid(m_vu), pe.weight});
        }
    }

    std::vector<std::vector<std::tuple<int, Affine2x3, double>>> adj(static_cast<std::size_t>(n));
    for (const auto& re : raw_edges) {
        adj[static_cast<std::size_t>(re.u)].emplace_back(re.v, re.m_uv, re.conf);
        adj[static_cast<std::size_t>(re.v)].emplace_back(re.u, Affine2x3::invert_rigid(re.m_uv), re.conf);
    }
    std::vector<std::uint8_t> vis(static_cast<std::size_t>(n), 0);
    std::vector<std::vector<int>> comps;
    for (int i = 0; i < n; ++i) {
        if (vis[static_cast<std::size_t>(i)]) continue;
        std::vector<int> comp;
        std::queue<int> q;
        vis[static_cast<std::size_t>(i)] = 1; q.push(i);
        while (!q.empty()) {
            const int u = q.front(); q.pop(); comp.push_back(u);
            for (const auto& [v, m, w] : adj[static_cast<std::size_t>(u)]) {
                (void)m; (void)w;
                if (!vis[static_cast<std::size_t>(v)]) { vis[static_cast<std::size_t>(v)] = 1; q.push(v); }
            }
        }
        std::sort(comp.begin(), comp.end());
        comps.push_back(std::move(comp));
    }
    double mr = 0.0, mc = 0.0;
    for (const auto& [r, c] : grid_coords) { mr += r; mc += c; }
    mr /= n; mc /= n;
    const auto& main_comp = *std::max_element(comps.begin(), comps.end(), [&](const auto& a, const auto& b) {
        if (a.size() != b.size()) return a.size() < b.size();
        auto md = [&](const std::vector<int>& comp) {
            double best_d = 1e18;
            for (int u : comp) best_d = std::min(best_d, std::hypot(grid_coords[static_cast<std::size_t>(u)].first - mr, grid_coords[static_cast<std::size_t>(u)].second - mc));
            return best_d;
        };
        return md(a) > md(b);
    });
    std::set<int> comp_set(main_comp.begin(), main_comp.end());
    double cmr = 0.0, cmc = 0.0;
    for (int u : main_comp) { cmr += grid_coords[static_cast<std::size_t>(u)].first; cmc += grid_coords[static_cast<std::size_t>(u)].second; }
    cmr /= static_cast<double>(main_comp.size()); cmc /= static_cast<double>(main_comp.size());
    const int seed = *std::max_element(main_comp.begin(), main_comp.end(), [&](int a, int b) {
        const double da = std::round(std::hypot(grid_coords[static_cast<std::size_t>(a)].first - cmr, grid_coords[static_cast<std::size_t>(a)].second - cmc) * 4.0) / 4.0;
        const double db = std::round(std::hypot(grid_coords[static_cast<std::size_t>(b)].first - cmr, grid_coords[static_cast<std::size_t>(b)].second - cmc) * 4.0) / 4.0;
        return (da != db) ? (da > db) : (adj[static_cast<std::size_t>(a)].size() < adj[static_cast<std::size_t>(b)].size());
    });

    std::map<int, Affine2x3> placed;
    placed[seed] = Affine2x3::identity();
    std::priority_queue<std::pair<double, int>> pq;
    for (const auto& [v, m, cf] : adj[static_cast<std::size_t>(seed)]) { (void)m; if (comp_set.count(v)) pq.emplace(cf, v); }
    while (!pq.empty()) {
        const int v = pq.top().second; pq.pop();
        if (placed.count(v)) continue;
        std::vector<std::pair<double, Affine2x3>> preds;
        for (const auto& [u, m_vu, cf] : adj[static_cast<std::size_t>(v)]) {
            if (auto it = placed.find(u); it != placed.end()) preds.emplace_back(cf, Affine2x3::compose_rigid(it->second, m_vu));
        }
        if (preds.empty()) continue;
        std::sort(preds.begin(), preds.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        const Vec2d bxy = preds[0].second.apply(t_center.x, t_center.y);
        const double bang = std::atan2(preds[0].second.a[3], preds[0].second.a[0]);
        double wsum = 0, ssum = 0, csum = 0, xsum = 0, ysum = 0;
        for (const auto& [cf, m] : preds) {
            const Vec2d pxy = m.apply(t_center.x, t_center.y);
            const double ang = std::atan2(m.a[3], m.a[0]);
            if (std::hypot(pxy.x - bxy.x, pxy.y - bxy.y) <= agree_tol && std::abs(wrap_pi(ang - bang)) <= 4.5 * kDegToRad) {
                const double w = std::max(1e-3, cf);
                wsum += w; ssum += w * std::sin(ang); csum += w * std::cos(ang); xsum += w * pxy.x; ysum += w * pxy.y;
            }
        }
        placed[v] = (wsum > 0.0) ? Affine2x3::from_rigid_pose({xsum / wsum, ysum / wsum, std::atan2(ssum, csum) * kRadToDeg}, t_center.x, t_center.y) : preds[0].second;
        for (const auto& [nb, m, nc_w] : adj[static_cast<std::size_t>(v)]) { (void)m; if (comp_set.count(nb) && !placed.count(nb)) pq.emplace(nc_w, nb); }
    }

    for (int pass = 0; pass < 2; ++pass) {
        bool added = false;
        for (int o = 0; o < n; ++o) {
            if (placed.count(o)) continue;
            std::vector<int> p_list;
            for (const auto& [u, _] : placed) p_list.push_back(u);
            const auto [ro, co] = grid_coords[static_cast<std::size_t>(o)];
            std::sort(p_list.begin(), p_list.end(), [&](int a, int b) {
                const int da = std::abs(grid_coords[static_cast<std::size_t>(a)].first - ro) + std::abs(grid_coords[static_cast<std::size_t>(a)].second - co);
                const int db = std::abs(grid_coords[static_cast<std::size_t>(b)].first - ro) + std::abs(grid_coords[static_cast<std::size_t>(b)].second - co);
                return (da != db) ? (da < db) : (std::abs(a - o) < std::abs(b - o));
            });
            double best_cf = -1.0;
            int best_u = -1;
            Affine2x3 best_mo{}, best_muo{};
            for (std::size_t ui = 0; ui < std::min<std::size_t>(6, p_list.size()); ++ui) {
                const int u = p_list[ui];
                const int dr = ro - grid_coords[static_cast<std::size_t>(u)].first;
                const int dc = co - grid_coords[static_cast<std::size_t>(u)].second;
                const int span = std::max(1, std::abs(dr) + std::abs(dc));
                if (span > 3) continue;
                std::vector<std::optional<std::pair<int, int>>> tries{std::make_pair(sign_i(dc), sign_i(dr))};
                if (span == 1) tries.emplace_back(std::nullopt);
                for (const auto& exp_try : tries) {
                    const auto reg = estimate_tile_rigid_pair(
                        feats[static_cast<std::size_t>(u)], feats[static_cast<std::size_t>(o)], exp_try,
                        min_step, (span == 1) ? max_step : std::min(max_chord, max_step * span),
                        (span == 1) ? max_cross : std::min(max_chord, max_cross * span),
                        cfg.max_angle_deg * ((span == 1) ? 1.25 : std::min(2.0, 0.9 * span)),
                        cfg.inner_margin_ratio, cfg.zero_ncc_dup_thresh, cfg.min_overlap_ncc);
                    if (reg.ok && std::hypot(-reg.bg_dx, -reg.bg_dy) >= 2.0) {
                        if (reg.conf > best_cf) {
                            best_cf = reg.conf; best_u = u; best_muo = reg.mat_prev_to_curr;
                            best_mo = Affine2x3::compose_rigid(placed[u], Affine2x3::invert_rigid(reg.mat_prev_to_curr));
                        }
                        break;
                    }
                }
            }
            if (best_u >= 0) { placed[o] = best_mo; raw_edges.push_back({best_u, o, best_muo, best_cf}); added = true; }
        }
        if (!added) break;
    }

    if (is_collapsed_stitch(n, static_cast<int>(placed.size()))) {
        return Result<StitchResult>::failure("stitch_panorama_grid_advanced: 拼接退化（仅成功 " +
                                             std::to_string(placed.size()) + "/" + std::to_string(n) + " 块）");
    }

    std::vector<int> used_indices;
    std::map<int, int> old_to_compact;
    for (const auto& [u, _] : placed) {
        old_to_compact[u] = static_cast<int>(used_indices.size());
        used_indices.push_back(u);
    }
    const int nk = static_cast<int>(used_indices.size());
    std::vector<Affine2x3> used_mats(static_cast<std::size_t>(nk));
    std::vector<RigidPose2D> init_poses(static_cast<std::size_t>(nk));
    for (int k = 0; k < nk; ++k) {
        const auto& m = placed[used_indices[static_cast<std::size_t>(k)]];
        used_mats[static_cast<std::size_t>(k)] = m;
        const Vec2d cp = m.apply(t_center.x, t_center.y);
        init_poses[static_cast<std::size_t>(k)] = {cp.x, cp.y, std::atan2(m.a[3], m.a[0]) * kRadToDeg};
    }
    std::vector<RigidEdge> compact_edges;
    for (const auto& re : raw_edges) {
        if (old_to_compact.count(re.u) && old_to_compact.count(re.v)) {
            RigidEdge ce = to_rigid_edge(re);
            ce.from = old_to_compact[re.u]; ce.to = old_to_compact[re.v];
            compact_edges.push_back(ce);
        }
    }

    const int root_compact = old_to_compact[seed];
    std::vector<RigidEdge> kept_edges = compact_edges;
    if (cfg.enable_huber_irls && nk >= 2 && !compact_edges.empty()) {
        const auto opt_poses = optimize_rigid_pose_graph_huber(nk, compact_edges, init_poses, nullptr, root_compact, &kept_edges);
        for (int k = 0; k < nk; ++k) used_mats[static_cast<std::size_t>(k)] = Affine2x3::from_rigid_pose(opt_poses[static_cast<std::size_t>(k)], t_center.x, t_center.y);
    }
    if (cfg.enable_affine_6dof && nk >= 2 && !kept_edges.empty()) {
        std::vector<Image> u_strips(static_cast<std::size_t>(nk)), u_dyn(static_cast<std::size_t>(nk)), u_pm(static_cast<std::size_t>(nk));
        for (int k = 0; k < nk; ++k) {
            const auto ui = static_cast<std::size_t>(used_indices[static_cast<std::size_t>(k)]);
            u_strips[static_cast<std::size_t>(k)] = strips[ui]; u_dyn[static_cast<std::size_t>(k)] = dyn_masks[ui]; u_pm[static_cast<std::size_t>(k)] = player_masks[ui];
        }
        std::vector<std::pair<int, int>> pair_edges;
        for (const auto& e : kept_edges) pair_edges.emplace_back(e.from, e.to);
        used_mats = refine_tiles_affine_6dof(u_strips, used_mats, pair_edges, root_compact, tile_vm.view(), u_dyn, u_pm, cfg.affine_cfg, nullptr);
    }

    auto blended = blend_rigid_tiles_voronoi(strips, used_indices, used_mats, dyn_masks, player_masks,
                                             cfg.max_canvas_w, cfg.max_canvas_h, cfg.seam_px, cfg.enable_gain_comp, tile_vm.view());
    if (blended.panorama_bgr.empty()) return Result<StitchResult>::failure("stitch_panorama_grid_advanced: Voronoi 融合输出为空");

    StitchResult out{};
    out.panorama_bgr = std::move(blended.panorama_bgr);
    out.tile_origins_px.assign(static_cast<std::size_t>(n), {0.0, 0.0});
    for (int k = 0; k < nk; ++k) {
        out.tile_origins_px[static_cast<std::size_t>(used_indices[static_cast<std::size_t>(k)])] =
            blended.shifted_transforms[static_cast<std::size_t>(k)].apply(0.0, 0.0);
    }
    out.origin_px_x = -blended.min_x;
    out.origin_px_y = -blended.min_y;
    out.stitched_count = nk;
    if (kept_edges.empty()) {
        out.min_pair_ncc = out.mean_pair_ncc = 1.0;
    } else {
        double min_ncc = 1.0, sum_ncc = 0.0;
        for (const auto& e : kept_edges) { min_ncc = std::min(min_ncc, e.ncc); sum_ncc += e.ncc; }
        out.min_pair_ncc = min_ncc;
        out.mean_pair_ncc = sum_ncc / static_cast<double>(kept_edges.size());
    }
    return Result<StitchResult>::success(std::move(out));
}

} // namespace petit::nav
