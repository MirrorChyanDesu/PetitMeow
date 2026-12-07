#include "petit/coastal_contour.hpp"
#include "water_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace petit {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr float kEdtInf = 1e20f;

// Felzenszwalb & Huttenlocher (2012) 1D 抛物线下包络精确平方距离变换（O(n)）。
void edt_1d_squared(const float* f, float* d, int n, int* v, float* z) {
    int k = -1;
    for (int q = 0; q < n; ++q) {
        if (f[q] >= kEdtInf * 0.5f) {
            continue;
        }
        if (k < 0) {
            k = 0;
            v[0] = q;
            z[0] = -kEdtInf;
            z[1] = kEdtInf;
            continue;
        }
        while (true) {
            const int r = v[k];
            const float fq = f[q] + static_cast<float>(q) * static_cast<float>(q);
            const float fr = f[r] + static_cast<float>(r) * static_cast<float>(r);
            const float s = (fq - fr) / static_cast<float>(2 * (q - r));
            if (s <= z[k]) {
                --k;
                if (k < 0) {
                    k = 0;
                    v[0] = q;
                    z[0] = -kEdtInf;
                    z[1] = kEdtInf;
                    break;
                }
            } else {
                ++k;
                v[k] = q;
                z[k] = s;
                z[k + 1] = kEdtInf;
                break;
            }
        }
    }
    if (k < 0) {
        for (int q = 0; q < n; ++q) {
            d[q] = kEdtInf;
        }
        return;
    }
    int idx = 0;
    for (int q = 0; q < n; ++q) {
        while (z[idx + 1] < static_cast<float>(q)) {
            ++idx;
        }
        const float diff = static_cast<float>(q - v[idx]);
        d[q] = diff * diff + f[v[idx]];
    }
}

struct ContourPoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct ContourChain {
    std::vector<ContourPoint> pts;
    bool is_closed = false;
};

// 8-连通域提取并优先保留接触图像边界的海洋连通域，自动剔除内陆水洼/蓝礁假海面。
Image filter_ocean_border_components(const ImageView& oc_s, int min_area_px) {
    const int sw = oc_s.width();
    const int sh = oc_s.height();
    Image border_s(sw, sh, 1, 0);
    Image fallback_s(sw, sh, 1, 0);
    std::vector<std::uint8_t> vis(static_cast<std::size_t>(sw * sh), 0);
    std::vector<int> pts;
    std::queue<int> q;
    constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    int border_cnt = 0;
    int fallback_cnt = 0;
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            const int start = y * sw + x;
            if (vis[static_cast<std::size_t>(start)] != 0 || oc_s.row(y)[x] == 0) {
                continue;
            }
            pts.clear();
            int x0 = x, x1 = x, y0 = y, y1 = y;
            vis[static_cast<std::size_t>(start)] = 1;
            q.push(start);
            while (!q.empty()) {
                const int idx = q.front();
                q.pop();
                pts.push_back(idx);
                const int cx = idx % sw;
                const int cy = idx / sw;
                x0 = std::min(x0, cx);
                x1 = std::max(x1, cx);
                y0 = std::min(y0, cy);
                y1 = std::max(y1, cy);
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || nx >= sw || ny < 0 || ny >= sh) {
                        continue;
                    }
                    const int nidx = ny * sw + nx;
                    if (vis[static_cast<std::size_t>(nidx)] == 0 && oc_s.row(ny)[nx] != 0) {
                        vis[static_cast<std::size_t>(nidx)] = 1;
                        q.push(nidx);
                    }
                }
            }
            const int area = static_cast<int>(pts.size());
            if (area < min_area_px) {
                continue;
            }
            const int bw = x1 - x0 + 1;
            const int bh = y1 - y0 + 1;
            const bool touches_border =
                (x0 <= 1) || (y0 <= 1) || (x0 + bw >= sw - 1) || (y0 + bh >= sh - 1);
            for (int idx : pts) {
                fallback_s.row(idx / sw)[idx % sw] = 255;
            }
            fallback_cnt += area;
            if (touches_border) {
                for (int idx : pts) {
                    border_s.row(idx / sw)[idx % sw] = 255;
                }
                border_cnt += area;
            }
        }
    }
    if (border_cnt >= min_area_px) {
        return border_s;
    }
    if (fallback_cnt >= min_area_px) {
        return fallback_s;
    }
    return {};
}

// 有向格缝轮廓追踪（替代 OpenCV findContours RETR_LIST + CHAIN_APPROX_NONE）：
// 在对偶格点 (vx, vy) ∈ [0..sw]x[0..sh] 上构建前景安全区与背景的 4-邻接有向边界环，
// 同时覆盖外边界与内部孔洞，且每条格缝至多访问一次，保证 O(W*H) 且永不死循环。
std::vector<ContourChain> extract_shore_chains(const std::vector<float>& dist,
                                               int sw,
                                               int sh,
                                               float d_thr) {
    const int vw = sw + 1;
    const int vh = sh + 1;
    std::vector<std::uint8_t> out_edges(static_cast<std::size_t>(vw * vh), 0);

    auto is_safe = [&](int x, int y) -> bool {
        if (x < 0 || x >= sw || y < 0 || y >= sh) {
            return false;
        }
        return dist[static_cast<std::size_t>(y * sw + x)] >= d_thr;
    };

    // 方向编码：0=Right(+1,0), 1=Down(0,+1), 2=Left(-1,0), 3=Up(0,-1)，保证前景位于有向边右侧。
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            if (!is_safe(x, y)) {
                continue;
            }
            if (!is_safe(x, y - 1)) {
                out_edges[static_cast<std::size_t>(y * vw + x)] |= 1u << 0;
            }
            if (!is_safe(x + 1, y)) {
                out_edges[static_cast<std::size_t>(y * vw + (x + 1))] |= 1u << 1;
            }
            if (!is_safe(x, y + 1)) {
                out_edges[static_cast<std::size_t>((y + 1) * vw + (x + 1))] |= 1u << 2;
            }
            if (!is_safe(x - 1, y)) {
                out_edges[static_cast<std::size_t>((y + 1) * vw + x)] |= 1u << 3;
            }
        }
    }

    constexpr int kStepX[4] = {1, 0, -1, 0};
    constexpr int kStepY[4] = {0, 1, 0, -1};
    constexpr float kMargin = 3.0f;

    std::vector<ContourChain> chains;
    std::vector<ContourPoint> loop;

    for (int sy = 0; sy < vh; ++sy) {
        for (int sx = 0; sx < vw; ++sx) {
            const std::size_t sidx = static_cast<std::size_t>(sy * vw + sx);
            while (out_edges[sidx] != 0) {
                int start_dir = 0;
                while (start_dir < 4 && (out_edges[sidx] & static_cast<std::uint8_t>(1u << start_dir)) == 0) {
                    ++start_dir;
                }
                if (start_dir >= 4) {
                    break;
                }

                loop.clear();
                int vx = sx;
                int vy = sy;
                int dir = start_dir;
                while (true) {
                    const std::size_t vidx = static_cast<std::size_t>(vy * vw + vx);
                    const std::uint8_t bit = static_cast<std::uint8_t>(1u << dir);
                    if ((out_edges[vidx] & bit) == 0) {
                        break;
                    }
                    out_edges[vidx] = static_cast<std::uint8_t>(out_edges[vidx] & ~bit);
                    const float px = std::clamp(static_cast<float>(vx) - 0.5f, 0.0f, static_cast<float>(sw - 1));
                    const float py = std::clamp(static_cast<float>(vy) - 0.5f, 0.0f, static_cast<float>(sh - 1));
                    loop.push_back({px, py});

                    vx += kStepX[dir];
                    vy += kStepY[dir];
                    if (vx == sx && vy == sy) {
                        break;
                    }
                    const std::size_t nidx = static_cast<std::size_t>(vy * vw + vx);
                    const std::uint8_t avail = out_edges[nidx];
                    if (avail == 0) {
                        break;
                    }
                    // 优先右转再直行再左转，在 2x2 鞍点处保持 4-连通前景闭合不交叉。
                    const int prefs[3] = {(dir + 1) & 3, dir, (dir + 3) & 3};
                    int next_dir = -1;
                    for (int cand : prefs) {
                        if ((avail & static_cast<std::uint8_t>(1u << cand)) != 0) {
                            next_dir = cand;
                            break;
                        }
                    }
                    if (next_dir < 0) {
                        break;
                    }
                    dir = next_dir;
                }

                const int n = static_cast<int>(loop.size());
                if (n < 12) {
                    continue;
                }

                std::vector<std::uint8_t> is_shore(static_cast<std::size_t>(n), 0);
                int shore_cnt = 0;
                int first_off = -1;
                for (int i = 0; i < n; ++i) {
                    const bool ok = (loop[static_cast<std::size_t>(i)].x >= kMargin) &&
                                    (loop[static_cast<std::size_t>(i)].x <= static_cast<float>(sw - 1) - kMargin) &&
                                    (loop[static_cast<std::size_t>(i)].y >= kMargin) &&
                                    (loop[static_cast<std::size_t>(i)].y <= static_cast<float>(sh - 1) - kMargin);
                    if (ok) {
                        is_shore[static_cast<std::size_t>(i)] = 1;
                        ++shore_cnt;
                    } else if (first_off < 0) {
                        first_off = i;
                    }
                }
                if (shore_cnt == 0) {
                    continue;
                }
                if (shore_cnt == n) {
                    chains.push_back({loop, true});
                    continue;
                }

                // 从首个屏幕边缘截断点旋开闭合环，按连续岸线段切分为独立开链。
                int i = 0;
                while (i < n) {
                    const int ri = (first_off + i) % n;
                    if (is_shore[static_cast<std::size_t>(ri)] == 0) {
                        ++i;
                        continue;
                    }
                    std::vector<ContourPoint> seg;
                    while (i < n) {
                        const int rj = (first_off + i) % n;
                        if (is_shore[static_cast<std::size_t>(rj)] == 0) {
                            break;
                        }
                        seg.push_back(loop[static_cast<std::size_t>(rj)]);
                        ++i;
                    }
                    if (seg.size() >= 10u) {
                        chains.push_back({std::move(seg), false});
                    }
                }
            }
        }
    }
    return chains;
}

double score_turn_candidate(double ocean_ratio,
                            double ahead_water_ratio,
                            bool has_ahead_coast,
                            std::optional<double> steer_err_x) {
    // 归一化到 1280x720 像素口径（与上游 smooth_turn._score_turn_candidate 同尺度）。
    const double oc_px = std::max(0.0, ocean_ratio) * (1280.0 * 720.0);
    const double base = std::min(oc_px, 180000.0);
    const double ahead_bonus = has_ahead_coast ? 60000.0 : 0.0;
    const double err_pen = steer_err_x.has_value() ? (std::abs(*steer_err_x) * 60.0) : 20000.0;
    const double aw = std::max(0.0, ahead_water_ratio);
    const double ahead_pen = 60000.0 * std::min(1.0, aw) + 80000.0 * std::max(0.0, aw - 0.28);
    return base + ahead_bonus - err_pen - ahead_pen;
}

} // namespace

std::vector<float> compute_edt_l2(const ImageView& blocked_mask) {
    if (blocked_mask.empty() || blocked_mask.channels() != 1) {
        return {};
    }
    const int w = blocked_mask.width();
    const int h = blocked_mask.height();
    const int max_dim = std::max(w, h);
    std::vector<float> tmp(static_cast<std::size_t>(w * h), kEdtInf);
    std::vector<float> out(static_cast<std::size_t>(w * h), kEdtInf);

    std::vector<float> col_f(static_cast<std::size_t>(h), kEdtInf);
    std::vector<float> col_d(static_cast<std::size_t>(h), kEdtInf);
    std::vector<int> v(static_cast<std::size_t>(max_dim), 0);
    std::vector<float> z(static_cast<std::size_t>(max_dim + 1), 0.0f);

    // Pass 1：逐列计算 1D 平方距离变换。
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            col_f[static_cast<std::size_t>(y)] = (blocked_mask.row(y)[x] != 0) ? 0.0f : kEdtInf;
        }
        edt_1d_squared(col_f.data(), col_d.data(), h, v.data(), z.data());
        for (int y = 0; y < h; ++y) {
            tmp[static_cast<std::size_t>(y * w + x)] = col_d[static_cast<std::size_t>(y)];
        }
    }

    // Pass 2：逐行计算 1D 平方距离变换并开方得到精确 L2 欧氏距离。
    std::vector<float> row_d(static_cast<std::size_t>(w), kEdtInf);
    for (int y = 0; y < h; ++y) {
        const float* row_f = tmp.data() + static_cast<std::size_t>(y * w);
        edt_1d_squared(row_f, row_d.data(), w, v.data(), z.data());
        float* dst = out.data() + static_cast<std::size_t>(y * w);
        for (int x = 0; x < w; ++x) {
            const float d2 = row_d[static_cast<std::size_t>(x)];
            dst[x] = (d2 >= kEdtInf * 0.5f) ? kEdtInf : std::sqrt(std::max(0.0f, d2));
        }
    }
    return out;
}

std::optional<Contour2DPlan> plan_coastal_contour_2d(
    const ImageView& ocean_mask,
    OceanSide ocean_side,
    const ImageView& pier_mask,
    double desired_offset_px_720,
    double lookahead_px_720,
    double preview_px_720,
    double player_x_720,
    double player_y_720) {
    if (ocean_mask.empty() || ocean_mask.channels() != 1 || ocean_side == OceanSide::None) {
        return std::nullopt;
    }

    // 统一在 320x180（1280x720 的 0.25x）工作分辨率运行：已降采样掩膜零额外缩放开销。
    constexpr double kWorkScale = 0.25;
    int sw = 0;
    int sh = 0;
    double scale_x = kWorkScale;
    double scale_y = kWorkScale;
    Image oc_owned;
    ImageView oc_s = ocean_mask;
    if (ocean_mask.width() <= 360 && ocean_mask.height() <= 240) {
        sw = ocean_mask.width();
        sh = ocean_mask.height();
        scale_x = static_cast<double>(sw) / 1280.0;
        scale_y = static_cast<double>(sh) / 720.0;
    } else {
        sw = std::max(32, static_cast<int>(std::lround(static_cast<double>(ocean_mask.width()) * kWorkScale)));
        sh = std::max(24, static_cast<int>(std::lround(static_cast<double>(ocean_mask.height()) * kWorkScale)));
        oc_owned = resize(ocean_mask, sw, sh, InterpMode::Nearest);
        oc_s = oc_owned.view();
        scale_x = static_cast<double>(sw) / 1280.0;
        scale_y = static_cast<double>(sh) / 720.0;
    }
    const double scale = 0.5 * (scale_x + scale_y);
    if (sw < 16 || sh < 16 || scale <= 1e-6) {
        return std::nullopt;
    }

    // 1. 仅保留面积 >= max(20, 4000*scale^2) 且优先接触屏边的海洋连通域，自动屏蔽内陆孤立水洼。
    const int min_oc_s = std::max(20, static_cast<int>(std::lround(4000.0 * scale * scale)));
    Image blocked_s = filter_ocean_border_components(oc_s, min_oc_s);
    if (blocked_s.empty()) {
        return std::nullopt;
    }

    // 2. 可选合并木码头障碍并轻微膨胀，使等高线自然沿码头内陆侧平滑弧线绕过。
    if (!pier_mask.empty() && pier_mask.channels() == 1) {
        Image pr_s = (pier_mask.width() == sw && pier_mask.height() == sh)
                         ? Image::from_view(pier_mask)
                         : resize(pier_mask, sw, sh, InterpMode::Nearest);
        const int min_pr_s = std::max(12, static_cast<int>(std::lround(1200.0 * scale * scale)));
        pr_s = filter_components_by_area(pr_s.view(), min_pr_s);
        if (count_nonzero(pr_s.view()) > 0) {
            pr_s = dilate_binary(pr_s.view(), make_ellipse_kernel(5, 5).view());
            blocked_s = water_detail::or_binary(blocked_s.view(), pr_s.view());
        }
    }

    // 3. 精确 2D 欧氏距离场与等高线链提取。
    const std::vector<float> dist = compute_edt_l2(blocked_s.view());
    if (dist.empty()) {
        return std::nullopt;
    }

    const double px_s = player_x_720 * scale_x;
    const double py_s = player_y_720 * scale_y;
    const int p_ix = std::clamp(static_cast<int>(std::lround(px_s)), 0, sw - 1);
    const int p_iy = std::clamp(static_cast<int>(std::lround(py_s)), 0, sh - 1);
    const double player_ocean_dist_px =
        static_cast<double>(dist[static_cast<std::size_t>(p_iy * sw + p_ix)]) / scale;

    const float d_target = static_cast<float>(std::max(6.0, desired_offset_px_720 * scale));
    std::vector<ContourChain> chains = extract_shore_chains(dist, sw, sh, d_target);
    if (chains.empty()) {
        chains = extract_shore_chains(dist, sw, sh, std::max(4.0f, d_target * 0.55f));
    }
    if (chains.empty()) {
        return std::nullopt;
    }

    std::vector<ContourChain> long_chains;
    for (const auto& ch : chains) {
        if (ch.pts.size() >= 16u) {
            long_chains.push_back(ch);
        }
    }
    if (!long_chains.empty()) {
        chains = std::move(long_chains);
    }

    // 4. 沿等高线采样最多 12 个点做法向距离场梯度投票，确保前行方向始终把深海保持在 ocean_side。
    for (auto& ch : chains) {
        const int n = static_cast<int>(ch.pts.size());
        const int step = std::max(2, std::min(6, n / 4));
        const int stride = std::max(1, n / 12);
        double votes = 0.0;
        for (int i = 0; i < n; i += stride) {
            const int i_prev = ch.is_closed ? ((i - step + n) % n) : std::max(0, i - step);
            const int i_next = ch.is_closed ? ((i + step) % n) : std::min(n - 1, i + step);
            const auto& p0 = ch.pts[static_cast<std::size_t>(i_prev)];
            const auto& p1 = ch.pts[static_cast<std::size_t>(i_next)];
            double tx = static_cast<double>(p1.x - p0.x);
            double ty = static_cast<double>(p1.y - p0.y);
            const double norm = std::hypot(tx, ty);
            if (norm < 1e-3) {
                continue;
            }
            tx /= norm;
            ty /= norm;
            // 画面坐标系 (+x 右, +y 下) 下切线右侧法向为 (-ty, tx)。
            const double rx = -ty;
            const double ry = tx;
            const double cx = static_cast<double>(ch.pts[static_cast<std::size_t>(i)].x);
            const double cy = static_cast<double>(ch.pts[static_cast<std::size_t>(i)].y);
            constexpr double kProbe = 3.0;
            const int rx_p = std::clamp(static_cast<int>(std::lround(cx + rx * kProbe)), 0, sw - 1);
            const int ry_p = std::clamp(static_cast<int>(std::lround(cy + ry * kProbe)), 0, sh - 1);
            const int lx_p = std::clamp(static_cast<int>(std::lround(cx - rx * kProbe)), 0, sw - 1);
            const int ly_p = std::clamp(static_cast<int>(std::lround(cy - ry * kProbe)), 0, sh - 1);
            const double diff = static_cast<double>(dist[static_cast<std::size_t>(ly_p * sw + lx_p)]) -
                                static_cast<double>(dist[static_cast<std::size_t>(ry_p * sw + rx_p)]);
            votes += (ocean_side == OceanSide::Right) ? diff : -diff;
        }
        if (votes < 0.0) {
            std::reverse(ch.pts.begin(), ch.pts.end());
        }
    }

    // 5. 选取距角色最近的等高线轨道及垂足点 i0。
    std::size_t best_chain_idx = 0;
    int best_i0 = 0;
    double best_d2 = std::numeric_limits<double>::infinity();
    for (std::size_t ci = 0; ci < chains.size(); ++ci) {
        const auto& pts = chains[ci].pts;
        for (int i = 0; i < static_cast<int>(pts.size()); ++i) {
            const double dx = static_cast<double>(pts[static_cast<std::size_t>(i)].x) - px_s;
            const double dy = static_cast<double>(pts[static_cast<std::size_t>(i)].y) - py_s;
            const double d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_chain_idx = ci;
                best_i0 = i;
            }
        }
    }

    const ContourChain& chosen = chains[best_chain_idx];
    const double dist_to_lane_px = std::sqrt(best_d2) / scale;
    const double eff_look_px =
        std::max(95.0, lookahead_px_720 - 0.35 * std::max(0.0, dist_to_lane_px - 100.0));

    auto march_arc = [&](double arc_px, double& out_x_720, double& out_y_720) -> double {
        const auto& pts = chosen.pts;
        const int n = static_cast<int>(pts.size());
        const double target_s = std::max(8.0, arc_px * scale);
        double acc = 0.0;
        int cur = best_i0;
        int steps = 0;
        while (acc < target_s && steps < n - 1) {
            const int nxt = chosen.is_closed ? ((cur + 1) % n) : (cur + 1);
            if (nxt >= n) {
                break;
            }
            const auto& p_cur = pts[static_cast<std::size_t>(cur)];
            const auto& p_nxt = pts[static_cast<std::size_t>(nxt)];
            acc += std::hypot(static_cast<double>(p_nxt.x - p_cur.x),
                              static_cast<double>(p_nxt.y - p_cur.y));
            cur = nxt;
            ++steps;
        }
        double end_x = static_cast<double>(pts[static_cast<std::size_t>(cur)].x);
        double end_y = static_cast<double>(pts[static_cast<std::size_t>(cur)].y);
        // 若角色逼近开链末端（贴近画面边缘），沿末端切线外推，防止夹角塌缩或反转。
        if (!chosen.is_closed && acc < 7.5 && n >= 4) {
            const int back = std::max(0, cur - std::min(8, n - 1));
            const double tx = static_cast<double>(pts[static_cast<std::size_t>(cur)].x -
                                                  pts[static_cast<std::size_t>(back)].x);
            const double ty = static_cast<double>(pts[static_cast<std::size_t>(cur)].y -
                                                  pts[static_cast<std::size_t>(back)].y);
            const double norm = std::hypot(tx, ty);
            if (norm > 1e-3) {
                const double rem = std::max(0.0, 28.0 - acc);
                end_x += (tx / norm) * rem;
                end_y += (ty / norm) * rem;
            }
        }
        out_x_720 = end_x / scale_x;
        out_y_720 = end_y / scale_y;
        return acc / scale;
    };

    Contour2DPlan plan{};
    plan.ocean_side = ocean_side;
    plan.dist_to_lane_px = dist_to_lane_px;
    plan.player_ocean_dist_px = player_ocean_dist_px;
    plan.nearest_x_720 = static_cast<double>(chosen.pts[static_cast<std::size_t>(best_i0)].x) / scale_x;
    plan.nearest_y_720 = static_cast<double>(chosen.pts[static_cast<std::size_t>(best_i0)].y) / scale_y;
    plan.arc_ahead_px = march_arc(eff_look_px, plan.target_x_720, plan.target_y_720);
    (void)march_arc(std::max(eff_look_px, preview_px_720), plan.preview_x_720, plan.preview_y_720);

    plan.bearing_deg = std::atan2(plan.target_x_720 - player_x_720,
                                  player_y_720 - plan.target_y_720) * kRadToDeg;
    plan.preview_bearing_deg = std::atan2(plan.preview_x_720 - player_x_720,
                                          player_y_720 - plan.preview_y_720) * kRadToDeg;
    return plan;
}

Contour2DSteerStep contour_2d_steer_step(OceanSide ocean_side,
                                         double bearing_deg,
                                         double last_bearing_deg) {
    const bool turning_seaward =
        (ocean_side == OceanSide::Left && bearing_deg < -55.0) ||
        (ocean_side == OceanSide::Right && bearing_deg > 55.0);
    if (std::abs(bearing_deg) > 55.0) {
        const int dx = std::clamp(static_cast<int>(std::lround(bearing_deg * 4.5)), -260, 260);
        return {true, turning_seaward, dx};
    }
    if (std::abs(bearing_deg) <= 5.5) {
        return {false, false, 0};
    }
    double gain = 2.6;
    int cap = 155;
    if (last_bearing_deg * bearing_deg < 0.0 && std::abs(last_bearing_deg) < 35.0) {
        gain = 2.0;
        cap = 155;
    } else if (std::abs(bearing_deg) >= 16.0 && last_bearing_deg * bearing_deg > 0.0) {
        gain = 3.6;
        cap = 195;
    }
    const int dx = std::clamp(static_cast<int>(std::lround(bearing_deg * gain)), -cap, cap);
    return {false, false, (std::abs(dx) >= 12) ? dx : 0};
}

Contour2DSteerStep legacy_1d_steer_step(OceanSide ocean_side,
                                        double err_x,
                                        double last_err_x) {
    const double seaward_err = (ocean_side == OceanSide::Left) ? -err_x : err_x;
    const bool turning_seaward = seaward_err > 165.0;
    if (turning_seaward || std::abs(err_x) > 215.0) {
        const int dx = std::clamp(static_cast<int>(std::lround(err_x * 0.50)), -260, 260);
        return {true, turning_seaward, dx};
    }
    if (std::abs(err_x) <= 38.0) {
        return {false, false, 0};
    }
    double gain = 0.28;
    int cap = 145;
    if (last_err_x * err_x < 0.0 && std::abs(last_err_x) < 180.0) {
        gain = 0.20;
        cap = 145;
    } else if (std::abs(err_x) >= 95.0 && last_err_x * err_x > 0.0) {
        gain = 0.42;
        cap = 165;
    }
    const int dx = std::clamp(static_cast<int>(std::lround(err_x * gain)), -cap, cap);
    return {false, false, (std::abs(dx) >= 12) ? dx : 0};
}

double apply_concave_bay_steering(OceanSide ocean_side,
                                  double err_x,
                                  double front_ocean_ratio,
                                  double ahead_corridor_water_ratio,
                                  double inward_bend_px) {
    if (ocean_side == OceanSide::None) {
        return err_x;
    }
    const double inland_sign = (ocean_side == OceanSide::Left) ? 1.0 : -1.0;
    if ((ahead_corridor_water_ratio >= 0.45 && front_ocean_ratio >= 0.58) ||
        (ahead_corridor_water_ratio >= 0.35 && front_ocean_ratio >= 0.58 && inward_bend_px >= 240.0)) {
        if (err_x * inland_sign < 230.0) {
            return inland_sign * std::max(std::abs(err_x), 230.0);
        }
    }
    if (front_ocean_ratio >= 0.68 && err_x * inland_sign < 145.0) {
        // 远海铺满视野顶端但脚前走廊通畅时仅温和偏航 165px（<215px 不中断步行）。
        return inland_sign * std::max(std::abs(err_x), 165.0);
    }
    return err_x;
}

double curved_forward_progress_px(double dx_px, double dy_px, double angle_deg) {
    const double half_rad = angle_deg * 0.5 * kDegToRad;
    return dy_px * std::cos(half_rad) - dx_px * std::sin(half_rad);
}

// ---- SmoothTurnServo ----

SmoothTurnServo::SmoothTurnServo(OceanSide old_ocean_side,
                                 SmoothTurnConfig cfg,
                                 bool close_to_rock)
    : old_side_(old_ocean_side),
      new_side_((old_ocean_side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left),
      turn_sign_((old_ocean_side == OceanSide::Left) ? -1 : 1),
      cfg_(cfg),
      stage_(close_to_rock ? SmoothTurnAction::Backoff : SmoothTurnAction::Yaw) {}

SmoothTurnStep SmoothTurnServo::enter_rollback() {
    if (has_best_target_ && best_target_side_ != old_side_ && best_target_side_ != OceanSide::None) {
        rollback_goal_yaw_ = best_target_yaw_;
        rollback_goal_side_ = best_target_side_;
        stage_ = SmoothTurnAction::Rollback;
        return step_rollback();
    }
    stage_ = SmoothTurnAction::Fallback;
    locked_side_ = OceanSide::None;
    return {SmoothTurnAction::Fallback, 0, 0.0, OceanSide::None, net_yaw_dx_};
}

SmoothTurnStep SmoothTurnServo::step_rollback() {
    const int delta = rollback_goal_yaw_ - net_yaw_dx_;
    if (delta == 0) {
        stage_ = SmoothTurnAction::Locked;
        locked_side_ = rollback_goal_side_;
        return {SmoothTurnAction::Locked, 0, 0.0, locked_side_, net_yaw_dx_};
    }
    const int max_step = std::max(1, cfg_.rollback_max_step_dx);
    const int mag = std::min(std::abs(delta), max_step);
    const int dx = (delta > 0) ? mag : -mag;
    net_yaw_dx_ += dx;
    total_abs_dx_ += mag;
    return {SmoothTurnAction::Rollback, dx, 0.0, rollback_goal_side_, net_yaw_dx_};
}

std::optional<int> SmoothTurnServo::compute_s_curve_dx(OceanSide obs_side,
                                                       bool has_ahead_coast,
                                                       std::optional<double> steer_err_x) {
    const int prog = std::max(0, net_yaw_dx_ * turn_sign_);
    const bool in_converge = (prog >= cfg_.converge_start_dx) || (reverse_adjusts_ > 0);
    if (in_converge && (obs_side == new_side_ || has_ahead_coast) && steer_err_x.has_value()) {
        const double err = *steer_err_x;
        if (err * static_cast<double>(turn_sign_) < 0.0) {
            if (reverse_adjusts_ >= cfg_.max_reverse_adjusts) {
                return std::nullopt;
            }
            ++reverse_adjusts_;
            int mag = static_cast<int>(std::lround(std::abs(err) * cfg_.fine_kp));
            mag = std::clamp(mag, cfg_.reverse_min_dx, cfg_.reverse_max_dx);
            return -turn_sign_ * mag;
        }
        int mag = static_cast<int>(std::lround(std::abs(err) * cfg_.fine_kp));
        mag = std::clamp(mag, cfg_.fine_min_dx, cfg_.fine_max_dx);
        const int rem = cfg_.max_total_dx - prog;
        if (rem > 0) {
            mag = std::min(mag, std::max(1, rem));
        }
        return turn_sign_ * mag;
    }

    int mag = cfg_.late_search_dx;
    if (prog < cfg_.ramp_end_dx) {
        const double ratio = static_cast<double>(prog) / static_cast<double>(std::max(1, cfg_.ramp_end_dx));
        mag = static_cast<int>(std::lround(cfg_.ramp_min_dx + (cfg_.ramp_max_dx - cfg_.ramp_min_dx) * ratio));
    } else if (prog < cfg_.cruise_end_dx) {
        mag = cfg_.cruise_dx;
    }
    const int rem = cfg_.max_total_dx - prog;
    if (rem > 0) {
        mag = std::min(mag, rem);
    }
    return turn_sign_ * std::max(1, mag);
}

SmoothTurnStep SmoothTurnServo::step(double now_s,
                                     OceanSide obs_side,
                                     double ocean_ratio,
                                     bool has_ahead_coast,
                                     std::optional<double> steer_err_x,
                                     double ahead_water_ratio) {
    if (stage_ == SmoothTurnAction::Locked) {
        return {SmoothTurnAction::Locked, 0, 0.0, locked_side_, net_yaw_dx_};
    }
    if (stage_ == SmoothTurnAction::Fallback) {
        return {SmoothTurnAction::Fallback, 0, 0.0, OceanSide::None, net_yaw_dx_};
    }
    if (stage_ == SmoothTurnAction::Backoff) {
        stage_ = SmoothTurnAction::Yaw;
        return {SmoothTurnAction::Backoff, 0, cfg_.backoff_s, new_side_, 0};
    }
    if (stage_ == SmoothTurnAction::Rollback) {
        return step_rollback();
    }

    if (!start_s_.has_value()) {
        start_s_ = now_s;
    }
    const double elapsed = now_s - *start_s_;
    const int prog = net_yaw_dx_ * turn_sign_;
    max_progress_dx_ = std::max(max_progress_dx_, prog);

    if (prog >= cfg_.min_turn_dx || (max_progress_dx_ >= cfg_.min_turn_dx && reverse_adjusts_ > 0)) {
        if (ocean_ratio >= cfg_.min_ocean_ratio && obs_side == new_side_) {
            const double sc = score_turn_candidate(ocean_ratio, ahead_water_ratio, has_ahead_coast, steer_err_x);
            if (!has_best_target_ || sc > best_target_score_) {
                has_best_target_ = true;
                best_target_score_ = sc;
                best_target_yaw_ = net_yaw_dx_;
                best_target_side_ = obs_side;
            }
        }
        const bool basic_ok = (obs_side == new_side_) &&
                              has_ahead_coast &&
                              steer_err_x.has_value() &&
                              (ocean_ratio >= cfg_.min_ocean_ratio) &&
                              (ahead_water_ratio <= cfg_.max_ahead_water);
        if (basic_ok) {
            const double abs_err = std::abs(*steer_err_x);
            if (abs_err <= cfg_.tight_err_px) {
                stage_ = SmoothTurnAction::Locked;
                locked_side_ = new_side_;
                return {SmoothTurnAction::Locked, 0, 0.0, new_side_, net_yaw_dx_};
            }
            if (abs_err <= cfg_.edge_err_px) {
                if (++edge_confirm_streak_ >= std::max(1, cfg_.edge_confirm_frames)) {
                    stage_ = SmoothTurnAction::Locked;
                    locked_side_ = new_side_;
                    return {SmoothTurnAction::Locked, 0, 0.0, new_side_, net_yaw_dx_};
                }
                return {SmoothTurnAction::Yaw, 0, 0.0, new_side_, net_yaw_dx_};
            }
        }
        edge_confirm_streak_ = 0;
    }

    const int max_abs_budget = static_cast<int>(std::lround(static_cast<double>(cfg_.max_total_dx) * 1.35));
    if (prog >= cfg_.max_total_dx || elapsed >= cfg_.max_duration_s || total_abs_dx_ >= max_abs_budget) {
        return enter_rollback();
    }

    const auto cmd = compute_s_curve_dx(obs_side, has_ahead_coast, steer_err_x);
    if (!cmd.has_value()) {
        return enter_rollback();
    }
    net_yaw_dx_ += *cmd;
    total_abs_dx_ += std::abs(*cmd);
    return {SmoothTurnAction::Yaw, *cmd, 0.0, new_side_, net_yaw_dx_};
}

} // namespace petit
