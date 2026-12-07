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

// 加权可通行栅格（支持 user_overrides.cell_overrides 与当次会话连跳失败动态封边）。
class WeightedTraversableGrid {
public:
    static constexpr int kJumpFailBlacklistThreshold = 2;

    WeightedTraversableGrid() = default;
    explicit WeightedTraversableGrid(GridData data) : data_(std::move(data)) {}

    int width() const { return data_.width; }
    int height() const { return data_.height; }
    double tile_size_px() const { return data_.tile_size_px; }
    bool empty() const { return data_.empty(); }
    bool in_bounds(int gx, int gy) const { return data_.in_bounds(gx, gy); }

    const GridData& data() const { return data_; }
    GridCellKind cell_kind(int gx, int gy) const { return data_.get(gx, gy); }
    void set_cell_kind(int gx, int gy, GridCellKind kind) { data_.set(gx, gy, kind); }

    double cell_cost(int gx, int gy) const { return cell_base_cost(data_.get(gx, gy)); }
    bool is_walkable(int gx, int gy) const { return cell_is_walkable(data_.get(gx, gy)); }
    bool requires_jump(int gx, int gy) const { return cell_requires_jump(data_.get(gx, gy)); }

    void apply_cell_overrides(const std::vector<CellOverride>& overrides);

    // 计算相邻两格的转移代价；若不可达或被会话封边则返回 +INF。
    double edge_cost(int x0, int y0, int x1, int y1, bool* out_jump = nullptr) const;

    // 连续 2 次起跳失败将无向边加入当次会话黑名单（返回 true 表示已封边）。
    bool record_jump_failure(const GridEdge& edge);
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

// 加权 A* 寻路（支持 8 邻域防穿角与 jump=true 路点标记）。
AStarResult plan_path_astar(const WeightedTraversableGrid& grid,
                            Point start,
                            Point goal,
                            bool allow_diagonal = true);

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

// 低代价连通区聚类 + 最近邻 + 2-opt 局部优化 TSP（支持 max_targets 截断）。
TspPlanResult plan_partitioned_tsp(const WeightedTraversableGrid& grid,
                                   Vec2d start_xy,
                                   const std::vector<MapObject>& targets,
                                   int max_targets = 0);

// 计算树点列表中某目标到最近其他树点的欧氏距离（tile 单位；无邻树返回 +INF）。
double min_neighbor_tree_distance(const std::vector<MapObject>& objects, std::size_t target_idx);

} // namespace petit::nav
