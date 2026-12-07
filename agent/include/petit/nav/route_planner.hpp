#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

// 对紧邻 CliffHigh / WaterDeep 的 Walkable 格施加软绕行附加代价（1 格边沿总代价 >= 2.2，
// 2 格双侧夹缝 >= 4.5）；绝不修改 Bridge 或将格设为 +INF。
void apply_hazard_soft_buffer(GridData& grid,
                              double edge_cost = 2.2,
                              double corridor_cost = 4.5);

// 加权可通行栅格（支持 user_overrides.cell_overrides、软绕行缓冲与当次会话连跳失败动态封边）。
class WeightedTraversableGrid {
public:
    static constexpr int kJumpFailBlacklistThreshold = 2;

    WeightedTraversableGrid() = default;
    explicit WeightedTraversableGrid(GridData data);

    int width() const { return data_.width; }
    int height() const { return data_.height; }
    double tile_size_px() const { return data_.tile_size_px; }
    bool empty() const { return data_.empty(); }
    bool in_bounds(int gx, int gy) const { return data_.in_bounds(gx, gy); }

    const GridData& data() const { return data_; }
    GridCellKind cell_kind(int gx, int gy) const { return data_.get(gx, gy); }
    void set_cell_kind(int gx, int gy, GridCellKind kind) { data_.set(gx, gy, kind); }

    // Walkable 格附加 CliffHigh / WaterDeep 软绕行缓冲代价，其余地形保持基础代价。
    double cell_cost(int gx, int gy) const {
        const GridCellKind kind = data_.get(gx, gy);
        const double base = cell_base_cost(kind);
        return (kind == GridCellKind::Walkable) ? (base + data_.soft_cost_at(gx, gy)) : base;
    }
    bool is_walkable(int gx, int gy) const { return cell_is_walkable(data_.get(gx, gy)); }
    bool requires_jump(int gx, int gy) const { return cell_requires_jump(data_.get(gx, gy)); }

    // 重新计算 data_.soft_cost（构造时若 soft_cost 为空与 apply_cell_overrides 后自动调用）。
    void refresh_soft_buffer();

    void apply_cell_overrides(const std::vector<CellOverride>& overrides);

    // 在 Chebyshev 半径 <= max_radius 内查找最近可通行格（支持出界起点吸附）。
    std::optional<Point> nearest_walkable_cell(int gx,
                                               int gy,
                                               int max_radius = 6,
                                               bool prefer_no_jump = false) const;

    // 计算相邻两格的转移代价；若不可达或被会话封边则返回 +INF。
    double edge_cost(int x0, int y0, int x1, int y1, bool* out_jump = nullptr) const;

    // 连续 2 次起跳失败将无向边加入当次会话黑名单（返回 true 表示已封边）。
    bool record_jump_failure(const GridEdge& edge);
    // 将以 (gx, gy) 为端点的全部 8 邻域无向边加入当次会话黑名单，返回新增封边数。
    int block_jump_cell_edges(int gx, int gy);
    void record_jump_success(const GridEdge& edge);
    bool is_edge_blacklisted(const GridEdge& edge) const;
    void clear_session_blacklist();
    std::size_t blacklisted_edge_count() const { return blacklisted_edges_.size(); }

private:
    GridData data_;
    std::map<GridEdge, int> jump_fail_counts_;
    std::set<GridEdge> blacklisted_edges_;
};

struct AStarResult {
    bool found = false;
    double total_cost = kInfCost;
    std::vector<Waypoint> waypoints;
    int expanded_nodes = 0;
};

// 加权 A* 寻路（支持 8 邻域防穿角、jump=true 路点标记；起点越界或落入 WaterDeep/Blocked 时
// 自动放宽至 max(snap_radius, 14) 格吸附到最近可通行岸边）。
AStarResult plan_path_astar(const WeightedTraversableGrid& grid,
                            Point start,
                            Point goal,
                            bool allow_diagonal = true,
                            int snap_radius = 0);

struct ApproachSpot {
    int gx = 0;
    int gy = 0;
    double x = 0.0;
    double y = 0.0;
    double face_yaw_deg = 0.0;
    int adjacent_obstacles = 0;
};

// 在树干周围挑选最靠近开放通道（邻域障碍最少、优先平地非跳跃格）的站位格。
std::optional<ApproachSpot> select_approach_xy(const WeightedTraversableGrid& grid,
                                               const MapObject& obj,
                                               int max_radius = 2);

struct TargetFilterResult {
    std::vector<MapObject> active_targets;
    std::vector<std::string> active_ids;
    std::vector<std::string> excluded_by_zone_ids;
    std::vector<std::string> excluded_manual_ids;
    std::vector<std::string> false_positive_ids;
    std::vector<std::string> completed_ids;
    int total_trees = 0;
    int active_include_zone_count = 0;
    int active_exclude_zone_count = 0;
};

// 严格优先级过滤（与 Android Kotlin IslandTargetFilter.evaluate 1:1 对齐）：
// 合并 custom_nodes & type_overrides -> 跳过 completed_ids -> 跳过 excluded_ids ->
// 保留 force_included_ids -> 若存在匹配 task_tag（或 "*"）的 include_zones 则仅保留框内目标 ->
// 排除匹配 exclude_zones 内目标 -> 排除 runtime_false_positives（force_included 除外）。
// species_mode: "all" | "plain_only" | "fruit_only" | "shake_then_chop" | "shake_only"。
TargetFilterResult filter_targets_with_overrides(
    const std::vector<MapObject>& objects,
    const UserMapOverrides& overrides,
    std::string_view task_tag,
    const std::set<std::string>& completed_ids,
    std::string_view species_mode = "all");

struct TspPlanResult {
    std::vector<std::size_t> ordered_indices; // 指向输入 targets 的下标
    std::vector<std::string> ordered_ids;
    double total_cost = 0.0;
    int cluster_count = 0;
};

// 平地/木桥连通区聚类（忽略软缓冲附加代价防碎片化）+ 最近邻 + 2-opt 局部优化 TSP
// （支持 max_targets 截断与海边/越界起点自动放宽吸附）。
TspPlanResult plan_partitioned_tsp(const WeightedTraversableGrid& grid,
                                   Vec2d start_xy,
                                   const std::vector<MapObject>& targets,
                                   int max_targets = 0,
                                   int snap_radius = 6);

// 计算树点列表中某目标到最近其他树点的欧氏距离（tile 单位；无邻树返回 +INF）。
double min_neighbor_tree_distance(const std::vector<MapObject>& objects, std::size_t target_idx);

// 平地多速度标定开阔走廊（16 方向 22.5° 射线扫描结果，tile 坐标，正北 0° 顺时针为正）。
struct CalibrationCorridor {
    double heading_deg = 0.0;
    double clear_tiles = 0.0;
    Vec2d start_xy{};
    Vec2d end_xy{};
    bool valid = false;
};

// 沿 16 方向（每 22.5°）扫描宽走廊（半宽 ±0.5 tile，细格栅下 ±2 格），要求全宽 Walkable、
// 无跳跃、cell_cost <= 1.25 且避开树木/建筑障碍。
CalibrationCorridor find_open_calibration_corridor(const WeightedTraversableGrid& grid,
                                                   Vec2d start_xy,
                                                   const std::vector<MapObject>& obstacles,
                                                   double min_clear_tiles = 2.0);

// 在与 start_xy 同连通的 4 邻域平地/木桥域内，寻找距离最近且具备开阔标定直道的平地站位。
std::optional<Vec2d> find_nearest_calibration_spot(const WeightedTraversableGrid& grid,
                                                   Vec2d start_xy,
                                                   const std::vector<MapObject>& obstacles,
                                                   double min_clear_tiles = 2.0,
                                                   int max_search_radius = 24);

// 4 邻域纯平无跳跃 A* 迁址路径（仅允许 Walkable / Bridge，绝不翻崖或跨河起跳）。
AStarResult plan_flat_calibration_path(const WeightedTraversableGrid& grid,
                                       Point start,
                                       Point goal);

} // namespace petit::nav
