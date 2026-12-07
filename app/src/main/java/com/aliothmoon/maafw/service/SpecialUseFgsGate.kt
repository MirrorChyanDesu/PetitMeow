package com.aliothmoon.maafw.service

import android.Manifest
import android.app.AppOpsManager
import android.app.Notification
import android.app.Service
import android.content.Context
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.Process
import timber.log.Timber

/**
 * specialUse FGS 预检：appop 被 ROM 或管控工具拒绝时 startForeground 必抛
 * SecurityException，把整个进程掀翻。调用方拿到 denied 就降级为无 FGS 运行
 */
object SpecialUseFgsGate {

    @Suppress("DEPRECATION")
    fun isDenied(context: Context): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.UPSIDE_DOWN_CAKE) return false
        val permission = Manifest.permission.FOREGROUND_SERVICE_SPECIAL_USE
        val granted = context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED
        val mode = AppOpsManager.permissionToOp(permission)?.let { op ->
            try {
                context.getSystemService(AppOpsManager::class.java)
                    .unsafeCheckOpRawNoThrow(op, Process.myUid(), context.packageName)
            } catch (e: RuntimeException) {
                Timber.w(e, "SpecialUseFgsGate: read appop failed")
                null
            }
        }
        val denied = isDenied(mode, granted)
        if (denied) Timber.w("SpecialUseFgsGate: denied, mode=%s granted=%s", mode, granted)
        return denied
    }

    /** 对齐 AOSP checkAppOpPermission；FOREGROUND 等放行，交给 startForeground 的 catch 兜底 */
    internal fun isDenied(mode: Int?, permissionGranted: Boolean): Boolean = when (mode) {
        AppOpsManager.MODE_IGNORED, AppOpsManager.MODE_ERRORED -> true
        AppOpsManager.MODE_DEFAULT, null -> !permissionGranted
        else -> false
    }

    /**
     * 启动前台服务：默认 specialUse；仅当无障碍后端已持有 MediaProjection 授权令牌时追加
     * FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION，满足 Android 14–16 严格类型校验。
     */
    fun startForeground(
        service: Service,
        id: Int,
        notification: Notification,
        includeMediaProjection: Boolean = false,
    ) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            val types = if (includeMediaProjection) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE or
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
            } else {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
            }
            service.startForeground(id, notification, types)
        } else {
            service.startForeground(id, notification)
        }
    }
}
