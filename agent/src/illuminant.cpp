#include "petit/illuminant.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace petit {

namespace {

constexpr double kBrightClipMax = 248.0;

void classify_cast(const Vec3f& mean_bgr,
                   const Vec3f& bright_bgr,
                   IlluminantCast& out_cast,
                   double& out_strength,
                   bool& out_is_strong_sunset) {
    const double mb = mean_bgr.b;
    const double mg = mean_bgr.g;
    const double mr = mean_bgr.r;
    const double pb = bright_bgr.b;
    const double pg = bright_bgr.g;
    const double pr = bright_bgr.r;

    const double lo = std::max(std::min({pb, pg, pr}), 1.0);
    const double hi = std::max({pb, pg, pr});
    out_strength = std::round((hi / lo - 1.0) * 10000.0) / 10000.0;

    const double r_over_b = mr / std::max(mb, 1.0);
    const double r_over_g = mr / std::max(mg, 1.0);
    // 区分真·橘红日落/朝霞（R 显著高于 G 与 B）与正午金沙（G 同样偏高）。
    // 公式来源：MaaPetit agent/illuminant.py:49-53。
    out_is_strong_sunset = (r_over_b >= 1.50) &&
                           ((mr - mb) >= 42.0) &&
                           (((mr - mg) >= 38.0) || (r_over_g >= 1.32));

    const double mean_lum = 0.114 * mb + 0.587 * mg + 0.299 * mr;
    if (out_is_strong_sunset || (pr / std::max(pb, 1.0) >= 1.32 && pr >= pg * 1.06)) {
        if (pb >= pg * 1.06 && pr >= pg * 1.15) {
            out_cast = IlluminantCast::PinkDusk;
        } else {
            out_cast = IlluminantCast::WarmSunset;
        }
        return;
    }
    if (pr >= pg * 1.18 && pb >= pg * 1.04) {
        out_cast = IlluminantCast::PinkDusk;
        out_is_strong_sunset = false;
        return;
    }
    if (pb / std::max(pr, 1.0) >= 1.28) {
        out_cast = (mean_lum < 90.0) ? IlluminantCast::DarkNight : IlluminantCast::CoolTwilight;
        out_is_strong_sunset = false;
        return;
    }
    if (out_strength < 0.14) {
        out_cast = IlluminantCast::Neutral;
        out_is_strong_sunset = false;
        return;
    }
    if (mean_lum < 85.0) {
        out_cast = IlluminantCast::DarkNight;
        out_is_strong_sunset = false;
        return;
    }
    out_cast = (pr > pb) ? IlluminantCast::WarmSunset : IlluminantCast::CoolTwilight;
    out_is_strong_sunset = false;
}

} // namespace

const char* illuminant_cast_to_string(IlluminantCast cast) {
    switch (cast) {
    case IlluminantCast::Neutral: return "neutral";
    case IlluminantCast::WarmSunset: return "warm_sunset";
    case IlluminantCast::PinkDusk: return "pink_dusk";
    case IlluminantCast::CoolTwilight: return "cool_twilight";
    case IlluminantCast::DarkNight: return "dark_night";
    }
    return "neutral";
}

IlluminantEstimate estimate_scene_illuminant(const ImageView& bgr, const ImageView& exclude_mask) {
    IlluminantEstimate est{};
    if (bgr.empty() || bgr.channels() < 3) {
        return est;
    }
    const int fh = bgr.height();
    const int fw = bgr.width();
    const int y0 = static_cast<int>(fh * 0.14);
    const int y1 = std::max(y0 + 1, static_cast<int>(fh * 0.88));
    const int x0 = static_cast<int>(fw * 0.06);
    const int x1 = std::max(x0 + 1, static_cast<int>(fw * 0.94));
    const ImageView crop = bgr.subview({x0, y0, x1 - x0, y1 - y0});
    if (crop.empty()) {
        return est;
    }

    // 8x INTER_AREA 下采样大幅压缩像素统计量，同时保持与原分辨率一致的色偏分类。
    const int sh = std::max(16, crop.height() / 8);
    const int sw = std::max(16, crop.width() / 8);
    const Image small = resize(crop, sw, sh, InterpMode::Area);

    Image small_ex;
    const bool has_ex = !exclude_mask.empty() && exclude_mask.channels() == 1 &&
                        exclude_mask.width() == fw && exclude_mask.height() == fh;
    if (has_ex) {
        small_ex = resize(exclude_mask.subview({x0, y0, x1 - x0, y1 - y0}), sw, sh, InterpMode::Nearest);
    }

    std::vector<Vec3f> pixels;
    pixels.reserve(static_cast<std::size_t>(sw * sh));
    const int sc = small.channels();

    auto collect = [&](bool apply_exclude) {
        pixels.clear();
        for (int y = 0; y < sh; ++y) {
            const std::uint8_t* row = small.row(y);
            const std::uint8_t* ex_row = apply_exclude ? small_ex.row(y) : nullptr;
            for (int x = 0; x < sw; ++x) {
                if (apply_exclude && ex_row[x] != 0) {
                    continue;
                }
                const std::uint8_t* p = row + x * sc;
                pixels.push_back({static_cast<double>(p[0]),
                                  static_cast<double>(p[1]),
                                  static_cast<double>(p[2])});
            }
        }
    };

    if (has_ex) {
        collect(true);
        if (pixels.size() < 64) {
            collect(false);
        }
    } else {
        collect(false);
    }
    if (pixels.empty()) {
        return est;
    }

    double sum_b = 0.0;
    double sum_g = 0.0;
    double sum_r = 0.0;
    std::vector<double> lum;
    lum.reserve(pixels.size());
    for (const Vec3f& px : pixels) {
        sum_b += px.b;
        sum_g += px.g;
        sum_r += px.r;
        lum.push_back(0.114 * px.b + 0.587 * px.g + 0.299 * px.r);
    }
    const double inv_n = 1.0 / static_cast<double>(pixels.size());
    est.mean_bgr = {sum_b * inv_n, sum_g * inv_n, sum_r * inv_n};

    const double p65 = percentile(lum, 65.0);
    const double p96 = percentile(lum, 96.0);

    std::vector<double> ub, ug, ur;
    std::vector<double> bb, bg, br;
    ub.reserve(pixels.size() / 3);
    ug.reserve(pixels.size() / 3);
    ur.reserve(pixels.size() / 3);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        const double l = lum[i];
        const Vec3f& px = pixels[i];
        if (l >= p65) {
            bb.push_back(px.b);
            bg.push_back(px.g);
            br.push_back(px.r);
            if (l <= p96 && px.b < kBrightClipMax && px.g < kBrightClipMax && px.r < kBrightClipMax) {
                ub.push_back(px.b);
                ug.push_back(px.g);
                ur.push_back(px.r);
            }
        }
    }

    if (ub.size() >= 48) {
        est.bright_bgr = {median(std::move(ub)), median(std::move(ug)), median(std::move(ur))};
    } else if (bb.size() >= 32) {
        est.bright_bgr = {median(std::move(bb)), median(std::move(bg)), median(std::move(br))};
    } else {
        est.bright_bgr = est.mean_bgr;
    }

    classify_cast(est.mean_bgr, est.bright_bgr, est.cast, est.cast_strength, est.is_strong_sunset);
    return est;
}

IlluminantCache::IlluminantCache(double refresh_interval_s)
    : refresh_interval_s_(std::max(0.0, refresh_interval_s)) {}

const IlluminantEstimate& IlluminantCache::get(const ImageView& bgr,
                                               double now_s,
                                               const ImageView& exclude_mask) {
    if (!has_value_ || (now_s - last_refresh_s_) >= refresh_interval_s_) {
        cached_ = estimate_scene_illuminant(bgr, exclude_mask);
        last_refresh_s_ = now_s;
        has_value_ = true;
        ++compute_count_;
    }
    return cached_;
}

void IlluminantCache::invalidate() {
    has_value_ = false;
    last_refresh_s_ = -1e9;
}

Image apply_von_kries_gains(const ImageView& bgr,
                            const Vec3f& ref_bgr,
                            double max_gain,
                            double strength,
                            Vec3f* out_gains) {
    if (out_gains != nullptr) {
        *out_gains = {1.0, 1.0, 1.0};
    }
    if (bgr.empty() || bgr.channels() < 3) {
        return to_bgr24(bgr);
    }
    constexpr double kMinChannelFloor = 10.0;
    const double target = (ref_bgr.b + ref_bgr.g + ref_bgr.r) / 3.0;
    if (target <= 1.0) {
        return to_bgr24(bgr);
    }
    const double hi_g = std::max(1.0, max_gain);
    const double lo_g = 1.0 / hi_g;
    const double s = std::clamp(strength, 0.0, 1.0);
    const double gb = 1.0 + s * (std::clamp(target / std::max(ref_bgr.b, kMinChannelFloor), lo_g, hi_g) - 1.0);
    const double gg = 1.0 + s * (std::clamp(target / std::max(ref_bgr.g, kMinChannelFloor), lo_g, hi_g) - 1.0);
    const double gr = 1.0 + s * (std::clamp(target / std::max(ref_bgr.r, kMinChannelFloor), lo_g, hi_g) - 1.0);
    if (std::abs(gb - 1.0) < 0.015 && std::abs(gg - 1.0) < 0.015 && std::abs(gr - 1.0) < 0.015) {
        return to_bgr24(bgr);
    }
    if (out_gains != nullptr) {
        *out_gains = {gb, gg, gr};
    }

    // 预计算 256 项 LUT，避免逐像素浮点乘法与饱和裁剪。
    std::uint8_t lut_b[256];
    std::uint8_t lut_g[256];
    std::uint8_t lut_r[256];
    for (int i = 0; i < 256; ++i) {
        lut_b[i] = static_cast<std::uint8_t>(std::clamp(std::lround(i * gb), 0L, 255L));
        lut_g[i] = static_cast<std::uint8_t>(std::clamp(std::lround(i * gg), 0L, 255L));
        lut_r[i] = static_cast<std::uint8_t>(std::clamp(std::lround(i * gr), 0L, 255L));
    }

    const int w = bgr.width();
    const int h = bgr.height();
    const int sc = bgr.channels();
    Image out(w, h, 3);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* src_row = bgr.row(y);
        std::uint8_t* dst_row = out.row(y);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* sp = src_row + x * sc;
            std::uint8_t* dp = dst_row + x * 3;
            dp[0] = lut_b[sp[0]];
            dp[1] = lut_g[sp[1]];
            dp[2] = lut_r[sp[2]];
        }
    }
    return out;
}

Image normalize_illuminant_bgr(const ImageView& bgr,
                               bool* out_applied,
                               const IlluminantEstimate* estimate,
                               const Vec3f* ref_bgr,
                               const ImageView& exclude_mask,
                               double max_gain,
                               double min_cast_strength) {
    if (out_applied != nullptr) {
        *out_applied = false;
    }
    const IlluminantEstimate est = estimate ? *estimate : estimate_scene_illuminant(bgr, exclude_mask);
    if (ref_bgr == nullptr && est.cast_strength < min_cast_strength) {
        return to_bgr24(bgr);
    }
    const Vec3f chosen = ref_bgr ? *ref_bgr : est.bright_bgr;
    const double mn = std::min({chosen.b, chosen.g, chosen.r});
    const double mx = std::max({chosen.b, chosen.g, chosen.r});
    // 保护纯单色极低红通道的深夜开阔深海，避免把纯蓝海水洗成中性灰。
    if (mn < 20.0 && mx / std::max(mn, 1.0) >= 4.0) {
        return to_bgr24(bgr);
    }
    Vec3f gains{1.0, 1.0, 1.0};
    Image out = apply_von_kries_gains(bgr, chosen, max_gain, 1.0, &gains);
    if (out_applied != nullptr) {
        *out_applied = (std::abs(gains.b - 1.0) >= 0.03) ||
                       (std::abs(gains.g - 1.0) >= 0.03) ||
                       (std::abs(gains.r - 1.0) >= 0.03);
    }
    return out;
}

Image normalize_gray_world_bgr(const ImageView& bgr,
                               const IlluminantEstimate* estimate,
                               double max_gain,
                               Vec3f* out_gains) {
    const IlluminantEstimate est = estimate ? *estimate : estimate_scene_illuminant(bgr);
    return apply_von_kries_gains(bgr, est.mean_bgr, max_gain, 1.0, out_gains);
}

TemporalIlluminantEMA::TemporalIlluminantEMA(double alpha, double max_step_ratio)
    : alpha_(std::clamp(alpha, 0.01, 1.0)),
      max_step_ratio_(std::clamp(max_step_ratio, 0.02, 1.0)) {}

IlluminantEstimate TemporalIlluminantEMA::update(const ImageView& bgr, const ImageView& exclude_mask) {
    const IlluminantEstimate est = estimate_scene_illuminant(bgr, exclude_mask);
    const Vec3f cur = est.bright_bgr;
    if (!has_ref_) {
        ref_ = cur;
        has_ref_ = true;
        return est;
    }
    auto step = [&](double prev_v, double cur_v) {
        const double lo = prev_v * (1.0 - max_step_ratio_);
        const double hi = prev_v * (1.0 + max_step_ratio_);
        const double clamped = std::clamp(cur_v, lo, hi);
        return (1.0 - alpha_) * prev_v + alpha_ * clamped;
    };
    ref_ = {step(ref_.b, cur.b), step(ref_.g, cur.g), step(ref_.r, cur.r)};
    return est;
}

} // namespace petit
