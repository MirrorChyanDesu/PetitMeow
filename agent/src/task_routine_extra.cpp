#include "petit/tasks_v2.hpp"
#include "task_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "petit/exploration_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/resident_catalog.hpp"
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
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            out.push_back(c);
        }
    }
    return out;
}

bool ends_with_sv(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool starts_with_sv(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

// 归一化回复文案用于去重/避坑记忆（兼容 PaddleOCR 偶发丢失末尾省略号或标点）。
std::string normalize_reply_key(std::string_view text) {
    std::string s = compact_ascii_ws(text);
    static constexpr std::array<std::string_view, 10> kTailPunct = {
        "……", "…", ".", ",", "，", "。", "！", "？", "!", "?",
    };
    bool stripped = true;
    while (stripped && !s.empty()) {
        stripped = false;
        for (std::string_view p : kTailPunct) {
            if (ends_with_sv(s, p)) {
                s.resize(s.size() - p.size());
                stripped = true;
                break;
            }
        }
    }
    return s;
}

bool is_cjk_3b(const unsigned char* p) noexcept {
    const std::uint32_t cp = (static_cast<std::uint32_t>(p[0] & 0x0Fu) << 12) |
                             (static_cast<std::uint32_t>(p[1] & 0x3Fu) << 6) |
                             static_cast<std::uint32_t>(p[2] & 0x3Fu);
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

// 友邻名匹配：优先走 resident_catalog.hpp 的 4 对双向异体字别名；对 >=3 字纯中文名兼容首尾 2 字 OCR 轻度残缺。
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

bool contains_any_kw(std::string_view compact, const std::initializer_list<std::string_view>& kws) {
    for (std::string_view kw : kws) {
        if (!kw.empty() && compact.find(kw) != std::string_view::npos) return true;
    }
    return false;
}

ChatPillKind classify_npc_choice(std::string_view text, std::string_view target_name) {
    const std::string compact = compact_ascii_ws(text);
    if (compact.empty()) return ChatPillKind::Skip;

    auto has_any = [&](const auto& list) {
        for (std::string_view kw : list) {
            if (!kw.empty() && compact.find(kw) != std::string::npos) return true;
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
    static constexpr std::array<std::string_view, 21> kSkip = {
        "送礼", "赠礼", "赠送", "去星空街市", "传送", "购买", "商店", "充值", "兑换",
        "委托", "帮忙", "拍照", "合影", "邀约", "装扮", "搬家", "管理", "浇水",
        "星海航行", "出海", "唤舟",
    };
    // 过滤淡入淡出重叠帧中混入大世界交互胶囊的友邻名（含双向别名）。
    if (!target_name.empty()) {
        for (const auto& cand : nav::resident_name_candidates(target_name)) {
            if (compact == cand) return ChatPillKind::Skip;
        }
    }
    if (has_any(kSkip)) return ChatPillKind::Skip;
    if (has_any(kExit) || compact == "取消") return ChatPillKind::Exit;
    if (has_any(kChat)) return ChatPillKind::ChatEntry;
    if (has_any(kSub)) return ChatPillKind::Submenu;
    return ChatPillKind::NormalReply;
}

bool is_input_trigger_reply(std::string_view text) {
    const std::string compact = compact_ascii_ws(text);
    if (compact.empty()) return false;
    if (ends_with_sv(compact, "……") || ends_with_sv(compact, "…") || ends_with_sv(compact, "...")) {
        return true;
    }
    static constexpr std::string_view kInputTriggers[] = {
        "自己说", "输入", "写下", "我想输入", "自己写",
        // 家族 A：首次询问个人偏好（实机已确认书籍/动画/电影等触发「请输入」）。
        "最近看过", "最近听过", "最近玩过", "最近吃过", "最近喝过", "最近读过",
        "最近追过", "最近去过", "最近逛过", "最近买过", "最近做过", "最近学过",
        "最近爱上", "最近迷上", "最近在看", "最近在听", "最近在玩", "最近在读",
        "最近在追", "最近在学",
        // 家族 B：复核已有记忆时的改写入口（如「最近有听其他歌曲」「我喜欢喝其他饮料」）。
        "其他歌曲", "其他音乐", "其他饮料", "其他饮品", "其他食物", "其他美食",
        "其他甜品", "其他水果", "其他电影", "其他书籍", "其他书", "其他动画",
        "其他动漫", "其他番", "其他剧", "其他游戏", "其他运动", "其他爱好",
        "其他颜色", "其他动物", "其他宠物", "其他地方",
        "有听其他", "有看其他", "有玩其他", "有吃其他", "有喝其他",
        "喜欢喝其他", "喜欢吃其他", "喜欢看其他", "喜欢听其他", "喜欢玩其他",
        "最近换了", "换一个", "改一下",
    };
    for (std::string_view kw : kInputTriggers) {
        if (!kw.empty() && compact.find(kw) != std::string::npos) return true;
    }
    return false;
}

// 家族 B 复核已有记忆时的非输入确认答复（如「对，我听了」「对，我喜欢」）。
bool is_memory_confirm_reply(std::string_view text) {
    const std::string compact = compact_ascii_ws(text);
    if (compact.empty()) return false;
    static constexpr std::string_view kConfirm[] = {
        "对，我", "对,我", "对啊", "是的", "没错", "还是喜欢", "一直喜欢",
    };
    for (std::string_view kw : kConfirm) {
        if (!kw.empty() && compact.find(kw) != std::string::npos) return true;
    }
    return false;
}

// 家族 A 首次询问偏好时的安全否定/暂缓答复（如「最近没看书」「暂时没有」）。
bool is_decline_no_input_reply(std::string_view text) {
    const std::string compact = compact_ascii_ws(text);
    if (compact.empty()) return false;
    const std::string key = normalize_reply_key(compact);
    static constexpr std::string_view kExact[] = {
        "没有", "没", "无", "还没有", "都没有", "都没看", "都没听", "都没玩", "不确定", "随便", "都行",
    };
    for (std::string_view ex : kExact) {
        if (key == ex) return true;
    }
    static constexpr std::string_view kSub[] = {
        "没看", "没听", "没玩", "没吃", "没喝", "没读", "没追", "没去", "没逛", "没买", "没做", "没学",
        "暂时没有", "没有什么", "没有特别", "没有喜欢", "没什么", "还没",
        "想不起", "记不清", "记不得", "说不上", "不太清楚", "不知道",
        "不怎么", "不太看", "不太听", "不太玩", "不太吃", "不太喝", "不太喜欢",
        "平时不", "不爱看", "不爱听", "不爱吃", "不爱喝", "都不", "保密", "是秘密",
    };
    for (std::string_view kw : kSub) {
        if (!kw.empty() && compact.find(kw) != std::string::npos) return true;
    }
    return false;
}

// 优先选择不会触发自由输入弹窗的普通回复：排除避让与触发词 -> 优先记忆确认 -> 优先否定暂缓 -> 其余首项。
std::optional<OcrHit> choose_best_normal_reply(const std::vector<OcrHit>& normal_hits,
                                               const std::set<std::string>& avoided_keys) {
    std::vector<const OcrHit*> safe;
    safe.reserve(normal_hits.size());
    for (const auto& h : normal_hits) {
        const std::string key = normalize_reply_key(h.text);
        if (!key.empty() && avoided_keys.count(key) > 0) continue;
        if (is_input_trigger_reply(h.text)) continue;
        safe.push_back(&h);
    }
    if (safe.empty()) return std::nullopt;
    for (const OcrHit* h : safe) {
        if (is_memory_confirm_reply(h->text)) return *h;
    }
    for (const OcrHit* h : safe) {
        if (is_decline_no_input_reply(h->text)) return *h;
    }
    return *safe.front();
}

enum class SpeakerCheckResult {
    Match,
    Other,
    Unknown,
};

constexpr std::array<std::string_view, 24> kKnownResidentCatalog = {
    "云果", "绵朵莉", "棉朵莉", "幻雪", "伊佐奇", "多杰朗", "蛮蛮",
    "热贝尔", "热贝儿", "鹤玉", "萨飞里", "萨菲里", "哈佩诺", "缇卡", "媞卡",
    "纳蕾娜", "巴彦", "艾莎莎尼", "莫白", "格连", "墨尔斯", "西薇", "阿莱", "谷多曼",
};

// 校验对话气泡名牌：空或无法辨识保持兼容 (Unknown)，仅明确识出非目标友邻时返回 Other。
SpeakerCheckResult classify_dialogue_speaker(const std::vector<OcrHit>& speaker_hits,
                                             std::string_view target_name) {
    if (target_name.empty() || speaker_hits.empty()) return SpeakerCheckResult::Unknown;

    for (const auto& h : speaker_hits) {
        if (matches_resident_name_fuzzy(h.text, target_name)) {
            return SpeakerCheckResult::Match;
        }
    }

    const auto target_cands = nav::resident_name_candidates(target_name);
    auto is_in_targets = [&](std::string_view known) {
        for (const auto& c : target_cands) {
            if (c == known) return true;
        }
        return false;
    };
    for (const auto& h : speaker_hits) {
        const std::string compact = compact_ascii_ws(h.text);
        for (std::string_view known : kKnownResidentCatalog) {
            if (!is_in_targets(known) && compact.find(known) != std::string::npos) {
                return SpeakerCheckResult::Other;
            }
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
    std::vector<std::string_view> cjk_chars;
    for (const auto& h : speaker_hits) {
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
        bool is_ui_lbl = false;
        for (std::string_view lbl : kNonSpeakerLabels) {
            if (cleaned == lbl) {
                is_ui_lbl = true;
                break;
            }
        }
        if (is_ui_lbl) continue;

        if (split_pure_cjk_chars(cleaned, cjk_chars) && cjk_chars.size() >= 2 && cjk_chars.size() <= 5) {
            return SpeakerCheckResult::Other;
        }
        int ascii_alpha = 0;
        bool all_ident = cleaned.size() >= 3 && cleaned.size() <= 32;
        for (char c : cleaned) {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (std::isalpha(uc)) {
                ++ascii_alpha;
            } else if (!std::isdigit(uc) && c != '_' && c != '-') {
                all_ident = false;
                break;
            }
        }
        if (all_ident && ascii_alpha >= 3) {
            return SpeakerCheckResult::Other;
        }
    }
    return SpeakerCheckResult::Unknown;
}

std::optional<OcrHit> find_modal_cancel_hit(TaskContext& ctx, const ImageView& fv, const Rect& modal_btns_roi) {
    for (const auto& h : detail::ocr_roi(ctx, fv, modal_btns_roi)) {
        const std::string compact = compact_ascii_ws(h.text);
        if (compact.find("取消") != std::string::npos &&
            compact.find("取消寻找") == std::string::npos &&
            compact.find("取消追踪") == std::string::npos) {
            return h;
        }
    }
    return std::nullopt;
}

bool boxes_nearly_same(const Rect& a, const Rect& b) noexcept {
    return std::abs(a.x - b.x) <= 6 && std::abs(a.y - b.y) <= 6 &&
           std::abs(a.w - b.w) <= 8 && std::abs(a.h - b.h) <= 8;
}

// 退出阶段硬超时（上限 10s）+ 连续点击同一按钮上限 3 次 + 总退出点击上限 4 次，避免无限循环盲点。
bool wait_dialogue_exit(TaskContext& ctx,
                        const Rect& choice_roi,
                        const Rect& modal_btns_roi,
                        const Point& cont_pt,
                        std::string_view target_name,
                        std::optional<Rect> initial_exit_box = std::nullopt,
                        double timeout_s = 3.5) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return false;
    const double start_at = ctx.clock->now_s();
    const double base_timeout = std::max(0.0, timeout_s);
    double deadline = start_at + base_timeout;
    const double hard_deadline = start_at + std::max(base_timeout, std::min(10.0, base_timeout * 3.0));

    constexpr int kMaxExitClicks = 4;
    constexpr int kMaxConsecutiveSameClicks = 3;
    constexpr int kMaxEmptyPillRetries = 3;
    constexpr int kExitConfirmFrames = 4;

    int absent_frames = 0;
    int exit_clicks = initial_exit_box.has_value() ? 1 : 0;
    int same_click_streak = initial_exit_box.has_value() ? 1 : 0;
    int last_click_kind = initial_exit_box.has_value() ? 1 : 0; // 1=exit, 2=cancel
    Rect last_click_box = initial_exit_box.value_or(Rect{});
    double last_click_t = initial_exit_box.has_value() ? start_at : -1e9;
    int empty_pill_retries = 0;

    while (!ctx.should_stop()) {
        const double now = ctx.clock->now_s();
        if (now >= deadline || now >= hard_deadline) return false;

        auto cap = ctx.frames->capture();
        if (!cap.ok()) return false;
        const ImageView fv = cap.value.view();

        const bool has_bubble = DialogueDetector::has_cream_bubble_body(fv, *ctx.mapper);
        const auto dhit = ctx.dialogue ? ctx.dialogue->detect(fv, *ctx.mapper) : std::nullopt;
        const auto pills = has_bubble ? DialogueDetector::find_choice_pills(fv, *ctx.mapper) : std::vector<Rect>{};
        const bool waiting_dots = has_bubble && ctx.dialogue && ctx.dialogue->has_waiting_dots(fv, *ctx.mapper);
        const auto choice_ocr = (has_bubble || dhit.has_value())
                                    ? detail::ocr_roi(ctx, fv, choice_roi)
                                    : std::vector<OcrHit>{};
        if (ctx.should_stop()) return false;

        const bool in_dialogue = has_bubble || dhit.has_value() || !pills.empty() || !choice_ocr.empty();
        if (in_dialogue) {
            absent_frames = 0;
            if (!pills.empty() && choice_ocr.empty()) {
                if (++empty_pill_retries > kMaxEmptyPillRetries) return false;
                ctx.clock->sleep_s(0.22);
                continue;
            }
            empty_pill_retries = 0;

            std::optional<OcrHit> exit_opt;
            for (const auto& h : choice_ocr) {
                if (classify_npc_choice(h.text, target_name) == ChatPillKind::Exit) {
                    exit_opt = h;
                    break;
                }
            }
            const double click_now = ctx.clock->now_s();
            if (exit_opt.has_value() && (click_now - last_click_t) >= 0.45) {
                const bool same = (last_click_kind == 1 && boxes_nearly_same(last_click_box, exit_opt->box));
                const int next_streak = same ? (same_click_streak + 1) : 1;
                if (exit_clicks >= kMaxExitClicks || next_streak > kMaxConsecutiveSameClicks) {
                    return false;
                }
                ++exit_clicks;
                last_click_kind = 1;
                last_click_box = exit_opt->box;
                same_click_streak = next_streak;
                last_click_t = click_now;
                detail::click_hit_or(ctx, exit_opt, exit_opt->box.center());
                ctx.clock->sleep_s(0.45);
                deadline = std::min(hard_deadline, std::max(deadline, ctx.clock->now_s() + 1.5));
                continue;
            }
            if (choice_ocr.empty() && pills.empty() && !waiting_dots && (has_bubble || dhit.has_value())) {
                (void)ctx.touch->click(cont_pt.x, cont_pt.y);
                ctx.clock->sleep_s(0.42);
                continue;
            }
            ctx.clock->sleep_s(waiting_dots ? 0.25 : 0.22);
            continue;
        }

        empty_pill_retries = 0;
        if (is_text_input_modal_open(fv, *ctx.mapper)) {
            const auto cancel = find_modal_cancel_hit(ctx, fv, modal_btns_roi);
            if (ctx.should_stop()) return false;
            if (cancel.has_value()) {
                absent_frames = 0;
                const double click_now = ctx.clock->now_s();
                if ((click_now - last_click_t) >= 0.45) {
                    const bool same = (last_click_kind == 2 && boxes_nearly_same(last_click_box, cancel->box));
                    const int next_streak = same ? (same_click_streak + 1) : 1;
                    if (exit_clicks >= kMaxExitClicks || next_streak > kMaxConsecutiveSameClicks) {
                        return false;
                    }
                    ++exit_clicks;
                    last_click_kind = 2;
                    last_click_box = cancel->box;
                    same_click_streak = next_streak;
                    last_click_t = click_now;
                    detail::click_hit_or(ctx, cancel, cancel->box.center());
                    ctx.clock->sleep_s(0.45);
                    deadline = std::min(hard_deadline, std::max(deadline, ctx.clock->now_s() + 1.5));
                } else {
                    ctx.clock->sleep_s(0.22);
                }
                continue;
            }
        }

        if (ctx.hud_probe && ctx.hud_probe->is_idle_hud(fv, *ctx.mapper)) {
            return true;
        }
        if (++absent_frames >= kExitConfirmFrames) {
            return true;
        }
        ctx.clock->sleep_s(0.22);
    }
    return false;
}

bool parse_int_from_json_value(const JsonValue* v, int& out) {
    if (v == nullptr) return false;
    if (v->is_number()) {
        out = v->as_int(out);
        return true;
    }
    if (v->is_string()) {
        const std::string trimmed = trim_ascii_ws(v->as_string());
        if (trimmed.empty()) return false;
        int parsed = 0;
        const auto [ptr, ec] = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
        if (ec == std::errc{} && ptr == trimmed.data() + trimmed.size()) {
            out = parsed;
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

    if (const auto* v = obj.find("target_preset"); v && v->is_string()) {
        cfg.target_preset = trim_ascii_ws(v->as_string());
    }
    std::string explicit_target;
    if (const auto* v = obj.find("target_name"); v && v->is_string()) {
        explicit_target = trim_ascii_ws(v->as_string());
    }
    if (explicit_target.empty()) {
        if (const auto* v2 = obj.find("custom_name"); v2 && v2->is_string()) {
            explicit_target = trim_ascii_ws(v2->as_string());
        }
    }
    if (explicit_target.empty()) {
        if (const auto* v3 = obj.find("npc_name"); v3 && v3->is_string()) {
            explicit_target = trim_ascii_ws(v3->as_string());
        }
    }
    cfg.target_name = !explicit_target.empty() ? explicit_target : cfg.target_preset;

    int parsed_rounds = cfg.rounds;
    if (parse_int_from_json_value(obj.find("rounds"), parsed_rounds)) {
        cfg.rounds = std::clamp(parsed_rounds, 0, 50);
    } else if (parse_int_from_json_value(obj.find("max_rounds"), parsed_rounds)) {
        cfg.rounds = std::clamp(parsed_rounds, 0, 50);
    }
    if (const auto* v = obj.find("prefer_gold_choice"); v && v->is_bool()) {
        cfg.prefer_gold_choice = v->as_bool();
    }
    if (const auto* v = obj.find("nav_mode"); v && v->is_string()) {
        const std::string mode = trim_ascii_ws(v->as_string());
        if (!mode.empty()) cfg.nav_mode = mode;
    }
    if (const auto* v = obj.find("nav_timeout_s"); v && v->is_number()) {
        cfg.nav_timeout_s = std::clamp(v->as_double(65.0), 15.0, 600.0);
    }
    if (const auto* v = obj.find("round_timeout_s"); v && v->is_number()) {
        cfg.round_timeout_s = std::clamp(v->as_double(90.0), 15.0, 600.0);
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

    const std::string custom_trimmed = trim_ascii_ws(cfg.target_name);
    const std::string preset_trimmed = trim_ascii_ws(cfg.target_preset);
    const std::string effective_target = !custom_trimmed.empty() ? custom_trimmed : preset_trimmed;

    // 严格隐私：目标名仅映射为进程内不透明 FNV-1a 键，绝不写入日志、METRIC 或 minimap_state.json。
    const std::uint64_t target_key =
        effective_target.empty() ? 0ULL : nav::hash_target_key_fnv1a(effective_target);
    detail::emit_info(ctx, "开始友邻聊天：目标=" +
                               std::string(effective_target.empty() ? "任意附近友邻" : "已指定目标") +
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
        if (ctx.should_stop()) return std::nullopt;
        if (!effective_target.empty()) {
            for (const auto& h : near_hits) {
                const ChatPillKind ck = classify_npc_choice(h.text, "");
                if (ck == ChatPillKind::ChatEntry || ck == ChatPillKind::Submenu || ck == ChatPillKind::Exit) {
                    continue;
                }
                if (matches_resident_name_fuzzy(h.text, effective_target)) {
                    return h;
                }
            }
            if (classify_dialogue_speaker(near_hits, effective_target) != SpeakerCheckResult::Other) {
                if (auto generic_hit = detail::find_ocr_any(near_hits, {"交谈", "对话", "聊天"}); generic_hit.has_value()) {
                    return generic_hit;
                }
            }
        } else {
            if (auto generic_hit = detail::find_ocr_any(near_hits, {"交谈", "对话", "聊天"}); generic_hit.has_value()) {
                return generic_hit;
            }
        }

        // 阴影背景导致 pickup_prompt 整体 OCR 漏检时，扫描深色交互胶囊逐框局部 OCR 兜底。
        const auto dark_pills = PickupDetector::detect_dark_interact_pills(frame_view, *ctx.mapper);
        const double s = std::max(0.25, ctx.mapper->scale());
        const int pad_x = std::max(2, static_cast<int>(std::lround(6.0 * s)));
        const int pad_y = std::max(2, static_cast<int>(std::lround(4.0 * s)));
        for (const Rect& pill : dark_pills) {
            if (ctx.should_stop()) return std::nullopt;
            const Rect padded = Rect{pill.x - pad_x, pill.y - pad_y, pill.w + 2 * pad_x, pill.h + 2 * pad_y}
                                    .clamped(frame_view.width(), frame_view.height());
            auto pill_hits = detail::ocr_roi(ctx, frame_view, padded);
            if (ctx.should_stop()) return std::nullopt;
            if (pill_hits.empty()) continue;
            std::sort(pill_hits.begin(), pill_hits.end(), [](const OcrHit& a, const OcrHit& b) {
                return (a.box.y != b.box.y) ? (a.box.y < b.box.y) : (a.box.x < b.box.x);
            });
            std::string combined;
            for (const auto& h : pill_hits) {
                combined += trim_ascii_ws(h.text);
            }
            const std::string compact = compact_ascii_ws(combined);
            if (compact.empty()) continue;
            const ChatPillKind ck = classify_npc_choice(compact, "");
            if (ck == ChatPillKind::ChatEntry || ck == ChatPillKind::Submenu || ck == ChatPillKind::Exit) {
                continue;
            }
            if (!effective_target.empty()) {
                if (matches_resident_name_fuzzy(compact, effective_target)) {
                    return OcrHit{combined, pill, 1.0};
                }
                if (contains_any_kw(compact, {"交谈", "对话", "聊天"}) &&
                    classify_dialogue_speaker(pill_hits, effective_target) != SpeakerCheckResult::Other) {
                    return OcrHit{combined, pill, 1.0};
                }
            } else if (contains_any_kw(compact, {"交谈", "对话", "聊天"})) {
                return OcrHit{combined, pill, 1.0};
            }
        }
        return std::nullopt;
    };

    const Rect speaker_roi = detail::map_720(*ctx.mapper, 330, 488, 250, 52);
    const Rect choice_roi = ctx.mapper->roi("dialogue_choice");
    const Rect modal_btns_roi = detail::map_720(*ctx.mapper, 380, 450, 520, 85);
    const Point cont_pt = ctx.mapper->point("dialogue_continue");

    int nav_failures = 0;
    int empty_choice_streak = 0;
    int no_chat_entry_streak = 0;
    int cancel_unresponsive_streak = 0;
    int wrong_speaker_exits = 0;
    int no_dialogue_frames = 0;
    bool in_chat_round = false;
    bool progressed_after_choice = false;
    std::string last_reply_text;
    double last_reply_t = -1e9;
    std::set<std::string> avoided_replies;
    std::set<std::pair<int, int>> tried_building_tiles;
    bool pre_approached_session_anchor = false;
    double round_started = ctx.clock->now_s();
    double round_deadline = round_started + cfg.round_timeout_s;
    double hard_round_deadline = round_started + 2.0 * cfg.round_timeout_s;

    auto reset_round_deadlines = [&](double t_now) {
        round_started = t_now;
        round_deadline = t_now + cfg.round_timeout_s;
        hard_round_deadline = t_now + 2.0 * cfg.round_timeout_s;
    };

    while (!ctx.should_stop() && !detail::poll_thermal_and_check_pause(ctx)) {
        if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
            break;
        }
        const double now_tick = ctx.clock->now_s();
        if (now_tick >= round_deadline || now_tick >= hard_round_deadline) {
            res.ok = false;
            res.message = "单轮 NPC 对话超时，已安全停止";
            break;
        }

        auto cap = ctx.frames->capture();
        if (!cap.ok()) { res.ok = false; res.message = cap.error; break; }
        const ImageView fv = cap.value.view();
        const double now = ctx.clock->now_s();

        // 1. 拦截自由文本输入弹窗：点「取消」并把 12s 内刚点的回复加入避让表；不重置单轮超时且连点 3 次未关即止。
        if (is_text_input_modal_open(fv, *ctx.mapper)) {
            const auto cancel = find_modal_cancel_hit(ctx, fv, modal_btns_roi);
            if (ctx.should_stop()) break;
            if (cancel.has_value()) {
                no_dialogue_frames = 0;
                if (in_chat_round) progressed_after_choice = true;
                if (!last_reply_text.empty() && (now - last_reply_t) <= 12.0) {
                    const std::string rkey = normalize_reply_key(last_reply_text);
                    if (!rkey.empty()) avoided_replies.insert(rkey);
                }
                if (cancel_unresponsive_streak >= 3) {
                    res.ok = false;
                    res.message = "连续 3 次点击自由输入弹窗「取消」未关闭，已安全停止";
                    detail::emit_warn(ctx, res.message);
                    break;
                }
                ++cancel_unresponsive_streak;
                detail::click_hit_or(ctx, cancel, cancel->box.center());
                ++res.text_modals_cancelled;
                // 严格隐私：不回显 OCR 原始选项文本；不重置 round_started / round_deadline 防无响应续命。
                if (!last_reply_text.empty() && (now - last_reply_t) <= 12.0) {
                    detail::emit_warn(ctx, "拦截自由输入弹窗并取消，已加入避让选项");
                } else {
                    detail::emit_warn(ctx, "拦截自由输入弹窗并点击取消");
                }
                ctx.clock->sleep_s(0.45);
                continue;
            }
        }
        cancel_unresponsive_streak = 0;

        // 2. 已有对话或选项胶囊。
        const bool has_bubble = DialogueDetector::has_cream_bubble_body(fv, *ctx.mapper);
        const auto dhit = ctx.dialogue ? ctx.dialogue->detect(fv, *ctx.mapper) : std::nullopt;
        const auto choice_ocr = detail::ocr_roi(ctx, fv, choice_roi);
        if (ctx.should_stop()) break;

        if (has_bubble && !effective_target.empty()) {
            const auto speaker_ocr = detail::ocr_roi(ctx, fv, speaker_roi);
            if (ctx.should_stop()) break;
            const SpeakerCheckResult spk = classify_dialogue_speaker(speaker_ocr, effective_target);
            if (spk == SpeakerCheckResult::Match) {
                wrong_speaker_exits = 0;
            } else if (spk == SpeakerCheckResult::Other) {
                // 误入非目标友邻对话：绝不累加 rounds_completed，绝不盲点 cont_pt；至多点 1 次退出胶囊，仍非目标则中止。
                in_chat_round = false;
                progressed_after_choice = false;
                std::optional<OcrHit> exit_pill;
                for (const auto& h : choice_ocr) {
                    if (classify_npc_choice(h.text, effective_target) == ChatPillKind::Exit) {
                        exit_pill = h;
                        break;
                    }
                }
                if (wrong_speaker_exits < 1 && exit_pill.has_value()) {
                    ++wrong_speaker_exits;
                    detail::emit_warn(ctx, "检测到非目标友邻对话，尝试安全退出一次");
                    detail::click_hit_or(ctx, exit_pill, exit_pill->box.center());
                    ctx.clock->sleep_s(0.45);
                    continue;
                }
                res.ok = false;
                res.message = (wrong_speaker_exits >= 1)
                                  ? "当前仍处于非目标友邻对话中且未能安全退出，已中止"
                                  : "当前处于非目标友邻对话中且无安全退出选项，已中止";
                detail::emit_err(ctx, res.message);
                break;
            }
        }

        if ((dhit.has_value() && dhit->kind == DialogueKind::Choice) ||
            (has_bubble && !choice_ocr.empty())) {
            no_dialogue_frames = 0;
            if (choice_ocr.empty()) {
                ++empty_choice_streak;
                if (empty_choice_streak >= 3) {
                    res.ok = false;
                    res.message = "连续 3 次选项胶囊 OCR 为空，已安全停止";
                    break;
                }
                ctx.clock->sleep_s(0.35);
                continue;
            }
            empty_choice_streak = 0;

            std::optional<OcrHit> chat_opt, sub_opt, exit_opt;
            std::vector<OcrHit> normal_hits;
            for (const auto& h : choice_ocr) {
                const ChatPillKind k = classify_npc_choice(h.text, effective_target);
                if (k == ChatPillKind::ChatEntry && !chat_opt) chat_opt = h;
                else if (k == ChatPillKind::Submenu && !sub_opt) sub_opt = h;
                else if (k == ChatPillKind::Exit && !exit_opt) exit_opt = h;
                else if (k == ChatPillKind::NormalReply) normal_hits.push_back(h);
            }
            const std::optional<OcrHit> normal_opt = choose_best_normal_reply(normal_hits, avoided_replies);

            // 若刚完成一轮聊天回到主菜单（重现 chat/submenu），复查停止信号后轮次 +1。
            if (in_chat_round && progressed_after_choice && (chat_opt || sub_opt)) {
                if (ctx.should_stop()) break;
                ++res.rounds_completed;
                in_chat_round = false;
                progressed_after_choice = false;
                reset_round_deadlines(now);
                pre_approached_session_anchor = false;
                tried_building_tiles.clear();
                record_npc_anchor();
                detail::emit_ok(ctx, "已完成第 " + std::to_string(res.rounds_completed) +
                                         (cfg.rounds > 0 ? ("/" + std::to_string(cfg.rounds)) : "") + " 轮聊天");
                if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
                    if (exit_opt) {
                        detail::click_hit_or(ctx, exit_opt, exit_opt->box.center());
                        ctx.clock->sleep_s(0.45);
                        (void)wait_dialogue_exit(ctx, choice_roi, modal_btns_roi, cont_pt,
                                                 effective_target, exit_opt->box);
                    }
                    break;
                }
            }

            if (chat_opt) {
                detail::click_hit_or(ctx, chat_opt, chat_opt->box.center());
                in_chat_round = true;
                progressed_after_choice = false;
                no_chat_entry_streak = 0;
                round_deadline = std::min(hard_round_deadline, now + cfg.round_timeout_s);
            } else if (sub_opt) {
                detail::click_hit_or(ctx, sub_opt, sub_opt->box.center());
                no_chat_entry_streak = 0;
                round_deadline = std::min(hard_round_deadline, now + cfg.round_timeout_s);
            } else if (in_chat_round && normal_opt) {
                detail::click_hit_or(ctx, normal_opt, normal_opt->box.center());
                last_reply_text = normal_opt->text;
                last_reply_t = now;
                progressed_after_choice = true;
            } else if (exit_opt) {
                ++no_chat_entry_streak;
                detail::click_hit_or(ctx, exit_opt, exit_opt->box.center());
                ctx.clock->sleep_s(0.45);
                (void)wait_dialogue_exit(ctx, choice_roi, modal_btns_roi, cont_pt,
                                         effective_target, exit_opt->box);
                if (no_chat_entry_streak >= 2) {
                    res.message = "连续 2 轮菜单无聊天入口，结束";
                    break;
                }
            } else if (normal_opt) {
                detail::click_hit_or(ctx, normal_opt, normal_opt->box.center());
                last_reply_text = normal_opt->text;
                last_reply_t = now;
                if (in_chat_round) progressed_after_choice = true;
            } else {
                // 保底点击首项（prefer_gold_choice 时 DialogueDetector 已将金色胶囊排第一）。
                const Point pt = (cfg.prefer_gold_choice && dhit.has_value() && !dhit->box.empty())
                                     ? dhit->box.center()
                                     : choice_ocr.front().box.center();
                (void)ctx.touch->click(pt.x, pt.y);
                if (in_chat_round) progressed_after_choice = true;
            }
            ctx.clock->sleep_s(0.48);
            continue;
        }

        if (dhit.has_value()) {
            no_dialogue_frames = 0;
            (void)ctx.touch->click(cont_pt.x, cont_pt.y);
            if (in_chat_round) progressed_after_choice = true;
            ctx.clock->sleep_s(0.45);
            continue;
        }

        if (has_bubble) {
            no_dialogue_frames = 0;
            if (in_chat_round && ctx.dialogue && ctx.dialogue->has_waiting_dots(fv, *ctx.mapper)) {
                progressed_after_choice = true;
            }
            // 可能是三圆点等待，轻等不盲点。
            ctx.clock->sleep_s(0.35);
            continue;
        }

        // 情形 α：若聊天轮次结束并直接退回大世界（连续 4 帧无气泡/选项/弹窗），结算本轮。
        if (in_chat_round && progressed_after_choice) {
            if (++no_dialogue_frames >= 4) {
                if (ctx.should_stop()) break;
                ++res.rounds_completed;
                in_chat_round = false;
                progressed_after_choice = false;
                no_dialogue_frames = 0;
                reset_round_deadlines(now);
                pre_approached_session_anchor = false;
                tried_building_tiles.clear();
                record_npc_anchor();
                detail::emit_ok(ctx, "已完成第 " + std::to_string(res.rounds_completed) +
                                         (cfg.rounds > 0 ? ("/" + std::to_string(cfg.rounds)) : "") + " 轮聊天（已回到主界面）");
                if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
                    break;
                }
            }
        } else {
            no_dialogue_frames = 0;
        }

        // 3. 尝试点击面前交互胶囊进入对话。
        const std::optional<OcrHit> talk_hit = detect_talk_prompt(fv);
        if (ctx.should_stop()) break;
        if (talk_hit.has_value()) {
            if (in_chat_round && progressed_after_choice) {
                ++res.rounds_completed;
                in_chat_round = false;
                progressed_after_choice = false;
                no_dialogue_frames = 0;
                reset_round_deadlines(now);
                record_npc_anchor();
                detail::emit_ok(ctx, "已完成第 " + std::to_string(res.rounds_completed) +
                                         (cfg.rounds > 0 ? ("/" + std::to_string(cfg.rounds)) : "") + " 轮聊天");
                if (cfg.rounds > 0 && res.rounds_completed >= cfg.rounds) {
                    break;
                }
            }
            pre_approached_session_anchor = false;
            tried_building_tiles.clear();
            wrong_speaker_exits = 0;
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
                            if (ctx.should_stop()) break;
                            step_prev = std::move(step_cur);
                            step_cur = {};
                            if (pre_talk.has_value()) break;
                        }
                        if (reached || nav.is_stalled()) break;
                    }
                    reset_round_deadlines(ctx.clock->now_s());
                    if (ctx.should_stop() || (ctx.thermal && ctx.thermal->should_pause())) {
                        break;
                    }
                    if (pre_talk.has_value()) {
                        pre_approached_session_anchor = false;
                        tried_building_tiles.clear();
                        wrong_speaker_exits = 0;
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
        ncfg.target_type = "npc";
        ncfg.target_name = effective_target;
        ncfg.timeout_s = cfg.nav_timeout_s;
        ncfg.use_cached_map = cfg.use_cached_map;
        ncfg.island_id = cfg.island_id;
        ncfg.auto_open_map_track = true;
        ++res.nav_attempts;
        detail::emit_info(ctx, "附近未找到目标友邻，启动第 " + std::to_string(res.nav_attempts) + " 次信标寻路……");
        if (nav.active() && !effective_target.empty() && ncfg.auto_open_map_track && !ctx.should_stop()) {
            const bool has_beacon = (ctx.vision && ctx.vision->beacon.has_template() &&
                                     ctx.vision->beacon.detect(fv, *ctx.mapper).has_value());
            if (!has_beacon) {
                (void)start_mobile_map_tracking(ctx, effective_target);
            }
        }
        const auto nres = nav.active() ? run_auto_navigate_with_nav(ctx, ncfg, &nav)
                                       : run_auto_navigate(ctx, ncfg);
        reset_round_deadlines(ctx.clock->now_s()); // 寻路耗时不挤占单轮对话超时
        if (!nres.arrived) {
            ++nav_failures;
            const bool msg_has_target = !effective_target.empty() &&
                                        nres.message.find(effective_target) != std::string::npos;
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
