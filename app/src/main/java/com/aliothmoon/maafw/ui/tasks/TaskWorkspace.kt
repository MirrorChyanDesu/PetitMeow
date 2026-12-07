package com.aliothmoon.maafw.ui.tasks

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.tween
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.PlaylistAdd
import androidx.compose.material.icons.outlined.KeyboardArrowDown
import androidx.compose.material.icons.outlined.KeyboardArrowUp
import androidx.compose.material.icons.outlined.OpenInFull
import androidx.compose.material.icons.outlined.CloseFullscreen
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.ResolvedRunConfiguration
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.runner.RunLogSnapshot
import com.aliothmoon.maafw.session.SessionIntent
import com.aliothmoon.maafw.session.SessionUiState
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaMotion
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.MaaEmptyState

/**
 * 任务编辑内层：配置行、任务列表、sheet。外壳（预览 / 启停 / 悬浮窗 chrome）各自另排
 *
 * [showLogToggle] 为 true 时日志就地替换列表（任务页）；悬浮窗用 tab 承载日志，关掉这一颗
 */
@Composable
internal fun TaskWorkspace(
    state: SessionUiState,
    runLog: () -> RunLogSnapshot,
    onExportLogs: () -> Unit,
    onIntent: (SessionIntent) -> Unit,
    showLogToggle: Boolean,
    /** 主 pager 会预组合相邻页：停在别的页、或二级页盖在上面时，收日志不该抢走返回键 */
    backEnabled: Boolean,
    /** 变了就打开日志；悬浮窗不传 */
    runLogRequest: Int = 0,
    modifier: Modifier = Modifier,
) {
    val locked = state.configurationLocked
    val active = state.activeConfiguration

    var showAddTasks by rememberSaveable { mutableStateOf(false) }
    var editingTaskInstanceId by rememberSaveable { mutableStateOf<String?>(null) }
    var showConfigSheet by rememberSaveable { mutableStateOf(false) }
    var showRunLog by rememberSaveable { mutableStateOf(false) }
    var logExpandedFull by rememberSaveable { mutableStateOf(false) }
    val logOpen = showLogToggle && showRunLog
    // 记下处理过的那次：首次组合与转屏重建时请求号没变，不该自己打开
    var handledLogRequest by rememberSaveable { mutableIntStateOf(runLogRequest) }
    LaunchedEffect(runLogRequest) {
        if (runLogRequest != handledLogRequest) {
            handledLogRequest = runLogRequest
            showRunLog = true
            logExpandedFull = false
        }
    }

    Column(
        modifier = modifier.fillMaxSize(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
    ) {
        ConfigurationSelectorRow(
            active = active,
            locked = locked,
            logOpen = logOpen,
            onSelectConfig = { showConfigSheet = true },
            onAddTasks = { showAddTasks = true },
            onToggleLog = {
                showRunLog = !showRunLog
                if (!showRunLog) logExpandedFull = false
            },
            showLogToggle = showLogToggle,
        )

        // 任务列表常驻上方，运行日志固定在下方分屏/抽屉区域（不再顶替任务列表）
        if (!logOpen || !logExpandedFull) {
            TaskWorkspaceBody(
                logOpen = false,
                active = active,
                locked = locked,
                runLog = runLog,
                onExportLogs = onExportLogs,
                onIntent = onIntent,
                onRequestAddTasks = { showAddTasks = true },
                onEditTask = { editingTaskInstanceId = it },
                modifier = Modifier.weight(if (logOpen) 0.44f else 1f),
            )
        }

        if (showLogToggle) {
            AnimatedVisibility(
                visible = logOpen,
                enter = fadeIn(tween(FadeInMillis)) + expandVertically(tween(FadeInMillis)),
                exit = fadeOut(tween(FadeOutMillis)) + shrinkVertically(tween(FadeOutMillis)),
                modifier = if (logOpen) Modifier.weight(if (logExpandedFull) 1f else 0.56f) else Modifier,
            ) {
                BottomRunLogDock(
                    runLog = runLog,
                    running = locked,
                    expandedFull = logExpandedFull,
                    onToggleFull = { logExpandedFull = !logExpandedFull },
                    onClose = {
                        showRunLog = false
                        logExpandedFull = false
                    },
                    onExport = onExportLogs,
                    onClear = { onIntent(SessionIntent.ClearRunLog) },
                    modifier = Modifier.fillMaxSize(),
                )
            }
            if (!logOpen) {
                CollapsedLogBar(
                    runLog = runLog,
                    running = locked,
                    onOpen = {
                        showRunLog = true
                        logExpandedFull = false
                    },
                )
            }
        }
    }

    BackHandler(enabled = logOpen && backEnabled) {
        if (logExpandedFull) logExpandedFull = false else showRunLog = false
    }

    if (showAddTasks && active != null) {
        AddTasksSheet(
            catalog = state.taskCatalog,
            locked = locked,
            onConfirm = { orderedNames ->
                onIntent(SessionIntent.ConfirmAddTasks(active.id, orderedNames))
                showAddTasks = false
            },
            onDismiss = { showAddTasks = false },
        )
    }

    val editingTask = editingTaskInstanceId?.let { id -> active?.tasks?.firstOrNull { it.instanceId == id } }
    if (editingTask != null && active != null) {
        TaskOptionSheet(
            task = editingTask,
            locked = locked,
            onSetOption = { optionName, value ->
                onIntent(SessionIntent.SetTaskOption(active.id, editingTask.instanceId, optionName, value))
            },
            onDismiss = { editingTaskInstanceId = null },
            // 没勾选的不当起点：起点顺延到下一条已勾选的，用户点的和跑的就对不上了
            canRunFromHere = state.canStart && !locked && editingTask.effectiveEnabled,
            foregroundBlocked = state.runMode == RunMode.FOREGROUND,
            onRunFromHere = {
                editingTaskInstanceId = null
                onIntent(SessionIntent.Start(startFromInstanceId = editingTask.instanceId))
            },
        )
    }

    if (showConfigSheet) {
        ConfigurationSheet(
            state = state,
            templates = state.templates,
            locked = locked,
            onSelect = { id ->
                showConfigSheet = false
                onIntent(SessionIntent.SelectConfiguration(id))
            },
            onDuplicate = { id, name -> onIntent(SessionIntent.DuplicateConfiguration(id, name)) },
            onRename = { id, name -> onIntent(SessionIntent.RenameConfiguration(id, name)) },
            onDelete = { onIntent(SessionIntent.DeleteConfiguration(it)) },
            onCreateEmpty = { name ->
                showConfigSheet = false
                onIntent(SessionIntent.CreateConfiguration(name))
            },
            onCreateFromTemplate = { templateName, configurationName, taskNames ->
                showConfigSheet = false
                onIntent(SessionIntent.CreateFromTemplate(templateName, configurationName, taskNames))
            },
            onDismiss = { showConfigSheet = false },
        )
    }
}

@Composable
private fun TaskWorkspaceBody(
    logOpen: Boolean,
    active: ResolvedRunConfiguration?,
    locked: Boolean,
    runLog: () -> RunLogSnapshot,
    onExportLogs: () -> Unit,
    onIntent: (SessionIntent) -> Unit,
    onRequestAddTasks: () -> Unit,
    onEditTask: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    when {
        logOpen -> RunLogPanel(
            entries = runLog,
            // 锁定唯一来源就是 RunnerPhase.isBusy，正是「这一轮还没收尾」
            running = locked,
            onExport = onExportLogs,
            onClear = { onIntent(SessionIntent.ClearRunLog) },
            modifier = modifier.fillMaxSize(),
        )

        active == null -> MaaEmptyState(
            icon = Icons.AutoMirrored.Outlined.PlaylistAdd,
            title = stringResource(R.string.tasks_empty_config_title),
            hint = stringResource(R.string.tasks_empty_config_hint),
            modifier = modifier.fillMaxSize(),
        )

        else -> TaskList(
            active = active,
            locked = locked,
            onIntent = onIntent,
            onRequestAddTasks = onRequestAddTasks,
            onEditTask = onEditTask,
            modifier = modifier.fillMaxSize(),
        )
    }
}

@Composable
private fun BottomRunLogDock(
    runLog: () -> RunLogSnapshot,
    running: Boolean,
    expandedFull: Boolean,
    onToggleFull: () -> Unit,
    onClose: () -> Unit,
    onExport: () -> Unit,
    onClear: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(MaaTheme.style.radii.card),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(
            MaaDesignTokens.Separator.thickness,
            MaterialTheme.colorScheme.outlineVariant,
        ),
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = MaaDesignTokens.Spacing.xs),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xxs),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
            ) {
                Text(
                    text = stringResource(R.string.tasks_log_panel_title),
                    style = MaterialTheme.typography.labelLarge,
                    fontWeight = FontWeight.SemiBold,
                    color = MaterialTheme.colorScheme.onSurface,
                    modifier = Modifier.weight(1f),
                )
                IconButton(
                    onClick = onToggleFull,
                    modifier = Modifier.size(32.dp),
                ) {
                    Icon(
                        imageVector = if (expandedFull) Icons.Outlined.CloseFullscreen else Icons.Outlined.OpenInFull,
                        contentDescription = stringResource(
                            if (expandedFull) R.string.tasks_log_restore else R.string.tasks_log_expand,
                        ),
                        modifier = Modifier.size(16.dp),
                    )
                }
                IconButton(
                    onClick = onClose,
                    modifier = Modifier.size(32.dp),
                ) {
                    Icon(
                        imageVector = Icons.Outlined.KeyboardArrowDown,
                        contentDescription = stringResource(R.string.common_close),
                        modifier = Modifier.size(18.dp),
                    )
                }
            }
            RunLogPanel(
                entries = runLog,
                running = running,
                onExport = onExport,
                onClear = onClear,
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            )
        }
    }
}

@Composable
private fun CollapsedLogBar(
    runLog: () -> RunLogSnapshot,
    running: Boolean,
    onOpen: () -> Unit,
) {
    val snapshot = runLog()
    val count = snapshot.progress.size
    if (count == 0 && !running) return
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .clickable(onClick = onOpen),
        shape = RoundedCornerShape(MaaTheme.style.radii.card),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(
            MaaDesignTokens.Separator.thickness,
            MaterialTheme.colorScheme.outlineVariant,
        ),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = MaaDesignTokens.Spacing.md, vertical = MaaDesignTokens.Spacing.xs),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Text(
                text = stringResource(R.string.tasks_log_panel_title),
                style = MaterialTheme.typography.labelMedium,
                fontWeight = FontWeight.Medium,
                color = MaterialTheme.colorScheme.primary,
            )
            Text(
                text = pluralStringResource(R.plurals.run_log_count, count, count),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            Icon(
                imageVector = Icons.Outlined.KeyboardArrowUp,
                contentDescription = stringResource(R.string.tasks_log),
                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(18.dp),
            )
        }
    }
}

private const val FadeOutMillis = 120
private const val FadeInMillis = MaaMotion.DURATION_MEDIUM - 60
