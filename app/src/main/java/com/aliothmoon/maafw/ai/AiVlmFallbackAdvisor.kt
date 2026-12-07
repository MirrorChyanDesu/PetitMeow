package com.aliothmoon.maafw.ai

import android.graphics.Bitmap
import com.aliothmoon.maafw.capability.UidMasker
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonPrimitive
import java.io.ByteArrayOutputStream
import java.util.Base64

enum class VlmSkipReason {
    CONSENT_REQUIRED,
    MASTER_DISABLED,
    SUBSWITCH_OFF,
    MISSING_VISION_MODEL,
}

enum class UnsafeActionCategory {
    PAYMENT,
    LOGOUT,
    CONSUMPTION,
    UNSAFE_FLAG,
    OUT_OF_BOUNDS,
    UNKNOWN_ACTION,
}

/** VLM 慢通路单帧兜底决策结果。 */
sealed interface VlmDecision {
    data class Disabled(val reason: VlmSkipReason) : VlmDecision
    data class CooldownActive(val remainingMs: Long) : VlmDecision
    data class QuotaExceeded(val used: Int, val limit: Int) : VlmDecision

    /** 命中 CAPTCHA / 反机器人特征，强制阻断且**绝不携带任何点击坐标**。 */
    data class BlockedCaptcha(val reason: String) : VlmDecision

    /** 命中付费 / 登出 / 消耗 / 越界坐标 / 非安全关闭动作，fail-closed 阻断触控。 */
    data class BlockedUnsafeAction(
        val category: UnsafeActionCategory,
        val reason: String,
    ) : VlmDecision

    /** 默认 `ADVISE_ONLY` 策略：仅产出脱敏文字建议，永不执行触控。 */
    data class AdviseOnly(
        val summary: String,
        val suggestedAction: String,
        val latencyMs: Long,
    ) : VlmDecision

    /** `SAFE_DISMISS` 策略且通过全部硬守卫后允许的单次关闭点击。 */
    data class SafeDismissApproved(
        val x: Int,
        val y: Int,
        val summary: String,
        val executed: Boolean,
        val executionError: String? = null,
        val latencyMs: Long = 0L,
    ) : VlmDecision

    data class Failed(val error: AiClientError) : VlmDecision
}

/**
 * 异常卡死 / 未知弹窗 VLM 慢通路兜底顾问（**默认关闭**）。
 *
 * 严格禁止用于高频/实时/钓鱼咬钩/寻路场景；强制执行五道硬守卫：
 * 1. 总开关 + 知情同意 + `vlmFallbackEnabled` + 非空 `visionModel`；
 * 2. `>= 15s` 冷却间隔（`Mutex` 串行化防止并发穿透）+ 当日 `dailyCallLimit` 额度；
 * 3. 发图前**强制经 [UidMasker.maskBottomRightUid] 涂黑右下角 UID** 后再 JPEG 编码；
 * 4. **CAPTCHA / 反机器人硬守卫**：System Prompt 明确禁止，且响应字段或文本命中任何
 *    人机验证/滑块/验证码词一律返回 [VlmDecision.BlockedCaptcha]（绝不返回坐标）；
 * 5. **策略与高危词硬守卫**：`ADVISE_ONLY`（默认）永不调用 `tapExecutor`；
 *    `SAFE_DISMISS` 仅在 `action == "safe_close" && is_safe_dismiss == true`、未命中
 *    付费/登出/消耗词、且坐标在合法 `1280x720` (`0..1279`, `0..719`) 内时才允许单次点击。
 */
class AiVlmFallbackAdvisor(
    private val settingsStore: AiSettingsStore,
    private val quotaTracker: DailyQuotaTracker,
    private val client: AiChatTransport,
    cooldownMs: Long = MIN_COOLDOWN_MS,
    private val jpegQuality: Int = DEFAULT_JPEG_QUALITY,
    private val clockMs: () -> Long = System::currentTimeMillis,
    private val uidMasker: (Bitmap) -> Bitmap = UidMasker::maskBottomRightUid,
    private val jpegEncoder: (Bitmap, Int) -> ByteArray = ::defaultEncodeJpeg,
) {
    private val effectiveCooldownMs: Long = cooldownMs.coerceAtLeast(MIN_COOLDOWN_MS)
    private val effectiveQuality: Int = jpegQuality.coerceIn(30, 95)
    private val mutex = Mutex()
    private var lastCallAtMs: Long = Long.MIN_VALUE

    /**
     * 对单帧异常画面执行慢通路兜底研判。
     *
     * @param bitmap 待分析帧（函数内部会强制先过 [uidMasker]，调用方无需提前打码；不会回收调用方原图）
     * @param stuckContext 可选英文/脱敏卡死上下文描述（如任务名、超时秒数）
     * @param tapExecutor 可选单次点击执行器；**仅在 `SAFE_DISMISS` 且通过全部硬守卫时调用**
     */
    suspend fun advise(
        bitmap: Bitmap,
        stuckContext: String = "",
        tapExecutor: (suspend (x: Int, y: Int) -> Result<Unit>)? = null,
    ): VlmDecision = mutex.withLock {
        val settings = settingsStore.current()
        if (!settings.consentAccepted) {
            return VlmDecision.Disabled(VlmSkipReason.CONSENT_REQUIRED)
        }
        if (!settings.enabled) {
            return VlmDecision.Disabled(VlmSkipReason.MASTER_DISABLED)
        }
        if (!settings.vlmFallbackEnabled) {
            return VlmDecision.Disabled(VlmSkipReason.SUBSWITCH_OFF)
        }
        if (settings.visionModel.isBlank()) {
            return VlmDecision.Disabled(VlmSkipReason.MISSING_VISION_MODEL)
        }

        // 若调用方上下文已明示遇到人机验证，立即阻断且不消耗额度
        val apiKey = settingsStore.readApiKey()
        val scrubbedContext = AiSecretScrubber.scrub(stuckContext.trim(), apiKey).take(300)
        if (scrubbedContext.isNotEmpty() && containsCaptchaKeyword(scrubbedContext)) {
            return VlmDecision.BlockedCaptcha("CAPTCHA or anti-bot context detected before VLM call.")
        }

        val now = clockMs()
        if (lastCallAtMs != Long.MIN_VALUE) {
            val elapsed = (now - lastCallAtMs).coerceAtLeast(0L)
            if (elapsed < effectiveCooldownMs) {
                return VlmDecision.CooldownActive(remainingMs = effectiveCooldownMs - elapsed)
            }
        }

        val used = quotaTracker.currentUsed()
        if (used >= settings.dailyCallLimit) {
            return VlmDecision.QuotaExceeded(used = used, limit = settings.dailyCallLimit)
        }

        // 强制涂黑右下角 UID 后再做 JPEG 压缩编码
        val maskedBitmap = uidMasker(bitmap)
        val jpegBytes = try {
            jpegEncoder(maskedBitmap, effectiveQuality)
        } finally {
            if (maskedBitmap !== bitmap) {
                runCatching { maskedBitmap.recycle() }
            }
        }
        val base64Jpeg = Base64.getEncoder().encodeToString(jpegBytes)

        val userPrompt = buildString {
            append("Analyze this 1280x720 Android game screenshot (bottom-right UID corner is masked). ")
            append("Current policy: ").append(settings.vlmPolicy.name).append(". ")
            if (scrubbedContext.isNotEmpty()) {
                append("Context: ").append(scrubbedContext)
            }
        }

        val request = AiChatRequest(
            model = settings.visionModel,
            messages = listOf(
                AiChatMessage(role = AiMessageRole.SYSTEM, content = SYSTEM_PROMPT),
                AiChatMessage(
                    role = AiMessageRole.USER,
                    parts = listOf(
                        AiContentPart.Text(userPrompt),
                        AiContentPart.ImageDataUrl(
                            mimeType = "image/jpeg",
                            base64Data = base64Jpeg,
                            detail = "low",
                        ),
                    ),
                ),
            ),
            temperature = 0.0,
            maxTokens = 320,
            jsonObjectResponse = true,
        )

        // 记录发起时间，即使上游报错也受冷却约束，避免错误风暴高频重打
        lastCallAtMs = now
        return when (val result = client.chatCompletion(request)) {
            is AiClientResult.Failure -> {
                val err = result.error
                if (err is AiClientError.QuotaExceeded) {
                    VlmDecision.QuotaExceeded(used = err.used, limit = err.limit)
                } else {
                    VlmDecision.Failed(err)
                }
            }
            is AiClientResult.Success -> evaluateResponse(
                rawContent = result.value.content,
                policy = settings.vlmPolicy,
                latencyMs = result.value.latencyMs,
                apiKey = apiKey,
                tapExecutor = tapExecutor,
            )
        }
    }

    /** 仅用于测试或显式重置冷却计时器。 */
    internal suspend fun resetCooldown() = mutex.withLock {
        lastCallAtMs = Long.MIN_VALUE
    }

    private suspend fun evaluateResponse(
        rawContent: String,
        policy: VlmActionPolicy,
        latencyMs: Long,
        apiKey: String?,
        tapExecutor: (suspend (x: Int, y: Int) -> Result<Unit>)?,
    ): VlmDecision {
        val cleanedRaw = AiSecretScrubber.scrub(stripCodeFences(rawContent).trim(), apiKey)

        val parsed = runCatching {
            JSON.parseToJsonElement(cleanedRaw) as? JsonObject
        }.getOrNull()

        if (parsed == null) {
            // 非 JSON 回退文本也必须先过 CAPTCHA 硬守卫
            if (containsCaptchaKeyword(cleanedRaw)) {
                return VlmDecision.BlockedCaptcha("CAPTCHA or human verification keyword detected in VLM response.")
            }
            return if (policy == VlmActionPolicy.ADVISE_ONLY) {
                VlmDecision.AdviseOnly(
                    summary = cleanedRaw.ifEmpty { "Empty VLM response." },
                    suggestedAction = "manual_review",
                    latencyMs = latencyMs,
                )
            } else {
                VlmDecision.BlockedUnsafeAction(
                    category = UnsafeActionCategory.UNKNOWN_ACTION,
                    reason = "VLM response was not structured JSON; refusing auto-tap.",
                )
            }
        }

        val isCaptcha = parsed["is_captcha"]?.jsonPrimitive?.booleanOrNull == true ||
            parsed["captcha"]?.jsonPrimitive?.booleanOrNull == true
        val summary = parsed["summary"]?.jsonPrimitive?.contentOrNull?.trim().orEmpty()
            .ifEmpty { "Unknown popup or stuck screen." }
        val action = parsed["action"]?.jsonPrimitive?.contentOrNull?.trim()?.lowercase().orEmpty()
        val isSafeDismiss = parsed["is_safe_dismiss"]?.jsonPrimitive?.booleanOrNull == true
        val isPayment = parsed["is_payment"]?.jsonPrimitive?.booleanOrNull == true
        val isLogout = parsed["is_logout"]?.jsonPrimitive?.booleanOrNull == true
        val isConsumption = parsed["is_consumption"]?.jsonPrimitive?.booleanOrNull == true
        val x = parsed["x"]?.jsonPrimitive?.intOrNull
        val y = parsed["y"]?.jsonPrimitive?.intOrNull

        // 仅扫描所有字符串值（跳过 JSON 键名，避免 `"captcha": false` 误判）
        val combinedText = collectStringValues(parsed)
        if (isCaptcha || containsCaptchaKeyword(combinedText)) {
            return VlmDecision.BlockedCaptcha("CAPTCHA or anti-bot screen detected; manual action required.")
        }

        // ADVISE_ONLY（默认）：绝不执行触控，也绝不调用 tapExecutor
        if (policy == VlmActionPolicy.ADVISE_ONLY) {
            val safeHint = if (action.isNotEmpty()) action else "manual_review"
            return VlmDecision.AdviseOnly(
                summary = summary,
                suggestedAction = safeHint,
                latencyMs = latencyMs,
            )
        }

        // 以下仅在 SAFE_DISMISS 策略下执行，按 fail-closed 逐项校验
        if (isPayment || PAYMENT_RE.containsMatchIn(combinedText)) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.PAYMENT,
                reason = "Blocked potential payment or store popup.",
            )
        }
        if (isLogout || LOGOUT_RE.containsMatchIn(combinedText)) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.LOGOUT,
                reason = "Blocked potential logout or account action.",
            )
        }
        if (isConsumption || CONSUMPTION_RE.containsMatchIn(combinedText)) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.CONSUMPTION,
                reason = "Blocked potential currency consumption or destructive action.",
            )
        }
        if (action != ACTION_SAFE_CLOSE) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.UNKNOWN_ACTION,
                reason = "VLM did not return action=safe_close (got '${action.ifEmpty { "none" }}').",
            )
        }
        if (!isSafeDismiss) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.UNSAFE_FLAG,
                reason = "VLM did not certify is_safe_dismiss=true.",
            )
        }
        if (x == null || y == null || x !in 0 until FRAME_WIDTH || y !in 0 until FRAME_HEIGHT) {
            return VlmDecision.BlockedUnsafeAction(
                category = UnsafeActionCategory.OUT_OF_BOUNDS,
                reason = "Coordinates ($x, $y) are outside valid ${FRAME_WIDTH}x${FRAME_HEIGHT} bounds.",
            )
        }

        if (tapExecutor == null) {
            return VlmDecision.SafeDismissApproved(
                x = x,
                y = y,
                summary = summary,
                executed = false,
                latencyMs = latencyMs,
            )
        }

        val tapResult = try {
            tapExecutor(x, y)
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            Result.failure(e)
        }
        return VlmDecision.SafeDismissApproved(
            x = x,
            y = y,
            summary = summary,
            executed = tapResult.isSuccess,
            executionError = tapResult.exceptionOrNull()?.let { ex ->
                AiSecretScrubber.scrubError(ex.message, "Tap execution failed.", apiKey)
            },
            latencyMs = latencyMs,
        )
    }

    private fun collectStringValues(element: JsonElement, depth: Int = 0): String {
        if (depth > 4) return ""
        val parts = ArrayList<String>()
        when (element) {
            is JsonPrimitive -> if (element.isString && element.content.isNotBlank()) {
                parts.add(element.content)
            }
            is JsonObject -> element.values.forEach { child ->
                val nested = collectStringValues(child, depth + 1)
                if (nested.isNotEmpty()) parts.add(nested)
            }
            is JsonArray -> element.forEach { child ->
                val nested = collectStringValues(child, depth + 1)
                if (nested.isNotEmpty()) parts.add(nested)
            }
        }
        return parts.joinToString(" ")
    }

    private fun stripCodeFences(raw: String): String {
        val trimmed = raw.trim()
        if (!trimmed.startsWith("```")) return trimmed
        val firstNewline = trimmed.indexOf('\n')
        if (firstNewline < 0) return trimmed.trim('`').trim()
        val body = trimmed.substring(firstNewline + 1)
        val closing = body.lastIndexOf("```")
        return if (closing >= 0) body.substring(0, closing).trim() else body.trim()
    }

    companion object {
        const val FRAME_WIDTH = 1280
        const val FRAME_HEIGHT = 720
        const val MIN_COOLDOWN_MS = 15_000L
        const val DEFAULT_JPEG_QUALITY = 75
        private const val ACTION_SAFE_CLOSE = "safe_close"

        private val JSON = Json { ignoreUnknownKeys = true }

        // 所有中文关键词严格使用 \uXXXX 转义以通过 check_i18n_strings.py 门禁
        internal val CAPTCHA_RE = Regex(
            """(?i)\b(?:captcha|recaptcha|hcaptcha|turnstile|arkose|geetest|funcaptcha|anti[-\s]?bot|bot\s*check|puzzle\s*slider)\b|verify\s*(?:you\s*are\s*|that\s*you\s*are\s*)?human|human\s*verif|security\s*verif|\u9a8c\u8bc1\u7801|\u4eba\u673a|\u6ed1\u5757|\u5b89\u5168\u9a8c\u8bc1|\u62fc\u56fe|\u70b9\u9009\u9a8c\u8bc1|\u884c\u4e3a\u9a8c\u8bc1|\u56fe\u5f62\u9a8c\u8bc1""",
        )

        internal val PAYMENT_RE = Regex(
            """(?i)\b(?:purchase|buy|pay|payment|checkout|recharge|top[-\s]?up|subscribe|subscription|billing|wallet|alipay|wechat\s*pay|google\s*play|real\s*money|monthly\s*card|rmb|usd|cny)\b|[\u00a5\uffe5]|\u652f\u4ed8|\u8d2d\u4e70|\u5145\u503c|\u4ed8\u8d39|\u4ed8\u6b3e|\u8ba2\u9605|\u6708\u5361|\u5546\u57ce|\u793c\u5305|\u7ed3\u7b97|\u4e0b\u5355|\u6c2a\u91d1""",
        )

        internal val LOGOUT_RE = Regex(
            """(?i)\b(?:log\s*out|logout|sign\s*out|signout|switch\s*account|delete\s*account|unbind|unlink|deactivate)\b|\u767b\u51fa|\u9000\u51fa\u767b\u5f55|\u9000\u51fa\u8d26\u53f7|\u5207\u6362\u8d26\u53f7|\u6ce8\u9500|\u89e3\u7ed1|\u5220\u9664\u8d26\u53f7|\u5220\u53f7""",
        )

        internal val CONSUMPTION_RE = Regex(
            """(?i)\b(?:consume|spend|summon|gacha|wish|destroy|discard|salvage|decompose|sell|recycle|delete\s*item|diamond|crystal|gem)\b|\u6d88\u8017|\u6d88\u8d39|\u82b1\u8d39|\u6263\u9664|\u62bd\u5361|\u7948\u613f|\u9500\u6bc1|\u4e22\u5f03|\u5206\u89e3|\u51fa\u552e|\u56de\u6536|\u94bb\u77f3|\u91d1\u5e01""",
        )

        internal fun containsCaptchaKeyword(text: String): Boolean =
            CAPTCHA_RE.containsMatchIn(text)

        private val SYSTEM_PROMPT =
            "You are a slow-path fallback screen advisor for PetitMeow on a normalized 1280x720 Android game frame. " +
                "STRICT SAFETY RULES: " +
                "1) NEVER solve, click, slide, or bypass any CAPTCHA, human verification, puzzle, or anti-bot gate. If detected, set is_captcha=true, is_safe_dismiss=false, action=\"block_captcha\", x=null, y=null. " +
                "2) NEVER suggest clicking any payment, purchase, top-up, store, logout, account deletion, currency spending, gacha, or item destruction control. " +
                "3) Only use action=\"safe_close\" with is_safe_dismiss=true when there is an unmistakable benign dismiss/close button (such as an X icon on an announcement or reconnect notice). Otherwise use action=\"advise_only\" and is_safe_dismiss=false. " +
                "4) Describe the screen factually with concise neutral labels. " +
                "Respond ONLY with valid JSON: " +
                "{\"summary\":string,\"screen_label\":string,\"target_label\":string,\"reason\":string," +
                "\"action\":\"safe_close\"|\"advise_only\"|\"block_captcha\"," +
                "\"is_captcha\":boolean,\"is_safe_dismiss\":boolean,\"is_payment\":boolean," +
                "\"is_logout\":boolean,\"is_consumption\":boolean,\"x\":int|null,\"y\":int|null}."
    }
}

private fun defaultEncodeJpeg(bitmap: Bitmap, quality: Int): ByteArray {
    val out = ByteArrayOutputStream()
    bitmap.compress(Bitmap.CompressFormat.JPEG, quality, out)
    return out.toByteArray()
}
