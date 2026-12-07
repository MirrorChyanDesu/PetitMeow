package com.aliothmoon.maafw.capability

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.BatteryManager
import android.os.Build
import com.aliothmoon.maafw.BuildConfig
import com.aliothmoon.maafw.RemoteService
import com.aliothmoon.maafw.accessibility.ScreenCaptureSession
import com.aliothmoon.maafw.config.UserConfigurationStore
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.constant.DefaultDisplayConfig
import com.aliothmoon.maafw.constant.DisplayMode
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.i18n.LocalizedTextRenderer
import com.aliothmoon.maafw.i18n.UiText
import com.aliothmoon.maafw.maa.MaaFrameworkLoader
import com.aliothmoon.maafw.privileged.DISPLAY_CALL_TIMEOUT_MS
import com.aliothmoon.maafw.privileged.PrivilegedServicePort
import com.aliothmoon.maafw.privileged.PrivilegedServiceState
import com.aliothmoon.maafw.privileged.RemoteAccessPort
import com.aliothmoon.maafw.privileged.START_DISPLAY_TIMEOUT_MS
import com.aliothmoon.maafw.privileged.ServiceConnectResult
import com.aliothmoon.maafw.project.PiInstaller
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ZipSafety
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.runner.ResolutionPresets
import com.aliothmoon.maafw.runner.RunLauncher
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunLogRecorder
import com.aliothmoon.maafw.runner.RunSessionLogStore
import com.aliothmoon.maafw.runner.RunnerPort
import com.aliothmoon.maafw.runner.isBusy
import com.aliothmoon.maafw.runner.screenSize
import com.aliothmoon.maafw.service.AccessibilityHelperService
import com.aliothmoon.maafw.service.RunForegroundService
import com.aliothmoon.maafw.settings.AppSettingsManager
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.File
import java.io.IOException
import java.security.SecureRandom
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.util.Base64
import java.util.Locale
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.roundToInt

/** Android 生产平台实现：始终持有 `applicationContext`，无 Activity 泄漏。 */
class AndroidCapabilityPlatform(
    context: Context,
    override val projectRepository: ProjectRepository,
    override val configurationStore: UserConfigurationStore,
    override val runnerPort: RunnerPort,
    override val runLauncher: RunLauncher,
    private val runLogRecorder: RunLogRecorder,
    override val sessionLogStore: RunSessionLogStore,
    private val servicePort: PrivilegedServicePort,
    private val remoteAccessPort: RemoteAccessPort,
    private val appSettings: AppSettingsManager,
    private val piInstaller: PiInstaller,
    private val textRenderer: LocalizedTextRenderer,
    override val backgroundScope: CoroutineScope,
    override val backupManager: ConfigBackupManager,
    override val anchorStore: AnchorOverrideStore,
    override val redeemCodeStore: RedeemCodeStore,
    override val pageLoopStore: PageLoopStore,
    override val sessionOverrideStore: SessionOverrideStore,
    override val probeBridge: AgentProbeBridge,
    override val ocrEngine: OfflineOcrEngine,
    override val executionTracker: CapabilityExecutionTracker = CapabilityExecutionTracker(),
    private val foregroundDebugAllowedProvider: () -> Boolean = { false },
) : CapabilityPlatform {

    private val appContext: Context = context.applicationContext
    private val json = Json { ignoreUnknownKeys = true }

    override fun appFilesRoot(): File =
        appContext.getExternalFilesDir(null) ?: AppPaths.ROOT

    override fun piRootOrNull(): File? =
        runCatching { piInstaller.installedDir() }.getOrNull()
            ?: File(appFilesRoot(), AppFiles.PI_DIR).takeIf { it.isDirectory }

    override fun cacheDir(): File = appContext.cacheDir

    override fun nativeLibraryDir(): File = File(appContext.applicationInfo.nativeLibraryDir)

    override fun appVersion(): String = BuildConfig.VERSION_NAME

    override fun renderUiText(text: UiText): String =
        runCatching { textRenderer.render(text) }.getOrDefault(text.toString())

    override fun recentRunLogLines(limit: Int): List<LogLineRecord> {
        val entries = runLogRecorder.runLog.value.all
        return entries.takeLast(limit.coerceIn(0, 500)).map { e ->
            LogLineRecord(atMillis = e.atMillis, kind = e.kind, text = renderUiText(e.text))
        }
    }

    override fun currentBackend(): RemoteBackend = appSettings.startupBackend.value

    override fun isForegroundAccessibilityControlAllowed(): Boolean = foregroundDebugAllowedProvider()

    override fun isMaaFrameworkLoaded(): Boolean =
        File(nativeLibraryDir(), "libMaaFramework.so").isFile ||
            runCatching { servicePort.serviceOrNull()?.maaVersion() != null }.getOrDefault(false) ||
            MaaFrameworkLoader.library != null

    override fun readBundledAssetText(assetPath: String): String? = runCatching {
        appContext.assets.open(assetPath).bufferedReader(Charsets.UTF_8).use { it.readText() }
    }.getOrNull()

    override fun deviceInfo(): DeviceRuntimeInfo {
        val backend = currentBackend()
        val accessState = remoteAccessPort.state.value
        val scr = runCatching { screenSize(appContext) }.getOrNull()
        val insets = PetitAgentEnv.readForegroundSafeInsets(appContext)
        val batteryIntent = runCatching {
            appContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        }.getOrNull()
        val level = batteryIntent?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = batteryIntent?.getIntExtra(BatteryManager.EXTRA_SCALE, 100)?.takeIf { it > 0 } ?: 100
        val pct = if (level >= 0) ((level * 100f) / scale).roundToInt().coerceIn(0, 100) else -1
        val status = batteryIntent?.getIntExtra(BatteryManager.EXTRA_STATUS, -1) ?: -1
        val charging = status == BatteryManager.BATTERY_STATUS_CHARGING || status == BatteryManager.BATTERY_STATUS_FULL
        val batteryTempC = ((batteryIntent?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0) / 10.0)

        val thermal = readThermalState(batteryTempC)
        return DeviceRuntimeInfo(
            device = "${Build.MANUFACTURER} ${Build.MODEL}".trim(),
            apiLevel = Build.VERSION.SDK_INT,
            screenWidth = scr?.width ?: 0,
            screenHeight = scr?.height ?: 0,
            safeInsets = insets,
            backend = backend,
            backendGranted = accessState.isGranted(backend),
            serviceConnected = servicePort.serviceState.value == PrivilegedServiceState.Connected,
            batteryPct = pct,
            batteryCharging = charging,
            thermalLevel = thermal.first,
            thermalTempC = thermal.second,
            thermalFpsScale = thermal.third,
            fgsActive = runnerPort.state.value.phase.isBusy || RunForegroundService.isMediaProjectionActive,
            telemetryEnabled = appSettings.telemetryEnabled.value,
            runMode = appSettings.runMode.value,
            appVersion = BuildConfig.VERSION_NAME,
            foregroundDebugAllowed = foregroundDebugAllowedProvider(),
        )
    }

    private fun readThermalState(fallbackTempC: Double): Triple<String, Double, Double> {
        val piRoot = piRootOrNull()
        val file = piRoot?.let { PetitAgentEnv.thermalStateFile(it) }
        if (file != null && file.isFile) {
            val parsed = runCatching { json.parseToJsonElement(file.readText(Charsets.UTF_8)).jsonObject }.getOrNull()
            if (parsed != null) {
                val lvl = parsed["level"]?.jsonPrimitive?.content ?: "normal"
                val tmp = parsed["temp_c"]?.jsonPrimitive?.doubleOrNull ?: fallbackTempC
                val fps = parsed["fps_scale"]?.jsonPrimitive?.doubleOrNull ?: 1.0
                return Triple(lvl, tmp, fps)
            }
        }
        return Triple("normal", fallbackTempC, 1.0)
    }

    override suspend fun virtualDisplayInfo(): VirtualDisplayInfoSnapshot = withContext(Dispatchers.IO) {
        val svc = servicePort.serviceOrNull() ?: return@withContext VirtualDisplayInfoSnapshot()
        runCatching {
            val raw = svc.virtualDisplayInfo
            val obj = json.parseToJsonElement(raw).jsonObject
            val id = obj["displayId"]?.jsonPrimitive?.intOrNull ?: DefaultDisplayConfig.DISPLAY_NONE
            VirtualDisplayInfoSnapshot(
                displayId = if (id > 0) id else DefaultDisplayConfig.DISPLAY_NONE,
                width = obj["width"]?.jsonPrimitive?.intOrNull ?: DefaultDisplayConfig.WIDTH,
                height = obj["height"]?.jsonPrimitive?.intOrNull ?: DefaultDisplayConfig.HEIGHT,
                dpi = obj["dpi"]?.jsonPrimitive?.intOrNull ?: DefaultDisplayConfig.DPI,
                flagTier = obj["flagTier"]?.jsonPrimitive?.intOrNull ?: DefaultDisplayConfig.DISPLAY_NONE,
                mode = obj["mode"]?.jsonPrimitive?.intOrNull ?: DisplayMode.BACKGROUND,
            )
        }.getOrDefault(VirtualDisplayInfoSnapshot())
    }

    override suspend fun isPackageInstalled(packageName: String): Boolean = withContext(Dispatchers.IO) {
        val svc = servicePort.serviceOrNull()
        if (svc != null) {
            runCatching { svc.isPackageInstalled(packageName) }.getOrNull()?.let { return@withContext it }
        }
        runCatching {
            appContext.packageManager.getPackageInfo(packageName, 0)
            true
        }.getOrDefault(false)
    }

    override suspend fun isAppOnVirtualDisplay(packageName: String): Boolean = withContext(Dispatchers.IO) {
        val svc = servicePort.serviceOrNull() ?: return@withContext false
        val id = runCatching { svc.virtualDisplayId }.getOrDefault(DefaultDisplayConfig.DISPLAY_NONE)
        if (id <= 0) return@withContext false
        runCatching { svc.isAppOnVirtualDisplay(packageName) }.getOrDefault(false)
    }

    override suspend fun visiblePackages(displayId: Int): List<String> = withContext(Dispatchers.IO) {
        if (displayId <= 0) return@withContext emptyList()
        val svc = servicePort.serviceOrNull() ?: return@withContext emptyList()
        runCatching { svc.getVisiblePackages(displayId).orEmpty() }.getOrDefault(emptyList())
    }

    override suspend fun manageVirtualDisplay(
        action: String,
        preset: String?,
        packageName: String,
        forceStop: Boolean,
    ): Result<JsonObject> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                throw UnsupportedBackendException("Virtual display management is unavailable on Accessibility backend")
            }
            val svc = ensureConnectedService()
            val normalizedAction = action.trim().lowercase(Locale.ROOT)
            val resolvedPreset = preset?.trim()?.uppercase(Locale.ROOT)?.let { p ->
                ResolutionPresets.builtIn.firstOrNull { it.label.equals(p, ignoreCase = true) }
                    ?: throw IllegalArgumentException("Unknown preset '$preset'; expected 720P or 1080P")
            }

            val succeeded = when (normalizedAction) {
                "create" -> {
                    servicePort.callOrRestart(svc, "setVirtualDisplayMode", DISPLAY_CALL_TIMEOUT_MS) {
                        it.setVirtualDisplayMode(DisplayMode.BACKGROUND)
                    }
                    if (resolvedPreset != null) {
                        servicePort.callOrRestart(svc, "setVirtualDisplayResolution", DISPLAY_CALL_TIMEOUT_MS) {
                            it.setVirtualDisplayResolution(
                                resolvedPreset.resolution.width,
                                resolvedPreset.resolution.height,
                                resolvedPreset.dpi,
                            )
                        }
                    }
                    val id = servicePort.callOrRestart(svc, "startVirtualDisplay", START_DISPLAY_TIMEOUT_MS) {
                        it.startVirtualDisplay()
                    }
                    id > 0
                }

                "recreate" -> {
                    servicePort.callOrRestart(svc, "stopVirtualDisplay", DISPLAY_CALL_TIMEOUT_MS) {
                        it.stopVirtualDisplay()
                    }
                    servicePort.callOrRestart(svc, "setVirtualDisplayMode", DISPLAY_CALL_TIMEOUT_MS) {
                        it.setVirtualDisplayMode(DisplayMode.BACKGROUND)
                    }
                    if (resolvedPreset != null) {
                        servicePort.callOrRestart(svc, "setVirtualDisplayResolution", DISPLAY_CALL_TIMEOUT_MS) {
                            it.setVirtualDisplayResolution(
                                resolvedPreset.resolution.width,
                                resolvedPreset.resolution.height,
                                resolvedPreset.dpi,
                            )
                        }
                    }
                    val id = servicePort.callOrRestart(svc, "startVirtualDisplay", START_DISPLAY_TIMEOUT_MS) {
                        it.startVirtualDisplay()
                    }
                    id > 0
                }

                "stop" -> {
                    servicePort.callOrRestart(svc, "stopVirtualDisplay", DISPLAY_CALL_TIMEOUT_MS) {
                        it.stopVirtualDisplay()
                    }
                    true
                }

                "launch_app" -> {
                    requireActiveVirtualDisplay(svc)
                    servicePort.callOrRestart(svc, "launchAppOnVirtualDisplay", DISPLAY_CALL_TIMEOUT_MS) {
                        it.launchAppOnVirtualDisplay(packageName, forceStop)
                    }
                }

                "focus_app" -> {
                    requireActiveVirtualDisplay(svc)
                    servicePort.callOrRestart(svc, "moveAppToVirtualDisplay", DISPLAY_CALL_TIMEOUT_MS) {
                        it.moveAppToVirtualDisplay(packageName) || it.launchAppOnVirtualDisplay(packageName, false)
                    }
                }

                "stop_app" -> {
                    servicePort.callOrRestart(svc, "stopPackage", DISPLAY_CALL_TIMEOUT_MS) {
                        it.stopPackage(packageName)
                    }
                }

                else -> throw IllegalArgumentException(
                    "Invalid action '$action'; expected create|recreate|stop|launch_app|focus_app|stop_app",
                )
            }

            val afterInfo = virtualDisplayInfo()
            val onDisplay = if (afterInfo.active) isAppOnVirtualDisplay(packageName) else false
            buildJsonObject {
                put("display_id", afterInfo.displayId)
                put("action", normalizedAction)
                put("succeeded", succeeded)
                put("target_on_display", onDisplay)
                put("width", afterInfo.width)
                put("height", afterInfo.height)
                put("dpi", afterInfo.dpi)
            }
        }
    }

    override suspend fun tap(x: Int, y: Int, durationMs: Int, contact: Int): Result<Boolean> =
        withContext(Dispatchers.IO) {
            runCatching {
                if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                    requireForegroundAccessibilityAllowed()
                    val (px, py) = scaleToScreen(x, y)
                    AccessibilityHelperService.gestureInjector.click(px, py, durationMs.toLong())
                } else {
                    val (svc, info) = requirePrivilegedVirtualDisplay()
                    val (px, py) = scaleToDisplay(x, y, info)
                    svc.tapVirtualDisplay(px, py, durationMs, contact)
                }
            }
        }

    override suspend fun swipe(
        x1: Int,
        y1: Int,
        x2: Int,
        y2: Int,
        durationMs: Int,
        steps: Int,
        contact: Int,
    ): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                requireForegroundAccessibilityAllowed()
                val (sx, sy) = scaleToScreen(x1, y1)
                val (ex, ey) = scaleToScreen(x2, y2)
                AccessibilityHelperService.gestureInjector.swipe(sx, sy, ex, ey, durationMs)
            } else {
                val (svc, info) = requirePrivilegedVirtualDisplay()
                val (sx, sy) = scaleToDisplay(x1, y1, info)
                val (ex, ey) = scaleToDisplay(x2, y2, info)
                svc.swipeVirtualDisplay(sx, sy, ex, ey, durationMs, steps, contact)
            }
        }
    }

    override suspend fun touchDown(x: Int, y: Int, contact: Int): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                requireForegroundAccessibilityAllowed()
                val (px, py) = scaleToScreen(x, y)
                AccessibilityHelperService.gestureInjector.touchDown(contact, px, py)
            } else {
                val (svc, info) = requirePrivilegedVirtualDisplay()
                val (px, py) = scaleToDisplay(x, y, info)
                svc.touchDown(px, py, contact)
                true
            }
        }
    }

    override suspend fun touchMove(x: Int, y: Int, contact: Int): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                requireForegroundAccessibilityAllowed()
                val (px, py) = scaleToScreen(x, y)
                AccessibilityHelperService.gestureInjector.touchMove(contact, px, py)
            } else {
                val (svc, info) = requirePrivilegedVirtualDisplay()
                val (px, py) = scaleToDisplay(x, y, info)
                svc.touchMove(px, py, contact)
                true
            }
        }
    }

    override suspend fun touchUp(x: Int, y: Int, contact: Int): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                requireForegroundAccessibilityAllowed()
                AccessibilityHelperService.gestureInjector.touchUp(contact)
            } else {
                val (svc, info) = requirePrivilegedVirtualDisplay()
                val (px, py) = scaleToDisplay(x, y, info)
                svc.touchUp(px, py, contact)
                true
            }
        }
    }

    override suspend fun cancelTouches(): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                AccessibilityHelperService.cancelActiveGestures()
                true
            } else {
                val svc = servicePort.serviceOrNull() ?: return@runCatching false
                svc.cancelTouches()
            }
        }
    }

    override suspend fun holdAndCapture(
        x: Int,
        y: Int,
        moveToX: Int,
        moveToY: Int,
        holdMs: Int,
        framePath: String,
        releaseAfter: Boolean,
        contact: Int,
    ): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                requireForegroundAccessibilityAllowed()
                val injector = AccessibilityHelperService.gestureInjector
                val (sx, sy) = scaleToScreen(x, y)
                if (!injector.touchDown(contact, sx, sy)) return@runCatching false
                var released = false
                try {
                    if (moveToX >= 0 && moveToY >= 0) {
                        val (mx, my) = scaleToScreen(moveToX, moveToY)
                        injector.touchMove(contact, mx, my)
                    }
                    if (holdMs > 0) Thread.sleep(holdMs.toLong())
                    val ok = ScreenCaptureSession.captureToPng(File(framePath))
                    if (releaseAfter) {
                        injector.touchUp(contact)
                        released = true
                    }
                    ok
                } finally {
                    if (releaseAfter && !released) {
                        injector.touchUp(contact)
                    }
                }
            } else {
                val (svc, info) = requirePrivilegedVirtualDisplay()
                val (sx, sy) = scaleToDisplay(x, y, info)
                val (mx, my) = if (moveToX >= 0 && moveToY >= 0) scaleToDisplay(moveToX, moveToY, info) else (-1 to -1)
                svc.holdAndSaveDisplayFrame(sx, sy, mx, my, holdMs, framePath, releaseAfter, contact)
            }
        }
    }

    override suspend fun pinch(
        cx: Int,
        cy: Int,
        startRadius: Int,
        endRadius: Int,
        durationMs: Int,
        steps: Int,
    ): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                throw UnsupportedBackendException(
                    "Multi-touch pinch is not supported on single-finger Accessibility backend",
                )
            }
            val (svc, info) = requirePrivilegedVirtualDisplay()
            val (pcx, pcy) = scaleToDisplay(cx, cy, info)
            val scale = info.width.toDouble() / UidMasker.REF_WIDTH
            val sr = (startRadius * scale).roundToInt().coerceAtLeast(0)
            val er = (endRadius * scale).roundToInt().coerceAtLeast(0)
            svc.pinchVirtualDisplay(pcx, pcy, sr, er, durationMs, steps)
        }
    }

    override suspend fun inputText(text: String): Result<Boolean> = withContext(Dispatchers.IO) {
        runCatching {
            if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                throw UnsupportedBackendException(
                    "Direct virtual display text input requires privileged backend (Shizuku/Root)",
                )
            }
            val (svc, _) = requirePrivilegedVirtualDisplay()
            svc.inputTextOnVirtualDisplay(text)
        }
    }

    override suspend fun saveRawDisplayFrame(target: File, format: String, quality: Int): Result<Boolean> =
        withContext(Dispatchers.IO) {
            runCatching {
                if (currentBackend() == RemoteBackend.ACCESSIBILITY) {
                    requireForegroundAccessibilityAllowed()
                    if (format == "jpeg") {
                        val bytes = ScreenCaptureSession.captureToJpegBytes(quality) ?: return@runCatching false
                        target.parentFile?.mkdirs()
                        target.writeBytes(bytes)
                        true
                    } else {
                        ScreenCaptureSession.captureToPng(target)
                    }
                } else {
                    val (svc, _) = requirePrivilegedVirtualDisplay()
                    if (format == "jpeg") {
                        svc.saveDisplayFrameJpeg(target.absolutePath, quality.coerceIn(1, 100))
                    } else {
                        svc.saveDisplayFrame(target.absolutePath)
                    }
                }
            }
        }

    override suspend fun postProcessFrame(
        rawFile: File,
        outFile: File,
        maskUid: Boolean,
        drawGrid: Boolean,
        gridStepPx: Int,
        format: String,
        quality: Int,
    ): Result<Pair<Int, Int>> = withContext(Dispatchers.IO) {
        runCatching {
            val decoded = BitmapFactory.decodeFile(rawFile.absolutePath)
                ?: throw IOException("Failed to decode captured frame")
            var current = decoded
            try {
                if (maskUid) {
                    val masked = UidMasker.maskBottomRightUid(current)
                    if (masked !== current) {
                        current.recycle()
                        current = masked
                    }
                }
                if (drawGrid) {
                    val gridded = UidMasker.drawGridOverlay(current, gridStepPx)
                    if (gridded !== current) {
                        current.recycle()
                        current = gridded
                    }
                }
                val compressFmt = if (format == "jpeg") Bitmap.CompressFormat.JPEG else Bitmap.CompressFormat.PNG
                val q = if (format == "jpeg") quality.coerceIn(1, 100) else 100
                outFile.parentFile?.mkdirs()
                val tmp = File(outFile.parentFile, "${outFile.name}.tmp")
                val ok = tmp.outputStream().use { current.compress(compressFmt, q, it) }
                if (!ok) {
                    tmp.delete()
                    throw IOException("Failed to encode processed frame")
                }
                if (!tmp.renameTo(outFile)) {
                    outFile.outputStream().use { out -> tmp.inputStream().use { it.copyTo(out) } }
                    tmp.delete()
                }
                current.width to current.height
            } finally {
                current.recycle()
            }
        }
    }

    override suspend fun readInlineImage(file: File, format: String): Result<InlineImage> =
        withContext(Dispatchers.IO) {
            runCatching {
                val bytes = file.readBytes()
                val (w, h) = OfflineOcrEngine.readImageDimensions(bytes)
                    ?: (UidMasker.REF_WIDTH to UidMasker.REF_HEIGHT)
                val mime = if (format == "jpeg" || file.extension.lowercase(Locale.ROOT) in setOf("jpg", "jpeg")) {
                    "image/jpeg"
                } else {
                    "image/png"
                }
                InlineImage(
                    mimeType = mime,
                    base64 = Base64.getEncoder().encodeToString(bytes),
                    width = w,
                    height = h,
                )
            }
        }

    override suspend fun sampleColorsBitmap(file: File, roi: List<Int>): Result<JsonObject> =
        withContext(Dispatchers.IO) {
            runCatching {
                val bmp = BitmapFactory.decodeFile(file.absolutePath)
                    ?: throw IOException("Failed to decode image for color sampling")
                try {
                    BitmapVisionUtils.sampleRegionColors(bmp, roi)
                } finally {
                    bmp.recycle()
                }
            }
        }

    override suspend fun computeBurstMetric(
        currentFile: File,
        previousFile: File?,
        trigger: String,
    ): Result<Pair<Boolean, Double>> = withContext(Dispatchers.IO) {
        runCatching {
            val mode = trigger.trim().lowercase(Locale.ROOT)
            if (mode == "none") return@runCatching false to 0.0
            val cur = BitmapFactory.decodeFile(currentFile.absolutePath)
                ?: throw IOException("Failed to decode burst frame")
            var prev: Bitmap? = null
            try {
                when (mode) {
                    "gold_ring" -> {
                        val ratio = BitmapVisionUtils.goldRingRatio(cur)
                        (ratio >= 0.55) to ratio
                    }

                    "yellow_blob" -> {
                        val ratio = BitmapVisionUtils.yellowBlobRatio(cur)
                        (ratio >= 0.0025) to ratio
                    }

                    "brown_pill" -> {
                        val ratio = BitmapVisionUtils.brownPillRatio(cur)
                        (ratio >= 0.025) to ratio
                    }

                    "frame_diff" -> {
                        if (previousFile == null || !previousFile.isFile) {
                            false to 0.0
                        } else {
                            prev = BitmapFactory.decodeFile(previousFile.absolutePath)
                            val diff = if (prev != null) BitmapVisionUtils.meanFrameDiff(prev, cur) else 0.0
                            (diff >= 8.0) to diff
                        }
                    }

                    else -> throw IllegalArgumentException(
                        "Invalid trigger '$trigger'; expected none|gold_ring|yellow_blob|brown_pill|frame_diff",
                    )
                }
            } finally {
                prev?.recycle()
                cur.recycle()
            }
        }
    }

    override suspend fun cropTemplateFile(
        sourceFile: File,
        roi: List<Int>,
        maskMode: String,
        outputFile: File,
    ): Result<Pair<Int, Int>> = withContext(Dispatchers.IO) {
        runCatching {
            val src = BitmapFactory.decodeFile(sourceFile.absolutePath)
                ?: throw IOException("Failed to decode source image for cropping")
            var cropped: Bitmap? = null
            try {
                cropped = BitmapVisionUtils.cropWithMask(src, roi, maskMode)
                outputFile.parentFile?.mkdirs()
                val ok = outputFile.outputStream().use { cropped.compress(Bitmap.CompressFormat.PNG, 100, it) }
                if (!ok) throw IOException("Failed to encode cropped template PNG")
                cropped.width to cropped.height
            } finally {
                if (cropped != null && cropped !== src) cropped.recycle()
                src.recycle()
            }
        }
    }

    override suspend fun meanFrameDiff(fileA: File, fileB: File, roi: List<Int>?): Result<Double> =
        withContext(Dispatchers.IO) {
            runCatching {
                val a = BitmapFactory.decodeFile(fileA.absolutePath)
                    ?: throw IOException("Failed to decode previous frame")
                val b = BitmapFactory.decodeFile(fileB.absolutePath)
                    ?: run {
                        a.recycle()
                        throw IOException("Failed to decode current frame")
                    }
                try {
                    BitmapVisionUtils.meanFrameDiff(a, b, roi)
                } finally {
                    a.recycle()
                    b.recycle()
                }
            }
        }

    private suspend fun ensureConnectedService(): RemoteService {
        servicePort.serviceOrNull()?.let { return it }
        when (val res = servicePort.connect()) {
            is ServiceConnectResult.Connected ->
                return servicePort.serviceOrNull()
                    ?: throw VirtualDisplayUnavailableException("Privileged service disconnected immediately")

            is ServiceConnectResult.NotReady ->
                throw VirtualDisplayUnavailableException(
                    "Privileged backend ${res.backend.name} is not ready (${res.failure.name})",
                )

            is ServiceConnectResult.Failed ->
                throw VirtualDisplayUnavailableException(
                    "Failed to connect privileged backend ${res.backend.name}: ${res.error.message}",
                )
        }
    }

    private fun requireActiveVirtualDisplay(svc: RemoteService): Int {
        val id = svc.virtualDisplayId
        if (id <= 0) {
            throw VirtualDisplayUnavailableException(
                "No active virtual display (displayId <= 0); refusing to touch primary Display #0",
            )
        }
        return id
    }

    private suspend fun requirePrivilegedVirtualDisplay(): Pair<RemoteService, VirtualDisplayInfoSnapshot> {
        val svc = servicePort.serviceOrNull()
            ?: throw VirtualDisplayUnavailableException("Privileged service is not connected")
        requireActiveVirtualDisplay(svc)
        val info = virtualDisplayInfo()
        if (!info.active) {
            throw VirtualDisplayUnavailableException(
                "No active virtual display (displayId <= 0); refusing to touch primary Display #0",
            )
        }
        return svc to info
    }

    private fun requireForegroundAccessibilityAllowed() {
        if (!AccessibilityHelperService.isConnected.value) {
            throw UnsupportedBackendException("Accessibility service is not connected")
        }
        if (!foregroundDebugAllowedProvider()) {
            throw UnsupportedBackendException(
                "Foreground Accessibility debug control is disabled; enable explicit foreground confirmation in app settings",
            )
        }
    }

    private fun scaleToDisplay(x720: Int, y720: Int, info: VirtualDisplayInfoSnapshot): Pair<Int, Int> {
        val px = (x720.toDouble() * info.width / UidMasker.REF_WIDTH).roundToInt()
            .coerceIn(0, (info.width - 1).coerceAtLeast(0))
        val py = (y720.toDouble() * info.height / UidMasker.REF_HEIGHT).roundToInt()
            .coerceIn(0, (info.height - 1).coerceAtLeast(0))
        return px to py
    }

    private fun scaleToScreen(x720: Int, y720: Int): Pair<Int, Int> {
        val size = ScreenCaptureSession.currentSize()
            ?: runCatching { screenSize(appContext).let { it.width to it.height } }.getOrNull()
            ?: (UidMasker.REF_WIDTH to UidMasker.REF_HEIGHT)
        val px = (x720.toDouble() * size.first / UidMasker.REF_WIDTH).roundToInt()
            .coerceIn(0, (size.first - 1).coerceAtLeast(0))
        val py = (y720.toDouble() * size.second / UidMasker.REF_HEIGHT).roundToInt()
            .coerceIn(0, (size.second - 1).coerceAtLeast(0))
        return px to py
    }
}

