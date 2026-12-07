#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "petit/json_lite.hpp"

namespace petit {

namespace {

bool is_encyclopedia_top_tab_selected(const ImageView& frame_bgr, const CoordMapper& mapper, int center_x) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const double s = std::max(0.25, mapper.scale());
    const int hw = std::max(4, static_cast<int>(std::lround(14.0 * s)));
    const Rect r = Rect{center_x - hw,
                        static_cast<int>(std::lround(mapper.safe_rect().y + 45.0 * s)),
                        hw * 2,
                        std::max(4, static_cast<int>(std::lround(18.0 * s)))}
                       .clamped(frame_bgr.width(), frame_bgr.height());
    if (r.empty()) return false;
    int hit = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if (h >= 15 && h <= 32 && sat >= 100 && v >= 180) ++hit;
        }
    }
    return static_cast<double>(hit) / r.area() >= 0.18;
}

bool is_encyclopedia_bar_expanded(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Rect r = mapper.map_roi({Anchor::BottomCenter, -260.0, -80.0, 780.0, 48.0})
                       .clamped(frame_bgr.width(), frame_bgr.height());
    if (r.empty()) return false;
    int dark = 0;
    for (int y = r.y; y < r.bottom(); ++y) {
        for (int x = r.x; x < r.right(); ++x) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            std::uint8_t h = 0, sat = 0, v = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], h, sat, v);
            if (v < 95) ++dark;
        }
    }
    return static_cast<double>(dark) / r.area() >= 0.55;
}

std::optional<Point> map_encyclopedia_main_target(const Point& badge_pt, const CoordMapper& mapper) {
    struct Entry { const char* name; double x; double y; };
    constexpr Entry kTargets[] = {
        {"植物", 584, 238}, {"杂物", 1014, 244}, {"家具", 258, 478},
        {"服饰", 872, 399}, {"生物", 598, 535},  {"菜肴", 995, 577},
        {"当前收藏值", 147, 655},
    };
    const double s = std::max(0.25, mapper.scale());
    std::optional<Point> best;
    double best_dist = 150.0 * s;
    for (const auto& e : kTargets) {
        const Point pt = detail::map_pt_720(mapper, e.x, e.y);
        if (pt.x > badge_pt.x + 18.0 * s || pt.y < badge_pt.y - 18.0 * s) continue;
        const double d = std::hypot(pt.x - badge_pt.x, pt.y - badge_pt.y);
        if (d <= best_dist) {
            best_dist = d;
            best = pt;
        }
    }
    return best;
}

int parse_max_rounds(std::string_view json_text, int def_val, int max_val) {
    if (json_text.empty()) return def_val;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return def_val;
    if (const auto* v = parsed.value.find("max_rounds"); v && v->is_number()) {
        return std::clamp(v->as_int(def_val), 1, max_val);
    }
    return def_val;
}

} // namespace

ClaimMailConfig ClaimMailConfig::from_json(std::string_view json_text) {
    ClaimMailConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    if (const auto* v = parsed.value.find("delete_read_mail"); v && v->is_bool()) {
        cfg.delete_read_mail = v->as_bool();
    }
    return cfg;
}

ClaimEventsConfig ClaimEventsConfig::from_json(std::string_view json_text) {
    return {parse_max_rounds(json_text, 6, 30)};
}
ClaimFootprintsConfig ClaimFootprintsConfig::from_json(std::string_view json_text) {
    return {parse_max_rounds(json_text, 40, 100)};
}
ClaimEncyclopediaConfig ClaimEncyclopediaConfig::from_json(std::string_view json_text) {
    return {parse_max_rounds(json_text, 30, 100)};
}
ClaimBazaarDailyConfig ClaimBazaarDailyConfig::from_json(std::string_view json_text) {
    return {parse_max_rounds(json_text, 12, 40)};
}

// ---- PetitClaimMail（飞件箱） ----
ClaimTaskResult run_claim_mail(TaskContext& ctx, const ClaimMailConfig& cfg) {
    ClaimTaskResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }

    auto cap = ctx.frames->capture();
    if (!cap.ok()) {
        res.ok = false;
        res.message = cap.error;
        return res;
    }
    const Rect header_roi = detail::map_720(*ctx.mapper, 20, 15, 480, 120);
    auto in_mail = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, header_roi, {"飞件箱", "日常飞件", "系统飞件"}).has_value();
    };

    if (!in_mail(cap.value.view())) {
        if (!detail::open_phone_menu(ctx)) {
            res.ok = false;
            res.message = "未能打开手机菜单进入飞件箱";
            return res;
        }
        auto pc = ctx.frames->capture();
        if (!pc.ok()) { res.ok = false; return res; }
        Point mail_pt = detail::map_pt_720(*ctx.mapper, 436, 653);
        if (ctx.vision) {
            if (auto found = ctx.vision->claim.find_phone_mail(pc.value.view(), *ctx.mapper, 0.74); found) {
                mail_pt = *found;
            }
        }
        (void)ctx.touch->click(mail_pt.x, mail_pt.y);
        bool opened = false;
        for (int poll = 0; poll < 5; ++poll) {
            if (ctx.should_stop()) break;
            ctx.clock->sleep_s(0.35);
            cap = ctx.frames->capture();
            if (cap.ok() && in_mail(cap.value.view())) {
                opened = true;
                break;
            }
        }
        if (!opened) {
            res.ok = false;
            res.message = "点击飞件箱后未检测到飞件箱页头";
            return res;
        }
    }

    const Rect tabs_roi = detail::map_720(*ctx.mapper, 20, 60, 460, 75);
    const Rect claim_roi = detail::map_720(*ctx.mapper, 240, 615, 260, 80);   // 手机「领取全部」(265,626,216,56)
    const Rect del_roi = detail::map_720(*ctx.mapper, 20, 615, 240, 80);      // 手机「删除已读」(34,626,216,56)
    const Rect confirm_roi = detail::map_720(*ctx.mapper, 380, 320, 520, 260);

    struct TabSpec { const char* label; double fx; double fy; };
    constexpr TabSpec kTabs[2] = {{"日常飞件", 122, 98}, {"系统飞件", 350, 98}};

    for (const auto& tab : kTabs) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
        auto fc = ctx.frames->capture();
        if (!fc.ok()) break;
        const auto th = detail::find_ocr_roi(ctx, fc.value.view(), tabs_roi, {tab.label});
        detail::click_hit_or(ctx, th, detail::map_pt_720(*ctx.mapper, tab.fx, tab.fy));
        ++res.tabs_visited;
        ctx.clock->sleep_s(0.5);

        auto mc = ctx.frames->capture();
        if (!mc.ok()) break;
        const auto ch = detail::find_ocr_roi(ctx, mc.value.view(), claim_roi, {"领取全部", "一键领取"});
        if (ch.has_value()) {
            detail::click_hit_or(ctx, ch, detail::map_pt_720(*ctx.mapper, 326, 661));
            ++res.claimed_count;
            ctx.clock->sleep_s(0.55);
            res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
        }

        if (cfg.delete_read_mail && !ctx.should_stop()) {
            auto dc = ctx.frames->capture();
            if (dc.ok()) {
                const auto dh = detail::find_ocr_roi(ctx, dc.value.view(), del_roi, {"删除已读"});
                if (dh.has_value()) {
                    detail::click_hit_or(ctx, dh, detail::map_pt_720(*ctx.mapper, 125, 661));
                    ctx.clock->sleep_s(0.45);
                    auto cc = ctx.frames->capture();
                    if (cc.ok()) {
                        const auto ok_btn = detail::find_ocr_roi(ctx, cc.value.view(), confirm_roi, {"确认", "确定"});
                        if (ok_btn.has_value()) {
                            detail::click_hit_or(ctx, ok_btn, confirm_roi.center());
                            ctx.clock->sleep_s(0.45);
                        }
                    }
                }
            }
        }
    }

    if (auto endc = ctx.frames->capture(); endc.ok() && in_mail(endc.value.view())) {
        detail::click_close_x_or_fallback(ctx, endc.value.view());
        ctx.clock->sleep_s(0.4);
    }
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停";
    } else {
        res.message = "飞件箱领取完成";
    }
    return res;
}

// ---- PetitClaimEvents（活动中心，含七日七盏茶 + 严排付费/跳转按钮） ----
ClaimTaskResult run_claim_events(TaskContext& ctx, const ClaimEventsConfig& cfg) {
    ClaimTaskResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        return res;
    }

    const Rect header_roi = detail::map_720(*ctx.mapper, 30, 15, 240, 85);
    auto in_events = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, header_roi, {"活动中心"}).has_value();
    };

    auto cap = ctx.frames->capture();
    if (!cap.ok()) { res.ok = false; res.message = cap.error; return res; }
    if (!in_events(cap.value.view())) {
        if (auto top_ev = detail::find_ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("top_right_hud"), {"活动中心"});
            top_ev.has_value()) {
            detail::click_hit_or(ctx, top_ev, top_ev->box.center());
            ctx.clock->sleep_s(0.75);
        } else if (detail::open_phone_menu(ctx)) {
            auto pc = ctx.frames->capture();
            if (pc.ok()) {
                auto app_ev = detail::find_ocr_roi(ctx, pc.value.view(), ctx.mapper->roi("phone_apps"), {"活动中心"});
                if (app_ev.has_value()) {
                    detail::click_hit_or(ctx, app_ev, app_ev->box.center());
                    ctx.clock->sleep_s(0.75);
                }
            }
        }
        cap = ctx.frames->capture();
        if (!cap.ok() || !in_events(cap.value.view())) {
            res.ok = false;
            res.message = "未能进入活动中心";
            return res;
        }
    }

    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect pills_roi = detail::map_720(*ctx.mapper, 25, 145, 290, 480);   // 手机左侧活动胶囊 x=37..294
    const Rect content_roi = detail::map_720(*ctx.mapper, 280, 100, 980, 600);
    const Point cats[2] = {detail::map_pt_720(*ctx.mapper, 81, 120),
                           detail::map_pt_720(*ctx.mapper, 169, 120)};
    const int max_rounds = std::clamp(cfg.max_rounds, 1, 30);

    for (const Point& cat_pt : cats) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
        (void)ctx.touch->click(cat_pt.x, cat_pt.y);
        ctx.clock->sleep_s(0.45);
        auto fc = ctx.frames->capture();
        if (!fc.ok()) break;

        auto pills = detail::ocr_roi(ctx, fc.value.view(), pills_roi);
        std::sort(pills.begin(), pills.end(), [](const OcrHit& a, const OcrHit& b) {
            return a.box.y < b.box.y;
        });
        std::vector<OcrHit> dedup;
        for (const auto& p : pills) {
            if (!dedup.empty() && std::abs(p.box.y - dedup.back().box.y) < static_cast<int>(std::lround(24.0 * s))) {
                continue;
            }
            dedup.push_back(p);
        }

        for (const auto& pill : dedup) {
            if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
            const bool special = detail::find_ocr_any({pill}, {"七日", "七盏茶", "成长礼", "签到"}).has_value();
            const bool red_dot = ClaimVision::has_red_dot(fc.value.view(), pill.box, s);
            if (!special && !red_dot) continue;

            detail::click_hit_or(ctx, pill, pill.box.center());
            ++res.tabs_visited;
            detail::emit_info(ctx, "巡检活动页签：「" + pill.text + "」");
            ctx.clock->sleep_s(0.5);

            // 七日七盏茶：跳过已领卡片，点击首个未领卡并清弹窗即止。
            if (pill.text.find("七日") != std::string::npos || pill.text.find("七盏茶") != std::string::npos) {
                auto sc = ctx.frames->capture();
                if (sc.ok()) {
                    for (const Point& p720 : ClaimVision::seven_day_card_points_720()) {
                        const Point cpt = detail::map_pt_720(*ctx.mapper, p720.x, p720.y);
                        if (!ClaimVision::is_seven_day_card_claimed(sc.value.view(), cpt, s)) {
                            (void)ctx.touch->click(cpt.x, cpt.y);
                            ++res.claimed_count;
                            ctx.clock->sleep_s(0.5);
                            res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
                            break;
                        }
                    }
                }
            }

            // 通用安全领奖循环（严排 购买/充值/前往/去完成/解锁/兑换/抽取/祈愿）。
            for (int round = 0; round < max_rounds; ++round) {
                if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
                auto cc = ctx.frames->capture();
                if (!cc.ok()) break;
                const auto btns = detail::ocr_roi(ctx, cc.value.view(), content_roi);
                std::optional<OcrHit> chosen;
                for (const auto& b : btns) {
                    if (ClaimVision::is_forbidden_claim_text(b.text)) {
                        ++res.skipped_forbidden;
                        continue;
                    }
                    if (ClaimVision::is_safe_claim_text(b.text)) {
                        chosen = b;
                        // 优先「一键领取 / 全部领取 / 领取全部」。
                        if (b.text.find("一键") != std::string::npos || b.text.find("全部") != std::string::npos) {
                            break;
                        }
                    }
                }
                if (!chosen.has_value()) break;
                detail::click_hit_or(ctx, chosen, chosen->box.center());
                ++res.claimed_count;
                detail::emit_ok(ctx, "活动「" + pill.text + "」点击「" + chosen->text + "」（累计 " +
                                         std::to_string(res.claimed_count) + "）");
                ctx.clock->sleep_s(0.5);
                res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
            }
        }
    }

    if (auto ec = ctx.frames->capture(); ec.ok() && in_events(ec.value.view())) {
        detail::click_close_x_or_fallback(ctx, ec.value.view());
    }
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停";
    } else {
        res.message = "活动中心安全领奖完成";
    }
    return res;
}

// ---- PetitClaimFootprints（络米足迹手册：常驻 + 每日绕圈） ----
ClaimTaskResult run_claim_footprints(TaskContext& ctx, const ClaimFootprintsConfig& cfg) {
    ClaimTaskResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        return res;
    }

    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect header_roi = detail::map_720(*ctx.mapper, 30, 15, 260, 75);
    const Rect top_tabs_roi = detail::map_720(*ctx.mapper, 25, 10, 425, 68);
    const Rect daily_banner_roi = detail::map_720(*ctx.mapper, 20, 175, 920, 115);
    const Rect cards_roi = detail::map_720(*ctx.mapper, 140, 100, 1030, 610);
    const Rect jump_up_roi = detail::map_720(*ctx.mapper, 1135, 145, 115, 105);
    const Rect jump_down_roi = detail::map_720(*ctx.mapper, 1135, 590, 115, 115);
    const Rect sidebar_roi = detail::map_720(*ctx.mapper, 40, 68, 105, 632);

    auto in_fp = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, header_roi, {"足迹手册", "络米足迹", "常驻"}).has_value();
    };

    auto cap = ctx.frames->capture();
    if (!cap.ok()) { res.ok = false; return res; }
    if (!in_fp(cap.value.view())) {
        auto hud_hit = detail::find_ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("top_right_hud"), {"络米足迹"});
        if (hud_hit.has_value()) {
            detail::click_hit_or(ctx, hud_hit, hud_hit->box.center());
            ctx.clock->sleep_s(0.75);
        } else if (detail::open_phone_menu(ctx)) {
            auto pc = ctx.frames->capture();
            if (pc.ok()) {
                auto app = detail::find_ocr_roi(ctx, pc.value.view(), ctx.mapper->roi("phone_apps"), {"络米足迹"});
                if (app.has_value()) {
                    detail::click_hit_or(ctx, app, app->box.center());
                    ctx.clock->sleep_s(0.75);
                }
            }
        }
        cap = ctx.frames->capture();
        if (!cap.ok() || !in_fp(cap.value.view())) {
            res.ok = false;
            res.message = "未能进入络米足迹手册";
            return res;
        }
    }

    // 若落在每日页，先切回「常驻」。
    if (detail::find_ocr_roi(ctx, cap.value.view(), daily_banner_roi, {"每日足迹行为", "今日已走过星球"}).has_value()) {
        if (auto perm = detail::find_ocr_roi(ctx, cap.value.view(), top_tabs_roi, {"常驻"}); perm) {
            detail::click_hit_or(ctx, perm, perm->box.center());
            ctx.clock->sleep_s(0.5);
        }
    }

    int jump_clicks = 0;
    int scroll_count = 0;
    const int max_rounds = std::clamp(cfg.max_rounds, 1, 100);
    for (int round = 0; round < max_rounds; ++round) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
        auto fc = ctx.frames->capture();
        if (!fc.ok()) break;
        const ImageView fv = fc.value.view();

        // ① 精确 OCR「领取」并核验按钮消失（容差 12px）。
        auto claim_hit = detail::find_ocr_roi(ctx, fv, cards_roi, {"领取"}, /*exact=*/true);
        if (claim_hit.has_value()) {
            const Point pt = claim_hit->box.center();
            (void)ctx.touch->click(pt.x, pt.y);
            ctx.clock->sleep_s(0.45);
            res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
            auto vcap = ctx.frames->capture();
            bool disappeared = true;
            if (vcap.ok()) {
                const int tol = std::max(6, static_cast<int>(std::lround(12.0 * s)));
                for (const auto& h : detail::ocr_roi(ctx, vcap.value.view(), cards_roi)) {
                    if (h.text == "领取" && std::abs(h.box.center().x - pt.x) <= tol &&
                        std::abs(h.box.center().y - pt.y) <= tol) {
                        disappeared = false;
                        break;
                    }
                }
            }
            if (disappeared) {
                ++res.claimed_count;
                jump_clicks = 0;
                scroll_count = 0;
                continue;
            }
        }

        // ② 右侧橙色上/下跳转箭头（≤5 次）。
        if (jump_clicks < 5) {
            if (ClaimVision::has_orange_jump_arrow(fv, jump_up_roi, s)) {
                const Point p = detail::map_pt_720(*ctx.mapper, 1191, 191);
                (void)ctx.touch->click(p.x, p.y);
                ++jump_clicks;
                ctx.clock->sleep_s(0.45);
                continue;
            }
            if (ClaimVision::has_orange_jump_arrow(fv, jump_down_roi, s)) {
                const Point p = detail::map_pt_720(*ctx.mapper, 1191, 650);
                (void)ctx.touch->click(p.x, p.y);
                ++jump_clicks;
                ctx.clock->sleep_s(0.45);
                continue;
            }
        }

        // ③ 切换侧栏礼物角标（x < 102 子类优先）。
        if (ctx.vision) {
            auto badges = ctx.vision->claim.find_gift_badges(fv, sidebar_roi, s);
            if (!badges.empty()) {
                const int sub_x = static_cast<int>(std::lround(ctx.mapper->safe_rect().x + 102.0 * s));
                std::sort(badges.begin(), badges.end(), [&](const BadgeHit& a, const BadgeHit& b) {
                    const bool asub = a.center.x < sub_x;
                    const bool bsub = b.center.x < sub_x;
                    if (asub != bsub) return asub > bsub;
                    return a.center.y < b.center.y;
                });
                const Point b = badges.front().center;
                const Point click_pt{
                    std::max(static_cast<int>(std::lround(30.0 * s)), b.x - static_cast<int>(std::lround(32.0 * s))),
                    std::min(static_cast<int>(std::lround(690.0 * s)), b.y + static_cast<int>(std::lround(20.0 * s))),
                };
                const Image before_sig = ClaimVision::header_signature(fv, cards_roi);
                (void)ctx.touch->click(click_pt.x, click_pt.y);
                ++res.tabs_visited;
                ctx.clock->sleep_s(0.5);
                auto ac = ctx.frames->capture();
                if (ac.ok() && !ClaimVision::is_same_header(before_sig.view(),
                                                            ClaimVision::header_signature(ac.value.view(), cards_roi).view())) {
                    jump_clicks = 0;
                    scroll_count = 0;
                    continue;
                }
            }
        }

        // ④ 纵向滑动兜底（≤5 次）。
        if (scroll_count < 5) {
            const Point p1 = detail::map_pt_720(*ctx.mapper, 640, 540);
            const Point p2 = detail::map_pt_720(*ctx.mapper, 640, 240);
            (void)ctx.touch->swipe(p1.x, p1.y, p2.x, p2.y, 160);
            ++scroll_count;
            ctx.clock->sleep_s(0.45);
            continue;
        }
        break;
    }

    // 每日绕圈页签奖励（≤15 轮）。
    if (auto fc = ctx.frames->capture(); fc.ok() && !ctx.should_stop()) {
        if (auto daily_tab = detail::find_ocr_roi(ctx, fc.value.view(), top_tabs_roi, {"每日"}); daily_tab) {
            detail::click_hit_or(ctx, daily_tab, daily_tab->box.center());
            ctx.clock->sleep_s(0.8);
            const Rect reward_roi = detail::map_720(*ctx.mapper, 860, 400, 400, 240);
            const Rect anim_roi = detail::map_720(*ctx.mapper, 40, 180, 1180, 460);
            for (int r = 0; r < 15 && !ctx.should_stop(); ++r) {
                auto a1 = ctx.frames->capture();
                if (!a1.ok()) break;
                ctx.clock->sleep_s(0.35);
                auto a2 = ctx.frames->capture();
                if (!a2.ok()) break;
                if (mean_absdiff_gray(to_gray8(a1.value.subview(anim_roi)).view(),
                                      to_gray8(a2.value.subview(anim_roi)).view()) > 2.5) {
                    ctx.clock->sleep_s(0.4);
                    continue;
                }
                if (!ctx.vision) break;
                const auto db = ctx.vision->claim.find_gift_badges(a2.value.view(), reward_roi, s);
                if (db.empty()) break;
                const Point b = db.front().center;
                const Point tp{
                    std::max(static_cast<int>(std::lround(860.0 * s)), b.x - static_cast<int>(std::lround(44.0 * s))),
                    std::min(static_cast<int>(std::lround(680.0 * s)), b.y + static_cast<int>(std::lround(36.0 * s))),
                };
                (void)ctx.touch->click(tp.x, tp.y);
                ++res.claimed_count;
                ctx.clock->sleep_s(0.5);
                res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
            }
        }
    }

    if (auto ec = ctx.frames->capture(); ec.ok()) {
        detail::click_close_x_or_fallback(ctx, ec.value.view());
    }
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停";
    } else {
        res.message = "络米足迹手册领取完成";
    }
    return res;
}

// ---- PetitClaimEncyclopedia（万象收藏） ----
ClaimTaskResult run_claim_encyclopedia(TaskContext& ctx, const ClaimEncyclopediaConfig& cfg) {
    ClaimTaskResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        return res;
    }
    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect header_roi = detail::map_720(*ctx.mapper, 20, 15, 220, 75);
    const Rect sub_header_roi = detail::map_720(*ctx.mapper, 70, 15, 220, 75);
    const Rect main_badge_roi = detail::map_720(*ctx.mapper, 10, 80, 1250, 620);

    auto is_main_desk = [&](const ImageView& fv) {
        for (const auto& h : detail::ocr_roi(ctx, fv, header_roi)) {
            if (h.text.find("万象收藏") != std::string::npos && h.text.find("收藏值") == std::string::npos) {
                return true;
            }
        }
        return false;
    };

    auto cap = ctx.frames->capture();
    if (!cap.ok()) { res.ok = false; return res; }
    if (!is_main_desk(cap.value.view()) &&
        !detail::find_ocr_roi(ctx, cap.value.view(), sub_header_roi, {"生物", "植物", "杂物", "家具", "服饰", "菜肴"}).has_value()) {
        if (detail::open_phone_menu(ctx)) {
            auto pc = ctx.frames->capture();
            if (pc.ok()) {
                if (auto app = detail::find_ocr_roi(ctx, pc.value.view(), ctx.mapper->roi("phone_apps"), {"万象收藏"}); app) {
                    detail::click_hit_or(ctx, app, app->box.center());
                    ctx.clock->sleep_s(0.75);
                }
            }
        }
    }

    const int max_rounds = std::clamp(cfg.max_rounds, 1, 100);
    Image stalled_sig;
    int stall_count = 0;

    for (int round = 0; round < max_rounds; ++round) {
        if (ctx.should_stop() || detail::poll_thermal_and_check_pause(ctx)) break;
        auto fc = ctx.frames->capture();
        if (!fc.ok()) break;
        const ImageView fv = fc.value.view();
        const Image cur_sig = ClaimVision::header_signature(fv, header_roi);

        // 主桌路由：扫 gift_badge 并映射到 7 个入口。
        if (is_main_desk(fv)) {
            if (!ctx.vision) break;
            const auto badges = ctx.vision->claim.find_gift_badges(fv, main_badge_roi, s, 0.76);
            std::optional<Point> tgt;
            for (const auto& b : badges) {
                if (auto mapped = map_encyclopedia_main_target(b.center, *ctx.mapper); mapped) {
                    tgt = mapped;
                    break;
                }
            }
            if (!tgt.has_value()) break;
            (void)ctx.touch->click(tgt->x, tgt->y);
            ++res.tabs_visited;
            ctx.clock->sleep_s(0.6);
            continue;
        }

        // 「当前收藏值」子页。
        if (detail::find_ocr_roi(ctx, fv, detail::map_720(*ctx.mapper, 20, 15, 280, 75), {"收藏值"}).has_value()) {
            const Rect area = detail::map_720(*ctx.mapper, 100, 90, 1080, 600);
            auto claim = detail::find_ocr_roi(ctx, fv, area, {"一键领取", "全部领取", "领取全部", "领取奖励", "领取"});
            if (claim.has_value() && !ClaimVision::is_forbidden_claim_text(claim->text)) {
                detail::click_hit_or(ctx, claim, claim->box.center());
                ++res.claimed_count;
                ctx.clock->sleep_s(0.5);
                res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
                continue;
            }
            if (ctx.vision) {
                const auto bs = ctx.vision->claim.find_gift_badges(fv, detail::map_720(*ctx.mapper, 80, 90, 1120, 600), s);
                if (!bs.empty()) {
                    const Point b = bs.front().center;
                    (void)ctx.touch->click(std::max(static_cast<int>(60 * s), b.x - static_cast<int>(24 * s)),
                                           std::min(static_cast<int>(685 * s), b.y + static_cast<int>(20 * s)));
                    ++res.claimed_count;
                    ctx.clock->sleep_s(0.5);
                    res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
                    continue;
                }
            }
            detail::click_close_x_or_fallback(ctx, fv);
            ctx.clock->sleep_s(0.5);
            continue;
        }

        // 6 分类子页：里程碑底栏 -> 右侧分组角标 -> 顶部未选子页签 -> 上滑 -> 返回主桌。
        bool acted = false;
        if (ctx.vision) {
            if (is_encyclopedia_bar_expanded(fv, *ctx.mapper)) {
                const auto ms = ctx.vision->claim.find_gift_badges(fv, detail::map_720(*ctx.mapper, 280, 608, 940, 98), s);
                if (!ms.empty()) {
                    const Point b = ms.front().center;
                    (void)ctx.touch->click(std::max(static_cast<int>(80 * s), b.x - static_cast<int>(24 * s)),
                                           std::min(static_cast<int>(690 * s), b.y + static_cast<int>(20 * s)));
                    ++res.claimed_count;
                    acted = true;
                }
            } else if (!ctx.vision->claim.find_gift_badges(fv, detail::map_720(*ctx.mapper, 50, 605, 280, 95), s).empty()) {
                const Point cap_pt = detail::map_pt_720(*ctx.mapper, 180, 656);
                (void)ctx.touch->click(cap_pt.x, cap_pt.y);
                acted = true;
            }
            if (!acted) {
                const auto grp = ctx.vision->claim.find_gift_badges(fv, detail::map_720(*ctx.mapper, 1110, 82, 85, 535), s);
                if (!grp.empty()) {
                    const Point b = grp.front().center;
                    (void)ctx.touch->click(std::max(static_cast<int>(1080 * s), b.x - static_cast<int>(16 * s)),
                                           std::min(static_cast<int>(610 * s), b.y + static_cast<int>(16 * s)));
                    ++res.claimed_count;
                    acted = true;
                }
            }
            if (!acted) {
                const auto pills = ctx.vision->claim.find_gift_badges(fv, detail::map_720(*ctx.mapper, 340, 6, 600, 76), s);
                for (const auto& p : pills) {
                    if (!is_encyclopedia_top_tab_selected(fv, *ctx.mapper, p.center.x)) {
                        (void)ctx.touch->click(p.center.x, p.center.y + static_cast<int>(12 * s));
                        ++res.tabs_visited;
                        acted = true;
                        break;
                    }
                }
            }
        }
        if (acted) {
            ctx.clock->sleep_s(0.45);
            res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
            stall_count = 0;
            continue;
        }
        if (!stalled_sig.empty() && ClaimVision::is_same_header(cur_sig.view(), stalled_sig.view())) {
            ++stall_count;
            if (stall_count >= 2) {
                detail::click_close_x_or_fallback(ctx, fv);
                ctx.clock->sleep_s(0.45);
                stall_count = 0;
                continue;
            }
        }
        stalled_sig = cur_sig.clone();
        const Point p1 = detail::map_pt_720(*ctx.mapper, 640, 500);
        const Point p2 = detail::map_pt_720(*ctx.mapper, 640, 220);
        (void)ctx.touch->swipe(p1.x, p1.y, p2.x, p2.y, 180);
        ctx.clock->sleep_s(0.4);
    }

    if (auto ec = ctx.frames->capture(); ec.ok()) {
        detail::click_close_x_or_fallback(ctx, ec.value.view());
    }
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停";
    } else {
        res.message = "万象收藏领取完成";
    }
    return res;
}

// ---- PetitClaimBazaarDaily（星空街市每日交游） ----
ClaimTaskResult run_claim_bazaar_daily(TaskContext& ctx, const ClaimBazaarDailyConfig& cfg) {
    ClaimTaskResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        return res;
    }
    const Rect header_roi = detail::map_720(*ctx.mapper, 20, 15, 420, 260);
    const Rect hud_roi = detail::map_720(*ctx.mapper, 1060, 0, 180, 100);
    const Rect cards_roi = detail::map_720(*ctx.mapper, 160, 320, 960, 330);
    const Rect cap_roi = detail::map_720(*ctx.mapper, 750, 15, 340, 65);

    auto cap = ctx.frames->capture();
    if (!cap.ok()) { res.ok = false; return res; }
    if (!detail::find_ocr_roi(ctx, cap.value.view(), header_roi, {"街市导览", "每日交游"}).has_value()) {
        auto btn = detail::find_ocr_roi(ctx, cap.value.view(), hud_roi, {"街市导览"});
        if (!btn.has_value()) {
            res.ok = false;
            res.message = "当前未处于星空街市，未找到「街市导览」入口";
            return res;
        }
        detail::click_hit_or(ctx, btn, btn->box.center());
        ctx.clock->sleep_s(0.75);
    }

    const Point tab_daily = detail::map_pt_720(*ctx.mapper, 145, 215);
    (void)ctx.touch->click(tab_daily.x, tab_daily.y);
    ++res.tabs_visited;
    ctx.clock->sleep_s(0.45);

    const int max_rounds = std::clamp(cfg.max_rounds, 1, 40);
    for (int i = 0; i < max_rounds && !ctx.should_stop(); ++i) {
        if (detail::poll_thermal_and_check_pause(ctx)) break;
        auto fc = ctx.frames->capture();
        if (!fc.ok()) break;
        auto hit = detail::find_ocr_roi(ctx, fc.value.view(), cards_roi, {"领取"}, /*exact=*/true);
        if (!hit.has_value()) break;
        detail::click_hit_or(ctx, hit, hit->box.center());
        ++res.claimed_count;
        ctx.clock->sleep_s(0.45);
        res.popups_dismissed += detail::dismiss_reward_popup(ctx, 4);
    }

    if (auto ec = ctx.frames->capture(); ec.ok()) {
        if (auto ch = detail::find_ocr_roi(ctx, ec.value.view(), cap_roi, {"上限"}); ch.has_value()) {
            detail::emit_info(ctx, "星空街市交游进度：" + ch->text);
        }
        detail::click_close_x_or_fallback(ctx, ec.value.view(), 0.75);
    }
    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停";
    } else {
        res.message = "星空街市每日交游领取完成";
    }
    return res;
}

} // namespace petit
