package com.aliothmoon.maafw.service

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.os.Handler
import android.os.Looper
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent
import com.aliothmoon.maafw.BuildConfig
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import timber.log.Timber
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.abs

/**
 * 辅助服务承担三件事：
 * - 运行期间同时按音量 ±（300ms 容差）直接触发紧急停止 [emergencyStopListener]；空闲时交给 [onVolumeUpDownPressed] 唤起面板
 * - 无障碍触控后端的手势注入（[gestureInjector]）与全局按键（Home / Back / Recents）
 * - InputText 里按键打不出来的文本经 [AccessibilityTextWriter] 写进输入框
 */
class AccessibilityHelperService : AccessibilityService() {

    private var volumeUpPressTime = 0L
    private var volumeDownPressTime = 0L

    /** 一次组合按下只触发一次；两个键都抬起才复位 */
    private var triggered = false

    override fun onServiceConnected() {
        super.onServiceConnected()
        instance = this
        // 连上之前就可能已经装了监听，按当前状态补一次
        applyKeyFiltering()
        _isConnected.value = true
        Timber.d("Accessibility service connected")
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) = Unit

    override fun onInterrupt() {
        gestureInjector.cancelActiveStrokes()
    }

    override fun onKeyEvent(event: KeyEvent): Boolean {
        // 急停监听或面板监听任一存在时才拦截，否则原样放行避免吞音量键
        if (!hasAnyVolumeComboListener()) return super.onKeyEvent(event)

        when (event.keyCode) {
            KeyEvent.KEYCODE_VOLUME_UP -> when (event.action) {
                KeyEvent.ACTION_DOWN -> if (recordAndCheck { volumeUpPressTime = it }) return true
                KeyEvent.ACTION_UP -> reset { volumeUpPressTime = 0L }
            }

            KeyEvent.KEYCODE_VOLUME_DOWN -> when (event.action) {
                KeyEvent.ACTION_DOWN -> if (recordAndCheck { volumeDownPressTime = it }) return true
                KeyEvent.ACTION_UP -> reset { volumeDownPressTime = 0L }
            }
        }
        return super.onKeyEvent(event)
    }

    /** 只在有人监听组合键时才让系统把按键先交给本服务 */
    private fun applyKeyFiltering() {
        val wanted = hasAnyVolumeComboListener()
        if (!wanted) resetCombo()
        val info = serviceInfo ?: return
        val filtering = info.flags and AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS != 0
        if (filtering == wanted) return
        info.flags = if (wanted) {
            info.flags or AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS
        } else {
            info.flags and AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS.inv()
        }
        serviceInfo = info
        Timber.d("Key event filtering %s", if (wanted) "on" else "off")
    }

    private fun resetCombo() {
        volumeUpPressTime = 0L
        volumeDownPressTime = 0L
        triggered = false
    }

    private inline fun recordAndCheck(record: (Long) -> Unit): Boolean {
        record(System.currentTimeMillis())
        return checkSimultaneousPress()
    }

    private inline fun reset(clear: () -> Unit) {
        clear()
        triggered = false
    }

    private fun checkSimultaneousPress(): Boolean {
        if (triggered) return true
        if (volumeUpPressTime <= 0L || volumeDownPressTime <= 0L) return false
        if (abs(volumeUpPressTime - volumeDownPressTime) >= SIMULTANEOUS_PRESS_THRESHOLD_MS) return false

        Timber.d("Volume up/down combo triggered")
        triggered = true
        // 任务运行中优先触发紧急急停并立即释放全部手势触点
        val emergency = emergencyStopListener.get()
        if (emergency != null) {
            gestureInjector.cancelActiveStrokes()
            emergency.invoke()
        } else {
            onVolumeUpDownPressed.get()?.invoke()
        }
        return true
    }

    override fun onDestroy() {
        gestureInjector.cancelActiveStrokes()
        super.onDestroy()
        instance = null
        _isConnected.value = false
        Timber.d("Accessibility service disconnected")
    }

    companion object {
        private const val SIMULTANEOUS_PRESS_THRESHOLD_MS = 300L

        /** 写进 `Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES` 的组件名，随 applicationId 变化 */
        val SERVICE_ID: String =
            BuildConfig.APPLICATION_ID + "/" + AccessibilityHelperService::class.java.name

        @Volatile
        var instance: AccessibilityHelperService? = null
            private set

        private val onVolumeUpDownPressed = AtomicReference<(() -> Unit)?>()
        private val emergencyStopListener = AtomicReference<(() -> Unit)?>()

        private val mainHandler by lazy { Handler(Looper.getMainLooper()) }

        /** 无障碍触控手势注入器（单例复用，与当前已连接服务绑定） */
        val gestureInjector: AccessibilityGestureInjector by lazy {
            AccessibilityGestureInjector(serviceProvider = { instance }, mainHandler = mainHandler)
        }

        private fun hasAnyVolumeComboListener(): Boolean =
            emergencyStopListener.get() != null || onVolumeUpDownPressed.get() != null

        /** 由 OverlayController 装卸；空闲时切换控制面板 */
        fun setVolumeComboListener(listener: (() -> Unit)?) {
            onVolumeUpDownPressed.set(listener)
            mainHandler.post { instance?.applyKeyFiltering() }
        }

        /** 由 RunForegroundService 在 phase.isBusy 期间装卸；优先级高于面板切换 */
        fun setEmergencyStopListener(listener: (() -> Unit)?) {
            emergencyStopListener.set(listener)
            mainHandler.post { instance?.applyKeyFiltering() }
        }

        fun performKeyAction(keycode: Int): Boolean {
            val service = instance ?: return false
            val action = when (keycode) {
                KeyEvent.KEYCODE_BACK -> GLOBAL_ACTION_BACK
                KeyEvent.KEYCODE_HOME -> GLOBAL_ACTION_HOME
                KeyEvent.KEYCODE_APP_SWITCH -> GLOBAL_ACTION_RECENTS
                KeyEvent.KEYCODE_NOTIFICATION -> GLOBAL_ACTION_NOTIFICATIONS
                else -> return false
            }
            return runCatching { service.performGlobalAction(action) }
                .onFailure { Timber.w(it, "performGlobalAction failed for keycode=%d", keycode) }
                .getOrDefault(false)
        }

        fun cancelActiveGestures() {
            gestureInjector.cancelActiveStrokes()
        }

        private val _isConnected = MutableStateFlow(false)

        /** 代授之后要等它变 true 才算真连上，系统绑定是异步的 */
        val isConnected: StateFlow<Boolean> = _isConnected.asStateFlow()
    }
}
