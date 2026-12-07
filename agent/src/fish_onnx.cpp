#include "petit/fish_onnx.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace petit {

namespace {

constexpr std::uint8_t kLetterboxPadGray = 114;

double compute_iou(const FishDetection& a, const FishDetection& b) {
    const double ix0 = std::max(a.x1, b.x1);
    const double iy0 = std::max(a.y1, b.y1);
    const double ix1 = std::min(a.x2, b.x2);
    const double iy1 = std::min(a.y2, b.y2);
    const double iw = std::max(0.0, ix1 - ix0);
    const double ih = std::max(0.0, iy1 - iy0);
    const double inter = iw * ih;
    const double denom = a.area() + b.area() - inter;
    return (denom > 1e-12) ? (inter / denom) : 0.0;
}

std::string resolve_multiclass_label(int class_id, const std::vector<std::string>& labels) {
    if (!labels.empty()) {
        if (class_id >= 0 && static_cast<std::size_t>(class_id) < labels.size()) {
            return labels[static_cast<std::size_t>(class_id)];
        }
        return "class_" + std::to_string(class_id);
    }
    if (class_id >= 0 && static_cast<std::size_t>(class_id) < kDefaultMultiClassLabels.size()) {
        return std::string(kDefaultMultiClassLabels[static_cast<std::size_t>(class_id)]);
    }
    return "class_" + std::to_string(class_id);
}

std::vector<int> nms_boxes_per_class(const std::vector<FishDetection>& boxes, double iou_threshold) {
    std::vector<int> order(boxes.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const auto& ba = boxes[static_cast<std::size_t>(a)];
        const auto& bb = boxes[static_cast<std::size_t>(b)];
        if (ba.score != bb.score) return ba.score > bb.score;
        if (ba.class_id != bb.class_id) return ba.class_id < bb.class_id;
        if (ba.x1 != bb.x1) return ba.x1 < bb.x1;
        return ba.y1 < bb.y1;
    });

    std::vector<int> keep;
    std::vector<std::uint8_t> suppressed(boxes.size(), 0);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const int idx = order[i];
        if (suppressed[static_cast<std::size_t>(idx)] != 0) {
            continue;
        }
        keep.push_back(idx);
        for (std::size_t j = i + 1; j < order.size(); ++j) {
            const int other = order[j];
            if (suppressed[static_cast<std::size_t>(other)] != 0) {
                continue;
            }
            if (boxes[static_cast<std::size_t>(idx)].class_id !=
                boxes[static_cast<std::size_t>(other)].class_id) {
                continue;
            }
            if (compute_iou(boxes[static_cast<std::size_t>(idx)],
                            boxes[static_cast<std::size_t>(other)]) > iou_threshold) {
                suppressed[static_cast<std::size_t>(other)] = 1;
            }
        }
    }
    return keep;
}

} // namespace

std::vector<float> preprocess_fish_letterbox(const ImageView& bgr,
                                             int input_size,
                                             LetterboxInfo& out_info,
                                             Image* out_letterbox_bgr) {
    out_info = {};
    out_info.input_size = input_size;
    if (bgr.empty() || bgr.channels() < 3 || input_size <= 0) {
        return {};
    }
    const int sw = bgr.width();
    const int sh = bgr.height();
    out_info.src_w = sw;
    out_info.src_h = sh;
    out_info.scale = std::min(static_cast<double>(input_size) / static_cast<double>(sw),
                              static_cast<double>(input_size) / static_cast<double>(sh));
    out_info.resized_w = std::clamp(static_cast<int>(std::lround(sw * out_info.scale)), 1, input_size);
    out_info.resized_h = std::clamp(static_cast<int>(std::lround(sh * out_info.scale)), 1, input_size);
    out_info.pad_x = (input_size - out_info.resized_w) / 2;
    out_info.pad_y = (input_size - out_info.resized_h) / 2;

    const InterpMode mode = (out_info.scale < 1.0) ? InterpMode::Area : InterpMode::Bilinear;
    const Image resized = resize(to_bgr24(bgr).view(), out_info.resized_w, out_info.resized_h, mode);

    Image canvas(input_size, input_size, 3, kLetterboxPadGray);
    const auto row_bytes = static_cast<std::size_t>(out_info.resized_w) * 3u;
    for (int y = 0; y < out_info.resized_h; ++y) {
        std::memcpy(canvas.row(out_info.pad_y + y) + out_info.pad_x * 3, resized.row(y), row_bytes);
    }

    if (out_letterbox_bgr != nullptr) {
        *out_letterbox_bgr = canvas;
    }

    // 输出 NCHW float32：BGR -> RGB 并归一化 / 255.0（对齐 cv2.dnn.blobFromImage swapRB=True）。
    const auto plane = static_cast<std::size_t>(input_size) * static_cast<std::size_t>(input_size);
    std::vector<float> tensor(3u * plane, 0.0f);
    constexpr float kInv255 = 1.0f / 255.0f;
    for (int y = 0; y < input_size; ++y) {
        const std::uint8_t* row = canvas.row(y);
        const auto row_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(input_size);
        for (int x = 0; x < input_size; ++x) {
            const std::uint8_t* p = row + x * 3;
            const auto idx = row_off + static_cast<std::size_t>(x);
            tensor[idx] = static_cast<float>(p[2]) * kInv255;             // R
            tensor[plane + idx] = static_cast<float>(p[1]) * kInv255;     // G
            tensor[2u * plane + idx] = static_cast<float>(p[0]) * kInv255;// B
        }
    }
    return tensor;
}

std::vector<int> nms_boxes(const std::vector<FishDetection>& boxes, double iou_threshold) {
    std::vector<int> order(boxes.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return boxes[static_cast<std::size_t>(a)].score > boxes[static_cast<std::size_t>(b)].score;
    });

    std::vector<int> keep;
    std::vector<std::uint8_t> suppressed(boxes.size(), 0);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const int idx = order[i];
        if (suppressed[static_cast<std::size_t>(idx)] != 0) {
            continue;
        }
        keep.push_back(idx);
        for (std::size_t j = i + 1; j < order.size(); ++j) {
            const int other = order[j];
            if (suppressed[static_cast<std::size_t>(other)] != 0) {
                continue;
            }
            if (compute_iou(boxes[static_cast<std::size_t>(idx)],
                            boxes[static_cast<std::size_t>(other)]) > iou_threshold) {
                suppressed[static_cast<std::size_t>(other)] = 1;
            }
        }
    }
    return keep;
}

std::vector<FishDetection> decode_yolo_fish_output(const RawYoloTensor& tensor,
                                                   const LetterboxInfo& info,
                                                   double conf_threshold,
                                                   double nms_iou,
                                                   int fish_class_id) {
    std::vector<FishDetection> out;
    if (tensor.dim0 < 1 || tensor.dim1 <= 0 || tensor.dim2 <= 0 || info.scale <= 1e-9 ||
        info.src_w <= 0 || info.src_h <= 0) {
        return out;
    }
    const auto needed = static_cast<std::size_t>(tensor.dim1) * static_cast<std::size_t>(tensor.dim2);
    if (tensor.data.size() < needed) {
        return out;
    }

    auto unpad_box = [&](double x1, double y1, double x2, double y2, double sc) -> FishDetection {
        FishDetection d{};
        d.x1 = std::clamp((x1 - info.pad_x) / info.scale, 0.0, static_cast<double>(info.src_w - 1));
        d.y1 = std::clamp((y1 - info.pad_y) / info.scale, 0.0, static_cast<double>(info.src_h - 1));
        d.x2 = std::clamp((x2 - info.pad_x) / info.scale, 0.0, static_cast<double>(info.src_w - 1));
        d.y2 = std::clamp((y2 - info.pad_y) / info.scale, 0.0, static_cast<double>(info.src_h - 1));
        d.score = sc;
        d.class_id = fish_class_id;
        return d;
    };

    // 情况 1：End-to-end 已内置 NMS 输出 (1, N, 6) = [x1, y1, x2, y2, score, cls]。
    if (tensor.dim2 == 6) {
        for (int i = 0; i < tensor.dim1; ++i) {
            const float* row = tensor.data.data() + static_cast<std::size_t>(i) * 6u;
            const double sc = static_cast<double>(row[4]);
            const int cls = static_cast<int>(std::lround(row[5]));
            if (sc < conf_threshold || cls != fish_class_id) {
                continue;
            }
            const FishDetection d = unpad_box(row[0], row[1], row[2], row[3], sc);
            if (d.x2 > d.x1 && d.y2 > d.y1) {
                out.push_back(d);
            }
        }
        return out;
    }

    // 情况 2：标准 Ultralytics 输出 (1, 4+C, N) 或转置 (1, N, 4+C) = [cx, cy, bw, bh, cls...]。
    // 单个预测框至少需要 5 项属性 (4 坐标 + 1 类别)，据此同时排除 dim1 < 5 误判与 N < 5 歧义。
    const bool channels_first =
        (tensor.dim1 >= 5 && tensor.dim1 <= 16) &&
        (tensor.dim2 > tensor.dim1 || tensor.dim2 < 5);
    const int num_rows = channels_first ? tensor.dim2 : tensor.dim1;
    const int num_cols = channels_first ? tensor.dim1 : tensor.dim2;
    if (num_cols < 5) {
        return out;
    }

    auto at = [&](int r, int c) -> float {
        if (channels_first) {
            return tensor.data[static_cast<std::size_t>(c) * static_cast<std::size_t>(tensor.dim2) +
                               static_cast<std::size_t>(r)];
        }
        return tensor.data[static_cast<std::size_t>(r) * static_cast<std::size_t>(tensor.dim2) +
                           static_cast<std::size_t>(c)];
    };

    std::vector<FishDetection> raw_candidates;
    for (int r = 0; r < num_rows; ++r) {
        int best_cls = 0;
        double best_sc = static_cast<double>(at(r, 4));
        for (int c = 5; c < num_cols; ++c) {
            const double sc = static_cast<double>(at(r, c));
            if (sc > best_sc) {
                best_sc = sc;
                best_cls = c - 4;
            }
        }
        if (best_sc < conf_threshold || best_cls != fish_class_id) {
            continue;
        }
        const double cx = static_cast<double>(at(r, 0));
        const double cy = static_cast<double>(at(r, 1));
        const double bw = static_cast<double>(at(r, 2));
        const double bh = static_cast<double>(at(r, 3));
        if (bw <= 0.0 || bh <= 0.0) {
            continue;
        }
        raw_candidates.push_back({cx - bw * 0.5, cy - bh * 0.5, cx + bw * 0.5, cy + bh * 0.5,
                                  best_sc, fish_class_id});
    }
    if (raw_candidates.empty()) {
        return out;
    }

    const auto kept = nms_boxes(raw_candidates, nms_iou);
    out.reserve(kept.size());
    for (int idx : kept) {
        const FishDetection& c = raw_candidates[static_cast<std::size_t>(idx)];
        const FishDetection d = unpad_box(c.x1, c.y1, c.x2, c.y2, c.score);
        if (d.x2 > d.x1 && d.y2 > d.y1) {
            out.push_back(d);
        }
    }
    return out;
}

std::vector<MultiClassDetection> decode_multiclass_yolo_output(
    const RawYoloTensor& tensor,
    const LetterboxInfo& info,
    double score_thresh,
    double iou_thresh,
    const std::vector<std::string>& labels,
    const std::vector<int>& allowed_classes) {
    std::vector<MultiClassDetection> out;
    if (tensor.dim0 < 1 || tensor.dim1 <= 0 || tensor.dim2 <= 0 ||
        !std::isfinite(info.scale) || info.scale <= 1e-9 ||
        info.src_w <= 0 || info.src_h <= 0) {
        return out;
    }
    const auto needed = static_cast<std::size_t>(tensor.dim1) * static_cast<std::size_t>(tensor.dim2);
    if (tensor.data.size() < needed) {
        return out;
    }

    auto class_allowed = [&](int cls) -> bool {
        if (cls < 0) return false;
        if (allowed_classes.empty()) return true;
        return std::find(allowed_classes.begin(), allowed_classes.end(), cls) != allowed_classes.end();
    };

    auto unpad_to_rect = [&](double x1, double y1, double x2, double y2) -> Rect {
        const double ux1 = std::clamp((x1 - info.pad_x) / info.scale, 0.0, static_cast<double>(info.src_w));
        const double uy1 = std::clamp((y1 - info.pad_y) / info.scale, 0.0, static_cast<double>(info.src_h));
        const double ux2 = std::clamp((x2 - info.pad_x) / info.scale, 0.0, static_cast<double>(info.src_w));
        const double uy2 = std::clamp((y2 - info.pad_y) / info.scale, 0.0, static_cast<double>(info.src_h));
        const int rx1 = static_cast<int>(std::lround(ux1));
        const int ry1 = static_cast<int>(std::lround(uy1));
        const int rx2 = static_cast<int>(std::lround(ux2));
        const int ry2 = static_cast<int>(std::lround(uy2));
        return Rect{rx1, ry1, rx2 - rx1, ry2 - ry1};
    };

    const int expected_cols = labels.empty() ? -1 : (4 + static_cast<int>(labels.size()));
    const bool prefer_ultralytics_cf =
        (expected_cols >= 5 && tensor.dim1 == expected_cols && expected_cols != 6);
    std::vector<FishDetection> raw_candidates;
    if (tensor.dim2 == 6 && !prefer_ultralytics_cf) {
        // 情况 1：End-to-end 输出 (1, N, 6) = [x1, y1, x2, y2, score, cls]。
        for (int i = 0; i < tensor.dim1; ++i) {
            const float* row = tensor.data.data() + static_cast<std::size_t>(i) * 6u;
            const double x1 = static_cast<double>(row[0]);
            const double y1 = static_cast<double>(row[1]);
            const double x2 = static_cast<double>(row[2]);
            const double y2 = static_cast<double>(row[3]);
            const double sc = static_cast<double>(row[4]);
            const double raw_cls = static_cast<double>(row[5]);
            // 先限制 raw_cls 范围再 lround，防止损坏张量（如 1e20f）触发域溢出。
            if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) ||
                !std::isfinite(y2) || !std::isfinite(sc) || !std::isfinite(raw_cls) ||
                raw_cls < -0.5 || raw_cls > 1e6) {
                continue;
            }
            const int cls = static_cast<int>(std::lround(raw_cls));
            if (sc < score_thresh || !class_allowed(cls) || x2 <= x1 || y2 <= y1) {
                continue;
            }
            raw_candidates.push_back({x1, y1, x2, y2, sc, cls});
        }
    } else {
        // 情况 2：标准 Ultralytics 输出 (1, 4+C, N) 或 (1, N, 4+C) = [cx, cy, bw, bh, cls...]。
        // 若调用方传入了 labels，优先按 4 + labels.size() 消歧小批量 N <= 4+C（含 N=6）的张量。
        bool channels_first = false;
        if (expected_cols >= 5 && tensor.dim1 == expected_cols && tensor.dim2 != expected_cols) {
            channels_first = true;
        } else if (expected_cols >= 5 && tensor.dim2 == expected_cols && tensor.dim1 != expected_cols) {
            channels_first = false;
        } else {
            channels_first = (tensor.dim1 >= 5 && tensor.dim1 <= 128) &&
                             (tensor.dim2 > tensor.dim1 || tensor.dim2 < 5);
        }
        const int num_rows = channels_first ? tensor.dim2 : tensor.dim1;
        const int num_cols = channels_first ? tensor.dim1 : tensor.dim2;
        if (num_cols < 5) {
            return out;
        }

        auto at = [&](int r, int c) -> float {
            if (channels_first) {
                return tensor.data[static_cast<std::size_t>(c) * static_cast<std::size_t>(tensor.dim2) +
                                   static_cast<std::size_t>(r)];
            }
            return tensor.data[static_cast<std::size_t>(r) * static_cast<std::size_t>(tensor.dim2) +
                               static_cast<std::size_t>(c)];
        };

        for (int r = 0; r < num_rows; ++r) {
            int best_cls = -1;
            double best_sc = -1.0;
            for (int c = 4; c < num_cols; ++c) {
                const double sc = static_cast<double>(at(r, c));
                if (std::isfinite(sc) && sc > best_sc) {
                    best_sc = sc;
                    best_cls = c - 4;
                }
            }
            if (best_cls < 0 || best_sc < score_thresh || !class_allowed(best_cls)) {
                continue;
            }
            const double cx = static_cast<double>(at(r, 0));
            const double cy = static_cast<double>(at(r, 1));
            const double bw = static_cast<double>(at(r, 2));
            const double bh = static_cast<double>(at(r, 3));
            if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(bw) ||
                !std::isfinite(bh) || bw <= 0.0 || bh <= 0.0) {
                continue;
            }
            raw_candidates.push_back({cx - bw * 0.5, cy - bh * 0.5, cx + bw * 0.5, cy + bh * 0.5,
                                      best_sc, best_cls});
        }
    }

    if (raw_candidates.empty()) {
        return out;
    }

    const auto kept = nms_boxes_per_class(raw_candidates, iou_thresh);
    out.reserve(kept.size());
    for (int idx : kept) {
        const FishDetection& c = raw_candidates[static_cast<std::size_t>(idx)];
        const Rect box = unpad_to_rect(c.x1, c.y1, c.x2, c.y2);
        if (box.empty()) {
            continue;
        }
        MultiClassDetection det{};
        det.class_id = c.class_id;
        det.label = resolve_multiclass_label(c.class_id, labels);
        det.box = box;
        det.score = static_cast<float>(c.score);
        out.push_back(std::move(det));
    }
    return out;
}

FishDetector::FishDetector(std::shared_ptr<IFishInferenceEngine> engine)
    : engine_(std::move(engine)) {}

void FishDetector::set_engine(std::shared_ptr<IFishInferenceEngine> engine) {
    engine_ = std::move(engine);
}

bool FishDetector::available() const {
    return engine_ != nullptr && engine_->is_loaded();
}

std::vector<FishDetection> FishDetector::detect(const ImageView& frame,
                                                const CoordMapper& mapper,
                                                const FishDetectOptions& opts) const {
    if (!available() || frame.empty() || frame.channels() < 3) {
        return {};
    }

    LetterboxInfo info{};
    const auto input = preprocess_fish_letterbox(frame, kInputSize, info);
    if (input.empty()) {
        return {};
    }
    auto pred = engine_->run(input, kInputSize, kInputSize);
    if (!pred.ok()) {
        return {};
    }

    auto decoded = decode_yolo_fish_output(pred.value, info, opts.conf_threshold,
                                           opts.nms_iou, opts.fish_class_id);
    if (decoded.empty()) {
        return {};
    }

    const double s = std::max(0.25, mapper.scale());
    const Rect valid_roi = mapper.roi("fish_detect").clamped(frame.width(), frame.height());
    const double max_side = opts.max_box_side_720 * s;
    const double min_area = opts.min_box_area_720 * s * s;

    // 仅在调用方显式传入自适应 water_mask 时才做水域过滤；严禁硬编码晴天 B-G>=12 掩膜。
    Image dilated_water;
    const bool use_water = !opts.water_mask.empty() && opts.water_mask.channels() == 1 &&
                           opts.water_mask.width() == frame.width() &&
                           opts.water_mask.height() == frame.height();
    if (use_water) {
        const int kd = std::max(1, (static_cast<int>(std::lround(opts.water_dilate_px * s)) | 1));
        dilated_water = dilate_binary(opts.water_mask, make_rect_kernel(kd, kd).view(), 1);
    }

    std::vector<FishDetection> filtered;
    for (const FishDetection& d : decoded) {
        const double bw = d.width();
        const double bh = d.height();
        if (std::max(bw, bh) > max_side || d.area() < min_area) {
            continue;
        }
        const Point ctr = d.center();
        if (ctr.x < valid_roi.x || ctr.x >= valid_roi.right() ||
            ctr.y < valid_roi.y || ctr.y >= valid_roi.bottom()) {
            continue;
        }
        if (use_water) {
            const Rect box_r = Rect{static_cast<int>(std::floor(d.x1)),
                                    static_cast<int>(std::floor(d.y1)),
                                    std::max(1, static_cast<int>(std::ceil(bw))),
                                    std::max(1, static_cast<int>(std::ceil(bh)))}
                                   .clamped(frame.width(), frame.height());
            if (box_r.empty()) {
                continue;
            }
            const int wpx = count_nonzero(dilated_water.view(), box_r);
            if (static_cast<double>(wpx) / static_cast<double>(box_r.area()) < opts.min_water_ratio) {
                continue;
            }
        }
        filtered.push_back(d);
    }
    return filtered;
}

} // namespace petit
