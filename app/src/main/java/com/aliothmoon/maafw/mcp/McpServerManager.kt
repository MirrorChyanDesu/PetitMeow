package com.aliothmoon.maafw.mcp

import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityRegistry
import com.aliothmoon.maafw.capability.PermissionTier
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import timber.log.Timber
import java.io.IOException
import java.net.BindException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/** MCP 控制桥实时运行态，供设置页与前台服务通知栏订阅。 */
data class McpRuntimeState(
    val running: Boolean = false,
    val bindHost: String = McpNetworkUtil.LOOPBACK_HOST,
    val port: Int = McpNetworkUtil.DEFAULT_PORT,
    val lanOptIn: Boolean = false,
    val fgsActive: Boolean = false,
    val fgsDegraded: Boolean = false,
    val lastError: String? = null,
    val lanAddresses: List<String> = emptyList(),
    val requestCount: Long = 0L,
    val allowedTiers: Set<PermissionTier> = setOf(PermissionTier.READ_ONLY),
)

/**
 * 前台保活服务启停抽象：Android 侧委托 [McpControlBridgeService]，JVM 单测可注入替身。
 *
 * [startForeground] 返回 `false` 表示被系统策略或 appop 拒绝，调用方应降级为前台进程内继续运行。
 */
interface McpForegroundBridge {
    fun startForeground(): Boolean
    fun stopForeground()
}

/**
 * 外部 MCP HTTP Server 生命周期编排器。
 *
 * - 监听 [McpSettingsStore.settings]：仅在 `enabled` / `bindHost` / `port` 变化时重启 [McpHttpServer]；
 * - `bearerToken` 轮换与三档权限切换通过 `configProvider` 热生效，不中断监听端口；
 * - 若系统拒绝启动前台保活服务（如 Android 14+ 后台限制），优雅降级为前台继续监听并置 `fgsDegraded = true`。
 */
class McpServerManager(
    private val settingsStore: McpSettingsStore,
    private val registry: CapabilityRegistry,
    private val capabilityContext: CapabilityContext,
    private val appScope: CoroutineScope,
    private val appVersion: String,
    private val foregroundBridge: McpForegroundBridge,
    private val lanAddressProvider: () -> List<String> = McpNetworkUtil::enumerateLanIpv4Addresses,
    private val logInfo: (String) -> Unit = { msg -> Timber.i("%s", msg) },
    private val logWarn: (String, Throwable?) -> Unit = { msg, err ->
        if (err != null) Timber.w(err, "%s", msg) else Timber.w("%s", msg)
    },
) {
    private val started = AtomicBoolean(false)
    private val lifecycleMutex = Mutex()
    private val requestCounter = AtomicLong(0L)
    private val protocolHandler = McpProtocolHandler(registry, capabilityContext)

    @Volatile
    private var activeServer: McpHttpServer? = null

    @Volatile
    private var activeBindHost: String? = null

    @Volatile
    private var activePort: Int = 0

    @Volatile
    private var observeJob: Job? = null

    private val _runtimeState: MutableStateFlow<McpRuntimeState> = MutableStateFlow(
        initialRuntimeState(settingsStore.current()),
    )
    val runtimeState: StateFlow<McpRuntimeState> = _runtimeState.asStateFlow()

    /** 幂等启动配置监听；建议在 Application `postCreate` 中调用一次。 */
    fun setup() {
        if (!started.compareAndSet(false, true)) return
        observeJob = appScope.launch(MaaDispatchers.IO) {
            refreshLanAddressesInternal()
            settingsStore.settings.collect { settings ->
                reconcile(settings)
            }
        }
    }

    /** 立即同步一次当前配置（用于未调用 [setup] 的受控场景或测试）。 */
    suspend fun syncNow() {
        withContext(MaaDispatchers.IO) {
            reconcile(settingsStore.current())
        }
    }

    fun setEnabled(enabled: Boolean) {
        val next = settingsStore.setEnabled(enabled)
        if (!started.get()) {
            appScope.launch(MaaDispatchers.IO) { reconcile(next) }
        }
    }

    fun setPort(port: Int) {
        val next = settingsStore.setPort(port)
        if (!started.get()) {
            appScope.launch(MaaDispatchers.IO) { reconcile(next) }
        }
    }

    fun setLanOptIn(optIn: Boolean) {
        val next = settingsStore.setLanOptIn(optIn)
        if (!started.get()) {
            appScope.launch(MaaDispatchers.IO) { reconcile(next) }
        }
    }

    fun setAllowConfigWrite(allow: Boolean) {
        val next = settingsStore.setAllowConfigWrite(allow)
        _runtimeState.update { it.copy(allowedTiers = next.allowedTiers()) }
    }

    fun setAllowVirtualDisplayControl(allow: Boolean) {
        val next = settingsStore.setAllowVirtualDisplayControl(allow)
        _runtimeState.update { it.copy(allowedTiers = next.allowedTiers()) }
    }

    /** 轮换 256-bit Bearer Token；无需重启监听端口，旧令牌立即 401。 */
    fun rotateToken(): McpSettings {
        val updated = settingsStore.rotateToken()
        logInfo("MCP bearer token rotated: ${McpTokenCodec.maskToken(updated.bearerToken)}")
        return updated
    }

    /**
     * 一键急停：先持久化关闭 `enabled`，并立即中断当前监听套接字与前台服务，
     * 即使外部正在排队 reconcile 也能在毫秒级切断接入。
     */
    fun emergencyStop() {
        val updated = settingsStore.disableImmediately()
        val serverToStop = activeServer
        activeServer = null
        activeBindHost = null
        activePort = 0
        runCatching { serverToStop?.stop() }
        runCatching { foregroundBridge.stopForeground() }
        _runtimeState.update {
            it.copy(
                running = false,
                bindHost = updated.effectiveBindHost(),
                port = updated.port,
                lanOptIn = updated.lanOptIn,
                fgsActive = false,
                fgsDegraded = false,
                lastError = null,
                allowedTiers = updated.allowedTiers(),
            )
        }
        logInfo("MCP emergency stop executed")
    }

    /** 供 UI 主动刷新当前活跃局域网 IPv4 列表。 */
    fun refreshLanAddresses() {
        appScope.launch(MaaDispatchers.IO) {
            refreshLanAddressesInternal()
        }
    }

    /** 由 [McpControlBridgeService] 回调，同步真实 FGS 保活/降级态。 */
    fun onForegroundServiceStateChanged(active: Boolean, degraded: Boolean = false) {
        _runtimeState.update { current ->
            if (!current.running && !active) {
                current.copy(fgsActive = false, fgsDegraded = false)
            } else {
                current.copy(fgsActive = active, fgsDegraded = degraded)
            }
        }
    }

    /** 仅测试或进程清理使用：取消监听并关闭当前服务，不改动持久化 `enabled`。 */
    fun shutdown() {
        observeJob?.cancel()
        observeJob = null
        started.set(false)
        val serverToStop = activeServer
        activeServer = null
        activeBindHost = null
        activePort = 0
        runCatching { serverToStop?.stop() }
        runCatching { foregroundBridge.stopForeground() }
        _runtimeState.update { it.copy(running = false, fgsActive = false, fgsDegraded = false) }
    }

    private suspend fun reconcile(settings: McpSettings) = lifecycleMutex.withLock {
        val targetHost = settings.effectiveBindHost()
        val targetPort = settings.port
        val tiers = settings.allowedTiers()
        val lanAddrs = runCatching { lanAddressProvider() }.getOrDefault(emptyList())

        if (!settings.enabled) {
            stopActiveServerLocked()
            runCatching { foregroundBridge.stopForeground() }
            _runtimeState.value = McpRuntimeState(
                running = false,
                bindHost = targetHost,
                port = targetPort,
                lanOptIn = settings.lanOptIn,
                fgsActive = false,
                fgsDegraded = false,
                lastError = null,
                lanAddresses = lanAddrs,
                requestCount = requestCounter.get(),
                allowedTiers = tiers,
            )
            return@withLock
        }

        val current = activeServer
        if (current != null &&
            current.isRunning &&
            activeBindHost == targetHost &&
            activePort == targetPort
        ) {
            // 仅令牌或权限档变更：零中断热生效
            _runtimeState.update {
                it.copy(
                    lanOptIn = settings.lanOptIn,
                    lanAddresses = lanAddrs,
                    allowedTiers = tiers,
                    lastError = null,
                )
            }
            return@withLock
        }

        stopActiveServerLocked()

        val server = McpHttpServer(
            bindHost = targetHost,
            port = targetPort,
            configProvider = { buildConfigSnapshot(settingsStore.current()) },
            handler = protocolHandler,
            lanAddressProvider = lanAddressProvider,
            onRequestCompleted = {
                val count = requestCounter.incrementAndGet()
                _runtimeState.update { it.copy(requestCount = count) }
            },
            logger = { msg, err -> logWarn(msg, err) },
        )

        try {
            server.start()
        } catch (e: IOException) {
            val rawMsg = if (e is BindException) {
                "Port $targetPort is already in use (${e.message ?: "bind_failed"})"
            } else {
                "Failed to start MCP server on $targetHost:$targetPort (${e.message ?: e.javaClass.simpleName})"
            }
            val safeError = McpTokenCodec.scrubToken(rawMsg, settings.bearerToken)
            logWarn(safeError, e)
            runCatching { foregroundBridge.stopForeground() }
            _runtimeState.value = McpRuntimeState(
                running = false,
                bindHost = targetHost,
                port = targetPort,
                lanOptIn = settings.lanOptIn,
                fgsActive = false,
                fgsDegraded = false,
                lastError = safeError,
                lanAddresses = lanAddrs,
                requestCount = requestCounter.get(),
                allowedTiers = tiers,
            )
            return@withLock
        }

        // 防止 reconcile 启动期间并发触发 emergencyStop() 留下孤儿监听端口
        if (!settingsStore.current().enabled) {
            runCatching { server.stop() }
            runCatching { foregroundBridge.stopForeground() }
            return@withLock
        }

        activeServer = server
        activeBindHost = targetHost
        activePort = server.actualPort

        val fgsRequested = runCatching { foregroundBridge.startForeground() }.getOrDefault(false)
        val fgsDegraded = !fgsRequested
        if (fgsDegraded) {
            logWarn("MCP FGS denied or unavailable; continuing in foreground process", null)
        }
        logInfo(
            "MCP HTTP server started on $targetHost:${server.actualPort} " +
                "(lanOptIn=${settings.lanOptIn}, token=${McpTokenCodec.maskToken(settings.bearerToken)})",
        )

        _runtimeState.value = McpRuntimeState(
            running = true,
            bindHost = targetHost,
            port = server.actualPort,
            lanOptIn = settings.lanOptIn,
            fgsActive = _runtimeState.value.fgsActive && fgsRequested,
            fgsDegraded = fgsDegraded,
            lastError = null,
            lanAddresses = lanAddrs,
            requestCount = requestCounter.get(),
            allowedTiers = tiers,
        )
    }

    private fun stopActiveServerLocked() {
        val old = activeServer ?: return
        activeServer = null
        activeBindHost = null
        activePort = 0
        runCatching { old.stop() }
        logInfo("MCP HTTP server stopped")
    }

    private fun refreshLanAddressesInternal() {
        val addrs = runCatching { lanAddressProvider() }.getOrDefault(emptyList())
        _runtimeState.update { it.copy(lanAddresses = addrs) }
    }

    private fun buildConfigSnapshot(settings: McpSettings): McpConfigSnapshot =
        McpConfigSnapshot(
            version = appVersion,
            port = if (activePort > 0) activePort else settings.port,
            bindHost = settings.effectiveBindHost(),
            lanOptIn = settings.lanOptIn,
            allowedTiers = settings.allowedTiers(),
            bearerToken = settings.bearerToken,
        )

    private fun initialRuntimeState(settings: McpSettings): McpRuntimeState =
        McpRuntimeState(
            running = false,
            bindHost = settings.effectiveBindHost(),
            port = settings.port,
            lanOptIn = settings.lanOptIn,
            allowedTiers = settings.allowedTiers(),
        )
}
