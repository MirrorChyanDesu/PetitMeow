package com.aliothmoon.maafw.accessibility

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.Image
import android.media.ImageReader
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.DisplayMetrics
import android.view.WindowManager
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import timber.log.Timber
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.concurrent.atomic.AtomicReference

/**
 * 托管 MediaProjection + VirtualDisplay + ImageReader 截屏会话。
 *
 * 兼容 Android 14–16 约束：
 * - [MediaProjection] 只能在带 FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION 的前台服务启动后创建。
 * - 先经 [storeConsent] 暂存系统授权弹窗返回的 (resultCode, data)，待 FGS 就绪后调用 [startCapture]。
 * - 注册 [MediaProjection.Callback.onStop] 响应系统回收或用户停止投屏，立刻释放资源并清除可用态。
 * - 每帧 RGBA_8888 同时推送到 native [CustomControllerNative]（NEON 转 BGR24）并保留最新位图快照供校准页抓拍。
 */
object ScreenCaptureSession {

    data class ConsentToken(val resultCode: Int, val data: Intent)

    data class RawFrame(
        val width: Int,
        val height: Int,
        val bgr24: ByteArray,
        val timestampMs: Long,
    )

    private val lock = Any()
    private val pendingConsent = AtomicReference<ConsentToken?>(null)
    private val latestBgrFrame = AtomicReference<RawFrame?>(null)

    private var mediaProjection: MediaProjection? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var imageReader: ImageReader? = null
    private var captureThread: HandlerThread? = null
    private var captureHandler: Handler? = null
    private var captureWidth: Int = 0
    private var captureHeight: Int = 0

    private val _hasConsent = MutableStateFlow(false)
    val hasConsent: StateFlow<Boolean> = _hasConsent.asStateFlow()

    private val _capturing = MutableStateFlow(false)
    val capturing: StateFlow<Boolean> = _capturing.asStateFlow()

    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            Timber.i("MediaProjection stopped by system or user")
            stopCapture(clearConsent = true)
        }
    }

    /** 构造系统屏幕录制授权 Intent */
    fun createConsentIntent(context: Context): Intent {
        val manager = context.getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        return manager.createScreenCaptureIntent()
    }

    /** 保存用户刚刚授予的 MediaProjection 令牌（Android 14+ 令牌单次有效） */
    fun storeConsent(resultCode: Int, data: Intent?) {
        if (resultCode != Activity.RESULT_OK || data == null) {
            Timber.w("MediaProjection consent rejected resultCode=%d", resultCode)
            return
        }
        pendingConsent.set(ConsentToken(resultCode, Intent(data)))
        _hasConsent.value = true
    }

    /** 当前是否已持有有效 MediaProjection 实例或待消费令牌 */
    fun hasPermission(): Boolean = synchronized(lock) {
        mediaProjection != null || pendingConsent.get() != null
    }

    /** 是否需要在 RunForegroundService 启动时声明 FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION */
    fun needsMediaProjectionFgs(): Boolean = hasPermission()

    fun currentSize(): Pair<Int, Int>? = synchronized(lock) {
        if (captureWidth > 0 && captureHeight > 0) captureWidth to captureHeight else null
    }

    /**
     * 在已持有 mediaProjection FGS 的前提下启动 VirtualDisplay + ImageReader。
     * 若已在采集中且分辨率一致则直接复用。
     */
    fun startCapture(context: Context): Boolean {
        val appContext = context.applicationContext
        val (width, height, densityDpi) = readDisplayMetrics(appContext)
        synchronized(lock) {
            if (mediaProjection != null && virtualDisplay != null && imageReader != null) {
                if (captureWidth == width && captureHeight == height) {
                    return true
                }
                rebuildVirtualDisplayLocked(width, height, densityDpi)
                return virtualDisplay != null
            }

            val token = pendingConsent.getAndSet(null)
            if (token == null) {
                _hasConsent.value = false
                Timber.w("startCapture called without MediaProjection consent token")
                return false
            }

            val manager = appContext.getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
            val projection = runCatching {
                manager.getMediaProjection(token.resultCode, token.data)
            }.onFailure {
                Timber.e(it, "getMediaProjection failed (ensure mediaProjection FGS is active)")
            }.getOrNull() ?: run {
                _hasConsent.value = false
                return false
            }

            val thread = HandlerThread("petit-mediaprojection").apply { start() }
            val handler = Handler(thread.looper)
            captureThread = thread
            captureHandler = handler
            mediaProjection = projection
            projection.registerCallback(projectionCallback, handler)

            rebuildVirtualDisplayLocked(width, height, densityDpi)
            val ok = virtualDisplay != null
            _capturing.value = ok
            _hasConsent.value = ok
            if (!ok) {
                releaseLocked(clearConsent = true)
            }
            return ok
        }
    }

    private fun rebuildVirtualDisplayLocked(width: Int, height: Int, densityDpi: Int) {
        virtualDisplay?.release()
        virtualDisplay = null
        imageReader?.close()
        imageReader = null

        val projection = mediaProjection ?: return
        val handler = captureHandler ?: return
        val reader = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, MAX_IMAGES)
        reader.setOnImageAvailableListener({ r -> onImageAvailable(r) }, handler)
        val display = runCatching {
            projection.createVirtualDisplay(
                "PetitMeowCapture",
                width,
                height,
                densityDpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
                reader.surface,
                null,
                handler,
            )
        }.onFailure {
            Timber.e(it, "createVirtualDisplay failed (%dx%d)", width, height)
            reader.close()
        }.getOrNull()

        if (display != null) {
            imageReader = reader
            virtualDisplay = display
            captureWidth = width
            captureHeight = height
            Timber.i("ScreenCaptureSession started: %dx%d dpi=%d", width, height, densityDpi)
        }
    }

    private fun onImageAvailable(reader: ImageReader) {
        var image: Image? = null
        try {
            image = reader.acquireLatestImage() ?: return
            val plane = image.planes.firstOrNull() ?: return
            val buffer = plane.buffer ?: return
            val width = image.width
            val height = image.height
            val rowStride = plane.rowStride
            val pixelStride = plane.pixelStride
            if (width <= 0 || height <= 0 || pixelStride < 3) return

            if (CustomControllerNative.loaded && buffer.isDirect) {
                CustomControllerNative.pushRgbaFrame(buffer, width, height, rowStride, pixelStride)
            }
            // 同步保存一份轻量 BGR24 供校准抓拍使用（仅当非空缓冲时转换）
            val bgr = rgbaBufferToBgr24(buffer, width, height, rowStride, pixelStride)
            latestBgrFrame.set(RawFrame(width, height, bgr, System.currentTimeMillis()))
        } catch (t: Throwable) {
            Timber.w(t, "Error reading MediaProjection frame")
        } finally {
            runCatching { image?.close() }
        }
    }

    /** 释放 VirtualDisplay、ImageReader 与 MediaProjection；严格避免句柄泄漏 */
    fun stopCapture(clearConsent: Boolean = false) {
        synchronized(lock) {
            releaseLocked(clearConsent)
        }
    }

    private fun releaseLocked(clearConsent: Boolean) {
        runCatching { virtualDisplay?.release() }
        virtualDisplay = null
        runCatching { imageReader?.setOnImageAvailableListener(null, null) }
        runCatching { imageReader?.close() }
        imageReader = null
        runCatching { mediaProjection?.unregisterCallback(projectionCallback) }
        runCatching { mediaProjection?.stop() }
        mediaProjection = null
        runCatching { captureThread?.quitSafely() }
        captureThread = null
        captureHandler = null
        captureWidth = 0
        captureHeight = 0
        latestBgrFrame.set(null)
        CustomControllerNative.clearFrame()
        if (clearConsent) {
            pendingConsent.set(null)
        }
        _capturing.value = false
        _hasConsent.value = pendingConsent.get() != null
    }

    /** 获取最新 BGR24 帧（线程安全快照） */
    fun latestFrame(): RawFrame? = latestBgrFrame.get()

    /** 将最新帧转为 Bitmap（调用方负责 recycle） */
    fun latestBitmap(): Bitmap? {
        val frame = latestBgrFrame.get() ?: return null
        return bgr24ToBitmap(frame.bgr24, frame.width, frame.height)
    }

    /** 单帧保存为 PNG 文件 */
    fun captureToPng(outputFile: File): Boolean {
        val bitmap = latestBitmap() ?: return false
        return try {
            outputFile.parentFile?.mkdirs()
            outputFile.outputStream().use { out ->
                bitmap.compress(Bitmap.CompressFormat.PNG, 100, out)
            }
        } catch (t: Throwable) {
            Timber.w(t, "Failed to write PNG frame to %s", outputFile.absolutePath)
            false
        } finally {
            bitmap.recycle()
        }
    }

    /** 单帧编码为 JPEG 字节 */
    fun captureToJpegBytes(quality: Int = 90): ByteArray? {
        val bitmap = latestBitmap() ?: return null
        return try {
            val out = ByteArrayOutputStream()
            bitmap.compress(Bitmap.CompressFormat.JPEG, quality.coerceIn(10, 100), out)
            out.toByteArray()
        } finally {
            bitmap.recycle()
        }
    }

    /** 连拍 [count] 帧（默认 5 帧、300ms 间隔），写入 [outputDir] 并返回成功文件列表 */
    suspend fun captureBurstPng(
        outputDir: File,
        count: Int = 5,
        intervalMs: Long = 300L,
    ): List<File> {
        outputDir.mkdirs()
        val files = mutableListOf<File>()
        val stamp = System.currentTimeMillis()
        for (i in 0 until count) {
            val file = File(outputDir, "frame_${stamp}_${i + 1}.png")
            if (captureToPng(file)) {
                files += file
            }
            if (i + 1 < count) {
                delay(intervalMs)
            }
        }
        return files
    }

    private fun readDisplayMetrics(context: Context): Triple<Int, Int, Int> {
        val wm = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
        val densityDpi = context.resources.displayMetrics.densityDpi.coerceAtLeast(160)
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val bounds = wm.currentWindowMetrics.bounds
            Triple(bounds.width().coerceAtLeast(1), bounds.height().coerceAtLeast(1), densityDpi)
        } else {
            val metrics = DisplayMetrics()
            @Suppress("DEPRECATION")
            wm.defaultDisplay.getRealMetrics(metrics)
            Triple(metrics.widthPixels.coerceAtLeast(1), metrics.heightPixels.coerceAtLeast(1), densityDpi)
        }
    }

    internal fun rgbaBufferToBgr24(
        buffer: java.nio.ByteBuffer,
        width: Int,
        height: Int,
        rowStride: Int,
        pixelStride: Int,
    ): ByteArray {
        val dup = buffer.duplicate().apply { rewind() }
        val rowBytes = ByteArray(rowStride)
        val out = ByteArray(width * height * 3)
        var dst = 0
        for (y in 0 until height) {
            val remaining = dup.remaining()
            if (remaining <= 0) break
            val toRead = minOf(rowStride, remaining)
            dup.get(rowBytes, 0, toRead)
            var src = 0
            for (x in 0 until width) {
                if (src + 2 >= toRead) break
                out[dst] = rowBytes[src + 2]
                out[dst + 1] = rowBytes[src + 1]
                out[dst + 2] = rowBytes[src]
                src += pixelStride
                dst += 3
            }
        }
        return out
    }

    internal fun bgr24ToBitmap(bgr: ByteArray, width: Int, height: Int): Bitmap {
        val pixels = IntArray(width * height)
        var src = 0
        for (i in pixels.indices) {
            val b = bgr[src].toInt() and 0xFF
            val g = bgr[src + 1].toInt() and 0xFF
            val r = bgr[src + 2].toInt() and 0xFF
            pixels[i] = (0xFF shl 24) or (r shl 16) or (g shl 8) or b
            src += 3
        }
        return Bitmap.createBitmap(pixels, width, height, Bitmap.Config.ARGB_8888)
    }

    private const val MAX_IMAGES = 2
}
