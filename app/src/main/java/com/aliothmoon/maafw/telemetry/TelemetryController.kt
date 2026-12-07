package com.aliothmoon.maafw.telemetry

import android.content.Context
import com.aliothmoon.maafw.BuildConfig
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.log.SecretRedaction
import com.aliothmoon.maafw.maa.MaaMsg
import com.aliothmoon.maafw.privileged.PrivilegedServicePort
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.LiveRunMetricsAccumulator
import com.aliothmoon.maafw.runner.LiveRunMetricsBus
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunnerEvent
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.runner.RunnerPort
import com.aliothmoon.maafw.runner.ThermalStateReader
import com.aliothmoon.maafw.runner.isPetitMetricLine
import com.aliothmoon.maafw.runner.parseStructuredAgentLine
import com.aliothmoon.maafw.settings.AppSettingsGateway
import com.aliothmoon.maafw.settings.AppSettingsManager
import com.aliothmoon.maafw.util.parseJsonObject
import com.aliothmoon.maafw.util.string
import io.sentry.NoOpSpan
import io.sentry.SentryEvent
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.launch
import kotlinx.serialization.json.JsonObject
import timber.log.Timber
import java.io.File

/**
 * 可选匿名崩溃与失败诊断遥测控制器（Sentry Android / 兼容自建 GlitchTip），
 * 同时维护纯本地的 `<filesDir>/debug/runs/<run_id>/report.json` 离线结构化运行诊断快照。
 *
 * 安全不变量：
 * 1. `AndroidManifest.xml` 强制 `io.sentry.auto-init = false`；
 * 2. `settings.loaded == false`、`telemetryEnabled == false`（默认关闭）或无合法 HTTPS DSN 时，
 *    绝不调用 `SentryAndroid.init`、绝不读取设备标识、绝不发起任何网络请求；
 * 3. 用户关闭开关后立即取消排队中的诊断采集，执行 `Sentry.endSession()` + `Sentry.close()`；
 * 4. 二级截图附带开关 `telemetryAttachScreenshots` 严格默认关闭（`false` -> 零截图、零附件）；
 *    仅在用户同时显式同意主开关与二级开关后，才允许随失败事件附带最多 1 张经 `UidMasker` 涂黑右下角 UID
 *    的 JPEG 截图（`<= 250 KiB`，`masked_error_snapshot.jpg`）；SDK 自动截屏与视图树永远禁用；
 * 5. `beforeSend` / `beforeBreadcrumb` / `beforeSendLog` 全出口走 [TelemetryScrubber] 本地脱敏。
 */
class TelemetryController internal constructor(
    private val projectState: StateFlow<ProjectState>,
    private val settings: AppSettingsGateway,
    private val runnerEvents: Flow<RunnerEventEnvelope>,
    private val scope: CoroutineScope,
    private val secrets: suspend () -> Collection<String>,
    private val runtime: TelemetryRuntime,
    private val logSources: () -> List<LogEvidenceSource>,
    private val crashDir: () -> File,
    private val collectRunTags: suspend () -> Map<String, String>,
    private val buildProjectVersion: String = BuildConfig.MAFW_PROJECT_VERSION,
    private val clientAppVersion: String = BuildConfig.MAFW_APP_VERSION,
    private val clientBuildType: String = BuildConfig.BUILD_TYPE,
    private val attachScreenshotsFlow: StateFlow<Boolean> = MutableStateFlow(false),
    private val metricsAccumulator: LiveRunMetricsAccumulator = LiveRunMetricsAccumulator(),
    private val diagnosticsStoreProvider: () -> RunDiagnosticsStore? = { null },
    private val maskedScreenshotProvider: suspend (TaskFailure) -> ByteArray? = { null },
    private val thermalFileProvider: () -> File? = { null },
    private val clock: () -> Long = System::currentTimeMillis,
    private val ioDispatcher: CoroutineDispatcher = MaaDispatchers.IO,
) {
    /** 保持与 Koin `RunnerModule` 既有接线一致的公开构造函数 */
    constructor(
        context: Context,
        projectRepository: ProjectRepository,
        settings: AppSettingsManager,
        runnerPort: RunnerPort,
        servicePort: PrivilegedServicePort,
        scope: CoroutineScope,
        secrets: suspend () -> Collection<String>,
    ) : this(
        projectState = projectRepository.state,
        settings = settings,
        runnerEvents = runnerPort.events,
        scope = scope,
        secrets = secrets,
        runtime = SentryTelemetryRuntime(context.applicationContext),
        logSources = {
            LogEvidenceSource.of(
                logDir = AppPaths.LOG_DIR,
                piRoot = File(AppPaths.ROOT, AppFiles.PI_DIR),
                piLogInclude = BuildConfig.MAFW_PI_LOG_INCLUDE.toList(),
            )
        },
        crashDir = { File(AppPaths.LOG_DIR, AppFiles.CRASH_DIR) },
        collectRunTags = buildRunTagsCollector(context.applicationContext, settings, servicePort),
        attachScreenshotsFlow = TelemetryScreenshotPrefs.flow(context.applicationContext),
        metricsAccumulator = LiveRunMetricsBus.default,
        diagnosticsStoreProvider = { RunDiagnosticsStore.defaultOrNull() },
        maskedScreenshotProvider = { failure ->
            RunDiagnosticsStore.defaultOrNull()?.prepareLatestMaskedAttachment(
                logDir = AppPaths.LOG_DIR,
                piRoot = File(AppPaths.ROOT, AppFiles.PI_DIR),
                runId = failure.runId,
                minTimestampMs = failure.startedAtMs,
            )
        },
        thermalFileProvider = {
            try {
                PetitAgentEnv.thermalStateFile(File(AppPaths.ROOT, AppFiles.PI_DIR))
            } catch (_: Throwable) {
                null
            }
        },
    )

    private val lock = Any()
    private var active: ActiveTelemetry? = null

    /** 供同步 `beforeSend` / `beforeBreadcrumb` / `beforeSendLog` 回调读取的动态密钥快照 */
    @Volatile
    private var cachedSecrets: List<String> = emptyList()

    private class LocalTaskState(
        val index: Int,
        val taskId: String,
        val label: String,
        val group: String,
        val startedAtMs: Long,
    ) {
        var stepCount: Int = 0
        var failureNode: String? = null
        var failureStage: String? = null
        var errorCode: String? = null
        var errorMessage: String? = null
    }

    private class LocalRunState(
        val runId: String,
        val startedAtMs: Long,
        val backend: String,
        val displayMode: String,
        val resolution: String,
        val safeInsets: String,
    ) {
        var activeTask: LocalTaskState? = null
        val completedTasks = mutableListOf<RunTaskDiagnostic>()
        val recentLogs = ArrayDeque<String>()
        val stderrTail = ArrayDeque<String>()
    }

    private val pendingPlans = mutableMapOf<String, RunPlan>()
    private var localRun: LocalRunState? = null

    private val tracer = RunTracer(
        startTransaction = { name, op ->
            val current = synchronized(lock) { active }
            if (current != null && current.tracing && current.tracesSampleRate > 0.0) {
                runtime.startTransaction(name, op)
            } else {
                NoOpSpan.getInstance()
            }
        },
        clock = clock,
        onTaskFailure = ::captureFailure,
        onBreadcrumb = { crumb ->
            if (synchronized(lock) { active != null }) {
                runtime.addBreadcrumb(TelemetryScrubber.scrubBreadcrumb(crumb, cachedSecrets))
            }
        },
        resolveTaskGroup = ::resolveTaskGroup,
        metricsProvider = ::buildCurrentRunTelemetryMetrics,
    )

    private val reporter = TaskFailureReporter(
        scope = scope,
        sources = logSources,
        secrets = ::loadAndCacheSecrets,
        send = ::sendFailure,
        screenshotProvider = { failure ->
            val allowed = synchronized(lock) { active?.attachMaskedScreenshot == true }
            if (!allowed) null else maskedScreenshotProvider(failure)
        },
    )

    private val agentExits = AgentExitReporter(
        scope = scope,
        crashDir = crashDir,
        secrets = ::loadAndCacheSecrets,
        send = ::sendAgentExit,
    )

    fun setup() {
        scope.launch {
            combine(
                projectState,
                settings.loaded,
                settings.telemetryEnabled,
                settings.updateChannel,
                attachScreenshotsFlow,
            ) { project, loaded, enabled, channel, attachScreenshots ->
                TelemetryPolicy.resolveActive(
                    project = project,
                    settingsLoaded = loaded,
                    enabled = enabled,
                    channel = channel,
                    buildProjectVersion = buildProjectVersion,
                    attachScreenshots = attachScreenshots,
                )
            }.distinctUntilChanged().collect(::apply)
        }
        scope.launch {
            runnerEvents.collect { envelope ->
                var reportToPersist: RunDiagnosticReport? = null
                var shouldRefreshThermal = false
                synchronized(lock) {
                    val outcome = recordLocalDiagnostics(envelope)
                    reportToPersist = outcome.first
                    shouldRefreshThermal = outcome.second

                    val telemetry = active ?: return@synchronized
                    when (val event = envelope.event) {
                        is RunnerEvent.Progress -> reporter.onTaskStarted()
                        is RunnerEvent.AgentOutput -> agentExits.onOutput(event)
                        is RunnerEvent.AgentExited ->
                            agentExits.report(event, envelope.executionId, envelope.taskLabel, telemetry.appName)
                        else -> Unit
                    }
                    tracer.onEvent(envelope.executionId, envelope.event)
                }
                if (shouldRefreshThermal) {
                    refreshThermalAsync()
                }
                reportToPersist?.let { report ->
                    persistLocalReportAsync(report)
                }
            }
        }
    }

    /** 由 [TelemetryHook] 在任务投递前调用；遥测未开启时只登记轻量计划条目，绝不触发任何网络或系统调用 */
    fun begin(executionId: String, plan: RunPlan) {
        val enabled = synchronized(lock) {
            pendingPlans[executionId] = plan
            localRun = createLocalRunState(executionId, plan)
            metricsAccumulator.beginRun(executionId, clock())
            tracer.begin(executionId, plan)
            active != null
        }
        refreshThermalAsync()
        if (enabled) {
            scope.launch(MaaDispatchers.IO) {
                loadAndCacheSecrets()
                if (synchronized(lock) { active == null }) return@launch
                runCatching { collectRunTags() }
                    .getOrNull()
                    ?.forEach { (key, value) -> runtime.setTag(key, value) }
            }
        }
    }

    fun forget(executionId: String) = synchronized(lock) {
        pendingPlans.remove(executionId)
        if (localRun?.runId == executionId) localRun = null
        tracer.forget(executionId)
    }

    internal fun currentActive(): ActiveTelemetry? = synchronized(lock) { active }

    private fun resolveTaskGroup(taskName: String): String {
        val ready = projectState.value as? ProjectState.Ready ?: return ""
        return ready.definition.tasks
            .firstOrNull { it.name == taskName }
            ?.groups
            ?.firstOrNull()
            .orEmpty()
    }

    private fun buildCurrentRunTelemetryMetrics(): RunTelemetryMetrics {
        val snap = metricsAccumulator.snapshot()
        val run = localRun
        val activeTask = run?.activeTask
        return RunTelemetryMetrics(
            fpsAvg = snap.fps.avg,
            fpsP50 = snap.fps.p50,
            fpsP95 = snap.fps.p95,
            fpsSamples = snap.fps.sampleCount,
            thermalPeakC = snap.thermalPeakC ?: snap.thermalTempC,
            thermalLevel = snap.thermalLevel.wire,
            backend = run?.backend.orEmpty(),
            displayMode = run?.displayMode ?: settings.runMode.value.name.lowercase(),
            resolution = run?.resolution ?: settings.resolutionPreset.value.id,
            safeInsets = run?.safeInsets ?: "0,0,0,0",
            taskGroup = activeTask?.group.orEmpty(),
            stepCount = maxOf(snap.stepCount, activeTask?.stepCount ?: 0),
            errorCode = activeTask?.errorCode ?: snap.errorCode,
            phase = snap.phase,
            counters = snap.counters,
            matchScores = snap.matchScores,
        )
    }

    private fun createLocalRunState(executionId: String, plan: RunPlan?): LocalRunState {
        val env = plan?.piEnv.orEmpty()
        return LocalRunState(
            runId = executionId,
            startedAtMs = clock(),
            backend = env[PetitAgentEnv.KEY_BACKEND_MODE].orEmpty(),
            displayMode = env[PetitAgentEnv.KEY_DISPLAY_MODE] ?: settings.runMode.value.name.lowercase(),
            resolution = settings.resolutionPreset.value.id,
            safeInsets = env[PetitAgentEnv.KEY_SAFE_INSETS] ?: "0,0,0,0",
        )
    }

    private fun ensureLocalRun(executionId: String): LocalRunState {
        val existing = localRun
        if (existing != null && existing.runId == executionId) return existing
        val plan = pendingPlans.remove(executionId)
        return createLocalRunState(executionId, plan).also { localRun = it }
    }

    private fun recordLocalDiagnostics(envelope: RunnerEventEnvelope): Pair<RunDiagnosticReport?, Boolean> {
        val event = envelope.event
        var refreshThermal = false
        when (event) {
            is RunnerEvent.Progress -> {
                val run = ensureLocalRun(envelope.executionId)
                run.activeTask?.let { prev ->
                    run.completedTasks += finalizeLocalTask(prev, RunTaskDiagnostic.STATUS_CANCELLED)
                }
                val label = envelope.taskLabel?.takeIf(String::isNotBlank) ?: event.taskName
                run.activeTask = LocalTaskState(
                    index = event.completed,
                    taskId = event.taskName,
                    label = label,
                    group = resolveTaskGroup(event.taskName),
                    startedAtMs = clock(),
                )
                metricsAccumulator.onTaskStarted(event.taskName, label)
                appendLogLine(run.recentLogs, "START ${event.taskName} (${event.completed + 1}/${event.total})", MAX_RECENT_LOGS)
                refreshThermal = true
            }

            is RunnerEvent.AgentOutput -> {
                val run = ensureLocalRun(envelope.executionId)
                event.line.lineSequence().forEach { line ->
                    if (!event.fromStderr) {
                        if (isPetitMetricLine(line)) {
                            metricsAccumulator.onAgentStdoutLine(line)
                            val snap = metricsAccumulator.snapshot()
                            snap.errorCode?.let { code -> run.activeTask?.errorCode = code }
                        } else {
                            parseStructuredAgentLine(line)?.let { parsed ->
                                appendLogLine(run.recentLogs, "[${parsed.kind.name}] ${parsed.text}", MAX_RECENT_LOGS)
                                if (parsed.kind == RunLogKind.Error) {
                                    run.activeTask?.errorMessage = parsed.text
                                }
                            }
                        }
                    } else if (line.isNotBlank()) {
                        appendLogLine(run.stderrTail, line, MAX_STDERR_LINES)
                    }
                }
            }

            is RunnerEvent.Callback -> {
                val run = localRun?.takeIf { it.runId == envelope.executionId }
                if (run != null) {
                    handleCallbackForLocalRun(run, event.message, event.details)
                }
            }

            is RunnerEvent.Focus -> {
                val run = localRun?.takeIf { it.runId == envelope.executionId }
                if (run != null) {
                    handleCallbackForLocalRun(run, event.focus.message, event.details)
                }
            }

            is RunnerEvent.TaskFinished -> {
                val run = localRun?.takeIf { it.runId == envelope.executionId }
                val activeTask = run?.activeTask?.takeIf { it.index == event.index }
                if (run != null && activeTask != null) {
                    val status = when {
                        event.success -> RunTaskDiagnostic.STATUS_OK
                        event.cancelled -> RunTaskDiagnostic.STATUS_CANCELLED
                        else -> RunTaskDiagnostic.STATUS_FAILED
                    }
                    run.completedTasks += finalizeLocalTask(activeTask, status)
                    run.activeTask = null
                    appendLogLine(run.recentLogs, "END ${activeTask.taskId}: $status", MAX_RECENT_LOGS)
                    refreshThermal = true
                }
            }

            is RunnerEvent.AgentExited -> {
                val run = ensureLocalRun(envelope.executionId)
                val cause = event.signal?.let { "signal=$it" } ?: "code=${event.exitCode}"
                appendLogLine(run.recentLogs, "AGENT_EXITED ${event.label} ($cause)", MAX_RECENT_LOGS)
                run.activeTask?.let { task ->
                    task.errorCode = task.errorCode ?: "AGENT_EXIT"
                    task.errorMessage = "Agent exited: ${event.label} ($cause)"
                }
            }

            is RunnerEvent.ExecutionFinished -> {
                pendingPlans.remove(envelope.executionId)
                val run = localRun?.takeIf { it.runId == envelope.executionId } ?: return null to false
                run.activeTask?.let { dangling ->
                    val status = if (event.result is ExecutionResult.Cancelled) {
                        RunTaskDiagnostic.STATUS_CANCELLED
                    } else {
                        RunTaskDiagnostic.STATUS_FAILED
                    }
                    run.completedTasks += finalizeLocalTask(dangling, status)
                    run.activeTask = null
                }
                val report = snapshotLocalReport(run, event.result)
                localRun = null
                return report to false
            }

            is RunnerEvent.Log -> {
                localRun?.takeIf { it.runId == envelope.executionId }?.let { run ->
                    appendLogLine(run.recentLogs, event.message, MAX_RECENT_LOGS)
                }
            }

            else -> Unit
        }
        return null to refreshThermal
    }

    private fun handleCallbackForLocalRun(run: LocalRunState, message: String, details: String) {
        val task = run.activeTask ?: return
        if (message == MaaMsg.NODE_PIPELINE_NODE_STARTING) {
            task.stepCount++
            metricsAccumulator.onStepIncrement()
        } else if (message == MaaMsg.NODE_PIPELINE_NODE_FAILED) {
            val detail = parseJsonObject(details) ?: return
            val searchNode = detail.string("name")
            val hitNode = (detail["node_details"] as? JsonObject)?.string("name")
            val node = hitNode ?: searchNode ?: return
            val stage = if (hitNode != null) "action" else "recognition"
            if (task.failureNode == null) {
                task.failureNode = node
                task.failureStage = stage
            }
            if (task.errorMessage == null) {
                task.errorMessage = "Node failed: $node ($stage)"
            }
            if (task.errorCode == null) {
                task.errorCode = if (stage == "action") "NODE_ACTION_FAILED" else "NODE_RECO_TIMEOUT"
            }
            appendLogLine(run.recentLogs, "NODE_FAILED $node ($stage)", MAX_RECENT_LOGS)
        }
    }

    private fun finalizeLocalTask(task: LocalTaskState, status: String): RunTaskDiagnostic {
        val snap = metricsAccumulator.snapshot()
        return RunTaskDiagnostic(
            taskId = task.taskId,
            label = task.label,
            group = task.group,
            status = status,
            durationMs = (clock() - task.startedAtMs).coerceAtLeast(0L),
            stepCount = maxOf(task.stepCount, snap.stepCount),
            counters = snap.counters,
            matchScores = snap.matchScores,
            errorCode = task.errorCode ?: if (status == RunTaskDiagnostic.STATUS_FAILED) snap.errorCode else null,
            errorMessage = task.errorMessage,
            failureNode = task.failureNode,
            failureStage = task.failureStage,
        )
    }

    private fun snapshotLocalReport(run: LocalRunState, result: ExecutionResult): RunDiagnosticReport {
        val snap = metricsAccumulator.snapshot()
        val outcome = when (result) {
            is ExecutionResult.Completed -> RunDiagnosticReport.OUTCOME_OK
            is ExecutionResult.Cancelled -> RunDiagnosticReport.OUTCOME_CANCELLED
            is ExecutionResult.CompletedWithFailures,
            is ExecutionResult.Failed,
            -> RunDiagnosticReport.OUTCOME_FAILED
        }
        return RunDiagnosticReport(
            runId = run.runId,
            startedAtMs = run.startedAtMs,
            durationMs = (clock() - run.startedAtMs).coerceAtLeast(0L),
            outcome = outcome,
            backend = run.backend,
            displayMode = run.displayMode,
            resolution = run.resolution,
            safeInsets = run.safeInsets,
            fpsAvg = snap.fps.avg,
            fpsP50 = snap.fps.p50,
            fpsP95 = snap.fps.p95,
            thermalPeakC = snap.thermalPeakC ?: snap.thermalTempC,
            thermalLevel = snap.thermalLevel.wire,
            tasks = run.completedTasks.toList(),
            recentLogs = run.recentLogs.toList(),
            stderrTail = run.stderrTail.toList(),
        )
    }

    private fun refreshThermalAsync() {
        val file = thermalFileProvider() ?: return
        scope.launch(ioDispatcher) {
            ThermalStateReader.readSnapshot(file)?.let(metricsAccumulator::updateThermal)
        }
    }

    private fun persistLocalReportAsync(report: RunDiagnosticReport) {
        val store = diagnosticsStoreProvider() ?: return
        scope.launch(ioDispatcher) {
            val dynamicSecrets = runCatching { SecretRedaction.redactable(secrets()) }.getOrDefault(emptyList())
            runCatching { store.saveReport(report, dynamicSecrets) }
                .onFailure { Timber.w(it, "Failed to persist local run diagnostics for %s", report.runId) }
        }
    }

    private fun captureFailure(failure: TaskFailure) {
        val telemetry = active ?: return
        reporter.report(failure, telemetry.appName)
    }

    private fun sendFailure(report: FailureReport) {
        val current = synchronized(lock) { active } ?: return
        val failure = report.failure
        val jpeg = if (current.attachMaskedScreenshot) report.maskedScreenshotJpeg else null
        val attached = jpeg != null && jpeg.isNotEmpty() && jpeg.size <= RunDiagnosticsStore.MAX_SCREENSHOT_BYTES
        val event = TelemetryScrubber.scrubEvent(
            failure.toSentryEvent(report.appName).apply {
                setDiagnosticSummary(report.logs, maskedScreenshotAttached = attached)
            },
            cachedSecrets,
        )
        report.logs?.let { logs ->
            val logContext = event.diagnosticLogContext(failure)
            logs.entries.asSequence()
                .flatMap { it.toRecords(logContext) }
                .forEach { record ->
                    runtime.captureLog(
                        level = record.level,
                        attributes = record.attributes,
                        body = TelemetryScrubber.scrubText(record.body, cachedSecrets),
                    )
                }
        }
        val eventId = if (attached) {
            runtime.captureEventWithMaskedSnapshot(event, jpeg)
        } else {
            runtime.captureEvent(event)
        }
        Timber.i(
            "[telemetry] task failure event_id=%s run_id=%s task=%s masked_shot=%s",
            eventId,
            failure.runId,
            failure.task,
            attached,
        )
    }

    private fun sendAgentExit(event: SentryEvent) {
        val current = synchronized(lock) { active } ?: return
        val metrics = synchronized(lock) { buildCurrentRunTelemetryMetrics() }
        event.setRunMetricsContext(metrics)
        val scrubbed = TelemetryScrubber.scrubEvent(event, cachedSecrets)
        if (!current.attachMaskedScreenshot) {
            val eventId = runtime.captureEvent(scrubbed)
            Timber.i("[telemetry] agent exit event_id=%s %s", eventId, scrubbed.message?.formatted)
            return
        }
        val runId = scrubbed.getTag("run.id").orEmpty()
        val startedAt = synchronized(lock) { localRun?.startedAtMs ?: 0L }
        val syntheticFailure = TaskFailure(
            runId = runId,
            task = "agent_exit",
            taskId = null,
            startedAtMs = startedAt,
            durationMs = 0L,
            failedNodes = 0,
            root = null,
            terminal = null,
            options = emptyMap(),
            tags = emptyMap(),
            span = NoOpSpan.getInstance(),
        )
        scope.launch(MaaDispatchers.IO) {
            val jpeg = runCatching { maskedScreenshotProvider(syntheticFailure) }.getOrNull()
                ?.takeIf { it.isNotEmpty() && it.size <= RunDiagnosticsStore.MAX_SCREENSHOT_BYTES }
            val stillActive = synchronized(lock) { active } ?: return@launch
            val attached = stillActive.attachMaskedScreenshot && jpeg != null
            scrubbed.setExtra(
                "attachment.status",
                if (attached) ATTACHMENT_STATUS_MASKED_SNAPSHOT else ATTACHMENT_STATUS_DISABLED,
            )
            val eventId = if (attached) {
                runtime.captureEventWithMaskedSnapshot(scrubbed, jpeg)
            } else {
                runtime.captureEvent(scrubbed)
            }
            Timber.i("[telemetry] agent exit event_id=%s masked_shot=%s", eventId, attached)
        }
    }

    private fun apply(telemetry: ActiveTelemetry?) {
        val previous = synchronized(lock) {
            tracer.reset()
            reporter.cancelAll()
            agentExits.cancelAll()
            active.also { active = null }
        }
        if (previous != null) {
            runCatching { runtime.endSessionAndClose() }
                .onFailure { Timber.w(it, "Failed to close telemetry runtime") }
            cachedSecrets = emptyList()
        }
        if (telemetry == null) return

        val release = "$CLIENT_NAME@$clientAppVersion+${telemetry.appName}@${telemetry.appVersion}"
        runCatching {
            runtime.init(
                telemetry = telemetry,
                release = release,
                appVersion = clientAppVersion,
                buildType = clientBuildType,
                secretsProvider = { cachedSecrets },
            )
        }
            .onFailure { Timber.w(it, "Failed to init telemetry") }
            .onSuccess {
                synchronized(lock) { active = telemetry }
                scope.launch(MaaDispatchers.IO) { loadAndCacheSecrets() }
            }
    }

    private suspend fun loadAndCacheSecrets(): List<String> {
        val list = runCatching { SecretRedaction.redactable(secrets()) }.getOrDefault(emptyList())
        cachedSecrets = list
        return list
    }

    private companion object {
        const val CLIENT_NAME = "PetitMeow"
        const val MAX_RECENT_LOGS = 80
        const val MAX_STDERR_LINES = 60

        fun appendLogLine(buffer: ArrayDeque<String>, line: String, limit: Int) {
            val clean = line.trim()
            if (clean.isEmpty()) return
            buffer.addLast(clean.take(500))
            while (buffer.size > limit) buffer.removeFirst()
        }

        fun buildRunTagsCollector(
            appContext: Context,
            settings: AppSettingsGateway,
            servicePort: PrivilegedServicePort,
        ): suspend () -> Map<String, String> = {
            val target = runCatching { servicePort.serviceOrNull()?.watchdogTargetPackage() }
                .getOrNull()
                ?.takeIf(String::isNotBlank)
            TelemetryRunTags.collect(
                context = appContext,
                runMode = settings.runMode.value,
                preset = settings.resolutionPreset.value,
                targetPackage = target,
            )
        }
    }
}
