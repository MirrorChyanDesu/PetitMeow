package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.i18n.LocalizedTextRenderer
import com.aliothmoon.maafw.runner.RunLogRecorder
import com.aliothmoon.maafw.runner.RunSessionLogStore
import com.aliothmoon.maafw.runner.RunSessionRecord
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonPrimitive
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter

enum class DiagnosisSeverity {
    INFO,
    WARNING,
    ERROR,
}

enum class DiagnosisConfidence {
    LOW,
    MEDIUM,
    HIGH,
}

data class LogDiagnosisReport(
    val summary: String,
    val rootCauses: List<String>,
    val calibrationSuggestions: List<String>,
    val severity: DiagnosisSeverity,
    val confidence: DiagnosisConfidence,
    val scrubbedLineCount: Int,
    val scrubbedLogPreview: String,
    val latencyMs: Long,
)

enum class LogDiagnosisSkipReason {
    MASTER_DISABLED,
    CONSENT_REQUIRED,
    SUBSWITCH_OFF,
    MISSING_TEXT_MODEL,
    NO_LOGS,
}

sealed interface LogDiagnosisOutcome {
    data class Success(val report: LogDiagnosisReport) : LogDiagnosisOutcome
    data class Skipped(val reason: LogDiagnosisSkipReason) : LogDiagnosisOutcome
    data class Failed(val error: AiClientError) : LogDiagnosisOutcome
}

/**
 * 脱敏日志智能诊断服务（纯文本慢通路）。
 *
 * 读取 [RunLogRecorder] 内存尾日志（为空时可选回退最新会话文件），
 * 强制经 [AiSecretScrubber.scrub]（底层调用 `TelemetryScrubber.scrubText` + `SecretRedaction.redact`）
 * 清除 UID、昵称、Token、API Key、兑换码、PIN 与本地绝对路径后再发往文本模型。
 */
class AiLogDiagnostics(
    private val settingsStore: AiSettingsStore,
    private val client: AiChatTransport,
    private val tailLogsProvider: suspend (maxLines: Int) -> List<String>,
) {
    /** 供 Koin DI 直接接线的便捷构造器。 */
    constructor(
        settingsStore: AiSettingsStore,
        client: AiChatTransport,
        runLogRecorder: RunLogRecorder,
        textRenderer: LocalizedTextRenderer,
        sessionLogStore: RunSessionLogStore? = null,
    ) : this(
        settingsStore = settingsStore,
        client = client,
        tailLogsProvider = { maxLines ->
            readRecorderTail(runLogRecorder, textRenderer, sessionLogStore, maxLines)
        },
    )

    suspend fun diagnoseRecentLogs(maxLines: Int = DEFAULT_MAX_LINES): LogDiagnosisOutcome {
        val clamped = maxLines.coerceIn(MIN_MAX_LINES, MAX_LINES_LIMIT)
        val rawLines = tailLogsProvider(clamped)
        return diagnoseLines(rawLines, clamped)
    }

    suspend fun diagnoseLines(
        rawLines: List<String>,
        maxLines: Int = DEFAULT_MAX_LINES,
    ): LogDiagnosisOutcome {
        val settings = settingsStore.current()
        if (!settings.consentAccepted) {
            return LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.CONSENT_REQUIRED)
        }
        if (!settings.enabled) {
            return LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.MASTER_DISABLED)
        }
        if (!settings.logDiagnosisEnabled) {
            return LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.SUBSWITCH_OFF)
        }
        if (settings.textModel.isBlank()) {
            return LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.MISSING_TEXT_MODEL)
        }

        val apiKey = settingsStore.readApiKey()
        val prepared = scrubAndCompactTail(
            rawLines = rawLines,
            maxLines = maxLines.coerceIn(MIN_MAX_LINES, MAX_LINES_LIMIT),
            apiKey = apiKey,
        )
        if (prepared.lines.isEmpty()) {
            return LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.NO_LOGS)
        }

        val request = AiChatRequest(
            model = settings.textModel,
            messages = listOf(
                AiChatMessage(role = AiMessageRole.SYSTEM, content = SYSTEM_PROMPT),
                AiChatMessage(
                    role = AiMessageRole.USER,
                    content = "Analyze the following scrubbed PetitMeow tail logs (${prepared.lines.size} lines):\n\n${prepared.text}",
                ),
            ),
            temperature = 0.2,
            maxTokens = 900,
            jsonObjectResponse = true,
        )

        return when (val result = client.chatCompletion(request)) {
            is AiClientResult.Failure -> LogDiagnosisOutcome.Failed(result.error)
            is AiClientResult.Success -> {
                val resp = result.value
                val report = parseReport(
                    rawContent = resp.content,
                    scrubbedLineCount = prepared.lines.size,
                    scrubbedPreview = prepared.text,
                    latencyMs = resp.latencyMs,
                    apiKey = apiKey,
                )
                LogDiagnosisOutcome.Success(report)
            }
        }
    }

    internal data class PreparedLogTail(
        val lines: List<String>,
        val text: String,
    )

    internal fun scrubAndCompactTail(
        rawLines: List<String>,
        maxLines: Int,
        apiKey: String?,
    ): PreparedLogTail {
        val scrubbed = rawLines
            .takeLast(maxLines)
            .map { line -> AiSecretScrubber.scrub(line.trimEnd(), apiKey) }
            .filter { it.isNotBlank() }

        if (scrubbed.isEmpty()) {
            return PreparedLogTail(emptyList(), "")
        }

        // 合并连续重复行，降低 token 消耗同时保留频次线索
        val deduped = ArrayList<String>(scrubbed.size)
        var prev = scrubbed.first()
        var count = 1
        for (i in 1 until scrubbed.size) {
            val cur = scrubbed[i]
            if (cur == prev) {
                count++
            } else {
                deduped.add(if (count > 1) "$prev (x$count)" else prev)
                prev = cur
                count = 1
            }
        }
        deduped.add(if (count > 1) "$prev (x$count)" else prev)

        // 从尾部保留不超过 MAX_LOG_CHARS 的最新上下文
        val kept = ArrayDeque<String>()
        var totalChars = 0
        for (i in deduped.lastIndex downTo 0) {
            val line = if (deduped[i].length > MAX_SINGLE_LINE_CHARS) {
                deduped[i].take(MAX_SINGLE_LINE_CHARS) + "..."
            } else {
                deduped[i]
            }
            val added = line.length + if (kept.isEmpty()) 0 else 1
            if (kept.isNotEmpty() && totalChars + added > MAX_LOG_CHARS) {
                break
            }
            kept.addFirst(line)
            totalChars += added
        }
        val finalLines = kept.toList()
        return PreparedLogTail(lines = finalLines, text = finalLines.joinToString("\n"))
    }

    private fun parseReport(
        rawContent: String,
        scrubbedLineCount: Int,
        scrubbedPreview: String,
        latencyMs: Long,
        apiKey: String?,
    ): LogDiagnosisReport {
        val cleaned = AiSecretScrubber.scrub(stripCodeFences(rawContent).trim(), apiKey)
        val parsed = runCatching {
            val obj = JSON.parseToJsonElement(cleaned) as? JsonObject ?: return@runCatching null
            val summary = obj["summary"]?.jsonPrimitive?.contentOrNull?.trim().orEmpty()
            val causes = extractStringList(obj["root_causes"])
            val suggestions = extractStringList(obj["calibration_suggestions"])
            val severity = when (obj["severity"]?.jsonPrimitive?.contentOrNull?.trim()?.lowercase()) {
                "error", "critical", "high" -> DiagnosisSeverity.ERROR
                "warning", "warn", "medium" -> DiagnosisSeverity.WARNING
                else -> DiagnosisSeverity.INFO
            }
            val confidence = when (obj["confidence"]?.jsonPrimitive?.contentOrNull?.trim()?.lowercase()) {
                "high" -> DiagnosisConfidence.HIGH
                "medium" -> DiagnosisConfidence.MEDIUM
                else -> DiagnosisConfidence.LOW
            }
            if (summary.isEmpty() && causes.isEmpty() && suggestions.isEmpty()) {
                return@runCatching null
            }
            LogDiagnosisReport(
                summary = summary.ifEmpty { causes.firstOrNull().orEmpty() },
                rootCauses = causes,
                calibrationSuggestions = suggestions,
                severity = severity,
                confidence = confidence,
                scrubbedLineCount = scrubbedLineCount,
                scrubbedLogPreview = scrubbedPreview,
                latencyMs = latencyMs,
            )
        }.getOrNull()

        return parsed ?: LogDiagnosisReport(
            summary = cleaned.ifEmpty { "Model returned an empty diagnosis." },
            rootCauses = emptyList(),
            calibrationSuggestions = emptyList(),
            severity = DiagnosisSeverity.INFO,
            confidence = DiagnosisConfidence.LOW,
            scrubbedLineCount = scrubbedLineCount,
            scrubbedLogPreview = scrubbedPreview,
            latencyMs = latencyMs,
        )
    }

    private fun extractStringList(element: Any?): List<String> {
        val arr = element as? JsonArray ?: return emptyList()
        return arr.mapNotNull { item ->
            item.jsonPrimitive.contentOrNull?.trim()?.takeIf { it.isNotEmpty() }
        }.take(MAX_BULLET_ITEMS)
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
        const val DEFAULT_MAX_LINES = 80
        const val MIN_MAX_LINES = 10
        const val MAX_LINES_LIMIT = 200
        private const val MAX_LOG_CHARS = 12_000
        private const val MAX_SINGLE_LINE_CHARS = 500
        private const val MAX_BULLET_ITEMS = 8

        private val JSON = Json { ignoreUnknownKeys = true }
        private val TIME_FMT: DateTimeFormatter = DateTimeFormatter.ofPattern("HH:mm:ss")

        private val SYSTEM_PROMPT =
            "You are a concise diagnostics assistant for PetitMeow, an Android automation runner. " +
                "All logs provided to you have already been scrubbed locally for privacy. " +
                "Never ask for player UIDs, nicknames, passwords, API keys, or raw unmasked logs. " +
                "Never suggest bypassing CAPTCHA or human verification. " +
                "Respond ONLY with a valid JSON object matching this exact schema: " +
                "{\"summary\": string, \"root_causes\": string[], \"calibration_suggestions\": string[], " +
                "\"severity\": \"info\"|\"warning\"|\"error\", \"confidence\": \"low\"|\"medium\"|\"high\"}. " +
                "Keep each item concrete, factual, and grounded strictly in the provided log lines."

        private suspend fun readRecorderTail(
            recorder: RunLogRecorder,
            renderer: LocalizedTextRenderer,
            sessionLogStore: RunSessionLogStore?,
            maxLines: Int,
        ): List<String> {
            val liveEntries = recorder.runLog.value.all
            if (liveEntries.isNotEmpty()) {
                return liveEntries.takeLast(maxLines).map { entry ->
                    formatLogLine(entry.atMillis, entry.kind.name, renderer.render(entry.text))
                }
            }
            val latestFile = sessionLogStore?.list()?.firstOrNull() ?: return emptyList()
            val records = sessionLogStore.read(latestFile.fileName)
            return records
                .asSequence()
                .filterIsInstance<RunSessionRecord.Line>()
                .toList()
                .takeLast(maxLines)
                .map { line -> formatLogLine(line.atMillis, line.kind.name, line.text) }
        }

        private fun formatLogLine(atMillis: Long, kind: String, text: String): String {
            val stamp = runCatching {
                Instant.ofEpochMilli(atMillis).atZone(ZoneId.systemDefault()).format(TIME_FMT)
            }.getOrDefault("00:00:00")
            return "[$stamp][$kind] $text"
        }
    }
}
