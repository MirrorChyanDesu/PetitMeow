package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.runner.AgentExitCode
import com.aliothmoon.maafw.runner.RunnerEvent
import io.sentry.Breadcrumb
import io.sentry.SentryEvent
import io.sentry.SentryLevel
import io.sentry.protocol.Message
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import timber.log.Timber
import java.io.File

/**
 * 将原生 Agent 非预期退出构造为标准 Sentry/GlitchTip Error Event。
 *
 * 所有排障摘要（脱敏后的 stderr 尾部与崩溃报告节选）均写入标准 `contexts.agent_exit`、
 * `extras["log"]` 与 `breadcrumbs`，不依赖 attachment，兼容 GlitchTip。
 */
internal fun RunnerEvent.AgentExited.toSentryEvent(
    appName: String,
    runId: String,
    taskLabel: String?,
    stderrTail: String? = null,
    crashExcerpt: String? = null,
    stderrLines: List<String> = emptyList(),
): SentryEvent {
    val cause = signal?.let(AgentExitCode::signalName) ?: "code $exitCode"
    val execName = exec.substringAfterLast('/').substringAfterLast('\\').ifBlank { label }
    return SentryEvent().also { event ->
        event.level = SentryLevel.ERROR
        event.logger = AGENT_LOGGER
        event.transaction = AGENT_TRANSACTION
        event.message = Message().apply { formatted = "Agent exited: $label ($cause)" }
        event.fingerprints = listOf(AGENT_FINGERPRINT, appName, label, cause)

        event.setTag("agent.name", label)
        event.setTag("agent.exit", cause)
        event.setTag("run.id", runId)

        event.setExtra("agent.exec", execName)
        event.setExtra("agent.exit_code", exitCode)
        event.setExtra("agent.crash_report", crashReport ?: "none")
        event.setExtra("attachment.status", ATTACHMENT_STATUS_DISABLED)
        taskLabel?.let { event.setExtra("task.label", it) }

        val combinedLog = buildString {
            if (!stderrTail.isNullOrBlank()) {
                append("=== agent stderr tail ===\n").append(stderrTail.trimEnd()).append('\n')
            }
            if (!crashExcerpt.isNullOrBlank()) {
                append("=== crash report excerpt ===\n").append(crashExcerpt.trimEnd()).append('\n')
            }
        }.trimEnd()
        if (combinedLog.isNotEmpty()) {
            event.setExtra("log", combinedLog)
        }

        event.contexts["agent_exit"] = buildMap<String, Any> {
            put("name", label)
            put("exec", execName)
            put("exit_code", exitCode)
            put("cause", cause)
            put("crash_report", crashReport ?: "none")
            put("run_id", runId)
            taskLabel?.let { put("task_label", it) }
            if (!stderrTail.isNullOrBlank()) put("stderr_tail", stderrTail)
            if (!crashExcerpt.isNullOrBlank()) put("crash_excerpt", crashExcerpt)
        }

        stderrLines.takeLast(MAX_STDERR_BREADCRUMBS).forEach { line ->
            event.addBreadcrumb(
                Breadcrumb().apply {
                    category = "agent.stderr"
                    level = SentryLevel.ERROR
                    message = line.take(MAX_BREADCRUMB_CHARS)
                },
            )
        }
    }
}

/**
 * 收集原生 Agent 的 stderr 环形缓冲区并在异常退出时异步发送脱敏事件（零附件）。
 *
 * [onOutput] 与 [report] 由调用方在锁内串行调用。
 */
internal class AgentExitReporter(
    private val scope: CoroutineScope,
    private val crashDir: () -> File,
    private val secrets: suspend () -> Collection<String>,
    private val send: (SentryEvent) -> Unit,
) {
    private val stderr = ArrayDeque<String>()
    private var workers: Job = SupervisorJob()

    fun onOutput(output: RunnerEvent.AgentOutput) {
        if (!output.fromStderr) return
        output.line.lineSequence().forEach { line ->
            stderr.addLast(line)
            if (stderr.size > MAX_STDERR_LINES) stderr.removeFirst()
        }
    }

    fun report(exit: RunnerEvent.AgentExited, runId: String, taskLabel: String?, appName: String) {
        val rawTail = stderr.toList()
        scope.launch(workers + MaaDispatchers.IO) {
            val activeSecrets = secrets()
            val scrubbedLines = rawTail.map { TelemetryScrubber.scrubText(it, activeSecrets) }
            val stderrTail = scrubbedLines.joinToString("\n").takeLast(MAX_STDERR_CHARS).ifBlank { null }
            val crashExcerpt = exit.crashReport?.let { name ->
                runCatching {
                    val text = File(crashDir(), name).readText(Charsets.UTF_8)
                    TelemetryScrubber.scrubText(text.take(MAX_CRASH_CHARS), activeSecrets).ifBlank { null }
                }.onFailure {
                    Timber.w(it, "read agent crash report failed: %s", name)
                }.getOrNull()
            }
            ensureActive()
            send(
                exit.toSentryEvent(
                    appName = appName,
                    runId = runId,
                    taskLabel = taskLabel,
                    stderrTail = stderrTail,
                    crashExcerpt = crashExcerpt,
                    stderrLines = scrubbedLines,
                ),
            )
        }
    }

    fun cancelAll() {
        workers.cancel()
        workers = SupervisorJob()
        stderr.clear()
    }

    private companion object {
        const val MAX_STDERR_LINES = 80
        const val MAX_STDERR_CHARS = 6 * 1024
        const val MAX_CRASH_CHARS = 6 * 1024
    }
}

private const val MAX_STDERR_BREADCRUMBS = 15
private const val MAX_BREADCRUMB_CHARS = 300
private const val AGENT_LOGGER = "petitmeow.agent"
private const val AGENT_TRANSACTION = "petitmeow.agent.exited"
private const val AGENT_FINGERPRINT = "petitmeow-agent-exited"
