#include "petit/bite_detector.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

#include "petit/png_loader.hpp"

namespace petit {

bool BiteDetector::set_template(const Image& template_bgr, double ui_scale) {
    if (template_bgr.empty() || template_bgr.channels() < 3) {
        return false;
    }
    base_template_ = to_bgr24(template_bgr.view());
    if (ellipse_kernel_15_.empty()) {
        ellipse_kernel_15_ = make_ellipse_kernel(15, 15);
    }
    rebuild_pyramid(ui_scale > 0.05 ? ui_scale : 1.0);
    return ready();
}

Result<bool> BiteDetector::load_from_resolver(const ResourceResolver& resolver, double ui_scale) {
    const auto path = resolver.resolve_image("fishing/bite_icon.png");
    if (!path.has_value()) {
        return Result<bool>::failure("缺少咬钩模板 fishing/bite_icon.png");
    }
    auto img = load_png_file(*path);
    if (!img.ok()) {
        return Result<bool>::failure("加载咬钩模板失败: " + img.error);
    }
    if (!set_template(img.value, ui_scale)) {
        return Result<bool>::failure("咬钩模板格式非法（需要 BGR/BGRA）: " + path->string());
    }
    return Result<bool>::success(true);
}

void BiteDetector::ensure_ui_scale(double ui_scale) {
    if (base_template_.empty() || ui_scale <= 0.05) {
        return;
    }
    if (std::abs(ui_scale - built_ui_scale_) > 1e-3) {
        rebuild_pyramid(ui_scale);
    }
}

void BiteDetector::rebuild_pyramid(double ui_scale) {
    templates_full_.clear();
    templates_half_.clear();
    max_bite_dim_ = 0;
    built_ui_scale_ = ui_scale;

    const int bw = base_template_.width();
    const int bh = base_template_.height();
    for (double rel_s : kScales) {
        const double eff_s = rel_s * ui_scale;
        const int tw = std::max(8, static_cast<int>(std::lround(bw * eff_s)));
        const int th = std::max(8, static_cast<int>(std::lround(bh * eff_s)));
        const InterpMode interp = (eff_s < 1.0) ? InterpMode::Area : InterpMode::Bicubic;
        Image tpl = (tw == bw && th == bh) ? base_template_.clone()
                                           : resize(base_template_.view(), tw, th, interp);
        max_bite_dim_ = std::max({max_bite_dim_, tw, th});

        // 同步预生成 0.5x 金字塔模板（最小 5x5），供亮金铺屏时粗搜定位，禁止全图全分辨率回退。
        const int hw = std::max(5, static_cast<int>(std::lround(tw * 0.5)));
        const int hh = std::max(5, static_cast<int>(std::lround(th * 0.5)));
        Image tpl_half = resize(tpl.view(), hw, hh, InterpMode::Area);

        templates_full_.push_back({rel_s, std::move(tpl)});
        templates_half_.push_back({rel_s, std::move(tpl_half)});
    }
}

std::optional<BiteHit> BiteDetector::match_in_crop(const ImageView& crop,
                                                   int offset_x,
                                                   int offset_y,
                                                   std::optional<BiteHit> current_best,
                                                   bool from_dim,
                                                   bool from_pyramid) const {
    if (crop.empty()) {
        return current_best;
    }
    for (const auto& item : templates_full_) {
        const int tw = item.bgr.width();
        const int th = item.bgr.height();
        if (crop.width() < tw || crop.height() < th) {
            continue;
        }
        const MatchResult cc = match_template_best(crop, item.bgr.view(), MatchMethod::CCoeffNormed);
        if (!cc.valid || cc.score < kCcThreshold) {
            continue;
        }
        const ImageView patch = crop.subview({cc.location.x, cc.location.y, tw, th});
        const double sq = match_patch_score(patch, item.bgr.view(), MatchMethod::OneMinusSqDiffNormed);
        if (sq < kSqThreshold) {
            continue;
        }
        BiteHit candidate;
        candidate.box = {offset_x + cc.location.x, offset_y + cc.location.y, tw, th};
        candidate.cc_score = cc.score;
        candidate.sq_score = sq;
        candidate.scale = item.scale;
        candidate.from_dim_mode = from_dim;
        candidate.from_pyramid = from_pyramid;
        if (!current_best.has_value() ||
            std::tie(candidate.cc_score, candidate.sq_score) >
                std::tie(current_best->cc_score, current_best->sq_score)) {
            current_best = candidate;
        }
    }
    return current_best;
}

std::optional<BiteHit> BiteDetector::detect(const ImageView& frame,
                                            const CoordMapper& mapper,
                                            BiteDetectStats* out_stats) {
    BiteDetectStats stats{};
    auto commit_stats = [&]() {
        if (out_stats != nullptr) {
            *out_stats = stats;
        }
    };

    if (!ready() || frame.empty() || frame.channels() < 3) {
        commit_stats();
        return std::nullopt;
    }

    const double ui_scale = std::max(0.25, mapper.scale());
    ensure_ui_scale(ui_scale);

    const Rect search_roi = mapper.roi("bite_search").clamped(frame.width(), frame.height());
    const ImageView crop = frame.subview(search_roi);
    const int cw = crop.width();
    const int ch = crop.height();
    if (cw < 16 || ch < 16) {
        commit_stats();
        return std::nullopt;
    }

    // 1. 半分辨率 INTER_AREA 预筛：消除单相位混叠，并直接复用在金字塔粗搜分支。
    const int hw_c = std::max(8, cw / 2);
    const int hh_c = std::max(8, ch / 2);
    const Image crop_half = resize(crop, hw_c, hh_c, InterpMode::Area);
    const double sx = static_cast<double>(cw) / static_cast<double>(hw_c);
    const double sy = static_cast<double>(ch) / static_cast<double>(hh_c);

    Image gold_half(hw_c, hh_c, 1, 0);
    int bright_cnt = 0;
    const int sc = crop_half.channels();
    for (int y = 0; y < hh_c; ++y) {
        const std::uint8_t* srow = crop_half.row(y);
        std::uint8_t* mrow = gold_half.row(y);
        for (int x = 0; x < hw_c; ++x) {
            const int b = srow[x * sc + 0];
            const int g = srow[x * sc + 1];
            const int r = srow[x * sc + 2];
            if (r >= 200 && g >= 150 && (r - b) >= 65 && (g - b) >= 35) {
                mrow[x] = 255;
                ++bright_cnt;
            }
        }
    }

    const int min_bright_px = std::max(4, static_cast<int>(std::lround(8.0 * ui_scale * ui_scale)));
    const int min_dim_px = std::max(2, static_cast<int>(std::lround(4.0 * ui_scale * ui_scale)));
    bool dim_only_mode = false;
    int min_blob_px = min_bright_px;

    if (bright_cnt < min_bright_px) {
        // 暗夜/冷海场景切暗金预筛；若暗金占半分辨率面积 > 4% 直接拒绝，避免暖暗背景爆算。
        Image dim_half(hw_c, hh_c, 1, 0);
        int dim_cnt = 0;
        for (int y = 0; y < hh_c; ++y) {
            const std::uint8_t* srow = crop_half.row(y);
            std::uint8_t* mrow = dim_half.row(y);
            for (int x = 0; x < hw_c; ++x) {
                const int b = srow[x * sc + 0];
                const int g = srow[x * sc + 1];
                const int r = srow[x * sc + 2];
                if (r >= 158 && g >= 115 && (r - b) >= 48 && (g - b) >= 22) {
                    mrow[x] = 255;
                    ++dim_cnt;
                }
            }
        }
        const int dim_area_limit = static_cast<int>(hw_c * hh_c * 0.04);
        if (dim_cnt < min_dim_px || dim_cnt > dim_area_limit) {
            commit_stats();
            return std::nullopt;
        }
        gold_half = std::move(dim_half);
        dim_only_mode = true;
        stats.used_dim_mode = true;
        min_blob_px = min_dim_px;
    }

    // 15x15 椭圆核膨胀（按 ui_scale 等比调整，1280x720 严格为 15x15）。
    const int kdim = std::max(5, (static_cast<int>(std::lround(15.0 * ui_scale)) | 1));
    const Image kernel = (kdim == 15) ? ellipse_kernel_15_ : make_ellipse_kernel(kdim, kdim);
    const Image gold_dil = dilate_binary(gold_half.view(), kernel.view(), 1);
    const auto comps = connected_components(gold_dil.view());

    const int pad = max_bite_dim_ + std::max(8, static_cast<int>(std::lround(12.0 * ui_scale)));
    struct Box {
        int x0, y0, x1, y1;
    };
    std::vector<Box> boxes;
    auto push_comp = [&](const ComponentStat& st) {
        const int x0 = std::max(0, static_cast<int>(st.x * sx) - pad);
        const int y0 = std::max(0, static_cast<int>(st.y * sy) - pad);
        const int x1 = std::min(cw, static_cast<int>((st.x + st.w) * sx) + 1 + pad);
        const int y1 = std::min(ch, static_cast<int>((st.y + st.h) * sy) + 1 + pad);
        if (x1 > x0 && y1 > y0) {
            boxes.push_back({x0, y0, x1, y1});
        }
    };

    for (const auto& st : comps) {
        const int raw_px = count_nonzero(gold_half.view(), {st.x, st.y, st.w, st.h});
        if (raw_px >= min_blob_px) {
            push_comp(st);
        }
    }
    if (boxes.empty() && dim_only_mode) {
        for (const auto& st : comps) {
            if (count_nonzero(gold_half.view(), {st.x, st.y, st.w, st.h}) > 0) {
                push_comp(st);
            }
        }
    }
    if (boxes.empty()) {
        commit_stats();
        return std::nullopt;
    }

    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) {
        return std::tie(a.x0, a.y0, a.x1, a.y1) < std::tie(b.x0, b.y0, b.x1, b.y1);
    });
    std::vector<Box> merged;
    for (const Box& bx : boxes) {
        bool placed = false;
        for (Box& mb : merged) {
            if (bx.x0 <= mb.x1 && bx.x1 >= mb.x0 && bx.y0 <= mb.y1 && bx.y1 >= mb.y0) {
                mb.x0 = std::min(mb.x0, bx.x0);
                mb.y0 = std::min(mb.y0, bx.y0);
                mb.x1 = std::max(mb.x1, bx.x1);
                mb.y1 = std::max(mb.y1, bx.y1);
                placed = true;
                break;
            }
        }
        if (!placed) {
            merged.push_back(bx);
        }
    }

    stats.candidate_boxes = static_cast<int>(merged.size());
    std::int64_t total_area = 0;
    for (const Box& mb : merged) {
        total_area += static_cast<std::int64_t>(mb.x1 - mb.x0) * static_cast<std::int64_t>(mb.y1 - mb.y0);
    }

    const double area_cap = dim_only_mode ? 0.08 : 0.20;
    const int box_cap = dim_only_mode ? 4 : 10;
    std::optional<BiteHit> best;
    if (total_area <= static_cast<std::int64_t>(cw * ch * area_cap) &&
        static_cast<int>(merged.size()) <= box_cap) {
        for (const Box& mb : merged) {
            const Rect sub{mb.x0, mb.y0, mb.x1 - mb.x0, mb.y1 - mb.y0};
            stats.searched_area_px += sub.area();
            best = match_in_crop(crop.subview(sub), search_roi.x + mb.x0, search_roi.y + mb.y0,
                                 std::move(best), dim_only_mode, false);
        }
        commit_stats();
        return best;
    }

    if (dim_only_mode) {
        commit_stats();
        return std::nullopt;
    }

    // 2. 亮金大面积铺屏（阳光/日落沙滩）：严禁全分辨率全图回退！
    // 改用 0.5x 金字塔模板扫 crop_half，筛选 CC >= 0.64 的峰值做 >24px NMS，取前 4 个候选精搜。
    stats.used_pyramid_fallback = true;
    stats.used_full_frame_full_res = false;
    struct Peak {
        double score = 0.0;
        int px = 0;
        int py = 0;
    };
    std::vector<Peak> peaks;
    const double coarse_thresh = kCcThreshold - kCoarseMargin;
    for (const auto& item_h : templates_half_) {
        if (hh_c < item_h.bgr.height() || hw_c < item_h.bgr.width()) {
            continue;
        }
        const MatchResult res = match_template_best(crop_half.view(), item_h.bgr.view(), MatchMethod::CCoeffNormed);
        if (res.valid && res.score >= coarse_thresh) {
            peaks.push_back({res.score,
                             static_cast<int>(std::lround(res.location.x * sx)),
                             static_cast<int>(std::lround(res.location.y * sy))});
        }
    }
    std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
        return a.score > b.score;
    });

    const int nms_dist = std::max(12, static_cast<int>(std::lround(24.0 * ui_scale)));
    std::vector<Point> chosen;
    for (const Peak& pk : peaks) {
        bool far_enough = true;
        for (const Point& prev : chosen) {
            if (std::abs(pk.px - prev.x) <= nms_dist && std::abs(pk.py - prev.y) <= nms_dist) {
                far_enough = false;
                break;
            }
        }
        if (far_enough) {
            chosen.push_back({pk.px, pk.py});
            if (chosen.size() >= 4) {
                break;
            }
        }
    }

    stats.coarse_peaks = static_cast<int>(chosen.size());
    for (const Point& pt : chosen) {
        const int x0 = std::max(0, pt.x - pad);
        const int y0 = std::max(0, pt.y - pad);
        const int x1 = std::min(cw, pt.x + max_bite_dim_ + pad);
        const int y1 = std::min(ch, pt.y + max_bite_dim_ + pad);
        const Rect sub{x0, y0, x1 - x0, y1 - y0};
        stats.searched_area_px += sub.area();
        best = match_in_crop(crop.subview(sub), search_roi.x + x0, search_roi.y + y0,
                             std::move(best), false, true);
    }

    commit_stats();
    return best;
}

double BiteDetector::cast_button_gold_ring_ratio(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) {
        return 0.0;
    }
    const int w = frame_bgr.width();
    const int h = frame_bgr.height();
    const double s = std::max(0.25, mapper.scale());
    const Point cast_pt = mapper.point("cast_button");
    constexpr double kPi = 3.14159265358979323846;
    constexpr int kOuterSamples = 36;
    constexpr int kInnerSamples = 18;

    auto is_bright_gold = [](const std::uint8_t* p) -> bool {
        const int b = p[0], g = p[1], r = p[2];
        return r >= 200 && g >= 155 && (r - b) >= 85 && (g - b) >= 50;
    };

    // 实机 81_bite_hit/82_bite_hit 测得咬钩脉冲金环圆心位于 (1131.5, 526.0)，较待机 cast_button (1136,546)
    // 左偏 4*s、上移 20*s，且外环随呼吸动画在 r=72..88*s 之间波动；同时兼容以 cast_button 为圆心的校准布局。
    const std::array<std::pair<double, double>, 2> centers = {{
        {cast_pt.x - 4.0 * s, cast_pt.y - 20.0 * s},
        {static_cast<double>(cast_pt.x), static_cast<double>(cast_pt.y)},
    }};
    constexpr std::array<double, 3> kRadii720 = {72.0, 76.0, 84.0};

    double best_ratio = 0.0;
    for (const auto& [cx, cy] : centers) {
        // 先核查内圈 r=40*s 非亮金，防止满屏金黄沙滩或实心黄钮误报。
        int inner_gold = 0;
        int inner_valid = 0;
        const double r_in = 40.0 * s;
        for (int i = 0; i < kInnerSamples; ++i) {
            const double ang = (2.0 * kPi * i) / kInnerSamples;
            const int ix = static_cast<int>(std::lround(cx + r_in * std::cos(ang)));
            const int iy = static_cast<int>(std::lround(cy + r_in * std::sin(ang)));
            if (ix < 0 || ix >= w || iy < 0 || iy >= h) continue;
            ++inner_valid;
            if (is_bright_gold(frame_bgr.ptr(ix, iy))) ++inner_gold;
        }
        if (inner_valid == 0 ||
            (static_cast<double>(inner_gold) / inner_valid) > kGoldRingMaxInnerRatio) {
            continue;
        }

        for (double rad_720 : kRadii720) {
            const double rad = rad_720 * s;
            int hits = 0;
            for (int i = 0; i < kOuterSamples; ++i) {
                const double ang = (2.0 * kPi * i) / kOuterSamples;
                const int ox = static_cast<int>(std::lround(cx + rad * std::cos(ang)));
                const int oy = static_cast<int>(std::lround(cy + rad * std::sin(ang)));
                if (ox < 0 || ox >= w || oy < 0 || oy >= h) continue;
                if (is_bright_gold(frame_bgr.ptr(ox, oy))) ++hits;
            }
            const double ratio = static_cast<double>(hits) / kOuterSamples;
            if (ratio > best_ratio) {
                best_ratio = ratio;
            }
        }
    }
    return best_ratio;
}

bool BiteDetector::detect_cast_button_gold_ring(const ImageView& frame_bgr, const CoordMapper& mapper) {
    return cast_button_gold_ring_ratio(frame_bgr, mapper) >= kGoldRingRatioThreshold;
}

} // namespace petit
