#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "petit/types.hpp"

namespace petit {

enum class Anchor {
    TopLeft,
    TopCenter,
    TopRight,
    CenterLeft,
    Center,
    CenterRight,
    BottomLeft,
    BottomCenter,
    BottomRight,
};

struct PointSpec {
    Anchor anchor = Anchor::Center;
    double dx = 0.0;
    double dy = 0.0;
};

struct RoiSpec {
    Anchor anchor = Anchor::Center;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

class ResourceResolver;

// 安全区九宫格 MatchHeight (refHeight = 720.0) 坐标映射器。
// 遵循共享契约 #5：1280x720 + safe_insets=(0,0,0,0) 下与 MaaPetit 基准像素级一致。
class CoordMapper {
public:
    static constexpr double kDefaultRefHeight = 720.0;

    CoordMapper(int frame_width = 1280, int frame_height = 720, Insets safe_insets = {});

    void reset_defaults();
    void update_frame_geometry(int frame_width, int frame_height, Insets safe_insets);

    // 解析环境变量 PETIT_SAFE_INSETS ("left,top,right,bottom")。
    static Result<Insets> parse_safe_insets(std::string_view text);
    static std::optional<Anchor> parse_anchor(std::string_view name);
    static const char* anchor_to_string(Anchor anchor);

    // 从 JSON 字符串增量覆写 points / rois / refHeight（未声明槽位保留下层默认值）。
    Result<bool> apply_profile_json(std::string_view json_text);
    Result<bool> apply_profile_file(const std::filesystem::path& path);

    // 按优先级依次加载：resource/presets/default_anchors.json -> <w>x<h>.json ->
    // overrides/profiles/default.json -> overrides/profiles/<w>x<h>.json。
    // 返回实际成功加载的文件路径列表；若文件存在但 JSON 非法则返回错误。
    Result<std::vector<std::filesystem::path>> load_profiles(const ResourceResolver& resolver);

    int frame_width() const { return frame_width_; }
    int frame_height() const { return frame_height_; }
    Insets safe_insets() const { return safe_insets_; }
    Rect safe_rect() const { return safe_rect_; }
    double ref_height() const { return ref_height_; }
    double scale() const { return scale_; }

    Point map_point(const PointSpec& spec) const;
    Rect map_roi(const RoiSpec& spec) const;

    Point point(std::string_view slot) const;
    Rect roi(std::string_view slot) const;

    bool has_point(std::string_view slot) const;
    bool has_roi(std::string_view slot) const;

    void set_point_spec(std::string slot, PointSpec spec);
    void set_roi_spec(std::string slot, RoiSpec spec);

    const std::map<std::string, PointSpec, std::less<>>& points() const { return points_; }
    const std::map<std::string, RoiSpec, std::less<>>& rois() const { return rois_; }

private:
    void recompute_safe_rect();
    std::pair<double, double> anchor_origin(Anchor anchor) const;

    int frame_width_ = 1280;
    int frame_height_ = 720;
    Insets safe_insets_{};
    Rect safe_rect_{0, 0, 1280, 720};
    double ref_height_ = kDefaultRefHeight;
    double scale_ = 1.0;

    std::map<std::string, PointSpec, std::less<>> points_;
    std::map<std::string, RoiSpec, std::less<>> rois_;
};

} // namespace petit
