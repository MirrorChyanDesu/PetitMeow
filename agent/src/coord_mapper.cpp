#include "petit/coord_mapper.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>

#include "petit/json_lite.hpp"
#include "petit/resource_resolver.hpp"

namespace petit {

namespace {

std::string_view trim_view(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

bool parse_int_strict(std::string_view s, int& out) {
    s = trim_view(s);
    if (s.empty()) {
        return false;
    }
    int val = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return false;
    }
    out = val;
    return true;
}

} // namespace

CoordMapper::CoordMapper(int frame_width, int frame_height, Insets safe_insets)
    : frame_width_(std::max(1, frame_width)),
      frame_height_(std::max(1, frame_height)),
      safe_insets_(safe_insets) {
    reset_defaults();
    recompute_safe_rect();
}

void CoordMapper::reset_defaults() {
    ref_height_ = kDefaultRefHeight;
    points_.clear();
    rois_.clear();

    // 默认点位：18 个共享契约 v0.2 点位（基于 2026-12-07 虚拟屏 1280x720 实机测绘）+ 内部别名 blocking_dismiss。
    points_["cast_button"] = {Anchor::BottomRight, -144.0, -174.0};      // (1136, 546) 手机端主工具/抛竿大圆钮 (1044,454,184,184)
    points_["eat_button"] = {Anchor::BottomRight, -115.0, -463.0};       // (1165, 257) 手机端快捷食物叉勺圆钮 (1118,210,94,94)
    points_["dialogue_continue"] = {Anchor::BottomCenter, 0.0, -100.0};  // (640, 620)
    points_["tool_wheel"] = {Anchor::BottomRight, -115.0, -360.0};       // (1165, 360) 手机端右侧工具切换圆钮 (1117,312,96,96)
    points_["wheel_rod"] = {Anchor::TopRight, -242.0, 63.0};             // (1038, 63) 手机端右侧微弧工具栏「钓竿」胶囊
    points_["overeat_cancel"] = {Anchor::CenterRight, -482.0, 130.0};    // (798, 490) 手机端第 2/3 条选项胶囊区
    // v0.2 新增 12 个点位（共享契约 #19）。
    points_["joystick_center"] = {Anchor::BottomLeft, 266.0, -197.0};    // (266, 523) 手机端固定摇杆中心 (158,415,216,216)
    points_["camera_drag_center"] = {Anchor::CenterRight, -620.0, -70.0};// (660, 290) 手机端安全视角拖拽起点（避开左摇杆与右动作键）
    points_["interact_button"] = {Anchor::CenterRight, -482.0, 60.0};    // (798, 420) 手机端交互胶囊 (678,388,241,63)
    points_["jump_button"] = {Anchor::BottomRight, -288.0, -309.0};      // (992, 411) 手机端实测发光跳跃圆钮 (924,343,136,136)
    points_["sprint_button"] = {Anchor::BottomRight, -318.0, -133.0};    // (962, 587) 手机端奔跑冲刺圆钮 (920,545,84,84)
    points_["phone_button"] = {Anchor::TopLeft, 62.0, 34.0};             // (62, 34) 手机端图标内且避开展开后的关闭 X (53..107,43..95)
    points_["close_button"] = {Anchor::TopRight, -68.0, 46.0};           // (1212, 46) 手机端实测右上角关闭 X
    points_["title_start_button"] = {Anchor::BottomCenter, 0.0, -130.0}; // (640, 590)
    points_["reward_dismiss"] = {Anchor::BottomCenter, 0.0, -45.0};      // (640, 675)
    points_["rhythm_key_a"] = {Anchor::BottomCenter, -180.0, -110.0};    // (460, 610)
    points_["rhythm_key_w"] = {Anchor::BottomCenter, 0.0, -110.0};       // (640, 610)
    points_["rhythm_key_d"] = {Anchor::BottomCenter, 180.0, -110.0};     // (820, 610)
    // 内部兼容点位（与 reward_dismiss 同坐标）。
    points_["blocking_dismiss"] = {Anchor::BottomCenter, 0.0, -45.0};    // (640, 675)

    // 默认 ROI：33 个共享契约 v0.2 ROI（#5 原 17 个 + #19 新增 16 个）+ 3 个内部辅助 ROI。
    rois_["bite_search"] = {Anchor::Center, -560.0, -320.0, 1120.0, 620.0};          // (80, 40, 1120, 620)
    rois_["red_line"] = {Anchor::Center, -560.0, -260.0, 1120.0, 480.0};             // (80, 100, 1120, 480)
    rois_["fish_detect"] = {Anchor::Center, -608.0, -268.0, 1216.0, 493.0};          // (32, 92, 1216, 493)
    rois_["rod_action"] = {Anchor::BottomRight, -172.0, -416.0, 114.0, 112.0};       // (1108, 304, 114, 112) 浅米不透明持竿钮（抛竿/等咬钩时消失）
    rois_["hunger_zero"] = {Anchor::BottomRight, -202.0, -486.0, 46.0, 46.0};        // (1078, 234, 46, 46) 食物圆弧左侧体力数字
    rois_["food_slot"] = {Anchor::BottomRight, -162.0, -510.0, 94.0, 94.0};          // (1118, 210, 94, 94) 快捷食物圆钮
    rois_["low_stamina_strip"] = {Anchor::TopCenter, -55.0, 168.0, 110.0, 34.0};     // (585, 168, 110, 34)
    rois_["low_stamina_toast"] = {Anchor::TopCenter, -260.0, 148.0, 520.0, 74.0};    // (380, 148, 520, 74)
    rois_["center_toast"] = {Anchor::TopCenter, -380.0, 110.0, 760.0, 250.0};        // (260, 110, 760, 250)
    rois_["bubble_interior"] = {Anchor::BottomCenter, -280.0, -185.0, 560.0, 145.0}; // (360, 535, 560, 145)
    rois_["bubble_quote"] = {Anchor::BottomCenter, 286.0, -240.0, 68.0, 50.0};       // (926, 480, 68, 50) 手机实测 (942,495,31,21)
    rois_["dialogue_choice"] = {Anchor::CenterRight, -630.0, -280.0, 560.0, 500.0};  // (650, 80, 560, 500) 覆盖手机选项条 x=679..919 及高位多选项
    rois_["dialogue_dots"] = {Anchor::BottomCenter, -35.0, -58.0, 70.0, 33.0};       // (605, 662, 70, 33)
    rois_["dialogue_arrow"] = {Anchor::BottomCenter, -25.0, -38.0, 50.0, 36.0};      // (615, 682, 50, 36)
    rois_["dialogue_text"] = {Anchor::BottomCenter, -315.0, -200.0, 625.0, 145.0};   // (325, 520, 625, 145) 覆盖手机 3 行文字并集 (340,536,430,112)
    rois_["catch_toast"] = {Anchor::CenterLeft, 55.0, 20.0, 220.0, 68.0};            // (55, 380, 220, 68)
    rois_["overeat_choice"] = {Anchor::CenterRight, -630.0, -100.0, 560.0, 280.0};   // (650, 260, 560, 280)
    // v0.2 新增 16 个 ROI（共享契约 #19）。
    rois_["title_btn"] = {Anchor::BottomCenter, -160.0, -175.0, 320.0, 95.0};        // (480, 545, 320, 95)
    rois_["top_right_hud"] = {Anchor::TopRight, -420.0, 0.0, 420.0, 120.0};          // (860, 0, 420, 120)
    rois_["phone_dock"] = {Anchor::BottomLeft, 100.0, -155.0, 470.0, 140.0};         // (100, 565, 470, 140) 兼容 PC 与手机底部 Dock
    rois_["phone_apps"] = {Anchor::TopLeft, 90.0, 140.0, 505.0, 450.0};              // (90, 140, 505, 450) 含手机端第 4 列 App (x≈518)
    rois_["center_dialog"] = {Anchor::Center, -320.0, -180.0, 640.0, 380.0};         // (320, 180, 640, 380)
    rois_["reward_prompt"] = {Anchor::BottomCenter, -220.0, -160.0, 440.0, 150.0};   // (420, 560, 440, 150)
    rois_["reward_title"] = {Anchor::TopCenter, -160.0, 110.0, 320.0, 95.0};         // (480, 110, 320, 95)
    rois_["close_x"] = {Anchor::TopRight, -130.0, 0.0, 130.0, 100.0};                // (1150, 0, 130, 100)
    rois_["catch_search"] = {Anchor::Center, -400.0, -260.0, 800.0, 460.0};          // (240, 100, 800, 460)
    rois_["pickup_prompt"] = {Anchor::CenterRight, -630.0, -120.0, 500.0, 320.0};    // (650, 240, 500, 320) 覆盖手机交互胶囊 (678,388,241,63)
    rois_["item_tag"] = {Anchor::Center, -320.0, -210.0, 640.0, 410.0};              // (320, 150, 640, 410)
    rois_["jump_prompt"] = {Anchor::BottomRight, -356.0, -377.0, 136.0, 136.0};      // (924, 343, 136, 136) 手机端金色双环跳跃按钮框
    rois_["cook_skip"] = {Anchor::TopRight, -200.0, 10.0, 180.0, 80.0};              // (1080, 10, 180, 80)
    rois_["rhythm_banner"] = {Anchor::TopCenter, -140.0, 176.0, 280.0, 58.0};        // (500, 176, 280, 58)
    rois_["rhythm_host"] = {Anchor::Center, -70.0, -30.0, 140.0, 180.0};             // (570, 330, 140, 180)
    rois_["beacon_search"] = {Anchor::Center, -620.0, -320.0, 1240.0, 610.0};        // (20, 40, 1240, 610)
    // 内部辅助 ROI。
    rois_["dialogue_dots_geom"] = {Anchor::BottomCenter, -30.0, -54.0, 62.0, 22.0};  // (610, 666, 62, 22)
    rois_["blocking_prompt"] = {Anchor::BottomCenter, -280.0, -100.0, 560.0, 95.0};  // (360, 620, 560, 95)
    rois_["blocking_modal"] = {Anchor::Center, -360.0, -220.0, 720.0, 420.0};        // (280, 140, 720, 420)
}

void CoordMapper::update_frame_geometry(int frame_width, int frame_height, Insets safe_insets) {
    frame_width_ = std::max(1, frame_width);
    frame_height_ = std::max(1, frame_height);
    safe_insets_ = safe_insets;
    recompute_safe_rect();
}

void CoordMapper::recompute_safe_rect() {
    const int left = std::clamp(safe_insets_.left, 0, frame_width_ - 1);
    const int top = std::clamp(safe_insets_.top, 0, frame_height_ - 1);
    const int right = std::clamp(safe_insets_.right, 0, std::max(0, frame_width_ - left - 1));
    const int bottom = std::clamp(safe_insets_.bottom, 0, std::max(0, frame_height_ - top - 1));
    const int sw = std::max(1, frame_width_ - left - right);
    const int sh = std::max(1, frame_height_ - top - bottom);
    safe_rect_ = {left, top, sw, sh};
    const double rh = (ref_height_ > 1.0) ? ref_height_ : kDefaultRefHeight;
    scale_ = static_cast<double>(sh) / rh;
}

std::pair<double, double> CoordMapper::anchor_origin(Anchor anchor) const {
    const double lx = static_cast<double>(safe_rect_.x);
    const double cx = static_cast<double>(safe_rect_.x) + static_cast<double>(safe_rect_.w) * 0.5;
    const double rx = static_cast<double>(safe_rect_.right());
    const double ty = static_cast<double>(safe_rect_.y);
    const double cy = static_cast<double>(safe_rect_.y) + static_cast<double>(safe_rect_.h) * 0.5;
    const double by = static_cast<double>(safe_rect_.bottom());

    switch (anchor) {
    case Anchor::TopLeft: return {lx, ty};
    case Anchor::TopCenter: return {cx, ty};
    case Anchor::TopRight: return {rx, ty};
    case Anchor::CenterLeft: return {lx, cy};
    case Anchor::Center: return {cx, cy};
    case Anchor::CenterRight: return {rx, cy};
    case Anchor::BottomLeft: return {lx, by};
    case Anchor::BottomCenter: return {cx, by};
    case Anchor::BottomRight: return {rx, by};
    }
    return {cx, cy};
}

Result<Insets> CoordMapper::parse_safe_insets(std::string_view text) {
    text = trim_view(text);
    if (text.empty()) {
        return Result<Insets>::success(Insets{});
    }
    int vals[4] = {0, 0, 0, 0};
    std::size_t start = 0;
    for (int i = 0; i < 4; ++i) {
        const std::size_t comma = (i < 3) ? text.find(',', start) : std::string_view::npos;
        if (i < 3 && comma == std::string_view::npos) {
            return Result<Insets>::failure("PETIT_SAFE_INSETS 字段不足 4 项: " + std::string(text));
        }
        const std::string_view part = (i < 3) ? text.substr(start, comma - start) : text.substr(start);
        if (!parse_int_strict(part, vals[i]) || vals[i] < 0) {
            return Result<Insets>::failure("PETIT_SAFE_INSETS 包含非法非负整数: " + std::string(part));
        }
        start = (comma == std::string_view::npos) ? text.size() : (comma + 1);
    }
    return Result<Insets>::success(Insets{vals[0], vals[1], vals[2], vals[3]});
}

std::optional<Anchor> CoordMapper::parse_anchor(std::string_view name) {
    if (name == "top_left") return Anchor::TopLeft;
    if (name == "top_center") return Anchor::TopCenter;
    if (name == "top_right") return Anchor::TopRight;
    if (name == "center_left") return Anchor::CenterLeft;
    if (name == "center") return Anchor::Center;
    if (name == "center_right") return Anchor::CenterRight;
    if (name == "bottom_left") return Anchor::BottomLeft;
    if (name == "bottom_center") return Anchor::BottomCenter;
    if (name == "bottom_right") return Anchor::BottomRight;
    return std::nullopt;
}

const char* CoordMapper::anchor_to_string(Anchor anchor) {
    switch (anchor) {
    case Anchor::TopLeft: return "top_left";
    case Anchor::TopCenter: return "top_center";
    case Anchor::TopRight: return "top_right";
    case Anchor::CenterLeft: return "center_left";
    case Anchor::Center: return "center";
    case Anchor::CenterRight: return "center_right";
    case Anchor::BottomLeft: return "bottom_left";
    case Anchor::BottomCenter: return "bottom_center";
    case Anchor::BottomRight: return "bottom_right";
    }
    return "center";
}

Result<bool> CoordMapper::apply_profile_json(std::string_view json_text) {
    auto parsed = parse_json(json_text);
    if (!parsed.ok()) {
        return Result<bool>::failure("解析校准 profile JSON 失败: " + parsed.error);
    }
    const JsonValue& root = parsed.value;
    if (!root.is_object()) {
        return Result<bool>::failure("校准 profile 根节点必须为 JSON 对象");
    }

    if (const auto* rh = root.find("refHeight"); rh != nullptr && rh->is_number() && rh->as_double() > 1.0) {
        ref_height_ = rh->as_double();
        recompute_safe_rect();
    } else if (const auto* rh2 = root.find("ref_height");
               rh2 != nullptr && rh2->is_number() && rh2->as_double() > 1.0) {
        ref_height_ = rh2->as_double();
        recompute_safe_rect();
    }

    if (const auto* pts = root.find("points"); pts != nullptr) {
        if (!pts->is_object()) {
            return Result<bool>::failure("profile.points 必须为对象");
        }
        for (const auto& [slot, item] : pts->as_object()) {
            if (!item.is_object()) {
                return Result<bool>::failure("profile.points." + slot + " 必须为对象");
            }
            const auto* anc_v = item.find("anchor");
            const auto* dx_v = item.find("dx");
            const auto* dy_v = item.find("dy");
            if (!anc_v || !anc_v->is_string() || !dx_v || !dx_v->is_number() || !dy_v || !dy_v->is_number()) {
                return Result<bool>::failure("profile.points." + slot + " 缺少 anchor/dx/dy 字段");
            }
            const auto anc = parse_anchor(anc_v->as_string());
            if (!anc.has_value()) {
                return Result<bool>::failure("profile.points." + slot + " 未知 anchor: " + anc_v->as_string());
            }
            points_[slot] = {*anc, dx_v->as_double(), dy_v->as_double()};
        }
    }

    if (const auto* rs = root.find("rois"); rs != nullptr) {
        if (!rs->is_object()) {
            return Result<bool>::failure("profile.rois 必须为对象");
        }
        for (const auto& [slot, item] : rs->as_object()) {
            if (!item.is_object()) {
                return Result<bool>::failure("profile.rois." + slot + " 必须为对象");
            }
            const auto* anc_v = item.find("anchor");
            const auto* xv = item.find("x");
            const auto* yv = item.find("y");
            const auto* wv = item.find("w");
            const auto* hv = item.find("h");
            if (!anc_v || !anc_v->is_string() || !xv || !xv->is_number() || !yv || !yv->is_number() ||
                !wv || !wv->is_number() || !hv || !hv->is_number()) {
                return Result<bool>::failure("profile.rois." + slot + " 缺少 anchor/x/y/w/h 字段");
            }
            const auto anc = parse_anchor(anc_v->as_string());
            if (!anc.has_value()) {
                return Result<bool>::failure("profile.rois." + slot + " 未知 anchor: " + anc_v->as_string());
            }
            rois_[slot] = {*anc, xv->as_double(), yv->as_double(), wv->as_double(), hv->as_double()};
        }
    }

    return Result<bool>::success(true);
}

Result<bool> CoordMapper::apply_profile_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<bool>::failure("无法打开校准 profile: " + path.string());
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto res = apply_profile_json(oss.str());
    if (!res.ok()) {
        return Result<bool>::failure(res.error + " (" + path.string() + ")");
    }
    return res;
}

Result<std::vector<std::filesystem::path>> CoordMapper::load_profiles(const ResourceResolver& resolver) {
    std::vector<std::filesystem::path> loaded;
    const auto candidates = resolver.profile_layer_paths(frame_width_, frame_height_);
    for (const auto& path : candidates) {
        auto res = apply_profile_file(path);
        if (!res.ok()) {
            return Result<std::vector<std::filesystem::path>>::failure(res.error);
        }
        loaded.push_back(path);
    }
    return Result<std::vector<std::filesystem::path>>::success(std::move(loaded));
}

Point CoordMapper::map_point(const PointSpec& spec) const {
    const auto [ax, ay] = anchor_origin(spec.anchor);
    const int px = static_cast<int>(std::lround(ax + spec.dx * scale_));
    const int py = static_cast<int>(std::lround(ay + spec.dy * scale_));
    return {
        std::clamp(px, 0, frame_width_),
        std::clamp(py, 0, frame_height_),
    };
}

Rect CoordMapper::map_roi(const RoiSpec& spec) const {
    const auto [ax, ay] = anchor_origin(spec.anchor);
    const int x = static_cast<int>(std::lround(ax + spec.x * scale_));
    const int y = static_cast<int>(std::lround(ay + spec.y * scale_));
    const int w = static_cast<int>(std::lround(spec.w * scale_));
    const int h = static_cast<int>(std::lround(spec.h * scale_));
    return Rect{x, y, w, h}.clamped(frame_width_, frame_height_);
}

Point CoordMapper::point(std::string_view slot) const {
    const auto it = points_.find(slot);
    if (it == points_.end()) {
        return {};
    }
    return map_point(it->second);
}

Rect CoordMapper::roi(std::string_view slot) const {
    const auto it = rois_.find(slot);
    if (it == rois_.end()) {
        return {};
    }
    return map_roi(it->second);
}

bool CoordMapper::has_point(std::string_view slot) const {
    return points_.find(slot) != points_.end();
}

bool CoordMapper::has_roi(std::string_view slot) const {
    return rois_.find(slot) != rois_.end();
}

void CoordMapper::set_point_spec(std::string slot, PointSpec spec) {
    points_.insert_or_assign(std::move(slot), spec);
}

void CoordMapper::set_roi_spec(std::string slot, RoiSpec spec) {
    rois_.insert_or_assign(std::move(slot), spec);
}

} // namespace petit
