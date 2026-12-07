package com.aliothmoon.maafw.calibration

import android.content.Context
import com.aliothmoon.maafw.accessibility.ScreenCaptureSession
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.privileged.PrivilegedServicePort
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import timber.log.Timber
import java.io.File

enum class CaptureMode {
    IMMEDIATE,
    COUNTDOWN_3S,
    BURST_5,
}

/**
 * 校准模式帧抓拍器：支持立即抓拍 / 3 秒倒计时 / 连拍 5 帧（300ms 间隔）。
 * 帧文件统一落盘到 `context.cacheDir/calibration/`，纯本地不进相册、不上传。
 */
object CalibrationCapturer {

    const val BURST_COUNT = 5
    const val BURST_INTERVAL_MS = 300L
    const val COUNTDOWN_SECONDS = 3

    fun cacheDir(context: Context): File =
        File(context.applicationContext.cacheDir, "calibration").apply { mkdirs() }

    /** 列出最近缓存的校准帧（按修改时间倒序，最多 20 帧） */
    fun listCachedFrames(context: Context): List<File> =
        cacheDir(context).listFiles()
            ?.filter { it.isFile && (it.extension.equals("png", true) || it.extension.equals("jpg", true)) }
            ?.sortedByDescending { it.lastModified() }
            ?.take(20)
            .orEmpty()

    /** 清理超出保留上限的旧校准缓存帧 */
    fun pruneOldFrames(context: Context, keep: Int = 20) {
        val all = cacheDir(context).listFiles()
            ?.filter { it.isFile }
            ?.sortedByDescending { it.lastModified() }
            .orEmpty()
        all.drop(keep).forEach { runCatching { it.delete() } }
    }

    suspend fun capture(
        context: Context,
        mode: CaptureMode,
        backend: RemoteBackend,
        servicePort: PrivilegedServicePort?,
        onCountdownTick: (secondsLeft: Int) -> Unit = {},
    ): List<File> {
        if (mode == CaptureMode.COUNTDOWN_3S) {
            for (sec in COUNTDOWN_SECONDS downTo 1) {
                onCountdownTick(sec)
                delay(1_000L)
            }
            onCountdownTick(0)
        }
        val dir = cacheDir(context)
        val count = if (mode == CaptureMode.BURST_5) BURST_COUNT else 1
        val stamp = System.currentTimeMillis()
        val results = mutableListOf<File>()
        withContext(Dispatchers.IO) {
            for (i in 0 until count) {
                val captured = captureSingle(context, dir, "cal_${stamp}_${i + 1}", backend, servicePort)
                if (captured != null) {
                    results += captured
                }
                if (i + 1 < count) {
                    delay(BURST_INTERVAL_MS)
                }
            }
            pruneOldFrames(context)
        }
        return results
    }

    private fun captureSingle(
        context: Context,
        dir: File,
        stem: String,
        backend: RemoteBackend,
        servicePort: PrivilegedServicePort?,
    ): File? {
        if (backend == RemoteBackend.ACCESSIBILITY) {
            if (!ScreenCaptureSession.capturing.value && ScreenCaptureSession.hasPermission()) {
                ScreenCaptureSession.startCapture(context)
            }
            val outPng = File(dir, "$stem.png")
            return if (ScreenCaptureSession.captureToPng(outPng)) outPng else null
        }

        val service = servicePort?.serviceOrNull()
        if (service != null) {
            val outPng = File(dir, "$stem.png")
            val saved = runCatching { service.saveDisplayFrame(outPng.absolutePath) }
                .onFailure { Timber.w(it, "saveDisplayFrame failed") }
                .getOrDefault(false)
            if (saved && outPng.isFile && outPng.length() > 0L) {
                return outPng
            }
            outPng.delete()
            val jpegBytes = runCatching { service.captureFrameJpeg(95) }
                .onFailure { Timber.w(it, "captureFrameJpeg failed") }
                .getOrNull()
            if (jpegBytes != null && jpegBytes.isNotEmpty()) {
                val outJpg = File(dir, "$stem.jpg")
                outJpg.writeBytes(jpegBytes)
                return outJpg
            }
        }
        // 特权服务未连接时，若用户曾授过 MediaProjection 权限也允许顺手取帧
        if (ScreenCaptureSession.capturing.value) {
            val outPng = File(dir, "$stem.png")
            if (ScreenCaptureSession.captureToPng(outPng)) return outPng
        }
        return null
    }
}
