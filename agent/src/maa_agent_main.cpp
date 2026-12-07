#include <MaaAgentServer/MaaAgentServerAPI.h>
#include <MaaFramework/MaaAPI.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "petit/bite_detector.hpp"
#include "petit/coord_mapper.hpp"
#include "petit/dialogue_detector.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/food_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/task_nav_actions.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/probe_runner.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "petit/thermal_policy.hpp"
#include "petit/touch_guard.hpp"

namespace {

std::atomic<bool> g_signal_stop{false};

void handle_termination_signal(int /*sig*/) {
    // 信号处理器内仅写入原子标志，保持 async-signal-safe，由 watchdog 线程调用 ShutDown。
    g_signal_stop.store(true, std::memory_order_relaxed);
}

void log_stderr(std::string_view msg) {
    std::fprintf(stderr, "[petit-agent] %.*s\n", static_cast<int>(msg.size()), msg.data());
    std::fflush(stderr);
}

// 常规诊断输出走 stdout（RunLogKind.Agent，仅「全部」页签可见，避免满屏标红 AgentError）。
void log_diag(std::string_view msg) {
    std::fprintf(stdout, "[petit-agent] %.*s\n", static_cast<int>(msg.size()), msg.data());
    std::fflush(stdout);
}

// 面向用户的结构化进度日志走 stdout（@@PETIT:INFO|OK|WARN|ERR@@），进 App 默认「进度」页签并按主题分级上色。
void log_user(const char* level, std::string_view msg) {
    std::string clean;
    clean.reserve(msg.size());
    for (char c : msg) {
        if (c == '\r') continue;
        clean.push_back((c == '\n') ? ' ' : c);
    }
    if (clean.empty()) return;
    std::fprintf(stdout, "@@PETIT:%s@@ %s\n", level, clean.c_str());
    std::fflush(stdout);
}

void log_from_ctx(std::string_view msg) {
    if (msg.rfind("@@PETIT:METRIC@@ ", 0) == 0) {
        std::fwrite(msg.data(), 1, msg.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        return;
    }
    if (msg.rfind("[ok] ", 0) == 0) {
        log_user("OK", msg.substr(5));
    } else if (msg.rfind("[warn] ", 0) == 0) {
        log_user("WARN", msg.substr(7));
    } else if (msg.rfind("[err] ", 0) == 0) {
        log_user("ERR", msg.substr(6));
    } else if (msg.rfind("[thermal] ", 0) == 0) {
        log_user("WARN", std::string("温控：") + std::string(msg.substr(10)));
    } else {
        log_user("INFO", msg);
    }
}

std::string format_fishing_summary_cn(const char* title, const petit::FixedFishingResult& r) {
    std::string s = std::string(title) + "结束（" +
                    (r.message.empty() ? std::string("已结束") : r.message) +
                    "）：抛竿 " + std::to_string(r.casts_attempted) +
                    "，上鱼 " + std::to_string(r.total_catches) +
                    "（新图鉴 " + std::to_string(r.new_catches) + "）" +
                    "，咬钩超时 " + std::to_string(r.bite_timeouts) +
                    "，脱钩超时 " + std::to_string(r.reel_timeouts) +
                    "，取消 " + std::to_string(r.cancelled_casts) +
                    "，红线 " + std::to_string(r.red_events) +
                    "，补食 " + std::to_string(r.eat_attempts);
    if (!r.summary.empty()) s += "｜" + r.summary;
    return s;
}

std::string format_patrol_summary_cn(const char* title, const petit::PatrolFishingResult& r) {
    std::string s = std::string(title) + "结束（" +
                    (r.message.empty() ? std::string("已结束") : r.message) +
                    "）：上鱼 " + std::to_string(r.total_catches) +
                    "（新图鉴 " + std::to_string(r.new_catches) + "）" +
                    "，发现鱼影 " + std::to_string(r.fish_sighted) +
                    "，抛竿 " + std::to_string(r.casts_attempted) +
                    "，掉头/换点 " + std::to_string(r.turnarounds) +
                    "，绕障 " + std::to_string(r.obstacle_bypasses) +
                    "，竞争避让 " + std::to_string(r.competitor_switches) +
                    "，红线 " + std::to_string(r.red_events) +
                    "，补食 " + std::to_string(r.eat_attempts);
    if (!r.summary.empty()) s += "｜" + r.summary;
    return s;
}

std::string format_claim_summary_cn(const char* title, const petit::ClaimTaskResult& r) {
    std::string s = std::string(title) + "：" +
                    (r.message.empty() ? std::string(r.ok ? "完成" : "失败") : r.message) +
                    "（巡检页签 " + std::to_string(r.tabs_visited) +
                    "，领取 " + std::to_string(r.claimed_count) +
                    "，关弹窗 " + std::to_string(r.popups_dismissed);
    if (r.skipped_forbidden > 0) {
        s += "，跳过消费/跳转项 " + std::to_string(r.skipped_forbidden);
    }
    s += "）";
    return s;
}

std::string get_env_str(const char* key, const char* fallback = "") {
    if (const char* v = std::getenv(key); v != nullptr) {
        return std::string(v);
    }
    return std::string(fallback);
}

std::string_view safe_sv(const char* s) {
    return s ? std::string_view(s) : std::string_view{};
}

class SystemClock final : public petit::IClock {
public:
    double now_s() const override {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration<double>(now).count();
    }

    void sleep_s(double seconds) override {
        if (seconds <= 0.0) return;
        // 分片睡眠以快速响应急停信号（最长 50ms 一检查）。
        double remaining = seconds;
        while (remaining > 0.0 && !g_signal_stop.load(std::memory_order_relaxed)) {
            const double slice = std::min(remaining, 0.05);
            std::this_thread::sleep_for(std::chrono::duration<double>(slice));
            remaining -= slice;
        }
    }
};

class MaaTouchBackend final : public petit::ITouchBackend {
public:
    explicit MaaTouchBackend(MaaController* ctrl) : ctrl_(ctrl) {}

    bool touch_down(int contact, int x, int y, int pressure) override {
        if (!ctrl_) return false;
        const MaaCtrlId id = MaaControllerPostTouchDown(ctrl_, contact, x, y, pressure);
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

    bool touch_move(int contact, int x, int y, int pressure) override {
        if (!ctrl_) return false;
        const MaaCtrlId id = MaaControllerPostTouchMove(ctrl_, contact, x, y, pressure);
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

    bool touch_up(int contact) override {
        if (!ctrl_) return false;
        const MaaCtrlId id = MaaControllerPostTouchUp(ctrl_, contact);
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

    bool click(int x, int y, int contact, int pressure) override {
        if (!ctrl_) return false;
        const MaaCtrlId id = MaaControllerPostClickV2(ctrl_, x, y, contact, pressure);
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

    bool swipe(int x1, int y1, int x2, int y2, int duration_ms, int contact, int pressure) override {
        if (!ctrl_) return false;
        const MaaCtrlId id = MaaControllerPostSwipeV2(ctrl_, x1, y1, x2, y2, duration_ms, contact, pressure);
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

private:
    MaaController* ctrl_ = nullptr;
};

class MaaTextInputProvider final : public petit::IInputTextProvider {
public:
    explicit MaaTextInputProvider(MaaController* ctrl) : ctrl_(ctrl) {}

    bool input_text(std::string_view text) override {
        if (!ctrl_ || text.empty()) return false;
        const std::string owned(text);
        const MaaCtrlId id = MaaControllerPostInputText(ctrl_, owned.c_str());
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

private:
    MaaController* ctrl_ = nullptr;
};

class MaaAppLauncher final : public petit::IAppLauncher {
public:
    explicit MaaAppLauncher(MaaController* ctrl) : ctrl_(ctrl) {}

    bool start_app(std::string_view package_or_intent) override {
        if (!ctrl_ || package_or_intent.empty()) return false;
        const std::string owned(package_or_intent);
        const MaaCtrlId id = MaaControllerPostStartApp(ctrl_, owned.c_str());
        return id != MaaInvalidId && MaaControllerWait(ctrl_, id) == MaaStatus_Succeeded;
    }

private:
    MaaController* ctrl_ = nullptr;
};

class MaaFrameSource final : public petit::IFrameSource {
public:
    explicit MaaFrameSource(MaaController* ctrl) : ctrl_(ctrl) {}

    petit::Result<petit::Image> capture() override {
        if (!ctrl_) return petit::Result<petit::Image>::failure("MaaController 为空");
        const MaaCtrlId cid = MaaControllerPostScreencap(ctrl_);
        if (cid == MaaInvalidId || MaaControllerWait(ctrl_, cid) != MaaStatus_Succeeded) {
            return petit::Result<petit::Image>::failure("MaaControllerPostScreencap 失败");
        }
        MaaImageBuffer* buf = MaaImageBufferCreate();
        if (!buf) return petit::Result<petit::Image>::failure("MaaImageBufferCreate 返回空");
        const MaaBool ok = MaaControllerCachedImage(ctrl_, buf);
        if (!ok || MaaImageBufferIsEmpty(buf)) {
            MaaImageBufferDestroy(buf);
            return petit::Result<petit::Image>::failure("MaaControllerCachedImage 为空");
        }
        const int32_t w = MaaImageBufferWidth(buf);
        const int32_t h = MaaImageBufferHeight(buf);
        const int32_t c = MaaImageBufferChannels(buf);
        const auto* raw = static_cast<const std::uint8_t*>(MaaImageBufferGetRawData(buf));
        if (!raw || w <= 0 || h <= 0 || (c != 1 && c != 3 && c != 4)) {
            MaaImageBufferDestroy(buf);
            return petit::Result<petit::Image>::failure("MaaImageBuffer 几何或通道数不受支持");
        }
        petit::Image img = petit::Image::from_raw(raw, w, h, c);
        MaaImageBufferDestroy(buf);
        return petit::Result<petit::Image>::success(std::move(img));
    }

private:
    MaaController* ctrl_ = nullptr;
};

std::string fetch_reco_detail_json(MaaTasker* tasker, MaaRecoId rid) {
    if (!tasker || rid == MaaInvalidId) return {};
    MaaStringBuffer* detail_buf = MaaStringBufferCreate();
    if (!detail_buf) return {};
    MaaBool hit = 0;
    const MaaBool got = MaaTaskerGetRecognitionDetail(
        tasker, rid, nullptr, nullptr, &hit, nullptr, detail_buf, nullptr, nullptr);
    std::string detail_json;
    if (got && !MaaStringBufferIsEmpty(detail_buf)) {
        detail_json.assign(MaaStringBufferGet(detail_buf),
                           static_cast<std::size_t>(MaaStringBufferSize(detail_buf)));
    }
    MaaStringBufferDestroy(detail_buf);
    return detail_json;
}

MaaImageBuffer* make_cv8uc3_buffer(const petit::Image& bgr) {
    MaaImageBuffer* img_buf = MaaImageBufferCreate();
    if (!img_buf) return nullptr;
    constexpr int32_t kCv8UC3 = 16;
    MaaImageBufferSetRawData(img_buf,
                             const_cast<std::uint8_t*>(bgr.data()),
                             bgr.width(),
                             bgr.height(),
                             kCv8UC3);
    return img_buf;
}

// 委派 MaaFramework 内置 PP-OCRv6。
class MaaOcrProvider final : public petit::IOcrProvider {
public:
    MaaOcrProvider(MaaContext* ctx, MaaTasker* tasker) : ctx_(ctx), tasker_(tasker) {}

    std::vector<petit::OcrHit> recognize(const petit::ImageView& frame, const petit::Rect& roi) override {
        std::vector<petit::OcrHit> out;
        if (!ctx_ || !tasker_ || frame.empty() || roi.empty()) return out;
        const petit::Image bgr = petit::to_bgr24(frame);
        MaaImageBuffer* img_buf = make_cv8uc3_buffer(bgr);
        if (!img_buf) return out;

        petit::JsonValue roi_arr = petit::JsonValue::array();
        roi_arr.push_back(roi.x);
        roi_arr.push_back(roi.y);
        roi_arr.push_back(roi.w);
        roi_arr.push_back(roi.h);

        petit::JsonValue direct_param = petit::JsonValue::object();
        direct_param.set("roi", roi_arr);

        MaaRecoId rid = MaaContextRunRecognitionDirect(ctx_, "OCR", direct_param.dump().c_str(), img_buf);
        if (rid == MaaInvalidId) {
            petit::JsonValue node_cfg = petit::JsonValue::object();
            node_cfg.set("recognition", "OCR");
            node_cfg.set("roi", roi_arr);
            petit::JsonValue override_root = petit::JsonValue::object();
            override_root.set("PetitOcrRegion", std::move(node_cfg));
            rid = MaaContextRunRecognition(ctx_, "PetitOcrRegion", override_root.dump().c_str(), img_buf);
        }
        MaaImageBufferDestroy(img_buf);

        const std::string detail_json = fetch_reco_detail_json(tasker_, rid);
        if (detail_json.empty()) return out;
        auto parsed = petit::parse_json(detail_json);
        if (!parsed.ok() || !parsed.value.is_object()) return out;
        const auto* arr = parsed.value.find("all");
        if (!arr || !arr->is_array()) arr = parsed.value.find("filtered");
        if (!arr || !arr->is_array()) return out;

        for (const auto& item : arr->as_array()) {
            if (!item.is_object()) continue;
            const auto* tv = item.find("text");
            if (!tv || !tv->is_string() || tv->as_string().empty()) continue;
            petit::OcrHit oh{};
            oh.text = tv->as_string();
            if (const auto* sv = item.find("score"); sv && sv->is_number()) {
                oh.score = sv->as_double(1.0);
            }
            if (const auto* bv = item.find("box"); bv && bv->is_array() && bv->as_array().size() >= 4) {
                const auto& b = bv->as_array();
                oh.box = {b[0].as_int(), b[1].as_int(), b[2].as_int(), b[3].as_int()};
            }
            out.push_back(std::move(oh));
        }
        return out;
    }

private:
    MaaContext* ctx_ = nullptr;
    MaaTasker* tasker_ = nullptr;
};

// 委派 MaaFramework v5.16.1 原生 NeuralNetworkDetect（零 ORT struct 偏移风险，复用 session 缓存）。
class MaaNeuralFishProvider final : public petit::INeuralDetectProvider {
public:
    MaaNeuralFishProvider(MaaContext* ctx,
                          MaaTasker* tasker,
                          std::string model_rel_path,
                          bool is_multiclass,
                          petit::InferenceEp ep = petit::InferenceEp::Auto,
                          const petit::CoordMapper* mapper = nullptr)
        : ctx_(ctx),
          tasker_(tasker),
          model_rel_path_(std::move(model_rel_path)),
          is_multiclass_(is_multiclass),
          ep_(ep),
          mapper_(mapper),
          available_(ctx != nullptr && tasker != nullptr && !model_rel_path_.empty()) {}

    bool is_available() const override { return available_ && !disabled_after_err_; }

    void set_inference_ep(petit::InferenceEp ep) {
        if (ep_ != ep) {
            ep_ = ep;
            ep_applied_ = false;
        }
    }

    std::vector<petit::FishDetection> detect_fish(const petit::ImageView& frame,
                                                  const petit::Rect& roi,
                                                  double conf_threshold) override {
        if (!is_available() || frame.empty() || roi.empty()) return {};
        ensure_inference_ep_applied();
        petit::Image masked = petit::to_bgr24(frame);
        if (mapper_ != nullptr &&
            mapper_->frame_width() == masked.width() &&
            mapper_->frame_height() == masked.height()) {
            petit::mask_hud_for_fish_detect(masked, *mapper_);
        } else {
            const petit::CoordMapper local_mapper(
                masked.width(), masked.height(),
                mapper_ != nullptr ? mapper_->safe_insets() : petit::Insets{});
            petit::mask_hud_for_fish_detect(masked, local_mapper);
        }
        MaaImageBuffer* img_buf = make_cv8uc3_buffer(masked);
        if (!img_buf) return {};

        const std::string param = is_multiclass_
            ? petit::build_maa_multiclass_detect_param(
                  model_rel_path_, petit::default_multiclass_label_list(), {0}, conf_threshold, roi, ep_)
            : petit::build_maa_nn_detect_param(roi, model_rel_path_, conf_threshold, 0, ep_);
        MaaRecoId rid = MaaContextRunRecognitionDirect(ctx_, "NeuralNetworkDetect", param.c_str(), img_buf);
        if (rid == MaaInvalidId) {
            petit::JsonValue roi_arr = petit::JsonValue::array();
            roi_arr.push_back(roi.x);
            roi_arr.push_back(roi.y);
            roi_arr.push_back(roi.w);
            roi_arr.push_back(roi.h);
            petit::JsonValue thr_arr = petit::JsonValue::array();
            thr_arr.push_back(conf_threshold);
            petit::JsonValue node = petit::JsonValue::object();
            node.set("recognition", "NeuralNetworkDetect");
            node.set("model", model_rel_path_);
            node.set("roi", std::move(roi_arr));
            node.set("threshold", std::move(thr_arr));
            if (is_multiclass_) {
                petit::JsonValue labels_arr = petit::JsonValue::array();
                for (std::string_view lbl : petit::kDefaultMultiClassLabels) {
                    labels_arr.push_back(std::string(lbl));
                }
                node.set("labels", std::move(labels_arr));
            }
            petit::JsonValue root = petit::JsonValue::object();
            root.set("PetitFishOnnxDetect", std::move(node));
            rid = MaaContextRunRecognition(ctx_, "PetitFishOnnxDetect", root.dump().c_str(), img_buf);
        }
        MaaImageBufferDestroy(img_buf);

        if (rid == MaaInvalidId) {
            // 连续失败后优雅降级为纯视觉多光照鱼影检测，避免每帧重复 RPC 报错。
            if (++fail_streak_ >= 3) {
                disabled_after_err_ = true;
                log_stderr("警告: NeuralNetworkDetect 连续失败，已优雅降级为纯视觉鱼影检测");
            }
            return {};
        }
        fail_streak_ = 0;
        return petit::parse_maa_nn_detect_detail(fetch_reco_detail_json(tasker_, rid), conf_threshold, 0);
    }

private:
    void ensure_inference_ep_applied() {
        if (ep_applied_) return;
        ep_applied_ = true;
        MaaTasker* effective_tasker = tasker_ ? tasker_ : (ctx_ ? MaaContextGetTasker(ctx_) : nullptr);
        MaaResource* res = effective_tasker ? MaaTaskerGetResource(effective_tasker) : nullptr;
        if (!res) {
            if (ep_ != petit::InferenceEp::Auto) {
                log_diag("提示: 无法获取 MaaResource，跳过 InferenceEp=" +
                         std::string(petit::inference_ep_to_string(ep_)) + " 设置");
            }
            return;
        }
        const std::int32_t ep_val = petit::inference_ep_to_maa_value(ep_);
        static std::mutex g_ep_mutex;
        static MaaResource* g_last_res = nullptr;
        static std::int32_t g_last_ep_val = 0;
        std::lock_guard<std::mutex> lk(g_ep_mutex);
        if (g_last_res == res && g_last_ep_val == ep_val) {
            return;
        }
        // 默认 Auto(0) 首次初始化时不发额外 RPC，确保既有路径行为 100% 不变。
        if (g_last_res != res && ep_ == petit::InferenceEp::Auto) {
            g_last_res = res;
            g_last_ep_val = ep_val;
            return;
        }
        // libMaaAgentServer.so 已导出 MaaTaskerGetResource / MaaResourceSetOption；
        // 按 MaaDef.h 约定，一旦开始 MaaResourcePost*，切换至/离 NCNN 会返回 false（需 MaaResourceClear）。
        MaaInferenceExecutionProvider opt_val = ep_val;
        const MaaBool ok = MaaResourceSetOption(
            res,
            MaaResOption_InferenceExecutionProvider,
            &opt_val,
            static_cast<MaaOptionValueSize>(sizeof(opt_val)));
        g_last_res = res;
        g_last_ep_val = ep_val;
        if (ok == 0) {
            log_diag("提示: MaaResourceSetOption(InferenceExecutionProvider=" +
                     std::string(petit::inference_ep_to_string(ep_)) +
                     ", val=" + std::to_string(ep_val) +
                     ") 返回 false（资源可能已加载或当前构建不支持该 EP），保持现有后端");
        } else {
            log_diag("已应用 InferenceExecutionProvider=" +
                     std::string(petit::inference_ep_to_string(ep_)) +
                     " (val=" + std::to_string(ep_val) + ")");
        }
    }

    MaaContext* ctx_ = nullptr;
    MaaTasker* tasker_ = nullptr;
    std::string model_rel_path_;
    bool is_multiclass_ = false;
    petit::InferenceEp ep_ = petit::InferenceEp::Auto;
    const petit::CoordMapper* mapper_ = nullptr;
    bool available_ = false;
    bool ep_applied_ = false;
    bool disabled_after_err_ = false;
    int fail_streak_ = 0;
};

struct AgentRuntime {
    petit::ResourceResolver resolver;
    petit::BackendCapability capability;
    petit::Insets safe_insets;
    std::string display_mode;
    bool fish_model_present = false;
    bool fish_model_is_multiclass = false;
    std::string fish_model_rel_path;
    petit::InferenceEp inference_ep = petit::InferenceEp::Auto;

    void init_from_env() {
        std::error_code ec;
        const auto cwd = std::filesystem::current_path(ec);
        resolver = petit::ResourceResolver::from_environment(ec ? std::filesystem::path(".") : cwd);

        const auto mode_str = get_env_str("PETIT_BACKEND_MODE", "shizuku");
        capability = petit::capability_for_backend(petit::parse_backend_mode(mode_str));
        display_mode = get_env_str("PETIT_DISPLAY_MODE", "virtual");
        inference_ep = petit::parse_inference_ep(get_env_str("PETIT_INFERENCE_EP", "auto"));

        const auto insets_str = get_env_str("PETIT_SAFE_INSETS", "0,0,0,0");
        auto parsed_insets = petit::CoordMapper::parse_safe_insets(insets_str);
        if (parsed_insets.ok()) {
            safe_insets = parsed_insets.value;
        } else {
            log_stderr("警告: " + parsed_insets.error + "，已回退 0,0,0,0");
            safe_insets = {};
        }

        // MaaFramework NeuralNetworkDetect 相对 model/detect/ 解析路径，同时兼容旧 overrides/model/fishing/。
        // 优先自动选择 M5 多类别模型 petit_multi_n.onnx，缺失时无缝回退 legacy fish_n_640.onnx。
        const bool has_multi =
            resolver.resolve_model("detect/fishing/petit_multi_n.onnx").has_value() ||
            resolver.resolve_model("fishing/petit_multi_n.onnx").has_value();
        const bool has_legacy =
            resolver.resolve_model("detect/fishing/fish_n_640.onnx").has_value() ||
            resolver.resolve_model("fishing/fish_n_640.onnx").has_value();
        if (has_multi) {
            fish_model_present = true;
            fish_model_is_multiclass = true;
            fish_model_rel_path = "fishing/petit_multi_n.onnx";
        } else if (has_legacy) {
            fish_model_present = true;
            fish_model_is_multiclass = false;
            fish_model_rel_path = "fishing/fish_n_640.onnx";
        } else {
            fish_model_present = false;
            fish_model_is_multiclass = false;
            fish_model_rel_path.clear();
        }
        const auto ort = petit::probe_onnxruntime_library("libonnxruntime.so");
        const std::string fish_model_tag = fish_model_present
            ? std::string(fish_model_is_multiclass ? "ready:petit_multi_n.onnx" : "ready:fish_n_640.onnx")
            : std::string("absent");

        log_diag("启动参数 v0.2 backend=" + std::string(petit::backend_mode_to_string(capability.mode)) +
                 " display=" + display_mode +
                 " insets=" + insets_str +
                 " ep=" + std::string(petit::inference_ep_to_string(inference_ep)) +
                 " fish_onnx=" + fish_model_tag +
                 " ort=" + (ort.loaded ? (ort.version_string + "/api" + std::to_string(ort.negotiated_api_version))
                                        : ("degraded:" + ort.error)));
    }
};

struct ActionSession {
    MaaTasker* tasker = nullptr;
    MaaController* ctrl = nullptr;
    SystemClock clock;
    MaaTouchBackend touch_backend;
    petit::TouchGuard touch_guard;
    MaaTextInputProvider text_input;
    MaaAppLauncher app_launcher;
    MaaFrameSource frame_source;
    MaaOcrProvider ocr;
    MaaNeuralFishProvider nn_fish;
    petit::ThermalPolicy thermal;
    petit::CoordMapper mapper;
    petit::BiteDetector bite;
    petit::FoodVision food;
    petit::DialogueDetector dialogue;
    petit::TemplateHudProbe hud_probe;
    petit::VisionBundle vision;
    petit::TaskContext task_ctx;

    ActionSession(MaaContext* ctx, const AgentRuntime& rt, bool load_v2_vision)
        : tasker(MaaContextGetTasker(ctx)),
          ctrl(tasker ? MaaTaskerGetController(tasker) : nullptr),
          touch_backend(ctrl),
          touch_guard(touch_backend, rt.capability),
          text_input(ctrl),
          app_launcher(ctrl),
          frame_source(ctrl),
          ocr(ctx, tasker),
          nn_fish(ctx, tasker, rt.fish_model_rel_path, rt.fish_model_is_multiclass, rt.inference_ep, &mapper),
          thermal(petit::ThermalPolicy::from_environment()),
          mapper(1280, 720, rt.safe_insets) {
        auto first = frame_source.capture();
        if (first.ok()) {
            mapper.update_frame_geometry(first.value.width(), first.value.height(), rt.safe_insets);
        } else if (ctrl) {
            int32_t rw = 0, rh = 0;
            if (MaaControllerGetResolution(ctrl, &rw, &rh) && rw > 0 && rh > 0) {
                mapper.update_frame_geometry(rw, rh, rt.safe_insets);
            }
        }
        if (auto pr = mapper.load_profiles(rt.resolver); !pr.ok()) {
            log_stderr("警告: 加载校准 profile 失败: " + pr.error);
        }
        (void)bite.load_from_resolver(rt.resolver, mapper.scale());
        (void)food.load_from_resolver(rt.resolver);
        (void)dialogue.load_from_resolver(rt.resolver);
        (void)hud_probe.load_from_resolver(rt.resolver);
        if (load_v2_vision) {
            std::vector<std::string> warns;
            vision.load_from_resolver(rt.resolver, &warns);
            for (const auto& w : warns) {
                log_diag("提示(模板可选): " + w);
            }
        }

        task_ctx.frames = &frame_source;
        task_ctx.touch = &touch_guard;
        task_ctx.ocr = &ocr;
        task_ctx.clock = &clock;
        task_ctx.mapper = &mapper;
        task_ctx.thermal = &thermal;
        task_ctx.bite = &bite;
        task_ctx.food = &food;
        task_ctx.dialogue = &dialogue;
        task_ctx.hud_probe = hud_probe.has_rod_template() ? &hud_probe : nullptr;
        task_ctx.text_input = &text_input;
        task_ctx.app_launcher = &app_launcher;
        task_ctx.nn_detect = nn_fish.is_available() ? &nn_fish : nullptr;
        task_ctx.resolver = &rt.resolver;
        task_ctx.vision = &vision;
        task_ctx.request_task_stop = [this]() {
            if (tasker != nullptr) {
                (void)MaaTaskerPostStop(tasker);
            }
        };
        task_ctx.is_stopping = [this]() {
            return g_signal_stop.load(std::memory_order_relaxed) ||
                   (tasker != nullptr && MaaTaskerStopping(tasker) != 0);
        };
        task_ctx.log = log_from_ctx;
    }
};

template <typename Fn>
MaaBool run_guarded(MaaContext* context,
                    const char* custom_action_param,
                    void* trans_arg,
                    const char* name,
                    bool load_v2_vision,
                    Fn&& fn) {
    const auto* rt = static_cast<const AgentRuntime*>(trans_arg);
    if (!context || !rt) return 0;
    try {
        ActionSession session(context, *rt, load_v2_vision);
        if (!session.ctrl) {
            log_stderr(std::string(name) + ": 无法获取 MaaController");
            return 0;
        }
        return fn(session.task_ctx, safe_sv(custom_action_param)) ? 1 : 0;
    } catch (const std::exception& e) {
        log_stderr(std::string(name) + " 异常: " + e.what());
        return 0;
    } catch (...) {
        log_stderr(std::string(name) + " 未知异常");
        return 0;
    }
}

#define DEFINE_ACTION(fn_name, action_label, need_v2, body)                                            \
    MaaBool MAA_CALL fn_name(MaaContext* context, MaaTaskId, const char*, const char*,                 \
                             const char* param, MaaRecoId, const MaaRect*, void* trans_arg) {          \
        return run_guarded(context, param, trans_arg, action_label, need_v2,                           \
                           [](petit::TaskContext& ctx, std::string_view p) -> bool { body });          \
    }

DEFINE_ACTION(act_start_game, "PetitStartGame", true, {
    const auto r = petit::run_start_game(ctx, petit::StartGameConfig::from_json(p));
    const std::string line = "启动进游" + std::string(r.success ? "成功" : "未完成") +
                             "（耗时 " + std::to_string(static_cast<int>(r.elapsed_s)) + "s，点击开始 " +
                             std::to_string(r.start_clicks) + " / 进入 " + std::to_string(r.enter_clicks) +
                             " / 关弹窗 " + std::to_string(r.popups_dismissed) + "）：" + r.message;
    log_user(r.success ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.success;
})
DEFINE_ACTION(act_claim_mail, "PetitClaimMail", true, {
    const auto r = petit::run_claim_mail(ctx, petit::ClaimMailConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_claim_summary_cn("飞件箱", r));
    return r.ok;
})
DEFINE_ACTION(act_claim_events, "PetitClaimEvents", true, {
    const auto r = petit::run_claim_events(ctx, petit::ClaimEventsConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_claim_summary_cn("活动中心", r));
    return r.ok;
})
DEFINE_ACTION(act_claim_footprints, "PetitClaimFootprints", true, {
    const auto r = petit::run_claim_footprints(ctx, petit::ClaimFootprintsConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_claim_summary_cn("络米足迹", r));
    return r.ok;
})
DEFINE_ACTION(act_claim_encyclopedia, "PetitClaimEncyclopedia", true, {
    const auto r = petit::run_claim_encyclopedia(ctx, petit::ClaimEncyclopediaConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_claim_summary_cn("万象收藏", r));
    return r.ok;
})
DEFINE_ACTION(act_claim_bazaar_daily, "PetitClaimBazaarDaily", true, {
    const auto r = petit::run_claim_bazaar_daily(ctx, petit::ClaimBazaarDailyConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_claim_summary_cn("街市每日交游", r));
    return r.ok;
})
DEFINE_ACTION(act_redeem_codes, "PetitRedeemCodes", true, {
    const auto r = petit::run_redeem_codes(ctx, petit::RedeemCodesConfig::from_json(p));
    const char* lvl = r.ok ? (r.retryable_errors > 0 ? "WARN" : "OK") : (ctx.should_stop() ? "WARN" : "ERR");
    log_user(lvl, r.message);
    return r.ok;
})
DEFINE_ACTION(act_npc_chat, "PetitNpcChat", true, {
    const auto r = petit::run_npc_chat(ctx, petit::NpcChatConfig::from_json(p));
    const std::string line = "友邻聊天：" + r.message + "（完成 " + std::to_string(r.rounds_completed) +
                             " 轮，取消输入弹窗 " + std::to_string(r.text_modals_cancelled) +
                             " 次，信标寻路 " + std::to_string(r.nav_attempts) + " 次）";
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.ok;
})
DEFINE_ACTION(act_fixed_fishing, "PetitFixedFishing", true, {
    const auto r = petit::run_fixed_fishing(ctx, petit::FixedFishingConfig::from_json(p));
    const bool stopped = (r.reason == petit::FishingStopReason::Stopped || r.reason == petit::FishingStopReason::ThermalPaused);
    const bool failed = (r.reason == petit::FishingStopReason::CaptureFailed);
    log_user(failed ? "ERR" : (stopped ? "WARN" : "OK"), format_fishing_summary_cn("定点钓鱼", r));
    return !failed && !ctx.should_stop();
})
DEFINE_ACTION(act_coastal_fishing, "PetitCoastalFishing", true, {
    const auto r = petit::run_coastal_fishing(ctx, petit::PatrolFishingConfig::from_json(p, 165.0));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_patrol_summary_cn("海岸巡海钓鱼", r));
    return r.ok;
})
DEFINE_ACTION(act_river_fishing, "PetitRiverFishing", true, {
    const auto r = petit::run_river_fishing(ctx, petit::PatrolFishingConfig::from_json(p, 120.0));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_patrol_summary_cn("河流巡逻钓鱼", r));
    return r.ok;
})
DEFINE_ACTION(act_bazaar_bridge_fishing, "PetitBazaarBridgeFishing", true, {
    const auto r = petit::run_bazaar_bridge_fishing(ctx, petit::PatrolFishingConfig::from_json(p, 140.0));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), format_patrol_summary_cn("街市绕桥钓鱼", r));
    return r.ok;
})
DEFINE_ACTION(act_coastal_pickup, "PetitCoastalPickup", true, {
    const auto r = petit::run_coastal_pickup(ctx, petit::CoastalPickupConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), r.message);
    return r.ok;
})
DEFINE_ACTION(act_exploration_assist, "PetitExplorationAssist", true, {
    const auto r = petit::run_exploration_assist(ctx, petit::ExplorationAssistConfig::from_json(p));
    const std::string line = "探索辅助（" + r.message + "）：拾取 " + std::to_string(r.pickups) +
                             "（拒收 " + std::to_string(r.pickups_rejected) + "），跳跃 " +
                             std::to_string(r.jumps) + "，钳子 " + std::to_string(r.tongs_caught) +
                             "，捕虫 " + std::to_string(r.bugs_caught) + "，收鱼 " +
                             std::to_string(r.fish_caught) + "，对话 " + std::to_string(r.dialogue_actions) +
                             "，补食 " + std::to_string(r.eat_actions) + "，烹饪 " +
                             std::to_string(r.cook_actions) + "，演奏 " + std::to_string(r.rhythm_songs) +
                             "，足迹 " + std::to_string(r.footprints_claimed) + "，收藏 " +
                             std::to_string(r.encyclopedia_claimed);
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.ok;
})
DEFINE_ACTION(act_auto_cooking, "PetitAutoCooking", true, {
    const auto r = petit::run_auto_cooking(ctx, petit::AutoCookingConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), r.message);
    return r.ok;
})
DEFINE_ACTION(act_auto_pickup, "PetitAutoPickup", true, {
    const auto r = petit::run_auto_pickup(ctx, petit::AutoPickupConfig::from_json(p));
    const std::string line = "自动拾取（" + r.message + "）：拾取 " + std::to_string(r.pickups) +
                             "，拒收/拦截 " + std::to_string(r.pickups_rejected);
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.ok;
})
DEFINE_ACTION(act_auto_bug_catch, "PetitAutoBugCatch", true, {
    const auto r = petit::run_auto_bug_catch(ctx, petit::YellowCatchTaskConfig::from_json(p));
    const std::string line = "自动捕虫（" + r.message + "）：捕获 " + std::to_string(r.bugs_caught) +
                             "，补食 " + std::to_string(r.eat_actions);
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.ok;
})
DEFINE_ACTION(act_auto_tongs, "PetitAutoTongs", true, {
    const auto r = petit::run_auto_tongs(ctx, petit::YellowCatchTaskConfig::from_json(p));
    const std::string line = "自动赶海钳（" + r.message + "）：捕获 " + std::to_string(r.tongs_caught) +
                             "，补食 " + std::to_string(r.eat_actions);
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return r.ok;
})
DEFINE_ACTION(act_auto_rhythm, "PetitAutoRhythm", true, {
    const auto r = petit::run_auto_rhythm(ctx, petit::AutoRhythmConfig::from_json(p));
    log_user(r.ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), r.message);
    return r.ok;
})
DEFINE_ACTION(act_auto_reel, "PetitAutoReel", false, {
    const auto r = petit::run_auto_reel(ctx, petit::AutoReelConfig::from_json(p));
    const bool stopped = (r.reason == petit::FishingStopReason::Stopped || r.reason == petit::FishingStopReason::ThermalPaused);
    const bool failed = (r.reason == petit::FishingStopReason::CaptureFailed);
    log_user(failed ? "ERR" : (stopped ? "WARN" : "OK"), format_fishing_summary_cn("自动提竿收线", r));
    return !failed && !ctx.should_stop();
})
DEFINE_ACTION(act_auto_eat, "PetitAutoEat", false, {
    const auto r = petit::run_auto_eat(ctx, petit::AutoEatConfig::from_json(p), false);
    const bool ok = (r.outcome != petit::EatOutcome::CaptureFailed && !ctx.should_stop());
    const std::string line = "自动补食：尝试 " + std::to_string(r.attempts) + " 次，过饱取消 " +
                             std::string(r.overeat_cancelled ? "是" : "否") + "，" + r.message;
    log_user(ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return ok;
})
DEFINE_ACTION(act_auto_dialogue, "PetitAutoDialogue", false, {
    const auto r = petit::run_auto_dialogue(ctx, petit::AutoDialogueConfig::from_json(p));
    const bool ok = (r.reason != petit::DialogueStopReason::CaptureFailed && !ctx.should_stop());
    const std::string line = "自动对话：点击 " + std::to_string(r.taps) + " 次，等待省略号 " +
                             std::to_string(r.waiting_dots_polls) + " 次，" + r.message;
    log_user(ok ? "OK" : (ctx.should_stop() ? "WARN" : "ERR"), line);
    return ok;
})
DEFINE_ACTION(act_auto_navigate, "PetitAutoNavigate", true, {
    const auto r = petit::run_auto_navigate(ctx, petit::AutoNavigateConfig::from_json(p));
    const std::string line = "信标寻路：" + r.message + "（耗时 " +
                             std::to_string(static_cast<int>(r.elapsed_s)) + "s，命中信标 " +
                             std::to_string(r.beacon_hits) + "，跳跃 " + std::to_string(r.jumps) +
                             "，绕行 " + std::to_string(r.flank_unsticks) + "，反转俯仰 " +
                             std::to_string(r.pitch_inversions) + "）";
    log_user((r.ok && r.arrived) ? "OK" : (ctx.should_stop() ? "WARN" : (r.ok ? "WARN" : "ERR")), line);
    return r.ok;
})
DEFINE_ACTION(act_inspect_ui, "PetitInspectUI", false, {
    const auto r = petit::run_inspect_ui(ctx, petit::InspectUiConfig::from_json(p));
    log_user(r.ok ? "OK" : "ERR", "界面诊断（OCR " + std::to_string(r.ocr_hits_total) + " 条）：" + r.message);
    return r.ok;
})
DEFINE_ACTION(act_island_map_init, "PetitIslandMapInit", true, {
    return petit::run_island_map_init(ctx, petit::nav::IslandMapInitConfig::from_json(p));
})
DEFINE_ACTION(act_island_map_update, "PetitIslandMapUpdate", true, {
    return petit::run_island_map_update(ctx, petit::nav::IslandMapUpdateConfig::from_json(p));
})
DEFINE_ACTION(act_auto_woodcutting, "PetitAutoWoodcutting", true, {
    return petit::run_auto_woodcutting(ctx, petit::nav::AutoWoodcuttingConfig::from_json(p));
})

#undef DEFINE_ACTION

} // namespace

int main(int argc, char** argv) {
    // 离线视觉探针模式：必须在 MaaAgentServerStartUp 之前分支返回，绝不阻塞在 RPC socket。
    if (argc >= 2 && argv[1] != nullptr && std::string_view(argv[1]) == "--probe") {
        return petit::run_probe_cli(argc, argv);
    }
    if (argc < 2 || argv[argc - 1] == nullptr || argv[argc - 1][0] == '\0') {
        std::fprintf(stderr, "usage: %s [args...] <socket_identifier>\n",
                     argc > 0 ? argv[0] : "libpetit_agent.so");
        return 2;
    }
    const char* identifier = argv[argc - 1];

    std::signal(SIGINT, handle_termination_signal);
    std::signal(SIGTERM, handle_termination_signal);

    AgentRuntime runtime;
    runtime.init_from_env();

    struct ActionReg { const char* name; MaaCustomActionCallback cb; };
    // 注册全量 27 个自定义 Action（26 个任务 Action + PetitStartApp 串联的 PetitStartGame，配合 2 个内置 StartApp/StopApp 覆盖全 28 任务）。
    const ActionReg kActions[] = {
        {"PetitStartGame", act_start_game},
        {"PetitClaimMail", act_claim_mail},
        {"PetitClaimEvents", act_claim_events},
        {"PetitClaimFootprints", act_claim_footprints},
        {"PetitClaimEncyclopedia", act_claim_encyclopedia},
        {"PetitClaimBazaarDaily", act_claim_bazaar_daily},
        {"PetitRedeemCodes", act_redeem_codes},
        {"PetitNpcChat", act_npc_chat},
        {"PetitFixedFishing", act_fixed_fishing},
        {"PetitCoastalFishing", act_coastal_fishing},
        {"PetitRiverFishing", act_river_fishing},
        {"PetitBazaarBridgeFishing", act_bazaar_bridge_fishing},
        {"PetitCoastalPickup", act_coastal_pickup},
        {"PetitExplorationAssist", act_exploration_assist},
        {"PetitAutoCooking", act_auto_cooking},
        {"PetitAutoPickup", act_auto_pickup},
        {"PetitAutoBugCatch", act_auto_bug_catch},
        {"PetitAutoTongs", act_auto_tongs},
        {"PetitAutoRhythm", act_auto_rhythm},
        {"PetitAutoReel", act_auto_reel},
        {"PetitAutoEat", act_auto_eat},
        {"PetitAutoDialogue", act_auto_dialogue},
        {"PetitAutoNavigate", act_auto_navigate},
        {"PetitInspectUI", act_inspect_ui},
        {"PetitIslandMapInit", act_island_map_init},
        {"PetitIslandMapUpdate", act_island_map_update},
        {"PetitAutoWoodcutting", act_auto_woodcutting},
    };
    for (const auto& reg : kActions) {
        if (!MaaAgentServerRegisterCustomAction(reg.name, reg.cb, &runtime)) {
            log_stderr(std::string("注册自定义 Action 失败: ") + reg.name);
            return 1;
        }
    }

    log_diag(std::string("已注册 27 个自定义 Action，连接 MaaAgentClient identifier=") + identifier);
    if (!MaaAgentServerStartUp(identifier)) {
        log_stderr("MaaAgentServerStartUp 失败");
        return 1;
    }

    std::atomic<bool> join_done{false};
    std::thread stop_watchdog([&join_done]() {
        while (!join_done.load(std::memory_order_relaxed)) {
            if (g_signal_stop.load(std::memory_order_relaxed)) {
                MaaAgentServerShutDown();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    MaaAgentServerJoin();
    join_done.store(true, std::memory_order_relaxed);
    if (stop_watchdog.joinable()) stop_watchdog.join();
    MaaAgentServerShutDown();
    log_diag("Agent 正常退出");
    return 0;
}
