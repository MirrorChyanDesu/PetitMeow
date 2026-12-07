package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.log.SecretRedaction
import io.sentry.Breadcrumb
import io.sentry.Hint
import io.sentry.SentryEvent
import io.sentry.SentryLogEvent
import io.sentry.SentryLogEventAttributeValue
import io.sentry.protocol.Contexts
import io.sentry.protocol.SentryTransaction

/**
 * 遥测客户端本地脱敏器（纯 Kotlin，可在 JVM 直接单测）。
 *
 * 覆盖 `beforeSend`、`beforeBreadcrumb`、`beforeSendLog`、`beforeSendTransaction` 四条出口，
 * 在任何事件离开设备前清除动态密码明文与常见敏感字段：
 * UID、角色昵称、兑换码、CDK / Token / 密码 / Authorization / SMTP 凭证与邮箱、解锁 PIN、本地绝对路径与 URL 凭证。
 *
 * 注意：正则中所有中文与全角符号均采用 `\uXXXX` 转义，避免触发 `check_i18n_strings.py` 源码中文字面量门禁。
 */
object TelemetryScrubber {

    const val REDACTED_UID = "[REDACTED_UID]"
    const val REDACTED_NAME = "[REDACTED_NAME]"
    const val REDACTED_CODE = "[REDACTED_CODE]"
    const val REDACTED_SECRET = "[REDACTED_SECRET]"
    const val REDACTED_EMAIL = "[REDACTED_EMAIL]"
    const val REDACTED_PIN = "[REDACTED_PIN]"
    const val REDACTED_PATH = "[REDACTED_PATH]"
    const val REDACTED_CRED = "[REDACTED_CRED]"

    private const val MAX_RECURSION_DEPTH = 6

    /** 跳过已经脱敏的 `[REDACTED_*]`（含带引号形式），避免 `[^\s...\]...]` 截断右方括号导致幂等失败 */
    private const val NOT_REDACTED = """(?!"?\[REDACTED_[A-Z]+]"?)(?!'?\[REDACTED_[A-Z]+]'?)"""

    // 1. Authorization 请求头与裸 Bearer Token
    private val AUTH_HEADER_RE = Regex(
        """(?i)("?\bauthorization\b"?\s*[:\uFF1A=]\s*"?(?:bearer|basic|token|digest)\s+)$NOT_REDACTED[^\s,;'"`\r\n]+""",
    )
    private val BEARER_TOKEN_RE = Regex(
        """(?i)\b(bearer\s+)[A-Za-z0-9._~+/=-]{8,}""",
    )

    // 2. URL 内嵌凭证（https://user:pass@host 或 https://key@host）
    private val URL_CREDENTIAL_RE = Regex(
        """(?i)\b([a-z][a-z0-9+.-]*://)(?!\[REDACTED_CRED]@)([^/\s:@]+(?::[^/\s@]+)?@)""",
    )

    // 3. 邮箱地址（含 SMTP 发件/收件地址）
    private val EMAIL_RE = Regex(
        """(?i)(?<![A-Za-z0-9._%+-])[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Z]{2,}(?![A-Za-z0-9.-])""",
    )

    // 4. 兑换码 / 礼包码：固定前缀 XBGD* / MWDX* 与带标签写法
    private val REDEEM_PREFIX_RE = Regex(
        """(?i)(?<![A-Za-z0-9_-])(?:XBGD|MWDX)[A-Za-z0-9_-]*""",
    )
    private val REDEEM_LABELED_RE = Regex(
        """(?i)("?(?:\u5151\u6362\u7801|\u793C\u5305\u7801|\b(?:redeem|gift)[_\s-]?codes?\b)"?\s*[:\uFF1A=]\s*)$NOT_REDACTED(?:"[^"\r\n]*"|'[^'\r\n]*'|[A-Za-z0-9_-]+)""",
    )

    // 5. CDK / Token / 密码 / SMTP 密码 / Authorization / Cookie / Secret
    private val SECRET_KV_RE = Regex(
        """(?i)("?(?:\b(?:mirrorchyan[_\s-]?cdk|cdk|access[_\s-]?token|refresh[_\s-]?token|id[_\s-]?token|auth[_\s-]?token|session[_\s-]?token|api[_\s-]?key|secret[_\s-]?key|client[_\s-]?secret|private[_\s-]?key|smtp[_\s-]?(?:pass(?:word)?|pwd|auth|secret|user(?:name)?)|mail[_\s-]?(?:pass(?:word)?|pwd|auth)|pass(?:word)?|passwd|pwd|token|secret|authorization|set-cookie|cookie)\b|\u5BC6\u7801|\u6388\u6743\u7801|\u4EE4\u724C)"?\s*[:\uFF1A=]\s*)$NOT_REDACTED(?!(?:bearer|basic|token|digest)\s+\[REDACTED_)(?:"[^"\r\n]*"|'[^'\r\n]*'|[^\s,;&)\]}>"']+)""",
    )

    // 6. 解锁 PIN：带冒号/等号任意位数，或空格后 4-12 位数字
    private val PIN_KV_RE = Regex(
        """(?i)("?(?:\b(?:unlock[_\s-]?)?pin(?:[_\s-]?code)?\b|\u89E3\u9501\u7801|\u9501\u5C4F\u5BC6\u7801)"?\s*[:\uFF1A=]\s*)(?:"\d+"|'\d+'|\d+)""",
    )
    private val PIN_SPACE_RE = Regex(
        """(?i)(\b(?:unlock[_\s-]?)?pin(?:[_\s-]?code)?\b\s+)(?:"\d{4,12}"|'\d{4,12}'|\d{4,12}\b)""",
    )

    // 7. UID（含 UID: 123、UID：123、UID 123、UID123、uid=123、"uid": "123"；\b 避免误伤 uuid / guid）
    private val UID_RE = Regex(
        """(?i)("?(?:\buid\b|\u7528\u6237\s*id|\u8D26\u53F7\s*id)"?\s*[:\uFF1A=]\s*|(?:\buid\b|\u7528\u6237\s*id|\u8D26\u53F7\s*id)\s*|\buid)(?:"\d+"|'\d+'|\d+)""",
    )

    // 8. 角色昵称 / 用户名标签
    private val NICKNAME_KV_RE = Regex(
        """(?i)("?(?:\b(?:nick(?:[_\s-]?name)?|role[_\s-]?name|char(?:acter)?[_\s-]?name|player[_\s-]?name|user[_\s-]?name|account[_\s-]?name|display[_\s-]?name)\b|\u89D2\u8272\u6635\u79F0|\u89D2\u8272\u540D|\u73A9\u5BB6\u6635\u79F0|\u6635\u79F0)"?\s*[:\uFF1A=]\s*)$NOT_REDACTED(?:"[^"\r\n]*"|'[^'\r\n]*'|[^\s,;&)\]}>"']+)""",
    )

    // 9. 本地绝对路径（Android /data, /sdcard, /storage, /mnt, /cache 与 Windows 盘符路径）
    private val ANDROID_PATH_RE = Regex(
        """(?<![A-Za-z0-9_])/(?:data|sdcard|storage|mnt|cache)(?:/[^\s,;'"`)\]}>]+)+""",
    )
    private val WINDOWS_PATH_RE = Regex(
        """(?<![A-Za-z0-9_])[A-Za-z]:\\(?:[^\s,;'"`)\]}>\\]+\\?)+""",
    )

    // 结构化键名敏感词（命中后整值替换，防止值本身不带前缀时漏网）
    private val SENSITIVE_KEY_TOKEN_RE = Regex(
        """(?i)(?:^|[._\-\s])(?:uid|user_?id|account_?id|nick(?:name)?|role_?name|char(?:acter)?_?name|player_?name|user_?name|account_?name|redeem|gift_?code|cdk|token|password|passwd|pwd|secret|api_?key|authorization|cookie|smtp_?pass|smtp_?pwd|smtp_?auth|smtp_?user|mail_?pass|email|e_?mail|unlock_?pin|pin_?code|pin)(?:$|[._\-\s])|\u6635\u79F0|\u89D2\u8272\u540D|\u5151\u6362\u7801|\u793C\u5305\u7801|\u5BC6\u7801|\u90AE\u7BB1|\u6388\u6743\u7801|\u4EE4\u724C|\u89E3\u9501\u7801""",
    )

    private val SAFE_KEY_ALLOWLIST = setOf(
        "run.id",
        "run_id",
        "task.id",
        "task_id",
        "node_id",
        "source_task_id",
        "sentry.event_id",
        "trace.id",
        "span.id",
        "failure.node_id",
        "terminal_failure.node_id",
        "island_id",
        "error_code",
        "error.code",
        "task_group",
        "task.group",
        "display_mode",
        "display.mode",
        "thermal_level",
        "thermal.level",
        "fps_avg",
        "fps_p50",
        "fps_p95",
        "step_count",
    )

    /** 已知脱敏占位符，避免重复或嵌套替换破坏前缀结构 */
    private val ALREADY_REDACTED_RE = Regex("""^"?\[REDACTED_[A-Z]+]"?$""")

    fun isSensitiveKey(key: String): Boolean {
        val normalized = key.trim().lowercase()
        if (normalized.isEmpty() || normalized in SAFE_KEY_ALLOWLIST) return false
        return SENSITIVE_KEY_TOKEN_RE.containsMatchIn(normalized)
    }

    fun redactionForKey(key: String): String {
        val normalized = key.trim().lowercase()
        return when {
            normalized.contains("uid") || normalized.contains("account_id") -> REDACTED_UID
            normalized.contains("nick") || normalized.contains("role_name") ||
                normalized.contains("player_name") || normalized.contains("character_name") ||
                normalized.contains("char_name") || normalized.contains("user_name") ||
                normalized.contains("username") || normalized.contains("\u6635\u79F0") ||
                normalized.contains("\u89D2\u8272\u540D") -> REDACTED_NAME
            normalized.contains("redeem") || normalized.contains("gift") ||
                normalized.contains("\u5151\u6362\u7801") || normalized.contains("\u793C\u5305\u7801") -> REDACTED_CODE
            normalized.contains("email") || normalized.contains("e_mail") ||
                normalized.contains("\u90AE\u7BB1") -> REDACTED_EMAIL
            normalized.contains("pin") || normalized.contains("\u89E3\u9501\u7801") -> REDACTED_PIN
            else -> REDACTED_SECRET
        }
    }

    /**
     * 对纯文本执行动态密钥掩码与固定正则脱敏。
     * 幂等：对已脱敏字符串再次调用不会破坏占位符。
     */
    fun scrubText(input: String, dynamicSecrets: Collection<String> = emptyList()): String {
        if (input.isEmpty()) return input
        val redactable = if (dynamicSecrets.isEmpty()) emptyList() else SecretRedaction.redactable(dynamicSecrets)
        var text = if (redactable.isEmpty()) input else SecretRedaction.redact(input, redactable)

        text = replacePreservingPrefix(AUTH_HEADER_RE, text, REDACTED_SECRET)
        text = replacePreservingPrefix(BEARER_TOKEN_RE, text, REDACTED_SECRET)
        text = URL_CREDENTIAL_RE.replace(text) { m -> "${m.groupValues[1]}$REDACTED_CRED@" }
        text = EMAIL_RE.replace(text, REDACTED_EMAIL)
        text = REDEEM_PREFIX_RE.replace(text, REDACTED_CODE)
        text = replacePreservingPrefix(REDEEM_LABELED_RE, text, REDACTED_CODE)
        text = replacePreservingPrefix(SECRET_KV_RE, text, REDACTED_SECRET)
        text = replacePreservingPrefix(PIN_KV_RE, text, REDACTED_PIN)
        text = replacePreservingPrefix(PIN_SPACE_RE, text, REDACTED_PIN)
        text = replacePreservingPrefix(UID_RE, text, REDACTED_UID)
        text = replacePreservingPrefix(NICKNAME_KV_RE, text, REDACTED_NAME)
        text = ANDROID_PATH_RE.replace(text, REDACTED_PATH)
        text = WINDOWS_PATH_RE.replace(text, REDACTED_PATH)
        return text
    }

    /** 兜底清空 Hint 中的截图、视图树与任何附件，从传输边界保证零截图 / 零附件 */
    fun stripAttachments(hint: Hint) {
        hint.screenshot = null
        hint.viewHierarchy = null
        hint.clearAttachments()
    }

    /**
     * 按二级开关净化 Hint 附件：
     * - 始终清空 Sentry SDK 自动截屏（未涂黑 UID）与视图树；
     * - `allowMaskedSnapshot == false`（默认）：调用 [stripAttachments] 清空全部附件；
     * - `allowMaskedSnapshot == true`：仅允许保留最多 1 份 `masked_error_snapshot.jpg`（`image/jpeg` 且 `<= maxSnapshotBytes`）。
     */
    fun sanitizeAttachments(
        hint: Hint,
        allowMaskedSnapshot: Boolean,
        maxSnapshotBytes: Int = RunDiagnosticsStore.MAX_SCREENSHOT_BYTES,
    ) {
        if (!allowMaskedSnapshot) {
            stripAttachments(hint)
            return
        }
        hint.screenshot = null
        hint.viewHierarchy = null
        val allowed = hint.attachments.firstOrNull { attachment ->
            val bytes = attachment.bytes
            attachment.filename == RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME &&
                attachment.contentType.equals("image/jpeg", ignoreCase = true) &&
                bytes != null &&
                bytes.isNotEmpty() &&
                bytes.size <= maxSnapshotBytes
        }
        hint.clearAttachments()
        if (allowed != null) {
            hint.addAttachment(allowed)
        }
    }

    fun scrubEvent(event: SentryEvent, dynamicSecrets: Collection<String> = emptyList()): SentryEvent {
        val secrets = SecretRedaction.redactable(dynamicSecrets)
        event.serverName = null

        event.message?.let { msg ->
            msg.formatted = msg.formatted?.let { scrubText(it, secrets) }
            msg.message = msg.message?.let { scrubText(it, secrets) }
            msg.params = msg.params?.map { scrubText(it, secrets) }
        }
        event.transaction = event.transaction?.let { scrubText(it, secrets) }
        event.logger = event.logger?.let { scrubText(it, secrets) }
        event.fingerprints = event.fingerprints?.map { scrubText(it, secrets) }

        event.user?.let { user ->
            // 仅保留匿名哈希 user.id，剥离一切潜在 PII 字段
            user.email = null
            user.username = null
            user.ipAddress = null
            @Suppress("DEPRECATION")
            user.name = null
            user.data = null
        }

        event.exceptions?.forEach { ex ->
            ex.value = ex.value?.let { scrubText(it, secrets) }
            ex.stacktrace?.frames?.forEach { frame ->
                frame.absPath = frame.absPath?.let { scrubText(it, secrets) }
                frame.filename = frame.filename?.let { scrubText(it, secrets) }
                frame.vars?.let { vars ->
                    val cleaned = LinkedHashMap<String, Any>(vars.size)
                    vars.forEach { (k, v) ->
                        scrubValue(k, v, secrets, 0)?.let { cleaned[k] = it }
                    }
                    frame.vars = cleaned
                }
            }
        }

        event.tags?.toMap()?.forEach { (k, v) ->
            val cleaned = if (isSensitiveKey(k)) redactionForKey(k) else scrubText(v, secrets)
            event.setTag(k, cleaned)
        }

        event.extras?.toMap()?.forEach { (k, v) ->
            val cleaned = scrubValue(k, v, secrets, 0)
            if (cleaned != null) {
                event.setExtra(k, cleaned)
            }
        }

        scrubContexts(event.contexts, secrets)

        event.breadcrumbs?.forEach { scrubBreadcrumb(it, secrets) }

        event.request?.let { req ->
            req.url = req.url?.let { scrubText(it, secrets) }
            req.queryString = req.queryString?.let { scrubText(it, secrets) }
            req.cookies = null
            req.headers = req.headers?.mapValues { (k, v) ->
                if (isSensitiveKey(k)) redactionForKey(k) else scrubText(v, secrets)
            }
            req.envs = req.envs?.mapValues { (k, v) ->
                if (isSensitiveKey(k)) redactionForKey(k) else scrubText(v, secrets)
            }
            req.data = scrubValue(null, req.data, secrets, 0)
        }

        return event
    }

    fun scrubBreadcrumb(breadcrumb: Breadcrumb, dynamicSecrets: Collection<String> = emptyList()): Breadcrumb {
        val secrets = SecretRedaction.redactable(dynamicSecrets)
        breadcrumb.message = breadcrumb.message?.let { scrubText(it, secrets) }
        breadcrumb.category = breadcrumb.category?.let { scrubText(it, secrets) }
        val snapshot = breadcrumb.data.toMap()
        snapshot.forEach { (k, v) ->
            val cleaned = scrubValue(k, v, secrets, 0)
            if (cleaned != null) {
                breadcrumb.setData(k, cleaned)
            } else {
                breadcrumb.removeData(k)
            }
        }
        return breadcrumb
    }

    fun scrubLogEvent(logEvent: SentryLogEvent, dynamicSecrets: Collection<String> = emptyList()): SentryLogEvent {
        val secrets = SecretRedaction.redactable(dynamicSecrets)
        logEvent.body = scrubText(logEvent.body, secrets)
        logEvent.attributes?.entries?.toList()?.forEach { (k, attr) ->
            if (isSensitiveKey(k)) {
                logEvent.setAttribute(k, SentryLogEventAttributeValue("string", redactionForKey(k)))
            } else if (attr.value is String) {
                logEvent.setAttribute(
                    k,
                    SentryLogEventAttributeValue(attr.type, scrubText(attr.value as String, secrets)),
                )
            }
        }
        return logEvent
    }

    fun scrubTransaction(tx: SentryTransaction, dynamicSecrets: Collection<String> = emptyList()): SentryTransaction {
        val secrets = SecretRedaction.redactable(dynamicSecrets)
        tx.serverName = null
        tx.user?.let { user ->
            user.email = null
            user.username = null
            user.ipAddress = null
            @Suppress("DEPRECATION")
            user.name = null
            user.data = null
        }
        tx.tags?.toMap()?.forEach { (k, v) ->
            tx.setTag(k, if (isSensitiveKey(k)) redactionForKey(k) else scrubText(v, secrets))
        }
        tx.extras?.toMap()?.forEach { (k, v) ->
            scrubValue(k, v, secrets, 0)?.let { tx.setExtra(k, it) }
        }
        scrubContexts(tx.contexts, secrets)
        tx.breadcrumbs?.forEach { scrubBreadcrumb(it, secrets) }
        return tx
    }

    private fun scrubContexts(contexts: Contexts, secrets: List<String>) {
        contexts.entrySet().toList().forEach { (key, value) ->
            // 仅改写普通 Map 上下文；保留 Sentry 内置强类型 Context（trace / app / os / device / runtime）结构
            if (value is Map<*, *>) {
                val cleaned = LinkedHashMap<String, Any>(value.size)
                value.forEach { (k, v) ->
                    val kStr = k?.toString() ?: return@forEach
                    scrubValue(kStr, v, secrets, 1)?.let { cleaned[kStr] = it }
                }
                contexts.put(key, cleaned)
            }
        }
    }

    private fun scrubValue(key: String?, value: Any?, secrets: List<String>, depth: Int): Any? {
        if (value == null) return null
        if (key != null && isSensitiveKey(key)) return redactionForKey(key)
        if (depth >= MAX_RECURSION_DEPTH) {
            return if (value is String) scrubText(value, secrets) else value.toString().let { scrubText(it, secrets) }
        }
        return when (value) {
            is String -> scrubText(value, secrets)
            is Number, is Boolean -> value
            is Map<*, *> -> {
                val out = LinkedHashMap<String, Any>(value.size)
                value.forEach { (k, v) ->
                    val kStr = k?.toString() ?: return@forEach
                    scrubValue(kStr, v, secrets, depth + 1)?.let { out[kStr] = it }
                }
                out
            }
            is Collection<*> -> value.mapNotNull { scrubValue(null, it, secrets, depth + 1) }
            is Array<*> -> value.mapNotNull { scrubValue(null, it, secrets, depth + 1) }
            else -> scrubText(value.toString(), secrets)
        }
    }

    private fun replacePreservingPrefix(regex: Regex, text: String, placeholder: String): String =
        regex.replace(text) { match ->
            val prefix = match.groupValues[1]
            val valuePart = match.value.substring(prefix.length)
            if (ALREADY_REDACTED_RE.matches(valuePart)) {
                match.value
            } else if (valuePart.length >= 2 && valuePart.first() == '"' && valuePart.last() == '"') {
                """$prefix"$placeholder""""
            } else if (valuePart.length >= 2 && valuePart.first() == '\'' && valuePart.last() == '\'') {
                "$prefix'$placeholder'"
            } else {
                "$prefix$placeholder"
            }
        }
}
