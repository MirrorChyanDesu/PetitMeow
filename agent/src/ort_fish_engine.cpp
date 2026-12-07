#include "petit/ort_fish_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "petit/illuminant.hpp"
#include "petit/json_lite.hpp"

#if defined(__ANDROID__) || defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#define PETIT_HAS_DLOPEN 1
#else
#define PETIT_HAS_DLOPEN 0
#endif

namespace petit {

namespace {

// OrtApiBase 自 ONNX Runtime 1.0 起冻结为这两个首部成员指针。
struct MinimalOrtApiBase {
    const void* (*GetApi)(std::uint32_t version);
    const char* (*GetVersionString)();
};

using OrtGetApiBaseFn = const MinimalOrtApiBase* (*)();

double box_water_ratio(const FishDetection& det, const ImageView& water_mask) {
    if (water_mask.empty() || water_mask.channels() != 1) {
        return 1.0;
    }
    const int x0 = std::clamp(static_cast<int>(std::floor(det.x1)), 0, water_mask.width());
    const int y0 = std::clamp(static_cast<int>(std::floor(det.y1)), 0, water_mask.height());
    const int x1 = std::clamp(static_cast<int>(std::ceil(det.x2)), 0, water_mask.width());
    const int y1 = std::clamp(static_cast<int>(std::ceil(det.y2)), 0, water_mask.height());
    if (x1 <= x0 || y1 <= y0) {
        return 0.0;
    }
    const int on = count_nonzero(water_mask, {x0, y0, x1 - x0, y1 - y0});
    return static_cast<double>(on) / static_cast<double>((x1 - x0) * (y1 - y0));
}

} // namespace

InferenceEp parse_inference_ep(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    std::string low;
    low.reserve(text.size());
    for (char ch : text) {
        low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (low == "cpu") return InferenceEp::Cpu;
    if (low == "ncnn") return InferenceEp::Ncnn;
    return InferenceEp::Auto;
}

const char* inference_ep_to_string(InferenceEp ep) {
    switch (ep) {
    case InferenceEp::Cpu: return "cpu";
    case InferenceEp::Ncnn: return "ncnn";
    case InferenceEp::Auto:
    default: return "auto";
    }
}

std::int32_t inference_ep_to_maa_value(InferenceEp ep) {
    // 严格对应 MaaDef.h MaaInferenceExecutionProviderEnum（Auto=0, CPU=1, NCNN=6）。
    switch (ep) {
    case InferenceEp::Cpu: return 1;
    case InferenceEp::Ncnn: return 6;
    case InferenceEp::Auto:
    default: return 0;
    }
}

void mask_hud_for_fish_detect(Image& bgr_frame, const CoordMapper& mapper) {
    if (bgr_frame.empty() || bgr_frame.channels() < 3) {
        return;
    }
    const int w = bgr_frame.width();
    const int h = bgr_frame.height();
    const double s = std::max(0.25, mapper.scale());
    const Rect safe = mapper.safe_rect();
    const int c = bgr_frame.channels();

    auto zero_rect = [&](int x0, int y0, int x1_incl, int y1_incl) {
        const int cx0 = std::clamp(x0, 0, w - 1);
        const int cy0 = std::clamp(y0, 0, h - 1);
        const int cx1 = std::clamp(x1_incl, -1, w - 1);
        const int cy1 = std::clamp(y1_incl, -1, h - 1);
        if (cx1 < cx0 || cy1 < cy0) return;
        const int span_bytes = (cx1 - cx0 + 1) * c;
        for (int y = cy0; y <= cy1; ++y) {
            std::fill_n(bgr_frame.ptr(cx0, y), span_bytes, std::uint8_t{0});
        }
    };

    // 1280x720 基准：左下摇杆 (x <= 390, y >= 405)，右下动作按钮簇 (x >= 960, y >= 520)。
    // 宽屏/刘海屏下分别锚定安全区左下/右下并覆盖外侧安全边距。
    const int bl_x1 = safe.x + static_cast<int>(std::lround(390.0 * s));
    const int bl_y0 = safe.bottom() - static_cast<int>(std::lround((720.0 - 405.0) * s));
    zero_rect(0, bl_y0, bl_x1, h - 1);

    const int br_x0 = safe.right() - static_cast<int>(std::lround((1280.0 - 960.0) * s));
    const int br_y0 = safe.bottom() - static_cast<int>(std::lround((720.0 - 520.0) * s));
    zero_rect(br_x0, br_y0, w - 1, h - 1);
}

std::vector<FishDetection> parse_maa_nn_detect_detail(std::string_view detail_json,
                                                      double conf_threshold,
                                                      int fish_class_id) {
    std::vector<FishDetection> out;
    if (detail_json.empty()) {
        return out;
    }
    auto parsed = parse_json(detail_json);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return out;
    }
    const auto* arr = parsed.value.find("all");
    if (!arr || !arr->is_array()) {
        arr = parsed.value.find("filtered");
    }
    if (!arr || !arr->is_array()) {
        return out;
    }
    for (const auto& item : arr->as_array()) {
        if (!item.is_object()) continue;
        int cls_id = 0;
        if (const auto* cv = item.find("cls_index"); cv && cv->is_number()) {
            cls_id = cv->as_int(0);
        }
        if (fish_class_id >= 0 && cls_id != fish_class_id) {
            continue;
        }
        double score = 0.0;
        if (const auto* sv = item.find("score"); sv && sv->is_number()) {
            score = sv->as_double(0.0);
        }
        if (score < conf_threshold) {
            continue;
        }
        const auto* bv = item.find("box");
        if (!bv || !bv->is_array() || bv->as_array().size() < 4) {
            continue;
        }
        const auto& b = bv->as_array();
        const double x = b[0].as_double();
        const double y = b[1].as_double();
        const double w = b[2].as_double();
        const double h = b[3].as_double();
        if (w <= 0.0 || h <= 0.0) continue;
        out.push_back(FishDetection{x, y, x + w, y + h, score, cls_id});
    }
    return out;
}

std::string build_maa_nn_detect_param(const Rect& roi,
                                      std::string_view model_rel_path,
                                      double conf_threshold,
                                      int expected_class,
                                      InferenceEp ep) {
    JsonValue roi_arr = JsonValue::array();
    roi_arr.push_back(roi.x);
    roi_arr.push_back(roi.y);
    roi_arr.push_back(roi.w);
    roi_arr.push_back(roi.h);

    JsonValue exp_arr = JsonValue::array();
    exp_arr.push_back(expected_class);

    JsonValue thr_arr = JsonValue::array();
    thr_arr.push_back(std::clamp(conf_threshold, 0.05, 0.99));

    JsonValue labels_arr = JsonValue::array();
    labels_arr.push_back("fishA");
    labels_arr.push_back("yupiao");
    labels_arr.push_back("yupiao2");

    JsonValue root = JsonValue::object();
    root.set("roi", std::move(roi_arr));
    root.set("model", std::string(model_rel_path));
    root.set("expected", std::move(exp_arr));
    root.set("threshold", std::move(thr_arr));
    root.set("labels", std::move(labels_arr));
    if (ep != InferenceEp::Auto) {
        root.set("inference_ep", inference_ep_to_string(ep));
    }
    return root.dump();
}

OrtProbeInfo probe_onnxruntime_library(const char* lib_name) {
    OrtProbeInfo info{};
#if PETIT_HAS_DLOPEN
    if (lib_name == nullptr || lib_name[0] == '\0') {
        info.error = "lib_name 为空";
        return info;
    }
    void* handle = dlopen(lib_name, RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        const char* err = dlerror();
        info.error = err ? std::string(err) : "dlopen 失败";
        return info;
    }
    auto* sym = dlsym(handle, "OrtGetApiBase");
    if (!sym) {
        const char* err = dlerror();
        info.error = err ? std::string(err) : "未找到 OrtGetApiBase 符号";
        dlclose(handle);
        return info;
    }
    const auto get_base = reinterpret_cast<OrtGetApiBaseFn>(sym);
    const MinimalOrtApiBase* base = get_base ? get_base() : nullptr;
    if (!base) {
        info.error = "OrtGetApiBase 返回空";
        dlclose(handle);
        return info;
    }
    info.loaded = true;
    if (base->GetVersionString) {
        const char* vs = base->GetVersionString();
        if (vs) {
            info.version_string = vs;
        }
    }
    // 从高到低探测稳定 ABI 版本（22..17），仅验证句柄非空。
    if (base->GetApi) {
        constexpr std::uint32_t kVersions[] = {22u, 21u, 20u, 19u, 18u, 17u};
        for (std::uint32_t v : kVersions) {
            if (base->GetApi(v) != nullptr) {
                info.api_ready = true;
                info.negotiated_api_version = v;
                break;
            }
        }
    }
    dlclose(handle);
#else
    (void)lib_name;
    info.error = "当前宿主机平台未启用 dlopen，跳过 libonnxruntime.so 动态探测";
#endif
    return info;
}

std::vector<FishDetection> detect_fish_onnx_fused(const ImageView& frame,
                                                  const CoordMapper& mapper,
                                                  INeuralDetectProvider* nn_provider,
                                                  const FishDetector* fallback_detector,
                                                  const FishOnnxFusionOptions& opts) {
    if (frame.empty() || frame.channels() < 3) {
        return {};
    }
    const bool has_nn = (nn_provider != nullptr && nn_provider->is_available());
    const bool has_fb = (fallback_detector != nullptr && fallback_detector->available());
    if (!has_nn && !has_fb) {
        return {};
    }

    const double s = std::max(0.25, mapper.scale());
    const bool has_water = !opts.water_mask.empty() && opts.water_mask.channels() == 1 &&
                           opts.water_mask.width() == frame.width() &&
                           opts.water_mask.height() == frame.height();
    if (has_water) {
        const int water_area = count_nonzero(opts.water_mask);
        const int min_area = static_cast<int>(std::lround(opts.min_water_area_720 * s * s));
        if (water_area < min_area) {
            return {};
        }
    }

    Image prep_owned;
    ImageView input_view = frame;
    if (opts.normalize_strong_sunset) {
        const IlluminantEstimate est = estimate_scene_illuminant(frame);
        if (est.is_strong_sunset) {
            prep_owned = normalize_gray_world_bgr(frame, &est, /*max_gain=*/2.8);
            input_view = prep_owned.view();
        }
    }
    if (opts.mask_hud) {
        if (prep_owned.empty()) {
            prep_owned = to_bgr24(frame);
        }
        mask_hud_for_fish_detect(prep_owned, mapper);
        input_view = prep_owned.view();
    }

    const Rect roi = mapper.roi("fish_detect");
    std::vector<FishDetection> raw;
    if (has_nn) {
        raw = nn_provider->detect_fish(input_view, roi, opts.conf_threshold);
    } else if (has_fb) {
        FishDetectOptions fopts{};
        fopts.conf_threshold = opts.conf_threshold;
        fopts.nms_iou = opts.nms_iou;
        fopts.fish_class_id = opts.fish_class_id;
        fopts.max_box_side_720 = opts.max_side_720;
        fopts.min_box_area_720 = opts.min_area_720;
        fopts.min_water_ratio = 0.0; // 下方统一用膨胀水域掩膜校验
        raw = fallback_detector->detect(input_view, mapper, fopts);
    }
    if (raw.empty()) {
        return {};
    }

    Image dilated_water;
    ImageView water_check = opts.water_mask;
    if (has_water && opts.water_pad_px_720 > 0) {
        // 先降采样至 1/4 再膨胀后回放，避免全分辨率 15x15 二维核拖慢移动端推理帧率。
        const int sw = std::max(80, frame.width() / 4);
        const int sh = std::max(45, frame.height() / 4);
        const Image small_w = resize(opts.water_mask, sw, sh, InterpMode::Nearest);
        const int rk = std::clamp(static_cast<int>(std::lround(opts.water_pad_px_720 * s / 4.0)) * 2 + 1, 3, 15);
        const Image kern = make_rect_kernel(rk, rk);
        const Image small_dil = dilate_binary(small_w.view(), kern.view());
        dilated_water = resize(small_dil.view(), frame.width(), frame.height(), InterpMode::Nearest);
        water_check = dilated_water.view();
    }

    const double min_y = opts.min_y_720 * s;
    const double max_y = opts.max_y_720 * s;
    const double margin_x = opts.margin_x_720 * s;
    const double max_side = opts.max_side_720 * s;
    const double min_area = opts.min_area_720 * s * s;
    const double ex_rx = std::max(1.0, opts.exclude_rx_720 * s);
    const double ex_ry = std::max(1.0, opts.exclude_ry_720 * s);

    std::vector<FishDetection> filtered;
    for (const auto& d : raw) {
        if (d.score < opts.conf_threshold) continue;
        if (opts.fish_class_id >= 0 && d.class_id != opts.fish_class_id) continue;
        const double bw = d.width();
        const double bh = d.height();
        if (bw <= 0.0 || bh <= 0.0) continue;
        if (std::max(bw, bh) > max_side || d.area() < min_area) continue;
        const double cx = (d.x1 + d.x2) * 0.5;
        const double cy = (d.y1 + d.y2) * 0.5;
        if (cy < min_y || cy > max_y || cx < margin_x || cx > (frame.width() - margin_x)) {
            continue;
        }
        if (opts.exclude_xy.has_value()) {
            const double nx = (cx - opts.exclude_xy->x) / ex_rx;
            const double ny = (cy - opts.exclude_xy->y) / ex_ry;
            if (nx * nx + ny * ny <= 1.0) continue;
        }
        if (has_water && opts.min_box_water_ratio > 0.0) {
            if (box_water_ratio(d, water_check) < opts.min_box_water_ratio) {
                continue;
            }
        }
        filtered.push_back(d);
    }
    if (filtered.size() <= 1) {
        return filtered;
    }
    const auto keep = nms_boxes(filtered, opts.nms_iou);
    std::vector<FishDetection> final_out;
    final_out.reserve(keep.size());
    for (int idx : keep) {
        final_out.push_back(filtered[static_cast<std::size_t>(idx)]);
    }
    return final_out;
}

} // namespace petit
