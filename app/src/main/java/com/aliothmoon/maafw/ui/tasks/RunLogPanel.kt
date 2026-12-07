package com.aliothmoon.maafw.ui.tasks

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.interaction.DragInteraction
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.snapshots.SnapshotStateMap
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.i18n.resolve
import com.aliothmoon.maafw.runner.LogChannel
import com.aliothmoon.maafw.runner.LogDensityMode
import com.aliothmoon.maafw.runner.LogSeverityFilter
import com.aliothmoon.maafw.runner.LogTimestampMode
import com.aliothmoon.maafw.runner.RUN_LOG_CAPACITY
import com.aliothmoon.maafw.runner.RunLogEntry
import com.aliothmoon.maafw.runner.RunLogFilterState
import com.aliothmoon.maafw.runner.RunLogSnapshot
import com.aliothmoon.maafw.runner.elapsedText
import com.aliothmoon.maafw.runner.filterRunLogEntries
import com.aliothmoon.maafw.runner.formatEntriesRedactedJsonl
import com.aliothmoon.maafw.runner.formatEntriesRedactedText
import com.aliothmoon.maafw.runner.formatLogTimestamp
import com.aliothmoon.maafw.runner.formatSingleLogRedactedText
import com.aliothmoon.maafw.runner.groupRunLog
import com.aliothmoon.maafw.runner.inferEntryTaskNames
import com.aliothmoon.maafw.runner.isErrorLevel
import com.aliothmoon.maafw.runner.plainTextFallback
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.MaaChoiceChip
import com.aliothmoon.maafw.ui.components.MaaRunLogTaskHeader
import com.aliothmoon.maafw.ui.components.copyRedactedTextToClipboard
import com.aliothmoon.maafw.ui.components.maaClickable
import com.aliothmoon.maafw.ui.components.rememberRunLogCardStyle
import com.aliothmoon.maafw.ui.components.rememberRunLogLevelPrefixes
import com.aliothmoon.maafw.ui.components.runLogLineFrame
import com.aliothmoon.maafw.ui.logs.LogConsoleBar
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.flow.filter
import kotlinx.coroutines.launch

/**
 * 实时运行日志开发者控制台，就地停靠于任务页底部或悬浮窗日志页。
 *
 * - 保留「进度 / 全部」两档、诊断、导出与清空操作
 * - 集成折叠式 [LogConsoleBar]（级别/通道/关键词/正则/上(下)一条错误跳转/密度/时间格式/暂停跟随/脱敏复制）
 * - 高频日志突发安全：严禁 `animateScrollToItem`，所有过滤与计数均在 `remember` 中按快照增量缓存
 */
@Composable
internal fun RunLogPanel(
    /** 取值而不是值：这里才是真正显示日志的地方，订阅落在这一层 */
    entries: () -> RunLogSnapshot,
    /** 这一轮还没收尾：最后一组没等到结束行时算「进行中」，否则算「已中断」 */
    running: Boolean,
    onExport: () -> Unit,
    onClear: () -> Unit,
    modifier: Modifier = Modifier,
    onOpenDiagnostics: (() -> Unit)? = null,
) {
    val context = LocalContext.current
    val configuration = LocalConfiguration.current
    var essentialOnly by rememberSaveable { mutableStateOf(true) }
    var filterState by rememberSaveable(stateSaver = RunLogFilterStateSaver) {
        mutableStateOf(RunLogFilterState())
    }
    var following by rememberSaveable { mutableStateOf(true) }
    var userPaused by rememberSaveable { mutableStateOf(false) }
    var lastSeenMaxId by rememberSaveable { mutableLongStateOf(0L) }
    var errorJumpCursor by rememberSaveable { mutableIntStateOf(0) }
    var highlightedErrorId by remember { mutableStateOf<Long?>(null) }
    var pendingJumpErrorId by remember { mutableStateOf<Long?>(null) }

    val snapshot = entries()
    val visible = if (essentialOnly) snapshot.progress else snapshot.all
    val taskByEntryId = remember(snapshot, essentialOnly) {
        inferEntryTaskNames(visible)
    }
    val resolvedTexts = remember(snapshot, essentialOnly, configuration) {
        val map = HashMap<Long, String>(visible.size)
        for (entry in visible) {
            map[entry.id] = entry.text.resolve(context)
        }
        map
    }
    val filterResult = remember(snapshot, essentialOnly, resolvedTexts, filterState) {
        filterRunLogEntries(
            entries = visible,
            state = filterState,
            textOf = { resolvedTexts[it.id] ?: it.text.plainTextFallback() },
        )
    }
    val filteredEntries = filterResult.entries
    val errorEntryIds = remember(filterResult) {
        filterResult.errorPositions.map { filteredEntries[it].id }
    }
    LaunchedEffect(errorEntryIds.size) {
        if (errorEntryIds.isEmpty()) {
            errorJumpCursor = 0
            highlightedErrorId = null
        } else if (errorJumpCursor >= errorEntryIds.size) {
            errorJumpCursor = errorEntryIds.lastIndex
        }
    }

    val isLiveFollowing = following && !userPaused
    val latestVisibleId = visible.lastOrNull()?.id ?: 0L
    LaunchedEffect(latestVisibleId, isLiveFollowing, essentialOnly) {
        if (latestVisibleId == 0L || isLiveFollowing) {
            lastSeenMaxId = latestVisibleId
        }
    }
    val unreadCount = remember(visible, lastSeenMaxId, isLiveFollowing) {
        if (isLiveFollowing || visible.isEmpty()) {
            0
        } else {
            countIdsGreaterThan(visible, lastSeenMaxId)
        }
    }

    // 浮窗日志页也用这个面板，按快照记住：几百行不该每次重组都重切一遍
    val groups = remember(filteredEntries, filterState.hasActiveFilter) {
        groupRunLog(filteredEntries)
    }
    // 仅未启用筛选时在最老一条保留原始行前插省略提示
    val omittedBefore = if (!essentialOnly && !filterState.hasActiveFilter && snapshot.omittedRaw > 0) {
        snapshot.firstRawId
    } else {
        null
    }

    val rawUsed = (snapshot.all.size - snapshot.progress.size).coerceAtLeast(0)
    val showBufferBadge = snapshot.omittedRaw > 0 || (!essentialOnly && (rawUsed > 0 || snapshot.capacity > RUN_LOG_CAPACITY))
    val hasAnyErrors = remember(snapshot) {
        snapshot.all.any { it.kind.isErrorLevel() }
    }

    // 一次只展开一条：details_json 展开就是十来行，多条同时展开这个列表没法看了
    // 两者都要 saveable：悬浮窗切到别的页会把这块撤掉，回来还得是原样
    var expandedId by rememberSaveable { mutableStateOf<Long?>(null) }
    // 用户点过的分组以点过的为准，按起点行 id 记；没点过的走 RunLogGroup.expandedByDefault
    val toggled = rememberSaveable(saver = ToggledGroupsSaver) { mutableStateMapOf() }
    val rows by remember(groups, running, omittedBefore) {
        derivedStateOf { buildRunLogRows(groups, running, toggled, omittedBefore) }
    }
    val startMillis = visible.firstOrNull()?.atMillis
    val listState = rememberLazyListState()
    val scope = rememberCoroutineScope()

    fun triggerErrorJump(nextCursor: Int) {
        if (errorEntryIds.isEmpty()) return
        val wrapped = ((nextCursor % errorEntryIds.size) + errorEntryIds.size) % errorEntryIds.size
        errorJumpCursor = wrapped
        val targetId = errorEntryIds[wrapped]
        highlightedErrorId = targetId
        following = false
        // 先检查目标行是否已在当前已提交的 rows 中，再按需展开折叠组：
        // 若先改 toggled 再读 derivedStateOf，rows 会同步重算而 LazyColumn 尚未重组，导致滚动被旧表长度夹紧
        val preIndex = rows.indexOfFirst { it is RunLogLineRow && it.entry.id == targetId }
        if (preIndex >= 0) {
            pendingJumpErrorId = null
            scope.launch { listState.scrollToItem(preIndex) }
        } else {
            val ownerStartId = groups.firstOrNull { g -> g.start != null && g.lines.any { it.id == targetId } }?.start?.id
            if (ownerStartId != null) {
                toggled[ownerStartId] = true
            }
            pendingJumpErrorId = targetId
        }
    }

    LaunchedEffect(rows, pendingJumpErrorId) {
        val targetId = pendingJumpErrorId ?: return@LaunchedEffect
        val rowIndex = rows.indexOfFirst { it is RunLogLineRow && it.entry.id == targetId }
        if (rowIndex >= 0) {
            pendingJumpErrorId = null
            listState.scrollToItem(rowIndex)
        }
    }

    Column(
        modifier = modifier.fillMaxSize(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            MaaChoiceChip(
                label = stringResource(R.string.run_log_filter_progress),
                selected = essentialOnly,
                onClick = { essentialOnly = true },
            )
            MaaChoiceChip(
                label = stringResource(R.string.run_log_filter_all),
                selected = !essentialOnly,
                onClick = { essentialOnly = false },
            )
            Text(
                text = pluralStringResource(R.plurals.run_log_count, visible.size, visible.size),
                style = MaterialTheme.typography.bodySmall.copy(fontFeatureSettings = "tnum"),
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = MaaDesignTokens.Spacing.xs),
            )
            if (showBufferBadge) {
                val bufText = if (snapshot.omittedRaw > 0) {
                    stringResource(
                        R.string.log_console_buffer_usage_omitted,
                        rawUsed,
                        snapshot.capacity,
                        snapshot.omittedRaw,
                    )
                } else {
                    stringResource(
                        R.string.log_console_buffer_usage,
                        rawUsed,
                        snapshot.capacity,
                    )
                }
                Text(
                    text = bufText,
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontFeatureSettings = "tnum",
                        fontSize = 10.sp,
                    ),
                    color = if (snapshot.omittedRaw > 0) {
                        MaaTheme.palette.warning.content
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant
                    },
                    maxLines = 1,
                )
            }
            if (onOpenDiagnostics != null) {
                LogToolbarAction(
                    label = stringResource(R.string.run_log_diagnose),
                    enabled = true,
                    isAlert = hasAnyErrors,
                    onClick = onOpenDiagnostics,
                )
            }
            LogToolbarAction(stringResource(R.string.run_log_export), enabled = true, onClick = onExport)
            LogToolbarAction(
                stringResource(R.string.run_log_clear),
                enabled = snapshot.all.isNotEmpty(),
                onClick = onClear,
            )
        }

        LogConsoleBar(
            state = filterState,
            onStateChange = { updated -> filterState = updated },
            matchedCount = filteredEntries.size,
            totalCount = filterResult.totalCount,
            infoCount = filterResult.infoCount,
            successCount = filterResult.successCount,
            warnCount = filterResult.warnCount,
            errorCount = filterResult.errorCount,
            channelCounts = filterResult.channelCounts,
            regexError = filterResult.regexError,
            errorJumpIndex = errorJumpCursor,
            errorJumpTotal = errorEntryIds.size,
            onPrevError = { triggerErrorJump(errorJumpCursor - 1) },
            onNextError = { triggerErrorJump(errorJumpCursor + 1) },
            onCopyRedactedText = {
                val redacted = formatEntriesRedactedText(
                    entries = filteredEntries,
                    timestampMode = filterState.timestampMode,
                    textOf = { resolvedTexts[it.id] ?: it.text.plainTextFallback() },
                )
                copyRedactedTextToClipboard(context, redacted)
            },
            onCopyRedactedJsonl = {
                val redacted = formatEntriesRedactedJsonl(
                    entries = filteredEntries,
                    textOf = { resolvedTexts[it.id] ?: it.text.plainTextFallback() },
                    taskByEntryId = taskByEntryId,
                )
                copyRedactedTextToClipboard(context, redacted, label = "PetitMeow Redacted Logs JSONL")
            },
            following = isLiveFollowing,
            onToggleFollow = {
                if (isLiveFollowing) {
                    userPaused = true
                    following = false
                } else {
                    userPaused = false
                    following = true
                    lastSeenMaxId = latestVisibleId
                    if (rows.isNotEmpty()) {
                        scope.launch { listState.scrollToItem(rows.lastIndex) }
                    }
                }
            },
        )

        if (visible.isEmpty()) {
            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = stringResource(R.string.run_log_empty),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            return@Column
        }

        if (rows.isEmpty()) {
            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
                contentAlignment = Alignment.Center,
            ) {
                Column(
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                ) {
                    Text(
                        text = stringResource(R.string.log_console_filter_empty),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    LogToolbarAction(
                        label = stringResource(R.string.log_console_reset_filters),
                        enabled = true,
                        onClick = {
                            filterState = filterState.copy(
                                query = "",
                                severity = LogSeverityFilter.ALL,
                                channel = null,
                            )
                        },
                    )
                }
            }
            return@Column
        }

        val lastItemIndex = rows.lastIndex

        // 跟随底部是一个独立状态，只随用户的滚动或显式暂停改变：
        // 手指按下即停跟；若用户手动点了暂停，滚到底部也不会意外自动恢复
        LaunchedEffect(listState) {
            listState.interactionSource.interactions.collect {
                if (it is DragInteraction.Start) following = false
            }
        }
        val currentUserPaused by rememberUpdatedState(userPaused)
        LaunchedEffect(listState) {
            // 跳过首个值：那是进场时的静止态，不是用户滚完了；进场回底由切档那条负责
            snapshotFlow { listState.isScrollInProgress }
                .drop(1)
                .filter { !it }
                .collect {
                    if (!currentUserPaused) {
                        following = !listState.canScrollForward
                    }
                }
        }
        // 严禁 animateScrollToItem：高频突发日志下动画会排队打架导致卡顿
        LaunchedEffect(rows, isLiveFollowing) {
            if (isLiveFollowing && lastItemIndex >= 0) {
                listState.scrollToItem(lastItemIndex)
            }
        }
        // 跟随中可视高度变了（转屏、分屏改大小）就重新贴底
        val currentLastIndex by rememberUpdatedState(lastItemIndex)
        val currentFollowing by rememberUpdatedState(isLiveFollowing)
        LaunchedEffect(listState) {
            snapshotFlow { listState.layoutInfo.viewportSize.height }
                .drop(1)
                .distinctUntilChanged()
                .collect {
                    if (currentFollowing && currentLastIndex >= 0) {
                        listState.scrollToItem(currentLastIndex)
                    }
                }
        }
        // 切档是换了一份列表，直接回到底部接着跟
        LaunchedEffect(essentialOnly) {
            userPaused = false
            following = true
            lastSeenMaxId = visible.lastOrNull()?.id ?: 0L
            if (lastItemIndex >= 0) listState.scrollToItem(lastItemIndex)
        }

        val cardStyle = rememberRunLogCardStyle()
        val prefixes = rememberRunLogLevelPrefixes()
        Box(modifier = Modifier.weight(1f)) {
            LazyColumn(
                state = listState,
                modifier = Modifier.fillMaxSize(),
            ) {
                items(rows, key = { it.key }, contentType = { it.contentType }) { row ->
                    when (row) {
                        is RunLogHeaderRow -> MaaRunLogTaskHeader(
                            title = row.title,
                            status = row.status,
                            elapsed = row.elapsedMillis?.let(::elapsedText),
                            warnings = row.warnings,
                            expanded = row.expanded,
                            expandable = row.expandable,
                            style = cardStyle,
                            closesCard = row.closesCard,
                            onToggle = { toggled[row.startId] = !row.expanded },
                        )

                        is RunLogLineRow -> {
                            val body = resolvedTexts[row.entry.id] ?: row.entry.text.plainTextFallback()
                            val formattedTime = formatLogTimestamp(
                                atMillis = row.entry.atMillis,
                                mode = filterState.timestampMode,
                                prevMillis = row.prevMillis,
                                startMillis = startMillis,
                            )
                            RunLogRow(
                                entry = row.entry,
                                time = formattedTime,
                                expanded = expandedId == row.entry.id,
                                prefixes = prefixes,
                                onToggle = {
                                    expandedId = if (expandedId == row.entry.id) null else row.entry.id
                                },
                                resolvedBody = body,
                                density = filterState.density,
                                softWrap = filterState.softWrap,
                                showSystemChannelBadge = filterState.channel == LogChannel.SYSTEM,
                                searchQuery = filterState.query,
                                useRegex = filterState.useRegex,
                                compiledRegex = filterResult.compiledRegex,
                                isJumpHighlighted = highlightedErrorId == row.entry.id,
                                onCopyRedacted = {
                                    val redacted = formatSingleLogRedactedText(
                                        atMillis = row.entry.atMillis,
                                        kind = row.entry.kind,
                                        text = body,
                                        detail = row.entry.detail,
                                        taskMark = row.entry.task,
                                        timestampMode = filterState.timestampMode,
                                        prevMillis = row.prevMillis,
                                        startMillis = startMillis,
                                    )
                                    copyRedactedTextToClipboard(context, redacted)
                                },
                                modifier = Modifier.runLogLineFrame(cardStyle, row.inCard, row.last),
                            )
                        }

                        is RunLogOmittedRow -> RawOmittedRow(
                            count = snapshot.omittedRaw,
                            modifier = Modifier.runLogLineFrame(cardStyle, row.inCard, last = false),
                        )
                    }
                }
            }
            // 往上翻或手动暂停时浮出回底按钮，并附带未读新增行计数徽章
            ScrollToBottomButton(
                visible = !isLiveFollowing && (listState.canScrollForward || unreadCount > 0),
                unreadCount = unreadCount,
                onClick = {
                    userPaused = false
                    following = true
                    lastSeenMaxId = latestVisibleId
                    if (lastItemIndex >= 0) {
                        scope.launch { listState.scrollToItem(lastItemIndex) }
                    }
                },
                modifier = Modifier
                    .align(Alignment.BottomEnd)
                    .padding(MaaDesignTokens.Spacing.sm),
            )
        }
    }
}

/**
 * 利用 `RunLogEntry.id` 严格递增做二分统计，避免暂停期每次刷新线性扫描整段缓冲。
 */
private fun countIdsGreaterThan(entries: List<RunLogEntry>, thresholdId: Long): Int {
    if (entries.isEmpty()) return 0
    if (entries.last().id <= thresholdId) return 0
    if (entries.first().id > thresholdId) return entries.size
    var lo = 0
    var hi = entries.size
    while (lo < hi) {
        val mid = (lo + hi) ushr 1
        if (entries[mid].id <= thresholdId) lo = mid + 1 else hi = mid
    }
    return entries.size - lo
}

/**
 * 单拎出来：写在 Box 里时外层 Column 的 ColumnScope.AnimatedVisibility 会被隐式选中，
 * 那是给 Column 子项用的，在 Box 里调不了
 */
@Composable
private fun ScrollToBottomButton(
    visible: Boolean,
    unreadCount: Int,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    AnimatedVisibility(
        visible = visible,
        enter = fadeIn() + scaleIn(),
        exit = fadeOut() + scaleOut(),
        modifier = modifier,
    ) {
        val scheme = MaterialTheme.colorScheme
        val shape = RoundedCornerShape(999.dp)
        val desc = stringResource(R.string.run_log_scroll_to_bottom)
        val hasUnread = unreadCount > 0
        Surface(
            shape = shape,
            color = if (hasUnread) scheme.primaryContainer else scheme.secondaryContainer,
            contentColor = if (hasUnread) scheme.onPrimaryContainer else scheme.onSecondaryContainer,
            border = BorderStroke(
                MaaDesignTokens.Separator.thickness,
                if (hasUnread) scheme.primary.copy(alpha = 0.65f) else scheme.outline,
            ),
            shadowElevation = 3.dp,
            modifier = Modifier
                .semantics {
                    contentDescription = desc
                    role = Role.Button
                }
                .maaClickable(shape = shape, onClick = onClick),
        ) {
            Row(
                modifier = Modifier.padding(
                    horizontal = if (hasUnread) 10.dp else 8.dp,
                    vertical = 8.dp,
                ),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(3.dp),
            ) {
                if (hasUnread) {
                    Text(
                        text = stringResource(R.string.log_console_unread_count, unreadCount),
                        style = MaterialTheme.typography.labelSmall.copy(
                            fontFamily = FontFamily.Monospace,
                            fontFeatureSettings = "tnum",
                            fontWeight = FontWeight.SemiBold,
                        ),
                        maxLines = 1,
                    )
                }
                Icon(
                    imageVector = Icons.Filled.KeyboardArrowDown,
                    contentDescription = null,
                    modifier = Modifier.size(18.dp),
                )
            }
        }
    }
}

/**
 * 工具栏右侧的「导出 / 清空」：文字样式与内边距照抄 [MaaChoiceChip]，整行高度就等于筛选胶囊
 *
 * 换成 M3 TextButton 会被 40dp 最小高度与 48dp 触控区撑高，胶囊居中后上方多出一截，
 * 和任务列表顶上的间距对不齐
 */
@Composable
private fun LogToolbarAction(
    label: String,
    enabled: Boolean,
    isAlert: Boolean = false,
    onClick: () -> Unit,
) {
    Text(
        text = label,
        style = MaterialTheme.typography.bodySmall.copy(fontWeight = FontWeight.Medium),
        color = if (isAlert) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.primary,
        maxLines = 1,
        modifier = Modifier
            .clip(RoundedCornerShape(MaaTheme.style.radii.button))
            .alpha(if (enabled) 1f else 0.5f)
            .maaClickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = MaaDesignTokens.Spacing.sm),
    )
}

/** 只存用户点过的分组，摊平成 [id, expanded, id, expanded, …]；Long 与 Boolean 都进得了 Bundle */
private val ToggledGroupsSaver = listSaver<SnapshotStateMap<Long, Boolean>, Any>(
    save = { map -> map.flatMap { (id, expanded) -> listOf(id, expanded) } },
    restore = { flat ->
        mutableStateMapOf<Long, Boolean>().apply {
            flat.chunked(2).forEach { (id, expanded) -> put(id as Long, expanded as Boolean) }
        }
    },
)

internal val RunLogFilterStateSaver = listSaver<RunLogFilterState, Any>(
    save = { s ->
        listOf(
            s.query,
            s.useRegex,
            s.severity.name,
            s.channel?.name.orEmpty(),
            s.density.name,
            s.timestampMode.name,
            s.softWrap,
        )
    },
    restore = { raw ->
        RunLogFilterState(
            query = raw[0] as String,
            useRegex = raw[1] as Boolean,
            severity = runCatching { LogSeverityFilter.valueOf(raw[2] as String) }
                .getOrDefault(LogSeverityFilter.ALL),
            channel = (raw[3] as String).takeIf(String::isNotEmpty)?.let { name ->
                runCatching { LogChannel.valueOf(name) }.getOrNull()
            },
            density = runCatching { LogDensityMode.valueOf(raw[4] as String) }
                .getOrDefault(LogDensityMode.COMFORTABLE),
            timestampMode = runCatching { LogTimestampMode.valueOf(raw[5] as String) }
                .getOrDefault(LogTimestampMode.CLOCK_MS),
            softWrap = raw[6] as Boolean,
        )
    },
)
