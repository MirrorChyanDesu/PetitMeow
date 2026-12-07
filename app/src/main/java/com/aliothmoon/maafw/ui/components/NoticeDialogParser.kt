package com.aliothmoon.maafw.ui.components

/**
 * 公告与开源许可弹窗的纯 Kotlin 文本解析器（无 Android 依赖，便于 JVM 单测校验）。
 */

internal data class AnnouncementSection(
    /** 去掉前导 `#` 后的原始标题文本；无标题纯文本段为 null */
    val title: String?,
    /** 胶囊标签页展示文案（已剥离常见行内 Markdown 语法标记） */
    val pillLabel: String?,
    /** 该节对应的正文 Markdown（不含自身标题行） */
    val body: String,
)

internal sealed interface NoticeBlock {
    data class Heading(val level: Int, val text: String) : NoticeBlock
    data class Paragraph(val text: String) : NoticeBlock
    data class BulletItem(val marker: String, val text: String) : NoticeBlock
    data class Quote(val text: String) : NoticeBlock
    data class CodeBlock(val code: String) : NoticeBlock
    data class Table(val headers: List<String>, val rows: List<List<String>>) : NoticeBlock
    data object Divider : NoticeBlock

    /** 仅对含原始 HTML 标签或图片的块回落到 Markwon，常规内容全走原生 Compose */
    data class RichFallback(val markdown: String) : NoticeBlock
}

internal enum class LicenseParagraphKind {
    CenteredTitle,
    SectionHeading,
    CopyrightHeader,
    SubClause,
    NoticeTemplate,
    Body,
}

internal data class LicenseParagraph(
    val kind: LicenseParagraphKind,
    val text: String,
)

private val ATX_HEADING_RE = Regex("""^(#{1,6})\s+(.+?)\s*#*$""")
private val FENCE_RE = Regex("""^\s*(```+|~~~+)""")
private val DIVIDER_RE = Regex("""^\s*(?:-{3,}|\*{3,}|_{3,})\s*$""")
private val BULLET_RE = Regex("""^\s*[-*+]\s+(.*)$""")
private val ORDERED_RE = Regex("""^\s*(\d+\.)\s+(.*)$""")
private val TABLE_ALIGN_RE = Regex("""^\|?(?:\s*:?-{2,}:?\s*\|)+\s*:?-{2,}:?\s*\|?$""")
private val RAW_HTML_OR_IMAGE_RE = Regex(
    """!\[[^\]]*]\([^)]+\)|</?(?:span|font|img|div|p|br|table|tr|td|th|a|b|i|u|strong|em|h[1-6]|ul|ol|li|center)\b""",
    RegexOption.IGNORE_CASE,
)
private val LICENSE_SECTION_RE = Regex("""^\s{0,3}\d+\.\s+.+""")
private val LICENSE_SUBCLAUSE_RE = Regex("""^\s{4,}[a-z0-9]+\)\s+.+""")
private val LICENSE_COPYRIGHT_RE = Regex("""^\s*Copyright\s+\(C\)""", RegexOption.IGNORE_CASE)

private val INLINE_LINK_STRIP_RE = Regex("""\[([^\]]+)]\([^)]+\)""")
private val INLINE_STYLE_STRIP_RE = Regex("""(\*\*|__|~~|`)""")

internal fun normalizeLineEndings(raw: String): String =
    raw.replace("\r\n", "\n").replace('\r', '\n')

/** 计算文件精确行数（忽略末尾单个换行符，与 `wc -l` / `Get-Content` 一致） */
internal fun countExactLines(raw: String): Int {
    val normalized = normalizeLineEndings(raw).removeSuffix("\n")
    if (normalized.isEmpty()) return 0
    return normalized.count { it == '\n' } + 1
}

internal fun isAgplV3FullText(raw: String): Boolean =
    raw.contains("GNU AFFERO GENERAL PUBLIC LICENSE") &&
        raw.contains("Version 3, 19 November 2007")

/**
 * 将 `welcome` 正文数组按 Markdown `##` / `###`（或 `#`）标题切分为独立公告节。
 *
 * - 同一段同时含 `##` 与 `###` 时按 `##` 切分，让 `###` 留在父公告正文内；
 * - 无任何 Markdown 标题时保留 `title = null`，外层弹窗只展示「全部公告」胶囊。
 */
internal fun parseAnnouncementSections(bodies: List<String>): List<AnnouncementSection> {
    val result = mutableListOf<AnnouncementSection>()
    for (raw in bodies) {
        val trimmed = normalizeLineEndings(raw).trim()
        if (trimmed.isEmpty()) continue
        result += splitSingleAnnouncementBody(trimmed)
    }
    return result
}

private fun splitSingleAnnouncementBody(normalized: String): List<AnnouncementSection> {
    val lines = normalized.split('\n')
    val headings = collectSectionHeadings(lines)
    if (headings.isEmpty()) {
        return listOf(AnnouncementSection(title = null, pillLabel = null, body = normalized))
    }

    val splitLevel = chooseSplitHeadingLevel(headings)
    val splitPoints = headings.filter { it.level == splitLevel }
    if (splitPoints.isEmpty()) {
        return listOf(AnnouncementSection(title = null, pillLabel = null, body = normalized))
    }

    val sections = mutableListOf<AnnouncementSection>()
    val firstIdx = splitPoints.first().lineIndex
    if (firstIdx > 0) {
        val preamble = lines.subList(0, firstIdx).joinToString("\n").trim()
        if (preamble.isNotEmpty()) {
            sections += AnnouncementSection(title = null, pillLabel = null, body = preamble)
        }
    }

    for (i in splitPoints.indices) {
        val start = splitPoints[i]
        val endExclusive = splitPoints.getOrNull(i + 1)?.lineIndex ?: lines.size
        val body = lines.subList(start.lineIndex + 1, endExclusive).joinToString("\n").trim()
        val cleanPill = stripInlineMarkdown(start.title).ifBlank { start.title }
        sections += AnnouncementSection(
            title = start.title,
            pillLabel = cleanPill,
            body = body,
        )
    }
    return sections
}

private data class HeadingHit(val lineIndex: Int, val level: Int, val title: String)

private fun collectSectionHeadings(lines: List<String>): List<HeadingHit> {
    val hits = mutableListOf<HeadingHit>()
    var fenceMarker: String? = null
    lines.forEachIndexed { idx, line ->
        val fence = FENCE_RE.find(line)?.groupValues?.get(1)
        if (fence != null) {
            val activeFence = fenceMarker
            if (activeFence == null) {
                fenceMarker = fence
            } else if (fence.first() == activeFence.first() && fence.length >= activeFence.length) {
                fenceMarker = null
            }
            return@forEachIndexed
        }
        if (fenceMarker != null) return@forEachIndexed

        val match = ATX_HEADING_RE.matchEntire(line.trim()) ?: return@forEachIndexed
        val level = match.groupValues[1].length
        if (level in 1..3) {
            hits += HeadingHit(idx, level, match.groupValues[2].trim())
        }
    }
    return hits
}

private fun chooseSplitHeadingLevel(headings: List<HeadingHit>): Int {
    val hasH2 = headings.any { it.level == 2 }
    val h1Count = headings.count { it.level == 1 }
    return when {
        h1Count >= 2 -> 1
        hasH2 -> 2
        headings.any { it.level == 3 } -> 3
        else -> 1
    }
}

private fun stripInlineMarkdown(text: String): String =
    text
        .replace(INLINE_LINK_STRIP_RE, "$1")
        .replace(INLINE_STYLE_STRIP_RE, "")
        .replace(Regex("""\*([^*]+)\*"""), "$1")
        .trim()

/** 将 Markdown 文本拆成适合 Compose `LazyColumn` 逐块渲染的轻量块列表 */
internal fun parseNoticeMarkdownBlocks(markdown: String): List<NoticeBlock> {
    val normalized = normalizeLineEndings(markdown).trim()
    if (normalized.isEmpty()) return emptyList()

    val lines = normalized.split('\n')
    val blocks = mutableListOf<NoticeBlock>()
    var i = 0
    while (i < lines.size) {
        val rawLine = lines[i]
        val trimmed = rawLine.trim()
        if (trimmed.isEmpty()) {
            i++
            continue
        }

        // 1. 围栏代码块
        val openFence = FENCE_RE.find(rawLine)?.groupValues?.get(1)
        if (openFence != null) {
            val codeLines = mutableListOf<String>()
            i++
            while (i < lines.size) {
                val closeFence = FENCE_RE.find(lines[i])?.groupValues?.get(1)
                if (closeFence != null && closeFence.first() == openFence.first() && closeFence.length >= openFence.length) {
                    i++
                    break
                }
                codeLines += lines[i]
                i++
            }
            blocks += NoticeBlock.CodeBlock(codeLines.joinToString("\n"))
            continue
        }

        // 2. 分割线
        if (DIVIDER_RE.matches(trimmed)) {
            blocks += NoticeBlock.Divider
            i++
            continue
        }

        // 3. ATX 标题
        val heading = ATX_HEADING_RE.matchEntire(trimmed)
        if (heading != null) {
            blocks += NoticeBlock.Heading(heading.groupValues[1].length, heading.groupValues[2].trim())
            i++
            continue
        }

        // 4. GFM 管道表格（至少含表头 + 对齐分隔行）
        if (rawLine.contains('|') && i + 1 < lines.size && TABLE_ALIGN_RE.matches(lines[i + 1].trim())) {
            val headers = splitTableRow(rawLine)
            i += 2
            val rows = mutableListOf<List<String>>()
            while (i < lines.size && lines[i].trim().isNotEmpty() && lines[i].contains('|')) {
                val cells = splitTableRow(lines[i])
                rows += if (cells.size < headers.size) {
                    cells + List(headers.size - cells.size) { "" }
                } else {
                    cells.take(headers.size)
                }
                i++
            }
            blocks += NoticeBlock.Table(headers = headers, rows = rows)
            continue
        }

        // 5. 引用块
        if (trimmed.startsWith(">")) {
            val quoteLines = mutableListOf<String>()
            while (i < lines.size && lines[i].trim().startsWith(">")) {
                quoteLines += lines[i].trim().removePrefix(">").trimStart()
                i++
            }
            val quoteText = quoteLines.joinToString("\n").trim()
            if (quoteText.isNotEmpty()) {
                blocks += NoticeBlock.Quote(quoteText)
            }
            continue
        }

        // 6. 无序 / 有序列表项
        val bullet = BULLET_RE.matchEntire(rawLine)
        if (bullet != null) {
            blocks += NoticeBlock.BulletItem(marker = "\u2022", text = bullet.groupValues[1].trim())
            i++
            continue
        }
        val ordered = ORDERED_RE.matchEntire(rawLine)
        if (ordered != null) {
            blocks += NoticeBlock.BulletItem(marker = ordered.groupValues[1], text = ordered.groupValues[2].trim())
            i++
            continue
        }

        // 7. 普通段落（遇到空行或新的块起手即截断）
        val paraLines = mutableListOf<String>()
        while (i < lines.size) {
            val cur = lines[i]
            val curTrim = cur.trim()
            if (curTrim.isEmpty()) break
            if (paraLines.isNotEmpty() && isBlockStart(lines, i)) break
            paraLines += curTrim
            i++
        }
        val paragraph = paraLines.joinToString("\n")
        blocks += if (RAW_HTML_OR_IMAGE_RE.containsMatchIn(paragraph)) {
            NoticeBlock.RichFallback(paragraph)
        } else {
            NoticeBlock.Paragraph(paragraph)
        }
    }
    return blocks
}

private fun isBlockStart(lines: List<String>, index: Int): Boolean {
    val raw = lines[index]
    val trimmed = raw.trim()
    return FENCE_RE.containsMatchIn(raw) ||
        DIVIDER_RE.matches(trimmed) ||
        ATX_HEADING_RE.matches(trimmed) ||
        trimmed.startsWith(">") ||
        BULLET_RE.matches(raw) ||
        ORDERED_RE.matches(raw) ||
        (raw.contains('|') && index + 1 < lines.size && TABLE_ALIGN_RE.matches(lines[index + 1].trim()))
}

private fun splitTableRow(rawLine: String): List<String> {
    var s = rawLine.trim()
    if (s.startsWith("|")) s = s.substring(1)
    if (s.endsWith("|") && !s.endsWith("\\|")) s = s.dropLast(1)
    val cells = mutableListOf<String>()
    val current = StringBuilder()
    var i = 0
    while (i < s.length) {
        if (s[i] == '\\' && i + 1 < s.length && s[i + 1] == '|') {
            current.append('|')
            i += 2
        } else if (s[i] == '|') {
            cells += current.toString().trim()
            current.setLength(0)
            i++
        } else {
            current.append(s[i])
            i++
        }
    }
    cells += current.toString().trim()
    return cells
}

/**
 * 按空行将纯文本开源许可证（如 661 行 AGPL-3.0-only）切分为 `LazyColumn` 段落项。
 *
 * 严格保留原文全部词句与顺序，不删减任何一行；仅将 72 列终端硬换行折叠为空格以便手机端自然折行。
 */
internal fun parseLicenseParagraphs(raw: String): List<LicenseParagraph> {
    val normalized = normalizeLineEndings(raw).removeSuffix("\n")
    if (normalized.isBlank()) return emptyList()

    val lines = normalized.split('\n')
    val paragraphs = mutableListOf<LicenseParagraph>()
    val bucket = mutableListOf<String>()

    fun flush() {
        if (bucket.isEmpty()) return
        paragraphs += classifyLicenseBlock(bucket)
        bucket.clear()
    }

    for (line in lines) {
        if (line.isBlank()) {
            flush()
        } else {
            bucket += line
        }
    }
    flush()
    return paragraphs
}

private fun classifyLicenseBlock(lines: List<String>): LicenseParagraph {
    val leadingSpaces = lines.map { line -> line.indexOfFirst { it != ' ' }.let { if (it < 0) 0 else it } }
    val firstLine = lines.first()

    if (leadingSpaces.all { it >= 10 }) {
        return LicenseParagraph(
            kind = LicenseParagraphKind.CenteredTitle,
            text = lines.joinToString("\n") { it.trim() },
        )
    }
    if (lines.size <= 5 && LICENSE_COPYRIGHT_RE.containsMatchIn(firstLine)) {
        return LicenseParagraph(
            kind = LicenseParagraphKind.CopyrightHeader,
            text = lines.joinToString("\n") { it.trim() },
        )
    }
    if (lines.size <= 2 && LICENSE_SECTION_RE.matches(firstLine)) {
        val joined = lines.joinToString(" ") { it.trim() }
        if (joined.length <= 120) {
            return LicenseParagraph(kind = LicenseParagraphKind.SectionHeading, text = joined)
        }
    }
    if (LICENSE_SUBCLAUSE_RE.matches(firstLine)) {
        return LicenseParagraph(
            kind = LicenseParagraphKind.SubClause,
            text = lines.joinToString(" ") { it.trim() },
        )
    }
    if (leadingSpaces.all { it >= 4 }) {
        val minIndent = leadingSpaces.minOrNull() ?: 0
        return LicenseParagraph(
            kind = LicenseParagraphKind.NoticeTemplate,
            text = lines.joinToString("\n") { it.drop(minIndent).trimEnd() },
        )
    }
    return LicenseParagraph(
        kind = LicenseParagraphKind.Body,
        text = lines.joinToString(" ") { it.trim() },
    )
}
