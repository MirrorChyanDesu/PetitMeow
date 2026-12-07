package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.config.passwordPlaintexts
import com.aliothmoon.maafw.domain.ConfiguredTask
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.RunConfiguration
import com.aliothmoon.maafw.domain.RunConfigurationId
import com.aliothmoon.maafw.domain.UserConfiguration
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.project.ZipSafety
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.RunLaunchResult
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunPlanBuilder
import com.aliothmoon.maafw.runner.RunPlanResult
import com.aliothmoon.maafw.runner.RunTrigger
import com.aliothmoon.maafw.runner.RunnerCommandResult
import com.aliothmoon.maafw.runner.WhenBusy
import com.aliothmoon.maafw.runner.isBusy
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.io.File
import java.io.IOException
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.util.Locale
import java.util.UUID
import kotlin.math.abs
import kotlin.math.roundToInt

private const val REDEEM_TASK_NAME = "PetitRedeemCodes"
private const val REDEEM_CUSTOM_OPTION = "Redeem_CustomCodes"
private const val START_OBSERVE_WINDOW_MS = 500L
private const val START_OBSERVE_POLL_MS = 20L

/**
 * `start()` 返回 `Accepted` 后先短暂观测状态离开旧 `Idle`（防 `RoutingRunnerPort` 异步 `collect` 滞后导致 0ms 假完成），
 * 再轮询直至 `!phase.isBusy`。全程使用协程 `delay` 兼容 `runTest` 虚拟时钟。
 */
private suspend fun awaitExecutionFinished(
    platform: CapabilityPlatform,
    executionId: String,
    previousLatest: ExecutionResult?,
    pollMs: Long,
) {
    val runner = platform.runnerPort
    withTimeoutOrNull(START_OBSERVE_WINDOW_MS) {
        while (true) {
            val st = runner.state.value
            if (st.phase.isBusy ||
                st.activeExecution?.executionId == executionId ||
                st.latestResult !== previousLatest
            ) {
                break
            }
            delay(START_OBSERVE_POLL_MS)
        }
    }
    while (runner.state.value.phase.isBusy) {
        delay(pollMs)
    }
}

// ── 任务与队列编排 ──

private data class QueueItemSpec(
    val taskName: String,
    val useSavedConfig: Boolean,
    val paramOverride: JsonObject?,
)

internal suspend fun executeRunTaskEntry(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    if (platform.runnerPort.state.value.phase.isBusy) {
        return CapabilityResult.Failure("runner_busy", "Another task is already running", retryable = true)
    }
    val taskName = args.reqString("task")
    val paramOverride = args.optObject("param_override")
    val timeoutS = args.optInt("timeout_seconds", 60) ?: 60
    require(timeoutS in 5..300) { "timeout_seconds must be in 5..300" }

    val plan = buildAdHocPlan(
        platform = platform,
        items = listOf(QueueItemSpec(taskName, useSavedConfig = true, paramOverride = paramOverride)),
    ).getOrElse { return mapPlatformFailure(it) }

    val executionId = UUID.randomUUID().toString()
    val startMs = System.currentTimeMillis()
    val previousLatest = platform.runnerPort.state.value.latestResult
    platform.executionTracker.recordStarted(executionId, taskName, listOf(taskName), startMs)
    when (val cmd = platform.runnerPort.start(plan, executionId)) {
        RunnerCommandResult.Accepted -> Unit
        is RunnerCommandResult.Rejected -> {
            val reason = TelemetryScrubber.scrubText(platform.renderUiText(cmd.reason))
            platform.executionTracker.recordFinished(executionId, "rejected", reason)
            return CapabilityResult.Failure("start_rejected", reason)
        }
    }

    val finished = withTimeoutOrNull(timeoutS * 1000L) {
        awaitExecutionFinished(platform, executionId, previousLatest, pollMs = 150L)
        true
    } ?: false

    if (!finished) {
        platform.runnerPort.stop()
        withTimeoutOrNull(5_000L) {
            while (platform.runnerPort.state.value.phase.isBusy) delay(150L)
        }
    }

    val elapsedMs = (System.currentTimeMillis() - startMs).coerceAtLeast(0L)
    val latest = platform.runnerPort.state.value.latestResult
    val success = finished && latest is ExecutionResult.Completed
    val status = if (!finished) "timeout" else (latest?.let(::executionResultName) ?: "completed")
    platform.executionTracker.recordFinished(executionId, status)

    val cfg = runCatching { platform.configurationStore.data.first() }.getOrDefault(UserConfiguration())
    val secrets = cfg.passwordPlaintexts()
    val logs = platform.recentRunLogLines(30).map {
        TelemetryScrubber.scrubText("[${it.kind.name.uppercase(Locale.ROOT)}] ${it.text}", secrets)
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("task", taskName)
            put("execution_id", executionId)
            put("success", success)
            put("timed_out", !finished)
            put("status", status)
            put("elapsed_ms", elapsedMs)
            put("logs", buildJsonArray { logs.forEach { add(JsonPrimitive(it)) } })
        },
    )
}

internal suspend fun executeStartTask(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    if (platform.runnerPort.state.value.phase.isBusy) {
        return CapabilityResult.Failure("runner_busy", "Another task is already running", retryable = true)
    }
    val taskName = args.reqString("task")
    val useSaved = args.optBool("use_saved_config", true)
    val paramOverride = args.optObject("param_override")
    val timeoutS = args.optInt("timeout_seconds", 1800) ?: 1800
    require(timeoutS in 10..28_800) { "timeout_seconds must be in 10..28800" }

    val plan = buildAdHocPlan(
        platform = platform,
        items = listOf(QueueItemSpec(taskName, useSaved, paramOverride)),
    ).getOrElse { return mapPlatformFailure(it) }

    val executionId = UUID.randomUUID().toString()
    val previousLatest = platform.runnerPort.state.value.latestResult
    platform.executionTracker.recordStarted(executionId, taskName, listOf(taskName))
    when (val cmd = platform.runnerPort.start(plan, executionId)) {
        RunnerCommandResult.Accepted -> Unit
        is RunnerCommandResult.Rejected -> {
            val reason = TelemetryScrubber.scrubText(platform.renderUiText(cmd.reason))
            platform.executionTracker.recordFinished(executionId, "rejected", reason)
            return CapabilityResult.Failure("start_rejected", reason)
        }
    }

    val watchJob = platform.backgroundScope.launch {
        try {
            val completed = withTimeoutOrNull(timeoutS * 1000L) {
                awaitExecutionFinished(platform, executionId, previousLatest, pollMs = 250L)
                true
            } ?: false
            if (!completed) {
                platform.runnerPort.stop()
                platform.executionTracker.recordFinished(executionId, "timeout")
            } else {
                val resName = platform.runnerPort.state.value.latestResult?.let(::executionResultName) ?: "completed"
                platform.executionTracker.recordFinished(executionId, resName)
            }
        } catch (_: CancellationException) {
            platform.executionTracker.recordFinished(executionId, "cancelled")
        }
    }
    platform.executionTracker.setQueueJob(watchJob)

    return CapabilityResult.Success(
        buildJsonObject {
            put("accepted", true)
            put("execution_id", executionId)
            put("task", taskName)
            put("timeout_seconds", timeoutS)
        },
    )
}

internal suspend fun executeStartTaskQueue(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    if (platform.runnerPort.state.value.phase.isBusy) {
        return CapabilityResult.Failure("runner_busy", "Another task is already running", retryable = true)
    }
    val rawItems = args["items"] as? JsonArray
        ?: throw IllegalArgumentException("Argument 'items' must be an array of 1..$MAX_QUEUE_ITEMS tasks")
    require(rawItems.size in 1..MAX_QUEUE_ITEMS) {
        "items must contain 1..$MAX_QUEUE_ITEMS tasks (got ${rawItems.size})"
    }
    val startIdx = args.optInt("start_from_index", 0) ?: 0
    require(startIdx in 0 until rawItems.size) {
        "start_from_index $startIdx out of bounds 0..${rawItems.size - 1}"
    }
    val stopOnError = args.optBool("stop_on_error", true)
    val loopObj = args.optObject("loop_config")
    val loopEnabled = loopObj?.optBool("enabled", false) ?: false
    val loopCount = (loopObj?.optInt("count", 1) ?: 1).coerceIn(0, 999)
    val loopIntervalS = (loopObj?.optInt("interval_secs", 0) ?: 0).coerceIn(0, 86_400)
    val loopStopOnError = loopObj?.optBool("stop_on_error", stopOnError) ?: stopOnError

    val parsedItems = parseQueueItems(rawItems)
    val sliced = parsedItems.subList(startIdx, parsedItems.size)
    // 启动前先全量编译校验，避免异步启动后才发现未知任务
    buildAdHocPlan(platform, sliced).getOrElse { return mapPlatformFailure(it) }

    val queueExecId = UUID.randomUUID().toString()
    val taskNames = sliced.map { it.taskName }
    platform.executionTracker.recordStarted(queueExecId, "queue(${taskNames.size})", taskNames)

    val job = platform.backgroundScope.launch {
        var round = 0
        var finalStatus = "completed"
        try {
            val maxRounds = if (!loopEnabled) 1 else if (loopCount == 0) Int.MAX_VALUE else loopCount
            while (round < maxRounds) {
                val batchItems = if (round == 0) sliced else parsedItems
                var roundFailed = false
                for (item in batchItems) {
                    val plan = buildAdHocPlan(platform, listOf(item)).getOrNull()
                    if (plan == null) {
                        roundFailed = true
                        if (stopOnError) break else continue
                    }
                    val stepId = "${queueExecId}_r${round}_${item.taskName}"
                    val previousLatest = platform.runnerPort.state.value.latestResult
                    if (platform.runnerPort.start(plan, stepId) !is RunnerCommandResult.Accepted) {
                        roundFailed = true
                        if (stopOnError) break else continue
                    }
                    awaitExecutionFinished(platform, stepId, previousLatest, pollMs = 200L)
                    when (platform.runnerPort.state.value.latestResult) {
                        is ExecutionResult.Cancelled -> {
                            finalStatus = "cancelled"
                            return@launch
                        }

                        is ExecutionResult.Completed -> Unit
                        else -> {
                            roundFailed = true
                            if (stopOnError) break
                        }
                    }
                }
                if (roundFailed) {
                    finalStatus = "completed_with_failures"
                    if (loopStopOnError) break
                }
                round++
                if (round < maxRounds && loopIntervalS > 0) {
                    delay(loopIntervalS * 1000L)
                }
            }
        } catch (_: CancellationException) {
            finalStatus = "cancelled"
        } finally {
            platform.executionTracker.recordFinished(queueExecId, finalStatus)
        }
    }
    platform.executionTracker.setQueueJob(job)

    return CapabilityResult.Success(
        buildJsonObject {
            put("accepted", true)
            put("execution_id", queueExecId)
            put("total_tasks", sliced.size)
            put("start_from_index", startIdx)
            put("loop_enabled", loopEnabled)
        },
    )
}

internal suspend fun executeStopTask(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val waitS = args.optDouble("wait_seconds", 8.0) ?: 8.0
    require(waitS in 0.5..20.0) { "wait_seconds must be in 0.5..20.0" }
    val stopped = stopCurrentExecution(platform, (waitS * 1000.0).toLong())
    return CapabilityResult.Success(
        buildJsonObject {
            put("stopped", stopped)
            put("phase", phaseName(platform.runnerPort.state.value.phase))
        },
    )
}

internal suspend fun executeRestartTask(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val waitS = args.optDouble("wait_seconds", 8.0) ?: 8.0
    require(waitS in 0.5..20.0) { "wait_seconds must be in 0.5..20.0" }
    val reloadResources = args.optBool("reload_resources", false)
    val taskName = args.optString("task")
    val items = args["items"] as? JsonArray

    val stopped = stopCurrentExecution(platform, (waitS * 1000.0).toLong())
    if (!stopped) {
        return CapabilityResult.Failure(
            code = "stop_timeout",
            message = "Previous task did not stop within ${waitS}s",
            retryable = true,
        )
    }

    if (reloadResources) {
        platform.projectRepository.reload()
        platform.ocrEngine.invalidate()
        if (platform.projectRepository.state.value !is ProjectState.Ready) {
            return CapabilityResult.Failure("reload_failed", "Failed to reload project resources before restart")
        }
    }

    if (taskName != null) {
        return executeStartTask(platform, buildJsonObject { put("task", taskName) })
    }
    if (items != null) {
        return executeStartTaskQueue(platform, buildJsonObject { put("items", items) })
    }

    val launcher = platform.runLauncher
    if (launcher != null) {
        val outcome = launcher.launch(trigger = RunTrigger.Manual, whenBusy = WhenBusy.Reject)
        return when (outcome) {
            RunLaunchResult.Started -> CapabilityResult.Success(
                buildJsonObject {
                    put("restarted", true)
                    put("reloaded", reloadResources)
                    put("mode", "active_page")
                },
            )

            else -> CapabilityResult.Failure(
                code = "restart_failed",
                message = "Active page launch returned ${outcome.javaClass.simpleName}",
            )
        }
    }

    // 无 RunLauncher（如单测）时直接编译当前激活页并通过 runnerPort 启动
    platform.projectRepository.ensureLoaded()
    val def = (platform.projectRepository.state.value as? ProjectState.Ready)?.definition
        ?: return CapabilityResult.Failure("project_not_ready", "PI project definition is not loaded")
    val cfg = platform.configurationStore.data.first()
    val built = RunPlanBuilder.build(def, cfg)
    val basePlan = (built as? RunPlanResult.Success)?.plan
        ?: return CapabilityResult.Failure("no_executable_tasks", "Active configuration page has no executable tasks")
    val enriched = applySessionAndRedeemOverrides(platform, basePlan, extraOverride = null)
    val execId = UUID.randomUUID().toString()
    platform.executionTracker.recordStarted(execId, "restart_active_page", enriched.tasks.map { it.taskName })
    return when (val cmd = platform.runnerPort.start(enriched, execId)) {
        RunnerCommandResult.Accepted -> CapabilityResult.Success(
            buildJsonObject {
                put("restarted", true)
                put("reloaded", reloadResources)
                put("execution_id", execId)
                put("total_tasks", enriched.tasks.size)
            },
        )

        is RunnerCommandResult.Rejected -> {
            val reason = TelemetryScrubber.scrubText(platform.renderUiText(cmd.reason))
            platform.executionTracker.recordFinished(execId, "rejected", reason)
            CapabilityResult.Failure("restart_rejected", reason)
        }
    }
}

private suspend fun stopCurrentExecution(platform: CapabilityPlatform, waitMs: Long): Boolean {
    platform.executionTracker.cancelQueueJob()
    if (platform.runnerPort.state.value.phase.isBusy) {
        platform.runnerPort.stop()
    }
    runCatching { platform.cancelTouches() }
    val done = withTimeoutOrNull(waitMs.coerceAtLeast(100L)) {
        while (platform.runnerPort.state.value.phase.isBusy) {
            delay(100L)
        }
        true
    } ?: false
    return done || !platform.runnerPort.state.value.phase.isBusy
}

private fun parseQueueItems(arr: JsonArray): List<QueueItemSpec> = arr.mapIndexed { idx, el ->
    when (el) {
        is JsonPrimitive -> {
            require(el.isString && el.content.trim().isNotEmpty()) {
                "items[$idx] string must be a non-empty task name"
            }
            QueueItemSpec(el.content.trim(), useSavedConfig = true, paramOverride = null)
        }

        is JsonObject -> QueueItemSpec(
            taskName = el.reqString("task"),
            useSavedConfig = el.optBool("use_saved_config", true),
            paramOverride = el.optObject("param_override"),
        )

        else -> throw IllegalArgumentException("items[$idx] must be a task name string or object")
    }
}

private suspend fun buildAdHocPlan(
    platform: CapabilityPlatform,
    items: List<QueueItemSpec>,
): Result<RunPlan> = runCatching {
    platform.projectRepository.ensureLoaded()
    val def: ProjectDefinition = (platform.projectRepository.state.value as? ProjectState.Ready)?.definition
        ?: throw IllegalStateException("PI project definition is not loaded")
    val liveCfg = platform.configurationStore.data.first()
    val activePage = liveCfg.configuration(liveCfg.activeConfigurationId) ?: liveCfg.configurations.firstOrNull()

    val configuredTasks = items.map { spec ->
        val taskDef = def.task(spec.taskName)
        require(taskDef != null && isPublicTask(taskDef)) {
            "Unknown or hidden task '${spec.taskName}'; call list_tasks first"
        }
        val savedOpts = if (spec.useSavedConfig) {
            activePage?.tasks?.firstOrNull { it.taskName == spec.taskName }?.optionValues.orEmpty()
        } else {
            emptyMap()
        }
        val mergedOpts = injectRedeemCustomOption(platform, spec.taskName, savedOpts)
        ConfiguredTask(taskName = spec.taskName, enabled = true, optionValues = mergedOpts)
    }

    val synthId = RunConfigurationId("mcp_adhoc")
    val synthCfg = liveCfg.copy(
        configurations = listOf(RunConfiguration(id = synthId, name = "mcp_adhoc", tasks = configuredTasks)),
        activeConfigurationId = synthId,
    )
    val built = RunPlanBuilder.build(
        definition = def,
        config = synthCfg,
        configurationId = synthId,
        clientVersion = platform.appVersion(),
        userDataDir = platform.piRootOrNull()?.absolutePath,
    )
    val plan = when (built) {
        is RunPlanResult.Success -> built.plan
        is RunPlanResult.NoExecutableTasks -> throw IllegalArgumentException("No executable tasks in request")
        is RunPlanResult.Invalid -> throw IllegalArgumentException(
            "RunPlan validation failed (${built.diagnostics.size} diagnostic(s))",
        )
    }

    val itemOverrides = items.map { it.paramOverride }
    val sessionPatches = buildSessionOverridePatches(platform)
    val enrichedTasks = plan.tasks.mapIndexed { idx, rt ->
        val extra = itemOverrides.getOrNull(idx)
        val patches = buildList {
            addAll(rt.pipelineOverrides)
            addAll(sessionPatches)
            if (extra != null && extra.isNotEmpty()) add(extra)
        }
        rt.copy(pipelineOverrides = patches)
    }
    plan.copy(tasks = enrichedTasks)
}

private fun applySessionAndRedeemOverrides(
    platform: CapabilityPlatform,
    plan: RunPlan,
    extraOverride: JsonObject?,
): RunPlan {
    val sessionPatches = buildSessionOverridePatches(platform)
    val rawCsv = platform.redeemCodeStore.rawCustomCsv()
    val updated = plan.tasks.map { rt ->
        val patches = buildList {
            addAll(rt.pipelineOverrides)
            if (rt.taskName == REDEEM_TASK_NAME && rawCsv.isNotEmpty()) {
                val existingCsv = rt.pipelineOverrides.asReversed().firstNotNullOfOrNull { patch ->
                    val entryObj = patch[rt.entry] as? JsonObject ?: return@firstNotNullOfOrNull null
                    val paramObj = entryObj["custom_action_param"] as? JsonObject ?: return@firstNotNullOfOrNull null
                    (paramObj["custom_codes"] as? JsonPrimitive)?.takeIf { it.isString }?.content
                }.orEmpty()
                val combined = listOf(existingCsv, rawCsv).filter { it.isNotBlank() }.joinToString(",")
                add(
                    buildJsonObject {
                        put(
                            rt.entry,
                            buildJsonObject {
                                put("custom_action_param", buildJsonObject { put("custom_codes", combined) })
                            },
                        )
                    },
                )
            }
            addAll(sessionPatches)
            if (extraOverride != null && extraOverride.isNotEmpty()) add(extraOverride)
        }
        rt.copy(pipelineOverrides = patches)
    }
    return plan.copy(tasks = updated)
}

private fun buildSessionOverridePatches(platform: CapabilityPlatform): List<JsonObject> {
    val all = platform.sessionOverrideStore.getAll()
    if (all.isEmpty()) return emptyList()
    return listOf(JsonObject(all))
}

private fun injectRedeemCustomOption(
    platform: CapabilityPlatform,
    taskName: String,
    existing: Map<String, OptionValue>,
): Map<String, OptionValue> {
    if (taskName != REDEEM_TASK_NAME) return existing
    val csv = platform.redeemCodeStore.rawCustomCsv()
    if (csv.isEmpty()) return existing
    val prev = (existing[REDEEM_CUSTOM_OPTION] as? OptionValue.Inputs)?.values.orEmpty()
    val prevCsv = prev["custom_codes"].orEmpty()
    val combined = listOf(prevCsv, csv).filter { it.isNotBlank() }.joinToString(",")
    return existing + (REDEEM_CUSTOM_OPTION to OptionValue.Inputs(values = prev + ("custom_codes" to combined)))
}
