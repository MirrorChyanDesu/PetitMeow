#include "petit/nav/nav_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>

#include "petit/json_lite.hpp"
#include "petit/nav/homography_stitch.hpp"
#include "petit/nav/spherical_stitch.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/png_loader.hpp"
#include "../task_internal.hpp"

namespace petit::nav {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxSessionAnchors = 512;
constexpr double kMobilePhoneCloseX = 80.0;
constexpr double kMobilePhoneCloseY = 69.0;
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

// 移动端大地图入口：phone_button (62,34) -> 滚动 -> map (282,570) 等待 settle_s。严禁发送 keyevent 4！
bool open_mobile_map(TaskContext& ctx, double settle_s) {
    if (!ctx.frames || !ctx.touch || !ctx.clock || !ctx.mapper || ctx.should_stop()) return false;
    const Point phone_pt = ctx.mapper->has_point("phone_button")
                               ? ctx.mapper->point("phone_button")
                               : petit::detail::map_pt_720(*ctx.mapper, kMobilePhoneBtnX, kMobilePhoneBtnY);
    if (!ctx.touch->click(phone_pt.x, phone_pt.y)) return false;

    auto dismiss_phone_on_stop = [&]() {
        const Point close_phone = petit::detail::map_pt_720(*ctx.mapper, kMobilePhoneCloseX, kMobilePhoneCloseY);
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
        return petit::detail::find_ocr_roi(ctx, cap.value.view(), ctx.mapper->roi("phone_apps"),
                                           {"地图", "星球地图", "岛屿地图"});
    };

    std::optional<OcrHit> map_hit = find_map_app();
    if (ctx.should_stop()) {
        dismiss_phone_on_stop();
        return false;
    }
    if (!map_hit.has_value()) {
        const Point s_from = petit::detail::map_pt_720(*ctx.mapper, 320.0, 500.0);
        const Point s_to = petit::detail::map_pt_720(*ctx.mapper, 320.0, 220.0);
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

    petit::detail::click_hit_or(ctx, map_hit, petit::detail::map_pt_720(*ctx.mapper, kMobileMapAppX, kMobileMapAppY));
    sleep_interruptible(ctx, std::clamp(settle_s, 0.05, 8.0));
    if (ctx.should_stop()) {
        (void)close_mobile_map(ctx);
        return false;
    }
    return true;
}

// 关闭大地图：严格点击右上角 X (1212, 46)，严禁使用 keyevent 4！
bool close_mobile_map(TaskContext& ctx, double settle_s) {
    if (!ctx.touch || !ctx.mapper || !ctx.clock) return false;
    const Point close_pt = petit::detail::map_pt_720(*ctx.mapper, kMobileMapCloseX, kMobileMapCloseY);
    const bool clicked = ctx.touch->click(close_pt.x, close_pt.y);
    sleep_interruptible(ctx, std::clamp(settle_s, 0.05, 4.0));
    return clicked;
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
        const Point a0 = petit::detail::map_pt_720(*ctx.mapper, 400.0, 230.0);
        const Point b0 = petit::detail::map_pt_720(*ctx.mapper, 880.0, 490.0);
        const Point a1 = petit::detail::map_pt_720(*ctx.mapper, 600.0, 340.0);
        const Point b1 = petit::detail::map_pt_720(*ctx.mapper, 680.0, 380.0);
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
        petit::detail::emit_warn(ctx, "无障碍单指模式不支持双指捏合缩放，已按 assume_min_zoom=true 假定地图处于最小档继续");
        return true;
    }
    const double grace = std::clamp(manual_zoom_grace_s, 0.0, 30.0);
    petit::detail::emit_warn(ctx, "无障碍单指模式不支持双指捏合，请在 " +
                                      std::to_string(static_cast<int>(std::lround(grace))) +
                                      "s 内手动双指将大地图缩至最小档（也可开启 assume_min_zoom 跳过等待）");
    sleep_interruptible(ctx, grace);
    return !ctx.should_stop();
}

std::string ocr_planet_name(TaskContext& ctx, const ImageView& map_frame, std::string_view fallback) {
    if (!ctx.ocr || !ctx.mapper || map_frame.empty()) return std::string(fallback);
    const Rect title_roi = petit::detail::map_720(*ctx.mapper, 28.0, 16.0, 360.0, 72.0);
    for (const auto& h : petit::detail::ocr_roi(ctx, map_frame, title_roi)) {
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

FullOcrCallback make_full_ocr_cb(TaskContext& ctx) {
    if (!ctx.ocr) return {};
    return [&ctx](const ImageView& frame, const Rect& roi) -> std::vector<OcrHit> {
        return ctx.ocr->recognize(frame, roi.clamped(frame.width(), frame.height()));
    };
}

std::optional<std::pair<std::string, double>> locate_cached_island(
    const fs::path& pi_root,
    std::string_view preferred_id,
    std::string_view fingerprint_id,
    const ImageView& center_frame,
    double match_ncc_thresh,
    std::string_view planet_name) {
    auto try_direct = [&](std::string_view id) -> std::optional<std::pair<std::string, double>> {
        if (id.empty() || !is_safe_island_id(id)) return std::nullopt;
        const auto dir = island_dir_path(pi_root, id);
        std::error_code ec;
        if (!dir.ok() || !fs::exists(dir.value / "pano_meta.json", ec)) return std::nullopt;
        double ncc = 1.0;
        if (!center_frame.empty()) {
            const fs::path thumb_p = dir.value / "center_thumb.png";
            const fs::path pano_p = dir.value / "pano_rect.png";
            if (fs::exists(thumb_p, ec)) {
                if (auto p = load_png_file(thumb_p); p.ok()) {
                    ncc = std::max(compute_center_frame_ncc(center_frame, p.value.view()),
                                   compute_highpass_center_ncc(center_frame, p.value.view()));
                }
            } else if (fs::exists(pano_p, ec)) {
                if (auto p = load_png_file(pano_p); p.ok()) {
                    ncc = std::max(compute_center_frame_ncc(center_frame, p.value.view()),
                                   compute_highpass_center_ncc(center_frame, p.value.view()));
                }
            }
        }
        return std::make_pair(std::string(id), ncc);
    };

    if (auto direct = try_direct(preferred_id); direct.has_value()) return direct;
    if (auto fp = try_direct(fingerprint_id); fp.has_value()) return fp;
    if (center_frame.empty()) return std::nullopt;

    // 优先使用去暗角对数同态高通 + dHash + 唯一同名降阈联合岛屿匹配（抗季节/光照/径向暗角）。
    std::vector<IslandMatchCandidate> hp_cands;
    std::vector<std::pair<std::string, Image>> ncc_cands;
    for (const auto& id : list_cached_island_ids(pi_root)) {
        const auto dir = island_dir_path(pi_root, id);
        if (!dir.ok()) continue;
        IslandMatchCandidate cand{};
        cand.island_id = id;
        if (auto mr = load_island_meta(dir.value / "pano_meta.json"); mr.ok()) {
            cand.display_name = mr.value.display_name;
            cand.center_dhash = mr.value.center_dhash;
        }
        std::error_code ec;
        if (fs::exists(dir.value / "center_thumb.png", ec)) {
            if (auto t = load_png_file(dir.value / "center_thumb.png"); t.ok()) {
                cand.center_thumb = std::move(t.value);
            }
        }
        if (fs::exists(dir.value / "pano_rect.png", ec)) {
            if (auto p = load_png_file(dir.value / "pano_rect.png"); p.ok()) {
                ncc_cands.emplace_back(id, p.value);
                cand.pano_image = std::move(p.value);
            }
        }
        hp_cands.push_back(std::move(cand));
    }

    HighpassIslandMatchOptions hp_opt{};
    hp_opt.ncc_thresh = std::min(0.58, match_ncc_thresh);
    if (auto hp = match_existing_island_id_highpass(center_frame, planet_name, hp_cands, hp_opt); hp.has_value()) {
        return hp;
    }
    return match_cached_island_by_ncc(center_frame, ncc_cands, match_ncc_thresh);
}

namespace {

struct HighpassMatchHit {
    bool ok = false;
    double ox = 0.0;
    double oy = 0.0;
    double ncc = -1.0;
};

// 在浮点同态高通图 src(sw x sh) 的子窗 [rx0, rx0+rw) x [ry0, ry0+rh) 内匹配模板 tpl(tw x th)。
HighpassMatchHit match_highpass_subwindow(const std::vector<float>& src_hp,
                                          const std::vector<float>& src_vf,
                                          int sw,
                                          int sh,
                                          const std::vector<float>& tpl_hp,
                                          int tw,
                                          int th,
                                          int rx0,
                                          int ry0,
                                          int rw,
                                          int rh,
                                          double min_cov = 0.25) {
    HighpassMatchHit out{};
    if (tw <= 0 || th <= 0 || sw < tw || sh < th) return out;
    rx0 = std::clamp(rx0, 0, sw - tw);
    ry0 = std::clamp(ry0, 0, sh - th);
    rw = std::clamp(rw, tw, sw - rx0);
    rh = std::clamp(rh, th, sh - ry0);

    std::vector<float> sub_hp(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
    std::vector<float> sub_vf(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
    for (int y = 0; y < rh; ++y) {
        const auto s_off = static_cast<std::size_t>(ry0 + y) * static_cast<std::size_t>(sw) +
                           static_cast<std::size_t>(rx0);
        const auto d_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(rw);
        std::copy_n(src_hp.data() + s_off, static_cast<std::size_t>(rw), sub_hp.data() + d_off);
        std::copy_n(src_vf.data() + s_off, static_cast<std::size_t>(rw), sub_vf.data() + d_off);
    }

    int mw = 0, mh = 0;
    const auto resp = detail::match_template_ccoeff_normed_f32(
        sub_hp.data(), rw, rh, tpl_hp.data(), tw, th, &mw, &mh);
    if (resp.empty() || mw <= 0 || mh <= 0) return out;

    const auto win_ok = detail::valid_template_window_mask(
        sub_hp.data(), sub_vf.data(), rw, rh, tw, th, min_cov, 2e-4);
    const bool use_mask = (win_ok.size() == resp.size());

    int bx = -1, by = -1;
    double best = -2.0;
    for (int y = 0; y < mh; ++y) {
        const auto roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(mw);
        for (int x = 0; x < mw; ++x) {
            const std::size_t idx = roff + static_cast<std::size_t>(x);
            if (use_mask && win_ok[idx] == 0) continue;
            const double v = static_cast<double>(resp[idx]);
            if (std::isfinite(v) && v > best) {
                best = v;
                bx = x;
                by = y;
            }
        }
    }
    if (bx < 0 && mw == 1 && mh == 1 && std::isfinite(resp[0])) {
        bx = 0;
        by = 0;
        best = static_cast<double>(resp[0]);
    }
    if (bx < 0) return out;

    double sub_x = 0.0, sub_y = 0.0;
    if (bx > 0 && bx + 1 < mw) {
        const double l = resp[static_cast<std::size_t>(by * mw + bx - 1)];
        const double c = resp[static_cast<std::size_t>(by * mw + bx)];
        const double r = resp[static_cast<std::size_t>(by * mw + bx + 1)];
        const double denom = l - 2.0 * c + r;
        if (std::abs(denom) > 1e-6) sub_x = std::clamp(0.5 * (l - r) / denom, -0.5, 0.5);
    }
    if (by > 0 && by + 1 < mh) {
        const double u = resp[static_cast<std::size_t>((by - 1) * mw + bx)];
        const double c = resp[static_cast<std::size_t>(by * mw + bx)];
        const double d = resp[static_cast<std::size_t>((by + 1) * mw + bx)];
        const double denom = u - 2.0 * c + d;
        if (std::abs(denom) > 1e-6) sub_y = std::clamp(0.5 * (u - d) / denom, -0.5, 0.5);
    }

    out.ok = true;
    out.ox = static_cast<double>(rx0 + bx) + sub_x;
    out.oy = static_cast<double>(ry0 + by) + sub_y;
    out.ncc = best;
    return out;
}

std::vector<float> build_nonblack_valid_f32(const ImageView& bgr) {
    const int w = bgr.width(), h = bgr.height(), ch = bgr.channels();
    std::vector<float> vf(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0.0f);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = bgr.row(y);
        const auto roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = row + static_cast<std::size_t>(x) * static_cast<std::size_t>(ch);
            std::uint8_t mx = 0;
            for (int k = 0; k < ch; ++k) mx = std::max(mx, p[k]);
            vf[roff + static_cast<std::size_t>(x)] = (mx > 4u) ? 1.0f : 0.0f;
        }
    }
    return vf;
}

} // namespace

std::optional<PlayerArrowHit> project_map_hit_to_pano_px(const ImageView& frame_bgr,
                                                         const PlayerArrowHit& screen_hit,
                                                         const ImageView& pano_bgr,
                                                         const IslandMeta& meta,
                                                         std::optional<Vec2d> predicted_pano_px,
                                                         double* out_reg_ncc) {
    if (out_reg_ncc != nullptr) *out_reg_ncc = 0.0;
    if (frame_bgr.empty() || frame_bgr.width() < 16 || frame_bgr.height() < 16) {
        return std::nullopt;
    }

    Image frame_owned;
    ImageView frame_view = frame_bgr;
    if (frame_bgr.channels() != 3) {
        frame_owned = to_bgr24(frame_bgr);
        frame_view = frame_owned.view();
    }
    const int fw = frame_view.width();
    const int fh = frame_view.height();
    const bool do_unwarp = meta.use_spherical_unwarp && (std::min(fw, fh) >= 256);

    PlayerArrowHit out_hit = screen_hit;
    Image strip_owned;
    ImageView strip_view = frame_view;
    Image strip_vm;

    if (do_unwarp) {
        const SphericalUnwarpSpec spec{};
        const SphericalRemapLut lut = build_spherical_remap_lut(fw, fh, spec);
        if (lut.empty()) return std::nullopt;
        strip_owned = unwarp_spherical_bgr(frame_view, lut, &strip_vm);
        strip_view = strip_owned.view();

        const auto p_foot = project_frame_pt_to_unwarped(screen_hit.foot_px.x, screen_hit.foot_px.y, lut, spec);
        if (!p_foot.has_value()) return std::nullopt;
        const auto p_cent = project_frame_pt_to_unwarped(screen_hit.centroid_px.x, screen_hit.centroid_px.y, lut, spec);
        const auto p_apex = project_frame_pt_to_unwarped(screen_hit.apex_px.x, screen_hit.apex_px.y, lut, spec);
        out_hit.foot_px = *p_foot;
        out_hit.centroid_px = p_cent.value_or(*p_foot);
        out_hit.apex_px = p_apex.value_or(out_hit.centroid_px);
        if (!screen_hit.bbox_px.empty()) {
            const auto b0 = project_frame_pt_to_unwarped(screen_hit.bbox_px.x, screen_hit.bbox_px.y, lut, spec);
            const auto b1 = project_frame_pt_to_unwarped(screen_hit.bbox_px.right(), screen_hit.bbox_px.bottom(), lut, spec);
            if (b0.has_value() && b1.has_value()) {
                const int bx0 = static_cast<int>(std::floor(std::min(b0->x, b1->x)));
                const int by0 = static_cast<int>(std::floor(std::min(b0->y, b1->y)));
                const int bx1 = static_cast<int>(std::ceil(std::max(b0->x, b1->x)));
                const int by1 = static_cast<int>(std::ceil(std::max(b0->y, b1->y)));
                out_hit.bbox_px = {bx0, by0, std::max(1, bx1 - bx0), std::max(1, by1 - by0)};
            }
        }
    }

    const int sw = strip_view.width();
    const int sh = strip_view.height();

    // 无全景图或未展平且同尺寸单帧合成缓存：零偏移直通兼容。
    if (pano_bgr.empty()) {
        if (out_reg_ncc != nullptr) *out_reg_ncc = 1.0;
        return out_hit;
    }
    Image pano_owned;
    ImageView pano_view = pano_bgr;
    if (pano_bgr.channels() != 3) {
        pano_owned = to_bgr24(pano_bgr);
        pano_view = pano_owned.view();
    }
    const int pw = pano_view.width();
    const int ph = pano_view.height();
    if (!do_unwarp && pw == sw && ph == sh) {
        if (out_reg_ncc != nullptr) *out_reg_ncc = 1.0;
        return out_hit;
    }

    double ox = 0.0;
    double oy = 0.0;
    double best_ncc = -1.0;

    if (pw < sw || ph < sh) {
        const auto reg = register_tile_pair(pano_view, strip_view, {0.0, 0.0}, 32);
        if (!reg.ok || reg.ncc < 0.25) return std::nullopt;
        ox = reg.dx;
        oy = reg.dy;
        best_ncc = reg.ncc;
    } else {
        auto hp_strip = compute_homomorphic_highpass(strip_view);
        const auto hp_pano = compute_homomorphic_highpass(pano_view);
        if (hp_strip.empty() || hp_pano.empty()) return std::nullopt;

        // 屏蔽动态标签、球面无效边角及当前玩家自身框，防止移动后的玩家箭头干扰模板相关。
        const Image dyn = build_dynamic_label_mask(strip_view);
        const Rect arrow_pad = Rect{
            static_cast<int>(std::floor(out_hit.centroid_px.x)) - 28,
            static_cast<int>(std::floor(out_hit.centroid_px.y)) - 42,
            56,
            68,
        }.clamped(sw, sh);
        for (int y = 0; y < sh; ++y) {
            const std::uint8_t* dr = dyn.empty() ? nullptr : dyn.row(y);
            const std::uint8_t* vr = strip_vm.empty() ? nullptr : strip_vm.row(y);
            const auto roff = static_cast<std::size_t>(y) * static_cast<std::size_t>(sw);
            for (int x = 0; x < sw; ++x) {
                const bool in_arrow = (x >= arrow_pad.x && x < arrow_pad.right() &&
                                       y >= arrow_pad.y && y < arrow_pad.bottom());
                if (in_arrow || (dr != nullptr && dr[x] != 0) || (vr != nullptr && vr[x] == 0)) {
                    hp_strip[roff + static_cast<std::size_t>(x)] = 0.0f;
                }
            }
        }
        if (detail::buf_std_f32(hp_strip.data(), hp_strip.size()) < 1e-3 ||
            detail::buf_std_f32(hp_pano.data(), hp_pano.size()) < 1e-3) {
            return std::nullopt;
        }

        const auto pano_vf = build_nonblack_valid_f32(pano_view);
        const double ds = (std::max(sw, sh) >= 240) ? 0.5 : 1.0;
        const int dw_p = std::max(16, static_cast<int>(std::lround(pw * ds)));
        const int dh_p = std::max(16, static_cast<int>(std::lround(ph * ds)));
        const int dw_s = std::clamp(static_cast<int>(std::lround(sw * ds)), 16, dw_p);
        const int dh_s = std::clamp(static_cast<int>(std::lround(sh * ds)), 16, dh_p);

        const auto hp_pano_s = (ds < 0.99) ? detail::resize_f32_area(hp_pano.data(), pw, ph, dw_p, dh_p) : hp_pano;
        const auto vf_pano_s = (ds < 0.99) ? detail::resize_f32_area(pano_vf.data(), pw, ph, dw_p, dh_p) : pano_vf;
        const auto hp_strip_s = (ds < 0.99) ? detail::resize_f32_area(hp_strip.data(), sw, sh, dw_s, dh_s) : hp_strip;

        const double sx = static_cast<double>(dw_p) / static_cast<double>(pw);
        const double sy = static_cast<double>(dh_p) / static_cast<double>(ph);
        HighpassMatchHit hit{};

        if (predicted_pano_px.has_value()) {
            const double exp_ox_s = (predicted_pano_px->x - out_hit.foot_px.x) * sx;
            const double exp_oy_s = (predicted_pano_px->y - out_hit.foot_px.y) * sy;
            const int rad = std::max(80, std::min(dw_s, dh_s) / 2);
            const int rx0 = static_cast<int>(std::floor(exp_ox_s)) - rad;
            const int ry0 = static_cast<int>(std::floor(exp_oy_s)) - rad;
            hit = match_highpass_subwindow(hp_pano_s, vf_pano_s, dw_p, dh_p,
                                           hp_strip_s, dw_s, dh_s,
                                           rx0, ry0, dw_s + 2 * rad, dh_s + 2 * rad, 0.25);
        }
        if (!hit.ok || hit.ncc < 0.45) {
            const auto full_hit = match_highpass_subwindow(hp_pano_s, vf_pano_s, dw_p, dh_p,
                                                           hp_strip_s, dw_s, dh_s,
                                                           0, 0, dw_p, dh_p, 0.25);
            if (full_hit.ok && (!hit.ok || full_hit.ncc > hit.ncc)) {
                hit = full_hit;
            }
        }
        if (!hit.ok || hit.ncc < 0.25) return std::nullopt;

        ox = hit.ox / sx;
        oy = hit.oy / sy;
        best_ncc = hit.ncc;

        // 0.5x 粗配准后在全分辨率 ±4px 局部窗做亚像素精修，消除降采样量化误差。
        if (ds < 0.99 && pw > sw && ph > sh) {
            constexpr int kRefRad = 4;
            const int rx0 = static_cast<int>(std::lround(ox)) - kRefRad;
            const int ry0 = static_cast<int>(std::lround(oy)) - kRefRad;
            const auto fine = match_highpass_subwindow(hp_pano, pano_vf, pw, ph,
                                                       hp_strip, sw, sh,
                                                       rx0, ry0, sw + 2 * kRefRad, sh + 2 * kRefRad, 0.20);
            if (fine.ok && fine.ncc >= 0.25) {
                ox = fine.ox;
                oy = fine.oy;
                best_ncc = fine.ncc;
            }
        }
    }

    out_hit.foot_px.x += ox;
    out_hit.foot_px.y += oy;
    out_hit.centroid_px.x += ox;
    out_hit.centroid_px.y += oy;
    out_hit.apex_px.x += ox;
    out_hit.apex_px.y += oy;
    out_hit.bbox_px.x += static_cast<int>(std::lround(ox));
    out_hit.bbox_px.y += static_cast<int>(std::lround(oy));

    if (!is_projected_pt_in_valid_pano(pano_view, out_hit.foot_px)) {
        return std::nullopt;
    }
    if (out_reg_ncc != nullptr) *out_reg_ncc = best_ncc;
    return out_hit;
}

std::optional<Vec2d> estimate_coarse_highpass_shift(const ImageView& prev_pano_bgr,
                                                    const ImageView& new_pano_bgr,
                                                    double* out_ncc) {
    if (out_ncc != nullptr) *out_ncc = -1.0;
    if (prev_pano_bgr.empty() || new_pano_bgr.empty()) return std::nullopt;
    Image prev_owned, new_owned;
    ImageView prev_v = (prev_pano_bgr.channels() == 3) ? prev_pano_bgr : (prev_owned = to_bgr24(prev_pano_bgr)).view();
    ImageView new_v = (new_pano_bgr.channels() == 3) ? new_pano_bgr : (new_owned = to_bgr24(new_pano_bgr)).view();

    const int pw = prev_v.width(), ph = prev_v.height();
    const int nw = new_v.width(), nh = new_v.height();
    if (pw < 32 || ph < 32 || nw < 32 || nh < 32) return std::nullopt;

    // 从新全景中央取核心块（保证宽/高不超过旧全景 80%，留足自由平移搜索空间）。
    const int cw = std::min(nw, std::max(24, static_cast<int>(std::floor(pw * 0.78))));
    const int ch = std::min(nh, std::max(24, static_cast<int>(std::floor(ph * 0.78))));
    const int cx0 = std::max(0, (nw - cw) / 2);
    const int cy0 = std::max(0, (nh - ch) / 2);
    const ImageView tpl_v = new_v.subview({cx0, cy0, cw, ch});

    const auto hp_prev = compute_homomorphic_highpass(prev_v);
    const auto hp_tpl = compute_homomorphic_highpass(tpl_v);
    if (hp_prev.empty() || hp_tpl.empty() ||
        detail::buf_std_f32(hp_prev.data(), hp_prev.size()) < 1e-3 ||
        detail::buf_std_f32(hp_tpl.data(), hp_tpl.size()) < 1e-3) {
        return std::nullopt;
    }

    const auto prev_vf = build_nonblack_valid_f32(prev_v);
    const int max_dim = std::max(pw, ph);
    const double ds = (max_dim >= 1600) ? 0.25 : ((max_dim >= 600) ? 0.5 : 1.0);
    const int dw_p = std::max(24, static_cast<int>(std::lround(pw * ds)));
    const int dh_p = std::max(24, static_cast<int>(std::lround(ph * ds)));
    const int dw_t = std::clamp(static_cast<int>(std::lround(cw * ds)), 16, dw_p);
    const int dh_t = std::clamp(static_cast<int>(std::lround(ch * ds)), 16, dh_p);

    const auto hp_prev_s = (ds < 0.99) ? detail::resize_f32_area(hp_prev.data(), pw, ph, dw_p, dh_p) : hp_prev;
    const auto vf_prev_s = (ds < 0.99) ? detail::resize_f32_area(prev_vf.data(), pw, ph, dw_p, dh_p) : prev_vf;
    const auto hp_tpl_s = (ds < 0.99) ? detail::resize_f32_area(hp_tpl.data(), cw, ch, dw_t, dh_t) : hp_tpl;

    const auto hit = match_highpass_subwindow(hp_prev_s, vf_prev_s, dw_p, dh_p,
                                              hp_tpl_s, dw_t, dh_t, 0, 0, dw_p, dh_p, 0.25);
    if (!hit.ok || hit.ncc < 0.30) return std::nullopt;

    const double sx = static_cast<double>(dw_p) / static_cast<double>(pw);
    const double sy = static_cast<double>(dh_p) / static_cast<double>(ph);
    if (out_ncc != nullptr) *out_ncc = hit.ncc;
    return Vec2d{hit.ox / sx - static_cast<double>(cx0),
                 hit.oy / sy - static_cast<double>(cy0)};
}

std::optional<PlayerArrowHit> reprobe_player_on_map(TaskContext& ctx,
                                                    const IslandMeta& meta,
                                                    const Pose2D& predicted_pose,
                                                    const CalibrationData& calib,
                                                    bool assume_min_zoom,
                                                    double grace_s,
                                                    bool* out_map_opened,
                                                    const ImageView& pano_bgr) {
    if (out_map_opened != nullptr) *out_map_opened = false;
    if (!open_mobile_map(ctx)) return std::nullopt;
    if (out_map_opened != nullptr) *out_map_opened = true;
    MapOverlayGuard close_guard(ctx);

    if (!ensure_min_map_zoom(ctx, assume_min_zoom, grace_s, 5)) return std::nullopt;
    const auto name_cb = make_name_ocr_cb(ctx);
    const auto full_cb = make_full_ocr_cb(ctx);
    const Vec2d pred_pano_px = meta.tile_to_px(predicted_pose.x, predicted_pose.y);
    const int fw = ctx.mapper->frame_width();
    const int fh = ctx.mapper->frame_height();

    auto inspect_frame = [&](bool is_panned) -> std::pair<AdaptivePlayerLocateResult, Image> {
        auto cap = ctx.frames->capture();
        if (!cap.ok() || cap.value.empty()) return {{}, {}};
        // 仅在未拖动且单帧与全景同坐标系时传屏幕先验，避免拿全景像素与 1280x720 局部屏幕坐标错比。
        const bool same_frame_space =
            !is_panned && !meta.use_spherical_unwarp &&
            (pano_bgr.empty() || (pano_bgr.width() == cap.value.width() && pano_bgr.height() == cap.value.height()));
        const std::optional<Vec2d> screen_pred =
            same_frame_space ? std::optional<Vec2d>(pred_pano_px) : std::nullopt;
        auto res = locate_player_adaptive(cap.value.view(), name_cb, full_cb,
                                          calib.self_player_name, meta.display_name,
                                          calib.arrow_foot_offset_px, screen_pred);
        return {std::move(res), std::move(cap.value)};
    };

    auto project_found = [&](const Image& fr, const PlayerArrowHit& screen_hit) -> std::optional<PlayerArrowHit> {
        return project_map_hit_to_pano_px(fr.view(), screen_hit, pano_bgr, meta, pred_pano_px);
    };

    // 发现四向离屏小箭头时沿指示方向反向拖图追踪（防乒乓，未命中时回退原地保持后续坐标系一致）。
    auto follow_offscreen = [&](Vec2d init_dir) -> std::optional<PlayerArrowHit> {
        Vec2d cur_dir = init_dir;
        std::optional<Vec2d> prev_dir;
        std::vector<MapSwipeCmd> executed;
        for (int step = 0; step < 4 && !ctx.should_stop(); ++step) {
            if (prev_dir.has_value() && (prev_dir->x * cur_dir.x + prev_dir->y * cur_dir.y) <= -0.5) break;
            const MapSwipeCmd sw = compute_offscreen_follow_swipe(cur_dir, fw, fh);
            if (std::hypot(static_cast<double>(sw.to.x - sw.from.x),
                           static_cast<double>(sw.to.y - sw.from.y)) < 8.0) {
                break;
            }
            (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
            executed.push_back(sw);
            sleep_interruptible(ctx, 0.25);
            auto [res, fr] = inspect_frame(/*is_panned=*/true);
            if (res.found) {
                if (auto hit = project_found(fr, res.player); hit.has_value()) return hit;
            }
            if (!res.offscreen || res.offscreen_hits.empty()) break;
            prev_dir = cur_dir;
            cur_dir = res.offscreen_hits.front().dir_xy;
        }
        for (auto it = executed.rbegin(); it != executed.rend() && !ctx.should_stop(); ++it) {
            (void)ctx.touch->swipe(it->to.x, it->to.y, it->from.x, it->from.y, 260, 0);
            sleep_interruptible(ctx, 0.20);
        }
        return std::nullopt;
    };

    auto sweep = [&](const std::vector<MapSwipeCmd>& swipes, double wait_s) -> std::optional<PlayerArrowHit> {
        for (const auto& sw : swipes) {
            if (ctx.should_stop()) return std::nullopt;
            (void)ctx.touch->swipe(sw.from.x, sw.from.y, sw.to.x, sw.to.y, sw.duration_ms, 0);
            sleep_interruptible(ctx, wait_s);
            auto [res, fr] = inspect_frame(/*is_panned=*/true);
            if (res.found) {
                if (auto hit = project_found(fr, res.player); hit.has_value()) return hit;
            }
            if (res.offscreen && !res.offscreen_hits.empty()) {
                if (auto hit = follow_offscreen(res.offscreen_hits.front().dir_xy); hit.has_value()) {
                    return hit;
                }
            }
        }
        return std::nullopt;
    };

    auto [res0, fr0] = inspect_frame(/*is_panned=*/false);
    if (res0.found) {
        if (auto hit = project_found(fr0, res0.player); hit.has_value()) return hit;
    }
    if (res0.offscreen && !res0.offscreen_hits.empty()) {
        if (auto hit = follow_offscreen(res0.offscreen_hits.front().dir_xy); hit.has_value()) {
            return hit;
        }
    }

    if (auto hit = sweep(plan_directed_map_swipes({predicted_pose.x, predicted_pose.y}, meta, fw, fh), 0.30);
        hit.has_value()) {
        return hit;
    }

    const int est_rows = (meta.pano_h > 0 && fh > 0) ? std::max(3, (meta.pano_h + fh - 1) / fh) : 3;
    const int est_cols = (meta.pano_w > 0 && fw > 0) ? std::max(3, (meta.pano_w + fw - 1) / fw) : 3;
    const auto [clamped_r, clamped_c] = clamp_reprobe_grid(est_rows, est_cols);
    const int max_rings = std::clamp(std::max(clamped_r, clamped_c) / 2, 1, 2);
    return sweep(plan_spiral_map_swipes(max_rings, fw, fh), 0.28);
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

} // namespace petit::nav
