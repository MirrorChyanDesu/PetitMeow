#include "petit/nav/pose_estimator.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "player_locator_detail.hpp"

namespace petit::nav {

namespace {

using namespace pl_detail;
// 在浮动名字框正下方局部窗检索 Tier 1 大橙三角 / Tier 2 微型亮橙点(6..34px) / Tier 3 3D 小人兜底。
PlayerArrowHit search_below_name_label(const HsvLabCache& c,
                                       const Rect& box,
                                       double scale,
                                       double arrow_foot_offset_px,
                                       bool* out_has_char_blob) {
    const double ncx = box.x + box.w * 0.5;
    const double ncy = box.y + box.h * 0.5;
    const double ref_h = std::max(14.0 * scale, static_cast<double>(box.h));
    const double exp_oy = ncy + 1.74 * ref_h;
    const double rx_half = std::max({24.0 * scale, ref_h * 1.15, box.w * 0.65});
    const Rect sroi = Rect{
        static_cast<int>(std::floor(ncx - rx_half)),
        static_cast<int>(std::floor(ncy + std::max(12.0 * scale, ref_h * 0.48))),
        static_cast<int>(std::ceil(2.0 * rx_half)),
        static_cast<int>(std::ceil(std::max(68.0 * scale, ref_h * 2.85) - std::max(12.0 * scale, ref_h * 0.48))),
    }.clamped(c.w, c.h);

    PlayerArrowHit fb{};
    fb.tier = PlayerLocateTier::NameOnly;
    fb.yaw_known = false;
    fb.foot_px = {std::clamp(ncx, 0.0, static_cast<double>(c.w - 1)),
                  std::clamp(exp_oy, 0.0, static_cast<double>(c.h - 1))};
    fb.centroid_px = fb.foot_px;
    fb.bbox_px = box;
    fb.confidence = 0.40;
    if (out_has_char_blob) *out_has_char_blob = false;
    if (sroi.w < 6 || sroi.h < 6) return fb;

    // 1. 检测 3D 小人前景块（与外环局部地面 LAB 中位数做色差）。
    const Rect bg_r = Rect{sroi.x - 14, sroi.y - 4, sroi.w + 28, sroi.h + 14}.clamped(c.w, c.h);
    std::vector<std::uint8_t> bg_l, bg_a, bg_b;
    bg_l.reserve(static_cast<std::size_t>(bg_r.w * bg_r.h));
    bg_a.reserve(bg_l.capacity());
    bg_b.reserve(bg_l.capacity());
    for (int y = bg_r.y; y < bg_r.bottom(); ++y) {
        for (int x = bg_r.x; x < bg_r.right(); ++x) {
            if (x >= sroi.x && x < sroi.right() && y >= sroi.y && y < sroi.bottom()) continue;
            const std::size_t idx = c.at(x, y);
            bg_l.push_back(c.l_u8[idx]);
            bg_a.push_back(c.a_u8[idx]);
            bg_b.push_back(c.b_u8[idx]);
        }
    }
    if (bg_l.empty()) {
        for (int y = sroi.y; y < sroi.bottom(); ++y) {
            for (int x = sroi.x; x < sroi.right(); ++x) {
                const std::size_t idx = c.at(x, y);
                bg_l.push_back(c.l_u8[idx]);
                bg_a.push_back(c.a_u8[idx]);
                bg_b.push_back(c.b_u8[idx]);
            }
        }
    }
    const double med_bl = median_u8(bg_l);
    const double med_ba = median_u8(bg_a);
    const double med_bb = median_u8(bg_b);

    Image char_mask(sroi.w, sroi.h, PixelFormat::Gray8, 0);
    for (int y = 0; y < sroi.h; ++y) {
        std::uint8_t* cr = char_mask.row(y);
        for (int x = 0; x < sroi.w; ++x) {
            const std::size_t idx = c.at(sroi.x + x, sroi.y + y);
            const double dl = static_cast<double>(c.l_u8[idx]) - med_bl;
            const double da = static_cast<double>(c.a_u8[idx]) - med_ba;
            const double db = static_cast<double>(c.b_u8[idx]) - med_bb;
            const double de = std::sqrt(dl * dl + da * da + db * db);
            if (de >= 22.0 || (c.s_u8[idx] >= 48 && c.l_u8[idx] <= 215) || c.l_u8[idx] <= 155) {
                cr[x] = 255;
            }
        }
    }
    std::optional<Vec2d> char_xy;
    double char_foot_y = 0.0;
    const int char_area_min = std::max(32, static_cast<int>(std::lround(40.0 * scale * scale)));
    const int char_area_max = static_cast<int>(0.88 * static_cast<double>(sroi.w * sroi.h));
    double best_ch_dist = 1e18;
    for (const auto& st : connected_components(char_mask.view())) {
        if (st.area < char_area_min || st.area > char_area_max) continue;
        const double gx = sroi.x + st.x + st.w * 0.5;
        const double gy = sroi.y + st.y + st.h * 0.5;
        const double d = std::hypot(gx - ncx, gy - (ncy + 1.48 * ref_h));
        if (d < best_ch_dist) {
            best_ch_dist = d;
            char_xy = {gx, gy};
            char_foot_y = sroi.y + st.y + 0.85 * st.h;
        }
    }
    if (out_has_char_blob) *out_has_char_blob = char_xy.has_value();

    // 2. 检索大橙三角 (area>=35) 或缩远微型亮橙点 (6<=area<35)。
    Image om(sroi.w, sroi.h, PixelFormat::Gray8, 0);
    for (int y = 0; y < sroi.h; ++y) {
        std::uint8_t* orow = om.row(y);
        for (int x = 0; x < sroi.w; ++x) {
            const std::size_t idx = c.at(sroi.x + x, sroi.y + y);
            if (c.h_u8[idx] >= 4 && c.h_u8[idx] <= 24 && c.s_u8[idx] >= 85 && c.v_u8[idx] >= 150 &&
                c.a_u8[idx] >= 134 && c.b_u8[idx] >= 145) {
                orow[x] = 255;
            }
        }
    }
    const int a_lo = std::max(5, static_cast<int>(std::lround(6.0 * scale * scale)));
    const int a_hi = std::max(600, static_cast<int>(std::lround(650.0 * scale * scale)));
    const int big_thr = std::max(32, static_cast<int>(std::lround(35.0 * scale * scale)));

    std::vector<std::uint8_t> vis(static_cast<std::size_t>(sroi.w * sroi.h), 0);
    std::vector<Point> pts;
    double best_sc = -1.0;
    PlayerArrowHit best_o{};

    for (int y = 0; y < sroi.h; ++y) {
        for (int x = 0; x < sroi.w; ++x) {
            const auto sidx = static_cast<std::size_t>(y * sroi.w + x);
            if (om.row(y)[x] == 0 || vis[sidx] != 0) continue;
            vis[sidx] = 1;
            pts.clear();
            pts.push_back({x, y});
            double sx = 0.0, sy = 0.0;
            int min_x = x, max_x = x, min_y = y, max_y = y;
            std::vector<std::uint8_t> av, vv;
            for (std::size_t head = 0; head < pts.size(); ++head) {
                const Point p = pts[head];
                sx += p.x;
                sy += p.y;
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
                const std::size_t gidx = c.at(sroi.x + p.x, sroi.y + p.y);
                av.push_back(c.a_u8[gidx]);
                vv.push_back(c.v_u8[gidx]);
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx8[d];
                    const int ny = p.y + kDy8[d];
                    if (nx < 0 || ny < 0 || nx >= sroi.w || ny >= sroi.h) continue;
                    const auto nidx = static_cast<std::size_t>(ny * sroi.w + nx);
                    if (vis[nidx] == 0 && om.row(ny)[nx] != 0) {
                        vis[nidx] = 1;
                        pts.push_back({nx, ny});
                    }
                }
            }
            const int ka = static_cast<int>(pts.size());
            if (ka < a_lo || ka > a_hi) continue;
            const double ox = sroi.x + sx / static_cast<double>(ka);
            const double oy = sroi.y + sy / static_cast<double>(ka);
            const double ma = median_u8(av);
            const double mv = median_u8(vv);
            const double dist_p = std::hypot(ox - ncx, oy - exp_oy);
            const double sc = (ma - 128.0) * (mv / 255.0) * (1.0 + std::min(2.0, ka / 18.0)) /
                              (1.0 + dist_p / std::max(12.0, ref_h));
            if (sc <= best_sc) continue;
            best_sc = sc;

            PlayerArrowHit cand{};
            cand.centroid_px = {ox, oy};
            cand.apex_px = {ox, oy};
            cand.foot_px = {ox, oy};
            cand.area_px = ka;
            cand.bbox_px = {sroi.x + min_x, sroi.y + min_y, max_x - min_x + 1, max_y - min_y + 1};
            cand.confidence = std::clamp(sc / 40.0, 0.35, 0.95);
            if (ka >= big_thr) {
                std::vector<Point> gpts;
                gpts.reserve(pts.size());
                for (const Point& p : pts) gpts.push_back({sroi.x + p.x, sroi.y + p.y});
                const auto tri = extract_yaw_from_points(gpts, ox, oy);
                if (tri.valid) {
                    const double rad = tri.yaw_deg * kDegToRad;
                    const double foot_off = (arrow_foot_offset_px >= 0.0)
                                                ? arrow_foot_offset_px
                                                : (kFeetBackOffsetRatio * std::sqrt(static_cast<double>(ka)));
                    cand.apex_px = tri.apex;
                    cand.yaw_deg = tri.yaw_deg;
                    cand.foot_px = {ox - std::sin(rad) * foot_off, oy + std::cos(rad) * foot_off};
                    cand.tier = PlayerLocateTier::Arrow;
                    cand.yaw_known = true;
                    best_o = std::move(cand);
                    continue;
                }
            }
            cand.tier = PlayerLocateTier::MicroOrange;
            cand.yaw_known = false;
            if (char_xy.has_value()) {
                const double dxc = ox - char_xy->x;
                const double dyc = oy - char_xy->y;
                if (std::hypot(dxc, dyc) >= 2.0) {
                    cand.yaw_deg = normalize_angle_deg(std::atan2(dxc, -dyc) * kRadToDeg);
                    cand.yaw_known = true;
                }
            }
            best_o = std::move(cand);
        }
    }

    if (best_sc > 0.0) return best_o;

    if (char_xy.has_value() && std::abs(char_xy->x - ncx) <= 1.6 * ref_h &&
        (char_xy->y - ncy) >= 0.45 * ref_h && (char_xy->y - ncy) <= 2.35 * ref_h) {
        fb.foot_px = {char_xy->x, std::min(static_cast<double>(c.h - 1), 0.5 * exp_oy + 0.5 * char_foot_y)};
        fb.centroid_px = fb.foot_px;
        fb.confidence = 0.55;
    } else {
        fb.foot_px = {std::clamp(ncx - (ncx - c.w * 0.5) * 0.035, 0.0, static_cast<double>(c.w - 1)),
                      std::min(static_cast<double>(c.h - 1), exp_oy)};
        fb.centroid_px = fb.foot_px;
    }
    return fb;
}

} // namespace

using namespace pl_detail;

AdaptivePlayerLocateResult locate_player_adaptive(
    const ImageView& map_bgr,
    const NameOcrCallback& name_ocr_cb,
    const FullOcrCallback& full_ocr_cb,
    std::string_view self_player_name,
    std::string_view planet_name,
    double arrow_foot_offset_px,
    std::optional<Vec2d> predicted_px,
    std::optional<bool> apply_ui_mask) {
    AdaptivePlayerLocateResult out{};
    if (map_bgr.empty() || map_bgr.width() < 32 || map_bgr.height() < 32) return out;
    Image owned;
    ImageView view = map_bgr;
    if (map_bgr.channels() != 3) {
        owned = to_bgr24(map_bgr);
        view = owned.view();
    }

    const int w = view.width();
    const int h = view.height();
    const bool is_full = is_full_16_9_frame(w, h, apply_ui_mask);
    const Rect vp = viewport_rect_for_frame(w, h, is_full);
    const double scale = is_full ? (static_cast<double>(h) / 720.0)
                                 : std::max(0.5, static_cast<double>(h) / 398.0);
    const std::string target = clean_name_token(self_player_name);

    // Tier 1: 大橙朝向三角（area >= 35）。
    std::vector<PlayerArrowHit> cands = detect_all_map_player_arrows(view, arrow_foot_offset_px, apply_ui_mask);
    if (name_ocr_cb) {
        for (auto& cand : cands) {
            const Rect nroi = estimate_name_roi(cand.centroid_px.x, cand.centroid_px.y,
                                                std::sqrt(static_cast<double>(std::max(1, cand.area_px))), w, h);
            if (!nroi.empty()) {
                cand.matched_name = clean_name_token(name_ocr_cb(view, nroi), planet_name);
            }
        }
    }

    const HsvLabCache c = HsvLabCache::build(view);
    std::vector<OffscreenArrowHit> offscreens;

    // OCR 联合扫描：边缘离屏箭头 + Tier 2 微型橙点(6<=area<35) + Tier 3 纯名字兜底。
    if (full_ocr_cb) {
        const double ex_lo = is_full ? (92.0 * scale) : (vp.x + 24.0 * scale);
        const double ex_hi = is_full ? (1194.0 * static_cast<double>(w) / 1280.0) : (vp.right() - 24.0 * scale);
        const double ey_lo = is_full ? (90.0 * scale) : (vp.y + 26.0 * scale);
        const double ey_hi = is_full ? (482.0 * scale) : (vp.bottom() - 24.0 * scale);

        for (const auto& oh : full_ocr_cb(view, vp)) {
            if (oh.score > 0.0 && oh.score < 0.50) continue;
            if (oh.box.w < 6 || oh.box.h < 6 || oh.box.w > static_cast<int>(w * 0.35) ||
                oh.box.h > static_cast<int>(h * 0.16)) {
                continue;
            }
            const std::string txt = clean_name_token(oh.text, planet_name);
            if (txt.empty()) continue;
            const Rect box = oh.box.clamped(w, h);
            if (in_fixed_ui_zone(box.x + box.w * 0.5, box.y + box.h * 0.5, w, h, is_full)) continue;
            const auto [ok_badge, b_sc] = is_floating_name_badge(c, box);
            if (!ok_badge) continue;

            const double ocr_sc = (oh.score > 0.0) ? std::clamp(oh.score, 0.0, 1.0) : 0.85;
            if (auto arr = find_edge_arrow_near_box(c, box, vp, scale); arr.has_value()) {
                arr->matched_name = txt;
                const double sim_b = target.empty() ? 0.0 : (0.5 * fuzzy_name_sim(txt, target));
                arr->confidence = std::clamp(0.4 * ocr_sc + 0.3 * b_sc + 0.3 * arr->confidence + sim_b, 0.0, 1.0);
                offscreens.push_back(std::move(*arr));
                continue;
            }

            bool has_char = false;
            PlayerArrowHit sub_hit = search_below_name_label(c, box, scale, arrow_foot_offset_px, &has_char);
            sub_hit.matched_name = txt;
            const double sim_t = target.empty() ? 0.0 : fuzzy_name_sim(txt, target);

            // 贴边纯文字浮动标签（无橙三角/微型橙点）按离屏停靠指示处理，修复 by=81 顶边误当在屏。
            if (sub_hit.tier == PlayerLocateTier::NameOnly) {
                const double edx = (box.x <= ex_lo ? -1.0 : 0.0) + (box.right() >= ex_hi ? 1.0 : 0.0);
                const double edy = (box.y <= ey_lo ? -1.0 : 0.0) + (box.bottom() >= ey_hi ? 1.0 : 0.0);
                if (edx != 0.0 || edy != 0.0) {
                    if ((!target.empty() && sim_t >= 0.70) || (target.empty() && ocr_sc >= 0.75)) {
                        OffscreenArrowHit o{};
                        o.direction = (edx != 0.0 && edy != 0.0)
                                          ? OffscreenDirection::Corner
                                          : (edx > 0.0 ? OffscreenDirection::East
                                                       : (edx < 0.0 ? OffscreenDirection::West
                                                                    : (edy > 0.0 ? OffscreenDirection::South
                                                                                 : OffscreenDirection::North)));
                        o.edge_px = {box.x + box.w * 0.5, box.y + box.h * 0.5};
                        o.dir_xy = unit_vec2(edx, edy);
                        o.confidence = std::clamp(0.42 + (target.empty() ? ocr_sc * 0.45 : sim_t * 0.5), 0.0, 1.0);
                        o.arrow_bbox_px = box;
                        o.name_bbox_px = box;
                        o.matched_name = txt;
                        o.from_ocr = true;
                        offscreens.push_back(std::move(o));
                    }
                    continue;
                }
                if (!has_char && sim_t < 0.80) continue;
            }

            // 与已检出大橙三角重合时合并昵称而非重复计数。
            bool merged = false;
            const double merge_tol = std::max(26.0, 28.0 * scale);
            for (auto& old : cands) {
                if (std::hypot(old.foot_px.x - sub_hit.foot_px.x, old.foot_px.y - sub_hit.foot_px.y) <= merge_tol) {
                    if (old.matched_name.empty() ||
                        (!target.empty() && fuzzy_name_sim(txt, target) > fuzzy_name_sim(old.matched_name, target))) {
                        old.matched_name = txt;
                    }
                    merged = true;
                    break;
                }
            }
            if (!merged) cands.push_back(std::move(sub_hit));
        }
    } else if (cands.empty()) {
        // 无 OCR 回调时的纯视觉 Tier 2 微型橙点（6<=area<35）兜底：要求正上方存在白字暗描边浮动标签以隔离树果点。
        const std::vector<std::uint8_t> roi_mask = build_search_roi_mask(w, h, is_full);
        Image micro_m(w, h, PixelFormat::Gray8, 0);
        for (int y = 0; y < h; ++y) {
            std::uint8_t* mr = micro_m.row(y);
            for (int x = 0; x < w; ++x) {
                const std::size_t idx = c.at(x, y);
                if (roi_mask[idx] == 0) continue;
                if (c.h_u8[idx] >= 6 && c.h_u8[idx] <= 22 && c.s_u8[idx] >= 110 && c.v_u8[idx] >= 170 &&
                    c.a_u8[idx] >= 138 && c.b_u8[idx] >= 160) {
                    mr[x] = 255;
                }
            }
        }
        const int a_lo = std::max(6, static_cast<int>(std::lround(6.0 * scale * scale)));
        const int a_hi = std::max(34, static_cast<int>(std::lround(35.0 * scale * scale)) - 1);
        for (const auto& st : connected_components(micro_m.view())) {
            if (st.area < a_lo || st.area > a_hi) continue;
            const double ox = st.x + st.w * 0.5;
            const double oy = st.y + st.h * 0.5;
            const Rect above = Rect{
                static_cast<int>(std::floor(ox - 32.0 * scale)),
                static_cast<int>(std::floor(oy - 58.0 * scale)),
                static_cast<int>(std::ceil(64.0 * scale)),
                static_cast<int>(std::ceil(36.0 * scale)),
            }.clamped(w, h);
            const auto [has_badge, b_sc] = is_floating_name_badge(c, above);
            if (!has_badge) continue;
            PlayerArrowHit mh{};
            mh.centroid_px = {ox, oy};
            mh.apex_px = {ox, oy};
            mh.foot_px = {ox, oy};
            mh.area_px = st.area;
            mh.bbox_px = {st.x, st.y, st.w, st.h};
            mh.confidence = std::clamp(0.45 + 0.35 * b_sc, 0.45, 0.80);
            mh.tier = PlayerLocateTier::MicroOrange;
            mh.yaw_known = false;
            cands.push_back(std::move(mh));
        }
    }

    for (auto& vis : scan_visual_offscreen_arrows(c, vp, scale, is_full)) {
        bool dup = false;
        for (const auto& r : offscreens) {
            if (rects_close_px(vis.arrow_bbox_px, r.arrow_bbox_px, 28.0 * scale) ||
                rects_close_px(vis.name_bbox_px, r.name_bbox_px, 42.0 * scale)) {
                dup = true;
                break;
            }
        }
        if (!dup) offscreens.push_back(std::move(vis));
    }
    std::sort(offscreens.begin(), offscreens.end(), [](const OffscreenArrowHit& a, const OffscreenArrowHit& b) {
        return a.confidence > b.confidence;
    });

    out.candidates = cands;
    out.offscreen_hits = offscreens;

    if (!cands.empty()) {
        if (!target.empty()) {
            std::optional<std::size_t> best_i;
            double best_sim = 0.0;
            for (std::size_t i = 0; i < cands.size(); ++i) {
                if (cands[i].matched_name.empty()) continue;
                const double sim = fuzzy_name_sim(cands[i].matched_name, target);
                if (sim > best_sim || (std::abs(sim - best_sim) <= 1e-6 && best_i.has_value() &&
                                       cands[i].confidence > cands[*best_i].confidence)) {
                    best_sim = sim;
                    best_i = i;
                }
            }
            if (best_i.has_value() && best_sim >= 0.50) {
                out.found = true;
                out.tier = cands[*best_i].tier;
                out.player = cands[*best_i];
                return out;
            }
            // 在屏均非本机昵称而离屏强命中本机昵称时优先追离屏。
            for (const auto& o : offscreens) {
                if (!o.matched_name.empty() && fuzzy_name_sim(o.matched_name, target) >= 0.80) {
                    out.offscreen = true;
                    out.tier = PlayerLocateTier::Offscreen;
                    return out;
                }
            }
        }

        if (predicted_px.has_value() && cands.size() >= 2u) {
            std::sort(cands.begin(), cands.end(), [&](const PlayerArrowHit& a, const PlayerArrowHit& b) {
                const double da = std::hypot(a.foot_px.x - predicted_px->x, a.foot_px.y - predicted_px->y);
                const double db = std::hypot(b.foot_px.x - predicted_px->x, b.foot_px.y - predicted_px->y);
                return (std::abs(da - db) > 1e-3) ? (da < db) : (a.confidence > b.confidence);
            });
        } else {
            auto tier_rank = [](PlayerLocateTier t) {
                if (t == PlayerLocateTier::Arrow) return 3;
                if (t == PlayerLocateTier::MicroOrange) return 2;
                if (t == PlayerLocateTier::NameOnly) return 1;
                return 0;
            };
            std::sort(cands.begin(), cands.end(), [&](const PlayerArrowHit& a, const PlayerArrowHit& b) {
                const int ra = tier_rank(a.tier);
                const int rb = tier_rank(b.tier);
                return (ra != rb) ? (ra > rb) : (a.confidence > b.confidence);
            });
        }
        out.found = true;
        out.tier = cands.front().tier;
        out.player = cands.front();
        return out;
    }

    if (!offscreens.empty()) {
        out.offscreen = true;
        out.tier = PlayerLocateTier::Offscreen;
    }
    return out;
}

} // namespace petit::nav
