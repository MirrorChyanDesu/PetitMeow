#include "petit/nav/task_nav_actions.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/nav_session.hpp"
#include "petit/nav/pose_estimator.hpp"
#include "petit/nav/route_planner.hpp"
#include "petit/nav/spherical_stitch.hpp"
#include "petit/nav/voxel_detector.hpp"
#include "petit/png_loader.hpp"
#include "petit/resource_resolver.hpp"
#include "../task_internal.hpp"

namespace petit {

namespace nav {

namespace detail {

// 与 map_sweep_calib.cpp 保持完全一致的内部契约（模块化拆分避免单文件膨胀）。
struct SweepCaptureResult {
    std::vector<StitchTileInput> tiles;
    Image center_frame;
    int eff_rows = 1;
    int eff_cols = 1;
    int expanded_tiles = 0;
    std::string south_stop_reason = "fixed_grid";
    OuterBorderLandRatios border_ratios{};
};

Result<SweepCaptureResult> capture_fixed_serpentine_tiles(TaskContext& ctx,
                                                          int cols,
                                                          int rows,
                                                          double overlap_ratio,
                                                          double foot_offset_px,
                                                          std::string& io_self_name);

Result<SweepCaptureResult> capture_adaptive_ocean_tiles(TaskContext& ctx,
                                                        int base_cols,
                                                        int base_rows,
                                                        double overlap_ratio,
                                                        double foot_offset_px,
                                                        std::string& io_self_name);

Result<StitchResult> stitch_island_tiles_with_retry(const std::vector<StitchTileInput>& tiles,
                                                    double overlap_ratio,
                                                    double top_inset_ratio,
                                                    bool use_spherical_unwarp,
                                                    bool* out_used_spherical = nullptr);

void run_multi_speed_flat_calibration(TaskContext& ctx,
                                      const WeightedTraversableGrid& grid,
                                      const IslandMeta& meta,
                                      const std::vector<MapObject>& obstacles,
                                      const PlayerArrowHit& before_arrow,
                                      CalibrationData& calib,
                                      bool assume_min_zoom,
                                      double grace_s,
                                      const ImageView& pano_bgr = {});

Image align_panorama_to_prev_frame(const ImageView& prev_bgr,
                                   const ImageView& new_bgr,
                                   double reg_dx,
                                   double reg_dy);

} // namespace detail

namespace {

// RAII 移动端大地图关闭守卫：退出作用域必点击右上角 X (1212,46)，严禁发送 Android keyevent 4。
struct MapCloseGuard {
    TaskContext* ctx = nullptr;
    bool armed = false;

    explicit MapCloseGuard(TaskContext& c, bool active = true) noexcept : ctx(&c), armed(active) {}
    void close_now() noexcept {
        if (!armed || ctx == nullptr) return;
        armed = false;
        try {
            (void)close_mobile_map(*ctx);
        } catch (...) {
        }
    }
    ~MapCloseGuard() noexcept { close_now(); }
    MapCloseGuard(const MapCloseGuard&) = delete;
    MapCloseGuard& operator=(const MapCloseGuard&) = delete;
};

// 生成无 PII 不透明岛屿日志/METRIC 键，避免日志暴露原始星球名或昵称。
std::string make_opaque_island_tag(std::string_view island_id) {
    std::ostringstream oss;
    oss << "island_" << std::hex << std::setfill('0') << std::setw(16)
        << hash_target_key_fnv1a(island_id);
    return oss.str();
}

std::filesystem::path resolve_optional_voxel_model(const ResourceResolver* resolver) {
    if (resolver == nullptr) return {};
    if (auto p = resolver->resolve_model("detect/nav/voxel_n.onnx"); p.has_value()) return *p;
    if (auto p = resolver->resolve_model("nav/voxel_n.onnx"); p.has_value()) return *p;
    return {};
}

std::string normalize_sweep_mode(std::string_view raw) {
    if (raw == "fixed_grid" || raw == "fixed") return "fixed_grid";
    return "adaptive_ocean";
}

} // namespace

IslandMapInitConfig IslandMapInitConfig::from_json(std::string_view json_text) {
    IslandMapInitConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return c;
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("grid_cols")) c.grid_cols = std::clamp(f->as_int(c.grid_cols), 1, 8);
    if (const auto* f = o.find("grid_rows")) c.grid_rows = std::clamp(f->as_int(c.grid_rows), 1, 12);
    if (const auto* f = o.find("overlap_ratio")) {
        c.overlap_ratio = std::clamp(f->as_double(c.overlap_ratio), 0.35, 0.80);
    }
    if (const auto* f = o.find("top_inset_ratio")) {
        c.top_inset_ratio = std::clamp(f->as_double(c.top_inset_ratio), 0.0, 0.25);
    }
    if (const auto* f = o.find("tile_size_px")) {
        c.tile_size_px = std::clamp(f->as_double(c.tile_size_px), 8.0, 256.0);
    }
    if (const auto* f = o.find("preserve_overrides")) c.preserve_overrides = f->as_bool(c.preserve_overrides);
    if (const auto* f = o.find("run_auto_calibration")) {
        c.run_auto_calibration = f->as_bool(c.run_auto_calibration);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("pinch_steps")) c.pinch_steps = std::clamp(f->as_int(c.pinch_steps), 3, 16);
    if (const auto* f = o.find("fallback_island_name"); f && f->is_string() && !f->as_string().empty()) {
        c.fallback_island_name = f->as_string();
    }
    if (const auto* f = o.find("sweep_mode"); f && f->is_string()) {
        c.sweep_mode = normalize_sweep_mode(f->as_string());
    }
    if (const auto* f = o.find("use_spherical_unwarp")) {
        c.use_spherical_unwarp = f->as_bool(c.use_spherical_unwarp);
    }
    return c;
}

IslandMapUpdateConfig IslandMapUpdateConfig::from_json(std::string_view json_text) {
    IslandMapUpdateConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return c;
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("island_id"); f && f->is_string()) c.island_id = f->as_string();
    if (const auto* f = o.find("grid_cols")) c.grid_cols = std::clamp(f->as_int(c.grid_cols), 1, 8);
    if (const auto* f = o.find("grid_rows")) c.grid_rows = std::clamp(f->as_int(c.grid_rows), 1, 12);
    if (const auto* f = o.find("overlap_ratio")) {
        c.overlap_ratio = std::clamp(f->as_double(c.overlap_ratio), 0.35, 0.80);
    }
    if (const auto* f = o.find("top_inset_ratio")) {
        c.top_inset_ratio = std::clamp(f->as_double(c.top_inset_ratio), 0.0, 0.25);
    }
    if (const auto* f = o.find("tile_size_px")) {
        c.tile_size_px = std::clamp(f->as_double(c.tile_size_px), 8.0, 256.0);
    }
    if (const auto* f = o.find("fruit_match_radius_tiles")) {
        c.fruit_match_radius_tiles = std::clamp(f->as_double(c.fruit_match_radius_tiles), 0.1, 2.0);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("pinch_steps")) c.pinch_steps = std::clamp(f->as_int(c.pinch_steps), 3, 16);
    if (const auto* f = o.find("sweep_mode"); f && f->is_string()) {
        c.sweep_mode = normalize_sweep_mode(f->as_string());
    }
    if (const auto* f = o.find("use_spherical_unwarp")) {
        c.use_spherical_unwarp = f->as_bool(c.use_spherical_unwarp);
    }
    return c;
}

AutoWoodcuttingConfig AutoWoodcuttingConfig::from_json(std::string_view json_text) {
    AutoWoodcuttingConfig c{};
    auto parsed = parse_json(json_text);
    if (!parsed.ok() || !parsed.value.is_object()) return c;
    const auto& o = parsed.value;
    if (const auto* f = o.find("pi_root"); f && f->is_string()) c.pi_root = f->as_string();
    if (const auto* f = o.find("island_id"); f && f->is_string()) c.island_id = f->as_string();
    if (const auto* f = o.find("species_mode"); f && f->is_string()) c.species_mode = f->as_string();
    if (const auto* f = o.find("max_trees")) c.max_trees = std::clamp(f->as_int(c.max_trees), 0, 500);
    if (const auto* f = o.find("hits_per_tree")) {
        c.hits_per_tree = std::clamp(f->as_int(c.hits_per_tree), 1, 8);
    }
    if (const auto* f = o.find("targets_per_reprobe")) {
        c.targets_per_reprobe = std::clamp(f->as_int(c.targets_per_reprobe),
                                           ReprobePolicy::kMinTargetsPerReprobe,
                                           ReprobePolicy::kMaxTargetsPerReprobe);
    }
    if (const auto* f = o.find("sigma_reprobe_thresh")) {
        c.sigma_reprobe_thresh = std::clamp(f->as_double(c.sigma_reprobe_thresh), 0.4, 6.0);
    }
    if (const auto* f = o.find("auto_init_if_missing")) {
        c.auto_init_if_missing = f->as_bool(c.auto_init_if_missing);
    }
    if (const auto* f = o.find("auto_update_on_low_ncc")) {
        c.auto_update_on_low_ncc = f->as_bool(c.auto_update_on_low_ncc);
    }
    if (const auto* f = o.find("low_ncc_warn_thresh")) {
        c.low_ncc_warn_thresh = std::clamp(f->as_double(c.low_ncc_warn_thresh), 0.2, 0.99);
    }
    if (const auto* f = o.find("match_ncc_thresh")) {
        c.match_ncc_thresh = std::clamp(f->as_double(c.match_ncc_thresh), 0.2, 0.99);
    }
    if (const auto* f = o.find("auto_eat")) c.auto_eat = f->as_bool(c.auto_eat);
    if (const auto* f = o.find("reset_daily_progress")) {
        c.reset_daily_progress = f->as_bool(c.reset_daily_progress);
    }
    if (const auto* f = o.find("assume_min_zoom")) c.assume_min_zoom = f->as_bool(c.assume_min_zoom);
    if (const auto* f = o.find("manual_zoom_grace_s")) {
        c.manual_zoom_grace_s = std::clamp(f->as_double(c.manual_zoom_grace_s), 0.0, 30.0);
    }
    if (const auto* f = o.find("nav_timeout_per_tree_s")) {
        c.nav_timeout_per_tree_s = std::clamp(f->as_double(c.nav_timeout_per_tree_s), 5.0, 180.0);
    }
    if (const auto* f = o.find("max_total_minutes")) {
        c.max_total_minutes = std::clamp(f->as_double(c.max_total_minutes), 0.1, 360.0);
    }
    return c;
}

} // namespace nav

bool run_island_map_init(TaskContext& ctx) {
    return run_island_map_init(ctx, nav::IslandMapInitConfig{});
}

bool run_island_map_init(TaskContext& ctx, const nav::IslandMapInitConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        petit::detail::emit_err(ctx, "岛屿地图初始化失败：TaskContext 缺少核心依赖");
        return false;
    }
    const double t0 = ctx.clock->now_s();
    const std::string sweep_mode = normalize_sweep_mode(cfg.sweep_mode);
    petit::detail::emit_info(ctx, "开始岛屿地图初始化/重建（模式=" + sweep_mode + "）：打开大地图并切至最小缩放");

    if (!open_mobile_map(ctx)) {
        petit::detail::emit_err(ctx, "打开移动端大地图失败或已停止");
        return false;
    }
    MapCloseGuard close_guard(ctx, true);

    if (!ensure_min_map_zoom(ctx, cfg.assume_min_zoom, cfg.manual_zoom_grace_s, cfg.pinch_steps)) {
        petit::detail::emit_warn(ctx, "地图缩放阶段已中止");
        return false;
    }

    CalibrationData calib{};
    sanitize_calibration(calib);
    auto sweep_res = (sweep_mode == "fixed_grid")
                         ? nav::detail::capture_fixed_serpentine_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                                                       cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                                                       calib.self_player_name)
                         : nav::detail::capture_adaptive_ocean_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                                                     cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                                                     calib.self_player_name);
    if (!sweep_res.ok()) {
        petit::detail::emit_err(ctx, "扫图失败：" + sweep_res.error);
        return false;
    }

    const Image& center_frame = sweep_res.value.center_frame;
    const std::string planet_name = ocr_planet_name(ctx, center_frame.view(), cfg.fallback_island_name);
    const std::string dhash_hex = dhash64_to_hex(compute_dhash64(center_frame.view()));
    const std::string fp_id = make_island_id(planet_name, dhash_hex);
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);

    // 优先高通边缘/外观复用同岛既有目录（防换季/改建产生重复岛屿目录并丢失用户框选）。
    std::string island_id = fp_id;
    if (const auto reused = locate_cached_island(pi_root, {}, fp_id, center_frame.view(), 0.78, planet_name);
        reused.has_value()) {
        island_id = reused->first;
    }
    auto dir_res = island_dir_path(pi_root, island_id);
    if (!dir_res.ok()) {
        petit::detail::emit_err(ctx, dir_res.error);
        return false;
    }
    const std::filesystem::path island_dir = dir_res.value;

    std::optional<PlayerArrowHit> center_arrow;
    {
        const auto loc = locate_player_adaptive(center_frame.view(), make_name_ocr_cb(ctx), make_full_ocr_cb(ctx),
                                                calib.self_player_name, planet_name, calib.arrow_foot_offset_px);
        if (loc.found) {
            if (calib.self_player_name.empty() && !loc.player.matched_name.empty()) {
                calib.self_player_name = loc.player.matched_name;
            }
            center_arrow = loc.player;
            center_arrow->matched_name.clear();
        }
    }

    // 扫图与中心定位完成后立刻关闭地图浮层，再执行离线拼接、对象检测与多速度平地标定。
    close_guard.close_now();

    bool used_spherical = false;
    auto stitch_res = nav::detail::stitch_island_tiles_with_retry(
        sweep_res.value.tiles, cfg.overlap_ratio, cfg.top_inset_ratio, cfg.use_spherical_unwarp, &used_spherical);
    if (!stitch_res.ok()) {
        petit::detail::emit_err(ctx, "全景拼接失败（已拒绝覆盖旧缓存）：" + stitch_res.error);
        return false;
    }

    IslandMeta meta{};
    meta.island_id = island_id;
    meta.display_name = planet_name;
    meta.center_dhash = dhash_hex;
    meta.tile_size_px = cfg.tile_size_px;
    meta.origin_px_x = 0.0;
    meta.origin_px_y = 0.0;
    meta.pano_w = stitch_res.value.panorama_bgr.width();
    meta.pano_h = stitch_res.value.panorama_bgr.height();
    meta.use_spherical_unwarp = used_spherical;
    meta.grid_w = std::max(1, static_cast<int>(std::ceil(meta.pano_w / meta.tile_size_px)));
    meta.grid_h = std::max(1, static_cast<int>(std::ceil(meta.pano_h / meta.tile_size_px)));
    meta.h_rect = default_mobile_map_homography(center_frame.width(), center_frame.height(), cfg.top_inset_ratio);
    meta.updated_at = current_epoch_sec();

    // 将单帧屏幕像素中心玩家位姿统一投影配准到刚建好的全景画布坐标系，再供标定与 minimap_state 使用。
    if (center_arrow.has_value()) {
        center_arrow = project_map_hit_to_pano_px(
            center_frame.view(), *center_arrow, stitch_res.value.panorama_bgr.view(), meta);
    }

    const auto detector = make_voxel_object_detector(resolve_optional_voxel_model(ctx.resolver));
    auto det_res = detector.detect(stitch_res.value.panorama_bgr.view(), meta);
    if (!det_res.ok()) {
        petit::detail::emit_err(ctx, "体素对象检测失败：" + det_res.error);
        return false;
    }

    auto objects = std::move(det_res.value.objects);
    if (is_degenerate_island_cache(meta, objects, stitch_res.value.stitched_count)) {
        petit::detail::emit_err(ctx, "检测到退化单帧残图（零树木或异常尺寸），已拒绝覆盖岛屿缓存");
        return false;
    }

    WeightedTraversableGrid wgrid(det_res.value.grid);
    int tree_count = 0;
    int fruit_count = 0;
    for (auto& obj : objects) {
        if (obj.species == "fruit" || obj.species == "plain") {
            ++tree_count;
            if (obj.species == "fruit") ++fruit_count;
            if (const auto spot = select_approach_xy(wgrid, obj); spot.has_value()) {
                obj.approach_x = spot->x;
                obj.approach_y = spot->y;
                obj.face_yaw_deg = spot->face_yaw_deg;
            }
        }
    }

    if (cfg.run_auto_calibration && center_arrow.has_value() && !ctx.should_stop()) {
        nav::detail::run_multi_speed_flat_calibration(ctx, wgrid, meta, objects, *center_arrow, calib,
                                                      cfg.assume_min_zoom, cfg.manual_zoom_grace_s,
                                                      stitch_res.value.panorama_bgr.view());
    }
    sanitize_calibration(calib);

    UserMapOverrides ov{};
    ov.schema_version = 1;
    ov.revision = 1;
    ov.island_id = island_id;
    ov.zone_mode = "include_only_if_nonempty";
    if (cfg.preserve_overrides) {
        if (auto prev_ov = load_user_overrides(island_dir / "user_overrides.json"); prev_ov.ok()) {
            ov = std::move(prev_ov.value);
            ov.island_id = island_id;
        }
    }

    auto sp = save_png_file(island_dir / "pano_rect.png", stitch_res.value.panorama_bgr.view());
    (void)save_png_file(island_dir / "center_thumb.png", center_frame.view());
    auto sm = save_island_meta(island_dir / "pano_meta.json", meta);
    auto sg = save_grid_bin(island_dir / "grid.bin", wgrid.data(), true);
    auto so = save_map_objects(island_dir / "objects.json", objects);
    auto sc = save_calibration(island_dir / "calibration.json", calib);
    auto su = save_user_overrides(island_dir / "user_overrides.json", ov);
    if (!sp.ok() || !sm.ok() || !sg.ok() || !so.ok() || !sc.ok() || !su.ok()) {
        petit::detail::emit_err(ctx, "写入岛屿缓存文件失败");
        return false;
    }

    MinimapStateSnapshot snap{};
    snap.island_id = island_id;
    snap.revision = ov.revision;
    snap.targets_total = tree_count;
    snap.targets_done = 0;
    snap.pano_w = meta.pano_w;
    snap.pano_h = meta.pano_h;
    snap.pano_updated_at = meta.updated_at;
    snap.phase = "ready";
    snap.status = "ready";
    snap.updated_at_ms = current_epoch_ms();
    if (center_arrow.has_value()) {
        const Vec2d pt = meta.px_to_tile(center_arrow->foot_px.x, center_arrow->foot_px.y);
        snap.player_x = pt.x;
        snap.player_y = pt.y;
        snap.player_yaw_deg = center_arrow->yaw_deg;
    }
    (void)save_minimap_state(island_dir / "minimap_state.json", snap);

    const std::string opaque_tag = make_opaque_island_tag(island_id);
    const double elapsed = std::max(1e-3, ctx.clock->now_s() - t0);
    emit_nav_metric(ctx, opaque_tag, ov.revision, tree_count, 0,
                    static_cast<int>(ov.include_zones.size() + ov.exclude_zones.size()),
                    0.15, 1, static_cast<double>(stitch_res.value.stitched_count) / elapsed);
    petit::detail::emit_ok(ctx, "岛屿地图初始化完成：key=" + opaque_tag +
                                    "，网格 " + std::to_string(sweep_res.value.eff_rows) + "x" +
                                    std::to_string(sweep_res.value.eff_cols) +
                                    "，尺寸 " + std::to_string(meta.pano_w) + "x" + std::to_string(meta.pano_h) +
                                    "，树木 " + std::to_string(tree_count) + "（果树 " +
                                    std::to_string(fruit_count) + "），平均 NCC=" +
                                    std::to_string(stitch_res.value.mean_pair_ncc));
    return true;
}

bool run_island_map_update(TaskContext& ctx) {
    return run_island_map_update(ctx, nav::IslandMapUpdateConfig{});
}

bool run_island_map_update(TaskContext& ctx, const nav::IslandMapUpdateConfig& cfg) {
    using namespace nav;
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper) {
        petit::detail::emit_err(ctx, "岛屿地图更新失败：TaskContext 缺少核心依赖");
        return false;
    }
    const double t0 = ctx.clock->now_s();
    const std::filesystem::path pi_root = resolve_pi_root(ctx, cfg.pi_root);
    const std::string sweep_mode = normalize_sweep_mode(cfg.sweep_mode);

    if (!open_mobile_map(ctx)) {
        petit::detail::emit_err(ctx, "打开移动端大地图失败或已停止");
        return false;
    }
    MapCloseGuard close_guard(ctx, true);

    if (!ensure_min_map_zoom(ctx, cfg.assume_min_zoom, cfg.manual_zoom_grace_s, cfg.pinch_steps)) {
        return false;
    }

    CalibrationData calib{};
    auto sweep_res = (sweep_mode == "fixed_grid")
                         ? nav::detail::capture_fixed_serpentine_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                                                       cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                                                       calib.self_player_name)
                         : nav::detail::capture_adaptive_ocean_tiles(ctx, cfg.grid_cols, cfg.grid_rows,
                                                                     cfg.overlap_ratio, calib.arrow_foot_offset_px,
                                                                     calib.self_player_name);
    close_guard.close_now();
    if (!sweep_res.ok()) {
        petit::detail::emit_err(ctx, "增量扫图失败：" + sweep_res.error);
        return false;
    }

    const Image& center_frame = sweep_res.value.center_frame;
    const std::string planet_name = ocr_planet_name(ctx, center_frame.view(), "island");
    const std::string dhash_hex = dhash64_to_hex(compute_dhash64(center_frame.view()));
    const std::string fp_id = make_island_id(planet_name, dhash_hex);
    const auto matched = locate_cached_island(pi_root, cfg.island_id, fp_id,
                                              center_frame.view(), 0.78, planet_name);
    if (!matched.has_value()) {
        petit::detail::emit_err(ctx, "未找到可更新的岛屿缓存，请先执行 PetitIslandMapInit");
        return false;
    }
    const std::string island_id = matched->first;
    auto dir_res = island_dir_path(pi_root, island_id);
    if (!dir_res.ok()) {
        petit::detail::emit_err(ctx, dir_res.error);
        return false;
    }
    const std::filesystem::path island_dir = dir_res.value;

    auto prev_meta_res = load_island_meta(island_dir / "pano_meta.json");
    auto prev_objs_res = load_map_objects(island_dir / "objects.json");
    const double tile_px = prev_meta_res.ok() ? prev_meta_res.value.tile_size_px : cfg.tile_size_px;

    bool used_spherical = false;
    auto stitch_res = nav::detail::stitch_island_tiles_with_retry(
        sweep_res.value.tiles, cfg.overlap_ratio, cfg.top_inset_ratio, cfg.use_spherical_unwarp, &used_spherical);
    if (!stitch_res.ok()) {
        petit::detail::emit_err(ctx, "增量拼接失败（旧缓存完好未覆盖）：" + stitch_res.error);
        return false;
    }

    // 与旧全景配准并将新全景重采样回旧画布坐标系，确保与既有 user_overrides.json 零坐标系撕裂；
    // 初始局部配准失败时先以同态高通全图粗搜重试 1 次，若仍失败则拒绝覆盖旧缓存。
    Image aligned_pano = std::move(stitch_res.value.panorama_bgr);
    bool aligned_to_prev = false;
    if (auto prev_pano = load_png_file(island_dir / "pano_rect.png"); prev_pano.ok() && !prev_pano.value.empty()) {
        const int search_rad = std::clamp(static_cast<int>(std::ceil(tile_px * 1.25)), 24, 64);
        auto reg = register_tile_pair(prev_pano.value.view(), aligned_pano.view(), {0.0, 0.0}, search_rad);
        if (!reg.ok || reg.ncc < 0.35) {
            if (const auto coarse = estimate_coarse_highpass_shift(prev_pano.value.view(), aligned_pano.view());
                coarse.has_value()) {
                reg = register_tile_pair(prev_pano.value.view(), aligned_pano.view(), *coarse, search_rad);
            }
        }
        if (!reg.ok || reg.ncc < 0.35 || tile_px <= 1e-6) {
            petit::detail::emit_err(
                ctx, "增量更新与旧全景配准失败（NCC=" + std::to_string(reg.ncc) +
                         "，已拒绝覆盖旧缓存以保护既有 user_overrides 坐标系）");
            return false;
        }
        aligned_pano = nav::detail::align_panorama_to_prev_frame(
            prev_pano.value.view(), aligned_pano.view(), reg.dx, reg.dy);
        aligned_to_prev = true;
    }

    IslandMeta meta = prev_meta_res.ok() ? prev_meta_res.value : IslandMeta{};
    meta.island_id = island_id;
    meta.center_dhash = dhash_hex;
    meta.tile_size_px = tile_px;
    meta.pano_w = aligned_pano.width();
    meta.pano_h = aligned_pano.height();
    if (!aligned_to_prev) {
        meta.use_spherical_unwarp = used_spherical;
    }
    if (!aligned_to_prev || meta.grid_w <= 0 || meta.grid_h <= 0) {
        meta.grid_w = std::max(1, static_cast<int>(std::ceil(meta.pano_w / tile_px)));
        meta.grid_h = std::max(1, static_cast<int>(std::ceil(meta.pano_h / tile_px)));
    }
    meta.updated_at = current_epoch_sec();

    const auto detector = make_voxel_object_detector(resolve_optional_voxel_model(ctx.resolver));
    auto det_res = detector.detect(aligned_pano.view(), meta);
    if (!det_res.ok()) {
        petit::detail::emit_err(ctx, "增量对象检测失败：" + det_res.error);
        return false;
    }

    const std::vector<MapObject> prev_objs = prev_objs_res.ok() ? prev_objs_res.value : std::vector<MapObject>{};
    auto merged = merge_incremental_objects(prev_objs, det_res.value.objects, {0.0, 0.0}, cfg.fruit_match_radius_tiles);
    if (is_degenerate_island_cache(meta, merged, stitch_res.value.stitched_count)) {
        petit::detail::emit_err(ctx, "增量更新检测到退化残图，已拒绝覆盖旧缓存");
        return false;
    }

    WeightedTraversableGrid wgrid(det_res.value.grid);
    int active_trees = 0;
    int preserved_shaken_fruits = 0;
    for (auto& obj : merged) {
        if (!obj.removed && (obj.species == "fruit" || obj.species == "plain")) {
            ++active_trees;
            if (obj.species == "fruit" && !obj.has_fruit_now) ++preserved_shaken_fruits;
            if (const auto spot = select_approach_xy(wgrid, obj); spot.has_value()) {
                obj.approach_x = spot->x;
                obj.approach_y = spot->y;
                obj.face_yaw_deg = spot->face_yaw_deg;
            }
        }
    }

    // 保留已有 user_overrides.json 与 calibration.json，绝不覆盖用户手动排除/框选！
    auto sp = save_png_file(island_dir / "pano_rect.png", aligned_pano.view());
    (void)save_png_file(island_dir / "center_thumb.png", center_frame.view());
    auto sm = save_island_meta(island_dir / "pano_meta.json", meta);
    auto sg = save_grid_bin(island_dir / "grid.bin", wgrid.data(), true);
    auto so = save_map_objects(island_dir / "objects.json", merged);
    if (!sp.ok() || !sm.ok() || !sg.ok() || !so.ok()) {
        petit::detail::emit_err(ctx, "增量更新写盘失败");
        return false;
    }

    std::int64_t rev = 0;
    int zones = 0;
    if (auto ov = load_user_overrides(island_dir / "user_overrides.json"); ov.ok()) {
        rev = ov.value.revision;
        zones = static_cast<int>(ov.value.include_zones.size() + ov.value.exclude_zones.size());
    }

    // 立即发布 phase="ready" + 新 pano_updated_at，触发 Android PanoCacheTracker 热重载全景。
    MinimapStateSnapshot snap{};
    snap.island_id = island_id;
    snap.revision = rev;
    snap.targets_total = active_trees;
    snap.pano_w = meta.pano_w;
    snap.pano_h = meta.pano_h;
    snap.pano_updated_at = meta.updated_at;
    snap.phase = "ready";
    snap.status = "ready";
    snap.updated_at_ms = current_epoch_ms();
    (void)save_minimap_state(island_dir / "minimap_state.json", snap);

    const std::string opaque_tag = make_opaque_island_tag(island_id);
    const double elapsed = std::max(1e-3, ctx.clock->now_s() - t0);
    emit_nav_metric(ctx, opaque_tag, rev, active_trees, 0, zones, 0.15, 1,
                    static_cast<double>(stitch_res.value.stitched_count) / elapsed);
    petit::detail::emit_ok(ctx, "岛屿地图更新完成：key=" + opaque_tag + "，有效树木 " +
                                    std::to_string(active_trees) + "，保留已摇果树 " +
                                    std::to_string(preserved_shaken_fruits) + " 棵");
    return true;
}

std::string nav_probe_detect_json(const ImageView& img, const std::string& mode) {
    using namespace nav;
    JsonValue root = JsonValue::object();
    if (img.empty()) {
        root.set("ok", false);
        root.set("error", "empty image");
        return root.dump();
    }
    root.set("ok", true);
    root.set("mode", mode);
    root.set("width", img.width());
    root.set("height", img.height());

    const bool want_all = (mode.empty() || mode == "all");
    if (want_all || mode == "dhash") {
        root.set("dhash64", dhash64_to_hex(compute_dhash64(img)));
    }
    if (want_all || mode == "arrow") {
        const auto arrows = detect_all_map_player_arrows(img);
        JsonValue arr = JsonValue::array();
        for (const auto& a : arrows) {
            JsonValue item = JsonValue::object();
            item.set("cx", a.centroid_px.x);
            item.set("cy", a.centroid_px.y);
            item.set("foot_x", a.foot_px.x);
            item.set("foot_y", a.foot_px.y);
            item.set("yaw_deg", a.yaw_deg);
            item.set("confidence", a.confidence);
            item.set("area_px", a.area_px);
            arr.push_back(std::move(item));
        }
        root.set("arrows", std::move(arr));
    }
    if (want_all || mode == "objects") {
        IslandMeta meta{};
        meta.tile_size_px = 32.0;
        meta.pano_w = img.width();
        meta.pano_h = img.height();
        std::error_code cwd_ec;
        const auto cwd = std::filesystem::current_path(cwd_ec);
        const auto env_resolver = ResourceResolver::from_environment(
            cwd_ec ? std::filesystem::path(".") : cwd);
        const auto det = make_voxel_object_detector(resolve_optional_voxel_model(&env_resolver));
        const auto r = det.detect(img, meta);
        if (r.ok()) {
            JsonValue oarr = JsonValue::array();
            for (const auto& o : r.value.objects) {
                JsonValue item = JsonValue::object();
                item.set("id", o.id);
                item.set("species", o.species);
                item.set("has_fruit_now", o.has_fruit_now);
                item.set("x", o.x);
                item.set("y", o.y);
                item.set("dot_count", o.dot_count);
                item.set("confidence", o.confidence);
                oarr.push_back(std::move(item));
            }
            root.set("objects", std::move(oarr));
            root.set("grid_w", r.value.grid.width);
            root.set("grid_h", r.value.grid.height);
        } else {
            root.set("ok", false);
            root.set("error", r.error);
        }
    }
    return root.dump();
}

} // namespace petit
