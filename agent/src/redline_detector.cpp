#include "petit/redline_detector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace petit {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline bool is_red_pixel_hsv(std::uint8_t h, std::uint8_t s, std::uint8_t v, bool is_sunset) {
    if (is_sunset) {
        // 强日落收紧阈值：抑制橘红海面反光同时保留偏暗冷混红线（MaaPetit fishing_vision.py:624-631）。
        const bool high = (h >= 165 && h <= 179 && s >= 120 && v >= 165);
        const bool pure = (h <= 2 && s >= 130 && v >= 165);
        const bool warm = (h >= 3 && h <= 6 && s >= 185 && v >= 155);
        return high || pure || warm;
    }
    // 非日落必须保留 H∈[150,179], S>=65, V>=105，防止青水抗锯齿混色偏粉导致漏检。
    const bool high = (h >= 150 && h <= 179 && s >= 65 && v >= 105);
    const bool pure = (h <= 2 && s >= 125 && v >= 155);
    const bool warm = (h >= 3 && h <= 8 && s >= 180 && v >= 150);
    return high || pure || warm;
}

} // namespace

bool red_lines_compatible(const Segment& a, const Segment& b,
                          double max_angle_deg, double max_perp_px) {
    const double avx = static_cast<double>(a.x2 - a.x1);
    const double avy = static_cast<double>(a.y2 - a.y1);
    const double bvx = static_cast<double>(b.x2 - b.x1);
    const double bvy = static_cast<double>(b.y2 - b.y1);
    const double alen = std::hypot(avx, avy);
    const double blen = std::hypot(bvx, bvy);
    if (alen < 1e-6 || blen < 1e-6) {
        return false;
    }
    const double cos_ang = std::clamp(std::abs(avx * bvx + avy * bvy) / (alen * blen), 0.0, 1.0);
    const double angle_deg = std::acos(cos_ang) * (180.0 / kPi);
    if (angle_deg >= max_angle_deg) {
        return false;
    }
    const double amx = (a.x1 + a.x2) * 0.5;
    const double amy = (a.y1 + a.y2) * 0.5;
    const double bmx = (b.x1 + b.x2) * 0.5;
    const double bmy = (b.y1 + b.y2) * 0.5;
    const double perp = std::abs(avx * (bmy - amy) - avy * (bmx - amx)) / alen;
    return perp <= max_perp_px;
}

RoundLineLock::RoundLineLock(Rect bounds, double scale)
    : bounds_(bounds), scale_(std::max(0.25, scale)) {}

void RoundLineLock::set_bounds(Rect bounds, double scale) {
    bounds_ = bounds;
    scale_ = std::max(0.25, scale);
}

void RoundLineLock::reset() {
    region_.reset();
    anchor_.reset();
    union_box_.reset();
    samples_ = 0;
}

int RoundLineLock::pad_x() const {
    return static_cast<int>(std::lround(kPadX720 * scale_));
}

int RoundLineLock::pad_y() const {
    return static_cast<int>(std::lround(kPadY720 * scale_));
}

std::optional<Rect> RoundLineLock::build_window_for_box(const Rect& box) const {
    const int px = pad_x();
    const int py = pad_y();
    const int min_w = static_cast<int>(std::lround(140.0 * scale_));
    const int min_h = static_cast<int>(std::lround(60.0 * scale_));
    const int x0 = std::max(bounds_.x, box.x - px);
    const int y0 = std::max(bounds_.y, box.y - py);
    const int x1 = std::min(bounds_.right(), box.right() + px);
    const int y1 = std::min(bounds_.bottom(), box.bottom() + py);
    if ((x1 - x0) >= min_w && (y1 - y0) >= min_h) {
        return Rect{x0, y0, x1 - x0, y1 - y0};
    }
    return std::nullopt;
}

std::optional<Rect> RoundLineLock::observe(const std::optional<Segment>& line) {
    if (!line.has_value()) {
        return region_;
    }
    const int sx0 = std::min(line->x1, line->x2);
    const int sy0 = std::min(line->y1, line->y2);
    const int sx1 = std::max(line->x1, line->x2);
    const int sy1 = std::max(line->y1, line->y2);
    const Rect seg_box{sx0, sy0, sx1 - sx0, sy1 - sy0};

    // 已锁定状态下：围绕当前活跃红线动态重居中 (±96*s, ±64*s)，紧跟鱼线横移而不掉锁。
    if (region_.has_value()) {
        anchor_ = *line;
        union_box_ = seg_box;
        ++samples_;
        if (const auto updated = build_window_for_box(seg_box); updated.has_value()) {
            region_ = updated;
        }
        return region_;
    }

    if (anchor_.has_value() && red_lines_compatible(*anchor_, *line, 18.0, 24.0 * scale_)) {
        const Rect base = union_box_.value_or(seg_box);
        const int ux0 = std::min(base.x, sx0);
        const int uy0 = std::min(base.y, sy0);
        const int ux1 = std::max(base.right(), sx1);
        const int uy1 = std::max(base.bottom(), sy1);
        union_box_ = Rect{ux0, uy0, ux1 - ux0, uy1 - uy0};
        anchor_ = *line;
        ++samples_;
    } else {
        anchor_ = *line;
        union_box_ = seg_box;
        samples_ = 1;
    }

    if (samples_ >= 2 && union_box_.has_value()) {
        region_ = build_window_for_box(*union_box_);
    }
    return region_;
}

std::optional<RedLineHit> RedLineDetector::detect_in_roi(const ImageView& frame,
                                                         const Rect& roi,
                                                         const IlluminantEstimate& illum,
                                                         double scale,
                                                         bool from_lock) {
    if (frame.empty() || frame.channels() < 3) {
        return std::nullopt;
    }
    const Rect rc = roi.clamped(frame.width(), frame.height());
    if (rc.w < 16 || rc.h < 16) {
        return std::nullopt;
    }
    const double s = std::max(0.25, scale);
    const ImageView crop = frame.subview(rc);
    const int rw = crop.width();
    const int rh = crop.height();
    const int sc = crop.channels();

    Image red_mask(rw, rh, 1, 0);
    int red_count = 0;
    std::vector<Point> red_pts;
    const int min_r_fast = illum.is_strong_sunset ? 155 : 105;
    for (int y = 0; y < rh; ++y) {
        const std::uint8_t* srow = crop.row(y);
        std::uint8_t* mrow = red_mask.row(y);
        for (int x = 0; x < rw; ++x) {
            const std::uint8_t* p = srow + x * sc;
            const int bv = p[0], gv = p[1], rv = p[2];
            // 数学等价 RGB 早退：H∈[150,179]∪[0,8] 必有 R >= max(G,B) 且 R >= min_r_fast, S >= 65。
            if (rv < min_r_fast || rv < gv || rv < bv || (rv - std::min(gv, bv)) < 24) {
                continue;
            }
            std::uint8_t hv = 0, sv = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hv, sv, vv);
            if (is_red_pixel_hsv(hv, sv, vv, illum.is_strong_sunset)) {
                mrow[x] = 255;
                ++red_count;
                red_pts.push_back({x, y});
            }
        }
    }

    const int min_red_px = std::max(24, static_cast<int>(std::lround(60.0 * s * s)));
    if (red_count < min_red_px) {
        return std::nullopt;
    }

    static const Image kKernel3x3 = make_rect_kernel(3, 3);
    const Image dilated = dilate_binary(red_mask.view(), kKernel3x3.view(), 1);
    const int hough_thresh = std::max(12, static_cast<int>(std::lround(24.0 * s)));
    const double min_line_len = 80.0 * s;
    const double max_line_gap = 16.0 * s;
    const auto lines = hough_lines_p(dilated.view(), 1.0, kPi / 180.0,
                                     hough_thresh, min_line_len, max_line_gap);
    if (lines.empty()) {
        return std::nullopt;
    }

    Segment best_seg{};
    double best_len = 0.0;
    for (const Segment& seg : lines) {
        const double len = seg.length();
        if (len > best_len) {
            best_len = len;
            best_seg = seg;
        }
    }
    if (best_len < min_line_len) {
        return std::nullopt;
    }

    const double ux = static_cast<double>(best_seg.x2 - best_seg.x1) / best_len;
    const double uy = static_cast<double>(best_seg.y2 - best_seg.y1) / best_len;
    const double nx = -uy;
    const double ny = ux;

    // 40 点等距截面厚度 + 6 侧翼净空校验，拒绝红屋顶/旗帜/红衣等大块红色区域。
    constexpr int kSampleCount = 40;
    const int center_tol = std::max(1, static_cast<int>(std::lround(2.0 * s)));
    const int max_walk = std::max(6, static_cast<int>(std::lround(10.0 * s)));
    static constexpr double kFlankOffsets[6] = {-14.0, -11.0, -9.0, 9.0, 11.0, 14.0};

    std::vector<double> thicknesses;
    thicknesses.reserve(kSampleCount);
    int hit_samples = 0;
    int flank_red_hits = 0;

    auto is_red_at = [&](int x, int y) -> bool {
        return x >= 0 && x < rw && y >= 0 && y < rh && red_mask.row(y)[x] != 0;
    };

    for (int i = 0; i < kSampleCount; ++i) {
        const double t = (i + 0.5) / static_cast<double>(kSampleCount);
        const double cx = best_seg.x1 + (best_seg.x2 - best_seg.x1) * t;
        const double cy = best_seg.y1 + (best_seg.y2 - best_seg.y1) * t;
        const int icx = static_cast<int>(std::lround(cx));
        const int icy = static_cast<int>(std::lround(cy));
        if (icx < 0 || icx >= rw || icy < 0 || icy >= rh) {
            continue;
        }

        bool found_center = false;
        for (int d = 0; d <= center_tol; ++d) {
            if (is_red_at(static_cast<int>(std::lround(cx + nx * d)),
                          static_cast<int>(std::lround(cy + ny * d))) ||
                (d > 0 && is_red_at(static_cast<int>(std::lround(cx - nx * d)),
                                    static_cast<int>(std::lround(cy - ny * d))))) {
                found_center = true;
                break;
            }
        }
        if (!found_center) {
            continue;
        }
        ++hit_samples;

        int width = 1;
        for (int step = 1; step <= max_walk; ++step) {
            if (is_red_at(static_cast<int>(std::lround(cx + nx * step)),
                          static_cast<int>(std::lround(cy + ny * step)))) {
                ++width;
            } else {
                break;
            }
        }
        for (int step = 1; step <= max_walk; ++step) {
            if (is_red_at(static_cast<int>(std::lround(cx - nx * step)),
                          static_cast<int>(std::lround(cy - ny * step)))) {
                ++width;
            } else {
                break;
            }
        }
        thicknesses.push_back(static_cast<double>(width));

        for (double off : kFlankOffsets) {
            const int fx = static_cast<int>(std::lround(cx + nx * (off * s)));
            const int fy = static_cast<int>(std::lround(cy + ny * (off * s)));
            if (is_red_at(fx, fy)) {
                ++flank_red_hits;
            }
        }
    }

    if (hit_samples < 26 || thicknesses.empty()) {
        return std::nullopt;
    }
    const double med_thick = median(std::move(thicknesses));
    const double long_thresh = 130.0 * s;
    const double max_thickness = (best_len < long_thresh ? 5.5 : 6.5) * s;
    if (med_thick > max_thickness) {
        return std::nullopt;
    }
    const double flank_ratio = static_cast<double>(flank_red_hits) /
                               static_cast<double>(std::max(1, hit_samples * 6));
    if (flank_ratio > 0.22) {
        return std::nullopt;
    }

    // 9 桶轴向连续性检验，防止离散零碎红点被 HoughLinesP 强行连线。
    constexpr int kBins = 9;
    std::array<int, kBins> bin_counts{};
    int near_count = 0;
    const double max_perp = 6.0 * s;
    for (const Point& pt : red_pts) {
        const double dx = static_cast<double>(pt.x - best_seg.x1);
        const double dy = static_cast<double>(pt.y - best_seg.y1);
        const double proj = dx * ux + dy * uy;
        const double perp = std::abs(dx * nx + dy * ny);
        if (perp <= max_perp && proj >= 0.0 && proj <= best_len) {
            ++near_count;
            const int b = std::clamp(static_cast<int>(proj / best_len * kBins), 0, kBins - 1);
            ++bin_counts[static_cast<std::size_t>(b)];
        }
    }

    const int min_near = std::max(12, static_cast<int>(std::lround(25.0 * s)));
    if (near_count < min_near) {
        return std::nullopt;
    }
    const int min_bin_px = std::max(2, static_cast<int>(std::lround((best_len < long_thresh ? 4.0 : 5.0) * s)));
    const int min_active_bins = (best_len < long_thresh) ? 6 : 4;
    int active_bins = 0;
    for (int cnt : bin_counts) {
        if (cnt >= min_bin_px) {
            ++active_bins;
        }
    }
    if (active_bins < min_active_bins) {
        return std::nullopt;
    }

    RedLineHit hit{};
    hit.segment = {rc.x + best_seg.x1, rc.y + best_seg.y1, rc.x + best_seg.x2, rc.y + best_seg.y2};
    hit.length = best_len;
    hit.median_thickness = med_thick;
    hit.flank_ratio = flank_ratio;
    hit.active_bins = active_bins;
    hit.strong_sunset_mode = illum.is_strong_sunset;
    hit.from_lock_region = from_lock;
    return hit;
}

std::optional<RedLineHit> RedLineDetector::detect(const ImageView& frame,
                                                  const CoordMapper& mapper,
                                                  const IlluminantEstimate& illum,
                                                  RoundLineLock* lock) {
    const Rect full_roi = mapper.roi("red_line").clamped(frame.width(), frame.height());
    const double s = std::max(0.25, mapper.scale());
    if (lock != nullptr) {
        lock->set_bounds(full_roi, s);
        if (const auto locked = lock->region(); locked.has_value()) {
            if (auto hit = detect_in_roi(frame, *locked, illum, s, true); hit.has_value()) {
                // 锁定命中后随活跃线段动态平移窗口，持续跟踪移动鱼线。
                (void)lock->observe(hit->segment);
                return hit;
            }
            // 锁定框内漏检时当帧立即回退全 ROI 并重置锁定，避免鱼大幅横移后漏防断线。
            lock->reset();
        }
    }
    auto hit = detect_in_roi(frame, full_roi, illum, s, false);
    if (lock != nullptr && hit.has_value()) {
        (void)lock->observe(hit->segment);
    }
    return hit;
}

RedLinePulser::RedLinePulser(const BackendCapability& cap) : cap_(cap) {}

void RedLinePulser::reset() {
    in_red_mode_ = false;
    clear_streak_ = 0;
    next_tap_at_ = 0.0;
    last_event_s_ = -1e9;
    red_event_count_ = 0;
}

PulseAction RedLinePulser::update(bool has_red_line, double now_s) {
    if (has_red_line) {
        clear_streak_ = 0;
        if (!in_red_mode_) {
            in_red_mode_ = true;
            if ((now_s - last_event_s_) >= kEventDebounceS) {
                ++red_event_count_;
                last_event_s_ = now_s;
            }
            // 首次见到红线立即松键，等待 initial_delay (Shizuku/Root=60ms, Accessibility=90ms)。
            next_tap_at_ = now_s + cap_.red_initial_delay_s;
            return PulseAction::ReleaseAndWait;
        }
        if (now_s >= next_tap_at_) {
            // 预推进 next_tap_at_，即使调用方未显式调 mark_pulse_finished 也不会死循环连按。
            next_tap_at_ = now_s + cap_.red_tap_pulse_s + cap_.red_release_s;
            return PulseAction::PulseTapNow;
        }
        return PulseAction::ReleaseAndWait;
    }

    if (!in_red_mode_) {
        return PulseAction::HoldContinuous;
    }
    ++clear_streak_;
    if (clear_streak_ >= kClearConfirmFrames) {
        in_red_mode_ = false;
        clear_streak_ = 0;
        return PulseAction::HoldContinuous;
    }
    // 仅 1 帧无红线仍处于确认期，保持松键防抖。
    return PulseAction::ReleaseAndWait;
}

void RedLinePulser::mark_pulse_finished(double finish_now_s) {
    next_tap_at_ = finish_now_s + cap_.red_release_s;
}

} // namespace petit
