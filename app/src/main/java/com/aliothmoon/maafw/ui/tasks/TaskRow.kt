package com.aliothmoon.maafw.ui.tasks

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.BugReport
import androidx.compose.material.icons.outlined.ChevronRight
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.DeleteOutline
import androidx.compose.material.icons.outlined.DragIndicator
import androidx.compose.material.icons.outlined.Edit
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.LocalMinimumInteractiveComponentSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.AlignmentLine
import androidx.compose.ui.layout.HorizontalAlignmentLine
import androidx.compose.ui.layout.layout
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.ResolvedConfiguredTask
import com.aliothmoon.maafw.i18n.asString
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaMotion
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.theme.ThemeStyle
import com.aliothmoon.maafw.ui.components.MaaCard
import com.aliothmoon.maafw.ui.components.MaaCheckbox
import com.aliothmoon.maafw.ui.components.MaaPiIcon
import com.aliothmoon.maafw.ui.components.MaaSkipReason
import com.aliothmoon.maafw.ui.components.maaClickable
import kotlin.math.max

/** 未勾选任务的文案区淡化程度；Checkbox 与删除钮不跟着淡，否则点不准 */
private const val DisabledTaskAlpha = 0.55f

/**
 * 紧凑动作图标：32dp 触控区 + 16dp 图标，比 IconButton 的 48dp 省两档
 *
 * [onClick] 为 null 时不接点击——拖拽把手的手势在 [modifier] 上，套一层空 onClick
 * 会把长按之外的 tap 吞掉
 */
@Composable
private fun CompactActionIcon(
    icon: ImageVector,
    contentDescription: String,
    enabled: Boolean,
    modifier: Modifier = Modifier,
    tint: Color = MaterialTheme.colorScheme.onSurfaceVariant,
    onClick: (() -> Unit)? = null,
) {
    Box(
        modifier = modifier
            .size(32.dp)
            .clip(CircleShape)
            .then(
                if (onClick != null) {
                    Modifier.clickable(enabled = enabled, onClick = onClick)
                } else {
                    Modifier
                },
            ),
        contentAlignment = Alignment.Center,
    ) {
        Icon(
            imageVector = icon,
            contentDescription = contentDescription,
            tint = tint.copy(alpha = if (enabled) 1f else MaaDesignTokens.Alpha.disabledContent),
            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun TaskRow(
    task: ResolvedConfiguredTask,
    locked: Boolean,
    isDragging: Boolean,
    onToggle: (Boolean) -> Unit,
    onRemove: () -> Unit,
    onDuplicate: () -> Unit,
    onRename: () -> Unit,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    dragHandleModifier: Modifier = Modifier,
    groupMeta: TaskGroupMeta? = null,
    lastRunInfo: TaskLastRunInfo? = null,
    showDragHandle: Boolean = true,
    onInspectError: (() -> Unit)? = null,
) {
    val contentAlpha by animateFloatAsState(
        // 跳过的任务勾没勾都跑不了，不按勾选调淡
        targetValue = if (task.enabled || task.skipped) 1f else DisabledTaskAlpha,
        animationSpec = MaaMotion.enter(),
        label = "taskContentAlpha",
    )
    val dragElevation by animateDpAsState(
        targetValue = if (isDragging) MaaTheme.style.dragElevation else 0.dp,
        animationSpec = MaaMotion.enter(),
        label = "dragElevation",
    )
    val isRunning = lastRunInfo?.status == RunLogTaskStatus.Running
    val isFailed = lastRunInfo?.status == RunLogTaskStatus.Failed
    val showMetaRow = groupMeta != null || lastRunInfo != null
    val themeStyle = MaaTheme.themeStyle
    val isFlagship = themeStyle != ThemeStyle.DEFAULT && themeStyle != ThemeStyle.SEMI_DESIGN
    val accentBarTarget = when {
        isFlagship && isRunning -> MaaTheme.palette.info.content
        isFlagship && isFailed -> MaterialTheme.colorScheme.error
        themeStyle == ThemeStyle.LINEAR_STUDIO && task.effectiveEnabled ->
            MaterialTheme.colorScheme.primary.copy(alpha = 0.6f)
        else -> Color.Transparent
    }
    val accentBarColor by animateColorAsState(
        targetValue = accentBarTarget,
        animationSpec = MaaMotion.press(MaaMotion.DURATION_SHORT),
        label = "taskAccentBar",
    )

    MaaCard(
        modifier = modifier
            .shadow(elevation = dragElevation, shape = MaterialTheme.shapes.medium)
            // 没有选项的也能点开：sheet 里还有描述与「从此处运行」
            .maaClickable(shape = MaterialTheme.shapes.medium, onClick = onClick),
        contentPadding = PaddingValues(
            horizontal = MaaDesignTokens.Spacing.xs,
            vertical = MaaDesignTokens.Spacing.xs,
        ),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .then(
                    if (task.unavailableReason != null && !showMetaRow) {
                        Modifier.trimBottomSlack(MaaDesignTokens.Spacing.md)
                    } else {
                        Modifier
                    },
                ),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (isFlagship && (accentBarTarget != Color.Transparent || accentBarColor.alpha > 0.01f)) {
                Box(
                    modifier = Modifier
                        .padding(start = 2.dp)
                        .width(2.5.dp)
                        .height(22.dp)
                        .clip(RoundedCornerShape(2.dp))
                        .background(accentBarColor),
                )
            }
            MaaCheckbox(
                checked = task.checkedForDisplay,
                onCheckedChange = onToggle,
                enabled = !locked && task.toggleable,
                skipped = task.skipped,
            )
            MaaPiIcon(
                path = task.icon,
                size = MaaDesignTokens.IconSize.md,
                contentDescription = null,
                modifier = Modifier
                    .padding(end = MaaDesignTokens.Spacing.sm)
                    .alpha(contentAlpha),
            )
            Column(
                modifier = Modifier
                    .weight(1f)
                    .alpha(contentAlpha)
                    .padding(vertical = if (showMetaRow) 2.dp else 0.dp),
                verticalArrangement = Arrangement.spacedBy(3.dp),
            ) {
                Text(
                    text = task.label,
                    style = MaterialTheme.typography.bodyLarge,
                    color = if (task.effectiveEnabled) {
                        MaterialTheme.colorScheme.onSurface
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant
                    },
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.markLabelBottom(),
                )
                if (showMetaRow) {
                    FlowRow(
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        groupMeta?.let { meta ->
                            TaskInlineBadge(
                                label = meta.label,
                                contentColor = meta.tone.content,
                                containerColor = meta.tone.container,
                                showDot = true,
                            )
                        }
                        lastRunInfo?.let { info ->
                            val (statusText, fg, bg) = taskStatusBadgeStyle(info.status)
                            val labelWithTime = if (info.durationMs != null && info.status != RunLogTaskStatus.Running) {
                                "$statusText · ${formatExactDurationMs(info.durationMs)}"
                            } else {
                                statusText
                            }
                            TaskInlineBadge(
                                label = labelWithTime,
                                contentColor = fg,
                                containerColor = bg,
                                monospace = info.durationMs != null,
                                onClick = if (info.status == RunLogTaskStatus.Failed) onInspectError else null,
                            )
                        }
                    }
                }
            }
            if (isFailed && onInspectError != null) {
                CompactActionIcon(
                    icon = Icons.Outlined.BugReport,
                    contentDescription = stringResource(R.string.tasks_inspect_error),
                    enabled = true,
                    tint = MaterialTheme.colorScheme.error,
                    onClick = onInspectError,
                )
            }
            if (task.hasOptions) {
                Icon(
                    imageVector = Icons.Outlined.ChevronRight,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier
                        .size(MaaDesignTokens.IconSize.md)
                        .alpha(contentAlpha),
                )
            }
            CompactActionIcon(
                icon = Icons.Outlined.Edit,
                contentDescription = stringResource(R.string.tasks_rename),
                enabled = !locked,
                onClick = onRename,
            )
            CompactActionIcon(
                icon = Icons.Outlined.ContentCopy,
                contentDescription = stringResource(R.string.tasks_duplicate),
                enabled = !locked,
                onClick = onDuplicate,
            )
            CompactActionIcon(
                icon = Icons.Outlined.DeleteOutline,
                contentDescription = stringResource(R.string.tasks_remove),
                enabled = !locked,
                onClick = onRemove,
            )
            if (showDragHandle) {
                // 不用 IconButton：保留 MaaPressIndication 与 32dp 紧凑触控区
                CompactActionIcon(
                    icon = Icons.Outlined.DragIndicator,
                    contentDescription = stringResource(R.string.tasks_drag_reorder),
                    enabled = !locked,
                    modifier = dragHandleModifier,
                )
            }
        }
        task.unavailableReason?.let {
            // 页脚起点跟勾选框之后的内容列对齐：勾选框正好占一格最小触控尺寸
            Column(
                modifier = Modifier.padding(
                    start = LocalMinimumInteractiveComponentSize.current,
                    end = MaaDesignTokens.Spacing.sm,
                ),
            ) {
                HorizontalDivider(
                    thickness = MaaDesignTokens.Separator.thickness,
                    color = MaterialTheme.colorScheme.outlineVariant,
                )
                MaaSkipReason(
                    reason = it.asString(),
                    modifier = Modifier.padding(top = MaaDesignTokens.Spacing.xs, bottom = MaaDesignTokens.Spacing.sm),
                )
            }
        }
    }
}

@Composable
internal fun TaskInlineBadge(
    label: String,
    contentColor: Color,
    containerColor: Color,
    modifier: Modifier = Modifier,
    showDot: Boolean = false,
    monospace: Boolean = false,
    onClick: (() -> Unit)? = null,
) {
    val badgeShape = RoundedCornerShape((MaaTheme.style.radii.inner * 0.75f).coerceIn(3.dp, 10.dp))
    Surface(
        modifier = modifier
            .clip(badgeShape)
            .then(if (onClick != null) Modifier.clickable(onClick = onClick) else Modifier),
        shape = badgeShape,
        color = containerColor,
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            if (showDot) {
                Box(
                    modifier = Modifier
                        .size(5.dp)
                        .clip(CircleShape)
                        .background(contentColor),
                )
            }
            Text(
                text = label,
                style = MaterialTheme.typography.labelSmall.copy(
                    fontSize = 10.5.sp,
                    lineHeight = 14.sp,
                    fontWeight = FontWeight.Medium,
                    fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
                    fontFeatureSettings = "tnum",
                ),
                color = contentColor,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}

@Composable
internal fun taskStatusBadgeStyle(status: RunLogTaskStatus): Triple<String, Color, Color> {
    val palette = MaaTheme.palette
    val scheme = MaterialTheme.colorScheme
    return when (status) {
        RunLogTaskStatus.Running -> Triple(
            stringResource(R.string.tasks_status_running),
            palette.info.content,
            palette.info.container,
        )
        RunLogTaskStatus.Succeeded -> Triple(
            stringResource(R.string.tasks_status_succeeded),
            palette.success.content,
            palette.success.container,
        )
        RunLogTaskStatus.Failed -> Triple(
            stringResource(R.string.tasks_status_failed),
            scheme.onErrorContainer,
            scheme.errorContainer,
        )
        RunLogTaskStatus.Interrupted -> Triple(
            stringResource(R.string.tasks_status_interrupted),
            palette.warning.content,
            palette.warning.container,
        )
    }
}

private val LabelBottom = HorizontalAlignmentLine(::max)

private fun Modifier.markLabelBottom(): Modifier = layout { measurable, constraints ->
    val placeable = measurable.measure(constraints)
    layout(placeable.width, placeable.height, mapOf(LabelBottom to placeable.height)) { placeable.place(0, 0) }
}

/** 48dp 触控区把 Row 撑得比标题高，收掉标题下的空白（至多 [limit]）让页脚贴上来；标题折行撑满时不收，免得压字 */
private fun Modifier.trimBottomSlack(limit: Dp): Modifier = layout { measurable, constraints ->
    val placeable = measurable.measure(constraints)
    val labelBottom = placeable[LabelBottom]
    val slack = if (labelBottom == AlignmentLine.Unspecified) 0 else placeable.height - labelBottom
    layout(placeable.width, placeable.height - slack.coerceIn(0, limit.roundToPx())) { placeable.place(0, 0) }
}
