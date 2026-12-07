#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace petit::nav {

// 与上游 architect9331/MaaPetit PR #33 (agent/daily/catalog.py) 对齐的 4 对已核实双向 OCR 异体字别名。
// 仅用于角色名称事实核对与常见 OCR 误识兼容，不含任何用户隐私标识。
struct ResidentAliasPair {
    std::string_view canonical;
    std::string_view variant;
};

inline constexpr ResidentAliasPair kResidentAliasPairs[] = {
    {"萨飞里", "萨菲里"},
    {"绵朵莉", "棉朵莉"},
    {"缇卡", "媞卡"},
    {"热贝尔", "热贝儿"},
};

// 返回去重后的友邻名称候选列表（原始输入优先，随后追加双向 OCR 异体字别名）。
inline std::vector<std::string> resident_name_candidates(std::string_view raw_name) {
    auto trim = [](std::string_view sv) -> std::string_view {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
            sv.remove_suffix(1);
        }
        return sv;
    };
    const std::string_view name = trim(raw_name);
    if (name.empty()) {
        return {};
    }
    std::vector<std::string> out;
    out.emplace_back(name);
    auto append_unique = [&](std::string_view cand) {
        if (cand.empty()) return;
        for (const auto& existing : out) {
            if (existing == cand) return;
        }
        out.emplace_back(cand);
    };
    for (const auto& pair : kResidentAliasPairs) {
        if (name == pair.canonical) {
            append_unique(pair.variant);
        } else if (name == pair.variant) {
            append_unique(pair.canonical);
        }
    }
    return out;
}

// 检查 OCR 文本是否命中目标友邻或其双向异体字别名。
inline bool text_matches_resident_name(std::string_view ocr_text, std::string_view target_name) {
    if (ocr_text.empty() || target_name.empty()) {
        return false;
    }
    const auto cands = resident_name_candidates(target_name);
    for (const auto& c : cands) {
        if (!c.empty() && ocr_text.find(c) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

} // namespace petit::nav
