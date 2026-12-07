#include "petit/nav/nav_session.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <queue>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "petit/virtual_joystick.hpp"
#include "petit/water_vision.hpp"
#include "../task_internal.hpp"

namespace petit::nav {

namespace {

constexpr double kArrivalRadiusTiles = 0.85;
constexpr double kFallbackDegPerCamPx = 0.25;
constexpr double kCoastArrivedOceanRatio = 0.14;
constexpr double kHorizonOceanRatioThresh = 0.08;
constexpr int kDx4[4] = {1, -1, 0, 0};
constexpr int kDy4[4] = {0, 0, 1, -1};
constexpr int kDx8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
constexpr int kDy8[8] = {0, 0, 1, -1, 1, -1, 1, -1};

bool ieq_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        const auto la = (ca >= 'A' && ca <= 'Z') ? (ca - 'A' + 'a') : ca;
        const auto lb = (cb >= 'A' && cb <= 'Z') ? (cb - 'A' + 'a') : cb;
        if (la != lb) return false;
    }
    return true;
}

// 4-连通边界泛洪提取与栅格外缘连通的外海 WaterDeep 掩膜（严格剥离内陆小水潭与淡水湖）。
std::vector<std::uint8_t> compute_outer_ocean_mask(const WeightedTraversableGrid& grid, bool* out_any = nullptr) {
    const int w = grid.width();
    const int h = grid.height();
    std::vector<std::uint8_t> outer(static_cast<std::size_t>(std::max(0, w * h)), 0);
    if (w <= 0 || h <= 0) {
        if (out_any) *out_any = false;
        return outer;
    }

    std::queue<Point> q;
    auto push_if_water = [&](int gx, int gy) {
        const auto idx = static_cast<std::size_t>(gy * w + gx);
        if (outer[idx] == 0 && grid.cell_kind(gx, gy) == GridCellKind::WaterDeep) {
            outer[idx] = 1;
            q.push({gx, gy});
        }
    };
    for (int gx = 0; gx < w; ++gx) {
        push_if_water(gx, 0);
        push_if_water(gx, h - 1);
    }
    for (int gy = 0; gy < h; ++gy) {
        push_if_water(0, gy);
        push_if_water(w - 1, gy);
    }

    bool any = !q.empty();
    while (!q.empty()) {
        const Point p = q.front();
        q.pop();
        for (int d = 0; d < 4; ++d) {
            const int nx = p.x + kDx4[d];
            const int ny = p.y + kDy4[d];
            if (nx >= 0 && ny >= 0 && nx < w && ny < h) {
                push_if_water(nx, ny);
            }
        }
    }
    if (out_any) *out_any = any;
    return outer;
}

bool has_neighbor_kind8(const WeightedTraversableGrid& grid, int gx, int gy, GridCellKind kind) {
    for (int d = 0; d < 8; ++d) {
        const int nx = gx + kDx8[d];
        const int ny = gy + kDy8[d];
        if (grid.in_bounds(nx, ny) && grid.cell_kind(nx, ny) == kind) return true;
    }
    return false;
}

std::pair<bool, bool> check_adj_outer_ocean(const WeightedTraversableGrid& grid,
                                            const std::vector<std::uint8_t>& outer,
                                            int gx,
                                            int gy) {
    const int w = grid.width();
    bool adj8 = false;
    for (int d = 0; d < 8; ++d) {
        const int nx = gx + kDx8[d];
        const int ny = gy + kDy8[d];
        if (grid.in_bounds(nx, ny) && outer[static_cast<std::size_t>(ny * w + nx)] != 0) {
            if (d < 4) return {true, true};
            adj8 = true;
        }
    }
    return {adj8, false};
}

int count_unwalkable_neighbors8(const WeightedTraversableGrid& grid, int gx, int gy) {
    int count = 0;
    for (int d = 0; d < 8; ++d) {
        if (!grid.is_walkable(gx + kDx8[d], gy + kDy8[d])) ++count;
    }
    return count;
}

std::vector<TileCoord> subsample_chain_with_stride(const std::vector<TileCoord>& ordered,
                                                   int stride_tiles,
                                                   int max_points) {
    if (ordered.empty() || max_points <= 0) return {};
    const double min_sep = static_cast<double>(std::max(1, stride_tiles));
    std::vector<TileCoord> filtered;
    filtered.reserve(ordered.size());
    for (const auto& t : ordered) {
        if (filtered.empty() ||
            std::hypot(t.center_x() - filtered.back().center_x(),
                       t.center_y() - filtered.back().center_y()) >= min_sep) {
            filtered.push_back(t);
        }
    }
    if (filtered.empty()) filtered.push_back(ordered.front());

    const auto limit = static_cast<std::size_t>(max_points);
    if (filtered.size() <= limit) return filtered;
    if (limit == 1u) return {filtered.front()};
    std::vector<TileCoord> out;
    out.reserve(limit);
    const double step = static_cast<double>(filtered.size() - 1u) / static_cast<double>(limit - 1u);
    for (std::size_t i = 0; i < limit; ++i) {
        out.push_back(filtered[std::min(static_cast<std::size_t>(std::lround(step * static_cast<double>(i))),
                                        filtered.size() - 1u)]);
    }
    return out;
}

class LocalMapCloseGuard {
public:
    explicit LocalMapCloseGuard(TaskContext& ctx) noexcept : ctx_(&ctx) {}
    ~LocalMapCloseGuard() noexcept { close(); }
    LocalMapCloseGuard(const LocalMapCloseGuard&) = delete;
    LocalMapCloseGuard& operator=(const LocalMapCloseGuard&) = delete;

    void close() noexcept {
        if (ctx_ != nullptr) {
            (void)close_mobile_map(*ctx_);
            ctx_ = nullptr;
        }
    }

private:
    TaskContext* ctx_ = nullptr;
};

// 平滑水平转镜 delta_deg（正值顺时针右转），同步更新 NavSession（若已激活）。
void turn_camera_smooth(TaskContext& ctx,
                        VirtualJoystick& joy,
                        NavSession* nav,
                        double delta_deg,
                        double deg_per_cam_px) {
    const double dpp = std::clamp((std::abs(deg_per_cam_px) > 1e-6) ? deg_per_cam_px : kFallbackDegPerCamPx,
                                  0.08, 0.45);
    double rem = normalize_angle_deg(delta_deg);
    for (int i = 0; i < 6 && std::abs(rem) >= 4.0 && !ctx.should_stop(); ++i) {
        const double step_px = std::clamp(rem / dpp, -120.0, 120.0);
        if (std::abs(step_px) < 4.0) break;
        (void)joy.drag_camera(step_px, 0.0, 4, 0.015, false);
        const double applied = step_px * dpp;
        if (nav != nullptr && nav->active()) {
            (void)nav->record_yaw_delta(static_cast<float>(applied));
        }
        rem -= applied;
        sleep_interruptible(ctx, 0.04);
    }
}

// 朝当前镜头正前方守卫直走最多 max_s 秒，实时检测见海早停（ocean_ratio >= 0.14）与卡墙。
bool guarded_walk_to_ocean(TaskContext& ctx,
                           VirtualJoystick& joy,
                           NavSession* nav,
                           double max_s,
                           bool& out_stalled,
                           Image& io_last_frame) {
    out_stalled = false;
    VisualOdometry2D local_vo;
    StallDetector local_stall(4, 1.2, 0.15);
    double walked = 0.0;
    while (walked < max_s && !ctx.should_stop()) {
        const double seg = std::min(0.25, max_s - walked);
        const bool release_now = (walked + seg + 1e-4 >= max_s);
        (void)joy.step_move(-VirtualJoystick::kPi * 0.5, 1.0, seg, release_now);
        walked += seg;
        if (ctx.should_stop()) break;

        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) continue;

        if (nav != nullptr && nav->active()) {
            MotionCommand cmd{seg, true, false, 0.0, 1.0, 0.0};
            (void)nav->record_motion(io_last_frame, cap.value, cmd);
            if (nav->is_stalled()) {
                out_stalled = true;
                io_last_frame = std::move(cap.value);
                joy.release_move();
                return false;
            }
        } else if (!io_last_frame.empty()) {
            const auto obs = local_vo.estimate(io_last_frame.view(), cap.value.view());
            if (local_stall.update(true, obs)) {
                out_stalled = true;
                io_last_frame = std::move(cap.value);
                joy.release_move();
                return false;
            }
        }

        const auto oseg = segment_open_ocean(cap.value.view());
        io_last_frame = std::move(cap.value);
        if (oseg.ocean_ratio >= kCoastArrivedOceanRatio) {
            joy.release_move();
            return true;
        }
    }
    joy.release_move();
    return false;
}

} // namespace

NavTaskProfile nav_profile_from_tag(std::string_view task_tag) noexcept {
    if (ieq_ascii(task_tag, "woodcutting") || ieq_ascii(task_tag, "auto_woodcutting")) {
        return NavTaskProfile::Woodcutting;
    }
    if (ieq_ascii(task_tag, "coastal_fishing")) return NavTaskProfile::CoastalFishing;
    if (ieq_ascii(task_tag, "river_fishing")) return NavTaskProfile::RiverFishing;
    if (ieq_ascii(task_tag, "bazaar_fishing") || ieq_ascii(task_tag, "bazaar_bridge_fishing")) {
        return NavTaskProfile::BazaarFishing;
    }
    if (ieq_ascii(task_tag, "coastal_pickup")) return NavTaskProfile::CoastalPickup;
    if (ieq_ascii(task_tag, "bug_catch") || ieq_ascii(task_tag, "auto_bug_catch")) {
        return NavTaskProfile::BugCatch;
    }
    if (ieq_ascii(task_tag, "tongs") || ieq_ascii(task_tag, "tongs_catch") || ieq_ascii(task_tag, "auto_tongs")) {
        return NavTaskProfile::TongsCatch;
    }
    if (ieq_ascii(task_tag, "npc_chat")) return NavTaskProfile::NpcChat;
    if (ieq_ascii(task_tag, "navigate_to_coast") || ieq_ascii(task_tag, "coast")) {
        return NavTaskProfile::NavigateToCoast;
    }
    return NavTaskProfile::AutoNavigate;
}

std::optional<TileCoord> NavSession::find_nearest_shore_tile(float tx,
                                                             float ty,
                                                             std::string_view task_tag) const {
    if (!active_ || grid_.empty() || !std::isfinite(tx) || !std::isfinite(ty)) return std::nullopt;
    bool has_outer = false;
    const std::vector<std::uint8_t> outer = compute_outer_ocean_mask(grid_, &has_outer);

    auto search = [&](bool require_outer, bool avoid_cliff) -> std::optional<TileCoord> {
        std::optional<TileCoord> best;
        double best_d2 = std::numeric_limits<double>::infinity();
        bool best_pref = false;
        for (int gy = 0; gy < grid_.height(); ++gy) {
            for (int gx = 0; gx < grid_.width(); ++gx) {
                if (grid_.cell_kind(gx, gy) != GridCellKind::Walkable) continue;
                if (!is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag)) {
                    continue;
                }
                if (avoid_cliff && has_neighbor_kind8(grid_, gx, gy, GridCellKind::CliffHigh)) continue;

                bool adj8 = false, adj4 = false;
                if (require_outer) {
                    std::tie(adj8, adj4) = check_adj_outer_ocean(grid_, outer, gx, gy);
                } else {
                    for (int d = 0; d < 8; ++d) {
                        const int nx = gx + kDx8[d];
                        const int ny = gy + kDy8[d];
                        if (grid_.in_bounds(nx, ny) && grid_.cell_kind(nx, ny) == GridCellKind::WaterDeep) {
                            adj8 = true;
                            if (d < 4) {
                                adj4 = true;
                                break;
                            }
                        }
                    }
                }
                if (!adj8) continue;

                const double dx = static_cast<double>(gx) + 0.5 - static_cast<double>(tx);
                const double dy = static_cast<double>(gy) + 0.5 - static_cast<double>(ty);
                const double d2 = dx * dx + dy * dy;
                if (d2 + 1e-9 < best_d2 || (std::abs(d2 - best_d2) <= 1e-9 && adj4 && !best_pref)) {
                    best_d2 = d2;
                    best_pref = adj4;
                    best = TileCoord{gx, gy};
                }
            }
        }
        return best;
    };

    if (has_outer) {
        if (auto safe = search(true, true); safe.has_value()) return safe;
        if (auto any_outer = search(true, false); any_outer.has_value()) return any_outer;
    }
    if (auto safe_any = search(false, true); safe_any.has_value()) return safe_any;
    return search(false, false);
}

std::vector<TileCoord> NavSession::build_patrol_waypoints(std::string_view task_tag,
                                                          int stride_tiles,
                                                          int max_points) const {
    if (!active_ || grid_.empty() || max_points <= 0) return {};
    const int stride = std::max(1, stride_tiles);
    const std::string_view tag = effective_task_tag(task_tag);
    const NavTaskProfile prof = nav_profile_from_tag(tag);

    auto is_safe_flat = [&](int gx, int gy) {
        return grid_.cell_kind(gx, gy) == GridCellKind::Walkable &&
               is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, tag);
    };

    // 1. 海岸画像（海钓 / 赶海 / 赶海钳 / 返海）：优先沿与外海连通的平地海岸环带布点，避开内陆塘与陡崖。
    if (prof == NavTaskProfile::CoastalFishing || prof == NavTaskProfile::CoastalPickup ||
        prof == NavTaskProfile::TongsCatch || prof == NavTaskProfile::NavigateToCoast) {
        bool has_outer = false;
        const std::vector<std::uint8_t> outer = compute_outer_ocean_mask(grid_, &has_outer);
        if (has_outer) {
            std::vector<TileCoord> shore_tiles;
            std::vector<TileCoord> shore_with_cliff;
            for (int gy = 0; gy < grid_.height(); ++gy) {
                for (int gx = 0; gx < grid_.width(); ++gx) {
                    if (!is_safe_flat(gx, gy)) continue;
                    const auto [adj8, adj4] = check_adj_outer_ocean(grid_, outer, gx, gy);
                    (void)adj4;
                    if (!adj8) continue;
                    if (has_neighbor_kind8(grid_, gx, gy, GridCellKind::CliffHigh)) {
                        shore_with_cliff.push_back({gx, gy});
                    } else {
                        shore_tiles.push_back({gx, gy});
                    }
                }
            }
            auto& ring = shore_tiles.empty() ? shore_with_cliff : shore_tiles;
            if (!ring.empty()) {
                double cx = 0.0, cy = 0.0;
                for (const auto& t : ring) {
                    cx += t.center_x();
                    cy += t.center_y();
                }
                cx /= static_cast<double>(ring.size());
                cy /= static_cast<double>(ring.size());
                std::sort(ring.begin(), ring.end(), [&](const TileCoord& a, const TileCoord& b) {
                    const double aa = std::atan2(a.center_y() - cy, a.center_x() - cx);
                    const double ab = std::atan2(b.center_y() - cy, b.center_x() - cx);
                    return (std::abs(aa - ab) > 1e-6) ? (aa < ab)
                                                      : (std::hypot(a.center_x() - cx, a.center_y() - cy) <
                                                         std::hypot(b.center_x() - cx, b.center_y() - cy));
                });
                return subsample_chain_with_stride(ring, stride, max_points);
            }
        }
    }

    // 2. 河流画像（河钓）：沿 NarrowRiver 或内陆非外海 WaterDeep 河岸平地布点，优先木桥落点。
    if (prof == NavTaskProfile::RiverFishing) {
        const std::vector<std::uint8_t> outer = compute_outer_ocean_mask(grid_);
        const int w = grid_.width();
        std::vector<std::pair<TileCoord, bool>> river_banks;
        for (int gy = 0; gy < grid_.height(); ++gy) {
            for (int gx = 0; gx < grid_.width(); ++gx) {
                const GridCellKind k = grid_.cell_kind(gx, gy);
                if (k != GridCellKind::Walkable && k != GridCellKind::Bridge) continue;
                if (!is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, tag)) continue;
                if (has_neighbor_kind8(grid_, gx, gy, GridCellKind::CliffHigh)) continue;

                bool adj_river = false;
                bool near_bridge = (k == GridCellKind::Bridge);
                for (int d = 0; d < 8; ++d) {
                    const int nx = gx + kDx8[d];
                    const int ny = gy + kDy8[d];
                    if (!grid_.in_bounds(nx, ny)) continue;
                    const GridCellKind nk = grid_.cell_kind(nx, ny);
                    if (nk == GridCellKind::NarrowRiver ||
                        (nk == GridCellKind::WaterDeep && outer[static_cast<std::size_t>(ny * w + nx)] == 0)) {
                        adj_river = true;
                    }
                    if (nk == GridCellKind::Bridge) near_bridge = true;
                }
                if (adj_river) river_banks.push_back({{gx, gy}, near_bridge});
            }
        }
        if (!river_banks.empty()) {
            // 优先从木桥落点起链，贪心最近邻串起河岸环线。
            std::vector<std::uint8_t> used(river_banks.size(), 0);
            std::size_t start_i = 0;
            for (std::size_t i = 0; i < river_banks.size(); ++i) {
                if (river_banks[i].second) {
                    start_i = i;
                    break;
                }
            }
            std::vector<TileCoord> ordered;
            ordered.reserve(river_banks.size());
            std::size_t cur = start_i;
            used[cur] = 1;
            ordered.push_back(river_banks[cur].first);
            for (std::size_t step = 1; step < river_banks.size(); ++step) {
                std::size_t best_j = cur;
                double best_score = std::numeric_limits<double>::infinity();
                for (std::size_t j = 0; j < river_banks.size(); ++j) {
                    if (used[j] != 0) continue;
                    const double d = std::hypot(river_banks[j].first.center_x() - ordered.back().center_x(),
                                                river_banks[j].first.center_y() - ordered.back().center_y());
                    const double score = d - (river_banks[j].second ? 1.0 : 0.0);
                    if (score < best_score) {
                        best_score = score;
                        best_j = j;
                    }
                }
                if (best_j == cur) break;
                used[best_j] = 1;
                ordered.push_back(river_banks[best_j].first);
                cur = best_j;
            }
            return subsample_chain_with_stride(ordered, stride, max_points);
        }
    }

    // 3. 通用安全平地蛇形巡逻网（捕虫 / 砍树 / 街市 / NPC / 默认兜底）。
    int min_x = grid_.width(), min_y = grid_.height(), max_x = -1, max_y = -1;
    for (int gy = 0; gy < grid_.height(); ++gy) {
        for (int gx = 0; gx < grid_.width(); ++gx) {
            if (!is_safe_flat(gx, gy)) continue;
            min_x = std::min(min_x, gx);
            min_y = std::min(min_y, gy);
            max_x = std::max(max_x, gx);
            max_y = std::max(max_y, gy);
        }
    }
    if (max_x < min_x || max_y < min_y) return {};

    const int rows = (max_y - min_y) / stride + 1;
    const int cols = (max_x - min_x) / stride + 1;
    std::vector<TileCoord> cands;
    cands.reserve(static_cast<std::size_t>(rows * cols));
    std::set<std::pair<int, int>> seen;
    for (int br = 0; br < rows; ++br) {
        const int y0 = min_y + br * stride;
        const int y1 = std::min(max_y, y0 + stride - 1);
        const bool rev = (br % 2) != 0;
        for (int ci = 0; ci < cols; ++ci) {
            const int x0 = min_x + (rev ? (cols - 1 - ci) : ci) * stride;
            const int x1 = std::min(max_x, x0 + stride - 1);
            const double tx = 0.5 * static_cast<double>(x0 + x1);
            const double ty = 0.5 * static_cast<double>(y0 + y1);
            std::optional<TileCoord> pick;
            double best_score = std::numeric_limits<double>::infinity();
            for (int gy = y0; gy <= y1; ++gy) {
                for (int gx = x0; gx <= x1; ++gx) {
                    if (!is_safe_flat(gx, gy)) continue;
                    const double score = count_unwalkable_neighbors8(grid_, gx, gy) * 1.5 + std::hypot(gx - tx, gy - ty);
                    if (score + 1e-9 < best_score) {
                        best_score = score;
                        pick = TileCoord{gx, gy};
                    }
                }
            }
            if (pick.has_value() && seen.insert({pick->gx, pick->gy}).second) cands.push_back(*pick);
        }
    }

    const auto limit = static_cast<std::size_t>(max_points);
    if (cands.size() <= limit) return cands;
    if (limit == 1u) return {cands.front()};
    std::vector<TileCoord> out;
    out.reserve(limit);
    const double step = static_cast<double>(cands.size() - 1u) / static_cast<double>(limit - 1u);
    for (std::size_t i = 0; i < limit; ++i) {
        out.push_back(cands[std::min(static_cast<std::size_t>(std::lround(step * static_cast<double>(i))),
                                     cands.size() - 1u)]);
    }
    return out;
}

CoastNavResult NavSession::navigate_to_coast(TaskContext& ctx,
                                             VirtualJoystick& joy,
                                             double timeout_s,
                                             bool allow_uncached_map_fallback) {
    CoastNavResult res{};
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        res.ok = false;
        res.message = "navigate_to_coast 缺少核心上下文";
        return res;
    }

    const double t0 = ctx.clock->now_s();
    const double deadline = t0 + std::clamp(timeout_s, 3.0, 300.0);
    Image last_frame;

    auto finish = [&](bool ok, bool arrived, std::string msg) -> CoastNavResult {
        joy.release_all();
        res.ok = ok;
        res.arrived = arrived;
        res.elapsed_s = std::max(0.0, ctx.clock->now_s() - t0);
        res.message = std::move(msg);
        return res;
    };

    // Tier 1：实拍帧直判（已见大片开阔海直接到位；远海地平线 >= 0.08 守卫直走 <= 2.2s）。
    if (auto cap = ctx.frames->capture(); cap.ok() && !cap.value.empty()) {
        const auto oseg = segment_open_ocean(cap.value.view());
        last_frame = std::move(cap.value);
        if (oseg.ocean_ratio >= kCoastArrivedOceanRatio) {
            return finish(true, true, "当前画面已在海边");
        }
        if (ahead_horizon_ocean_ratio(oseg.mask_small.view()) >= kHorizonOceanRatioThresh) {
            bool stalled = false;
            const double walk_lim = std::min(2.2, std::max(0.25, deadline - ctx.clock->now_s()));
            if (guarded_walk_to_ocean(ctx, joy, active_ ? this : nullptr, walk_lim, stalled, last_frame)) {
                return finish(true, true, "沿远海地平线直走已到达海边");
            }
            if (ctx.should_stop()) return finish(false, false, "任务已停止");
        }
    }

    // Tier 2：缓存岛图快路径（外海 flood-fill -> 最近可达平地岸格 -> A* + VO + 纠偏 + 2×跳败封边，见海即早停）。
    if (active_ && !grid_.empty() && !ctx.should_stop() && ctx.clock->now_s() < deadline) {
        res.used_cached_map = true;
        int stall_streak = 0;
        while (!ctx.should_stop() && ctx.clock->now_s() < deadline) {
            (void)poll_overrides();
            const Pose2D p = pose_.pose();
            auto goal = find_nearest_shore_tile(static_cast<float>(p.x), static_cast<float>(p.y), task_tag_);
            if (!goal.has_value()) break;

            const auto path = plan_path_to(*goal, /*allow_cliff_jump=*/true);
            if (path.empty()) {
                publish_state("unreachable", *goal, {}, true, {}, "unreachable");
                break;
            }

            Image cur_frame;
            const bool reached = step_along_path(ctx, joy, last_frame, cur_frame, path, /*max_steps=*/3, "to_coast");
            if (!cur_frame.empty()) {
                last_frame = std::move(cur_frame);
                const auto oseg = segment_open_ocean(last_frame.view());
                if (oseg.ocean_ratio >= kCoastArrivedOceanRatio) {
                    return finish(true, true, "经由缓存岛图 A* 导航已见海到位");
                }
                if (ahead_horizon_ocean_ratio(oseg.mask_small.view()) >= kHorizonOceanRatioThresh &&
                    std::hypot(goal->center_x() - pose_.pose().x, goal->center_y() - pose_.pose().y) <= 3.0) {
                    bool st_h = false;
                    if (guarded_walk_to_ocean(ctx, joy, this,
                                              std::min(2.2, std::max(0.25, deadline - ctx.clock->now_s())),
                                              st_h, last_frame)) {
                        return finish(true, true, "经由缓存岛图接近并直走入海边视野");
                    }
                }
            }
            if (ctx.should_stop()) return finish(false, false, "任务已停止");

            if (reached) {
                // 已抵达目标海边瓦片：若当前朝向背海，转向邻接外海格方向后确认到位。
                for (int d = 0; d < 8; ++d) {
                    const int nx = goal->gx + kDx8[d];
                    const int ny = goal->gy + kDy8[d];
                    if (grid_.in_bounds(nx, ny) && grid_.cell_kind(nx, ny) == GridCellKind::WaterDeep) {
                        const double sea_yaw = normalize_angle_deg(std::atan2(static_cast<double>(kDx8[d]),
                                                                              -static_cast<double>(kDy8[d])) * kRadToDeg);
                        const double diff = angle_diff_deg(sea_yaw, pose_.pose().yaw_deg);
                        if (std::abs(diff) > 25.0) {
                            turn_camera_smooth(ctx, joy, this, diff, calib_.deg_per_camera_px);
                        }
                        break;
                    }
                }
                return finish(true, true, "已通过缓存岛图抵达最近外海岸边格");
            }

            if (stall_.is_stalled()) {
                ++stall_streak;
                (void)maybe_reprobe(ctx, true, false);
                if (stall_streak >= 3) break;
            } else {
                stall_streak = 0;
                (void)maybe_reprobe(ctx, false, false);
            }
        }
    }

    // Tier 3：无缓存 M 图 360° 外海方位兜底（RAII 关图守卫 -> 全画幅玩家定位 -> 外海方位角 -> 分段守卫行进+侧绕脱困）。
    if (allow_uncached_map_fallback && !ctx.should_stop() && ctx.clock->now_s() < deadline) {
        res.used_uncached_map_fallback = true;
        double est_yaw = active_ ? pose_.pose().yaw_deg : 0.0;
        const double deg_per_px = (active_ && std::abs(calib_.deg_per_camera_px) > 1e-6)
                                      ? calib_.deg_per_camera_px
                                      : kFallbackDegPerCamPx;
        int flank_sign = 1;

        for (int leg = 0; leg < 4 && !ctx.should_stop() && ctx.clock->now_s() < deadline; ++leg) {
            std::optional<double> coast_bearing;
            bool opened = open_mobile_map(ctx);
            if (!opened) {
                return finish(false, false, "无缓存返海兜底：打开大地图失败");
            }
            {
                LocalMapCloseGuard close_guard(ctx);
                if (!ensure_min_map_zoom(ctx, options_.assume_min_zoom, options_.manual_zoom_grace_s, 5)) {
                    return finish(false, false, "无缓存返海兜底：地图缩放中止");
                }
                const auto name_cb = make_name_ocr_cb(ctx);
                const auto full_cb = make_full_ocr_cb(ctx);
                const int fw = ctx.mapper->frame_width();
                const int fh = ctx.mapper->frame_height();

                Image map_frame;
                AdaptivePlayerLocateResult loc{};
                if (auto cap = ctx.frames->capture(); cap.ok() && !cap.value.empty()) {
                    map_frame = std::move(cap.value);
                    loc = locate_player_adaptive(map_frame.view(), name_cb, full_cb,
                                                 calib_.self_player_name, {}, calib_.arrow_foot_offset_px);
                    // 离屏小箭头顺向最多追 3 步找回玩家视口。
                    for (int af = 0; af < 3 && !loc.found && loc.offscreen && !loc.offscreen_hits.empty() && !ctx.should_stop(); ++af) {
                        const MapSwipeCmd sw = compute_offscreen_follow_swipe(loc.offscreen_hits.front().dir_xy, fw, fh);
                        (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
                        sleep_interruptible(ctx, 0.25);
                        if (auto nc = ctx.frames->capture(); nc.ok() && !nc.value.empty()) {
                            map_frame = std::move(nc.value);
                            loc = locate_player_adaptive(map_frame.view(), name_cb, full_cb,
                                                         calib_.self_player_name, {}, calib_.arrow_foot_offset_px);
                        }
                    }
                }
                if (!map_frame.empty()) {
                    const Vec2d player_px = loc.found ? loc.player.foot_px
                                                      : Vec2d{map_frame.width() * 0.5, map_frame.height() * 0.5};
                    if (loc.found && loc.player.yaw_known) est_yaw = loc.player.yaw_deg;
                    coast_bearing = find_nearest_map_coast_bearing(map_frame.view(), player_px);
                }
            } // RAII 关闭大地图（(1212, 46)，严禁 keyevent 4）

            if (ctx.should_stop()) return finish(false, false, "任务已停止");
            if (!coast_bearing.has_value()) {
                return finish(true, false, "M 图当前视口未检测到外海环岸（可能位于大岛腹地）");
            }

            const double turn_deg = angle_diff_deg(*coast_bearing, est_yaw);
            if (std::abs(turn_deg) >= 8.0) {
                turn_camera_smooth(ctx, joy, active_ ? this : nullptr, turn_deg, deg_per_px);
                est_yaw = *coast_bearing;
            }
            if (ctx.should_stop()) return finish(false, false, "任务已停止");

            // 多段守卫直行（<= 3.8s/段），见海立即停步，卡死则侧绕脱困。
            bool stalled = false;
            const double walk_s = std::min(3.8, std::max(0.30, deadline - ctx.clock->now_s()));
            if (guarded_walk_to_ocean(ctx, joy, active_ ? this : nullptr, walk_s, stalled, last_frame)) {
                return finish(true, true, "经由 M 图 360° 外海方位兜底成功抵达海边");
            }
            if (ctx.should_stop()) return finish(false, false, "任务已停止");

            if (stalled && ctx.clock->now_s() < deadline) {
                (void)joy.step_move(VirtualJoystick::kPi * 0.5, 0.9, 0.35, true);
                const double flank_deg = 55.0 * static_cast<double>(flank_sign);
                flank_sign = -flank_sign;
                turn_camera_smooth(ctx, joy, active_ ? this : nullptr, flank_deg, deg_per_px);
                est_yaw = normalize_angle_deg(est_yaw + flank_deg);
                bool st2 = false;
                if (guarded_walk_to_ocean(ctx, joy, active_ ? this : nullptr,
                                          std::min(0.85, std::max(0.20, deadline - ctx.clock->now_s())),
                                          st2, last_frame)) {
                    return finish(true, true, "侧绕脱困后成功抵达海边");
                }
            }
        }
    }

    return finish(true, false, "返海寻路超时或未见海边");
}

CoastNavResult navigate_to_coast_unified(TaskContext& ctx,
                                         const NavSessionOptions& opt,
                                         double timeout_s,
                                         bool allow_uncached_map_fallback) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        CoastNavResult r{};
        r.ok = false;
        r.message = "navigate_to_coast_unified 缺少核心上下文";
        return r;
    }
    NavSession nav;
    (void)nav.try_attach(ctx, "navigate_to_coast", opt);
    NavIdleGuard idle_guard{&nav};
    VirtualJoystick joy(*ctx.touch, *ctx.mapper, *ctx.clock);
    return nav.navigate_to_coast(ctx, joy, timeout_s, allow_uncached_map_fallback);
}

double stick_angle_to_rel_deg(double stick_angle_rad) noexcept {
    return normalize_angle_deg((stick_angle_rad + VirtualJoystick::kPi * 0.5) * kRadToDeg);
}

void record_cam_drag_yaw(NavSession& nav, double dx_720) {
    if (!nav.active() || dx_720 == 0.0 || !std::isfinite(dx_720)) return;
    const double raw = nav.calibration().deg_per_camera_px;
    const double deg_per_px = (std::abs(raw) > 1e-6) ? raw : kFallbackDegPerCamPx;
    (void)nav.record_yaw_delta(static_cast<float>(dx_720 * deg_per_px));
}

void record_kinematic_step(NavSession& nav, double stick_angle_rad, double mag, double dur_s) {
    if (!nav.active() || dur_s <= 0.0) return;
    const Image empty;
    MotionCommand cmd{};
    cmd.dt_s = dur_s;
    cmd.moving = true;
    cmd.move_rel_deg = stick_angle_to_rel_deg(stick_angle_rad);
    cmd.move_magnitude = mag;
    (void)nav.record_motion(empty, empty, cmd);
}

// 地图缓存岸边/区域回归：先按策略限频闭环纠偏，再寻路至最近允许岸边格（无岸边格则退回最近允许格）。
bool try_nav_shore_recovery(TaskContext& ctx, VirtualJoystick& stick, NavSession& nav,
                            const Image& cur_frame, Image& out_frame,
                            std::string_view task_tag, bool stalled, bool target_missing,
                            bool out_of_zone_only, int& io_stall_attempts, bool& out_arrived) {
    out_arrived = false;
    if (!nav.active() || ctx.should_stop()) return false;
    stick.release_move();
    (void)nav.maybe_reprobe(ctx, stalled, target_missing);
    if (ctx.should_stop()) return true;

    const Pose2D pose = nav.pose();
    const bool still_out_of_zone =
        nav.has_zone_constraints(task_tag) &&
        !nav.is_point_allowed(static_cast<float>(pose.x), static_cast<float>(pose.y), task_tag);
    if (out_of_zone_only && !still_out_of_zone) {
        io_stall_attempts = 0;
        return false;
    }
    if (io_stall_attempts >= 3) return false;

    auto goal = nav.find_nearest_shore_tile(static_cast<float>(pose.x), static_cast<float>(pose.y), task_tag);
    if (!goal.has_value()) {
        goal = nav.find_nearest_allowed_tile(static_cast<float>(pose.x), static_cast<float>(pose.y), task_tag);
    }
    if (!goal.has_value()) return false;

    const double before_dist = std::hypot(goal->center_x() - pose.x, goal->center_y() - pose.y);
    if (before_dist <= kArrivalRadiusTiles) {
        if (!still_out_of_zone) return false;
        const double desired_yaw =
            normalize_angle_deg(std::atan2(goal->center_x() - pose.x, -(goal->center_y() - pose.y)) * kRadToDeg);
        const double move_rel = angle_diff_deg(desired_yaw, pose.yaw_deg);
        const double stick_ang = (-VirtualJoystick::kPi * 0.5) + move_rel * kDegToRad;
        const double step_dt = std::clamp(before_dist / std::max(0.5, nav.calibration().v_walk), 0.10, 0.25);
        nav.publish_state("return_shore", *goal, {*goal}, false);
        (void)stick.step_move(stick_ang, 1.0, step_dt, true);
        record_kinematic_step(nav, stick_ang, 1.0, step_dt);
        out_frame = {};
        const Pose2D after_p = nav.pose();
        out_arrived = nav.is_point_allowed(static_cast<float>(after_p.x), static_cast<float>(after_p.y), task_tag);
        if (out_arrived ||
            (before_dist - std::hypot(goal->center_x() - after_p.x, goal->center_y() - after_p.y)) >= 0.15) {
            io_stall_attempts = 0;
        } else {
            ++io_stall_attempts;
        }
        return true;
    }

    const auto path = nav.plan_path_to(*goal);
    if (path.empty()) return false;
    if (&cur_frame != &out_frame) out_frame = {};
    out_arrived = nav.step_along_path(ctx, stick, cur_frame, out_frame, path, /*max_steps=*/4, "return_shore");
    const Pose2D after_p = nav.pose();
    const double after_dist = std::hypot(goal->center_x() - after_p.x, goal->center_y() - after_p.y);
    if (out_arrived || (!nav.is_stalled() && (before_dist - after_dist) >= 0.20)) {
        io_stall_attempts = 0;
    } else {
        ++io_stall_attempts;
    }
    return true;
}

} // namespace petit::nav
