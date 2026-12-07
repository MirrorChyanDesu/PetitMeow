#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "petit/types.hpp"

namespace petit::nav {

inline constexpr double kNavPi = 3.14159265358979323846;
inline constexpr double kDegToRad = kNavPi / 180.0;
inline constexpr double kRadToDeg = 180.0 / kNavPi;
inline constexpr double kInfCost = std::numeric_limits<double>::infinity();

struct Vec2d {
    double x = 0.0;
    double y = 0.0;

    bool operator==(const Vec2d& other) const = default;
};

// 行优先 3x3 矩阵（用于单帧梯形透视拉正单应矩阵 H_rect 及其逆矩阵）。
struct Mat3 {
    std::array<double, 9> m{1.0, 0.0, 0.0,
                            0.0, 1.0, 0.0,
                            0.0, 0.0, 1.0};

    static Mat3 identity() { return Mat3{}; }

    double at(int r, int c) const { return m[static_cast<std::size_t>(r * 3 + c)]; }
    double& at(int r, int c) { return m[static_cast<std::size_t>(r * 3 + c)]; }

    Mat3 operator*(const Mat3& rhs) const {
        Mat3 out{};
        out.m.fill(0.0);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                double sum = 0.0;
                for (int k = 0; k < 3; ++k) {
                    sum += at(r, k) * rhs.at(k, c);
                }
                out.at(r, c) = sum;
            }
        }
        return out;
    }

    bool apply(double x, double y, Vec2d& out) const {
        const double w = m[6] * x + m[7] * y + m[8];
        if (!std::isfinite(w) || std::abs(w) < 1e-12) {
            return false;
        }
        const double inv_w = 1.0 / w;
        out.x = (m[0] * x + m[1] * y + m[2]) * inv_w;
        out.y = (m[3] * x + m[4] * y + m[5]) * inv_w;
        return std::isfinite(out.x) && std::isfinite(out.y);
    }
};

// 规范化角度到 [-180, 180)（正北 0°，顺时针为正，与游戏 M 图朝向一致）。
inline double normalize_angle_deg(double deg) {
    if (!std::isfinite(deg)) {
        return 0.0;
    }
    double r = std::fmod(deg + 180.0, 360.0);
    if (r < 0.0) {
        r += 360.0;
    }
    r -= 180.0;
    return (r >= 180.0) ? -180.0 : r;
}

inline double angle_diff_deg(double target_deg, double source_deg) {
    return normalize_angle_deg(target_deg - source_deg);
}

// 加权可通行栅格枚举（与 grid.bin 逐字节存储一一对应）。
enum class GridCellKind : std::uint8_t {
    Walkable = 0,    // 平地 / 道路 / 广场 (cost = 1.0)
    Bridge = 1,      // 木桥 (cost = 1.0)
    Cliff1 = 2,      // 1 层矮悬崖边 (cost = 2.5, jump = true)
    NarrowRiver = 3, // 可跳跃窄河 (cost = 3.5, jump = true)
    WaterDeep = 4,   // 深海 / 宽河 (INF)
    Building = 5,    // 建筑 / 绿顶屋 (INF)
    CliffHigh = 6,   // 多层陡崖 / 瀑布 (INF)
    Trunk = 7,       // 树干中心格 (INF)
    Blocked = 8,     // 手动/通用封堵格 (INF)
};

inline double cell_base_cost(GridCellKind kind) {
    switch (kind) {
    case GridCellKind::Walkable:
    case GridCellKind::Bridge:
        return 1.0;
    case GridCellKind::Cliff1:
        return 2.5;
    case GridCellKind::NarrowRiver:
        return 3.5;
    case GridCellKind::WaterDeep:
    case GridCellKind::Building:
    case GridCellKind::CliffHigh:
    case GridCellKind::Trunk:
    case GridCellKind::Blocked:
    default:
        return kInfCost;
    }
}

inline bool cell_requires_jump(GridCellKind kind) {
    return kind == GridCellKind::Cliff1 || kind == GridCellKind::NarrowRiver;
}

inline bool cell_is_walkable(GridCellKind kind) {
    return std::isfinite(cell_base_cost(kind));
}

struct GridData {
    int width = 0;
    int height = 0;
    double tile_size_px = 32.0;
    std::vector<std::uint8_t> cells;
    // 运行期软绕行附加代价（0 表示无额外代价，不写入 grid.bin 以保持 100% 磁盘兼容）。
    std::vector<float> soft_cost;

    bool empty() const {
        return width <= 0 || height <= 0 ||
               cells.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    bool in_bounds(int gx, int gy) const {
        return gx >= 0 && gy >= 0 && gx < width && gy < height;
    }

    GridCellKind get(int gx, int gy) const {
        if (!in_bounds(gx, gy) || empty()) {
            return GridCellKind::Blocked;
        }
        return static_cast<GridCellKind>(
            cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(gx)]);
    }

    void set(int gx, int gy, GridCellKind kind) {
        if (!in_bounds(gx, gy) || empty()) {
            return;
        }
        cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(width) +
              static_cast<std::size_t>(gx)] = static_cast<std::uint8_t>(kind);
    }

    double soft_cost_at(int gx, int gy) const {
        if (!in_bounds(gx, gy) ||
            soft_cost.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
            return 0.0;
        }
        const float v = soft_cost[static_cast<std::size_t>(gy) * static_cast<std::size_t>(width) +
                                  static_cast<std::size_t>(gx)];
        return (std::isfinite(v) && v > 0.0f) ? static_cast<double>(v) : 0.0;
    }
};

// pano_meta.json（字段与 Android Kotlin IslandMeta 1:1 对齐）。
struct IslandMeta {
    std::string island_id;
    std::string display_name;
    std::string center_dhash;
    double tile_size_px = 32.0;
    int grid_w = 0;
    int grid_h = 0;
    double origin_px_x = 0.0;
    double origin_px_y = 0.0;
    int pano_w = 0;
    int pano_h = 0;
    bool use_spherical_unwarp = false;
    Mat3 h_rect = Mat3::identity();
    std::int64_t updated_at = 0; // Unix epoch seconds

    Vec2d px_to_tile(double px_x, double px_y) const {
        const double inv = (tile_size_px > 1e-6) ? (1.0 / tile_size_px) : 1.0;
        return {(px_x - origin_px_x) * inv, (px_y - origin_px_y) * inv};
    }

    Vec2d tile_to_px(double tx, double ty) const {
        return {origin_px_x + tx * tile_size_px, origin_px_y + ty * tile_size_px};
    }
};

// objects.json 单条对象记录（坐标为统一拉正体素格坐标 tile coords，与 Kotlin MapObject 1:1 对齐）。
struct MapObject {
    std::string id;
    std::string species = "plain"; // "fruit" | "plain" | "building" | "landmark"
    bool has_fruit_now = false;
    double x = 0.0;
    double y = 0.0;
    double trunk_x = 0.0;
    double trunk_y = 0.0;
    double approach_x = 0.0;
    double approach_y = 0.0;
    double face_yaw_deg = 0.0;
    double confidence = 1.0;
    int dot_count = 0;
    std::string detector = "classical_voxel_v1";
    bool removed = false;
    Rect bbox_px{};
};

// user_overrides.json 中的矩形框选区域（tile 坐标）。
struct MapZone {
    std::string id;
    std::string label;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    std::vector<std::string> tasks;

    bool matches_task(std::string_view task_tag) const {
        if (tasks.empty()) {
            return false;
        }
        auto ieq = [](std::string_view a, std::string_view b) {
            if (a.size() != b.size()) return false;
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto ca = static_cast<unsigned char>(a[i]);
                const auto cb = static_cast<unsigned char>(b[i]);
                const auto la = (ca >= 'A' && ca <= 'Z') ? (ca - 'A' + 'a') : ca;
                const auto lb = (cb >= 'A' && cb <= 'Z') ? (cb - 'A' + 'a') : cb;
                if (la != lb) return false;
            }
            return true;
        };
        for (const auto& t : tasks) {
            if (t == "*" || ieq(t, task_tag)) {
                return true;
            }
        }
        return false;
    }

    bool contains(double px, double py) const {
        const double nx = (w < 0.0) ? (x + w) : x;
        const double ny = (h < 0.0) ? (y + h) : y;
        const double nw = std::abs(w);
        const double nh = std::abs(h);
        if (nw <= 0.0 || nh <= 0.0) {
            return false;
        }
        return px >= nx && px <= (nx + nw) && py >= ny && py <= (ny + nh);
    }
};

struct CustomMapNode {
    std::string id;
    std::string species = "plain";
    double x = 0.0;
    double y = 0.0;
    std::string note;
};

struct CellOverride {
    int gx = 0;
    int gy = 0;
    std::string kind = "blocked"; // "blocked" | "walkable"
};

// user_overrides.json（与 Android Kotlin UserMapOverrides 1:1 精确对齐）。
struct UserMapOverrides {
    int schema_version = 1;
    std::int64_t revision = 0;
    std::string island_id;
    std::string zone_mode = "include_only_if_nonempty";
    std::vector<MapZone> include_zones;
    std::vector<MapZone> exclude_zones;
    std::vector<std::string> excluded_ids;
    std::vector<std::string> force_included_ids;
    std::vector<CustomMapNode> custom_nodes;
    std::map<std::string, std::string> type_overrides;
    std::vector<CellOverride> cell_overrides;
    std::vector<std::string> runtime_false_positives;
};

// calibration.json 运动学与定位标定参数。
struct CalibrationData {
    double v_walk = 3.2;              // tiles / s
    double v_sprint = 4.8;            // tiles / s
    double v_slow_walk = 1.6;         // tiles / s（多速度平地标定慢走档）
    double deg_per_camera_px = 0.25;  // deg / 720p px
    double arrow_foot_offset_px = 18.0;
    double px_to_tile_vo = 0.015;     // 3D 主画面像素位移 -> tile 位移
    bool yaw_calibrated = false;
    bool speed_calibrated = false;
    std::string self_player_name;
};

// daily_progress.json（按 06:00 UTC+8 服务端日重置）。
struct DailyProgress {
    std::string game_day;
    std::vector<std::string> completed_ids;
    std::vector<std::string> shaken_ids;
};

// minimap_state.json 实时位姿与路径快照（<= 12 Hz 原子写出）。
struct MinimapStateSnapshot {
    std::string island_id;
    std::int64_t revision = 0;
    int pano_w = 0;
    int pano_h = 0;
    std::int64_t pano_updated_at = 0; // 对齐 pano_meta.json updated_at，供 Android 端自动淘汰旧全景 Bitmap
    std::string phase = "idle";       // "idle" | "ready" | "running" | "unreachable"
    double player_x = 0.0;
    double player_y = 0.0;
    double player_yaw_deg = 0.0;
    double sigma_xy = 0.0;
    double w_vo = 0.0;
    std::string target_id;
    std::vector<Vec2d> active_path;
    std::vector<std::string> tsp_order;
    int targets_total = 0;
    int targets_done = 0;
    std::string status = "idle";
    std::int64_t updated_at_ms = 0;
};

// 无向栅格边（用于动态跳跃失败封边）。
struct GridEdge {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;

    GridEdge canonical() const {
        if (x0 < x1 || (x0 == x1 && y0 <= y1)) {
            return *this;
        }
        return {x1, y1, x0, y0};
    }

    bool operator<(const GridEdge& other) const {
        const auto a = canonical();
        const auto b = other.canonical();
        if (a.x0 != b.x0) return a.x0 < b.x0;
        if (a.y0 != b.y0) return a.y0 < b.y0;
        if (a.x1 != b.x1) return a.x1 < b.x1;
        return a.y1 < b.y1;
    }

    bool operator==(const GridEdge& other) const {
        const auto a = canonical();
        const auto b = other.canonical();
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    }
};

struct Waypoint {
    int gx = 0;
    int gy = 0;
    double x = 0.0;
    double y = 0.0;
    bool jump = false;
};

struct Pose2D {
    double x = 0.0;
    double y = 0.0;
    double yaw_deg = 0.0;       // 0 = 正北 (-y), +90 = 正东 (+x)
    double sigma_xy = 0.5;      // tile 单位不确定半径
    double sigma_yaw_deg = 10.0;
    double w_vo = 0.0;
    bool yaw_known = true;
};

} // namespace petit::nav
