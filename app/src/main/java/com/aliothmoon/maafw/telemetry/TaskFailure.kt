package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.MaaDispatchers
import io.sentry.Breadcrumb
import io.sentry.ISpan
import io.sentry.SentryEvent
import io.sentry.SentryLevel
import io.sentry.protocol.Message
import io.sentry.protocol.SentryId
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Deferred
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.async
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch

/** 单个直接观测到的失败节点 */
internal data class FailureSignal(
    val node: String,
    /** `action`：命中节点后动作失败；`recognition`：在 reco_timeout 内未命中 `next` */
    val stage: String,
    val sourceTaskId: Long,
    val nodeId: Long?,
    val durationMs: Long?,
)

/** 外层任务终态失败摘要，转为标准 Error Event（同时兼容 Sentry 与 GlitchTip） */
internal data class TaskFailure(
    val runId: String,
    val task: String,
    val taskId: Long?,
    val startedAtMs: Long,
    val durationMs: Long,
    val failedNodes: Int,
    val root: FailureSignal?,
    val terminal: FailureSignal?,
    val options: Map<String, String>,
    val tags: Map<String, String>,
    val span: ISpan,
)

/** 一条任务失败报告：仅包含脱敏事件与纯文本日志尾巴，绝无截图附件 */
internal class FailureReport(
    val failure: TaskFailure,
    val appName: String,
    val logs: DiagnosticLogs?,
)

internal fun TaskFailure.toSentryEvent(appName: String): SentryEvent {
    val node = root?.node ?: UNOBSERVED_NODE
    val stage = root?.stage ?: UNOBSERVED_STAGE

    return SentryEvent().also { event ->
        event.level = SentryLevel.ERROR
        event.logger = FAILURE_LOGGER
        event.transaction = FAILURE_TRANSACTION
        event.message = Message().apply { formatted = "Maa task failed: $task at $node ($stage)" }
        event.fingerprints = listOf(FAILURE_FINGERPRINT, appName, task, node, stage)

        (tags + mapOf(
            "task.name" to task,
            "failure.node" to node,
            "failure.stage" to stage,
            "result" to "failure",
        )).forEach { (key, value) ->
            event.setTag(key, value.take(MAX_TAG_VALUE_LENGTH))
        }

        val taskContext = buildMap<String, Any> {
            put("run_id", runId)
            put("task", task)
            taskId?.let { put("task_id", it) }
            put("failed_nodes", failedNodes)
            put("duration_ms", durationMs)
            put("started_at_ms", startedAtMs)
            root?.let { put("root_failure", it.toContextMap()) }
            terminal?.let { put("terminal_failure", it.toContextMap()) }
            if (options.isNotEmpty()) put("options", options)
        }
        event.contexts["task_failure"] = taskContext

        event.setExtra("run.id", runId)
        taskId?.let { event.setExtra("task.id", it) }
        event.setExtra("failure.count", failedNodes)
        event.setExtra("task.duration_ms", durationMs)
        event.setExtra("task.started_at_ms", startedAtMs)
        root?.let { event.setSignal("failure", it) }
        terminal?.let { event.setSignal("terminal_failure", it) }
        options.forEach { (key, value) -> event.setExtra("option.$key", value) }

        span.spanContext.takeIf { it.traceId != SentryId.EMPTY_ID }?.let(event.contexts::setTrace)
    }
}

/**
 * 将脱敏后的纯文本日志摘要写入标准 `contexts.diagnostic_log`、`extras["log"]` 与 `breadcrumbs`，
 * 确保 Sentry 与自建 GlitchTip 无需任何 attachment 即可完整排障。
 */
internal fun SentryEvent.setDiagnosticSummary(logs: DiagnosticLogs?) {
    setExtra("attachment.status", ATTACHMENT_STATUS_DISABLED)
    if (logs == null) {
        setExtra("logs.status", "not_available")
        return
    }
    val status = if (logs.entries.isEmpty()) "no_evidence" else "captured"
    setExtra("logs.status", status)
    setExtra("logs.count", logs.entries.size)
    setExtra("logs.selected_raw_bytes", logs.selectedRawBytes)
    setExtra("logs.truncated", logs.truncated)
    if (logs.warnings.isNotEmpty()) {
        setExtra("logs.warnings", logs.warnings.joinToString(","))
    }

    val inlineTail = logs.inlineTailSummary()
    if (inlineTail.isNotEmpty()) {
        setExtra("log", inlineTail)
    }
    contexts["diagnostic_log"] = buildMap<String, Any> {
        put("status", status)
        put("count", logs.entries.size)
        put("selected_raw_bytes", logs.selectedRawBytes)
        put("truncated", logs.truncated)
        put("sources", logs.entries.map { it.source })
        if (logs.warnings.isNotEmpty()) put("warnings", logs.warnings)
        if (inlineTail.isNotEmpty()) put("tail", inlineTail)
    }

    logs.tailBreadcrumbLines().forEach { line ->
        addBreadcrumb(
            Breadcrumb().apply {
                category = "diagnostic.log"
                level = SentryLevel.INFO
                message = line
            },
        )
    }
}

internal fun SentryEvent.diagnosticLogContext(failure: TaskFailure): DiagnosticLogContext {
    val trace = contexts.trace
    return DiagnosticLogContext(
        eventId = eventId.toString(),
        runId = failure.runId,
        taskId = failure.taskId,
        task = failure.task,
        failureNode = failure.root?.node ?: UNOBSERVED_NODE,
        failureStage = failure.root?.stage ?: UNOBSERVED_STAGE,
        traceId = trace?.traceId?.toString(),
        spanId = trace?.spanId?.toString(),
    )
}

/** 异步采集任务失败纯文本日志尾巴（绝不扫描或等待截图文件）；用户关闭遥测时立即取消排队任务 */
internal class TaskFailureReporter(
    private val scope: CoroutineScope,
    private val sources: () -> List<LogEvidenceSource>,
    private val secrets: suspend () -> Collection<String>,
    private val send: (FailureReport) -> Unit,
) {
    private var workers: Job = SupervisorJob()
    private var pending: Deferred<LogStartSnapshot>? = null

    fun onTaskStarted() {
        pending = scope.async(workers + MaaDispatchers.IO) {
            DiagnosticLogTail.captureStart(sources())
        }
    }

    fun report(failure: TaskFailure, appName: String) {
        val start = pending.also { pending = null }
        scope.launch(workers + MaaDispatchers.IO) {
            val logs = try {
                val snapshot = start?.await()
                if (snapshot == null) {
                    null
                } else {
                    DiagnosticLogTail.captureEnd(snapshot).use { selection ->
                        DiagnosticLogTail.readLogs(selection).scrubbed(secrets())
                    }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) {
                null
            }
            ensureActive()
            send(FailureReport(failure, appName, logs))
        }
    }

    fun cancelAll() {
        workers.cancel()
        workers = SupervisorJob()
        pending = null
    }
}

private fun FailureSignal.toContextMap(): Map<String, Any> = buildMap {
    put("node", node)
    put("stage", stage)
    put("source_task_id", sourceTaskId)
    nodeId?.let { put("node_id", it) }
    durationMs?.let { put("duration_ms", it) }
}

private fun SentryEvent.setSignal(prefix: String, signal: FailureSignal) {
    setExtra("$prefix.node", signal.node)
    setExtra("$prefix.stage", signal.stage)
    setExtra("$prefix.source_task_id", signal.sourceTaskId)
    signal.nodeId?.let { setExtra("$prefix.node_id", it) }
    signal.durationMs?.let { setExtra("$prefix.duration_ms", it) }
}

internal const val FAILURE_TRANSACTION = "petitmeow.task.failure"
internal const val ATTACHMENT_STATUS_DISABLED = "disabled_zero_screenshot"
private const val FAILURE_LOGGER = "petitmeow.task"
private const val FAILURE_FINGERPRINT = "petitmeow-task-failure"
private const val UNOBSERVED_NODE = "terminal_failure"
private const val UNOBSERVED_STAGE = "unknown"
private const val MAX_TAG_VALUE_LENGTH = 200
