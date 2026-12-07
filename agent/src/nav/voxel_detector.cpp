#include "petit/nav/voxel_detector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <queue>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

#include "petit/nav/route_planner.hpp"

namespace petit::nav {

namespace {

inline std::uint8_t clamp_u8_double(double v) {
    if (!std::isfinite(v) || v <= 0.0) {
        return 0;
    }
    if (v >= 255.0) {
        return 255;
    }
    return static_cast<std::uint8_t>(std::lround(v));
}

// 线性插值百分位数（与 numpy.percentile 一致），O(N) 原地计算。
double percentile_inplace(std::vector<float>& vals, double q) {
    if (vals.empty()) {
        return 0.0;
    }
    if (vals.size() == 1u) {
        return static_cast<double>(vals[0]);
    }
    const double clamped_q = std::clamp(q, 0.0, 100.0);
    const double pos = (clamped_q / 100.0) * static_cast<double>(vals.size() - 1u);
    const auto lo = static_cast<std::size_t>(std::floor(pos));
    const auto hi = static_cast<std::size_t>(std::ceil(pos));
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(lo), vals.end());
    const double v_lo = static_cast<double>(vals[lo]);
    if (hi == lo) {
        return v_lo;
    }
    const auto it_hi = std::min_element(vals.begin() + static_cast<std::ptrdiff_t>(lo + 1u), vals.end());
    const double v_hi = static_cast<double>(*it_hi);
    return v_lo + (pos - static_cast<double>(lo)) * (v_hi - v_lo);
}

double median_inplace(std::vector<float>& vals) {
    return percentile_inplace(vals, 50.0);
}

std::string format_id(const char* prefix, int index) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%s_%04d", prefix, index);
    return std::string(buf);
}

struct ColorField {
    int w = 0;
    int h = 0;
    bool has_invalid = false;
    std::vector<float> l_cie;
    std::vector<float> a_cie;
    std::vector<float> b_cie;
    std::vector<std::uint8_t> l_u8;
    std::vector<std::uint8_t> a_u8;
    std::vector<std::uint8_t> b_u8;
    std::vector<std::uint8_t> h_u8;
    std::vector<std::uint8_t> s_u8;
    std::vector<std::uint8_t> v_u8;
    std::vector<std::uint8_t> valid;
};

ColorField compute_color_field(const ImageView& bgr) {
    ColorField f{};
    f.w = bgr.width();
    f.h = bgr.height();
    const std::size_t n = static_cast<std::size_t>(f.w) * static_cast<std::size_t>(f.h);
    f.l_cie.resize(n);
    f.a_cie.resize(n);
    f.b_cie.resize(n);
    f.l_u8.resize(n);
    f.a_u8.resize(n);
    f.b_u8.resize(n);
    f.h_u8.resize(n);
    f.s_u8.resize(n);
    f.v_u8.resize(n);
    f.valid.resize(n);

    for (int y = 0; y < f.h; ++y) {
        const std::uint8_t* row = bgr.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        for (int x = 0; x < f.w; ++x) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * 3u;
            const auto idx = off + static_cast<std::size_t>(x);
            const std::uint8_t max_rgb = std::max({p[0], p[1], p[2]});
            const bool is_valid = (max_rgb > 4u);
            f.valid[idx] = is_valid ? 1u : 0u;
            if (!is_valid) {
                f.has_invalid = true;
            }

            double dl = 0.0, da = 0.0, db = 0.0;
            bgr_to_lab_pixel(p[0], p[1], p[2], dl, da, db);
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);

            f.l_cie[idx] = static_cast<float>(dl);
            f.a_cie[idx] = static_cast<float>(da);
            f.b_cie[idx] = static_cast<float>(db);
            // OpenCV 8-bit LAB 映射：L_u8 = L*255/100, A_u8 = a+128, B_u8 = b+128。
            f.l_u8[idx] = clamp_u8_double(dl * 2.55);
            f.a_u8[idx] = clamp_u8_double(da + 128.0);
            f.b_u8[idx] = clamp_u8_double(db + 128.0);
            f.h_u8[idx] = hh;
            f.s_u8[idx] = ss;
            f.v_u8[idx] = vv;
        }
    }
    return f;
}

// 256-bin 滑动直方图 3 通道中值滤波（与 cv2.medianBlur(small, k) 等价，抗四季草色/雪地/暗角）。
Image median_blur_u8_3ch(const ImageView& src, int ksize) {
    const int w = src.width();
    const int h = src.height();
    int k = std::max(3, ksize);
    if ((k & 1) == 0) {
        --k;
    }
    const int r = k / 2;
    const int target = (k * k) / 2 + 1;
    Image dst(w, h, 3, 0);

    for (int ch = 0; ch < 3; ++ch) {
        for (int y = 0; y < h; ++y) {
            std::array<int, 256> hist{};
            for (int dy = -r; dy <= r; ++dy) {
                const int sy = std::clamp(y + dy, 0, h - 1);
                const std::uint8_t* srow = src.row(sy);
                for (int dx = -r; dx <= r; ++dx) {
                    const int sx = std::clamp(dx, 0, w - 1);
                    ++hist[srow[sx * 3 + ch]];
                }
            }
            auto pick_median = [&]() -> std::uint8_t {
                int acc = 0;
                for (int b = 0; b < 256; ++b) {
                    acc += hist[static_cast<std::size_t>(b)];
                    if (acc >= target) {
                        return static_cast<std::uint8_t>(b);
                    }
                }
                return 255;
            };
            dst.row(y)[ch] = pick_median();
            for (int x = 1; x < w; ++x) {
                const int rem_x = std::clamp(x - 1 - r, 0, w - 1);
                const int add_x = std::clamp(x + r, 0, w - 1);
                if (rem_x != add_x) {
                    for (int dy = -r; dy <= r; ++dy) {
                        const int sy = std::clamp(y + dy, 0, h - 1);
                        const std::uint8_t* srow = src.row(sy);
                        --hist[srow[rem_x * 3 + ch]];
                        ++hist[srow[add_x * 3 + ch]];
                    }
                }
                dst.row(y)[x * 3 + ch] = pick_median();
            }
        }
    }
    return dst;
}

void estimate_local_bg_lab_u8(const ColorField& f,
                              double canopy_px,
                              std::vector<float>& bg_l,
                              std::vector<float>& bg_a,
                              std::vector<float>& bg_b) {
    const int w = f.w;
    const int h = f.h;
    Image lab_img(w, h, 3, 0);
    for (int y = 0; y < h; ++y) {
        std::uint8_t* dr = lab_img.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            dr[x * 3 + 0] = f.l_u8[idx];
            dr[x * 3 + 1] = f.a_u8[idx];
            dr[x * 3 + 2] = f.b_u8[idx];
        }
    }

    const int min_dim = std::min(w, h);
    const int ds = (min_dim >= 160) ? 4 : ((min_dim >= 80) ? 2 : 1);
    const int sw = std::max(8, w / ds);
    const int sh = std::max(8, h / ds);
    const Image small = (ds > 1) ? resize(lab_img.view(), sw, sh, InterpMode::Area) : lab_img;
    int k = std::max(5, static_cast<int>(std::lround((canopy_px * 3.4) / static_cast<double>(ds))) | 1);
    const int k_cap = std::max(5, (std::min(sw, sh) / 2) * 2 - 1);
    k = std::min(k, k_cap);
    if ((k & 1) == 0) {
        k = std::max(3, k - 1);
    }
    const Image bg_small = median_blur_u8_3ch(small.view(), k);
    const Image bg_full = (ds > 1) ? resize(bg_small.view(), w, h, InterpMode::Bilinear) : bg_small;

    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    bg_l.resize(n);
    bg_a.resize(n);
    bg_b.resize(n);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = bg_full.row(y);
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            bg_l[idx] = static_cast<float>(sr[x * 3 + 0]);
            bg_a[idx] = static_cast<float>(sr[x * 3 + 1]);
            bg_b[idx] = static_cast<float>(sr[x * 3 + 2]);
        }
    }
}

// O(W*H) 可分离矩形二值膨胀/腐蚀（输入输出均为 0/1 扁平字节数组）。
std::vector<std::uint8_t> rect_morph_u8(const std::vector<std::uint8_t>& src,
                                        int w,
                                        int h,
                                        int ksize,
                                        bool is_dilate) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (w <= 0 || h <= 0 || src.size() < n) {
        return {};
    }
    const int k = std::max(1, ksize);
    if (k == 1) {
        return src;
    }
    const int r_lo = k / 2;
    const int r_hi = k - 1 - r_lo;

    std::vector<std::uint8_t> tmp(n, 0);
    std::vector<int> prefix(static_cast<std::size_t>(w + 1), 0);
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        prefix[0] = 0;
        for (int x = 0; x < w; ++x) {
            prefix[static_cast<std::size_t>(x + 1)] =
                prefix[static_cast<std::size_t>(x)] + (src[off + static_cast<std::size_t>(x)] != 0 ? 1 : 0);
        }
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - r_lo);
            const int x1 = std::min(w - 1, x + r_hi);
            const int cnt = prefix[static_cast<std::size_t>(x1 + 1)] - prefix[static_cast<std::size_t>(x0)];
            tmp[off + static_cast<std::size_t>(x)] =
                is_dilate ? (cnt > 0 ? 1u : 0u) : (cnt == (x1 - x0 + 1) ? 1u : 0u);
        }
    }

    std::vector<std::uint8_t> out(n, 0);
    std::vector<int> vprefix(static_cast<std::size_t>(h + 1), 0);
    for (int x = 0; x < w; ++x) {
        vprefix[0] = 0;
        for (int y = 0; y < h; ++y) {
            vprefix[static_cast<std::size_t>(y + 1)] =
                vprefix[static_cast<std::size_t>(y)] +
                (tmp[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] != 0 ? 1 : 0);
        }
        for (int y = 0; y < h; ++y) {
            const int y0 = std::max(0, y - r_lo);
            const int y1 = std::min(h - 1, y + r_hi);
            const int cnt = vprefix[static_cast<std::size_t>(y1 + 1)] - vprefix[static_cast<std::size_t>(y0)];
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                is_dilate ? (cnt > 0 ? 1u : 0u) : (cnt == (y1 - y0 + 1) ? 1u : 0u);
        }
    }
    return out;
}

std::vector<std::uint8_t> dilate_rect_u8(const std::vector<std::uint8_t>& src, int w, int h, int ksize) {
    return rect_morph_u8(src, w, h, ksize, true);
}

std::vector<std::uint8_t> erode_rect_u8(const std::vector<std::uint8_t>& src, int w, int h, int ksize) {
    return rect_morph_u8(src, w, h, ksize, false);
}

std::vector<std::uint8_t> morph_open_u8(const std::vector<std::uint8_t>& src, int w, int h, int ksize) {
    return dilate_rect_u8(erode_rect_u8(src, w, h, ksize), w, h, ksize);
}

std::vector<std::uint8_t> morph_close_u8(const std::vector<std::uint8_t>& src, int w, int h, int ksize) {
    return erode_rect_u8(dilate_rect_u8(src, w, h, ksize), w, h, ksize);
}

// 严格越界置 0 的椭圆/矩形腐蚀（用于小尺寸单树冠 ROI 内缩）。
std::vector<std::uint8_t> erode_shape_strict_u8(const std::vector<std::uint8_t>& src,
                                                int w,
                                                int h,
                                                int ksize,
                                                bool ellipse) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> out(n, 0);
    const int r = std::max(1, ksize / 2);
    const double r2 = static_cast<double>(r * r);
    std::vector<std::pair<int, int>> offsets;
    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            if (!ellipse || (static_cast<double>(dx * dx + dy * dy) / r2 <= 1.0 + 1e-9)) {
                offsets.emplace_back(dx, dy);
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            if (src[off + static_cast<std::size_t>(x)] == 0) {
                continue;
            }
            bool ok = true;
            for (const auto& [ox, oy] : offsets) {
                const int nx = x + ox;
                const int ny = y + oy;
                if (nx < 0 || ny < 0 || nx >= w || ny >= h ||
                    src[static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) + static_cast<std::size_t>(nx)] == 0) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                out[off + static_cast<std::size_t>(x)] = 1;
            }
        }
    }
    return out;
}

struct CCStat {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int area = 0;
    double cx = 0.0;
    double cy = 0.0;
};

struct LabeledCC {
    std::vector<int> labels; // 0 = 背景，1..stats.size() = 连通域编号
    std::vector<CCStat> stats;
};

LabeledCC connected_components_8(const std::vector<std::uint8_t>& mask, int w, int h) {
    LabeledCC out{};
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out.labels.assign(n, 0);
    if (w <= 0 || h <= 0 || mask.size() < n) {
        return out;
    }

    std::vector<Point> q;
    q.reserve(256);
    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    int next_id = 0;

    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (mask[idx] == 0 || out.labels[idx] != 0) {
                continue;
            }
            const int cid = ++next_id;
            out.labels[idx] = cid;
            q.clear();
            q.push_back({x, y});
            int min_x = x, max_x = x, min_y = y, max_y = y;
            double sum_x = 0.0, sum_y = 0.0;

            for (std::size_t head = 0; head < q.size(); ++head) {
                const Point p = q[head];
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
                sum_x += static_cast<double>(p.x);
                sum_y += static_cast<double>(p.y);
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx[d];
                    const int ny = p.y + kDy[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(nx);
                    if (mask[nidx] != 0 && out.labels[nidx] == 0) {
                        out.labels[nidx] = cid;
                        q.push_back({nx, ny});
                    }
                }
            }
            const int area = static_cast<int>(q.size());
            out.stats.push_back({min_x, min_y, max_x - min_x + 1, max_y - min_y + 1, area,
                                 sum_x / static_cast<double>(area), sum_y / static_cast<double>(area)});
        }
    }
    return out;
}

// 填充外轮廓内部空洞（从四边背景 4 邻域泛洪，防止蓝/紫/红果在叶色掩膜内被抠洞丢失）。
std::vector<std::uint8_t> fill_external_holes(const std::vector<std::uint8_t>& mask, int w, int h) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (w <= 0 || h <= 0 || mask.size() < n) {
        return {};
    }
    std::vector<std::uint8_t> ext_bg(n, 0);
    std::vector<Point> q;
    q.reserve(static_cast<std::size_t>(2 * (w + h)));

    auto try_push = [&](int x, int y) {
        const auto idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
        if (mask[idx] == 0 && ext_bg[idx] == 0) {
            ext_bg[idx] = 1;
            q.push_back({x, y});
        }
    };
    for (int x = 0; x < w; ++x) {
        try_push(x, 0);
        try_push(x, h - 1);
    }
    for (int y = 1; y < h - 1; ++y) {
        try_push(0, y);
        try_push(w - 1, y);
    }
    static constexpr int kDx4[4] = {1, -1, 0, 0};
    static constexpr int kDy4[4] = {0, 0, 1, -1};
    for (std::size_t head = 0; head < q.size(); ++head) {
        const Point p = q[head];
        for (int d = 0; d < 4; ++d) {
            const int nx = p.x + kDx4[d];
            const int ny = p.y + kDy4[d];
            if (nx >= 0 && ny >= 0 && nx < w && ny < h) {
                try_push(nx, ny);
            }
        }
    }
    std::vector<std::uint8_t> filled(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        filled[i] = (ext_bg[i] == 0) ? 1u : 0u;
    }
    return filled;
}

// 最大连通域实心度（像素面积 / 单位像元角点凸包面积），精确对齐 cv2.contourArea / convexHull。
double contour_solidity(const std::vector<std::uint8_t>& mask, int w, int h) {
    if (w <= 0 || h <= 0) {
        return 0.0;
    }
    const LabeledCC cc = connected_components_8(mask, w, h);
    if (cc.stats.empty()) {
        return 0.0;
    }
    int best_id = 1;
    int best_area = cc.stats[0].area;
    for (std::size_t i = 1; i < cc.stats.size(); ++i) {
        if (cc.stats[i].area > best_area) {
            best_area = cc.stats[i].area;
            best_id = static_cast<int>(i + 1u);
        }
    }
    if (best_area <= 0) {
        return 0.0;
    }

    struct Pt2i {
        int x = 0;
        int y = 0;
        bool operator<(const Pt2i& o) const { return (x != o.x) ? (x < o.x) : (y < o.y); }
        bool operator==(const Pt2i& o) const { return x == o.x && y == o.y; }
    };
    std::vector<Pt2i> pts;
    pts.reserve(static_cast<std::size_t>(h) * 4u);
    for (int y = 0; y < h; ++y) {
        int lx = w, rx = -1;
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            if (cc.labels[off + static_cast<std::size_t>(x)] == best_id) {
                lx = std::min(lx, x);
                rx = std::max(rx, x);
            }
        }
        if (rx >= lx) {
            pts.push_back({lx, y});
            pts.push_back({lx, y + 1});
            pts.push_back({rx + 1, y});
            pts.push_back({rx + 1, y + 1});
        }
    }
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    if (pts.size() < 3u) {
        return 0.0;
    }

    auto cross = [](const Pt2i& o, const Pt2i& a, const Pt2i& b) -> std::int64_t {
        return static_cast<std::int64_t>(a.x - o.x) * static_cast<std::int64_t>(b.y - o.y) -
               static_cast<std::int64_t>(a.y - o.y) * static_cast<std::int64_t>(b.x - o.x);
    };
    std::vector<Pt2i> hull;
    hull.reserve(pts.size() * 2u);
    for (const auto& p : pts) {
        while (hull.size() >= 2u && cross(hull[hull.size() - 2u], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    const std::size_t lower_sz = hull.size();
    for (std::size_t i = pts.size(); i-- > 0;) {
        const auto& p = pts[i];
        while (hull.size() > lower_sz && cross(hull[hull.size() - 2u], hull.back(), p) <= 0) {
            hull.pop_back();
        }
        hull.push_back(p);
    }
    if (hull.size() < 4u) {
        return 0.0;
    }
    hull.pop_back();

    std::int64_t area2 = 0;
    for (std::size_t i = 0; i < hull.size(); ++i) {
        const auto& a = hull[i];
        const auto& b = hull[(i + 1u) % hull.size()];
        area2 += static_cast<std::int64_t>(a.x) * static_cast<std::int64_t>(b.y) -
                 static_cast<std::int64_t>(b.x) * static_cast<std::int64_t>(a.y);
    }
    const double hull_area = 0.5 * static_cast<double>(std::abs(area2));
    return (hull_area > 1.0) ? std::min(1.0, static_cast<double>(best_area) / hull_area) : 0.0;
}

// Felzenszwalb & Huttenlocher (2012) 精确 2D L2 欧氏距离变换，两遍扫描 O(W*H)。
constexpr float kDtInf = 1e20f;

void dt_1d_squared(const float* f, int n, float* d, std::vector<int>& v, std::vector<float>& z) {
    int first = 0;
    while (first < n && f[first] >= kDtInf * 0.5f) {
        ++first;
    }
    if (first >= n) {
        for (int q = 0; q < n; ++q) {
            d[q] = kDtInf;
        }
        return;
    }
    int k = 0;
    v[0] = first;
    z[0] = -kDtInf;
    z[1] = kDtInf;
    for (int q = first + 1; q < n; ++q) {
        if (f[q] >= kDtInf * 0.5f) {
            continue;
        }
        while (true) {
            const int r = v[static_cast<std::size_t>(k)];
            const float s = ((f[q] + static_cast<float>(q) * static_cast<float>(q)) -
                             (f[r] + static_cast<float>(r) * static_cast<float>(r))) /
                            static_cast<float>(2 * (q - r));
            if (s <= z[static_cast<std::size_t>(k)]) {
                --k;
                if (k < 0) {
                    k = 0;
                    v[0] = q;
                    z[0] = -kDtInf;
                    z[1] = kDtInf;
                    break;
                }
            } else {
                ++k;
                v[static_cast<std::size_t>(k)] = q;
                z[static_cast<std::size_t>(k)] = s;
                z[static_cast<std::size_t>(k + 1)] = kDtInf;
                break;
            }
        }
    }
    int cur = 0;
    for (int q = 0; q < n; ++q) {
        while (z[static_cast<std::size_t>(cur + 1)] < static_cast<float>(q)) {
            ++cur;
        }
        const int r = v[static_cast<std::size_t>(cur)];
        const float diff = static_cast<float>(q - r);
        d[q] = diff * diff + f[r];
    }
}

std::vector<float> distance_transform_l2(const std::vector<std::uint8_t>& mask, int w, int h) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<float> out(n, 0.0f);
    if (w <= 0 || h <= 0 || mask.size() < n) {
        return out;
    }
    std::vector<float> col_dt(n, kDtInf);
    const int max_dim = std::max(w, h);
    std::vector<float> line_in(static_cast<std::size_t>(max_dim), kDtInf);
    std::vector<float> line_out(static_cast<std::size_t>(max_dim), kDtInf);
    std::vector<int> v(static_cast<std::size_t>(max_dim + 1), 0);
    std::vector<float> z(static_cast<std::size_t>(max_dim + 2), 0.0f);

    // Pass 1: 沿列计算 1D 平方距离。
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            const auto idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            line_in[static_cast<std::size_t>(y)] = (mask[idx] != 0) ? kDtInf : 0.0f;
        }
        dt_1d_squared(line_in.data(), h, line_out.data(), v, z);
        for (int y = 0; y < h; ++y) {
            col_dt[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                line_out[static_cast<std::size_t>(y)];
        }
    }

    // Pass 2: 沿行计算 2D 欧氏距离。
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        dt_1d_squared(col_dt.data() + off, w, line_out.data(), v, z);
        for (int x = 0; x < w; ++x) {
            const float d2 = line_out[static_cast<std::size_t>(x)];
            out[off + static_cast<std::size_t>(x)] = (d2 >= kDtInf * 0.5f) ? kDtInf : std::sqrt(std::max(0.0f, d2));
        }
    }
    return out;
}

std::vector<float> box_blur_h(const std::vector<float>& src, int w, int h, int ksize) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (w <= 0 || h <= 0 || ksize <= 1) {
        return src;
    }
    std::vector<float> out(n, 0.0f);
    const int r_lo = ksize / 2;
    const int r_hi = ksize - 1 - r_lo;
    std::vector<double> pref(static_cast<std::size_t>(w + 1), 0.0);
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        pref[0] = 0.0;
        for (int x = 0; x < w; ++x) {
            pref[static_cast<std::size_t>(x + 1)] = pref[static_cast<std::size_t>(x)] + src[off + static_cast<std::size_t>(x)];
        }
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - r_lo);
            const int x1 = std::min(w - 1, x + r_hi);
            out[off + static_cast<std::size_t>(x)] =
                static_cast<float>((pref[static_cast<std::size_t>(x1 + 1)] - pref[static_cast<std::size_t>(x0)]) /
                                   static_cast<double>(x1 - x0 + 1));
        }
    }
    return out;
}

std::vector<float> box_blur_v(const std::vector<float>& src, int w, int h, int ksize) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (w <= 0 || h <= 0 || ksize <= 1) {
        return src;
    }
    std::vector<float> out(n, 0.0f);
    const int r_lo = ksize / 2;
    const int r_hi = ksize - 1 - r_lo;
    std::vector<double> pref(static_cast<std::size_t>(h + 1), 0.0);
    for (int x = 0; x < w; ++x) {
        pref[0] = 0.0;
        for (int y = 0; y < h; ++y) {
            pref[static_cast<std::size_t>(y + 1)] =
                pref[static_cast<std::size_t>(y)] +
                src[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
        }
        for (int y = 0; y < h; ++y) {
            const int y0 = std::max(0, y - r_lo);
            const int y1 = std::min(h - 1, y + r_hi);
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                static_cast<float>((pref[static_cast<std::size_t>(y1 + 1)] - pref[static_cast<std::size_t>(y0)]) /
                                   static_cast<double>(y1 - y0 + 1));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 树木 / 果树 / 建筑识别（对齐 pr/woodcutting-minimap map_objects.py）
// ---------------------------------------------------------------------------

struct TrunkCheckResult {
    bool has_trunk = false;
    bool is_wide_wall = false;
    double dl_val = 0.0;
    double cx_px = 0.0;
    double cy_px = 0.0;
};

// 检测树冠正下方是否存在居中细暗树干核心（球面展平后放松 h_ratio 上限至 0.86，保持宽实心墙拦截）。
TrunkCheckResult detect_trunk_below(const ColorField& f,
                                    const std::vector<float>& bg_l,
                                    const std::vector<std::uint8_t>& local_mask,
                                    const Rect& bbox) {
    TrunkCheckResult res{};
    const int bw = bbox.w;
    const int bh = bbox.h;
    const int y0 = std::min(f.h, bbox.y + std::max(1, bh - 2));
    const int y1 = std::min(f.h, bbox.y + bh + std::max(4, static_cast<int>(std::lround(bh * 0.65))));
    if (y1 - y0 < 2 || bw < 4) {
        return res;
    }
    const int x0 = std::max(0, bbox.x);
    const int x1 = std::min(f.w, bbox.x + bw);
    const int sw = x1 - x0;
    const int sh = y1 - y0;
    if (sw < 4 || sh < 2) {
        return res;
    }

    std::vector<float> sub_bg_vals;
    sub_bg_vals.reserve(static_cast<std::size_t>(sw * sh));
    for (int y = y0; y < y1; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        for (int x = x0; x < x1; ++x) {
            sub_bg_vals.push_back(bg_l[off + static_cast<std::size_t>(x)]);
        }
    }
    float ref_l = static_cast<float>(median_inplace(sub_bg_vals));

    const int pad = std::max(3, static_cast<int>(std::lround(bw * 0.28)));
    std::vector<float> side_vals;
    if (x0 - pad >= 0) {
        for (int y = y0; y < y1; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
            for (int x = x0 - pad; x < x0; ++x) {
                side_vals.push_back(static_cast<float>(f.l_u8[off + static_cast<std::size_t>(x)]));
            }
        }
    }
    if (x1 + pad <= f.w) {
        for (int y = y0; y < y1; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
            for (int x = x1; x < x1 + pad; ++x) {
                side_vals.push_back(static_cast<float>(f.l_u8[off + static_cast<std::size_t>(x)]));
            }
        }
    }
    if (side_vals.size() >= 6u) {
        const float p65 = static_cast<float>(percentile_inplace(side_vals, 65.0));
        ref_l = std::min(ref_l + 18.0f, std::max(ref_l, p65));
    }

    const std::size_t sn = static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh);
    std::vector<float> dl_map(sn, 0.0f);
    std::vector<std::uint8_t> not_canopy(sn, 0);
    std::vector<float> valid_dl;
    valid_dl.reserve(sn);

    for (int ry = 0; ry < sh; ++ry) {
        const int y = y0 + ry;
        const auto foff = static_cast<std::size_t>(y) * static_cast<std::size_t>(f.w);
        const auto soff = static_cast<std::size_t>(ry) * static_cast<std::size_t>(sw);
        for (int rx = 0; rx < sw; ++rx) {
            const int x = x0 + rx;
            const auto fidx = foff + static_cast<std::size_t>(x);
            const auto sidx = soff + static_cast<std::size_t>(rx);
            const bool in_c = (x >= bbox.x && x < bbox.right() && y >= bbox.y && y < bbox.bottom() &&
                               local_mask[static_cast<std::size_t>(y - bbox.y) * static_cast<std::size_t>(bw) +
                                          static_cast<std::size_t>(x - bbox.x)] != 0);
            const float bgv = bg_l[fidx];
            const float lv = static_cast<float>(f.l_u8[fidx]);
            const float dl = std::max(bgv - lv, std::min(ref_l, bgv + 18.0f) - lv);
            dl_map[sidx] = dl;
            if (!in_c) {
                not_canopy[sidx] = 1;
                valid_dl.push_back(dl);
            }
        }
    }
    if (valid_dl.size() < 4u) {
        return res;
    }

    const float peak_dl = static_cast<float>(percentile_inplace(valid_dl, 95.0));
    const float dl_thresh = std::max(std::max(20.0f, std::min(34.0f, ref_l * 0.24f)), peak_dl * 0.52f);
    std::vector<std::uint8_t> dark(sn, 0);
    for (std::size_t i = 0; i < sn; ++i) {
        if (not_canopy[i] != 0 && dl_map[i] >= dl_thresh) {
            dark[i] = 1;
        }
    }

    const LabeledCC cc = connected_components_8(dark, sw, sh);
    if (cc.stats.empty()) {
        return res;
    }

    const double mid_x = static_cast<double>(sw) * 0.5;
    const int max_ty = std::max(3, static_cast<int>(std::lround(bh * 0.25)));
    double best_score = -1.0;
    int best_cid = -1;
    double best_offset = 0.0;

    for (std::size_t i = 0; i < cc.stats.size(); ++i) {
        const auto& st = cc.stats[i];
        if (st.area < 4 || st.y > max_ty) {
            continue;
        }
        const double offset_ratio = std::abs(st.cx - mid_x) / static_cast<double>(std::max(1, bw));
        if (offset_ratio > 0.34) {
            continue;
        }
        const double score = static_cast<double>(st.area) * (1.0 - offset_ratio);
        if (score > best_score) {
            best_score = score;
            best_cid = static_cast<int>(i + 1u);
            best_offset = offset_ratio;
        }
    }
    if (best_cid < 0) {
        return res;
    }

    const auto& st = cc.stats[static_cast<std::size_t>(best_cid - 1)];
    std::vector<float> cc_dls;
    cc_dls.reserve(static_cast<std::size_t>(st.area));
    for (std::size_t i = 0; i < sn; ++i) {
        if (cc.labels[i] == best_cid) {
            cc_dls.push_back(dl_map[i]);
        }
    }
    const double dl_val = percentile_inplace(cc_dls, 75.0);
    const double w_ratio = static_cast<double>(st.w) / static_cast<double>(std::max(1, bw));
    const double h_ratio = static_cast<double>(st.h) / static_cast<double>(std::max(1, bh));
    const double fill_ratio = static_cast<double>(st.area) / static_cast<double>(std::max(1, st.w * st.h));

    res.is_wide_wall = (w_ratio >= 0.96 && h_ratio >= 0.58 && fill_ratio >= 0.72);
    res.has_trunk = (!res.is_wide_wall) &&
                    (w_ratio >= 0.16 && w_ratio <= 1.0) &&
                    (h_ratio >= 0.09 && h_ratio <= 0.86) &&
                    (best_offset <= 0.28) &&
                    (dl_val >= 22.0);
    res.dl_val = dl_val;
    res.cx_px = static_cast<double>(x0) + st.cx;
    res.cy_px = static_cast<double>(y0) + st.cy;
    return res;
}

// 检测绿顶坡屋顶中部的亮色横屋脊带（L_row - L_med >= 26 且覆盖 >= 70% 宽）。
bool has_bright_roof_ridge(const ColorField& f,
                           const std::vector<std::uint8_t>& local_mask,
                           const Rect& bbox) {
    const int bw = bbox.w;
    const int bh = bbox.h;
    if (std::min(bw, bh) < 16 ||
        static_cast<double>(std::max(bw, bh)) / static_cast<double>(std::min(bw, bh)) < 1.28) {
        return false;
    }
    std::vector<float> vals;
    vals.reserve(static_cast<std::size_t>(bw * bh));
    for (int r = 0; r < bh; ++r) {
        const auto foff = static_cast<std::size_t>(bbox.y + r) * static_cast<std::size_t>(f.w);
        const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(bw);
        for (int c = 0; c < bw; ++c) {
            if (local_mask[moff + static_cast<std::size_t>(c)] != 0) {
                vals.push_back(static_cast<float>(f.l_u8[foff + static_cast<std::size_t>(bbox.x + c)]));
            }
        }
    }
    if (vals.size() < 40u) {
        return false;
    }
    const double med_l = median_inplace(vals);
    const int r0 = std::max(1, bh / 6);
    const int r1 = std::min(bh - 1, bh - bh / 6);
    const int min_row_cnt = std::max(8, static_cast<int>(bw * 0.7));
    for (int r = r0; r < r1; ++r) {
        const auto foff = static_cast<std::size_t>(bbox.y + r) * static_cast<std::size_t>(f.w);
        const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(bw);
        int cnt = 0;
        double sum = 0.0;
        for (int c = 0; c < bw; ++c) {
            if (local_mask[moff + static_cast<std::size_t>(c)] != 0) {
                ++cnt;
                sum += static_cast<double>(f.l_u8[foff + static_cast<std::size_t>(bbox.x + c)]);
            }
        }
        if (cnt >= min_row_cnt && (sum / static_cast<double>(cnt)) - med_l >= 26.0) {
            return true;
        }
    }
    return false;
}

struct FruitScoreResult {
    bool is_fruit = false;
    double combo = 0.0;
    double da_p95 = 0.0;
    int dot_count = 0;
};

// 填洞后内缩树冠 ROI 掩膜归一化 DoG(a*) + 0.08 * p95(|Laplacian_3x3(L)|) + 蓝/紫/黄果兜底判据。
FruitScoreResult score_fruit_spots(const ColorField& f,
                                   const std::vector<std::uint8_t>& local_mask,
                                   const Rect& bbox,
                                   double canopy_px,
                                   const ClassicalDetectorConfig& cfg) {
    FruitScoreResult out{};
    const int x0 = std::max(0, bbox.x - 2);
    const int y0 = std::max(0, bbox.y - 2);
    const int x1 = std::min(f.w, bbox.x + bbox.w + 2);
    const int y1 = std::min(f.h, bbox.y + bbox.h + 2);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw < 5 || ch < 5) {
        return out;
    }

    const std::size_t cn = static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch);
    std::vector<std::uint8_t> crop_raw(cn, 0);
    for (int r = 0; r < bbox.h; ++r) {
        const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(bbox.w);
        const auto coff = static_cast<std::size_t>(bbox.y - y0 + r) * static_cast<std::size_t>(cw) +
                          static_cast<std::size_t>(bbox.x - x0);
        for (int c = 0; c < bbox.w; ++c) {
            if (local_mask[moff + static_cast<std::size_t>(c)] != 0) {
                crop_raw[coff + static_cast<std::size_t>(c)] = 1;
            }
        }
    }
    const std::vector<std::uint8_t> crop_m = fill_external_holes(crop_raw, cw, ch);

    const double scale_f = std::clamp(canopy_px / 24.0, 0.5, 2.0);
    const std::vector<std::uint8_t> m_int = erode_shape_strict_u8(crop_m, cw, ch, 3, false);
    const int k_roi = std::max(5, static_cast<int>(std::lround(7.0 * scale_f)) | 1);
    std::vector<std::uint8_t> roi = erode_shape_strict_u8(crop_m, cw, ch, k_roi, true);

    auto count_nz = [](const std::vector<std::uint8_t>& v) {
        int c = 0;
        for (std::uint8_t b : v) c += (b != 0) ? 1 : 0;
        return c;
    };
    int roi_cnt = count_nz(roi);
    if (roi_cnt < 16) {
        roi = m_int;
        roi_cnt = count_nz(roi);
    }
    if (roi_cnt < 9) {
        return out;
    }

    std::vector<float> mf(cn, 0.0f);
    std::vector<float> a_mul(cn, 0.0f);
    std::vector<float> b_mul(cn, 0.0f);
    std::vector<float> l_crop(cn, 0.0f);
    for (int y = 0; y < ch; ++y) {
        const auto foff = static_cast<std::size_t>(y0 + y) * static_cast<std::size_t>(f.w);
        const auto coff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
        for (int x = 0; x < cw; ++x) {
            const auto fidx = foff + static_cast<std::size_t>(x0 + x);
            const auto cidx = coff + static_cast<std::size_t>(x);
            l_crop[cidx] = f.l_cie[fidx];
            if (m_int[cidx] != 0) {
                mf[cidx] = 1.0f;
                a_mul[cidx] = f.a_cie[fidx];
                b_mul[cidx] = f.b_cie[fidx];
            }
        }
    }

    const double sig_s = std::max(0.5, 0.6 * scale_f);
    const double sig_l = std::max(1.8, 2.4 * scale_f);
    const auto den_s = gaussian_blur_1d_sep(mf, cw, ch, sig_s);
    const auto den_l = gaussian_blur_1d_sep(mf, cw, ch, sig_l);
    const auto num_sa = gaussian_blur_1d_sep(a_mul, cw, ch, sig_s);
    const auto num_la = gaussian_blur_1d_sep(a_mul, cw, ch, sig_l);

    std::vector<float> da_pos_vals;
    da_pos_vals.reserve(static_cast<std::size_t>(roi_cnt));
    std::vector<float> da_diff(cn, 0.0f);
    for (std::size_t i = 0; i < cn; ++i) {
        const float sa = num_sa[i] / (den_s[i] + 1e-6f);
        const float la = num_la[i] / (den_l[i] + 1e-6f);
        da_diff[i] = sa - la;
        if (roi[i] != 0) {
            da_pos_vals.push_back(std::max(0.0f, da_diff[i]));
        }
    }
    const double da_p95 = percentile_inplace(da_pos_vals, 95.0);

    // 与 cv2.Laplacian(L, CV_32F, ksize=3) 一致：核为 [2,0,2; 0,-8,0; 2,0,2]。
    const std::vector<std::uint8_t> m_lap_er = erode_shape_strict_u8(m_int, cw, ch, 3, false);
    std::vector<std::uint8_t> m_lap(cn, 0);
    int lap_cnt = 0;
    for (std::size_t i = 0; i < cn; ++i) {
        if (m_lap_er[i] != 0 && roi[i] != 0) {
            m_lap[i] = 1;
            ++lap_cnt;
        }
    }
    if (lap_cnt < 6) {
        m_lap = roi;
    }
    std::vector<float> lap_vals;
    lap_vals.reserve(static_cast<std::size_t>(roi_cnt));
    for (int y = 0; y < ch; ++y) {
        const int ym = std::max(0, y - 1);
        const int yp = std::min(ch - 1, y + 1);
        for (int x = 0; x < cw; ++x) {
            const auto cidx = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(x);
            if (m_lap[cidx] == 0) continue;
            const int xm = std::max(0, x - 1);
            const int xp = std::min(cw - 1, x + 1);
            const float tl = l_crop[static_cast<std::size_t>(ym) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(xm)];
            const float tr = l_crop[static_cast<std::size_t>(ym) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(xp)];
            const float bl = l_crop[static_cast<std::size_t>(yp) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(xm)];
            const float br = l_crop[static_cast<std::size_t>(yp) * static_cast<std::size_t>(cw) + static_cast<std::size_t>(xp)];
            const float lap = 2.0f * (tl + tr + bl + br) - 8.0f * l_crop[cidx];
            lap_vals.push_back(std::abs(lap));
        }
    }
    const double combo = da_p95 + 0.08 * percentile_inplace(lap_vals, 95.0);
    out.combo = combo;
    out.da_p95 = da_p95;

    // 统计斑点连通数，既用于蓝/紫/黄果兜底判据，也填充 MapObject::dot_count。
    const auto num_sb = gaussian_blur_1d_sep(b_mul, cw, ch, sig_s);
    const auto num_lb = gaussian_blur_1d_sep(b_mul, cw, ch, sig_l);
    std::vector<std::uint8_t> spot_mask(cn, 0);
    std::vector<float> dc_roi_vals;
    dc_roi_vals.reserve(static_cast<std::size_t>(roi_cnt));
    float dc_max = 0.0f;
    for (std::size_t i = 0; i < cn; ++i) {
        if (roi[i] == 0) continue;
        const float db = (num_sb[i] / (den_s[i] + 1e-6f)) - (num_lb[i] / (den_l[i] + 1e-6f));
        const float dc = std::hypot(da_diff[i], db);
        dc_roi_vals.push_back(dc);
        dc_max = std::max(dc_max, dc);
        if (dc >= 5.0f) {
            spot_mask[i] = 1;
        }
    }
    const LabeledCC sp_cc = connected_components_8(spot_mask, cw, ch);
    const int max_spot_a = std::max(12, static_cast<int>(std::lround(0.14 * static_cast<double>(std::max(1, roi_cnt)))));
    int valid_spots = 0;
    for (const auto& st : sp_cc.stats) {
        if (st.area >= 2 && st.area <= max_spot_a) {
            ++valid_spots;
        }
    }
    const double dc_p95 = percentile_inplace(dc_roi_vals, 95.0);

    if (combo >= cfg.fruit_combo_thresh && da_p95 >= cfg.fruit_da_thresh) {
        out.is_fruit = true;
        out.dot_count = std::max(valid_spots, cfg.min_fruit_dots);
        return out;
    }
    if (valid_spots >= std::max(2, cfg.min_fruit_dots) && dc_max >= 8.0f && dc_p95 >= 3.8) {
        out.is_fruit = true;
        out.combo = std::max(combo, dc_p95);
        out.dot_count = valid_spots;
        return out;
    }
    out.dot_count = valid_spots;
    return out;
}

// 距离变换局部极大值 + 分水岭，失败时对紧贴单树宽横/竖排做长轴等距切分。
std::vector<std::vector<std::uint8_t>> try_split_cluster(const std::vector<std::uint8_t>& sub_mask,
                                                         int sw,
                                                         int sh,
                                                         double canopy_px) {
    if (sw <= 0 || sh <= 0) {
        return {};
    }
    // 四周补 1 像素 0 边框，确保贴裁剪边的树冠像素到边界距离准确。
    const int pw = sw + 2;
    const int ph = sh + 2;
    std::vector<std::uint8_t> padded(static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph), 0);
    for (int y = 0; y < sh; ++y) {
        const auto soff = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
        const auto poff = static_cast<std::size_t>(y + 1) * static_cast<std::size_t>(pw) + 1u;
        for (int x = 0; x < sw; ++x) {
            padded[poff + static_cast<std::size_t>(x)] = sub_mask[soff + static_cast<std::size_t>(x)];
        }
    }
    const std::vector<float> pdist = distance_transform_l2(padded, pw, ph);
    const std::size_t sn = static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh);
    std::vector<float> dist(sn, 0.0f);
    float max_d = 0.0f;
    for (int y = 0; y < sh; ++y) {
        const auto soff = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
        const auto poff = static_cast<std::size_t>(y + 1) * static_cast<std::size_t>(pw) + 1u;
        for (int x = 0; x < sw; ++x) {
            const float d = (sub_mask[soff + static_cast<std::size_t>(x)] != 0)
                                ? pdist[poff + static_cast<std::size_t>(x)]
                                : 0.0f;
            dist[soff + static_cast<std::size_t>(x)] = d;
            max_d = std::max(max_d, d);
        }
    }
    if (max_d < static_cast<float>(std::max(4.0, canopy_px * 0.25))) {
        return {};
    }

    const int k_peak = std::max(5, static_cast<int>(std::lround(canopy_px * 0.65)) | 1);
    const int rad = k_peak / 2;
    const float peak_min = std::max(4.5f, max_d * 0.52f);
    std::vector<std::uint8_t> peaks(sn, 0);
    for (int y = 0; y < sh; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
        for (int x = 0; x < sw; ++x) {
            const float dv = dist[off + static_cast<std::size_t>(x)];
            if (dv < peak_min) continue;
            bool is_max = true;
            const int ny0 = std::max(0, y - rad);
            const int ny1 = std::min(sh - 1, y + rad);
            const int nx0 = std::max(0, x - rad);
            const int nx1 = std::min(sw - 1, x + rad);
            for (int ny = ny0; ny <= ny1 && is_max; ++ny) {
                const auto noff = static_cast<std::size_t>(ny) * static_cast<std::size_t>(sw);
                for (int nx = nx0; nx <= nx1; ++nx) {
                    if (dist[noff + static_cast<std::size_t>(nx)] > dv) {
                        is_max = false;
                        break;
                    }
                }
            }
            if (is_max) {
                peaks[off + static_cast<std::size_t>(x)] = 1;
            }
        }
    }

    const LabeledCC pk_cc = connected_components_8(peaks, sw, sh);
    std::vector<Point> seeds;
    const double min_sep = canopy_px * 0.70;
    for (const auto& st : pk_cc.stats) {
        const int sx = std::clamp(static_cast<int>(std::lround(st.cx)), 0, sw - 1);
        const int sy = std::clamp(static_cast<int>(std::lround(st.cy)), 0, sh - 1);
        bool ok = true;
        for (const Point& o : seeds) {
            if (std::hypot(static_cast<double>(sx - o.x), static_cast<double>(sy - o.y)) < min_sep) {
                ok = false;
                break;
            }
        }
        if (ok) {
            seeds.push_back({sx, sy});
        }
    }

    if (seeds.size() < 2u) {
        // 矩形紧贴的竖/横排单树宽连片树冠距离脊平坦时，沿长轴等距切分回单棵树。
        const double short_s = static_cast<double>(std::min(sh, sw));
        const double long_s = static_cast<double>(std::max(sh, sw));
        if (short_s <= 1.38 * canopy_px && long_s >= 1.75 * canopy_px &&
            contour_solidity(sub_mask, sw, sh) >= 0.72) {
            const int k_seg = std::clamp(static_cast<int>(std::lround(long_s / std::max(8.0, canopy_px))), 2, 6);
            const double seg_len = long_s / static_cast<double>(k_seg);
            if (seg_len >= 0.68 * canopy_px && seg_len <= 1.38 * canopy_px) {
                const int min_a = std::max(16, static_cast<int>(std::lround(0.45 * canopy_px * canopy_px)));
                std::vector<std::vector<std::uint8_t>> parts_eq;
                parts_eq.reserve(static_cast<std::size_t>(k_seg));
                for (int s = 0; s < k_seg; ++s) {
                    const int c0 = static_cast<int>(std::lround(long_s * static_cast<double>(s) / static_cast<double>(k_seg)));
                    const int c1 = static_cast<int>(std::lround(long_s * static_cast<double>(s + 1) / static_cast<double>(k_seg)));
                    std::vector<std::uint8_t> pm(sn, 0);
                    int cnt = 0;
                    if (sh >= sw) {
                        for (int y = std::max(0, c0); y < std::min(sh, c1); ++y) {
                            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
                            for (int x = 0; x < sw; ++x) {
                                if (sub_mask[off + static_cast<std::size_t>(x)] != 0) {
                                    pm[off + static_cast<std::size_t>(x)] = 1;
                                    ++cnt;
                                }
                            }
                        }
                    } else {
                        for (int y = 0; y < sh; ++y) {
                            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
                            for (int x = std::max(0, c0); x < std::min(sw, c1); ++x) {
                                if (sub_mask[off + static_cast<std::size_t>(x)] != 0) {
                                    pm[off + static_cast<std::size_t>(x)] = 1;
                                    ++cnt;
                                }
                            }
                        }
                    }
                    if (cnt < min_a) {
                        return {};
                    }
                    parts_eq.push_back(std::move(pm));
                }
                return parts_eq;
            }
        }
        return {};
    }

    // 优先队列标记分水岭（按距离变换从高到低泛洪分割）。
    struct WsNode {
        float prio = 0.0f; // 越小越先扩展（max_d - dist）
        int idx = 0;
        int label = 0;
        bool operator>(const WsNode& rhs) const { return prio > rhs.prio; }
    };
    std::vector<int> markers(sn, 0);
    std::priority_queue<WsNode, std::vector<WsNode>, std::greater<WsNode>> pq;
    for (std::size_t i = 0; i < seeds.size(); ++i) {
        const int idx = seeds[i].y * sw + seeds[i].x;
        markers[static_cast<std::size_t>(idx)] = static_cast<int>(i + 1u);
        pq.push({max_d - dist[static_cast<std::size_t>(idx)], idx, static_cast<int>(i + 1u)});
    }
    static constexpr int kDx4[4] = {1, -1, 0, 0};
    static constexpr int kDy4[4] = {0, 0, 1, -1};
    while (!pq.empty()) {
        const WsNode cur = pq.top();
        pq.pop();
        const int cx = cur.idx % sw;
        const int cy = cur.idx / sw;
        for (int d = 0; d < 4; ++d) {
            const int nx = cx + kDx4[d];
            const int ny = cy + kDy4[d];
            if (nx < 0 || ny < 0 || nx >= sw || ny >= sh) continue;
            const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(nx);
            if (sub_mask[nidx] == 0 || markers[nidx] != 0) continue;
            markers[nidx] = cur.label;
            pq.push({max_d - dist[nidx], static_cast<int>(nidx), cur.label});
        }
    }

    std::vector<std::vector<std::uint8_t>> parts;
    for (std::size_t i = 0; i < seeds.size(); ++i) {
        const int lbl = static_cast<int>(i + 1u);
        std::vector<std::uint8_t> pm(sn, 0);
        int cnt = 0;
        for (std::size_t k = 0; k < sn; ++k) {
            if (sub_mask[k] != 0 && markers[k] == lbl) {
                pm[k] = 1;
                ++cnt;
            }
        }
        if (cnt >= 16) {
            parts.push_back(std::move(pm));
        }
    }
    return (parts.size() >= 2u) ? parts : std::vector<std::vector<std::uint8_t>>{};
}

double estimate_canopy_scale(const std::vector<std::uint8_t>& canopy_mask,
                             int w,
                             int h,
                             double base_px) {
    const double base = std::max(10.0, base_px);
    const LabeledCC cc = connected_components_8(canopy_mask, w, h);
    const double lo_a = (base * 0.55) * (base * 0.55);
    const double hi_a = (base * 1.45) * (base * 1.45);
    std::vector<float> sizes;
    for (std::size_t i = 0; i < cc.stats.size(); ++i) {
        const auto& st = cc.stats[i];
        const double area = static_cast<double>(st.area);
        if (area < lo_a || area > hi_a || std::min(st.w, st.h) < 8) {
            continue;
        }
        const double ar = static_cast<double>(st.w) / static_cast<double>(std::max(1, st.h));
        if (ar < 0.80 || ar > 1.25) {
            continue;
        }
        const int cid = static_cast<int>(i + 1u);
        std::vector<std::uint8_t> sub(static_cast<std::size_t>(st.w * st.h), 0);
        for (int r = 0; r < st.h; ++r) {
            const auto loff = static_cast<std::size_t>(st.y + r) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(st.x);
            const auto soff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
            for (int c = 0; c < st.w; ++c) {
                if (cc.labels[loff + static_cast<std::size_t>(c)] == cid) {
                    sub[soff + static_cast<std::size_t>(c)] = 1;
                }
            }
        }
        if (contour_solidity(sub, st.w, st.h) >= 0.88) {
            sizes.push_back(static_cast<float>(std::sqrt(area)));
        }
    }
    if (sizes.size() >= 4u) {
        const double med = median_inplace(sizes);
        return std::clamp(med, std::max(10.0, base * 0.58), base * 1.32);
    }
    return base;
}

// ---------------------------------------------------------------------------
// 地形分层：水域/深海/瀑布/木桥 + 四向相对悬崖（对齐 weighted_grid.py）
// ---------------------------------------------------------------------------

void extract_water_and_bridge(const ColorField& f,
                              const std::vector<std::uint8_t>& bldg_mask,
                              std::vector<std::uint8_t>& out_water,
                              std::vector<std::uint8_t>& out_bridge) {
    const int w = f.w;
    const int h = f.h;
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> water_init(n, 0);
    std::vector<std::uint8_t> brown_init(n, 0);

    for (std::size_t i = 0; i < n; ++i) {
        const bool non_bldg = (bldg_mask[i] == 0);
        const std::uint8_t hh = f.h_u8[i];
        const std::uint8_t ss = f.s_u8[i];
        const std::uint8_t vv = f.v_u8[i];
        const std::uint8_t aa = f.a_u8[i];
        const std::uint8_t bb = f.b_u8[i];

        // 河流高饱和（排除极亮中低饱和雪地蓝影与河东青屋）+ 外圈深蓝/暗海（修复 V<45 暗海并排除内陆蓝影）。
        const bool river_raw = non_bldg && hh >= 72 && hh <= 122 && ss >= 122 && vv >= 45 &&
                               aa <= 116 && !(vv >= 210 && ss < 185);
        const bool deep_ocean = non_bldg && f.valid[i] != 0 && hh >= 92 && hh <= 125 && vv >= 8 &&
                                aa <= 130 && ((ss >= 165 && vv <= 145) || (ss >= 195 && vv <= 185));
        if (river_raw || deep_ocean) {
            water_init[i] = 1;
        }
        if (hh >= 9 && hh <= 26 && ss >= 68 && vv >= 72 && aa >= 122 && bb >= 138) {
            brown_init[i] = 1;
        }
    }

    const std::vector<std::uint8_t> water_raw = morph_open_u8(morph_close_u8(water_init, w, h, 3), w, h, 3);
    const std::vector<std::uint8_t> brown_raw = morph_close_u8(brown_init, w, h, 3);

    out_bridge.assign(n, 0);
    const bool any_water = std::any_of(water_raw.begin(), water_raw.end(), [](std::uint8_t v) { return v != 0; });
    const bool any_brown = std::any_of(brown_raw.begin(), brown_raw.end(), [](std::uint8_t v) { return v != 0; });
    if (any_water && any_brown) {
        const std::vector<std::uint8_t> water_near = dilate_rect_u8(water_raw, w, h, 11);
        const LabeledCC bcc = connected_components_8(brown_raw, w, h);
        auto has_water_rect = [&](int x0, int y0, int x1, int y1) -> bool {
            x0 = std::clamp(x0, 0, w);
            x1 = std::clamp(x1, 0, w);
            y0 = std::clamp(y0, 0, h);
            y1 = std::clamp(y1, 0, h);
            for (int y = y0; y < y1; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = x0; x < x1; ++x) {
                    if (water_raw[off + static_cast<std::size_t>(x)] != 0) {
                        return true;
                    }
                }
            }
            return false;
        };
        for (std::size_t i = 0; i < bcc.stats.size(); ++i) {
            const auto& st = bcc.stats[i];
            if (st.area < 36 || st.area > 8000) {
                continue;
            }
            const int cid = static_cast<int>(i + 1u);
            int near_cnt = 0;
            std::vector<float> s_vals;
            s_vals.reserve(static_cast<std::size_t>(st.area));
            for (int y = st.y; y < st.y + st.h; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = st.x; x < st.x + st.w; ++x) {
                    const auto idx = off + static_cast<std::size_t>(x);
                    if (bcc.labels[idx] == cid) {
                        if (water_near[idx] != 0) ++near_cnt;
                        s_vals.push_back(static_cast<float>(f.s_u8[idx]));
                    }
                }
            }
            const double near_ratio = static_cast<double>(near_cnt) / static_cast<double>(std::max(1, st.area));
            if (near_ratio < 0.30 || median_inplace(s_vals) < 75.0) {
                continue;
            }
            const bool top_w = has_water_rect(st.x, st.y - 6, st.x + st.w, st.y);
            const bool bot_w = has_water_rect(st.x, st.y + st.h, st.x + st.w, st.y + st.h + 6);
            const bool lft_w = has_water_rect(st.x - 6, st.y, st.x, st.y + st.h);
            const bool rgt_w = has_water_rect(st.x + st.w, st.y, st.x + st.w + 6, st.y + st.h);
            const double ar = static_cast<double>(std::max(st.w, st.h)) /
                              static_cast<double>(std::max(1, std::min(st.w, st.h)));
            if ((top_w && bot_w) || (lft_w && rgt_w) || (ar >= 1.8 && near_ratio >= 0.55)) {
                for (int y = st.y; y < st.y + st.h; ++y) {
                    const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                    for (int x = st.x; x < st.x + st.w; ++x) {
                        const auto idx = off + static_cast<std::size_t>(x);
                        if (bcc.labels[idx] == cid) {
                            out_bridge[idx] = 1;
                        }
                    }
                }
            }
        }
    }
    const bool any_bridge = std::any_of(out_bridge.begin(), out_bridge.end(), [](std::uint8_t v) { return v != 0; });
    if (any_bridge) {
        out_bridge = dilate_rect_u8(out_bridge, w, h, 5);
    }

    // 16 步受限测地瀑布暗水面生长（严格保护 non_bldg 与 ~bridge_mask）。
    std::vector<std::uint8_t> grown(n, 0);
    std::vector<std::uint8_t> cand_w(n, 0);
    bool any_grown = false;
    bool any_cand = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (water_raw[i] != 0 && out_bridge[i] == 0) {
            grown[i] = 1;
            any_grown = true;
        }
        if (f.valid[i] != 0 && bldg_mask[i] == 0 && out_bridge[i] == 0 &&
            f.h_u8[i] >= 90 && f.h_u8[i] <= 116 && f.s_u8[i] >= 65 && f.v_u8[i] >= 20 &&
            f.l_u8[i] <= 185 && f.a_u8[i] <= 123) {
            cand_w[i] = 1;
            any_cand = true;
        }
    }
    if (any_grown && any_cand) {
        for (int step = 0; step < 16; ++step) {
            const std::vector<std::uint8_t> dil = dilate_rect_u8(grown, w, h, 3);
            bool changed = false;
            for (std::size_t i = 0; i < n; ++i) {
                if (grown[i] == 0 && dil[i] != 0 && cand_w[i] != 0) {
                    grown[i] = 1;
                    changed = true;
                }
            }
            if (!changed) {
                break;
            }
        }
    }
    out_water.assign(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (grown[i] != 0 && out_bridge[i] == 0) {
            out_water[i] = 1;
        }
    }
}

void detect_cliffs_relative(const ColorField& f,
                            const std::vector<std::uint8_t>& exclude_mask,
                            double single_tier_px,
                            double cliff_dl_thresh,
                            std::vector<std::uint8_t>& out_cliff1,
                            std::vector<std::uint8_t>& out_cliff_high) {
    const int w = f.w;
    const int h = f.h;
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out_cliff1.assign(n, 0);
    out_cliff_high.assign(n, 0);
    if (w <= 2 || h <= 2) {
        return;
    }

    std::vector<float> ll_f(n, 0.0f);
    std::vector<std::uint8_t> warm_flat(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        ll_f[i] = static_cast<float>(f.l_u8[i]);
        // 排除暖米灰亮广场平地面，避免浅色地砖接缝误标陡崖。
        if (f.h_u8[i] <= 26 && f.b_u8[i] >= 130 && f.l_u8[i] >= 115) {
            warm_flat[i] = 1;
        }
    }

    const std::vector<float> l_f = box_blur_h(ll_f, w, h, 5);
    auto vertical_refs = [&](int shift_px, int band, std::vector<float>& abv, std::vector<float>& bel) {
        const int sh = std::clamp(shift_px, 1, std::max(1, h - 1));
        const std::vector<float> vavg = box_blur_v(l_f, w, h, std::max(1, band));
        abv = l_f;
        bel = l_f;
        for (int y = sh; y < h; ++y) {
            const auto dst_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            const auto src_off = static_cast<std::size_t>(y - sh) * static_cast<std::size_t>(w);
            std::copy_n(vavg.data() + src_off, w, abv.data() + dst_off);
        }
        for (int y = 0; y < h - sh; ++y) {
            const auto dst_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            const auto src_off = static_cast<std::size_t>(y + sh) * static_cast<std::size_t>(w);
            std::copy_n(vavg.data() + src_off, w, bel.data() + dst_off);
        }
    };

    const int d1 = std::max(2, static_cast<int>(std::lround(single_tier_px * 0.45)));
    const int d2 = std::max(d1 + 2, static_cast<int>(std::lround(single_tier_px * 1.35)));
    std::vector<float> abv_s, bel_s, abv_l, bel_l;
    vertical_refs((d1 + d2) / 2, d2 - d1 + 1, abv_s, bel_s);
    vertical_refs(static_cast<int>(std::lround(single_tier_px * 2.1)),
                  std::max(3, static_cast<int>(std::lround(single_tier_px * 0.8))),
                  abv_l, bel_l);

    const float thr = static_cast<float>(cliff_dl_thresh);
    std::vector<std::uint8_t> dark_band(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (exclude_mask[i] != 0 || warm_flat[i] != 0 || f.s_u8[i] > 68) {
            continue;
        }
        const float dl_up = std::max(abv_s[i], abv_l[i]) - l_f[i];
        const float dl_dn = std::max(bel_s[i], bel_l[i]) - l_f[i];
        if ((dl_up >= thr && dl_dn >= thr * 0.38f) ||
            (dl_dn >= thr && dl_up >= thr * 0.38f) ||
            (dl_up >= thr * 1.55f)) {
            dark_band[i] = 1;
        }
    }

    const int min_cc = std::max(10, static_cast<int>(std::lround(single_tier_px * 1.5)));
    const LabeledCC vcc = connected_components_8(dark_band, w, h);
    std::vector<std::uint8_t> cleaned(n, 0);
    bool any_clean = false;
    for (std::size_t i = 0; i < vcc.stats.size(); ++i) {
        if (vcc.stats[i].area < min_cc) continue;
        const int cid = static_cast<int>(i + 1u);
        const auto& st = vcc.stats[i];
        for (int y = st.y; y < st.y + st.h; ++y) {
            const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = st.x; x < st.x + st.w; ++x) {
                if (vcc.labels[off + static_cast<std::size_t>(x)] == cid) {
                    cleaned[off + static_cast<std::size_t>(x)] = 1;
                    any_clean = true;
                }
            }
        }
    }

    // 水平相对降亮侧崖分支：捕获朝东/朝西高饱和冷蓝竖直侧崖（免疫右侧暗角）。
    const std::vector<float> l_v5 = box_blur_v(ll_f, w, h, 5);
    const int sh_h = std::max(4, std::min(std::max(1, w - 1),
                                          static_cast<int>(std::lround(single_tier_px * 1.33))));
    const std::vector<float> havg = box_blur_h(l_v5, w, h, 9);
    std::vector<std::uint8_t> side_raw(n, 0);
    bool any_side_raw = false;
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (exclude_mask[idx] != 0 || warm_flat[idx] != 0) continue;
            if (f.l_u8[idx] >= 200 || f.h_u8[idx] < 102 || f.h_u8[idx] > 136 ||
                f.s_u8[idx] < 68 || f.a_u8[idx] < 124 || f.b_u8[idx] > 116) {
                continue;
            }
            const float l_ref = (x >= sh_h) ? havg[off + static_cast<std::size_t>(x - sh_h)] : l_v5[idx];
            const float r_ref = (x + sh_h < w) ? havg[off + static_cast<std::size_t>(x + sh_h)] : l_v5[idx];
            const float dl_horz = std::max(l_ref - l_v5[idx], r_ref - l_v5[idx]);
            if (dl_horz >= 20.0f) {
                side_raw[idx] = 1;
                any_side_raw = true;
            }
        }
    }
    if (any_side_raw) {
        const LabeledCC scc = connected_components_8(side_raw, w, h);
        for (std::size_t i = 0; i < scc.stats.size(); ++i) {
            const auto& st = scc.stats[i];
            if (st.area < 80 || st.w < 7 || st.h < 14) continue;
            const int cid = static_cast<int>(i + 1u);
            for (int y = st.y; y < st.y + st.h; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = st.x; x < st.x + st.w; ++x) {
                    if (scc.labels[off + static_cast<std::size_t>(x)] == cid) {
                        out_cliff_high[off + static_cast<std::size_t>(x)] = 1;
                    }
                }
            }
        }
    }

    if (!any_clean) {
        return;
    }
    // 垂直连续暗带高度 > 1.225 * single_tier_px（9px 时 ≈ 11.025px）归为多层陡崖 CliffHigh，否则 1 层 Cliff1。
    const double v_thr = std::max(3.0, single_tier_px * 1.225);
    for (int x = 0; x < w; ++x) {
        int y = 0;
        while (y < h) {
            while (y < h && cleaned[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)] == 0) {
                ++y;
            }
            if (y >= h) break;
            const int y0 = y;
            while (y < h && cleaned[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)] != 0) {
                ++y;
            }
            const int run_len = y - y0;
            const bool is_high = static_cast<double>(run_len) > v_thr;
            for (int ry = y0; ry < y; ++ry) {
                const auto idx = static_cast<std::size_t>(ry) * static_cast<std::size_t>(w) +
                                 static_cast<std::size_t>(x);
                if (is_high || out_cliff_high[idx] != 0) {
                    out_cliff_high[idx] = 1;
                } else {
                    out_cliff1[idx] = 1;
                }
            }
        }
    }
}

void split_narrow_and_wide_water(const std::vector<std::uint8_t>& water_mask,
                                 const std::vector<std::uint8_t>& cliff_mask,
                                 const std::vector<std::uint8_t>& valid_mask,
                                 bool has_invalid,
                                 int w,
                                 int h,
                                 double max_jump_river_px,
                                 double single_tier_px,
                                 std::vector<std::uint8_t>& out_narrow,
                                 std::vector<std::uint8_t>& out_wide) {
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out_narrow.assign(n, 0);
    out_wide.assign(n, 0);
    const bool any_water = std::any_of(water_mask.begin(), water_mask.end(), [](std::uint8_t v) { return v != 0; });
    if (!any_water) {
        return;
    }

    const double half_w = std::max(1.0, max_jump_river_px * 0.5);
    const int pad = std::max(2, static_cast<int>(std::ceil(half_w * 1.25)));

    // 将贴边水域外延进黑色无效边框（~valid_mask），防止斜边裁切导致宽河端头误判可跳窄河。
    std::vector<std::uint8_t> dt_src = water_mask;
    if (has_invalid) {
        for (int step = 0; step < pad; ++step) {
            const std::vector<std::uint8_t> dil = dilate_rect_u8(dt_src, w, h, 3);
            bool changed = false;
            for (std::size_t i = 0; i < n; ++i) {
                if (dt_src[i] == 0 && dil[i] != 0 && valid_mask[i] == 0) {
                    dt_src[i] = 1;
                    changed = true;
                }
            }
            if (!changed) break;
        }
    }

    // BORDER_REPLICATE 外延后执行精确 2D L2 Felzenszwalb 距离变换。
    const int pw = w + 2 * pad;
    const int ph = h + 2 * pad;
    std::vector<std::uint8_t> padded(static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph), 0);
    for (int py = 0; py < ph; ++py) {
        const int sy = std::clamp(py - pad, 0, h - 1);
        const auto soff = static_cast<std::size_t>(sy) * static_cast<std::size_t>(w);
        const auto poff = static_cast<std::size_t>(py) * static_cast<std::size_t>(pw);
        for (int px = 0; px < pw; ++px) {
            const int sx = std::clamp(px - pad, 0, w - 1);
            padded[poff + static_cast<std::size_t>(px)] = dt_src[soff + static_cast<std::size_t>(sx)];
        }
    }
    const std::vector<float> dist_full = distance_transform_l2(padded, pw, ph);

    std::vector<std::uint8_t> wide(n, 0);
    bool any_wide = false;
    for (int y = 0; y < h; ++y) {
        const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        const auto poff = static_cast<std::size_t>(y + pad) * static_cast<std::size_t>(pw) +
                          static_cast<std::size_t>(pad);
        for (int x = 0; x < w; ++x) {
            const auto idx = off + static_cast<std::size_t>(x);
            if (water_mask[idx] != 0 && static_cast<double>(dist_full[poff + static_cast<std::size_t>(x)]) > half_w) {
                wide[idx] = 1;
                any_wide = true;
            }
        }
    }

    if (any_wide) {
        const int flood_steps = std::max(2, static_cast<int>(std::ceil(half_w * 1.35)));
        for (int step = 0; step < flood_steps; ++step) {
            const std::vector<std::uint8_t> dil = dilate_rect_u8(wide, w, h, 3);
            bool changed = false;
            for (std::size_t i = 0; i < n; ++i) {
                if (wide[i] == 0 && dil[i] != 0 && water_mask[i] != 0) {
                    wide[i] = 1;
                    changed = true;
                }
            }
            if (!changed) break;
        }
    }

    // 紧邻悬崖（约 15px 核）的水域为瀑布落差区，强制标为 WaterDeep。
    const bool any_cliff = std::any_of(cliff_mask.begin(), cliff_mask.end(), [](std::uint8_t v) { return v != 0; });
    if (any_cliff) {
        const int k_wf = std::max(7, static_cast<int>(std::lround(single_tier_px * 1.6)) | 1);
        const std::vector<std::uint8_t> cliff_near = dilate_rect_u8(cliff_mask, w, h, k_wf);
        for (std::size_t i = 0; i < n; ++i) {
            if (water_mask[i] != 0 && cliff_near[i] != 0) {
                wide[i] = 1;
                any_wide = true;
            }
        }
    }

    std::vector<std::uint8_t> narrow(n, 0);
    bool any_narrow = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (water_mask[i] != 0 && wide[i] == 0) {
            narrow[i] = 1;
            any_narrow = true;
        }
    }

    // 夹在两块宽水/瀑布间的短缩颈（<= 2.2 * max_jump_river_px）及贴宽水极小残片强制归入 WaterDeep。
    if (any_narrow && any_wide) {
        const LabeledCC wcc = connected_components_8(wide, w, h);
        const LabeledCC ncc = connected_components_8(narrow, w, h);
        const double max_neck_span = max_jump_river_px * 2.2;
        const int max_stub_area = static_cast<int>(max_jump_river_px * 6.0);
        static constexpr int kDx8[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
        static constexpr int kDy8[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

        for (std::size_t i = 0; i < ncc.stats.size(); ++i) {
            const auto& st = ncc.stats[i];
            const int nid = static_cast<int>(i + 1u);
            std::set<int> touch_ids;
            for (int y = st.y; y < st.y + st.h; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = st.x; x < st.x + st.w; ++x) {
                    if (ncc.labels[off + static_cast<std::size_t>(x)] != nid) continue;
                    for (int d = 0; d < 8; ++d) {
                        const int nx = x + kDx8[d];
                        const int ny = y + kDy8[d];
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        const int wid = wcc.labels[static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                                   static_cast<std::size_t>(nx)];
                        if (wid > 0) {
                            touch_ids.insert(wid);
                        }
                    }
                }
            }
            const bool is_pinched_neck =
                (touch_ids.size() >= 2u && static_cast<double>(std::min(st.w, st.h)) <= max_neck_span);
            const bool is_tiny_stub = (touch_ids.size() == 1u && st.area <= max_stub_area);
            if (is_pinched_neck || is_tiny_stub) {
                for (int y = st.y; y < st.y + st.h; ++y) {
                    const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                    for (int x = st.x; x < st.x + st.w; ++x) {
                        const auto idx = off + static_cast<std::size_t>(x);
                        if (ncc.labels[idx] == nid) {
                            wide[idx] = 1;
                            narrow[idx] = 0;
                        }
                    }
                }
            }
        }
    }

    out_narrow = std::move(narrow);
    out_wide = std::move(wide);
}

int parse_numeric_suffix(std::string_view id) {
    const auto pos = id.rfind('_');
    if (pos == std::string_view::npos || pos + 1 >= id.size()) {
        return 0;
    }
    int val = 0;
    for (std::size_t i = pos + 1; i < id.size(); ++i) {
        const char c = id[i];
        if (c < '0' || c > '9') {
            return 0;
        }
        val = val * 10 + (c - '0');
        if (val > 999999) {
            break;
        }
    }
    return val;
}

} // namespace

Result<VoxelDetectionResult> ClassicalVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                                  const IslandMeta& meta) const {
    if (pano_bgr.empty()) {
        return Result<VoxelDetectionResult>::failure("ClassicalVoxelObjectDetector: 全景图为空");
    }
    Image bgr_owned;
    ImageView view = pano_bgr;
    if (pano_bgr.channels() != 3) {
        bgr_owned = to_bgr24(pano_bgr);
        view = bgr_owned.view();
    }

    const double tile_px = (meta.tile_size_px > 4.0) ? meta.tile_size_px : 32.0;
    const int w = view.width();
    const int h = view.height();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    const int gw = (meta.grid_w > 0) ? meta.grid_w : std::max(1, static_cast<int>(std::ceil(w / tile_px)));
    const int gh = (meta.grid_h > 0) ? meta.grid_h : std::max(1, static_cast<int>(std::ceil(h / tile_px)));

    const ColorField f = compute_color_field(view);
    std::vector<float> bg_l, bg_a, bg_b;
    estimate_local_bg_lab_u8(f, std::max(10.0, tile_px), bg_l, bg_a, bg_b);

    std::vector<float> dc_bg(n, 0.0f);
    std::vector<float> de_bg(n, 0.0f);
    std::vector<std::uint8_t> obj_water(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const float dl = static_cast<float>(f.l_u8[i]) - bg_l[i];
        const float da = static_cast<float>(f.a_u8[i]) - bg_a[i];
        const float db = static_cast<float>(f.b_u8[i]) - bg_b[i];
        dc_bg[i] = std::hypot(da, db);
        de_bg[i] = std::hypot(dl, dc_bg[i]);

        const std::uint8_t hh = f.h_u8[i];
        const std::uint8_t ss = f.s_u8[i];
        const std::uint8_t aa = f.a_u8[i];
        const std::uint8_t bb = f.b_u8[i];
        // 对象分割用水域初筛：保留河东青屋 (H≈88, S≈105, B≈123)。
        if ((hh >= 72 && hh <= 122 && ss >= 128 && aa <= 114) ||
            (hh >= 99 && hh <= 115 && ss >= 115 && bb <= 100) ||
            (hh >= 92 && hh <= 125 && ss >= 165 && aa <= 130)) {
            obj_water[i] = 1;
        }
    }

    const std::vector<std::uint8_t> near_w_7 = dilate_rect_u8(obj_water, w, h, 7);
    const std::vector<std::uint8_t> near_w_15 =
        cfg_.enable_seasonal_foliage ? dilate_rect_u8(obj_water, w, h, 15) : std::vector<std::uint8_t>{};

    std::vector<std::uint8_t> canopy_bool(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (f.valid[i] == 0 || obj_water[i] != 0) {
            continue;
        }
        const std::uint8_t hh = f.h_u8[i];
        const std::uint8_t ss = f.s_u8[i];
        const std::uint8_t vv = f.v_u8[i];
        bool is_canopy = (hh >= 24 && hh <= 72 && ss >= 54 && vv >= 50 &&
                          (dc_bg[i] >= 11.0f || de_bg[i] >= 20.0f));
        if (!is_canopy && cfg_.enable_seasonal_foliage) {
            const bool autumn = (hh >= 12 && hh <= 23 && ss >= 105 && vv >= 90 &&
                                 near_w_15[i] == 0 && dc_bg[i] >= 28.0f);
            const bool cherry = (hh >= 152 && ss >= 58 && vv >= 95 && dc_bg[i] >= 24.0f);
            is_canopy = autumn || cherry;
        }
        if (is_canopy) {
            canopy_bool[i] = 1;
        }
    }

    const std::vector<std::uint8_t> canopy_mask = morph_open_u8(canopy_bool, w, h, 3);
    const double canopy_px = estimate_canopy_scale(canopy_mask, w, h, tile_px);
    const double a_ref = canopy_px * canopy_px;

    const LabeledCC canopy_cc = connected_components_8(canopy_mask, w, h);

    // 估计紧凑单棵树冠中位饱和度，用于剔除高饱和绿顶屋。
    std::vector<float> compact_s;
    for (std::size_t i = 0; i < canopy_cc.stats.size(); ++i) {
        const auto& st = canopy_cc.stats[i];
        const double area = static_cast<double>(st.area);
        if (area < 0.55 * a_ref || area > 1.38 * a_ref || std::min(st.w, st.h) < 6) {
            continue;
        }
        const double ar = static_cast<double>(st.w) / static_cast<double>(std::max(1, st.h));
        if (ar < 0.78 || ar > 1.28) {
            continue;
        }
        const int cid = static_cast<int>(i + 1u);
        std::vector<std::uint8_t> sub(static_cast<std::size_t>(st.w * st.h), 0);
        std::vector<float> s_vals;
        s_vals.reserve(static_cast<std::size_t>(st.area));
        for (int r = 0; r < st.h; ++r) {
            const auto off = static_cast<std::size_t>(st.y + r) * static_cast<std::size_t>(w) +
                             static_cast<std::size_t>(st.x);
            const auto soff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
            for (int c = 0; c < st.w; ++c) {
                if (canopy_cc.labels[off + static_cast<std::size_t>(c)] == cid) {
                    sub[soff + static_cast<std::size_t>(c)] = 1;
                    s_vals.push_back(static_cast<float>(f.s_u8[off + static_cast<std::size_t>(c)]));
                }
            }
        }
        if (contour_solidity(sub, st.w, st.h) >= 0.89 && !s_vals.empty()) {
            compact_s.push_back(static_cast<float>(median_inplace(s_vals)));
        }
    }
    const bool has_tree_s_med = (compact_s.size() >= 3u);
    const double tree_s_med = has_tree_s_med ? median_inplace(compact_s) : 0.0;

    struct TreeCand {
        double x_px = 0.0;
        double y_px = 0.0;
        double trunk_x_px = 0.0;
        double trunk_y_px = 0.0;
        bool is_fruit = false;
        double confidence = 0.8;
        int dot_count = 0;
        Rect bbox{};
    };
    struct BldgCand {
        double x_px = 0.0;
        double y_px = 0.0;
        Rect bbox{};
        double confidence = 0.85;
    };
    std::vector<TreeCand> trees;
    std::vector<BldgCand> buildings;

    auto add_bldg = [&](const Rect& bb, double conf) {
        buildings.push_back({bb.x + bb.w * 0.5, bb.y + bb.h * 0.5, bb, conf});
    };

    auto eval_single = [&](const std::vector<std::uint8_t>& local_mask,
                           const Rect& bb,
                           int area_px,
                           bool skip_trunk) -> bool {
        if (((bb.y <= 1 || bb.bottom() >= h - 1) && static_cast<double>(bb.h) < canopy_px * 0.78) ||
            ((bb.x <= 1 || bb.right() >= w - 1) && static_cast<double>(bb.w) < canopy_px * 0.78)) {
            return false;
        }
        const double ar = static_cast<double>(bb.w) / static_cast<double>(std::max(1, bb.h));
        if (ar < 0.72 || ar > 1.35 ||
            static_cast<double>(area_px) < 0.50 * a_ref ||
            static_cast<double>(area_px) > 1.52 * a_ref) {
            return false;
        }
        const std::vector<std::uint8_t> filled = fill_external_holes(local_mask, bb.w, bb.h);
        if (contour_solidity(filled, bb.w, bb.h) < 0.88) {
            return false;
        }
        if (has_tree_s_med) {
            std::vector<float> s_vals;
            s_vals.reserve(static_cast<std::size_t>(area_px));
            for (int r = 0; r < bb.h; ++r) {
                const auto foff = static_cast<std::size_t>(bb.y + r) * static_cast<std::size_t>(w) +
                                  static_cast<std::size_t>(bb.x);
                const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(bb.w);
                for (int c = 0; c < bb.w; ++c) {
                    if (local_mask[moff + static_cast<std::size_t>(c)] != 0) {
                        s_vals.push_back(static_cast<float>(f.s_u8[foff + static_cast<std::size_t>(c)]));
                    }
                }
            }
            if (!s_vals.empty() && (median_inplace(s_vals) - tree_s_med) >= 36.0) {
                return false;
            }
        }
        if (has_bright_roof_ridge(f, local_mask, bb)) {
            return false;
        }

        double trunk_dl = 36.0;
        double sum_x = 0.0, sum_y = 0.0;
        int fcnt = 0;
        for (int r = 0; r < bb.h; ++r) {
            const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(bb.w);
            for (int c = 0; c < bb.w; ++c) {
                if (filled[moff + static_cast<std::size_t>(c)] != 0) {
                    sum_x += static_cast<double>(c);
                    sum_y += static_cast<double>(r);
                    ++fcnt;
                }
            }
        }
        const double cx = static_cast<double>(bb.x) + ((fcnt > 0) ? (sum_x / static_cast<double>(fcnt)) : (bb.w * 0.5));
        const double cy = static_cast<double>(bb.y) + ((fcnt > 0) ? (sum_y / static_cast<double>(fcnt)) : (bb.h * 0.5)) +
                          static_cast<double>(bb.h) * 0.12;
        double trunk_cx = cx;
        double trunk_cy = std::min(static_cast<double>(h - 1), static_cast<double>(bb.bottom()) + canopy_px * 0.14);

        if (!skip_trunk) {
            const TrunkCheckResult tr = detect_trunk_below(f, bg_l, local_mask, bb);
            if (tr.is_wide_wall || !tr.has_trunk) {
                return false;
            }
            trunk_dl = tr.dl_val;
            trunk_cx = tr.cx_px;
            trunk_cy = tr.cy_px;
        }

        const FruitScoreResult fs = score_fruit_spots(f, local_mask, bb, canopy_px, cfg_);
        const double conf = std::clamp(
            0.72 + 0.12 * std::min(1.5, std::abs(fs.combo - cfg_.fruit_combo_thresh)) +
                0.08 * std::min(1.0, trunk_dl / 80.0),
            0.55, 0.99);
        trees.push_back({cx, cy, trunk_cx, trunk_cy, fs.is_fruit, conf, fs.dot_count, bb});
        return true;
    };

    const int min_comp_area = std::max(36, static_cast<int>(std::lround(cfg_.min_canopy_area_ratio * a_ref)));
    for (std::size_t i = 0; i < canopy_cc.stats.size(); ++i) {
        const auto& st = canopy_cc.stats[i];
        if (st.area < min_comp_area) {
            continue;
        }
        const int cid = static_cast<int>(i + 1u);
        const Rect bb{st.x, st.y, st.w, st.h};
        std::vector<std::uint8_t> local_mask(static_cast<std::size_t>(st.w * st.h), 0);
        std::vector<float> h_vals, s_vals, v_vals, l_vals;
        h_vals.reserve(static_cast<std::size_t>(st.area));
        s_vals.reserve(static_cast<std::size_t>(st.area));
        v_vals.reserve(static_cast<std::size_t>(st.area));
        l_vals.reserve(static_cast<std::size_t>(st.area));
        int near_w_cnt = 0;

        for (int r = 0; r < st.h; ++r) {
            const auto off = static_cast<std::size_t>(st.y + r) * static_cast<std::size_t>(w) +
                             static_cast<std::size_t>(st.x);
            const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
            for (int c = 0; c < st.w; ++c) {
                const auto idx = off + static_cast<std::size_t>(c);
                if (canopy_cc.labels[idx] == cid) {
                    local_mask[moff + static_cast<std::size_t>(c)] = 1;
                    h_vals.push_back(static_cast<float>(f.h_u8[idx]));
                    s_vals.push_back(static_cast<float>(f.s_u8[idx]));
                    v_vals.push_back(static_cast<float>(f.v_u8[idx]));
                    l_vals.push_back(static_cast<float>(f.l_u8[idx]));
                    if (near_w_7[idx] != 0) ++near_w_cnt;
                }
            }
        }
        const double med_s = median_inplace(s_vals);
        const bool high_sat = has_tree_s_med && (med_s - tree_s_med) >= 36.0;
        const double area_d = static_cast<double>(st.area);

        if (area_d > 1.52 * a_ref || static_cast<double>(std::max(st.w, st.h)) > 1.48 * canopy_px) {
            const double ar_c = static_cast<double>(st.w) / static_cast<double>(std::max(1, st.h));
            const double med_h_c = median_inplace(h_vals);

            if (!high_sat) {
                const auto parts = try_split_cluster(local_mask, st.w, st.h, canopy_px);
                if (!parts.empty()) {
                    // 竖排紧贴单树宽连片树冠：最底端有细暗树干且无宽墙/屋脊时，上方被遮挡子块免检树干。
                    bool vert_row_ok = false;
                    if (st.h >= st.w && static_cast<double>(st.w) <= 1.38 * canopy_px &&
                        static_cast<double>(st.h) >= 1.75 * canopy_px &&
                        med_h_c >= 24.0 && med_h_c <= 72.0 &&
                        !has_bright_roof_ridge(f, local_mask, bb)) {
                        const TrunkCheckResult btr = detect_trunk_below(f, bg_l, local_mask, bb);
                        vert_row_ok = btr.has_trunk && !btr.is_wide_wall;
                    }
                    const std::size_t before = trees.size();
                    bool ok_all = true;
                    for (const auto& pm : parts) {
                        int px0 = st.w, py0 = st.h, px1 = -1, py1 = -1, parea = 0;
                        for (int r = 0; r < st.h; ++r) {
                            const auto moff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
                            for (int c = 0; c < st.w; ++c) {
                                if (pm[moff + static_cast<std::size_t>(c)] != 0) {
                                    px0 = std::min(px0, c);
                                    px1 = std::max(px1, c);
                                    py0 = std::min(py0, r);
                                    py1 = std::max(py1, r);
                                    ++parea;
                                }
                            }
                        }
                        if (parea <= 0) {
                            ok_all = false;
                            break;
                        }
                        const int pw_p = px1 - px0 + 1;
                        const int ph_p = py1 - py0 + 1;
                        std::vector<std::uint8_t> sub_pm(static_cast<std::size_t>(pw_p * ph_p), 0);
                        for (int r = 0; r < ph_p; ++r) {
                            const auto src_off = static_cast<std::size_t>(py0 + r) * static_cast<std::size_t>(st.w) +
                                                 static_cast<std::size_t>(px0);
                            const auto dst_off = static_cast<std::size_t>(r) * static_cast<std::size_t>(pw_p);
                            std::copy_n(pm.data() + src_off, pw_p, sub_pm.data() + dst_off);
                        }
                        const bool occluded_above = vert_row_ok && ((py1 + 1) < st.h - 2);
                        if (!eval_single(sub_pm, {st.x + px0, st.y + py0, pw_p, ph_p}, parea, occluded_above)) {
                            ok_all = false;
                            break;
                        }
                    }
                    if (ok_all) {
                        continue;
                    }
                    trees.resize(before);
                }
            }

            // 排除 <0.90*a_ref 碎片、极窄紫红崖影 (H>=150)、木桥与孤立窄棕木桩。
            if (area_d < 0.90 * a_ref) {
                continue;
            }
            const double sym_ar = std::max(ar_c, 1.0 / std::max(1e-4, ar_c));
            if (med_h_c >= 150.0 &&
                std::min(st.w, st.h) <= std::max(14, static_cast<int>(std::lround(0.75 * canopy_px))) &&
                sym_ar >= 2.2) {
                continue;
            }
            const double near_w_ratio = static_cast<double>(near_w_cnt) / static_cast<double>(std::max(1, st.area));
            if ((ar_c >= 3.2 && st.h <= 14 && med_h_c <= 26.0) ||
                (med_h_c >= 10.0 && med_h_c <= 26.0 && sym_ar >= 2.4 && near_w_ratio > 0.20) ||
                (area_d < 1.25 * a_ref && med_h_c <= 22.0 && std::min(st.w, st.h) <= 24)) {
                continue;
            }

            // 高曝光亮绿单/双棵树回收（保留高饱和绿顶屋、暗角真屋、棕屋与大木栈桥）。
            if (!high_sat && med_h_c >= 34.0 && med_h_c <= 72.0 && area_d <= 2.35 * a_ref) {
                const double med_v_c = median_inplace(v_vals);
                const double med_l_c = median_inplace(l_vals);
                if (med_v_c >= 175.0 && med_l_c >= 165.0 && !has_bright_roof_ridge(f, local_mask, bb)) {
                    const TrunkCheckResult trc = detect_trunk_below(f, bg_l, local_mask, bb);
                    if (!trc.is_wide_wall) {
                        if (area_d <= 1.72 * a_ref && ar_c >= 0.58 && ar_c <= 1.72 && trc.has_trunk) {
                            const FruitScoreResult fsc = score_fruit_spots(f, local_mask, bb, canopy_px, cfg_);
                            const double cx_c = st.cx;
                            const double cy_c = st.cy + static_cast<double>(st.h) * 0.12;
                            const double conf_c = std::clamp(0.68 + 0.08 * std::min(1.0, trc.dl_val / 80.0), 0.55, 0.95);
                            trees.push_back({cx_c, cy_c, trc.cx_px, trc.cy_px, fsc.is_fruit, conf_c, fsc.dot_count, bb});
                        }
                        continue;
                    }
                }
            }
            add_bldg(bb, high_sat ? 0.92 : 0.85);
            continue;
        }

        if (!eval_single(local_mask, bb, st.area, false)) {
            const double sol = contour_solidity(local_mask, st.w, st.h);
            const TrunkCheckResult tr = detect_trunk_below(f, bg_l, local_mask, bb);
            if (area_d >= 1.15 * a_ref && (high_sat || tr.is_wide_wall || sol < 0.88)) {
                add_bldg(bb, high_sat ? 0.90 : 0.82);
            }
        }
    }

    // 非绿建筑识别：剔除雪地/亮沙滩/冷蓝紫蓝崖影，严格保留河东青屋 (H≈88, S≈105, A≈103, B≈123)。
    {
        std::vector<std::uint8_t> other(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            if (f.valid[i] != 0 && obj_water[i] == 0 && canopy_bool[i] == 0 &&
                f.s_u8[i] >= 76 && f.v_u8[i] >= 75 && dc_bg[i] >= 15.0f) {
                other[i] = 1;
            }
        }
        other = morph_open_u8(morph_close_u8(other, w, h, 5), w, h, 3);
        const LabeledCC occ = connected_components_8(other, w, h);

        for (std::size_t i = 0; i < occ.stats.size(); ++i) {
            const auto& st = occ.stats[i];
            if (static_cast<double>(st.area) < 1.2 * a_ref) continue;
            const double ar = static_cast<double>(st.w) / static_cast<double>(std::max(1, st.h));
            if (ar < 0.32 || ar > 2.8) continue;

            const int cid = static_cast<int>(i + 1u);
            std::vector<std::uint8_t> sub(static_cast<std::size_t>(st.w * st.h), 0);
            std::vector<float> hv, sv, vv, lv, av, bv;
            hv.reserve(static_cast<std::size_t>(st.area));
            sv.reserve(static_cast<std::size_t>(st.area));
            vv.reserve(static_cast<std::size_t>(st.area));
            lv.reserve(static_cast<std::size_t>(st.area));
            av.reserve(static_cast<std::size_t>(st.area));
            bv.reserve(static_cast<std::size_t>(st.area));
            int near_cnt = 0;

            for (int r = 0; r < st.h; ++r) {
                const auto off = static_cast<std::size_t>(st.y + r) * static_cast<std::size_t>(w) +
                                 static_cast<std::size_t>(st.x);
                const auto soff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
                for (int c = 0; c < st.w; ++c) {
                    const auto idx = off + static_cast<std::size_t>(c);
                    if (occ.labels[idx] == cid) {
                        sub[soff + static_cast<std::size_t>(c)] = 1;
                        hv.push_back(static_cast<float>(f.h_u8[idx]));
                        sv.push_back(static_cast<float>(f.s_u8[idx]));
                        vv.push_back(static_cast<float>(f.v_u8[idx]));
                        lv.push_back(static_cast<float>(f.l_u8[idx]));
                        av.push_back(static_cast<float>(f.a_u8[idx]));
                        bv.push_back(static_cast<float>(f.b_u8[idx]));
                        if (near_w_7[idx] != 0) ++near_cnt;
                    }
                }
            }
            const std::vector<std::uint8_t> sub_filled = fill_external_holes(sub, st.w, st.h);
            int filled_area = 0;
            std::vector<float> fill_s_vals;
            fill_s_vals.reserve(static_cast<std::size_t>(st.w * st.h));
            for (int r = 0; r < st.h; ++r) {
                const auto off = static_cast<std::size_t>(st.y + r) * static_cast<std::size_t>(w) +
                                 static_cast<std::size_t>(st.x);
                const auto soff = static_cast<std::size_t>(r) * static_cast<std::size_t>(st.w);
                for (int c = 0; c < st.w; ++c) {
                    if (sub_filled[soff + static_cast<std::size_t>(c)] != 0) {
                        ++filled_area;
                        fill_s_vals.push_back(static_cast<float>(f.s_u8[off + static_cast<std::size_t>(c)]));
                    }
                }
            }
            if (static_cast<double>(filled_area) < 1.8 * a_ref) continue;

            const double med_h = median_inplace(hv);
            const double med_s = median_inplace(sv);
            const double med_v = median_inplace(vv);
            const double fill_s = median_inplace(fill_s_vals);
            const double med_l = median_inplace(lv);
            const double med_a = median_inplace(av);
            const double med_b = median_inplace(bv);

            if (med_s < 48.0 || fill_s < 48.0) continue;
            if (med_h >= 15.0 && med_h <= 25.0 && med_v >= 205.0 && med_l >= 190.0 && med_s < 98.0) continue;
            if (med_h >= 100.0 && med_v >= 215.0 && med_a >= 118.0) continue;
            if (med_h >= 100.0 && med_h <= 140.0 && med_a >= 125.0 && med_b <= 112.0 &&
                (ar >= 1.05 || med_h >= 115.0 || med_a >= 134.0)) {
                continue;
            }
            const double near_ratio = static_cast<double>(near_cnt) / static_cast<double>(std::max(1, st.area));
            if ((ar >= 3.2 && st.h <= 14 && med_h <= 26.0) || (med_h >= 10.0 && med_h <= 26.0 && near_ratio > 0.25)) {
                continue;
            }
            if (med_h >= 72.0 && med_h <= 122.0 && near_ratio > 0.45 && !(ar >= 0.45 && ar <= 2.2)) {
                continue;
            }
            if (contour_solidity(sub_filled, st.w, st.h) < 0.50) continue;

            add_bldg({st.x, st.y, st.w, st.h}, 0.85);
        }
    }

    // 按行分箱确定性排序并生成稳定编号。
    const double row_bin = std::max(8.0, canopy_px * 0.6);
    std::sort(trees.begin(), trees.end(), [&](const TreeCand& a, const TreeCand& b) {
        const int ra = static_cast<int>(std::floor(a.y_px / row_bin));
        const int rb = static_cast<int>(std::floor(b.y_px / row_bin));
        return (ra != rb) ? (ra < rb) : (a.x_px < b.x_px);
    });
    std::sort(buildings.begin(), buildings.end(), [&](const BldgCand& a, const BldgCand& b) {
        const int ra = static_cast<int>(std::floor(a.y_px / row_bin));
        const int rb = static_cast<int>(std::floor(b.y_px / row_bin));
        return (ra != rb) ? (ra < rb) : (a.x_px < b.x_px);
    });

    // 构建对象像素掩膜（建筑掩膜先于水域检测生成，避免河东青屋被纳入 NarrowRiver 或瀑布生长）。
    std::vector<std::uint8_t> bldg_mask(n, 0);
    std::vector<std::uint8_t> trunk_mask(n, 0);
    std::vector<std::uint8_t> obj_exclude(n, 0);

    auto mark_rect = [&](std::vector<std::uint8_t>& m, int rx0, int ry0, int rx1, int ry1) {
        rx0 = std::clamp(rx0, 0, w);
        rx1 = std::clamp(rx1, 0, w);
        ry0 = std::clamp(ry0, 0, h);
        ry1 = std::clamp(ry1, 0, h);
        for (int y = ry0; y < ry1; ++y) {
            std::fill_n(m.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + rx0,
                        rx1 - rx0, std::uint8_t{1});
        }
    };

    for (const auto& b : buildings) {
        const int x0 = std::max(0, b.bbox.x - 2);
        const int y0 = std::max(0, b.bbox.y - 2);
        const int x1 = std::min(w, b.bbox.right() + 2);
        const int y1 = std::min(h, b.bbox.bottom() + 2);
        mark_rect(bldg_mask, x0, y0, x1, y1);
        mark_rect(obj_exclude, x0 - 3, y0 - 4, x1 + 3, y1 + 10);
    }
    const int tile_int = std::max(2, static_cast<int>(std::lround(tile_px)));
    for (const auto& t : trees) {
        mark_rect(obj_exclude,
                  t.bbox.x - 3,
                  t.bbox.y - 2,
                  t.bbox.right() + 3,
                  t.bbox.bottom() + std::max(8, t.bbox.h / 2));
        const int rad = std::max(2, std::min(tile_int, static_cast<int>(std::lround(std::min(t.bbox.w, t.bbox.h) * 0.22))));
        const int ix = static_cast<int>(std::lround(t.trunk_x_px));
        const int iy = static_cast<int>(std::lround(t.trunk_y_px));
        mark_rect(trunk_mask, ix - rad, iy - rad, ix + rad + 1, iy + rad + 1);
    }

    // 地形分层：水域/深海/瀑布/木桥 + 四向相对悬崖 + 窄/宽水与缩颈分离。
    std::vector<std::uint8_t> water_clean, bridge_mask;
    extract_water_and_bridge(f, bldg_mask, water_clean, bridge_mask);

    std::vector<std::uint8_t> cliff_exclude(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (obj_exclude[i] != 0 || water_clean[i] != 0 || bridge_mask[i] != 0 || f.valid[i] == 0) {
            cliff_exclude[i] = 1;
        }
    }
    std::vector<std::uint8_t> cliff1_mask, cliff_high_mask;
    detect_cliffs_relative(f, cliff_exclude, cfg_.single_tier_px, cfg_.cliff_dl_thresh,
                           cliff1_mask, cliff_high_mask);

    std::vector<std::uint8_t> cliff_all(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (cliff1_mask[i] != 0 || cliff_high_mask[i] != 0) {
            cliff_all[i] = 1;
        }
    }
    // 实机 23px 树冠尺度下默认 max_jump_river_px = 26px (dist > 13px -> WaterDeep)，并按 canopy_px 与配置比例自适配。
    const double max_jump_river_px = std::max(
        4.0, 26.0 * (canopy_px / 23.0) * (std::max(0.25, cfg_.max_jump_river_tiles) / 1.5));
    std::vector<std::uint8_t> narrow_water, wide_water;
    split_narrow_and_wide_water(water_clean, cliff_all, f.valid, f.has_invalid, w, h,
                                max_jump_river_px, cfg_.single_tier_px, narrow_water, wide_water);

    // 汇总栅格与输出对象清单。
    VoxelDetectionResult res{};
    res.grid.width = gw;
    res.grid.height = gh;
    res.grid.tile_size_px = tile_px;
    res.grid.cells.assign(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh),
                          static_cast<std::uint8_t>(GridCellKind::Walkable));

    for (int gy = 0; gy < gh; ++gy) {
        const int py0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_y + gy * tile_px)), 0, h);
        const int py1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_y + (gy + 1) * tile_px)), 0, h);
        for (int gx = 0; gx < gw; ++gx) {
            const int px0 = std::clamp(static_cast<int>(std::floor(meta.origin_px_x + gx * tile_px)), 0, w);
            const int px1 = std::clamp(static_cast<int>(std::ceil(meta.origin_px_x + (gx + 1) * tile_px)), 0, w);
            int total = 0, c_valid = 0;
            int c_c1 = 0, c_nw = 0, c_ch = 0, c_ww = 0, c_tr = 0, c_bl = 0, c_br = 0;
            for (int y = py0; y < py1; ++y) {
                const auto off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
                for (int x = px0; x < px1; ++x) {
                    const auto idx = off + static_cast<std::size_t>(x);
                    ++total;
                    c_valid += f.valid[idx];
                    c_c1 += cliff1_mask[idx];
                    c_nw += narrow_water[idx];
                    c_ch += cliff_high_mask[idx];
                    c_ww += wide_water[idx];
                    c_tr += trunk_mask[idx];
                    c_bl += bldg_mask[idx];
                    c_br += bridge_mask[idx];
                }
            }
            if (total == 0) {
                continue;
            }
            const double inv_t = 1.0 / static_cast<double>(total);
            GridCellKind kind = GridCellKind::Walkable;
            // 按优先级自低到高覆写；木桥最后写入确保打通水域。
            if (c_c1 * inv_t >= 0.20) kind = GridCellKind::Cliff1;
            if (c_nw * inv_t >= 0.25) kind = GridCellKind::NarrowRiver;
            if (c_ch * inv_t >= 0.25) kind = GridCellKind::CliffHigh;
            if (c_ww * inv_t >= 0.30) kind = GridCellKind::WaterDeep;
            if (c_tr * inv_t >= 0.22) kind = GridCellKind::Trunk;
            if (c_bl * inv_t >= 0.22) kind = GridCellKind::Building;
            if (c_br * inv_t >= 0.18) kind = GridCellKind::Bridge;
            if (f.has_invalid && c_valid * inv_t < 0.45) kind = GridCellKind::Blocked;
            res.grid.set(gx, gy, kind);
        }
    }

    int tree_seq = 1;
    for (const auto& t : trees) {
        MapObject obj{};
        obj.id = format_id("tree", tree_seq++);
        obj.species = t.is_fruit ? "fruit" : "plain";
        obj.has_fruit_now = t.is_fruit;
        const Vec2d t_center = meta.px_to_tile(t.x_px, t.y_px);
        const Vec2d t_trunk = meta.px_to_tile(t.trunk_x_px, t.trunk_y_px);
        obj.x = t_center.x;
        obj.y = t_center.y;
        obj.trunk_x = t_trunk.x;
        obj.trunk_y = t_trunk.y;
        obj.approach_x = t_trunk.x;
        obj.approach_y = std::min(static_cast<double>(gh) - 0.5, t_trunk.y + 1.0);
        obj.face_yaw_deg = 0.0;
        obj.dot_count = t.dot_count;
        obj.confidence = t.confidence;
        obj.detector = name();
        obj.bbox_px = t.bbox;
        res.objects.push_back(std::move(obj));

        const int tgx = std::clamp(static_cast<int>(std::floor(t_trunk.x)), 0, gw - 1);
        const int tgy = std::clamp(static_cast<int>(std::floor(t_trunk.y)), 0, gh - 1);
        if (res.grid.get(tgx, tgy) == GridCellKind::Walkable) {
            res.grid.set(tgx, tgy, GridCellKind::Trunk);
        }
    }

    int bldg_seq = 1;
    for (const auto& b : buildings) {
        MapObject obj{};
        obj.id = format_id("bldg", bldg_seq++);
        obj.species = "building";
        obj.has_fruit_now = false;
        const Vec2d txy = meta.px_to_tile(b.x_px, b.y_px);
        obj.x = txy.x;
        obj.y = txy.y;
        obj.trunk_x = txy.x;
        obj.trunk_y = txy.y;
        obj.approach_x = txy.x;
        obj.approach_y = txy.y;
        obj.confidence = b.confidence;
        obj.detector = name();
        obj.bbox_px = b.bbox;
        res.objects.push_back(std::move(obj));
    }

    apply_hazard_soft_buffer(res.grid);
    return Result<VoxelDetectionResult>::success(std::move(res));
}

Result<VoxelDetectionResult> OnnxVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                             const IslandMeta& meta) const {
    if (!cb_) {
        return Result<VoxelDetectionResult>::failure(
            "OnnxVoxelObjectDetector: 未注入 ONNX 推理回调（Phase 2 占位后端）");
    }
    if (pano_bgr.empty()) {
        return Result<VoxelDetectionResult>::failure("OnnxVoxelObjectDetector: 输入全景图为空");
    }
    auto raw = cb_(pano_bgr, meta);
    if (!raw.ok()) {
        return Result<VoxelDetectionResult>::failure(raw.error);
    }

    const bool has_mask_payload =
        !raw.value.semantic_mask.empty() || raw.value.mask_w != 0 || raw.value.mask_h != 0;
    if (has_mask_payload) {
        if (raw.value.mask_w <= 0 || raw.value.mask_h <= 0 ||
            raw.value.semantic_mask.size() !=
                static_cast<std::size_t>(raw.value.mask_w) *
                    static_cast<std::size_t>(raw.value.mask_h)) {
            return Result<VoxelDetectionResult>::failure(
                "OnnxVoxelObjectDetector: semantic_mask 尺寸与 mask_w*mask_h 不匹配");
        }
    }

    const double tile_px = (meta.tile_size_px > 4.0) ? meta.tile_size_px : 32.0;
    VoxelDetectionResult out{};
    const int gw = (raw.value.mask_w > 0)
                       ? raw.value.mask_w
                       : ((meta.grid_w > 0) ? meta.grid_w
                                            : std::max(1, static_cast<int>(std::ceil(pano_bgr.width() / tile_px))));
    const int gh = (raw.value.mask_h > 0)
                       ? raw.value.mask_h
                       : ((meta.grid_h > 0) ? meta.grid_h
                                            : std::max(1, static_cast<int>(std::ceil(pano_bgr.height() / tile_px))));
    out.grid.width = gw;
    out.grid.height = gh;
    out.grid.tile_size_px = tile_px;
    out.grid.cells.assign(static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh),
                          static_cast<std::uint8_t>(GridCellKind::Walkable));

    if (raw.value.mask_w == gw && raw.value.mask_h == gh &&
        raw.value.semantic_mask.size() == out.grid.cells.size()) {
        for (std::size_t i = 0; i < out.grid.cells.size(); ++i) {
            const auto cls = static_cast<VoxelSemanticClass>(raw.value.semantic_mask[i]);
            GridCellKind kind = GridCellKind::Walkable;
            switch (cls) {
            case VoxelSemanticClass::Walkable: kind = GridCellKind::Walkable; break;
            case VoxelSemanticClass::Bridge: kind = GridCellKind::Bridge; break;
            case VoxelSemanticClass::Cliff1: kind = GridCellKind::Cliff1; break;
            case VoxelSemanticClass::CliffHigh: kind = GridCellKind::CliffHigh; break;
            case VoxelSemanticClass::Water: kind = GridCellKind::WaterDeep; break;
            case VoxelSemanticClass::Building: kind = GridCellKind::Building; break;
            case VoxelSemanticClass::TreePlain:
            case VoxelSemanticClass::TreeFruit: kind = GridCellKind::Trunk; break;
            default: kind = GridCellKind::Blocked; break;
            }
            out.grid.cells[i] = static_cast<std::uint8_t>(kind);
        }
    }

    int tree_seq = 1;
    int bldg_seq = 1;
    for (const auto& box : raw.value.boxes) {
        if (box.cls != VoxelSemanticClass::TreePlain &&
            box.cls != VoxelSemanticClass::TreeFruit &&
            box.cls != VoxelSemanticClass::Building) {
            continue;
        }
        MapObject obj{};
        const bool is_bldg = (box.cls == VoxelSemanticClass::Building);
        const bool is_fruit = (box.cls == VoxelSemanticClass::TreeFruit);
        obj.id = is_bldg ? format_id("bldg", bldg_seq++) : format_id("tree", tree_seq++);
        obj.species = is_bldg ? "building" : (is_fruit ? "fruit" : "plain");
        obj.has_fruit_now = is_fruit;
        const Vec2d t = meta.px_to_tile(box.x_px + box.w_px * 0.5, box.y_px + box.h_px * 0.5);
        obj.x = t.x;
        obj.y = t.y;
        obj.trunk_x = t.x;
        obj.trunk_y = t.y;
        obj.approach_x = t.x;
        obj.approach_y = is_bldg ? t.y : std::min(static_cast<double>(gh) - 0.5, t.y + 1.0);
        obj.confidence = box.confidence;
        obj.detector = name();
        obj.bbox_px = {static_cast<int>(std::lround(box.x_px)),
                       static_cast<int>(std::lround(box.y_px)),
                       static_cast<int>(std::lround(box.w_px)),
                       static_cast<int>(std::lround(box.h_px))};
        out.objects.push_back(std::move(obj));
    }

    apply_hazard_soft_buffer(out.grid);
    return Result<VoxelDetectionResult>::success(std::move(out));
}

FallbackVoxelObjectDetector::FallbackVoxelObjectDetector(
    std::unique_ptr<OnnxVoxelObjectDetector> primary,
    ClassicalDetectorConfig fallback_cfg)
    : primary_(std::move(primary)), fallback_(fallback_cfg) {}

FallbackVoxelObjectDetector::FallbackVoxelObjectDetector(
    FallbackVoxelObjectDetector&& other) noexcept
    : primary_(std::move(other.primary_)),
      fallback_(other.fallback_),
      used_onnx_(other.used_onnx_.load(std::memory_order_relaxed)),
      onnx_hit_count_(other.onnx_hit_count_.load(std::memory_order_relaxed)),
      fallback_count_(other.fallback_count_.load(std::memory_order_relaxed)) {}

FallbackVoxelObjectDetector& FallbackVoxelObjectDetector::operator=(
    FallbackVoxelObjectDetector&& other) noexcept {
    if (this != &other) {
        primary_ = std::move(other.primary_);
        fallback_ = other.fallback_;
        used_onnx_.store(other.used_onnx_.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
        onnx_hit_count_.store(other.onnx_hit_count_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
        fallback_count_.store(other.fallback_count_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
    }
    return *this;
}

std::string FallbackVoxelObjectDetector::name() const {
    return has_primary_onnx() ? "onnx_voxel_v2+classical_fallback" : fallback_.name();
}

Result<VoxelDetectionResult> FallbackVoxelObjectDetector::detect(const ImageView& pano_bgr,
                                                                 const IslandMeta& meta) const {
    if (primary_ != nullptr && primary_->is_ready()) {
        try {
            auto res = primary_->detect(pano_bgr, meta);
            if (res.ok()) {
                const auto& g = res.value.grid;
                const bool grid_ok =
                    g.width > 0 && g.height > 0 &&
                    g.cells.size() ==
                        static_cast<std::size_t>(g.width) * static_cast<std::size_t>(g.height);
                const bool has_non_walkable =
                    grid_ok &&
                    std::any_of(g.cells.begin(), g.cells.end(), [](std::uint8_t c) {
                        return c != static_cast<std::uint8_t>(GridCellKind::Walkable);
                    });
                if (grid_ok && (!res.value.objects.empty() || has_non_walkable)) {
                    used_onnx_.store(true, std::memory_order_relaxed);
                    onnx_hit_count_.fetch_add(1, std::memory_order_relaxed);
                    return res;
                }
            }
        } catch (...) {
            // 主 ONNX 回调抛异常时透明回退经典几何检测，避免中断岛图构建。
        }
    }
    used_onnx_.store(false, std::memory_order_relaxed);
    fallback_count_.fetch_add(1, std::memory_order_relaxed);
    return fallback_.detect(pano_bgr, meta);
}

FallbackVoxelObjectDetector make_voxel_object_detector(
    const std::filesystem::path& model_path,
    OnnxVoxelObjectDetector::InferenceCallback cb,
    ClassicalDetectorConfig fallback_cfg) {
    if (!model_path.empty() && static_cast<bool>(cb)) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(model_path, ec) && !ec) {
            const auto sz = std::filesystem::file_size(model_path, ec);
            if (!ec && sz > 0) {
                return FallbackVoxelObjectDetector(
                    std::make_unique<OnnxVoxelObjectDetector>(std::move(cb)), fallback_cfg);
            }
        }
    }
    return FallbackVoxelObjectDetector(nullptr, fallback_cfg);
}

std::vector<MapObject> merge_incremental_objects(const std::vector<MapObject>& prev_objects,
                                                 const std::vector<MapObject>& fresh_objects,
                                                 Vec2d shift_tiles,
                                                 double fruit_match_radius_tiles) {
    const double tree_r = std::max(0.05, fruit_match_radius_tiles);
    const double bldg_r = std::max(0.90, tree_r * 2.0);

    std::vector<MapObject> shifted_fresh = fresh_objects;
    for (auto& f : shifted_fresh) {
        f.x += shift_tiles.x;
        f.y += shift_tiles.y;
        f.trunk_x += shift_tiles.x;
        f.trunk_y += shift_tiles.y;
        f.approach_x += shift_tiles.x;
        f.approach_y += shift_tiles.y;
    }

    auto is_tree = [](const MapObject& o) {
        return o.species == "fruit" || o.species == "plain";
    };

    struct PairCand {
        double dist;
        std::size_t pi;
        std::size_t fi;
    };
    std::vector<PairCand> cands;
    for (std::size_t pi = 0; pi < prev_objects.size(); ++pi) {
        const auto& p = prev_objects[pi];
        const bool pt = is_tree(p);
        for (std::size_t fi = 0; fi < shifted_fresh.size(); ++fi) {
            const auto& f = shifted_fresh[fi];
            if (f.removed) {
                continue;
            }
            const bool ft = is_tree(f);
            if (pt != ft && p.species != f.species) {
                continue;
            }
            const double d = std::hypot(f.x - p.x, f.y - p.y);
            const double max_r = pt ? tree_r : bldg_r;
            if (d <= max_r + 1e-9) {
                cands.push_back({d, pi, fi});
            }
        }
    }

    std::sort(cands.begin(), cands.end(), [](const PairCand& a, const PairCand& b) {
        return a.dist < b.dist;
    });

    std::vector<bool> prev_matched(prev_objects.size(), false);
    std::vector<bool> fresh_matched(shifted_fresh.size(), false);
    std::vector<MapObject> merged;
    merged.reserve(prev_objects.size() + shifted_fresh.size());

    std::set<std::string> used_ids;
    int max_tree_num = 0;
    int max_bldg_num = 0;
    for (const auto& p : prev_objects) {
        used_ids.insert(p.id);
        if (p.id.rfind("tree_", 0) == 0) {
            max_tree_num = std::max(max_tree_num, parse_numeric_suffix(p.id));
        } else if (p.id.rfind("bldg_", 0) == 0) {
            max_bldg_num = std::max(max_bldg_num, parse_numeric_suffix(p.id));
        }
    }

    std::vector<int> prev_to_fresh(prev_objects.size(), -1);
    for (const auto& c : cands) {
        if (prev_matched[c.pi] || fresh_matched[c.fi]) {
            continue;
        }
        prev_matched[c.pi] = true;
        fresh_matched[c.fi] = true;
        prev_to_fresh[c.pi] = static_cast<int>(c.fi);
    }

    for (std::size_t pi = 0; pi < prev_objects.size(); ++pi) {
        const auto& p = prev_objects[pi];
        if (prev_to_fresh[pi] < 0) {
            MapObject gone = p;
            gone.removed = true;
            gone.has_fruit_now = false;
            merged.push_back(std::move(gone));
            continue;
        }
        MapObject updated = shifted_fresh[static_cast<std::size_t>(prev_to_fresh[pi])];
        updated.id = p.id;
        updated.removed = false;

        // 摇光果树防退化规则：已知 fruit 树在 <= 0.45 格内新检测呈 plain（果已摇落），
        // 必须保留 species = "fruit" 且置 has_fruit_now = false，防止「只砍普通树」误砍。
        if (p.species == "fruit" && updated.species == "plain") {
            updated.species = "fruit";
            updated.has_fruit_now = false;
            updated.confidence = std::max(updated.confidence, p.confidence * 0.95);
        } else if (updated.species == "fruit") {
            updated.has_fruit_now = true;
        }
        merged.push_back(std::move(updated));
    }

    for (std::size_t fi = 0; fi < shifted_fresh.size(); ++fi) {
        if (fresh_matched[fi] || shifted_fresh[fi].removed) {
            continue;
        }
        MapObject added = shifted_fresh[fi];
        if (added.id.empty() || used_ids.count(added.id) > 0) {
            const bool is_b = (added.species == "building");
            do {
                added.id = is_b ? format_id("bldg", ++max_bldg_num)
                                : format_id("tree", ++max_tree_num);
            } while (used_ids.count(added.id) > 0);
        }
        used_ids.insert(added.id);
        merged.push_back(std::move(added));
    }

    return merged;
}

} // namespace petit::nav
