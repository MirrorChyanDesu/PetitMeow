#include "petit/image.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <queue>
#include <vector>

namespace petit {

namespace {

// O(W*H) 可分离矩形二值膨胀/腐蚀，避免大核（如 31x31 闭运算）在移动端拖慢帧率。
Image rect_morph_sep(const ImageView& mask, int ksize, bool is_dilate) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    const int k = std::max(1, ksize);
    if (k == 1) {
        return Image::from_view(mask);
    }
    const int w = mask.width();
    const int h = mask.height();
    const int r_lo = k / 2;
    const int r_hi = k - 1 - r_lo;

    Image tmp(w, h, 1, 0);
    std::vector<int> prefix(static_cast<std::size_t>(w + 1), 0);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = mask.row(y);
        prefix[0] = 0;
        for (int x = 0; x < w; ++x) {
            prefix[static_cast<std::size_t>(x + 1)] = prefix[static_cast<std::size_t>(x)] + (sr[x] != 0 ? 1 : 0);
        }
        std::uint8_t* dr = tmp.row(y);
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - r_lo);
            const int x1 = std::min(w - 1, x + r_hi);
            const int cnt = prefix[static_cast<std::size_t>(x1 + 1)] - prefix[static_cast<std::size_t>(x0)];
            if (is_dilate) {
                dr[x] = (cnt > 0) ? 255 : 0;
            } else {
                dr[x] = (cnt == (x1 - x0 + 1)) ? 255 : 0;
            }
        }
    }

    Image out(w, h, 1, 0);
    std::vector<int> vprefix(static_cast<std::size_t>(h + 1), 0);
    for (int x = 0; x < w; ++x) {
        vprefix[0] = 0;
        for (int y = 0; y < h; ++y) {
            vprefix[static_cast<std::size_t>(y + 1)] =
                vprefix[static_cast<std::size_t>(y)] + (tmp.row(y)[x] != 0 ? 1 : 0);
        }
        for (int y = 0; y < h; ++y) {
            const int y0 = std::max(0, y - r_lo);
            const int y1 = std::min(h - 1, y + r_hi);
            const int cnt = vprefix[static_cast<std::size_t>(y1 + 1)] - vprefix[static_cast<std::size_t>(y0)];
            if (is_dilate) {
                out.row(y)[x] = (cnt > 0) ? 255 : 0;
            } else {
                out.row(y)[x] = (cnt == (y1 - y0 + 1)) ? 255 : 0;
            }
        }
    }
    return out;
}

double srgb_to_linear(double c) {
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double lab_f(double t) {
    constexpr double kDelta = 6.0 / 29.0;
    constexpr double kDelta3 = kDelta * kDelta * kDelta;
    return (t > kDelta3) ? std::cbrt(t) : (t / (3.0 * kDelta * kDelta) + 4.0 / 29.0);
}

void write_le16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void write_le32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

} // namespace

Image erode_binary(const ImageView& mask, const ImageView& kernel, int iterations) {
    if (mask.empty() || mask.channels() != 1 || kernel.empty() || kernel.channels() != 1) {
        return {};
    }
    if (iterations <= 0) {
        return Image::from_view(mask);
    }
    const int kw = kernel.width();
    const int kh = kernel.height();
    const int cx = kw / 2;
    const int cy = kh / 2;
    std::vector<std::pair<int, int>> offsets;
    for (int ky = 0; ky < kh; ++ky) {
        const std::uint8_t* kr = kernel.row(ky);
        for (int kx = 0; kx < kw; ++kx) {
            if (kr[kx] != 0) {
                offsets.emplace_back(kx - cx, ky - cy);
            }
        }
    }
    if (offsets.empty()) {
        return Image::from_view(mask);
    }

    Image cur = Image::from_view(mask);
    const int w = cur.width();
    const int h = cur.height();
    for (int it = 0; it < iterations; ++it) {
        Image next(w, h, 1, 0);
        for (int y = 0; y < h; ++y) {
            std::uint8_t* nr = next.row(y);
            for (int x = 0; x < w; ++x) {
                if (cur.row(y)[x] == 0) {
                    continue;
                }
                bool all_on = true;
                for (const auto& [ox, oy] : offsets) {
                    const int nx = x + ox;
                    const int ny = y + oy;
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h || cur.row(ny)[nx] == 0) {
                        all_on = false;
                        break;
                    }
                }
                if (all_on) {
                    nr[x] = 255;
                }
            }
        }
        cur = std::move(next);
    }
    return cur;
}

Image morph_open_binary(const ImageView& mask, int ksize) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    if (ksize <= 1) {
        return Image::from_view(mask);
    }
    const Image eroded = rect_morph_sep(mask, ksize, /*is_dilate=*/false);
    return rect_morph_sep(eroded.view(), ksize, /*is_dilate=*/true);
}

Image morph_close_binary(const ImageView& mask, int ksize) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    if (ksize <= 1) {
        return Image::from_view(mask);
    }
    const Image dilated = rect_morph_sep(mask, ksize, /*is_dilate=*/true);
    return rect_morph_sep(dilated.view(), ksize, /*is_dilate=*/false);
}

Image fill_small_holes_binary(const ImageView& mask, int max_hole_area) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    Image out = Image::from_view(mask);
    if (max_hole_area <= 0) {
        return out;
    }
    const int w = out.width();
    const int h = out.height();
    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w * h), 0);
    std::vector<int> comp;
    std::queue<int> q;
    constexpr int kDx[4] = {-1, 1, 0, 0};
    constexpr int kDy[4] = {0, 0, -1, 1};

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int start = y * w + x;
            if (visited[static_cast<std::size_t>(start)] != 0 || out.row(y)[x] != 0) {
                continue;
            }
            comp.clear();
            bool touches_border = false;
            visited[static_cast<std::size_t>(start)] = 1;
            q.push(start);
            while (!q.empty()) {
                const int idx = q.front();
                q.pop();
                comp.push_back(idx);
                const int cx = idx % w;
                const int cy = idx / w;
                if (cx == 0 || cy == 0 || cx == w - 1 || cy == h - 1) {
                    touches_border = true;
                }
                for (int d = 0; d < 4; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                    const int nidx = ny * w + nx;
                    if (visited[static_cast<std::size_t>(nidx)] == 0 && out.row(ny)[nx] == 0) {
                        visited[static_cast<std::size_t>(nidx)] = 1;
                        q.push(nidx);
                    }
                }
            }
            if (!touches_border && static_cast<int>(comp.size()) <= max_hole_area) {
                for (int idx : comp) {
                    out.row(idx / w)[idx % w] = 255;
                }
            }
        }
    }
    return out;
}

Image filter_components_by_area(const ImageView& mask, int min_area, int max_area) {
    if (mask.empty() || mask.channels() != 1) {
        return {};
    }
    const int w = mask.width();
    const int h = mask.height();
    Image out(w, h, 1, 0);
    std::vector<std::uint8_t> visited(static_cast<std::size_t>(w * h), 0);
    std::vector<int> comp;
    std::queue<int> q;
    constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int start = y * w + x;
            if (visited[static_cast<std::size_t>(start)] != 0 || mask.row(y)[x] == 0) {
                continue;
            }
            comp.clear();
            visited[static_cast<std::size_t>(start)] = 1;
            q.push(start);
            while (!q.empty()) {
                const int idx = q.front();
                q.pop();
                comp.push_back(idx);
                const int cx = idx % w;
                const int cy = idx / w;
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                    const int nidx = ny * w + nx;
                    if (visited[static_cast<std::size_t>(nidx)] == 0 && mask.row(ny)[nx] != 0) {
                        visited[static_cast<std::size_t>(nidx)] = 1;
                        q.push(nidx);
                    }
                }
            }
            const int area = static_cast<int>(comp.size());
            if (area >= min_area && (max_area <= 0 || area <= max_area)) {
                for (int idx : comp) {
                    out.row(idx / w)[idx % w] = 255;
                }
            }
        }
    }
    return out;
}

std::vector<float> gaussian_blur_1d_sep(const std::vector<float>& src, int w, int h, double sigma) {
    const auto n = static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h));
    if (w <= 0 || h <= 0 || src.size() < n) {
        return {};
    }
    if (sigma <= 0.1) {
        return std::vector<float>(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(n));
    }
    const int radius = std::clamp(static_cast<int>(std::ceil(sigma * 2.5)), 1, 48);
    std::vector<float> k(static_cast<std::size_t>(2 * radius + 1), 0.0f);
    double sum = 0.0;
    const double inv_2s2 = 1.0 / (2.0 * sigma * sigma);
    for (int i = -radius; i <= radius; ++i) {
        const double val = std::exp(-static_cast<double>(i * i) * inv_2s2);
        k[static_cast<std::size_t>(i + radius)] = static_cast<float>(val);
        sum += val;
    }
    for (float& v : k) {
        v = static_cast<float>(v / sum);
    }

    std::vector<float> tmp(n, 0.0f);
    for (int y = 0; y < h; ++y) {
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int i = -radius; i <= radius; ++i) {
                const int sx = std::clamp(x + i, 0, w - 1);
                acc += src[row_off + static_cast<std::size_t>(sx)] * k[static_cast<std::size_t>(i + radius)];
            }
            tmp[row_off + static_cast<std::size_t>(x)] = acc;
        }
    }

    std::vector<float> out(n, 0.0f);
    for (int y = 0; y < h; ++y) {
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int i = -radius; i <= radius; ++i) {
                const int sy = std::clamp(y + i, 0, h - 1);
                acc += tmp[static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] *
                       k[static_cast<std::size_t>(i + radius)];
            }
            out[row_off + static_cast<std::size_t>(x)] = acc;
        }
    }
    return out;
}

std::vector<float> masked_gaussian_blur(const std::vector<float>& values,
                                        const ImageView& mask,
                                        int w,
                                        int h,
                                        double sigma) {
    const auto n = static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h));
    if (w <= 0 || h <= 0 || values.size() < n || mask.empty() || mask.width() != w || mask.height() != h) {
        return {};
    }
    std::vector<float> num(n, 0.0f);
    std::vector<float> den(n, 0.0f);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* mr = mask.row(y);
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            if (mr[x] != 0) {
                const auto idx = row_off + static_cast<std::size_t>(x);
                num[idx] = values[idx];
                den[idx] = 1.0f;
            }
        }
    }
    const auto bnum = gaussian_blur_1d_sep(num, w, h, sigma);
    const auto bden = gaussian_blur_1d_sep(den, w, h, sigma);
    std::vector<float> out(n, 0.0f);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = (bden[i] > 1e-4f) ? (bnum[i] / bden[i]) : values[i];
    }
    return out;
}

void bgr_to_lab_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r,
                      double& out_l, double& out_a, double& out_b) {
    const double rl = srgb_to_linear(static_cast<double>(r) / 255.0);
    const double gl = srgb_to_linear(static_cast<double>(g) / 255.0);
    const double bl = srgb_to_linear(static_cast<double>(b) / 255.0);

    // D65 sRGB -> CIE XYZ（与 OpenCV cvtColor(COLOR_BGR2Lab) 保持一致）。
    const double x = (0.412453 * rl + 0.357580 * gl + 0.180423 * bl) / 0.950456;
    const double y = (0.212671 * rl + 0.715160 * gl + 0.072169 * bl);
    const double z = (0.019334 * rl + 0.119193 * gl + 0.950227 * bl) / 1.088754;

    const double fx = lab_f(x);
    const double fy = lab_f(y);
    const double fz = lab_f(z);
    out_l = 116.0 * fy - 16.0;
    out_a = 500.0 * (fx - fy);
    out_b = 200.0 * (fy - fz);
}

double patch_gray_std(const ImageView& gray, const Rect& roi) {
    if (gray.empty() || gray.channels() != 1) {
        return 0.0;
    }
    const Rect r = roi.empty() ? Rect{0, 0, gray.width(), gray.height()} : roi.clamped(gray.width(), gray.height());
    if (r.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    double sum_sq = 0.0;
    const int n = r.w * r.h;
    for (int y = r.y; y < r.bottom(); ++y) {
        const std::uint8_t* row = gray.row(y);
        for (int x = r.x; x < r.right(); ++x) {
            const double v = static_cast<double>(row[x]);
            sum += v;
            sum_sq += v * v;
        }
    }
    const double mean = sum / static_cast<double>(n);
    const double var = std::max(0.0, sum_sq / static_cast<double>(n) - mean * mean);
    return std::sqrt(var);
}

double mean_absdiff_gray(const ImageView& a, const ImageView& b, const ImageView& mask) {
    if (a.empty() || b.empty() || a.width() != b.width() || a.height() != b.height() ||
        a.channels() != b.channels()) {
        return 0.0;
    }
    const int w = a.width();
    const int h = a.height();
    const int c = a.channels();
    const bool has_mask = !mask.empty() && mask.channels() == 1 && mask.width() == w && mask.height() == h;
    double sum = 0.0;
    std::size_t count = 0;
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* ra = a.row(y);
        const std::uint8_t* rb = b.row(y);
        const std::uint8_t* rm = has_mask ? mask.row(y) : nullptr;
        for (int x = 0; x < w; ++x) {
            if (has_mask && rm[x] == 0) {
                continue;
            }
            for (int k = 0; k < c; ++k) {
                sum += std::abs(static_cast<int>(ra[x * c + k]) - static_cast<int>(rb[x * c + k]));
                ++count;
            }
        }
    }
    return (count > 0) ? (sum / static_cast<double>(count)) : 0.0;
}

double median_laplacian_abs(const ImageView& gray, const ImageView& mask) {
    if (gray.empty() || gray.channels() != 1 || gray.width() < 3 || gray.height() < 3) {
        return 0.0;
    }
    const int w = gray.width();
    const int h = gray.height();
    const bool has_mask = !mask.empty() && mask.channels() == 1 && mask.width() == w && mask.height() == h;
    std::vector<double> vals;
    // 隔点采样兼顾速度与分布准确性。
    const int step = (w * h > 160000) ? 2 : 1;
    vals.reserve(static_cast<std::size_t>((w / step) * (h / step) / 2));
    for (int y = 1; y < h - 1; y += step) {
        const std::uint8_t* ru = gray.row(y - 1);
        const std::uint8_t* rc = gray.row(y);
        const std::uint8_t* rd = gray.row(y + 1);
        const std::uint8_t* rm = has_mask ? mask.row(y) : nullptr;
        for (int x = 1; x < w - 1; x += step) {
            if (has_mask && rm[x] == 0) continue;
            const int lap = static_cast<int>(ru[x]) + static_cast<int>(rd[x]) +
                            static_cast<int>(rc[x - 1]) + static_cast<int>(rc[x + 1]) -
                            4 * static_cast<int>(rc[x]);
            vals.push_back(static_cast<double>(std::abs(lap)));
        }
    }
    return median(std::move(vals));
}

Result<bool> save_bmp_file(const std::filesystem::path& path, const ImageView& img) {
    if (img.empty()) {
        return Result<bool>::failure("无法保存空图像");
    }
    const Image bgr = to_bgr24(img);
    const int w = bgr.width();
    const int h = bgr.height();
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(w) * 3u;
    const std::uint32_t padded_row = (row_bytes + 3u) & ~3u;
    const std::uint32_t pixel_bytes = padded_row * static_cast<std::uint32_t>(h);
    constexpr std::uint32_t kHeaderSize = 54u;

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return Result<bool>::failure("无法打开 BMP 输出文件: " + path.string());
    }

    std::uint8_t hdr[kHeaderSize]{};
    hdr[0] = 'B';
    hdr[1] = 'M';
    write_le32(hdr + 2, kHeaderSize + pixel_bytes);
    write_le32(hdr + 10, kHeaderSize);
    write_le32(hdr + 14, 40u); // BITMAPINFOHEADER
    write_le32(hdr + 18, static_cast<std::uint32_t>(w));
    write_le32(hdr + 22, static_cast<std::uint32_t>(h));
    write_le16(hdr + 26, 1u);
    write_le16(hdr + 28, 24u);
    write_le32(hdr + 34, pixel_bytes);
    ofs.write(reinterpret_cast<const char*>(hdr), kHeaderSize);

    const std::uint8_t pad[3] = {0, 0, 0};
    const std::uint32_t pad_len = padded_row - row_bytes;
    // 标准 BMP 为自底向上行序。
    for (int y = h - 1; y >= 0; --y) {
        ofs.write(reinterpret_cast<const char*>(bgr.row(y)), static_cast<std::streamsize>(row_bytes));
        if (pad_len > 0) {
            ofs.write(reinterpret_cast<const char*>(pad), static_cast<std::streamsize>(pad_len));
        }
    }
    if (!ofs.good()) {
        return Result<bool>::failure("写入 BMP 文件失败: " + path.string());
    }
    return Result<bool>::success(true);
}

} // namespace petit
