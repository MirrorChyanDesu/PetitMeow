#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#if defined(HAS_MAA_FRAMEWORK_HEADERS)
#include <MaaFramework/Instance/MaaController.h>
#include <MaaFramework/Instance/MaaCustomController.h>
#include <MaaFramework/MaaDef.h>
#include <MaaFramework/Utility/MaaBuffer.h>
#else
extern "C" {
typedef uint8_t MaaBool;
typedef uint64_t MaaSize;
typedef uint64_t MaaControllerFeature;
typedef struct MaaStringBuffer MaaStringBuffer;
typedef struct MaaImageBuffer MaaImageBuffer;
typedef struct MaaController MaaController;
typedef void* MaaImageRawData;
#define MaaControllerFeature_None 0

struct MaaCustomControllerCallbacks {
    MaaBool (*connect)(void* trans_arg);
    MaaBool (*connected)(void* trans_arg);
    MaaBool (*request_uuid)(void* trans_arg, MaaStringBuffer* buffer);
    MaaControllerFeature (*get_features)(void* trans_arg);
    MaaBool (*start_app)(const char* intent, void* trans_arg);
    MaaBool (*stop_app)(const char* intent, void* trans_arg);
    MaaBool (*screencap)(void* trans_arg, MaaImageBuffer* buffer);
    MaaBool (*click)(int32_t x, int32_t y, void* trans_arg);
    MaaBool (*swipe)(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t duration, void* trans_arg);
    MaaBool (*touch_down)(int32_t contact, int32_t x, int32_t y, int32_t pressure, void* trans_arg);
    MaaBool (*touch_move)(int32_t contact, int32_t x, int32_t y, int32_t pressure, void* trans_arg);
    MaaBool (*touch_up)(int32_t contact, void* trans_arg);
    MaaBool (*click_key)(int32_t keycode, void* trans_arg);
    MaaBool (*input_text)(const char* text, void* trans_arg);
    MaaBool (*key_down)(int32_t keycode, void* trans_arg);
    MaaBool (*key_up)(int32_t keycode, void* trans_arg);
    MaaBool (*scroll)(int32_t dx, int32_t dy, void* trans_arg);
    MaaBool (*relative_move)(int32_t dx, int32_t dy, void* trans_arg);
    MaaBool (*shell)(const char* cmd, int64_t timeout, void* trans_arg, MaaStringBuffer* buffer);
    MaaBool (*inactive)(void* trans_arg);
    MaaBool (*get_info)(void* trans_arg, MaaStringBuffer* buffer);
};
}
#endif

namespace {

constexpr const char* kLogTag = "PetitCustomCtrl";
constexpr int32_t kCv8UC3 = 16;  // OpenCV CV_8UC3 = CV_MAKETYPE(CV_8U=0, 3)

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, kLogTag, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, kLogTag, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kLogTag, __VA_ARGS__)

using FnMaaCustomControllerCreate = MaaController* (*)(MaaCustomControllerCallbacks*, void*);
using FnMaaStringBufferSetEx = MaaBool (*)(MaaStringBuffer*, const char*, MaaSize);
using FnMaaImageBufferSetRawData = MaaBool (*)(MaaImageBuffer*, MaaImageRawData, int32_t, int32_t, int32_t);

struct MaaApiSymbols {
    void* lib_handle = nullptr;
    FnMaaCustomControllerCreate create_custom_controller = nullptr;
    FnMaaStringBufferSetEx string_buffer_set_ex = nullptr;
    FnMaaImageBufferSetRawData image_buffer_set_raw_data = nullptr;

    bool valid() const {
        return create_custom_controller != nullptr &&
               string_buffer_set_ex != nullptr &&
               image_buffer_set_raw_data != nullptr;
    }
};

std::mutex g_api_mutex;
MaaApiSymbols g_api;
JavaVM* g_vm = nullptr;

struct BgrFrameStore {
    std::mutex mutex;
    std::vector<uint8_t> bgr;
    std::vector<uint8_t> scratch;
    int32_t width = 0;
    int32_t height = 0;
    uint64_t seq = 0;
};

BgrFrameStore g_frame_store;

struct ControllerContext {
    jobject bridge_ref = nullptr;
    jmethodID mid_connect = nullptr;
    jmethodID mid_connected = nullptr;
    jmethodID mid_request_uuid = nullptr;
    jmethodID mid_start_app = nullptr;
    jmethodID mid_stop_app = nullptr;
    jmethodID mid_click = nullptr;
    jmethodID mid_swipe = nullptr;
    jmethodID mid_touch_down = nullptr;
    jmethodID mid_touch_move = nullptr;
    jmethodID mid_touch_up = nullptr;
    jmethodID mid_click_key = nullptr;
    jmethodID mid_input_text = nullptr;
    jmethodID mid_inactive = nullptr;
    std::atomic<bool> alive{true};
    MaaCustomControllerCallbacks callbacks{};
};

std::mutex g_ctx_mutex;
std::unordered_map<uintptr_t, std::unique_ptr<ControllerContext>> g_contexts;

// 保证 native 回调线程安全拿到 JNIEnv，若由本守卫 Attach 则退出时 Detach
class ScopedJniEnv {
public:
    ScopedJniEnv() {
        if (!g_vm) return;
        const jint rc = g_vm->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6);
        if (rc == JNI_OK) {
            return;
        }
        if (rc == JNI_EDETACHED) {
            JavaVMAttachArgs args{JNI_VERSION_1_6, "maa-custom-ctrl", nullptr};
            if (g_vm->AttachCurrentThread(&env_, &args) == JNI_OK) {
                attached_ = true;
            } else {
                env_ = nullptr;
            }
        }
    }

    ~ScopedJniEnv() {
        if (attached_ && g_vm) {
            g_vm->DetachCurrentThread();
        }
    }

    JNIEnv* get() const { return env_; }

private:
    JNIEnv* env_ = nullptr;
    bool attached_ = false;
};

bool ClearJniException(JNIEnv* env, const char* where) {
    if (!env->ExceptionCheck()) return false;
    LOGE("JNI exception inside %s", where);
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

bool EnsureMaaSymbols() {
    std::lock_guard<std::mutex> lock(g_api_mutex);
    if (g_api.valid()) return true;

    // 优先复用进程内 JNA 已加载的 libMaaFramework.so，避免重复加载
    void* handle = dlopen("libMaaFramework.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!handle) {
        handle = dlopen("libMaaFramework.so", RTLD_NOW | RTLD_GLOBAL);
    }
    if (!handle) {
        LOGE("dlopen(libMaaFramework.so) failed: %s", dlerror());
        return false;
    }
    g_api.lib_handle = handle;
    g_api.create_custom_controller =
        reinterpret_cast<FnMaaCustomControllerCreate>(dlsym(handle, "MaaCustomControllerCreate"));
    g_api.string_buffer_set_ex =
        reinterpret_cast<FnMaaStringBufferSetEx>(dlsym(handle, "MaaStringBufferSetEx"));
    g_api.image_buffer_set_raw_data =
        reinterpret_cast<FnMaaImageBufferSetRawData>(dlsym(handle, "MaaImageBufferSetRawData"));

    if (!g_api.valid()) {
        LOGE("dlsym missing MaaFramework custom controller symbols: %s", dlerror());
        return false;
    }
    return true;
}

void ConvertRgbaToBgr24(
    const uint8_t* __restrict src,
    uint8_t* __restrict dst,
    int32_t width,
    int32_t height,
    int32_t row_stride,
    int32_t pixel_stride) {
    for (int32_t y = 0; y < height; ++y) {
        const uint8_t* s = src + static_cast<size_t>(y) * static_cast<size_t>(row_stride);
        uint8_t* d = dst + static_cast<size_t>(y) * static_cast<size_t>(width) * 3;
        int32_t x = 0;
#if defined(__ARM_NEON)
        if (pixel_stride == 4) {
            for (; x <= width - 16; x += 16) {
                uint8x16x4_t rgba = vld4q_u8(s);
                s += 64;
                uint8x16x3_t bgr;
                bgr.val[0] = rgba.val[2];
                bgr.val[1] = rgba.val[1];
                bgr.val[2] = rgba.val[0];
                vst3q_u8(d, bgr);
                d += 48;
            }
            for (; x <= width - 8; x += 8) {
                uint8x8x4_t rgba = vld4_u8(s);
                s += 32;
                uint8x8x3_t bgr;
                bgr.val[0] = rgba.val[2];
                bgr.val[1] = rgba.val[1];
                bgr.val[2] = rgba.val[0];
                vst3_u8(d, bgr);
                d += 24;
            }
        }
#endif
        for (; x < width; ++x) {
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            s += pixel_stride;
            d += 3;
        }
    }
}

MaaBool CbConnect(void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_connect);
    return (!ClearJniException(env, "connect") && ok) ? 1 : 0;
}

MaaBool CbConnected(void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_connected);
    return (!ClearJniException(env, "connected") && ok) ? 1 : 0;
}

MaaBool CbRequestUuid(void* trans_arg, MaaStringBuffer* buffer) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !buffer || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    auto jstr = static_cast<jstring>(env->CallObjectMethod(ctx->bridge_ref, ctx->mid_request_uuid));
    if (ClearJniException(env, "request_uuid") || !jstr) {
        if (jstr) env->DeleteLocalRef(jstr);
        return 0;
    }
    const char* utf = env->GetStringUTFChars(jstr, nullptr);
    MaaBool ok = 0;
    if (utf) {
        ok = g_api.string_buffer_set_ex(buffer, utf, static_cast<MaaSize>(std::strlen(utf)));
        env->ReleaseStringUTFChars(jstr, utf);
    }
    env->DeleteLocalRef(jstr);
    return ok;
}

MaaControllerFeature CbGetFeatures(void* trans_arg) {
    (void)trans_arg;
    return MaaControllerFeature_None;
}

MaaBool CbStartApp(const char* intent, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    jstring j_intent = env->NewStringUTF(intent ? intent : "");
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_start_app, j_intent);
    env->DeleteLocalRef(j_intent);
    return (!ClearJniException(env, "start_app") && ok) ? 1 : 0;
}

MaaBool CbStopApp(const char* intent, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    jstring j_intent = env->NewStringUTF(intent ? intent : "");
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_stop_app, j_intent);
    env->DeleteLocalRef(j_intent);
    return (!ClearJniException(env, "stop_app") && ok) ? 1 : 0;
}

MaaBool CbScreencap(void* trans_arg, MaaImageBuffer* buffer) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !buffer || !ctx->alive.load(std::memory_order_acquire)) return 0;
    // 直接从 C++ 最新 BGR24 帧缓存拷贝给 MaaFramework，避免逐帧跨 JNI/JNA 分配大数组
    std::lock_guard<std::mutex> lock(g_frame_store.mutex);
    if (g_frame_store.width <= 0 || g_frame_store.height <= 0 || g_frame_store.bgr.empty()) {
        return 0;
    }
    return g_api.image_buffer_set_raw_data(
        buffer,
        g_frame_store.bgr.data(),
        g_frame_store.width,
        g_frame_store.height,
        kCv8UC3);
}

MaaBool CbClick(int32_t x, int32_t y, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_click, x, y);
    return (!ClearJniException(env, "click") && ok) ? 1 : 0;
}

MaaBool CbSwipe(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t duration, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_swipe, x1, y1, x2, y2, duration);
    return (!ClearJniException(env, "swipe") && ok) ? 1 : 0;
}

MaaBool CbTouchDown(int32_t contact, int32_t x, int32_t y, int32_t pressure, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_touch_down, contact, x, y, pressure);
    return (!ClearJniException(env, "touch_down") && ok) ? 1 : 0;
}

MaaBool CbTouchMove(int32_t contact, int32_t x, int32_t y, int32_t pressure, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_touch_move, contact, x, y, pressure);
    return (!ClearJniException(env, "touch_move") && ok) ? 1 : 0;
}

MaaBool CbTouchUp(int32_t contact, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_touch_up, contact);
    return (!ClearJniException(env, "touch_up") && ok) ? 1 : 0;
}

MaaBool CbClickKey(int32_t keycode, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_click_key, keycode);
    return (!ClearJniException(env, "click_key") && ok) ? 1 : 0;
}

MaaBool CbInputText(const char* text, void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 0;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 0;
    jstring j_text = env->NewStringUTF(text ? text : "");
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_input_text, j_text);
    env->DeleteLocalRef(j_text);
    return (!ClearJniException(env, "input_text") && ok) ? 1 : 0;
}

MaaBool CbUnsupportedKey(int32_t, void*) {
    return 0;
}

MaaBool CbUnsupportedDelta(int32_t, int32_t, void*) {
    return 0;
}

MaaBool CbUnsupportedShell(const char*, int64_t, void*, MaaStringBuffer*) {
    return 0;
}

MaaBool CbInactive(void* trans_arg) {
    auto* ctx = static_cast<ControllerContext*>(trans_arg);
    if (!ctx || !ctx->alive.load(std::memory_order_acquire)) return 1;
    ScopedJniEnv jni;
    JNIEnv* env = jni.get();
    if (!env) return 1;
    const jboolean ok = env->CallBooleanMethod(ctx->bridge_ref, ctx->mid_inactive);
    return (!ClearJniException(env, "inactive") && ok) ? 1 : 0;
}

MaaBool CbGetInfo(void*, MaaStringBuffer* buffer) {
    if (!buffer || !g_api.string_buffer_set_ex) return 0;
    static constexpr const char kInfo[] = "{\"type\":\"android_accessibility\",\"capture\":\"media_projection\"}";
    return g_api.string_buffer_set_ex(buffer, kInfo, sizeof(kInfo) - 1);
}

void NativePushRgbaFrame(
    JNIEnv* env,
    jclass,
    jobject direct_buffer,
    jint width,
    jint height,
    jint row_stride,
    jint pixel_stride) {
    if (!direct_buffer || width <= 0 || height <= 0 || row_stride <= 0 || pixel_stride < 3) return;
    auto* src = static_cast<const uint8_t*>(env->GetDirectBufferAddress(direct_buffer));
    const jlong capacity = env->GetDirectBufferCapacity(direct_buffer);
    const size_t min_bytes =
        static_cast<size_t>(height - 1) * static_cast<size_t>(row_stride) +
        static_cast<size_t>(width - 1) * static_cast<size_t>(pixel_stride) + 3;
    if (!src || capacity < 0 || static_cast<size_t>(capacity) < min_bytes) {
        LOGW("Invalid RGBA buffer capacity=%lld expected>=%zu", static_cast<long long>(capacity), min_bytes);
        return;
    }

    const size_t dst_size = static_cast<size_t>(width) * static_cast<size_t>(height) * 3;
    std::vector<uint8_t> local_bgr;
    {
        std::lock_guard<std::mutex> lock(g_frame_store.mutex);
        local_bgr.swap(g_frame_store.scratch);
    }
    local_bgr.resize(dst_size);
    ConvertRgbaToBgr24(src, local_bgr.data(), width, height, row_stride, pixel_stride);

    std::lock_guard<std::mutex> lock(g_frame_store.mutex);
    g_frame_store.bgr.swap(local_bgr);
    g_frame_store.scratch.swap(local_bgr);
    g_frame_store.width = width;
    g_frame_store.height = height;
    g_frame_store.seq += 1;
}

void NativePushBgrFrame(JNIEnv* env, jclass, jbyteArray bgr_array, jint width, jint height) {
    if (!bgr_array || width <= 0 || height <= 0) return;
    const jsize len = env->GetArrayLength(bgr_array);
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 3;
    if (len < 0 || static_cast<size_t>(len) < expected) return;

    std::vector<uint8_t> local_bgr;
    {
        std::lock_guard<std::mutex> lock(g_frame_store.mutex);
        local_bgr.swap(g_frame_store.scratch);
    }
    local_bgr.resize(expected);
    env->GetByteArrayRegion(bgr_array, 0, static_cast<jsize>(expected), reinterpret_cast<jbyte*>(local_bgr.data()));
    if (ClearJniException(env, "nativePushBgrFrame")) return;

    std::lock_guard<std::mutex> lock(g_frame_store.mutex);
    g_frame_store.bgr.swap(local_bgr);
    g_frame_store.scratch.swap(local_bgr);
    g_frame_store.width = width;
    g_frame_store.height = height;
    g_frame_store.seq += 1;
}

void NativeClearFrame(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_frame_store.mutex);
    std::vector<uint8_t>().swap(g_frame_store.bgr);
    std::vector<uint8_t>().swap(g_frame_store.scratch);
    g_frame_store.width = 0;
    g_frame_store.height = 0;
    g_frame_store.seq = 0;
}

jlong NativeCreateController(JNIEnv* env, jclass, jobject bridge_obj) {
    if (!bridge_obj) return 0;
    if (!EnsureMaaSymbols()) return 0;

    jclass cls = env->GetObjectClass(bridge_obj);
    if (!cls) return 0;

    auto ctx = std::make_unique<ControllerContext>();
    ctx->mid_connect = env->GetMethodID(cls, "connect", "()Z");
    ctx->mid_connected = env->GetMethodID(cls, "connected", "()Z");
    ctx->mid_request_uuid = env->GetMethodID(cls, "requestUuid", "()Ljava/lang/String;");
    ctx->mid_start_app = env->GetMethodID(cls, "startApp", "(Ljava/lang/String;)Z");
    ctx->mid_stop_app = env->GetMethodID(cls, "stopApp", "(Ljava/lang/String;)Z");
    ctx->mid_click = env->GetMethodID(cls, "click", "(II)Z");
    ctx->mid_swipe = env->GetMethodID(cls, "swipe", "(IIIII)Z");
    ctx->mid_touch_down = env->GetMethodID(cls, "touchDown", "(IIII)Z");
    ctx->mid_touch_move = env->GetMethodID(cls, "touchMove", "(IIII)Z");
    ctx->mid_touch_up = env->GetMethodID(cls, "touchUp", "(I)Z");
    ctx->mid_click_key = env->GetMethodID(cls, "clickKey", "(I)Z");
    ctx->mid_input_text = env->GetMethodID(cls, "inputText", "(Ljava/lang/String;)Z");
    ctx->mid_inactive = env->GetMethodID(cls, "inactive", "()Z");
    env->DeleteLocalRef(cls);

    if (ClearJniException(env, "GetMethodID") ||
        !ctx->mid_connect || !ctx->mid_connected || !ctx->mid_request_uuid ||
        !ctx->mid_start_app || !ctx->mid_stop_app || !ctx->mid_click ||
        !ctx->mid_swipe || !ctx->mid_touch_down || !ctx->mid_touch_move ||
        !ctx->mid_touch_up || !ctx->mid_click_key || !ctx->mid_input_text ||
        !ctx->mid_inactive) {
        LOGE("Missing required JNI callback method on AccessibilityControllerBridge");
        return 0;
    }

    ctx->bridge_ref = env->NewGlobalRef(bridge_obj);
    if (!ctx->bridge_ref) return 0;

    ctx->callbacks.connect = CbConnect;
    ctx->callbacks.connected = CbConnected;
    ctx->callbacks.request_uuid = CbRequestUuid;
    ctx->callbacks.get_features = CbGetFeatures;
    ctx->callbacks.start_app = CbStartApp;
    ctx->callbacks.stop_app = CbStopApp;
    ctx->callbacks.screencap = CbScreencap;
    ctx->callbacks.click = CbClick;
    ctx->callbacks.swipe = CbSwipe;
    ctx->callbacks.touch_down = CbTouchDown;
    ctx->callbacks.touch_move = CbTouchMove;
    ctx->callbacks.touch_up = CbTouchUp;
    ctx->callbacks.click_key = CbClickKey;
    ctx->callbacks.input_text = CbInputText;
    ctx->callbacks.key_down = CbUnsupportedKey;
    ctx->callbacks.key_up = CbUnsupportedKey;
    ctx->callbacks.scroll = CbUnsupportedDelta;
    ctx->callbacks.relative_move = CbUnsupportedDelta;
    ctx->callbacks.shell = CbUnsupportedShell;
    ctx->callbacks.inactive = CbInactive;
    ctx->callbacks.get_info = CbGetInfo;

    MaaController* ctrl = g_api.create_custom_controller(&ctx->callbacks, ctx.get());
    if (!ctrl) {
        LOGE("MaaCustomControllerCreate returned nullptr");
        env->DeleteGlobalRef(ctx->bridge_ref);
        return 0;
    }

    const auto key = reinterpret_cast<uintptr_t>(ctrl);
    {
        std::lock_guard<std::mutex> lock(g_ctx_mutex);
        g_contexts[key] = std::move(ctx);
    }
    LOGI("Created MaaCustomController handle=%p", ctrl);
    return static_cast<jlong>(key);
}

void NativeReleaseControllerContext(JNIEnv* env, jclass, jlong controller_handle) {
    if (controller_handle == 0) return;
    std::unique_ptr<ControllerContext> removed;
    {
        std::lock_guard<std::mutex> lock(g_ctx_mutex);
        const auto it = g_contexts.find(static_cast<uintptr_t>(controller_handle));
        if (it != g_contexts.end()) {
            it->second->alive.store(false, std::memory_order_release);
            removed = std::move(it->second);
            g_contexts.erase(it);
        }
    }
    if (removed && removed->bridge_ref) {
        env->DeleteGlobalRef(removed->bridge_ref);
        removed->bridge_ref = nullptr;
    }
}

constexpr const char* kNativeClass = "com/aliothmoon/maafw/accessibility/CustomControllerNative";

JNINativeMethod gMethods[] = {
    {"nativePushRgbaFrame", "(Ljava/nio/ByteBuffer;IIII)V", reinterpret_cast<void*>(NativePushRgbaFrame)},
    {"nativePushBgrFrame", "([BII)V", reinterpret_cast<void*>(NativePushBgrFrame)},
    {"nativeClearFrame", "()V", reinterpret_cast<void*>(NativeClearFrame)},
    {"nativeCreateController", "(Lcom/aliothmoon/maafw/accessibility/AccessibilityControllerBridge;)J",
     reinterpret_cast<void*>(NativeCreateController)},
    {"nativeReleaseControllerContext", "(J)V", reinterpret_cast<void*>(NativeReleaseControllerContext)},
};

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) {
        return JNI_ERR;
    }
    jclass cls = env->FindClass(kNativeClass);
    if (!cls) {
        ClearJniException(env, "FindClass(CustomControllerNative)");
        return JNI_ERR;
    }
    if (env->RegisterNatives(cls, gMethods, static_cast<jint>(sizeof(gMethods) / sizeof(gMethods[0]))) < 0) {
        ClearJniException(env, "RegisterNatives(CustomControllerNative)");
        env->DeleteLocalRef(cls);
        return JNI_ERR;
    }
    env->DeleteLocalRef(cls);
    return JNI_VERSION_1_6;
}
