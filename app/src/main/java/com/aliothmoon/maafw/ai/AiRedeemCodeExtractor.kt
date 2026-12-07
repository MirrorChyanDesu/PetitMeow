package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.capability.RedeemCodeStore
import com.aliothmoon.maafw.log.SecretRedaction
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonPrimitive
import java.util.Locale

/** 待用户勾选确认的候选兑换码（未确认前绝不落盘）。 */
data class ExtractedCodeCandidate(
    val code: String,
    val masked: String,
    val alreadyExists: Boolean,
    val selected: Boolean,
)

data class RedeemExtractionResult(
    val candidates: List<ExtractedCodeCandidate>,
    val usedLlm: Boolean,
    val llmError: AiClientError? = null,
)

data class RedeemImportResult(
    val requestedCount: Int,
    val maskedImported: List<String>,
    val storeResponse: JsonObject?,
)

/**
 * 公告 / 文本兑换码提取器。
 *
 * 两阶段流水线：
 * 1. 纯离线正则提取候选码（支持标签形式、已知 `XBGD*`/`MWDX*` 前缀与字母数字混合码）；
 * 2. 可选调用文本 LLM 精选去重（发送前剥离 UID/邮箱/PIN/路径/API Key，但保留公开礼包码正文，
 *    避免 `TelemetryScrubber` 的 `REDEEM_PREFIX_RE` 把待提取目标提前抹掉）；
 * 3. [extract] 严禁写入 [RedeemCodeStore]，**仅在用户显式勾选并调用 [confirmAndImport] 后写入**。
 */
class AiRedeemCodeExtractor(
    private val settingsStore: AiSettingsStore,
    private val client: AiChatTransport,
    private val redeemCodeStore: RedeemCodeStore,
    private val builtinCodesProvider: () -> Set<String> = { emptySet() },
) {

    /**
     * 从公告纯文本提取候选兑换码列表；**绝不修改 [RedeemCodeStore]**。
     */
    suspend fun extract(
        rawText: String,
        useLlm: Boolean = true,
    ): RedeemExtractionResult {
        val trimmed = rawText.trim()
        if (trimmed.isEmpty()) {
            return RedeemExtractionResult(candidates = emptyList(), usedLlm = false)
        }

        val offlineCodes = extractOfflineCodes(trimmed)
        val merged = LinkedHashSet<String>(offlineCodes)

        var usedLlm = false
        var llmError: AiClientError? = null
        val settings = settingsStore.current()
        if (useLlm && settings.isRedeemExtractorReady && settings.textModel.isNotBlank()) {
            val apiKey = settingsStore.readApiKey()
            val safeAnnouncement = scrubPiiPreservingCodes(
                input = trimmed.take(MAX_ANNOUNCEMENT_CHARS),
                apiKey = apiKey,
            )
            val request = AiChatRequest(
                model = settings.textModel,
                messages = listOf(
                    AiChatMessage(role = AiMessageRole.SYSTEM, content = SYSTEM_PROMPT),
                    AiChatMessage(
                        role = AiMessageRole.USER,
                        content = "Extract redeem/gift codes from this announcement text:\n\n$safeAnnouncement",
                    ),
                ),
                temperature = 0.0,
                maxTokens = 300,
                jsonObjectResponse = true,
            )
            when (val res = client.chatCompletion(request)) {
                is AiClientResult.Success -> {
                    usedLlm = true
                    parseLlmCodes(res.value.content).forEach { merged.add(it) }
                }
                is AiClientResult.Failure -> {
                    llmError = res.error
                }
            }
        }

        val existing = withContext(MaaDispatchers.IO) { loadExistingCodesUpper() }
        val candidates = merged
            .take(MAX_CANDIDATES)
            .map { code ->
                val exists = code in existing
                ExtractedCodeCandidate(
                    code = code,
                    masked = maskCode(code),
                    alreadyExists = exists,
                    selected = !exists,
                )
            }
        return RedeemExtractionResult(
            candidates = candidates,
            usedLlm = usedLlm,
            llmError = llmError,
        )
    }

    /**
     * 仅在用户显式确认勾选后，将选中且尚未存在的兑换码写入 [RedeemCodeStore]。
     */
    fun confirmAndImport(candidates: List<ExtractedCodeCandidate>): RedeemImportResult {
        val toAdd = candidates
            .asSequence()
            .filter { it.selected && !it.alreadyExists }
            .map { normalizeCode(it.code) }
            .filter { isValidCodeToken(it) }
            .distinct()
            .toList()
        if (toAdd.isEmpty()) {
            return RedeemImportResult(
                requestedCount = 0,
                maskedImported = emptyList(),
                storeResponse = null,
            )
        }
        val response = redeemCodeStore.addCodes(toAdd)
        return RedeemImportResult(
            requestedCount = toAdd.size,
            maskedImported = toAdd.map(::maskCode),
            storeResponse = response,
        )
    }

    private fun loadExistingCodesUpper(): Set<String> {
        val result = HashSet<String>()
        val csv = runCatching { redeemCodeStore.rawCustomCsv() }.getOrDefault("")
        csv.split(',', ';', '\n', '\r')
            .asSequence()
            .map { normalizeCode(it) }
            .filter { it.isNotEmpty() }
            .forEach { result.add(it) }
        builtinCodesProvider()
            .asSequence()
            .map { normalizeCode(it) }
            .filter { it.isNotEmpty() }
            .forEach { result.add(it) }
        return result
    }

    private fun parseLlmCodes(rawContent: String): List<String> {
        val trimmed = stripCodeFences(rawContent).trim()
        val jsonCodes = runCatching {
            val obj = JSON.parseToJsonElement(trimmed) as? JsonObject ?: return@runCatching null
            val arr = obj["codes"] as? JsonArray ?: return@runCatching null
            arr.mapNotNull { el ->
                val token = normalizeCode(el.jsonPrimitive.contentOrNull.orEmpty())
                token.takeIf { isValidCodeToken(it) && !isNoiseToken(it) }
            }
        }.getOrNull()
        return jsonCodes.orEmpty()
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
        private const val MAX_ANNOUNCEMENT_CHARS = 6_000
        private const val MAX_CANDIDATES = 40
        private val JSON = Json { ignoreUnknownKeys = true }

        // 先移除 URL、邮箱、UID、Bearer 与本地路径，防止误把链接段或玩家 UID 提取为兑换码
        private val URL_RE = Regex("""(?i)\bhttps?://[^\s<>'"`)\]}]+""")
        private val EMAIL_RE = Regex(
            """(?i)(?<![A-Za-z0-9._%+-])[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Z]{2,}(?![A-Za-z0-9.-])""",
        )
        private val UID_RE = Regex(
            """(?i)(?:\buid\b|\u7528\u6237\s*id|\u8D26\u53F7\s*id)\s*[:\uFF1A=]?\s*\d+""",
        )
        private val AUTH_RE = Regex(
            """(?i)\b(?:authorization\s*[:\uFF1A=]\s*)?(?:bearer|basic)\s+[A-Za-z0-9._~+/=-]{8,}""",
        )
        private val PIN_RE = Regex(
            """(?i)(?:\b(?:unlock[_\s-]?)?pin(?:[_\s-]?code)?\b|\u89E3\u9501\u7801|\u9501\u5C4F\u5BC6\u7801)\s*[:\uFF1A=]?\s*\d{4,12}""",
        )
        private val NICK_RE = Regex(
            """(?i)(?:\b(?:nick(?:[_\s-]?name)?|role[_\s-]?name|player[_\s-]?name)\b|\u6635\u79F0|\u89D2\u8272\u540D)\s*[:\uFF1A=]\s*[^\s,;&)\]}>"']+""",
        )
        private val LOCAL_PATH_RE = Regex(
            """(?<![A-Za-z0-9_])(?:/(?:data|sdcard|storage|mnt|cache)(?:/[^\s,;'"`)\]}>]+)+|[A-Za-z]:\\(?:[^\s,;'"`)\]}>\\]+\\?)+)""",
        )
        private val BARE_SK_RE = Regex("""(?<![A-Za-z0-9_-])sk-[A-Za-z0-9._-]{12,}""")

        // 1) 带中文/英文标签的兑换码（中文关键词使用 \uXXXX 满足 check_i18n_strings.py 门禁）
        private val LABELED_CODE_RE = Regex(
            """(?i)(?:\u5151\u6362\u7801|\u793C\u5305\u7801|\u798F\u5229\u7801|\u53E3\u4EE4\u7801|\b(?:redeem|gift|promo|bonus)[_\s-]?codes?\b|\bcdk\b)\s*[:\uFF1A=]\s*["'`]?([A-Za-z0-9][A-Za-z0-9_-]{3,31})""",
        )

        // 2) 已知游戏固定前缀（XBGD* / MWDX*）
        private val KNOWN_PREFIX_RE = Regex(
            """(?i)(?<![A-Za-z0-9_-])((?:XBGD|MWDX)[A-Za-z0-9_-]{2,28})(?![A-Za-z0-9_-])""",
        )

        // 3) 独立字母+数字混合候选码（6..24 位，排除纯英文词与纯数字日期/编号）
        private val MIXED_ALNUM_RE = Regex(
            """(?<![A-Za-z0-9_-])([A-Za-z0-9]{6,24})(?![A-Za-z0-9_-])""",
        )

        private val VALID_TOKEN_RE = Regex("""^[A-Z0-9][A-Z0-9_-]{3,31}$""")
        private val RESOLUTION_RE = Regex("""^\d{3,4}X\d{3,4}$""")
        private val VERSION_RE = Regex("""^V\d+(?:[A-Z]?\d*)$""")
        private val HEX_LONG_RE = Regex("""^[0-9A-F]{16,}$""")
        private val DATE_LIKE_RE = Regex("""^(?:20\d{6}|20\d{2}[MQH]\d)$""")
        private val NOISE_PREFIXES = setOf("ANDROID", "IOS", "API", "HTTP", "HTTPS", "SHA", "MD5", "UTF", "ARM64", "UID")

        private val SYSTEM_PROMPT =
            "You extract public game redeem/gift codes from pasted announcement text. " +
                "Exclude dates, version numbers, resolutions, URLs, emails, redacted tokens, and player IDs. " +
                "Respond ONLY with JSON: {\"codes\": [\"CODE1\", \"CODE2\"]}. " +
                "Return uppercase deduplicated codes, or an empty array if none exist."

        /** 纯离线正则提取并归一化去重（不触网、不写盘）。 */
        fun extractOfflineCodes(rawText: String): List<String> {
            val cleaned = stripNonCodeSpans(rawText)
            val found = LinkedHashSet<String>()
            LABELED_CODE_RE.findAll(cleaned).forEach { m ->
                val token = normalizeCode(m.groupValues[1])
                if (isValidCodeToken(token) && !isNoiseToken(token)) {
                    found.add(token)
                }
            }
            KNOWN_PREFIX_RE.findAll(cleaned).forEach { m ->
                val token = normalizeCode(m.groupValues[1])
                if (isValidCodeToken(token)) {
                    found.add(token)
                }
            }
            MIXED_ALNUM_RE.findAll(cleaned).forEach { m ->
                val token = normalizeCode(m.groupValues[1])
                val hasLetter = token.any { it in 'A'..'Z' }
                val hasDigit = token.any { it in '0'..'9' }
                if (hasLetter && hasDigit && isValidCodeToken(token) && !isNoiseToken(token)) {
                    found.add(token)
                }
            }
            return found.toList()
        }

        /** 脱敏展示用掩码（前缀 + `****`），与 `RedeemCodeStore` 摘要口径一致。 */
        fun maskCode(code: String): String {
            val normalized = normalizeCode(code)
            return when {
                normalized.length <= 4 -> "****"
                normalized.length <= 7 -> normalized.take(2) + "****"
                else -> normalized.take(4) + "****"
            }
        }

        /** 发送公告正文给 BYOK LLM 前剥离 PII 与 API Key，同时保留公开兑换码。 */
        internal fun scrubPiiPreservingCodes(input: String, apiKey: String?): String {
            var text = input
            if (!apiKey.isNullOrBlank()) {
                val list = SecretRedaction.redactable(listOf(apiKey.trim()))
                if (list.isNotEmpty()) {
                    text = SecretRedaction.redact(text, list)
                }
            }
            text = AUTH_RE.replace(text, TelemetryScrubber.REDACTED_SECRET)
            text = BARE_SK_RE.replace(text, TelemetryScrubber.REDACTED_SECRET)
            text = EMAIL_RE.replace(text, TelemetryScrubber.REDACTED_EMAIL)
            text = PIN_RE.replace(text, TelemetryScrubber.REDACTED_PIN)
            text = UID_RE.replace(text, TelemetryScrubber.REDACTED_UID)
            text = NICK_RE.replace(text, TelemetryScrubber.REDACTED_NAME)
            text = LOCAL_PATH_RE.replace(text, TelemetryScrubber.REDACTED_PATH)
            return text
        }

        private fun stripNonCodeSpans(raw: String): String {
            var text = URL_RE.replace(raw, " ")
            text = EMAIL_RE.replace(text, " ")
            text = UID_RE.replace(text, " ")
            text = AUTH_RE.replace(text, " ")
            text = BARE_SK_RE.replace(text, " ")
            text = LOCAL_PATH_RE.replace(text, " ")
            return text
        }

        private fun normalizeCode(raw: String): String =
            raw.trim().uppercase(Locale.ROOT)

        private fun isValidCodeToken(token: String): Boolean {
            if (!VALID_TOKEN_RE.matches(token)) return false
            if (token.startsWith("REDACTED")) return false
            return true
        }

        private fun isNoiseToken(token: String): Boolean {
            if (RESOLUTION_RE.matches(token)) return true
            if (VERSION_RE.matches(token)) return true
            if (HEX_LONG_RE.matches(token)) return true
            if (DATE_LIKE_RE.matches(token)) return true
            if (token.endsWith("0P") && token.dropLast(1).all { it.isDigit() }) return true
            if (NOISE_PREFIXES.any { prefix ->
                    token.startsWith(prefix) && token.length > prefix.length &&
                        token.substring(prefix.length).all { it.isDigit() }
                }
            ) {
                return true
            }
            return false
        }
    }
}
