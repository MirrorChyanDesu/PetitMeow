#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "petit/json_lite.hpp"

namespace petit {
namespace {

struct SplashFrameStats {
    double white_ratio = 0.0;
    double black_ratio = 0.0;
    double center_std = 0.0;
};

// 低开销 8px 步进采样，识别 miHoYo 白屏 / 黑屏过场与纯色加载页，防止无文字图标误判进服。
SplashFrameStats sample_splash_stats(const ImageView& fv) {
    SplashFrameStats out{};
    if (fv.empty() || fv.width() <= 0 || fv.height() <= 0) return out;
    const int step = std::max(4, std::min(fv.width(), fv.height()) / 90);
    const int ch = fv.channels();
    int total = 0;
    int white_cnt = 0;
    int black_cnt = 0;
    double sum = 0.0;
    double sq = 0.0;
    int center_cnt = 0;
    const int cx0 = fv.width() / 5;
    const int cx1 = fv.width() * 4 / 5;
    const int cy0 = fv.height() / 5;
    const int cy1 = fv.height() * 4 / 5;
    for (int y = 0; y < fv.height(); y += step) {
        const std::uint8_t* row = fv.row(y);
        for (int x = 0; x < fv.width(); x += step) {
            const std::uint8_t* p = row + x * ch;
            double lum = 0.0;
            if (ch >= 3) {
                const int b = p[0];
                const int g = p[1];
                const int r = p[2];
                if (b >= 238 && g >= 238 && r >= 238) ++white_cnt;
                if (b <= 18 && g <= 18 && r <= 18) ++black_cnt;
                lum = 0.114 * b + 0.587 * g + 0.299 * r;
            } else {
                const int v = p[0];
                if (v >= 238) ++white_cnt;
                if (v <= 18) ++black_cnt;
                lum = static_cast<double>(v);
            }
            ++total;
            if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) {
                sum += lum;
                sq += lum * lum;
                ++center_cnt;
            }
        }
    }
    if (total > 0) {
        out.white_ratio = static_cast<double>(white_cnt) / static_cast<double>(total);
        out.black_ratio = static_cast<double>(black_cnt) / static_cast<double>(total);
    }
    if (center_cnt > 0) {
        const double mean = sum / static_cast<double>(center_cnt);
        out.center_std = std::sqrt(std::max(0.0, sq / static_cast<double>(center_cnt) - mean * mean));
    }
    return out;
}

std::optional<std::string> detect_ocr_main_hud(TaskContext& ctx, const ImageView& fv) {
    const auto tr = detail::ocr_roi(ctx, fv, ctx.mapper->roi("top_right_hud"));
    if (const auto h = detail::find_ocr_any(tr, {"活动中心", "星海唤舟", "星湾", "络米足迹", "背包", "街市导览"});
        h.has_value()) {
        return "右上角主界面(" + h->text + ")";
    }
    const auto apps = detail::ocr_roi(ctx, fv, ctx.mapper->roi("phone_apps"));
    if (const auto h = detail::find_ocr_any(apps, {"奇物商城", "星海唤舟", "络米足迹", "万象收藏", "星订单", "小栖地"});
        h.has_value()) {
        return "手机主菜单(" + h->text + ")";
    }
    return std::nullopt;
}

} // namespace

const char* start_game_stage_to_string(StartGameStage stage) {
    switch (stage) {
    case StartGameStage::WaitingLaunch: return "waiting_launch";
    case StartGameStage::TitleStart: return "title_start";
    case StartGameStage::TitleEnter: return "title_enter";
    case StartGameStage::HotUpdate: return "hot_update";
    case StartGameStage::RestartDialog: return "restart_dialog";
    case StartGameStage::ManualLoginGuard: return "manual_login_guard";
    case StartGameStage::PostEntryPopup: return "post_entry_popup";
    case StartGameStage::ReadyHud: return "ready_hud";
    case StartGameStage::TimedOut: return "timed_out";
    case StartGameStage::Stopped: return "stopped";
    case StartGameStage::CaptureFailed: return "capture_failed";
    }
    return "unknown";
}

StartGameConfig StartGameConfig::from_json(std::string_view json_text) {
    StartGameConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("package"); v && v->is_string() && !v->as_string().empty()) {
        cfg.package = v->as_string();
    }
    if (const auto* v = obj.find("timeout_s"); v && v->is_number()) {
        cfg.timeout_s = std::clamp(v->as_double(300.0), 60.0, 900.0);
    } else if (const auto* v2 = obj.find("timeout"); v2 && v2->is_number()) {
        cfg.timeout_s = std::clamp(v2->as_double(300.0), 60.0, 900.0);
    }
    if (const auto* v = obj.find("auto_relaunch"); v && v->is_bool()) {
        cfg.auto_relaunch = v->as_bool();
    }
    return cfg;
}

StartGameResult run_start_game(TaskContext& ctx, const StartGameConfig& cfg) {
    StartGameResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.success = false;
        res.last_stage = StartGameStage::CaptureFailed;
        res.message = "PetitStartGame 缺少必要依赖";
        ctx.post_stop();
        res.stop_requested = true;
        return res;
    }

    const double started = ctx.clock->now_s();
    const double deadline = started + std::max(1.0, cfg.timeout_s);
    const int needed_hud = std::max(1, cfg.hud_confirm_frames);
    const double poll_s = std::clamp(cfg.poll_interval_s, 0.05, 3.0);

    bool clicked_start = false;
    bool clicked_enter = false;
    bool login_hint_logged = false;
    bool splash_hint_logged = false;
    bool loading_hint_logged = false;
    double last_action_at = -1e9;
    double first_start_click_at = -1e9;
    int hud_streak = 0;
    int consecutive_cap_err = 0;

    ctx.emit_log("正在等待《星布谷地》启动、点击开始游戏并加载进入主世界（超时 " +
                 std::to_string(static_cast<int>(cfg.timeout_s)) + "s）……");

    while (ctx.clock->now_s() < deadline) {
        if (ctx.should_stop()) {
            res.success = false;
            res.last_stage = StartGameStage::Stopped;
            res.elapsed_s = ctx.clock->now_s() - started;
            res.message = "启动等待被用户停止";
            ctx.post_stop();
            res.stop_requested = true;
            return res;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) {
            ++consecutive_cap_err;
            hud_streak = 0;
            if (consecutive_cap_err >= 20) {
                res.success = false;
                res.last_stage = StartGameStage::CaptureFailed;
                res.elapsed_s = ctx.clock->now_s() - started;
                res.message = "连续截屏失败: " + cap.error;
                ctx.post_stop();
                res.stop_requested = true;
                return res;
            }
            ctx.clock->sleep_s(poll_s);
            continue;
        }
        consecutive_cap_err = 0;
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();

        const SplashFrameStats stats = sample_splash_stats(fv);
        const bool is_blank_splash = (stats.white_ratio >= 0.72 || stats.black_ratio >= 0.72);
        const Rect dlg_roi = ctx.mapper->roi("center_dialog");
        const auto dlg_hits = detail::ocr_roi(ctx, fv, dlg_roi);

        // 0. 开屏健康忠告 / 加载过场明确拦截：绝不在加载过程中误判已进服。
        const std::initializer_list<std::string_view> kLoadingKeywords = {
            "健康游戏忠告", "抵制不良游戏", "健康遊戲忠告", "适龄提示",
            "正在进入", "正在進入", "加载中", "加載中", "正在加载",
            "数据加载", "资源校验", "编译着色器", "着色器编译",
        };
        const Rect loading_roi = ctx.mapper->map_roi({Anchor::BottomCenter, -340.0, -160.0, 680.0, 140.0});
        const bool is_loading_text =
            detail::find_ocr_any(dlg_hits, kLoadingKeywords).has_value() ||
            detail::find_ocr_roi(ctx, fv, loading_roi, kLoadingKeywords).has_value();
        if (is_loading_text) {
            hud_streak = 0;
            if (!loading_hint_logged) {
                loading_hint_logged = true;
                ctx.emit_log("检测到开屏忠告/资源加载画面，继续等待进入标题与主世界……");
            }
            ctx.clock->sleep_s(poll_s);
            continue;
        }

        // 1. 优先用 OCR 确认真实主世界 HUD（对齐 PC MaaPetit start_game.py，连续 2 帧才算进服成功）。
        if (const auto hud_reason = detect_ocr_main_hud(ctx, fv); hud_reason.has_value()) {
            ++hud_streak;
            if (hud_streak == 1 && needed_hud > 1) {
                ctx.emit_log("首次检测到主世界特征: " + *hud_reason + "，等待二次确认……");
            }
            if (hud_streak >= needed_hud) {
                res.success = true;
                res.last_stage = StartGameStage::ReadyHud;
                res.elapsed_s = now - started;
                res.message = "已连续确认主世界 HUD（" + *hud_reason + "），进服完成";
                ctx.emit_log(res.message);
                return res;
            }
            ctx.clock->sleep_s(std::min(0.80, poll_s));
            continue;
        }

        // 2. 标题界面第 1/2 步：先查精准 title_btn，未命中且尚未点进入时再扩搜下半屏，兼容移动端按钮上下偏移。
        const Rect title_roi = ctx.mapper->roi("title_btn");
        auto title_hits = detail::ocr_roi(ctx, fv, title_roi);
        const std::initializer_list<std::string_view> kStartKeywords = {
            "开始游戏", "開始遊戲", "点击开始", "Start Game",
        };
        const std::initializer_list<std::string_view> kEnterKeywords = {
            "进入游戏", "進入遊戲", "点击进入", "點擊進入", "点击屏幕进入", "点击任意位置进入", "Tap to Enter",
        };
        auto sh = detail::find_ocr_any(title_hits, kStartKeywords);
        auto eh = detail::find_ocr_any(title_hits, kEnterKeywords);
        if (!sh.has_value() && !eh.has_value() && !is_blank_splash) {
            const Rect wide_title_roi = ctx.mapper->map_roi({Anchor::BottomCenter, -490.0, -340.0, 980.0, 320.0});
            const auto wide_hits = detail::ocr_roi(ctx, fv, wide_title_roi);
            sh = detail::find_ocr_any(wide_hits, kStartKeywords);
            eh = detail::find_ocr_any(wide_hits, kEnterKeywords);
        }

        if (sh.has_value()) {
            hud_streak = 0;
            res.last_stage = StartGameStage::TitleStart;
            if (now - last_action_at >= 2.2) {
                if (!clicked_start) {
                    ctx.emit_log("检测到标题界面「" + sh->text + "」，正在点击……");
                    first_start_click_at = now;
                }
                clicked_start = true;
                detail::click_hit_or(ctx, sh, ctx.mapper->point("title_start_button"));
                ++res.start_clicks;
                ctx.clock->sleep_s(1.6);
                last_action_at = ctx.clock->now_s();
            } else {
                ctx.clock->sleep_s(0.5);
            }
            continue;
        }

        if (eh.has_value()) {
            hud_streak = 0;
            res.last_stage = StartGameStage::TitleEnter;
            if (now - last_action_at >= 2.2) {
                if (!clicked_enter) {
                    ctx.emit_log("检测到「" + eh->text + "」，正在点击进入主世界……");
                }
                clicked_enter = true;
                detail::click_hit_or(ctx, eh, ctx.mapper->point("title_start_button"));
                ++res.enter_clicks;
                ctx.clock->sleep_s(2.0);
                last_action_at = ctx.clock->now_s();
            } else {
                ctx.clock->sleep_s(0.5);
            }
            continue;
        }

        // 3. 移动端纯图标 HUD 兜底：仅在非白屏/黑屏、非加载、画面细节丰富（std>=18）且已点进入（或等待>=8s）时才认可。
        const bool allow_icon_hud = !is_blank_splash && stats.center_std >= 18.0 &&
                                    (clicked_enter || (now - started) >= 8.0);
        if (allow_icon_hud && ctx.hud_probe != nullptr && ctx.hud_probe->is_idle_hud(fv, *ctx.mapper)) {
            ++hud_streak;
            if (hud_streak >= needed_hud) {
                res.success = true;
                res.last_stage = StartGameStage::ReadyHud;
                res.elapsed_s = now - started;
                res.message = "已连续确认移动端主世界 HUD 图标，进服完成";
                ctx.emit_log(res.message);
                return res;
            }
            ctx.clock->sleep_s(std::min(0.80, poll_s));
            continue;
        }
        hud_streak = 0;

        if (is_blank_splash && !splash_hint_logged) {
            splash_hint_logged = true;
            ctx.emit_log("检测到纯白/纯黑开屏画面，等待游戏加载出标题按钮……");
        }

        // 4. 更新完成重启弹窗（须先于普通更新检测，避免误判）。
        if (detail::find_ocr_any(dlg_hits, {"重新启动", "重启游戏", "需要重启", "请重启"}).has_value()) {
            res.last_stage = StartGameStage::RestartDialog;
            const auto btn = detail::find_ocr_any(dlg_hits, {"确认", "确定", "重启"});
            if (btn.has_value() && now - last_action_at >= 2.0) {
                ctx.emit_log("检测到资源更新完成重启提示，已点击确认。");
                detail::click_hit_or(ctx, btn, dlg_roi.center());
                ++res.restart_confirms;
                clicked_start = false;
                clicked_enter = false;
                last_action_at = ctx.clock->now_s();
                if (cfg.auto_relaunch && ctx.app_launcher != nullptr && !cfg.package.empty()) {
                    ctx.clock->sleep_s(3.0);
                    if (!ctx.should_stop() && ctx.app_launcher->start_app(cfg.package)) {
                        ++res.relaunches;
                        ctx.emit_log("已重新拉起游戏包体: " + cfg.package + "，继续等待进服……");
                    }
                    last_action_at = ctx.clock->now_s();
                } else {
                    ctx.clock->sleep_s(1.0);
                }
            } else {
                ctx.clock->sleep_s(poll_s);
            }
            continue;
        }

        // 5. 热更新下载确认弹窗。
        if (detail::find_ocr_any(dlg_hits, {"发现新版本", "资源更新", "需要更新", "下载更新", "更新资源"}).has_value()) {
            res.last_stage = StartGameStage::HotUpdate;
            const auto btn = detail::find_ocr_any(dlg_hits, {"确认", "确定", "立即更新", "开始下载"});
            if (btn.has_value() && now - last_action_at >= 3.0) {
                ctx.emit_log("检测到游戏内资源更新提示，已点击确认下载。");
                detail::click_hit_or(ctx, btn, dlg_roi.center());
                ++res.update_confirms;
                ctx.clock->sleep_s(1.5);
                last_action_at = ctx.clock->now_s();
            } else {
                ctx.clock->sleep_s(1.5);
            }
            continue;
        }

        // 5b. 移动端首次启动隐私/用户协议弹窗。
        if (detail::find_ocr_any(dlg_hits, {"隐私政策", "用户协议", "隐私保护"}).has_value()) {
            const auto agree = detail::find_ocr_any(dlg_hits, {"同意", "接受", "确认", "确定"});
            if (agree.has_value() && now - last_action_at >= 2.0) {
                ctx.emit_log("检测到用户协议/隐私弹窗，已点击同意。");
                detail::click_hit_or(ctx, agree, dlg_roi.center());
                ++res.popups_dismissed;
                ctx.clock->sleep_s(1.0);
                last_action_at = ctx.clock->now_s();
                continue;
            }
        }

        // 6. 手动登录弹窗守卫：命中验证码/密码登录/扫码登录（且无「欢迎进入游戏」吐司）绝不盲点！
        const Rect login_toast_roi = ctx.mapper->map_roi({Anchor::TopCenter, -260.0, 70.0, 520.0, 140.0});
        const bool is_login_modal =
            detail::find_ocr_any(dlg_hits, {"验证码", "密码登录", "扫码登录"}).has_value() &&
            !detail::find_ocr_roi(ctx, fv, login_toast_roi, {"欢迎进入游戏"}).has_value();
        if (is_login_modal) {
            res.last_stage = StartGameStage::ManualLoginGuard;
            res.login_guard_triggered = true;
            if (!login_hint_logged) {
                login_hint_logged = true;
                ctx.emit_log("检测到账号登录弹窗，已暂停点击，请手动完成登录后程序将继续自动进服。");
            }
            ctx.clock->sleep_s(poll_s);
            continue;
        }

        // 7. 进服后弹窗/游戏内公告/种星月卡每日福利清理（clicked_enter 后，或点击开始游戏 5s 后出现公告浮窗）。
        const bool check_popups = clicked_enter || (clicked_start && (now - first_start_click_at) >= 5.0);
        if (check_popups && now - last_action_at >= 1.2) {
            const auto prompt_hits = detail::ocr_roi(ctx, fv, ctx.mapper->roi("reward_prompt"));
            std::vector<std::string> combined_texts;
            combined_texts.reserve(prompt_hits.size() + dlg_hits.size());
            for (const auto& h : prompt_hits) {
                if (!h.text.empty()) combined_texts.push_back(h.text);
            }
            for (const auto& h : dlg_hits) {
                if (!h.text.empty()) combined_texts.push_back(h.text);
            }
            // 防付费误点护栏：命中购买/续费/充值/价格/开通/订阅/商城/退出等关键词时严禁任意处点击领取。
            if (!contains_any_keyword(combined_texts, blocking_overlay_forbid_keywords())) {
                const bool is_monthly_card = detail::is_monthly_card_overlay_texts(combined_texts);
                const bool has_strict_monthly_title =
                    contains_any_keyword(combined_texts, {"种星月卡每日福利"});
                std::optional<OcrHit> cont;
                for (std::string_view kw : blocking_overlay_prompt_keywords()) {
                    for (const auto& h : prompt_hits) {
                        if (h.text.find(kw) != std::string::npos) {
                            cont = h;
                            break;
                        }
                    }
                    if (cont.has_value()) break;
                }
                if (!cont.has_value()) {
                    cont = detail::find_ocr_any(prompt_hits, {"跳过", "知道了", "不再提示"});
                }
                if (cont.has_value() || has_strict_monthly_title) {
                    res.last_stage = StartGameStage::PostEntryPopup;
                    detail::click_hit_or(ctx, cont, ctx.mapper->point("reward_dismiss"));
                    ++res.popups_dismissed;
                    if (is_monthly_card) {
                        detail::emit_info(ctx, "检测到「种星月卡每日福利」弹窗，已点击领取（累计 " +
                                                   std::to_string(res.popups_dismissed) + " 个）");
                    } else {
                        detail::emit_info(ctx, "关闭进游弹窗（" + cont->text + "，累计 " +
                                                   std::to_string(res.popups_dismissed) + " 个）");
                    }
                    ctx.clock->sleep_s(0.8);
                    last_action_at = ctx.clock->now_s();
                    continue;
                }
                std::string overlay_kind;
                if (detail::dismiss_blocking_overlay_if_safe(ctx, fv, &overlay_kind)) {
                    res.last_stage = StartGameStage::PostEntryPopup;
                    ++res.popups_dismissed;
                    detail::emit_info(ctx, overlay_kind == "monthly_card"
                                               ? ("检测到「种星月卡每日福利」弹窗，已点击领取（累计 " +
                                                  std::to_string(res.popups_dismissed) + " 个）")
                                               : ("关闭进游奖励弹窗（累计 " +
                                                  std::to_string(res.popups_dismissed) + " 个）"));
                    ctx.clock->sleep_s(0.35);
                    last_action_at = ctx.clock->now_s();
                    continue;
                }
            }
            if (!is_blank_splash && ctx.vision) {
                if (const auto cx = ctx.vision->claim.find_close_x(fv, *ctx.mapper, 0.80); cx.has_value()) {
                    res.last_stage = StartGameStage::PostEntryPopup;
                    (void)ctx.touch->click(cx->x, cx->y);
                    ++res.popups_dismissed;
                    detail::emit_info(ctx, "点击关闭 X 清理进游弹窗（累计 " +
                                               std::to_string(res.popups_dismissed) + " 个）");
                    ctx.clock->sleep_s(0.8);
                    last_action_at = ctx.clock->now_s();
                    continue;
                }
            }
        }

        ctx.clock->sleep_s(poll_s);
    }

    if (ctx.should_stop()) {
        res.success = false;
        res.last_stage = StartGameStage::Stopped;
        res.elapsed_s = ctx.clock->now_s() - started;
        res.message = "已手动停止等待进游";
        return res;
    }

    // 超时未见到主世界 HUD：必须返回失败并 post_stop，阻止后续日常任务在标题/登录页误跑。
    const StartGameStage final_stage = res.last_stage;
    res.success = false;
    res.elapsed_s = ctx.clock->now_s() - started;
    res.message = std::string("等待进入主世界 HUD 超时，最后阶段=") + start_game_stage_to_string(final_stage);
    ctx.emit_log(res.message);
    res.last_stage = StartGameStage::TimedOut;
    ctx.post_stop();
    res.stop_requested = true;
    return res;
}

} // namespace petit
