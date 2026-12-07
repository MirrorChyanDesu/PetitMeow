package com.aliothmoon.maafw.runner

/**
 * agent 写给用户看的一行：有的 agent 拿不到 Context 发 focus，就直接往 stdout 打 HTML
 * （MaaEnd go-service 的分辨率警告、任务失败提示都是这样）。MXU 对 agent 输出同样按富文本渲染
 *
 * 只认常见的 HTML 标签，不认任意 `<x>`：C++ 日志里的 `vector<int>`、Python traceback 的 `<module>`
 * 都会撞上宽松的写法。带 ANSI 转义的是终端日志，交给原来的配色那条路
 */
internal fun isUserFacingAgentLine(line: String): Boolean =
    '\u001B' !in line && USER_FACING_TAG.containsMatchIn(line)

private val USER_FACING_TAG = Regex(
    "<(span|br|b|i|u|s|a|p|div|font|strong|em|del|small|big|sub|sup|code|pre|hr|img|ul|ol|li|h[1-6]|" +
        "table|thead|tbody|tr|td|th|style)\\b[^>]*>",
    RegexOption.IGNORE_CASE,
)

/** 整批都是写给用户看的行 */
internal val RunnerEvent.AgentOutput.isUserFacing: Boolean
    get() = line.lineSequence().all(::isUserFacingAgentLine)

internal data class ParsedAgentLine(val kind: RunLogKind, val text: String)

private val STRUCTURED_PREFIXES: List<Pair<String, RunLogKind>> = listOf(
    "@@PETIT:INFO@@" to RunLogKind.Info,
    "@@PETIT:OK@@" to RunLogKind.Success,
    "@@PETIT:WARN@@" to RunLogKind.Warning,
    "@@PETIT:ERR@@" to RunLogKind.Error,
)

/**
 * 解析原生 agent 写给用户看的结构化进度行（stdout 单行 `@@PETIT:<LVL>@@ 正文`）。
 * 直接映射为 Info/Success/Warning/Error，进默认「进度」档且走纯文本渲染（避免 `_` 等字符被 Markdown 误解析）。
 */
internal fun parseStructuredAgentLine(line: String): ParsedAgentLine? {
    if ('\n' in line || '\r' in line) return null
    for ((prefix, kind) in STRUCTURED_PREFIXES) {
        if (line.startsWith(prefix)) {
            val rest = line.substring(prefix.length)
            if (rest.isEmpty() || rest[0] == ' ') {
                val body = rest.trimStart()
                if (body.isNotEmpty()) return ParsedAgentLine(kind, body)
            }
        }
    }
    return null
}

private fun isStructuredLine(line: String): Boolean =
    parseStructuredAgentLine(line) != null || isPetitMetricLine(line)

/**
 * 特权进程按窗口攒批，一批里可能前一行是终端日志、后一行就是写给用户看的 HTML 或结构化进度行，
 * 渲染与归档都不同：每条结构化行单独拆成一条，HTML 行与普通日志也各自成组
 */
internal fun RunnerEvent.AgentOutput.splitUserFacing(): List<RunnerEvent.AgentOutput> {
    val lines = line.lines()
    val hasStructured = !fromStderr && lines.any(::isStructuredLine)
    val hasHtml = lines.any(::isUserFacingAgentLine)
    if (lines.size == 1 || (!hasStructured && !hasHtml)) return listOf(this)
    val parts = mutableListOf<RunnerEvent.AgentOutput>()
    var i = 0
    while (i < lines.size) {
        if (!fromStderr && isStructuredLine(lines[i])) {
            parts += RunnerEvent.AgentOutput(lines[i], fromStderr = false)
            i++
            continue
        }
        val html = isUserFacingAgentLine(lines[i])
        val start = i
        i++
        while (
            i < lines.size &&
            !(!fromStderr && isStructuredLine(lines[i])) &&
            isUserFacingAgentLine(lines[i]) == html
        ) {
            i++
        }
        parts += RunnerEvent.AgentOutput(lines.subList(start, i).joinToString("\n"), fromStderr)
    }
    return parts
}
