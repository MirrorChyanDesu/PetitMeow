#include "petit/nav/pose_estimator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "player_locator_detail.hpp"

namespace petit::nav {

namespace pl_detail {
// 验证文字框是否具有「白字（S<=55, V>=200）+ 紧邻深色描边（L_u8<=142）」浮动标签特征。
std::pair<bool, double> is_floating_name_badge(const HsvLabCache& c, const Rect& box) {
    const Rect r = Rect{box.x - 3, box.y - 3, box.w + 6, box.h + 6}.clamped(c.w, c.h);
    if (r.w < 6 || r.h < 6) return {false, 0.0};
    Image white(r.w, r.h, PixelFormat::Gray8, 0);
    int w_cnt = 0;
    for (int y = 0; y < r.h; ++y) {
        std::uint8_t* wr = white.row(y);
        for (int x = 0; x < r.w; ++x) {
            const std::size_t idx = c.at(r.x + x, r.y + y);
            if (c.s_u8[idx] <= 55 && c.v_u8[idx] >= 200) {
                wr[x] = 255;
                ++w_cnt;
            }
        }
    }
    const double area = static_cast<double>(r.w * r.h);
    const double w_ratio = static_cast<double>(w_cnt) / std::max(1.0, area);
    if (w_cnt < 6 || w_ratio < 0.012 || w_ratio > 0.68) return {false, 0.0};

    const Image k5 = make_rect_kernel(5, 5);
    const Image dil = dilate_binary(white.view(), k5.view(), 1);
    int ring_cnt = 0, dark_cnt = 0;
    for (int y = 0; y < r.h; ++y) {
        const std::uint8_t* wr = white.row(y);
        const std::uint8_t* dr = dil.row(y);
        for (int x = 0; x < r.w; ++x) {
            if (dr[x] != 0 && wr[x] == 0) {
                ++ring_cnt;
                if (c.l_u8[c.at(r.x + x, r.y + y)] <= 142) ++dark_cnt;
            }
        }
    }
    if (ring_cnt <= 0) return {false, 0.0};
    const double dark_ratio = static_cast<double>(dark_cnt) / static_cast<double>(ring_cnt);
    if (dark_ratio < 0.14) return {false, 0.0};
    return {true, std::min(1.0, dark_ratio * 1.4)};
}

// 在 OCR 名字框紧邻四边窗口检测白色离屏小三角（含 edge_band_y=max(56,0.16*H) 修复 by=81 顶边漏检）。
std::optional<OffscreenArrowHit> find_edge_arrow_near_box(const HsvLabCache& c,
                                                          const Rect& box,
                                                          const Rect& vp,
                                                          double scale) {
    const double bcx = box.x + box.w * 0.5;
    const double bcy = box.y + box.h * 0.5;
    const double edge_band_x = std::max(80.0, static_cast<double>(vp.w) * 0.105);
    const double edge_band_y = std::max(56.0, static_cast<double>(vp.h) * 0.16);
    const int area_lo = std::max(6, static_cast<int>(std::lround(6.0 * scale * scale)));
    const int area_hi = std::max(65, static_cast<int>(std::lround(70.0 * scale * scale)));
    const int max_side = std::max(14, static_cast<int>(std::lround(16.0 * scale)));
    const int pad_h = std::max(14, static_cast<int>(std::lround(20.0 * scale)));
    const int pad_v = std::max(22, static_cast<int>(std::lround(30.0 * scale)));

    struct Probe {
        OffscreenDirection dir;
        Rect roi;
        Vec2d unit;
        bool vert_shape;
    };
    std::vector<Probe> probes;
    if ((vp.right() - box.right()) <= edge_band_x) {
        probes.push_back({OffscreenDirection::East,
                          Rect{box.right() - 1, box.y - 4, pad_h + 7, box.h + 8}.clamped(c.w, c.h),
                          {1.0, 0.0}, true});
    }
    if ((box.x - vp.x) <= edge_band_x) {
        probes.push_back({OffscreenDirection::West,
                          Rect{box.x - pad_h - 6, box.y - 4, pad_h + 7, box.h + 8}.clamped(c.w, c.h),
                          {-1.0, 0.0}, true});
    }
    if ((box.y - vp.y) <= edge_band_y) {
        probes.push_back({OffscreenDirection::North,
                          Rect{box.x - 4, box.y - pad_v, box.w + 8, pad_v + 1}.clamped(c.w, c.h),
                          {0.0, -1.0}, false});
    }
    if ((vp.bottom() - box.bottom()) <= edge_band_y) {
        probes.push_back({OffscreenDirection::South,
                          Rect{box.x - 4, box.bottom() - 1, box.w + 8, pad_v + 1}.clamped(c.w, c.h),
                          {0.0, 1.0}, false});
    }

    const Image k7 = make_rect_kernel(7, 7);
    struct FoundSide {
        double score = 0.0;
        OffscreenDirection dir = OffscreenDirection::None;
        Rect abb{};
        Vec2d unit{};
    };
    std::vector<FoundSide> found;

    for (const auto& pr : probes) {
        if (pr.roi.w < 3 || pr.roi.h < 3) continue;
        Image mw(pr.roi.w, pr.roi.h, PixelFormat::Gray8, 0);
        for (int y = 0; y < pr.roi.h; ++y) {
            std::uint8_t* mr = mw.row(y);
            for (int x = 0; x < pr.roi.w; ++x) {
                const std::size_t idx = c.at(pr.roi.x + x, pr.roi.y + y);
                if (c.s_u8[idx] <= 58 && c.v_u8[idx] >= 198) mr[x] = 255;
            }
        }
        const auto comps = connected_components(mw.view());
        for (const auto& st : comps) {
            if (st.area < area_lo || st.area > area_hi) continue;
            if (std::max(st.w, st.h) > max_side || std::min(st.w, st.h) < 2) continue;
            const double fill = static_cast<double>(st.area) / static_cast<double>(std::max(1, st.w * st.h));
            if (fill < 0.30) continue;
            if (pr.vert_shape && st.w > st.h + 2) continue;
            if (!pr.vert_shape && st.h > st.w + 2) continue;

            const Rect gbox{pr.roi.x + st.x, pr.roi.y + st.y, st.w, st.h};
            const Rect pad_r = Rect{gbox.x - 3, gbox.y - 3, gbox.w + 6, gbox.h + 6}.clamped(c.w, c.h);
            Image sub(pad_r.w, pad_r.h, PixelFormat::Gray8, 0);
            for (int y = 0; y < st.h; ++y) {
                const std::uint8_t* mr = mw.row(st.y + y);
                std::uint8_t* dr = sub.row(gbox.y - pad_r.y + y);
                for (int x = 0; x < st.w; ++x) {
                    if (mr[st.x + x] != 0) dr[gbox.x - pad_r.x + x] = 255;
                }
            }
            const Image dil = dilate_binary(sub.view(), k7.view(), 1);
            int ring_n = 0, dark_n = 0;
            for (int y = 0; y < pad_r.h; ++y) {
                const std::uint8_t* sr = sub.row(y);
                const std::uint8_t* dr = dil.row(y);
                for (int x = 0; x < pad_r.w; ++x) {
                    if (dr[x] != 0 && sr[x] == 0) {
                        ++ring_n;
                        if (c.l_u8[c.at(pad_r.x + x, pad_r.y + y)] <= 145) ++dark_n;
                    }
                }
            }
            const double dark_r = (ring_n > 0) ? (static_cast<double>(dark_n) / static_cast<double>(ring_n)) : 0.0;
            if (dark_r < 0.26) continue;

            const double acx = gbox.x + gbox.w * 0.5;
            const double acy = gbox.y + gbox.h * 0.5;
            if ((acx - bcx) * pr.unit.x + (acy - bcy) * pr.unit.y < 0.0) continue;
            const double sc = dark_r * (0.6 + 0.4 * fill) * std::min(1.5, static_cast<double>(st.area) / 16.0);
            found.push_back({sc, pr.dir, gbox, pr.unit});
        }
    }

    if (found.empty()) return std::nullopt;
    std::sort(found.begin(), found.end(), [](const FoundSide& a, const FoundSide& b) { return a.score > b.score; });

    bool seen_h = false, seen_v = false;
    double sum_dx = 0.0, sum_dy = 0.0;
    for (const auto& f : found) {
        if (std::abs(f.unit.x) > 0.5 && !seen_h) {
            seen_h = true;
            sum_dx += f.unit.x;
        }
        if (std::abs(f.unit.y) > 0.5 && !seen_v) {
            seen_v = true;
            sum_dy += f.unit.y;
        }
    }

    OffscreenArrowHit hit{};
    hit.arrow_bbox_px = found.front().abb;
    hit.name_bbox_px = box;
    hit.edge_px = {found.front().abb.x + found.front().abb.w * 0.5,
                   found.front().abb.y + found.front().abb.h * 0.5};
    hit.confidence = std::clamp(found.front().score, 0.0, 1.0);
    hit.from_ocr = true;
    if (seen_h && seen_v) {
        hit.direction = OffscreenDirection::Corner;
        hit.dir_xy = unit_vec2(sum_dx, sum_dy);
    } else {
        hit.direction = found.front().dir;
        hit.dir_xy = found.front().unit;
    }
    return hit;
}

// 纯视觉无 OCR 四边离屏小箭头扫描（覆盖全画幅顶边 y≈69..94 与四边离屏停靠带）。
std::vector<OffscreenArrowHit> scan_visual_offscreen_arrows(const HsvLabCache& c,
                                                            const Rect& vp,
                                                            double scale,
                                                            bool is_full) {
    const int band_x = is_full
                           ? std::max(144, static_cast<int>(std::lround(vp.w * 0.13)))
                           : std::max(92, static_cast<int>(std::lround(vp.w * 0.095)));
    const int band_y_north = is_full
                                 ? std::max(28, static_cast<int>(std::lround(90.0 * scale)))
                                 : std::max(14, static_cast<int>(std::lround(14.0 * scale)));
    const int band_y_south = is_full
                                 ? std::max(48, static_cast<int>(std::lround(112.0 * scale)))
                                 : std::max(14, static_cast<int>(std::lround(14.0 * scale)));
    const int area_lo = std::max(10, static_cast<int>(std::lround(10.0 * scale * scale)));
    const int area_hi = std::max(60, static_cast<int>(std::lround(62.0 * scale * scale)));
    const int max_side = std::max(12, static_cast<int>(std::lround(13.0 * scale)));
    const int text_w = std::max(46, static_cast<int>(std::lround(56.0 * scale)));
    const int text_h = std::max(16, static_cast<int>(std::lround(20.0 * scale)));

    Image mw(c.w, c.h, PixelFormat::Gray8, 0);
    for (int y = vp.y; y < vp.bottom(); ++y) {
        std::uint8_t* mr = mw.row(y);
        for (int x = vp.x; x < vp.right(); ++x) {
            const std::size_t idx = c.at(x, y);
            if (c.s_u8[idx] <= 50 && c.v_u8[idx] >= 210) mr[x] = 255;
        }
    }

    const Image k3 = make_rect_kernel(3, 3);
    const Image k5 = make_rect_kernel(5, 5);
    const Image k7 = make_rect_kernel(7, 7);
    const auto comps = connected_components(mw.view());
    std::vector<OffscreenArrowHit> out;

    for (const auto& st : comps) {
        if (st.area < area_lo || st.area > area_hi) continue;
        if (std::min(st.w, st.h) < 3 || std::max(st.w, st.h) > max_side) continue;
        if (st.x < vp.x || st.y < vp.y || (st.x + st.w) > vp.right() || (st.y + st.h) > vp.bottom()) continue;
        const double acx = st.x + st.w * 0.5;
        const double acy = st.y + st.h * 0.5;
        if (in_fixed_ui_zone(acx, acy, c.w, c.h, is_full)) continue;
        const double fill = static_cast<double>(st.area) / static_cast<double>(std::max(1, st.w * st.h));
        if (fill < 0.45 || fill > 0.85) continue;

        struct SideCand {
            OffscreenDirection dir;
            Vec2d unit;
            Rect inner;
            Rect outer;
            bool has_outer;
        };
        std::vector<SideCand> scands;
        if ((vp.right() - (st.x + st.w)) <= band_x && st.h >= st.w + 1) {
            Rect inner = Rect{std::max(vp.x, st.x - text_w), std::max(vp.y, st.y - 10),
                              std::max(1, st.x - 2 - std::max(vp.x, st.x - text_w)),
                              std::min(vp.bottom(), st.y + st.h + 10) - std::max(vp.y, st.y - 10)};
            Rect outer = Rect{st.x + st.w + 3, std::max(vp.y, st.y - 4),
                              std::min(vp.right(), st.x + st.w + 18) - (st.x + st.w + 3),
                              std::min(vp.bottom(), st.y + st.h + 4) - std::max(vp.y, st.y - 4)};
            scands.push_back({OffscreenDirection::East, {1.0, 0.0}, inner.clamped(c.w, c.h), outer.clamped(c.w, c.h), true});
        } else if ((st.x - vp.x) <= band_x && st.h >= st.w + 1) {
            const int ix0 = std::min(vp.right() - 1, st.x + st.w + 2);
            Rect inner = Rect{ix0, std::max(vp.y, st.y - 10),
                              std::min(vp.right(), st.x + st.w + text_w) - ix0,
                              std::min(vp.bottom(), st.y + st.h + 10) - std::max(vp.y, st.y - 10)};
            const int ox0 = std::max(vp.x, st.x - 18);
            Rect outer = Rect{ox0, std::max(vp.y, st.y - 4), (st.x - 3) - ox0,
                              std::min(vp.bottom(), st.y + st.h + 4) - std::max(vp.y, st.y - 4)};
            scands.push_back({OffscreenDirection::West, {-1.0, 0.0}, inner.clamped(c.w, c.h), outer.clamped(c.w, c.h), true});
        }
        if ((st.y - vp.y) <= band_y_north && st.w >= st.h + 1) {
            const int iy0 = std::min(vp.bottom() - 1, st.y + st.h + 6);
            Rect inner = Rect{std::max(vp.x, st.x - 24), iy0,
                              std::min(vp.right(), st.x + st.w + 24) - std::max(vp.x, st.x - 24),
                              std::min(vp.bottom(), st.y + st.h + text_h + 18) - iy0};
            const bool has_o = (st.y - vp.y) >= 4;
            const int oy0 = std::max(vp.y, st.y - 10);
            Rect outer = has_o ? Rect{std::max(vp.x, st.x - 10), oy0,
                                      std::min(vp.right(), st.x + st.w + 10) - std::max(vp.x, st.x - 10),
                                      (st.y - 2) - oy0}.clamped(c.w, c.h)
                               : Rect{};
            scands.push_back({OffscreenDirection::North, {0.0, -1.0}, inner.clamped(c.w, c.h), outer, has_o});
        } else if ((vp.bottom() - (st.y + st.h)) <= band_y_south && st.w >= st.h + 1) {
            const int iy0 = std::max(vp.y, st.y - text_h - 18);
            Rect inner = Rect{std::max(vp.x, st.x - 24), iy0,
                              std::min(vp.right(), st.x + st.w + 24) - std::max(vp.x, st.x - 24),
                              std::max(vp.y + 1, st.y - 6) - iy0};
            const bool has_o = (vp.bottom() - (st.y + st.h)) >= 4;
            Rect outer = has_o ? Rect{std::max(vp.x, st.x - 10), st.y + st.h + 2,
                                      std::min(vp.right(), st.x + st.w + 10) - std::max(vp.x, st.x - 10),
                                      std::min(vp.bottom(), st.y + st.h + 10) - (st.y + st.h + 2)}.clamped(c.w, c.h)
                               : Rect{};
            scands.push_back({OffscreenDirection::South, {0.0, 1.0}, inner.clamped(c.w, c.h), outer, has_o});
        }
        if (scands.empty()) continue;

        // 核验白色小三角周圈暗描边占比 >= 0.62。
        const Rect pad_r = Rect{st.x - 3, st.y - 3, st.w + 6, st.h + 6}.clamped(c.w, c.h);
        Image c_sub(pad_r.w, pad_r.h, PixelFormat::Gray8, 0);
        for (int y = 0; y < st.h; ++y) {
            const std::uint8_t* mr = mw.row(st.y + y);
            std::uint8_t* dr = c_sub.row(st.y - pad_r.y + y);
            for (int x = 0; x < st.w; ++x) {
                if (mr[st.x + x] != 0) dr[st.x - pad_r.x + x] = 255;
            }
        }
        const Image dil = dilate_binary(c_sub.view(), k7.view(), 1);
        int ring_n = 0, dark_n = 0;
        for (int y = 0; y < pad_r.h; ++y) {
            const std::uint8_t* sr = c_sub.row(y);
            const std::uint8_t* dr = dil.row(y);
            for (int x = 0; x < pad_r.w; ++x) {
                if (dr[x] != 0 && sr[x] == 0) {
                    ++ring_n;
                    if (c.l_u8[c.at(pad_r.x + x, pad_r.y + y)] <= 145) ++dark_n;
                }
            }
        }
        const double dark_r = (ring_n > 0) ? (static_cast<double>(dark_n) / static_cast<double>(ring_n)) : 0.0;
        if (dark_r < 0.62) continue;

        for (const auto& sc : scands) {
            if (sc.inner.w < 12 || sc.inner.h < 10) continue;
            if (sc.has_outer && sc.outer.w >= 4 && sc.outer.h >= 4) {
                Image od(sc.outer.w, sc.outer.h, PixelFormat::Gray8, 0);
                for (int y = 0; y < sc.outer.h; ++y) {
                    std::uint8_t* odr = od.row(y);
                    for (int x = 0; x < sc.outer.w; ++x) {
                        if (c.l_u8[c.at(sc.outer.x + x, sc.outer.y + y)] <= 145) odr[x] = 255;
                    }
                }
                const Image od_dil = dilate_binary(od.view(), k3.view(), 1);
                int out_bad = 0;
                for (int y = 0; y < sc.outer.h; ++y) {
                    const std::uint8_t* mr = mw.row(sc.outer.y + y);
                    const std::uint8_t* odr = od_dil.row(y);
                    for (int x = 0; x < sc.outer.w; ++x) {
                        if (mr[sc.outer.x + x] != 0 && odr[x] != 0) ++out_bad;
                    }
                }
                if (static_cast<double>(out_bad) / static_cast<double>(sc.outer.w * sc.outer.h) > 0.25) continue;
            }

            // 核验内侧紧邻存在带深色描边的白字名字笔画，屏蔽纯白雪地误报。
            Image in_dark(sc.inner.w, sc.inner.h, PixelFormat::Gray8, 0);
            for (int y = 0; y < sc.inner.h; ++y) {
                std::uint8_t* idr = in_dark.row(y);
                for (int x = 0; x < sc.inner.w; ++x) {
                    if (c.l_u8[c.at(sc.inner.x + x, sc.inner.y + y)] <= 145) idr[x] = 255;
                }
            }
            const Image in_dark_near = dilate_binary(in_dark.view(), k5.view(), 1);
            Image iw(sc.inner.w, sc.inner.h, PixelFormat::Gray8, 0);
            int iw_cnt = 0;
            int min_wx = sc.inner.w, max_wx = -1, min_wy = sc.inner.h, max_wy = -1;
            for (int y = 0; y < sc.inner.h; ++y) {
                const std::uint8_t* dnr = in_dark_near.row(y);
                std::uint8_t* iwr = iw.row(y);
                for (int x = 0; x < sc.inner.w; ++x) {
                    const std::size_t idx = c.at(sc.inner.x + x, sc.inner.y + y);
                    if (dnr[x] != 0 && c.s_u8[idx] <= 55 && c.v_u8[idx] >= 200) {
                        iwr[x] = 255;
                        ++iw_cnt;
                        min_wx = std::min(min_wx, x);
                        max_wx = std::max(max_wx, x);
                        min_wy = std::min(min_wy, y);
                        max_wy = std::max(max_wy, y);
                    }
                }
            }
            const double iw_ratio = static_cast<double>(iw_cnt) / static_cast<double>(std::max(1, sc.inner.w * sc.inner.h));
            if (iw_cnt < 14 || iw_ratio > 0.48) continue;

            const Image i_dil = dilate_binary(iw.view(), k5.view(), 1);
            int ir_n = 0, id_n = 0;
            for (int y = 0; y < sc.inner.h; ++y) {
                const std::uint8_t* iwr = iw.row(y);
                const std::uint8_t* idr = i_dil.row(y);
                for (int x = 0; x < sc.inner.w; ++x) {
                    if (idr[x] != 0 && iwr[x] == 0) {
                        ++ir_n;
                        if (c.l_u8[c.at(sc.inner.x + x, sc.inner.y + y)] <= 145) ++id_n;
                    }
                }
            }
            const double i_dark = (ir_n > 0) ? (static_cast<double>(id_n) / static_cast<double>(ir_n)) : 0.0;
            if (i_dark < 0.36) continue;

            OffscreenArrowHit hit{};
            hit.direction = sc.dir;
            hit.edge_px = {acx, acy};
            hit.dir_xy = sc.unit;
            hit.confidence = std::clamp(dark_r * 0.6 + i_dark * 0.4, 0.0, 1.0);
            hit.arrow_bbox_px = {st.x, st.y, st.w, st.h};
            hit.name_bbox_px = {sc.inner.x + min_wx, sc.inner.y + min_wy, max_wx - min_wx + 1, max_wy - min_wy + 1};
            hit.from_ocr = false;
            out.push_back(std::move(hit));
            break;
        }
    }

    std::sort(out.begin(), out.end(), [](const OffscreenArrowHit& a, const OffscreenArrowHit& b) {
        return a.confidence > b.confidence;
    });
    return out;
}

} // namespace pl_detail

using namespace pl_detail;

std::vector<OffscreenArrowHit> detect_offscreen_arrows(
    const ImageView& map_bgr,
    const FullOcrCallback& full_ocr_cb,
    std::string_view self_player_name,
    std::string_view planet_name,
    std::optional<bool> apply_ui_mask) {
    if (map_bgr.empty() || map_bgr.width() < 64 || map_bgr.height() < 48) return {};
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
    const HsvLabCache c = HsvLabCache::build(view);
    const std::string target = clean_name_token(self_player_name);
    std::vector<OffscreenArrowHit> results;

    if (full_ocr_cb) {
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
            if (auto arr = find_edge_arrow_near_box(c, box, vp, scale); arr.has_value()) {
                arr->matched_name = txt;
                const double sim_b = target.empty() ? 0.0 : (0.5 * fuzzy_name_sim(txt, target));
                const double ocr_sc = (oh.score > 0.0) ? std::clamp(oh.score, 0.0, 1.0) : 0.85;
                arr->confidence = std::clamp(0.4 * ocr_sc + 0.3 * b_sc + 0.3 * arr->confidence + sim_b, 0.0, 1.0);
                results.push_back(std::move(*arr));
            }
        }
    }

    for (auto& vis : scan_visual_offscreen_arrows(c, vp, scale, is_full)) {
        bool dup = false;
        for (const auto& r : results) {
            if (rects_close_px(vis.arrow_bbox_px, r.arrow_bbox_px, 28.0 * scale) ||
                rects_close_px(vis.name_bbox_px, r.name_bbox_px, 42.0 * scale)) {
                dup = true;
                break;
            }
        }
        if (!dup) results.push_back(std::move(vis));
    }

    std::sort(results.begin(), results.end(), [](const OffscreenArrowHit& a, const OffscreenArrowHit& b) {
        return a.confidence > b.confidence;
    });
    return results;
}

} // namespace petit::nav
