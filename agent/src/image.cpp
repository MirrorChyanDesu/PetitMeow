#include "petit/image.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace petit {

namespace {

inline std::uint8_t clamp_u8(double v) {
    if (!std::isfinite(v) || v <= 0.0) {
        return 0;
    }
    if (v >= 255.0) {
        return 255;
    }
    return static_cast<std::uint8_t>(std::lround(v));
}

// OpenCV INTER_CUBIC 使用 Keys 三次卷积核 (a = -0.75)。
inline double cubic_weight(double x) {
    constexpr double a = -0.75;
    const double ax = std::abs(x);
    if (ax <= 1.0) {
        return ((a + 2.0) * ax - (a + 3.0)) * ax * ax + 1.0;
    }
    if (ax < 2.0) {
        return ((a * ax - 5.0 * a) * ax + 8.0 * a) * ax - 4.0 * a;
    }
    return 0.0;
}

Image resize_nearest(const ImageView& src, int dst_w, int dst_h) {
    Image dst(dst_w, dst_h, src.channels());
    const double sx = static_cast<double>(src.width()) / static_cast<double>(dst_w);
    const double sy = static_cast<double>(src.height()) / static_cast<double>(dst_h);
    const int c = src.channels();
    for (int y = 0; y < dst_h; ++y) {
        const int src_y = std::clamp(static_cast<int>(std::floor(y * sy)), 0, src.height() - 1);
        const std::uint8_t* srow = src.row(src_y);
        std::uint8_t* drow = dst.row(y);
        for (int x = 0; x < dst_w; ++x) {
            const int src_x = std::clamp(static_cast<int>(std::floor(x * sx)), 0, src.width() - 1);
            std::memcpy(drow + x * c, srow + src_x * c, static_cast<std::size_t>(c));
        }
    }
    return dst;
}

Image resize_bilinear(const ImageView& src, int dst_w, int dst_h) {
    Image dst(dst_w, dst_h, src.channels());
    const int sw = src.width();
    const int sh = src.height();
    const int c = src.channels();
    const double sx = static_cast<double>(sw) / static_cast<double>(dst_w);
    const double sy = static_cast<double>(sh) / static_cast<double>(dst_h);

    for (int y = 0; y < dst_h; ++y) {
        const double fy = (y + 0.5) * sy - 0.5;
        const int y0 = static_cast<int>(std::floor(fy));
        const double wy = fy - y0;
        const int cy0 = std::clamp(y0, 0, sh - 1);
        const int cy1 = std::clamp(y0 + 1, 0, sh - 1);
        const std::uint8_t* r0 = src.row(cy0);
        const std::uint8_t* r1 = src.row(cy1);
        std::uint8_t* drow = dst.row(y);

        for (int x = 0; x < dst_w; ++x) {
            const double fx = (x + 0.5) * sx - 0.5;
            const int x0 = static_cast<int>(std::floor(fx));
            const double wx = fx - x0;
            const int cx0 = std::clamp(x0, 0, sw - 1);
            const int cx1 = std::clamp(x0 + 1, 0, sw - 1);
            const std::uint8_t* p00 = r0 + cx0 * c;
            const std::uint8_t* p10 = r0 + cx1 * c;
            const std::uint8_t* p01 = r1 + cx0 * c;
            const std::uint8_t* p11 = r1 + cx1 * c;
            for (int k = 0; k < c; ++k) {
                const double top = p00[k] * (1.0 - wx) + p10[k] * wx;
                const double bot = p01[k] * (1.0 - wx) + p11[k] * wx;
                drow[x * c + k] = clamp_u8(top * (1.0 - wy) + bot * wy);
            }
        }
    }
    return dst;
}

// 精确像素覆盖面积加权下采样，消除跨行单相位混叠（对齐 cv::INTER_AREA）。
Image resize_area(const ImageView& src, int dst_w, int dst_h) {
    const int sw = src.width();
    const int sh = src.height();
    if (dst_w >= sw && dst_h >= sh) {
        return resize_bilinear(src, dst_w, dst_h);
    }
    const int c = src.channels();
    Image dst(dst_w, dst_h, c);
    const double sx = static_cast<double>(sw) / static_cast<double>(dst_w);
    const double sy = static_cast<double>(sh) / static_cast<double>(dst_h);

    struct Span {
        int start = 0;
        int end = 0;
        std::vector<double> weights;
    };
    auto build_spans = [](int src_len, int dst_len, double scale) {
        std::vector<Span> spans(static_cast<std::size_t>(dst_len));
        for (int i = 0; i < dst_len; ++i) {
            const double f0 = i * scale;
            const double f1 = std::min(static_cast<double>(src_len), (i + 1) * scale);
            const int s0 = std::clamp(static_cast<int>(std::floor(f0)), 0, src_len - 1);
            const int s1 = std::clamp(static_cast<int>(std::ceil(f1)), s0 + 1, src_len);
            Span sp;
            sp.start = s0;
            sp.end = s1;
            double wsum = 0.0;
            for (int s = s0; s < s1; ++s) {
                const double ov = std::min(f1, static_cast<double>(s + 1)) - std::max(f0, static_cast<double>(s));
                const double w = std::max(0.0, ov);
                sp.weights.push_back(w);
                wsum += w;
            }
            if (wsum > 0.0) {
                for (double& w : sp.weights) {
                    w /= wsum;
                }
            } else if (!sp.weights.empty()) {
                sp.weights[0] = 1.0;
            }
            spans[static_cast<std::size_t>(i)] = std::move(sp);
        }
        return spans;
    };

    const auto x_spans = build_spans(sw, dst_w, sx);
    const auto y_spans = build_spans(sh, dst_h, sy);

    for (int y = 0; y < dst_h; ++y) {
        const Span& ys = y_spans[static_cast<std::size_t>(y)];
        std::uint8_t* drow = dst.row(y);
        for (int x = 0; x < dst_w; ++x) {
            const Span& xs = x_spans[static_cast<std::size_t>(x)];
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (int sy_i = ys.start; sy_i < ys.end; ++sy_i) {
                const double wy = ys.weights[static_cast<std::size_t>(sy_i - ys.start)];
                const std::uint8_t* srow = src.row(sy_i);
                for (int sx_i = xs.start; sx_i < xs.end; ++sx_i) {
                    const double w = wy * xs.weights[static_cast<std::size_t>(sx_i - xs.start)];
                    const std::uint8_t* p = srow + sx_i * c;
                    for (int k = 0; k < c; ++k) {
                        acc[k] += p[k] * w;
                    }
                }
            }
            for (int k = 0; k < c; ++k) {
                drow[x * c + k] = clamp_u8(acc[k]);
            }
        }
    }
    return dst;
}

Image resize_bicubic(const ImageView& src, int dst_w, int dst_h) {
    const int sw = src.width();
    const int sh = src.height();
    const int c = src.channels();
    Image dst(dst_w, dst_h, c);
    const double sx = static_cast<double>(sw) / static_cast<double>(dst_w);
    const double sy = static_cast<double>(sh) / static_cast<double>(dst_h);

    for (int y = 0; y < dst_h; ++y) {
        const double fy = (y + 0.5) * sy - 0.5;
        const int iy = static_cast<int>(std::floor(fy));
        double wy[4];
        int cy[4];
        for (int j = 0; j < 4; ++j) {
            wy[j] = cubic_weight(fy - (iy + j - 1));
            cy[j] = std::clamp(iy + j - 1, 0, sh - 1);
        }
        std::uint8_t* drow = dst.row(y);

        for (int x = 0; x < dst_w; ++x) {
            const double fx = (x + 0.5) * sx - 0.5;
            const int ix = static_cast<int>(std::floor(fx));
            double wx[4];
            int cx[4];
            for (int i = 0; i < 4; ++i) {
                wx[i] = cubic_weight(fx - (ix + i - 1));
                cx[i] = std::clamp(ix + i - 1, 0, sw - 1);
            }
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (int j = 0; j < 4; ++j) {
                const std::uint8_t* srow = src.row(cy[j]);
                for (int i = 0; i < 4; ++i) {
                    const double w = wy[j] * wx[i];
                    const std::uint8_t* p = srow + cx[i] * c;
                    for (int k = 0; k < c; ++k) {
                        acc[k] += p[k] * w;
                    }
                }
            }
            for (int k = 0; k < c; ++k) {
                drow[x * c + k] = clamp_u8(acc[k]);
            }
        }
    }
    return dst;
}

} // namespace

Image::Image(int width, int height, int channels, std::uint8_t fill_value) {
    if (width <= 0 || height <= 0 || channels <= 0) {
        return;
    }
    width_ = width;
    height_ = height;
    channels_ = channels;
    data_.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                     static_cast<std::size_t>(channels),
                 fill_value);
}

Image Image::from_view(const ImageView& view) {
    if (view.empty()) {
        return {};
    }
    Image out(view.width(), view.height(), view.channels());
    const auto row_bytes = static_cast<std::size_t>(view.width()) * static_cast<std::size_t>(view.channels());
    for (int y = 0; y < view.height(); ++y) {
        std::memcpy(out.row(y), view.row(y), row_bytes);
    }
    return out;
}

Image Image::from_raw(const std::uint8_t* data, int width, int height, int channels, int stride_bytes) {
    return from_view(ImageView(data, width, height, channels, stride_bytes));
}

void Image::set_bgr(int x, int y, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_ || channels_ < 3) {
        return;
    }
    std::uint8_t* p = ptr(x, y);
    p[0] = b;
    p[1] = g;
    p[2] = r;
    if (channels_ == 4) {
        p[3] = 255;
    }
}

void Image::set_bgra(int x, int y, std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_ || channels_ < 4) {
        return;
    }
    std::uint8_t* p = ptr(x, y);
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
}

void Image::fill_bgr(std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    fill_rect_bgr({0, 0, width_, height_}, b, g, r);
}

void Image::fill_rect_bgr(const Rect& rect, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    if (empty() || channels_ < 3) {
        return;
    }
    const Rect rc = rect.clamped(width_, height_);
    for (int y = rc.y; y < rc.bottom(); ++y) {
        std::uint8_t* rptr = row(y);
        for (int x = rc.x; x < rc.right(); ++x) {
            std::uint8_t* p = rptr + x * channels_;
            p[0] = b;
            p[1] = g;
            p[2] = r;
            if (channels_ == 4) {
                p[3] = 255;
            }
        }
    }
}

void bgr_to_hsv_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r,
                      std::uint8_t& out_h, std::uint8_t& out_s, std::uint8_t& out_v) {
    const int max_v = std::max({static_cast<int>(b), static_cast<int>(g), static_cast<int>(r)});
    const int min_v = std::min({static_cast<int>(b), static_cast<int>(g), static_cast<int>(r)});
    const int diff = max_v - min_v;
    out_v = static_cast<std::uint8_t>(max_v);
    if (max_v == 0 || diff == 0) {
        out_s = 0;
        out_h = 0;
        return;
    }
    out_s = clamp_u8(255.0 * static_cast<double>(diff) / static_cast<double>(max_v));
    double h = 0.0;
    if (max_v == r) {
        h = 60.0 * static_cast<double>(static_cast<int>(g) - static_cast<int>(b)) / static_cast<double>(diff);
    } else if (max_v == g) {
        h = 120.0 + 60.0 * static_cast<double>(static_cast<int>(b) - static_cast<int>(r)) / static_cast<double>(diff);
    } else {
        h = 240.0 + 60.0 * static_cast<double>(static_cast<int>(r) - static_cast<int>(g)) / static_cast<double>(diff);
    }
    if (h < 0.0) {
        h += 360.0;
    }
    // OpenCV 8-bit HSV 将色相压缩到 [0, 179]。
    int h8 = static_cast<int>(std::lround(h * 0.5));
    if (h8 >= 180) {
        h8 -= 180;
    }
    out_h = static_cast<std::uint8_t>(std::clamp(h8, 0, 179));
}

Image bgr_to_hsv(const ImageView& src) {
    if (src.empty() || src.channels() < 3) {
        return {};
    }
    Image out(src.width(), src.height(), 3);
    const int sc = src.channels();
    for (int y = 0; y < src.height(); ++y) {
        const std::uint8_t* srow = src.row(y);
        std::uint8_t* drow = out.row(y);
        for (int x = 0; x < src.width(); ++x) {
            const std::uint8_t* sp = srow + x * sc;
            std::uint8_t* dp = drow + x * 3;
            bgr_to_hsv_pixel(sp[0], sp[1], sp[2], dp[0], dp[1], dp[2]);
        }
    }
    return out;
}

Image to_bgr24(const ImageView& src) {
    if (src.empty()) {
        return {};
    }
    if (src.channels() == 3) {
        return Image::from_view(src);
    }
    Image out(src.width(), src.height(), 3);
    const int sc = src.channels();
    for (int y = 0; y < src.height(); ++y) {
        const std::uint8_t* srow = src.row(y);
        std::uint8_t* drow = out.row(y);
        for (int x = 0; x < src.width(); ++x) {
            std::uint8_t* dp = drow + x * 3;
            if (sc == 1) {
                const std::uint8_t g = srow[x];
                dp[0] = g;
                dp[1] = g;
                dp[2] = g;
            } else {
                const std::uint8_t* sp = srow + x * sc;
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
            }
        }
    }
    return out;
}

Image to_gray8(const ImageView& src) {
    if (src.empty()) {
        return {};
    }
    if (src.channels() == 1) {
        return Image::from_view(src);
    }
    Image out(src.width(), src.height(), 1);
    const int sc = src.channels();
    for (int y = 0; y < src.height(); ++y) {
        const std::uint8_t* srow = src.row(y);
        std::uint8_t* drow = out.row(y);
        for (int x = 0; x < src.width(); ++x) {
            const std::uint8_t* sp = srow + x * sc;
            drow[x] = clamp_u8(0.114 * sp[0] + 0.587 * sp[1] + 0.299 * sp[2]);
        }
    }
    return out;
}

Image extract_alpha_channel(const ImageView& src) {
    if (src.empty()) {
        return {};
    }
    if (src.channels() < 4) {
        return Image(src.width(), src.height(), 1, 255);
    }
    Image out(src.width(), src.height(), 1);
    for (int y = 0; y < src.height(); ++y) {
        const std::uint8_t* srow = src.row(y);
        std::uint8_t* drow = out.row(y);
        for (int x = 0; x < src.width(); ++x) {
            drow[x] = srow[x * 4 + 3];
        }
    }
    return out;
}

Image resize(const ImageView& src, int dst_w, int dst_h, InterpMode mode) {
    if (src.empty() || dst_w <= 0 || dst_h <= 0) {
        return {};
    }
    if (src.width() == dst_w && src.height() == dst_h) {
        return Image::from_view(src);
    }
    switch (mode) {
    case InterpMode::Nearest:
        return resize_nearest(src, dst_w, dst_h);
    case InterpMode::Bilinear:
        return resize_bilinear(src, dst_w, dst_h);
    case InterpMode::Area:
        return resize_area(src, dst_w, dst_h);
    case InterpMode::Bicubic:
        return resize_bicubic(src, dst_w, dst_h);
    }
    return resize_bilinear(src, dst_w, dst_h);
}

Image make_rect_kernel(int width, int height) {
    if (width <= 0 || height <= 0) {
        return {};
    }
    return Image(width, height, 1, 1);
}

Image make_ellipse_kernel(int width, int height) {
    if (width <= 0 || height <= 0) {
        return {};
    }
    Image k(width, height, 1, 0);
    const int rx = width / 2;
    const int ry = height / 2;
    if (rx == 0 || ry == 0) {
        return Image(width, height, 1, 1);
    }
    const double rx2 = static_cast<double>(rx * rx);
    const double ry2 = static_cast<double>(ry * ry);
    for (int y = 0; y < height; ++y) {
        const double dy = static_cast<double>(y - ry);
        std::uint8_t* row = k.row(y);
        for (int x = 0; x < width; ++x) {
            const double dx = static_cast<double>(x - rx);
            // 与 OpenCV getStructuringElement(MORPH_ELLIPSE) 几何一致。
            if ((dx * dx) / rx2 + (dy * dy) / ry2 <= 1.0 + 1e-9) {
                row[x] = 1;
            }
        }
    }
    return k;
}

Image dilate_binary(const ImageView& mask, const ImageView& kernel, int iterations) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    if (kernel.empty() || kernel.channels() != 1 || iterations <= 0) {
        return Image::from_view(mask);
    }
    const int w = mask.width();
    const int h = mask.height();
    const int ax = kernel.width() / 2;
    const int ay = kernel.height() / 2;

    // 将核按行压缩成水平区间 [x0, x1]，无论前景稀疏还是密集都能以极少分支批量填充。
    struct RowSpan {
        int dy = 0;
        int dx0 = 0;
        int dx1 = 0;
    };
    std::vector<RowSpan> spans;
    for (int ky = 0; ky < kernel.height(); ++ky) {
        const std::uint8_t* krow = kernel.row(ky);
        int x = 0;
        while (x < kernel.width()) {
            while (x < kernel.width() && krow[x] == 0) {
                ++x;
            }
            if (x >= kernel.width()) {
                break;
            }
            const int start = x;
            while (x < kernel.width() && krow[x] != 0) {
                ++x;
            }
            spans.push_back({ky - ay, start - ax, x - 1 - ax});
        }
    }

    Image cur = Image::from_view(mask);
    Image next(w, h, 1, 0);
    for (int iter = 0; iter < iterations; ++iter) {
        std::fill(next.data(), next.data() + next.byte_size(), std::uint8_t{0});
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* srow = cur.row(y);
            int x = 0;
            while (x < w) {
                while (x < w && srow[x] == 0) {
                    ++x;
                }
                if (x >= w) {
                    break;
                }
                const int run_start = x;
                while (x < w && srow[x] != 0) {
                    ++x;
                }
                const int run_end = x - 1;
                // 连续前景游程一次性按核行区间扩宽，避免大面积沙滩铺屏时 O(W*H*K^2) 退化。
                for (const RowSpan& sp : spans) {
                    const int ny = y + sp.dy;
                    if (ny < 0 || ny >= h) {
                        continue;
                    }
                    const int nx0 = std::max(0, run_start + sp.dx0);
                    const int nx1 = std::min(w - 1, run_end + sp.dx1);
                    if (nx0 <= nx1) {
                        std::memset(next.row(ny) + nx0, 255, static_cast<std::size_t>(nx1 - nx0 + 1));
                    }
                }
            }
        }
        std::swap(cur, next);
    }
    return cur;
}

int count_nonzero(const ImageView& mask) {
    if (mask.empty() || mask.channels() != 1) {
        return 0;
    }
    int count = 0;
    for (int y = 0; y < mask.height(); ++y) {
        const std::uint8_t* row = mask.row(y);
        for (int x = 0; x < mask.width(); ++x) {
            count += (row[x] != 0) ? 1 : 0;
        }
    }
    return count;
}

int count_nonzero(const ImageView& mask, const Rect& roi) {
    return count_nonzero(mask.subview(roi));
}

std::vector<ComponentStat> connected_components(const ImageView& binary_mask) {
    std::vector<ComponentStat> result;
    if (binary_mask.empty() || binary_mask.channels() != 1) {
        return result;
    }
    const int w = binary_mask.width();
    const int h = binary_mask.height();
    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    std::vector<Point> queue;
    queue.reserve(256);

    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = binary_mask.row(y);
        for (int x = 0; x < w; ++x) {
            const auto idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            if (row[x] == 0 || visited[idx] != 0) {
                continue;
            }
            visited[idx] = 1;
            queue.clear();
            queue.push_back({x, y});
            int min_x = x;
            int max_x = x;
            int min_y = y;
            int max_y = y;
            int area = 0;

            for (std::size_t head = 0; head < queue.size(); ++head) {
                const Point p = queue[head];
                ++area;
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
                    if (visited[nidx] == 0 && binary_mask.row(ny)[nx] != 0) {
                        visited[nidx] = 1;
                        queue.push_back({nx, ny});
                    }
                }
            }
            result.push_back({min_x, min_y, max_x - min_x + 1, max_y - min_y + 1, area});
        }
    }
    return result;
}

} // namespace petit
