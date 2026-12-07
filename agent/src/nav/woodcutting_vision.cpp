#include "petit/nav/woodcutting_vision.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace petit::nav {

namespace {

constexpr int kDx8[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
constexpr int kDy8[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

double median_f32(std::vector<float>& vals) {
    if (vals.empty()) return 0.0;
    const std::size_t mid = vals.size() / 2u;
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
    return static_cast<double>(vals[mid]);
}

double median_u8(std::vector<std::uint8_t>& vals) {
    if (vals.empty()) return 0.0;
    const std::size_t mid = vals.size() / 2u;
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
    return static_cast<double>(vals[mid]);
}

std::pair<double, double> eval_anisotropy(const std::vector<float>& abs_sx,
                                          const std::vector<float>& abs_sy,
                                          int cw,
                                          int x0,
                                          int y0,
                                          int x1,
                                          int y1) {
    if (y1 <= y0 || x1 <= x0) return {0.0, 0.0};
    double sx_sum = 0.0, sy_sum = 0.0;
    int cnt = 0;
    for (int y = y0; y < y1; ++y) {
        const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
        for (int x = x0; x < x1; ++x) {
            const std::size_t idx = roff + static_cast<std::size_t>(x);
            sx_sum += static_cast<double>(abs_sx[idx]);
            sy_sum += static_cast<double>(abs_sy[idx]);
            ++cnt;
        }
    }
    if (cnt <= 0) return {0.0, 0.0};
    const double msx = sx_sum / static_cast<double>(cnt);
    const double msy = sy_sum / static_cast<double>(cnt);
    return {msx / std::max(0.8, msy), msx};
}

// 3x3 Sobel 绝对梯度（与 cv::Sobel(ksize=3) 一致，边缘采用夹紧索引）。
void compute_sobel_abs(const ImageView& gray,
                       std::vector<float>& out_abs_sx,
                       std::vector<float>& out_abs_sy) {
    const int w = gray.width();
    const int h = gray.height();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out_abs_sx.assign(n, 0.0f);
    out_abs_sy.assign(n, 0.0f);
    auto at = [&](int x, int y) -> float {
        const int cx = std::clamp(x, 0, w - 1);
        const int cy = std::clamp(y, 0, h - 1);
        return static_cast<float>(gray.row(cy)[cx]);
    };
    for (int y = 0; y < h; ++y) {
        const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const float p00 = at(x - 1, y - 1), p10 = at(x, y - 1), p20 = at(x + 1, y - 1);
            const float p01 = at(x - 1, y),     p21 = at(x + 1, y);
            const float p02 = at(x - 1, y + 1), p12 = at(x, y + 1), p22 = at(x + 1, y + 1);
            const float gx = -p00 + p20 - 2.0f * p01 + 2.0f * p21 - p02 + p22;
            const float gy = -p00 - 2.0f * p10 - p20 + p02 + 2.0f * p12 + p22;
            out_abs_sx[roff + static_cast<std::size_t>(x)] = std::abs(gx);
            out_abs_sy[roff + static_cast<std::size_t>(x)] = std::abs(gy);
        }
    }
}

struct LabeledComponents {
    std::vector<int> labels;
    std::vector<ComponentStat> stats;
};

LabeledComponents label_components_8(const ImageView& mask) {
    LabeledComponents res;
    const int w = mask.width();
    const int h = mask.height();
    res.labels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    std::vector<Point> q;
    q.reserve(256);
    int cur_lbl = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto sidx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            if (mask.row(y)[x] == 0 || res.labels[sidx] != 0) continue;
            ++cur_lbl;
            res.labels[sidx] = cur_lbl;
            q.clear();
            q.push_back({x, y});
            int min_x = x, max_x = x, min_y = y, max_y = y;
            for (std::size_t head = 0; head < q.size(); ++head) {
                const Point p = q[head];
                min_x = std::min(min_x, p.x);
                max_x = std::max(max_x, p.x);
                min_y = std::min(min_y, p.y);
                max_y = std::max(max_y, p.y);
                for (int d = 0; d < 8; ++d) {
                    const int nx = p.x + kDx8[d];
                    const int ny = p.y + kDy8[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(nx);
                    if (res.labels[nidx] == 0 && mask.row(ny)[nx] != 0) {
                        res.labels[nidx] = cur_lbl;
                        q.push_back({nx, ny});
                    }
                }
            }
            res.stats.push_back({min_x, min_y, max_x - min_x + 1, max_y - min_y + 1, static_cast<int>(q.size())});
        }
    }
    return res;
}

Image morph_close_then_open(const ImageView& raw, const ImageView& k_close, const ImageView& k_open) {
    const Image closed = erode_binary(dilate_binary(raw, k_close, 1).view(), k_close, 1);
    return dilate_binary(erode_binary(closed.view(), k_open, 1).view(), k_open, 1);
}

} // namespace

std::optional<TrunkCandidate> detect_3d_tree_trunk(const ImageView& frame,
                                                   std::optional<Rect> roi,
                                                   bool ignore_center_player) {
    if (frame.empty() || frame.width() < 24 || frame.height() < 24) return std::nullopt;
    Image owned;
    ImageView view = frame;
    if (frame.channels() != 3) {
        owned = to_bgr24(frame);
        view = owned.view();
    }

    const int fw = view.width();
    const int fh = view.height();
    const bool is_full = (fw >= 960 && fh >= 540);
    Rect box{};
    if (roi.has_value()) {
        box = roi->clamped(fw, fh);
    } else if (is_full) {
        box = Rect{
            static_cast<int>(std::lround(fw * 0.20)),
            static_cast<int>(std::lround(fh * 0.04)),
            static_cast<int>(std::lround(fw * 0.60)),
            static_cast<int>(std::lround(fh * 0.78)),
        }.clamped(fw, fh);
    } else {
        box = {0, 0, fw, fh};
    }
    if (box.w < 16 || box.h < 16) return std::nullopt;

    const ImageView raw_view = view.subview(box);
    double ps = std::min(1.0, 480.0 / static_cast<double>(std::max(1, box.h)));
    Image crop;
    if (ps < 0.99) {
        const int dw = std::max(16, static_cast<int>(std::lround(box.w * ps)));
        const int dh = std::max(16, static_cast<int>(std::lround(box.h * ps)));
        crop = resize(raw_view, dw, dh, InterpMode::Area);
        ps = static_cast<double>(dh) / static_cast<double>(box.h);
    } else {
        ps = 1.0;
        crop = Image::from_view(raw_view);
    }

    const int cw = crop.width();
    const int ch = crop.height();
    if (cw < 24 || ch < 24) return std::nullopt;

    const std::size_t n = static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch);
    std::vector<float> v_f32(n);
    std::vector<float> l_u8(n);
    std::vector<float> a_u8(n);
    std::vector<std::uint8_t> v_samples;
    v_samples.reserve(n);

    Image warm_mask(cw, ch, PixelFormat::Gray8, 0);
    Image cool_mask(cw, ch, PixelFormat::Gray8, 0);
    std::vector<std::uint8_t> s_arr(n);
    std::vector<std::uint8_t> v_arr(n);

    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* sr = crop.row(y);
        std::uint8_t* wr = warm_mask.row(y);
        std::uint8_t* cr = cool_mask.row(y);
        const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
        for (int x = 0; x < cw; ++x) {
            const std::uint8_t* p = sr + static_cast<std::size_t>(x) * 3u;
            std::uint8_t hv = 0, sv = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hv, sv, vv);
            double lf = 0.0, af = 0.0, bf = 0.0;
            bgr_to_lab_pixel(p[0], p[1], p[2], lf, af, bf);

            const std::size_t idx = roff + static_cast<std::size_t>(x);
            s_arr[idx] = sv;
            v_arr[idx] = vv;
            v_f32[idx] = static_cast<float>(vv);
            l_u8[idx] = static_cast<float>(std::clamp(lf * 2.55, 0.0, 255.0));
            a_u8[idx] = static_cast<float>(std::clamp(af + 128.0, 0.0, 255.0));
            v_samples.push_back(vv);

            // 夜间/背光兼容：向光棕褐树皮 V>=24，冬季背光冷灰树皮 V>=22。
            if (hv >= 5 && hv <= 26 && sv >= 20 && sv <= 145 && vv >= 24 && vv <= 198) {
                wr[x] = 255;
            }
            if (hv >= 82 && hv <= 118 && sv >= 6 && sv <= 62 && vv >= 22 && vv <= 142) {
                cr[x] = 255;
            }
        }
    }

    const double bg_sigma = std::max(12.0, static_cast<double>(cw) * 0.08);
    const std::vector<float> bg_v = gaussian_blur_1d_sep(v_f32, cw, ch, bg_sigma);
    Image dark_mask(cw, ch, PixelFormat::Gray8, 0);
    for (int y = 0; y < ch; ++y) {
        std::uint8_t* dr = dark_mask.row(y);
        const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
        for (int x = 0; x < cw; ++x) {
            const std::size_t idx = roff + static_cast<std::size_t>(x);
            // 中性暗树皮必须显著暗于局部背景 (V <= bg_v - 10)，防止夜间大面积雪地/草地并块。
            if (s_arr[idx] <= 68 && v_arr[idx] >= 20 && v_arr[idx] <= 145 &&
                v_f32[idx] <= bg_v[idx] - 10.0f) {
                dr[x] = 255;
            }
        }
    }

    if (ignore_center_player && is_full) {
        const int y_cut = static_cast<int>(ch * 0.68);
        const int x_l = static_cast<int>(cw * 0.44);
        const int x_r = static_cast<int>(cw * 0.56);
        for (int y = y_cut; y < ch; ++y) {
            std::uint8_t* wr = warm_mask.row(y);
            std::uint8_t* cr = cool_mask.row(y);
            std::uint8_t* dr = dark_mask.row(y);
            for (int x = x_l; x < x_r; ++x) {
                wr[x] = 0;
                cr[x] = 0;
                dr[x] = 0;
            }
        }
    }

    const Image gray = to_gray8(crop.view());
    std::vector<float> abs_sx, abs_sy;
    compute_sobel_abs(gray.view(), abs_sx, abs_sy);

    const int close_h = std::max(5, static_cast<int>(std::lround(ch * 0.035)) | 1);
    const Image k_close = make_rect_kernel(3, close_h);
    const Image k_open = make_rect_kernel(3, 3);

    const int min_w = std::max(5, static_cast<int>(std::lround(cw * 0.022)));
    const int max_w = std::max(16, static_cast<int>(std::lround(cw * (is_full ? 0.28 : 0.48))));
    const int min_h = std::max(16, static_cast<int>(std::lround(ch * 0.10)));
    const int min_area = std::max(90, static_cast<int>(std::lround(cw * ch * 0.0022)));

    const double med_v = median_u8(v_samples);
    const double lum_scale = std::clamp(med_v / 135.0, 0.35, 1.0);
    const double min_msx = std::max(2.2, 5.5 * lum_scale);
    const double min_cl_color = std::max(12.0, 18.0 * lum_scale);

    struct ChannelSpec {
        const char* kind;
        const Image* mask;
        double bonus;
        double min_aniso;
        double max_aspect;
        double min_cl;
        double min_ca;
    };
    const std::array<ChannelSpec, 3> channels = {{
        {"warm_bark", &warm_mask, 1.30, 1.50, 1.35, min_cl_color, 10.0},
        {"cool_bark", &cool_mask, 1.00, 1.50, 1.35, min_cl_color, 10.0},
        {"dark_bark", &dark_mask, 0.85, 1.48, 1.20, 15.0, 999.0},
    }};

    std::optional<TrunkCandidate> best;
    std::vector<float> buf_l, buf_a, side_buf;

    for (const auto& ch_spec : channels) {
        const Image morph = morph_close_then_open(ch_spec.mask->view(), k_close.view(), k_open.view());
        const LabeledComponents lc = label_components_8(morph.view());

        for (std::size_t ci = 0; ci < lc.stats.size(); ++ci) {
            const int lbl_id = static_cast<int>(ci + 1u);
            const ComponentStat& st = lc.stats[ci];
            if (st.w < min_w || st.w > max_w || st.h < min_h || st.area < min_area) continue;
            const double aspect = static_cast<double>(st.w) / static_cast<double>(std::max(1, st.h));
            const double fill = static_cast<double>(st.area) / static_cast<double>(std::max(1, st.w * st.h));
            const double min_fill = (aspect <= 0.45 || std::string_view(ch_spec.kind) == "warm_bark") ? 0.30 : 0.40;
            if (aspect > ch_spec.max_aspect || fill < min_fill) continue;

            const int pad = std::max(3, static_cast<int>(std::lround(st.w * 0.20)));
            auto [aniso, msx] = eval_anisotropy(abs_sx, abs_sy, cw,
                                                std::max(0, st.x - pad), std::max(0, st.y + 2),
                                                std::min(cw, st.x + st.w + pad), std::min(ch, st.y + st.h - 2));
            int use_bx = st.x, use_by = st.y, use_bw = st.w, use_bh = st.h;

            // 近身贴靠树根/树冠时顶底横影会拉低整块各向异性，复核上半与中段 60% 核心柱体。
            if (aniso < ch_spec.min_aniso && st.h >= std::max(36, static_cast<int>(ch * 0.22))) {
                const int sub_h = std::max(20, static_cast<int>(std::lround(st.h * 0.60)));
                const std::array<int, 2> sy0_cands = {{st.y, st.y + static_cast<int>(std::lround(st.h * 0.18))}};
                for (int sy0 : sy0_cands) {
                    const int sy1 = std::min(st.y + st.h, sy0 + sub_h);
                    if (sy1 - sy0 < 16) continue;
                    int c_first = -1, c_last = -1, col_cnt = 0;
                    for (int x = st.x; x < st.x + st.w; ++x) {
                        bool any_px = false;
                        for (int y = sy0; y < sy1; ++y) {
                            if (lc.labels[static_cast<std::size_t>(y) * static_cast<std::size_t>(cw) +
                                          static_cast<std::size_t>(x)] == lbl_id) {
                                any_px = true;
                                break;
                            }
                        }
                        if (any_px) {
                            if (c_first < 0) c_first = x;
                            c_last = x;
                            ++col_cnt;
                        }
                    }
                    if (col_cnt < min_w || c_first < 0) continue;
                    const int tw_u = c_last - c_first + 1;
                    const auto [an_u, sx_u] = eval_anisotropy(
                        abs_sx, abs_sy, cw,
                        std::max(0, c_first - 4), std::max(0, sy0 + 2),
                        std::min(cw, c_first + tw_u + 4), std::min(ch, sy1 - 2));
                    if (an_u > aniso && sx_u >= min_msx) {
                        aniso = an_u;
                        msx = sx_u;
                        use_bx = c_first;
                        use_by = sy0;
                        use_bw = tw_u;
                        use_bh = sy1 - sy0;
                    }
                }
            }
            if (aniso < ch_spec.min_aniso || msx < min_msx) continue;

            // 计算左右紧邻背景条与树干柱体的亮度差 cl / 色度差 ca。
            const int sw = std::max(4, static_cast<int>(std::lround(use_bw * 0.55)));
            auto sample_strip_med = [&](const std::vector<float>& field, int sx0, int sx1, double& out_med) -> bool {
                if (sx1 <= sx0) return false;
                side_buf.clear();
                for (int y = use_by; y < use_by + use_bh; ++y) {
                    const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
                    for (int x = sx0; x < sx1; ++x) side_buf.push_back(field[roff + static_cast<std::size_t>(x)]);
                }
                if (side_buf.size() < 12u) return false;
                out_med = median_f32(side_buf);
                return true;
            };

            double bg_ll = 0.0, bg_lr = 0.0;
            const bool has_ll = sample_strip_med(l_u8, std::max(0, use_bx - sw), use_bx, bg_ll);
            const bool has_lr = sample_strip_med(l_u8, use_bx + use_bw, std::min(cw, use_bx + use_bw + sw), bg_lr);
            if (!has_ll && !has_lr) continue;

            buf_l.clear();
            buf_a.clear();
            for (int y = use_by; y < use_by + use_bh; ++y) {
                const std::size_t roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(cw);
                for (int x = use_bx; x < use_bx + use_bw; ++x) {
                    const std::size_t idx = roff + static_cast<std::size_t>(x);
                    if (lc.labels[idx] == lbl_id) {
                        buf_l.push_back(l_u8[idx]);
                        buf_a.push_back(a_u8[idx]);
                    }
                }
            }
            if (buf_l.empty()) continue;

            const double core_l = median_f32(buf_l);
            const double core_a = median_f32(buf_a);
            double cl = 0.0;
            if (has_ll) cl = std::max(cl, std::abs(bg_ll - core_l));
            if (has_lr) cl = std::max(cl, std::abs(bg_lr - core_l));

            double bg_al = 0.0, bg_ar = 0.0;
            double ca = 0.0;
            if (sample_strip_med(a_u8, std::max(0, use_bx - sw), use_bx, bg_al)) {
                ca = std::max(ca, std::abs(bg_al - core_a));
            }
            if (sample_strip_med(a_u8, use_bx + use_bw, std::min(cw, use_bx + use_bw + sw), bg_ar)) {
                ca = std::max(ca, std::abs(bg_ar - core_a));
            }
            if (cl < ch_spec.min_cl && ca < ch_spec.min_ca) continue;

            const double cx_f = static_cast<double>(box.x) + (static_cast<double>(use_bx) + use_bw * 0.5) / ps;
            const double cy_f = static_cast<double>(box.y) + (static_cast<double>(use_by) + use_bh * 0.5) / ps;
            const double off = std::clamp((cx_f - fw * 0.5) / std::max(1.0, fw * 0.5), -1.0, 1.0);
            const double ar_u = static_cast<double>(use_bw) / static_cast<double>(std::max(1, use_bh));
            const double slender = (ar_u <= 0.45) ? 1.25 : ((ar_u <= 0.85) ? 1.0 : 0.72);
            const double score = ch_spec.bonus * std::min(4.5, aniso) * (cl / 40.0 + ca / 20.0) * fill *
                                 std::max(0.35, 1.0 - 0.65 * std::abs(off)) * slender *
                                 std::min(1.6, 0.5 + (static_cast<double>(use_bh) / static_cast<double>(ch)) * 2.2);

            if (!best.has_value() || score > best->score) {
                TrunkCandidate cand{};
                cand.cx = cx_f;
                cand.cy = cy_f;
                cand.base_y = static_cast<double>(box.y) + static_cast<double>(use_by + use_bh) / ps;
                cand.width = static_cast<double>(use_bw) / ps;
                cand.height = static_cast<double>(use_bh) / ps;
                cand.score = score;
                cand.offset_x_norm = off;
                cand.kind = ch_spec.kind;
                cand.bbox = {
                    static_cast<int>(std::lround(static_cast<double>(box.x) + static_cast<double>(use_bx) / ps)),
                    static_cast<int>(std::lround(static_cast<double>(box.y) + static_cast<double>(use_by) / ps)),
                    std::max(1, static_cast<int>(std::lround(static_cast<double>(use_bw) / ps))),
                    std::max(1, static_cast<int>(std::lround(static_cast<double>(use_bh) / ps))),
                };
                best = std::move(cand);
            }
        }
    }
    return best;
}

double detect_gold_scar_ratio(const ImageView& frame, std::optional<Rect> trunk_box) {
    if (frame.empty()) return 0.0;
    Image owned;
    ImageView view = frame;
    if (frame.channels() != 3) {
        owned = to_bgr24(frame);
        view = owned.view();
    }
    const int fw = view.width();
    const int fh = view.height();
    Rect roi{};
    if (trunk_box.has_value() && !trunk_box->empty()) {
        const Rect& b = *trunk_box;
        const int pad_x = std::max(2, b.w / 4);
        const int pad_y = std::max(2, b.h / 10);
        roi = Rect{b.x - pad_x, b.y - pad_y, b.w + 2 * pad_x, b.h + 2 * pad_y}.clamped(fw, fh);
    } else {
        roi = Rect{static_cast<int>(fw * 0.35), static_cast<int>(fh * 0.12),
                   static_cast<int>(fw * 0.30), static_cast<int>(fh * 0.53)}.clamped(fw, fh);
    }
    if (roi.empty()) return 0.0;

    int gold_cnt = 0;
    const int total = roi.w * roi.h;
    for (int y = roi.y; y < roi.bottom(); ++y) {
        const std::uint8_t* sr = view.row(y);
        for (int x = roi.x; x < roi.right(); ++x) {
            const std::uint8_t* p = sr + static_cast<std::size_t>(x) * 3u;
            std::uint8_t hv = 0, sv = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hv, sv, vv);
            if (hv >= 14 && hv <= 24 && sv >= 48 && vv >= 132) ++gold_cnt;
        }
    }
    return static_cast<double>(gold_cnt) / static_cast<double>(std::max(1, total));
}

ChopFeedback detect_chop_hit_feedback(const ImageView& before_frame,
                                      const ImageView& after_frame,
                                      std::optional<Rect> trunk_box,
                                      bool pickup_hit) {
    ChopFeedback fb{};
    fb.pickup_seen = pickup_hit;
    if (before_frame.empty() || after_frame.empty()) {
        fb.hit = pickup_hit;
        return fb;
    }

    const int fw = before_frame.width();
    const int fh = before_frame.height();
    Image aft_owned;
    ImageView aft_view = after_frame;
    if (after_frame.width() != fw || after_frame.height() != fh) {
        aft_owned = resize(after_frame, fw, fh, InterpMode::Area);
        aft_view = aft_owned.view();
    }

    Rect roi{};
    if (trunk_box.has_value() && !trunk_box->empty()) {
        const Rect& b = *trunk_box;
        roi = Rect{b.x - b.w * 2, b.y - b.h, b.w * 5, b.h * 2}.clamped(fw, fh);
    } else {
        roi = Rect{static_cast<int>(fw * 0.25), static_cast<int>(fh * 0.08),
                   static_cast<int>(fw * 0.50), static_cast<int>(fh * 0.60)}.clamped(fw, fh);
    }

    double mot = 0.0;
    if (!roi.empty()) {
        const Image g0 = to_gray8(before_frame.subview(roi));
        const Image g1 = to_gray8(aft_view.subview(roi));
        int changed = 0;
        const int total = g0.width() * g0.height();
        for (int y = 0; y < g0.height(); ++y) {
            const std::uint8_t* r0 = g0.row(y);
            const std::uint8_t* r1 = g1.row(y);
            for (int x = 0; x < g0.width(); ++x) {
                if (std::abs(static_cast<int>(r1[x]) - static_cast<int>(r0[x])) >= 18) ++changed;
            }
        }
        mot = static_cast<double>(changed) / static_cast<double>(std::max(1, total));
    }

    const double scar_d = std::max(0.0, detect_gold_scar_ratio(aft_view, trunk_box) -
                                            detect_gold_scar_ratio(before_frame, trunk_box));
    fb.canopy_motion = mot;
    fb.scar_delta = scar_d;
    fb.hit = pickup_hit || (mot >= 0.035) || (scar_d >= 0.020);
    return fb;
}

} // namespace petit::nav
