#include "petit/nav/pose_estimator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "petit/nav/homography_stitch.hpp"

namespace petit::nav {

namespace {

bool is_orange_arrow_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    std::uint8_t h = 0, s = 0, v = 0;
    bgr_to_hsv_pixel(b, g, r, h, s, v);
    if (h < 6 || h > 21 || s < 160 || v < 175) {
        return false;
    }
    // bgr_to_lab_pixel 返回 OpenCV float 约定 (a,b ∈ [-127,127])，+128 对齐 CV_8U 实测阈值。
    double l = 0.0, a = 0.0, lb = 0.0;
    bgr_to_lab_pixel(b, g, r, l, a, lb);
    return (a + 128.0) >= 139.0 && (lb + 128.0) >= 162.0;
}

bool is_dynamic_water_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    std::uint8_t h = 0, s = 0, v = 0;
    bgr_to_hsv_pixel(b, g, r, h, s, v);
    return h >= 85 && h <= 130 && s >= 55 && v >= 45;
}

std::string trim_copy(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

Image ensure_gray8_local(const ImageView& view) {
    if (view.empty()) {
        return {};
    }
    return (view.channels() == 1) ? Image::from_view(view) : to_gray8(view);
}

double patch_zncc(const ImageView& prev_g,
                  const ImageView& cur_g,
                  int px,
                  int py,
                  int qx,
                  int qy,
                  int rad) {
    if (px - rad < 0 || py - rad < 0 || px + rad >= prev_g.width() || py + rad >= prev_g.height() ||
        qx - rad < 0 || qy - rad < 0 || qx + rad >= cur_g.width() || qy + rad >= cur_g.height()) {
        return -1.0;
    }
    double sp = 0.0, sq = 0.0, spp = 0.0, sqq = 0.0, spq = 0.0;
    int cnt = 0;
    for (int dy = -rad; dy <= rad; dy += 2) {
        const std::uint8_t* pr = prev_g.row(py + dy);
        const std::uint8_t* qr = cur_g.row(qy + dy);
        for (int dx = -rad; dx <= rad; dx += 2) {
            const double pv = static_cast<double>(pr[px + dx]);
            const double qv = static_cast<double>(qr[qx + dx]);
            sp += pv;
            sq += qv;
            spp += pv * pv;
            sqq += qv * qv;
            spq += pv * qv;
            ++cnt;
        }
    }
    if (cnt < 9) {
        return -1.0;
    }
    const double n = static_cast<double>(cnt);
    const double vp = spp - (sp * sp) / n;
    const double vq = sqq - (sq * sq) / n;
    if (vp <= 16.0 || vq <= 16.0) {
        return -1.0;
    }
    return std::clamp((spq - (sp * sq) / n) / std::sqrt(vp * vq), -1.0, 1.0);
}

struct Rigid2D {
    double cos_t = 1.0;
    double sin_t = 0.0;
    double tx = 0.0;
    double ty = 0.0;
    double d_yaw_deg = 0.0;
};

// 2D 刚体最小二乘拟合（Kabsch/Procrustes）：q ≈ R * (p - c) + c + t。
Rigid2D fit_rigid_2d(const std::vector<std::pair<Vec2d, Vec2d>>& pairs,
                     const std::vector<std::size_t>& indices,
                     Vec2d img_center) {
    Rigid2D out{};
    if (indices.empty()) {
        return out;
    }
    double pmx = 0.0, pmy = 0.0, qmx = 0.0, qmy = 0.0;
    for (std::size_t i : indices) {
        pmx += pairs[i].first.x;
        pmy += pairs[i].first.y;
        qmx += pairs[i].second.x;
        qmy += pairs[i].second.y;
    }
    const double inv = 1.0 / static_cast<double>(indices.size());
    pmx *= inv;
    pmy *= inv;
    qmx *= inv;
    qmy *= inv;

    double num = 0.0;
    double den = 0.0;
    for (std::size_t i : indices) {
        const double px = pairs[i].first.x - pmx;
        const double py = pairs[i].first.y - pmy;
        const double qx = pairs[i].second.x - qmx;
        const double qy = pairs[i].second.y - qmy;
        den += px * qx + py * qy;
        num += px * qy - py * qx;
    }
    double theta = 0.0;
    if (std::hypot(num, den) > 1e-6) {
        theta = std::atan2(num, den);
    }
    out.cos_t = std::cos(theta);
    out.sin_t = std::sin(theta);
    out.d_yaw_deg = normalize_angle_deg(theta * kRadToDeg);

    // 换算到以画面中心为参考点的平移向量。
    const double rpx = out.cos_t * (pmx - img_center.x) - out.sin_t * (pmy - img_center.y);
    const double rpy = out.sin_t * (pmx - img_center.x) + out.cos_t * (pmy - img_center.y);
    out.tx = (qmx - img_center.x) - rpx;
    out.ty = (qmy - img_center.y) - rpy;
    return out;
}

double masked_gray_std(const ImageView& gray, const ImageView& mask, double* out_mean) {
    double sum = 0.0;
    double sum2 = 0.0;
    int cnt = 0;
    for (int y = 0; y < gray.height(); ++y) {
        const std::uint8_t* gr = gray.row(y);
        const std::uint8_t* mr = mask.row(y);
        for (int x = 0; x < gray.width(); ++x) {
            if (mr[x] != 0) {
                const double v = static_cast<double>(gr[x]);
                sum += v;
                sum2 += v * v;
                ++cnt;
            }
        }
    }
    if (cnt <= 1) {
        if (out_mean) *out_mean = 0.0;
        return 0.0;
    }
    const double mean = sum / static_cast<double>(cnt);
    if (out_mean) *out_mean = mean;
    const double var = std::max(0.0, sum2 / static_cast<double>(cnt) - mean * mean);
    return std::sqrt(var);
}

} // namespace

std::vector<PlayerArrowHit> detect_all_map_player_arrows(const ImageView& map_bgr,
                                                         double arrow_foot_offset_px) {
    std::vector<PlayerArrowHit> hits;
    if (map_bgr.empty()) {
        return hits;
    }
    Image owned;
    ImageView view = map_bgr;
    if (map_bgr.channels() != 3) {
        owned = to_bgr24(map_bgr);
        view = owned.view();
    }

    const int w = view.width();
    const int h = view.height();
    Image mask(w, h, PixelFormat::Gray8, 0);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = view.row(y);
        std::uint8_t* mr = mask.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = sr + static_cast<std::size_t>(x) * 3u;
            if (is_orange_arrow_pixel(p[0], p[1], p[2])) {
                mr[x] = 255;
            }
        }
    }

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    std::vector<Point> pts;
    pts.reserve(256);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto start_idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x);
            if (mask.row(y)[x] == 0 || visited[start_idx] != 0) {
                continue;
            }
            visited[start_idx] = 1;
            pts.clear();
            pts.push_back({x, y});
            int min_x = x, max_x = x, min_y = y, max_y = y;
            double sx = 0.0, sy = 0.0;

            for (std::size_t head = 0; head < pts.size(); ++head) {
                const Point p = pts[head];
                sx += p.x;
                sy += p.y;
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
                        pts.push_back({nx, ny});
                    }
                }
            }

            const int area = static_cast<int>(pts.size());
            if (area < 15 || area > 12000) {
                continue;
            }
            const double cx = sx / static_cast<double>(area);
            const double cy = sy / static_cast<double>(area);

            double max_d2 = 0.0;
            for (const Point& p : pts) {
                const double dx = p.x - cx;
                const double dy = p.y - cy;
                max_d2 = std::max(max_d2, dx * dx + dy * dy);
            }
            if (max_d2 < 9.0) {
                continue;
            }
            // 对距质心 >= 96% 最大半径的尖端像素取均值，抑制离散光栅化锯齿。
            const double apex_thr2 = max_d2 * (0.96 * 0.96);
            double ax_sum = 0.0, ay_sum = 0.0;
            int apex_cnt = 0;
            for (const Point& p : pts) {
                const double dx = p.x - cx;
                const double dy = p.y - cy;
                if (dx * dx + dy * dy >= apex_thr2) {
                    ax_sum += p.x;
                    ay_sum += p.y;
                    ++apex_cnt;
                }
            }
            if (apex_cnt == 0) {
                continue;
            }
            const double ax = ax_sum / static_cast<double>(apex_cnt);
            const double ay = ay_sum / static_cast<double>(apex_cnt);
            const double vx = ax - cx;
            const double vy = ay - cy;
            const double vlen = std::hypot(vx, vy);
            if (vlen < 2.5) {
                continue;
            }
            const double ux = vx / vlen;
            const double uy = vy / vlen;

            // 等腰三角形质心距顶点 ≈ 2/3 h，距底边中点 ≈ 1/3 h（比值 ~2.0），借此过滤方形/圆形橙标。
            double max_fwd = 0.0;
            double max_back = 0.0;
            double max_lat = 0.0;
            for (const Point& p : pts) {
                const double dx = p.x - cx;
                const double dy = p.y - cy;
                const double proj = dx * ux + dy * uy;
                const double lat = std::abs(-dx * uy + dy * ux);
                max_fwd = std::max(max_fwd, proj);
                max_back = std::max(max_back, -proj);
                max_lat = std::max(max_lat, lat);
            }
            if (max_back < 1.0 || max_fwd < max_back * 1.15) {
                continue;
            }
            const double asym = max_fwd / max_back;
            const double height_est = max_fwd + max_back;
            const double tri_area_est = max_lat * height_est; // 0.5 * (2*max_lat) * h
            const double fill_ratio = (tri_area_est > 1.0)
                                          ? (static_cast<double>(area) / tri_area_est)
                                          : 0.0;
            if (fill_ratio < 0.45 || fill_ratio > 1.55) {
                continue;
            }

            // 正北坐标系：0° = -y，+90° = +x。
            const double yaw_rad = std::atan2(ux, -uy);
            const double yaw_deg = normalize_angle_deg(yaw_rad * kRadToDeg);
            const double foot_x = cx - ux * arrow_foot_offset_px;
            const double foot_y = cy - uy * arrow_foot_offset_px;

            const double asym_score = std::clamp(1.0 - std::abs(asym - 2.0) / 1.5, 0.2, 1.0);
            const double fill_score = std::clamp(1.0 - std::abs(fill_ratio - 1.0) / 0.8, 0.2, 1.0);

            PlayerArrowHit hit{};
            hit.centroid_px = {cx, cy};
            hit.apex_px = {ax, ay};
            hit.foot_px = {foot_x, foot_y};
            hit.yaw_deg = yaw_deg;
            hit.confidence = 0.55 * asym_score + 0.45 * fill_score;
            hit.area_px = area;
            hit.bbox_px = {min_x, min_y, max_x - min_x + 1, max_y - min_y + 1};
            hits.push_back(std::move(hit));
        }
    }

    std::sort(hits.begin(), hits.end(), [](const PlayerArrowHit& a, const PlayerArrowHit& b) {
        return a.confidence > b.confidence;
    });
    return hits;
}

std::optional<PlayerArrowHit> detect_map_player_arrow(
    const ImageView& map_bgr,
    const NameOcrCallback& name_ocr_cb,
    std::string_view self_player_name,
    double arrow_foot_offset_px,
    std::optional<Vec2d> predicted_px) {
    auto hits = detect_all_map_player_arrows(map_bgr, arrow_foot_offset_px);
    if (hits.empty()) {
        return std::nullopt;
    }

    const std::string target_name = trim_copy(self_player_name);
    if (hits.size() == 1u) {
        if (name_ocr_cb) {
            const Rect& b = hits[0].bbox_px;
            const Rect roi = Rect{b.x - 60, b.y - 56, b.w + 120, 48}
                                 .clamped(map_bgr.width(), map_bgr.height());
            if (!roi.empty()) {
                hits[0].matched_name = trim_copy(name_ocr_cb(map_bgr, roi));
            }
        }
        return hits[0];
    }

    // 好友岛多人同屏：优先匹配头顶白字描边名字 OCR。
    if (name_ocr_cb && !target_name.empty()) {
        for (auto& h : hits) {
            const Rect& b = h.bbox_px;
            const Rect roi = Rect{b.x - 60, b.y - 56, b.w + 120, 48}
                                 .clamped(map_bgr.width(), map_bgr.height());
            if (roi.empty()) {
                continue;
            }
            const std::string got = trim_copy(name_ocr_cb(map_bgr, roi));
            h.matched_name = got;
            if (!got.empty() && (got == target_name || got.find(target_name) != std::string::npos)) {
                return h;
            }
        }
    }

    // 次选：距预测脚底位置最近的候选。
    if (predicted_px.has_value()) {
        std::size_t best_i = 0;
        double best_d = 1e18;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            const double d = std::hypot(hits[i].foot_px.x - predicted_px->x,
                                        hits[i].foot_px.y - predicted_px->y);
            if (d < best_d) {
                best_d = d;
                best_i = i;
            }
        }
        return hits[best_i];
    }

    return hits.front();
}

Image VisualOdometry2D::build_valid_mask(const ImageView& frame) const {
    const int w = frame.width();
    const int h = frame.height();
    Image mask(w, h, PixelFormat::Gray8, 0);

    const int mx = std::clamp(static_cast<int>(std::lround(w * cfg_.hud_margin_x_ratio)), 0, w / 3);
    const int my = std::clamp(static_cast<int>(std::lround(h * cfg_.hud_margin_y_ratio)), 0, h / 3);
    const int cw = static_cast<int>(std::lround(w * cfg_.center_char_w_ratio));
    const int ch = static_cast<int>(std::lround(h * cfg_.center_char_h_ratio));
    const Rect center_box{(w - cw) / 2, (h - ch) / 2, cw, ch};

    const bool is_bgr = (frame.channels() >= 3);
    for (int y = my; y < h - my; ++y) {
        std::uint8_t* mr = mask.row(y);
        const std::uint8_t* sr = is_bgr ? frame.row(y) : nullptr;
        const bool y_in_c = (y >= center_box.y && y < center_box.bottom());
        for (int x = mx; x < w - mx; ++x) {
            if (y_in_c && x >= center_box.x && x < center_box.right()) {
                continue;
            }
            if (is_bgr) {
                const std::uint8_t* p = sr + static_cast<std::size_t>(x) *
                                                 static_cast<std::size_t>(frame.channels());
                if (is_dynamic_water_pixel(p[0], p[1], p[2])) {
                    continue;
                }
            }
            mr[x] = 255;
        }
    }
    return mask;
}

VoObservation VisualOdometry2D::estimate(const ImageView& prev_frame,
                                         const ImageView& cur_frame) const {
    VoObservation obs{};
    if (prev_frame.empty() || cur_frame.empty()) {
        return obs;
    }
    const int w = std::min(prev_frame.width(), cur_frame.width());
    const int h = std::min(prev_frame.height(), cur_frame.height());
    if (w < 32 || h < 32) {
        return obs;
    }

    const ImageView pv = prev_frame.subview({0, 0, w, h});
    const ImageView cv = cur_frame.subview({0, 0, w, h});
    const Image mask = build_valid_mask(pv);
    const Image prev_g = ensure_gray8_local(pv);
    const Image cur_g = ensure_gray8_local(cv);

    double mean_p = 0.0, mean_c = 0.0;
    const double std_p = masked_gray_std(prev_g.view(), mask.view(), &mean_p);
    const double std_c = masked_gray_std(cur_g.view(), mask.view(), &mean_c);
    const double min_std = std::min(std_p, std_c);
    const double lap_p = median_laplacian_abs(prev_g.view(), mask.view());
    const double lap_c = median_laplacian_abs(cur_g.view(), mask.view());
    // 兼顾稀疏纹理场景（例如雪地上的离散树影）：中位拉普拉斯可能偏低，结合标准差平滑评估。
    const double lap_score = std::clamp(
        (std::min(lap_p, lap_c) - cfg_.low_tex_laplacian) /
            std::max(1e-3, cfg_.high_tex_laplacian - cfg_.low_tex_laplacian),
        0.0, 1.0);
    const double std_score = std::clamp((min_std - 3.5) / 18.0, 0.0, 1.0);
    obs.texture_score = (min_std < 3.5) ? 0.0 : std::clamp(0.55 * std_score + 0.45 * lap_score, 0.0, 1.0);

    // 纯白雪地 / 近常数画面直接把 w_vo 置 0，交给运动学预测。
    if (obs.texture_score <= 0.02) {
        obs.w_vo = 0.0;
        obs.valid = false;
        return obs;
    }

    // 用均值填充掩膜外像素后执行 Hann 窗相位相关，避免 HUD/中心角色引入虚假零位移峰。
    Image mp(w, h, PixelFormat::Gray8, static_cast<std::uint8_t>(std::clamp(mean_p, 0.0, 255.0)));
    Image mc(w, h, PixelFormat::Gray8, static_cast<std::uint8_t>(std::clamp(mean_c, 0.0, 255.0)));
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* mr = mask.row(y);
        const std::uint8_t* pr = prev_g.row(y);
        const std::uint8_t* cr = cur_g.row(y);
        std::uint8_t* dpr = mp.row(y);
        std::uint8_t* dcr = mc.row(y);
        for (int x = 0; x < w; ++x) {
            if (mr[x] != 0) {
                dpr[x] = pr[x];
                dcr[x] = cr[x];
            }
        }
    }

    const auto pc = phase_correlate(mp.view(), mc.view());
    obs.response = pc.valid ? pc.response : 0.0;
    const int init_dx = pc.valid ? static_cast<int>(std::lround(pc.dx)) : 0;
    const int init_dy = pc.valid ? static_cast<int>(std::lround(pc.dy)) : 0;

    // 多 patch 块匹配 + 确定性 RANSAC 2D 刚体拟合。
    const int cols = std::max(2, cfg_.grid_cols);
    const int rows = std::max(2, cfg_.grid_rows);
    const int prad = std::clamp(cfg_.patch_radius, 4, std::min(w, h) / 6);
    const int srad = std::clamp(cfg_.search_radius, 2, std::min(w, h) / 4);
    const int mx = std::max(prad + 1, static_cast<int>(std::lround(w * cfg_.hud_margin_x_ratio)));
    const int my = std::max(prad + 1, static_cast<int>(std::lround(h * cfg_.hud_margin_y_ratio)));

    std::vector<std::pair<Vec2d, Vec2d>> matches;
    int tried = 0;
    for (int r = 0; r < rows; ++r) {
        const int py = my + static_cast<int>(std::lround(
                                (r + 0.5) * static_cast<double>(std::max(1, h - 2 * my)) / rows));
        for (int c = 0; c < cols; ++c) {
            const int px = mx + static_cast<int>(std::lround(
                                    (c + 0.5) * static_cast<double>(std::max(1, w - 2 * mx)) / cols));
            if (px < prad || py < prad || px + prad >= w || py + prad >= h) {
                continue;
            }
            if (mask.row(py)[px] == 0) {
                continue;
            }
            const Rect pr{px - prad, py - prad, 2 * prad + 1, 2 * prad + 1};
            if (patch_gray_std(prev_g.view(), pr) < 5.0) {
                continue;
            }
            ++tried;
            int best_qx = px + init_dx;
            int best_qy = py + init_dy;
            double best_s = -1.0;
            for (int oy = -srad; oy <= srad; oy += 2) {
                for (int ox = -srad; ox <= srad; ox += 2) {
                    const double s = patch_zncc(prev_g.view(), cur_g.view(),
                                                px, py, px + init_dx + ox, py + init_dy + oy, prad);
                    if (s > best_s) {
                        best_s = s;
                        best_qx = px + init_dx + ox;
                        best_qy = py + init_dy + oy;
                    }
                }
            }
            int fx = best_qx;
            int fy = best_qy;
            for (int oy = -1; oy <= 1; ++oy) {
                for (int ox = -1; ox <= 1; ++ox) {
                    if (ox == 0 && oy == 0) continue;
                    const double s = patch_zncc(prev_g.view(), cur_g.view(),
                                                px, py, best_qx + ox, best_qy + oy, prad);
                    if (s > best_s) {
                        best_s = s;
                        fx = best_qx + ox;
                        fy = best_qy + oy;
                    }
                }
            }
            if (best_s >= 0.55) {
                matches.push_back({Vec2d{static_cast<double>(px), static_cast<double>(py)},
                                   Vec2d{static_cast<double>(fx), static_cast<double>(fy)}});
            }
        }
    }

    obs.total_patches = tried;
    const Vec2d center{w * 0.5, h * 0.5};

    if (matches.size() >= 2u) {
        std::vector<std::size_t> best_inliers;
        const std::size_t m = matches.size();
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i + 1; j < m; ++j) {
                const double base_len = std::hypot(matches[j].first.x - matches[i].first.x,
                                                   matches[j].first.y - matches[i].first.y);
                if (base_len < 12.0) {
                    continue;
                }
                const Rigid2D hyp = fit_rigid_2d(matches, {i, j}, center);
                std::vector<std::size_t> inl;
                for (std::size_t k = 0; k < m; ++k) {
                    const double rx = hyp.cos_t * (matches[k].first.x - center.x) -
                                      hyp.sin_t * (matches[k].first.y - center.y) + center.x + hyp.tx;
                    const double ry = hyp.sin_t * (matches[k].first.x - center.x) +
                                      hyp.cos_t * (matches[k].first.y - center.y) + center.y + hyp.ty;
                    if (std::hypot(rx - matches[k].second.x, ry - matches[k].second.y) <= 2.2) {
                        inl.push_back(k);
                    }
                }
                if (inl.size() > best_inliers.size()) {
                    best_inliers = std::move(inl);
                }
            }
        }
        if (best_inliers.size() >= 2u) {
            const Rigid2D refined = fit_rigid_2d(matches, best_inliers, center);
            obs.dx_px = refined.tx;
            obs.dy_px = refined.ty;
            obs.d_yaw_deg = refined.d_yaw_deg;
            obs.inliers = static_cast<int>(best_inliers.size());
            obs.inlier_ratio = static_cast<double>(best_inliers.size()) /
                               static_cast<double>(std::max(1, tried));
            const double resp_conf = std::clamp(obs.response * 2.5, 0.0, 1.0);
            const double match_conf = std::clamp(0.65 * obs.inlier_ratio + 0.35 * resp_conf, 0.0, 1.0);
            obs.w_vo = std::clamp(cfg_.max_weight * obs.texture_score * match_conf,
                                  0.0, cfg_.max_weight);
            obs.valid = obs.w_vo > 0.01;
            return obs;
        }
    }

    // 块匹配不足时回退 Hann 相位相关。
    if (pc.valid && pc.response >= 0.06) {
        obs.dx_px = pc.dx;
        obs.dy_px = pc.dy;
        obs.d_yaw_deg = 0.0;
        obs.inliers = 0;
        obs.inlier_ratio = std::clamp(pc.response * 1.5, 0.0, 0.55);
        const double resp_conf = std::clamp(pc.response * 2.2, 0.0, 1.0);
        obs.w_vo = std::clamp(cfg_.max_weight * 0.70 * obs.texture_score * resp_conf,
                              0.0, cfg_.max_weight);
        obs.valid = obs.w_vo > 0.01;
    }
    return obs;
}

bool StallDetector::update(bool commanding_move, const VoObservation& vo) {
    if (!commanding_move) {
        stuck_count_ = 0;
        return false;
    }
    // 纯白雪地低纹理时 VO 不可信，严禁误判撞墙。
    if (!vo.valid || vo.texture_score < min_texture_for_vo_) {
        return is_stalled();
    }
    const double disp = std::hypot(vo.dx_px, vo.dy_px);
    if (disp < min_motion_px_) {
        ++stuck_count_;
    } else {
        stuck_count_ = 0;
    }
    return is_stalled();
}

void PoseEstimator2D::reset(double x, double y, double yaw_deg,
                            double sigma_xy, double sigma_yaw_deg) {
    pose_.x = x;
    pose_.y = y;
    pose_.yaw_deg = normalize_angle_deg(yaw_deg);
    pose_.sigma_xy = std::max(0.0, sigma_xy);
    pose_.sigma_yaw_deg = std::max(0.0, sigma_yaw_deg);
    pose_.w_vo = 0.0;
}

Pose2D PoseEstimator2D::predict_and_fuse(const MotionCommand& cmd,
                                         const VoObservation* vo,
                                         const CalibrationData& calib) {
    const double dt = std::max(0.0, cmd.dt_s);
    const double dyaw_kin = cmd.camera_dx_px * calib.deg_per_camera_px;
    double w_vo = 0.0;
    if (vo != nullptr && vo->valid && std::isfinite(vo->w_vo)) {
        w_vo = std::clamp(vo->w_vo, 0.0, 0.85);
    }

    // 融合镜头朝向角（画面顺时针旋转对应镜头逆时针转，故取 -d_yaw_deg）。
    const double dyaw_fused = (vo != nullptr && vo->valid && vo->inliers >= 2)
                                  ? ((1.0 - w_vo * 0.5) * dyaw_kin + (w_vo * 0.5) * (-vo->d_yaw_deg))
                                  : dyaw_kin;
    const double mid_yaw_rad = normalize_angle_deg(pose_.yaw_deg + dyaw_fused * 0.5) * kDegToRad;
    pose_.yaw_deg = normalize_angle_deg(pose_.yaw_deg + dyaw_fused);

    double dx_kin = 0.0;
    double dy_kin = 0.0;
    if (cmd.moving && dt > 0.0) {
        const double speed = cmd.sprinting ? calib.v_sprint : calib.v_walk;
        const double mag = std::clamp(cmd.move_magnitude, 0.0, 1.0);
        const double move_rad = (pose_.yaw_deg + cmd.move_rel_deg) * kDegToRad;
        const double dist = speed * mag * dt;
        // 0° 朝北 (-y)，+90° 朝东 (+x)。
        dx_kin = dist * std::sin(move_rad);
        dy_kin = -dist * std::cos(move_rad);
    }

    double dx_fused = dx_kin;
    double dy_fused = dy_kin;
    if (vo != nullptr && vo->valid && w_vo > 0.0) {
        // 画面内容向 (dx_px, dy_px) 平移 => 相机相对地面向 (-dx_px, -dy_px) 移动。
        const double local_x = -vo->dx_px * calib.px_to_tile_vo;
        const double local_y = -vo->dy_px * calib.px_to_tile_vo;
        const double c = std::cos(mid_yaw_rad);
        const double s = std::sin(mid_yaw_rad);
        // R(cam_yaw): 当 cam_yaw=+90°（朝东），屏幕前 (-y) 映射到世界东 (+x)。
        const double dx_vo = c * local_x - s * local_y;
        const double dy_vo = s * local_x + c * local_y;
        dx_fused = (1.0 - w_vo) * dx_kin + w_vo * dx_vo;
        dy_fused = (1.0 - w_vo) * dy_kin + w_vo * dy_vo;
    }

    pose_.x += dx_fused;
    pose_.y += dy_fused;
    pose_.w_vo = w_vo;

    // 低纹理（w_vo 接近 0）时不确定半径 sigma_xy 增长更快，主动促发 M 图闭环纠偏。
    const double step_dist = std::hypot(dx_fused, dy_fused);
    const double vo_trust = std::clamp(w_vo / 0.85, 0.0, 1.0);
    constexpr double kBaseSigmaPerTile = 0.045;
    constexpr double kLowTexExtraPerTile = 0.135;
    pose_.sigma_xy += step_dist * (kBaseSigmaPerTile + (1.0 - vo_trust) * kLowTexExtraPerTile);
    if (cmd.moving) {
        pose_.sigma_xy += dt * (0.01 + 0.03 * (1.0 - vo_trust));
    }
    pose_.sigma_yaw_deg = std::min(90.0, pose_.sigma_yaw_deg + std::abs(dyaw_fused) * (0.08 - 0.04 * vo_trust));
    return pose_;
}

bool PoseEstimator2D::try_soft_anchor(Vec2d anchor_xy,
                                      double min_neighbor_dist_tiles,
                                      double alpha) {
    if (!std::isfinite(min_neighbor_dist_tiles) || min_neighbor_dist_tiles <= 0.0) {
        // 孤立单树（无邻居，+INF）直接放行软锚定；非法 <=0 拒绝。
        if (!std::isinf(min_neighbor_dist_tiles) || min_neighbor_dist_tiles < 0.0) {
            return false;
        }
    }
    if (!(pose_.sigma_xy < kSoftAnchorGuardRatio * min_neighbor_dist_tiles)) {
        return false;
    }
    const double a = std::clamp(alpha, 0.0, 1.0);
    pose_.x += a * (anchor_xy.x - pose_.x);
    pose_.y += a * (anchor_xy.y - pose_.y);
    pose_.sigma_xy = std::max(0.12, pose_.sigma_xy * (1.0 - 0.5 * a));
    return true;
}

void PoseEstimator2D::apply_map_anchor(double x, double y, double yaw_deg,
                                       double sigma_xy, double sigma_yaw_deg) {
    pose_.x = x;
    pose_.y = y;
    pose_.yaw_deg = normalize_angle_deg(yaw_deg);
    pose_.sigma_xy = std::max(0.0, sigma_xy);
    pose_.sigma_yaw_deg = std::max(0.0, sigma_yaw_deg);
}

ReprobePolicy::ReprobePolicy(int targets_per_reprobe,
                             double sigma_reprobe_thresh,
                             int jump_fail_thresh)
    : targets_per_reprobe_(std::clamp(targets_per_reprobe,
                                      kMinTargetsPerReprobe,
                                      kMaxTargetsPerReprobe)),
      sigma_reprobe_thresh_(std::max(0.2, sigma_reprobe_thresh)),
      jump_fail_thresh_(std::max(1, jump_fail_thresh)) {}

ReprobeReason ReprobePolicy::evaluate(const ReprobeSignals& s) const {
    if (s.stalled) {
        return ReprobeReason::Stalled;
    }
    if (s.consecutive_jump_fails >= jump_fail_thresh_) {
        return ReprobeReason::JumpFailures;
    }
    if (s.target_missing) {
        return ReprobeReason::TargetMissing;
    }
    if (s.sigma_xy >= sigma_reprobe_thresh_) {
        return ReprobeReason::SigmaExceeded;
    }
    if (s.targets_since_reprobe >= targets_per_reprobe_) {
        return ReprobeReason::TargetInterval;
    }
    return ReprobeReason::None;
}

std::vector<MapSwipeCmd> plan_directed_map_swipes(Vec2d predicted_tile_xy,
                                                  const IslandMeta& meta,
                                                  int view_w_px,
                                                  int view_h_px,
                                                  double safe_margin_ratio) {
    std::vector<MapSwipeCmd> swipes;
    if (view_w_px <= 0 || view_h_px <= 0) {
        return swipes;
    }
    const double pano_w = (meta.pano_w > 0)
                              ? static_cast<double>(meta.pano_w)
                              : (static_cast<double>(meta.grid_w) * meta.tile_size_px);
    const double pano_h = (meta.pano_h > 0)
                              ? static_cast<double>(meta.pano_h)
                              : (static_cast<double>(meta.grid_h) * meta.tile_size_px);
    if (pano_w <= 1.0 || pano_h <= 1.0) {
        return swipes;
    }

    const Vec2d pred_px = meta.tile_to_px(predicted_tile_xy.x, predicted_tile_xy.y);
    const double dx_world = pred_px.x - pano_w * 0.5;
    const double dy_world = pred_px.y - pano_h * 0.5;

    const double safe_half_w = view_w_px * std::clamp(safe_margin_ratio, 0.15, 0.48);
    const double safe_half_h = view_h_px * std::clamp(safe_margin_ratio, 0.15, 0.48);
    if (std::abs(dx_world) <= safe_half_w && std::abs(dy_world) <= safe_half_h) {
        return swipes; // 0 次拖拽：已在默认中心格 (1,1) 安全视野内
    }

    const double max_drag_x = view_w_px * 0.56;
    const double max_drag_y = view_h_px * 0.56;
    const double steps_needed = std::max(std::abs(dx_world) / std::max(1.0, max_drag_x),
                                         std::abs(dy_world) / std::max(1.0, max_drag_y));
    const int n = (steps_needed <= 1.05) ? 1 : 2;
    const double step_wx = dx_world / static_cast<double>(n);
    const double step_wy = dy_world / static_cast<double>(n);
    const double cx = view_w_px * 0.5;
    const double cy = view_h_px * 0.5;

    for (int i = 0; i < n; ++i) {
        // 地图内容向东 (+x) 偏移 => 手指需向左 (-x) 拖动。
        const double fx = std::clamp(cx + step_wx * 0.5, view_w_px * 0.14, view_w_px * 0.86);
        const double fy = std::clamp(cy + step_wy * 0.5, view_h_px * 0.16, view_h_px * 0.84);
        const double tx = std::clamp(cx - step_wx * 0.5, view_w_px * 0.14, view_w_px * 0.86);
        const double ty = std::clamp(cy - step_wy * 0.5, view_h_px * 0.16, view_h_px * 0.84);
        swipes.push_back({{static_cast<int>(std::lround(fx)), static_cast<int>(std::lround(fy))},
                          {static_cast<int>(std::lround(tx)), static_cast<int>(std::lround(ty))},
                          280});
    }
    return swipes;
}

std::vector<MapSwipeCmd> plan_spiral_map_swipes(int max_rings,
                                                int view_w_px,
                                                int view_h_px,
                                                double step_ratio) {
    std::vector<MapSwipeCmd> out;
    const int rings = std::clamp(max_rings, 1, 3);
    const double r = std::clamp(step_ratio, 0.25, 0.70);
    const int sx = static_cast<int>(std::lround(view_w_px * r * 0.5));
    const int sy = static_cast<int>(std::lround(view_h_px * r * 0.5));
    const int cx = view_w_px / 2;
    const int cy = view_h_px / 2;

    // 相对步进方向（右、下、左、上），手指反向拖动。
    static constexpr int kDirX[4] = {1, 0, -1, 0};
    static constexpr int kDirY[4] = {0, 1, 0, -1};
    int dir = 0;
    const int total_steps = (2 * rings + 1) * (2 * rings + 1) - 1;
    int leg_len = 1;
    while (static_cast<int>(out.size()) < total_steps) {
        for (int rep = 0; rep < 2 && static_cast<int>(out.size()) < total_steps; ++rep) {
            for (int k = 0; k < leg_len && static_cast<int>(out.size()) < total_steps; ++k) {
                const int dx = kDirX[dir] * sx;
                const int dy = kDirY[dir] * sy;
                out.push_back({{cx + dx, cy + dy}, {cx - dx, cy - dy}, 260});
            }
            dir = (dir + 1) % 4;
        }
        ++leg_len;
    }
    return out;
}

void ema_update_calibration(CalibrationData& calib,
                            double expected_dist_tiles,
                            double measured_dist_tiles,
                            double expected_dyaw_deg,
                            double measured_dyaw_deg,
                            double alpha,
                            bool sprinting) {
    const double a = std::clamp(alpha, 0.02, 0.60);
    if (std::isfinite(expected_dist_tiles) && std::isfinite(measured_dist_tiles) &&
        expected_dist_tiles >= 0.5 && measured_dist_tiles >= 0.2) {
        const double ratio = std::clamp(measured_dist_tiles / expected_dist_tiles, 0.65, 1.45);
        double& v_ref = sprinting ? calib.v_sprint : calib.v_walk;
        const double updated = v_ref * (1.0 - a) + (v_ref * ratio) * a;
        v_ref = std::clamp(updated, 0.5, 18.0);
    }
    if (std::isfinite(expected_dyaw_deg) && std::isfinite(measured_dyaw_deg) &&
        std::abs(expected_dyaw_deg) >= 8.0 && (expected_dyaw_deg * measured_dyaw_deg) > 0.0) {
        const double ratio = std::clamp(std::abs(measured_dyaw_deg) / std::abs(expected_dyaw_deg),
                                        0.65, 1.45);
        const double updated = calib.deg_per_camera_px * (1.0 - a) +
                               (calib.deg_per_camera_px * ratio) * a;
        calib.deg_per_camera_px = std::clamp(updated, 0.04, 1.50);
    }
}

} // namespace petit::nav
