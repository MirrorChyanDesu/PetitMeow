#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/resident_catalog.hpp"
#include "petit/virtual_joystick.hpp"
#include "petit/water_vision.hpp"

namespace petit {

namespace {

double sky_ratio_in_band(const ImageView& frame_bgr, double y0_frac, double y1_frac) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return 0.0;
    const int w = frame_bgr.width();
    const int h = frame_bgr.height();
    const int y0 = std::clamp(static_cast<int>(h * y0_frac), 0, h - 1);
    const int y1 = std::clamp(static_cast<int>(h * y1_frac), y0 + 1, h);
    int total = 0, sky = 0;
    for (int y = y0; y < y1; y += 4) {
        for (int x = w / 8; x < w * 7 / 8; x += 4) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            ++total;
            if (hh >= 92 && hh <= 125 && ss >= 28 && ss <= 170 && vv >= 150) ++sky;
        }
    }
    return (total > 0) ? (static_cast<double>(sky) / total) : 0.0;
}

std::string trim_ascii_ws(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::string compact_ascii_ws(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

bool starts_with_sv(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool ends_with_sv(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool is_cjk_3b(const unsigned char* p) noexcept {
    const std::uint32_t cp = (static_cast<std::uint32_t>(p[0] & 0x0Fu) << 12) |
                             (static_cast<std::uint32_t>(p[1] & 0x3Fu) << 6) |
                             (static_cast<std::uint32_t>(p[2] & 0x3Fu));
    return (p[0] & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u &&
           cp >= 0x4E00u && cp <= 0x9FFFu;
}

bool split_pure_cjk_chars(std::string_view sv, std::vector<std::string_view>& out) {
    out.clear();
    if (sv.empty() || (sv.size() % 3) != 0) return false;
    const auto* bytes = reinterpret_cast<const unsigned char*>(sv.data());
    for (std::size_t i = 0; i < sv.size(); i += 3) {
        if (!is_cjk_3b(bytes + i)) return false;
        out.push_back(sv.substr(i, 3));
    }
    return !out.empty();
}

bool matches_resident_name_fuzzy(std::string_view ocr_text, std::string_view target_name) {
    const std::string compact = compact_ascii_ws(ocr_text);
    const std::string target_compact = compact_ascii_ws(target_name);
    if (compact.empty() || target_compact.empty()) return false;
    if (nav::text_matches_resident_name(compact, target_compact)) return true;

    const auto cands = nav::resident_name_candidates(target_compact);
    std::vector<std::string_view> chars;
    for (const auto& cand : cands) {
        if (split_pure_cjk_chars(cand, chars) && chars.size() >= 3) {
            const std::string_view head2(chars[0].data(), 6);
            const std::string_view tail2(chars[chars.size() - 2].data(), 6);
            if (compact.find(head2) != std::string::npos || compact.find(tail2) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

enum class ArrivalCheck {
    None,
    Arrived,
    WrongDialogue,
};

// 已开对话时校验名牌：空或无法识别保持兼容 (true)，仅明确识别出非目标友邻时返回 false。
bool is_open_dialogue_speaker_compatible(const std::vector<OcrHit>& spk_hits, std::string_view target_name) {
    if (target_name.empty() || spk_hits.empty()) return true;
    for (const auto& h : spk_hits) {
        if (matches_resident_name_fuzzy(h.text, target_name)) return true;
    }

    static constexpr std::array<std::string_view, 24> kKnownResidents = {
        "云果", "绵朵莉", "棉朵莉", "幻雪", "伊佐奇", "多杰朗", "蛮蛮",
        "热贝尔", "热贝儿", "鹤玉", "萨飞里", "萨菲里", "哈佩诺", "缇卡", "媞卡",
        "纳蕾娜", "巴彦", "艾莎莎尼", "莫白", "格连", "墨尔斯", "西薇", "阿莱", "谷多曼",
    };
    const auto target_cands = nav::resident_name_candidates(target_name);
    auto in_targets = [&](std::string_view known) {
        for (const auto& c : target_cands) {
            if (c == known) return true;
        }
        return false;
    };
    for (const auto& h : spk_hits) {
        const std::string compact = compact_ascii_ws(h.text);
        for (std::string_view known : kKnownResidents) {
            if (!in_targets(known) && compact.find(known) != std::string::npos) return false;
        }
    }

    static constexpr std::array<std::string_view, 12> kNonSpeakerLabels = {
        "请输入", "取消", "确认", "确定", "跳过", "继续", "对话", "提示", "自动", "历史", "关闭", "返回",
    };
    static constexpr std::array<std::string_view, 11> kSentencePunct = {
        "。", "！", "？", "!", "?", "，", ",", "、", "；", ";", "…",
    };
    static constexpr std::array<std::string_view, 15> kDecor = {
        "[", "]", "【", "】", "(", ")", "（", "）", "·", ":", "：", "-", "—", "「", "」",
    };
    std::vector<std::string_view> chars;
    for (const auto& h : spk_hits) {
        const std::string compact = compact_ascii_ws(h.text);
        if (compact.empty()) continue;
        bool has_punct = false;
        for (std::string_view p : kSentencePunct) {
            if (compact.find(p) != std::string::npos) {
                has_punct = true;
                break;
            }
        }
        if (has_punct) continue;
        std::string cleaned = compact;
        bool changed = true;
        while (changed && !cleaned.empty()) {
            changed = false;
            for (std::string_view d : kDecor) {
                if (starts_with_sv(cleaned, d)) {
                    cleaned.erase(0, d.size());
                    changed = true;
                }
                if (ends_with_sv(cleaned, d)) {
                    cleaned.resize(cleaned.size() - d.size());
                    changed = true;
                }
            }
        }
        if (cleaned.empty()) continue;
        bool is_ui = false;
        for (std::string_view lbl : kNonSpeakerLabels) {
            if (cleaned == lbl) {
                is_ui = true;
                break;
            }
        }
        if (is_ui) continue;
        if (split_pure_cjk_chars(cleaned, chars) && chars.size() >= 2 && chars.size() <= 5) {
            return false;
        }
        int alpha = 0;
        bool all_ident = cleaned.size() >= 3 && cleaned.size() <= 32;
        for (char c : cleaned) {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (std::isalpha(uc)) ++alpha;
            else if (!std::isdigit(uc) && c != '_' && c != '-') {
                all_ident = false;
                break;
            }
        }
        if (all_ident && alpha >= 3) return false;
    }
    return true;
}

ArrivalCheck check_arrival_state(TaskContext& ctx, const ImageView& fv, std::string_view target_name) {
    if (!ctx.mapper) return ArrivalCheck::None;
    if (DialogueDetector::has_cream_bubble_body(fv, *ctx.mapper)) {
        const Rect spk_roi = detail::map_720(*ctx.mapper, 330, 488, 250, 52);
        const auto spk = detail::ocr_roi(ctx, fv, spk_roi);
        if (ctx.should_stop()) return ArrivalCheck::None;
        return is_open_dialogue_speaker_compatible(spk, target_name)
                   ? ArrivalCheck::Arrived
                   : ArrivalCheck::WrongDialogue;
    }
    const auto near_hits = detail::ocr_roi(ctx, fv, ctx.mapper->roi("pickup_prompt"));
    if (ctx.should_stop()) return ArrivalCheck::None;
    if (!target_name.empty()) {
        for (const auto& h : near_hits) {
            if (matches_resident_name_fuzzy(h.text, target_name)) {
                return ArrivalCheck::Arrived;
            }
        }
        // 深色交互胶囊局部 OCR 兜底（阴影背景下 pickup_prompt 整框漏检时）。
        const double s = std::max(0.25, ctx.mapper->scale());
        const int pad_x = std::max(2, static_cast<int>(std::lround(6.0 * s)));
        const int pad_y = std::max(2, static_cast<int>(std::lround(4.0 * s)));
        for (const Rect& pill : PickupDetector::detect_dark_interact_pills(fv, *ctx.mapper)) {
            if (ctx.should_stop()) return ArrivalCheck::None;
            const Rect padded = Rect{pill.x - pad_x, pill.y - pad_y, pill.w + 2 * pad_x, pill.h + 2 * pad_y}
                                    .clamped(fv.width(), fv.height());
            const auto pill_hits = detail::ocr_roi(ctx, fv, padded);
            if (ctx.should_stop()) return ArrivalCheck::None;
            std::string combined;
            for (const auto& h : pill_hits) combined += trim_ascii_ws(h.text);
            if (matches_resident_name_fuzzy(combined, target_name)) {
                return ArrivalCheck::Arrived;
            }
        }
    }
    return ArrivalCheck::None;
}

bool is_already_tracking_on_hud(TaskContext& ctx, const ImageView& fv, std::string_view target_name) {
    if (!ctx.mapper || fv.empty() || target_name.empty()) return false;
    const Rect banner_roi = detail::map_720(*ctx.mapper, 15.0, 130.0, 280.0, 130.0);
    const auto hits = detail::ocr_roi(ctx, fv, banner_roi);
    if (ctx.should_stop() || hits.empty()) return false;
    bool has_tracking_prefix = false;
    std::string combined;
    for (const auto& h : hits) {
        if (h.text.find("正在寻找") != std::string::npos) has_tracking_prefix = true;
        combined += trim_ascii_ws(h.text);
    }
    return has_tracking_prefix && matches_resident_name_fuzzy(combined, target_name);
}

// 检查移动端 M 图底部友邻头像槽是否包含头像而非纯色底条。
bool slot_has_portrait(const ImageView& frame_bgr,
                       const CoordMapper& mapper,
                       double cx_720,
                       double cy_720) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Rect bg_roi = detail::map_720(mapper, 1070.0, 650.0, 160.0, 40.0)
                            .clamped(frame_bgr.width(), frame_bgr.height());
    const Rect patch = detail::map_720(mapper, cx_720 - 22.0, cy_720 - 22.0, 44.0, 44.0)
                           .clamped(frame_bgr.width(), frame_bgr.height());
    if (bg_roi.empty() || patch.empty()) return false;

    double bg_b = 0.0, bg_g = 0.0, bg_r = 0.0;
    int bg_cnt = 0;
    for (int y = bg_roi.y; y < bg_roi.bottom(); y += 2) {
        for (int x = bg_roi.x; x < bg_roi.right(); x += 2) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            bg_b += p[0];
            bg_g += p[1];
            bg_r += p[2];
            ++bg_cnt;
        }
    }
    if (bg_cnt <= 0) return false;
    bg_b /= bg_cnt;
    bg_g /= bg_cnt;
    bg_r /= bg_cnt;

    int total = 0, diff_px = 0;
    double luma_sum = 0.0, luma_sq = 0.0;
    for (int y = patch.y; y < patch.bottom(); y += 2) {
        for (int x = patch.x; x < patch.right(); x += 2) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            const double db = static_cast<double>(p[0]) - bg_b;
            const double dg = static_cast<double>(p[1]) - bg_g;
            const double dr = static_cast<double>(p[2]) - bg_r;
            if (db * db + dg * dg + dr * dr > 900.0) ++diff_px;
            const double luma = 0.114 * p[0] + 0.587 * p[1] + 0.299 * p[2];
            luma_sum += luma;
            luma_sq += luma * luma;
            ++total;
        }
    }
    if (total <= 0) return false;
    const double diff_ratio = static_cast<double>(diff_px) / static_cast<double>(total);
    const double mean = luma_sum / static_cast<double>(total);
    const double var = std::max(0.0, luma_sq / static_cast<double>(total) - mean * mean);
    return diff_ratio >= 0.25 || std::sqrt(var) >= 14.0;
}

// 与 VirtualJoystick::push 无障碍单指短步 swipe(260ms) 对齐。
constexpr double kAccessibilityPushDtS = 0.26;

} // namespace

// ---- PetitCoastalPickup（双道沙滩防涉水 + 拾取 + 钳子 + 周期调度） ----

CoastalPickupConfig CoastalPickupConfig::from_json(std::string_view json_text) {
    CoastalPickupConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("filter_mode"); v && v->is_string() && !v->as_string().empty()) {
        cfg.filter_mode = v->as_string();
    }
    if (const auto* v = obj.find("block_snowball"); v && v->is_bool()) cfg.block_snowball = v->as_bool();
    if (const auto* v = obj.find("patrol_mode"); v && v->is_string() && !v->as_string().empty()) {
        cfg.patrol_mode = v->as_string();
    }
    if (const auto* v = obj.find("patrol_minutes"); v && v->is_number()) {
        cfg.patrol_minutes = std::clamp(v->as_double(5.0), 0.05, 180.0);
    }
    if (const auto* v = obj.find("interval_minutes"); v && v->is_number()) {
        cfg.interval_minutes = std::clamp(v->as_double(30.0), 0.0, 720.0);
    }
    if (const auto* v = obj.find("max_cycles"); v && v->is_number()) {
        cfg.max_cycles = std::clamp(v->as_int(1), 0, 50);
    }
    if (const auto* v = obj.find("enable_tongs"); v && v->is_bool()) cfg.enable_tongs = v->as_bool();
    if (const auto* v = obj.find("auto_eat"); v && v->is_bool()) cfg.auto_eat = v->as_bool();
    if (const auto* v = obj.find("beach_offset_px"); v && v->is_number()) {
        cfg.beach_offset_px_720 = std::clamp(v->as_double(225.0), 120.0, 340.0);
    }
    if (const auto* v = obj.find("use_cached_map"); v && v->is_bool()) cfg.use_cached_map = v->as_bool();
    if (const auto* v = obj.find("island_id"); v && v->is_string()) cfg.island_id = v->as_string();
    if (const auto* v = obj.find("auto_nav_to_coast"); v && v->is_bool()) cfg.auto_nav_to_coast = v->as_bool();
    return cfg;
}

CoastalPickupResult run_coastal_pickup(TaskContext& ctx, const CoastalPickupConfig& cfg) {
    CoastalPickupResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    nav::NavSession nav;
    nav::NavSessionOptions nav_opt{};
    nav_opt.use_cached_map = cfg.use_cached_map;
    nav_opt.island_id = cfg.island_id;
    (void)nav.try_attach(ctx, "coastal_pickup", nav_opt);
    nav::NavIdleGuard nav_idle_guard{&nav};

    const bool one_way = (cfg.patrol_mode == "one_way" || cfg.patrol_mode == "single_pass");
    const int target_cycles = one_way ? 1 : cfg.max_cycles;
    bool paused_by_thermal = false;
    bool startup_coast_checked = false;
    double last_call_check_t = -1e9;
    detail::emit_info(ctx, "开始海岸巡海赶海：模式=" + std::string(one_way ? "单程" : "往返") +
                               "，计划轮次=" + (target_cycles > 0 ? std::to_string(target_cycles) : std::string("持续")) +
                               "，每轮 " + std::to_string(static_cast<int>(std::lround(cfg.patrol_minutes))) +
                               " 分钟，屏蔽雪球=" + std::string(cfg.block_snowball ? "开" : "关"));

    for (int cycle = 0; (target_cycles == 0 || cycle < target_cycles) && !ctx.should_stop(); ++cycle) {
        if (detail::poll_thermal_and_check_pause(ctx)) { paused_by_thermal = true; break; }

        // 双道沙滩交替（±35px, clamp 到 [140, 310]），提高贝壳与珊瑚枝覆盖率。
        const double lane_delta = (cycle % 2 == 0) ? -35.0 : 35.0;
        const double lane_offset = std::clamp(cfg.beach_offset_px_720 + lane_delta, 140.0, 310.0);
        const double cycle_start = ctx.clock->now_s();
        const double cycle_end = cycle_start + std::max(0.5, cfg.patrol_minutes * 60.0);
        double last_hb_t = cycle_start;
        double last_water_log_t = -1e9;
        bool cycle_interrupted = false;
        detail::emit_info(ctx, "开始第 " + std::to_string(cycle + 1) +
                                   (target_cycles > 0 ? ("/" + std::to_string(target_cycles)) : "") +
                                   " 轮海岸赶海（车道偏移 " + std::to_string(static_cast<int>(lane_offset)) + "px）");

        OceanSide side = OceanSide::None;
        double last_bg_ocr_t = -1e9;
        double skip_pickup_until = -1e9;
        double last_tongs_t = -1e9;
        double last_sal_t = -1e9;
        double last_sal_log_t = -1e9;
        double last_motion_t = ctx.clock->now_s();
        int stall_ticks = 0;
        int lost_streak = 0;
        Image prev_frame;
        Image nav_prev_frame;
        double nav_last_t = cycle_start;
        bool nav_was_moving = false;
        bool nav_was_pulse = false;
        double nav_move_angle = -VirtualJoystick::kPi * 0.5;
        double nav_move_mag = 0.0;
        double nav_pending_cam_dx = 0.0;
        int nav_recovery_stalls = 0;
        double nav_recovery_cooldown_until = -1e9;
        std::int64_t nav_recovery_rev = nav.active() ? nav.overrides().revision : 0;
        bool prev_out_of_zone = false;

        auto flush_pending_yaw = [&]() {
            if (nav.active() && nav_pending_cam_dx != 0.0) {
                nav::record_cam_drag_yaw(nav, nav_pending_cam_dx);
                nav_pending_cam_dx = 0.0;
            }
        };

        auto reset_nav_track = [&]() {
            flush_pending_yaw();
            nav_prev_frame = {};
            nav_was_moving = false;
            nav_was_pulse = false;
            nav_last_t = ctx.clock->now_s();
        };

        auto flush_pending_motion = [&]() {
            if (!nav.active()) return;
            if (nav_was_moving) {
                const double dt_s = nav_was_pulse
                                        ? kAccessibilityPushDtS
                                        : std::clamp(ctx.clock->now_s() - nav_last_t, 0.0, 2.0);
                if (dt_s > 0.0) {
                    const Image empty;
                    nav::MotionCommand cmd{};
                    cmd.dt_s = dt_s;
                    cmd.moving = true;
                    cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                    cmd.move_magnitude = nav_move_mag;
                    cmd.camera_dx_px = nav_pending_cam_dx;
                    nav_pending_cam_dx = 0.0;
                    (void)nav.record_motion(empty, empty, cmd);
                }
                nav_was_moving = false;
                nav_was_pulse = false;
            }
            flush_pending_yaw();
            nav_prev_frame = {};
        };

        while (ctx.clock->now_s() < cycle_end && !ctx.should_stop()) {
            if (detail::poll_thermal_and_check_pause(ctx)) { paused_by_thermal = true; cycle_interrupted = true; break; }
            auto cap = ctx.frames->capture();
            if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; cycle_interrupted = true; break; }
            const ImageView fv = cap.value.view();
            const double now = ctx.clock->now_s();
            bool did_nav_recovery = false;
            bool nav_did_discrete_step = false;
            bool commanded_walk = false;
            double walk_angle = -VirtualJoystick::kPi * 0.5;
            double walk_mag = 0.0;
            if (nav.active()) {
                if (nav_was_moving) {
                    const double dt_s = nav_was_pulse
                                            ? kAccessibilityPushDtS
                                            : std::clamp(now - nav_last_t, 0.0, 2.0);
                    if (dt_s > 0.0) {
                        nav::MotionCommand cmd{};
                        cmd.dt_s = dt_s;
                        cmd.moving = true;
                        cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                        cmd.move_magnitude = nav_move_mag;
                        cmd.camera_dx_px = nav_pending_cam_dx;
                        nav_pending_cam_dx = 0.0;
                        (void)nav.record_motion(nav_prev_frame, cap.value, cmd);
                    } else {
                        flush_pending_yaw();
                        nav.poll_overrides();
                    }
                    nav_was_moving = false;
                    nav_was_pulse = false;
                } else {
                    flush_pending_yaw();
                    nav.poll_overrides();
                }
                nav_prev_frame = {};
                if (nav.overrides().revision != nav_recovery_rev) {
                    nav_recovery_rev = nav.overrides().revision;
                    nav_recovery_cooldown_until = -1e9;
                    nav_recovery_stalls = 0;
                }
                nav_last_t = now;
            }
            if (detail::dismiss_incoming_call_if_present(ctx, fv, last_call_check_t, 1.5) && !stick.is_multitouch()) {
                stick.release_move();
            }
            if (now - last_hb_t >= 15.0) {
                last_hb_t = now;
                detail::emit_info(ctx, "巡海赶海中（第 " + std::to_string(cycle + 1) + " 轮 " +
                                           std::to_string(static_cast<int>(std::lround(now - cycle_start))) +
                                           "s）：拾取 " + std::to_string(res.items_picked) +
                                           " / 钳子 " + std::to_string(res.tongs_caught) +
                                           " / 拦雪球 " + std::to_string(res.snowballs_blocked) +
                                           " / 避NPC " + std::to_string(res.pier_npc_avoided) +
                                           " / 避水 " + std::to_string(res.water_evades));
            }

            if (cfg.auto_eat && ctx.food && is_pre_eat_hud_ready(ctx, fv, /*require_idle_hud=*/true)) {
                const auto fst = ctx.food->inspect(fv, *ctx.mapper);
                if (fst.hunger_zero || fst.low_stamina_toast) {
                    stick.release_move();
                    (void)run_safe_eat_guarded(ctx, AutoEatConfig{}, false);
                    if (nav.active()) reset_nav_track();
                }
            }

            const auto ocean = segment_open_ocean(fv);
            // 首帧若位于内陆（无明显海面）且开启 auto_nav_to_coast，则先自动寻路到海边（不丢弃已在海边的首帧）。
            if (!startup_coast_checked) {
                startup_coast_checked = true;
                if (cfg.auto_nav_to_coast && ocean.ocean_ratio < 0.10) {
                    const double rem_s = std::max(0.0, cycle_end - ctx.clock->now_s());
                    const double coast_timeout_s = std::min(60.0, std::max(1.5, rem_s * 0.55));
                    if (nav.active() && cfg.patrol_minutes >= 0.10) {
                        detail::emit_info(ctx, "开局未检测到海面，先使用离线地图自动寻路前往海边……");
                        const auto cn = nav.navigate_to_coast(
                            ctx, stick, coast_timeout_s,
                            /*allow_uncached_map_fallback=*/(cfg.patrol_minutes >= 0.50));
                        detail::emit_info(ctx, cn.arrived ? "已抵达海岸，开始海岸赶海"
                                                          : ("自动前往海边未完全抵达，继续赶海：" + cn.message));
                        prev_frame = {};
                        side = OceanSide::None;
                        reset_nav_track();
                        continue;
                    }
                    if (!nav.active() && cfg.patrol_minutes >= 0.50) {
                        detail::emit_info(ctx, "开局未检测到海面且无地图缓存，先按大地图朝向自动前往海边……");
                        const auto cn = nav::navigate_to_coast_unified(
                            ctx, nav_opt, coast_timeout_s, /*allow_uncached_map_fallback=*/true);
                        detail::emit_info(ctx, cn.arrived ? "已抵达海岸，开始海岸赶海"
                                                          : ("自动前往海边未完全抵达，继续赶海：" + cn.message));
                        prev_frame = {};
                        side = OceanSide::None;
                        continue;
                    }
                }
            }
            if (side == OceanSide::None) side = detect_ocean_side(ocean.mask_small.view());
            const auto coast = analyze_coastline(ocean.mask_small.view(), side, lane_offset);

            // 1. 严禁涉水：前方水 >= 0.22 或脚下水 >= 0.20 立即向内陆急转 ±190。
            if (coast.ahead_water_ratio >= 0.22 || coast.feet_water_ratio >= 0.20) {
                ++res.water_evades;
                if (now - last_water_log_t >= 5.0) {
                    last_water_log_t = now;
                    detail::emit_info(ctx, "防涉水急转内陆（累计避水 " + std::to_string(res.water_evades) + " 次）");
                }
                const double away_dx = (side == OceanSide::Left) ? 190.0 : -190.0;
                (void)stick.drag_camera(away_dx, 0.0, 3, 0.014, true);
                nav::record_cam_drag_yaw(nav, away_dx);
                const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
                (void)stick.step_move(inland_angle, 0.9, 0.35, /*release_after=*/false);
                nav::record_kinematic_step(nav, inland_angle, 0.9, 0.35);
                if (nav.active()) {
                    nav_prev_frame = {};
                    nav_was_moving = stick.is_multitouch() && stick.is_moving();
                    nav_was_pulse = false;
                    nav_move_angle = stick.current_angle_rad();
                    nav_move_mag = stick.current_magnitude();
                    nav_last_t = ctx.clock->now_s();
                }
                ctx.clock->sleep_s(0.10);
                continue;
            }

            // 1.5 地图缓存区域约束：越界时跳过禁区采集趋近，优先 A* 回归最近允许岸边格。
            bool out_of_zone = false;
            if (nav.active()) {
                const nav::Pose2D pose = nav.pose();
                out_of_zone = nav.has_zone_constraints("coastal_pickup") &&
                              !nav.is_point_allowed(static_cast<float>(pose.x), static_cast<float>(pose.y), "coastal_pickup");
                if (out_of_zone && !prev_out_of_zone) {
                    nav_recovery_cooldown_until = -1e9;
                    nav_recovery_stalls = 0;
                }
                prev_out_of_zone = out_of_zone;
                if (out_of_zone && now >= nav_recovery_cooldown_until) {
                    did_nav_recovery = true;
                    bool arrived = false;
                    if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_prev_frame, "coastal_pickup",
                                                    stall_ticks >= 5, lost_streak >= 6,
                                                    /*out_of_zone_only=*/(lost_streak < 6 && stall_ticks < 5),
                                                    nav_recovery_stalls, arrived)) {
                        if (arrived) {
                            lost_streak = 0;
                            stall_ticks = 0;
                        }
                        prev_frame = {};
                        nav_was_moving = false;
                        nav_last_t = ctx.clock->now_s();
                        continue;
                    }
                    const nav::Pose2D post_p = nav.pose();
                    out_of_zone = nav.has_zone_constraints("coastal_pickup") &&
                                  !nav.is_point_allowed(static_cast<float>(post_p.x), static_cast<float>(post_p.y), "coastal_pickup");
                    if (out_of_zone) nav_recovery_cooldown_until = now + 1.0;
                }
            }

            // 2. 钳子赶海黄标检测（冷却 0.75s；手机端需停步并长按主动作钮 0.42s 后松手挥夹）。
            if (!out_of_zone && cfg.enable_tongs && ctx.vision && ctx.vision->yellow_catch.has_tongs_template() &&
                (now - last_tongs_t) >= 0.75) {
                if (auto th = ctx.vision->yellow_catch.detect_tongs(fv, *ctx.mapper); th.has_value()) {
                    stick.release_move();
                    const Point act_pt = ctx.mapper->point("cast_button");
                    (void)detail::hold_click_action(ctx, act_pt, 0.42);
                    ++res.tongs_caught;
                    if (nav.active()) {
                        nav.notify_event_completed();
                        reset_nav_track();
                    }
                    detail::emit_ok(ctx, "赶海钳长按捕获 +1（图标 " + std::to_string(th->center.x) + "," +
                                             std::to_string(th->center.y) + "，累计 " +
                                             std::to_string(res.tongs_caught) + "）");
                    last_tongs_t = ctx.clock->now_s();
                    continue;
                }
            }

            // 3. 地上拾取检测（模板命中或后台 OCR 补漏）。
            const bool tpl_hit = (ctx.vision && ctx.vision->pickup.has_template() &&
                                  now >= skip_pickup_until &&
                                  ctx.vision->pickup.detect(fv, *ctx.mapper).has_value());
            if (tpl_hit || (now - last_bg_ocr_t) >= 0.65) {
                last_bg_ocr_t = now;
                const auto tags = detail::ocr_roi(ctx, fv, ctx.mapper->roi("item_tag"));
                const auto prompt_hits = detail::ocr_roi(ctx, fv, ctx.mapper->roi("pickup_prompt"));
                std::vector<OcrHit> all_tags = tags;
                all_tags.insert(all_tags.end(), prompt_hits.begin(), prompt_hits.end());

                bool saw_pier_npc = false;
                bool saw_snowball = false;
                std::optional<OcrHit> target_tag;
                for (const auto& h : all_tags) {
                    if (cfg.block_snowball && h.text.find("雪球") != std::string::npos) {
                        saw_snowball = true;
                        continue;
                    }
                    const auto kind = classify_coastal_item(h.text, cfg.block_snowball);
                    if (kind == CoastalItemKind::PierNpc) {
                        saw_pier_npc = true;
                        break;
                    }
                    if (coastal_item_matches_filter(kind, cfg.filter_mode) &&
                        (kind == CoastalItemKind::Shell || kind == CoastalItemKind::Coral || tpl_hit)) {
                        target_tag = h;
                        break;
                    }
                }

                if (saw_pier_npc) {
                    // 码头 NPC 硬避让：后退 0.9s + 向内陆绕离 1.4s，绝不按交互键误出海。
                    ++res.pier_npc_avoided;
                    detail::emit_warn(ctx, "检测到码头 NPC，后退绕离避免误出海（累计 " +
                                               std::to_string(res.pier_npc_avoided) + " 次）");
                    stick.release_move();
                    (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.90);
                    nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.90);
                    const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
                    (void)stick.step_move(inland_angle, 1.0, 1.40);
                    nav::record_kinematic_step(nav, inland_angle, 1.0, 1.40);
                    if (nav.active()) reset_nav_track();
                    skip_pickup_until = ctx.clock->now_s() + 2.0;
                    continue;
                }
                if (saw_snowball && !target_tag.has_value()) {
                    ++res.snowballs_blocked;
                    detail::emit_info(ctx, "已拦截跳过雪球（累计 " + std::to_string(res.snowballs_blocked) + " 次）");
                    skip_pickup_until = ctx.clock->now_s() + 1.8;
                } else if (!out_of_zone && target_tag.has_value() && now >= skip_pickup_until) {
                    const double s = std::max(0.25, ctx.mapper->scale());
                    const double dist_px = std::hypot(target_tag->box.center().x - fv.width() * 0.5,
                                                      target_tag->box.center().y - fv.height() * 0.58) / s;
                    if (tpl_hit || dist_px <= 150.0) {
                        stick.release_move();
                        ctx.clock->sleep_s(0.10);
                        (void)stick.tap_slot("interact_button", 0.05, false);
                        ++res.items_picked;
                        if (nav.active()) nav.notify_event_completed();
                        detail::emit_ok(ctx, "拾取：" + target_tag->text + "（累计 " +
                                                 std::to_string(res.items_picked) + "）");
                        ctx.clock->sleep_s(0.38);
                        if (nav.active()) reset_nav_track();
                        continue;
                    }
                    // 远距目标：轻转视角靠近（将 dx 留至下拍 record_motion 与 VO 融合，避免偏航重复计入）。
                    const double dx = std::clamp((target_tag->box.center().x - fv.width() * 0.5) / s * 0.30, -140.0, 140.0);
                    (void)stick.drag_camera(dx, 0.0, 3, 0.014, true);
                    const bool pushed = stick.walk_forward(0.95);
                    if (nav.active()) {
                        nav_pending_cam_dx += dx;
                        nav.publish_state("coastal_pickup", std::nullopt, {}, false);
                        const bool moving_now = stick.is_multitouch() ? stick.is_moving() : pushed;
                        if (moving_now) {
                            nav_was_moving = true;
                            nav_was_pulse = !stick.is_multitouch();
                            nav_move_angle = stick.is_multitouch() ? stick.current_angle_rad() : (-VirtualJoystick::kPi * 0.5);
                            nav_move_mag = stick.is_multitouch() ? stick.current_magnitude() : 0.95;
                            nav_prev_frame = std::move(cap.value);
                            nav_last_t = ctx.clock->now_s();
                        } else {
                            reset_nav_track();
                        }
                    }
                    ctx.clock->sleep_s(0.12);
                    continue;
                }
            }

            // 4. 自动跳跃提示。
            if (JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
                (void)stick.tap_slot("jump_button", 0.04);
            }

            // 5. 沿安全沙滩车道循迹（安全离水且无即时拾取/钳子命中时，接入 LAB 显著度候选温和偏航趋近）。
            if (coast.steer_err_x_720.has_value()) {
                lost_streak = 0;
                if (!out_of_zone && stall_ticks < 5) {
                    nav_recovery_stalls = 0;
                    nav_recovery_cooldown_until = -1e9;
                }
                if (nav.active()) nav.publish_state("coastal_pickup", std::nullopt, {}, false);
                const double err = *coast.steer_err_x_720;
                if (stick.walk_forward(1.0)) {
                    commanded_walk = true;
                    walk_angle = -VirtualJoystick::kPi * 0.5;
                    walk_mag = 1.0;
                }
                double steer_dx = (std::abs(err) > 40.0) ? std::clamp(err * 0.28, -150.0, 150.0) : 0.0;
                const bool safe_from_water = (coast.ahead_water_ratio < 0.14 && coast.feet_water_ratio < 0.12);
                if (!out_of_zone && safe_from_water && now >= skip_pickup_until && std::abs(err) <= 95.0 &&
                    (now - last_sal_t) >= 0.35) {
                    last_sal_t = now;
                    const double s = std::max(0.25, ctx.mapper->scale());
                    const auto cands = detect_beach_collectibles(fv, ocean.mask_small.view());
                    for (const auto& cand : cands) {
                        if (cand.saliency < 28.0 || cand.area_px_720 < 80 || cand.area_px_720 > 8500) {
                            continue;
                        }
                        const double cx_720 = static_cast<double>(cand.center.x) * (1280.0 / std::max(1, fv.width()));
                        // 仅趋近位于水线内陆侧 >= 60px 的目标，绝不干扰水线护栏。
                        if (coast.ahead_edge_x_720.has_value()) {
                            if (side == OceanSide::Left && cx_720 < *coast.ahead_edge_x_720 + 60.0) continue;
                            if (side == OceanSide::Right && cx_720 > *coast.ahead_edge_x_720 - 60.0) continue;
                        }
                        const double cand_dx = std::clamp(
                            (cand.center.x - fv.width() * 0.5) / s * 0.22, -75.0, 75.0);
                        steer_dx = (std::abs(steer_dx) > 1.0)
                                       ? std::clamp(0.55 * steer_dx + 0.45 * cand_dx, -120.0, 120.0)
                                       : cand_dx;
                        if (now - last_sal_log_t >= 4.0) {
                            last_sal_log_t = now;
                            detail::emit_info(ctx, "发现高置信沙滩目标 (" + std::to_string(cand.center.x) + "," +
                                                       std::to_string(cand.center.y) + ")，显著度=" +
                                                       std::to_string(static_cast<int>(std::lround(cand.saliency))) +
                                                       "，温和偏航趋近");
                        }
                        break;
                    }
                }
                if (std::abs(steer_dx) >= 8.0) {
                    (void)stick.drag_camera(steer_dx, 0.0, 3, 0.014, true);
                    if (nav.active()) nav_pending_cam_dx += steer_dx;
                }
            } else {
                ++lost_streak;
                if (nav.active() && !did_nav_recovery && lost_streak >= 6 && now >= nav_recovery_cooldown_until) {
                    did_nav_recovery = true;
                    flush_pending_yaw();
                    bool arrived = false;
                    if (nav::try_nav_shore_recovery(ctx, stick, nav, cap.value, nav_prev_frame, "coastal_pickup",
                                                    stall_ticks >= 5, /*target_missing=*/true,
                                                    /*out_of_zone_only=*/false, nav_recovery_stalls, arrived)) {
                        if (arrived) {
                            lost_streak = 0;
                            stall_ticks = 0;
                        }
                        prev_frame = {};
                        nav_was_moving = false;
                        nav_was_pulse = false;
                        nav_last_t = ctx.clock->now_s();
                        continue;
                    }
                    nav_recovery_cooldown_until = now + 1.0;
                }
                if (lost_streak >= 14) {
                    if (one_way) break;
                    flush_pending_yaw();
                    (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.75);
                    nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.75);
                    const double turn_dx = (side == OceanSide::Left) ? -220.0 : 220.0;
                    (void)stick.drag_camera(turn_dx, 0.0, 4, 0.015, false);
                    nav::record_cam_drag_yaw(nav, turn_dx);
                    side = (side == OceanSide::Left) ? OceanSide::Right : OceanSide::Left;
                    ++res.turnarounds;
                    lost_streak = 0;
                    nav_recovery_stalls = 0;
                    nav_recovery_cooldown_until = -1e9;
                    nav_did_discrete_step = true;
                } else {
                    if (nav.active()) nav.publish_state("coastal_pickup", std::nullopt, {}, false);
                    if (stick.walk_forward(0.9)) {
                        commanded_walk = true;
                        walk_angle = -VirtualJoystick::kPi * 0.5;
                        walk_mag = 0.9;
                    }
                }
            }

            // 6. 卡死检测（有地图缓存时优先 A* 回岸与限频纠偏，路径为空再退回旧脱困）。
            if (!prev_frame.empty() && (now - last_motion_t) >= 0.40) {
                if (coastal_scene_motion(prev_frame.view(), fv, side) < 1.8) {
                    if (++stall_ticks >= 5) {
                        if (nav.active()) {
                            flush_pending_yaw();
                            if (!stick.is_multitouch() && commanded_walk) {
                                nav::record_kinematic_step(nav, walk_angle, walk_mag, kAccessibilityPushDtS);
                            }
                        }
                        commanded_walk = false;
                        if (nav.active() && !did_nav_recovery) {
                            did_nav_recovery = true;
                            bool arrived = false;
                            if (nav::try_nav_shore_recovery(
                                    ctx, stick, nav, cap.value, nav_prev_frame, "coastal_pickup",
                                    /*stalled=*/true, lost_streak >= 6,
                                    /*out_of_zone_only=*/false, nav_recovery_stalls, arrived)) {
                                if (arrived) lost_streak = 0;
                                stall_ticks = 0;
                                prev_frame = {};
                                last_motion_t = now;
                                nav_was_moving = false;
                                nav_was_pulse = false;
                                nav_last_t = ctx.clock->now_s();
                                continue;
                            }
                        }
                        const double inland_angle = (side == OceanSide::Left) ? 0.0 : VirtualJoystick::kPi;
                        (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, 0.55);
                        nav::record_kinematic_step(nav, VirtualJoystick::kPi * 0.5, 1.0, 0.55);
                        (void)stick.step_move(inland_angle, 1.0, 1.1);
                        nav::record_kinematic_step(nav, inland_angle, 1.0, 1.1);
                        stall_ticks = 0;
                        nav_recovery_stalls = 0;
                        nav_did_discrete_step = true;
                    }
                } else {
                    stall_ticks = 0;
                }
                prev_frame = cap.value.clone();
                last_motion_t = now;
            } else if (prev_frame.empty()) {
                prev_frame = cap.value.clone();
                last_motion_t = now;
            }

            if (nav.active()) {
                const bool moving_now = stick.is_multitouch() ? stick.is_moving() : commanded_walk;
                if (nav_did_discrete_step || !moving_now) {
                    reset_nav_track();
                } else {
                    nav_was_moving = true;
                    nav_was_pulse = !stick.is_multitouch();
                    nav_move_angle = stick.is_multitouch() ? stick.current_angle_rad() : walk_angle;
                    nav_move_mag = stick.is_multitouch() ? stick.current_magnitude() : walk_mag;
                    nav_prev_frame = std::move(cap.value);
                    nav_last_t = ctx.clock->now_s();
                }
            }

            ctx.clock->sleep_s(0.12);
        }

        flush_pending_motion();
        stick.release_move();
        if (ctx.should_stop()) cycle_interrupted = true;
        if (!cycle_interrupted) {
            ++res.cycles_completed;
            detail::emit_ok(ctx, "完成第 " + std::to_string(res.cycles_completed) +
                                     (target_cycles > 0 ? ("/" + std::to_string(target_cycles)) : "") +
                                     " 轮赶海｜拾取 " + std::to_string(res.items_picked) +
                                     " / 钳子 " + std::to_string(res.tongs_caught) +
                                     " / 拦雪球 " + std::to_string(res.snowballs_blocked) +
                                     " / 避NPC " + std::to_string(res.pier_npc_avoided) +
                                     " / 避水 " + std::to_string(res.water_evades));
        }
        if (!res.ok || paused_by_thermal || ctx.should_stop() || one_way) break;
        if (target_cycles > 0 && res.cycles_completed >= target_cycles) break;

        // 轮间等待（分段睡眠快速响应急停与温控）。
        const double wait_s = cfg.interval_minutes * 60.0;
        if (wait_s > 1.0) {
            detail::emit_info(ctx, "等待下一轮刷新（" + std::to_string(static_cast<int>(std::lround(wait_s))) + "s）……");
        }
        const double wait_end = ctx.clock->now_s() + wait_s;
        while (ctx.clock->now_s() < wait_end && !ctx.should_stop()) {
            if (detail::poll_thermal_and_check_pause(ctx)) { paused_by_thermal = true; break; }
            ctx.clock->sleep_s(std::min(1.0, wait_end - ctx.clock->now_s()));
        }
    }

    stick.release_all();
    const std::string stats = "轮次 " + std::to_string(res.cycles_completed) +
                              "，拾取 " + std::to_string(res.items_picked) +
                              "，钳子 " + std::to_string(res.tongs_caught) +
                              "，拦雪球 " + std::to_string(res.snowballs_blocked) +
                              "，避NPC " + std::to_string(res.pier_npc_avoided) +
                              "，避水 " + std::to_string(res.water_evades) +
                              "，掉头 " + std::to_string(res.turnarounds);
    if (!res.ok) {
        res.message += "｜" + stats;
    } else if (ctx.should_stop()) {
        res.ok = false;
        res.message = "海岸赶海已手动停止：" + stats;
    } else if (paused_by_thermal) {
        res.ok = false;
        res.message = "海岸赶海温控暂停：" + stats;
    } else {
        res.message = "海岸赶海完成：" + stats;
    }
    return res;
}

// ---- PetitAutoNavigate（移动端 M 图友邻追踪 + 海边寻路统一入口 + PR #33 信标微调） ----

AutoNavigateConfig AutoNavigateConfig::from_json(std::string_view json_text) {
    AutoNavigateConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("target_type"); v && v->is_string()) {
        const std::string t = to_lower_ascii(trim_ascii_ws(v->as_string()));
        cfg.target_type = (t == "coast") ? "coast" : "npc";
    }
    if (const auto* v = obj.find("target_name"); v && v->is_string()) {
        cfg.target_name = trim_ascii_ws(v->as_string());
    }
    if (const auto* v = obj.find("timeout_s"); v && v->is_number()) {
        cfg.timeout_s = std::clamp(v->as_double(120.0), 15.0, 600.0);
    }
    if (const auto* v = obj.find("allow_sprint"); v && v->is_bool()) cfg.allow_sprint = v->as_bool();
    if (const auto* v = obj.find("allow_jump"); v && v->is_bool()) cfg.allow_jump = v->as_bool();
    if (const auto* v = obj.find("use_cached_map"); v && v->is_bool()) cfg.use_cached_map = v->as_bool();
    if (const auto* v = obj.find("island_id"); v && v->is_string()) cfg.island_id = v->as_string();
    if (const auto* v = obj.find("auto_open_map_track"); v && v->is_bool()) {
        cfg.auto_open_map_track = v->as_bool();
    }
    return cfg;
}

bool start_mobile_map_tracking(TaskContext& ctx, std::string_view target_name) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || ctx.should_stop()) return false;
    const std::string trimmed = trim_ascii_ws(target_name);
    if (trimmed.empty()) return false;

    const Rect tabs_roi = detail::map_720(*ctx.mapper, 50.0, 465.0, 440.0, 95.0);
    auto init_cap = ctx.frames->capture();
    if (!init_cap.ok()) return false;
    const ImageView init_fv = init_cap.value.view();
    // 已打开对话气泡时拒绝开 M 图（先排除大地图底部奶白页签条被误判为对话气泡）。
    if (DialogueDetector::has_cream_bubble_body(init_fv, *ctx.mapper)) {
        const bool looks_like_map = detail::find_ocr_roi(ctx, init_fv, tabs_roi, {"友邻", "设施", "房屋"}).has_value();
        if (ctx.should_stop()) return false;
        if (!looks_like_map) return false;
    }
    if (is_already_tracking_on_hud(ctx, init_fv, trimmed)) return true;
    if (ctx.should_stop()) return false;

    if (!nav::open_mobile_map(ctx)) {
        detail::emit_warn(ctx, "未能打开移动端大地图，跳过自动追踪");
        return false;
    }

    // RAII 关闭地图浮层守卫：始终点击右上角关闭钮，严禁发送 Android keyevent 4。
    struct MobileMapCloseGuard {
        TaskContext* ctx_ptr = nullptr;
        ~MobileMapCloseGuard() noexcept {
            if (ctx_ptr != nullptr) {
                try {
                    (void)nav::close_mobile_map(*ctx_ptr);
                } catch (...) {
                }
            }
        }
        void dismiss() noexcept { ctx_ptr = nullptr; }
    } map_guard{&ctx};

    if (ctx.should_stop()) return false;

    // 1. 点击底部「友邻」页签（优先 OCR，兜底移动端已校准坐标 (152, 497)）。
    const Point resident_tab_fb = detail::map_pt_720(*ctx.mapper, 152.0, 497.0);
    std::optional<OcrHit> tab_hit;
    if (auto tc = ctx.frames->capture(); tc.ok()) {
        tab_hit = detail::find_ocr_roi(ctx, tc.value.view(), tabs_roi, {"友邻"});
        if (ctx.should_stop()) return false;
    }
    detail::click_hit_or(ctx, tab_hit, resident_tab_fb);
    nav::sleep_interruptible(ctx, 0.45);
    if (ctx.should_stop()) return false;

    // 2. 扫描移动端底部 9 个友邻头像槽（y≈602，x=148..1044 步进 112px，与艾莎莎尼 (594,602) 对齐）。
    auto strip_cap = ctx.frames->capture();
    if (!strip_cap.ok()) return false;
    const ImageView strip_fv = strip_cap.value.view();

    constexpr double kMobilePortraitY = 602.0;
    constexpr std::array<double, 9> kMobilePortraitXs = {
        148.0, 260.0, 372.0, 484.0, 596.0, 708.0, 820.0, 932.0, 1044.0,
    };
    const Rect selected_name_roi = detail::map_720(*ctx.mapper, 960.0, 260.0, 310.0, 240.0);
    const Rect track_btn_roi = detail::map_720(*ctx.mapper, 960.0, 475.0, 310.0, 115.0);

    bool selected = false;
    Image matched_frame;
    for (double sx : kMobilePortraitXs) {
        if (ctx.should_stop()) return false;
        if (!slot_has_portrait(strip_fv, *ctx.mapper, sx, kMobilePortraitY)) continue;

        const Point slot_pt = detail::map_pt_720(*ctx.mapper, sx, kMobilePortraitY);
        (void)ctx.touch->click(slot_pt.x, slot_pt.y);
        nav::sleep_interruptible(ctx, 0.45);
        if (ctx.should_stop()) return false;

        auto sel_cap = ctx.frames->capture();
        if (!sel_cap.ok()) continue;
        const auto name_hits = detail::ocr_roi(ctx, sel_cap.value.view(), selected_name_roi);
        if (ctx.should_stop()) return false;

        std::string combined;
        bool matched = false;
        for (const auto& h : name_hits) {
            if (matches_resident_name_fuzzy(h.text, trimmed)) {
                matched = true;
                break;
            }
            combined += trim_ascii_ws(h.text);
        }
        if (!matched && matches_resident_name_fuzzy(combined, trimmed)) {
            matched = true;
        }
        if (matched) {
            selected = true;
            matched_frame = std::move(sel_cap.value);
            break;
        }
    }

    if (!selected) {
        // 严格隐私：日志不回显原始 target_name。
        detail::emit_warn(ctx, "未在地图友邻栏中找到指定目标");
        return false;
    }

    // 3. 命中后点击右侧追踪按钮（若已显示「取消寻找/取消追踪」则绝不误点取消）。
    const ImageView btn_fv = matched_frame.view();
    const auto btn_hits = detail::ocr_roi(ctx, btn_fv, track_btn_roi);
    if (ctx.should_stop()) return false;
    if (!detail::find_ocr_any(btn_hits, {"取消寻找", "取消追踪", "取消"}).has_value()) {
        const auto track_hit = detail::find_ocr_any(
            btn_hits, {"寻找友邻", "追踪", "前往", "定位", "寻找"});
        detail::click_hit_or(ctx, track_hit, track_btn_roi.center());
        nav::sleep_interruptible(ctx, 0.65);
    }

    // 若点击追踪后游戏已自动收起地图回到主世界 HUD，解除 RAII 重复关闭点击。
    if (!ctx.should_stop()) {
        if (auto after_cap = ctx.frames->capture(); after_cap.ok()) {
            const ImageView afv = after_cap.value.view();
            const bool hud_back = (ctx.hud_probe && ctx.hud_probe->is_idle_hud(afv, *ctx.mapper)) ||
                                  is_already_tracking_on_hud(ctx, afv, trimmed);
            if (hud_back) {
                map_guard.dismiss();
            }
        }
    }
    return !ctx.should_stop();
}

AutoNavigateResult run_auto_navigate(TaskContext& ctx, const AutoNavigateConfig& cfg) {
    AutoNavigateResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    const std::string trimmed_target = trim_ascii_ws(cfg.target_name);
    const std::string lower_target = to_lower_ascii(trimmed_target);
    const bool is_coast_target =
        (cfg.target_type == "coast" || trimmed_target == "海边" || lower_target == "coast");

    nav::NavSessionOptions nav_opt{};
    nav_opt.use_cached_map = cfg.use_cached_map;
    nav_opt.island_id = cfg.island_id;

    if (is_coast_target) {
        detail::emit_info(ctx, "开始自动寻路前往海边……");
        const nav::CoastNavResult cres = nav::navigate_to_coast_unified(
            ctx, nav_opt, cfg.timeout_s, /*allow_uncached_map_fallback=*/true);
        res.ok = cres.ok;
        res.arrived = cres.arrived;
        res.elapsed_s = cres.elapsed_s;
        res.message = cres.message.empty()
                          ? (cres.arrived ? "已到达海边" : "未能到达海边")
                          : cres.message;
        return res;
    }

    nav::NavSession nav;
    (void)nav.try_attach(ctx, "auto_navigate", nav_opt);
    nav::NavIdleGuard nav_idle_guard{&nav};

    if (!trimmed_target.empty() && cfg.auto_open_map_track && !ctx.should_stop()) {
        if (auto probe_cap = ctx.frames->capture(); probe_cap.ok()) {
            const ImageView pfv = probe_cap.value.view();
            const ArrivalCheck arr = check_arrival_state(ctx, pfv, trimmed_target);
            if (arr == ArrivalCheck::Arrived) {
                res.arrived = true;
                res.message = "已在目标附近";
                return res;
            }
            if (arr == ArrivalCheck::WrongDialogue) {
                res.arrived = false;
                res.message = "当前已打开非目标友邻对话，中止寻路";
                return res;
            }
            const bool beacon_visible =
                (ctx.vision && ctx.vision->beacon.has_template() &&
                 ctx.vision->beacon.detect(pfv, *ctx.mapper).has_value());
            if (!beacon_visible && !is_already_tracking_on_hud(ctx, pfv, trimmed_target) && !ctx.should_stop()) {
                (void)start_mobile_map_tracking(ctx, trimmed_target);
            }
        }
    }

    return run_auto_navigate_with_nav(ctx, cfg, nav.active() ? &nav : nullptr);
}

AutoNavigateResult run_auto_navigate_with_nav(TaskContext& ctx,
                                              const AutoNavigateConfig& cfg,
                                              nav::NavSession* nav_session) {
    AutoNavigateResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    const bool has_nav = (nav_session != nullptr && nav_session->active());
    VirtualJoystick stick(*ctx.touch, *ctx.mapper, *ctx.clock);
    const double started = ctx.clock->now_s();
    const double deadline = started + std::max(1.0, cfg.timeout_s);
    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect safe = ctx.mapper->safe_rect();
    const double center_x = static_cast<double>(safe.x) + static_cast<double>(safe.w) * 0.5;
    bool paused_by_thermal = false;
    // 严格隐私：日志不回显原始 target_name（可能包含玩家/好友昵称或自定义名）。
    detail::emit_info(ctx, std::string("开始信标寻路：目标=") +
                               (cfg.target_name.empty() ? "当前追踪信标" : "已指定目标") +
                               "，超时=" + std::to_string(static_cast<int>(std::lround(cfg.timeout_s))) + "s");
    if (has_nav) nav_session->publish_state("navigate_beacon", std::nullopt, {}, false);

    double pitch_sign = 1.0;
    int pitch_wrong_streak = 0;
    std::optional<double> prev_beacon_y;
    double last_pitch_dy = 0.0;
    double last_steer_dx = 0.0;
    double last_err_x = 0.0;
    double last_seen_t = -1e9;
    int scan_steps = 0;
    bool sprinting = false;
    double walk_started_t = -1e9;
    double suppress_sprint_until = -1e9;
    double last_sprint_cancel_t = -1e9;
    bool near_range_approach = false;
    bool close_settle_done = false;
    bool nudged_after_loss = false;
    double last_jump_t = -1e9;
    double last_motion_t = started;
    int stall_ticks = 0;
    int flank_dir = 1; // +1 右, -1 左
    int flank_same_dir_fails = 0;
    Image prev_frame;
    Image nav_prev_frame;
    double nav_last_t = started;
    bool nav_was_moving = false;
    bool nav_was_pulse = false;
    bool nav_was_sprinting = false;
    double nav_move_angle = -VirtualJoystick::kPi * 0.5;
    double nav_move_mag = 0.0;
    double nav_pending_cam_dx = 0.0;
    double last_vo_stall_reprobe_t = -1e9;

    auto flush_pending_yaw = [&]() {
        if (has_nav && nav_pending_cam_dx != 0.0) {
            nav::record_cam_drag_yaw(*nav_session, nav_pending_cam_dx);
            nav_pending_cam_dx = 0.0;
        }
    };

    auto reset_nav_track = [&]() {
        flush_pending_yaw();
        nav_prev_frame = {};
        nav_was_moving = false;
        nav_was_pulse = false;
        nav_was_sprinting = false;
        nav_last_t = ctx.clock->now_s();
    };

    auto flush_pending_motion = [&]() {
        if (!has_nav) return;
        if (nav_was_moving) {
            const double dt_s = nav_was_pulse
                                    ? kAccessibilityPushDtS
                                    : std::clamp(ctx.clock->now_s() - nav_last_t, 0.0, 2.0);
            if (dt_s > 0.0) {
                const Image empty;
                nav::MotionCommand cmd{};
                cmd.dt_s = dt_s;
                cmd.moving = true;
                cmd.sprinting = nav_was_sprinting;
                cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                cmd.move_magnitude = nav_move_mag;
                cmd.camera_dx_px = nav_pending_cam_dx;
                nav_pending_cam_dx = 0.0;
                (void)nav_session->record_motion(empty, empty, cmd);
            }
            nav_was_moving = false;
            nav_was_pulse = false;
            nav_was_sprinting = false;
        }
        flush_pending_yaw();
        nav_prev_frame = {};
    };

    auto cancel_sprint_if_active = [&](double now_s) -> bool {
        if (sprinting && (now_s - last_sprint_cancel_t) >= 0.45) {
            (void)stick.tap_slot("sprint_button", 0.04, true);
            sprinting = false;
            last_sprint_cancel_t = now_s;
            return true;
        }
        return false;
    };

    while (ctx.clock->now_s() < deadline && !ctx.should_stop()) {
        if (detail::poll_thermal_and_check_pause(ctx)) { paused_by_thermal = true; break; }
        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();
        bool nav_did_discrete_step = false;
        bool commanded_walk = false;
        double walk_angle = -VirtualJoystick::kPi * 0.5;
        double walk_mag = 0.0;
        if (has_nav) {
            if (nav_was_moving) {
                const double dt_s = nav_was_pulse
                                        ? kAccessibilityPushDtS
                                        : std::clamp(now - nav_last_t, 0.0, 2.0);
                if (dt_s > 0.0) {
                    nav::MotionCommand cmd{};
                    cmd.dt_s = dt_s;
                    cmd.moving = true;
                    cmd.sprinting = nav_was_sprinting;
                    cmd.move_rel_deg = nav::stick_angle_to_rel_deg(nav_move_angle);
                    cmd.move_magnitude = nav_move_mag;
                    cmd.camera_dx_px = nav_pending_cam_dx;
                    nav_pending_cam_dx = 0.0;
                    (void)nav_session->record_motion(nav_prev_frame, cap.value, cmd);
                } else {
                    flush_pending_yaw();
                    nav_session->poll_overrides();
                }
                nav_was_moving = false;
                nav_was_pulse = false;
                nav_was_sprinting = false;
            } else {
                flush_pending_yaw();
                nav_session->poll_overrides();
            }
            nav_prev_frame = {};
            nav_session->publish_state("navigate_beacon", std::nullopt, {}, false);
            nav_last_t = now;
        }

        // 1. 到达检测（交互胶囊目标名含双向别名 / 对话气泡名牌兼容校验）；移动或近距刹停后 0.16s 复核防过冲。
        const ArrivalCheck arr = check_arrival_state(ctx, fv, cfg.target_name);
        if (ctx.should_stop()) break;
        if (arr == ArrivalCheck::WrongDialogue) {
            stick.release_move();
            res.arrived = false;
            res.elapsed_s = now - started;
            res.message = "当前已打开非目标友邻对话，中止寻路";
            break;
        }
        if (arr == ArrivalCheck::Arrived) {
            if (stick.is_moving() || near_range_approach) {
                stick.release_move();
                sprinting = false;
                ctx.clock->sleep_s(0.16);
                if (ctx.should_stop()) break;
                auto settle_cap = ctx.frames->capture();
                if (settle_cap.ok()) {
                    const ArrivalCheck recheck = check_arrival_state(ctx, settle_cap.value.view(), cfg.target_name);
                    if (recheck == ArrivalCheck::Arrived) {
                        res.arrived = true;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "已到达目标信标附近";
                        break;
                    }
                    if (recheck == ArrivalCheck::WrongDialogue) {
                        res.arrived = false;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "当前已打开非目标友邻对话，中止寻路";
                        break;
                    }
                    // 刹车惯性带离交互区：进入 4.5s 抑冲窗口并继续慢靠。
                    suppress_sprint_until = ctx.clock->now_s() + 4.5;
                    near_range_approach = false;
                    prev_frame = {};
                    reset_nav_track();
                    continue;
                }
            }
            res.arrived = true;
            res.elapsed_s = now - started;
            res.message = "已到达目标信标附近";
            break;
        }

        // 2. 黄色跳跃提示（冷却 0.55s）。
        if (cfg.allow_jump && (now - last_jump_t) >= 0.55 && JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
            (void)stick.tap_slot("jump_button", 0.04);
            ++res.jumps;
            last_jump_t = now;
        }

        // 3. 信标靶心检测。
        const auto beacon = (ctx.vision && ctx.vision->beacon.has_template())
                                ? ctx.vision->beacon.detect(fv, *ctx.mapper)
                                : std::nullopt;
        if (!beacon.has_value()) {
            const auto oc = segment_open_ocean(fv);
            const auto ca = analyze_coastline(oc.mask_small.view(), OceanSide::None, 165.0);
            // 极近距信标淡出：0.8m (~0.35s) 慢步前挪 (mag=0.55) + 0.16s 刹停复检。
            if (!nudged_after_loss && last_seen_t > -1e8 && (now - last_seen_t) <= 2.0 &&
                std::abs(last_err_x) <= 140.0 && ca.ahead_water_ratio < 0.08) {
                nudged_after_loss = true;
                suppress_sprint_until = now + 4.5;
                stick.release_move();
                (void)cancel_sprint_if_active(now);
                sprinting = false;
                for (int seg = 0; seg < 2 && !ctx.should_stop(); ++seg) {
                    (void)stick.step_move(-VirtualJoystick::kPi * 0.5, 0.55, 0.175, /*release_after=*/(seg == 1));
                    if (has_nav) {
                        nav::record_kinematic_step(*nav_session, -VirtualJoystick::kPi * 0.5, 0.55, 0.175);
                    }
                    if (seg == 0) {
                        if (auto mid_cap = ctx.frames->capture(); mid_cap.ok()) {
                            const ArrivalCheck mid_arr = check_arrival_state(ctx, mid_cap.value.view(), cfg.target_name);
                            if (mid_arr != ArrivalCheck::None) break;
                        }
                    }
                }
                stick.release_move();
                if (has_nav) reset_nav_track();
                ctx.clock->sleep_s(0.16);
                if (ctx.should_stop()) break;
                if (auto settle_cap = ctx.frames->capture(); settle_cap.ok()) {
                    const ArrivalCheck recheck = check_arrival_state(ctx, settle_cap.value.view(), cfg.target_name);
                    if (recheck == ArrivalCheck::Arrived) {
                        res.arrived = true;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "极近距缓步抵近目标";
                        break;
                    }
                    if (recheck == ArrivalCheck::WrongDialogue) {
                        res.arrived = false;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "当前已打开非目标友邻对话，中止寻路";
                        break;
                    }
                }
                prev_frame = {};
                continue;
            }
            stick.release_move();
            sprinting = false;
            walk_started_t = -1e9;
            double pdy = 0.0;
            const int mod = scan_steps % 6;
            if (mod == 1 || mod == 2) pdy = -90.0 * pitch_sign;
            else if (mod == 4 || mod == 5) pdy = 90.0 * pitch_sign;
            (void)stick.drag_camera(280.0, pdy, 4, 0.015, false);
            ++scan_steps;
            if (has_nav) {
                nav::record_cam_drag_yaw(*nav_session, 280.0);
                (void)nav_session->maybe_reprobe(ctx, /*stalled=*/false, /*target_missing=*/true);
                if (ctx.should_stop()) break;
                reset_nav_track();
            }
            if (scan_steps > 12) {
                const Rect banner_roi = detail::map_720(*ctx.mapper, 15, 130, 260, 120);
                if (!detail::find_ocr_roi(ctx, fv, banner_roi, {"正在寻找"}).has_value()) {
                    const ArrivalCheck banner_arr = check_arrival_state(ctx, fv, cfg.target_name);
                    if (banner_arr == ArrivalCheck::Arrived) {
                        res.arrived = true;
                        res.message = "追踪横幅消失且已接近目标";
                        break;
                    }
                    if (banner_arr == ArrivalCheck::WrongDialogue) {
                        res.arrived = false;
                        res.message = "当前已打开非目标友邻对话，中止寻路";
                        break;
                    }
                }
            }
            ctx.clock->sleep_s(0.10);
            continue;
        }

        ++res.beacon_hits;
        scan_steps = 0;
        last_seen_t = now;
        nudged_after_loss = false;
        const double by = (beacon->center.y - safe.y) / s;
        const double err_x = (beacon->center.x - center_x) / s;
        last_err_x = err_x;
        if (by < 260.0) {
            near_range_approach = false;
            close_settle_done = false;
        }

        // 4. 俯仰极性自适应：连错 2 次自动反转 pitch_sign。
        if (prev_beacon_y.has_value() && std::abs(last_pitch_dy) >= 25.0) {
            const double actual_dy = by - *prev_beacon_y;
            if (std::abs(actual_dy) >= 8.0 && (actual_dy * last_pitch_dy > 0.0)) {
                if (++pitch_wrong_streak >= 2) {
                    pitch_sign = -pitch_sign;
                    pitch_wrong_streak = 0;
                    ++res.pitch_inversions;
                    ctx.emit_log("自动反转视角俯仰极性 pitch_sign");
                }
            } else if (std::abs(actual_dy) >= 8.0) {
                pitch_wrong_streak = 0;
            }
        }
        prev_beacon_y = by;

        double pitch_dy = 0.0;
        const double sky_mid = sky_ratio_in_band(fv, 0.25, 0.55);
        const double sky_top = sky_ratio_in_band(fv, 0.05, 0.28);
        if (sky_mid >= 0.48) {
            pitch_dy = std::clamp((sky_mid - 0.30) * 140.0, 32.0, 85.0) * pitch_sign;
        } else if (by < 175.0 && sky_top < 0.40) {
            pitch_dy = -std::clamp((235.0 - by) * 0.45, 20.0, 75.0) * pitch_sign;
        } else if (by > 310.0 && by <= 555.0 && sky_top >= 0.35) {
            pitch_dy = std::clamp((by - 235.0) * 0.40, 20.0, 75.0) * pitch_sign;
        }
        last_pitch_dy = pitch_dy;

        // 5. 水平转向与起步门限（含近距抑冲取消冲刺与 0.16s 刹停复检）。
        const bool behind = (by > 555.0);
        const bool walking = stick.is_moving();
        const double limit_err = walking ? 240.0 : 95.0;
        if (behind || std::abs(err_x) > limit_err) {
            stick.release_move();
            commanded_walk = false;
            sprinting = false;
            walk_started_t = -1e9;
            double dx = behind ? std::copysign(300.0, err_x == 0.0 ? 1.0 : err_x)
                               : std::clamp(err_x * 0.48, -360.0, 360.0);
            const double min_step = (std::abs(err_x) > 150.0) ? 120.0 : 75.0;
            if (std::abs(dx) < min_step) dx = std::copysign(min_step, dx == 0.0 ? 1.0 : dx);
            (void)stick.drag_camera(dx, behind ? 75.0 * pitch_sign : pitch_dy, 4, 0.014, false);
            if (has_nav) nav_pending_cam_dx += dx;
            last_steer_dx = dx;
        } else {
            if (by >= 320.0) {
                suppress_sprint_until = now + 4.5;
                near_range_approach = true;
            }
            const bool sprint_cancelled = (now < suppress_sprint_until) && cancel_sprint_if_active(now);
            // 进入近距区 (by>=320) 首次刹停 0.16s 复核交互提示，防止疾跑惯性掠过友邻。
            if (by >= 320.0 && !close_settle_done && (walking || sprint_cancelled)) {
                close_settle_done = true;
                stick.release_move();
                commanded_walk = false;
                if (has_nav) reset_nav_track();
                ctx.clock->sleep_s(0.16);
                if (ctx.should_stop()) break;
                if (auto settle_cap = ctx.frames->capture(); settle_cap.ok()) {
                    const ArrivalCheck recheck = check_arrival_state(ctx, settle_cap.value.view(), cfg.target_name);
                    if (recheck == ArrivalCheck::Arrived) {
                        res.arrived = true;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "近距刹停复核已到达目标附近";
                        break;
                    }
                    if (recheck == ArrivalCheck::WrongDialogue) {
                        res.arrived = false;
                        res.elapsed_s = ctx.clock->now_s() - started;
                        res.message = "当前已打开非目标友邻对话，中止寻路";
                        break;
                    }
                }
                prev_frame = {};
                continue;
            }

            if (!walking) walk_started_t = now;
            if (stick.walk_forward(1.0)) {
                commanded_walk = true;
                walk_angle = -VirtualJoystick::kPi * 0.5;
                walk_mag = 1.0;
            }
            double dx = 0.0;
            if (std::abs(err_x) > 34.0) {
                const bool overshoot = (err_x * last_steer_dx < 0.0);
                dx = std::clamp(err_x * (overshoot ? 0.20 : 0.34), -190.0, 190.0);
                if (std::abs(dx) < 12.0) dx = 0.0;
            }
            if (dx != 0.0 || std::abs(pitch_dy) >= 18.0) {
                (void)stick.drag_camera(dx, pitch_dy, 3, 0.012, true);
                if (dx != 0.0) {
                    if (has_nav) nav_pending_cam_dx += dx;
                    last_steer_dx = dx;
                }
            }
            if (cfg.allow_sprint && !sprinting && by < 275.0 &&
                (now - walk_started_t) >= 1.1 && now >= suppress_sprint_until) {
                (void)stick.tap_slot("sprint_button", 0.04, true);
                sprinting = true;
            }
        }

        // 6. 陆地帧差卡死检测（每 0.30s）+ 试跳 + 侧翼 90° 绕行。
        if (!prev_frame.empty() && (now - last_motion_t) >= 0.30) {
            const double mot = beacon_scene_motion(prev_frame.view(), fv);
            if (mot < 2.2) {
                ++stall_ticks;
                if (stall_ticks == 3 && cfg.allow_jump) {
                    (void)stick.tap_slot("jump_button", 0.04);
                    ++res.jumps;
                } else if (stall_ticks >= 5) {
                    if (has_nav) {
                        flush_pending_yaw();
                        if (!stick.is_multitouch() && commanded_walk) {
                            const Image empty;
                            nav::MotionCommand pcmd{};
                            pcmd.dt_s = kAccessibilityPushDtS;
                            pcmd.moving = true;
                            pcmd.sprinting = sprinting;
                            pcmd.move_rel_deg = nav::stick_angle_to_rel_deg(walk_angle);
                            pcmd.move_magnitude = walk_mag;
                            (void)nav_session->record_motion(empty, empty, pcmd);
                        }
                    }
                    commanded_walk = false;
                    stick.release_move();
                    const double back_s = sprinting ? 0.55 : 0.90;
                    sprinting = false;
                    (void)stick.step_move(VirtualJoystick::kPi * 0.5, 1.0, back_s);
                    const double strafe_ang = (flank_dir > 0) ? 0.0 : VirtualJoystick::kPi;
                    (void)stick.step_move(strafe_ang, 1.0, 1.45);
                    const double flank_yaw_dx = -flank_dir * 190.0;
                    (void)stick.drag_camera(flank_yaw_dx, 0.0, 4, 0.015, false);
                    if (has_nav) {
                        nav::record_kinematic_step(*nav_session, VirtualJoystick::kPi * 0.5, 1.0, back_s);
                        nav::record_kinematic_step(*nav_session, strafe_ang, 1.0, 1.45);
                        nav::record_cam_drag_yaw(*nav_session, flank_yaw_dx);
                        (void)nav_session->maybe_reprobe(ctx, /*stalled=*/true, /*target_missing=*/false);
                        nav_did_discrete_step = true;
                    }
                    ++res.flank_unsticks;
                    if (++flank_same_dir_fails >= 2) {
                        flank_dir = -flank_dir;
                        flank_same_dir_fails = 0;
                    }
                    stall_ticks = 0;
                }
            } else {
                stall_ticks = 0;
                if (mot > 4.5) flank_same_dir_fails = 0;
            }
            prev_frame = cap.value.clone();
            last_motion_t = now;
        } else if (prev_frame.empty()) {
            prev_frame = cap.value.clone();
            last_motion_t = now;
        }
        // 节流 VO 卡死纠偏尝试（2s 间隔），避免 maybe_reprobe 处于限频窗口时每拍中断行走且无法刷新 StallDetector。
        if (has_nav && !nav_did_discrete_step && nav_session->is_stalled() &&
            (now - last_vo_stall_reprobe_t) >= 2.0) {
            last_vo_stall_reprobe_t = now;
            flush_pending_yaw();
            if (!stick.is_multitouch() && commanded_walk) {
                const Image empty;
                nav::MotionCommand pcmd{};
                pcmd.dt_s = kAccessibilityPushDtS;
                pcmd.moving = true;
                pcmd.sprinting = sprinting;
                pcmd.move_rel_deg = nav::stick_angle_to_rel_deg(walk_angle);
                pcmd.move_magnitude = walk_mag;
                (void)nav_session->record_motion(empty, empty, pcmd);
            }
            commanded_walk = false;
            stick.release_move();
            sprinting = false;
            (void)nav_session->maybe_reprobe(ctx, /*stalled=*/true, /*target_missing=*/false);
            nav_did_discrete_step = true;
        }
        if (has_nav) {
            const bool moving_now = stick.is_multitouch() ? stick.is_moving() : commanded_walk;
            if (nav_did_discrete_step || !moving_now) {
                reset_nav_track();
            } else {
                nav_was_moving = true;
                nav_was_pulse = !stick.is_multitouch();
                nav_was_sprinting = sprinting;
                nav_move_angle = stick.is_multitouch() ? stick.current_angle_rad() : walk_angle;
                nav_move_mag = stick.is_multitouch() ? stick.current_magnitude() : walk_mag;
                nav_prev_frame = std::move(cap.value);
                nav_last_t = ctx.clock->now_s();
            }
        }
        ctx.clock->sleep_s(0.08);
    }

    flush_pending_motion();
    stick.release_all();
    res.elapsed_s = ctx.clock->now_s() - started;
    if (!res.arrived && res.message.empty()) {
        if (ctx.should_stop()) {
            res.ok = false;
            res.message = "信标寻路已手动停止";
        } else if (paused_by_thermal) {
            res.ok = false;
            res.message = "信标寻路已温控暂停";
        } else {
            res.message = "信标寻路超时未到达";
        }
    }
    return res;
}

} // namespace petit
