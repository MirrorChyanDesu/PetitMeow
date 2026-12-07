#include "petit/nav/spherical_stitch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <queue>
#include <set>
#include <tuple>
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

bool check_affine_bounds(const Affine2x3& m_aff,
                         const Affine2x3& m_rig,
                         Vec2d t_center,
                         const AffineRefineConfig& cfg) {
    for (double v : m_aff.a) {
        if (!std::isfinite(v)) return false;
    }
    const double a = m_aff.a[0], b = m_aff.a[1], c = m_aff.a[3], d = m_aff.a[4];
    if (a * d - b * c <= 0.0) return false;
    const double p = a * a + c * c, q = a * b + c * d, r = b * b + d * d;
    const double disc = std::hypot(p - r, 2.0 * q);
    const double s0 = std::sqrt(std::max(0.0, 0.5 * (p + r + disc)));
    const double s1 = std::sqrt(std::max(0.0, 0.5 * (p + r - disc)));
    if (s1 < cfg.min_scale || s0 > cfg.max_scale) return false;
    const double n0 = std::sqrt(p), n1 = std::sqrt(r);
    if (n0 < 1e-6 || n1 < 1e-6 || std::abs(q) / (n0 * n1) > cfg.max_shear) return false;
    // det(A) > 0 时唯一极分解旋转角 theta_pol = atan2(c - b, a + d)。
    const double ang_pol = std::atan2(c - b, a + d);
    const double ang_rig = std::atan2(m_rig.a[3], m_rig.a[0]);
    if (std::abs(wrap_pi(ang_pol - ang_rig) * kRadToDeg) > cfg.max_angle_delta_deg) return false;
    const Vec2d ca = m_aff.apply(t_center.x, t_center.y), cr = m_rig.apply(t_center.x, t_center.y);
    return std::hypot(ca.x - cr.x, ca.y - cr.y) <= cfg.max_shift_px;
}

std::vector<std::uint8_t> build_ocean_mask(const Image& bgr) {
    const int w = bgr.width(), h = bgr.height();
    std::vector<std::uint8_t> oc(static_cast<std::size_t>(w * h), 0);
    if (bgr.empty() || bgr.channels() < 3) return oc;
    const int sc = bgr.channels();
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = bgr.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = sr + static_cast<std::size_t>(x * sc);
            if (detail::is_ocean_bgr_pixel(p[0], p[1], p[2])) oc[static_cast<std::size_t>(y * w + x)] = 1;
        }
    }
    return oc;
}

// 在重叠外海内定位孤立褐色/浅黄小礁石质心，避免 4x5 稀疏网格跨过 25px 礁石。
std::vector<Point> find_ocean_reef_centers(const std::vector<std::uint8_t>& ocean_u,
                                           const std::vector<std::uint8_t>& val_u,
                                           int w,
                                           int h,
                                           int ox0,
                                           int oy0,
                                           int ox1,
                                           int oy1,
                                           int half_p,
                                           int max_reefs = 8) {
    ox0 = std::clamp(ox0, 0, w); ox1 = std::clamp(ox1, ox0, w);
    oy0 = std::clamp(oy0, 0, h); oy1 = std::clamp(oy1, oy0, h);
    const int rw = ox1 - ox0, rh = oy1 - oy0;
    if (rw < 8 || rh < 8) return {};
    std::vector<std::uint8_t> non_oc(static_cast<std::size_t>(rw * rh), 0);
    int nz = 0;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const auto si = static_cast<std::size_t>((oy0 + y) * w + (ox0 + x));
            if (val_u[si] != 0 && ocean_u[si] == 0) {
                non_oc[static_cast<std::size_t>(y * rw + x)] = 1;
                ++nz;
            }
        }
    }
    if (nz < 25) return {};
    std::vector<std::uint8_t> vis(non_oc.size(), 0);
    std::vector<int> q;
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    std::vector<std::tuple<int, int, int>> cands;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const auto idx = static_cast<std::size_t>(y * rw + x);
            if (non_oc[idx] == 0 || vis[idx] != 0) continue;
            vis[idx] = 1;
            q.clear();
            q.push_back(y * rw + x);
            double sx_sum = 0.0, sy_sum = 0.0;
            for (std::size_t head = 0; head < q.size(); ++head) {
                const int cx = q[head] % rw, cy = q[head] / rw;
                sx_sum += cx; sy_sum += cy;
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d], ny = cy + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= rw || ny >= rh) continue;
                    const auto ni = static_cast<std::size_t>(ny * rw + nx);
                    if (non_oc[ni] != 0 && vis[ni] == 0) { vis[ni] = 1; q.push_back(ny * rw + nx); }
                }
            }
            const int area = static_cast<int>(q.size());
            if (area < 25 || area > 2200) continue;
            const int gcx = ox0 + static_cast<int>(std::lround(sx_sum / area));
            const int gcy = oy0 + static_cast<int>(std::lround(sy_sum / area));
            if (gcx - half_p < 0 || gcx + half_p > w || gcy - half_p < 0 || gcy + half_p > h) continue;
            int v_cnt = 0, oc_cnt = 0;
            for (int wy = gcy - half_p; wy < gcy + half_p; ++wy) {
                for (int wx = gcx - half_p; wx < gcx + half_p; ++wx) {
                    const auto si = static_cast<std::size_t>(wy * w + wx);
                    if (val_u[si] != 0) { ++v_cnt; oc_cnt += (ocean_u[si] != 0) ? 1 : 0; }
                }
            }
            if (static_cast<double>(v_cnt) / static_cast<double>(4 * half_p * half_p) >= 0.75 &&
                static_cast<double>(oc_cnt) / static_cast<double>(std::max(1, v_cnt)) >= 0.45) {
                cands.emplace_back(area, gcx, gcy);
            }
        }
    }
    std::sort(cands.begin(), cands.end(), [](const auto& a, const auto& b) { return std::get<0>(a) > std::get<0>(b); });
    std::vector<Point> picked;
    for (const auto& [_, cx, cy] : cands) {
        bool ok = true;
        for (const auto& pt : picked) {
            if (std::hypot(static_cast<double>(cx - pt.x), static_cast<double>(cy - pt.y)) < half_p * 1.2) {
                ok = false; break;
            }
        }
        if (ok) {
            picked.push_back({cx, cy});
            if (static_cast<int>(picked.size()) >= max_reefs) break;
        }
    }
    return picked;
}

std::optional<double> edge_overlap_hp_ncc_half(const std::vector<float>& hp_u,
                                               const std::vector<std::uint8_t>& val_u,
                                               const std::vector<float>& hp_v,
                                               const std::vector<std::uint8_t>& val_v,
                                               int tw,
                                               int th,
                                               const Affine2x3& m_u,
                                               const Affine2x3& m_v) {
    const auto mu_inv = Affine2x3::invert_affine(m_u);
    if (!mu_inv.has_value()) return std::nullopt;
    Affine2x3 m_v2u = Affine2x3::compose(*mu_inv, m_v);
    const int sw = std::max(24, tw / 2), sh = std::max(16, th / 2);
    const double sx = static_cast<double>(sw) / tw, sy = static_cast<double>(sh) / th;
    m_v2u.a[2] *= sx; m_v2u.a[5] *= sy;
    const auto hu = detail::resize_f32_area(hp_u.data(), tw, th, sw, sh);
    const auto hv = detail::resize_f32_area(hp_v.data(), tw, th, sw, sh);
    std::vector<std::uint8_t> vu(static_cast<std::size_t>(sw * sh), 0), vv(static_cast<std::size_t>(sw * sh), 0);
    for (int y = 0; y < sh; ++y) {
        const int syi = std::clamp(static_cast<int>(y / sy), 0, th - 1);
        for (int x = 0; x < sw; ++x) {
            const int sxi = std::clamp(static_cast<int>(x / sx), 0, tw - 1);
            vu[static_cast<std::size_t>(y * sw + x)] = val_u[static_cast<std::size_t>(syi * tw + sxi)];
            vv[static_cast<std::size_t>(y * sw + x)] = val_v[static_cast<std::size_t>(syi * tw + sxi)];
        }
    }
    const auto hv_w = detail::warp_affine_f32(hv.data(), sw, sh, m_v2u, sw, sh, 0.0f, false);
    const auto vv_w = detail::warp_mask_nearest(vv.data(), sw, sh, m_v2u, sw, sh);
    std::vector<std::uint8_t> ov(vu.size(), 0);
    int cnt = 0;
    for (std::size_t i = 0; i < vu.size(); ++i) {
        if (vu[i] != 0 && vv_w[i] != 0) { ov[i] = 1; ++cnt; }
    }
    return (cnt < 200) ? std::nullopt : std::optional<double>(detail::zncc_f32(hu.data(), hv_w.data(), vu.size(), ov.data(), 200));
}

} // namespace

// ---------- 6-DOF Affine D2 Refinement ----------

std::vector<Affine2x3> refine_tiles_affine_6dof(const std::vector<Image>& strips,
                                                const std::vector<Affine2x3>& rigid_transforms,
                                                const std::vector<std::pair<int, int>>& edges,
                                                int root_idx,
                                                const ImageView& tile_valid_mask,
                                                const std::vector<Image>& dyn_masks,
                                                const std::vector<Image>& player_masks,
                                                const AffineRefineConfig& cfg,
                                                AffineRefineStats* out_stats) {
    AffineRefineStats stats{};
    const int n_nodes = static_cast<int>(strips.size());
    if (n_nodes < 2 || static_cast<int>(rigid_transforms.size()) != n_nodes || edges.empty()) {
        if (out_stats != nullptr) *out_stats = stats;
        return rigid_transforms;
    }
    const int tw = strips[0].width(), th = strips[0].height();
    if (std::min(tw, th) < cfg.patch_px + 2 * cfg.search_px) {
        if (out_stats != nullptr) *out_stats = stats;
        return rigid_transforms;
    }

    const Vec2d t_center{tw * 0.5, th * 0.5};
    const double norm_s = std::max(1.0, 0.5 * std::hypot(static_cast<double>(tw), static_cast<double>(th)));
    const auto npix = static_cast<std::size_t>(tw * th);
    std::vector<std::uint8_t> base_val(npix, 1);
    for (int y = 0; y < th; ++y) {
        for (int x = 0; x < tw; ++x) {
            if (y < 4 || y >= th - 4 || x < 4 || x >= tw - 4 ||
                (!tile_valid_mask.empty() && tile_valid_mask.width() == tw && tile_valid_mask.height() == th && tile_valid_mask.row(y)[x] == 0)) {
                base_val[static_cast<std::size_t>(y * tw + x)] = 0;
            }
        }
    }

    std::vector<std::vector<float>> hps(static_cast<std::size_t>(n_nodes));
    std::vector<std::vector<std::uint8_t>> vals(static_cast<std::size_t>(n_nodes)), oceans(static_cast<std::size_t>(n_nodes));
    for (int u = 0; u < n_nodes; ++u) {
        const auto ui = static_cast<std::size_t>(u);
        auto vm = base_val;
        auto mask_out = [&](const std::vector<Image>& arr) {
            if (u < static_cast<int>(arr.size()) && arr[ui].width() == tw && arr[ui].height() == th) {
                for (int y = 0; y < th; ++y) {
                    for (int x = 0; x < tw; ++x) {
                        if (arr[ui].row(y)[x] != 0) vm[static_cast<std::size_t>(y * tw + x)] = 0;
                    }
                }
            }
        };
        mask_out(dyn_masks);
        mask_out(player_masks);
        auto hp = compute_homomorphic_highpass(strips[ui].view());
        for (std::size_t i = 0; i < npix && i < hp.size(); ++i) {
            if (vm[i] == 0) hp[i] = 0.0f;
        }
        hps[ui] = std::move(hp);
        vals[ui] = std::move(vm);
        oceans[ui] = build_ocean_mask(strips[ui]);
    }

    std::set<std::pair<int, int>> seen_pairs;
    std::vector<std::pair<int, int>> active_pairs;
    for (const auto& [u, v] : edges) {
        if (u >= 0 && u < n_nodes && v >= 0 && v < n_nodes && u != v) {
            const auto pair = std::make_pair(std::min(u, v), std::max(u, v));
            if (seen_pairs.insert(pair).second) active_pairs.push_back(pair);
        }
    }

    // 补充 2..3 跳显著重叠非 4-邻接对（上限 max_extra_pairs=40）。
    const std::array<Vec2d, 4> corners{{{0.0, 0.0}, {static_cast<double>(tw), 0.0},
                                        {static_cast<double>(tw), static_cast<double>(th)}, {0.0, static_cast<double>(th)}}};
    struct BBox { double x0, y0, x1, y1; };
    std::vector<BBox> bboxes(static_cast<std::size_t>(n_nodes));
    for (int u = 0; u < n_nodes; ++u) {
        double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
        for (const auto& c : corners) {
            const Vec2d p = rigid_transforms[static_cast<std::size_t>(u)].apply(c.x, c.y);
            x0 = std::min(x0, p.x); y0 = std::min(y0, p.y); x1 = std::max(x1, p.x); y1 = std::max(y1, p.y);
        }
        bboxes[static_cast<std::size_t>(u)] = {x0, y0, x1, y1};
    }
    std::vector<std::vector<int>> adj(static_cast<std::size_t>(n_nodes));
    for (const auto& [a, b] : seen_pairs) {
        adj[static_cast<std::size_t>(a)].push_back(b);
        adj[static_cast<std::size_t>(b)].push_back(a);
    }
    std::vector<std::pair<double, std::pair<int, int>>> extra_cands;
    for (int u0 = 0; u0 < n_nodes; ++u0) {
        std::vector<int> hop(static_cast<std::size_t>(n_nodes), 99);
        std::queue<int> q;
        hop[static_cast<std::size_t>(u0)] = 0; q.push(u0);
        while (!q.empty()) {
            const int cur = q.front(); q.pop();
            if (hop[static_cast<std::size_t>(cur)] >= 3) continue;
            for (int nb : adj[static_cast<std::size_t>(cur)]) {
                if (hop[static_cast<std::size_t>(nb)] > hop[static_cast<std::size_t>(cur)] + 1) {
                    hop[static_cast<std::size_t>(nb)] = hop[static_cast<std::size_t>(cur)] + 1;
                    q.push(nb);
                }
            }
        }
        const auto mu_inv = Affine2x3::invert_affine(rigid_transforms[static_cast<std::size_t>(u0)]);
        if (!mu_inv.has_value()) continue;
        const auto& bu = bboxes[static_cast<std::size_t>(u0)];
        for (int v0 = u0 + 1; v0 < n_nodes; ++v0) {
            const auto pair = std::make_pair(u0, v0);
            if (seen_pairs.count(pair) || hop[static_cast<std::size_t>(v0)] > 3) continue;
            const auto& bv = bboxes[static_cast<std::size_t>(v0)];
            const double iw = std::min(bu.x1, bv.x1) - std::max(bu.x0, bv.x0);
            const double ih = std::min(bu.y1, bv.y1) - std::max(bu.y0, bv.y0);
            if (std::min(iw, ih) < 58.0 || std::max(iw, ih) < 240.0) continue;
            const Affine2x3 m_v2u = Affine2x3::compose(*mu_inv, rigid_transforms[static_cast<std::size_t>(v0)]);
            double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
            for (const auto& c : corners) {
                const Vec2d p = m_v2u.apply(c.x, c.y);
                minx = std::min(minx, p.x); miny = std::min(miny, p.y); maxx = std::max(maxx, p.x); maxy = std::max(maxy, p.y);
            }
            const int ox0 = std::max(0, static_cast<int>(std::ceil(minx))), ox1 = std::min(tw, static_cast<int>(std::floor(maxx)));
            const int oy0 = std::max(0, static_cast<int>(std::ceil(miny))), oy1 = std::min(th, static_cast<int>(std::floor(maxy)));
            if (ox1 - ox0 < 44 || oy1 - oy0 < 28) continue;
            int land_cnt = 0;
            for (int y = oy0; y < oy1 && land_cnt < 40; ++y) {
                for (int x = ox0; x < ox1; ++x) {
                    const auto si = static_cast<std::size_t>(y * tw + x);
                    if (vals[static_cast<std::size_t>(u0)][si] != 0 && oceans[static_cast<std::size_t>(u0)][si] == 0) ++land_cnt;
                }
            }
            if (land_cnt >= 40) extra_cands.emplace_back(iw * ih, pair);
        }
    }
    std::sort(extra_cands.begin(), extra_cands.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::set<std::pair<int, int>> extra_set;
    stats.extra_pairs = std::min<int>(cfg.max_extra_pairs, static_cast<int>(extra_cands.size()));
    for (int i = 0; i < stats.extra_pairs; ++i) {
        extra_set.insert(extra_cands[static_cast<std::size_t>(i)].second);
        active_pairs.push_back(extra_cands[static_cast<std::size_t>(i)].second);
    }

    struct Corr { int u, v; double xu, yu, xv, yv, w; };
    std::vector<Corr> corrs;
    const int half_p = cfg.patch_px / 2;
    const double c_t = static_cast<double>(half_p) - 0.5;
    for (const auto& [u0, v0] : active_pairs) {
        const bool is_extra = extra_set.count({u0, v0}) != 0;
        const int loc_search = is_extra ? std::max(cfg.search_px, 42) : cfg.search_px;
        const int half_s = half_p + loc_search;
        const auto mu_inv = Affine2x3::invert_affine(rigid_transforms[static_cast<std::size_t>(u0)]);
        const auto mv_inv = Affine2x3::invert_affine(rigid_transforms[static_cast<std::size_t>(v0)]);
        if (!mu_inv.has_value() || !mv_inv.has_value()) continue;
        const Affine2x3 m_v2u = Affine2x3::compose(*mu_inv, rigid_transforms[static_cast<std::size_t>(v0)]);
        const Affine2x3 m_u2v = Affine2x3::compose(*mv_inv, rigid_transforms[static_cast<std::size_t>(u0)]);

        double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
        for (const auto& c : corners) {
            const Vec2d p = m_v2u.apply(c.x, c.y);
            minx = std::min(minx, p.x); miny = std::min(miny, p.y); maxx = std::max(maxx, p.x); maxy = std::max(maxy, p.y);
        }
        const int ox0 = std::max(half_p + 2, static_cast<int>(std::ceil(minx)) + half_p);
        const int ox1 = std::min(tw - half_p - 2, static_cast<int>(std::floor(maxx)) - half_p);
        const int oy0 = std::max(half_p + 2, static_cast<int>(std::ceil(miny)) + half_p);
        const int oy1 = std::min(th - half_p - 2, static_cast<int>(std::floor(maxy)) - half_p);
        if (ox1 - ox0 < 12 || oy1 - oy0 < 8) continue;

        std::vector<std::tuple<int, int, bool>> pts_cand;
        const int gr = std::max(2, cfg.grid_rows), gc = std::max(2, cfg.grid_cols);
        for (int r = 0; r < gr; ++r) {
            const int cy = static_cast<int>(std::lround(oy0 + (oy1 - oy0) * static_cast<double>(r) / (gr - 1)));
            for (int c = 0; c < gc; ++c) {
                const int cx = static_cast<int>(std::lround(ox0 + (ox1 - ox0) * static_cast<double>(c) / (gc - 1)));
                pts_cand.emplace_back(cx, cy, false);
            }
        }
        for (const auto& rp : find_ocean_reef_centers(oceans[static_cast<std::size_t>(u0)], vals[static_cast<std::size_t>(u0)],
                                                      tw, th, ox0 - half_p / 2, oy0 - half_p / 2, ox1 + half_p / 2, oy1 + half_p / 2, half_p)) {
            bool far_ok = true;
            for (const auto& [px, py, _] : pts_cand) {
                if (std::hypot(static_cast<double>(rp.x - px), static_cast<double>(rp.y - py)) < 14.0) { far_ok = false; break; }
            }
            if (far_ok) pts_cand.emplace_back(rp.x, rp.y, true);
        }

        Affine2x3 m_rot{};
        m_rot.a = {m_u2v.a[0], m_u2v.a[1], c_t - (m_u2v.a[0] + m_u2v.a[1]) * c_t,
                   m_u2v.a[3], m_u2v.a[4], c_t - (m_u2v.a[3] + m_u2v.a[4]) * c_t};
        struct Hit { double ix, iy, fx, fy, ddx, ddy, ncc; bool is_reef; };
        std::vector<Hit> edge_hits;
        const int p_area = cfg.patch_px * cfg.patch_px;
        std::vector<float> tpl_raw(static_cast<std::size_t>(p_area));
        std::vector<double> tpl_vals;
        tpl_vals.reserve(static_cast<std::size_t>(p_area));

        for (const auto& [ix, iy, is_reef_seed] : pts_cand) {
            if (ix - half_p < 0 || ix + half_p > tw || iy - half_p < 0 || iy + half_p > th) continue;
            int v_cnt = 0, oc_cnt = 0, non_oc_v = 0;
            tpl_vals.clear();
            for (int py = 0; py < cfg.patch_px; ++py) {
                for (int px = 0; px < cfg.patch_px; ++px) {
                    const auto si = static_cast<std::size_t>((iy - half_p + py) * tw + (ix - half_p + px));
                    const bool v_ok = vals[static_cast<std::size_t>(u0)][si] != 0;
                    const bool oc_ok = oceans[static_cast<std::size_t>(u0)][si] != 0;
                    v_cnt += v_ok ? 1 : 0; oc_cnt += oc_ok ? 1 : 0; non_oc_v += (v_ok && !oc_ok) ? 1 : 0;
                    const float hv = hps[static_cast<std::size_t>(u0)][si];
                    tpl_raw[static_cast<std::size_t>(py * cfg.patch_px + px)] = hv;
                    tpl_vals.push_back(hv);
                }
            }
            if (static_cast<double>(v_cnt) / p_area < 0.88) continue;
            const double oc_r = static_cast<double>(oc_cnt) / p_area;
            const bool is_reef = is_reef_seed || (oc_r > 0.85 && oc_r <= 0.988 && non_oc_v >= 25);
            if (oc_r > 0.85 && !(oc_r <= 0.988 && non_oc_v >= 25)) continue;
            if (detail::buf_std_f32(tpl_raw.data(), tpl_raw.size()) < (is_reef ? std::max(cfg.min_patch_std, 0.28) : cfg.min_patch_std)) continue;
            if (is_reef && (percentile(tpl_vals, 99.0) - percentile(tpl_vals, 50.0)) < 1.1) continue;

            const Vec2d pv = m_u2v.apply(ix, iy);
            const int sx0 = std::max(0, static_cast<int>(std::lround(pv.x)) - half_s);
            const int sx1 = std::min(tw, static_cast<int>(std::lround(pv.x)) + half_s);
            const int sy0 = std::max(0, static_cast<int>(std::lround(pv.y)) - half_s);
            const int sy1 = std::min(th, static_cast<int>(std::lround(pv.y)) + half_s);
            const int srw = sx1 - sx0, srh = sy1 - sy0;
            if (srw < cfg.patch_px + 4 || srh < cfg.patch_px + 4) continue;

            int sv_cnt = 0;
            std::vector<float> srch(static_cast<std::size_t>(srw * srh));
            for (int y = 0; y < srh; ++y) {
                for (int x = 0; x < srw; ++x) {
                    const auto si = static_cast<std::size_t>((sy0 + y) * tw + (sx0 + x));
                    sv_cnt += (vals[static_cast<std::size_t>(v0)][si] != 0) ? 1 : 0;
                    srch[static_cast<std::size_t>(y * srw + x)] = hps[static_cast<std::size_t>(v0)][si];
                }
            }
            if (static_cast<double>(sv_cnt) / static_cast<double>(srw * srh) < 0.82) continue;

            const auto tpl = detail::warp_affine_f32(tpl_raw.data(), cfg.patch_px, cfg.patch_px, m_rot, cfg.patch_px, cfg.patch_px, 0.0f, true);
            int rw = 0, rh = 0;
            const auto resp = detail::match_template_ccoeff_normed_f32(srch.data(), srw, srh, tpl.data(), cfg.patch_px, cfg.patch_px, &rw, &rh);
            double mv_ncc = -2.0;
            int mx = 0, my = 0;
            for (int y = 0; y < rh; ++y) {
                for (int x = 0; x < rw; ++x) {
                    const double val = resp[static_cast<std::size_t>(y * rw + x)];
                    if (std::isfinite(val) && val > mv_ncc) { mv_ncc = val; mx = x; my = y; }
                }
            }
            const double ncc_req = (is_reef || is_extra) ? std::max(cfg.min_patch_ncc, 0.62) : cfg.min_patch_ncc;
            if (mv_ncc < ncc_req || mx <= 0 || my <= 0 || mx >= rw - 1 || my >= rh - 1) continue;

            const double c0 = resp[static_cast<std::size_t>(my * rw + mx)];
            const double dx_d = 2.0 * c0 - resp[static_cast<std::size_t>(my * rw + mx - 1)] - resp[static_cast<std::size_t>(my * rw + mx + 1)];
            const double dy_d = 2.0 * c0 - resp[static_cast<std::size_t>((my - 1) * rw + mx)] - resp[static_cast<std::size_t>((my + 1) * rw + mx)];
            const double dxs = (dx_d > 1e-6) ? std::clamp(0.5 * (resp[static_cast<std::size_t>(my * rw + mx + 1)] - resp[static_cast<std::size_t>(my * rw + mx - 1)]) / dx_d, -0.5, 0.5) : 0.0;
            const double dys = (dy_d > 1e-6) ? std::clamp(0.5 * (resp[static_cast<std::size_t>((my + 1) * rw + mx)] - resp[static_cast<std::size_t>((my - 1) * rw + mx)]) / dy_d, -0.5, 0.5) : 0.0;
            const double fx_v = static_cast<double>(sx0 + half_p + mx) + dxs;
            const double fy_v = static_cast<double>(sy0 + half_p + my) + dys;
            if (std::hypot(fx_v - pv.x, fy_v - pv.y) <= static_cast<double>(loc_search - 2)) {
                edge_hits.push_back({static_cast<double>(ix), static_cast<double>(iy), fx_v, fy_v, fx_v - pv.x, fy_v - pv.y, mv_ncc, is_reef});
            }
        }
        if (edge_hits.size() >= 4) {
            std::vector<double> dxs, dys;
            for (const auto& h_it : edge_hits) { dxs.push_back(h_it.ddx); dys.push_back(h_it.ddy); }
            const double mdx = median(std::move(dxs)), mdy = median(std::move(dys));
            const double tol = is_extra ? 18.0 : 12.0;
            edge_hits.erase(std::remove_if(edge_hits.begin(), edge_hits.end(),
                                           [&](const Hit& h_it) { return std::hypot(h_it.ddx - mdx, h_it.ddy - mdy) > tol; }),
                            edge_hits.end());
        }
        for (const auto& h_it : edge_hits) {
            const double wm = h_it.is_reef ? 1.6 : (is_extra ? 1.2 : 1.0);
            corrs.push_back({u0, v0, h_it.ix, h_it.iy, h_it.fx, h_it.fy, std::max(0.1, h_it.ncc * h_it.ncc * wm)});
        }
    }

    stats.correspondences = static_cast<int>(corrs.size());
    if (corrs.size() < 8) {
        if (out_stats != nullptr) *out_stats = stats;
        return rigid_transforms;
    }

    const int dim = 3 * n_nodes;
    const auto dims = static_cast<std::size_t>(dim);
    struct NormCorr { int iu, iv; double xnu, ynu, xnv, ynv, dx0, dy0, w0; };
    std::vector<NormCorr> nc;
    std::vector<std::vector<double>> xs_per(static_cast<std::size_t>(n_nodes)), ys_per(static_cast<std::size_t>(n_nodes));
    for (const auto& c_it : corrs) {
        const Vec2d pu = rigid_transforms[static_cast<std::size_t>(c_it.u)].apply(c_it.xu, c_it.yu);
        const Vec2d pv = rigid_transforms[static_cast<std::size_t>(c_it.v)].apply(c_it.xv, c_it.yv);
        const double xnu = (c_it.xu - t_center.x) / norm_s, ynu = (c_it.yu - t_center.y) / norm_s;
        const double xnv = (c_it.xv - t_center.x) / norm_s, ynv = (c_it.yv - t_center.y) / norm_s;
        xs_per[static_cast<std::size_t>(c_it.u)].push_back(xnu); ys_per[static_cast<std::size_t>(c_it.u)].push_back(ynu);
        xs_per[static_cast<std::size_t>(c_it.v)].push_back(xnv); ys_per[static_cast<std::size_t>(c_it.v)].push_back(ynv);
        nc.push_back({c_it.u, c_it.v, xnu, ynu, xnv, ynv, pv.x - pu.x, pv.y - pu.y, c_it.w});
    }
    auto vec_std = [](const std::vector<double>& v) {
        if (v.empty()) return 0.0;
        const double m = std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
        double s = 0.0;
        for (double x : v) s += (x - m) * (x - m);
        return std::sqrt(s / static_cast<double>(v.size()));
    };
    std::vector<double> diag_reg(dims, 0.0);
    for (int i = 0; i < n_nodes; ++i) {
        const auto bi = static_cast<std::size_t>(3 * i);
        diag_reg[bi] = (xs_per[static_cast<std::size_t>(i)].size() < 4 || vec_std(xs_per[static_cast<std::size_t>(i)]) < 0.22)
                           ? std::max(cfg.reg_linear * 3.0, 24.0) : cfg.reg_linear;
        diag_reg[bi + 1] = (ys_per[static_cast<std::size_t>(i)].size() < 4 || vec_std(ys_per[static_cast<std::size_t>(i)]) < 0.14)
                               ? std::max(cfg.reg_linear * 3.0, 24.0) : cfg.reg_linear;
        diag_reg[bi + 2] = cfg.reg_trans;
    }
    if (root_idx >= 0 && root_idx < n_nodes) diag_reg[static_cast<std::size_t>(3 * root_idx + 2)] = 1e6;

    std::vector<double> px(dims, 0.0), py(dims, 0.0), h_m(dims * dims), rhs(dims * 2), sol;
    for (int it = 0; it < 3; ++it) {
        std::fill(h_m.begin(), h_m.end(), 0.0);
        std::fill(rhs.begin(), rhs.end(), 0.0);
        for (std::size_t i = 0; i < dims; ++i) h_m[i * dims + i] = diag_reg[i];
        for (const auto& c_it : nc) {
            const auto bu = static_cast<std::size_t>(3 * c_it.iu), bv = static_cast<std::size_t>(3 * c_it.iv);
            double w = c_it.w0;
            if (it > 0) {
                const double rx = (px[bu] * c_it.xnu + px[bu + 1] * c_it.ynu + px[bu + 2]) - (px[bv] * c_it.xnv + px[bv + 1] * c_it.ynv + px[bv + 2]) - c_it.dx0;
                const double ry = (py[bu] * c_it.xnu + py[bu + 1] * c_it.ynu + py[bu + 2]) - (py[bv] * c_it.xnv + py[bv + 1] * c_it.ynv + py[bv + 2]) - c_it.dy0;
                const double er = std::hypot(rx, ry);
                if (er > 3.0) w *= (3.0 / er);
            }
            const double gu[3] = {c_it.xnu, c_it.ynu, 1.0}, gv[3] = {-c_it.xnv, -c_it.ynv, -1.0};
            for (std::size_t a = 0; a < 3; ++a) {
                rhs[(bu + a) * 2 + 0] += w * gu[a] * c_it.dx0; rhs[(bu + a) * 2 + 1] += w * gu[a] * c_it.dy0;
                rhs[(bv + a) * 2 + 0] += w * gv[a] * c_it.dx0; rhs[(bv + a) * 2 + 1] += w * gv[a] * c_it.dy0;
                for (std::size_t b = 0; b < 3; ++b) {
                    h_m[(bu + a) * dims + (bu + b)] += w * gu[a] * gu[b];
                    h_m[(bv + a) * dims + (bv + b)] += w * gv[a] * gv[b];
                    const double cr = w * gu[a] * gv[b];
                    h_m[(bu + a) * dims + (bv + b)] += cr;
                    h_m[(bv + b) * dims + (bu + a)] += cr;
                }
            }
        }
        if (!detail::solve_linear_system(dim, h_m, rhs, 2, sol)) {
            if (out_stats != nullptr) *out_stats = stats;
            return rigid_transforms;
        }
        for (std::size_t i = 0; i < dims; ++i) { px[i] = sol[i * 2]; py[i] = sol[i * 2 + 1]; }
    }

    std::vector<Affine2x3> cand = rigid_transforms;
    for (int u = 0; u < n_nodes; ++u) {
        const auto b = static_cast<std::size_t>(3 * u);
        const double da00 = px[b] / norm_s, da01 = px[b + 1] / norm_s, da10 = py[b] / norm_s, da11 = py[b + 1] / norm_s;
        const Affine2x3& mr = rigid_transforms[static_cast<std::size_t>(u)];
        Affine2x3 ma{};
        ma.a = {mr.a[0] + da00, mr.a[1] + da01, mr.a[2] + px[b + 2] - (da00 * t_center.x + da01 * t_center.y),
                mr.a[3] + da10, mr.a[4] + da11, mr.a[5] + py[b + 2] - (da10 * t_center.x + da11 * t_center.y)};
        if (check_affine_bounds(ma, mr, t_center, cfg)) { cand[static_cast<std::size_t>(u)] = ma; ++stats.accepted_tiles; }
        else ++stats.rejected_tiles;
    }
    if (stats.accepted_tiles == 0) {
        if (out_stats != nullptr) *out_stats = stats;
        return rigid_transforms;
    }

    double sum_b = 0.0, sum_a = 0.0;
    int cnt_ov = 0;
    for (const auto& [u0, v0] : active_pairs) {
        const auto nb = edge_overlap_hp_ncc_half(hps[static_cast<std::size_t>(u0)], vals[static_cast<std::size_t>(u0)],
                                                 hps[static_cast<std::size_t>(v0)], vals[static_cast<std::size_t>(v0)],
                                                 tw, th, rigid_transforms[static_cast<std::size_t>(u0)], rigid_transforms[static_cast<std::size_t>(v0)]);
        const auto na = edge_overlap_hp_ncc_half(hps[static_cast<std::size_t>(u0)], vals[static_cast<std::size_t>(u0)],
                                                 hps[static_cast<std::size_t>(v0)], vals[static_cast<std::size_t>(v0)],
                                                 tw, th, cand[static_cast<std::size_t>(u0)], cand[static_cast<std::size_t>(v0)]);
        if (nb.has_value() && na.has_value()) { sum_b += *nb; sum_a += *na; ++cnt_ov; }
    }
    stats.ncc_before = (cnt_ov > 0) ? (sum_b / cnt_ov) : 0.0;
    stats.ncc_after = (cnt_ov > 0) ? (sum_a / cnt_ov) : 0.0;
    if (cnt_ov == 0 || stats.ncc_after <= stats.ncc_before + 1e-4) {
        stats.accepted_tiles = 0;
        if (out_stats != nullptr) *out_stats = stats;
        return rigid_transforms;
    }
    stats.applied = true;
    if (out_stats != nullptr) *out_stats = stats;
    return cand;
}

} // namespace petit::nav
