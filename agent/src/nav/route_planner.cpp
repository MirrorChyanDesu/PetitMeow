#include "petit/nav/route_planner.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

namespace petit::nav {

namespace {

constexpr double kSqrt2 = 1.4142135623730950488;

double octile_heuristic(Point a, Point b, bool allow_diagonal) {
    const double dx = static_cast<double>(std::abs(a.x - b.x));
    const double dy = static_cast<double>(std::abs(a.y - b.y));
    if (!allow_diagonal) {
        return dx + dy;
    }
    return (dx + dy) + (kSqrt2 - 2.0) * std::min(dx, dy);
}

bool species_matches_mode(const MapObject& obj, std::string_view mode) {
    if (mode == "plain_only") {
        return obj.species == "plain";
    }
    if (mode == "fruit_only") {
        return obj.species == "fruit";
    }
    if (mode == "shake_only") {
        return obj.species == "fruit" && obj.has_fruit_now;
    }
    // "all" / "shake_then_chop" 等均保留 plain 与 fruit。
    return obj.species == "plain" || obj.species == "fruit";
}

Point target_grid_point(const WeightedTraversableGrid& grid, const MapObject& obj) {
    if (grid.empty()) {
        return {0, 0};
    }
    const int ax = std::clamp(static_cast<int>(std::floor(obj.approach_x)), 0, grid.width() - 1);
    const int ay = std::clamp(static_cast<int>(std::floor(obj.approach_y)), 0, grid.height() - 1);
    if (grid.is_walkable(ax, ay)) {
        return {ax, ay};
    }
    if (const auto spot = select_approach_xy(grid, obj, 3); spot.has_value()) {
        return {spot->gx, spot->gy};
    }
    const int tx = std::clamp(static_cast<int>(std::floor(obj.x)), 0, grid.width() - 1);
    const int ty = std::clamp(static_cast<int>(std::floor(obj.y)), 0, grid.height() - 1);
    return {tx, ty};
}

bool is_flat_terrain_cell(const WeightedTraversableGrid& grid, int gx, int gy) {
    if (!grid.in_bounds(gx, gy)) {
        return false;
    }
    const GridCellKind kind = grid.cell_kind(gx, gy);
    return kind == GridCellKind::Walkable || kind == GridCellKind::Bridge;
}

bool is_hazard_kind(GridCellKind kind) {
    return kind == GridCellKind::CliffHigh || kind == GridCellKind::WaterDeep;
}

std::optional<Point> resolve_start_cell(const WeightedTraversableGrid& grid,
                                        Point start,
                                        int snap_radius,
                                        bool allow_inbounds_unwalkable_fallback) {
    const bool oob = !grid.in_bounds(start.x, start.y);
    if (!oob && grid.is_walkable(start.x, start.y)) {
        return start;
    }
    if (snap_radius > 0) {
        if (auto snapped = grid.nearest_walkable_cell(start.x, start.y, snap_radius, false);
            snapped.has_value()) {
            return snapped;
        }
    }
    const GridCellKind kind = oob ? GridCellKind::Blocked : grid.cell_kind(start.x, start.y);
    const bool relax_eligible =
        oob || kind == GridCellKind::WaterDeep || kind == GridCellKind::Blocked;
    if (relax_eligible) {
        // 起点越界或落入深海/封堵格时自动放宽吸附半径至 max(snap_radius, 14)，防止岸边/桥头起步空路径。
        return grid.nearest_walkable_cell(start.x, start.y, std::max(snap_radius, 14), false);
    }
    if (allow_inbounds_unwalkable_fallback && !oob) {
        return start;
    }
    return std::nullopt;
}

} // namespace

void apply_hazard_soft_buffer(GridData& grid, double edge_cost, double corridor_cost) {
    if (grid.empty()) {
        grid.soft_cost.clear();
        return;
    }
    const int w = grid.width;
    const int h = grid.height;
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    grid.soft_cost.assign(n, 0.0f);

    auto hazard_at = [&](int gx, int gy) -> bool {
        return grid.in_bounds(gx, gy) && is_hazard_kind(grid.get(gx, gy));
    };

    bool any_hazard = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (is_hazard_kind(static_cast<GridCellKind>(grid.cells[i]))) {
            any_hazard = true;
            break;
        }
    }
    if (!any_hazard) {
        return;
    }

    const double ec = std::max(1.0, edge_cost);
    const double cc = std::max(ec, corridor_cost);
    const float edge_extra = static_cast<float>(ec - 1.0);
    const float corridor_extra = static_cast<float>(cc - 1.0);
    if (edge_extra <= 0.0f && corridor_extra <= 0.0f) {
        return;
    }

    for (int gy = 0; gy < h; ++gy) {
        const auto row_off = static_cast<std::size_t>(gy) * static_cast<std::size_t>(w);
        for (int gx = 0; gx < w; ++gx) {
            // 仅对 Walkable 格施加软绕行缓冲，绝不抬高 Bridge 或改写任何不可通行格。
            if (grid.get(gx, gy) != GridCellKind::Walkable) {
                continue;
            }
            // 使用 4 邻域紧邻判据：陡崖/深水沿线与夹缝全覆盖，同时不误伤木桥与窄河正交登陆格。
            const bool near_h = hazard_at(gx - 1, gy) || hazard_at(gx + 1, gy) ||
                                hazard_at(gx, gy - 1) || hazard_at(gx, gy + 1);
            if (!near_h) {
                continue;
            }
            const bool has_l = hazard_at(gx - 1, gy) || hazard_at(gx - 2, gy);
            const bool has_r = hazard_at(gx + 1, gy) || hazard_at(gx + 2, gy);
            const bool has_u = hazard_at(gx, gy - 1) || hazard_at(gx, gy - 2);
            const bool has_d = hazard_at(gx, gy + 1) || hazard_at(gx, gy + 2);
            const bool pinched = (has_l && has_r) || (has_u && has_d);
            grid.soft_cost[row_off + static_cast<std::size_t>(gx)] =
                pinched ? corridor_extra : edge_extra;
        }
    }
}

WeightedTraversableGrid::WeightedTraversableGrid(GridData data) : data_(std::move(data)) {
    if (!data_.empty() &&
        data_.soft_cost.size() !=
            static_cast<std::size_t>(data_.width) * static_cast<std::size_t>(data_.height)) {
        refresh_soft_buffer();
    }
}

void WeightedTraversableGrid::refresh_soft_buffer() {
    apply_hazard_soft_buffer(data_);
}

void WeightedTraversableGrid::apply_cell_overrides(const std::vector<CellOverride>& overrides) {
    for (const auto& ov : overrides) {
        if (!in_bounds(ov.gx, ov.gy)) {
            continue;
        }
        if (ov.kind == "blocked") {
            data_.set(ov.gx, ov.gy, GridCellKind::Blocked);
        } else if (ov.kind == "walkable") {
            data_.set(ov.gx, ov.gy, GridCellKind::Walkable);
        }
    }
    refresh_soft_buffer();
}

std::optional<Point> WeightedTraversableGrid::nearest_walkable_cell(int gx,
                                                                    int gy,
                                                                    int max_radius,
                                                                    bool prefer_no_jump) const {
    if (empty()) {
        return std::nullopt;
    }
    if (in_bounds(gx, gy) && is_walkable(gx, gy) && (!prefer_no_jump || !requires_jump(gx, gy))) {
        return Point{gx, gy};
    }
    const int rad_max = std::max(0, max_radius);
    std::optional<Point> best;
    double best_key = kInfCost;
    for (int rad = 0; rad <= rad_max; ++rad) {
        for (int dy = -rad; dy <= rad; ++dy) {
            for (int dx = -rad; dx <= rad; ++dx) {
                if (std::max(std::abs(dx), std::abs(dy)) != rad) {
                    continue;
                }
                const int nx = gx + dx;
                const int ny = gy + dy;
                if (!in_bounds(nx, ny) || !is_walkable(nx, ny)) {
                    continue;
                }
                const double key = std::hypot(static_cast<double>(dx), static_cast<double>(dy)) +
                                   ((prefer_no_jump && requires_jump(nx, ny)) ? 1.5 : 0.0);
                if (!best.has_value() || key < best_key) {
                    best_key = key;
                    best = Point{nx, ny};
                }
            }
        }
        if (best.has_value() && (!prefer_no_jump || !requires_jump(best->x, best->y))) {
            return best;
        }
    }
    return best;
}

double WeightedTraversableGrid::edge_cost(int x0, int y0, int x1, int y1, bool* out_jump) const {
    if (out_jump != nullptr) {
        *out_jump = false;
    }
    if (!in_bounds(x0, y0) || !in_bounds(x1, y1)) {
        return kInfCost;
    }
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    if (std::abs(dx) > 1 || std::abs(dy) > 1 || (dx == 0 && dy == 0)) {
        return kInfCost;
    }
    const double dst_cost = cell_cost(x1, y1);
    if (!std::isfinite(dst_cost)) {
        return kInfCost;
    }
    if (is_edge_blacklisted({x0, y0, x1, y1})) {
        return kInfCost;
    }
    const bool is_diag = (dx != 0 && dy != 0);
    if (is_diag) {
        // 禁止斜向穿角穿过树干/建筑/深水拐角。
        if (!is_walkable(x0 + dx, y0) || !is_walkable(x0, y0 + dy)) {
            return kInfCost;
        }
        if (is_edge_blacklisted({x0, y0, x0 + dx, y0}) ||
            is_edge_blacklisted({x0, y0, x0, y0 + dy})) {
            return kInfCost;
        }
    }
    const bool jump = requires_jump(x1, y1);
    if (out_jump != nullptr) {
        *out_jump = jump;
    }
    return dst_cost * (is_diag ? kSqrt2 : 1.0);
}

bool WeightedTraversableGrid::record_jump_failure(const GridEdge& edge) {
    const GridEdge key = edge.canonical();
    const int cnt = ++jump_fail_counts_[key];
    if (cnt >= kJumpFailBlacklistThreshold) {
        blacklisted_edges_.insert(key);
        return true;
    }
    return false;
}

int WeightedTraversableGrid::block_jump_cell_edges(int gx, int gy) {
    if (!in_bounds(gx, gy)) {
        return 0;
    }
    static constexpr int kDx8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static constexpr int kDy8[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    int added = 0;
    for (int d = 0; d < 8; ++d) {
        const int nx = gx + kDx8[d];
        const int ny = gy + kDy8[d];
        if (!in_bounds(nx, ny)) {
            continue;
        }
        const GridEdge key = GridEdge{gx, gy, nx, ny}.canonical();
        if (blacklisted_edges_.insert(key).second) {
            ++added;
        }
    }
    return added;
}

void WeightedTraversableGrid::record_jump_success(const GridEdge& edge) {
    jump_fail_counts_.erase(edge.canonical());
}

bool WeightedTraversableGrid::is_edge_blacklisted(const GridEdge& edge) const {
    return blacklisted_edges_.count(edge.canonical()) > 0;
}

void WeightedTraversableGrid::clear_session_blacklist() {
    jump_fail_counts_.clear();
    blacklisted_edges_.clear();
}

AStarResult plan_path_astar(const WeightedTraversableGrid& grid,
                            Point start,
                            Point goal,
                            bool allow_diagonal,
                            int snap_radius) {
    AStarResult res{};
    if (grid.empty()) {
        return res;
    }
    const auto eff_start_opt = resolve_start_cell(grid, start, snap_radius, snap_radius <= 0);
    if (!eff_start_opt.has_value()) {
        return res;
    }
    Point eff_goal = goal;
    if (!grid.in_bounds(eff_goal.x, eff_goal.y) || !grid.is_walkable(eff_goal.x, eff_goal.y)) {
        if (snap_radius <= 0) {
            return res;
        }
        const auto snapped_goal = grid.nearest_walkable_cell(goal.x, goal.y, snap_radius, false);
        if (!snapped_goal.has_value()) {
            return res;
        }
        eff_goal = *snapped_goal;
    }
    const Point eff_start = *eff_start_opt;
    if (eff_start == eff_goal) {
        res.found = true;
        res.total_cost = 0.0;
        res.waypoints.push_back({eff_start.x, eff_start.y, eff_start.x + 0.5, eff_start.y + 0.5,
                                 grid.requires_jump(eff_start.x, eff_start.y)});
        return res;
    }

    const int w = grid.width();
    const int h = grid.height();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    auto idx_of = [w](int x, int y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
    };

    std::vector<double> g_score(n, kInfCost);
    std::vector<int> parent(n, -1);
    std::vector<std::uint8_t> step_jump(n, 0);
    std::vector<std::uint8_t> closed(n, 0);

    struct OpenNode {
        double f = 0.0;
        double g = 0.0;
        int idx = 0;
        bool operator>(const OpenNode& rhs) const {
            if (f != rhs.f) return f > rhs.f;
            return g > rhs.g;
        }
    };
    std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;

    const std::size_t sidx = idx_of(eff_start.x, eff_start.y);
    const std::size_t gidx = idx_of(eff_goal.x, eff_goal.y);
    g_score[sidx] = 0.0;
    open.push({octile_heuristic(eff_start, eff_goal, allow_diagonal), 0.0, static_cast<int>(sidx)});

    static constexpr int kDx8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static constexpr int kDy8[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    const int dir_count = allow_diagonal ? 8 : 4;

    while (!open.empty()) {
        const OpenNode cur = open.top();
        open.pop();
        const auto cidx = static_cast<std::size_t>(cur.idx);
        if (closed[cidx] != 0) {
            continue;
        }
        closed[cidx] = 1;
        ++res.expanded_nodes;

        if (cidx == gidx) {
            res.found = true;
            res.total_cost = g_score[gidx];
            std::vector<Waypoint> rev;
            int trace = static_cast<int>(gidx);
            while (trace >= 0) {
                const int tx = trace % w;
                const int ty = trace / w;
                rev.push_back({tx, ty, tx + 0.5, ty + 0.5,
                               step_jump[static_cast<std::size_t>(trace)] != 0});
                if (static_cast<std::size_t>(trace) == sidx) {
                    break;
                }
                trace = parent[static_cast<std::size_t>(trace)];
            }
            std::reverse(rev.begin(), rev.end());
            res.waypoints = std::move(rev);
            return res;
        }

        const int cx = cur.idx % w;
        const int cy = cur.idx / w;
        for (int d = 0; d < dir_count; ++d) {
            const int nx = cx + kDx8[d];
            const int ny = cy + kDy8[d];
            if (!grid.in_bounds(nx, ny)) {
                continue;
            }
            const std::size_t nidx = idx_of(nx, ny);
            if (closed[nidx] != 0) {
                continue;
            }
            bool jump = false;
            const double ec = grid.edge_cost(cx, cy, nx, ny, &jump);
            if (!std::isfinite(ec)) {
                continue;
            }
            const double ng = g_score[cidx] + ec;
            if (ng + 1e-12 < g_score[nidx]) {
                g_score[nidx] = ng;
                parent[nidx] = cur.idx;
                step_jump[nidx] = jump ? 1 : 0;
                const double nf = ng + octile_heuristic({nx, ny}, eff_goal, allow_diagonal);
                open.push({nf, ng, static_cast<int>(nidx)});
            }
        }
    }

    return res;
}

std::optional<ApproachSpot> select_approach_xy(const WeightedTraversableGrid& grid,
                                               const MapObject& obj,
                                               int max_radius) {
    if (grid.empty()) {
        return std::nullopt;
    }
    const double tx = (obj.trunk_x != 0.0 || obj.trunk_y != 0.0) ? obj.trunk_x : obj.x;
    const double ty = (obj.trunk_x != 0.0 || obj.trunk_y != 0.0) ? obj.trunk_y : obj.y;
    const int tgx = std::clamp(static_cast<int>(std::floor(tx)), 0, grid.width() - 1);
    const int tgy = std::clamp(static_cast<int>(std::floor(ty)), 0, grid.height() - 1);
    const int rad = std::clamp(max_radius, 1, 6);

    std::optional<ApproachSpot> best;
    double best_score = 1e18;

    for (int r = 1; r <= rad; ++r) {
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dy)) != r) {
                    continue;
                }
                const int gx = tgx + dx;
                const int gy = tgy + dy;
                if (!grid.in_bounds(gx, gy) || !grid.is_walkable(gx, gy)) {
                    continue;
                }
                int obs_cnt = 0;
                for (int oy = -1; oy <= 1; ++oy) {
                    for (int ox = -1; ox <= 1; ++ox) {
                        if (ox == 0 && oy == 0) continue;
                        if (!grid.is_walkable(gx + ox, gy + oy)) {
                            ++obs_cnt;
                        }
                    }
                }
                const double px = gx + 0.5;
                const double py = gy + 0.5;
                const double dist = std::hypot(px - tx, py - ty);
                const bool diag = (dx != 0 && dy != 0);
                // 优先开放通道（周围障碍少）、非跳跃平地、远离崖/深水软缓冲边沿、紧邻树干正交方向。
                const double score = static_cast<double>(obs_cnt) * 1.6 +
                                     dist * 1.15 +
                                     (grid.requires_jump(gx, gy) ? 8.0 : 0.0) +
                                     grid.data().soft_cost_at(gx, gy) * 0.6 +
                                     (diag ? 0.15 : 0.0);
                if (score < best_score) {
                    best_score = score;
                    ApproachSpot spot{};
                    spot.gx = gx;
                    spot.gy = gy;
                    spot.x = px;
                    spot.y = py;
                    spot.adjacent_obstacles = obs_cnt;
                    spot.face_yaw_deg = normalize_angle_deg(std::atan2(tx - px, -(ty - py)) * kRadToDeg);
                    best = spot;
                }
            }
        }
        // 在半径 1 找到无跳跃开放站位时即可直接返回，避免远离树干无法挥斧。
        if (best.has_value() && !grid.requires_jump(best->gx, best->gy)) {
            break;
        }
    }

    return best;
}

TargetFilterResult filter_targets_with_overrides(
    const std::vector<MapObject>& objects,
    const UserMapOverrides& overrides,
    std::string_view task_tag,
    const std::set<std::string>& completed_ids,
    std::string_view species_mode) {
    TargetFilterResult out{};

    // 1. 合并自动检测对象与 custom_nodes，并应用 type_overrides。
    std::vector<MapObject> merged;
    merged.reserve(objects.size() + overrides.custom_nodes.size());
    std::unordered_map<std::string, std::size_t> id_to_idx;

    for (const auto& o : objects) {
        if (o.removed || o.id.empty()) {
            continue;
        }
        id_to_idx[o.id] = merged.size();
        merged.push_back(o);
    }

    for (const auto& cn : overrides.custom_nodes) {
        if (cn.id.empty()) {
            continue;
        }
        const auto it = id_to_idx.find(cn.id);
        if (it != id_to_idx.end()) {
            auto& dst = merged[it->second];
            dst.species = cn.species;
            dst.has_fruit_now = (cn.species == "fruit");
            dst.x = cn.x;
            dst.y = cn.y;
            dst.trunk_x = cn.x;
            dst.trunk_y = cn.y;
            dst.approach_x = cn.x;
            dst.approach_y = cn.y;
        } else {
            MapObject m{};
            m.id = cn.id;
            m.species = cn.species;
            m.has_fruit_now = (cn.species == "fruit");
            m.x = cn.x;
            m.y = cn.y;
            m.trunk_x = cn.x;
            m.trunk_y = cn.y;
            m.approach_x = cn.x;
            m.approach_y = cn.y;
            m.confidence = 1.0;
            m.detector = "user_custom";
            id_to_idx[m.id] = merged.size();
            merged.push_back(std::move(m));
        }
    }

    for (auto& m : merged) {
        const auto it = overrides.type_overrides.find(m.id);
        if (it != overrides.type_overrides.end() && !it->second.empty()) {
            const bool was_fruit = (m.species == "fruit");
            m.species = it->second;
            if (m.species == "fruit" && !was_fruit) {
                m.has_fruit_now = true;
            } else if (m.species != "fruit") {
                m.has_fruit_now = false;
            }
        }
    }

    const std::set<std::string> excluded_set(overrides.excluded_ids.begin(),
                                             overrides.excluded_ids.end());
    const std::set<std::string> force_set(overrides.force_included_ids.begin(),
                                          overrides.force_included_ids.end());
    const std::set<std::string> fp_set(overrides.runtime_false_positives.begin(),
                                       overrides.runtime_false_positives.end());

    std::vector<const MapZone*> active_inc;
    for (const auto& z : overrides.include_zones) {
        if (z.matches_task(task_tag)) {
            active_inc.push_back(&z);
        }
    }
    std::vector<const MapZone*> active_exc;
    for (const auto& z : overrides.exclude_zones) {
        if (z.matches_task(task_tag)) {
            active_exc.push_back(&z);
        }
    }
    out.active_include_zone_count = static_cast<int>(active_inc.size());
    out.active_exclude_zone_count = static_cast<int>(active_exc.size());

    const bool enforce_include_whitelist =
        !active_inc.empty() && overrides.zone_mode != "ignore";
    const bool woodcutting_only = (task_tag == "woodcutting");

    // 2. 严格优先级筛选：
    // completed_ids -> excluded_ids -> force_included_ids -> include_zones -> exclude_zones -> runtime_false_positives。
    for (const auto& m : merged) {
        if (woodcutting_only && m.species != "fruit" && m.species != "plain") {
            continue;
        }
        ++out.total_trees;
        if (woodcutting_only && !species_matches_mode(m, species_mode)) {
            continue;
        }
        if (completed_ids.count(m.id) > 0) {
            out.completed_ids.push_back(m.id);
            continue;
        }
        if (excluded_set.count(m.id) > 0) {
            out.excluded_manual_ids.push_back(m.id);
            continue;
        }
        if (force_set.count(m.id) > 0) {
            out.active_ids.push_back(m.id);
            out.active_targets.push_back(m);
            continue;
        }
        if (enforce_include_whitelist) {
            bool inside_any = false;
            for (const MapZone* z : active_inc) {
                if (z->contains(m.x, m.y)) {
                    inside_any = true;
                    break;
                }
            }
            if (!inside_any) {
                out.excluded_by_zone_ids.push_back(m.id);
                continue;
            }
        }
        bool in_exclude = false;
        for (const MapZone* z : active_exc) {
            if (z->contains(m.x, m.y)) {
                in_exclude = true;
                break;
            }
        }
        if (in_exclude) {
            out.excluded_by_zone_ids.push_back(m.id);
            continue;
        }
        if (fp_set.count(m.id) > 0) {
            out.false_positive_ids.push_back(m.id);
            continue;
        }
        out.active_ids.push_back(m.id);
        out.active_targets.push_back(m);
    }

    return out;
}

TspPlanResult plan_partitioned_tsp(const WeightedTraversableGrid& grid,
                                   Vec2d start_xy,
                                   const std::vector<MapObject>& targets,
                                   int max_targets,
                                   int snap_radius) {
    TspPlanResult res{};
    if (targets.empty()) {
        return res;
    }

    Point cur_pt{static_cast<int>(std::lround(start_xy.x)),
                 static_cast<int>(std::lround(start_xy.y))};
    if (!grid.empty()) {
        const Point raw_start{static_cast<int>(std::floor(start_xy.x)),
                              static_cast<int>(std::floor(start_xy.y))};
        const auto resolved_start = resolve_start_cell(grid, raw_start, snap_radius, false);
        if (!resolved_start.has_value()) {
            return res;
        }
        cur_pt = *resolved_start;
    }

    const std::size_t n = targets.size();
    std::vector<Point> pts(n);
    for (std::size_t i = 0; i < n; ++i) {
        pts[i] = target_grid_point(grid, targets[i]);
    }

    // 1. 按平地/木桥（Walkable / Bridge，无视软缓冲附加代价防分区碎片化）连通分量聚类，避免无谓频繁跨河/跳崖。
    std::map<int, std::vector<std::size_t>> clusters_map;
    int start_zone_id = -1;
    if (!grid.empty()) {
        const int w = grid.width();
        const int h = grid.height();
        std::vector<int> comp(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), -1);
        int next_comp = 0;
        std::queue<Point> q;
        static constexpr int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int kDy[8] = {0, 0, 1, -1, 1, -1, 1, -1};

        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const auto cidx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                  static_cast<std::size_t>(x);
                if (comp[cidx] >= 0 || !is_flat_terrain_cell(grid, x, y)) {
                    continue;
                }
                const int cid = next_comp++;
                comp[cidx] = cid;
                q.push({x, y});
                while (!q.empty()) {
                    const Point p = q.front();
                    q.pop();
                    for (int d = 0; d < 8; ++d) {
                        const int nx = p.x + kDx[d];
                        const int ny = p.y + kDy[d];
                        if (!is_flat_terrain_cell(grid, nx, ny)) continue;
                        const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                          static_cast<std::size_t>(nx);
                        if (comp[nidx] >= 0) continue;
                        if (kDx[d] != 0 && kDy[d] != 0) {
                            if (!is_flat_terrain_cell(grid, p.x + kDx[d], p.y) ||
                                !is_flat_terrain_cell(grid, p.x, p.y + kDy[d])) {
                                continue;
                            }
                        }
                        if (grid.is_edge_blacklisted({p.x, p.y, nx, ny})) continue;
                        comp[nidx] = cid;
                        q.push({nx, ny});
                    }
                }
            }
        }
        auto sample_zone = [&](Point pt) -> int {
            if (grid.in_bounds(pt.x, pt.y)) {
                const int direct = comp[static_cast<std::size_t>(pt.y) * static_cast<std::size_t>(w) +
                                        static_cast<std::size_t>(pt.x)];
                if (direct >= 0) {
                    return direct;
                }
            }
            for (int r = 1; r <= 4; ++r) {
                for (int dy = -r; dy <= r; ++dy) {
                    for (int dx = -r; dx <= r; ++dx) {
                        if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                        const int nx = pt.x + dx;
                        const int ny = pt.y + dy;
                        if (!grid.in_bounds(nx, ny)) continue;
                        const int cid = comp[static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                             static_cast<std::size_t>(nx)];
                        if (cid >= 0) {
                            return cid;
                        }
                    }
                }
            }
            return -1;
        };
        start_zone_id = sample_zone(cur_pt);
        for (std::size_t i = 0; i < n; ++i) {
            clusters_map[sample_zone(pts[i])].push_back(i);
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            clusters_map[0].push_back(i);
        }
    }

    std::vector<int> cluster_zone_ids;
    std::vector<std::vector<std::size_t>> clusters;
    cluster_zone_ids.reserve(clusters_map.size());
    clusters.reserve(clusters_map.size());
    for (auto& [cid, members] : clusters_map) {
        cluster_zone_ids.push_back(cid);
        clusters.push_back(std::move(members));
    }
    res.cluster_count = static_cast<int>(clusters.size());

    auto pair_cost = [&](Point a, Point b, bool allow_astar) -> double {
        const double eu = std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y));
        if (!allow_astar || grid.empty()) {
            return eu;
        }
        const auto r = plan_path_astar(grid, a, b, true, snap_radius);
        return r.found ? r.total_cost : (1e5 + eu);
    };

    const bool use_astar_global = !grid.empty() && n <= 40u;

    std::vector<bool> cluster_done(clusters.size(), false);
    double total_cost = 0.0;

    for (std::size_t step = 0; step < clusters.size(); ++step) {
        // 优先清完起点所在平地连通区，其余选距当前位置最近的未访问聚类。
        std::size_t best_c = 0;
        bool picked_start_zone = false;
        if (step == 0 && start_zone_id >= 0) {
            for (std::size_t c = 0; c < clusters.size(); ++c) {
                if (!cluster_done[c] && cluster_zone_ids[c] == start_zone_id) {
                    best_c = c;
                    picked_start_zone = true;
                    break;
                }
            }
        }
        if (!picked_start_zone) {
            double best_cd = 1e18;
            for (std::size_t c = 0; c < clusters.size(); ++c) {
                if (cluster_done[c]) continue;
                for (std::size_t idx : clusters[c]) {
                    const double d = pair_cost(cur_pt, pts[idx], use_astar_global);
                    if (d < best_cd) {
                        best_cd = d;
                        best_c = c;
                    }
                }
            }
        }
        cluster_done[best_c] = true;
        const auto& members = clusters[best_c];
        const std::size_t m = members.size();
        const bool use_astar_local = !grid.empty() && m <= 36u;

        // 预计算聚类内对称距离矩阵与起点距离。
        std::vector<double> d_start(m, 0.0);
        std::vector<double> d_mat(m * m, 0.0);
        for (std::size_t i = 0; i < m; ++i) {
            d_start[i] = pair_cost(cur_pt, pts[members[i]], use_astar_local);
            for (std::size_t j = i + 1; j < m; ++j) {
                const double d = pair_cost(pts[members[i]], pts[members[j]], use_astar_local);
                d_mat[i * m + j] = d;
                d_mat[j * m + i] = d;
            }
        }

        // 最近邻构造初始访问序。
        std::vector<std::size_t> tour;
        tour.reserve(m);
        std::vector<bool> used(m, false);
        std::size_t first = 0;
        for (std::size_t i = 1; i < m; ++i) {
            if (d_start[i] < d_start[first]) {
                first = i;
            }
        }
        tour.push_back(first);
        used[first] = true;
        for (std::size_t k = 1; k < m; ++k) {
            const std::size_t last = tour.back();
            std::size_t nxt = m;
            double best_d = 1e18;
            for (std::size_t i = 0; i < m; ++i) {
                if (!used[i] && d_mat[last * m + i] < best_d) {
                    best_d = d_mat[last * m + i];
                    nxt = i;
                }
            }
            tour.push_back(nxt);
            used[nxt] = true;
        }

        // 2-opt 局部优化（开放路径：含 cur_pt -> tour[0]）。
        auto tour_len = [&](const std::vector<std::size_t>& t) {
            if (t.empty()) return 0.0;
            double sum = d_start[t[0]];
            for (std::size_t i = 0; i + 1 < t.size(); ++i) {
                sum += d_mat[t[i] * m + t[i + 1]];
            }
            return sum;
        };

        if (m >= 3u) {
            bool improved = true;
            for (int iter = 0; iter < 64 && improved; ++iter) {
                improved = false;
                for (std::size_t i = 0; i + 1 < m; ++i) {
                    for (std::size_t j = i + 1; j < m; ++j) {
                        const double before =
                            ((i == 0) ? d_start[tour[0]] : d_mat[tour[i - 1] * m + tour[i]]) +
                            ((j + 1 < m) ? d_mat[tour[j] * m + tour[j + 1]] : 0.0);
                        const double after =
                            ((i == 0) ? d_start[tour[j]] : d_mat[tour[i - 1] * m + tour[j]]) +
                            ((j + 1 < m) ? d_mat[tour[i] * m + tour[j + 1]] : 0.0);
                        if (after + 1e-6 < before) {
                            std::reverse(tour.begin() + static_cast<std::ptrdiff_t>(i),
                                         tour.begin() + static_cast<std::ptrdiff_t>(j + 1));
                            improved = true;
                        }
                    }
                }
            }
        }

        total_cost += tour_len(tour);
        for (std::size_t local_i : tour) {
            const std::size_t g_idx = members[local_i];
            res.ordered_indices.push_back(g_idx);
            res.ordered_ids.push_back(targets[g_idx].id);
            cur_pt = pts[g_idx];
            if (max_targets > 0 && static_cast<int>(res.ordered_indices.size()) >= max_targets) {
                res.total_cost = total_cost;
                return res;
            }
        }
    }

    res.total_cost = total_cost;
    return res;
}

double min_neighbor_tree_distance(const std::vector<MapObject>& objects, std::size_t target_idx) {
    if (target_idx >= objects.size()) {
        return kInfCost;
    }
    const auto& self = objects[target_idx];
    double best = kInfCost;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        if (i == target_idx || objects[i].removed) {
            continue;
        }
        if (objects[i].species != "fruit" && objects[i].species != "plain") {
            continue;
        }
        const double d = std::hypot(objects[i].x - self.x, objects[i].y - self.y);
        if (d < best) {
            best = d;
        }
    }
    return best;
}

CalibrationCorridor find_open_calibration_corridor(const WeightedTraversableGrid& grid,
                                                   Vec2d start_xy,
                                                   const std::vector<MapObject>& obstacles,
                                                   double min_clear_tiles) {
    CalibrationCorridor out{};
    out.start_xy = start_xy;
    out.end_xy = start_xy;
    if (grid.empty() || !std::isfinite(start_xy.x) || !std::isfinite(start_xy.y)) {
        return out;
    }

    const double gw_d = static_cast<double>(grid.width());
    const double gh_d = static_cast<double>(grid.height());
    const double req_clear = std::max(0.5, min_clear_tiles);
    const double max_clear = std::max(8.0, req_clear * 2.5);
    const bool fine_grid = (grid.tile_size_px() > 0.0 && grid.tile_size_px() <= 12.0);
    const double step = fine_grid ? 0.5 : 0.2;
    const double avoid_r = fine_grid ? std::max(1.5, 22.0 / std::max(1.0, grid.tile_size_px())) : 0.85;
    const double avoid_r2 = avoid_r * avoid_r;
    constexpr double kMaxCalibCellCost = 1.25;

    // 预筛附近非移除障碍坐标（树冠/树干与建筑中心），避免每步扫描全岛对象表。
    const double filter_r2 = (max_clear + avoid_r + 2.0) * (max_clear + avoid_r + 2.0);
    std::vector<Vec2d> avoid_pts;
    avoid_pts.reserve(obstacles.size());
    for (const auto& obj : obstacles) {
        if (obj.removed) {
            continue;
        }
        auto push_if_near = [&](double ox, double oy) {
            if (!std::isfinite(ox) || !std::isfinite(oy)) return;
            const double dx = ox - start_xy.x;
            const double dy = oy - start_xy.y;
            if (dx * dx + dy * dy <= filter_r2) {
                avoid_pts.push_back({ox, oy});
            }
        };
        push_if_near(obj.x, obj.y);
        if ((obj.trunk_x != 0.0 || obj.trunk_y != 0.0) &&
            (std::abs(obj.trunk_x - obj.x) > 0.1 || std::abs(obj.trunk_y - obj.y) > 0.1)) {
            push_if_near(obj.trunk_x, obj.trunk_y);
        }
    }

    // 细格栅按 ±2 格，标准体素格按 ±0.5 tile（加微偏 0.001 消除 .5 格心左右不对称）。
    static constexpr double kLatStandard[5] = {-0.501, -0.25, 0.0, 0.25, 0.501};
    static constexpr double kLatFine[5] = {-2.0, -1.0, 0.0, 1.0, 2.0};
    const double* lat_offsets = fine_grid ? kLatFine : kLatStandard;

    double best_clear = -1.0;
    double best_obs_dist = -1.0;
    double best_heading = 0.0;

    for (int k = 0; k < 16; ++k) {
        const double heading = static_cast<double>(k) * 22.5;
        const double rad = heading * kDegToRad;
        const double ux = std::sin(rad);
        const double uy = -std::cos(rad);
        const double px = -uy;
        const double py = ux;

        double min_av2 = 1e18;
        auto slice_ok = [&](double cx, double cy, bool check_avoid) -> bool {
            if (cx < 0.0 || cx >= gw_d || cy < 0.0 || cy >= gh_d) {
                return false;
            }
            for (int li = 0; li < 5; ++li) {
                const double lx = cx + px * lat_offsets[li];
                const double ly = cy + py * lat_offsets[li];
                if (lx < 0.0 || lx >= gw_d || ly < 0.0 || ly >= gh_d) {
                    return false;
                }
                const int gx = static_cast<int>(std::floor(lx));
                const int gy = static_cast<int>(std::floor(ly));
                if (grid.cell_kind(gx, gy) != GridCellKind::Walkable ||
                    grid.requires_jump(gx, gy) ||
                    grid.cell_cost(gx, gy) > kMaxCalibCellCost + 1e-9) {
                    return false;
                }
            }
            if (check_avoid) {
                for (const Vec2d& av : avoid_pts) {
                    const double dx = av.x - cx;
                    const double dy = av.y - cy;
                    const double d2 = dx * dx + dy * dy;
                    if (d2 < avoid_r2) {
                        return false;
                    }
                    if (d2 < min_av2) {
                        min_av2 = d2;
                    }
                }
            }
            return true;
        };

        if (!slice_ok(start_xy.x, start_xy.y, false)) {
            continue;
        }
        double dist = 0.0;
        while (dist + step <= max_clear + 1e-9) {
            const double next_d = dist + step;
            if (!slice_ok(start_xy.x + ux * next_d, start_xy.y + uy * next_d, true)) {
                break;
            }
            dist = next_d;
        }
        const double obs_d = (min_av2 < 1e17) ? std::sqrt(min_av2) : max_clear;
        if (dist > best_clear + 1e-9 ||
            (std::abs(dist - best_clear) <= 1e-9 && obs_d > best_obs_dist)) {
            best_clear = dist;
            best_obs_dist = obs_d;
            best_heading = heading;
        }
    }

    if (best_clear > 0.0) {
        const double rad = best_heading * kDegToRad;
        out.heading_deg = best_heading;
        out.clear_tiles = best_clear;
        out.end_xy = {start_xy.x + std::sin(rad) * best_clear,
                      start_xy.y - std::cos(rad) * best_clear};
        out.valid = (best_clear + 1e-9 >= req_clear);
    }
    return out;
}

std::optional<Vec2d> find_nearest_calibration_spot(const WeightedTraversableGrid& grid,
                                                   Vec2d start_xy,
                                                   const std::vector<MapObject>& obstacles,
                                                   double min_clear_tiles,
                                                   int max_search_radius) {
    if (grid.empty() || !std::isfinite(start_xy.x) || !std::isfinite(start_xy.y)) {
        return std::nullopt;
    }
    if (find_open_calibration_corridor(grid, start_xy, obstacles, min_clear_tiles).valid) {
        return start_xy;
    }

    const int w = grid.width();
    const int h = grid.height();
    const int sx = std::clamp(static_cast<int>(std::floor(start_xy.x)), 0, w - 1);
    const int sy = std::clamp(static_cast<int>(std::floor(start_xy.y)), 0, h - 1);
    const int rad_limit = std::max(1, max_search_radius);

    std::optional<Point> seed;
    if (is_flat_terrain_cell(grid, sx, sy)) {
        seed = Point{sx, sy};
    } else {
        double best_d = 1e18;
        for (int dy = -6; dy <= 6; ++dy) {
            for (int dx = -6; dx <= 6; ++dx) {
                const int nx = sx + dx;
                const int ny = sy + dy;
                if (!is_flat_terrain_cell(grid, nx, ny)) continue;
                const double d = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
                if (d < best_d) {
                    best_d = d;
                    seed = Point{nx, ny};
                }
            }
        }
    }
    if (!seed.has_value()) {
        return std::nullopt;
    }

    // 4 邻域纯平/木桥 BFS，确保返回的迁址点一定可由 plan_flat_calibration_path 无跳跃抵达。
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> vis(n, 0);
    std::queue<Point> q;
    const auto seed_idx = static_cast<std::size_t>(seed->y) * static_cast<std::size_t>(w) +
                          static_cast<std::size_t>(seed->x);
    vis[seed_idx] = 1;
    q.push(*seed);

    struct SpotCand {
        double dist = 0.0;
        Vec2d xy{};
    };
    std::vector<SpotCand> cands;
    static constexpr int kDx4[4] = {1, -1, 0, 0};
    static constexpr int kDy4[4] = {0, 0, 1, -1};
    constexpr double kMaxCalibCellCost = 1.25;

    while (!q.empty()) {
        const Point cur = q.front();
        q.pop();
        const double cx = cur.x + 0.5;
        const double cy = cur.y + 0.5;
        const double d_start = std::hypot(cx - start_xy.x, cy - start_xy.y);
        if (grid.cell_kind(cur.x, cur.y) == GridCellKind::Walkable &&
            !grid.requires_jump(cur.x, cur.y) &&
            grid.cell_cost(cur.x, cur.y) <= kMaxCalibCellCost + 1e-9 &&
            d_start <= static_cast<double>(rad_limit) + 0.75) {
            cands.push_back({d_start, {cx, cy}});
        }

        for (int d = 0; d < 4; ++d) {
            const int nx = cur.x + kDx4[d];
            const int ny = cur.y + kDy4[d];
            if (!is_flat_terrain_cell(grid, nx, ny)) continue;
            if (std::abs(nx - seed->x) > rad_limit || std::abs(ny - seed->y) > rad_limit) continue;
            if (grid.is_edge_blacklisted({cur.x, cur.y, nx, ny})) continue;
            const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(nx);
            if (vis[nidx] != 0) continue;
            vis[nidx] = 1;
            q.push({nx, ny});
        }
    }

    std::sort(cands.begin(), cands.end(), [](const SpotCand& a, const SpotCand& b) {
        return a.dist < b.dist;
    });
    for (const auto& cand : cands) {
        if (find_open_calibration_corridor(grid, cand.xy, obstacles, min_clear_tiles).valid) {
            return cand.xy;
        }
    }
    return std::nullopt;
}

AStarResult plan_flat_calibration_path(const WeightedTraversableGrid& grid,
                                       Point start,
                                       Point goal) {
    AStarResult res{};
    if (grid.empty() || !is_flat_terrain_cell(grid, start.x, start.y) ||
        !is_flat_terrain_cell(grid, goal.x, goal.y)) {
        return res;
    }
    if (start == goal) {
        res.found = true;
        res.total_cost = 0.0;
        res.waypoints.push_back({start.x, start.y, start.x + 0.5, start.y + 0.5, false});
        return res;
    }

    const int w = grid.width();
    const int h = grid.height();
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    auto idx_of = [w](int x, int y) {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
    };

    std::vector<double> g_score(n, kInfCost);
    std::vector<int> parent(n, -1);
    std::vector<std::uint8_t> closed(n, 0);

    struct OpenNode {
        double f = 0.0;
        double g = 0.0;
        int idx = 0;
        bool operator>(const OpenNode& rhs) const {
            if (f != rhs.f) return f > rhs.f;
            return g > rhs.g;
        }
    };
    std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;

    const std::size_t sidx = idx_of(start.x, start.y);
    const std::size_t gidx = idx_of(goal.x, goal.y);
    g_score[sidx] = 0.0;
    open.push({octile_heuristic(start, goal, false), 0.0, static_cast<int>(sidx)});

    static constexpr int kDx4[4] = {1, -1, 0, 0};
    static constexpr int kDy4[4] = {0, 0, 1, -1};

    while (!open.empty()) {
        const OpenNode cur = open.top();
        open.pop();
        const auto cidx = static_cast<std::size_t>(cur.idx);
        if (closed[cidx] != 0) {
            continue;
        }
        closed[cidx] = 1;
        ++res.expanded_nodes;

        if (cidx == gidx) {
            res.found = true;
            res.total_cost = g_score[gidx];
            std::vector<Waypoint> rev;
            int trace = static_cast<int>(gidx);
            while (trace >= 0) {
                const int tx = trace % w;
                const int ty = trace / w;
                rev.push_back({tx, ty, tx + 0.5, ty + 0.5, false});
                if (static_cast<std::size_t>(trace) == sidx) {
                    break;
                }
                trace = parent[static_cast<std::size_t>(trace)];
            }
            std::reverse(rev.begin(), rev.end());
            res.waypoints = std::move(rev);
            return res;
        }

        const int cx = cur.idx % w;
        const int cy = cur.idx / w;
        for (int d = 0; d < 4; ++d) {
            const int nx = cx + kDx4[d];
            const int ny = cy + kDy4[d];
            if (!is_flat_terrain_cell(grid, nx, ny)) {
                continue;
            }
            const std::size_t nidx = idx_of(nx, ny);
            if (closed[nidx] != 0) {
                continue;
            }
            if (grid.is_edge_blacklisted({cx, cy, nx, ny})) {
                continue;
            }
            const double step_cost = grid.cell_cost(nx, ny);
            if (!std::isfinite(step_cost)) {
                continue;
            }
            const double ng = g_score[cidx] + step_cost;
            if (ng + 1e-12 < g_score[nidx]) {
                g_score[nidx] = ng;
                parent[nidx] = cur.idx;
                const double nf = ng + octile_heuristic({nx, ny}, goal, false);
                open.push({nf, ng, static_cast<int>(nidx)});
            }
        }
    }

    return res;
}

} // namespace petit::nav
