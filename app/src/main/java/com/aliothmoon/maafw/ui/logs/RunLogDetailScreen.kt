package com.aliothmoon.maafw.ui.logs

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.log.RunLogDetailViewModel
import com.aliothmoon.maafw.runner.LogChannel
import com.aliothmoon.maafw.runner.LogSeverityFilter
import com.aliothmoon.maafw.runner.RunLogFilterState
import com.aliothmoon.maafw.runner.RunLogGroup
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.runner.RunSessionOutcome
import com.aliothmoon.maafw.runner.RunSessionRecord
import com.aliothmoon.maafw.runner.elapsedText
import com.aliothmoon.maafw.runner.filterSessionLogLines
import com.aliothmoon.maafw.runner.formatLogTimestamp
import com.aliothmoon.maafw.runner.formatSessionLinesRedactedJsonl
import com.aliothmoon.maafw.runner.formatSessionLinesRedactedText
import com.aliothmoon.maafw.runner.formatSingleLogRedactedText
import com.aliothmoon.maafw.runner.groupRunLog
import com.aliothmoon.maafw.runner.inferLogChannel
import com.aliothmoon.maafw.runner.inferSessionLineTaskNames
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.MaaTone
import com.aliothmoon.maafw.ui.components.ListPlaceholder
import com.aliothmoon.maafw.ui.components.MaaRunLogTaskHeader
import com.aliothmoon.maafw.ui.components.MaaToneBadge
import com.aliothmoon.maafw.ui.components.copyRedactedTextToClipboard
import com.aliothmoon.maafw.ui.components.rememberRunLogCardStyle
import com.aliothmoon.maafw.ui.components.rememberRunLogLevelPrefixes
import com.aliothmoon.maafw.ui.components.runLogLineFrame
import com.aliothmoon.maafw.ui.tasks.RunLogFilterStateSaver
import com.aliothmoon.maafw.ui.tasks.StructuredLogEntryRow
import kotlinx.coroutines.launch
import org.koin.androidx.compose.koinViewModel

/**
 * 一份历史日志的正文（二级页面）
 *
 * 正文是写入时就渲染好的成品文本，这里不再翻译——历史记录用当时的语言，
 * 与 `RunSessionRecord.Line` 的取舍一致；复用 [LogConsoleBar] 与 [StructuredLogEntryRow]
 * 提供级别/通道/关键词/正则筛选、错误跳转、三档密度、时间格式切换与脱敏文本/JSONL 复制。
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun RunLogDetailScreen(
    fileName: String,
    onBack: () -> Unit,
    viewModel: RunLogDetailViewModel = koinViewModel(),
) {
    val context = LocalContext.current
    val state by viewModel.uiState.collectAsStateWithLifecycle()
    LaunchedEffect(fileName) { viewModel.load(fileName) }

    var filterState by rememberSaveable(fileName, stateSaver = RunLogFilterStateSaver) {
        mutableStateOf(RunLogFilterState())
    }
    var errorJumpCursor by rememberSaveable(fileName) { mutableIntStateOf(0) }
    var highlightedLine by remember(fileName) { mutableStateOf<RunSessionRecord.Line?>(null) }
    var pendingJumpLine by remember(fileName) { mutableStateOf<RunSessionRecord.Line?>(null) }

    Scaffold(
        modifier = Modifier.fillMaxSize(),
        containerColor = MaterialTheme.colorScheme.background,
        topBar = {
            TopAppBar(
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
                title = { Text(stringResource(R.string.log_detail_title)) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(
                            imageVector = Icons.AutoMirrored.Filled.ArrowBack,
                            contentDescription = stringResource(R.string.common_back),
                        )
                    }
                },
            )
        },
    ) { padding ->
        val records = state.records
        val header = remember(records) { records.firstNotNullOfOrNull { it as? RunSessionRecord.Header } }
        val footer = remember(records) { records.lastOrNull() as? RunSessionRecord.Footer }
        val allLines = remember(records) { records.filterIsInstance<RunSessionRecord.Line>() }
        val taskByLine = remember(allLines) { inferSessionLineTaskNames(allLines) }
        val filterResult = remember(allLines, filterState) {
            filterSessionLogLines(allLines, filterState)
        }
        val filteredLines = filterResult.entries
        val errorLines = remember(filterResult) {
            filterResult.errorPositions.map { filteredLines[it] }
        }
        LaunchedEffect(errorLines.size) {
            if (errorLines.isEmpty()) {
                errorJumpCursor = 0
                highlightedLine = null
            } else if (errorJumpCursor >= errorLines.size) {
                errorJumpCursor = errorLines.lastIndex
            }
        }

        val groups = remember(filteredLines) { groupRunLog(filteredLines) }
        val startMillis = allLines.firstOrNull()?.atMillis
        // 一次只展开一条；按对象引用认，同一份只读快照中相同内容的两行仍是两个实例
        var expandedLine by remember(records) { mutableStateOf<RunSessionRecord.Line?>(null) }
        val toggled = remember(groups) { mutableStateMapOf<Int, Boolean>() }
        val detailRows by remember(header, groups, footer, toggled) {
            derivedStateOf { buildSessionDetailRows(header, groups, footer, toggled) }
        }

        val listState = rememberLazyListState()
        val scope = rememberCoroutineScope()

        fun jumpToError(nextCursor: Int) {
            if (errorLines.isEmpty()) return
            val wrapped = ((nextCursor % errorLines.size) + errorLines.size) % errorLines.size
            errorJumpCursor = wrapped
            val target = errorLines[wrapped]
            highlightedLine = target
            // 先读展开前的 detailRows，避免改动 toggled 后在 LazyColumn 重组前按旧项数滚动
            val preIndex = detailRows.indexOfFirst { it is SessionDetailRow.LineItem && it.line === target }
            if (preIndex >= 0) {
                pendingJumpLine = null
                scope.launch { listState.scrollToItem(preIndex) }
            } else {
                val ownerGroupIndex = groups.indexOfFirst { g -> g.start != null && g.lines.any { it === target } }
                if (ownerGroupIndex >= 0) {
                    toggled[ownerGroupIndex] = true
                }
                pendingJumpLine = target
            }
        }

        LaunchedEffect(detailRows, pendingJumpLine) {
            val target = pendingJumpLine ?: return@LaunchedEffect
            val rowIdx = detailRows.indexOfFirst { it is SessionDetailRow.LineItem && it.line === target }
            if (rowIdx >= 0) {
                pendingJumpLine = null
                listState.scrollToItem(rowIdx)
            }
        }

        val cardStyle = rememberRunLogCardStyle()
        val prefixes = rememberRunLogLevelPrefixes()

        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
        ) {
            if (allLines.isNotEmpty()) {
                LogConsoleBar(
                    state = filterState,
                    onStateChange = { updated -> filterState = updated },
                    matchedCount = filteredLines.size,
                    totalCount = filterResult.totalCount,
                    infoCount = filterResult.infoCount,
                    successCount = filterResult.successCount,
                    warnCount = filterResult.warnCount,
                    errorCount = filterResult.errorCount,
                    channelCounts = filterResult.channelCounts,
                    regexError = filterResult.regexError,
                    errorJumpIndex = errorJumpCursor,
                    errorJumpTotal = errorLines.size,
                    onPrevError = { jumpToError(errorJumpCursor - 1) },
                    onNextError = { jumpToError(errorJumpCursor + 1) },
                    onCopyRedactedText = {
                        val redacted = formatSessionLinesRedactedText(
                            lines = filteredLines,
                            timestampMode = filterState.timestampMode,
                        )
                        copyRedactedTextToClipboard(context, redacted)
                    },
                    onCopyRedactedJsonl = {
                        val redacted = formatSessionLinesRedactedJsonl(
                            lines = filteredLines,
                            taskByLine = taskByLine,
                        )
                        copyRedactedTextToClipboard(context, redacted, label = "PetitMeow Session Log JSONL")
                    },
                    showExtendedSeverities = true,
                    modifier = Modifier.padding(
                        horizontal = MaaDesignTokens.Spacing.lg,
                        vertical = MaaDesignTokens.Spacing.xs,
                    ),
                )
                HorizontalDivider(
                    thickness = MaaDesignTokens.Separator.thickness,
                    color = MaterialTheme.colorScheme.outlineVariant,
                )
            }

            Box(modifier = Modifier.weight(1f).fillMaxWidth()) {
                if (state.records.isEmpty()) {
                    ListPlaceholder(if (state.loading) R.string.common_loading else R.string.log_detail_empty)
                } else if (allLines.isNotEmpty() && filteredLines.isEmpty()) {
                    Column(
                        modifier = Modifier.align(Alignment.Center),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    ) {
                        Text(
                            text = stringResource(R.string.log_console_filter_empty),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        TextButton(
                            onClick = {
                                filterState = filterState.copy(
                                    query = "",
                                    severity = LogSeverityFilter.ALL,
                                    channel = null,
                                )
                            },
                        ) {
                            Text(stringResource(R.string.log_console_reset_filters))
                        }
                    }
                } else {
                    LazyColumn(
                        state = listState,
                        modifier = Modifier.fillMaxSize(),
                        contentPadding = PaddingValues(MaaDesignTokens.Spacing.lg),
                    ) {
                        items(detailRows, key = { it.key }, contentType = { it.contentType }) { row ->
                            when (row) {
                                is SessionDetailRow.SessionHeader -> HeaderBlock(row.header)
                                is SessionDetailRow.TaskHeader -> MaaRunLogTaskHeader(
                                    title = row.title,
                                    status = row.status,
                                    elapsed = row.elapsedMillis?.let(::elapsedText),
                                    warnings = row.warnings,
                                    expanded = row.expanded,
                                    expandable = row.expandable,
                                    style = cardStyle,
                                    closesCard = row.closesCard,
                                    onToggle = { toggled[row.groupIndex] = !row.expanded },
                                )
                                is SessionDetailRow.LineItem -> {
                                    val line = row.line
                                    val channel = remember(row.key, line) { inferLogChannel(line) }
                                    val formattedTime = formatLogTimestamp(
                                        atMillis = line.atMillis,
                                        mode = filterState.timestampMode,
                                        prevMillis = row.prevMillis,
                                        startMillis = startMillis,
                                    )
                                    StructuredLogEntryRow(
                                        entryKey = row.key,
                                        kind = line.kind,
                                        channel = channel,
                                        time = formattedTime,
                                        body = line.text,
                                        detail = line.detail,
                                        expanded = expandedLine === line,
                                        prefixes = prefixes,
                                        onToggle = { expandedLine = if (expandedLine === line) null else line },
                                        density = filterState.density,
                                        softWrap = filterState.softWrap,
                                        showSystemChannelBadge = filterState.channel == LogChannel.SYSTEM,
                                        searchQuery = filterState.query,
                                        useRegex = filterState.useRegex,
                                        compiledRegex = filterResult.compiledRegex,
                                        isJumpHighlighted = highlightedLine === line,
                                        onCopyRedacted = {
                                            val redacted = formatSingleLogRedactedText(
                                                atMillis = line.atMillis,
                                                kind = line.kind,
                                                text = line.text,
                                                detail = line.detail,
                                                taskMark = line.task,
                                                timestampMode = filterState.timestampMode,
                                                prevMillis = row.prevMillis,
                                                startMillis = startMillis,
                                            )
                                            copyRedactedTextToClipboard(context, redacted)
                                        },
                                        modifier = Modifier.runLogLineFrame(cardStyle, row.inCard, row.last),
                                    )
                                }
                                is SessionDetailRow.SessionFooter -> FooterBlock(row.footer)
                            }
                        }
                    }
                }
            }
        }
    }
}

private sealed interface SessionDetailRow {
    val key: Any
    val contentType: String

    data class SessionHeader(val header: RunSessionRecord.Header) : SessionDetailRow {
        override val key: Any get() = "header"
        override val contentType: String get() = "sessionHeader"
    }

    data class TaskHeader(
        val groupIndex: Int,
        val title: String,
        val status: RunLogTaskStatus,
        val elapsedMillis: Long?,
        val warnings: Int,
        val expanded: Boolean,
        val expandable: Boolean,
        val closesCard: Boolean,
    ) : SessionDetailRow {
        override val key: Any get() = "h$groupIndex"
        override val contentType: String get() = HEADER_CONTENT_TYPE
    }

    data class LineItem(
        override val key: String,
        val line: RunSessionRecord.Line,
        val inCard: Boolean,
        val last: Boolean,
        val prevMillis: Long?,
    ) : SessionDetailRow {
        override val contentType: String get() = "logLine"
    }

    data class SessionFooter(val footer: RunSessionRecord.Footer) : SessionDetailRow {
        override val key: Any get() = "footer"
        override val contentType: String get() = "sessionFooter"
    }
}

private fun buildSessionDetailRows(
    header: RunSessionRecord.Header?,
    groups: List<RunLogGroup<RunSessionRecord.Line>>,
    footer: RunSessionRecord.Footer?,
    toggled: Map<Int, Boolean>,
): List<SessionDetailRow> = buildList {
    header?.let { add(SessionDetailRow.SessionHeader(it)) }
    var prevMillis: Long? = null
    groups.forEachIndexed { index, group ->
        if (group.start == null) {
            group.lines.forEachIndexed { i, line ->
                add(
                    SessionDetailRow.LineItem(
                        key = "p$index-$i",
                        line = line,
                        inCard = false,
                        last = false,
                        prevMillis = prevMillis,
                    ),
                )
                prevMillis = line.atMillis
            }
            return@forEachIndexed
        }
        val isLast = index == groups.lastIndex
        // 文件里的都已经跑完：没有结束行的算中断，不算进行中
        val status = group.status(running = false, isLast = isLast)
        val expanded = toggled[index] ?: group.expandedByDefault(running = false, isLast = isLast)
        val showLines = expanded && group.lines.isNotEmpty()
        add(
            SessionDetailRow.TaskHeader(
                groupIndex = index,
                title = group.title.orEmpty(),
                status = status,
                elapsedMillis = group.elapsedMillis,
                warnings = group.warnings,
                expanded = expanded,
                expandable = group.lines.isNotEmpty(),
                closesCard = !showLines,
            ),
        )
        if (showLines) {
            group.lines.forEachIndexed { i, line ->
                add(
                    SessionDetailRow.LineItem(
                        key = "l$index-$i",
                        line = line,
                        inCard = true,
                        last = i == group.lines.lastIndex,
                        prevMillis = prevMillis,
                    ),
                )
                prevMillis = line.atMillis
            }
        }
    }
    footer?.let { add(SessionDetailRow.SessionFooter(it)) }
}

@Composable
private fun HeaderBlock(header: RunSessionRecord.Header) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(bottom = MaaDesignTokens.Spacing.sm),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xxs),
    ) {
        Text(
            text = stringResource(R.string.log_detail_started, logTimestamp(header.startedAt)),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.primary,
        )
        Text(
            text = stringResource(R.string.log_detail_tasks, header.tasks.joinToString(stringResource(R.string.common_list_separator))),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
    }
}

@Composable
private fun FooterBlock(footer: RunSessionRecord.Footer) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = MaaDesignTokens.Spacing.sm),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xxs),
    ) {
        HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Text(
                text = stringResource(R.string.log_detail_ended, logTimestamp(footer.endedAt)),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.weight(1f),
            )
            MaaToneBadge(
                text = stringResource(footer.outcome.labelRes()),
                tone = when (footer.outcome) {
                    RunSessionOutcome.COMPLETED -> MaaTheme.palette.success
                    RunSessionOutcome.COMPLETED_WITH_FAILURES,
                    RunSessionOutcome.CANCELLED,
                    RunSessionOutcome.NOT_RUN,
                    -> MaaTheme.palette.warning

                    // 调色板没有 danger 一档，就地拿 M3 的 error 对：整轮失败要与「部分失败」分得开
                    RunSessionOutcome.FAILED -> MaaTone(
                        content = MaterialTheme.colorScheme.error,
                        container = MaterialTheme.colorScheme.errorContainer,
                    )
                },
            )
        }
    }
}

private const val HEADER_CONTENT_TYPE = "taskHeader"

private fun RunSessionOutcome.labelRes(): Int = when (this) {
    RunSessionOutcome.COMPLETED -> R.string.log_outcome_completed
    RunSessionOutcome.COMPLETED_WITH_FAILURES -> R.string.log_outcome_completed_with_failures
    RunSessionOutcome.CANCELLED -> R.string.log_outcome_cancelled
    RunSessionOutcome.FAILED -> R.string.log_outcome_failed
    RunSessionOutcome.NOT_RUN -> R.string.log_outcome_not_run
}
