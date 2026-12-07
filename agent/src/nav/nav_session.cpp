#include "petit/nav/nav_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <set>
#include <utility>

#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/png_loader.hpp"
#include "petit/virtual_joystick.hpp"
#include "../task_internal.hpp"

namespace petit::nav {

namespace {

namespace fs = std::filesystem;

constexpr double kArrivalRadiusTiles = 0.85;
constexpr double kWaypointAdvanceRadiusTiles = 0.65;
constexpr double kUnanchoredSigmaXy = 2.5;
constexpr double kUnanchoredSigmaYawDeg = 25.0;
constexpr double kFallbackDegPerCamPx = 0.25;
constexpr int kDx8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
constexpr int kDy8[8] = {0, 0, 1, -1, 1, -1, 1, -1};
// RAII 地图浮层守卫：只要 open_mobile_map 成功，任何早退路径离开作用域前都必点右上角 X 关闭。
class MapOverlayGuard {
public:
    explicit MapOverlayGuard(TaskContext& ctx) noexcept : ctx_(&ctx) {}
    ~MapOverlayGuard() noexcept { close(); }
    MapOverlayGuard(const MapOverlayGuard&) = delete;
    MapOverlayGuard& operator=(const MapOverlayGuard&) = delete;

    void close() noexcept {
        if (ctx_ != nullptr) {
            (void)close_mobile_map(*ctx_);
            ctx_ = nullptr;
        }
    }

private:
    TaskContext* ctx_ = nullptr;
};

std::string format_opaque_island_key(std::string_view island_id) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::uint64_t h = hash_target_key_fnv1a(island_id);
    std::string out = "isle_0000000000000000";
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(5 + i)] = kHex[h & 0xFu];
        h >>= 4;
    }
    return out;
}

double monotonic_now_s() noexcept {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::pair<bool, bool> check_adj_kind(const WeightedTraversableGrid& grid, int gx, int gy, GridCellKind target) {
    bool adj8 = false;
    for (int d = 0; d < 8; ++d) {
        const int nx = gx + kDx8[d];
        const int ny = gy + kDy8[d];
        if (grid.in_bounds(nx, ny) && grid.cell_kind(nx, ny) == target) {
            if (d < 4) return {true, true};
            adj8 = true;
        }
    }
    return {adj8, false};
}

template <typename AcceptFn>
std::optional<TileCoord> scan_nearest_tile(const WeightedTraversableGrid& grid,
                                           double qx,
                                           double qy,
                                           AcceptFn&& accept_fn) {
    std::optional<TileCoord> best;
    double best_d2 = std::numeric_limits<double>::infinity();
    bool best_pref = false;
    for (int gy = 0; gy < grid.height(); ++gy) {
        for (int gx = 0; gx < grid.width(); ++gx) {
            bool pref = false;
            if (!accept_fn(gx, gy, pref)) continue;
            const double dx = static_cast<double>(gx) + 0.5 - qx;
            const double dy = static_cast<double>(gy) + 0.5 - qy;
            const double d2 = dx * dx + dy * dy;
            if (d2 + 1e-9 < best_d2 || (std::abs(d2 - best_d2) <= 1e-9 && pref && !best_pref)) {
                best_d2 = d2;
                best_pref = pref;
                best = TileCoord{gx, gy};
            }
        }
    }
    return best;
}

std::optional<Image> open_zoom_capture_map(TaskContext& ctx,
                                           const NavSessionOptions& opt,
                                           int& io_map_open_count,
                                           bool& out_opened) {
    out_opened = false;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) return std::nullopt;
    if (!open_mobile_map(ctx)) return std::nullopt;
    MapOverlayGuard close_guard(ctx);
    ++io_map_open_count;
    out_opened = true;
    if (!ensure_min_map_zoom(ctx, opt.assume_min_zoom, opt.manual_zoom_grace_s, 5) || ctx.should_stop()) {
        return std::nullopt;
    }
    auto cap = ctx.frames->capture();
    if (!cap.ok() || cap.value.empty()) return std::nullopt;
    return std::move(cap.value);
}

std::string derive_phase_from_status(std::string_view status) {
    if (status == "idle") return "idle";
    if (status == "ready") return "ready";
    if (status == "unreachable" || status == "all_unreachable") return "unreachable";
    return "running";
}

} // namespace

void NavSession::reset_state() { *this = NavSession{}; }

bool NavSession::try_attach(TaskContext& ctx, std::string_view task_tag, const NavSessionOptions& opt) {
    reset_state();
    if (!opt.use_cached_map) return false;
    const fs::path pi_root = resolve_pi_root(ctx, opt.pi_root);
    if (list_cached_island_ids(pi_root).empty()) return false;

    std::string selected_id;
    std::optional<PlayerArrowHit> init_arrow;
    Image init_map_frame;
    bool opened_initial_map = false;
    CalibrationData calib{};

    if (!opt.island_id.empty()) {
        if (!is_safe_island_id(opt.island_id)) return false;
        const auto dir_res = island_dir_path(pi_root, opt.island_id);
        std::error_code ec;
        if (!dir_res.ok() || !fs::exists(dir_res.value / "pano_meta.json", ec) ||
            !fs::exists(dir_res.value / "grid.bin", ec)) {
            return false;
        }
        selected_id = opt.island_id;
        if (auto cr = load_calibration(dir_res.value / "calibration.json"); cr.ok()) calib = std::move(cr.value);
        if (opt.allow_initial_map_open) {
            if (auto frame = open_zoom_capture_map(ctx, opt, map_open_count_, opened_initial_map); frame.has_value()) {
                const auto loc = locate_player_adaptive(frame->view(), make_name_ocr_cb(ctx), make_full_ocr_cb(ctx),
                                                        calib.self_player_name, {}, calib.arrow_foot_offset_px);
                if (loc.found) init_arrow = loc.player;
                init_map_frame = std::move(*frame);
            }
            if (ctx.should_stop()) return false;
        }
    } else {
        if (!opt.allow_initial_map_open) return false;
        auto map_frame = open_zoom_capture_map(ctx, opt, map_open_count_, opened_initial_map);
        if (!map_frame.has_value()) return false;
        const std::string planet_name = ocr_planet_name(ctx, map_frame->view(), "island");
        const std::string fp_id = make_island_id(planet_name, dhash64_to_hex(compute_dhash64(map_frame->view())));
        const auto matched = locate_cached_island(pi_root, {}, fp_id, map_frame->view(),
                                                  opt.match_ncc_thresh, planet_name);
        if (!matched.has_value()) return false;
        selected_id = matched->first;
        attach_ncc_ = matched->second;
        if (const auto d = island_dir_path(pi_root, selected_id); d.ok()) {
            if (auto cr = load_calibration(d.value / "calibration.json"); cr.ok()) calib = std::move(cr.value);
        }
        const auto loc = locate_player_adaptive(map_frame->view(), make_name_ocr_cb(ctx), make_full_ocr_cb(ctx),
                                                calib.self_player_name, planet_name, calib.arrow_foot_offset_px);
        if (loc.found) init_arrow = loc.player;
        init_map_frame = std::move(*map_frame);
    }
    if (init_arrow.has_value()) init_arrow->matched_name.clear();

    const auto dir_res = island_dir_path(pi_root, selected_id);
    if (!dir_res.ok()) return false;
    const fs::path island_dir = dir_res.value;
    auto meta_res = load_island_meta(island_dir / "pano_meta.json");
    auto grid_res = load_grid_bin(island_dir / "grid.bin");
    if (!meta_res.ok() || !grid_res.ok() || grid_res.value.empty()) return false;

    sanitize_calibration(calib);

    task_tag_ = std::string(task_tag);
    profile_ = nav_profile_from_tag(task_tag);
    island_id_ = selected_id;
    opaque_island_key_ = format_opaque_island_key(island_id_);
    island_dir_ = island_dir;
    options_ = opt;
    meta_ = std::move(meta_res.value);
    if (auto pano_res = load_png_file(island_dir / "pano_rect.png"); pano_res.ok() && !pano_res.value.empty()) {
        pano_bgr_ = std::move(pano_res.value);
    }
    base_grid_ = std::move(grid_res.value);
    if (auto objs_res = load_map_objects(island_dir / "objects.json"); objs_res.ok()) {
        objects_ = std::move(objs_res.value);
    }
    overrides_.island_id = selected_id;
    if (auto ov_res = load_user_overrides(island_dir / "user_overrides.json"); ov_res.ok()) {
        overrides_ = std::move(ov_res.value);
        override_rev_ = overrides_.revision;
    }
    grid_ = WeightedTraversableGrid(base_grid_);
    grid_.apply_cell_overrides(overrides_.cell_overrides);
    calib_ = std::move(calib);
    reprobe_policy_ = ReprobePolicy(opt.reprobe_every_n_events, static_cast<double>(opt.sigma_reprobe_thresh), 2);
    state_writer_.emplace(island_dir_ / "minimap_state.json", kDefaultMinimapMaxHz);
    clock_ = ctx.clock;
    run_start_s_ = current_time_s(ctx.clock);
    last_reprobe_s_ = opened_initial_map ? run_start_s_ : -1e18;

    if (init_arrow.has_value() && !init_map_frame.empty()) {
        init_arrow = project_map_hit_to_pano_px(init_map_frame.view(), *init_arrow, pano_bgr_.view(), meta_);
    }
    if (init_arrow.has_value()) {
        const Vec2d p = meta_.px_to_tile(init_arrow->foot_px.x, init_arrow->foot_px.y);
        pose_.reset(p.x, p.y, init_arrow->yaw_deg, 0.15,
                    init_arrow->yaw_known ? 3.0 : 35.0, init_arrow->yaw_known);
    } else if (const auto c = find_center_walkable_tile(); c.has_value()) {
        pose_.reset(c->center_x(), c->center_y(), 0.0, kUnanchoredSigmaXy, kUnanchoredSigmaYawDeg, false);
    } else {
        pose_.reset(grid_.width() * 0.5, grid_.height() * 0.5, 0.0, kUnanchoredSigmaXy, kUnanchoredSigmaYawDeg, false);
    }

    active_ = true;
    publish_state("running", std::nullopt, {}, true);
    return true;
}

int NavSession::minimap_write_count() const noexcept {
    return state_writer_.has_value() ? state_writer_->write_count() : 0;
}

bool NavSession::poll_overrides() {
    if (!active_ || !poll_overrides_if_updated(island_dir_, override_rev_, overrides_)) return false;
    if (auto reloaded = load_grid_bin(island_dir_ / "grid.bin"); reloaded.ok() && !reloaded.value.empty()) {
        base_grid_ = std::move(reloaded.value);
    }
    grid_ = WeightedTraversableGrid(base_grid_);
    grid_.apply_cell_overrides(overrides_.cell_overrides);
    return true;
}

Pose2D NavSession::record_motion(const Image& prev_frame, const Image& cur_frame, const MotionCommand& cmd) {
    if (!active_) return pose_.pose();
    VoObservation vo_obs{};
    const bool has_frames = !prev_frame.empty() && !cur_frame.empty();
    if (has_frames) vo_obs = vo_.estimate(prev_frame.view(), cur_frame.view());
    if (!cur_frame.empty()) ++frame_counter_;
    const VoObservation* vo_ptr = has_frames ? &vo_obs : nullptr;
    Pose2D updated{};
    if (cmd.camera_dx_px != 0.0 && std::abs(calib_.deg_per_camera_px) <= 1e-6) {
        CalibrationData eff = calib_;
        eff.deg_per_camera_px = kFallbackDegPerCamPx;
        updated = pose_.predict_and_fuse(cmd, vo_ptr, eff);
    } else {
        updated = pose_.predict_and_fuse(cmd, vo_ptr, calib_);
    }
    if (stall_.update(cmd.moving, vo_obs)) {
        pose_.mark_stalled();
    }
    (void)poll_overrides();
    publish_state(last_status_, last_goal_, last_path_, false);
    return updated;
}

Pose2D NavSession::record_yaw_delta(float delta_deg) {
    if (!active_ || !std::isfinite(delta_deg)) return pose_.pose();
    const bool zero_calib = (std::abs(calib_.deg_per_camera_px) <= 1e-6);
    const double deg_per_px = zero_calib ? kFallbackDegPerCamPx : calib_.deg_per_camera_px;
    MotionCommand cmd{};
    cmd.camera_dx_px = static_cast<double>(delta_deg) / deg_per_px;
    Pose2D updated{};
    if (zero_calib) {
        CalibrationData eff = calib_;
        eff.deg_per_camera_px = deg_per_px;
        updated = pose_.predict_and_fuse(cmd, nullptr, eff);
    } else {
        updated = pose_.predict_and_fuse(cmd, nullptr, calib_);
    }
    publish_state(last_status_, last_goal_, last_path_, false);
    return updated;
}

bool NavSession::maybe_reprobe(TaskContext& ctx, bool stalled, bool target_missing, bool force) {
    if (!active_ || ctx.should_stop()) return false;
    const double now_s = current_time_s(ctx.clock);
    if (!force && options_.min_reprobe_interval_s > 0.0 &&
        (now_s - last_reprobe_s_) + 1e-9 < options_.min_reprobe_interval_s) {
        return false;
    }
    const ReprobeSignals sig{pose_.pose().sigma_xy, events_since_reprobe_, consecutive_jump_fails_,
                             stalled || stall_.is_stalled(), target_missing};
    if (!force && !reprobe_policy_.should_reprobe(sig)) return false;

    bool opened = false;
    auto hit = reprobe_player_on_map(ctx, meta_, pose_.pose(), calib_,
                                     options_.assume_min_zoom, options_.manual_zoom_grace_s,
                                     &opened, pano_bgr_.view());
    if (!opened) return false;
    ++map_open_count_;
    ++reprobe_count_;
    last_reprobe_s_ = current_time_s(ctx.clock);

    bool anchored = false;
    if (hit.has_value()) {
        hit->matched_name.clear();
        const Vec2d real_t = meta_.px_to_tile(hit->foot_px.x, hit->foot_px.y);
        pose_.apply_map_anchor(real_t.x, real_t.y, hit->yaw_deg, 0.15,
                               hit->yaw_known ? 3.0 : 35.0, hit->yaw_known);
        events_since_reprobe_ = 0;
        consecutive_jump_fails_ = 0;
        stall_.reset();
        anchored = true;
    }

    const double fps = static_cast<double>(frame_counter_) / std::max(1e-3, last_reprobe_s_ - run_start_s_);
    const int done_n = (targets_done_override_ >= 0) ? targets_done_override_ : events_total_;
    // 严格隐私：METRIC 仅输出不透明哈希键，绝不泄露原始岛屿名/昵称/UID。
    emit_nav_metric(ctx, opaque_island_key_, override_rev_, targets_total_, done_n,
                    count_active_zones(task_tag_), pose_.pose().sigma_xy, reprobe_count_, fps);
    publish_state(last_status_, last_goal_, last_path_, false);
    return anchored;
}

void NavSession::notify_event_completed() {
    if (!active_) return;
    ++events_since_reprobe_;
    ++events_total_;
    pose_.mark_target_completed();
}

void NavSession::set_progress_counts(int targets_total,
                                     int targets_done,
                                     std::vector<std::string> tsp_order) {
    targets_total_ = std::max(0, targets_total);
    targets_done_override_ = std::max(0, targets_done);
    tsp_order_ = std::move(tsp_order);
}

bool NavSession::record_jump_fail_at_cell(int gx, int gy) {
    const int count = ++jump_cell_fails_[{gx, gy}];
    if (count >= WeightedTraversableGrid::kJumpFailBlacklistThreshold) {
        (void)grid_.block_jump_cell_edges(gx, gy);
        return true;
    }
    return false;
}

void NavSession::reset_jump_fail_at_cell(int gx, int gy) {
    jump_cell_fails_.erase({gx, gy});
}

void NavSession::publish_state(std::string_view status,
                               std::optional<TileCoord> goal,
                               const std::vector<TileCoord>& path,
                               bool force,
                               std::string_view custom_target_id,
                               std::string_view phase_override) {
    if (!active_ || !state_writer_.has_value()) return;
    if (status.data() != last_status_.data() || status.size() != last_status_.size()) {
        last_status_.assign(status.data(), status.size());
    }
    last_goal_ = goal;
    if (&path != &last_path_) last_path_ = path;

    MinimapStateSnapshot s{};
    s.island_id = island_id_;
    s.revision = override_rev_;
    s.pano_w = meta_.pano_w;
    s.pano_h = meta_.pano_h;
    s.pano_updated_at = meta_.updated_at;
    s.phase = phase_override.empty() ? derive_phase_from_status(last_status_) : std::string(phase_override);
    s.player_x = pose_.pose().x;
    s.player_y = pose_.pose().y;
    s.player_yaw_deg = pose_.pose().yaw_deg;
    s.sigma_xy = pose_.pose().sigma_xy;
    s.w_vo = pose_.pose().w_vo;
    if (!custom_target_id.empty()) {
        s.target_id.assign(custom_target_id.data(), custom_target_id.size());
    } else if (goal.has_value()) {
        s.target_id = "tile_" + std::to_string(goal->gx) + "_" + std::to_string(goal->gy);
    }
    s.active_path.reserve(path.size());
    for (const auto& t : path) s.active_path.push_back({t.center_x(), t.center_y()});
    s.tsp_order = tsp_order_;
    s.targets_total = targets_total_;
    s.targets_done = (targets_done_override_ >= 0) ? targets_done_override_ : events_total_;
    s.status = last_status_;
    s.updated_at_ms = current_epoch_ms();
    (void)state_writer_->publish(s, current_time_s(clock_), force);
}

bool NavSession::is_point_allowed(float tx, float ty, std::string_view task_tag) const {
    if (!active_ || grid_.empty() || !std::isfinite(tx) || !std::isfinite(ty)) return false;
    const double dx = static_cast<double>(tx);
    const double dy = static_cast<double>(ty);
    const int gx = static_cast<int>(std::floor(dx));
    const int gy = static_cast<int>(std::floor(dy));
    if (!grid_.in_bounds(gx, gy) || !grid_.is_walkable(gx, gy)) return false;

    const std::string_view tag = effective_task_tag(task_tag);
    if (overrides_.zone_mode != "ignore") {
        bool has_inc = false;
        bool in_inc = false;
        for (const auto& z : overrides_.include_zones) {
            if (!z.matches_task(tag)) continue;
            has_inc = true;
            if (z.contains(dx, dy)) {
                in_inc = true;
                break;
            }
        }
        if (has_inc && !in_inc) return false;
    }
    for (const auto& z : overrides_.exclude_zones) {
        if (z.matches_task(tag) && z.contains(dx, dy)) return false;
    }
    return true;
}

bool NavSession::has_zone_constraints(std::string_view task_tag) const {
    return active_ && count_active_zones(effective_task_tag(task_tag)) > 0;
}

std::optional<TileCoord> NavSession::find_nearest_allowed_tile(float tx, float ty, std::string_view task_tag) const {
    if (!active_ || grid_.empty() || !std::isfinite(tx) || !std::isfinite(ty)) return std::nullopt;
    return scan_nearest_tile(grid_, tx, ty, [&](int gx, int gy, bool& pref) {
        if (!is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag)) return false;
        pref = !grid_.requires_jump(gx, gy);
        return true;
    });
}

std::optional<TileCoord> NavSession::find_nearest_building_approach_tile(TileCoord near) const {
    if (!active_ || grid_.empty()) return std::nullopt;
    const double qx = near.center_x();
    const double qy = near.center_y();
    std::optional<TileCoord> best;
    double best_d2 = std::numeric_limits<double>::infinity();
    auto consider = [&](int gx, int gy) {
        if (!grid_.in_bounds(gx, gy) ||
            !is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag_)) {
            return;
        }
        const double dx = static_cast<double>(gx) + 0.5 - qx;
        const double dy = static_cast<double>(gy) + 0.5 - qy;
        const double d2 = dx * dx + dy * dy;
        if (d2 + 1e-9 < best_d2) {
            best_d2 = d2;
            best = TileCoord{gx, gy};
        }
    };

    for (const auto& obj : objects_) {
        if (obj.removed || (obj.species != "building" && obj.species != "landmark")) continue;
        if (obj.approach_x != 0.0 || obj.approach_y != 0.0) {
            consider(static_cast<int>(std::floor(obj.approach_x)), static_cast<int>(std::floor(obj.approach_y)));
        }
        if (const auto spot = select_approach_xy(grid_, obj, 3); spot.has_value()) consider(spot->gx, spot->gy);
    }
    if (best.has_value()) return best;

    return scan_nearest_tile(grid_, qx, qy, [&](int gx, int gy, bool& pref) {
        if (!grid_.is_walkable(gx, gy)) return false;
        const auto [adj8, adj4] = check_adj_kind(grid_, gx, gy, GridCellKind::Building);
        if (!adj8 || !is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag_)) {
            return false;
        }
        pref = adj4;
        return true;
    });
}

std::vector<TileCoord> NavSession::plan_path_to(TileCoord goal, bool allow_cliff_jump) const {
    if (!active_ || grid_.empty() || !grid_.in_bounds(goal.gx, goal.gy) || !grid_.is_walkable(goal.gx, goal.gy)) {
        return {};
    }
    if (!allow_cliff_jump && grid_.requires_jump(goal.gx, goal.gy)) return {};

    const Point start{
        std::clamp(static_cast<int>(std::floor(pose_.pose().x)), 0, grid_.width() - 1),
        std::clamp(static_cast<int>(std::floor(pose_.pose().y)), 0, grid_.height() - 1),
    };
    AStarResult res{};
    if (has_zone_constraints(task_tag_) &&
        is_point_allowed(static_cast<float>(goal.center_x()), static_cast<float>(goal.center_y()), task_tag_)) {
        res = plan_path_astar(build_planning_grid(allow_cliff_jump, true), start, goal.to_point(), true);
    }
    if (!res.found) {
        res = allow_cliff_jump
                  ? plan_path_astar(grid_, start, goal.to_point(), true)
                  : plan_path_astar(build_planning_grid(false, false), start, goal.to_point(), true);
    }
    if (!res.found) return {};

    std::vector<TileCoord> out;
    out.reserve(res.waypoints.size());
    for (const auto& wp : res.waypoints) out.push_back(TileCoord{wp.gx, wp.gy});
    return out;
}

bool NavSession::step_along_path(TaskContext& ctx,
                                 VirtualJoystick& joy,
                                 const Image& prev_frame,
                                 Image& out_cur_frame,
                                 const std::vector<TileCoord>& path,
                                 int max_steps,
                                 std::string_view status) {
    if (!active_ || path.empty() || max_steps <= 0 || !ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        return false;
    }

    const TileCoord goal = path.back();
    std::size_t wp_idx = 0;
    double best_d2 = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < path.size(); ++i) {
        const double dx = path[i].center_x() - pose_.pose().x;
        const double dy = path[i].center_y() - pose_.pose().y;
        if (dx * dx + dy * dy < best_d2) {
            best_d2 = dx * dx + dy * dy;
            wp_idx = i;
        }
    }
    if (wp_idx + 1u < path.size()) ++wp_idx;
    publish_state(status, goal, path, false);

    Image prev_buf;
    const Image empty_img;
    const bool aliased = (&prev_frame == &out_cur_frame);

    for (int step = 0; step < max_steps && !ctx.should_stop(); ++step) {
        const Pose2D p = pose_.pose();
        if (std::hypot(goal.center_x() - p.x, goal.center_y() - p.y) <= kArrivalRadiusTiles) {
            joy.release_move();
            publish_state(status, goal, path, false);
            return true;
        }
        while (wp_idx + 1u < path.size() &&
               std::hypot(path[wp_idx].center_x() - p.x, path[wp_idx].center_y() - p.y) <= kWaypointAdvanceRadiusTiles) {
            ++wp_idx;
        }

        const TileCoord next_wp = path[wp_idx];
        const Point start_g{std::clamp(static_cast<int>(std::floor(p.x)), 0, std::max(0, grid_.width() - 1)),
                            std::clamp(static_cast<int>(std::floor(p.y)), 0, std::max(0, grid_.height() - 1))};
        const double desired_yaw =
            normalize_angle_deg(std::atan2(next_wp.center_x() - p.x, -(next_wp.center_y() - p.y)) * kRadToDeg);
        const double yaw_err = angle_diff_deg(desired_yaw, p.yaw_deg);
        const bool turn_cam = std::abs(yaw_err) > 18.0;
        const double eff_deg_per_px =
            (std::abs(calib_.deg_per_camera_px) > 1e-6) ? calib_.deg_per_camera_px : kFallbackDegPerCamPx;
        const double applied_cam_dx =
            turn_cam ? std::clamp(yaw_err / std::max(0.05, eff_deg_per_px), -80.0, 80.0) : 0.0;
        if (turn_cam) {
            (void)joy.drag_camera(applied_cam_dx, 0.0, 3, 0.015, false);
            if (ctx.should_stop()) break;
        }

        const double post_yaw = normalize_angle_deg(p.yaw_deg + applied_cam_dx * eff_deg_per_px);
        const double move_rel_deg = angle_diff_deg(desired_yaw, post_yaw);
        const double stick_angle = (-kNavPi * 0.5) + move_rel_deg * kDegToRad;
        const double dist_to_wp = std::hypot(next_wp.center_x() - p.x, next_wp.center_y() - p.y);
        const double step_dt = std::clamp(dist_to_wp / std::max(0.5, calib_.v_walk), 0.08, 0.25);
        const bool need_jump = grid_.requires_jump(next_wp.gx, next_wp.gy);

        (void)joy.step_move(stick_angle, 1.0, step_dt, (step + 1 == max_steps) || need_jump);
        if (need_jump && !ctx.should_stop()) (void)joy.tap_slot("jump_button", 0.05, false);
        if (ctx.should_stop()) break;

        MotionCommand mcmd{step_dt, true, false, move_rel_deg, 1.0, applied_cam_dx};
        last_status_.assign(status.data(), status.size());
        last_goal_ = goal;
        if (&path != &last_path_) last_path_ = path;

        if (auto cur_cap = ctx.frames->capture(); cur_cap.ok() && !cur_cap.value.empty()) {
            if (step > 0 || aliased) prev_buf = std::move(out_cur_frame);
            out_cur_frame = std::move(cur_cap.value);
            (void)record_motion((step == 0 && !aliased) ? prev_frame : prev_buf, out_cur_frame, mcmd);
        } else {
            (void)record_motion(empty_img, empty_img, mcmd);
        }

        if (need_jump) {
            const GridEdge jedge{start_g.x, start_g.y, next_wp.gx, next_wp.gy};
            if (stall_.is_stalled()) {
                ++consecutive_jump_fails_;
                const bool edge_blk = grid_.record_jump_failure(jedge);
                const bool cell_blk = record_jump_fail_at_cell(next_wp.gx, next_wp.gy);
                stall_.reset();
                if (edge_blk || cell_blk) {
                    joy.release_all();
                    return false;
                }
            } else {
                consecutive_jump_fails_ = 0;
                grid_.record_jump_success(jedge);
                reset_jump_fail_at_cell(next_wp.gx, next_wp.gy);
            }
        }

        const Pose2D after_p = pose_.pose();
        if (std::hypot(goal.center_x() - after_p.x, goal.center_y() - after_p.y) <= kArrivalRadiusTiles) {
            joy.release_move();
            publish_state(status, goal, path, false);
            return true;
        }
    }

    ctx.should_stop() ? joy.release_all() : joy.release_move();
    return false;
}

std::string_view NavSession::effective_task_tag(std::string_view task_tag) const noexcept {
    return task_tag.empty() ? std::string_view(task_tag_) : task_tag;
}

int NavSession::count_active_zones(std::string_view task_tag) const noexcept {
    int count = 0;
    if (overrides_.zone_mode != "ignore") {
        for (const auto& z : overrides_.include_zones) {
            if (z.matches_task(task_tag)) ++count;
        }
    }
    for (const auto& z : overrides_.exclude_zones) {
        if (z.matches_task(task_tag)) ++count;
    }
    return count;
}

double NavSession::current_time_s(const IClock* clock_override) const noexcept {
    if (clock_override != nullptr) return clock_override->now_s();
    return (clock_ != nullptr) ? clock_->now_s() : monotonic_now_s();
}

std::optional<TileCoord> NavSession::find_center_walkable_tile() const {
    if (grid_.empty()) return std::nullopt;
    return scan_nearest_tile(grid_, grid_.width() * 0.5, grid_.height() * 0.5, [&](int gx, int gy, bool& pref) {
        if (!grid_.is_walkable(gx, gy)) return false;
        pref = (grid_.cell_kind(gx, gy) == GridCellKind::Walkable);
        return true;
    });
}

WeightedTraversableGrid NavSession::build_planning_grid(bool allow_cliff_jump, bool mask_disallowed_zones) const {
    WeightedTraversableGrid copy = grid_;
    for (int gy = 0; gy < copy.height(); ++gy) {
        for (int gx = 0; gx < copy.width(); ++gx) {
            if (!copy.is_walkable(gx, gy)) continue;
            if ((!allow_cliff_jump && copy.requires_jump(gx, gy)) ||
                (mask_disallowed_zones &&
                 !is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag_))) {
                copy.set_cell_kind(gx, gy, GridCellKind::Blocked);
            }
        }
    }
    return copy;
}

} // namespace petit::nav
