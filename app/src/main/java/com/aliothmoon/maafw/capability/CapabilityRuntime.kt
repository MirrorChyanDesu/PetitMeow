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

/** 后端不支持某操作（如无障碍单指后端调用双指 pinch，或未确认前台调试控制） */
class UnsupportedBackendException(message: String) : UnsupportedOperationException(message)

/** 后台虚拟屏未就绪（绝不静默回落 Display #0） */
class VirtualDisplayUnavailableException(message: String) : IllegalStateException(message)

data class VirtualDisplayInfoSnapshot(
    val displayId: Int = DefaultDisplayConfig.DISPLAY_NONE,
    val width: Int = DefaultDisplayConfig.WIDTH,
    val height: Int = DefaultDisplayConfig.HEIGHT,
    val dpi: Int = DefaultDisplayConfig.DPI,
    val flagTier: Int = DefaultDisplayConfig.DISPLAY_NONE,
    val mode: Int = DisplayMode.BACKGROUND,
) {
    val active: Boolean get() = displayId > 0
}

data class DeviceRuntimeInfo(
    val device: String,
    val apiLevel: Int,
    val screenWidth: Int,
    val screenHeight: Int,
    val safeInsets: PetitAgentEnv.SafeInsets,
    val backend: RemoteBackend,
    val backendGranted: Boolean,
    val serviceConnected: Boolean,
    val batteryPct: Int,
    val batteryCharging: Boolean,
    val thermalLevel: String,
    val thermalTempC: Double,
    val thermalFpsScale: Double,
    val fgsActive: Boolean,
    val telemetryEnabled: Boolean,
    val runMode: RunMode,
    val appVersion: String,
    val foregroundDebugAllowed: Boolean,
)

data class LogLineRecord(
    val atMillis: Long,
    val kind: RunLogKind,
    val text: String,
)

data class ExecutionHistoryEntry(
    val executionId: String,
    val label: String,
    val tasks: List<String>,
    val startedAtMs: Long,
    val endedAtMs: Long? = null,
    val status: String = "running",
    val message: String? = null,
)

/** 记录通过 capability 层发起的任务/队列历史及异步队列协程 */
class CapabilityExecutionTracker {
    private val lock = Any()
    private val history = ArrayDeque<ExecutionHistoryEntry>(MAX_HISTORY)
    private val activeJob = AtomicReference<Job?>(null)

    @Volatile
    var activeStartedAtMs: Long? = null
        private set

    fun recordStarted(executionId: String, label: String, tasks: List<String>, nowMs: Long = System.currentTimeMillis()) {
        activeStartedAtMs = nowMs
        synchronized(lock) {
            if (history.size >= MAX_HISTORY) history.removeLast()
            history.addFirst(
                ExecutionHistoryEntry(
                    executionId = executionId,
                    label = label,
                    tasks = tasks,
                    startedAtMs = nowMs,
                    status = "running",
                ),
            )
        }
    }

    fun recordFinished(
        executionId: String,
        status: String,
        message: String? = null,
        nowMs: Long = System.currentTimeMillis(),
    ) {
        synchronized(lock) {
            val idx = history.indexOfFirst { it.executionId == executionId }
            if (idx >= 0) {
                val prev = history[idx]
                history[idx] = prev.copy(endedAtMs = nowMs, status = status, message = message)
            }
        }
        activeStartedAtMs = null
    }

    fun snapshotHistory(limit: Int = 15): List<ExecutionHistoryEntry> = synchronized(lock) {
        history.take(limit.coerceIn(0, MAX_HISTORY))
    }

    fun setQueueJob(job: Job?) {
        activeJob.getAndSet(job)?.cancel()
    }

    fun cancelQueueJob() {
        activeJob.getAndSet(null)?.cancel()
    }

    private companion object {
        const val MAX_HISTORY = 20
    }
}

/**
 * 抽象平台边界，隔离 Android Context / Binder / Bitmap 调用，保证 51 工具与 5 资源可在纯 JVM 单测（无 Robolectric）。
 */
interface CapabilityPlatform {
    val projectRepository: ProjectRepository
    val configurationStore: UserConfigurationStore
    val runnerPort: RunnerPort
    val runLauncher: RunLauncher?
    val sessionLogStore: RunSessionLogStore?
    val backupManager: ConfigBackupManager
    val anchorStore: AnchorOverrideStore
    val redeemCodeStore: RedeemCodeStore
    val pageLoopStore: PageLoopStore
    val sessionOverrideStore: SessionOverrideStore
    val probeBridge: AgentProbeBridge
    val ocrEngine: OfflineOcrEngine
    val executionTracker: CapabilityExecutionTracker
    val backgroundScope: CoroutineScope

    fun appFilesRoot(): File
    fun piRootOrNull(): File?
    fun cacheDir(): File
    fun nativeLibraryDir(): File
    fun appVersion(): String
    fun renderUiText(text: UiText): String
    fun recentRunLogLines(limit: Int): List<LogLineRecord>
    fun deviceInfo(): DeviceRuntimeInfo
    fun currentBackend(): RemoteBackend
    fun isForegroundAccessibilityControlAllowed(): Boolean
    fun isMaaFrameworkLoaded(): Boolean
    fun readBundledAssetText(assetPath: String): String?

    suspend fun virtualDisplayInfo(): VirtualDisplayInfoSnapshot
    suspend fun isPackageInstalled(packageName: String): Boolean
    suspend fun isAppOnVirtualDisplay(packageName: String): Boolean
    suspend fun visiblePackages(displayId: Int): List<String>
    suspend fun manageVirtualDisplay(
        action: String,
        preset: String?,
        packageName: String,
        forceStop: Boolean,
    ): Result<JsonObject>

    suspend fun tap(x: Int, y: Int, durationMs: Int, contact: Int): Result<Boolean>
    suspend fun swipe(
        x1: Int,
        y1: Int,
        x2: Int,
        y2: Int,
        durationMs: Int,
        steps: Int,
        contact: Int,
    ): Result<Boolean>

    suspend fun touchDown(x: Int, y: Int, contact: Int): Result<Boolean>
    suspend fun touchMove(x: Int, y: Int, contact: Int): Result<Boolean>
    suspend fun touchUp(x: Int, y: Int, contact: Int): Result<Boolean>
    suspend fun cancelTouches(): Result<Boolean>
    suspend fun holdAndCapture(
        x: Int,
        y: Int,
        moveToX: Int,
        moveToY: Int,
        holdMs: Int,
        framePath: String,
        releaseAfter: Boolean,
        contact: Int,
    ): Result<Boolean>

    suspend fun pinch(
        cx: Int,
        cy: Int,
        startRadius: Int,
        endRadius: Int,
        durationMs: Int,
        steps: Int,
    ): Result<Boolean>

    suspend fun inputText(text: String): Result<Boolean>

    suspend fun saveRawDisplayFrame(target: File, format: String, quality: Int): Result<Boolean>
    suspend fun postProcessFrame(
        rawFile: File,
        outFile: File,
        maskUid: Boolean,
        drawGrid: Boolean,
        gridStepPx: Int,
        format: String,
        quality: Int,
    ): Result<Pair<Int, Int>>

    suspend fun readInlineImage(file: File, format: String): Result<InlineImage>
    suspend fun sampleColorsBitmap(file: File, roi: List<Int>): Result<JsonObject>
    suspend fun computeBurstMetric(
        currentFile: File,
        previousFile: File?,
        trigger: String,
    ): Result<Pair<Boolean, Double>>

    suspend fun cropTemplateFile(
        sourceFile: File,
        roi: List<Int>,
        maskMode: String,
        outputFile: File,
    ): Result<Pair<Int, Int>>

    suspend fun meanFrameDiff(fileA: File, fileB: File, roi: List<Int>?): Result<Double>
}

/**
 * 生产/默认 [CapabilityContext] 实现。
 * 权限判定完全委托给 [permissionChecker]，避免 `capability/` 反向依赖 `mcp/` 或 `ai/`。
 */
class DefaultCapabilityContext(
    private val platform: CapabilityPlatform,
    private val permissionChecker: (PermissionTier) -> Boolean,
    private val maxStoredCaptures: Int = DEFAULT_MAX_CAPTURES,
) : CapabilityContext {

    private val random = SecureRandom()
    private val stampFmt = DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss_SSS", Locale.ROOT)

    override suspend fun captureScreen(
        tag: String,
        maskUid: Boolean,
        drawGrid: Boolean,
        format: String,
        quality: Int,
    ): Result<CapturedFrame> = withContext(Dispatchers.IO) {
        runCatching {
            val fmt = format.trim().lowercase(Locale.ROOT)
            require(fmt == "png" || fmt == "jpeg" || fmt == "jpg") {
                "Unsupported image format '$format'; expected png or jpeg"
            }
            val normalizedFmt = if (fmt == "jpg") "jpeg" else fmt
            val ext = if (normalizedFmt == "jpeg") "jpg" else "png"
            val clampedQuality = quality.coerceIn(1, 100)

            val capturesDir = File(platform.appFilesRoot(), MCP_CAPTURES_DIR_NAME).apply { mkdirs() }
            val safeTag = sanitizeTag(tag)
            val stamp = Instant.now().atZone(ZoneId.systemDefault()).format(stampFmt)
            val suffix = "%04x".format(Locale.ROOT, random.nextInt(0x10000))
            val outName = "${safeTag}_${stamp}_${suffix}.$ext"
            val outFile = ZipSafety.resolveSafeTarget(capturesDir, outName)

            val needsBitmapProcess = maskUid || drawGrid
            val rawFile = if (needsBitmapProcess) {
                ZipSafety.resolveSafeTarget(capturesDir, ".raw_${stamp}_${suffix}.png")
            } else {
                outFile
            }
            try {
                val saveFmt = if (needsBitmapProcess) "png" else normalizedFmt
                val saved = platform.saveRawDisplayFrame(rawFile, saveFmt, clampedQuality).getOrThrow()
                if (!saved || !rawFile.isFile) {
                    throw IOException("Failed to capture display frame (empty frame buffer or unavailable display)")
                }
                val (w, h) = if (needsBitmapProcess) {
                    platform.postProcessFrame(
                        rawFile = rawFile,
                        outFile = outFile,
                        maskUid = maskUid,
                        drawGrid = drawGrid,
                        gridStepPx = 80,
                        format = normalizedFmt,
                        quality = clampedQuality,
                    ).getOrThrow()
                } else {
                    val bytes = outFile.readBytes()
                    OfflineOcrEngine.readImageDimensions(bytes) ?: (UidMasker.REF_WIDTH to UidMasker.REF_HEIGHT)
                }
                pruneOldCaptures(capturesDir)
                CapturedFrame(
                    path = outFile.absolutePath,
                    width = w,
                    height = h,
                    format = normalizedFmt,
                    uidMasked = maskUid,
                    gridDrawn = drawGrid,
                    sizeBytes = outFile.length(),
                )
            } finally {
                if (rawFile != outFile) {
                    runCatching { rawFile.delete() }
                }
            }
        }
    }

    override suspend fun runProbe(request: JsonObject): Result<JsonObject> =
        platform.probeBridge.execute(request)

    override suspend fun runOcr(
        imagePath: String,
        roi: List<Int>,
        expected: List<String>,
    ): Result<JsonObject> =
        platform.ocrEngine.recognize(imagePath = imagePath, roi = roi, expected = expected)

    override fun isPermissionAllowed(tier: PermissionTier): Boolean = permissionChecker(tier)

    private fun pruneOldCaptures(dir: File) {
        val cap = maxStoredCaptures.coerceAtLeast(10)
        val files = dir.listFiles()
            ?.filter { it.isFile && !it.name.startsWith(".raw_") }
            ?.sortedBy { it.lastModified() }
            ?: return
        val excess = files.size - cap
        if (excess > 0) {
            files.take(excess).forEach { runCatching { it.delete() } }
        }
    }

    companion object {
        const val DEFAULT_MAX_CAPTURES = 200
    }
}

/** 供 Koin DI 一次性装配并暴露各公共存储与注册表的聚合容器 */
data class CapabilityBundle(
    val registry: CapabilityRegistry,
    val backupManager: ConfigBackupManager,
    val anchorStore: AnchorOverrideStore,
    val redeemCodeStore: RedeemCodeStore,
    val pageLoopStore: PageLoopStore,
    val sessionOverrideStore: SessionOverrideStore,
    val probeBridge: AgentProbeBridge,
    val ocrEngine: OfflineOcrEngine,
    val platform: CapabilityPlatform,
) {
    fun createContext(allowedTiersProvider: () -> Set<PermissionTier>): DefaultCapabilityContext =
        DefaultCapabilityContext(
            platform = platform,
            permissionChecker = { tier -> tier in allowedTiersProvider() },
        )

    fun createContext(allowedTiers: Set<PermissionTier>): DefaultCapabilityContext =
        DefaultCapabilityContext(
            platform = platform,
            permissionChecker = { tier -> tier in allowedTiers },
        )
}

/**
 * Koin DI 装配工厂（无硬编码 Context 单例泄漏，由 `@builder-wiring` 注册）。
 */
object CapabilityFactory {

    fun create(
        context: Context,
        projectRepository: ProjectRepository,
        configurationStore: UserConfigurationStore,
        runnerPort: RunnerPort,
        runLauncher: RunLauncher,
        runLogRecorder: RunLogRecorder,
        sessionLogStore: RunSessionLogStore,
        servicePort: PrivilegedServicePort,
        remoteAccessPort: RemoteAccessPort,
        appSettings: AppSettingsManager,
        piInstaller: PiInstaller,
        textRenderer: LocalizedTextRenderer,
        appScope: CoroutineScope,
        foregroundDebugAllowedProvider: () -> Boolean = { false },
    ): CapabilityBundle {
        val appContext = context.applicationContext
        val rootDirProvider: () -> File = { appContext.getExternalFilesDir(null) ?: AppPaths.ROOT }
        val piRootProvider: () -> File = {
            runCatching { piInstaller.installedDir() }.getOrElse { File(rootDirProvider(), AppFiles.PI_DIR) }
        }
        val capDataDir = File(appContext.filesDir, "capability")
        val backupManager = ConfigBackupManager(File(capDataDir, AI_BACKUPS_DIR_NAME), maxBackups = 20)
        val anchorStore = AnchorOverrideStore(piRootProvider)
        val redeemCodeStore = RedeemCodeStore(File(capDataDir, "custom_redeem_codes.json"), piRootProvider)
        val pageLoopStore = PageLoopStore(File(capDataDir, "page_loops.json"))
        val sessionOverrideStore = SessionOverrideStore()
        val probeBridge = AgentProbeBridge(
            nativeLibraryDirProvider = { File(appContext.applicationInfo.nativeLibraryDir) },
            piRootProvider = piRootProvider,
            cacheDirProvider = { appContext.cacheDir },
            envProvider = {
                PetitAgentEnv.build(
                    backend = appSettings.startupBackend.value,
                    runMode = appSettings.runMode.value,
                    piRoot = piRootProvider(),
                    foregroundSafeInsets = PetitAgentEnv.readForegroundSafeInsets(appContext),
                )
            },
        )
        val ocrEngine = OfflineOcrEngine(
            piRootProvider = piRootProvider,
            cacheDirProvider = { appContext.cacheDir },
        )
        val platform = AndroidCapabilityPlatform(
            context = appContext,
            projectRepository = projectRepository,
            configurationStore = configurationStore,
            runnerPort = runnerPort,
            runLauncher = runLauncher,
            runLogRecorder = runLogRecorder,
            sessionLogStore = sessionLogStore,
            servicePort = servicePort,
            remoteAccessPort = remoteAccessPort,
            appSettings = appSettings,
            piInstaller = piInstaller,
            textRenderer = textRenderer,
            backgroundScope = appScope,
            backupManager = backupManager,
            anchorStore = anchorStore,
            redeemCodeStore = redeemCodeStore,
            pageLoopStore = pageLoopStore,
            sessionOverrideStore = sessionOverrideStore,
            probeBridge = probeBridge,
            ocrEngine = ocrEngine,
            foregroundDebugAllowedProvider = foregroundDebugAllowedProvider,
        )
        val registry = createRegistry(platform)
        return CapabilityBundle(
            registry = registry,
            backupManager = backupManager,
            anchorStore = anchorStore,
            redeemCodeStore = redeemCodeStore,
            pageLoopStore = pageLoopStore,
            sessionOverrideStore = sessionOverrideStore,
            probeBridge = probeBridge,
            ocrEngine = ocrEngine,
            platform = platform,
        )
    }

    /** 组装完整 51 个工具 + 5 个只读 Resource（生产与纯 JVM 单测共用） */
    fun createRegistry(platform: CapabilityPlatform): CapabilityRegistry {
        val tools = buildList(51) {
            addAll(buildReadOnlyTools(platform))
            addAll(buildConfigWriteTools(platform))
            addAll(buildVirtualDisplayTools(platform))
            addAll(buildVisionProbeTools(platform))
            addAll(buildIslandMapTools(platform))
        }
        val resources = buildCapabilityResources(platform)
        return CapabilityRegistry(tools = tools, resources = resources)
    }
}
