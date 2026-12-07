package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.log.LogExportCollector
import io.sentry.SentryLogEvent
import io.sentry.SentryLogLevel
import io.sentry.SpanId
import io.sentry.protocol.SentryId
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.Files

/** 单份已脱敏的纯文本失败日志尾巴（绝不含截图或二进制文件） */
internal data class DiagnosticLog(
    val source: String,
    val kind: String,
    val content: String,
    val rawBytes: Long,
)

/** 一次任务终态失败采集到的纯文本日志汇总 */
internal data class DiagnosticLogs(
    val entries: List<DiagnosticLog>,
    val selectedRawBytes: Long,
    val truncated: Boolean,
    val warnings: List<String>,
) {
    fun scrubbed(secrets: Collection<String>): DiagnosticLogs = copy(
        entries = entries.map { entry ->
            entry.copy(content = TelemetryScrubber.scrubText(entry.content, secrets))
        },
        warnings = warnings.map { TelemetryScrubber.scrubText(it, secrets) },
    )

    /** 拼装给 GlitchTip / Sentry `event.extras["log"]` 与 `contexts.diagnostic_log` 的有界脱敏文本摘要 */
    fun inlineTailSummary(maxChars: Int = MAX_INLINE_LOG_CHARS): String {
        if (entries.isEmpty()) return ""
        val sb = StringBuilder(minOf(maxChars, 4096))
        for (entry in entries) {
            val remaining = maxChars - sb.length
            if (remaining <= 64) break
            val header = "=== ${entry.source} (${entry.kind}) ===\n"
            val bodyBudget = remaining - header.length - 1
            if (bodyBudget <= 0) break
            val tail = if (entry.content.length > bodyBudget) {
                "...[truncated]\n" + entry.content.takeLast((bodyBudget - 15).coerceAtLeast(1))
            } else {
                entry.content
            }
            sb.append(header).append(tail.trimEnd()).append('\n')
        }
        return sb.toString().trimEnd()
    }

    /** 取最后若干条非空行作为事件面包屑，方便在 GlitchTip Issue 页面直接浏览 */
    fun tailBreadcrumbLines(maxLines: Int = MAX_TAIL_BREADCRUMB_LINES): List<String> {
        val lines = ArrayDeque<String>(maxLines)
        for (entry in entries) {
            entry.content.lineSequence()
                .map(String::trim)
                .filter(String::isNotEmpty)
                .forEach { line ->
                    val formatted = "[${entry.kind}] ${line.take(MAX_BREADCRUMB_LINE_CHARS)}"
                    if (lines.size == maxLines) lines.removeFirst()
                    lines.addLast(formatted)
                }
        }
        return lines.toList()
    }

    companion object {
        const val MAX_INLINE_LOG_CHARS = 12 * 1024
        const val MAX_TAIL_BREADCRUMB_LINES = 20
        private const val MAX_BREADCRUMB_LINE_CHARS = 320
    }
}

/** 仅扫描文本日志目录的来源描述；显式排除一切图像、截图与崩溃 dump 目录 */
internal class LogEvidenceSource(
    val root: File,
    val prefix: String = "",
    val skipDirs: Set<String> = emptySet(),
    val accepts: (relative: String) -> Boolean = { true },
) {
    companion object {
        private val SHELL_LOG_SKIP_DIRS = setOf("vision", "focus", "crash", "run", "export", "debug")
        private val SCREENSHOT_DIR_NAMES = setOf("on_error", "screenshots", "images")

        fun of(logDir: File, piRoot: File, piLogInclude: List<String>): List<LogEvidenceSource> {
            val shell = LogEvidenceSource(
                root = logDir,
                skipDirs = SHELL_LOG_SKIP_DIRS + SCREENSHOT_DIR_NAMES,
            )
            val agents = piLogInclude.groupBy(LogExportCollector::staticPrefix).map { (prefix, globs) ->
                val patterns = globs.map(LogExportCollector::globToRegex)
                val base = if (prefix.isEmpty()) "" else "$prefix/"
                LogEvidenceSource(
                    root = if (prefix.isEmpty()) piRoot else File(piRoot, prefix),
                    prefix = "pi/$base",
                    skipDirs = SCREENSHOT_DIR_NAMES,
                    accepts = { relative -> patterns.any { it.matches(base + relative) } },
                )
            }
            return listOf(shell) + agents
        }
    }
}

internal class LogStartSnapshot(
    val sources: List<LogEvidenceSource>,
    val startedAt: Long,
    val logLengths: Map<String, Long>,
    val warnings: List<String>,
)

internal class LogSlice(
    val source: RandomAccessFile,
    val archiveName: String,
    val start: Long,
    val end: Long,
)

internal class LogSelection(
    val logs: List<LogSlice>,
    val warnings: List<String>,
) : Closeable {
    override fun close() {
        logs.forEach { runCatching { it.source.close() } }
    }
}

/**
 * 纯文本失败日志尾巴采集器（零截图、零附件）。
 *
 * 任务开跑时记录各文本日志文件长度，仅在任务终态失败后读取该任务期间新写入的尾部片段；
 * 任务成功或取消时不读任何日志。显式跳过一切图片与二进制扩展名。
 */
internal object DiagnosticLogTail {

    private const val LOG_PRELUDE_BYTES = 16L * 1024
    private const val MAX_LOG_RAW_BYTES = 256L * 1024
    private const val MAX_LOG_FILE_BYTES = 128L * 1024
    private const val MAX_LOG_FILES = 32
    private const val MAX_DISCOVERY_ENTRIES = 2048
    private const val MAX_DISCOVERY_DEPTH = 8
    private const val MTIME_TOLERANCE_MS = 2_000L

    private val ALLOWED_LOG_EXTENSIONS = setOf("log", "txt", "out", "err")
    private val BLOCKED_EXTENSIONS = setOf(
        "png", "jpg", "jpeg", "webp", "bmp", "gif", "heic", "avif",
        "zip", "gz", "tar", "7z", "onnx", "so", "bin", "db", "apk", "dmp",
    )

    private data class FoundLog(val file: File, val archiveName: String)

    fun captureStart(
        sources: List<LogEvidenceSource>,
        startedAt: Long = System.currentTimeMillis(),
    ): LogStartSnapshot {
        val (files, warnings) = discoverLogs(sources)
        val lengths = HashMap<String, Long>(files.size)
        for (found in files) {
            lengths[found.archiveName] = found.file.length()
        }
        return LogStartSnapshot(sources, startedAt, lengths, warnings)
    }

    fun captureEnd(start: LogStartSnapshot): LogSelection {
        val (files, endWarnings) = discoverLogs(start.sources)
        val warnings = (start.warnings + endWarnings).toMutableList()
        val slices = mutableListOf<LogSlice>()
        for (found in files) {
            if (slices.size >= MAX_LOG_FILES) {
                if ("log_file_limit_reached:$MAX_LOG_FILES" !in warnings) {
                    warnings += "log_file_limit_reached:$MAX_LOG_FILES"
                }
                break
            }
            selectLog(found, start, warnings)?.let(slices::add)
        }
        return LogSelection(slices, warnings.distinct().sorted())
    }

    fun readLogs(selection: LogSelection): DiagnosticLogs {
        val warnings = selection.warnings.toMutableList()
        val entries = mutableListOf<DiagnosticLog>()
        var selectedRawBytes = 0L
        var truncated = false

        val sorted = selection.logs.sortedWith(compareBy({ logPriority(it.archiveName) }, { it.archiveName }))
        for (slice in sorted) {
            val remaining = MAX_LOG_RAW_BYTES - selectedRawBytes
            if (remaining <= 0) {
                truncated = true
                break
            }
            val selectedLength = slice.end - slice.start
            val readLength = minOf(selectedLength, MAX_LOG_FILE_BYTES, remaining)
            if (readLength <= 0) continue
            val bytes = try {
                slice.source.readRange(slice.end - readLength, readLength.toInt())
            } catch (e: IOException) {
                warnings += "read_log_failed:${slice.archiveName}:${e.message}"
                continue
            }
            val content = String(bytes, Charsets.UTF_8).trim('\u0000')
            if (content.isBlank()) continue
            selectedRawBytes += bytes.size
            truncated = truncated || readLength < selectedLength
            entries += DiagnosticLog(
                source = slice.archiveName,
                kind = logKind(slice.archiveName),
                content = content,
                rawBytes = bytes.size.toLong(),
            )
        }
        return DiagnosticLogs(entries, selectedRawBytes, truncated, warnings.distinct().sorted())
    }

    private fun selectLog(
        found: FoundLog,
        start: LogStartSnapshot,
        warnings: MutableList<String>,
    ): LogSlice? {
        val name = found.archiveName
        val length = found.file.length()
        val modified = modifiedSince(found.file.lastModified(), start.startedAt)
        val previous = start.logLengths[name]
        val from = when {
            length == 0L -> return null
            previous == null -> {
                if (!modified) return null
                0L
            }
            length > previous -> (previous - LOG_PRELUDE_BYTES).coerceAtLeast(0L)
            length == previous && modified -> (length - LOG_PRELUDE_BYTES).coerceAtLeast(0L)
            length < previous && modified -> 0L
            else -> return null
        }
        val raf = try {
            RandomAccessFile(found.file, "r")
        } catch (e: IOException) {
            warnings += "open_log_failed:$name:${e.message}"
            return null
        }
        val actualEnd = runCatching { raf.length() }.getOrElse {
            runCatching { raf.close() }
            return null
        }
        val boundedStart = from.coerceAtMost(actualEnd)
        if (actualEnd <= boundedStart) {
            runCatching { raf.close() }
            return null
        }
        return LogSlice(raf, name, boundedStart, actualEnd)
    }

    private fun discoverLogs(sources: List<LogEvidenceSource>): Pair<List<FoundLog>, List<String>> {
        val files = mutableListOf<FoundLog>()
        val warnings = mutableListOf<String>()
        var seen = 0

        for (source in sources) {
            if (!source.root.isDirectory) continue
            val pending = ArrayDeque<Pair<File, Int>>()
            pending.add(source.root to 0)
            while (pending.isNotEmpty()) {
                val (dir, depth) = pending.removeFirst()
                val children = dir.listFiles() ?: continue
                for (entry in children) {
                    seen++
                    if (seen > MAX_DISCOVERY_ENTRIES) {
                        val tag = "discovery_entry_limit_reached:$MAX_DISCOVERY_ENTRIES"
                        if (tag !in warnings) warnings += tag
                        return files to warnings
                    }
                    if (runCatching { Files.isSymbolicLink(entry.toPath()) }.getOrDefault(false)) continue
                    val lowerName = entry.name.lowercase()
                    when {
                        entry.isDirectory -> when {
                            lowerName in source.skipDirs -> Unit
                            depth >= MAX_DISCOVERY_DEPTH -> Unit
                            else -> pending.add(entry to depth + 1)
                        }
                        entry.isFile && isTextLogFile(entry) -> {
                            val rel = entry.relativeTo(source.root).invariantSeparatorsPath
                            if (source.accepts(rel)) {
                                files += FoundLog(entry, "${source.prefix}$rel")
                            }
                        }
                    }
                }
            }
        }
        return files to warnings
    }

    internal fun isTextLogFile(file: File): Boolean {
        val name = file.name.lowercase()
        val ext = file.extension.lowercase()
        if (ext in BLOCKED_EXTENSIONS) return false
        if (ext in ALLOWED_LOG_EXTENSIONS) return true
        // 轮转日志常见命名：maafw.log.1 / app.log.2026-12-06
        return ".log." in name
    }

    private fun modifiedSince(modified: Long, startedAt: Long): Boolean =
        modified != 0L && modified + MTIME_TOLERANCE_MS >= startedAt

    private fun RandomAccessFile.readRange(from: Long, length: Int): ByteArray {
        seek(from)
        val buffer = ByteArray(length)
        var filled = 0
        while (filled < length) {
            val read = read(buffer, filled, length - filled)
            if (read < 0) break
            filled += read
        }
        return if (filled == length) buffer else buffer.copyOf(filled)
    }

    private fun logPriority(archiveName: String): Int {
        val name = archiveName.substringAfterLast('/').lowercase()
        return when {
            name.startsWith("maafw.") -> 0
            name.startsWith("maa.log") -> 1
            name.startsWith("app.") -> 2
            else -> 3
        }
    }

    private fun logKind(archiveName: String): String = when (logPriority(archiveName)) {
        0 -> "maafw"
        1 -> "maa"
        2 -> "client"
        else -> "agent"
    }
}

internal class DiagnosticLogRecord(
    val level: SentryLogLevel,
    val body: String,
    val attributes: Map<String, Any>,
)

internal data class DiagnosticLogContext(
    val eventId: String,
    val runId: String,
    val taskId: Long?,
    val task: String,
    val failureNode: String,
    val failureStage: String,
    val traceId: String?,
    val spanId: String?,
)

/** 将单份脱敏日志切分为符合 Sentry Logs 体积预算的分片 */
internal fun DiagnosticLog.toRecords(context: DiagnosticLogContext): List<DiagnosticLogRecord> {
    val texts = mapOf(
        "diagnostic.reason" to "task_failure",
        "diagnostic.source" to source,
        "diagnostic.kind" to kind,
        "sentry.event_id" to context.eventId,
        "run.id" to context.runId,
        "task.name" to context.task,
        "failure.node" to context.failureNode,
        "failure.stage" to context.failureStage,
    )
    val attributes = buildMap<String, Any> {
        texts.forEach { (key, value) -> put(key, boundedAttribute(value)) }
        context.taskId?.let { put("task.id", it) }
        put("log.raw_bytes", rawBytes)
        context.traceId?.let { put(TRACE_ID_ATTRIBUTE, it) }
        context.spanId?.let { put(SPAN_ID_ATTRIBUTE, it) }
    }
    val chunks = chunkLogBody(content, MAX_CHUNK_BYTES)
    return chunks.mapIndexed { index, chunk ->
        DiagnosticLogRecord(
            level = logLevelOf(chunk),
            body = chunk,
            attributes = attributes + mapOf("log.chunk_index" to index, "log.chunk_count" to chunks.size),
        )
    }
}

internal fun chunkLogBody(content: String, budget: Int): List<String> {
    val safeBudget = budget.coerceAtLeast(MIN_LOG_BODY_BYTES)
    val chunks = mutableListOf<String>()
    var start = 0
    var cost = 0
    var index = 0
    while (index < content.length) {
        val codePoint = content.codePointAt(index)
        val size = serializedSize(codePoint)
        if (cost + size > safeBudget && index > start) {
            chunks += content.substring(start, index)
            start = index
            cost = 0
        }
        cost += size
        index += Character.charCount(codePoint)
    }
    if (start < content.length) chunks += content.substring(start)
    return chunks
}

internal fun SentryLogEvent.bindDiagnosticTrace() {
    val attrs = attributes ?: return
    runCatching {
        (attrs[TRACE_ID_ATTRIBUTE]?.value as? String)?.let { traceId = SentryId(it) }
        (attrs[SPAN_ID_ATTRIBUTE]?.value as? String)?.let { spanId = SpanId(it) }
    }
}

private fun serializedSize(codePoint: Int): Int = when {
    codePoint == '"'.code || codePoint == '\\'.code -> 2
    codePoint < 0x20 -> if (codePoint in SHORT_ESCAPES) 2 else 6
    codePoint == 0x2028 || codePoint == 0x2029 -> 6
    codePoint < 0x80 -> 1
    codePoint < 0x800 -> 2
    codePoint < 0x10000 -> 3
    else -> 4
}

private fun boundedAttribute(value: String): String =
    value.map { if (it.isISOControl()) '?' else it }.take(MAX_ATTRIBUTE_CHARS).joinToString("")

private fun logLevelOf(content: String): SentryLogLevel {
    val upper = content.uppercase()
    return when {
        "[FTL]" in upper || "[FATAL]" in upper -> SentryLogLevel.FATAL
        "[ERR]" in upper || "[ERROR]" in upper -> SentryLogLevel.ERROR
        "[WRN]" in upper || "[WARN]" in upper -> SentryLogLevel.WARN
        "[DBG]" in upper || "[DEBUG]" in upper -> SentryLogLevel.DEBUG
        else -> SentryLogLevel.INFO
    }
}

private const val MAX_CHUNK_BYTES = 5 * 1024
private const val MIN_LOG_BODY_BYTES = 512
private const val MAX_ATTRIBUTE_CHARS = 200
private const val TRACE_ID_ATTRIBUTE = "trace.id"
private const val SPAN_ID_ATTRIBUTE = "span.id"
private val SHORT_ESCAPES = setOf(0x08, 0x09, 0x0A, 0x0C, 0x0D)
