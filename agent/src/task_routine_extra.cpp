#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/virtual_joystick.hpp"

namespace petit {

namespace {

bool is_submit_ready_text(std::string_view text) {
    if (text.find("兑换") == std::string_view::npos) return false;
    if (text.find("（") != std::string_view::npos || text.find("）") != std::string_view::npos) {
        return false;
    }
    for (char c : text) {
        if (std::isdigit(static_cast<unsigned char>(c)) || c == 's' || c == 'S' || c == '(' || c == ')') {
            return false;
        }
    }
    return true;
}

// 收起 Android Unity TouchScreenKeyboard 全宽白色输入条（虚拟屏贴底 y=616..720，「确定」在 (1215, 668)；
// 物理屏弹软键盘时会上移至键盘上方）。
bool dismiss_unity_keyboard_bar(TaskContext& ctx) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return false;
    auto cap = ctx.frames->capture();
    if (!cap.ok()) return false;
    const ImageView fv = cap.value.view();
    if (fv.empty()) return false;

    const Rect bottom_btn_roi = detail::map_720(*ctx.mapper, 1120, 600, 160, 120);
    if (auto hit = detail::find_ocr_roi(ctx, fv, bottom_btn_roi, {"确定", "完成", "Done"}); hit.has_value()) {
        (void)ctx.touch->click(hit->box.center().x, hit->box.center().y);
        ctx.clock->sleep_s(0.35);
        return true;
    }

    // 物理屏有软键盘遮挡时，扫描中部全宽纯白横条并在其右侧找「确定/完成」。
    if (fv.channels() >= 3) {
        const Rect scan = detail::map_720(*ctx.mapper, 100, 240, 960, 360).clamped(fv.width(), fv.height());
        const int step_y = std::max(4, static_cast<int>(std::lround(12.0 * std::max(0.25, ctx.mapper->scale()))));
        const int step_x = std::max(8, scan.w / 32);
        int white_top = -1;
        int white_bot = -1;
        for (int y = scan.y; y < scan.bottom(); y += step_y) {
            int total = 0, bright = 0;
            for (int x = scan.x; x < scan.right(); x += step_x) {
                const std::uint8_t* p = fv.ptr(x, y);
                ++total;
                if (p[0] >= 230 && p[1] >= 230 && p[2] >= 230) ++bright;
            }
            if (total > 0 && bright * 4 >= total * 3) {
                if (white_top < 0) white_top = y;
                white_bot = y + step_y;
            } else if (white_top >= 0 && (white_bot - white_top) >= step_y * 2) {
                break;
            } else {
                white_top = -1;
                white_bot = -1;
            }
        }
        if (white_top >= 0 && (white_bot - white_top) >= step_y * 2) {
            const Rect right_roi = detail::map_720(*ctx.mapper, 1100, 0, 180, 720);
            const Rect bar_btn = Rect{right_roi.x, white_top - step_y, right_roi.w, (white_bot - white_top) + step_y * 2}
                                     .clamped(fv.width(), fv.height());
            if (auto hit = detail::find_ocr_roi(ctx, fv, bar_btn, {"确定", "完成", "Done"}); hit.has_value()) {
                (void)ctx.touch->click(hit->box.center().x, hit->box.center().y);
                ctx.clock->sleep_s(0.35);
                return true;
            }
        }
    }
    return false;
}

bool is_text_input_modal_open(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Rect r = detail::map_720(mapper, 410, 220, 460, 210).clamped(frame_bgr.width(), frame_bgr.height());
    if (r.empty()) return false;
    int total = 0, warm_white = 0;
    for (int y = r.y; y < r.bottom(); y += 2) {
        for (int x = r.x; x < r.right(); x += 2) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            const int b = p[0], g = p[1], rv = p[2];
            ++total;
            if (rv >= 220 && g >= 210 && b >= 175 && rv >= b) ++warm_white;
        }
    }
    return total > 0 && (static_cast<double>(warm_white) / total >= 0.55);
}

enum class ChatPillKind {
    NormalReply,
    ChatEntry,
    Submenu,
    Exit,
    Skip,
};

ChatPillKind classify_npc_choice(std::string_view text, std::string_view target_name) {
    auto has_any = [&](const auto& list) {
        for (std::string_view kw : list) {
            if (text.find(kw) != std::string_view::npos) return true;
        }
        return false;
    };
    static constexpr std::array<std::string_view, 17> kChat = {
        "找你聊天", "我们聊天吧", "聊天吧", "和你聊聊", "聊一聊", "闲聊", "聊点什么",
        "聊聊吗", "聊聊天", "随便聊聊", "再聊聊", "陪你聊聊", "一起聊聊", "聊会儿",
        "聊两句", "说说话", "唠唠",
    };
    static constexpr std::array<std::string_view, 6> kSub = {
        "找你有点事", "有点事找你", "有事找你", "找你有事", "有事想找你", "有点事",
    };
    static constexpr std::array<std::string_view, 21> kExit = {
        "现在没事了", "没事了", "没什么事", "晚点再聊", "待会再聊", "一会儿再聊",
        "下次再聊", "下次聊", "下次再说", "改天再聊", "回头再聊", "有空再聊",
        "我想好再找你", "想好再找你", "想好了再", "先不聊了", "不打扰了",
        "再见", "先走了", "回见", "离开",
    };
    static constexpr std::array<std::string_view, 9> kSkip = {
        "送礼", "赠送", "传送", "商店", "购买", "委托", "拍照", "星海航行", "出海",
    };
    if (!target_name.empty() && text == target_name) return ChatPillKind::Skip;
    if (has_any(kSkip)) return ChatPillKind::Skip;
    if (has_any(kChat)) return ChatPillKind::ChatEntry;
    if (has_any(kSub)) return ChatPillKind::Submenu;
    if (has_any(kExit) || text == "取消") return ChatPillKind::Exit;
    return ChatPillKind::NormalReply;
}

bool is_input_trigger_reply(std::string_view text) {
    return text.find("...") != std::string_view::npos ||
           text.find("……") != std::string_view::npos ||
           text.find("自己说") != std::string_view::npos ||
           text.find("输入") != std::string_view::npos ||
           text.find("写下") != std::string_view::npos;
}

bool is_speaker_matching(const std::vector<OcrHit>& speaker_hits, std::string_view target_name) {
    if (target_name.empty() || speaker_hits.empty()) return true;
    for (const auto& h : speaker_hits) {
        if (h.text.find(target_name) != std::string::npos || target_name.find(h.text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

// ---- PetitRedeemCodes ----

RedeemCodesConfig RedeemCodesConfig::from_json(std::string_view json_text) {
    RedeemCodesConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("use_builtin"); v && v->is_bool()) {
        cfg.use_builtin = v->as_bool();
    }
    if (const auto* v = obj.find("custom_codes"); v && v->is_string()) {
        cfg.custom_codes = v->as_string();
    }
    return cfg;
}

std::vector<std::string> load_builtin_redeem_codes(const ResourceResolver* resolver) {
    std::vector<std::string> out;
    if (!resolver) return out;
    const auto path = resolver->resolve_data("redeem_codes.json");
    if (!path.has_value()) return out;

    std::ifstream ifs(*path, std::ios::binary);
    if (!ifs.is_open()) return out;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto parsed = parse_json(oss.str());
    if (!parsed.ok()) return out;

    const JsonValue* arr = nullptr;
    if (parsed.value.is_array()) {
        arr = &parsed.value;
    } else if (parsed.value.is_object()) {
        arr = parsed.value.find("codes");
    }
    if (!arr || !arr->is_array()) return out;
    for (const auto& item : arr->as_array()) {
        if (item.is_string() && !item.as_string().empty()) {
            out.push_back(item.as_string());
        } else if (item.is_object()) {
            if (const auto* cv = item.find("code"); cv && cv->is_string() && !cv->as_string().empty()) {
                out.push_back(cv->as_string());
            }
        }
    }
    return out;
}

std::vector<std::string> merge_redeem_codes(const RedeemCodesConfig& cfg, const ResourceResolver* resolver) {
    std::vector<std::string> merged;
    std::set<std::string> seen;
    auto push_code = [&](std::string code) {
        // 清理首尾空白并按大写去重，保留原始大小写提交给服务端。
        while (!code.empty() && std::isspace(static_cast<unsigned char>(code.front()))) code.erase(code.begin());
        while (!code.empty() && std::isspace(static_cast<unsigned char>(code.back()))) code.pop_back();
        if (code.empty()) return;
        std::string key = code;
        for (char& c : key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (seen.insert(key).second) {
            merged.push_back(std::move(code));
        }
    };
    if (cfg.use_builtin) {
        for (auto& c : load_builtin_redeem_codes(resolver)) push_code(std::move(c));
    }
    for (auto& c : split_keyword_list(cfg.custom_codes)) push_code(std::move(c));
    return merged;
}

RedeemCodesResult run_redeem_codes(TaskContext& ctx, const RedeemCodesConfig& cfg) {
    RedeemCodesResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }
    if (!ctx.text_input) {
        res.ok = false;
        res.message = "未挂载文本输入接口 (IInputTextProvider)";
        return res;
    }

    const std::size_t builtin_cnt = cfg.use_builtin ? load_builtin_redeem_codes(ctx.resolver).size() : 0;
    const std::size_t custom_cnt = split_keyword_list(cfg.custom_codes).size();
    const auto codes = merge_redeem_codes(cfg, ctx.resolver);
    if (codes.empty()) {
        res.ok = true;
        res.message = "无待兑换码（请开启内置码或填写自定义兑换码）";
        return res;
    }
    const int total_codes = static_cast<int>(codes.size());
    detail::emit_info(ctx, "开始批量兑换礼包码：待兑换共 " + std::to_string(total_codes) +
                               " 个（内置 " + std::to_string(builtin_cnt) +
                               " 个，自定义 " + std::to_string(custom_cnt) + " 个，已去重）");

    const double s = std::max(0.25, ctx.mapper->scale());
    const Rect modal_title_roi = detail::map_720(*ctx.mapper, 440, 140, 400, 105);       // 手机标题 y=162..185，PC y=200..230
    const Rect settings_hdr_roi = detail::map_720(*ctx.mapper, 40, 15, 220, 85);         // 「设置」+「控制/账号」
    const Rect settings_left_rail_roi = detail::map_720(*ctx.mapper, 20, 95, 100, 420);  // 手机左侧竖排胶囊导航栏
    const Rect settings_top_pill_roi = detail::map_720(*ctx.mapper, 485, 10, 315, 75);   // PC 顶部横排胶囊导航栏
    const Rect go_roi = detail::map_720(*ctx.mapper, 900, 165, 300, 145);                // 手机第 2 行「前往兑换」(941,226,227,53)
    const Rect submit_roi = detail::map_720(*ctx.mapper, 490, 405, 300, 95);             // 「兑换」/「兑换(3s)」
    const Rect result_dlg_roi = detail::map_720(*ctx.mapper, 340, 140, 600, 380);        // 位于底部 Unity 输入条 (y=616) 之上
    const Rect result_txt_roi = detail::map_720(*ctx.mapper, 380, 210, 520, 200);
    const Rect confirm_roi = detail::map_720(*ctx.mapper, 490, 405, 300, 105);
    const Rect inline_err_roi = detail::map_720(*ctx.mapper, 420, 225, 440, 68);         // 珊瑚红内联气泡 (543,239,194,48)

    auto is_modal_open = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, modal_title_roi, {"请输入兑换码", "输入兑换码"}).has_value();
    };
    auto is_in_settings = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, settings_hdr_roi, {"设置", "账号", "控制", "画面", "声音", "语言"}).has_value();
    };
    auto is_in_account = [&](const ImageView& fv) {
        return detail::find_ocr_roi(ctx, fv, settings_hdr_roi, {"账号"}).has_value() ||
               detail::find_ocr_roi(ctx, fv, go_roi, {"前往兑换"}).has_value();
    };

    bool opened_from_phone = false;
    bool opened_from_settings = false;

    // 导航至兑换码弹窗：手机 -> 设置 -> 账号 -> 前往兑换。
    auto cap = ctx.frames->capture();
    if (!cap.ok()) { res.ok = false; res.message = "截屏失败: " + cap.error; return res; }
    if (!is_modal_open(cap.value.view())) {
        if (!is_in_settings(cap.value.view())) {
            detail::emit_info(ctx, "正在打开手机菜单并进入「设置」……");
            if (!detail::open_phone_menu(ctx)) {
                res.ok = false;
                res.message = ctx.should_stop() ? "已手动停止（打开手机菜单中断）" : "无法打开手机菜单进入设置";
                return res;
            }
            opened_from_phone = true;
            auto pc = ctx.frames->capture();
            if (!pc.ok()) { res.ok = false; res.message = "截屏失败: " + pc.error; return res; }
            Point set_pt = detail::map_pt_720(*ctx.mapper, 200, 653);
            if (ctx.vision) {
                if (auto found = ctx.vision->claim.find_phone_settings(pc.value.view(), *ctx.mapper, 0.74); found) {
                    set_pt = *found;
                }
            }
            (void)ctx.touch->click(set_pt.x, set_pt.y);
            for (int poll = 0; poll < 5; ++poll) {
                if (ctx.should_stop()) { res.ok = false; res.message = "已手动停止（进入设置中断）"; return res; }
                ctx.clock->sleep_s(0.30);
                auto sc_wait = ctx.frames->capture();
                if (sc_wait.ok() && is_in_settings(sc_wait.value.view())) break;
            }
        }
        opened_from_settings = true;
        auto sc = ctx.frames->capture();
        if (!sc.ok()) { res.ok = false; res.message = "截屏失败: " + sc.error; return res; }
        if (!is_in_account(sc.value.view())) {
            detail::emit_info(ctx, "已进入设置，正在切换到「账号」页……");
            Point acct_pt = detail::map_pt_720(*ctx.mapper, 70, 436);
            bool matched_tpl = false;
            if (ctx.vision) {
                if (auto found = ctx.vision->claim.find_settings_account(sc.value.view(), settings_left_rail_roi, s, 0.72); found) {
                    acct_pt = *found;
                    matched_tpl = true;
                } else if (auto found_pc = ctx.vision->claim.find_settings_account(sc.value.view(), settings_top_pill_roi, s, 0.72); found_pc) {
                    acct_pt = *found_pc;
                    matched_tpl = true;
                }
            }
            (void)ctx.touch->click(acct_pt.x, acct_pt.y);
            bool acct_ok = false;
            for (int poll = 0; poll < 4; ++poll) {
                if (ctx.should_stop()) { res.ok = false; res.message = "已手动停止（切换账号页中断）"; return res; }
                ctx.clock->sleep_s(0.30);
                auto ac = ctx.frames->capture();
                if (ac.ok() && is_in_account(ac.value.view())) {
                    acct_ok = true;
                    break;
                }
            }
            if (!acct_ok && !matched_tpl) {
                // 兼容 PC 顶部横排设置栏回退。
                const Point pc_acct = detail::map_pt_720(*ctx.mapper, 751, 44);
                (void)ctx.touch->click(pc_acct.x, pc_acct.y);
                ctx.clock->sleep_s(0.6);
            }
        }

        auto gc = ctx.frames->capture();
        if (!gc.ok()) { res.ok = false; res.message = "截屏失败: " + gc.error; return res; }
        detail::emit_info(ctx, "正在点击「前往兑换」打开输入弹窗……");
        auto go = detail::find_ocr_roi(ctx, gc.value.view(), go_roi, {"前往兑换"});
        detail::click_hit_or(ctx, go, detail::map_pt_720(*ctx.mapper, 1054, 253));

        bool modal_ok = false;
        for (int poll = 0; poll < 5; ++poll) {
            if (ctx.should_stop()) { res.ok = false; res.message = "已手动停止（打开兑换弹窗中断）"; return res; }
            ctx.clock->sleep_s(0.30);
            cap = ctx.frames->capture();
            if (cap.ok() && is_modal_open(cap.value.view())) {
                modal_ok = true;
                break;
            }
        }
        if (!modal_ok) {
            res.ok = false;
            res.message = "未能打开兑换码输入弹窗";
            return res;
        }
        detail::emit_info(ctx, "已打开兑换码输入弹窗，开始逐个兑换");
    }

    const Point clear_pt = detail::map_pt_720(*ctx.mapper, 750, 313);
    const Point input_pt = detail::map_pt_720(*ctx.mapper, 580, 313);
    const Point submit_fb = detail::map_pt_720(*ctx.mapper, 640, 452);
    const Point confirm_fb = detail::map_pt_720(*ctx.mapper, 640, 458);

    bool stopped_by_user = false;
    bool paused_by_thermal = false;

    for (std::size_t idx = 0; idx < codes.size(); ++idx) {
        if (ctx.should_stop()) { stopped_by_user = true; break; }
        if (detail::poll_thermal_and_check_pause(ctx)) { paused_by_thermal = true; break; }
        const std::string& code = codes[idx];
        const std::string tag = "[" + std::to_string(idx + 1) + "/" + std::to_string(total_codes) + "] ";

        if (idx > 0) {
            (void)ctx.touch->click(clear_pt.x, clear_pt.y);
            ctx.clock->sleep_s(0.25);
            // 等待上一条的内联红字气泡消退，避免误判当前码。
            for (int w = 0; w < 3 && !ctx.should_stop(); ++w) {
                auto cc = ctx.frames->capture();
                if (!cc.ok() || !ClaimVision::has_redeem_inline_error_red(cc.value.view(), inline_err_roi, s)) {
                    break;
                }
                ctx.clock->sleep_s(0.25);
            }
            if (ctx.should_stop()) { stopped_by_user = true; break; }
        }
        (void)ctx.touch->click(input_pt.x, input_pt.y);
        ctx.clock->sleep_s(0.40);
        if (ctx.should_stop()) { stopped_by_user = true; break; }
        if (!ctx.text_input->input_text(code)) {
            ++res.total_attempted;
            ++res.retryable_errors;
            res.retryable_codes.push_back(code);
            const int rem = std::max(0, total_codes - res.total_attempted);
            detail::emit_warn(ctx, tag + code + " → 输入失败（待重试）｜成功 " + std::to_string(res.succeeded) +
                                       " / 已兑换或失效 " + std::to_string(res.already_or_invalid) +
                                       " / 失败待重试 " + std::to_string(res.retryable_errors) +
                                       " / 待兑换 " + std::to_string(rem));
            continue;
        }
        ctx.clock->sleep_s(0.30);
        (void)dismiss_unity_keyboard_bar(ctx);
        if (ctx.should_stop()) { stopped_by_user = true; break; }

        // 等待提交按钮无倒计时数字（最长 7.5s）。
        std::optional<OcrHit> submit_hit;
        bool logged_cd = false;
        const double wait_deadline = ctx.clock->now_s() + 7.5;
        while (ctx.clock->now_s() <= wait_deadline && !ctx.should_stop()) {
            auto sc = ctx.frames->capture();
            if (!sc.ok()) break;
            for (const auto& h : detail::ocr_roi(ctx, sc.value.view(), submit_roi)) {
                if (is_submit_ready_text(h.text)) {
                    submit_hit = h;
                    break;
                }
                if (!logged_cd && h.text.find("兑换") != std::string::npos) {
                    logged_cd = true;
                    detail::emit_info(ctx, tag + code + " 等待冷却：" + h.text);
                }
            }
            if (submit_hit.has_value()) break;
            ctx.clock->sleep_s(0.35);
        }
        if (ctx.should_stop()) { stopped_by_user = true; break; }
        detail::click_hit_or(ctx, submit_hit, submit_fb);

        // 轮询结果（最长 4.5s）：① 弹窗提示；② 内联红字提示。
        RedeemStatus status = RedeemStatus::Unknown;
        std::string detail_text;
        const double res_deadline = ctx.clock->now_s() + 4.5;
        while (ctx.clock->now_s() <= res_deadline && !ctx.should_stop()) {
            ctx.clock->sleep_s(0.35);
            auto rc = ctx.frames->capture();
            if (!rc.ok()) break;
            const ImageView fv = rc.value.view();

            const auto dlg_hits = detail::ocr_roi(ctx, fv, result_dlg_roi);
            if (detail::find_ocr_any(dlg_hits, {"兑换提示", "确认", "确定", "兑换成功"}).has_value()) {
                std::string combined;
                for (const auto& h : detail::ocr_roi(ctx, fv, result_txt_roi)) {
                    combined += h.text;
                    combined.push_back(' ');
                }
                detail_text = combined;
                status = ClaimVision::classify_redeem_result(combined);
                const auto ok_btn = detail::find_ocr_roi(ctx, fv, confirm_roi, {"确认", "确定"});
                detail::click_hit_or(ctx, ok_btn, confirm_fb);
                ctx.clock->sleep_s(0.35);
                break;
            }
            if (ClaimVision::has_redeem_inline_error_red(fv, inline_err_roi, s)) {
                std::string err_txt;
                for (const auto& h : detail::ocr_roi(ctx, fv, inline_err_roi)) {
                    err_txt += h.text;
                }
                detail_text = err_txt;
                status = ClaimVision::classify_redeem_result(err_txt);
                if (status == RedeemStatus::Unknown) {
                    status = RedeemStatus::TerminalFailed;
                }
                break;
            }
        }
        if (ctx.should_stop() && status == RedeemStatus::Unknown) {
            stopped_by_user = true;
            break;
        }

        ++res.total_attempted;
        const int rem = std::max(0, total_codes - res.total_attempted);
        auto tally = [&]() {
            return "｜成功 " + std::to_string(res.succeeded) +
                   " / 已兑换或失效 " + std::to_string(res.already_or_invalid) +
                   " / 失败待重试 " + std::to_string(res.retryable_errors) +
                   " / 待兑换 " + std::to_string(rem);
        };
        if (status == RedeemStatus::Success) {
            ++res.succeeded;
            res.succeeded_codes.push_back(code);
            detail::emit_ok(ctx, tag + code + " → 兑换成功" + tally());
        } else if (status == RedeemStatus::TerminalFailed) {
            ++res.already_or_invalid;
            res.terminal_codes.push_back(code);
            detail::emit_warn(ctx, tag + code + " → " + (detail_text.empty() ? "已兑换或失效" : detail_text) + tally());
        } else {
            ++res.retryable_errors;
            res.retryable_codes.push_back(code);
            detail::emit_warn(ctx, tag + code + " → 失败/待重试" +
                                       (detail_text.empty() ? "（未识别到结果提示）" : ("（" + detail_text + "）")) +
                                       tally());
        }
    }

    // 清理关闭兑换码弹窗（手机 (900, 177)，未关闭时兼容 PC (859, 212)）。
    if (!stopped_by_user && !paused_by_thermal) {
        if (auto ec = ctx.frames->capture(); ec.ok() && is_modal_open(ec.value.view())) {
            const Point close_modal = detail::map_pt_720(*ctx.mapper, 900, 177);
            (void)ctx.touch->click(close_modal.x, close_modal.y);
            ctx.clock->sleep_s(0.45);
            if (auto ec2 = ctx.frames->capture(); ec2.ok() && is_modal_open(ec2.value.view())) {
                const Point close_modal_pc = detail::map_pt_720(*ctx.mapper, 859, 212);
                (void)ctx.touch->click(close_modal_pc.x, close_modal_pc.y);
                ctx.clock->sleep_s(0.45);
            }
        }
        if (opened_from_settings && !ctx.should_stop()) {
            if (auto sc_exit = ctx.frames->capture(); sc_exit.ok() && is_in_settings(sc_exit.value.view())) {
                detail::click_close_x_or_fallback(ctx, sc_exit.value.view(), 0.74);
                ctx.clock->sleep_s(0.55);
            }
        }
        if (opened_from_phone && !ctx.should_stop()) {
            (void)detail::close_phone_menu(ctx);
        }
    }

    const int remaining = std::max(0, total_codes - res.total_attempted);
    std::string head = "批量兑换完成";
    if (stopped_by_user || ctx.should_stop()) {
        res.ok = false;
        head = "批量兑换已停止";
    } else if (paused_by_thermal) {
        res.ok = false;
        head = "批量兑换已温控暂停";
    }
    res.message = head + "：总计 " + std::to_string(total_codes) +
                  "，已尝试 " + std::to_string(res.total_attempted) +
                  "，成功 " + std::to_string(res.succeeded) +
                  "，已兑换或失效 " + std::to_string(res.already_or_invalid) +
                  "，失败待重试 " + std::to_string(res.retryable_errors) +
                  "，剩余待兑换 " + std::to_string(remaining);
    if (!res.succeeded_codes.empty()) {
        res.message += "｜成功码: " + detail::join_codes_preview(res.succeeded_codes);
    }
    if (!res.retryable_codes.empty()) {
        res.message += "｜待重试: " + detail::join_codes_preview(res.retryable_codes);
    }
    return res;
}

// ---- PetitNpcChat ----

NpcChatConfig NpcChatConfig::from_json(std::string_view json_text) {
    NpcChatConfig cfg{};
    if (json_text.empty()) return cfg;
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return cfg;
    const auto& obj = parsed.value;
    if (const auto* v = obj.find("target_name"); v && v->is_string()) {
        cfg.target_name = v->as_string();
    } else if (const auto* v2 = obj.find("custom_name"); v2 && v2->is_string()) {
        cfg.target_name = v2->as_string();
    }
    if (const auto* v = obj.find("rounds"); v && v->is_number()) {
        cfg.rounds = std::clamp(v->as_int(3), 0, 50);
    } else if (const auto* v2 = obj.find("max_rounds"); v2 && v2->is_number()) {
        cfg.rounds = std::clamp(v2->as_int(3), 0, 50);
    }
    if (const auto* v = obj.find("prefer_gold_choice"); v && v->is_bool()) {
        cfg.prefer_gold_choice = v->as_bool();
    }
    if (const auto* v = obj.find("nav_mode"); v && v->is_string() && !v->as_string().empty()) {
        cfg.nav_mode = v->as_string();
    }
    if (const auto* v = obj.find("use_cached_map"); v && v->is_bool()) {
        cfg.use_cached_map = v->as_bool();
    }
    if (const auto* v = obj.find("island_id"); v && v->is_string()) {
        cfg.island_id = v->as_string();
    }
    return cfg;
}

NpcChatResult run_npc_chat(TaskContext& ctx, const NpcChatConfig& cfg) {
    NpcChatResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "缺少必要依赖";
        return res;
    }
    // 严格隐私：目标名仅映射为进程内不透明 FNV-1a 键，绝不写入日志、METRIC 或 minimap_state.json。
    const std::uint64_t target_key =
        cfg.target_name.empty() ? 0ULL : nav::hash_target_key_fnv1a(cfg.target_name);
    detail::emit_info(ctx, "开始友邻聊天：目标=" +
                               std::string(cfg.target_name.empty() ? "任意附近友邻" : "已指定目标") +
                               "，计划轮数=" + (cfg.rounds > 0 ? std::to_string(cfg.rounds) : std::string("持续")) +
                               "，寻路模式=" + cfg.nav_mode);

    nav::NavSession nav;
    std::optional<VirtualJoystick> joy;
    {
        nav::NavSessionOptions opt{};
        opt.use_cached_map = cfg.use_cached_map;
        opt.island_id = cfg.island_id;
        if (nav.try_attach(ctx, "npc_chat", opt)) {
            joy.emplace(*ctx.touch, *ctx.mapper, *ctx.clock);
        }
    }
    struct NpcNavExitGuard {
        nav::NavSession& nav_ref;
        std::optional<VirtualJoystick>& joy_ref;
        ~NpcNavExitGuard() noexcept {
            if (joy_ref.has_value()) joy_ref->release_all();
            if (nav_ref.active()) {
                try {
                    nav_ref.publish_state("idle", std::nullopt, {}, true);
                } catch (...) {
                }
            }
        }
    } nav_exit_guard{nav, joy};

    auto current_tile = [&]() -> nav::TileCoord {
        const nav::Pose2D p = nav.pose();
        const int max_x = std::max(0, nav.grid().width() - 1);
        const int max_y = std::max(0, nav.grid().height() - 1);
        return nav::TileCoord{
            std::clamp(static_cast<int>(std::floor(p.x)), 0, max_x),
            std::clamp(static_cast<int>(std::floor(p.y)), 0, max_y),
        };
    };
    auto record_npc_anchor = [&]() {
        if (!nav.active()) return;
        const nav::TileCoord tile = current_tile();
        if (target_key != 0ULL) {
            nav::remember_session_anchor(nav.island_id(), target_key, tile);
        }
        nav.notify_event_completed();
        nav.publish_state("npc_chat", tile, {}, false);
    };
    auto detect_talk_prompt = [&](const ImageView& frame_view) -> std::optional<OcrHit> {
        const auto near_hits = detail::ocr_roi(ctx, frame_view, ctx.mapper->roi("pickup_prompt"));
        if (!cfg.target_name.empty()) {
            for (const auto& h : near_hits) {
                if (h.text.find(cfg.target_name) != std::string::npos) {
                    return h;
                }
            }
        }
        return detail::find_ocr_any(near_hits, {"交谈", "对话", "聊天"});
    };

    const Rect speaker_roi = detail::map_720(*ctx.mapper, 330, 488, 250, 52);
    const Rect choice_roi = ctx.mapper->roi("dialogue_choice");
    const Rect modal_btns_roi = detail::map_720(*ctx.mapper, 380, 450, 520, 85);
    const Point cont_pt = ctx.mapper->point("dialogue_continue");

    int nav_failures = 0;
    int empty_choice_streak = 0;
    int no_chat_entry_streak = 0;
    bool in_chat_round = false;
    bool progressed_after_choice = false;
    std::string last_reply_text;
    double last_reply_t = -1e9;
    std::set<std::string> avoided_replies;
    std::set<std::pair<int, int>> tried_building_tiles;
    bool pre_approached_session_anchor = false;
    double round_started = ctx.clock->now_s();

    while (!ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
            break;
        }
        if (ctx.clock->now_s() - round_started > cfg.round_timeout_s) {
            res.message = "单轮 NPC 对话超时，停止";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();

        // 1. 拦截自由文本输入弹窗：点「取消」并把 12s 内刚点的回复加入避让表。
        if (is_text_input_modal_open(fv, *ctx.mapper)) {
            auto cancel = detail::find_ocr_roi(ctx, fv, modal_btns_roi, {"取消"});
            if (cancel.has_value()) {
                detail::click_hit_or(ctx, cancel, cancel->box.center());
                ++res.text_modals_cancelled;
                if (!last_reply_text.empty() && (now - last_reply_t) <= 12.0) {
                    avoided_replies.insert(last_reply_text);
                    // 严格隐私：不回显 OCR 原始选项文本，避免无 target_name 或识别偏差时泄露名称胶囊。
                    detail::emit_warn(ctx, "拦截自由输入弹窗并取消，已加入避让选项");
                } else {
                    detail::emit_warn(ctx, "拦截自由输入弹窗并点击取消");
                }
                ctx.clock->sleep_s(0.45);
                continue;
            }
        }

        // 2. 已有对话或选项胶囊。
        const bool has_bubble = DialogueDetector::has_cream_bubble_body(fv, *ctx.mapper);
        const auto dhit = ctx.dialogue ? ctx.dialogue->detect(fv, *ctx.mapper) : std::nullopt;
        const auto choice_ocr = detail::ocr_roi(ctx, fv, choice_roi);

        if (has_bubble && !is_speaker_matching(detail::ocr_roi(ctx, fv, speaker_roi), cfg.target_name)) {
            // 误入非目标友邻对话：寻找退出胶囊。
            bool exited = false;
            for (const auto& h : choice_ocr) {
                if (classify_npc_choice(h.text, cfg.target_name) == ChatPillKind::Exit) {
                    detail::click_hit_or(ctx, h, h.box.center());
                    exited = true;
                    break;
                }
            }
            if (!exited) {
                (void)ctx.touch->click(cont_pt.x, cont_pt.y);
            }
            ctx.clock->sleep_s(0.45);
            continue;
        }

        if ((dhit.has_value() && dhit->kind == DialogueKind::Choice) ||
            (has_bubble && !choice_ocr.empty())) {
            if (choice_ocr.empty()) {
                ++empty_choice_streak;
                if (empty_choice_streak >= 3) {
                    res.message = "连续 3 次选项胶囊 OCR 为空，停止";
                    break;
                }
                ctx.clock->sleep_s(0.35);
                continue;
            }
            empty_choice_streak = 0;

            std::optional<OcrHit> chat_opt, sub_opt, exit_opt, normal_opt;
            for (const auto& h : choice_ocr) {
                const ChatPillKind k = classify_npc_choice(h.text, cfg.target_name);
                if (k == ChatPillKind::ChatEntry && !chat_opt) chat_opt = h;
                else if (k == ChatPillKind::Submenu && !sub_opt) sub_opt = h;
                else if (k == ChatPillKind::Exit && !exit_opt) exit_opt = h;
                else if (k == ChatPillKind::NormalReply) {
                    if (avoided_replies.count(h.text) > 0 || is_input_trigger_reply(h.text)) continue;
                    if (!normal_opt) normal_opt = h;
                }
            }

            // 若刚完成一轮聊天回到主菜单（重现 chat/submenu），轮次 +1。
            if (in_chat_round && progressed_after_choice && (chat_opt || sub_opt)) {
                ++res.rounds_completed;
                in_chat_round = false;
                progressed_after_choice = false;
                round_started = now;
                pre_approached_session_anchor = false;
                tried_building_tiles.clear();
                record_npc_anchor();
                detail::emit_ok(ctx, "已完成第 " + std::to_string(res.rounds_completed) +
                                         (cfg.rounds > 0 ? ("/" + std::to_string(cfg.rounds)) : "") + " 轮聊天");
                if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
                    if (exit_opt) {
                        detail::click_hit_or(ctx, exit_opt, exit_opt->box.center());
                    }
                    break;
                }
            }

            if (chat_opt) {
                detail::click_hit_or(ctx, chat_opt, chat_opt->box.center());
                in_chat_round = true;
                progressed_after_choice = false;
                no_chat_entry_streak = 0;
            } else if (sub_opt) {
                detail::click_hit_or(ctx, sub_opt, sub_opt->box.center());
                no_chat_entry_streak = 0;
            } else if (in_chat_round && normal_opt) {
                detail::click_hit_or(ctx, normal_opt, normal_opt->box.center());
                last_reply_text = normal_opt->text;
                last_reply_t = now;
                progressed_after_choice = true;
            } else if (exit_opt) {
                ++no_chat_entry_streak;
                detail::click_hit_or(ctx, exit_opt, exit_opt->box.center());
                if (no_chat_entry_streak >= 2) {
                    res.message = "连续 2 轮菜单无聊天入口，结束";
                    break;
                }
            } else {
                // 保底点击首项（prefer_gold_choice 时 DialogueDetector 已将金色胶囊排第一）。
                const Point pt = (cfg.prefer_gold_choice && dhit.has_value() && !dhit->box.empty())
                                     ? dhit->box.center()
                                     : choice_ocr.front().box.center();
                (void)ctx.touch->click(pt.x, pt.y);
                progressed_after_choice = true;
            }
            ctx.clock->sleep_s(0.48);
            continue;
        }

        if (dhit.has_value()) {
            (void)ctx.touch->click(cont_pt.x, cont_pt.y);
            if (in_chat_round) progressed_after_choice = true;
            ctx.clock->sleep_s(0.45);
            continue;
        }

        if (has_bubble) {
            // 可能是三圆点等待，轻等不盲点。
            ctx.clock->sleep_s(0.35);
            continue;
        }

        // 3. 尝试点击面前交互胶囊进入对话。
        const std::optional<OcrHit> talk_hit = detect_talk_prompt(fv);
        if (talk_hit.has_value()) {
            pre_approached_session_anchor = false;
            tried_building_tiles.clear();
            record_npc_anchor();
            detail::click_hit_or(ctx, talk_hit, ctx.mapper->point("interact_button"));
            ctx.clock->sleep_s(0.65);
            continue;
        }

        // 4. 附近未发现 NPC：nav_mode=="auto" 时优先做有界 A* 预接近，再回退信标寻路（连败 2 次终止）。
        if (cfg.nav_mode == "nearby_only") {
            res.message = "nearby_only 模式下附近未找到目标友邻";
            break;
        }
        if (nav.active() && joy.has_value()) {
            nav.poll_overrides();
            const nav::Pose2D pose = nav.pose();
            std::optional<nav::TileCoord> anchor =
                (target_key != 0ULL) ? nav::lookup_session_anchor(nav.island_id(), target_key) : std::nullopt;
            bool using_building_hint = false;
            if (anchor.has_value()) {
                if (pre_approached_session_anchor) {
                    anchor.reset();
                }
            } else {
                const auto bldg = nav.find_nearest_building_approach_tile(current_tile());
                if (bldg.has_value() &&
                    tried_building_tiles.count({bldg->gx, bldg->gy}) == 0 &&
                    std::hypot(bldg->center_x() - pose.x, bldg->center_y() - pose.y) > 2.5) {
                    anchor = bldg;
                    using_building_hint = true;
                }
            }

            if (anchor.has_value() &&
                std::hypot(anchor->center_x() - pose.x, anchor->center_y() - pose.y) > 2.0) {
                if (using_building_hint) {
                    tried_building_tiles.insert({anchor->gx, anchor->gy});
                } else {
                    pre_approached_session_anchor = true;
                }
                std::vector<nav::TileCoord> path = nav.plan_path_to(*anchor);
                if (path.empty() && nav.maybe_reprobe(ctx, nav.is_stalled(), /*target_missing=*/true)) {
                    path = nav.plan_path_to(*anchor);
                }
                if (!path.empty() && !ctx.should_stop()) {
                    constexpr int kMaxPreApproachSteps = 6;
                    constexpr int kChunkSteps = 2;
                    Image step_prev = std::move(cap.value);
                    Image step_cur;
                    std::optional<OcrHit> pre_talk;
                    for (int taken = 0;
                         taken < kMaxPreApproachSteps && !ctx.should_stop() &&
                         !detail::poll_thermal_and_check_pause(ctx);
                         taken += kChunkSteps) {
                        const int budget = std::min(kChunkSteps, kMaxPreApproachSteps - taken);
                        const bool reached = nav.step_along_path(
                            ctx, *joy, step_prev, step_cur, path, budget, "npc_approach");
                        if (!step_cur.empty()) {
                            pre_talk = detect_talk_prompt(step_cur.view());
                            step_prev = std::move(step_cur);
                            step_cur = {};
                            if (pre_talk.has_value()) break;
                        }
                        if (reached || nav.is_stalled()) break;
                    }
                    round_started = ctx.clock->now_s();
                    if (ctx.should_stop() || (ctx.thermal && ctx.thermal->should_pause())) {
                        break;
                    }
                    if (pre_talk.has_value()) {
                        pre_approached_session_anchor = false;
                        tried_building_tiles.clear();
                        record_npc_anchor();
                        detail::click_hit_or(ctx, pre_talk, ctx.mapper->point("interact_button"));
                        ctx.clock->sleep_s(0.65);
                        continue;
                    }
                    (void)nav.maybe_reprobe(ctx, nav.is_stalled(), /*target_missing=*/false);
                }
            }
            if (ctx.should_stop()) break;
        }

        AutoNavigateConfig ncfg{};
        ncfg.target_name = cfg.target_name;
        ncfg.timeout_s = cfg.nav_timeout_s;
        ++res.nav_attempts;
        detail::emit_info(ctx, "附近未找到目标友邻，启动第 " + std::to_string(res.nav_attempts) + " 次信标寻路……");
        const auto nres = nav.active() ? run_auto_navigate_with_nav(ctx, ncfg, &nav)
                                       : run_auto_navigate(ctx, ncfg);
        round_started = ctx.clock->now_s(); // 寻路耗时不挤占单轮对话超时
        if (!nres.arrived) {
            ++nav_failures;
            const bool msg_has_target = !cfg.target_name.empty() &&
                                        nres.message.find(cfg.target_name) != std::string::npos;
            detail::emit_warn(ctx, "信标寻路未到达（连续失败 " + std::to_string(nav_failures) + "/2）" +
                                       (msg_has_target ? std::string{} : ("：" + nres.message)));
            if (nav_failures >= 2) {
                res.ok = false;
                res.message = "连续 2 次信标寻路未到达友邻附近，停止";
                break;
            }
        } else {
            nav_failures = 0;
            pre_approached_session_anchor = false;
            tried_building_tiles.clear();
        }
        ctx.clock->sleep_s(0.5);
    }

    if (ctx.should_stop()) {
        res.ok = false;
        res.message = "已手动停止，完成 " + std::to_string(res.rounds_completed) + " 轮";
    } else if (ctx.thermal && ctx.thermal->should_pause()) {
        res.ok = false;
        res.message = "温控暂停，完成 " + std::to_string(res.rounds_completed) + " 轮";
    } else if (res.message.empty()) {
        res.message = "完成 " + std::to_string(res.rounds_completed) + " 轮";
    }
    return res;
}

} // namespace petit
