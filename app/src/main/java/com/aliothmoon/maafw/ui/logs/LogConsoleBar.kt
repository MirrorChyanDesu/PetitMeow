package com.aliothmoon.maafw.ui.logs

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.WrapText
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.Code
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.DataObject
import androidx.compose.material.icons.outlined.FilterList
import androidx.compose.material.icons.outlined.KeyboardArrowDown
import androidx.compose.material.icons.outlined.KeyboardArrowUp
import androidx.compose.material.icons.outlined.Pause
import androidx.compose.material.icons.outlined.PlayArrow
import androidx.compose.material.icons.outlined.Schedule
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material.icons.outlined.ViewAgenda
import androidx.compose.material.icons.outlined.ViewHeadline
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.runner.AppLogLevelFilter
import com.aliothmoon.maafw.runner.LogChannel
import com.aliothmoon.maafw.runner.LogDensityMode
import com.aliothmoon.maafw.runner.LogSeverityFilter
import com.aliothmoon.maafw.runner.LogTimestampMode
import com.aliothmoon.maafw.runner.RunLogFilterState
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.maaClickable
import com.aliothmoon.maafw.ui.components.runLogChannelTone
import com.aliothmoon.maafw.ui.components.shortLabelRes
import kotlinx.coroutines.delay

private const val COPY_FEEDBACK_MS = 1_600L

/**
 * 共享开发者日志控制台工具栏，复用于 `RunLogPanel` 与 `RunLogDetailScreen`。
 *
 * 默认折叠为单行紧凑条带（横向滚动适配 360dp 窄屏与横屏），点选搜索/通道后再动画展开二级行，
 * 避免抢占实时日志或悬浮窗的宝贵视口高度。不依赖 Popup 菜单以兼容悬浮窗 `WindowManager` 环境。
 */
@Composable
fun LogConsoleBar(
    state: RunLogFilterState,
    onStateChange: (RunLogFilterState) -> Unit,
    matchedCount: Int,
    totalCount: Int,
    infoCount: Int,
    successCount: Int,
    warnCount: Int,
    errorCount: Int,
    channelCounts: Map<LogChannel, Int>,
    regexError: Boolean,
    errorJumpIndex: Int,
    errorJumpTotal: Int,
    onPrevError: () -> Unit,
    onNextError: () -> Unit,
    onCopyRedactedText: () -> Unit,
    modifier: Modifier = Modifier,
    onCopyRedactedJsonl: (() -> Unit)? = null,
    showExtendedSeverities: Boolean = false,
    following: Boolean? = null,
    onToggleFollow: (() -> Unit)? = null,
    copyEnabled: Boolean = matchedCount > 0,
) {
    var searchExpanded by rememberSaveable { mutableStateOf(state.query.isNotBlank()) }
    var channelsExpanded by rememberSaveable { mutableStateOf(state.channel != null) }
    var copiedKind by remember { mutableStateOf<CopiedKind?>(null) }

    LaunchedEffect(copiedKind) {
        if (copiedKind != null) {
            delay(COPY_FEEDBACK_MS)
            copiedKind = null
        }
    }

    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette

    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_severity_all),
                selected = state.severity == LogSeverityFilter.ALL,
                selectedContainer = scheme.primaryContainer,
                selectedContent = scheme.onPrimaryContainer,
                selectedBorder = scheme.primary,
                onClick = { onStateChange(state.copy(severity = LogSeverityFilter.ALL)) },
            )
            if (showExtendedSeverities && (infoCount > 0 || state.severity == LogSeverityFilter.INFO)) {
                ConsoleFilterPill(
                    label = stringResource(R.string.log_console_severity_info, infoCount),
                    selected = state.severity == LogSeverityFilter.INFO,
                    selectedContainer = palette.info.container,
                    selectedContent = palette.info.content,
                    selectedBorder = palette.info.content,
                    accentContent = palette.info.content,
                    onClick = {
                        val next = if (state.severity == LogSeverityFilter.INFO) {
                            LogSeverityFilter.ALL
                        } else {
                            LogSeverityFilter.INFO
                        }
                        onStateChange(state.copy(severity = next))
                    },
                )
            }
            if (showExtendedSeverities && (successCount > 0 || state.severity == LogSeverityFilter.SUCCESS)) {
                ConsoleFilterPill(
                    label = stringResource(R.string.log_console_severity_success, successCount),
                    selected = state.severity == LogSeverityFilter.SUCCESS,
                    selectedContainer = palette.success.container,
                    selectedContent = palette.success.content,
                    selectedBorder = palette.success.content,
                    accentContent = palette.success.content,
                    onClick = {
                        val next = if (state.severity == LogSeverityFilter.SUCCESS) {
                            LogSeverityFilter.ALL
                        } else {
                            LogSeverityFilter.SUCCESS
                        }
                        onStateChange(state.copy(severity = next))
                    },
                )
            }
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_severity_warn, warnCount),
                selected = state.severity == LogSeverityFilter.WARN,
                selectedContainer = palette.warning.container,
                selectedContent = palette.warning.content,
                selectedBorder = palette.warning.content,
                accentContent = if (warnCount > 0) palette.warning.content else scheme.onSurfaceVariant,
                muted = warnCount == 0 && state.severity != LogSeverityFilter.WARN,
                onClick = {
                    val next = if (state.severity == LogSeverityFilter.WARN) {
                        LogSeverityFilter.ALL
                    } else {
                        LogSeverityFilter.WARN
                    }
                    onStateChange(state.copy(severity = next))
                },
            )
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_severity_error, errorCount),
                selected = state.severity == LogSeverityFilter.ERROR,
                selectedContainer = scheme.errorContainer,
                selectedContent = scheme.onErrorContainer,
                selectedBorder = scheme.error,
                accentContent = if (errorCount > 0) scheme.error else scheme.onSurfaceVariant,
                muted = errorCount == 0 && state.severity != LogSeverityFilter.ERROR,
                onClick = {
                    val next = if (state.severity == LogSeverityFilter.ERROR) {
                        LogSeverityFilter.ALL
                    } else {
                        LogSeverityFilter.ERROR
                    }
                    onStateChange(state.copy(severity = next))
                },
            )

            ConsoleStripDivider()

            ConsoleIconChip(
                icon = Icons.Outlined.Search,
                contentDescription = stringResource(R.string.log_console_search_toggle),
                active = searchExpanded || state.query.isNotBlank(),
                errorTint = regexError,
                onClick = { searchExpanded = !searchExpanded },
            )
            ConsoleIconChip(
                icon = Icons.Outlined.FilterList,
                label = state.channel?.let { stringResource(it.shortLabelRes()) },
                contentDescription = stringResource(R.string.log_console_channel_toggle),
                active = channelsExpanded || state.channel != null,
                onClick = { channelsExpanded = !channelsExpanded },
            )

            if (errorJumpTotal > 0) {
                ErrorJumpStepper(
                    currentOneBased = (errorJumpIndex.coerceIn(0, errorJumpTotal - 1)) + 1,
                    total = errorJumpTotal,
                    onPrev = onPrevError,
                    onNext = onNextError,
                )
            }

            ConsoleStripDivider()

            if (following != null && onToggleFollow != null) {
                ConsoleIconChip(
                    icon = if (following) Icons.Outlined.Pause else Icons.Outlined.PlayArrow,
                    label = stringResource(
                        if (following) R.string.log_console_follow_live else R.string.log_console_paused,
                    ),
                    contentDescription = stringResource(R.string.log_console_pause_toggle),
                    active = true,
                    activeContainer = if (following) palette.success.container.copy(alpha = 0.7f) else palette.warning.container,
                    activeContent = if (following) palette.success.content else palette.warning.content,
                    activeBorder = if (following) palette.success.content.copy(alpha = 0.55f) else palette.warning.content,
                    onClick = onToggleFollow,
                )
            }

            val densityIcon = when (state.density) {
                LogDensityMode.COMFORTABLE -> Icons.Outlined.ViewAgenda
                LogDensityMode.COMPACT -> Icons.Outlined.ViewHeadline
                LogDensityMode.RAW_MONO -> Icons.Outlined.Code
            }
            val densityLabel = stringResource(
                when (state.density) {
                    LogDensityMode.COMFORTABLE -> R.string.log_console_density_comfortable
                    LogDensityMode.COMPACT -> R.string.log_console_density_compact
                    LogDensityMode.RAW_MONO -> R.string.log_console_density_mono
                },
            )
            ConsoleIconChip(
                icon = densityIcon,
                label = densityLabel,
                contentDescription = stringResource(R.string.log_console_density_cycle),
                active = state.density != LogDensityMode.COMFORTABLE,
                onClick = { onStateChange(state.copy(density = state.density.next())) },
            )

            if (state.density == LogDensityMode.RAW_MONO) {
                ConsoleIconChip(
                    icon = Icons.AutoMirrored.Outlined.WrapText,
                    contentDescription = stringResource(R.string.log_console_wrap_toggle),
                    active = state.softWrap,
                    onClick = { onStateChange(state.copy(softWrap = !state.softWrap)) },
                )
            }

            val tsLabel = stringResource(
                when (state.timestampMode) {
                    LogTimestampMode.CLOCK_MS -> R.string.log_console_ts_clock
                    LogTimestampMode.DELTA_MS -> R.string.log_console_ts_delta
                    LogTimestampMode.ELAPSED -> R.string.log_console_ts_elapsed
                },
            )
            ConsoleIconChip(
                icon = Icons.Outlined.Schedule,
                label = tsLabel,
                contentDescription = stringResource(R.string.log_console_ts_cycle),
                active = state.timestampMode != LogTimestampMode.CLOCK_MS,
                onClick = { onStateChange(state.copy(timestampMode = state.timestampMode.next())) },
            )

            ConsoleIconChip(
                icon = if (copiedKind == CopiedKind.TEXT) Icons.Outlined.Check else Icons.Outlined.ContentCopy,
                label = if (copiedKind == CopiedKind.TEXT) {
                    stringResource(R.string.log_console_copied)
                } else if (onCopyRedactedJsonl != null) {
                    stringResource(R.string.log_console_copy_text)
                } else {
                    null
                },
                contentDescription = stringResource(R.string.log_console_copy_redacted),
                active = copiedKind == CopiedKind.TEXT,
                activeContainer = palette.success.container,
                activeContent = palette.success.content,
                activeBorder = palette.success.content,
                enabled = copyEnabled,
                onClick = {
                    onCopyRedactedText()
                    copiedKind = CopiedKind.TEXT
                },
            )

            if (onCopyRedactedJsonl != null) {
                ConsoleIconChip(
                    icon = if (copiedKind == CopiedKind.JSONL) Icons.Outlined.Check else Icons.Outlined.DataObject,
                    label = if (copiedKind == CopiedKind.JSONL) {
                        stringResource(R.string.log_console_copied)
                    } else {
                        "JSONL"
                    },
                    contentDescription = stringResource(R.string.log_console_copy_jsonl),
                    active = copiedKind == CopiedKind.JSONL,
                    activeContainer = palette.success.container,
                    activeContent = palette.success.content,
                    activeBorder = palette.success.content,
                    enabled = copyEnabled,
                    onClick = {
                        onCopyRedactedJsonl()
                        copiedKind = CopiedKind.JSONL
                    },
                )
            }
        }

        AnimatedVisibility(
            visible = searchExpanded,
            enter = fadeIn() + expandVertically(),
            exit = fadeOut() + shrinkVertically(),
        ) {
            LogConsoleSearchRow(
                query = state.query,
                useRegex = state.useRegex,
                regexError = regexError,
                matchedCount = matchedCount,
                totalCount = totalCount,
                onQueryChange = { onStateChange(state.copy(query = it)) },
                onToggleRegex = { onStateChange(state.copy(useRegex = !state.useRegex)) },
                onClear = { onStateChange(state.copy(query = "")) },
            )
        }

        AnimatedVisibility(
            visible = channelsExpanded,
            enter = fadeIn() + expandVertically(),
            exit = fadeOut() + shrinkVertically(),
        ) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState()),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
            ) {
                ConsoleFilterPill(
                    label = stringResource(R.string.log_console_channel_all),
                    selected = state.channel == null,
                    selectedContainer = scheme.primaryContainer,
                    selectedContent = scheme.onPrimaryContainer,
                    selectedBorder = scheme.primary,
                    onClick = { onStateChange(state.copy(channel = null)) },
                )
                LogChannel.entries.forEach { channel ->
                    val count = channelCounts[channel] ?: 0
                    val tone = runLogChannelTone(channel)
                    val isSelected = state.channel == channel
                    val shortName = stringResource(channel.shortLabelRes())
                    ConsoleFilterPill(
                        label = "$shortName $count",
                        selected = isSelected,
                        selectedContainer = tone.container,
                        selectedContent = tone.content,
                        selectedBorder = tone.content,
                        accentContent = if (count > 0) tone.content else scheme.onSurfaceVariant,
                        muted = count == 0 && !isSelected,
                        monospace = true,
                        onClick = {
                            onStateChange(state.copy(channel = if (isSelected) null else channel))
                        },
                    )
                }
            }
        }
    }
}

/**
 * 纯文本应用错误日志控制台工具栏（`AppLogDetailScreen` 复用同一视觉体系）。
 */
@Composable
fun AppLogConsoleBar(
    selectedLevel: AppLogLevelFilter,
    onSelectLevel: (AppLogLevelFilter) -> Unit,
    query: String,
    onQueryChange: (String) -> Unit,
    useRegex: Boolean,
    onToggleRegex: () -> Unit,
    regexError: Boolean,
    softWrap: Boolean,
    onToggleSoftWrap: () -> Unit,
    matchedCount: Int,
    totalCount: Int,
    debugCount: Int,
    infoCount: Int,
    warnCount: Int,
    errorCount: Int,
    errorJumpIndex: Int,
    errorJumpTotal: Int,
    onPrevError: () -> Unit,
    onNextError: () -> Unit,
    onCopyRedacted: () -> Unit,
    modifier: Modifier = Modifier,
) {
    var searchExpanded by rememberSaveable { mutableStateOf(query.isNotBlank()) }
    var copied by remember { mutableStateOf(false) }

    LaunchedEffect(copied) {
        if (copied) {
            delay(COPY_FEEDBACK_MS)
            copied = false
        }
    }

    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette

    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_level_all),
                selected = selectedLevel == AppLogLevelFilter.ALL,
                selectedContainer = scheme.primaryContainer,
                selectedContent = scheme.onPrimaryContainer,
                selectedBorder = scheme.primary,
                onClick = { onSelectLevel(AppLogLevelFilter.ALL) },
            )
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_level_debug, debugCount),
                selected = selectedLevel == AppLogLevelFilter.DEBUG,
                selectedContainer = palette.neutral.container,
                selectedContent = scheme.onSurface,
                selectedBorder = palette.neutral.content,
                muted = debugCount == 0 && selectedLevel != AppLogLevelFilter.DEBUG,
                monospace = true,
                onClick = {
                    onSelectLevel(
                        if (selectedLevel == AppLogLevelFilter.DEBUG) AppLogLevelFilter.ALL else AppLogLevelFilter.DEBUG,
                    )
                },
            )
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_level_info, infoCount),
                selected = selectedLevel == AppLogLevelFilter.INFO,
                selectedContainer = palette.info.container,
                selectedContent = palette.info.content,
                selectedBorder = palette.info.content,
                accentContent = if (infoCount > 0) palette.info.content else scheme.onSurfaceVariant,
                muted = infoCount == 0 && selectedLevel != AppLogLevelFilter.INFO,
                monospace = true,
                onClick = {
                    onSelectLevel(
                        if (selectedLevel == AppLogLevelFilter.INFO) AppLogLevelFilter.ALL else AppLogLevelFilter.INFO,
                    )
                },
            )
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_level_warn, warnCount),
                selected = selectedLevel == AppLogLevelFilter.WARN,
                selectedContainer = palette.warning.container,
                selectedContent = palette.warning.content,
                selectedBorder = palette.warning.content,
                accentContent = if (warnCount > 0) palette.warning.content else scheme.onSurfaceVariant,
                muted = warnCount == 0 && selectedLevel != AppLogLevelFilter.WARN,
                monospace = true,
                onClick = {
                    onSelectLevel(
                        if (selectedLevel == AppLogLevelFilter.WARN) AppLogLevelFilter.ALL else AppLogLevelFilter.WARN,
                    )
                },
            )
            ConsoleFilterPill(
                label = stringResource(R.string.log_console_level_error, errorCount),
                selected = selectedLevel == AppLogLevelFilter.ERROR,
                selectedContainer = scheme.errorContainer,
                selectedContent = scheme.onErrorContainer,
                selectedBorder = scheme.error,
                accentContent = if (errorCount > 0) scheme.error else scheme.onSurfaceVariant,
                muted = errorCount == 0 && selectedLevel != AppLogLevelFilter.ERROR,
                monospace = true,
                onClick = {
                    onSelectLevel(
                        if (selectedLevel == AppLogLevelFilter.ERROR) AppLogLevelFilter.ALL else AppLogLevelFilter.ERROR,
                    )
                },
            )

            ConsoleStripDivider()

            ConsoleIconChip(
                icon = Icons.Outlined.Search,
                contentDescription = stringResource(R.string.log_console_search_toggle),
                active = searchExpanded || query.isNotBlank(),
                errorTint = regexError,
                onClick = { searchExpanded = !searchExpanded },
            )

            if (errorJumpTotal > 0) {
                ErrorJumpStepper(
                    currentOneBased = (errorJumpIndex.coerceIn(0, errorJumpTotal - 1)) + 1,
                    total = errorJumpTotal,
                    onPrev = onPrevError,
                    onNext = onNextError,
                )
            }

            ConsoleStripDivider()

            ConsoleIconChip(
                icon = Icons.AutoMirrored.Outlined.WrapText,
                contentDescription = stringResource(R.string.log_console_wrap_toggle),
                active = softWrap,
                onClick = onToggleSoftWrap,
            )

            ConsoleIconChip(
                icon = if (copied) Icons.Outlined.Check else Icons.Outlined.ContentCopy,
                label = if (copied) stringResource(R.string.log_console_copied) else null,
                contentDescription = stringResource(R.string.log_console_copy_redacted),
                active = copied,
                activeContainer = palette.success.container,
                activeContent = palette.success.content,
                activeBorder = palette.success.content,
                enabled = matchedCount > 0,
                onClick = {
                    onCopyRedacted()
                    copied = true
                },
            )
        }

        AnimatedVisibility(
            visible = searchExpanded,
            enter = fadeIn() + expandVertically(),
            exit = fadeOut() + shrinkVertically(),
        ) {
            LogConsoleSearchRow(
                query = query,
                useRegex = useRegex,
                regexError = regexError,
                matchedCount = matchedCount,
                totalCount = totalCount,
                onQueryChange = onQueryChange,
                onToggleRegex = onToggleRegex,
                onClear = { onQueryChange("") },
            )
        }
    }
}

@Composable
private fun LogConsoleSearchRow(
    query: String,
    useRegex: Boolean,
    regexError: Boolean,
    matchedCount: Int,
    totalCount: Int,
    onQueryChange: (String) -> Unit,
    onToggleRegex: () -> Unit,
    onClear: () -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(MaaTheme.style.radii.inner)
    val borderColor = when {
        regexError -> scheme.error
        query.isNotBlank() -> scheme.primary.copy(alpha = 0.65f)
        else -> scheme.outline
    }
    val containerColor = if (regexError) {
        scheme.errorContainer.copy(alpha = 0.28f)
    } else {
        scheme.surfaceContainerHighest.copy(alpha = 0.55f)
    }
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = shape,
        color = containerColor,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, borderColor),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .heightIn(min = 34.dp)
                .padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = MaaDesignTokens.Spacing.xs),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
        ) {
            Icon(
                imageVector = Icons.Outlined.Search,
                contentDescription = null,
                tint = if (regexError) scheme.error else scheme.onSurfaceVariant,
                modifier = Modifier.size(15.dp),
            )
            Box(
                modifier = Modifier.weight(1f),
                contentAlignment = Alignment.CenterStart,
            ) {
                if (query.isEmpty()) {
                    Text(
                        text = stringResource(R.string.log_console_search_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = scheme.onSurfaceVariant.copy(alpha = 0.72f),
                        maxLines = 1,
                    )
                }
                BasicTextField(
                    value = query,
                    onValueChange = onQueryChange,
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(
                        autoCorrectEnabled = false,
                        imeAction = ImeAction.Search,
                    ),
                    textStyle = MaterialTheme.typography.bodySmall.copy(
                        color = scheme.onSurface,
                        fontFamily = if (useRegex) FontFamily.Monospace else FontFamily.Default,
                    ),
                    cursorBrush = SolidColor(if (regexError) scheme.error else scheme.primary),
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            if (regexError) {
                Text(
                    text = stringResource(R.string.log_console_regex_invalid),
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontSize = 10.sp,
                        fontWeight = FontWeight.Medium,
                    ),
                    color = scheme.error,
                    maxLines = 1,
                )
            } else if (query.isNotBlank()) {
                Text(
                    text = stringResource(R.string.log_console_match_count, matchedCount, totalCount),
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontFeatureSettings = "tnum",
                        fontSize = 10.sp,
                    ),
                    color = scheme.onSurfaceVariant,
                    maxLines = 1,
                )
            }
            val regexDesc = stringResource(R.string.log_console_regex_toggle)
            val regexShape = RoundedCornerShape(4.dp)
            Surface(
                shape = regexShape,
                color = when {
                    useRegex && regexError -> scheme.errorContainer
                    useRegex -> scheme.primaryContainer
                    else -> Color.Transparent
                },
                border = BorderStroke(
                    MaaDesignTokens.Separator.thickness,
                    when {
                        useRegex && regexError -> scheme.error
                        useRegex -> scheme.primary
                        else -> scheme.outline
                    },
                ),
                modifier = Modifier
                    .semantics {
                        contentDescription = regexDesc
                        role = Role.Switch
                    }
                    .maaClickable(shape = regexShape, onClick = onToggleRegex),
            ) {
                Text(
                    text = ".*",
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.Bold,
                        fontSize = 11.sp,
                    ),
                    color = when {
                        useRegex && regexError -> scheme.onErrorContainer
                        useRegex -> scheme.onPrimaryContainer
                        else -> scheme.onSurfaceVariant
                    },
                    modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
                )
            }
            if (query.isNotEmpty()) {
                val clearDesc = stringResource(R.string.log_console_search_clear)
                Box(
                    modifier = Modifier
                        .size(22.dp)
                        .semantics {
                            contentDescription = clearDesc
                            role = Role.Button
                        }
                        .maaClickable(shape = RoundedCornerShape(4.dp), onClick = onClear),
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(
                        imageVector = Icons.Outlined.Close,
                        contentDescription = null,
                        tint = scheme.onSurfaceVariant,
                        modifier = Modifier.size(14.dp),
                    )
                }
            }
        }
    }
}

@Composable
private fun ErrorJumpStepper(
    currentOneBased: Int,
    total: Int,
    onPrev: () -> Unit,
    onNext: () -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(MaaTheme.style.radii.button)
    val prevDesc = stringResource(R.string.log_console_prev_error)
    val nextDesc = stringResource(R.string.log_console_next_error)
    Surface(
        shape = shape,
        color = scheme.errorContainer.copy(alpha = 0.55f),
        border = BorderStroke(MaaDesignTokens.Separator.thickness, scheme.error.copy(alpha = 0.55f)),
    ) {
        Row(
            modifier = Modifier.height(26.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Box(
                modifier = Modifier
                    .size(24.dp)
                    .semantics {
                        contentDescription = prevDesc
                        role = Role.Button
                    }
                    .maaClickable(shape = shape, onClick = onPrev),
                contentAlignment = Alignment.Center,
            ) {
                Icon(
                    imageVector = Icons.Outlined.KeyboardArrowUp,
                    contentDescription = null,
                    tint = scheme.error,
                    modifier = Modifier.size(15.dp),
                )
            }
            Text(
                text = stringResource(R.string.log_console_error_pos, currentOneBased, total),
                style = MaterialTheme.typography.labelSmall.copy(
                    fontFamily = FontFamily.Monospace,
                    fontFeatureSettings = "tnum",
                    fontWeight = FontWeight.SemiBold,
                    fontSize = 10.sp,
                ),
                color = scheme.onErrorContainer,
                maxLines = 1,
                modifier = Modifier.padding(horizontal = 2.dp),
            )
            Box(
                modifier = Modifier
                    .size(24.dp)
                    .semantics {
                        contentDescription = nextDesc
                        role = Role.Button
                    }
                    .maaClickable(shape = shape, onClick = onNext),
                contentAlignment = Alignment.Center,
            ) {
                Icon(
                    imageVector = Icons.Outlined.KeyboardArrowDown,
                    contentDescription = null,
                    tint = scheme.error,
                    modifier = Modifier.size(15.dp),
                )
            }
        }
    }
}

@Composable
private fun ConsoleFilterPill(
    label: String,
    selected: Boolean,
    selectedContainer: Color,
    selectedContent: Color,
    selectedBorder: Color,
    onClick: () -> Unit,
    accentContent: Color? = null,
    muted: Boolean = false,
    monospace: Boolean = false,
) {
    val scheme = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(MaaTheme.style.radii.button)
    Surface(
        shape = shape,
        color = if (selected) selectedContainer else Color.Transparent,
        border = BorderStroke(
            MaaDesignTokens.Separator.thickness,
            if (selected) selectedBorder else scheme.outline,
        ),
        modifier = Modifier
            .alpha(if (muted) 0.5f else 1f)
            .maaClickable(shape = shape, onClick = onClick),
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.labelSmall.copy(
                fontFamily = if (monospace) FontFamily.Monospace else FontFamily.Default,
                fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium,
                fontFeatureSettings = "tnum",
                fontSize = 11.sp,
            ),
            color = if (selected) selectedContent else (accentContent ?: scheme.onSurface),
            maxLines = 1,
            modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
        )
    }
}

@Composable
private fun ConsoleIconChip(
    icon: ImageVector,
    contentDescription: String,
    active: Boolean,
    onClick: () -> Unit,
    label: String? = null,
    errorTint: Boolean = false,
    enabled: Boolean = true,
    activeContainer: Color? = null,
    activeContent: Color? = null,
    activeBorder: Color? = null,
) {
    val scheme = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(MaaTheme.style.radii.button)
    val bg = when {
        errorTint -> scheme.errorContainer
        active -> activeContainer ?: scheme.primaryContainer
        else -> Color.Transparent
    }
    val fg = when {
        errorTint -> scheme.onErrorContainer
        active -> activeContent ?: scheme.onPrimaryContainer
        else -> scheme.onSurfaceVariant
    }
    val border = when {
        errorTint -> scheme.error
        active -> activeBorder ?: scheme.primary.copy(alpha = 0.7f)
        else -> scheme.outline
    }
    Surface(
        shape = shape,
        color = bg,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, border),
        modifier = Modifier
            .alpha(if (enabled) 1f else MaaDesignTokens.Alpha.disabled)
            .semantics {
                this.contentDescription = contentDescription
                role = Role.Button
            }
            .maaClickable(enabled = enabled, shape = shape, onClick = onClick),
    ) {
        Row(
            modifier = Modifier
                .height(26.dp)
                .padding(horizontal = if (label == null) 6.dp else 7.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(3.dp),
        ) {
            Icon(
                imageVector = icon,
                contentDescription = null,
                tint = fg,
                modifier = Modifier.size(14.dp),
            )
            if (label != null) {
                Text(
                    text = label,
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontWeight = FontWeight.Medium,
                        fontFeatureSettings = "tnum",
                        fontSize = 10.5.sp,
                    ),
                    color = fg,
                    maxLines = 1,
                )
            }
        }
    }
}

@Composable
private fun ConsoleStripDivider() {
    Box(
        modifier = Modifier
            .width(MaaDesignTokens.Separator.thickness)
            .height(14.dp)
            .background(MaterialTheme.colorScheme.outlineVariant),
    )
}

private enum class CopiedKind {
    TEXT,
    JSONL,
}
