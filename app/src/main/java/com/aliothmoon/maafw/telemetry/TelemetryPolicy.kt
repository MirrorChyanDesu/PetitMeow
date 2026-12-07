package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.domain.TelemetryDefinition
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.update.UpdateChannel
import io.sentry.Breadcrumb
import io.sentry.ISpan
import io.sentry.NoOpSpan
import io.sentry.Sentry
import io.sentry.SentryAttributes
import io.sentry.SentryEvent
import io.sentry.SentryLogLevel
import io.sentry.SentryOptions
import io.sentry.android.core.SentryAndroid
import io.sentry.logger.SentryLogParameters
import io.sentry.protocol.User
import android.content.Context

/** 已通过默认关闭开关与 DSN 合法性门禁的活跃遥测配置 */
internal data class ActiveTelemetry(
    val dsn: String,
    val tracing: Boolean,
    val tracesSampleRate: Double,
    val appName: String,
    val appVersion: String,
    val environment: String,
) {
    /** 本项目强制零截图、零附件策略，不受 PI `failure_attachments_sample_rate` 影响 */
    val failureAttachmentsEnabled: Boolean = false
    val sendDefaultPii: Boolean = false
    val attachScreenshot: Boolean = false
    val attachViewHierarchy: Boolean = false
}

/** 遥测准入与 DSN 校验规则（纯 Kotlin，便于 JVM 单测） */
internal object TelemetryPolicy {

    /** 仅允许 HTTPS 标准 Sentry / 自建 GlitchTip DSN（禁止任意外链与明文 HTTP） */
    private val VALID_DSN_RE = Regex("""^https://[0-9a-fA-F]+@[A-Za-z0-9._-]+(?::\d+)?/\d+$""")
    private val NUMERIC_VERSION_RE = Regex("""^\d+\.\d+""")
    private const val DEFAULT_APP_VERSION = "0.0.0"

    fun isValidDsn(dsn: String?): Boolean =
        dsn != null && VALID_DSN_RE.matches(dsn.trim())

    fun isDeclared(definition: TelemetryDefinition?): Boolean =
        isValidDsn(definition?.dsn)

    /**
     * 决定当前是否应当初始化 Sentry：
     * - 设置未读盘前返回 null，避免绕过用户关闭态；
     * - 默认关闭（enabled == false）返回 null；
     * - PI 未声明或 DSN 非法返回 null。
     */
    fun resolveActive(
        project: ProjectState,
        settingsLoaded: Boolean,
        enabled: Boolean,
        channel: UpdateChannel,
        buildProjectVersion: String,
    ): ActiveTelemetry? {
        if (!settingsLoaded || !enabled) return null
        val definition = (project as? ProjectState.Ready)?.definition ?: return null
        val telemetry = definition.telemetry ?: return null
        val dsn = telemetry.dsn.trim()
        if (!isValidDsn(dsn)) return null

        val effectiveTracesRate = if (telemetry.tracing) {
            telemetry.tracesSampleRate.coerceIn(0.0, 1.0)
        } else {
            0.0
        }
        return ActiveTelemetry(
            dsn = dsn,
            tracing = telemetry.tracing && effectiveTracesRate > 0.0,
            tracesSampleRate = effectiveTracesRate,
            appName = definition.name,
            appVersion = telemetryAppVersion(definition.version, buildProjectVersion),
            environment = telemetry.environment?.takeIf(String::isNotBlank) ?: channel.name.lowercase(),
        )
    }

    fun telemetryAppVersion(piVersion: String?, buildVersion: String): String = when {
        buildVersion.isBlank() -> piVersion?.takeIf(String::isNotBlank) ?: DEFAULT_APP_VERSION
        piVersion?.startsWith("v", ignoreCase = true) == true && NUMERIC_VERSION_RE.containsMatchIn(buildVersion) ->
            "v$buildVersion"
        else -> buildVersion
    }
}

/** Sentry SDK 运行时抽象，便于单测验证未开启时不 init、关闭时立即 close */
internal interface TelemetryRuntime {
    fun init(
        telemetry: ActiveTelemetry,
        release: String,
        appVersion: String,
        buildType: String,
        secretsProvider: () -> List<String>,
    )

    fun endSessionAndClose()
    fun startTransaction(name: String, op: String): ISpan
    fun setTag(key: String, value: String)
    fun addBreadcrumb(breadcrumb: Breadcrumb)
    fun captureEvent(event: SentryEvent): String
    fun captureLog(level: SentryLogLevel, attributes: Map<String, Any>, body: String)
}

internal class SentryTelemetryRuntime(
    private val context: Context,
) : TelemetryRuntime {

    private val hardware by lazy { TelemetryHardware.collect(context) }

    override fun init(
        telemetry: ActiveTelemetry,
        release: String,
        appVersion: String,
        buildType: String,
        secretsProvider: () -> List<String>,
    ) {
        SentryAndroid.init(context) { options ->
            options.dsn = telemetry.dsn
            options.environment = telemetry.environment
            options.release = release
            options.tracesSampleRate = telemetry.tracesSampleRate
            options.maxBreadcrumbs = MAX_BREADCRUMBS

            // 强制零 PII、零截图、零视图树
            options.isSendDefaultPii = false
            options.isAttachScreenshot = false
            options.isAttachViewHierarchy = false
            options.isEnableUserInteractionBreadcrumbs = false
            options.isEnableUserInteractionTracing = false
            options.isEnableAutoActivityLifecycleTracing = false

            // 保留崩溃、ANR、原生 tombstone 与基础界面生命周期面包屑
            options.isEnableAutoSessionTracking = true
            options.isAnrEnabled = true
            options.isAttachAnrThreadDump = true
            options.isTombstoneEnabled = true
            options.isEnableActivityLifecycleBreadcrumbs = true

            // Sentry Logs 仅承载任务失败脱敏尾部日志；GlitchTip 会忽略未知信封项并读取 event.contexts / extras / breadcrumbs
            options.logs.isEnabled = true
            options.logs.beforeSend = SentryOptions.Logs.BeforeSendLogCallback { logEvent ->
                TelemetryScrubber.scrubLogEvent(logEvent, secretsProvider()).apply { bindDiagnosticTrace() }
            }

            options.beforeSend = SentryOptions.BeforeSendCallback { event, hint ->
                TelemetryScrubber.stripAttachments(hint)
                TelemetryScrubber.scrubEvent(event, secretsProvider())
            }
            options.beforeBreadcrumb = SentryOptions.BeforeBreadcrumbCallback { breadcrumb, _ ->
                TelemetryScrubber.scrubBreadcrumb(breadcrumb, secretsProvider())
            }
            options.beforeSendTransaction = SentryOptions.BeforeSendTransactionCallback { tx, _ ->
                if (!telemetry.tracing || telemetry.tracesSampleRate <= 0.0) {
                    null
                } else {
                    TelemetryScrubber.scrubTransaction(tx, secretsProvider())
                }
            }
        }
        // 仅在用户主动同意开启后才计算匿名哈希设备 ID
        Sentry.setUser(User().apply { id = TelemetryUserId.get(context) })
        Sentry.setTag("app.name", telemetry.appName)
        Sentry.setTag("app.version", telemetry.appVersion)
        Sentry.setTag("client.version", appVersion)
        Sentry.setTag("client.build_type", buildType)
        Sentry.setTag("telemetry.zero_screenshot", "true")
        Sentry.configureScope { it.setContexts("hardware", hardware) }
    }

    override fun endSessionAndClose() {
        Sentry.endSession()
        Sentry.close()
    }

    override fun startTransaction(name: String, op: String): ISpan =
        runCatching { Sentry.startTransaction(name, op) }.getOrElse { NoOpSpan.getInstance() }

    override fun setTag(key: String, value: String) {
        Sentry.setTag(key, value)
    }

    override fun addBreadcrumb(breadcrumb: Breadcrumb) {
        Sentry.addBreadcrumb(breadcrumb)
    }

    override fun captureEvent(event: SentryEvent): String =
        Sentry.captureEvent(event).toString()

    override fun captureLog(level: SentryLogLevel, attributes: Map<String, Any>, body: String) {
        // 不传 args：防止日志正文中的 % 被解析为格式串
        Sentry.logger().log(
            level,
            SentryLogParameters.create(SentryAttributes.fromMap(attributes)),
            body,
        )
    }

    private companion object {
        const val MAX_BREADCRUMBS = 60
    }
}
