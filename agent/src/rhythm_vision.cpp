#include "petit/exploration_vision.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "petit/png_loader.hpp"

namespace petit {

namespace {

Image scale_tpl(const Image& src, double ui_scale, InterpMode mode) {
    if (src.empty() || std::abs(ui_scale - 1.0) < 0.02) return src;
    const int w = std::max(2, static_cast<int>(std::lround(src.width() * ui_scale)));
    const int h = std::max(2, static_cast<int>(std::lround(src.height() * ui_scale)));
    return resize(src.view(), w, h, mode);
}

} // namespace

const char* rhythm_pose_to_string(RhythmPose pose) {
    switch (pose) {
    case RhythmPose::Idle: return "IDLE";
    case RhythmPose::A: return "A";
    case RhythmPose::W: return "W";
    case RhythmPose::D: return "D";
    }
    return "IDLE";
}

void RhythmDetector::set_banner_templates(const Image& listen_bgra, const Image& play_bgra) {
    listen_bgr_ = listen_bgra.empty() ? Image{} : to_bgr24(listen_bgra.view());
    listen_alpha_ = listen_bgra.empty()
                        ? Image{}
                        : ((listen_bgra.channels() == 4)
                               ? extract_alpha_channel(listen_bgra.view())
                               : Image(listen_bgra.width(), listen_bgra.height(), 1, 255));
    play_bgr_ = play_bgra.empty() ? Image{} : to_bgr24(play_bgra.view());
    play_alpha_ = play_bgra.empty()
                      ? Image{}
                      : ((play_bgra.channels() == 4)
                             ? extract_alpha_channel(play_bgra.view())
                             : Image(play_bgra.width(), play_bgra.height(), 1, 255));
}

void RhythmDetector::add_host_template(RhythmPose pose, const Image& bgr) {
    if (bgr.empty()) return;
    host_templates_.push_back({pose, to_bgr24(bgr.view())});
}

Result<bool> RhythmDetector::load_from_resolver(const ResourceResolver& resolver) {
    host_templates_.clear();
    int loaded = 0;

    Image lb, pb;
    if (auto p = resolver.resolve_image("rhythm/banner_listen.png"); p) {
        if (auto r = load_png_file(*p); r.ok()) { lb = std::move(r.value); ++loaded; }
    }
    if (auto p = resolver.resolve_image("rhythm/banner_play.png"); p) {
        if (auto r = load_png_file(*p); r.ok()) { pb = std::move(r.value); ++loaded; }
    }
    set_banner_templates(lb, pb);

    struct Spec { RhythmPose pose; const char* path; };
    constexpr Spec kHosts[] = {
        {RhythmPose::Idle, "rhythm/host_idle_1.png"},
        {RhythmPose::Idle, "rhythm/host_idle_2.png"},
        {RhythmPose::A, "rhythm/host_a.png"},
        {RhythmPose::A, "rhythm/host_a_on.png"},
        {RhythmPose::D, "rhythm/host_d.png"},
        {RhythmPose::D, "rhythm/host_d_on.png"},
        {RhythmPose::W, "rhythm/host_w.png"},
        {RhythmPose::W, "rhythm/host_w_in.png"},
        {RhythmPose::W, "rhythm/host_w_on.png"},
    };
    for (const auto& sp : kHosts) {
        if (auto p = resolver.resolve_image(sp.path); p) {
            if (auto r = load_png_file(*p); r.ok()) {
                add_host_template(sp.pose, r.value);
                ++loaded;
            }
        }
    }
    if (loaded == 0) {
        return Result<bool>::failure("未加载到 rhythm/*.png 节拍模板");
    }
    return Result<bool>::success(true);
}

RhythmBanner RhythmDetector::detect_banner_fast(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return RhythmBanner::None;
    const Rect roi = mapper.roi("rhythm_banner").clamped(frame_bgr.width(), frame_bgr.height());
    if (roi.empty()) return RhythmBanner::None;
    const double s2 = std::max(0.0625, mapper.scale() * mapper.scale());
    int yellow = 0;
    int white = 0;
    for (int y = roi.y; y < roi.bottom(); ++y) {
        for (int x = roi.x; x < roi.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            const int b = p[0], g = p[1], r = p[2];
            if (r > 210 && g > 180 && b < 125) ++yellow;
            if (r > 220 && g > 220 && b > 220) ++white;
        }
    }
    if (yellow >= static_cast<int>(std::lround(280.0 * s2))) return RhythmBanner::Play;
    if (white >= static_cast<int>(std::lround(350.0 * s2))) return RhythmBanner::Listen;
    return RhythmBanner::None;
}

RhythmBanner RhythmDetector::detect_banner_confirmed(const ImageView& frame_bgr, const CoordMapper& mapper) const {
    const RhythmBanner fast = detect_banner_fast(frame_bgr, mapper);
    if (fast == RhythmBanner::None) return RhythmBanner::None;
    const double s = std::max(0.25, mapper.scale());
    const Rect roi = mapper.roi("rhythm_banner").clamped(frame_bgr.width(), frame_bgr.height());
    const Image crop = to_bgr24(frame_bgr.subview(roi));

    if (fast == RhythmBanner::Play) {
        if (play_bgr_.empty()) return RhythmBanner::Play;
        const Image tpl = scale_tpl(play_bgr_, s, InterpMode::Area);
        const Image msk = scale_tpl(play_alpha_, s, InterpMode::Nearest);
        if (tpl.width() > crop.width() || tpl.height() > crop.height()) return RhythmBanner::None;
        const MatchResult mr = match_template_best(crop.view(), tpl.view(), MatchMethod::CCoeffNormed, msk.view());
        return (mr.valid && mr.score >= kBannerMatchThreshold) ? RhythmBanner::Play : RhythmBanner::None;
    }
    if (listen_bgr_.empty()) return RhythmBanner::Listen;
    const Image tpl = scale_tpl(listen_bgr_, s, InterpMode::Area);
    const Image msk = scale_tpl(listen_alpha_, s, InterpMode::Nearest);
    if (tpl.width() > crop.width() || tpl.height() > crop.height()) return RhythmBanner::None;
    const MatchResult mr = match_template_best(crop.view(), tpl.view(), MatchMethod::CCoeffNormed, msk.view());
    return (mr.valid && mr.score >= kBannerMatchThreshold) ? RhythmBanner::Listen : RhythmBanner::None;
}

RhythmPoseResult RhythmDetector::match_host_pose(const ImageView& frame_bgr, const CoordMapper& mapper) const {
    RhythmPoseResult res{};
    if (host_templates_.empty() || frame_bgr.empty() || frame_bgr.channels() < 3) return res;
    const Rect roi = mapper.roi("rhythm_host").clamped(frame_bgr.width(), frame_bgr.height());
    if (roi.empty()) return res;
    const Image crop = to_bgr24(frame_bgr.subview(roi));

    // 按姿态聚合同类最高分，便于计算最优姿态与次优姿态的 margin（30FPS 单帧确认依赖 margin）。
    double best_by_pose[4] = {-1.0, -1.0, -1.0, -1.0};
    for (const auto& ht : host_templates_) {
        const Image patch = (crop.width() == ht.bgr.width() && crop.height() == ht.bgr.height())
                                ? crop
                                : resize(crop.view(), ht.bgr.width(), ht.bgr.height(), InterpMode::Area);
        const double sc = match_patch_score(patch.view(), ht.bgr.view(), MatchMethod::CCoeffNormed);
        const auto idx = static_cast<std::size_t>(ht.pose);
        best_by_pose[idx] = std::max(best_by_pose[idx], sc);
    }

    int best_idx = 0;
    double best_sc = best_by_pose[0];
    double second_sc = -1.0;
    for (int i = 1; i < 4; ++i) {
        if (best_by_pose[i] > best_sc) {
            second_sc = best_sc;
            best_sc = best_by_pose[i];
            best_idx = i;
        } else if (best_by_pose[i] > second_sc) {
            second_sc = best_by_pose[i];
        }
    }
    res.score = std::max(0.0, best_sc);
    res.second_score = std::max(0.0, second_sc);
    res.pose = (best_sc >= kHostMinConfidence) ? static_cast<RhythmPose>(best_idx) : RhythmPose::Idle;
    return res;
}

double RhythmDetector::compute_pose_motion(const ImageView& cur_gray,
                                           const std::vector<std::pair<double, Image>>& history,
                                           double now_s) {
    if (cur_gray.empty() || history.empty()) return 0.0;
    constexpr double kTargetDt = 1.0 / 30.0; // 33.3ms
    const Image* best_ref = nullptr;
    double best_err = 1e9;
    double best_dt = kTargetDt;
    for (const auto& [ts, img] : history) {
        const double dt = now_s - ts;
        if (dt < 0.022 || dt > 0.095) continue;
        const double err = std::abs(dt - kTargetDt);
        if (err < best_err) {
            best_err = err;
            best_ref = &img;
            best_dt = dt;
        }
    }
    if (!best_ref || best_ref->width() != cur_gray.width() || best_ref->height() != cur_gray.height()) {
        return 0.0;
    }
    double diff = mean_absdiff_gray(cur_gray, best_ref->view());
    if (best_dt > 0.055) {
        diff *= (0.055 / best_dt);
    }
    return diff;
}

std::vector<RhythmNote> RhythmDetector::parse_listen_notes(const std::vector<RhythmSample>& samples,
                                                           double t_listen,
                                                           double t_play) {
    std::vector<RhythmNote> notes;
    const double bar = t_play - t_listen;
    if (samples.empty() || bar <= 0.20) return notes;

    // 计算中位采样步长，手机 30FPS（med_dt ≈ 0.033~0.045s）启用低帧率单帧切姿确认。
    std::vector<double> dts;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        const double dt = samples[i].t_s - samples[i - 1].t_s;
        if (dt > 0.001 && dt < 0.5) dts.push_back(dt);
    }
    const double med_dt = dts.empty() ? (1.0 / 30.0) : median(std::move(dts));
    const bool low_fps = (med_dt >= kLowFpsMedDtS);

    const double win_start = t_listen + std::min(0.11, bar * 0.05);
    const double win_end = t_play - std::min(0.05, bar * 0.025);
    const double pose_gap = std::clamp(bar * 0.065, 0.085, 0.140);
    const double retrig_gap = std::clamp(bar * 0.070, 0.100, 0.155);
    const double lookahead = std::clamp(bar * 0.052, 0.068, 0.115);

    RhythmPose active_pose = RhythmPose::Idle;
    double last_note_t = -1e9;
    bool valley_armed = false;
    double valley_motion = 1e9;
    double onset_peak_motion = 0.0;
    double peak_score_since_note = 0.0;
    double min_score_after_peak = 1.0;

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& cur = samples[i];
        if (cur.t_s < win_start || cur.t_s > win_end) continue;

        if (cur.pose == RhythmPose::Idle) {
            active_pose = RhythmPose::Idle;
            valley_armed = false;
            valley_motion = 1e9;
            onset_peak_motion = 0.0;
            continue;
        }

        // 1) 切姿音符 (POSE)
        if (cur.pose != active_pose && (cur.t_s - last_note_t) >= pose_gap) {
            const bool next_same = (i + 1 < samples.size() && samples[i + 1].pose == cur.pose);
            const bool single_ok = low_fps &&
                                   ((cur.score >= 0.72 && cur.margin >= 0.09) || cur.score >= 0.80);
            if (next_same || single_ok) {
                notes.push_back({cur.t_s - t_listen, cur.pose, false, cur.score});
                active_pose = cur.pose;
                last_note_t = cur.t_s;
                valley_armed = false;
                valley_motion = 1e9;
                onset_peak_motion = cur.motion;
                peak_score_since_note = cur.score;
                min_score_after_peak = cur.score;
                continue;
            }
        }

        // 2) 同键连击 (RETRIG)
        if (cur.pose == active_pose) {
            if (!valley_armed) {
                onset_peak_motion = std::max(onset_peak_motion, cur.motion);
                peak_score_since_note = std::max(peak_score_since_note, cur.score);
                const double arm_thr = (onset_peak_motion >= 11.0)
                                           ? std::min(10.2, std::max(7.8, onset_peak_motion * 0.60))
                                           : 7.8;
                if (cur.motion <= arm_thr) {
                    valley_armed = true;
                    valley_motion = cur.motion;
                    min_score_after_peak = cur.score;
                }
                continue;
            }

            valley_motion = std::min(valley_motion, cur.motion);
            min_score_after_peak = std::min(min_score_after_peak, cur.score);

            const double prominence = cur.motion - valley_motion;
            if ((cur.t_s - last_note_t) >= retrig_gap && cur.motion >= 10.5 && prominence >= 3.2) {
                bool fell_idle = false;
                double max_mot = cur.motion;
                double max_same_sc = cur.score;
                for (std::size_t j = i; j < samples.size() && samples[j].t_s <= cur.t_s + lookahead; ++j) {
                    if (samples[j].pose == RhythmPose::Idle) {
                        fell_idle = true;
                        break;
                    }
                    if (samples[j].pose == active_pose) {
                        max_mot = std::max(max_mot, samples[j].motion);
                        max_same_sc = std::max(max_same_sc, samples[j].score);
                    }
                }
                const double dip = peak_score_since_note - min_score_after_peak;
                const double rebound = max_same_sc - min_score_after_peak;
                const bool score_dip_ok = (dip >= 0.08 && rebound >= 0.055);
                const bool motion_spike_ok = (max_mot >= 13.0 && (max_mot - valley_motion) >= 5.2 &&
                                              max_same_sc >= 0.78);
                if (!fell_idle && (score_dip_ok || motion_spike_ok)) {
                    notes.push_back({cur.t_s - t_listen, active_pose, true, max_same_sc});
                    last_note_t = cur.t_s;
                    valley_armed = false;
                    valley_motion = 1e9;
                    onset_peak_motion = max_mot;
                    peak_score_since_note = max_same_sc;
                    min_score_after_peak = max_same_sc;
                }
            }
        }
    }
    return notes;
}

} // namespace petit
