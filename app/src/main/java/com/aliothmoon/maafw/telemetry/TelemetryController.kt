package com.aliothmoon.maafw.telemetry

import android.content.Context
import com.aliothmoon.maafw.BuildConfig
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.log.SecretRedaction
import com.aliothmoon.maafw.privileged.PrivilegedServicePort
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunnerEvent
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.runner.RunnerPort
import com.aliothmoon.maafw.settings.AppSettingsGateway
import com.aliothmoon.maafw.settings.AppSettingsManager
import io.sentry.NoOpSpan
import io.sentry.SentryEvent
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.launch
import timber.log.Timber
import java.io.File

/**
 * 可选匿名崩溃与失败诊断遥测控制器（Sentry Android / 兼容自建 GlitchTip）。
 *
 * 安全不变量：
 * 1. `AndroidManifest.xml` 强制 `io.sentry.auto-init = false`；
 * 2. `settings.loaded == false`、`telemetryEnabled == false`（默认关闭）或无合法 HTTPS DSN 时，
 *    绝不调用 `SentryAndroid.init`、绝不读取设备标识、绝不发起任何网络请求；
 * 3. 用户关闭开关后立即取消排队中的诊断采集，执行 `Sentry.endSession()` + `Sentry.close()`；
 * 4. 强制零截图、零附件策略（`isAttachScreenshot = false`、`isAttachViewHierarchy = false`、
 *    `Hint` 清空附件），所有排障信息放入标准 `event`、`contexts`、`breadcrumbs` 与脱敏 `log` 字段；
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
    )

    private val lock = Any()
    private var active: ActiveTelemetry? = null

    /** 供同步 `beforeSend` / `beforeBreadcrumb` / `beforeSendLog` 回调读取的动态密钥快照 */
    @Volatile
    private var cachedSecrets: List<String> = emptyList()

    private val tracer = RunTracer(
        startTransaction = { name, op ->
            val current = synchronized(lock) { active }
            if (current != null && current.tracing && current.tracesSampleRate > 0.0) {
                runtime.startTransaction(name, op)
            } else {
                NoOpSpan.getInstance()
            }
        },
        onTaskFailure = ::captureFailure,
        onBreadcrumb = { crumb ->
            if (synchronized(lock) { active != null }) {
                runtime.addBreadcrumb(TelemetryScrubber.scrubBreadcrumb(crumb, cachedSecrets))
            }
        },
    )

    private val reporter = TaskFailureReporter(
        scope = scope,
        sources = logSources,
        secrets = ::loadAndCacheSecrets,
        send = ::sendFailure,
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
            ) { project, loaded, enabled, channel ->
                TelemetryPolicy.resolveActive(
                    project = project,
                    settingsLoaded = loaded,
                    enabled = enabled,
                    channel = channel,
                    buildProjectVersion = buildProjectVersion,
                )
            }.distinctUntilChanged().collect(::apply)
        }
        scope.launch {
            runnerEvents.collect { envelope ->
                synchronized(lock) {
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
            }
        }
    }

    /** 由 [TelemetryHook] 在任务投递前调用；遥测未开启时只登记轻量计划条目，绝不触发任何网络或系统调用 */
    fun begin(executionId: String, plan: RunPlan) {
        val enabled = synchronized(lock) {
            tracer.begin(executionId, plan)
            active != null
        }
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

    fun forget(executionId: String) = synchronized(lock) { tracer.forget(executionId) }

    internal fun currentActive(): ActiveTelemetry? = synchronized(lock) { active }

    private fun captureFailure(failure: TaskFailure) {
        val telemetry = active ?: return
        reporter.report(failure, telemetry.appName)
    }

    private fun sendFailure(report: FailureReport) {
        if (synchronized(lock) { active == null }) return
        val failure = report.failure
        val event = TelemetryScrubber.scrubEvent(
            failure.toSentryEvent(report.appName).apply { setDiagnosticSummary(report.logs) },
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
        val eventId = runtime.captureEvent(event)
        Timber.i("[telemetry] task failure event_id=%s run_id=%s task=%s", eventId, failure.runId, failure.task)
    }

    private fun sendAgentExit(event: SentryEvent) {
        if (synchronized(lock) { active == null }) return
        val scrubbed = TelemetryScrubber.scrubEvent(event, cachedSecrets)
        val eventId = runtime.captureEvent(scrubbed)
        Timber.i("[telemetry] agent exit event_id=%s %s", eventId, scrubbed.message?.formatted)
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
