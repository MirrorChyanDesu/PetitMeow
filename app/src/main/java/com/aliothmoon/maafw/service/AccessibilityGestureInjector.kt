package com.aliothmoon.maafw.service

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.GestureDescription
import android.graphics.Path
import android.os.Handler
import android.os.Looper
import timber.log.Timber
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/**
 * 基于 AccessibilityService.dispatchGesture 的触控注入器（minSdk 28 均支持 StrokeDescription 续接）。
 *
 * 关键约束：
 * - dispatchGesture 的结果回调跑在主线程 Handler 上；touchDown/touchMove/touchUp 使用
 *   willContinue=true 分段续接同一笔画，避免长按/拖拽中途抬手。
 * - touchMove 高频到来时做待发点位去重（只保留最新目标），防止系统手势队列堆积滞后。
 * - 任何异常、停止或服务销毁时立即调用 [cancelActiveStrokes] 抬起并终止活跃笔画，防止「卡死长按」。
 */
class AccessibilityGestureInjector(
    private val serviceProvider: () -> AccessibilityService?,
    private val mainHandler: Handler = Handler(Looper.getMainLooper()),
) {
    private data class ActiveStroke(
        val contact: Int,
        var stroke: GestureDescription.StrokeDescription,
        var lastX: Float,
        var lastY: Float,
        var inFlight: Boolean = false,
        var pendingMove: Pair<Float, Float>? = null,
        var pendingUp: Boolean = false,
    )

    private val lock = Any()
    private val activeStrokes = HashMap<Int, ActiveStroke>()

    fun click(x: Int, y: Int, durationMs: Long = DEFAULT_CLICK_MS): Boolean {
        val service = serviceProvider() ?: return false
        val clampedDuration = durationMs.coerceIn(1L, MAX_GESTURE_MS)
        val path = Path().apply { moveTo(x.toFloat(), y.toFloat()) }
        val stroke = GestureDescription.StrokeDescription(path, 0L, clampedDuration)
        val gesture = GestureDescription.Builder().addStroke(stroke).build()
        return dispatchBlocking(service, gesture, clampedDuration + CALLBACK_WAIT_MARGIN_MS)
    }

    fun swipe(x1: Int, y1: Int, x2: Int, y2: Int, durationMs: Int): Boolean {
        val service = serviceProvider() ?: return false
        val clampedDuration = durationMs.toLong().coerceIn(MIN_SWIPE_MS, MAX_GESTURE_MS)
        val path = Path().apply {
            moveTo(x1.toFloat(), y1.toFloat())
            lineTo(x2.toFloat(), y2.toFloat())
        }
        val stroke = GestureDescription.StrokeDescription(path, 0L, clampedDuration)
        val gesture = GestureDescription.Builder().addStroke(stroke).build()
        return dispatchBlocking(service, gesture, clampedDuration + CALLBACK_WAIT_MARGIN_MS)
    }

    fun touchDown(contact: Int, x: Int, y: Int): Boolean {
        val service = serviceProvider() ?: return false
        val fx = x.toFloat()
        val fy = y.toFloat()
        // 同 contact 残留旧笔画先强制结束，避免 Android 拒绝重叠续接
        finishStrokeLockedOrSkip(service, contact)

        val path = Path().apply { moveTo(fx, fy) }
        val stroke = GestureDescription.StrokeDescription(path, 0L, CONTINUE_STEP_MS, true)
        val entry = ActiveStroke(contact, stroke, fx, fy, inFlight = true)
        synchronized(lock) {
            activeStrokes[contact] = entry
        }
        return dispatchContinuationSegment(service, entry, stroke, isTerminal = false)
    }

    fun touchMove(contact: Int, x: Int, y: Int): Boolean {
        val service = serviceProvider() ?: return false
        val fx = x.toFloat()
        val fy = y.toFloat()
        val nextStroke: GestureDescription.StrokeDescription
        val entry: ActiveStroke
        synchronized(lock) {
            val current = activeStrokes[contact] ?: return touchDown(contact, x, y)
            if (current.pendingUp) return false
            if (current.inFlight) {
                // 队列去重：上一小段尚未完成时只覆写最新坐标，防止手势积压
                current.pendingMove = fx to fy
                return true
            }
            val path = Path().apply {
                moveTo(current.lastX, current.lastY)
                lineTo(fx, fy)
            }
            nextStroke = current.stroke.continueStroke(path, 0L, CONTINUE_STEP_MS, true)
            current.stroke = nextStroke
            current.lastX = fx
            current.lastY = fy
            current.inFlight = true
            entry = current
        }
        return dispatchContinuationSegment(service, entry, nextStroke, isTerminal = false)
    }

    fun touchUp(contact: Int): Boolean {
        val service = serviceProvider() ?: run {
            synchronized(lock) { activeStrokes.remove(contact) }
            return false
        }
        val terminalStroke: GestureDescription.StrokeDescription
        val entry: ActiveStroke
        synchronized(lock) {
            val current = activeStrokes[contact] ?: return true
            if (current.inFlight) {
                current.pendingMove = null
                current.pendingUp = true
                return true
            }
            val path = Path().apply { moveTo(current.lastX, current.lastY) }
            terminalStroke = current.stroke.continueStroke(path, 0L, RELEASE_STEP_MS, false)
            current.stroke = terminalStroke
            current.inFlight = true
            current.pendingUp = true
            entry = current
        }
        return dispatchContinuationSegment(service, entry, terminalStroke, isTerminal = true)
    }

    /** 紧急释放全部活跃触点（用于 stop / 温控暂停 / 音量键急停 / 服务销毁） */
    fun cancelActiveStrokes() {
        val service = serviceProvider()
        val snapshot: List<ActiveStroke>
        synchronized(lock) {
            snapshot = activeStrokes.values.toList()
            activeStrokes.clear()
        }
        if (service == null || snapshot.isEmpty()) return
        snapshot.forEach { entry ->
            runCatching {
                val path = Path().apply { moveTo(entry.lastX, entry.lastY) }
                val end = entry.stroke.continueStroke(path, 0L, RELEASE_STEP_MS, false)
                val gesture = GestureDescription.Builder().addStroke(end).build()
                mainHandler.post {
                    runCatching { service.dispatchGesture(gesture, null, null) }
                }
            }.onFailure {
                Timber.w(it, "Failed to cancel active gesture stroke contact=%d", entry.contact)
            }
        }
    }

    private fun finishStrokeLockedOrSkip(service: AccessibilityService, contact: Int) {
        val existing = synchronized(lock) { activeStrokes.remove(contact) } ?: return
        runCatching {
            val path = Path().apply { moveTo(existing.lastX, existing.lastY) }
            val end = existing.stroke.continueStroke(path, 0L, RELEASE_STEP_MS, false)
            val gesture = GestureDescription.Builder().addStroke(end).build()
            dispatchBlocking(service, gesture, RELEASE_STEP_MS + 200L)
        }
    }

    private fun dispatchContinuationSegment(
        service: AccessibilityService,
        entry: ActiveStroke,
        stroke: GestureDescription.StrokeDescription,
        isTerminal: Boolean,
    ): Boolean {
        val gesture = GestureDescription.Builder().addStroke(stroke).build()
        val posted = AtomicBoolean(false)
        val latch = CountDownLatch(1)
        val callback = object : AccessibilityService.GestureResultCallback() {
            override fun onCompleted(gestureDescription: GestureDescription?) {
                onSegmentFinished(service, entry, isTerminal, cancelled = false)
            }

            override fun onCancelled(gestureDescription: GestureDescription?) {
                onSegmentFinished(service, entry, isTerminal, cancelled = true)
            }
        }
        val task = Runnable {
            val ok = runCatching { service.dispatchGesture(gesture, callback, mainHandler) }
                .onFailure { Timber.w(it, "dispatchGesture threw for contact=%d", entry.contact) }
                .getOrDefault(false)
            posted.set(ok)
            if (!ok) {
                synchronized(lock) {
                    if (activeStrokes[entry.contact] === entry) {
                        activeStrokes.remove(entry.contact)
                    }
                }
            }
            latch.countDown()
        }
        if (Looper.myLooper() == mainHandler.looper) {
            task.run()
        } else {
            mainHandler.post(task)
            latch.await(DISPATCH_POST_TIMEOUT_MS, TimeUnit.MILLISECONDS)
        }
        return posted.get()
    }

    private fun onSegmentFinished(
        service: AccessibilityService,
        entry: ActiveStroke,
        wasTerminal: Boolean,
        cancelled: Boolean,
    ) {
        if (wasTerminal || cancelled) {
            synchronized(lock) {
                if (activeStrokes[entry.contact] === entry) {
                    activeStrokes.remove(entry.contact)
                }
            }
            return
        }
        val followUp: Pair<GestureDescription.StrokeDescription, Boolean>? = synchronized(lock) {
            if (activeStrokes[entry.contact] !== entry) return@synchronized null
            when {
                entry.pendingUp -> {
                    val path = Path().apply { moveTo(entry.lastX, entry.lastY) }
                    val end = entry.stroke.continueStroke(path, 0L, RELEASE_STEP_MS, false)
                    entry.stroke = end
                    entry.inFlight = true
                    end to true
                }
                entry.pendingMove != null -> {
                    val (nx, ny) = entry.pendingMove!!
                    entry.pendingMove = null
                    val path = Path().apply {
                        moveTo(entry.lastX, entry.lastY)
                        lineTo(nx, ny)
                    }
                    val next = entry.stroke.continueStroke(path, 0L, CONTINUE_STEP_MS, true)
                    entry.stroke = next
                    entry.lastX = nx
                    entry.lastY = ny
                    entry.inFlight = true
                    next to false
                }
                else -> {
                    // Android 要求 willContinue=true 的笔画在超时前持续续接，否则系统会自动取消；
                    // 无新 move 时仅标记 idle，若短时间内收到 touchMove/touchUp 会立即续接。
                    entry.inFlight = false
                    null
                }
            }
        }
        if (followUp != null) {
            dispatchContinuationSegment(service, entry, followUp.first, isTerminal = followUp.second)
        }
    }

    private fun dispatchBlocking(
        service: AccessibilityService,
        gesture: GestureDescription,
        timeoutMs: Long,
    ): Boolean {
        val latch = CountDownLatch(1)
        val result = AtomicReference<Boolean?>(null)
        val callback = object : AccessibilityService.GestureResultCallback() {
            override fun onCompleted(gestureDescription: GestureDescription?) {
                result.set(true)
                latch.countDown()
            }

            override fun onCancelled(gestureDescription: GestureDescription?) {
                result.set(false)
                latch.countDown()
            }
        }
        mainHandler.post {
            val accepted = runCatching { service.dispatchGesture(gesture, callback, mainHandler) }
                .onFailure { Timber.w(it, "dispatchGesture threw") }
                .getOrDefault(false)
            if (!accepted) {
                result.set(false)
                latch.countDown()
            }
        }
        if (!latch.await(timeoutMs, TimeUnit.MILLISECONDS)) {
            Timber.w("dispatchGesture timed out after %dms", timeoutMs)
            return false
        }
        return result.get() == true
    }

    companion object {
        private const val DEFAULT_CLICK_MS = 40L
        private const val MIN_SWIPE_MS = 20L
        private const val CONTINUE_STEP_MS = 24L
        private const val RELEASE_STEP_MS = 12L
        private const val MAX_GESTURE_MS = 60_000L
        private const val CALLBACK_WAIT_MARGIN_MS = 1_500L
        private const val DISPATCH_POST_TIMEOUT_MS = 500L
    }
}
