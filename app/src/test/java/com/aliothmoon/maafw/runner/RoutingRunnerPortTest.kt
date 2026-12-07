package com.aliothmoon.maafw.runner

import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.ControllerDefinition
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.ResourceDefinition
import com.aliothmoon.maafw.domain.RunConfigurationId
import com.aliothmoon.maafw.i18n.uiTextOf
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.emptyFlow
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class RoutingRunnerPortTest {

    private class ImmediateStateRunnerPort : RunnerPort {
        private val _state = MutableStateFlow(RunnerState())
        override val state: StateFlow<RunnerState> = _state.asStateFlow()
        override val events: Flow<RunnerEventEnvelope> = emptyFlow()

        var nextResult: RunnerCommandResult = RunnerCommandResult.Accepted
        var stopCount: Int = 0
            private set

        fun setState(next: RunnerState) {
            _state.value = next
        }

        override suspend fun start(plan: RunPlan, executionId: String): RunnerCommandResult {
            val result = nextResult
            if (result === RunnerCommandResult.Accepted) {
                _state.value = RunnerState(
                    phase = RunnerPhase.Preparing,
                    activeExecution = ActiveExecution(
                        executionId = executionId,
                        runConfigurationId = plan.runConfigurationId,
                        currentTaskName = "PetitTest",
                        completedTaskCount = 0,
                        totalTaskCount = 1,
                        taskResults = emptyList(),
                    ),
                )
            }
            return result
        }

        override suspend fun stop(): RunnerCommandResult {
            stopCount++
            return RunnerCommandResult.Accepted
        }
    }

    private fun samplePlan(): RunPlan = RunPlan(
        projectName = "petitmeow",
        projectVersion = "0.2.0",
        controller = ControllerDefinition(),
        resource = ResourceDefinition("default", listOf("./resource")),
        runConfigurationId = RunConfigurationId("c1"),
        tasks = emptyList(),
    )

    /** 回归 #59 high #1：Accepted 返回瞬间（collect 协程尚未调度）调用方必须立即看到 phase.isBusy == true */
    @Test
    fun `start exposes delegate busy state synchronously on Accepted before collector runs`() = runTest {
        val privileged = ImmediateStateRunnerPort()
        val accessibility = ImmediateStateRunnerPort()
        val routing = RoutingRunnerPort(
            privileged = privileged,
            accessibility = accessibility,
            backendProvider = { RemoteBackend.SHIZUKU },
            scope = backgroundScope,
        )

        // 刻意不先调 runCurrent()，保持 init 中的两个 collect 协程处于未调度状态
        val result = routing.start(samplePlan(), "exec-sync-1")

        assertEquals(RunnerCommandResult.Accepted, result)
        assertTrue(routing.state.value.phase.isBusy)
        assertEquals(RunnerPhase.Preparing, routing.state.value.phase)
        assertEquals("exec-sync-1", routing.state.value.activeExecution?.executionId)

        // 后台 collect 调度并收到完成态后，状态正常回落 Idle
        val finished = ExecutionResult.Completed(emptyList())
        privileged.setState(RunnerState(phase = RunnerPhase.Idle, activeExecution = null, latestResult = finished))
        runCurrent()
        assertFalse(routing.state.value.phase.isBusy)
        assertEquals(finished, routing.state.value.latestResult)
    }

    @Test
    fun `start syncs state on Accepted for accessibility backend before collector runs`() = runTest {
        val privileged = ImmediateStateRunnerPort()
        val accessibility = ImmediateStateRunnerPort()
        val routing = RoutingRunnerPort(
            privileged = privileged,
            accessibility = accessibility,
            backendProvider = { RemoteBackend.ACCESSIBILITY },
            scope = backgroundScope,
        )

        val result = routing.start(samplePlan(), "exec-a11y-1")

        assertEquals(RunnerCommandResult.Accepted, result)
        assertTrue(routing.state.value.phase.isBusy)
        assertEquals("exec-a11y-1", routing.state.value.activeExecution?.executionId)
    }

    @Test
    fun `start clears active delegate on Rejected when idle and preserves it when busy`() = runTest {
        val privileged = ImmediateStateRunnerPort()
        val accessibility = ImmediateStateRunnerPort()
        var backend = RemoteBackend.SHIZUKU
        val routing = RoutingRunnerPort(
            privileged = privileged,
            accessibility = accessibility,
            backendProvider = { backend },
            scope = backgroundScope,
        )
        val rejected = RunnerCommandResult.Rejected(uiTextOf(R.string.msg_launch_in_progress))

        // 1) 空闲被拒：同步状态并释放 activeDelegate，随后切换到无障碍后端能正常跟随其状态
        privileged.nextResult = rejected
        assertEquals(rejected, routing.start(samplePlan(), "exec-rej-idle"))
        assertFalse(routing.state.value.phase.isBusy)
        backend = RemoteBackend.ACCESSIBILITY
        val a11yDone = ExecutionResult.Completed(emptyList())
        accessibility.setState(RunnerState(phase = RunnerPhase.Idle, latestResult = a11yDone))
        runCurrent()
        assertEquals(a11yDone, routing.state.value.latestResult)

        // 2) 运行中被拒：同步保留 busy 状态且不清空 activeDelegate，stop() 仍路由到原执行器
        backend = RemoteBackend.SHIZUKU
        privileged.setState(
            RunnerState(
                phase = RunnerPhase.Running,
                activeExecution = ActiveExecution(
                    executionId = "exec-running",
                    runConfigurationId = RunConfigurationId("c1"),
                    currentTaskName = "PetitTest",
                    completedTaskCount = 0,
                    totalTaskCount = 1,
                    taskResults = emptyList(),
                ),
            ),
        )
        assertEquals(rejected, routing.start(samplePlan(), "exec-rej-busy"))
        assertTrue(routing.state.value.phase.isBusy)
        assertEquals(RunnerPhase.Running, routing.state.value.phase)
        backend = RemoteBackend.ACCESSIBILITY
        routing.stop()
        assertEquals(1, privileged.stopCount)
        assertEquals(0, accessibility.stopCount)
    }
}
