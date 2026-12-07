package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.config.UserConfigurationStore
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.ResourceDefinition
import com.aliothmoon.maafw.domain.RunConfiguration
import com.aliothmoon.maafw.domain.RunConfigurationId
import com.aliothmoon.maafw.domain.TaskDefinition
import com.aliothmoon.maafw.domain.TaskGroupDefinition
import com.aliothmoon.maafw.domain.UserConfiguration
import com.aliothmoon.maafw.i18n.uiTextFromFramework
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.ActiveExecution
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunnerCommandResult
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.runner.RunnerPhase
import com.aliothmoon.maafw.runner.RunnerPort
import com.aliothmoon.maafw.runner.RunnerState
import com.aliothmoon.maafw.runner.TaskResult
import io.mockk.every
import io.mockk.mockk
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.advanceUntilIdle
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.boolean
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/**
 * 回归验证 `high #1`：模拟 `RoutingRunnerPort.start()` 返回 `Accepted` 后 `_state` 存在异步延迟滞后，
 * 确认 `run_task_entry` / `start_task` / `start_task_queue` 不会因首次读到旧 `Idle` 而 0ms 假完成。
 */
@OptIn(ExperimentalCoroutinesApi::class)
class TaskExecutionToolsTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    /** `start()` 返回 `Accepted` 时故意保持旧 `Idle`，经 [busyLagMs] 才置 `Running`。 */
    private class DelayedStateRunnerPort(
        private val scope: CoroutineScope,
        initialLatest: ExecutionResult? = null,
        private val busyLagMs: Long = 80L,
        private val runDurationMs: Long = 300L,
        private val finishAutomatically: Boolean = true,
    ) : RunnerPort {
        private val _state = MutableStateFlow(
            RunnerState(phase = RunnerPhase.Idle, latestResult = initialLatest),
        )
        override val state: StateFlow<RunnerState> = _state
        override val events: Flow<RunnerEventEnvelope> = MutableSharedFlow()

        val startedTasks = mutableListOf<String>()
        var overlapDetected = false
        var stopCount = 0
        private var inFlight = false

        override suspend fun start(plan: RunPlan, executionId: String): RunnerCommandResult {
            if (inFlight) {
                overlapDetected = true
                return RunnerCommandResult.Rejected(uiTextFromFramework("busy"))
            }
            inFlight = true
            val taskName = plan.tasks.first().taskName
            startedTasks += taskName
            scope.launch {
                delay(busyLagMs)
                if (!inFlight) return@launch
                _state.value = _state.value.copy(
                    phase = RunnerPhase.Running,
                    activeExecution = ActiveExecution(
                        executionId = executionId,
                        runConfigurationId = plan.runConfigurationId,
                        currentTaskName = taskName,
                        completedTaskCount = 0,
                        totalTaskCount = plan.tasks.size,
                        taskResults = emptyList(),
                    ),
                )
                if (finishAutomatically) {
                    delay(runDurationMs)
                    if (!inFlight) return@launch
                    inFlight = false
                    _state.value = RunnerState(
                        phase = RunnerPhase.Idle,
                        activeExecution = null,
                        latestResult = ExecutionResult.Completed(listOf(TaskResult(taskName, true))),
                    )
                }
            }
            return RunnerCommandResult.Accepted
        }

        override suspend fun stop(): RunnerCommandResult {
            stopCount++
            inFlight = false
            _state.value = RunnerState(
                phase = RunnerPhase.Idle,
                activeExecution = null,
                latestResult = ExecutionResult.Cancelled(emptyList()),
            )
            return RunnerCommandResult.Accepted
        }
    }

    private fun buildFixture(
        runner: RunnerPort,
        bgScope: CoroutineScope,
    ): Pair<CapabilityRegistry, CapabilityPlatform> {
        val filesRoot = tempFolder.newFolder()
        val piRoot = File(filesRoot, "pi").apply { mkdirs() }
        val def = ProjectDefinition(
            name = "PetitMeow",
            version = "0.2.0",
            resources = listOf(ResourceDefinition("Default", listOf("resource"))),
            groups = listOf(TaskGroupDefinition("routine", "Routine")),
            tasks = listOf("PetitFixedFishing", "PetitClaimMail").map { name ->
                TaskDefinition(
                    name = name,
                    entry = name,
                    label = name,
                    description = null,
                    groups = listOf("routine"),
                    optionNames = emptyList(),
                    pipelineOverride = JsonObject(emptyMap()),
                    controllers = emptyList(),
                    resources = emptyList(),
                    defaultCheck = true,
                )
            },
            options = emptyMap(),
            templates = emptyList(),
        )
        val cfgFlow = MutableStateFlow(
            UserConfiguration(
                initialized = true,
                activeConfigurationId = RunConfigurationId("p1"),
                configurations = listOf(RunConfiguration(RunConfigurationId("p1"), "Daily", emptyList())),
            ),
        )
        val cfgStore = object : UserConfigurationStore {
            override val data: Flow<UserConfiguration> = cfgFlow
            override suspend fun update(transform: (UserConfiguration) -> UserConfiguration): UserConfiguration {
                val next = transform(cfgFlow.value)
                cfgFlow.value = next
                return next
            }
        }
        val projFlow = MutableStateFlow<ProjectState>(ProjectState.Ready(def, emptyList()))
        val projRepo = object : ProjectRepository {
            override val state: StateFlow<ProjectState> = projFlow
            override suspend fun reload() = Unit
            override suspend fun ensureLoaded() = Unit
        }
        val tracker = CapabilityExecutionTracker()
        val platform = mockk<CapabilityPlatform>(relaxed = true)
        every { platform.projectRepository } returns projRepo
        every { platform.configurationStore } returns cfgStore
        every { platform.runnerPort } returns runner
        every { platform.runLauncher } returns null
        every { platform.sessionLogStore } returns null
        every { platform.backupManager } returns ConfigBackupManager(File(filesRoot, "backups"))
        every { platform.anchorStore } returns AnchorOverrideStore { piRoot }
        every { platform.redeemCodeStore } returns RedeemCodeStore(File(filesRoot, "redeem.json")) { piRoot }
        every { platform.pageLoopStore } returns PageLoopStore(File(filesRoot, "loops.json"))
        every { platform.sessionOverrideStore } returns SessionOverrideStore()
        every { platform.executionTracker } returns tracker
        every { platform.backgroundScope } returns bgScope
        every { platform.appFilesRoot() } returns filesRoot
        every { platform.piRootOrNull() } returns piRoot
        every { platform.appVersion() } returns "0.2.0-test"
        every { platform.currentBackend() } returns RemoteBackend.SHIZUKU
        every { platform.recentRunLogLines(any()) } returns emptyList()
        return CapabilityFactory.createRegistry(platform) to platform
    }

    @Test
    fun `run_task_entry waits through async busy lag instead of reading stale Failed result`() = runTest {
        val staleFailure = ExecutionResult.Failed(uiTextFromFramework("stale_prev_error"))
        val runner = DelayedStateRunnerPort(scope = this, initialLatest = staleFailure, busyLagMs = 120L, runDurationMs = 400L)
        val (registry, platform) = buildFixture(runner, backgroundScope)
        val tiers = PermissionTier.entries.toSet()
        val ctx = DefaultCapabilityContext(platform, permissionChecker = { it in tiers })

        val result = registry.invokeTool(
            name = "run_task_entry",
            args = buildJsonObject {
                put("task", "PetitFixedFishing")
                put("timeout_seconds", 10)
            },
            allowedTiers = tiers,
            ctx = ctx,
        ) as CapabilityResult.Success

        assertTrue("must wait for real Completed result", result.data["success"]!!.jsonPrimitive.boolean)
        assertFalse(result.data["timed_out"]!!.jsonPrimitive.boolean)
        assertEquals("completed", result.data["status"]!!.jsonPrimitive.content)
        assertEquals(listOf("PetitFixedFishing"), runner.startedTasks)
        assertEquals(RunnerPhase.Idle, runner.state.value.phase)
    }

    @Test
    fun `start_task timeout watchdog waits through async busy lag and stops hung task`() = runTest {
        val runner = DelayedStateRunnerPort(
            scope = this,
            busyLagMs = 100L,
            finishAutomatically = false,
        )
        val (registry, platform) = buildFixture(runner, backgroundScope)
        val tiers = PermissionTier.entries.toSet()
        val ctx = DefaultCapabilityContext(platform, permissionChecker = { it in tiers })

        val result = registry.invokeTool(
            name = "start_task",
            args = buildJsonObject {
                put("task", "PetitFixedFishing")
                put("timeout_seconds", 10)
            },
            allowedTiers = tiers,
            ctx = ctx,
        ) as CapabilityResult.Success
        assertTrue(result.data["accepted"]!!.jsonPrimitive.boolean)

        // 推进 1 秒：任务应仍在运行，看门狗绝不能提前误判 completed
        advanceTimeBy(1_000L)
        assertEquals("running", platform.executionTracker.snapshotHistory(1).first().status)
        assertEquals(0, runner.stopCount)

        // 推进超过 10 秒上限：看门狗触发 stop() 并记 timeout
        advanceTimeBy(10_000L)
        advanceUntilIdle()
        assertEquals(1, runner.stopCount)
        assertEquals("timeout", platform.executionTracker.snapshotHistory(1).first().status)
    }

    @Test
    fun `start_task_queue serializes items without overlap when state updates lag`() = runTest {
        val runner = DelayedStateRunnerPort(scope = this, busyLagMs = 90L, runDurationMs = 250L)
        // 使用前景 TestScope（this）而非 backgroundScope：kotlinx-coroutines-test 的 advanceUntilIdle()
        // 在仅剩 BackgroundWork 事件时判定 isForeground=false 直接返回，不会调度队列协程。
        val (registry, platform) = buildFixture(runner, this)
        val tiers = PermissionTier.entries.toSet()
        val ctx = DefaultCapabilityContext(platform, permissionChecker = { it in tiers })

        val res = registry.invokeTool(
            name = "start_task_queue",
            args = buildJsonObject {
                put(
                    "items",
                    buildJsonArray {
                        add(JsonPrimitive("PetitFixedFishing"))
                        add(JsonPrimitive("PetitClaimMail"))
                    },
                )
                put("stop_on_error", true)
            },
            allowedTiers = tiers,
            ctx = ctx,
        ) as CapabilityResult.Success
        assertTrue(res.data["accepted"]!!.jsonPrimitive.boolean)

        advanceUntilIdle()
        assertFalse("second task must not start while first is still running", runner.overlapDetected)
        assertEquals(listOf("PetitFixedFishing", "PetitClaimMail"), runner.startedTasks)
        assertEquals("completed", platform.executionTracker.snapshotHistory(1).first().status)
    }
}
