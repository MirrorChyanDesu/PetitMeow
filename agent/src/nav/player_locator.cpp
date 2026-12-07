#include "petit/nav/pose_estimator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "player_locator_detail.hpp"

namespace petit::nav {

namespace pl_detail {

namespace {

constexpr double kNameCenterUpRatio = 2.965;
constexpr double kNameBoxWRatio = 4.20;
constexpr double kNameBoxHRatio = 1.60;
// 1280x720 固定移动端地图 UI 排除区（放行 y≈80 顶边离屏名、x<54 左下 ◀ 与 y=470..569 南滩）。
constexpr std::array<Rect, 5> kFixedUiExclusions1280 = {{
    {0, 0, 210, 84},     // 左上星球名
    {930, 16, 250, 60},  // 右上区域负荷开关
    {1180, 16, 100, 84}, // 右上关闭 X 按钮
    {8, 172, 84, 300},   // 左侧缩放条 +/-
    {54, 504, 426, 66},  // 左下友邻/设施/房屋胶囊（留空 x<54 放行 ◀）
}};

constexpr std::array<std::string_view, 19> kUiNameStopwords = {{
    "区域负荷显示", "区域负荷", "区域", "负荷", "地图", "返回", "友邻", "设施", "房屋",
    "取消追踪", "追踪", "跟踪", "传送", "uid", "npc", "缩放", "图例", "标记", "筛选",
}};

std::string trim_copy(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::string ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : ch);
    }
    return out;
}

Rect scale_rect_1280(const Rect& r, int w, int h) {
    const int x0 = std::clamp(static_cast<int>(std::lround(r.x * static_cast<double>(w) / 1280.0)), 0, std::max(0, w - 1));
    const int y0 = std::clamp(static_cast<int>(std::lround(r.y * static_cast<double>(h) / 720.0)), 0, std::max(0, h - 1));
    const int x1 = std::clamp(static_cast<int>(std::lround((r.x + r.w) * static_cast<double>(w) / 1280.0)), x0 + 1, w);
    const int y1 = std::clamp(static_cast<int>(std::lround((r.y + r.h) * static_cast<double>(h) / 720.0)), y0 + 1, h);
    return {x0, y0, x1 - x0, y1 - y0};
}

double cross2d(Vec2d o, Vec2d a, Vec2d b) noexcept {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

std::vector<Vec2d> convex_hull(std::vector<Vec2d> pts) {
    if (pts.size() <= 2u) return pts;
    std::sort(pts.begin(), pts.end(), [](const Vec2d& a, const Vec2d& b) {
        return (a.x != b.x) ? (a.x < b.x) : (a.y < b.y);
    });
    pts.erase(std::unique(pts.begin(), pts.end(), [](const Vec2d& a, const Vec2d& b) {
        return std::abs(a.x - b.x) < 1e-9 && std::abs(a.y - b.y) < 1e-9;
    }), pts.end());
    if (pts.size() <= 2u) return pts;

    std::vector<Vec2d> hull;
    hull.reserve(pts.size() * 2u);
    for (const Vec2d& p : pts) {
        while (hull.size() >= 2u && cross2d(hull[hull.size() - 2u], hull.back(), p) <= 0.0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    const std::size_t lower_sz = hull.size();
    for (std::size_t i = pts.size() - 1u; i > 0u; --i) {
        const Vec2d& p = pts[i - 1u];
        while (hull.size() > lower_sz && cross2d(hull[hull.size() - 2u], hull.back(), p) <= 0.0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    if (hull.size() > 1u) hull.pop_back();
    return hull;
}

double polygon_area(const std::vector<Vec2d>& poly) {
    if (poly.size() < 3u) return 0.0;
    double sum = 0.0;
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec2d& a = poly[i];
        const Vec2d& b = poly[(i + 1u) % poly.size()];
        sum += a.x * b.y - a.y * b.x;
    }
    return 0.5 * std::abs(sum);
}

} // namespace

HsvLabCache HsvLabCache::build(const ImageView& bgr) {
        HsvLabCache c;
        c.w = bgr.width();
        c.h = bgr.height();
        const std::size_t n = static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.h);
        c.h_u8.resize(n);
        c.s_u8.resize(n);
        c.v_u8.resize(n);
        c.l_u8.resize(n);
        c.a_u8.resize(n);
        c.b_u8.resize(n);
        for (int y = 0; y < c.h; ++y) {
            const std::uint8_t* sr = bgr.row(y);
            const std::size_t row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(c.w);
            for (int x = 0; x < c.w; ++x) {
                const std::uint8_t* p = sr + static_cast<std::size_t>(x) * 3u;
                std::uint8_t hv = 0, sv = 0, vv = 0;
                bgr_to_hsv_pixel(p[0], p[1], p[2], hv, sv, vv);
                double lf = 0.0, af = 0.0, bf = 0.0;
                bgr_to_lab_pixel(p[0], p[1], p[2], lf, af, bf);
                const std::size_t idx = row_off + static_cast<std::size_t>(x);
                c.h_u8[idx] = hv;
                c.s_u8[idx] = sv;
                c.v_u8[idx] = vv;
                c.l_u8[idx] = static_cast<std::uint8_t>(std::clamp(std::lround(lf * 2.55), 0L, 255L));
                c.a_u8[idx] = static_cast<std::uint8_t>(std::clamp(std::lround(af + 128.0), 0L, 255L));
                c.b_u8[idx] = static_cast<std::uint8_t>(std::clamp(std::lround(bf + 128.0), 0L, 255L));
            }
        }
        return c;
    }

std::string clean_name_token(std::string_view raw, std::string_view planet_name) {
    std::string s = trim_copy(raw);
    if (s.empty()) return {};
    // 剔除常见空白与 ASCII 标点符号，保留 UTF-8 中文/字母/数字。
    std::string out;
    out.reserve(s.size());
    bool all_digits = true;
    int alnum_or_utf8 = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80u) {
            const bool is_dig = (c >= '0' && c <= '9');
            const bool is_alp = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            if (!is_dig && !is_alp) continue;
            if (!is_dig) all_digits = false;
            ++alnum_or_utf8;
            out.push_back(static_cast<char>(c));
        } else {
            all_digits = false;
            ++alnum_or_utf8;
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty() || all_digits || alnum_or_utf8 < 2) return {};
    const std::string low = ascii_lower(out);
    for (const auto sw : kUiNameStopwords) {
        if (low.find(sw) != std::string::npos) return {};
    }
    if (!planet_name.empty()) {
        const std::string plow = ascii_lower(planet_name);
        if (!plow.empty() && plow != "home" && plow != "island" &&
            (low == plow || (low.size() >= 2u && plow.find(low) != std::string::npos))) {
            return {};
        }
    }
    return out;
}

double fuzzy_name_sim(std::string_view obs_raw, std::string_view tgt_raw) {
    const std::string o = ascii_lower(obs_raw);
    const std::string t = ascii_lower(tgt_raw);
    if (o.empty() || t.empty()) return 0.0;
    if (o == t) return 1.0;
    if (o.find(t) != std::string::npos || t.find(o) != std::string::npos) {
        return 0.82 * static_cast<double>(std::min(o.size(), t.size())) /
               static_cast<double>(std::max(o.size(), t.size()));
    }
    // UTF-8 字节级编辑距离近似（短昵称单字错识兜底）。
    if (o.size() <= 48u && t.size() <= 48u) {
        std::vector<int> prev(t.size() + 1u), cur(t.size() + 1u);
        for (std::size_t j = 0; j <= t.size(); ++j) prev[j] = static_cast<int>(j);
        for (std::size_t i = 1; i <= o.size(); ++i) {
            cur[0] = static_cast<int>(i);
            for (std::size_t j = 1; j <= t.size(); ++j) {
                const int cost = (o[i - 1u] == t[j - 1u]) ? 0 : 1;
                cur[j] = std::min({prev[j] + 1, cur[j - 1u] + 1, prev[j - 1u] + cost});
            }
            prev.swap(cur);
        }
        const int dist = prev[t.size()];
        if (dist <= 3 && std::min(o.size(), t.size()) >= 3u) {
            return std::max(0.55, 0.86 - 0.08 * static_cast<double>(dist - 1));
        }
    }
    return 0.0;
}

bool is_full_16_9_frame(int w, int h, std::optional<bool> apply_ui_mask) {
    if (apply_ui_mask.has_value()) return *apply_ui_mask;
    return w >= 960 && h >= 540 && std::abs((static_cast<double>(w) / static_cast<double>(h)) - (16.0 / 9.0)) < 0.25;
}

Rect viewport_rect_for_frame(int w, int h, bool is_full) {
    if (!is_full) return {0, 0, w, h};
    return scale_rect_1280(kAdaptiveMapViewport1280, w, h);
}

bool in_fixed_ui_zone(double cx, double cy, int w, int h, bool is_full) {
    if (!is_full) return false;
    const double nx = cx * (1280.0 / static_cast<double>(std::max(1, w)));
    const double ny = cy * (720.0 / static_cast<double>(std::max(1, h)));
    if (ny < 8.0 || ny >= 570.0) return true;
    for (const Rect& ex : kFixedUiExclusions1280) {
        if (nx >= ex.x && nx < ex.right() && ny >= ex.y && ny < ex.bottom()) {
            return true;
        }
    }
    return false;
}

std::vector<std::uint8_t> build_search_roi_mask(int w, int h, bool is_full) {
    std::vector<std::uint8_t> mask(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), is_full ? 0 : 1);
    if (!is_full) return mask;
    const Rect vp = scale_rect_1280(kAdaptiveMapViewport1280, w, h);
    for (int y = vp.y; y < vp.bottom(); ++y) {
        std::uint8_t* mr = mask.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = vp.x; x < vp.right(); ++x) mr[x] = 1;
    }
    for (const Rect& ex : kFixedUiExclusions1280) {
        const Rect sr = scale_rect_1280(ex, w, h);
        for (int y = sr.y; y < sr.bottom(); ++y) {
            std::uint8_t* mr = mask.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = sr.x; x < sr.right(); ++x) mr[x] = 0;
        }
    }
    return mask;
}

double median_u8(std::vector<std::uint8_t>& vals) {
    if (vals.empty()) return 0.0;
    const std::size_t mid = vals.size() / 2u;
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
    return static_cast<double>(vals[mid]);
}

TriangleYawResult extract_yaw_from_points(const std::vector<Point>& pts, double cx, double cy) {
    TriangleYawResult out{};
    if (pts.size() < 6u) return out;

    // 按行取左右极值点构造凸包输入，避免对上千内部像素排序。
    std::vector<Vec2d> boundary;
    boundary.reserve(pts.size());
    for (const Point& p : pts) {
        boundary.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
    }
    std::vector<Vec2d> hull = convex_hull(std::move(boundary));
    if (hull.size() < 3u) return out;

    out.hull_area = polygon_area(hull);
    if (out.hull_area <= 1.0) return out;

    // 凸包顶点数过多时均匀抽样上限 28 顶点，确保 O(m^3) 耗时恒定极低。
    if (hull.size() > 28u) {
        std::vector<Vec2d> sub;
        sub.reserve(28u);
        for (std::size_t i = 0; i < 28u; ++i) {
            sub.push_back(hull[(i * hull.size()) / 28u]);
        }
        hull = std::move(sub);
    }

    const std::size_t m = hull.size();
    double hx = 0.0, hy = 0.0;
    for (const Vec2d& hp : hull) {
        hx += hp.x;
        hy += hp.y;
    }
    hx /= static_cast<double>(m);
    hy /= static_cast<double>(m);

    // 构造凸包各边的内向支撑半平面 nx*x + ny*y >= c，枚举三边切线求精确最小外接三角形。
    struct HalfPlane {
        double nx = 0.0;
        double ny = 0.0;
        double c = 0.0;
    };
    std::vector<HalfPlane> lines;
    lines.reserve(m);
    for (std::size_t i = 0; i < m; ++i) {
        const Vec2d& a = hull[i];
        const Vec2d& b = hull[(i + 1u) % m];
        const double ex = b.x - a.x;
        const double ey = b.y - a.y;
        const double len = std::hypot(ex, ey);
        if (len < 1e-6) continue;
        double nx = -ey / len;
        double ny = ex / len;
        double c = nx * a.x + ny * a.y;
        if (nx * hx + ny * hy < c) {
            nx = -nx;
            ny = -ny;
            c = -c;
        }
        lines.push_back({nx, ny, c});
    }

    auto intersect_hp = [](const HalfPlane& l1, const HalfPlane& l2, Vec2d& out_pt) -> bool {
        const double det = l1.nx * l2.ny - l1.ny * l2.nx;
        if (std::abs(det) < 1e-6) return false;
        const double x = (l1.c * l2.ny - l1.ny * l2.c) / det;
        const double y = (l1.nx * l2.c - l1.c * l2.nx) / det;
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1e5 || std::abs(y) > 1e5) return false;
        out_pt = {x, y};
        return true;
    };

    Vec2d v0{}, v1{}, v2{};
    bool found_enc = false;
    double best_enc_area = std::numeric_limits<double>::infinity();
    const std::size_t nl = lines.size();
    for (std::size_t i = 0; i < nl; ++i) {
        for (std::size_t j = i + 1u; j < nl; ++j) {
            Vec2d pij{};
            if (!intersect_hp(lines[i], lines[j], pij)) continue;
            for (std::size_t k = j + 1u; k < nl; ++k) {
                if (lines[k].nx * pij.x + lines[k].ny * pij.y < lines[k].c - 1e-3) continue;
                Vec2d pjk{}, pki{};
                if (!intersect_hp(lines[j], lines[k], pjk)) continue;
                if (lines[i].nx * pjk.x + lines[i].ny * pjk.y < lines[i].c - 1e-3) continue;
                if (!intersect_hp(lines[k], lines[i], pki)) continue;
                if (lines[j].nx * pki.x + lines[j].ny * pki.y < lines[j].c - 1e-3) continue;
                const double a = 0.5 * std::abs(cross2d(pij, pjk, pki));
                if (a >= out.hull_area - 1e-2 && a < best_enc_area) {
                    best_enc_area = a;
                    v0 = pij;
                    v1 = pjk;
                    v2 = pki;
                    found_enc = true;
                }
            }
        }
    }

    if (found_enc) {
        out.tri_area = best_enc_area;
        // 实机略圆角三角 min_enc/hull ≈ 1.15..1.25；圆形 ≈ 1.654，正方形 = 2.00 -> 1.45 精准分离。
        if ((best_enc_area / out.hull_area) > 1.45) return out;
    } else {
        // 极端退化凸包（<3 条有效切线）回退最大内接三角。
        std::size_t bi = 0, bj = 1, bk = 2;
        double best_area = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i + 1u; j < m; ++j) {
                for (std::size_t k = j + 1u; k < m; ++k) {
                    const double a = 0.5 * std::abs(cross2d(hull[i], hull[j], hull[k]));
                    if (a > best_area) {
                        best_area = a;
                        bi = i;
                        bj = j;
                        bk = k;
                    }
                }
            }
        }
        out.tri_area = best_area;
        if (best_area <= 1.0 || (out.hull_area / best_area) > 1.42) return out;
        v0 = hull[bi];
        v1 = hull[bj];
        v2 = hull[bk];
    }

    struct EdgeOpp {
        double len = 0.0;
        Vec2d opp{};
    };
    std::array<EdgeOpp, 3> edges = {{
        {std::hypot(v0.x - v1.x, v0.y - v1.y), v2},
        {std::hypot(v1.x - v2.x, v1.y - v2.y), v0},
        {std::hypot(v2.x - v0.x, v2.y - v0.y), v1},
    }};
    std::sort(edges.begin(), edges.end(), [](const EdgeOpp& a, const EdgeOpp& b) { return a.len > b.len; });

    const double e0 = edges[0].len;
    const double e1 = edges[1].len;
    const double e2 = edges[2].len;
    // 对称离群边比规则：比较最长边离群度 r_long=e0/e1 与最短边离群度 r_short=e1/e2，
    // 同时正确解出扁宽钝角三角（南北向）与瘦长锐角三角（东西向实机箭头）。
    const double r_long = (e1 > 1e-6) ? (e0 / e1) : 0.0;
    const double r_short = (e2 > 1e-6) ? (e1 / e2) : 0.0;
    Vec2d apex{};
    if (r_long >= 1.05 && r_long >= r_short) {
        apex = edges[0].opp;
    } else if (r_short >= 1.12) {
        apex = edges[2].opp;
    } else {
        return out;
    }

    const double vx = apex.x - cx;
    const double vy = apex.y - cy;
    if (std::hypot(vx, vy) < 1.5) return out;
    out.apex = apex;
    out.yaw_deg = normalize_angle_deg(std::atan2(vx, -vy) * kRadToDeg);
    out.valid = true;
    return out;
}

Rect estimate_name_roi(double cx, double cy, double sq_area, int w, int h) {
    const double ncy = cy - kNameCenterUpRatio * sq_area;
    const double nw = std::max(48.0, kNameBoxWRatio * sq_area);
    const double nh = std::max(28.0, kNameBoxHRatio * sq_area);
    return Rect{
        static_cast<int>(std::floor(cx - nw * 0.5)),
        static_cast<int>(std::floor(ncy - nh * 0.5)),
        static_cast<int>(std::ceil(nw)),
        static_cast<int>(std::ceil(nh)),
    }.clamped(w, h);
}

Vec2d unit_vec2(double dx, double dy) {
    const double n = std::hypot(dx, dy);
    if (n < 1e-6) return {0.0, 0.0};
    return {dx / n, dy / n};
}

bool rects_close_px(const Rect& a, const Rect& b, double tol) {
    const Point ac = a.center();
    const Point bc = b.center();
    return std::hypot(static_cast<double>(ac.x - bc.x), static_cast<double>(ac.y - bc.y)) <= tol;
}

} // namespace pl_detail

using namespace pl_detail;

std::vector<PlayerArrowHit> detect_all_map_player_arrows(const ImageView& map_bgr,
                                                         double arrow_foot_offset_px,
                                                         std::optional<bool> apply_ui_mask) {
    std::vector<PlayerArrowHit> hits;
    if (map_bgr.empty() || map_bgr.width() < 24 || map_bgr.height() < 24) {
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
    const bool is_full = is_full_16_9_frame(w, h, apply_ui_mask);
    const std::vector<std::uint8_t> roi_mask = build_search_roi_mask(w, h, is_full);
    const HsvLabCache c = HsvLabCache::build(view);

    Image mask(w, h, PixelFormat::Gray8, 0);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* mr = mask.row(y);
        const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = roff + static_cast<std::size_t>(x);
            if (roi_mask[idx] == 0) continue;
            // 冬季高光下饱和度可降至 ~121，故 S>=110 联合严格 CIE LAB(a>=138, b>=160) 兼顾高光并滤除浅金屋顶。
            if (c.h_u8[idx] >= 6 && c.h_u8[idx] <= 22 && c.s_u8[idx] >= 110 && c.v_u8[idx] >= 170 &&
                c.a_u8[idx] >= 138 && c.b_u8[idx] >= 160) {
                mr[x] = 255;
            }
        }
    }

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    std::vector<Point> pts;
    pts.reserve(256);
    std::vector<std::uint8_t> sv, vv, av, bv;
    sv.reserve(256);
    vv.reserve(256);
    av.reserve(256);
    bv.reserve(256);
    const double max_rel_area = std::max(35.0, 0.12 * static_cast<double>(w * h));

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t start_idx = c.at(x, y);
            if (mask.row(y)[x] == 0 || visited[start_idx] != 0) continue;
            visited[start_idx] = 1;
            pts.clear();
            sv.clear();
            vv.clear();
            av.clear();
            bv.clear();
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
                const std::size_t idx = c.at(p.x, p.y);
                sv.push_back(c.s_u8[idx]);
                vv.push_back(c.v_u8[idx]);
                av.push_back(c.a_u8[idx]);
                bv.push_back(c.b_u8[idx]);
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx8[d];
                    const int ny = p.y + kDy8[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const std::size_t nidx = c.at(nx, ny);
                    if (visited[nidx] == 0 && mask.row(ny)[nx] != 0) {
                        visited[nidx] = 1;
                        pts.push_back({nx, ny});
                    }
                }
            }

            const int area = static_cast<int>(pts.size());
            if (area < 35 || area > 12000 || static_cast<double>(area) > max_rel_area) continue;
            const int bw = max_x - min_x + 1;
            const int bh = max_y - min_y + 1;
            if (bw < 5 || bh < 5) continue;
            if (static_cast<double>(std::max(bw, bh)) / static_cast<double>(std::min(bw, bh)) > 2.6) continue;
            const double bbox_fill = static_cast<double>(area) / static_cast<double>(bw * bh);
            if (bbox_fill < 0.30 || bbox_fill > 0.88) continue;

            // 中位色度守卫：拦截广场棕屋/篝火/立柱（V<=191）与浅金屋顶（LAB_a<=129）。
            const double med_s = median_u8(sv);
            const double med_v = median_u8(vv);
            const double med_a = median_u8(av);
            const double med_b = median_u8(bv);
            if (med_s < 118.0 || med_v < 208.0 || med_a < 140.0 || med_b < 162.0) continue;

            const double cx = sx / static_cast<double>(area);
            const double cy = sy / static_cast<double>(area);
            const TriangleYawResult tri = extract_yaw_from_points(pts, cx, cy);
            if (!tri.valid) continue;
            const double solidity = static_cast<double>(area) / std::max(1.0, tri.hull_area);
            if (solidity < 0.72) continue;

            const double rad = tri.yaw_deg * kDegToRad;
            const double ux = std::sin(rad);
            const double uy = -std::cos(rad);
            const double foot_off = (arrow_foot_offset_px >= 0.0)
                                        ? arrow_foot_offset_px
                                        : (kFeetBackOffsetRatio * std::sqrt(static_cast<double>(area)));

            const double chrom_sc = std::clamp(((med_a - 128.0) * med_s) / 9000.0, 0.25, 1.0);
            const double geom_sc = std::clamp(solidity * (tri.tri_area / std::max(1.0, tri.hull_area)), 0.25, 1.0);

            PlayerArrowHit hit{};
            hit.centroid_px = {cx, cy};
            hit.apex_px = tri.apex;
            hit.foot_px = {cx - ux * foot_off, cy - uy * foot_off};
            hit.yaw_deg = tri.yaw_deg;
            hit.confidence = 0.55 * geom_sc + 0.45 * chrom_sc;
            hit.area_px = area;
            hit.bbox_px = {min_x, min_y, bw, bh};
            hit.tier = PlayerLocateTier::Arrow;
            hit.yaw_known = true;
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

    if (name_ocr_cb && !target_name.empty()) {
        std::optional<PlayerArrowHit> best_named;
        double best_sim = 0.0;
        for (auto& h : hits) {
            const Rect& b = h.bbox_px;
            const Rect roi = Rect{b.x - 60, b.y - 56, b.w + 120, 48}
                                 .clamped(map_bgr.width(), map_bgr.height());
            if (roi.empty()) continue;
            const std::string got = trim_copy(name_ocr_cb(map_bgr, roi));
            h.matched_name = got;
            const double sim = fuzzy_name_sim(got, target_name);
            if (sim > best_sim) {
                best_sim = sim;
                best_named = h;
            }
        }
        if (best_named.has_value() && best_sim >= 0.50) {
            return best_named;
        }
    }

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

MapSwipeCmd compute_offscreen_follow_swipe(Vec2d dir_xy,
                                           int view_w_px,
                                           int view_h_px,
                                           double h_swipe_ratio,
                                           double v_swipe_ratio) {
    const int cx = view_w_px / 2;
    const int cy = static_cast<int>(std::lround(view_h_px * (290.0 / 720.0)));
    if (std::hypot(dir_xy.x, dir_xy.y) < 1e-6 || view_w_px <= 0 || view_h_px <= 0) {
        return {{cx, cy}, {cx, cy}, 260};
    }
    // 按主分量归一化至 1.0，使纯正交与 45° 斜向都能获得饱满位移；手指反向拖图将视口拉向玩家侧。
    const double scale_axis = std::max(std::abs(dir_xy.x), std::abs(dir_xy.y));
    const double ux = dir_xy.x / scale_axis;
    const double uy = dir_xy.y / scale_axis;
    const double hx = std::clamp(view_w_px * h_swipe_ratio, view_w_px * 0.08, view_w_px * 0.65);
    const double vy = std::clamp(view_h_px * v_swipe_ratio, view_h_px * 0.08, view_h_px * 0.50);
    const double drag_x = -ux * hx;
    const double drag_y = -uy * vy;
    const int min_x = static_cast<int>(std::lround(view_w_px * 0.11));
    const int max_x = static_cast<int>(std::lround(view_w_px * 0.89));
    const int min_y = static_cast<int>(std::lround(view_h_px * 0.14));
    const int max_y = static_cast<int>(std::lround(view_h_px * 0.67));
    return {
        {std::clamp(static_cast<int>(std::lround(cx - drag_x * 0.5)), min_x, max_x),
         std::clamp(static_cast<int>(std::lround(cy - drag_y * 0.5)), min_y, max_y)},
        {std::clamp(static_cast<int>(std::lround(cx + drag_x * 0.5)), min_x, max_x),
         std::clamp(static_cast<int>(std::lround(cy + drag_y * 0.5)), min_y, max_y)},
        300,
    };
}

bool is_projected_pt_in_valid_pano(const ImageView& pano, Vec2d px) {
    if (pano.empty() || !std::isfinite(px.x) || !std::isfinite(px.y)) return false;
    const int pw = pano.width();
    const int ph = pano.height();
    if (px.x < 0.0 || px.x >= static_cast<double>(pw) || px.y < 0.0 || px.y >= static_cast<double>(ph)) {
        return false;
    }
    const int ix = std::clamp(static_cast<int>(std::lround(px.x)), 0, pw - 1);
    const int iy = std::clamp(static_cast<int>(std::lround(px.y)), 0, ph - 1);
    const int x0 = std::max(0, ix - 1);
    const int x1 = std::min(pw - 1, ix + 1);
    const int y0 = std::max(0, iy - 1);
    const int y1 = std::min(ph - 1, iy + 1);
    const int ch = pano.channels();
    std::uint8_t max_val = 0;
    for (int y = y0; y <= y1; ++y) {
        const std::uint8_t* row = pano.row(y);
        for (int x = x0; x <= x1; ++x) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * static_cast<std::size_t>(ch);
            for (int k = 0; k < ch; ++k) {
                max_val = std::max(max_val, p[k]);
            }
        }
    }
    return max_val > 4u;
}

std::pair<int, int> clamp_reprobe_grid(int rows, int cols) {
    return {std::clamp(rows, 3, 8), std::clamp(cols, 3, 6)};
}

std::optional<double> find_nearest_map_coast_bearing(const ImageView& map_bgr, Vec2d player_px) {
    if (map_bgr.empty() || map_bgr.width() < 64 || map_bgr.height() < 48 ||
        !std::isfinite(player_px.x) || !std::isfinite(player_px.y)) {
        return std::nullopt;
    }
    Image owned;
    ImageView view = map_bgr;
    if (map_bgr.channels() != 3) {
        owned = to_bgr24(map_bgr);
        view = owned.view();
    }

    const int fw = view.width();
    const int fh = view.height();
    const bool large_frame = (fw >= 640 && fh >= 360);
    // 复用 map_coast_planner 全宽安全视口（72,30,1188,485），剔除 3 处固定 UI 角标以覆盖 360° 四向环海。
    const Rect vp = large_frame
                        ? scale_rect_1280({72, 30, 1188, 485}, fw, fh)
                        : Rect{0, 0, fw, fh};
    const int rw = vp.w;
    const int rh = vp.h;
    if (rw < 32 || rh < 32) return std::nullopt;

    const double sx = static_cast<double>(fw) / 1280.0;
    const double sy = static_cast<double>(fh) / 720.0;
    Image water(rw, rh, PixelFormat::Gray8, 0);

    for (int y = 0; y < rh; ++y) {
        const int gy = vp.y + y;
        const std::uint8_t* sr = view.row(gy);
        std::uint8_t* wr = water.row(y);
        for (int x = 0; x < rw; ++x) {
            const int gx = vp.x + x;
            if (large_frame) {
                const double nx = static_cast<double>(gx) / sx;
                const double ny = static_cast<double>(gy) / sy;
                if ((nx < 240.0 && ny < 95.0) || (nx < 490.0 && ny >= 476.0) || (nx >= 900.0 && ny < 86.0)) {
                    continue;
                }
            }
            const std::uint8_t* p = sr + static_cast<std::size_t>(gx) * 3u;
            const int b = p[0];
            const int g = p[1];
            const int r = p[2];
            if (std::max({b, g, r}) <= 8) continue;

            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            const int b_minus_r = b - r;
            const int g_minus_b = g - b;
            const int g_minus_r = g - r;

            // 1) 深海/中海 + 2) 浅海青绿带 + 3) 晴阴中饱和蓝海 + 4) 重度暗角深海兜底 (H∈[85,126], V<=48, S>=100)。
            const bool deep = (hh >= 88 && hh <= 124 && ss >= 145 && vv >= 20 && b_minus_r >= 26 && g_minus_b <= 35);
            const bool shallow = (hh >= 80 && hh <= 94 && ss >= 145 && vv >= 85 &&
                                  b_minus_r >= 45 && g_minus_r >= 55 && g_minus_b <= 45);
            const bool mid = (hh >= 90 && hh <= 124 && ss >= 110 && vv >= 105 && b_minus_r >= 42 && g_minus_b <= 30);
            const bool dark_vignette_sea = (hh >= 85 && hh <= 126 && vv <= 48 && ss >= 100);
            if (deep || shallow || mid || dark_vignette_sea) {
                wr[x] = 255;
            }
        }
    }

    // 开运算剥离 6..10px 细条蓝紫悬崖阶梯边。
    const int ksz = large_frame ? 5 : 3;
    const Image ell = make_ellipse_kernel(ksz, ksz);
    const Image opened = dilate_binary(erode_binary(water.view(), ell.view(), 1).view(), ell.view(), 1);

    // 仅保留与视口 2px 外缘连通的大片外海连通域，彻底过滤内陆湖泊与小溪。
    const double area_scale = static_cast<double>(rw * rh) / (899.0 * 485.0);
    const int min_ocean_px = std::max(48, static_cast<int>(std::lround(2400.0 * area_scale)));
    const int min_border_px = std::max(8, static_cast<int>(std::lround(48.0 * std::sqrt(area_scale))));

    std::vector<std::uint8_t> visited(static_cast<std::size_t>(rw * rh), 0);
    Image exterior(rw, rh, PixelFormat::Gray8, 0);
    std::vector<Point> q;
    q.reserve(1024);
    int total_ext = 0;

    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const auto sidx = static_cast<std::size_t>(y * rw + x);
            if (opened.row(y)[x] == 0 || visited[sidx] != 0) continue;
            visited[sidx] = 1;
            q.clear();
            q.push_back({x, y});
            int border_hits = 0;
            for (std::size_t head = 0; head < q.size(); ++head) {
                const Point p = q[head];
                if (p.x < 2 || p.x >= rw - 2 || p.y < 2 || p.y >= rh - 2) ++border_hits;
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx8[d];
                    const int ny = p.y + kDy8[d];
                    if (nx < 0 || ny < 0 || nx >= rw || ny >= rh) continue;
                    const auto nidx = static_cast<std::size_t>(ny * rw + nx);
                    if (visited[nidx] == 0 && opened.row(ny)[nx] != 0) {
                        visited[nidx] = 1;
                        q.push_back({nx, ny});
                    }
                }
            }
            if (static_cast<int>(q.size()) >= min_ocean_px && border_hits >= min_border_px) {
                for (const Point& p : q) exterior.row(p.y)[p.x] = 255;
                total_ext += static_cast<int>(q.size());
            }
        }
    }
    if (total_ext < min_ocean_px) return std::nullopt;

    const Image k3 = make_rect_kernel(3, 3);
    const Image eroded = erode_binary(exterior.view(), k3.view(), 1);

    const double px_r = player_px.x - static_cast<double>(vp.x);
    const double py_r = player_px.y - static_cast<double>(vp.y);
    double best_d2 = std::numeric_limits<double>::infinity();
    double best_x = 0.0, best_y = 0.0;
    bool found_edge = false;

    for (int y = 0; y < rh; ++y) {
        const std::uint8_t* er = exterior.row(y);
        const std::uint8_t* rr = eroded.row(y);
        for (int x = 0; x < rw; ++x) {
            if (er[x] == 0 || rr[x] != 0) continue;
            const double dx = static_cast<double>(x) - px_r;
            const double dy = static_cast<double>(y) - py_r;
            const double d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_x = static_cast<double>(vp.x + x);
                best_y = static_cast<double>(vp.y + y);
                found_edge = true;
            }
        }
    }
    if (!found_edge) {
        for (int y = 0; y < rh; ++y) {
            const std::uint8_t* er = exterior.row(y);
            for (int x = 0; x < rw; ++x) {
                if (er[x] == 0) continue;
                const double dx = static_cast<double>(x) - px_r;
                const double dy = static_cast<double>(y) - py_r;
                const double d2 = dx * dx + dy * dy;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    best_x = static_cast<double>(vp.x + x);
                    best_y = static_cast<double>(vp.y + y);
                    found_edge = true;
                }
            }
        }
    }
    if (!found_edge) return std::nullopt;

    const double dx = best_x - player_px.x;
    const double dy = best_y - player_px.y;
    if (std::hypot(dx, dy) < 1e-4) return 0.0;
    return normalize_angle_deg(std::atan2(dx, -dy) * kRadToDeg);
}

} // namespace petit::nav
