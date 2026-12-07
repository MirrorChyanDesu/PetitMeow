package com.aliothmoon.maafw.mcp

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.IBinder
import androidx.core.app.NotificationCompat
import com.aliothmoon.maafw.MainActivity
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.service.SpecialUseFgsGate
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.launch
import org.koin.android.ext.android.inject
import timber.log.Timber

/**
 * 外部 MCP 控制桥专用轻量前台保活服务（`foregroundServiceType="specialUse"`）。
 *
 * 与 `RunForegroundService` 解耦：后者在自动化任务空闲时会自动 `stopNow()`，
 * 而 MCP 调试常发生在任务空闲期（ADB / 局域网客户端远程查询配置或采图），
 * 需独立 FGS 防止退到后台被系统 ProcessManager（如 MIUI Adj=905）回收。
 * 若系统拒绝启动 FGS（Android 14+ 后台限制或 appop 拒绝），立即降级通知
 * [McpServerManager] 在前台进程内继续运行，绝不崩溃。
 */
class McpControlBridgeService : Service() {

    private val serverManager: McpServerManager by inject()
    private val settingsStore: McpSettingsStore by inject()

    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private var observeJob: Job? = null
    private var channelReady = false
    private var foregroundDenied = false

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        ensureChannel()
        val initial = serverManager.runtimeState.value
        // 必须先调用 startForeground 再判终态，规避 ForegroundServiceDidNotStartInTimeException
        if (!startAsForeground(buildNotification(initial))) return
        if (!shouldStayAlive(initial)) {
            stopNow()
            return
        }
        observeState()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP_MCP) {
            Timber.i("McpControlBridgeService: stop action clicked from notification")
            serverManager.emergencyStop()
            stopNow()
            return START_NOT_STICKY
        }
        if (foregroundDenied) return START_NOT_STICKY

        val snapshot = serverManager.runtimeState.value
        if (!startAsForeground(buildNotification(snapshot))) {
            return START_NOT_STICKY
        }
        if (!shouldStayAlive(snapshot)) {
            stopNow()
        } else {
            observeState()
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        observeJob = null
        serviceScope.cancel()
        if (!foregroundDenied) {
            serverManager.onForegroundServiceStateChanged(active = false, degraded = false)
        }
        super.onDestroy()
    }

    private fun shouldStayAlive(state: McpRuntimeState): Boolean =
        state.running || settingsStore.current().enabled

    private fun observeState() {
        if (observeJob?.isActive == true) return
        observeJob = serviceScope.launch {
            serverManager.runtimeState.collectLatest { state ->
                if (!shouldStayAlive(state)) {
                    stopNow()
                    return@collectLatest
                }
                val notification = buildNotification(state)
                runCatching { notificationManager.notify(NOTIFICATION_ID, notification) }
                    .onFailure { Timber.w(it, "McpControlBridgeService: notify update failed") }
            }
        }
    }

    private fun startAsForeground(notification: Notification): Boolean {
        return try {
            SpecialUseFgsGate.startForeground(
                service = this,
                id = NOTIFICATION_ID,
                notification = notification,
                includeMediaProjection = false,
            )
            serverManager.onForegroundServiceStateChanged(active = true, degraded = false)
            true
        } catch (e: RuntimeException) {
            // Android 12+/14+ 后台拉起限制（ForegroundServiceStartNotAllowedException）或 appop 拒绝
            Timber.w(e, "McpControlBridgeService: startForeground denied, degrading to foreground-only")
            foregroundDenied = true
            serverManager.onForegroundServiceStateChanged(active = false, degraded = true)
            stopSelf()
            false
        }
    }

    private fun stopNow() {
        runCatching { stopForeground(STOP_FOREGROUND_REMOVE) }
        stopSelf()
    }

    private fun ensureChannel() {
        if (channelReady) return
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.mcp_notification_channel_name),
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = getString(R.string.mcp_notification_channel_desc)
            setShowBadge(false)
        }
        notificationManager.createNotificationChannel(channel)
        channelReady = true
    }

    private fun buildNotification(state: McpRuntimeState): Notification {
        val text = if (state.lanOptIn) {
            getString(R.string.mcp_notification_body_lan, state.port)
        } else {
            getString(R.string.mcp_notification_body_loopback, state.port)
        }
        val stopIntent = Intent(this, McpControlBridgeService::class.java).apply {
            action = ACTION_STOP_MCP
        }
        val stopPendingIntent = PendingIntent.getService(
            this,
            REQUEST_CODE_STOP,
            stopIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPendingIntent = PendingIntent.getActivity(
            this,
            REQUEST_CODE_OPEN,
            openIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )

        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(getString(R.string.mcp_notification_title))
            .setContentText(text)
            .setContentIntent(openPendingIntent)
            .setOngoing(true)
            .setSilent(true)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .addAction(
                0,
                getString(R.string.mcp_notification_action_stop),
                stopPendingIntent,
            )
            .build()
    }

    private val notificationManager: NotificationManager
        get() = getSystemService(NOTIFICATION_SERVICE) as NotificationManager

    companion object {
        const val ACTION_STOP_MCP: String = "com.aliothmoon.maafw.mcp.ACTION_STOP_MCP"
        private const val CHANNEL_ID = "mcp_control_bridge"

        /** 与 `RunForegroundService`（1001..1120）隔开，避免通知 ID 覆盖。 */
        private const val NOTIFICATION_ID = 1201
        private const val REQUEST_CODE_OPEN = 12010
        private const val REQUEST_CODE_STOP = 12011

        /**
         * 尝试启动保活前台服务；返回 `true` 表示请求已投递，`false` 表示被策略拒绝需降级。
         */
        fun start(context: Context): Boolean {
            if (SpecialUseFgsGate.isDenied(context)) {
                Timber.w("McpControlBridgeService: specialUse appop denied, skip FGS")
                return false
            }
            return runCatching {
                context.startForegroundService(
                    Intent(context, McpControlBridgeService::class.java),
                )
                true
            }.onFailure { err ->
                Timber.w(err, "McpControlBridgeService: startForegroundService rejected")
            }.getOrDefault(false)
        }

        fun stop(context: Context) {
            runCatching {
                context.stopService(Intent(context, McpControlBridgeService::class.java))
            }.onFailure { err ->
                Timber.w(err, "McpControlBridgeService: stopService failed")
            }
        }
    }
}

/** [McpForegroundBridge] 的 Android 实现。 */
class AndroidMcpForegroundBridge(context: Context) : McpForegroundBridge {
    private val appContext = context.applicationContext

    override fun startForeground(): Boolean = McpControlBridgeService.start(appContext)

    override fun stopForeground() {
        McpControlBridgeService.stop(appContext)
    }
}
