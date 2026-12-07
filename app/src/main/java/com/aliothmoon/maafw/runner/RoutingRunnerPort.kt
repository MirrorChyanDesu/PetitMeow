package com.aliothmoon.maafw.runner

import com.aliothmoon.maafw.domain.RemoteBackend
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.merge
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicReference

/**
 * 按当前所选后端在特权执行器（Shizuku / Root）与 App 进程内无障碍执行器之间路由。
 * 保持 [MaaFrameworkRunnerPort] 与 [LocalAccessibilityRunnerPort] 各自独立且互不干扰。
 */
class RoutingRunnerPort(
    private val privileged: RunnerPort,
    private val accessibility: RunnerPort,
    private val backendProvider: () -> RemoteBackend,
    scope: CoroutineScope,
) : RunnerPort {

    private val activeDelegate = AtomicReference<RunnerPort?>(null)
    private val _state = MutableStateFlow(RunnerState())
    override val state: StateFlow<RunnerState> = _state.asStateFlow()

    override val events: Flow<RunnerEventEnvelope> = merge(privileged.events, accessibility.events)

    init {
        scope.launch {
            privileged.state.collect { s ->
                val current = activeDelegate.get()
                if (current === privileged || (current == null && backendProvider() != RemoteBackend.ACCESSIBILITY)) {
                    _state.value = s
                    if (!s.phase.isBusy && current === privileged) {
                        activeDelegate.compareAndSet(privileged, null)
                    }
                }
            }
        }
        scope.launch {
            accessibility.state.collect { s ->
                val current = activeDelegate.get()
                if (current === accessibility || (current == null && backendProvider() == RemoteBackend.ACCESSIBILITY)) {
                    _state.value = s
                    if (!s.phase.isBusy && current === accessibility) {
                        activeDelegate.compareAndSet(accessibility, null)
                    }
                }
            }
        }
    }

    override suspend fun start(plan: RunPlan, executionId: String): RunnerCommandResult {
        val target = if (backendProvider() == RemoteBackend.ACCESSIBILITY) accessibility else privileged
        activeDelegate.set(target)
        val result = target.start(plan, executionId)
        // 无条件同步底层状态：避免 init 中异步 collect 尚未调度时，调用方紧接 start() 读到旧 Idle 误判 0ms 结束
        val snapshot = target.state.value
        _state.value = snapshot
        if (result is RunnerCommandResult.Rejected && !snapshot.phase.isBusy) {
            activeDelegate.compareAndSet(target, null)
        }
        return result
    }

    override suspend fun stop(): RunnerCommandResult {
        val target = activeDelegate.get()
            ?: if (accessibility.state.value.phase.isBusy) accessibility else privileged
        return target.stop()
    }
}
