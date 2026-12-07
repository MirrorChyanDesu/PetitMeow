package com.aliothmoon.maafw.ui.tasks

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.AccountTree
import androidx.compose.material.icons.outlined.Add
import androidx.compose.material.icons.outlined.AddTask
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.ExpandLess
import androidx.compose.material.icons.outlined.ExpandMore
import androidx.compose.material.icons.outlined.FilterListOff
import androidx.compose.material.icons.outlined.Layers
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material.icons.outlined.UnfoldMore
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.FilterChipDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.ResolvedConfiguredTask
import com.aliothmoon.maafw.domain.ResolvedRunConfiguration
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.domain.TaskCatalogGroup
import com.aliothmoon.maafw.domain.uniqueCopyLabel
import com.aliothmoon.maafw.runner.RunLogSnapshot
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.runner.groupRunLog
import com.aliothmoon.maafw.session.SessionIntent
import com.aliothmoon.maafw.telemetry.RunDiagnosticReport
import com.aliothmoon.maafw.telemetry.RunTaskDiagnostic
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.MaaTone
import com.aliothmoon.maafw.theme.OpaqueTheme
import com.aliothmoon.maafw.theme.isPureBlackSurface
import com.aliothmoon.maafw.ui.components.MaaEmptyState
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSelectableCard
import sh.calvin.reorderable.ReorderableItem
import sh.calvin.reorderable.rememberReorderableLazyListState
import java.util.Locale

data class TaskGroupMeta(
    val key: String,
    val label: String,
    val tone: MaaTone,
    val isUngrouped: Boolean = false,
)

internal data class TaskCategoryChipItem(
    val key: String?,
    val label: String,
    val enabledCount: Int,
    val totalCount: Int,
    val tone: MaaTone?,
)

data class TaskLastRunInfo(
    val status: RunLogTaskStatus,
    val durationMs: Long? = null,
    val errorCode: String? = null,
    val errorMessage: String? = null,
)

enum class TaskExecutionModeBadge {
    VIRTUAL_DISPLAY,
    FOREGROUND,
    ACCESSIBILITY_FALLBACK,
}

internal const val GROUP_KEY_GAME_CONTROL = "game_control"
internal const val GROUP_KEY_ROUTINE = "routine"
internal const val GROUP_KEY_PERIODIC = "periodic"
internal const val GROUP_KEY_MAPPING = "mapping"
internal const val GROUP_KEY_ASSIST = "assist"
internal const val GROUP_KEY_DEVELOPER = "developer"
internal const val GROUP_KEY_UNGROUPED = "ungrouped"

internal val CANONICAL_GROUP_ORDER = listOf(
    GROUP_KEY_GAME_CONTROL,
    GROUP_KEY_ROUTINE,
    GROUP_KEY_PERIODIC,
    GROUP_KEY_MAPPING,
    GROUP_KEY_ASSIST,
    GROUP_KEY_DEVELOPER,
)

internal val MAP_EDITOR_TASK_NAMES = setOf(
    "PetitIslandMapInit",
    "PetitIslandMapUpdate",
    "PetitAutoWoodcutting",
)

internal fun resolveExecutionModeBadge(runMode: RunMode, backend: RemoteBackend): TaskExecutionModeBadge = when {
    backend == RemoteBackend.ACCESSIBILITY -> TaskExecutionModeBadge.ACCESSIBILITY_FALLBACK
    runMode == RunMode.FOREGROUND -> TaskExecutionModeBadge.FOREGROUND
    else -> TaskExecutionModeBadge.VIRTUAL_DISPLAY
}

internal fun formatExactDurationMs(millis: Long): String {
    val safe = millis.coerceAtLeast(0L)
    if (safe < 1_000L) return "${safe}ms"
    if (safe < 60_000L) return String.format(Locale.ROOT, "%.1fs", safe / 1000.0)
    val totalSec = safe / 1000L
    val hours = totalSec / 3600L
    val minutes = (totalSec % 3600L) / 60L
    val seconds = totalSec % 60L
    return if (hours > 0L) {
        String.format(Locale.ROOT, "%dh %02dm %02ds", hours, minutes, seconds)
    } else {
        String.format(Locale.ROOT, "%dm %02ds", minutes, seconds)
    }
}

@Composable
internal fun buildTaskGroupIndex(
    catalog: List<TaskCatalogGroup>,
    tasks: List<ResolvedConfiguredTask>,
): Pair<Map<String, TaskGroupMeta>, List<TaskCategoryChipItem>> {
    val palette = MaaTheme.palette
    val accents = palette.accents

    val defaultLabels = mapOf(
        GROUP_KEY_GAME_CONTROL to stringResource(R.string.tasks_category_game_control),
        GROUP_KEY_ROUTINE to stringResource(R.string.tasks_category_routine),
        GROUP_KEY_PERIODIC to stringResource(R.string.tasks_category_periodic),
        GROUP_KEY_MAPPING to stringResource(R.string.tasks_category_mapping),
        GROUP_KEY_ASSIST to stringResource(R.string.tasks_category_assist),
        GROUP_KEY_DEVELOPER to stringResource(R.string.tasks_category_developer),
        GROUP_KEY_UNGROUPED to stringResource(R.string.tasks_ungrouped),
    )
    val allLabel = stringResource(R.string.tasks_category_all)

    fun toneForGroup(key: String, fallbackIdx: Int): MaaTone = when (key) {
        GROUP_KEY_GAME_CONTROL -> palette.info
        GROUP_KEY_ROUTINE -> palette.success
        GROUP_KEY_PERIODIC -> palette.violet
        GROUP_KEY_MAPPING -> palette.warning
        GROUP_KEY_ASSIST -> palette.info
        GROUP_KEY_DEVELOPER -> palette.neutral
        GROUP_KEY_UNGROUPED -> palette.neutral
        else -> accents[fallbackIdx % accents.size]
    }

    val groupByKey = LinkedHashMap<String, TaskGroupMeta>()
    val taskToGroupKey = HashMap<String, String>()

    catalog.forEachIndexed { idx, grp ->
        val key = if (grp.isUngrouped) GROUP_KEY_UNGROUPED else grp.groupName
        val label = if (grp.isUngrouped) {
            defaultLabels.getValue(GROUP_KEY_UNGROUPED)
        } else {
            grp.label.takeIf(String::isNotBlank) ?: defaultLabels[key] ?: key
        }
        groupByKey.putIfAbsent(
            key,
            TaskGroupMeta(
                key = key,
                label = label,
                tone = toneForGroup(key, idx),
                isUngrouped = grp.isUngrouped,
            ),
        )
        grp.tasks.forEach { item ->
            val current = taskToGroupKey[item.taskName]
            if (current == null || current == GROUP_KEY_UNGROUPED) {
                taskToGroupKey[item.taskName] = key
            }
        }
    }

    val metaByTaskName = HashMap<String, TaskGroupMeta>()
    val enabledCounts = HashMap<String, Int>()
    val totalCounts = HashMap<String, Int>()

    tasks.forEach { task ->
        val mapped = taskToGroupKey[task.taskName]
        val key = when {
            mapped != null && mapped != GROUP_KEY_UNGROUPED -> mapped
            task.taskName in MAP_EDITOR_TASK_NAMES -> GROUP_KEY_MAPPING
            else -> mapped ?: GROUP_KEY_UNGROUPED
        }
        val meta = groupByKey.getOrPut(key) {
            TaskGroupMeta(
                key = key,
                label = defaultLabels[key] ?: key,
                tone = toneForGroup(key, groupByKey.size),
                isUngrouped = key == GROUP_KEY_UNGROUPED,
            )
        }
        metaByTaskName[task.taskName] = meta
        totalCounts[key] = (totalCounts[key] ?: 0) + 1
        if (task.effectiveEnabled) {
            enabledCounts[key] = (enabledCounts[key] ?: 0) + 1
        }
    }

    val orderedKeys = buildList {
        CANONICAL_GROUP_ORDER.forEach { key ->
            if (key in groupByKey && ((totalCounts[key] ?: 0) > 0 || catalog.any { it.groupName == key })) {
                add(key)
            }
        }
        groupByKey.keys.forEach { key ->
            if (key !in this && key != GROUP_KEY_UNGROUPED && (totalCounts[key] ?: 0) > 0) {
                add(key)
            }
        }
        if ((totalCounts[GROUP_KEY_UNGROUPED] ?: 0) > 0) {
            add(GROUP_KEY_UNGROUPED)
        }
    }

    val totalEnabled = tasks.count { it.effectiveEnabled }
    val chips = buildList {
        add(
            TaskCategoryChipItem(
                key = null,
                label = allLabel,
                enabledCount = totalEnabled,
                totalCount = tasks.size,
                tone = null,
            ),
        )
        orderedKeys.forEach { key ->
            val meta = groupByKey[key] ?: return@forEach
            val total = totalCounts[key] ?: 0
            if (total == 0 && tasks.isNotEmpty()) return@forEach
            add(
                TaskCategoryChipItem(
                    key = key,
                    label = meta.label,
                    enabledCount = enabledCounts[key] ?: 0,
                    totalCount = total,
                    tone = meta.tone,
                ),
            )
        }
    }

    return metaByTaskName to chips
}

/** Merges persisted [RunDiagnosticReport] task outcomes with the current live [RunLogSnapshot]. */
internal fun deriveTaskLastRunMap(
    tasks: List<ResolvedConfiguredTask>,
    runLog: RunLogSnapshot,
    running: Boolean,
    latestReport: RunDiagnosticReport?,
    activeTaskName: String?,
): Map<String, TaskLastRunInfo> {
    val result = HashMap<String, TaskLastRunInfo>()
    latestReport?.tasks?.forEach { diag ->
        val status = when (diag.status) {
            RunTaskDiagnostic.STATUS_OK -> RunLogTaskStatus.Succeeded
            RunTaskDiagnostic.STATUS_FAILED -> RunLogTaskStatus.Failed
            RunTaskDiagnostic.STATUS_RUNNING -> RunLogTaskStatus.Running
            else -> RunLogTaskStatus.Interrupted
        }
        result[diag.taskId] = TaskLastRunInfo(
            status = status,
            durationMs = diag.durationMs,
            errorCode = diag.errorCode,
            errorMessage = diag.errorMessage,
        )
        if (diag.label.isNotBlank()) {
            result[diag.label] = result.getValue(diag.taskId)
        }
    }

    val groups = groupRunLog(runLog.progress)
    groups.forEachIndexed { idx, group ->
        val title = group.title ?: return@forEachIndexed
        val isLast = idx == groups.lastIndex
        val status = group.status(running = running, isLast = isLast)
        val existing = result[title]
        val updated = TaskLastRunInfo(
            status = status,
            durationMs = group.elapsedMillis ?: existing?.durationMs,
            errorCode = existing?.errorCode,
            errorMessage = existing?.errorMessage,
        )
        result[title] = updated
        tasks.filter { it.label == title || it.taskName == title }.forEach { t ->
            result[t.taskName] = updated
        }
    }

    if (running && !activeTaskName.isNullOrBlank()) {
        result[activeTaskName] = TaskLastRunInfo(status = RunLogTaskStatus.Running)
    }

    return result
}

/** Horizontal category `FilterChip` bar (`enabled/total` counts) + quick search & group-header toggles. */
@Composable
internal fun TaskCategoryFilterBar(
    chips: List<TaskCategoryChipItem>,
    selectedGroupKey: String?,
    onSelectGroup: (String?) -> Unit,
    searchVisible: Boolean,
    searchQuery: String,
    onToggleSearch: () -> Unit,
    onSearchQueryChange: (String) -> Unit,
    groupedView: Boolean,
    onToggleGroupedView: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides Dp.Unspecified) {
                LazyRow(
                    modifier = Modifier.weight(1f),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    items(chips, key = { it.key ?: "__all__" }) { chip ->
                        val selected = chip.key == selectedGroupKey
                        val chipText = stringResource(
                            R.string.tasks_category_count_fmt,
                            chip.label,
                            chip.enabledCount,
                            chip.totalCount,
                        )
                        val chipStyle = MaaTheme.style
                        val chipScheme = MaterialTheme.colorScheme
                        val tonalOnly = chipStyle.useTonalElevationOnly && !chipScheme.isPureBlackSurface()
                        FilterChip(
                            selected = selected,
                            onClick = {
                                onSelectGroup(if (selected && chip.key != null) null else chip.key)
                            },
                            label = {
                                Text(
                                    text = chipText,
                                    style = MaterialTheme.typography.labelSmall.copy(
                                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium,
                                        fontFeatureSettings = "tnum",
                                    ),
                                    maxLines = 1,
                                )
                            },
                            leadingIcon = chip.tone?.let { tone ->
                                {
                                    Box(
                                        modifier = Modifier
                                            .size(MaaDesignTokens.IconSize.dotSm)
                                            .clip(CircleShape)
                                            .background(tone.content),
                                    )
                                }
                            },
                            shape = RoundedCornerShape(chipStyle.radii.button),
                            colors = FilterChipDefaults.filterChipColors(
                                selectedContainerColor = chipScheme.primaryContainer,
                                selectedLabelColor = chipScheme.onPrimaryContainer,
                                containerColor = if (chipScheme.isPureBlackSurface()) {
                                    chipScheme.surfaceContainer
                                } else {
                                    chipScheme.surfaceContainerLow
                                },
                                labelColor = chipScheme.onSurfaceVariant,
                            ),
                            border = if (tonalOnly) {
                                null
                            } else {
                                FilterChipDefaults.filterChipBorder(
                                    enabled = true,
                                    selected = selected,
                                    borderColor = chipScheme.outlineVariant.copy(
                                        alpha = chipStyle.cardBorderAlpha.coerceAtLeast(0.65f),
                                    ),
                                    selectedBorderColor = chipScheme.primary.copy(alpha = 0.6f),
                                    borderWidth = chipStyle.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
                                )
                            },
                            modifier = Modifier.height(30.dp),
                        )
                    }
                }
                CompactFilterToggleButton(
                    icon = Icons.Outlined.AccountTree,
                    contentDescription = stringResource(R.string.tasks_filter_group_toggle),
                    active = groupedView && selectedGroupKey == null && searchQuery.isBlank(),
                    enabled = selectedGroupKey == null && searchQuery.isBlank(),
                    onClick = onToggleGroupedView,
                )
                CompactFilterToggleButton(
                    icon = if (searchVisible) Icons.Outlined.Close else Icons.Outlined.Search,
                    contentDescription = stringResource(R.string.tasks_filter_search_toggle),
                    active = searchVisible || searchQuery.isNotBlank(),
                    enabled = true,
                    onClick = onToggleSearch,
                )
            }
        }
        AnimatedVisibility(
            visible = searchVisible,
            enter = fadeIn() + expandVertically(),
            exit = fadeOut() + shrinkVertically(),
        ) {
            OutlinedTextField(
                value = searchQuery,
                onValueChange = onSearchQueryChange,
                placeholder = {
                    Text(
                        text = stringResource(R.string.tasks_search_placeholder),
                        style = MaterialTheme.typography.bodySmall,
                    )
                },
                leadingIcon = {
                    Icon(
                        imageVector = Icons.Outlined.Search,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                },
                trailingIcon = {
                    if (searchQuery.isNotEmpty()) {
                        IconButton(onClick = { onSearchQueryChange("") }) {
                            Icon(
                                imageVector = Icons.Outlined.Close,
                                contentDescription = stringResource(R.string.tasks_search_clear),
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                        }
                    }
                },
                singleLine = true,
                textStyle = MaterialTheme.typography.bodySmall,
                shape = RoundedCornerShape(MaaTheme.style.radii.card),
                modifier = Modifier.fillMaxWidth(),
            )
        }
    }
}

@Composable
private fun CompactFilterToggleButton(
    icon: ImageVector,
    contentDescription: String,
    active: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    val style = MaaTheme.style
    val scheme = MaterialTheme.colorScheme
    val tonalOnly = style.useTonalElevationOnly && !scheme.isPureBlackSurface()
    Surface(
        modifier = Modifier
            .size(30.dp)
            .clip(RoundedCornerShape(style.radii.button))
            .clickable(enabled = enabled, onClick = onClick),
        shape = RoundedCornerShape(style.radii.button),
        color = when {
            active -> scheme.primaryContainer
            scheme.isPureBlackSurface() -> scheme.surfaceContainer
            else -> scheme.surfaceContainerLow
        },
        border = if (tonalOnly) {
            null
        } else {
            BorderStroke(
                style.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
                if (active) scheme.primary.copy(alpha = 0.6f) else scheme.outlineVariant,
            )
        },
    ) {
        Box(contentAlignment = Alignment.Center) {
            Icon(
                imageVector = icon,
                contentDescription = contentDescription,
                tint = when {
                    !enabled -> scheme.onSurface.copy(alpha = MaaDesignTokens.Alpha.disabledContent)
                    active -> scheme.onPrimaryContainer
                    else -> scheme.onSurfaceVariant
                },
                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
            )
        }
    }
}

/** 任务列表与它的拖拽序；查看「全部」且未开启搜索/分组折叠时支持完整拖拽排序 */
@Composable
internal fun TaskList(
    active: ResolvedRunConfiguration,
    locked: Boolean,
    onIntent: (SessionIntent) -> Unit,
    onRequestAddTasks: () -> Unit,
    onEditTask: (String) -> Unit,
    modifier: Modifier = Modifier,
    selectedGroupKey: String? = null,
    searchQuery: String = "",
    groupedView: Boolean = false,
    groupLookup: Map<String, TaskGroupMeta> = emptyMap(),
    taskStatusLookup: Map<String, TaskLastRunInfo> = emptyMap(),
    onInspectTaskError: ((String) -> Unit)? = null,
    onResetFilter: (() -> Unit)? = null,
) {
    val copySuffix = stringResource(R.string.tasks_copy_suffix)
    var renamingTask by remember { mutableStateOf<ResolvedConfiguredTask?>(null) }

    if (active.tasks.isEmpty()) {
        MaaEmptyState(
            icon = Icons.Outlined.AddTask,
            title = stringResource(R.string.tasks_empty_task_title),
            hint = stringResource(R.string.tasks_empty_task_hint),
            modifier = modifier,
            action = {
                FilledTonalButton(onClick = onRequestAddTasks, enabled = !locked) {
                    Icon(
                        imageVector = Icons.Outlined.Add,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                    Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                    Text(stringResource(R.string.tasks_add_task))
                }
            },
        )
        return
    }

    val trimmedQuery = searchQuery.trim()
    val isFiltered = selectedGroupKey != null || trimmedQuery.isNotEmpty()
    val showGroupedSections = groupedView && !isFiltered

    if (isFiltered) {
        val visibleTasks = remember(active.tasks, selectedGroupKey, trimmedQuery, groupLookup) {
            active.tasks.filter { task ->
                val matchesGroup = selectedGroupKey == null ||
                    (groupLookup[task.taskName]?.key ?: GROUP_KEY_UNGROUPED) == selectedGroupKey
                val matchesQuery = trimmedQuery.isEmpty() ||
                    task.label.contains(trimmedQuery, ignoreCase = true) ||
                    task.taskName.contains(trimmedQuery, ignoreCase = true) ||
                    task.description?.contains(trimmedQuery, ignoreCase = true) == true
                matchesGroup && matchesQuery
            }
        }
        if (visibleTasks.isEmpty()) {
            MaaEmptyState(
                icon = Icons.Outlined.FilterListOff,
                title = stringResource(R.string.tasks_filter_empty_title),
                hint = stringResource(R.string.tasks_filter_empty_hint),
                modifier = modifier,
                action = onResetFilter?.let { reset ->
                    {
                        FilledTonalButton(onClick = reset) {
                            Text(stringResource(R.string.tasks_filter_reset))
                        }
                    }
                },
            )
            return
        }
        LazyColumn(
            modifier = modifier,
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
        ) {
            items(
                items = visibleTasks,
                key = { it.instanceId },
                contentType = { "task" },
            ) { task ->
                val lastRun = taskStatusLookup[task.taskName] ?: taskStatusLookup[task.label]
                TaskRow(
                    task = task,
                    locked = locked,
                    isDragging = false,
                    showDragHandle = false,
                    groupMeta = if (selectedGroupKey == null) groupLookup[task.taskName] else null,
                    lastRunInfo = lastRun,
                    onInspectError = if (lastRun?.status == RunLogTaskStatus.Failed && onInspectTaskError != null) {
                        { onInspectTaskError(task.taskName) }
                    } else {
                        null
                    },
                    onToggle = { enabled ->
                        onIntent(SessionIntent.ToggleTask(active.id, task.instanceId, enabled))
                    },
                    onRemove = {
                        onIntent(SessionIntent.RemoveTask(active.id, task.instanceId))
                    },
                    onDuplicate = {
                        val copyName = uniqueCopyLabel(task.label, copySuffix, active.tasks.map { it.label })
                        onIntent(SessionIntent.DuplicateTask(active.id, task.instanceId, copyName))
                    },
                    onRename = { renamingTask = task },
                    onClick = { onEditTask(task.instanceId) },
                    modifier = Modifier.animateItem(),
                )
            }
        }
    } else if (showGroupedSections) {
        val collapsedGroups = remember(active.id) { mutableStateMapOf<String, Boolean>() }
        val sections = remember(active.tasks, groupLookup) {
            val buckets = LinkedHashMap<String, MutableList<ResolvedConfiguredTask>>()
            active.tasks.forEach { task ->
                val key = groupLookup[task.taskName]?.key ?: GROUP_KEY_UNGROUPED
                buckets.getOrPut(key) { mutableListOf() }.add(task)
            }
            val orderedKeys = buildList {
                CANONICAL_GROUP_ORDER.forEach { if (it in buckets) add(it) }
                buckets.keys.forEach { if (it !in this && it != GROUP_KEY_UNGROUPED) add(it) }
                if (GROUP_KEY_UNGROUPED in buckets) add(GROUP_KEY_UNGROUPED)
            }
            orderedKeys.map { key ->
                val items = buckets.getValue(key)
                val meta = groupLookup[items.first().taskName]
                Triple(key, meta, items)
            }
        }
        LazyColumn(
            modifier = modifier,
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
        ) {
            sections.forEach { (groupKey, meta, groupTasks) ->
                val expanded = collapsedGroups[groupKey] != true
                val enabledCount = groupTasks.count { it.effectiveEnabled }
                item(key = "section-$groupKey", contentType = "group_header") {
                    TaskGroupSectionHeader(
                        label = meta?.label ?: stringResource(R.string.tasks_ungrouped),
                        tone = meta?.tone ?: MaaTheme.palette.neutral,
                        enabledCount = enabledCount,
                        totalCount = groupTasks.size,
                        expanded = expanded,
                        onToggle = { collapsedGroups[groupKey] = expanded },
                    )
                }
                if (expanded) {
                    items(
                        items = groupTasks,
                        key = { it.instanceId },
                        contentType = { "task" },
                    ) { task ->
                        val lastRun = taskStatusLookup[task.taskName] ?: taskStatusLookup[task.label]
                        TaskRow(
                            task = task,
                            locked = locked,
                            isDragging = false,
                            showDragHandle = false,
                            groupMeta = null,
                            lastRunInfo = lastRun,
                            onInspectError = if (lastRun?.status == RunLogTaskStatus.Failed && onInspectTaskError != null) {
                                { onInspectTaskError(task.taskName) }
                            } else {
                                null
                            },
                            onToggle = { enabled ->
                                onIntent(SessionIntent.ToggleTask(active.id, task.instanceId, enabled))
                            },
                            onRemove = {
                                onIntent(SessionIntent.RemoveTask(active.id, task.instanceId))
                            },
                            onDuplicate = {
                                val copyName = uniqueCopyLabel(task.label, copySuffix, active.tasks.map { it.label })
                                onIntent(SessionIntent.DuplicateTask(active.id, task.instanceId, copyName))
                            },
                            onRename = { renamingTask = task },
                            onClick = { onEditTask(task.instanceId) },
                            modifier = Modifier.animateItem(),
                        )
                    }
                }
            }
        }
    } else {
        // 拖拽用本地顺序，松手发 MoveTask；DataStore 回流后以权威顺序为准
        val canonicalIds = remember(active.tasks) { active.tasks.map { it.instanceId } }
        val canonicalState = rememberUpdatedState(canonicalIds)
        var pendingOrder by remember(active.id) { mutableStateOf<List<String>?>(null) }

        fun currentOrder(): List<String> {
            val canonical = canonicalState.value
            val pending = pendingOrder
            return if (pending != null && pending.toSet() == canonical.toSet()) pending else canonical
        }

        val listState = rememberLazyListState()
        val reorderableState = rememberReorderableLazyListState(listState) { from, to ->
            pendingOrder = currentOrder().toMutableList().apply {
                add(to.index, removeAt(from.index))
            }
        }
        val tasksById = remember(active.tasks) { active.tasks.associateBy { it.instanceId } }

        LazyColumn(
            state = listState,
            modifier = modifier,
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
        ) {
            items(
                items = currentOrder(),
                key = { it },
                contentType = { "task" },
            ) { instanceId ->
                val task = tasksById[instanceId] ?: return@items
                val lastRun = taskStatusLookup[task.taskName] ?: taskStatusLookup[task.label]
                ReorderableItem(reorderableState, key = instanceId) { isDragging ->
                    TaskRow(
                        task = task,
                        locked = locked,
                        isDragging = isDragging,
                        showDragHandle = true,
                        groupMeta = groupLookup[task.taskName],
                        lastRunInfo = lastRun,
                        onInspectError = if (lastRun?.status == RunLogTaskStatus.Failed && onInspectTaskError != null) {
                            { onInspectTaskError(task.taskName) }
                        } else {
                            null
                        },
                        dragHandleModifier = Modifier.draggableHandle(
                            enabled = !locked,
                            onDragStopped = {
                                val target = currentOrder().indexOf(instanceId)
                                val origin = canonicalState.value.indexOf(instanceId)
                                if (target >= 0 && origin >= 0 && target != origin) {
                                    onIntent(SessionIntent.MoveTask(active.id, instanceId, target))
                                }
                            },
                        ),
                        onToggle = { enabled ->
                            onIntent(SessionIntent.ToggleTask(active.id, task.instanceId, enabled))
                        },
                        onRemove = {
                            onIntent(SessionIntent.RemoveTask(active.id, task.instanceId))
                        },
                        onDuplicate = {
                            val copyName = uniqueCopyLabel(task.label, copySuffix, active.tasks.map { it.label })
                            onIntent(SessionIntent.DuplicateTask(active.id, task.instanceId, copyName))
                        },
                        onRename = { renamingTask = task },
                        onClick = { onEditTask(task.instanceId) },
                        modifier = Modifier.animateItem(),
                    )
                }
            }
        }
    }

    renamingTask?.let { task ->
        var name by remember(task.instanceId) {
            mutableStateOf(TextFieldValue(task.label, TextRange(0, task.label.length)))
        }
        OpaqueTheme {
            AlertDialog(
                onDismissRequest = { renamingTask = null },
                title = { Text(stringResource(R.string.tasks_rename_dialog_title)) },
                text = {
                    OutlinedTextField(
                        value = name,
                        onValueChange = { name = it },
                        singleLine = true,
                        label = { Text(stringResource(R.string.tasks_rename_label)) },
                    )
                },
                confirmButton = {
                    TextButton(onClick = {
                        onIntent(SessionIntent.RenameTask(active.id, task.instanceId, name.text.trim()))
                        renamingTask = null
                    }) { Text(stringResource(R.string.common_save)) }
                },
                dismissButton = {
                    TextButton(onClick = { renamingTask = null }) {
                        Text(stringResource(R.string.dialog_cancel))
                    }
                },
            )
        }
    }
}

@Composable
private fun TaskGroupSectionHeader(
    label: String,
    tone: MaaTone,
    enabledCount: Int,
    totalCount: Int,
    expanded: Boolean,
    onToggle: () -> Unit,
) {
    val style = MaaTheme.style
    val scheme = MaterialTheme.colorScheme
    val tonalOnly = style.useTonalElevationOnly && !scheme.isPureBlackSurface()
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(style.radii.button))
            .clickable(onClick = onToggle),
        shape = RoundedCornerShape(style.radii.button),
        color = if (scheme.isPureBlackSurface()) scheme.surfaceContainer else scheme.surfaceContainerLow,
        border = if (tonalOnly) {
            null
        } else {
            BorderStroke(
                style.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
                scheme.outlineVariant,
            )
        },
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            Box(
                modifier = Modifier
                    .size(MaaDesignTokens.IconSize.dotMd)
                    .clip(CircleShape)
                    .background(tone.content),
            )
            Text(
                text = label,
                style = MaterialTheme.typography.labelLarge,
                fontWeight = FontWeight.SemiBold,
                color = MaterialTheme.colorScheme.onSurface,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            Text(
                text = stringResource(R.string.tasks_group_header_count, enabledCount, totalCount),
                style = MaterialTheme.typography.labelSmall.copy(
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    fontFeatureSettings = "tnum",
                ),
                color = tone.content,
            )
            Icon(
                imageVector = if (expanded) Icons.Outlined.ExpandLess else Icons.Outlined.ExpandMore,
                contentDescription = stringResource(
                    if (expanded) R.string.tasks_group_collapse else R.string.tasks_group_expand,
                ),
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
            )
        }
    }
}

/**
 * 配置选择 +「添加任务」
 * 间距收紧；添加钮与配置卡同圆角 / 同描边厚度，高度拉齐成一组
 */
@Composable
internal fun ConfigurationSelectorRow(
    active: ResolvedRunConfiguration?,
    locked: Boolean,
    logOpen: Boolean,
    onSelectConfig: () -> Unit,
    onAddTasks: () -> Unit,
    onToggleLog: () -> Unit,
    modifier: Modifier = Modifier,
    showLogToggle: Boolean = true,
) {
    Row(
        modifier = modifier
            .fillMaxWidth()
            .height(ConfigRowHeight),
        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides Dp.Unspecified) {
            ConfigurationSelectorCard(
                active = active,
                locked = locked,
                onClick = onSelectConfig,
                modifier = Modifier
                    .weight(1f)
                    .fillMaxHeight(),
            )
            RowActionButton(
                onClick = onAddTasks,
                enabled = !locked && active != null,
                icon = MaaIcons.Add,
                label = stringResource(R.string.tasks_add_task),
            )
            if (showLogToggle) {
                RowActionButton(
                    onClick = onToggleLog,
                    enabled = true,
                    icon = null,
                    label = stringResource(if (logOpen) R.string.common_close else R.string.tasks_log),
                    active = logOpen,
                )
            }
        }
    }
}

/** 配置行三件套的统一高度：容得下一行 titleMedium，再低就压字了 */
private val ConfigRowHeight = 44.dp

@Composable
private fun RowActionButton(
    onClick: () -> Unit,
    enabled: Boolean,
    icon: ImageVector?,
    label: String,
    modifier: Modifier = Modifier,
    active: Boolean = false,
) {
    val style = MaaTheme.style
    val scheme = MaterialTheme.colorScheme
    val tonalOnly = style.useTonalElevationOnly && !scheme.isPureBlackSurface()
    MaaOutlinedButton(
        onClick = onClick,
        enabled = enabled,
        shape = RoundedCornerShape(style.radii.card),
        contentPadding = PaddingValues(horizontal = MaaDesignTokens.Spacing.md),
        colors = ButtonDefaults.outlinedButtonColors(
            containerColor = when {
                active && tonalOnly -> scheme.primaryContainer
                tonalOnly -> scheme.surfaceContainerLow
                else -> Color.Transparent
            },
            contentColor = if (active && tonalOnly) scheme.onPrimaryContainer else scheme.primary,
            disabledContentColor = scheme.onSurface.copy(alpha = MaaDesignTokens.Alpha.disabledContent),
        ),
        border = if (tonalOnly && !active) {
            null
        } else {
            BorderStroke(
                style.cardBorderWidth.coerceAtLeast(MaaDesignTokens.Separator.thickness),
                if (active) scheme.primary else scheme.outline.copy(alpha = style.cardBorderAlpha.coerceAtLeast(0.75f)),
            )
        },
        modifier = modifier.fillMaxHeight(),
    ) {
        if (icon != null) {
            Icon(
                imageVector = icon,
                contentDescription = null,
                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
            )
            Box(Modifier.size(MaaDesignTokens.Spacing.xs))
        }
        Text(text = label, maxLines = 1)
    }
}

@Composable
private fun ConfigurationSelectorCard(
    active: ResolvedRunConfiguration?,
    locked: Boolean,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    MaaSelectableCard(
        selected = false,
        onClick = onClick,
        enabled = !locked,
        modifier = modifier,
    ) {
        Row(
            modifier = Modifier
                .fillMaxHeight()
                .padding(horizontal = MaaDesignTokens.Spacing.md),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Icon(
                imageVector = Icons.Outlined.Layers,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(MaaDesignTokens.IconSize.md),
            )
            Text(
                text = active?.name ?: stringResource(R.string.config_select),
                style = MaterialTheme.typography.titleMedium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            Icon(
                imageVector = Icons.Outlined.UnfoldMore,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(MaaDesignTokens.IconSize.md),
            )
        }
    }
}
