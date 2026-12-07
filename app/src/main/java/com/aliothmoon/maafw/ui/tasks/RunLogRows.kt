package com.aliothmoon.maafw.ui.tasks

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.ExpandLess
import androidx.compose.material.icons.outlined.ExpandMore
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.i18n.asString
import com.aliothmoon.maafw.runner.DEFAULT_MAX_HIGHLIGHTS
import com.aliothmoon.maafw.runner.LogChannel
import com.aliothmoon.maafw.runner.LogDensityMode
import com.aliothmoon.maafw.runner.RunLogEntry
import com.aliothmoon.maafw.runner.RunLogGroup
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.runner.inferLogChannel
import com.aliothmoon.maafw.runner.isErrorLevel
import com.aliothmoon.maafw.runner.prettyPrintJsonSafe
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.LogChannelBadge
import com.aliothmoon.maafw.ui.components.MaaMarkdown
import com.aliothmoon.maafw.ui.components.RunLogLevelPrefixes
import com.aliothmoon.maafw.ui.components.ansiAnnotated
import com.aliothmoon.maafw.ui.components.applySearchHighlights
import com.aliothmoon.maafw.ui.components.maaClickable
import com.aliothmoon.maafw.ui.components.rememberAnsiColorResolver
import com.aliothmoon.maafw.ui.components.runLogAccentColor
import com.aliothmoon.maafw.ui.components.runLogChannelTone
import com.aliothmoon.maafw.ui.components.runLogColor
import com.aliothmoon.maafw.ui.components.runLogLevelSemantics
import com.aliothmoon.maafw.ui.components.runLogSeverityGutter
import com.aliothmoon.maafw.ui.components.shortLabelRes
import kotlinx.coroutines.delay

private const val ROW_COPY_FEEDBACK_MS = 1_500L

/** 键按类型分开：表头是字符串、行是条目 id（Long），省略提示是固定串，互不相撞 */
internal sealed interface RunLogPanelRow {
    val key: Any
    val contentType: Int
}

/**
 * 只放表头要画的值，不放 [RunLogGroup]：它没有 equals，每批日志都是新实例，
 * 放进来的话表头每批都判不等、跟着重组
 */
internal data class RunLogHeaderRow(
    val title: String,
    val elapsedMillis: Long?,
    val warnings: Int,
    val expandable: Boolean,
    val startId: Long,
    val status: RunLogTaskStatus,
    val expanded: Boolean,
    val closesCard: Boolean,
) : RunLogPanelRow {
    override val key: Any get() = "h$startId"
    override val contentType: Int get() = 0
}

internal data class RunLogLineRow(
    val entry: RunLogEntry,
    val inCard: Boolean,
    val last: Boolean,
    val prevMillis: Long? = null,
) : RunLogPanelRow {
    override val key: Any get() = entry.id
    override val contentType: Int get() = 1
}

internal data class RunLogOmittedRow(val inCard: Boolean) : RunLogPanelRow {
    override val key: Any get() = OMITTED_ROW_KEY
    override val contentType: Int get() = 2
}

private const val OMITTED_ROW_KEY = "raw-omitted"

/** 收起的组只出表头；省略提示跟着它前面那条原始行走，所在组收起时一起藏 */
internal fun buildRunLogRows(
    groups: List<RunLogGroup<RunLogEntry>>,
    running: Boolean,
    toggled: Map<Long, Boolean>,
    omittedBefore: Long?,
): List<RunLogPanelRow> {
    val rows = ArrayList<RunLogPanelRow>()
    var previousLineMillis: Long? = null
    fun addLines(lines: List<RunLogEntry>, inCard: Boolean) {
        lines.forEachIndexed { i, entry ->
            if (entry.id == omittedBefore) rows += RunLogOmittedRow(inCard)
            rows += RunLogLineRow(
                entry = entry,
                inCard = inCard,
                last = inCard && i == lines.lastIndex,
                prevMillis = previousLineMillis,
            )
            previousLineMillis = entry.atMillis
        }
    }
    // 将上一组已结束任务之后、下一组开始之前发出的 Info 进度行（如「任务B 1/2」）归到下一组，
    // 避免错误显示在上一张「✓ 已完成」卡片内部，同时保持 RunLogGroups 底层契约不变。
    var carryToNext: List<RunLogEntry> = emptyList()
    groups.forEachIndexed { index, group ->
        val start = group.start
        val isLast = index == groups.lastIndex
        val endLine = group.end
        val rawLines = if (carryToNext.isEmpty()) group.lines else carryToNext + group.lines
        val groupLines: List<RunLogEntry>
        if (!isLast && endLine != null) {
            val splitAt = rawLines.indexOfLast { !(it.id > endLine.id && it.kind == RunLogKind.Info) } + 1
            groupLines = rawLines.subList(0, splitAt)
            carryToNext = rawLines.subList(splitAt, rawLines.size)
        } else {
            groupLines = rawLines
            carryToNext = emptyList()
        }
        if (start == null) {
            addLines(groupLines, inCard = false)
            return@forEachIndexed
        }
        val expanded = toggled[start.id] ?: group.expandedByDefault(running, isLast)
        val showLines = expanded && groupLines.isNotEmpty()
        rows += RunLogHeaderRow(
            title = group.title.orEmpty(),
            elapsedMillis = group.elapsedMillis,
            warnings = group.warnings,
            expandable = groupLines.isNotEmpty(),
            startId = start.id,
            status = group.status(running, isLast),
            expanded = expanded,
            closesCard = !showLines,
        )
        if (showLines) addLines(groupLines, inCard = true)
    }
    return rows
}

/** 省略提示那一行；完整记录在会话文件里，导出即可看到 */
@Composable
internal fun RawOmittedRow(count: Long, modifier: Modifier = Modifier) {
    val quantity = count.coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
    Text(
        text = pluralStringResource(R.plurals.run_log_raw_omitted, quantity, count),
        style = MaterialTheme.typography.labelSmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = modifier
            .fillMaxWidth()
            .padding(vertical = MaaDesignTokens.Spacing.xxs),
    )
}

@Composable
internal fun RunLogRow(
    entry: RunLogEntry,
    time: String,
    expanded: Boolean,
    prefixes: RunLogLevelPrefixes,
    onToggle: () -> Unit,
    modifier: Modifier = Modifier,
    resolvedBody: String? = null,
    density: LogDensityMode = LogDensityMode.COMFORTABLE,
    softWrap: Boolean = true,
    showSystemChannelBadge: Boolean = false,
    searchQuery: String = "",
    useRegex: Boolean = false,
    compiledRegex: Regex? = null,
    isJumpHighlighted: Boolean = false,
    onCopyRedacted: (() -> Unit)? = null,
) {
    val body = resolvedBody ?: entry.text.asString()
    val channel = remember(entry.id, entry.kind, body, entry.detail, entry.task) {
        inferLogChannel(entry.kind, body, entry.detail, entry.task)
    }
    StructuredLogEntryRow(
        entryKey = entry.id,
        kind = entry.kind,
        channel = channel,
        time = time,
        body = body,
        detail = entry.detail,
        expanded = expanded,
        prefixes = prefixes,
        onToggle = onToggle,
        modifier = modifier,
        density = density,
        softWrap = softWrap,
        showSystemChannelBadge = showSystemChannelBadge,
        searchQuery = searchQuery,
        useRegex = useRegex,
        compiledRegex = compiledRegex,
        isJumpHighlighted = isJumpHighlighted,
        onCopyRedacted = onCopyRedacted,
    )
}

/**
 * 实时日志面板与历史运行详情页共用的结构化日志行：
 * - 左侧 `2.5dp` 级别色条（[runLogSeverityGutter]）
 * - `tnum` 等宽时间戳 + 可选通道徽章（`AGENT`/`NAV`/`VISION`/`FW`/`APP`）
 * - `COMFORTABLE` / `COMPACT` / `RAW_MONO`（支持关闭自动换行时单行横向滚动）
 * - 关键词/正则命中高亮（单行最多 [DEFAULT_MAX_HIGHLIGHTS] 处，保留 ANSI 配色）
 * - 展开时才按需执行 [prettyPrintJsonSafe] 并展示一键「复制该条脱敏日志」按钮
 */
@Composable
internal fun StructuredLogEntryRow(
    entryKey: Any,
    kind: RunLogKind,
    channel: LogChannel,
    time: String,
    body: String,
    detail: String?,
    expanded: Boolean,
    prefixes: RunLogLevelPrefixes,
    onToggle: () -> Unit,
    modifier: Modifier = Modifier,
    density: LogDensityMode = LogDensityMode.COMFORTABLE,
    softWrap: Boolean = true,
    showSystemChannelBadge: Boolean = false,
    searchQuery: String = "",
    useRegex: Boolean = false,
    compiledRegex: Regex? = null,
    isJumpHighlighted: Boolean = false,
    onCopyRedacted: (() -> Unit)? = null,
) {
    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette
    val accentColor = runLogAccentColor(kind)
    val contentColor = runLogColor(kind)
    val highlightBg = palette.warning.container
    val highlightFg = palette.warning.content

    val ansiColor = rememberAnsiColorResolver()
    val hasActiveHighlight = searchQuery.isNotBlank() && (!useRegex || compiledRegex != null)
    val renderedBody = remember(
        body,
        kind,
        ansiColor,
        searchQuery,
        useRegex,
        compiledRegex,
        highlightBg,
        highlightFg,
    ) {
        val base = if (kind == RunLogKind.Agent || kind == RunLogKind.AgentError) {
            ansiAnnotated(body, ansiColor)
        } else {
            AnnotatedString(body)
        }
        applySearchHighlights(
            source = base,
            query = searchQuery,
            useRegex = useRegex,
            compiledRegex = compiledRegex,
            highlightBg = highlightBg,
            highlightFg = highlightFg,
            maxMatches = DEFAULT_MAX_HIGHLIGHTS,
        )
    }

    val isErrorRow = kind.isErrorLevel()
    val isWarnRow = kind == RunLogKind.Warning
    val rowBg = when {
        isJumpHighlighted -> scheme.errorContainer.copy(alpha = 0.52f)
        isErrorRow -> scheme.errorContainer.copy(alpha = 0.22f)
        isWarnRow -> palette.warning.container.copy(alpha = 0.14f)
        expanded -> scheme.surfaceContainerHighest.copy(alpha = 0.28f)
        else -> Color.Transparent
    }
    val rowShape = RoundedCornerShape(4.dp)
    val verticalPad = when (density) {
        LogDensityMode.COMFORTABLE -> 3.dp
        LogDensityMode.COMPACT -> 1.5.dp
        LogDensityMode.RAW_MONO -> 1.dp
    }
    val clickable = detail != null || onCopyRedacted != null

    Column(
        modifier = modifier
            .fillMaxWidth()
            .then(if (rowBg != Color.Transparent) Modifier.background(rowBg, rowShape) else Modifier)
            .runLogSeverityGutter(
                color = if (isJumpHighlighted) scheme.error else accentColor,
                width = 2.5.dp,
                insetVertical = if (density == LogDensityMode.COMFORTABLE) 2.dp else 1.dp,
            )
            .runLogLevelSemantics(prefixes, kind, body)
            .then(if (clickable) Modifier.maaClickable(pressScale = false, shape = rowShape, onClick = onToggle) else Modifier)
            .padding(start = 7.dp, end = MaaDesignTokens.Spacing.xs, top = verticalPad, bottom = verticalPad),
        verticalArrangement = Arrangement.spacedBy(if (density == LogDensityMode.COMFORTABLE) 3.dp else 2.dp),
    ) {
        val showChannelBadge = channel != LogChannel.SYSTEM || showSystemChannelBadge
        if (density == LogDensityMode.RAW_MONO) {
            val channelCode = stringResource(channel.shortLabelRes())
            val channelColor = runLogChannelTone(channel).content
            val metaColor = scheme.onSurfaceVariant
            val rawLine = remember(time, channelCode, channelColor, metaColor, renderedBody, contentColor) {
                buildAnnotatedString {
                    pushStyle(SpanStyle(color = metaColor))
                    append(time)
                    append(' ')
                    pop()
                    pushStyle(SpanStyle(color = channelColor, fontWeight = FontWeight.SemiBold))
                    append('[')
                    append(channelCode)
                    append("] ")
                    pop()
                    pushStyle(SpanStyle(color = contentColor))
                    append(renderedBody)
                    pop()
                }
            }
            val monoModifier = if (!softWrap) {
                Modifier
                    .weight(1f)
                    .horizontalScroll(rememberScrollState())
            } else {
                Modifier.weight(1f)
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.Top,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
            ) {
                Text(
                    text = rawLine,
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontSize = 10.5.sp,
                        lineHeight = 14.sp,
                        fontFeatureSettings = "tnum",
                    ),
                    softWrap = softWrap,
                    maxLines = if (softWrap) Int.MAX_VALUE else 1,
                    modifier = monoModifier,
                )
                if (detail != null) {
                    ExpandDetailChevron(expanded = expanded)
                }
            }
        } else {
            val isCompact = density == LogDensityMode.COMPACT
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(if (isCompact) 5.dp else MaaDesignTokens.Spacing.xs),
                verticalAlignment = Alignment.Top,
            ) {
                Text(
                    text = time,
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontSize = if (isCompact) 9.5.sp else 10.5.sp,
                        lineHeight = if (isCompact) 14.sp else 16.sp,
                        fontFeatureSettings = "tnum",
                    ),
                    color = scheme.onSurfaceVariant,
                    maxLines = 1,
                )
                if (showChannelBadge) {
                    LogChannelBadge(
                        channel = channel,
                        compact = isCompact,
                        modifier = Modifier.padding(top = if (isCompact) 1.dp else 1.5.dp),
                    )
                }
                Column(modifier = Modifier.weight(1f)) {
                    // PI 模板正文按协议支持 Markdown 与 HTML 子集；命中搜索时退回高亮纯文本以便定位
                    if (kind == RunLogKind.Focus && !hasActiveHighlight) {
                        MaaMarkdown(
                            text = body,
                            style = MaterialTheme.typography.labelSmall.copy(
                                lineHeight = if (isCompact) 14.sp else 16.sp,
                            ),
                            color = contentColor,
                        )
                    } else {
                        Text(
                            text = renderedBody,
                            style = MaterialTheme.typography.labelSmall.copy(
                                fontFamily = if (kind == RunLogKind.Verbose) FontFamily.Monospace else null,
                                lineHeight = if (isCompact) 14.sp else 16.sp,
                            ),
                            // ANSI 指定的颜色写在 span 上，压过这里的整行色；没指定的段落仍按 kind 走
                            color = contentColor,
                        )
                    }
                }
                if (detail != null) {
                    ExpandDetailChevron(expanded = expanded)
                }
            }
        }

        if (expanded) {
            ExpandedLogEntryDrawer(
                entryKey = entryKey,
                detail = detail,
                searchQuery = searchQuery,
                useRegex = useRegex,
                compiledRegex = compiledRegex,
                onCopyRedacted = onCopyRedacted,
            )
        }
    }
}

@Composable
private fun ExpandDetailChevron(expanded: Boolean) {
    Icon(
        imageVector = if (expanded) Icons.Outlined.ExpandLess else Icons.Outlined.ExpandMore,
        contentDescription = stringResource(R.string.run_log_toggle_detail),
        tint = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = Modifier
            .padding(top = 1.dp)
            .size(14.dp),
    )
}

@Composable
private fun ExpandedLogEntryDrawer(
    entryKey: Any,
    detail: String?,
    searchQuery: String,
    useRegex: Boolean,
    compiledRegex: Regex?,
    onCopyRedacted: (() -> Unit)?,
) {
    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette
    var copied by remember(entryKey) { mutableStateOf(false) }
    LaunchedEffect(copied) {
        if (copied) {
            delay(ROW_COPY_FEEDBACK_MS)
            copied = false
        }
    }

    if (detail == null) {
        if (onCopyRedacted != null) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.End,
            ) {
                CopyEntryButton(
                    copied = copied,
                    onClick = {
                        onCopyRedacted()
                        copied = true
                    },
                )
            }
        }
        return
    }

    // 仅在用户展开这一行时才美化 JSON，滚动折叠态零解析开销
    val prettyDetail = remember(entryKey, detail) { prettyPrintJsonSafe(detail) }
    val highlightBg = palette.warning.container
    val highlightFg = palette.warning.content
    val highlightedDetail = remember(prettyDetail, searchQuery, useRegex, compiledRegex, highlightBg, highlightFg) {
        applySearchHighlights(
            source = AnnotatedString(prettyDetail),
            query = searchQuery,
            useRegex = useRegex,
            compiledRegex = compiledRegex,
            highlightBg = highlightBg,
            highlightFg = highlightFg,
            maxMatches = DEFAULT_MAX_HIGHLIGHTS,
        )
    }

    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 2.dp),
        shape = RoundedCornerShape(MaaTheme.style.radii.inner),
        color = scheme.surfaceContainerHighest.copy(alpha = 0.55f),
        border = BorderStroke(MaaDesignTokens.Separator.thickness, scheme.outlineVariant),
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = MaaDesignTokens.Spacing.xs),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            if (onCopyRedacted != null) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Text(
                        text = "details_json",
                        style = MaterialTheme.typography.labelSmall.copy(
                            fontFamily = FontFamily.Monospace,
                            fontSize = 9.5.sp,
                        ),
                        color = scheme.onSurfaceVariant.copy(alpha = 0.8f),
                    )
                    CopyEntryButton(
                        copied = copied,
                        onClick = {
                            onCopyRedacted()
                            copied = true
                        },
                    )
                }
            }
            Text(
                text = highlightedDetail,
                style = MaterialTheme.typography.labelSmall.copy(
                    fontFamily = FontFamily.Monospace,
                    fontSize = 10.sp,
                    lineHeight = 14.sp,
                ),
                color = scheme.onSurfaceVariant,
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState()),
            )
        }
    }
}

@Composable
private fun CopyEntryButton(
    copied: Boolean,
    onClick: () -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette
    val shape = RoundedCornerShape(MaaTheme.style.radii.inner)
    val desc = stringResource(R.string.log_console_copy_entry)
    Surface(
        shape = shape,
        color = if (copied) palette.success.container else scheme.surface.copy(alpha = 0.75f),
        border = BorderStroke(
            MaaDesignTokens.Separator.thickness,
            if (copied) palette.success.content else scheme.outline,
        ),
        modifier = Modifier
            .semantics {
                contentDescription = desc
                role = Role.Button
            }
            .maaClickable(shape = shape, onClick = onClick),
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(3.dp),
        ) {
            Icon(
                imageVector = if (copied) Icons.Outlined.Check else Icons.Outlined.ContentCopy,
                contentDescription = null,
                tint = if (copied) palette.success.content else scheme.primary,
                modifier = Modifier.size(12.dp),
            )
            Text(
                text = stringResource(
                    if (copied) R.string.log_console_copied else R.string.log_console_copy_text,
                ),
                style = MaterialTheme.typography.labelSmall.copy(
                    fontSize = 10.sp,
                    fontWeight = FontWeight.Medium,
                ),
                color = if (copied) palette.success.content else scheme.primary,
                maxLines = 1,
            )
        }
    }
}
