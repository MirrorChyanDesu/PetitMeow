#include "probe_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "petit/bite_detector.hpp"
#include "petit/dialogue_detector.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/food_vision.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/water_vision.hpp"

namespace petit::probe_detail {
namespace {

const char* ocean_side_str(OceanSide side) {
    switch (side) {
    case OceanSide::Left: return "left";
    case OceanSide::Right: return "right";
    case OceanSide::None:
    default: return "none";
    }
}

const char* river_mode_str(RiverSeasonMode mode) {
    switch (mode) {
    case RiverSeasonMode::CoolNight: return "cool_night";
    case RiverSeasonMode::WinterSnow: return "winter_snow";
    case RiverSeasonMode::SpringSummerTeal: return "spring_summer_teal";
    case RiverSeasonMode::AutumnTeal: return "autumn_teal";
    case RiverSeasonMode::WhiteBalanced: return "white_balanced";
    case RiverSeasonMode::None:
    default: return "none";
    }
}

const char* bobber_state_str(BobberState st) {
    switch (st) {
    case BobberState::Hit: return "hit";
    case BobberState::Miss: return "miss";
    case BobberState::Red: return "red";
    case BobberState::None:
    default: return "none";
    }
}

const char* dialogue_kind_str(DialogueKind kind) {
    switch (kind) {
    case DialogueKind::Choice: return "choice";
    case DialogueKind::Teardrop: return "teardrop";
    case DialogueKind::Typing: return "typing";
    }
    return "typing";
}

JsonValue fish_to_json(const FishShadow& f) {
    JsonValue o = JsonValue::object();
    o.set("center", make_point_arr(f.cx, f.cy));
    o.set("box", make_rect_arr(f.box));
    o.set("area_px_720", f.area_px_720);
    o.set("peak_contrast", round_digits(f.peak_contrast, 2));
    o.set("score", round_digits(f.score, 4));
    o.set("is_gold", f.is_gold);
    o.set("from_onnx", f.from_onnx);
    o.set("branch", f.branch);
    o.set("quality", fish_quality_to_string(f.quality));
    return o;
}

JsonValue yellow_hit_to_json(const std::optional<YellowCatchHit>& hit) {
    if (!hit.has_value()) return JsonValue(nullptr);
    JsonValue o = JsonValue::object();
    o.set("center", make_point_arr(hit->center.x, hit->center.y));
    o.set("box", make_rect_arr(hit->box));
    o.set("score", round_digits(hit->score, 4));
    o.set("scale", round_digits(hit->scale, 3));
    return o;
}

// 文本输入模态框（暖米白大弹窗，对齐 task_routine_extra.cpp:86）。
bool detect_text_input_modal(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Rect r = mapper.map_roi({Anchor::TopLeft, 410.0, 220.0, 460.0, 210.0})
                       .clamped(frame_bgr.width(), frame_bgr.height());
    if (r.empty()) return false;
    int total = 0;
    int warm_white = 0;
    for (int y = r.y; y < r.bottom(); y += 2) {
        for (int x = r.x; x < r.right(); x += 2) {
            const std::uint8_t* p = frame_bgr.ptr(x, y);
            const int b = p[0], g = p[1], rv = p[2];
            ++total;
            if (rv >= 220 && g >= 210 && b >= 175 && rv >= b) ++warm_white;
        }
    }
    return total > 0 && (static_cast<double>(warm_white) / static_cast<double>(total) >= 0.55);
}

// 冲刺光晕检测：围绕手机端 sprint_button (962,587, 84x84) 采样金色径向光晕占比 >= 0.08。
bool detect_is_sprinting(const ImageView& frame_bgr, const CoordMapper& mapper) {
    if (frame_bgr.empty() || frame_bgr.channels() < 3) return false;
    const Point center = mapper.point("sprint_button");
    const int half = std::max(8, static_cast<int>(std::lround(42.0 * std::max(0.25, mapper.scale()))));
    const Rect roi = Rect{center.x - half, center.y - half, half * 2, half * 2}
                         .clamped(frame_bgr.width(), frame_bgr.height());
    if (roi.empty()) return false;
    int total = 0;
    int glow = 0;
    const int sc = frame_bgr.channels();
    for (int y = roi.y; y < roi.bottom(); ++y) {
        const std::uint8_t* row = frame_bgr.row(y);
        for (int x = roi.x; x < roi.right(); ++x) {
            const std::uint8_t* p = row + x * sc;
            std::uint8_t hh = 0, ss = 0, vv = 0;
            bgr_to_hsv_pixel(p[0], p[1], p[2], hh, ss, vv);
            ++total;
            if (hh >= 15 && hh <= 38 && ss >= 60 && vv >= 140) ++glow;
        }
    }
    return total > 0 && (static_cast<double>(glow) / static_cast<double>(total) >= 0.08);
}

JsonValue build_anonymous_nn_model_entry(const ResourceResolver& resolver,
                                         std::string_view filename,
                                         std::string_view primary_rel,
                                         std::string_view fallback_rel) {
    OnnxModelDescriptor desc{};
    desc.filename = std::string(filename);
    auto resolved = resolver.resolve_model(primary_rel);
    if (!resolved.has_value() && !fallback_rel.empty()) {
        resolved = resolver.resolve_model(fallback_rel);
    }
    if (resolved.has_value()) {
        desc = inspect_onnx_model_descriptor(*resolved);
        // 强制仅输出纯文件名与字节数，绝不泄漏绝对路径、盘符或 PII。
        desc.filename = std::string(filename);
    }
    JsonValue entry = JsonValue::object();
    entry.set("filename", desc.filename);
    entry.set("exists", desc.exists);
    entry.set("size_bytes", static_cast<std::int64_t>(desc.size_bytes));
    entry.set("has_magic_ok", desc.has_magic_ok);
    return entry;
}

JsonValue build_anonymous_nn_models_json(const ResourceResolver& resolver) {
    JsonValue models = JsonValue::object();
    models.set("fish_n_640.onnx",
               build_anonymous_nn_model_entry(resolver, "fish_n_640.onnx",
                                              "detect/fishing/fish_n_640.onnx",
                                              "fishing/fish_n_640.onnx"));
    models.set("petit_multi_n.onnx",
               build_anonymous_nn_model_entry(resolver, "petit_multi_n.onnx",
                                              "detect/fishing/petit_multi_n.onnx",
                                              "fishing/petit_multi_n.onnx"));
    models.set("voxel_n.onnx",
               build_anonymous_nn_model_entry(resolver, "voxel_n.onnx",
                                              "detect/nav/voxel_n.onnx",
                                              "nav/voxel_n.onnx"));
    return models;
}

} // namespace

ProbeResponse handle_inspect_water_vision(const JsonValue& req,
                                          const ResourceResolver& resolver,
                                          const ProbeOptions& opts) {
    std::string img_path;
    if (auto err = require_string_field(req, "image_path", img_path)) return *err;

    std::string mode = "both";
    if (const auto* v = req.find("mode"); v && !v->is_null()) {
        if (!v->is_string()) {
            return make_error(kProbeExitInvalidRequest, "invalid_request", "'mode' must be a string");
        }
        mode = v->as_string();
        if (mode != "both" && mode != "ocean" && mode != "river") {
            return make_error(kProbeExitInvalidRequest, "invalid_request",
                              "'mode' must be one of: both, ocean, river");
        }
    }
    bool use_onnx = true;
    if (const auto* v = req.find("use_onnx"); v && !v->is_null()) {
        if (!v->is_bool()) {
            return make_error(kProbeExitInvalidRequest, "invalid_request", "'use_onnx' must be a boolean");
        }
        use_onnx = v->as_bool();
    }
    bool include_beach = true;
    if (const auto* v = req.find("include_beach_collectibles"); v && !v->is_null()) {
        if (!v->is_bool()) {
            return make_error(kProbeExitInvalidRequest, "invalid_request",
                              "'include_beach_collectibles' must be a boolean");
        }
        include_beach = v->as_bool();
    }

    LoadedImage loaded;
    if (auto err = load_png_checked(img_path, "image_path", false, resolver, loaded)) return *err;
    const Image bgr = to_bgr24(loaded.img.view());
    const CoordMapper mapper = build_mapper(bgr.width(), bgr.height(), resolver, opts);

    JsonValue out = JsonValue::object();
    out.set("ok", true);
    out.set("width", bgr.width());
    out.set("height", bgr.height());

    JsonValue beach_arr = JsonValue::array();
    if (mode == "both" || mode == "ocean") {
        const OceanSegmentResult oc = segment_open_ocean(bgr.view());
        const OceanSide side = detect_ocean_side(oc.mask_small.view());
        const CoastlineAnalysis coast = analyze_coastline(oc.mask_small.view(), side);
        const bool boulder = has_ahead_boulder_wall(bgr.view(), oc.mask_small.view());
        // 离线探针无 MaaContext RPC，nn_provider 为空时优雅降级为纯视觉多光照鱼影检测。
        const auto fishes = detect_fish_shadows(bgr.view(), mapper, &oc, nullptr, nullptr, use_onnx);

        JsonValue o = JsonValue::object();
        o.set("mode", ocean_lighting_mode_to_string(oc.mode));
        o.set("side", ocean_side_str(side));
        o.set("strict_area_720", oc.strict_area_720);
        o.set("ocean_area_720", oc.ocean_area_720);
        o.set("ocean_ratio", round_digits(oc.ocean_ratio, 4));
        o.set("med_v", round_digits(oc.med_v, 2));
        o.set("med_r_over_b", round_digits(oc.med_r_over_b, 4));
        o.set("warm_ctx_ratio", round_digits(oc.warm_ctx_ratio, 4));
        o.set("used_gray_world", oc.used_gray_world);
        o.set("ahead_water_ratio", round_digits(coast.ahead_water_ratio, 4));
        o.set("feet_water_ratio", round_digits(coast.feet_water_ratio, 4));
        o.set("has_ahead_coast", coast.has_ahead_coast);
        o.set("ahead_edge_x_720", coast.ahead_edge_x_720
                                      ? JsonValue(round_digits(*coast.ahead_edge_x_720, 2))
                                      : JsonValue(nullptr));
        o.set("side_edge_x_720", coast.side_edge_x_720
                                     ? JsonValue(round_digits(*coast.side_edge_x_720, 2))
                                     : JsonValue(nullptr));
        o.set("steer_err_x_720", coast.steer_err_x_720
                                     ? JsonValue(round_digits(*coast.steer_err_x_720, 2))
                                     : JsonValue(nullptr));
        o.set("has_boulder_wall", boulder);
        o.set("fish_count", static_cast<int>(fishes.size()));
        JsonValue farr = JsonValue::array();
        for (const auto& f : fishes) farr.push_back(fish_to_json(f));
        o.set("fishes", std::move(farr));
        out.set("ocean", std::move(o));

        if (include_beach) {
            for (const auto& bc : detect_beach_collectibles(bgr.view(), oc.mask_small.view())) {
                JsonValue item = JsonValue::object();
                item.set("center", make_point_arr(bc.center.x, bc.center.y));
                item.set("box", make_rect_arr(bc.box));
                item.set("saliency", round_digits(bc.saliency, 2));
                item.set("area_px_720", bc.area_px_720);
                beach_arr.push_back(std::move(item));
            }
        }
    } else {
        out.set("ocean", nullptr);
    }

    if (mode == "both" || mode == "river") {
        const RiverSegmentResult rv = segment_river_water(bgr.view());
        const OceanSide rside = detect_ocean_side(rv.mask_small.view());
        const auto rfishes = detect_river_fish_shadows(bgr.view(), mapper, &rv, nullptr, nullptr, use_onnx);

        JsonValue r = JsonValue::object();
        r.set("mode", river_mode_str(rv.mode));
        r.set("side", ocean_side_str(rside));
        r.set("river_area_720", rv.river_area_720);
        r.set("river_ratio", round_digits(rv.river_ratio, 4));
        r.set("med_h", round_digits(rv.med_h, 2));
        r.set("med_v", round_digits(rv.med_v, 2));
        r.set("rejected_map_overlay", rv.rejected_map_overlay);
        r.set("rejected_coastal_beach", rv.rejected_coastal_beach);
        r.set("fish_count", static_cast<int>(rfishes.size()));
        JsonValue rfarr = JsonValue::array();
        for (const auto& f : rfishes) rfarr.push_back(fish_to_json(f));
        r.set("fishes", std::move(rfarr));
        out.set("river", std::move(r));
    } else {
        out.set("river", nullptr);
    }

    out.set("beach_collectibles", std::move(beach_arr));
    out.set("nn_models", build_anonymous_nn_models_json(resolver));
    return {kProbeExitOk, std::move(out)};
}

ProbeResponse handle_detect_incoming_call(const JsonValue& req,
                                          const ResourceResolver& resolver,
                                          const ProbeOptions& opts) {
    std::string img_path;
    if (auto err = require_string_field(req, "image_path", img_path)) return *err;

    LoadedImage frame;
    if (auto err = load_png_checked(img_path, "image_path", false, resolver, frame)) return *err;
    const Image bgr = to_bgr24(frame.img.view());
    const CoordMapper mapper = build_mapper(bgr.width(), bgr.height(), resolver, opts);
    const auto hit = detect_incoming_call_popup(bgr.view(), mapper);

    JsonValue out = JsonValue::object();
    out.set("ok", true);
    out.set("detected", hit.has_value());
    out.set("hangup_point_720",
            hit ? make_point_arr(hit->hangup_720.x, hit->hangup_720.y) : JsonValue(nullptr));
    out.set("answer_point_720",
            hit ? make_point_arr(hit->answer_720.x, hit->answer_720.y) : JsonValue(nullptr));
    out.set("capsule_roi_720", make_rect_arr({820, 95, kIncomingCallNormW, kIncomingCallNormH}));
    out.set("cream_ratio", hit ? round_digits(hit->cream_ratio, 4) : 0.0);
    out.set("gap_cream", hit ? round_digits(hit->gap_cream, 4) : 0.0);
    out.set("red_px", hit ? hit->red_px : 0);
    out.set("green_px", hit ? hit->green_px : 0);
    return {kProbeExitOk, std::move(out)};
}

ProbeResponse handle_detect_game_state(const JsonValue& req,
                                       const ResourceResolver& resolver,
                                       const ProbeOptions& opts) {
    std::string img_path;
    if (auto err = require_string_field(req, "image_path", img_path)) return *err;

    LoadedImage frame;
    if (auto err = load_png_checked(img_path, "image_path", false, resolver, frame)) return *err;
    const Image bgr = to_bgr24(frame.img.view());
    const ImageView fv = bgr.view();
    const CoordMapper mapper = build_mapper(bgr.width(), bgr.height(), resolver, opts);

    // 模板缺失时优雅降级，不中断其余纯颜色/几何状态检测。
    DialogueDetector dialogue;
    (void)dialogue.load_from_resolver(resolver);
    PickupDetector pickup;
    (void)pickup.load_from_resolver(resolver);
    BiteDetector bite;
    (void)bite.load_from_resolver(resolver, mapper.scale());
    YellowIconCatchDetector yellow;
    (void)yellow.load_from_resolver(resolver);
    BobberDetector bobber_det;
    (void)bobber_det.load_from_resolver(resolver);
    FoodVision food_det;
    (void)food_det.load_from_resolver(resolver);
    BeaconDetector beacon_det;
    (void)beacon_det.load_from_resolver(resolver);

    const bool has_bubble = DialogueDetector::has_cream_bubble_body(fv, mapper);
    const auto choice_pills = DialogueDetector::find_choice_pills(fv, mapper);
    const bool waiting_dots = dialogue.has_waiting_dots(fv, mapper);
    const auto dlg_hit = dialogue.detect(fv, mapper);
    const bool has_modal = detect_text_input_modal(fv, mapper);

    const auto dark_pills = PickupDetector::detect_dark_interact_pills(fv, mapper);
    const auto p_hit = pickup.detect(fv, mapper);
    JsonValue pickup_json(nullptr);
    if (p_hit.has_value()) {
        JsonValue po = JsonValue::object();
        po.set("box", make_rect_arr(p_hit->pill_box));
        po.set("cc_score", round_digits(p_hit->cc_score, 4));
        po.set("sq_score", round_digits(p_hit->sq_score, 4));
        po.set("dark_pill_count", static_cast<int>(dark_pills.size()));
        pickup_json = std::move(po);
    } else if (!dark_pills.empty()) {
        JsonValue po = JsonValue::object();
        po.set("box", make_rect_arr(dark_pills.front()));
        po.set("cc_score", 0.0);
        po.set("sq_score", 0.0);
        po.set("dark_pill_count", static_cast<int>(dark_pills.size()));
        pickup_json = std::move(po);
    }

    const bool has_jump = JumpPromptDetector::is_visible(fv, mapper);
    const bool sprinting = detect_is_sprinting(fv, mapper);
    const bool has_bite = bite.ready() && bite.detect(fv, mapper).has_value();
    const double gold_ratio = BiteDetector::cast_button_gold_ring_ratio(fv, mapper);
    const bool has_gold_ring = BiteDetector::detect_cast_button_gold_ring(fv, mapper);

    const auto yellow_cands = (yellow.has_tongs_template() || yellow.has_bug_template())
                                  ? YellowIconCatchDetector::find_yellow_candidates(fv, mapper)
                                  : std::vector<Rect>{};
    const auto tongs_hit = yellow.has_tongs_template()
                               ? yellow.detect_tongs(fv, mapper, &yellow_cands)
                               : std::nullopt;
    const auto bug_hit = yellow.has_bug_template()
                             ? yellow.detect_bug(fv, mapper, &yellow_cands)
                             : std::nullopt;
    JsonValue yellow_json = JsonValue::object();
    yellow_json.set("tongs_hit", yellow_hit_to_json(tongs_hit));
    yellow_json.set("bug_hit", yellow_hit_to_json(bug_hit));

    const BobberHit b_hit = bobber_det.detect(fv, mapper);
    JsonValue bobber_json = JsonValue::object();
    bobber_json.set("state", bobber_state_str(b_hit.state));
    bobber_json.set("center", (b_hit.state != BobberState::None)
                                  ? make_point_arr(b_hit.center.x, b_hit.center.y)
                                  : JsonValue(nullptr));
    bobber_json.set("score", round_digits(b_hit.score, 4));

    const FoodStatus fst = food_det.inspect(fv, mapper);
    JsonValue food_json = JsonValue::object();
    food_json.set("hud_visible", fst.hud_visible);
    food_json.set("hunger_zero", fst.hunger_zero);
    food_json.set("low_stamina_toast", fst.low_stamina_toast);
    food_json.set("food_configured", fst.food_configured);

    const auto beacon_hit = beacon_det.has_template() ? beacon_det.detect(fv, mapper) : std::nullopt;
    JsonValue beacon_json = JsonValue::object();
    beacon_json.set("detected", beacon_hit.has_value());
    beacon_json.set("center", beacon_hit ? make_point_arr(beacon_hit->center.x, beacon_hit->center.y)
                                         : JsonValue(nullptr));
    beacon_json.set("score", beacon_hit ? round_digits(beacon_hit->score, 4) : 0.0);

    const auto call_hit = detect_incoming_call_popup(fv, mapper);
    JsonValue call_json = JsonValue::object();
    call_json.set("detected", call_hit.has_value());
    call_json.set("hangup_point_720",
                  call_hit ? make_point_arr(call_hit->hangup_720.x, call_hit->hangup_720.y)
                           : JsonValue(nullptr));
    call_json.set("answer_point_720",
                  call_hit ? make_point_arr(call_hit->answer_720.x, call_hit->answer_720.y)
                           : JsonValue(nullptr));

    const OceanSegmentResult oc = segment_open_ocean(fv);
    const OceanSide oside = detect_ocean_side(oc.mask_small.view());
    const int ofish = (oside != OceanSide::None)
                          ? static_cast<int>(detect_fish_shadows(fv, mapper, &oc, nullptr, nullptr, false).size())
                          : 0;
    JsonValue ocean_json = JsonValue::object();
    ocean_json.set("side", ocean_side_str(oside));
    ocean_json.set("fish_count", ofish);

    const RiverSegmentResult rv = segment_river_water(fv);
    const OceanSide rside = detect_ocean_side(rv.mask_small.view());
    const int rfish = (rside != OceanSide::None)
                          ? static_cast<int>(detect_river_fish_shadows(fv, mapper, &rv, nullptr, nullptr, false).size())
                          : 0;
    JsonValue river_json = JsonValue::object();
    river_json.set("side", ocean_side_str(rside));
    river_json.set("fish_count", rfish);

    JsonValue out = JsonValue::object();
    out.set("ok", true);
    out.set("has_dialogue_bubble", has_bubble);
    out.set("choice_pill_count", static_cast<int>(choice_pills.size()));
    out.set("waiting_dots", waiting_dots);
    out.set("dialogue_hit_kind", dlg_hit ? JsonValue(dialogue_kind_str(dlg_hit->kind)) : JsonValue(nullptr));
    out.set("has_text_input_modal", has_modal);
    out.set("pickup_hit", std::move(pickup_json));
    out.set("has_jump_prompt", has_jump);
    out.set("is_sprinting", sprinting);
    out.set("has_bite_icon", has_bite);
    out.set("cast_gold_ring_ratio", round_digits(gold_ratio, 4));
    out.set("has_cast_gold_ring", has_gold_ring);
    out.set("yellow_catch", std::move(yellow_json));
    out.set("bobber", std::move(bobber_json));
    out.set("food", std::move(food_json));
    out.set("beacon", std::move(beacon_json));
    out.set("incoming_call", std::move(call_json));
    out.set("ocean", std::move(ocean_json));
    out.set("river", std::move(river_json));
    return {kProbeExitOk, std::move(out)};
}

} // namespace petit::probe_detail
