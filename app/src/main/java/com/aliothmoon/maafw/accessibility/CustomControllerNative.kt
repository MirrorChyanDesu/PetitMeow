package com.aliothmoon.maafw.accessibility

import timber.log.Timber
import java.nio.ByteBuffer

/**
 * `libcustom_controller.so` JNI 声明；仅供 App 进程无障碍后端使用。
 * 类名与方法签名在 `app/src/main/native/custom_controller.cpp` 与 `proguard-rules.pro` 同步锁定。
 */
object CustomControllerNative {

    val loaded: Boolean by lazy {
        runCatching {
            System.loadLibrary("custom_controller")
            true
        }.onFailure {
            Timber.e(it, "Failed to load libcustom_controller.so")
        }.getOrDefault(false)
    }

    fun pushRgbaFrame(
        buffer: ByteBuffer,
        width: Int,
        height: Int,
        rowStride: Int,
        pixelStride: Int,
    ) {
        if (!loaded) return
        nativePushRgbaFrame(buffer, width, height, rowStride, pixelStride)
    }

    fun pushBgrFrame(data: ByteArray, width: Int, height: Int) {
        if (!loaded) return
        nativePushBgrFrame(data, width, height)
    }

    fun clearFrame() {
        if (!loaded) return
        nativeClearFrame()
    }

    fun createController(bridge: AccessibilityControllerBridge): Long {
        if (!loaded) return 0L
        return nativeCreateController(bridge)
    }

    /** 必须在 MaaControllerDestroy 完成后调用，防止回调线程访问已释放的 GlobalRef */
    fun releaseControllerContext(controllerHandle: Long) {
        if (!loaded || controllerHandle == 0L) return
        nativeReleaseControllerContext(controllerHandle)
    }

    @JvmStatic
    private external fun nativePushRgbaFrame(
        directBuffer: ByteBuffer,
        width: Int,
        height: Int,
        rowStride: Int,
        pixelStride: Int,
    )

    @JvmStatic
    private external fun nativePushBgrFrame(bgrArray: ByteArray, width: Int, height: Int)

    @JvmStatic
    private external fun nativeClearFrame()

    @JvmStatic
    private external fun nativeCreateController(bridge: AccessibilityControllerBridge): Long

    @JvmStatic
    private external fun nativeReleaseControllerContext(controllerHandle: Long)
}
