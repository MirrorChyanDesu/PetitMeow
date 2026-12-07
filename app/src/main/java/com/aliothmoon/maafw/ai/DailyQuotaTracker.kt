package com.aliothmoon.maafw.ai

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.time.LocalDate
import java.time.ZoneOffset

/** 当日 AI 调用额度快照。 */
data class DailyQuotaSnapshot(
    val date: String,
    val used: Int,
)

/** 额度扣减结果。 */
sealed interface QuotaAcquireResult {
    data class Allowed(
        val used: Int,
        val limit: Int,
        val date: String,
    ) : QuotaAcquireResult

    data class Rejected(
        val used: Int,
        val limit: Int,
        val date: String,
    ) : QuotaAcquireResult
}

/**
 * 每日 BYOK 调用次数硬限流计数器（默认按 UTC 自然日自动归零）。
 *
 * 与 [AiSettingsStore] 共用独立的 `petit_ai_settings` `SharedPreferences`（不同 key 前缀），
 * 在发起网络请求前原子检查并递增，防止异常重试或循环刷爆用户第三方账单。
 */
class DailyQuotaTracker(
    private val prefs: SharedPreferences,
    private val todayProvider: () -> LocalDate = { LocalDate.now(ZoneOffset.UTC) },
) {
    constructor(
        context: Context,
        todayProvider: () -> LocalDate = { LocalDate.now(ZoneOffset.UTC) },
    ) : this(
        prefs = context.getSharedPreferences(AiSettingsStore.PREFS_NAME, Context.MODE_PRIVATE),
        todayProvider = todayProvider,
    )

    private val lock = Any()
    private val _usage = MutableStateFlow(readLocked())
    val usage: StateFlow<DailyQuotaSnapshot> = _usage.asStateFlow()

    /** 返回当前日期对应的已用次数（跨日后自动视为 0）。 */
    fun currentUsed(): Int = synchronized(lock) {
        val snap = readLocked()
        _usage.value = snap
        snap.used
    }

    /** 返回当前日期剩余可调用次数。 */
    fun remaining(limit: Int): Int {
        val clamped = clampLimit(limit)
        return (clamped - currentUsed()).coerceAtLeast(0)
    }

    fun snapshot(): DailyQuotaSnapshot = synchronized(lock) {
        val snap = readLocked()
        _usage.value = snap
        snap
    }

    /** 原子尝试申请 1 次调用额度；已达或超过 [limit] 时拒绝。 */
    fun tryAcquire(limit: Int): QuotaAcquireResult = synchronized(lock) {
        val clamped = clampLimit(limit)
        val today = todayProvider().toString()
        val storedDate = prefs.getString(KEY_QUOTA_DATE, null)
        val current = if (storedDate == today) {
            prefs.getInt(KEY_QUOTA_USED, 0).coerceAtLeast(0)
        } else {
            0
        }
        if (current >= clamped) {
            val snap = DailyQuotaSnapshot(date = today, used = current)
            _usage.value = snap
            return QuotaAcquireResult.Rejected(used = current, limit = clamped, date = today)
        }
        val next = current + 1
        prefs.edit()
            .putString(KEY_QUOTA_DATE, today)
            .putInt(KEY_QUOTA_USED, next)
            .apply()
        _usage.value = DailyQuotaSnapshot(date = today, used = next)
        QuotaAcquireResult.Allowed(used = next, limit = clamped, date = today)
    }

    private fun readLocked(): DailyQuotaSnapshot {
        val today = todayProvider().toString()
        val storedDate = prefs.getString(KEY_QUOTA_DATE, null)
        val used = if (storedDate == today) {
            prefs.getInt(KEY_QUOTA_USED, 0).coerceAtLeast(0)
        } else {
            0
        }
        return DailyQuotaSnapshot(date = today, used = used)
    }

    private fun clampLimit(limit: Int): Int =
        limit.coerceIn(AiSettingsStore.MIN_DAILY_CALL_LIMIT, AiSettingsStore.MAX_DAILY_CALL_LIMIT)

    companion object {
        private const val KEY_QUOTA_DATE = "quota_date"
        private const val KEY_QUOTA_USED = "quota_used"
    }
}
