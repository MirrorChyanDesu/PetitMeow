package com.aliothmoon.maafw.runner

import android.content.Context
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.accessibility.AccessibilityControllerBridge
import com.aliothmoon.maafw.accessibility.CustomControllerNative
import com.aliothmoon.maafw.accessibility.ScreenCaptureSession
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.i18n.UiText
import com.aliothmoon.maafw.i18n.uiTextFromFramework
import com.aliothmoon.maafw.i18n.uiTextOf
import com.aliothmoon.maafw.maa.MaaAgentClientLibrary
import com.aliothmoon.maafw.maa.MaaAgentClientLoader
import com.aliothmoon.maafw.maa.MaaFrameworkLibrary
import com.aliothmoon.maafw.maa.MaaFrameworkLoader
import com.aliothmoon.maafw.maa.MaaGlobalOption
import com.aliothmoon.maafw.maa.MaaLoggingLevel
import com.aliothmoon.maafw.maa.MaaStatus
import com.aliothmoon.maafw.project.PiInstaller
import com.aliothmoon.maafw.remote.AgentLaunchException
import com.aliothmoon.maafw.remote.AgentLaunchRequest
import com.aliothmoon.maafw.remote.AgentRuntimeDescriptor
import com.aliothmoon.maafw.remote.AgentRuntimeEntry
import com.aliothmoon.maafw.remote.AgentSession
import com.aliothmoon.maafw.remote.ExecAgentHost
import com.aliothmoon.maafw.service.AccessibilityHelperService
import com.aliothmoon.maafw.service.RunForegroundService
import com.sun.jna.Memory
import com.sun.jna.Pointer
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonArray
import timber.log.Timber
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/**
 * App 进程内无障碍 + MediaProjection 执行器（[RunnerPort] 实现）。
 *
 * 100% 复用 MaaFramework、PP-OCRv6、`overrides/` 三层资源包与 `location: nativeLibs` C++ Agent
 * （`libpetit_agent.so`）。
 * 关键差异：
 * - 普通 App 进程无权写 `/data/local/tmp`，加载前必须将 `jna.tmpdir` 设为 `context.cacheDir`。
 * - 仅支持前台主屏模式；若用户停留在后台虚拟屏选项，本轮自动回退为前台模式并记日志提示。
 * - 通过 `libcustom_controller.so` 的 C++ `MaaCustomControllerCallbacks` 桥接截图与无障碍手势，
 *   避免逐帧截图走 JNA Callback 开销。
 */
class LocalAccessibilityRunnerPort(
    context: Context,
    private val installer: PiInstaller,
    private val runMode: () -> RunMode,
    private val debugMode: () -> Boolean,
    private val saveOnError: () -> Boolean,
) : RunnerPort {

    private val appContext = context.applicationContext
    private val apkPath = appContext.applicationInfo.sourceDir
    private val nativeLibraryDir = appContext.applicationInfo.nativeLibraryDir

    private val _state = MutableStateFlow(RunnerState())
    override val state: StateFlow<RunnerState> = _state.asStateFlow()

    private val _events = MutableSharedFlow<RunnerEventEnvelope>(
        extraBufferCapacity = 256,
        onBufferOverflow = BufferOverflow.DROP_OLDEST,
    )
    override val events: Flow<RunnerEventEnvelope> = _events.asSharedFlow()

    private val worker = Executors.newSingleThreadExecutor { r ->
        Thread(r, "local-accessibility-runner").apply { isDaemon = true }
    }

    private val lifecycleLock = Any()
    private var activeTasker: Pointer? = null
    private val stopRequested = AtomicBoolean(false)

    private val currentExecutionId = AtomicReference<String?>(null)
    private val currentTaskLabel = AtomicReference<String?>(null)

    private val agentRuntimes: List<AgentRuntimeEntry> by lazy {
        runCatching { AgentRuntimeDescriptor.readFromApk(apkPath)?.runtimes }
            .onFailure { Timber.w(it, "Failed to read agent runtime descriptor") }
            .getOrNull()
            .orEmpty()
    }

    private fun agentName(index: Int): String? = agentRuntimes.getOrNull(index)?.name

    override suspend fun start(plan: RunPlan, executionId: String): RunnerCommandResult {
        if (_state.value.phase.isBusy) {
            return RunnerCommandResult.Rejected(uiTextOf(R.string.msg_reject_already_running))
        }
        if (!AccessibilityHelperService.isConnected.value) {
            return RunnerCommandResult.Rejected(uiTextOf(R.string.msg_backend_accessibility_not_enabled))
        }
        if (!ScreenCaptureSession.hasPermission()) {
            return RunnerCommandResult.Rejected(uiTextOf(R.string.msg_backend_accessibility_capture_denied))
        }

        val piRoot = runCatching { withContext(MaaDispatchers.IO) { installer.installedDir() } }
            .getOrElse {
                return RunnerCommandResult.Rejected(uiTextFromFramework(it.message ?: it.javaClass.simpleName), it)
            }

        stopRequested.set(false)
        currentExecutionId.set(executionId)
        currentTaskLabel.set(null)
        _state.value = RunnerState(
            phase = RunnerPhase.Preparing,
            activeExecution = ActiveExecution(
                executionId = executionId,
                runConfigurationId = plan.runConfigurationId,
                currentTaskName = null,
                completedTaskCount = 0,
                totalTaskCount = plan.tasks.size,
                taskResults = emptyList(),
                taskLabels = plan.taskLabelMap(),
            ),
            latestResult = null,
        )

        if (runMode() == RunMode.BACKGROUND) {
            emit(
                executionId,
                null,
                RunnerEvent.Log("Accessibility backend supports foreground mode only; falling back to foreground display."),
            )
        }

        return try {
            // Android 14-16 要求在 getMediaProjection() 前激活带 mediaProjection 类型的 FGS
            RunForegroundService.start(appContext)
            waitForMediaProjectionFgs()
            val safeInsets = PetitAgentEnv.readForegroundSafeInsets(appContext)
            val isDebug = debugMode()
            val isSaveOnError = saveOnError()
            worker.execute {
                executeOnWorker(plan, executionId, piRoot, safeInsets, isDebug, isSaveOnError)
            }
            RunnerCommandResult.Accepted
        } catch (cancel: CancellationException) {
            finishRun(executionId, ExecutionResult.Cancelled(emptyList()))
            throw cancel
        } catch (t: Throwable) {
            val reason = uiTextFromFramework(t.message ?: t.javaClass.simpleName)
            finishRun(executionId, ExecutionResult.Failed(reason))
            RunnerCommandResult.Rejected(reason, t)
        }
    }

    override suspend fun stop(): RunnerCommandResult {
        if (!_state.value.phase.isBusy) {
            return RunnerCommandResult.Accepted
        }
        stopRequested.set(true)
        _state.update { it.copy(phase = RunnerPhase.Stopping) }
        // 立刻抬起并取消所有活跃无障碍笔画，防止卡死长按
        AccessibilityHelperService.cancelActiveGestures()
        withContext(MaaDispatchers.IO) {
            val lib = MaaFrameworkLoader.library
            val tsk = synchronized(lifecycleLock) { activeTasker }
            if (lib != null && tsk != null) {
                runCatching { lib.MaaTaskerPostStop(tsk) }
                    .onFailure { Timber.w(it, "LocalAccessibilityRunnerPort: MaaTaskerPostStop failed") }
            }
        }
        return RunnerCommandResult.Accepted
    }

    private suspend fun waitForMediaProjectionFgs() {
        val deadline = System.currentTimeMillis() + FGS_READY_TIMEOUT_MS
        while (!RunForegroundService.isMediaProjectionActive && System.currentTimeMillis() < deadline) {
            delay(30L)
        }
    }

    private fun executeOnWorker(
        plan: RunPlan,
        executionId: String,
        piRoot: File,
        safeInsets: PetitAgentEnv.SafeInsets,
        debug: Boolean,
        saveOnError: Boolean,
    ) {
        var resource: Pointer? = null
        var controller: Pointer? = null
        var controllerAddr = 0L
        var tasker: Pointer? = null
        val activeAgents = mutableListOf<Pair<Pointer, AgentSession>>()
        val taskLabels = plan.taskLabelMap()
        val taskResults = mutableListOf<TaskResult>()

        val sink = MaaFrameworkLibrary.MaaEventCallback { _, message, details, _ ->
            val msg = message.orEmpty()
            val det = details.orEmpty()
            val event = when {
                msg.isEmpty() -> RunnerEvent.MalformedCallback(det)
                else -> FocusParser.parse(msg, det)?.let { RunnerEvent.Focus(it, det) }
                    ?: RunnerEvent.Callback(msg, det)
            }
            emit(executionId, currentTaskLabel.get(), event)
        }

        var finalResult: ExecutionResult = ExecutionResult.Failed(uiTextOf(R.string.msg_fail_default))
        try {
            val jnaTmp = File(appContext.cacheDir, "jna-tmp").apply { mkdirs() }
            MaaFrameworkLoader.configureTmpDir(jnaTmp.absolutePath)
            val lib = MaaFrameworkLoader.library
            if (lib == null) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.FRAMEWORK_NOT_LOADED))
                return
            }

            applyGlobalOptions(lib, AppPaths.LOG_DIR.absolutePath, debug, saveOnError)

            resource = lib.MaaResourceCreate()
            if (resource == null) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.RESOURCE_CREATE))
                return
            }
            lib.MaaResourceAddSink(resource, sink, null)

            val basePaths = plan.resourceBundlePaths().map { File(piRoot, it).absolutePath }
            val bundlePaths = PetitAgentEnv.appendOverridesLayer(piRoot, basePaths)
            for (path in bundlePaths) {
                if (stopRequested.get()) {
                    finalResult = ExecutionResult.Cancelled(emptyList())
                    return
                }
                val id = lib.MaaResourcePostBundle(resource, path)
                if (id == INVALID_ID || lib.MaaResourceWait(resource, id) != MaaStatus.SUCCEEDED) {
                    Timber.e("LocalAccessibilityRunnerPort: resource load failed: %s", path)
                    finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.RESOURCE_LOAD))
                    return
                }
            }

            if (plan.agents.isNotEmpty()) {
                val agentLib = MaaAgentClientLoader.library
                if (agentLib == null) {
                    finalResult = ExecutionResult.Failed(uiTextOf(R.string.msg_fail_agent_launch_any))
                    return
                }
                val petitEnv = PetitAgentEnv.build(
                    backend = RemoteBackend.ACCESSIBILITY,
                    runMode = RunMode.FOREGROUND,
                    piRoot = piRoot,
                    foregroundSafeInsets = safeInsets,
                )
                val mergedEnv = buildMap {
                    put(PiAgentEnv.USER_DATA_DIR_KEY, piRoot.absolutePath)
                    putAll(plan.piEnv)
                    putAll(petitEnv)
                }
                val host = ExecAgentHost(
                    onOutput = { line, fromStderr ->
                        emit(executionId, currentTaskLabel.get(), RunnerEvent.AgentOutput(line, fromStderr))
                    },
                    onExit = { exit ->
                        emit(
                            executionId,
                            currentTaskLabel.get(),
                            RunnerEvent.AgentExited(
                                index = exit.index,
                                exec = exit.executable,
                                exitCode = exit.exitCode,
                                crashReport = exit.crashReport,
                                name = agentName(exit.index),
                            ),
                        )
                    },
                )
                for ((index, agent) in plan.agents.withIndex()) {
                    val client = agentLib.MaaAgentClientCreateTcp(0)
                    if (client == null || agentLib.MaaAgentClientBindResource(client, resource).toInt() == 0) {
                        client?.let(agentLib::MaaAgentClientDestroy)
                        finalResult = ExecutionResult.Failed(agentFailureText(index))
                        return
                    }
                    val identifier = readIdentifier(lib, agentLib, client)
                    if (identifier == null) {
                        agentLib.MaaAgentClientDestroy(client)
                        finalResult = ExecutionResult.Failed(agentFailureText(index))
                        return
                    }
                    val session = try {
                        host.launch(
                            AgentLaunchRequest(
                                index = index,
                                agent = AgentPayload(agent.childExec, agent.childArgs),
                                identifier = identifier,
                                apkPath = apkPath,
                                nativeLibraryDir = nativeLibraryDir,
                                workingDir = piRoot.absolutePath,
                                piEnv = mergedEnv,
                            ),
                        )
                    } catch (e: AgentLaunchException) {
                        Timber.e(e, "LocalAccessibilityRunnerPort: agent[%d] launch failed", index)
                        agentLib.MaaAgentClientDestroy(client)
                        finalResult = ExecutionResult.Failed(agentFailureText(index))
                        return
                    }
                    val connected = awaitAgentConnect(agentLib, client, session)
                    if (!connected) {
                        runCatching { session.close() }
                        agentLib.MaaAgentClientDestroy(client)
                        finalResult = if (stopRequested.get()) {
                            ExecutionResult.Cancelled(emptyList())
                        } else {
                            ExecutionResult.Failed(agentFailureText(index))
                        }
                        return
                    }
                    agentLib.MaaAgentClientSetTimeout(client, AGENT_REQUEST_TIMEOUT_MS)
                    activeAgents += client to session
                    emit(
                        executionId,
                        currentTaskLabel.get(),
                        RunnerEvent.AgentConnected(index, plan.agents.size, session.executable, agentName(index)),
                    )
                }
            }

            if (!CustomControllerNative.loaded) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.CONTROLLER_CREATE))
                return
            }
            val bridge = AccessibilityControllerBridge(appContext)
            controllerAddr = CustomControllerNative.createController(bridge)
            if (controllerAddr == 0L) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.CONTROLLER_CREATE))
                return
            }
            controller = Pointer(controllerAddr)
            lib.MaaControllerAddSink(controller, sink, null)
            val connId = lib.MaaControllerPostConnection(controller)
            if (connId == INVALID_ID || lib.MaaControllerWait(controller, connId) != MaaStatus.SUCCEEDED) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.CONTROLLER_CONNECT))
                return
            }

            tasker = lib.MaaTaskerCreate()
            if (tasker == null) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.TASKER_CREATE))
                return
            }
            lib.MaaTaskerAddSink(tasker, sink, null)
            lib.MaaTaskerAddContextSink(tasker, sink, null)
            if (lib.MaaTaskerBindResource(tasker, resource).toInt() == 0 ||
                lib.MaaTaskerBindController(tasker, controller).toInt() == 0 ||
                lib.MaaTaskerInited(tasker).toInt() == 0
            ) {
                finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.TASKER_BIND))
                return
            }
            synchronized(lifecycleLock) { activeTasker = tasker }

            val agentLib = MaaAgentClientLoader.library
            if (agentLib != null) {
                for ((client, _) in activeAgents) {
                    val ok = agentLib.MaaAgentClientRegisterResourceSink(client, resource).toInt() != 0 &&
                        agentLib.MaaAgentClientRegisterControllerSink(client, controller).toInt() != 0 &&
                        agentLib.MaaAgentClientRegisterTaskerSink(client, tasker).toInt() != 0
                    if (!ok) {
                        finalResult = ExecutionResult.Failed(prepareFailureText(PrepareFailureCode.AGENT_SINKS))
                        return
                    }
                }
            }

            _state.update { current ->
                if (current.activeExecution?.executionId == executionId && current.phase == RunnerPhase.Preparing) {
                    current.copy(phase = RunnerPhase.Running)
                } else {
                    current
                }
            }

            var anyFailed = false
            var cancelled = false
            for ((index, task) in plan.tasks.withIndex()) {
                if (stopRequested.get()) {
                    lib.MaaTaskerPostStop(tasker)
                    cancelled = true
                    break
                }
                val label = taskLabels[task.taskName]?.takeIf(String::isNotBlank) ?: task.taskName
                currentTaskLabel.set(label)
                updateExecution(executionId) {
                    it.copy(currentTaskName = task.taskName, totalTaskCount = plan.tasks.size)
                }
                emit(executionId, label, RunnerEvent.Progress(task.taskName, index, plan.tasks.size))

                val overrides = JsonArray(task.pipelineOverrides).toString()
                val taskId = lib.MaaTaskerPostTask(tasker, task.entry, overrides)
                if (taskId == INVALID_ID) {
                    anyFailed = true
                    val stopped = stopRequested.get()
                    val result = TaskResult(task.taskName, false, "PostTask rejected")
                    taskResults += result
                    updateExecution(executionId) { it.copy(completedTaskCount = taskResults.size, taskResults = taskResults.toList()) }
                    emit(executionId, label, RunnerEvent.TaskFinished(index, success = false, cancelled = stopped))
                    if (stopped) {
                        cancelled = true
                        break
                    }
                    continue
                }

                val status = lib.MaaTaskerWait(tasker, taskId)
                if (activeAgents.isNotEmpty()) {
                    runCatching { Thread.sleep(15L) }
                    activeAgents.forEach { (_, session) -> runCatching { session.flushOutput() } }
                }
                val success = status == MaaStatus.SUCCEEDED
                if (!success) anyFailed = true
                val stopped = !success && stopRequested.get()
                val statusMsg = when (status) {
                    MaaStatus.SUCCEEDED -> "succeeded"
                    MaaStatus.FAILED -> "failed"
                    else -> "status=$status"
                }
                val result = TaskResult(task.taskName, success, statusMsg)
                taskResults += result
                updateExecution(executionId) { it.copy(completedTaskCount = taskResults.size, taskResults = taskResults.toList()) }
                emit(executionId, label, RunnerEvent.TaskFinished(index, success = success, cancelled = stopped))

                if (stopRequested.get() || lib.MaaTaskerStopping(tasker).toInt() != 0) {
                    cancelled = true
                    break
                }
            }

            finalResult = when {
                cancelled -> ExecutionResult.Cancelled(taskResults.toList())
                anyFailed -> ExecutionResult.CompletedWithFailures(taskResults.toList())
                else -> ExecutionResult.Completed(taskResults.toList())
            }
        } catch (t: Throwable) {
            Timber.e(t, "LocalAccessibilityRunnerPort: execution error")
            finalResult = ExecutionResult.Failed(
                uiTextFromFramework(t.message ?: t.javaClass.simpleName),
                taskResults.toList(),
            )
        } finally {
            AccessibilityHelperService.cancelActiveGestures()
            val lib = MaaFrameworkLoader.library
            val agentLib = MaaAgentClientLoader.library

            synchronized(lifecycleLock) { activeTasker = null }
            activeAgents.forEach { (_, session) -> runCatching { session.flushOutput() } }
            // 必须先断开并销毁 agent（它们会对已登记的 resource/controller/tasker 执行 remove_sink）
            activeAgents.forEach { (client, session) ->
                if (agentLib != null) {
                    runCatching { agentLib.MaaAgentClientDisconnect(client) }
                    runCatching { agentLib.MaaAgentClientDestroy(client) }
                }
                runCatching { session.close() }
            }
            if (lib != null && tasker != null) {
                runCatching { lib.MaaTaskerDestroy(tasker) }
            }
            if (lib != null && controller != null) {
                runCatching { lib.MaaControllerDestroy(controller) }
            }
            if (controllerAddr != 0L) {
                CustomControllerNative.releaseControllerContext(controllerAddr)
            }
            if (lib != null && resource != null) {
                runCatching { lib.MaaResourceDestroy(resource) }
            }
            // 保留 MediaProjection 授权会话还是释放：停止任务后释放 VirtualDisplay/ImageReader 避免后台耗电
            ScreenCaptureSession.stopCapture(clearConsent = false)
            currentTaskLabel.set(null)
            currentExecutionId.set(null)
            stopRequested.set(false)
            finishRun(executionId, finalResult)
        }
    }

    private fun awaitAgentConnect(
        agentLib: MaaAgentClientLibrary,
        client: Pointer,
        session: AgentSession,
    ): Boolean {
        agentLib.MaaAgentClientSetTimeout(client, AGENT_CONNECT_STEP_MS)
        val deadline = System.currentTimeMillis() + AGENT_CONNECT_TIMEOUT_MS
        while (System.currentTimeMillis() < deadline) {
            if (stopRequested.get() || !session.isAlive()) return false
            if (agentLib.MaaAgentClientConnect(client).toInt() != 0) return true
            try {
                Thread.sleep(AGENT_CONNECT_POLL_MS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                return false
            }
        }
        return false
    }

    private fun readIdentifier(
        lib: MaaFrameworkLibrary,
        agentLib: MaaAgentClientLibrary,
        client: Pointer,
    ): String? {
        val buf = lib.MaaStringBufferCreate() ?: return null
        return try {
            if (agentLib.MaaAgentClientIdentifier(client, buf).toInt() == 0) {
                null
            } else {
                lib.MaaStringBufferGet(buf)?.takeIf(String::isNotEmpty)
            }
        } finally {
            lib.MaaStringBufferDestroy(buf)
        }
    }

    private fun applyGlobalOptions(
        lib: MaaFrameworkLibrary,
        logDir: String,
        debug: Boolean,
        saveOnError: Boolean,
    ) {
        val bytes = logDir.toByteArray(Charsets.UTF_8)
        val strMem = Memory(bytes.size.toLong().coerceAtLeast(1L)).apply {
            if (bytes.isNotEmpty()) write(0, bytes, 0, bytes.size)
        }
        lib.MaaGlobalSetOption(MaaGlobalOption.LOG_DIR, strMem, bytes.size.toLong())

        val intMem = Memory(4L).apply {
            setInt(0, if (debug) MaaLoggingLevel.INFO else MaaLoggingLevel.ERROR)
        }
        lib.MaaGlobalSetOption(MaaGlobalOption.STDOUT_LEVEL, intMem, 4L)

        val debugMem = Memory(1L).apply { setByte(0, if (debug) 1 else 0) }
        lib.MaaGlobalSetOption(MaaGlobalOption.DEBUG_MODE, debugMem, 1L)

        val saveErrMem = Memory(1L).apply { setByte(0, if (saveOnError) 1 else 0) }
        lib.MaaGlobalSetOption(MaaGlobalOption.SAVE_ON_ERROR, saveErrMem, 1L)
    }

    private fun agentFailureText(index: Int): UiText {
        val entry = agentRuntimes.getOrNull(index)
        return uiTextOf(R.string.msg_fail_agent_launch, agentLabel(entry?.name, entry?.executable.orEmpty(), index))
    }

    private inline fun updateExecution(
        executionId: String,
        crossinline transform: (ActiveExecution) -> ActiveExecution,
    ) {
        _state.update { current ->
            val active = current.activeExecution ?: return@update current
            if (active.executionId != executionId) return@update current
            current.copy(activeExecution = transform(active))
        }
    }

    private fun finishRun(executionId: String, result: ExecutionResult) {
        emit(executionId, currentTaskLabel.get(), RunnerEvent.ExecutionFinished(result))
        _state.update { current ->
            if (current.activeExecution?.executionId != executionId) return@update current
            RunnerState(phase = RunnerPhase.Idle, latestResult = result)
        }
    }

    private fun emit(executionId: String, taskLabel: String?, event: RunnerEvent) {
        _events.tryEmit(RunnerEventEnvelope(executionId, taskLabel, event))
    }

    companion object {
        private const val INVALID_ID = 0L
        private const val FGS_READY_TIMEOUT_MS = 2_000L
        private const val AGENT_CONNECT_TIMEOUT_MS = 30_000L
        private const val AGENT_CONNECT_STEP_MS = 1_500L
        private const val AGENT_CONNECT_POLL_MS = 100L
        private const val AGENT_REQUEST_TIMEOUT_MS = -1L
    }
}
