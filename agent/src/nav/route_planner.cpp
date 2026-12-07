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

} // namespace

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
                            bool allow_diagonal) {
    AStarResult res{};
    if (grid.empty() || !grid.in_bounds(start.x, start.y) || !grid.in_bounds(goal.x, goal.y)) {
        return res;
    }
    if (!grid.is_walkable(goal.x, goal.y)) {
        return res;
    }
    if (start == goal) {
        res.found = true;
        res.total_cost = 0.0;
        res.waypoints.push_back({start.x, start.y, start.x + 0.5, start.y + 0.5,
                                 grid.requires_jump(start.x, start.y)});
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

    const std::size_t sidx = idx_of(start.x, start.y);
    const std::size_t gidx = idx_of(goal.x, goal.y);
    g_score[sidx] = 0.0;
    open.push({octile_heuristic(start, goal, allow_diagonal), 0.0, static_cast<int>(sidx)});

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
                const double nf = ng + octile_heuristic({nx, ny}, goal, allow_diagonal);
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
                // 优先开放通道（周围障碍少）、非跳跃平地、紧邻树干正交方向。
                const double score = static_cast<double>(obs_cnt) * 1.6 +
                                     dist * 1.15 +
                                     (grid.requires_jump(gx, gy) ? 8.0 : 0.0) +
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
                                   int max_targets) {
    TspPlanResult res{};
    if (targets.empty()) {
        return res;
    }

    const std::size_t n = targets.size();
    std::vector<Point> pts(n);
    for (std::size_t i = 0; i < n; ++i) {
        pts[i] = target_grid_point(grid, targets[i]);
    }

    // 1. 按低代价（cost <= 1.0，平地/桥，不跨河/跳崖）连通分量聚类，避免无谓频繁跨河。
    std::map<int, std::vector<std::size_t>> clusters_map;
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
                if (comp[cidx] >= 0 || grid.cell_cost(x, y) > 1.0 + 1e-6) {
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
                        if (!grid.in_bounds(nx, ny)) continue;
                        const auto nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) +
                                          static_cast<std::size_t>(nx);
                        if (comp[nidx] >= 0 || grid.cell_cost(nx, ny) > 1.0 + 1e-6) continue;
                        if (kDx[d] != 0 && kDy[d] != 0) {
                            if (grid.cell_cost(p.x + kDx[d], p.y) > 1.0 + 1e-6 ||
                                grid.cell_cost(p.x, p.y + kDy[d]) > 1.0 + 1e-6) {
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
        for (std::size_t i = 0; i < n; ++i) {
            const auto cidx = static_cast<std::size_t>(pts[i].y) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(pts[i].x);
            const int cid = (grid.in_bounds(pts[i].x, pts[i].y) && comp[cidx] >= 0) ? comp[cidx] : -1;
            clusters_map[cid].push_back(i);
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            clusters_map[0].push_back(i);
        }
    }

    std::vector<std::vector<std::size_t>> clusters;
    clusters.reserve(clusters_map.size());
    for (auto& [cid, members] : clusters_map) {
        (void)cid;
        clusters.push_back(std::move(members));
    }
    res.cluster_count = static_cast<int>(clusters.size());

    auto pair_cost = [&](Point a, Point b, bool allow_astar) -> double {
        const double eu = std::hypot(static_cast<double>(a.x - b.x), static_cast<double>(a.y - b.y));
        if (!allow_astar || grid.empty()) {
            return eu;
        }
        const auto r = plan_path_astar(grid, a, b, true);
        return r.found ? r.total_cost : (1e5 + eu);
    };

    const bool use_astar_global = !grid.empty() && n <= 40u;
    Point cur_pt = grid.empty()
                       ? Point{static_cast<int>(std::lround(start_xy.x)),
                               static_cast<int>(std::lround(start_xy.y))}
                       : Point{std::clamp(static_cast<int>(std::floor(start_xy.x)), 0, grid.width() - 1),
                               std::clamp(static_cast<int>(std::floor(start_xy.y)), 0, grid.height() - 1)};

    std::vector<bool> cluster_done(clusters.size(), false);
    double total_cost = 0.0;

    for (std::size_t step = 0; step < clusters.size(); ++step) {
        // 选距当前位置最近的未访问聚类。
        std::size_t best_c = 0;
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

} // namespace petit::nav
