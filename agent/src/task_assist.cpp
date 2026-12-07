#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/virtual_joystick.hpp"

namespace petit {

namespace {

std::string sanitize_tag(std::string_view tag) {
    std::string out;
    for (char c : tag) {
        const unsigned char u = static_cast<unsigned char>(c);
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') ||
            c == '_' || c == '-') {
            out.push_back(c);
        }
    }
    return out.empty() ? std::string("manual") : out;
}

bool run_single_rhythm_session(TaskContext& ctx,
                               double replay_bias_s,
                               int& bars_replayed,
                               int& notes_played,
                               bool* out_capture_failed = nullptr) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || !ctx.vision) return false;
    auto& rd = ctx.vision->rhythm;
    RhythmBanner phase = RhythmBanner::None;
    double phase_t = ctx.clock->now_s();
    double last_banner_t = phase_t;
    bool entered = false;

    std::vector<RhythmSample> samples;
    std::vector<std::pair<double, Image>> pose_hist;
    std::vector<RhythmNote> pending_notes;
    std::size_t next_note_idx = 0;

    auto key_point = [&](RhythmPose pose) -> Point {
        if (pose == RhythmPose::A) return ctx.mapper->point("rhythm_key_a");
        if (pose == RhythmPose::W) return ctx.mapper->point("rhythm_key_w");
        return ctx.mapper->point("rhythm_key_d");
    };

    while (!ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        const double now = ctx.clock->now_s();

        // 演奏回放阶段：音符前 PLAY_CAPTURE_LOCKOUT_SEC(95ms) 禁阻塞截屏，最后 4ms 紧对齐。
        if (phase == RhythmBanner::Play && next_note_idx < pending_notes.size()) {
            const auto& nt = pending_notes[next_note_idx];
            const double fire_t = phase_t + nt.offset_s + replay_bias_s;
            const double dt = fire_t - now;
            if (dt <= RhythmDetector::kPlayCaptureLockoutS) {
                if (dt > 0.004) {
                    ctx.clock->sleep_s(dt - 0.004);
                }
                while (ctx.clock->now_s() < fire_t && !ctx.should_stop()) {
                    ctx.clock->sleep_s(0.001);
                }
                const Point pt = key_point(nt.key);
                (void)ctx.touch->down(0, pt.x, pt.y);
                ctx.clock->sleep_s(RhythmDetector::kKeyHoldS);
                (void)ctx.touch->up(0);
                ++notes_played;
                ++next_note_idx;
                continue;
            }
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) {
            if (out_capture_failed) *out_capture_failed = true;
            return false;
        }
        const ImageView fv = cap.value.view();
        const double t = ctx.clock->now_s();

        const RhythmBanner b = entered ? RhythmDetector::detect_banner_fast(fv, *ctx.mapper)
                                       : rd.detect_banner_confirmed(fv, *ctx.mapper);
        if (b != RhythmBanner::None) {
            last_banner_t = t;
            if (!entered) {
                entered = true;
                phase = b;
                phase_t = t;
                samples.clear();
                pose_hist.clear();
            } else if (b != phase && (t - phase_t) >= RhythmDetector::kMinBarSwitchS) {
                if (phase == RhythmBanner::Listen && b == RhythmBanner::Play) {
                    pending_notes = RhythmDetector::parse_listen_notes(samples, phase_t, t);
                    next_note_idx = 0;
                    if (!pending_notes.empty()) ++bars_replayed;
                } else if (b == RhythmBanner::Listen) {
                    samples.clear();
                    pose_hist.clear();
                    pending_notes.clear();
                    next_note_idx = 0;
                }
                phase = b;
                phase_t = t;
            }
        } else if (!entered || (t - last_banner_t) >= RhythmDetector::kNoBannerExitS) {
            break;
        }

        if (phase == RhythmBanner::Listen && rd.has_host_templates()) {
            const Rect host_roi = ctx.mapper->roi("rhythm_host");
            const Image hgray = to_gray8(fv.subview(host_roi));
            const double motion = RhythmDetector::compute_pose_motion(hgray.view(), pose_hist, t);
            pose_hist.emplace_back(t, hgray.clone());
            while (pose_hist.size() > 10 && (t - pose_hist.front().first) > 0.14) {
                pose_hist.erase(pose_hist.begin());
            }
            const auto pr = rd.match_host_pose(fv, *ctx.mapper);
            samples.push_back({t, pr.pose, pr.score, pr.margin(), motion});
        }

        ctx.clock->sleep_s(0.015);
    }
    return entered;
}

} // namespace

// ---- PetitExplorationAssist（#17 11 级优先级 + 保护期/冷却调度） ----

ExplorationAssistConfig ExplorationAssistConfig::from_json(std::string_view json_text) {
    ExplorationAssistConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& o = parsed.value;
    auto gb = [&](const char* k, bool& dst) {
        if (const auto* v = o.find(k); v && v->is_bool()) dst = v->as_bool();
    };
    gb("enable_rhythm", cfg.enable_rhythm);
    gb("enable_dialogue", cfg.enable_dialogue);
    gb("enable_auto_eat", cfg.enable_auto_eat);
    gb("enable_auto_reel", cfg.enable_auto_reel);
    gb("enable_pickup", cfg.enable_pickup);
    gb("enable_auto_jump", cfg.enable_auto_jump);
    gb("enable_tongs", cfg.enable_tongs);
    gb("enable_bug_catch", cfg.enable_bug_catch);
    gb("enable_cooking", cfg.enable_cooking);
    gb("enable_footprints", cfg.enable_footprints);
    gb("enable_encyclopedia", cfg.enable_encyclopedia);
    gb("block_snowball", cfg.block_snowball);
    gb("pause_on_choice", cfg.pause_on_choice);
    if (const auto* v = o.find("pickup_whitelist"); v && v->is_string()) cfg.pickup_whitelist = v->as_string();
    if (const auto* v = o.find("pickup_blacklist"); v && v->is_string()) cfg.pickup_blacklist = v->as_string();
    if (const auto* v = o.find("max_minutes"); v && v->is_number()) {
        cfg.max_minutes = std::clamp(v->as_double(0.0), 0.0, 480.0);
    }
    return cfg;
}

ExplorationAssistResult run_exploration_assist(TaskContext& ctx, const ExplorationAssistConfig& cfg) {
    ExplorationAssistResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    PickupFilterConfig pfilter{};
    pfilter.block_snowball = cfg.block_snowball;
    pfilter.extra_whitelist = split_keyword_list(cfg.pickup_whitelist);
    pfilter.extra_blacklist = split_keyword_list(cfg.pickup_blacklist);

    const double start_t = ctx.clock->now_s();
    const double deadline = (cfg.max_minutes > 0.0) ? (start_t + cfg.max_minutes * 60.0) : 1e18;
    IlluminantCache illum(IlluminantCache::kDefaultRefreshIntervalS);

    double last_rhythm_t = -1e9;
    double last_dlg_t = -1e9;
    double dlg_exit_t = -1e9;
    bool dlg_was_active = false;
    double last_eat_t = -1e9;
    double eat_guard_until = -1e9;
    int eat_no_gain_streak = 0;
    double last_fish_t = -1e9;
    double last_pickup_t = -1e9;
    double last_jump_t = -1e9;
    double last_tongs_t = -1e9;
    double last_bug_t = -1e9;
    double last_cook_t = -1e9;
    double cook_armed_until = -1e9;
    double last_fp_t = -1e9;
    double last_enc_t = -1e9;
    Image fp_stalled_sig;
    Image enc_stalled_sig;

    double last_hb_t = start_t;
    double last_choice_log_t = -1e9;
    int ticks = 0;
    detail::emit_info(ctx, "开始探索辅助监听（" +
                               (cfg.max_minutes > 0.0
                                    ? ("上限 " + std::to_string(static_cast<int>(std::lround(cfg.max_minutes))) + " 分钟")
                                    : std::string("持续运行")) +
                               "，屏蔽雪球=" + std::string(cfg.block_snowball ? "开" : "关") + "）");
    while (ctx.clock->now_s() < deadline && !ctx.should_stop()) {
        if (cfg.max_ticks > 0 && ticks >= cfg.max_ticks) break;
        ++ticks;
        if (detail::poll_thermal_and_check_pause(ctx)) {
            res.ok = false;
            res.message = "温控暂停";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();
        if (now - last_hb_t >= 20.0) {
            last_hb_t = now;
            detail::emit_info(ctx, "探索辅助运行中（" + std::to_string(static_cast<int>(std::lround(now - start_t))) +
                                       "s）：拾取 " + std::to_string(res.pickups) +
                                       " / 拒收 " + std::to_string(res.pickups_rejected) +
                                       " / 跳跃 " + std::to_string(res.jumps) +
                                       " / 钳子 " + std::to_string(res.tongs_caught) +
                                       " / 捕虫 " + std::to_string(res.bugs_caught) +
                                       " / 收鱼 " + std::to_string(res.fish_caught) +
                                       " / 对话 " + std::to_string(res.dialogue_actions));
        }

        // 优先级 1：节拍演奏（最高优，命中即独占阻塞至本场结束，冷却 2.0s）。
        if (cfg.enable_rhythm && ctx.vision && (now - last_rhythm_t) >= 2.0) {
            if (ctx.vision->rhythm.detect_banner_confirmed(fv, *ctx.mapper) != RhythmBanner::None) {
                int bars = 0, notes = 0;
                if (run_single_rhythm_session(ctx, RhythmDetector::kDefaultReplayBiasS, bars, notes)) {
                    ++res.rhythm_songs;
                }
                last_rhythm_t = ctx.clock->now_s();
                continue;
            }
        }

        // 优先级 2：自动对话（激活时阻塞 3~11 项；退出后留 0.55s / 0.60s 保护期）。
        if (cfg.enable_dialogue && ctx.dialogue) {
            const auto dhit = ctx.dialogue->detect(fv, *ctx.mapper);
            const bool bubble_open = dhit.has_value() || DialogueDetector::has_cream_bubble_body(fv, *ctx.mapper);
            if (bubble_open) {
                dlg_was_active = true;
                if (dhit.has_value()) {
                    const double cd = (dhit->kind == DialogueKind::Typing) ? 0.30 : 0.48;
                    if ((now - last_dlg_t) >= cd) {
                        if (dhit->kind == DialogueKind::Choice) {
                            if (!cfg.pause_on_choice) {
                                const Point pt = dhit->box.center();
                                (void)ctx.touch->click(pt.x, pt.y);
                                ++res.dialogue_actions;
                                last_dlg_t = now;
                            } else if (now - last_choice_log_t >= 10.0) {
                                last_choice_log_t = now;
                                detail::emit_warn(ctx, "检测到对话选项胶囊，暂停自动推进等待玩家选择");
                            }
                        } else {
                            const Point pt = ctx.mapper->point("dialogue_continue");
                            (void)ctx.touch->click(pt.x, pt.y);
                            ++res.dialogue_actions;
                            last_dlg_t = now;
                        }
                    }
                }
                ctx.clock->sleep_s(0.10);
                continue;
            }
            if (dlg_was_active) {
                dlg_was_active = false;
                dlg_exit_t = now;
            }
        }

        const bool in_dlg_action_guard = (now - dlg_exit_t) < 0.55;
        const bool in_dlg_eat_guard = (now - dlg_exit_t) < 0.60;

        // 优先级 3：自动吃食（冷却 4.2s / 连续2次无提升 8.0s，进食保护 2.4s；#52 空闲预检防吞食）。
        auto lazy_eat_check = [&]() {
            if (!cfg.enable_auto_eat || !ctx.food || in_dlg_eat_guard) return;
            const double cd = (eat_no_gain_streak >= 2) ? 8.0 : 4.2;
            if ((now - last_eat_t) < cd) return;
            const auto fst = ctx.food->inspect(fv, *ctx.mapper);
            if (!fst.hunger_zero && !fst.low_stamina_toast) return;
            // 使用工具/抛竿或打开地图/来电/对话/菜单时直接跳过，既不盲点也不累加无提升计数。
            if (!is_pre_eat_hud_ready(ctx, fv, /*require_idle_hud=*/true)) return;
            bool pre_blocked = false;
            const auto er = run_safe_eat_guarded(ctx, AutoEatConfig{}, false, 1.2, 0.12, &pre_blocked);
            if (pre_blocked) return;
            last_eat_t = ctx.clock->now_s();
            if (er.outcome == EatOutcome::AteRestored) {
                ++res.eat_actions;
                eat_no_gain_streak = 0;
                eat_guard_until = last_eat_t + 2.40;
            } else if (er.attempts > 0) {
                ++eat_no_gain_streak;
                eat_guard_until = last_eat_t + 2.40;
            }
        };
        lazy_eat_check();
        const bool in_eat_guard = (ctx.clock->now_s() < eat_guard_until);
        const bool hud_idle = (ctx.hud_probe != nullptr) && ctx.hud_probe->is_idle_hud(fv, *ctx.mapper);

        // 优先级 4：钓鱼自动收线（冷却 0.80s，非进食保护）。
        if (cfg.enable_auto_reel && ctx.bite && !in_eat_guard && (now - last_fish_t) >= 0.80) {
            if (ctx.bite->detect(fv, *ctx.mapper).has_value()) {
                FixedFishingConfig fcfg{};
                const auto rr = run_reel_loop(ctx, fcfg, illum);
                if (rr.outcome == ReelOutcome::Caught || rr.outcome == ReelOutcome::NewCatch) {
                    ++res.fish_caught;
                }
                last_fish_t = ctx.clock->now_s();
                continue;
            }
        }

        // 优先级 5：自动拾取/采集（对应 PC 自动按 F：冷却 0.24s + 裸「拾取」模板 + 炭棕胶囊局部 OCR + 签名缓存）。
        if (cfg.enable_pickup && !in_dlg_action_guard && (now - last_pickup_t) >= 0.24) {
            const bool has_pickup_tpl = (ctx.vision && ctx.vision->pickup.has_template());
            std::optional<PickupHit> ph;
            if (has_pickup_tpl) {
                ph = ctx.vision->pickup.detect(fv, *ctx.mapper);
            }
            if (ph.has_value()) {
                if (ctx.vision->pickup.is_signature_rejected(ph->signature_36x10.view(), now)) {
                    ++res.pickups_rejected;
                } else {
                    bool allow = true;
                    std::string matched_label = "拾取";
                    if (ph->has_trailing_text || ctx.ocr != nullptr) {
                        const auto hits = detail::ocr_roi(ctx, fv, ph->pill_box);
                        if (!hits.empty()) {
                            allow = false;
                            for (const auto& h : hits) {
                                if (is_pickup_text_allowed(h.text, pfilter)) {
                                    allow = true;
                                    matched_label = h.text;
                                    break;
                                }
                            }
                        } else if (ph->has_trailing_text && cfg.block_snowball) {
                            // 零 OCR 检测到拖尾长词（如「拾取雪球」）时默认谨慎跳过。
                            allow = false;
                        }
                    }
                    if (allow) {
                        (void)ctx.touch->click(ph->click_pt.x, ph->click_pt.y);
                        ++res.pickups;
                        last_pickup_t = now;
                        detail::emit_ok(ctx, "自动拾取/采集：「" + matched_label + "」（累计 " +
                                                 std::to_string(res.pickups) + "）");
                    } else {
                        ctx.vision->pickup.remember_rejected(ph->signature_36x10, now);
                        ++res.pickups_rejected;
                    }
                }
            } else if (ctx.ocr != nullptr && has_pickup_tpl) {
                // 模板未命中时不再屏蔽 OCR：仅对检出的炭棕交互胶囊做局部 OCR，覆盖「采摘/摇树/挖掘」等词。
                const auto pills = PickupDetector::detect_dark_interact_pills(fv, *ctx.mapper);
                for (const Rect& pill : pills) {
                    const Image sig = PickupDetector::compute_pill_signature(fv, pill);
                    if (ctx.vision->pickup.is_signature_rejected(sig.view(), now)) {
                        continue;
                    }
                    const auto hits = detail::ocr_roi(ctx, fv, pill);
                    std::optional<std::string> allowed_label;
                    for (const auto& h : hits) {
                        if (is_pickup_text_allowed(h.text, pfilter)) {
                            allowed_label = h.text;
                            break;
                        }
                    }
                    if (allowed_label.has_value()) {
                        const Point pt = pill.center();
                        (void)ctx.touch->click(pt.x, pt.y);
                        ++res.pickups;
                        last_pickup_t = now;
                        detail::emit_ok(ctx, "自动拾取/采集：「" + *allowed_label + "」（累计 " +
                                                 std::to_string(res.pickups) + "）");
                        break;
                    }
                    // 非安全词（NPC/坐下/收回/拾取雪球等）写入短期签名缓存，避免重复 OCR 或误触。
                    ctx.vision->pickup.remember_rejected(sig, now);
                    ++res.pickups_rejected;
                }
            } else if (ctx.ocr != nullptr) {
                // 无模板时保留原全 ROI OCR 兜底。
                const auto hits = detail::ocr_roi(ctx, fv, ctx.mapper->roi("pickup_prompt"));
                for (const auto& h : hits) {
                    if (is_pickup_text_allowed(h.text, pfilter)) {
                        detail::click_hit_or(ctx, h, ctx.mapper->point("interact_button"));
                        ++res.pickups;
                        last_pickup_t = now;
                        detail::emit_ok(ctx, "自动拾取/采集：「" + h.text + "」（累计 " +
                                                 std::to_string(res.pickups) + "）");
                        break;
                    }
                    if (cfg.block_snowball && h.text.find("雪球") != std::string::npos) {
                        ++res.pickups_rejected;
                    }
                }
            }
        }

        // 优先级 6：自动跳跃（冷却 0.55s）。
        if (cfg.enable_auto_jump && !in_dlg_action_guard && (now - last_jump_t) >= 0.55) {
            if (JumpPromptDetector::is_visible(fv, *ctx.mapper)) {
                const Point jp = ctx.mapper->point("jump_button");
                (void)ctx.touch->click(jp.x, jp.y);
                ++res.jumps;
                last_jump_t = now;
            }
        }

        // 优先级 7 & 8：赶海钳子 & 捕虫（共享 0.5x 黄色候选，同帧互斥）。
        bool catch_acted = false;
        if (ctx.vision && !in_dlg_action_guard && !in_eat_guard &&
            (cfg.enable_tongs || cfg.enable_bug_catch)) {
            const bool need_tongs = cfg.enable_tongs && ctx.vision->yellow_catch.has_tongs_template() &&
                                    (now - last_tongs_t) >= 0.75;
            const bool need_bug = cfg.enable_bug_catch && ctx.vision->yellow_catch.has_bug_template() &&
                                  (now - last_bug_t) >= 0.75;
            if (need_tongs || need_bug) {
                const auto cands = YellowIconCatchDetector::find_yellow_candidates(fv, *ctx.mapper);
                const Point act_pt = ctx.mapper->point("cast_button");
                if (need_tongs) {
                    if (auto th = ctx.vision->yellow_catch.detect_tongs(fv, *ctx.mapper, &cands); th) {
                        (void)detail::hold_click_action(ctx, act_pt, 0.42);
                        ++res.tongs_caught;
                        detail::emit_ok(ctx, "赶海钳长按捕获 +1（图标 " + std::to_string(th->center.x) + "," +
                                                 std::to_string(th->center.y) + "，累计 " +
                                                 std::to_string(res.tongs_caught) + "）");
                        last_tongs_t = ctx.clock->now_s();
                        catch_acted = true;
                    }
                }
                if (!catch_acted && need_bug) {
                    if (auto bh = ctx.vision->yellow_catch.detect_bug(fv, *ctx.mapper, &cands); bh) {
                        (void)detail::hold_click_action(ctx, act_pt, 0.42);
                        ++res.bugs_caught;
                        detail::emit_ok(ctx, "捕虫网长按捕获 +1（图标 " + std::to_string(bh->center.x) + "," +
                                                 std::to_string(bh->center.y) + "，累计 " +
                                                 std::to_string(res.bugs_caught) + "）");
                        last_bug_t = ctx.clock->now_s();
                    }
                }
            }
        }

        // 优先级 9：自动烹饪（15s 武装窗，Stage 2/3 点击安全空白点 (590,660)，绝不发 keyevent 4）。
        if (cfg.enable_cooking && ctx.vision && !hud_idle) {
            const bool armed = (now <= cook_armed_until);
            if (auto ch = ctx.vision->cooking.detect(fv, *ctx.mapper, armed); ch.has_value()) {
                const double cd = (ch->stage == CookStage::ShowcaseLeaves) ? 0.22 : 0.40;
                if ((now - last_cook_t) >= cd) {
                    const Point tap_pt = (ch->stage == CookStage::Skip)
                                             ? ch->click_pt
                                             : CookingDetector::safe_continue_point(*ctx.mapper);
                    (void)ctx.touch->click(tap_pt.x, tap_pt.y);
                    ++res.cook_actions;
                    last_cook_t = now;
                    if (ch->stage == CookStage::Skip) {
                        cook_armed_until = now + 15.0;
                    }
                }
            }
        }

        // 优先级 10 & 11：足迹 / 万象收藏顺手领取（带 header_signature 防死循环，同帧互斥）。
        bool fp_acted = false;
        if (cfg.enable_footprints && !hud_idle && (now - last_fp_t) >= 1.60) {
            const Rect hdr = detail::map_720(*ctx.mapper, 30, 15, 260, 75);
            if (detail::find_ocr_roi(ctx, fv, hdr, {"足迹手册", "络米足迹"}).has_value()) {
                const Image sig = ClaimVision::header_signature(fv, detail::map_720(*ctx.mapper, 140, 100, 1030, 610));
                if (fp_stalled_sig.empty() || !ClaimVision::is_same_header(sig.view(), fp_stalled_sig.view())) {
                    if (auto hit = detail::find_ocr_roi(ctx, fv, detail::map_720(*ctx.mapper, 140, 100, 1030, 610),
                                                        {"领取"}, true); hit) {
                        detail::click_hit_or(ctx, hit, hit->box.center());
                        ++res.footprints_claimed;
                        fp_acted = true;
                        fp_stalled_sig = {};
                    } else {
                        fp_stalled_sig = sig.clone();
                    }
                }
                last_fp_t = now;
            }
        }
        if (!fp_acted && cfg.enable_encyclopedia && ctx.vision && !hud_idle && (now - last_enc_t) >= 1.60) {
            const Rect hdr = detail::map_720(*ctx.mapper, 20, 15, 220, 75);
            if (detail::find_ocr_roi(ctx, fv, hdr, {"万象收藏", "生物", "植物", "杂物", "家具", "服饰", "菜肴"}).has_value()) {
                const Image sig = ClaimVision::header_signature(fv, hdr);
                if (enc_stalled_sig.empty() || !ClaimVision::is_same_header(sig.view(), enc_stalled_sig.view())) {
                    const auto bs = ctx.vision->claim.find_gift_badges(
                        fv, detail::map_720(*ctx.mapper, 1110, 82, 85, 535), ctx.mapper->scale());
                    if (!bs.empty()) {
                        (void)ctx.touch->click(bs.front().center.x, bs.front().center.y);
                        ++res.encyclopedia_claimed;
                        enc_stalled_sig = {};
                    } else {
                        enc_stalled_sig = sig.clone();
                    }
                }
                last_enc_t = now;
            }
        }

        ctx.clock->sleep_s(0.10);
    }

    if (res.message.empty()) {
        if (ctx.should_stop()) {
            res.ok = false;
            res.message = "已手动停止";
        } else {
            res.message = "探索辅助结束";
        }
    }
    return res;
}

// ---- PetitAutoCooking ----

AutoCookingConfig AutoCookingConfig::from_json(std::string_view json_text) {
    AutoCookingConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& o = parsed.value;
    if (const auto* v = o.find("max_dishes"); v && v->is_number()) {
        cfg.max_dishes = std::clamp(v->as_int(20), 0, 200);
    }
    if (const auto* v = o.find("skip_animation"); v && v->is_bool()) cfg.skip_animation = v->as_bool();
    if (const auto* v = o.find("auto_confirm"); v && v->is_bool()) cfg.auto_confirm = v->as_bool();
    return cfg;
}

AutoCookingResult run_auto_cooking(TaskContext& ctx, const AutoCookingConfig& cfg) {
    AutoCookingResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || !ctx.vision) {
        res.ok = false;
        return res;
    }
    double armed_until = -1e9;
    double last_act = -1e9;
    double last_seen = ctx.clock->now_s();
    int reward_miss_streak = 0;
    bool saw_reward_in_dish = false;

    while (!ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        if (cfg.max_dishes > 0 && res.dishes_completed >= cfg.max_dishes) break;
        const double now = ctx.clock->now_s();
        if (cfg.idle_timeout_s > 0.0 && (now - last_seen) >= cfg.idle_timeout_s) break;

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        const bool armed = (now <= armed_until);
        const Point safe_cont_pt = CookingDetector::safe_continue_point(*ctx.mapper);

        // 安全食材槽品质巡检：允许普通与蓝色品质，检测到紫色/金色高阶食材立即安全停机。
        if (!armed) {
            const auto slot_rep = CookingDetector::inspect_ingredient_slots(fv, *ctx.mapper);
            if (slot_rep.blocked_reason == "purple_slot" || slot_rep.blocked_reason == "gold_slot") {
                res.message = (slot_rep.blocked_reason == "gold_slot")
                                  ? "检测到金色（顶级）食材槽位，安全停止自动烹饪"
                                  : "检测到紫色（特优）食材槽位，安全停止自动烹饪";
                detail::emit_warn(ctx, res.message);
                break;
            }
        }

        if (cfg.skip_animation) {
            if (auto sk = ctx.vision->cooking.detect_skip(fv, *ctx.mapper); sk && (now - last_act) >= 0.40) {
                if (saw_reward_in_dish) {
                    // 上一道菜已领奖但尚未连续空帧即进入下一道，补计菜品数。
                    ++res.dishes_completed;
                    detail::emit_ok(ctx, "完成第 " + std::to_string(res.dishes_completed) + " 道菜品");
                }
                (void)ctx.touch->click(sk->click_pt.x, sk->click_pt.y);
                ++res.skips;
                armed_until = now + 15.0;
                last_act = now;
                last_seen = now;
                saw_reward_in_dish = false;
                reward_miss_streak = 0;
                ctx.clock->sleep_s(0.10);
                continue;
            }
        }
        if (cfg.auto_confirm && (armed || !cfg.skip_animation)) {
            if (auto rw = ctx.vision->cooking.detect_reward(fv, *ctx.mapper); rw && (now - last_act) >= 0.40) {
                (void)ctx.touch->click(safe_cont_pt.x, safe_cont_pt.y);
                ++res.rewards;
                saw_reward_in_dish = true;
                reward_miss_streak = 0;
                last_act = now;
                last_seen = now;
                ctx.clock->sleep_s(0.10);
                continue;
            }
            if (saw_reward_in_dish && ++reward_miss_streak >= 2) {
                ++res.dishes_completed;
                detail::emit_ok(ctx, "完成第 " + std::to_string(res.dishes_completed) +
                                         (cfg.max_dishes > 0 ? ("/" + std::to_string(cfg.max_dishes)) : "") + " 道菜品");
                saw_reward_in_dish = false;
                reward_miss_streak = 0;
            }
            if (auto sh = ctx.vision->cooking.detect_showcase(fv, *ctx.mapper); sh && (now - last_act) >= 0.22) {
                (void)ctx.touch->click(safe_cont_pt.x, safe_cont_pt.y);
                ++res.showcases;
                last_act = now;
                last_seen = now;
            }
        }
        ctx.clock->sleep_s(armed ? 0.10 : 0.20);
    }
    if (res.message.empty()) {
        if (ctx.should_stop()) {
            res.ok = false;
            res.message = "已手动停止";
        } else if (ctx.thermal && ctx.thermal->should_pause()) {
            res.ok = false;
            res.message = "温控暂停";
        } else {
            res.message = "自动烹饪完成";
        }
    }
    res.message += "：菜品 " + std::to_string(res.dishes_completed) +
                   "，跳过 " + std::to_string(res.skips) +
                   "，领奖 " + std::to_string(res.rewards) +
                   "，展示 " + std::to_string(res.showcases);
    return res;
}

// ---- PetitAutoPickup / PetitAutoBugCatch / PetitAutoTongs ----

AutoPickupConfig AutoPickupConfig::from_json(std::string_view json_text) {
    AutoPickupConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& o = parsed.value;
    if (const auto* v = o.find("block_snowball"); v && v->is_bool()) cfg.block_snowball = v->as_bool();
    if (const auto* v = o.find("whitelist"); v && v->is_string()) cfg.whitelist = v->as_string();
    if (const auto* v = o.find("blacklist"); v && v->is_string()) cfg.blacklist = v->as_string();
    if (const auto* v = o.find("max_minutes"); v && v->is_number()) {
        cfg.max_minutes = std::clamp(v->as_double(0.0), 0.0, 480.0);
    }
    return cfg;
}

ExplorationAssistResult run_auto_pickup(TaskContext& ctx, const AutoPickupConfig& cfg) {
    ExplorationAssistConfig e{};
    e.enable_rhythm = e.enable_dialogue = e.enable_auto_eat = e.enable_auto_reel = false;
    e.enable_auto_jump = e.enable_tongs = e.enable_bug_catch = e.enable_cooking = false;
    e.enable_pickup = true;
    e.block_snowball = cfg.block_snowball;
    e.pickup_whitelist = cfg.whitelist;
    e.pickup_blacklist = cfg.blacklist;
    e.max_minutes = cfg.max_minutes;
    e.max_ticks = cfg.max_ticks;
    return run_exploration_assist(ctx, e);
}

YellowCatchTaskConfig YellowCatchTaskConfig::from_json(std::string_view json_text) {
    YellowCatchTaskConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& o = parsed.value;
    if (const auto* v = o.find("max_catches"); v && v->is_number()) {
        cfg.max_catches = std::clamp(v->as_int(0), 0, 200);
    }
    if (const auto* v = o.find("auto_eat"); v && v->is_bool()) cfg.auto_eat = v->as_bool();
    if (const auto* v = o.find("max_minutes"); v && v->is_number()) {
        cfg.max_minutes = std::clamp(v->as_double(0.0), 0.0, 480.0);
    }
    if (const auto* v = o.find("use_cached_map"); v && v->is_bool()) {
        cfg.use_cached_map = v->as_bool();
    }
    if (const auto* v = o.find("island_id"); v && v->is_string()) {
        cfg.island_id = v->as_string();
    }
    return cfg;
}

static ExplorationAssistResult run_yellow_single(TaskContext& ctx, const YellowCatchTaskConfig& cfg, bool is_bug) {
    ExplorationAssistResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || !ctx.vision) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }
    const std::string label = is_bug ? "自动捕虫" : "自动赶海钳";
    detail::emit_info(ctx, "开始" + label + "监听（目标=" +
                               (cfg.max_catches > 0 ? (std::to_string(cfg.max_catches) + " 次") : std::string("持续")) + "）");

    // 统一接入 NavSession 导航架构（#166）：PetitAutoBugCatch ("bug_catch") 与 PetitAutoTongs ("tongs")
    // 走同一套缓存地图安全巡逻生命周期，无缓存或禁用时静默退回原位监听。
    const char* const task_tag = is_bug ? "bug_catch" : "tongs";
    const char* const patrol_status = is_bug ? "bug_patrol" : "tongs_patrol";
    const char* const hit_status = is_bug ? "bug_catch_hit" : "tongs_catch_hit";
    nav::NavSession nav;
    std::optional<VirtualJoystick> joy;
    std::vector<nav::TileCoord> waypoints;
    std::size_t wp_idx = 0;
    int wp_stall_steps = 0;
    std::int64_t last_override_rev = 0;
    {
        nav::NavSessionOptions opt{};
        opt.use_cached_map = cfg.use_cached_map;
        opt.island_id = cfg.island_id;
        if (nav.try_attach(ctx, task_tag, opt)) {
            joy.emplace(*ctx.touch, *ctx.mapper, *ctx.clock);
            last_override_rev = nav.overrides().revision;
            waypoints = nav.build_patrol_waypoints(task_tag, /*stride_tiles=*/6, /*max_points=*/32);
        }
    }
    struct YellowNavExitGuard {
        nav::NavSession& nav_ref;
        std::optional<VirtualJoystick>& joy_ref;
        ~YellowNavExitGuard() noexcept {
            if (joy_ref.has_value()) joy_ref->release_all();
            if (nav_ref.active()) {
                try {
                    nav_ref.publish_state("idle", std::nullopt, {}, true);
                } catch (...) {
                }
            }
        }
    } nav_exit_guard{nav, joy};

    const double deadline = (cfg.max_minutes > 0.0) ? (ctx.clock->now_s() + cfg.max_minutes * 60.0) : 1e18;
    double last_hit = -1e9;
    int ticks = 0;
    while (ctx.clock->now_s() < deadline && !ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        if (cfg.max_ticks > 0 && ticks >= cfg.max_ticks) break;
        ++ticks;
        const int caught = is_bug ? res.bugs_caught : res.tongs_caught;
        if (cfg.max_catches > 0 && caught >= cfg.max_catches) break;

        if (nav.active()) {
            nav.poll_overrides();
            if (nav.overrides().revision != last_override_rev) {
                last_override_rev = nav.overrides().revision;
                waypoints = nav.build_patrol_waypoints(task_tag, /*stride_tiles=*/6, /*max_points=*/32);
                wp_idx = 0;
                wp_stall_steps = 0;
            }
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();
        if (cfg.auto_eat && ctx.food && is_pre_eat_hud_ready(ctx, fv, /*require_idle_hud=*/true)) {
            const auto fst = ctx.food->inspect(fv, *ctx.mapper);
            if (fst.hunger_zero || fst.low_stamina_toast) {
                if (joy.has_value()) joy->release_move();
                if (run_safe_eat_guarded(ctx, AutoEatConfig{}, false).outcome == EatOutcome::AteRestored) {
                    ++res.eat_actions;
                }
            }
        }

        // 每拍先于位移执行黄标检测，命中后立即暂停巡逻并长按捕获，避免移动惊飞目标。
        bool caught_this_tick = false;
        if ((now - last_hit) >= 0.75) {
            const auto hit = is_bug ? ctx.vision->yellow_catch.detect_bug(fv, *ctx.mapper)
                                    : ctx.vision->yellow_catch.detect_tongs(fv, *ctx.mapper);
            if (hit.has_value()) {
                if (joy.has_value()) joy->release_move();
                const Point act_pt = ctx.mapper->point("cast_button");
                (void)detail::hold_click_action(ctx, act_pt, 0.42);
                const int now_cnt = is_bug ? ++res.bugs_caught : ++res.tongs_caught;
                detail::emit_ok(ctx, label + "长按捕获 +1（图标 " + std::to_string(hit->center.x) + "," +
                                         std::to_string(hit->center.y) + "，累计 " +
                                         std::to_string(now_cnt) + "）");
                last_hit = ctx.clock->now_s();
                caught_this_tick = true;
                if (nav.active()) {
                    nav.notify_event_completed();
                    nav.publish_state(hit_status, std::nullopt, {}, false);
                }
            }
        }

        if (!caught_this_tick && nav.active() && joy.has_value() && !ctx.should_stop()) {
            if (!waypoints.empty()) {
                if (wp_idx >= waypoints.size()) {
                    wp_idx = 0;
                    wp_stall_steps = 0;
                }
                const nav::Pose2D pose = nav.pose();
                bool has_target = false;
                for (std::size_t scanned = 0; scanned < waypoints.size(); ++scanned) {
                    const nav::TileCoord& cand = waypoints[wp_idx];
                    if (std::hypot(cand.center_x() - pose.x, cand.center_y() - pose.y) > 1.2) {
                        has_target = true;
                        break;
                    }
                    wp_idx = (wp_idx + 1u) % waypoints.size();
                    wp_stall_steps = 0;
                }
                if (has_target) {
                    const nav::TileCoord wp = waypoints[wp_idx];
                    std::vector<nav::TileCoord> path = nav.plan_path_to(wp);
                    if (path.empty()) {
                        if (nav.maybe_reprobe(ctx, nav.is_stalled(), /*target_missing=*/true)) {
                            path = nav.plan_path_to(wp);
                        }
                        if (path.empty()) {
                            wp_idx = (wp_idx + 1u) % waypoints.size();
                            wp_stall_steps = 0;
                        }
                    }
                    if (!path.empty() && !ctx.should_stop()) {
                        const nav::Pose2D pre_step = nav.pose();
                        const double before_dist =
                            std::hypot(wp.center_x() - pre_step.x, wp.center_y() - pre_step.y);
                        Image cur_frame;
                        // 每拍最多推进 1 个短步，保持黄标检测响应速度。
                        const bool reached = nav.step_along_path(
                            ctx, *joy, cap.value, cur_frame, path, /*max_steps=*/1, patrol_status);
                        const nav::Pose2D after = nav.pose();
                        const double after_dist =
                            std::hypot(wp.center_x() - after.x, wp.center_y() - after.y);
                        const double progress = before_dist - after_dist;
                        if (reached || after_dist <= 1.2) {
                            wp_idx = (wp_idx + 1u) % waypoints.size();
                            wp_stall_steps = 0;
                        } else if (nav.is_stalled() || progress < 0.15) {
                            // 防止未建图动态障碍在纠偏冷却期内把巡逻钉死在单个路点。
                            constexpr int kMaxWpStallSteps = 10;
                            if (++wp_stall_steps >= kMaxWpStallSteps) {
                                wp_idx = (wp_idx + 1u) % waypoints.size();
                                wp_stall_steps = 0;
                            }
                        } else {
                            wp_stall_steps = 0;
                        }
                        (void)nav.maybe_reprobe(ctx, nav.is_stalled(), /*target_missing=*/false);
                    }
                } else {
                    nav.publish_state(patrol_status, waypoints[wp_idx], {}, false);
                }
            } else {
                nav.publish_state(patrol_status, std::nullopt, {}, false);
            }
        }
        ctx.clock->sleep_s(0.10);
    }
    if (res.message.empty()) {
        if (ctx.should_stop()) { res.ok = false; res.message = "已手动停止"; }
        else if (ctx.thermal && ctx.thermal->should_pause()) { res.ok = false; res.message = "温控暂停"; }
        else { res.message = label + "结束"; }
    }
    return res;
}

ExplorationAssistResult run_auto_bug_catch(TaskContext& ctx, const YellowCatchTaskConfig& cfg) {
    return run_yellow_single(ctx, cfg, /*is_bug=*/true);
}

ExplorationAssistResult run_auto_tongs(TaskContext& ctx, const YellowCatchTaskConfig& cfg) {
    return run_yellow_single(ctx, cfg, /*is_bug=*/false);
}

// ---- PetitAutoRhythm ----

AutoRhythmConfig AutoRhythmConfig::from_json(std::string_view json_text) {
    AutoRhythmConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& o = parsed.value;
    if (const auto* v = o.find("max_songs"); v && v->is_number()) {
        cfg.max_songs = std::clamp(v->as_int(0), 0, 50);
    }
    if (const auto* v = o.find("replay_bias_ms"); v && v->is_number()) {
        cfg.replay_bias_ms = std::clamp(v->as_int(-15), -100, 100);
    }
    return cfg;
}

AutoRhythmResult run_auto_rhythm(TaskContext& ctx, const AutoRhythmConfig& cfg) {
    AutoRhythmResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || !ctx.vision) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }
    detail::emit_info(ctx, "开始节拍演奏监听（目标=" +
                               (cfg.max_songs > 0 ? (std::to_string(cfg.max_songs) + " 曲") : std::string("持续")) +
                               "，偏移 " + std::to_string(cfg.replay_bias_ms) + "ms）");
    const double bias_s = static_cast<double>(cfg.replay_bias_ms) / 1000.0;
    const double started = ctx.clock->now_s();
    while (!ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        if (cfg.max_songs > 0 && res.songs_completed >= cfg.max_songs) break;
        if (cfg.max_wait_s > 0.0 && (ctx.clock->now_s() - started) >= cfg.max_wait_s) break;

        bool cap_failed = false;
        if (run_single_rhythm_session(ctx, bias_s, res.bars_replayed, res.notes_played, &cap_failed)) {
            ++res.songs_completed;
            detail::emit_ok(ctx, "完成第 " + std::to_string(res.songs_completed) + " 曲（累计小节 " +
                                     std::to_string(res.bars_replayed) + " / 音符 " +
                                     std::to_string(res.notes_played) + "）");
            ctx.clock->sleep_s(1.0);
        } else if (cap_failed) {
            res.ok = false;
            res.message = "节拍演奏截屏失败";
            break;
        } else {
            ctx.clock->sleep_s(0.10);
        }
    }
    if (res.message.empty()) {
        if (ctx.should_stop()) { res.ok = false; res.message = "节拍演奏已手动停止"; }
        else if (ctx.thermal && ctx.thermal->should_pause()) { res.ok = false; res.message = "节拍演奏温控暂停"; }
        else { res.message = "节拍演奏完成"; }
    }
    res.message += "：曲数 " + std::to_string(res.songs_completed) +
                   "，小节 " + std::to_string(res.bars_replayed) +
                   "，音符 " + std::to_string(res.notes_played);
    return res;
}

// ---- PetitInspectUI（导出 BMP 诊断图 + OCR JSON 报告至 debug/inspect/） ----

InspectUiConfig InspectUiConfig::from_json(std::string_view json_text) {
    InspectUiConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    if (const auto* v = parsed.value.find("tag"); v && v->is_string() && !v->as_string().empty()) {
        cfg.tag = v->as_string();
    }
    return cfg;
}

InspectUiResult run_inspect_ui(TaskContext& ctx, const InspectUiConfig& cfg) {
    InspectUiResult res{};
    if (!ctx.frames || !ctx.mapper) {
        res.message = "缺少截屏或坐标映射依赖";
        return res;
    }
    auto cap = ctx.frames->capture();
    if (!cap.ok() || cap.value.empty()) {
        res.message = "截屏失败: " + cap.error;
        return res;
    }
    const ImageView fv = cap.value.view();
    const std::string tag = sanitize_tag(cfg.tag);
    const std::int64_t stamp = ctx.clock ? static_cast<std::int64_t>(ctx.clock->now_s() * 1000.0) : 0;

    std::filesystem::path base = ctx.debug_root;
    if (base.empty()) {
        base = (ctx.resolver && !ctx.resolver->overrides_root().empty())
                   ? ctx.resolver->overrides_root().parent_path()
                   : std::filesystem::path(".");
    }
    const std::filesystem::path dir = base / "debug" / "inspect";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const std::string stem = "inspect_" + tag + "_" + std::to_string(stamp);
    res.image_path = dir / (stem + ".bmp");
    res.report_path = dir / (stem + ".json");

    auto saved = save_bmp_file(res.image_path, fv);
    if (!saved.ok()) {
        res.message = saved.error;
        return res;
    }

    JsonValue root = JsonValue::object();
    root.set("tag", tag);
    root.set("width", fv.width());
    root.set("height", fv.height());
    root.set("scale", ctx.mapper->scale());
    root.set("image_file", res.image_path.filename().string());
    root.set("main_hud", detail::is_main_world_hud(ctx, fv));

    const auto illum = estimate_scene_illuminant(fv);
    root.set("illuminant_cast", illuminant_cast_to_string(illum.cast));
    root.set("is_strong_sunset", illum.is_strong_sunset);

    const auto ocean = segment_open_ocean(fv);
    root.set("ocean_mode", ocean_lighting_mode_to_string(ocean.mode));
    root.set("ocean_ratio", ocean.ocean_ratio);

    JsonValue ocr_obj = JsonValue::object();
    static constexpr std::array<const char*, 7> kInspectRois = {
        "top_right_hud", "title_btn", "center_dialog", "reward_prompt",
        "phone_apps", "pickup_prompt", "center_toast",
    };
    for (const char* rname : kInspectRois) {
        const Rect r = ctx.mapper->roi(rname);
        JsonValue arr = JsonValue::array();
        for (const auto& h : detail::ocr_roi(ctx, fv, r)) {
            JsonValue item = JsonValue::object();
            item.set("text", h.text);
            item.set("score", h.score);
            JsonValue box = JsonValue::array();
            box.push_back(h.box.x);
            box.push_back(h.box.y);
            box.push_back(h.box.w);
            box.push_back(h.box.h);
            item.set("box", std::move(box));
            arr.push_back(std::move(item));
            ++res.ocr_hits_total;
        }
        ocr_obj.set(rname, std::move(arr));
    }
    root.set("ocr", std::move(ocr_obj));

    std::ofstream ofs(res.report_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        res.message = "无法写入诊断 JSON 报告: " + res.report_path.string();
        return res;
    }
    const std::string dumped = root.dump();
    ofs.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
    if (!ofs.good()) {
        res.message = "写入诊断 JSON 失败";
        return res;
    }

    res.ok = true;
    res.message = "已保存 UI 诊断图与 OCR 报告: " + res.report_path.string();
    ctx.emit_log(res.message);
    return res;
}

} // namespace petit
