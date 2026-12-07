#include "petit/image.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace petit {

namespace {

constexpr double kPi = 3.14159265358979323846;

double match_patch_unmasked(const ImageView& patch, const ImageView& templ, MatchMethod method) {
    const int w = templ.width();
    const int h = templ.height();
    const int c = templ.channels();
    const int sc = patch.channels();
    const double n = static_cast<double>(w * h);

    double sum_i[3] = {0.0, 0.0, 0.0};
    double sum_t[3] = {0.0, 0.0, 0.0};
    double sq_i[3] = {0.0, 0.0, 0.0};
    double sq_t[3] = {0.0, 0.0, 0.0};
    double dot[3] = {0.0, 0.0, 0.0};

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* prow = patch.row(y);
        const std::uint8_t* trow = templ.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* pp = prow + x * sc;
            const std::uint8_t* tp = trow + x * c;
            for (int k = 0; k < c; ++k) {
                const double iv = static_cast<double>(pp[k]);
                const double tv = static_cast<double>(tp[k]);
                sum_i[k] += iv;
                sum_t[k] += tv;
                sq_i[k] += iv * iv;
                sq_t[k] += tv * tv;
                dot[k] += iv * tv;
            }
        }
    }

    if (method == MatchMethod::CCoeffNormed) {
        double num = 0.0;
        double var_i = 0.0;
        double var_t = 0.0;
        for (int k = 0; k < c; ++k) {
            const double mi = sum_i[k] / n;
            const double mt = sum_t[k] / n;
            num += dot[k] - sum_i[k] * mt;
            var_i += std::max(0.0, sq_i[k] - sum_i[k] * mi);
            var_t += std::max(0.0, sq_t[k] - sum_t[k] * mt);
        }
        // 抑制纯色/近常量区域的 IEEE-754 抵消残差，防止白屏/黑屏误匹配为 1.0。
        const double min_var = 1e-4 * n * static_cast<double>(c);
        if (var_i <= min_var || var_t <= min_var) {
            return 0.0;
        }
        const double den = std::sqrt(var_i * var_t);
        if (den <= 1e-12) {
            return 0.0;
        }
        return std::clamp(num / den, -1.0, 1.0);
    }

    double sq_diff = 0.0;
    double norm_i = 0.0;
    double norm_t = 0.0;
    for (int k = 0; k < c; ++k) {
        sq_diff += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
        norm_i += sq_i[k];
        norm_t += sq_t[k];
    }
    const double den = std::sqrt(norm_i * norm_t);
    if (den <= 1e-12) {
        return (sq_diff <= 1e-12) ? 1.0 : 0.0;
    }
    return std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
}

double match_patch_masked(const ImageView& patch,
                          const ImageView& templ,
                          const ImageView& mask,
                          MatchMethod method) {
    const int w = templ.width();
    const int h = templ.height();
    const int c = templ.channels();
    const int sc = patch.channels();

    double w_sum = 0.0;
    double sum_i[3] = {0.0, 0.0, 0.0};
    double sum_t[3] = {0.0, 0.0, 0.0};
    double sq_i[3] = {0.0, 0.0, 0.0};
    double sq_t[3] = {0.0, 0.0, 0.0};
    double dot[3] = {0.0, 0.0, 0.0};

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* prow = patch.row(y);
        const std::uint8_t* trow = templ.row(y);
        const std::uint8_t* mrow = mask.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t mv = mrow[x];
            if (mv == 0) {
                continue;
            }
            const double weight = static_cast<double>(mv) / 255.0;
            w_sum += weight;
            const std::uint8_t* pp = prow + x * sc;
            const std::uint8_t* tp = trow + x * c;
            for (int k = 0; k < c; ++k) {
                const double iv = static_cast<double>(pp[k]);
                const double tv = static_cast<double>(tp[k]);
                sum_i[k] += weight * iv;
                sum_t[k] += weight * tv;
                sq_i[k] += weight * iv * iv;
                sq_t[k] += weight * tv * tv;
                dot[k] += weight * iv * tv;
            }
        }
    }

    if (w_sum <= 1e-12) {
        return 0.0;
    }

    if (method == MatchMethod::CCoeffNormed) {
        double num = 0.0;
        double var_i = 0.0;
        double var_t = 0.0;
        for (int k = 0; k < c; ++k) {
            const double mi = sum_i[k] / w_sum;
            const double mt = sum_t[k] / w_sum;
            num += dot[k] - sum_i[k] * mt - sum_t[k] * mi + w_sum * mi * mt;
            var_i += std::max(0.0, sq_i[k] - 2.0 * mi * sum_i[k] + w_sum * mi * mi);
            var_t += std::max(0.0, sq_t[k] - 2.0 * mt * sum_t[k] + w_sum * mt * mt);
        }
        const double min_var = 1e-4 * w_sum * static_cast<double>(c);
        if (var_i <= min_var || var_t <= min_var) {
            return 0.0;
        }
        const double den = std::sqrt(var_i * var_t);
        if (den <= 1e-12) {
            return 0.0;
        }
        return std::clamp(num / den, -1.0, 1.0);
    }

    double sq_diff = 0.0;
    double norm_i = 0.0;
    double norm_t = 0.0;
    for (int k = 0; k < c; ++k) {
        sq_diff += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
        norm_i += sq_i[k];
        norm_t += sq_t[k];
    }
    const double den = std::sqrt(norm_i * norm_t);
    if (den <= 1e-12) {
        return (sq_diff <= 1e-12) ? 1.0 : 0.0;
    }
    return std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
}

} // namespace

double match_patch_score(const ImageView& patch,
                         const ImageView& templ,
                         MatchMethod method,
                         const ImageView& mask) {
    if (patch.empty() || templ.empty()) {
        return 0.0;
    }
    if (patch.width() != templ.width() || patch.height() != templ.height()) {
        return 0.0;
    }
    if (templ.channels() != 1 && templ.channels() != 3) {
        return 0.0;
    }
    if (patch.channels() < templ.channels()) {
        return 0.0;
    }
    if (!mask.empty()) {
        if (mask.width() != templ.width() || mask.height() != templ.height() || mask.channels() != 1) {
            return 0.0;
        }
        return match_patch_masked(patch, templ, mask, method);
    }
    return match_patch_unmasked(patch, templ, method);
}

MatchResult match_template_best(const ImageView& src,
                                const ImageView& templ,
                                MatchMethod method,
                                const ImageView& mask) {
    MatchResult best;
    if (src.empty() || templ.empty()) {
        return best;
    }
    const int sw = src.width();
    const int sh = src.height();
    const int tw = templ.width();
    const int th = templ.height();
    const int c = templ.channels();
    if (sw < tw || sh < th || (c != 1 && c != 3) || src.channels() < c) {
        return best;
    }

    const int out_w = sw - tw + 1;
    const int out_h = sh - th + 1;
    best.score = -std::numeric_limits<double>::infinity();

    if (!mask.empty()) {
        if (mask.width() != tw || mask.height() != th || mask.channels() != 1) {
            return {};
        }
        // 预提取非零掩膜像素，减少透明区无效乘法。
        struct MaskedTap {
            int x;
            int y;
            double w;
            double t[3];
        };
        std::vector<MaskedTap> taps;
        taps.reserve(static_cast<std::size_t>(tw * th));
        double w_sum = 0.0;
        double sum_t[3] = {0.0, 0.0, 0.0};
        double sq_t[3] = {0.0, 0.0, 0.0};
        for (int ty = 0; ty < th; ++ty) {
            const std::uint8_t* trow = templ.row(ty);
            const std::uint8_t* mrow = mask.row(ty);
            for (int tx = 0; tx < tw; ++tx) {
                if (mrow[tx] == 0) {
                    continue;
                }
                const double wv = static_cast<double>(mrow[tx]) / 255.0;
                MaskedTap tap{tx, ty, wv, {0.0, 0.0, 0.0}};
                for (int k = 0; k < c; ++k) {
                    const double tv = static_cast<double>(trow[tx * c + k]);
                    tap.t[k] = tv;
                    sum_t[k] += wv * tv;
                    sq_t[k] += wv * tv * tv;
                }
                w_sum += wv;
                taps.push_back(tap);
            }
        }
        if (w_sum <= 1e-12) {
            return {};
        }
        double mean_t[3] = {0.0, 0.0, 0.0};
        double var_t_total = 0.0;
        double norm_t_total = 0.0;
        for (int k = 0; k < c; ++k) {
            mean_t[k] = sum_t[k] / w_sum;
            var_t_total += std::max(0.0, sq_t[k] - 2.0 * mean_t[k] * sum_t[k] + w_sum * mean_t[k] * mean_t[k]);
            norm_t_total += sq_t[k];
        }
        const int sc = src.channels();
        for (int y = 0; y < out_h; ++y) {
            for (int x = 0; x < out_w; ++x) {
                double sum_i[3] = {0.0, 0.0, 0.0};
                double sq_i[3] = {0.0, 0.0, 0.0};
                double dot[3] = {0.0, 0.0, 0.0};
                for (const MaskedTap& tap : taps) {
                    const std::uint8_t* sp = src.row(y + tap.y) + (x + tap.x) * sc;
                    for (int k = 0; k < c; ++k) {
                        const double iv = static_cast<double>(sp[k]);
                        const double wiv = tap.w * iv;
                        sum_i[k] += wiv;
                        sq_i[k] += wiv * iv;
                        dot[k] += wiv * tap.t[k];
                    }
                }
                double score = 0.0;
                if (method == MatchMethod::CCoeffNormed) {
                    double num = 0.0;
                    double var_i = 0.0;
                    for (int k = 0; k < c; ++k) {
                        const double mi = sum_i[k] / w_sum;
                        num += dot[k] - sum_i[k] * mean_t[k] - sum_t[k] * mi + w_sum * mi * mean_t[k];
                        var_i += std::max(0.0, sq_i[k] - 2.0 * mi * sum_i[k] + w_sum * mi * mi);
                    }
                    const double min_var = 1e-4 * w_sum * static_cast<double>(c);
                    if (var_i <= min_var || var_t_total <= min_var) {
                        score = 0.0;
                    } else {
                        const double den = std::sqrt(var_i * var_t_total);
                        score = (den <= 1e-12) ? 0.0 : std::clamp(num / den, -1.0, 1.0);
                    }
                } else {
                    double sq_diff = 0.0;
                    double norm_i = 0.0;
                    for (int k = 0; k < c; ++k) {
                        sq_diff += std::max(0.0, sq_i[k] - 2.0 * dot[k] + sq_t[k]);
                        norm_i += sq_i[k];
                    }
                    const double den = std::sqrt(norm_i * norm_t_total);
                    score = (den <= 1e-12) ? ((sq_diff <= 1e-12) ? 1.0 : 0.0)
                                           : std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
                }
                if (score > best.score) {
                    best.score = score;
                    best.location = {x, y};
                    best.valid = true;
                }
            }
        }
        return best;
    }

    // 无掩膜路径：用双精度积分图 O(1) 获取窗口一阶/二阶矩，内循环仅做模板点积。
    const int iw = sw + 1;
    const int ih = sh + 1;
    const auto plane_size = static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih);
    std::vector<double> sat_sum(plane_size * static_cast<std::size_t>(c), 0.0);
    std::vector<double> sat_sq(plane_size * static_cast<std::size_t>(c), 0.0);
    const int sc = src.channels();

    for (int y = 0; y < sh; ++y) {
        const std::uint8_t* srow = src.row(y);
        double row_sum[3] = {0.0, 0.0, 0.0};
        double row_sq[3] = {0.0, 0.0, 0.0};
        for (int x = 0; x < sw; ++x) {
            const std::uint8_t* sp = srow + x * sc;
            for (int k = 0; k < c; ++k) {
                const double v = static_cast<double>(sp[k]);
                row_sum[k] += v;
                row_sq[k] += v * v;
                const auto off = static_cast<std::size_t>(k) * plane_size;
                const auto cur_idx = off + static_cast<std::size_t>(y + 1) * static_cast<std::size_t>(iw) +
                                     static_cast<std::size_t>(x + 1);
                const auto top_idx = off + static_cast<std::size_t>(y) * static_cast<std::size_t>(iw) +
                                     static_cast<std::size_t>(x + 1);
                sat_sum[cur_idx] = sat_sum[top_idx] + row_sum[k];
                sat_sq[cur_idx] = sat_sq[top_idx] + row_sq[k];
            }
        }
    }

    const double inv_n = 1.0 / static_cast<double>(tw * th);
    const double min_var = 1e-4 * static_cast<double>(tw * th * c);
    double mean_t[3] = {0.0, 0.0, 0.0};
    double sq_t_total = 0.0;
    double var_t_total = 0.0;
    // 必须保留 double 精度：float32 截断零均值模板后 sum(templ) != 0，在纯白 255 画面叠加积分图舍入残差会爆出 +1.0 误匹配。
    std::vector<double> templ_d(static_cast<std::size_t>(tw * th * c));
    for (int ty = 0; ty < th; ++ty) {
        const std::uint8_t* trow = templ.row(ty);
        for (int tx = 0; tx < tw; ++tx) {
            for (int k = 0; k < c; ++k) {
                const double tv = static_cast<double>(trow[tx * c + k]);
                mean_t[k] += tv;
                sq_t_total += tv * tv;
                templ_d[static_cast<std::size_t>((ty * tw + tx) * c + k)] = tv;
            }
        }
    }
    for (int k = 0; k < c; ++k) {
        mean_t[k] *= inv_n;
    }
    if (method == MatchMethod::CCoeffNormed) {
        for (int ty = 0; ty < th; ++ty) {
            for (int tx = 0; tx < tw; ++tx) {
                for (int k = 0; k < c; ++k) {
                    const auto idx = static_cast<std::size_t>((ty * tw + tx) * c + k);
                    const double z = templ_d[idx] - mean_t[k];
                    templ_d[idx] = z;
                    var_t_total += z * z;
                }
            }
        }
        if (var_t_total <= min_var) {
            best.score = 0.0;
            best.location = {0, 0};
            best.valid = true;
            return best;
        }
    }

    auto box_query = [&](const std::vector<double>& sat, int k, int x, int y) {
        const auto off = static_cast<std::size_t>(k) * plane_size;
        const auto r0 = off + static_cast<std::size_t>(y) * static_cast<std::size_t>(iw);
        const auto r1 = off + static_cast<std::size_t>(y + th) * static_cast<std::size_t>(iw);
        return sat[r1 + static_cast<std::size_t>(x + tw)] - sat[r1 + static_cast<std::size_t>(x)] -
               sat[r0 + static_cast<std::size_t>(x + tw)] + sat[r0 + static_cast<std::size_t>(x)];
    };

    for (int y = 0; y < out_h; ++y) {
        for (int x = 0; x < out_w; ++x) {
            double dot_total = 0.0;
            const double* tptr = templ_d.data();
            if (c == 1) {
                for (int ty = 0; ty < th; ++ty) {
                    const std::uint8_t* srow = src.row(y + ty) + x * sc;
                    if (sc == 1) {
                        for (int tx = 0; tx < tw; ++tx) {
                            dot_total += static_cast<double>(srow[tx]) * tptr[tx];
                        }
                    } else {
                        for (int tx = 0; tx < tw; ++tx) {
                            dot_total += static_cast<double>(srow[tx * sc]) * tptr[tx];
                        }
                    }
                    tptr += tw;
                }
            } else {
                for (int ty = 0; ty < th; ++ty) {
                    const std::uint8_t* srow = src.row(y + ty) + x * sc;
                    for (int tx = 0; tx < tw; ++tx) {
                        const std::uint8_t* sp = srow + tx * sc;
                        const double* tp = tptr + tx * 3;
                        dot_total += static_cast<double>(sp[0]) * tp[0] +
                                     static_cast<double>(sp[1]) * tp[1] +
                                     static_cast<double>(sp[2]) * tp[2];
                    }
                    tptr += tw * 3;
                }
            }

            double score = 0.0;
            if (method == MatchMethod::CCoeffNormed) {
                double var_i_total = 0.0;
                for (int k = 0; k < c; ++k) {
                    const double si = box_query(sat_sum, k, x, y);
                    const double sqi = box_query(sat_sq, k, x, y);
                    var_i_total += std::max(0.0, sqi - si * si * inv_n);
                }
                if (var_i_total <= min_var) {
                    score = 0.0;
                } else {
                    const double den = std::sqrt(var_i_total * var_t_total);
                    score = (den <= 1e-12) ? 0.0 : std::clamp(dot_total / den, -1.0, 1.0);
                }
            } else {
                double sq_i_total = 0.0;
                for (int k = 0; k < c; ++k) {
                    sq_i_total += box_query(sat_sq, k, x, y);
                }
                const double sq_diff = std::max(0.0, sq_i_total - 2.0 * dot_total + sq_t_total);
                const double den = std::sqrt(sq_i_total * sq_t_total);
                score = (den <= 1e-12) ? ((sq_diff <= 1e-12) ? 1.0 : 0.0)
                                       : std::clamp(1.0 - sq_diff / den, -1.0, 1.0);
            }
            if (score > best.score) {
                best.score = score;
                best.location = {x, y};
                best.valid = true;
            }
        }
    }
    return best;
}

std::vector<Segment> hough_lines_p(const ImageView& binary_mask,
                                   double rho,
                                   double theta,
                                   int threshold,
                                   double min_line_length,
                                   double max_line_gap) {
    std::vector<Segment> lines;
    if (binary_mask.empty() || binary_mask.channels() != 1 || rho <= 0.0 || theta <= 0.0 || threshold <= 0) {
        return lines;
    }

    const int width = binary_mask.width();
    const int height = binary_mask.height();
    const int num_angle = std::max(1, static_cast<int>(std::lround(kPi / theta)));
    const int num_rho = std::max(1, static_cast<int>(std::lround(((width + height) * 2 + 1) / rho)));
    const double irho = 1.0 / rho;
    const int rho_half = (num_rho - 1) / 2;

    std::vector<double> trig_cos(static_cast<std::size_t>(num_angle));
    std::vector<double> trig_sin(static_cast<std::size_t>(num_angle));
    for (int n = 0; n < num_angle; ++n) {
        const double ang = n * theta;
        trig_cos[static_cast<std::size_t>(n)] = std::cos(ang) * irho;
        trig_sin[static_cast<std::size_t>(n)] = std::sin(ang) * irho;
    }

    std::vector<std::uint8_t> active(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    std::vector<Point> nonzeros;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = binary_mask.row(y);
        for (int x = 0; x < width; ++x) {
            if (row[x] != 0) {
                active[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                       static_cast<std::size_t>(x)] = 1;
                nonzeros.push_back({x, y});
            }
        }
    }
    if (static_cast<int>(nonzeros.size()) < threshold) {
        return lines;
    }

    // 使用固定种子打乱顺序，兼顾 Matas 概率霍夫早退性能与单元测试 100% 确定性。
    std::mt19937 rng(0x50455449u);
    std::shuffle(nonzeros.begin(), nonzeros.end(), rng);

    std::vector<int> accum(static_cast<std::size_t>(num_angle) * static_cast<std::size_t>(num_rho), 0);
    std::vector<std::uint8_t> voted(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    const int max_gap = std::max(0, static_cast<int>(std::lround(max_line_gap)));
    constexpr int kShift = 16;
    constexpr int kMaxLines = 512;

    for (const Point pt : nonzeros) {
        const auto p_idx = static_cast<std::size_t>(pt.y) * static_cast<std::size_t>(width) +
                           static_cast<std::size_t>(pt.x);
        if (active[p_idx] == 0) {
            continue;
        }
        voted[p_idx] = 1;

        int max_val = threshold - 1;
        int max_n = -1;
        for (int n = 0; n < num_angle; ++n) {
            const int r = static_cast<int>(std::lround(pt.x * trig_cos[static_cast<std::size_t>(n)] +
                                                       pt.y * trig_sin[static_cast<std::size_t>(n)])) +
                          rho_half;
            if (r < 0 || r >= num_rho) {
                continue;
            }
            const auto a_idx = static_cast<std::size_t>(n) * static_cast<std::size_t>(num_rho) +
                               static_cast<std::size_t>(r);
            const int val = ++accum[a_idx];
            if (val > max_val) {
                max_val = val;
                max_n = n;
            }
        }
        if (max_n < 0) {
            continue;
        }

        // 沿垂直于法向 (cos, sin) 的切向做双向像素步进（同 cv::HoughLinesProbabilistic）。
        const double a = -trig_sin[static_cast<std::size_t>(max_n)] * rho;
        const double b = trig_cos[static_cast<std::size_t>(max_n)] * rho;
        int x0 = pt.x;
        int y0 = pt.y;
        int dx0 = 0;
        int dy0 = 0;
        bool xflag = false;
        if (std::abs(a) > std::abs(b)) {
            xflag = true;
            dx0 = (a > 0.0) ? 1 : -1;
            dy0 = static_cast<int>(std::lround(b * (1 << kShift) / std::abs(a)));
            y0 = (y0 << kShift) + (1 << (kShift - 1));
        } else {
            xflag = false;
            dy0 = (b > 0.0) ? 1 : -1;
            dx0 = static_cast<int>(std::lround(a * (1 << kShift) / std::abs(b)));
            x0 = (x0 << kShift) + (1 << (kShift - 1));
        }

        Point line_end[2] = {pt, pt};
        for (int k = 0; k < 2; ++k) {
            int gap = 0;
            int x = x0;
            int y = y0;
            const int dx = (k == 0) ? dx0 : -dx0;
            const int dy = (k == 0) ? dy0 : -dy0;
            while (true) {
                const int i1 = xflag ? x : (x >> kShift);
                const int j1 = xflag ? (y >> kShift) : y;
                if (i1 < 0 || i1 >= width || j1 < 0 || j1 >= height) {
                    break;
                }
                const auto idx = static_cast<std::size_t>(j1) * static_cast<std::size_t>(width) +
                                 static_cast<std::size_t>(i1);
                if (active[idx] != 0) {
                    gap = 0;
                    line_end[k] = {i1, j1};
                } else if (++gap > max_gap) {
                    break;
                }
                x += dx;
                y += dy;
            }
        }

        const double seg_len = std::hypot(static_cast<double>(line_end[1].x - line_end[0].x),
                                          static_cast<double>(line_end[1].y - line_end[0].y));
        const bool good_line = seg_len >= min_line_length;

        for (int k = 0; k < 2; ++k) {
            int x = x0;
            int y = y0;
            const int dx = (k == 0) ? dx0 : -dx0;
            const int dy = (k == 0) ? dy0 : -dy0;
            while (true) {
                const int i1 = xflag ? x : (x >> kShift);
                const int j1 = xflag ? (y >> kShift) : y;
                if (i1 < 0 || i1 >= width || j1 < 0 || j1 >= height) {
                    break;
                }
                const auto idx = static_cast<std::size_t>(j1) * static_cast<std::size_t>(width) +
                                 static_cast<std::size_t>(i1);
                if (active[idx] != 0) {
                    if (good_line && voted[idx] != 0) {
                        for (int n = 0; n < num_angle; ++n) {
                            const int r = static_cast<int>(std::lround(
                                              i1 * trig_cos[static_cast<std::size_t>(n)] +
                                              j1 * trig_sin[static_cast<std::size_t>(n)])) +
                                          rho_half;
                            if (r >= 0 && r < num_rho) {
                                auto& cell = accum[static_cast<std::size_t>(n) * static_cast<std::size_t>(num_rho) +
                                                   static_cast<std::size_t>(r)];
                                if (cell > 0) {
                                    --cell;
                                }
                            }
                        }
                    }
                    if (good_line) {
                        active[idx] = 0;
                    }
                }
                if (i1 == line_end[k].x && j1 == line_end[k].y) {
                    break;
                }
                x += dx;
                y += dy;
            }
        }

        if (good_line) {
            lines.push_back({line_end[0].x, line_end[0].y, line_end[1].x, line_end[1].y});
            if (static_cast<int>(lines.size()) >= kMaxLines) {
                break;
            }
        }
    }
    return lines;
}

} // namespace petit
