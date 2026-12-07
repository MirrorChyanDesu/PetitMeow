package com.aliothmoon.maafw.service

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import timber.log.Timber
import java.io.File
import java.util.Locale

/** 温控挡位（wire 字段严格对齐共享接口契约 #5） */
enum class ThermalLevel(val wire: String, val fpsScale: Double) {
    NORMAL("normal", 1.0),
    THROTTLE("throttle", 0.5),
    PAUSE("pause", 0.0),
}

/** 温控阈值配置（单位：°C） */
data class ThermalThresholds(
    val throttleTempC: Float = DEFAULT_THROTTLE_C,
    val pauseTempC: Float = DEFAULT_PAUSE_C,
    val recoverTempC: Float = DEFAULT_RECOVER_C,
) {
    /** 修正用户输入的非法排序，保证 recover < throttle < pause */
    fun normalized(): ThermalThresholds {
        val pause = pauseTempC.coerceIn(38.0f, 55.0f)
        val throttle = throttleTempC.coerceIn(35.0f, (pause - 1.0f).coerceAtLeast(35.0f))
        val recover = recoverTempC.coerceIn(30.0f, (throttle - 0.5f).coerceAtLeast(30.0f))
        return ThermalThresholds(throttleTempC = throttle, pauseTempC = pause, recoverTempC = recover)
    }

    companion object {
        const val DEFAULT_THROTTLE_C = 44.0f
        const val DEFAULT_PAUSE_C = 47.0f
        const val DEFAULT_RECOVER_C = 41.5f
    }
}

/** `thermal_state.json` 单条快照 */
data class ThermalSnapshot(
    val level: ThermalLevel,
    val tempC: Float,
    val fpsScale: Double,
    val updatedMs: Long,
) {
    fun toJson(): String {
        val roundedTemp = String.format(Locale.ROOT, "%.1f", tempC)
        val formattedScale = String.format(Locale.ROOT, "%.1f", fpsScale)
        return """{"level":"${level.wire}","temp_c":$roundedTemp,"fps_scale":$formattedScale,"updated_ms":$updatedMs}"""
    }
}

/**
 * 纯 Kotlin 电池温控回滞状态机（无 Android 依赖，可直接跑 JVM 单测）。
 *
 * 迁移规则：
 * - 任意状态 `tempC >= pauseTempC` -> [ThermalLevel.PAUSE]
 * - [ThermalLevel.NORMAL] 且 `tempC >= throttleTempC` -> [ThermalLevel.THROTTLE]
 * - [ThermalLevel.THROTTLE] 仅在 `tempC <= recoverTempC` 时回到 [ThermalLevel.NORMAL]，否则保持 [ThermalLevel.THROTTLE]
 * - [ThermalLevel.PAUSE] 仅在 `tempC <= recoverTempC` 时回到 [ThermalLevel.NORMAL]，防止在暂停阈值附近频繁启停震荡
 */
class ThermalStateMachine(
    thresholds: ThermalThresholds = ThermalThresholds(),
    private val clockMs: () -> Long = System::currentTimeMillis,
) {
    private var config: ThermalThresholds = thresholds.normalized()

    var currentLevel: ThermalLevel = ThermalLevel.NORMAL
        private set

    fun updateThresholds(thresholds: ThermalThresholds) {
        config = thresholds.normalized()
    }

    fun evaluate(tempC: Float): ThermalSnapshot {
        val next = when {
            tempC >= config.pauseTempC -> ThermalLevel.PAUSE
            currentLevel == ThermalLevel.PAUSE ->
                if (tempC <= config.recoverTempC) ThermalLevel.NORMAL else ThermalLevel.PAUSE

            currentLevel == ThermalLevel.THROTTLE ->
                if (tempC <= config.recoverTempC) ThermalLevel.NORMAL else ThermalLevel.THROTTLE

            tempC >= config.throttleTempC -> ThermalLevel.THROTTLE
            else -> ThermalLevel.NORMAL
        }
        currentLevel = next
        return ThermalSnapshot(
            level = next,
            tempC = tempC,
            fpsScale = next.fpsScale,
            updatedMs = clockMs(),
        )
    }

    fun writeSnapshotAtomically(file: File, snapshot: ThermalSnapshot) {
        val parent = file.parentFile
        if (parent != null && !parent.exists()) {
            parent.mkdirs()
        }
        val tmp = File(parent, "${file.name}.tmp")
        tmp.writeText(snapshot.toJson(), Charsets.UTF_8)
        if (!tmp.renameTo(file)) {
            file.writeText(snapshot.toJson(), Charsets.UTF_8)
            tmp.delete()
        }
    }
}

/** 轻量本地偏好存储，供设置页与 [RunForegroundService] 读写温控阈值 */
object ThermalPreferences {
    private const val PREF_NAME = "petit_thermal_guard"
    private const val KEY_THROTTLE = "throttle_c"
    private const val KEY_PAUSE = "pause_c"
    private const val KEY_RECOVER = "recover_c"

    fun load(context: Context): ThermalThresholds {
        val prefs = context.applicationContext.getSharedPreferences(PREF_NAME, Context.MODE_PRIVATE)
        return ThermalThresholds(
            throttleTempC = prefs.getFloat(KEY_THROTTLE, ThermalThresholds.DEFAULT_THROTTLE_C),
            pauseTempC = prefs.getFloat(KEY_PAUSE, ThermalThresholds.DEFAULT_PAUSE_C),
            recoverTempC = prefs.getFloat(KEY_RECOVER, ThermalThresholds.DEFAULT_RECOVER_C),
        ).normalized()
    }

    fun save(context: Context, thresholds: ThermalThresholds): ThermalThresholds {
        val normalized = thresholds.normalized()
        context.applicationContext.getSharedPreferences(PREF_NAME, Context.MODE_PRIVATE)
            .edit()
            .putFloat(KEY_THROTTLE, normalized.throttleTempC)
            .putFloat(KEY_PAUSE, normalized.pauseTempC)
            .putFloat(KEY_RECOVER, normalized.recoverTempC)
            .apply()
        return normalized
    }
}

/**
 * 挂载在 [RunForegroundService] 的电池温控守卫。
 * 监听粘性 `Intent.ACTION_BATTERY_CHANGED`（`EXTRA_TEMPERATURE` 单位为 0.1°C）。
 */
class ThermalGuard(
    private val context: Context,
    private val stateFile: File,
    private val onThrottleChanged: (ThermalSnapshot) -> Unit = {},
    private val onPauseTriggered: (ThermalSnapshot) -> Unit,
) {
    private val machine = ThermalStateMachine(ThermalPreferences.load(context))
    private var registered = false
    private var pauseNotified = false

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context?, intent: Intent?) {
            if (intent?.action != Intent.ACTION_BATTERY_CHANGED) return
            handleBatteryIntent(intent)
        }
    }

    fun start() {
        if (registered) return
        machine.updateThresholds(ThermalPreferences.load(context))
        val filter = IntentFilter(Intent.ACTION_BATTERY_CHANGED)
        val sticky = runCatching { context.registerReceiver(receiver, filter) }
            .onFailure { Timber.w(it, "ThermalGuard: failed to register battery receiver") }
            .getOrNull()
        registered = true
        if (sticky != null) {
            handleBatteryIntent(sticky)
        } else {
            // 拿不到粘性广播时先落一份 normal 基线，避免 agent 读不到文件
            val baseline = ThermalSnapshot(ThermalLevel.NORMAL, 35.0f, 1.0, System.currentTimeMillis())
            runCatching { machine.writeSnapshotAtomically(stateFile, baseline) }
        }
    }

    fun stop() {
        if (!registered) return
        registered = false
        pauseNotified = false
        runCatching { context.unregisterReceiver(receiver) }
            .onFailure { Timber.w(it, "ThermalGuard: failed to unregister battery receiver") }
    }

    private fun handleBatteryIntent(intent: Intent) {
        val rawTenths = intent.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE)
        if (rawTenths == Int.MIN_VALUE || rawTenths <= -200 || rawTenths >= 1200) return
        val tempC = rawTenths / 10.0f
        val prevLevel = machine.currentLevel
        val snapshot = machine.evaluate(tempC)

        runCatching { machine.writeSnapshotAtomically(stateFile, snapshot) }
            .onFailure { Timber.w(it, "ThermalGuard: failed to write %s", stateFile.absolutePath) }

        if (snapshot.level != prevLevel) {
            Timber.i(
                "ThermalGuard: transition %s -> %s (temp=%.1fC, fps_scale=%.1f)",
                prevLevel.wire,
                snapshot.level.wire,
                snapshot.tempC,
                snapshot.fpsScale,
            )
            onThrottleChanged(snapshot)
        }

        if (snapshot.level == ThermalLevel.PAUSE && !pauseNotified) {
            pauseNotified = true
            onPauseTriggered(snapshot)
        } else if (snapshot.level == ThermalLevel.NORMAL) {
            pauseNotified = false
        }
    }
}
