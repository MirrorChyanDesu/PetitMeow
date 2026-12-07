package com.aliothmoon.maafw.telemetry

import android.annotation.SuppressLint
import android.content.Context
import android.provider.Settings
import java.io.File
import java.security.MessageDigest
import java.util.UUID

/**
 * 匿名 Sentry `user.id`：加盐 SHA-256 摘要，原始 `ANDROID_ID` 永不出设备。
 *
 * 仅在用户主动同意并开启遥测后调用；取不到有效 `ANDROID_ID` 时退回应用私有目录随机 UUID。
 */
object TelemetryUserId {

    private const val SALT = "petitmeow-telemetry-v1:"
    private const val FALLBACK_FILE = "telemetry_install_id"
    private const val BROKEN_ANDROID_ID = "9774d56d682e549c"

    @Volatile
    private var cached: String? = null

    fun get(context: Context): String =
        cached ?: synchronized(this) {
            cached ?: hash(usableAndroidId(readAndroidId(context)) ?: fallbackInstallId(context))
                .also { cached = it }
        }

    internal fun hash(raw: String): String =
        MessageDigest.getInstance("SHA-256")
            .digest((SALT + raw).toByteArray(Charsets.UTF_8))
            .joinToString("") { "%02x".format(it) }

    internal fun usableAndroidId(raw: String?): String? =
        raw?.trim()?.takeIf { it.isNotEmpty() && !it.equals(BROKEN_ANDROID_ID, ignoreCase = true) }

    @SuppressLint("HardwareIds")
    private fun readAndroidId(context: Context): String? =
        runCatching { Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID) }.getOrNull()

    private fun fallbackInstallId(context: Context): String {
        val file = File(context.noBackupFilesDir, FALLBACK_FILE)
        runCatching { file.readText().trim() }.getOrNull()?.takeIf(String::isNotEmpty)?.let { return it }
        val id = UUID.randomUUID().toString()
        runCatching { file.writeText(id) }
        return id
    }
}
