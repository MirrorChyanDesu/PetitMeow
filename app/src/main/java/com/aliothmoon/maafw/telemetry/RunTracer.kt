package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.maa.MaaMsg
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunnerEvent
import com.aliothmoon.maafw.util.long
import com.aliothmoon.maafw.util.parseJsonObject
import com.aliothmoon.maafw.util.string
import io.sentry.Breadcrumb
import io.sentry.ISpan
import io.sentry.SentryLevel
import io.sentry.SpanStatus
import kotlinx.serialization.json.JsonObject

/**
 * 将 `RunnerPort.events` 有序事件流转换为：
 * - 任务终态失败摘要（[TaskFailure] -> 标准 Error Event，兼容 Sentry 与 GlitchTip）；
 * - 精简脱敏面包屑（任务启停与节点失败，供崩溃/ANR/失败事件回溯上下文）；
 * - 可选 Transaction/Span（仅当 `tracing = true` 且采样率 > 0 时发出，默认关闭）。
 *
 * 非线程安全，调用方须在锁内串行调用。
 */
internal class RunTracer(
    private val startTransaction: (name: String, op: String) -> ISpan,
    private val clock: () -> Long = System::currentTimeMillis,
    private val onTaskFailure: (TaskFailure) -> Unit = {},
    private val onBreadcrumb: (Breadcrumb) -> Unit = {},
    private val resolveTaskGroup: (String) -> String = { "" },
    private val metricsProvider: () -> RunTelemetryMetrics? = { null },
) {

    private class TaskTrace(
        val index: Int,
        val name: String,
        val group: String,
        val span: ISpan,
        val startedAt: Long,
        val options: Map<String, String>,
    ) {
        var taskId: Long? = null
        var stepCount = 0
        var tracedNodes = 0
        var failedNodes = 0
        var rootFailure: FailureSignal? = null
        var terminalFailure: FailureSignal? = null
    }

    private class RunTrace(
        val executionId: String,
        val transaction: ISpan,
        val plan: RunPlan?,
        val tags: Map<String, String>,
    ) {
        var task: TaskTrace? = null
        val lastSteps = mutableMapOf<Long, Pair<Long, Long>>()
    }

    private var run: RunTrace? = null
    private val plans = mutableMapOf<String, RunPlan>()

    fun begin(executionId: String, plan: RunPlan) {
        plans[executionId] = plan
    }

    fun forget(executionId: String) {
        plans.remove(executionId)
    }

    fun onEvent(executionId: String, event: RunnerEvent) {
        when (event) {
            is RunnerEvent.Progress -> onTaskStarted(executionId, event)
            is RunnerEvent.TaskFinished -> onTaskFinished(executionId, event)
            is RunnerEvent.ExecutionFinished -> onExecutionFinished(executionId, event.result)
            is RunnerEvent.Callback -> onCallback(executionId, event.message, event.details, trace = null)
            is RunnerEvent.Focus -> onCallback(executionId, event.focus.message, event.details, event.focus.trace)
            else -> Unit
        }
    }

    fun reset() {
        run = null
    }

    private fun onExecutionFinished(executionId: String, result: ExecutionResult) {
        plans.remove(executionId)
        val trace = run?.takeIf { it.executionId == executionId } ?: return
        finish(trace, runSpanStatus(result))
    }

    private fun onTaskStarted(executionId: String, progress: RunnerEvent.Progress) {
        val trace = run?.takeIf { it.executionId == executionId } ?: startRun(executionId, plans.remove(executionId))
        trace.task?.let { finishTask(it, SpanStatus.CANCELLED) }

        val runtimeTask = trace.plan?.tasks?.getOrNull(progress.completed)
            ?.takeIf { it.taskName == progress.taskName }
        val options = runtimeTask?.telemetryOptions.orEmpty()
        val group = resolveTaskGroup(progress.taskName)
        val span = trace.transaction.startChild(TASK_OP, progress.taskName).apply {
            setData("run_id", trace.executionId)
            setData("task", progress.taskName)
            if (group.isNotBlank()) setData("task_group", group)
            options.forEach { (key, value) -> setData("option.$key", value) }
        }
        trace.task = TaskTrace(progress.completed, progress.taskName, group, span, clock(), options)
        emitBreadcrumb(
            category = "maa.task",
            level = SentryLevel.INFO,
            message = "Task started: ${progress.taskName}",
            data = mapOf("run_id" to executionId, "index" to progress.completed, "total" to progress.total),
        )
    }

    private fun onTaskFinished(executionId: String, finished: RunnerEvent.TaskFinished) {
        val trace = run?.takeIf { it.executionId == executionId } ?: return
        val task = trace.task?.takeIf { it.index == finished.index } ?: return
        trace.task = null
        task.taskId?.let(trace.lastSteps::remove)
        val status = when {
            finished.success -> SpanStatus.OK
            finished.cancelled -> SpanStatus.CANCELLED
            else -> SpanStatus.INTERNAL_ERROR
        }
        finishTask(task, status)
        emitBreadcrumb(
            category = "maa.task",
            level = if (status == SpanStatus.INTERNAL_ERROR) SentryLevel.ERROR else SentryLevel.INFO,
            message = "Task finished: ${task.name} (${status.name.lowercase()})",
            data = mapOf(
                "run_id" to executionId,
                "duration_ms" to (clock() - task.startedAt).coerceAtLeast(0L),
                "failed_nodes" to task.failedNodes,
            ),
        )
        if (status == SpanStatus.INTERNAL_ERROR) {
            onTaskFailure(failureOf(trace, task))
        }
    }

    private fun failureOf(trace: RunTrace, task: TaskTrace): TaskFailure {
        val baseMetrics = metricsProvider()
        val enrichedMetrics = baseMetrics?.copy(
            taskGroup = baseMetrics.taskGroup.ifBlank { task.group },
            stepCount = maxOf(baseMetrics.stepCount, task.stepCount),
        )
        return TaskFailure(
            runId = trace.executionId,
            task = task.name,
            taskId = task.taskId,
            startedAtMs = task.startedAt,
            durationMs = (clock() - task.startedAt).coerceAtLeast(0L),
            failedNodes = task.failedNodes,
            root = task.rootFailure,
            terminal = task.terminalFailure.takeIf { it != task.rootFailure },
            options = task.options,
            tags = trace.tags,
            span = task.span,
            stepCount = task.stepCount,
            taskGroup = task.group,
            metrics = enrichedMetrics,
        )
    }

    private fun onCallback(executionId: String, message: String, details: String, trace: Boolean?) {
        val traced = trace ?: (message == MaaMsg.NODE_PIPELINE_NODE_FAILED)
        val needsParse = message == MaaMsg.TASKER_TASK_STARTING ||
            message == MaaMsg.NODE_PIPELINE_NODE_STARTING ||
            (traced && message.startsWith(NODE_PREFIX))
        if (!needsParse) return

        val run = run?.takeIf { it.executionId == executionId } ?: return
        val task = run.task ?: return
        val detail = parseJsonObject(details) ?: return
        val taskId = detail.long("task_id") ?: return
        val nodeId = detail.long("node_id")

        if (message == MaaMsg.TASKER_TASK_STARTING) {
            if (task.taskId == null) {
                task.taskId = taskId
                task.span.setData("task_id", taskId)
            }
            return
        }
        if (message == MaaMsg.NODE_PIPELINE_NODE_STARTING && nodeId != null) {
            task.stepCount++
            run.lastSteps[taskId] = nodeId to clock()
        }
        if (traced) recordNode(run, task, message, taskId, nodeId, detail)
    }

    private fun recordNode(
        run: RunTrace,
        task: TaskTrace,
        message: String,
        taskId: Long,
        nodeId: Long?,
        detail: JsonObject,
    ) {
        val searchNode = detail.string("name")
        val hitNode = if (message.startsWith(PIPELINE_NODE_PREFIX)) {
            (detail["node_details"] as? JsonObject)?.string("name")
        } else {
            null
        }
        val node = hitNode ?: searchNode ?: return
        val stage = if (message == MaaMsg.NODE_PIPELINE_NODE_FAILED) {
            if (hitNode != null) "action" else "recognition"
        } else {
            null
        }

        val durationMs = if (
            message == MaaMsg.NODE_PIPELINE_NODE_SUCCEEDED ||
            message == MaaMsg.NODE_PIPELINE_NODE_FAILED
        ) {
            run.lastSteps.remove(taskId)
                ?.takeIf { (stepNodeId, _) -> stepNodeId == nodeId }
                ?.let { (_, startedAt) -> (clock() - startedAt).coerceAtLeast(0L) }
        } else {
            null
        }

        if (stage != null) {
            val signal = FailureSignal(node, stage, taskId, nodeId, durationMs)
            task.failedNodes++
            if (task.rootFailure == null) task.rootFailure = signal
            task.terminalFailure = signal
            emitBreadcrumb(
                category = "maa.node",
                level = SentryLevel.WARNING,
                message = "Node failed: $node ($stage)",
                data = buildMap {
                    put("task", task.name)
                    put("stage", stage)
                    durationMs?.let { put("duration_ms", it) }
                },
            )
        }

        task.tracedNodes++
        if (task.tracedNodes > MAX_TRACED_NODES_PER_TASK) return

        val status = if (message.endsWith(".Failed")) SpanStatus.INTERNAL_ERROR else SpanStatus.OK
        task.span.startChild(NODE_OP, node).apply {
            setData("message", message)
            if (hitNode != null && searchNode != null) setData("search_node", searchNode)
            stage?.let { setData("stage", it) }
            setData("task", task.name)
            setData("task_id", taskId)
            nodeId?.let { setData("node_id", it) }
            durationMs?.let { setData("duration_ms", it) }
            finish(status)
        }
    }

    private fun startRun(executionId: String, plan: RunPlan?): RunTrace {
        run?.let { finish(it, SpanStatus.CANCELLED) }

        val controller = plan?.controller
            ?.let { listOf("controller.name" to it.name, "controller.type" to it.type) }
            .orEmpty()
            .filter { (_, value) -> value.isNotBlank() }
        val tags = mapOf("run.id" to executionId) + controller

        val transaction = startTransaction(RUN_NAME, RUN_OP).apply {
            setData("run_id", executionId)
            if (plan != null) {
                setData("task_count", plan.tasks.size)
                if (plan.tasks.isNotEmpty()) {
                    setData("tasks", plan.tasks.joinToString(",") { it.taskName })
                }
            }
            controller.forEach { (key, value) -> setData(key, value) }
            tags.forEach { (key, value) -> setTag(key, value) }
        }
        return RunTrace(executionId, transaction, plan, tags).also { run = it }
    }

    private fun finish(trace: RunTrace, status: SpanStatus) {
        trace.task?.let { finishTask(it, SpanStatus.CANCELLED) }
        trace.task = null
        trace.lastSteps.clear()
        trace.transaction.finish(status)
        if (run === trace) run = null
    }

    private fun finishTask(task: TaskTrace, status: SpanStatus) {
        task.span.setData("failed_nodes", task.failedNodes)
        task.span.finish(status)
    }

    private fun emitBreadcrumb(
        category: String,
        level: SentryLevel,
        message: String,
        data: Map<String, Any> = emptyMap(),
    ) {
        onBreadcrumb(
            Breadcrumb().apply {
                this.category = category
                this.level = level
                this.message = message
                data.forEach { (k, v) -> setData(k, v) }
            },
        )
    }

    private fun runSpanStatus(result: ExecutionResult): SpanStatus = when (result) {
        is ExecutionResult.Completed -> SpanStatus.OK
        is ExecutionResult.CompletedWithFailures -> SpanStatus.INTERNAL_ERROR
        is ExecutionResult.Cancelled -> SpanStatus.CANCELLED
        is ExecutionResult.Failed -> SpanStatus.INTERNAL_ERROR
    }

    private companion object {
        const val RUN_NAME = "petitmeow.task_run"
        const val RUN_OP = "petitmeow.run"
        const val TASK_OP = "petitmeow.task"
        const val NODE_OP = "petitmeow.node"
        const val NODE_PREFIX = "Node."
        const val PIPELINE_NODE_PREFIX = "Node.PipelineNode."
        const val MAX_TRACED_NODES_PER_TASK = 200
    }
}
