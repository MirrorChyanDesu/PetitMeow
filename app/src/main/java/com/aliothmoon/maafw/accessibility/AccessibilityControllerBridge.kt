package com.aliothmoon.maafw.accessibility

import android.content.Context
import android.content.Intent
import android.os.Build
import android.view.Display
import com.aliothmoon.maafw.constant.TextInputResult
import com.aliothmoon.maafw.service.AccessibilityHelperService
import com.aliothmoon.maafw.service.AccessibilityTextWriter
import timber.log.Timber

/**
 * 供 `custom_controller.cpp` 回调的 Kotlin 桥接对象。
 * 所有方法签名必须与 `custom_controller.cpp` 中的 `GetMethodID` 完全一致，并在 `proguard-rules.pro` 保留。
 */
class AccessibilityControllerBridge(
    context: Context,
) {
    private val appContext = context.applicationContext

    @Volatile
    private var isConnectedFlag = false

    fun connect(): Boolean {
        if (!AccessibilityHelperService.isConnected.value) {
            Timber.w("AccessibilityControllerBridge: accessibility service not connected")
            return false
        }
        val started = ScreenCaptureSession.startCapture(appContext)
        if (!started) {
            Timber.w("AccessibilityControllerBridge: MediaProjection capture failed to start")
            return false
        }
        // 等待首帧到达（最多 2.5s），避免首次 screencap 取空失败
        val deadline = System.currentTimeMillis() + FIRST_FRAME_TIMEOUT_MS
        while (ScreenCaptureSession.latestFrame() == null && System.currentTimeMillis() < deadline) {
            try {
                Thread.sleep(25L)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                return false
            }
        }
        isConnectedFlag = AccessibilityHelperService.isConnected.value && ScreenCaptureSession.capturing.value
        return isConnectedFlag
    }

    fun connected(): Boolean =
        isConnectedFlag && AccessibilityHelperService.isConnected.value && ScreenCaptureSession.capturing.value

    fun requestUuid(): String = "petit-accessibility-${Build.BOARD}-${Build.MODEL}".replace(' ', '_')

    fun startApp(intentSpec: String): Boolean {
        val raw = intentSpec.trim()
        if (raw.isEmpty()) return false
        val pkg = raw.substringBefore('/')
        val activity = raw.substringAfter('/', missingDelimiterValue = "")
        val intent = if (activity.isNotEmpty()) {
            val fullActivity = if (activity.startsWith('.')) pkg + activity else activity
            Intent().setClassName(pkg, fullActivity)
        } else {
            appContext.packageManager.getLaunchIntentForPackage(pkg)
        } ?: return false
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED)
        return runCatching {
            appContext.startActivity(intent)
            true
        }.onFailure {
            Timber.w(it, "AccessibilityControllerBridge: startApp failed for %s", intentSpec)
        }.getOrDefault(false)
    }

    /** 普通 App 进程无权 force-stop 第三方应用；退回桌面作为安全兜底 */
    fun stopApp(intentSpec: String): Boolean {
        Timber.i("AccessibilityControllerBridge: stopApp(%s) -> returning HOME", intentSpec)
        return AccessibilityHelperService.performKeyAction(android.view.KeyEvent.KEYCODE_HOME)
    }

    fun click(x: Int, y: Int): Boolean =
        AccessibilityHelperService.gestureInjector.click(x, y)

    fun swipe(x1: Int, y1: Int, x2: Int, y2: Int, duration: Int): Boolean =
        AccessibilityHelperService.gestureInjector.swipe(x1, y1, x2, y2, duration)

    fun touchDown(contact: Int, x: Int, y: Int, pressure: Int): Boolean {
        @Suppress("UNUSED_EXPRESSION")
        pressure
        return AccessibilityHelperService.gestureInjector.touchDown(contact, x, y)
    }

    fun touchMove(contact: Int, x: Int, y: Int, pressure: Int): Boolean {
        @Suppress("UNUSED_EXPRESSION")
        pressure
        return AccessibilityHelperService.gestureInjector.touchMove(contact, x, y)
    }

    fun touchUp(contact: Int): Boolean =
        AccessibilityHelperService.gestureInjector.touchUp(contact)

    fun clickKey(keycode: Int): Boolean =
        AccessibilityHelperService.performKeyAction(keycode)

    fun inputText(text: String): Boolean {
        val service = AccessibilityHelperService.instance ?: return false
        val code = AccessibilityTextWriter.write(service, Display.DEFAULT_DISPLAY, targetPackage = "", text = text)
        return code == TextInputResult.OK
    }

    fun inactive(): Boolean {
        AccessibilityHelperService.cancelActiveGestures()
        return true
    }

    companion object {
        private const val FIRST_FRAME_TIMEOUT_MS = 2_500L
    }
}
