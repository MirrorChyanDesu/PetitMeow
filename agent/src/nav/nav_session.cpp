#include "petit/nav/nav_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/png_loader.hpp"
#include "petit/virtual_joystick.hpp"
#include "../task_internal.hpp"

namespace petit::nav {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxSessionAnchors = 512;
constexpr double kArrivalRadiusTiles = 0.85;
constexpr double kWaypointAdvanceRadiusTiles = 0.65;
constexpr double kUnanchoredSigmaXy = 2.5;
constexpr double kUnanchoredSigmaYawDeg = 25.0;
constexpr double kFallbackDegPerCamPx = 0.25;
constexpr double kMobilePhoneCloseX = 80.0;
constexpr double kMobilePhoneCloseY = 69.0;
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
            close_mobile_map(*ctx_);
            ctx_ = nullptr;
        }
    }

private:
    TaskContext* ctx_ = nullptr;
};

struct AnchorKey {
    std::uint64_t island_hash = 0;
    std::uint64_t target_hash = 0;
    bool operator<(const AnchorKey& o) const noexcept {
        return (island_hash != o.island_hash) ? (island_hash < o.island_hash) : (target_hash < o.target_hash);
    }
};

struct SessionAnchorStore {
    std::mutex mu;
    std::map<AnchorKey, TileCoord> entries;
};

SessionAnchorStore& anchor_store() {
    static SessionAnchorStore store;
    return store;
}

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

// 返回 (是否 8 邻接 target_kind, 是否 4 邻接 target_kind)。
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

// 通用确定性最近格扫描：accept_fn(gx, gy, out_prefer_tie) 返回是否候选，等距时优先 prefer_tie==true。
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

int count_unwalkable_neighbors8(const WeightedTraversableGrid& grid, int gx, int gy) {
    int count = 0;
    for (int d = 0; d < 8; ++d) {
        if (!grid.is_walkable(gx + kDx8[d], gy + kDy8[d])) ++count;
    }
    return count;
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

} // namespace

std::int64_t current_epoch_sec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t current_epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

fs::path resolve_pi_root(const TaskContext& ctx, const fs::path& explicit_root) {
    if (!explicit_root.empty()) return explicit_root;
    if (const char* env_p = std::getenv("PETIT_PI_ROOT"); env_p != nullptr && env_p[0] != '\0') {
        return fs::path(env_p);
    }
    if (ctx.resolver != nullptr && !ctx.resolver->resource_root().empty()) {
        const fs::path rr = ctx.resolver->resource_root();
        return rr.has_parent_path() ? rr.parent_path() : rr;
    }
    return !ctx.debug_root.empty() ? ctx.debug_root : fs::current_path();
}

void emit_nav_metric(TaskContext& ctx,
                     std::string_view island_id,
                     std::int64_t revision,
                     int targets_total,
                     int targets_done,
                     int active_zone_count,
                     double sigma_xy,
                     int reprobes,
                     double fps) {
    JsonValue o = JsonValue::object();
    o.set("island_id", std::string(island_id));
    o.set("revision", revision);
    o.set("targets_total", targets_total);
    o.set("targets_done", targets_done);
    o.set("active_zone_count", active_zone_count);
    o.set("sigma_xy", sigma_xy);
    o.set("reprobes", reprobes);
    o.set("fps", fps);
    ctx.emit_log("@@PETIT:METRIC@@ " + o.dump());
}

void sleep_interruptible(TaskContext& ctx, double seconds) {
    if (!ctx.clock || seconds <= 0.0) return;
    const double deadline = ctx.clock->now_s() + seconds;
    while (!ctx.should_stop()) {
        const double rem = deadline - ctx.clock->now_s();
        if (rem <= 1e-4) break;
        ctx.clock->sleep_s(std::min(0.10, rem));
    }
}

// 移动端大地图入口：phone_button (62,34) -> 滚动 -> map (282,570) 等待 2.0s。严禁发送 keyevent 4！
bool open_mobile_map(TaskContext& ctx) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || ctx.should_stop()) return false;
    const Point phone_pt = ctx.mapper->has_point("phone_button")
                               ? ctx.mapper->point("phone_button")
                               : detail::map_pt_720(*ctx.mapper, kMobilePhoneBtnX, kMobilePhoneBtnY);
    if (!ctx.touch->click(phone_pt.x, phone_pt.y)) return false;

    // 停机窗口内绕过 detail::close_phone_menu 的 should_stop() 提前返回，直接点击手机关闭点 (80, 69)。
    auto dismiss_phone_on_stop = [&]() {
        const Point close_phone = detail::map_pt_720(*ctx.mapper, kMobilePhoneCloseX, kMobilePhoneCloseY);
        (void)ctx.touch->click(close_phone.x, close_phone.y);
    };

    sleep_interruptible(ctx, 0.85);
    if (ctx.should_stop()) {
        dismiss_phone_on_stop();
        return false;
    }

    auto find_map_app = [&]() -> std::optional<OcrHit> {
        auto cap = ctx.frames->capture();
        if (!cap.ok()) return std::nullopt;
        return detail::find_ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("phone_apps"),
                                    {"地图", "星球地图", "岛屿地图"});
    };

    std::optional<OcrHit> map_hit = find_map_app();
    if (ctx.should_stop()) {
        dismiss_phone_on_stop();
        return false;
    }
    if (!map_hit.has_value()) {
        // 手机 App 网格向上轻滑一页以露出第二屏「地图」图标（单指 contact=0）。
        const Point s_from = detail::map_pt_720(*ctx.mapper, 320.0, 500.0);
        const Point s_to = detail::map_pt_720(*ctx.mapper, 320.0, 220.0);
        (void)ctx.touch->swipe(s_from.x, s_from.y, s_to.x, s_to.y, 260, 0);
        sleep_interruptible(ctx, 0.45);
        if (ctx.should_stop()) {
            dismiss_phone_on_stop();
            return false;
        }
        map_hit = find_map_app();
    }
    if (ctx.should_stop()) {
        dismiss_phone_on_stop();
        return false;
    }

    detail::click_hit_or(ctx, map_hit, detail::map_pt_720(*ctx.mapper, kMobileMapAppX, kMobileMapAppY));
    sleep_interruptible(ctx, kMobileMapOpenWaitS);
    if (ctx.should_stop()) {
        close_mobile_map(ctx);
        return false;
    }
    return true;
}

// 关闭大地图：严格点击右上角 X (1212, 46)，严禁使用 keyevent 4！
void close_mobile_map(TaskContext& ctx) {
    if (!ctx.touch || !ctx.mapper || !ctx.clock) return;
    const Point close_pt = detail::map_pt_720(*ctx.mapper, kMobileMapCloseX, kMobileMapCloseY);
    (void)ctx.touch->click(close_pt.x, close_pt.y);
    sleep_interruptible(ctx, 0.55);
}

// 缩放到最小地图档：仅在非 Accessibility 且 max_contacts >= 2 时执行双指捏合，单指模式绝不发出 contact >= 1。
bool ensure_min_map_zoom(TaskContext& ctx,
                         bool assume_min_zoom,
                         double manual_zoom_grace_s,
                         int pinch_steps) {
    if (!ctx.touch || !ctx.clock || !ctx.mapper) return false;
    const auto& cap = ctx.touch->capability();
    if (cap.mode != BackendMode::Accessibility && cap.max_contacts >= 2) {
        const int steps = std::clamp(pinch_steps, 3, 16);
        const Point a0 = detail::map_pt_720(*ctx.mapper, 400.0, 230.0);
        const Point b0 = detail::map_pt_720(*ctx.mapper, 880.0, 490.0);
        const Point a1 = detail::map_pt_720(*ctx.mapper, 600.0, 340.0);
        const Point b1 = detail::map_pt_720(*ctx.mapper, 680.0, 380.0);
        for (int round = 0; round < 2 && !ctx.should_stop(); ++round) {
            const bool d0 = ctx.touch->down(0, a0.x, a0.y);
            const bool d1 = d0 && ctx.touch->down(1, b0.x, b0.y);
            if (d0 && d1) {
                for (int s = 1; s <= steps && !ctx.should_stop(); ++s) {
                    const double t = static_cast<double>(s) / static_cast<double>(steps);
                    (void)ctx.touch->move(0, static_cast<int>(std::lround(a0.x + (a1.x - a0.x) * t)),
                                          static_cast<int>(std::lround(a0.y + (a1.y - a0.y) * t)));
                    (void)ctx.touch->move(1, static_cast<int>(std::lround(b0.x + (b1.x - b0.x) * t)),
                                          static_cast<int>(std::lround(b0.y + (b1.y - b0.y) * t)));
                    ctx.clock->sleep_s(0.03);
                }
            }
            if (d1) (void)ctx.touch->up(1);
            if (d0) (void)ctx.touch->up(0);
            sleep_interruptible(ctx, 0.25);
        }
        return !ctx.should_stop();
    }

    if (assume_min_zoom) {
        detail::emit_warn(ctx, "无障碍单指模式不支持双指捏合缩放，已按 assume_min_zoom=true 假定地图处于最小档继续");
        return true;
    }
    const double grace = std::clamp(manual_zoom_grace_s, 0.0, 30.0);
    detail::emit_warn(ctx, "无障碍单指模式不支持双指捏合，请在 " +
                               std::to_string(static_cast<int>(std::lround(grace))) +
                               "s 内手动双指将大地图缩至最小档（也可开启 assume_min_zoom 跳过等待）");
    sleep_interruptible(ctx, grace);
    return !ctx.should_stop();
}

std::string ocr_planet_name(TaskContext& ctx, const ImageView& map_frame, std::string_view fallback) {
    if (!ctx.ocr || !ctx.mapper || map_frame.empty()) return std::string(fallback);
    const Rect title_roi = detail::map_720(*ctx.mapper, 28.0, 16.0, 360.0, 72.0);
    for (const auto& h : detail::ocr_roi(ctx, map_frame, title_roi)) {
        if (h.text.size() >= 2u) return h.text;
    }
    return std::string(fallback);
}

NameOcrCallback make_name_ocr_cb(TaskContext& ctx) {
    if (!ctx.ocr) return {};
    return [&ctx](const ImageView& frame, const Rect& roi) -> std::string {
        const auto hits = ctx.ocr->recognize(frame, roi.clamped(frame.width(), frame.height()));
        return hits.empty() ? std::string{} : hits.front().text;
    };
}

std::optional<std::pair<std::string, double>> locate_cached_island(
    const fs::path& pi_root,
    std::string_view preferred_id,
    std::string_view fingerprint_id,
    const ImageView& center_frame,
    double match_ncc_thresh) {
    auto try_direct = [&](std::string_view id) -> std::optional<std::pair<std::string, double>> {
        if (id.empty() || !is_safe_island_id(id)) return std::nullopt;
        const auto dir = island_dir_path(pi_root, id);
        std::error_code ec;
        if (!dir.ok() || !fs::exists(dir.value / "pano_meta.json", ec)) return std::nullopt;
        double ncc = 1.0;
        if (!center_frame.empty() && fs::exists(dir.value / "pano_rect.png", ec)) {
            if (auto p = load_png_file(dir.value / "pano_rect.png"); p.ok()) {
                ncc = compute_center_frame_ncc(center_frame, p.value.view());
            }
        }
        return std::make_pair(std::string(id), ncc);
    };

    if (auto direct = try_direct(preferred_id); direct.has_value()) return direct;
    if (auto fp = try_direct(fingerprint_id); fp.has_value()) return fp;
    if (center_frame.empty()) return std::nullopt;

    std::vector<std::pair<std::string, Image>> cands;
    for (const auto& id : list_cached_island_ids(pi_root)) {
        const auto dir = island_dir_path(pi_root, id);
        if (!dir.ok()) continue;
        if (auto p = load_png_file(dir.value / "pano_rect.png"); p.ok()) {
            cands.emplace_back(id, std::move(p.value));
        }
    }
    return match_cached_island_by_ncc(center_frame, cands, match_ncc_thresh);
}

std::optional<PlayerArrowHit> reprobe_player_on_map(TaskContext& ctx,
                                                    const IslandMeta& meta,
                                                    const Pose2D& predicted_pose,
                                                    const CalibrationData& calib,
                                                    bool assume_min_zoom,
                                                    double grace_s,
                                                    bool* out_map_opened) {
    if (out_map_opened != nullptr) *out_map_opened = false;
    if (!open_mobile_map(ctx)) return std::nullopt;
    if (out_map_opened != nullptr) *out_map_opened = true;
    MapOverlayGuard close_guard(ctx);

    if (!ensure_min_map_zoom(ctx, assume_min_zoom, grace_s, 5)) return std::nullopt;
    const auto name_cb = make_name_ocr_cb(ctx);
    const Vec2d pred_px = meta.tile_to_px(predicted_pose.x, predicted_pose.y);
    auto try_cap = [&]() -> std::optional<PlayerArrowHit> {
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) return std::nullopt;
        return detect_map_player_arrow(cap.value.view(), name_cb, calib.self_player_name,
                                       calib.arrow_foot_offset_px, pred_px);
    };
    auto sweep = [&](const std::vector<MapSwipeCmd>& swipes, double wait_s) -> std::optional<PlayerArrowHit> {
        for (const auto& sw : swipes) {
            if (ctx.should_stop()) return std::nullopt;
            (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
            sleep_interruptible(ctx, wait_s);
            if (auto hit = try_cap(); hit.has_value()) return hit;
        }
        return std::nullopt;
    };

    if (auto hit = try_cap(); hit.has_value()) return hit;
    const int fw = ctx.mapper->frame_width();
    const int fh = ctx.mapper->frame_height();
    if (auto hit = sweep(plan_directed_map_swipes({predicted_pose.x, predicted_pose.y}, meta, fw, fh), 0.30);
        hit.has_value()) {
        return hit;
    }
    return sweep(plan_spiral_map_swipes(1, fw, fh), 0.28);
}

std::uint64_t hash_target_key_fnv1a(std::string_view raw) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (const char ch : raw) {
        h ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
        h *= 1099511628211ULL;
    }
    return h;
}

void remember_session_anchor(std::string_view island_id, std::uint64_t key_hash, TileCoord tile) {
    if (island_id.empty()) return;
    auto& store = anchor_store();
    std::lock_guard<std::mutex> lock(store.mu);
    const AnchorKey key{hash_target_key_fnv1a(island_id), key_hash};
    if (store.entries.size() >= kMaxSessionAnchors && store.entries.find(key) == store.entries.end()) {
        store.entries.clear();
    }
    store.entries[key] = tile;
}

std::optional<TileCoord> lookup_session_anchor(std::string_view island_id, std::uint64_t key_hash) {
    if (island_id.empty()) return std::nullopt;
    auto& store = anchor_store();
    std::lock_guard<std::mutex> lock(store.mu);
    const auto it = store.entries.find({hash_target_key_fnv1a(island_id), key_hash});
    return (it != store.entries.end()) ? std::optional<TileCoord>(it->second) : std::nullopt;
}

void clear_session_anchors() {
    auto& store = anchor_store();
    std::lock_guard<std::mutex> lock(store.mu);
    store.entries.clear();
}

void NavSession::reset_state() { *this = NavSession{}; }

bool NavSession::try_attach(TaskContext& ctx, std::string_view task_tag, const NavSessionOptions& opt) {
    reset_state();
    if (!opt.use_cached_map) return false;
    const fs::path pi_root = resolve_pi_root(ctx, opt.pi_root);
    if (list_cached_island_ids(pi_root).empty()) return false;

    std::string selected_id;
    std::optional<PlayerArrowHit> init_arrow;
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
                init_arrow = detect_map_player_arrow(frame->view(), make_name_ocr_cb(ctx),
                                                     calib.self_player_name, calib.arrow_foot_offset_px);
            }
            if (ctx.should_stop()) return false;
        }
    } else {
        // 未指定 island_id 时必须经由实时开图指纹匹配，绝不盲选错误或过期岛屿缓存。
        if (!opt.allow_initial_map_open) return false;
        auto map_frame = open_zoom_capture_map(ctx, opt, map_open_count_, opened_initial_map);
        if (!map_frame.has_value()) return false;
        const std::string planet_name = ocr_planet_name(ctx, map_frame->view(), "island");
        const std::string fp_id = make_island_id(planet_name, dhash64_to_hex(compute_dhash64(map_frame->view())));
        const auto matched = locate_cached_island(pi_root, {}, fp_id, map_frame->view(), opt.match_ncc_thresh);
        if (!matched.has_value()) return false;
        selected_id = matched->first;
        if (const auto d = island_dir_path(pi_root, selected_id); d.ok()) {
            if (auto cr = load_calibration(d.value / "calibration.json"); cr.ok()) calib = std::move(cr.value);
        }
        init_arrow = detect_map_player_arrow(map_frame->view(), make_name_ocr_cb(ctx),
                                             calib.self_player_name, calib.arrow_foot_offset_px);
    }
    if (init_arrow.has_value()) init_arrow->matched_name.clear();

    const auto dir_res = island_dir_path(pi_root, selected_id);
    if (!dir_res.ok()) return false;
    const fs::path island_dir = dir_res.value;
    auto meta_res = load_island_meta(island_dir / "pano_meta.json");
    auto grid_res = load_grid_bin(island_dir / "grid.bin");
    if (!meta_res.ok() || !grid_res.ok() || grid_res.value.empty()) return false;

    task_tag_ = std::string(task_tag);
    island_id_ = selected_id;
    opaque_island_key_ = format_opaque_island_key(island_id_);
    island_dir_ = island_dir;
    options_ = opt;
    meta_ = std::move(meta_res.value);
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

    if (init_arrow.has_value()) {
        const Vec2d p = meta_.px_to_tile(init_arrow->foot_px.x, init_arrow->foot_px.y);
        pose_.reset(p.x, p.y, init_arrow->yaw_deg, 0.15, 3.0);
    } else if (const auto c = find_center_walkable_tile(); c.has_value()) {
        pose_.reset(c->center_x(), c->center_y(), 0.0, kUnanchoredSigmaXy, kUnanchoredSigmaYawDeg);
    } else {
        pose_.reset(grid_.width() * 0.5, grid_.height() * 0.5, 0.0, kUnanchoredSigmaXy, kUnanchoredSigmaYawDeg);
    }

    active_ = true;
    publish_state("running", std::nullopt, {}, true);
    return true;
}

int NavSession::minimap_write_count() const noexcept {
    return state_writer_.has_value() ? state_writer_->write_count() : 0;
}

void NavSession::poll_overrides() {
    if (!active_ || !poll_overrides_if_updated(island_dir_, override_rev_, overrides_)) return;
    if (auto reloaded = load_grid_bin(island_dir_ / "grid.bin"); reloaded.ok() && !reloaded.value.empty()) {
        base_grid_ = std::move(reloaded.value);
    }
    grid_ = WeightedTraversableGrid(base_grid_);
    grid_.apply_cell_overrides(overrides_.cell_overrides);
}

Pose2D NavSession::record_motion(const Image& prev_frame, const Image& cur_frame, const MotionCommand& cmd) {
    if (!active_) return pose_.pose();
    VoObservation vo_obs{};
    if (!prev_frame.empty() && !cur_frame.empty()) vo_obs = vo_.estimate(prev_frame.view(), cur_frame.view());
    if (!cur_frame.empty()) ++frame_counter_;
    const VoObservation* vo_ptr = vo_obs.valid ? &vo_obs : nullptr;
    Pose2D updated{};
    // calibration.json 异常为 0 时回退默认 0.25 deg/px，防止 predict_and_fuse 将转镜增量乘零抵消。
    if (cmd.camera_dx_px != 0.0 && std::abs(calib_.deg_per_camera_px) <= 1e-6) {
        CalibrationData eff = calib_;
        eff.deg_per_camera_px = kFallbackDegPerCamPx;
        updated = pose_.predict_and_fuse(cmd, vo_ptr, eff);
    } else {
        updated = pose_.predict_and_fuse(cmd, vo_ptr, calib_);
    }
    (void)stall_.update(cmd.moving, vo_obs);
    poll_overrides();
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
                                     options_.assume_min_zoom, options_.manual_zoom_grace_s, &opened);
    if (!opened) return false;
    ++map_open_count_;
    ++reprobe_count_;
    last_reprobe_s_ = current_time_s(ctx.clock);

    bool anchored = false;
    if (hit.has_value()) {
        hit->matched_name.clear();
        const Vec2d real_t = meta_.px_to_tile(hit->foot_px.x, hit->foot_px.y);
        pose_.apply_map_anchor(real_t.x, real_t.y, hit->yaw_deg);
        events_since_reprobe_ = 0;
        consecutive_jump_fails_ = 0;
        stall_.reset();
        anchored = true;
    }

    const double fps = static_cast<double>(frame_counter_) / std::max(1e-3, last_reprobe_s_ - run_start_s_);
    // 严格隐私：METRIC 仅输出不透明哈希键，绝不泄露原始岛屿名/昵称/UID。
    emit_nav_metric(ctx, opaque_island_key_, override_rev_, 0, events_total_,
                    count_active_zones(task_tag_), pose_.pose().sigma_xy, reprobe_count_, fps);
    publish_state(last_status_, last_goal_, last_path_, false);
    return anchored;
}

void NavSession::notify_event_completed() {
    if (!active_) return;
    ++events_since_reprobe_;
    ++events_total_;
}

void NavSession::publish_state(std::string_view status,
                               std::optional<TileCoord> goal,
                               const std::vector<TileCoord>& path,
                               bool force) {
    if (!active_ || !state_writer_.has_value()) return;
    if (status.data() != last_status_.data() || status.size() != last_status_.size()) {
        last_status_.assign(status.data(), status.size());
    }
    last_goal_ = goal;
    if (&path != &last_path_) last_path_ = path;

    MinimapStateSnapshot s{};
    s.island_id = island_id_;
    s.revision = override_rev_;
    s.player_x = pose_.pose().x;
    s.player_y = pose_.pose().y;
    s.player_yaw_deg = pose_.pose().yaw_deg;
    s.sigma_xy = pose_.pose().sigma_xy;
    s.w_vo = pose_.pose().w_vo;
    if (goal.has_value()) s.target_id = "tile_" + std::to_string(goal->gx) + "_" + std::to_string(goal->gy);
    s.active_path.reserve(path.size());
    for (const auto& t : path) s.active_path.push_back({t.center_x(), t.center_y()});
    s.targets_done = events_total_;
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

std::optional<TileCoord> NavSession::find_nearest_shore_tile(float tx, float ty, std::string_view task_tag) const {
    if (!active_ || grid_.empty() || !std::isfinite(tx) || !std::isfinite(ty)) return std::nullopt;
    return scan_nearest_tile(grid_, tx, ty, [&](int gx, int gy, bool& pref) {
        if (grid_.cell_kind(gx, gy) != GridCellKind::Walkable) return false;
        const auto [adj8, adj4] = check_adj_kind(grid_, gx, gy, GridCellKind::WaterDeep);
        if (!adj8 || !is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, task_tag)) {
            return false;
        }
        pref = adj4;
        return true;
    });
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

std::vector<TileCoord> NavSession::build_patrol_waypoints(std::string_view task_tag,
                                                          int stride_tiles,
                                                          int max_points) const {
    if (!active_ || grid_.empty() || max_points <= 0) return {};
    const int stride = std::max(1, stride_tiles);
    const std::string_view tag = effective_task_tag(task_tag);
    auto is_safe_flat = [&](int gx, int gy) {
        return grid_.cell_kind(gx, gy) == GridCellKind::Walkable &&
               is_point_allowed(static_cast<float>(gx) + 0.5f, static_cast<float>(gy) + 0.5f, tag);
    };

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
                const bool blacklisted = grid_.record_jump_failure(jedge);
                stall_.reset();
                if (blacklisted) {
                    joy.release_all();
                    return false;
                }
            } else {
                consecutive_jump_fails_ = 0;
                grid_.record_jump_success(jedge);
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
// 返回 true 表示已执行 A* 步进或边界轻推（调用方应跳过旧盲走）；返回 false 时无缝回退旧恢复逻辑。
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
        // 距目标格 <= 0.85（step_along_path 到达半径）但仍略微越界时，补一小步跨回允许区边界。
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
