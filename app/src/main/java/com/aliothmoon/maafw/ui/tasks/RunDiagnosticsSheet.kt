package com.aliothmoon.maafw.ui.tasks

import android.content.ClipData
import android.content.ClipboardManager
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.BrokenImage
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.CheckCircleOutline
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.DataObject
import androidx.compose.material.icons.outlined.ErrorOutline
import androidx.compose.material.icons.outlined.FileUpload
import androidx.compose.material.icons.outlined.Lightbulb
import androidx.compose.material.icons.outlined.PhotoLibrary
import androidx.compose.material.icons.outlined.Refresh
import androidx.compose.material.icons.outlined.RestartAlt
import androidx.compose.material.icons.outlined.Shield
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.constant.AppPaths
import com.aliothmoon.maafw.i18n.asString
import com.aliothmoon.maafw.i18n.resolve
import com.aliothmoon.maafw.runner.AppLogLevelFilter
import com.aliothmoon.maafw.runner.LiveRunMetricsSnapshot
import com.aliothmoon.maafw.runner.LogSeverityFilter
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunLogSnapshot
import com.aliothmoon.maafw.runner.RunLogTaskStatus
import com.aliothmoon.maafw.runner.formatDiagnosticTailRedactedJsonl
import com.aliothmoon.maafw.runner.formatEntriesRedactedJsonl
import com.aliothmoon.maafw.runner.groupRunLog
import com.aliothmoon.maafw.runner.inferEntryTaskNames
import com.aliothmoon.maafw.runner.inferPlainLineSeverity
import com.aliothmoon.maafw.runner.isErrorLevel
import com.aliothmoon.maafw.runner.matches
import com.aliothmoon.maafw.runner.redactLogText
import com.aliothmoon.maafw.service.ThermalLevel
import com.aliothmoon.maafw.telemetry.ErrorHintKind
import com.aliothmoon.maafw.telemetry.RunDiagnosticReport
import com.aliothmoon.maafw.telemetry.RunDiagnosticsStore
import com.aliothmoon.maafw.telemetry.RunTaskDiagnostic
import com.aliothmoon.maafw.telemetry.SnapshotItem
import com.aliothmoon.maafw.telemetry.SnapshotSource
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaCard
import com.aliothmoon.maafw.ui.components.MaaChoiceChip
import com.aliothmoon.maafw.ui.components.MaaEmptyState
import com.aliothmoon.maafw.ui.components.MaaModalSheet
import com.aliothmoon.maafw.ui.components.MaaSheetHeader
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

internal const val DIAG_TAB_SUMMARY = 0
internal const val DIAG_TAB_ERRORS = 1
internal const val DIAG_TAB_SCREENSHOTS = 2

/**
 * In-app structured Error & Debug Inspector modal sheet with:
 * - Summary & Metrics (timing, FPS avg/P50/P95, thermal peak, backend/resolution, per-task breakdown)
 * - Errors & Logs (exact error_code, scrubbed reason, contextual fix hint, copy pre-redacted report)
 * - UID-Masked Screenshot Gallery (`debug/runs/`, `on_error/`, `debug/inspect/`) with pinch-zoom preview
 * - 1-tap Export Offline Debug ZIP footer button
 */
@Composable
fun RunDiagnosticsSheet(
    liveMetrics: LiveRunMetricsSnapshot,
    runLog: RunLogSnapshot,
    running: Boolean,
    onExportLogs: () -> Unit,
    onDismiss: () -> Unit,
    initialTab: Int = DIAG_TAB_SUMMARY,
    focusTaskId: String? = null,
) {
    val context = LocalContext.current
    var selectedTab by rememberSaveable { mutableIntStateOf(initialTab.coerceIn(0, 2)) }
    var refreshNonce by remember { mutableIntStateOf(0) }
    var loading by remember { mutableStateOf(true) }
    var reports by remember { mutableStateOf<List<RunDiagnosticReport>>(emptyList()) }
    var snapshots by remember { mutableStateOf<List<SnapshotItem>>(emptyList()) }
    var selectedRunId by rememberSaveable { mutableStateOf<String?>(null) }
    var previewSnapshot by remember { mutableStateOf<SnapshotItem?>(null) }

    LaunchedEffect(refreshNonce, running) {
        loading = true
        val loaded = withContext(MaaDispatchers.IO) {
            val store = RunDiagnosticsStore.defaultOrNull()
            val list = store?.listReports().orEmpty()
            val shots = runCatching {
                store?.scanAvailableSnapshots(
                    logDir = AppPaths.LOG_DIR,
                    piRoot = File(AppPaths.ROOT, AppFiles.PI_DIR),
                ).orEmpty()
            }.getOrDefault(emptyList())
            list to shots
        }
        reports = loaded.first
        snapshots = loaded.second
        if (selectedRunId != null && selectedRunId != LIVE_RUN_KEY && reports.none { it.runId == selectedRunId }) {
            selectedRunId = null
        }
        loading = false
    }

    val liveFallbackReport = rememberLiveFallbackReport(liveMetrics, runLog, running)
    val showLiveOption = running || liveMetrics.hasMetrics || runLog.all.isNotEmpty()
    val activeReport: RunDiagnosticReport? = when {
        selectedRunId == LIVE_RUN_KEY -> liveFallbackReport
        selectedRunId != null -> reports.firstOrNull { it.runId == selectedRunId } ?: reports.firstOrNull()
        running -> liveFallbackReport
        reports.isNotEmpty() -> reports.first()
        showLiveOption -> liveFallbackReport
        else -> null
    }
    val timeFormatter = remember { SimpleDateFormat("MM-dd HH:mm:ss", Locale.US) }

    MaaModalSheet(onDismiss = onDismiss) { sheetModifier ->
        Column(
            modifier = sheetModifier,
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                MaaSheetHeader(
                    title = stringResource(R.string.diag_sheet_title),
                    onClose = onDismiss,
                )
            }

            // Tab selector + refresh action
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
            ) {
                Row(
                    modifier = Modifier
                        .weight(1f)
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    MaaChoiceChip(
                        label = stringResource(R.string.diag_tab_summary),
                        selected = selectedTab == DIAG_TAB_SUMMARY,
                        onClick = { selectedTab = DIAG_TAB_SUMMARY },
                    )
                    MaaChoiceChip(
                        label = stringResource(R.string.diag_tab_errors),
                        selected = selectedTab == DIAG_TAB_ERRORS,
                        onClick = { selectedTab = DIAG_TAB_ERRORS },
                    )
                    val shotTabLabel = if (snapshots.isNotEmpty()) {
                        "${stringResource(R.string.diag_tab_screenshots)} (${snapshots.size})"
                    } else {
                        stringResource(R.string.diag_tab_screenshots)
                    }
                    MaaChoiceChip(
                        label = shotTabLabel,
                        selected = selectedTab == DIAG_TAB_SCREENSHOTS,
                        onClick = { selectedTab = DIAG_TAB_SCREENSHOTS },
                    )
                }
                IconButton(
                    onClick = { refreshNonce++ },
                    modifier = Modifier.size(32.dp),
                ) {
                    Icon(
                        imageVector = Icons.Outlined.Refresh,
                        contentDescription = stringResource(R.string.diag_refresh),
                        modifier = Modifier.size(18.dp),
                    )
                }
            }

            // Run selector strip when multiple reports exist (Summary & Errors tabs)
            if (selectedTab != DIAG_TAB_SCREENSHOTS && (reports.size > 1 || (showLiveOption && reports.isNotEmpty()))) {
                LazyRow(
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    if (showLiveOption) {
                        val isSelected = selectedRunId == LIVE_RUN_KEY || (selectedRunId == null && running)
                        item(key = LIVE_RUN_KEY) {
                            MaaChoiceChip(
                                label = stringResource(R.string.diag_run_live),
                                selected = isSelected,
                                onClick = { selectedRunId = LIVE_RUN_KEY },
                            )
                        }
                    }
                    items(reports.take(12), key = { it.runId }) { report ->
                        val isSelected = selectedRunId == report.runId ||
                            (selectedRunId == null && !running && reports.firstOrNull()?.runId == report.runId)
                        val stamp = timeFormatter.format(Date(report.startedAtMs))
                        val dotColor = outcomeColor(report.outcome, isRunning = false)
                        MaaChoiceChip(
                            label = stamp,
                            selected = isSelected,
                            onClick = { selectedRunId = report.runId },
                            leading = {
                                Box(
                                    modifier = Modifier
                                        .size(6.dp)
                                        .clip(CircleShape)
                                        .background(dotColor),
                                )
                            },
                        )
                    }
                }
            }

            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            ) {
                when {
                    loading && reports.isEmpty() && snapshots.isEmpty() && !showLiveOption -> {
                        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                            CircularProgressIndicator()
                        }
                    }

                    selectedTab == DIAG_TAB_SUMMARY -> {
                        if (activeReport == null) {
                            MaaEmptyState(
                                icon = Icons.Outlined.CheckCircleOutline,
                                title = stringResource(R.string.diag_empty_runs_title),
                                hint = stringResource(R.string.diag_empty_runs_hint),
                                modifier = Modifier.fillMaxSize(),
                            )
                        } else {
                            SummaryMetricsTab(
                                report = activeReport,
                                isLive = running && activeReport.runId == liveFallbackReport.runId,
                                timeFormatter = timeFormatter,
                                onInspectError = { selectedTab = DIAG_TAB_ERRORS },
                            )
                        }
                    }

                    selectedTab == DIAG_TAB_ERRORS -> {
                        ErrorsAndLogsTab(
                            report = activeReport,
                            runLog = runLog,
                            isLiveReport = activeReport === liveFallbackReport,
                            focusTaskId = focusTaskId,
                            onCopyRedacted = { text ->
                                context.getSystemService(ClipboardManager::class.java)
                                    ?.setPrimaryClip(ClipData.newPlainText("PetitMeow Diagnostics", text))
                            },
                        )
                    }

                    else -> {
                        MaskedScreenshotsTab(
                            snapshots = snapshots,
                            timeFormatter = timeFormatter,
                            onOpenPreview = { previewSnapshot = it },
                        )
                    }
                }
            }

            HorizontalDivider(
                thickness = MaaDesignTokens.Separator.thickness,
                color = MaterialTheme.colorScheme.outline,
            )
            MaaButton(
                onClick = onExportLogs,
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = MaaDesignTokens.Spacing.xs, bottom = MaaDesignTokens.Spacing.lg),
            ) {
                Icon(
                    imageVector = Icons.Outlined.FileUpload,
                    contentDescription = null,
                    modifier = Modifier.size(MaaDesignTokens.IconSize.md),
                )
                Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                Text(stringResource(R.string.diag_export_zip_button))
            }
        }
    }

    previewSnapshot?.let { item ->
        PinchZoomSnapshotDialog(
            item = item,
            timeFormatter = timeFormatter,
            onDismiss = { previewSnapshot = null },
        )
    }
}

@Composable
private fun rememberLiveFallbackReport(
    liveMetrics: LiveRunMetricsSnapshot,
    runLog: RunLogSnapshot,
    running: Boolean,
): RunDiagnosticReport {
    val renderedProgress = runLog.progress.takeLast(60).map { entry ->
        "[${entry.kind.name}] ${TelemetryScrubber.scrubText(entry.text.asString())}"
    }
    val renderedStderr = runLog.all
        .filter { it.kind == RunLogKind.AgentError }
        .takeLast(40)
        .map { entry -> TelemetryScrubber.scrubText(entry.text.asString()) }

    val groups = remember(runLog.progress) { groupRunLog(runLog.progress) }
    val taskRows = groups.mapIndexedNotNull { idx, grp ->
        val title = grp.title ?: return@mapIndexedNotNull null
        val isLast = idx == groups.lastIndex
        val st = grp.status(running = running, isLast = isLast)
        val statusWire = when (st) {
            RunLogTaskStatus.Succeeded -> RunTaskDiagnostic.STATUS_OK
            RunLogTaskStatus.Failed -> RunTaskDiagnostic.STATUS_FAILED
            RunLogTaskStatus.Running -> RunTaskDiagnostic.STATUS_RUNNING
            RunLogTaskStatus.Interrupted -> RunTaskDiagnostic.STATUS_CANCELLED
        }
        val errLine = grp.lines.lastOrNull { it.kind == RunLogKind.Error }?.text?.asString()
        RunTaskDiagnostic(
            taskId = if (isLast && !liveMetrics.activeTaskName.isNullOrBlank()) {
                liveMetrics.activeTaskName
            } else {
                title
            },
            label = title,
            status = statusWire,
            durationMs = grp.elapsedMillis ?: 0L,
            stepCount = if (isLast) liveMetrics.stepCount else 0,
            counters = if (isLast) liveMetrics.counters else emptyMap(),
            matchScores = if (isLast) liveMetrics.matchScores else emptyMap(),
            errorCode = if (st == RunLogTaskStatus.Failed && isLast) liveMetrics.errorCode else null,
            errorMessage = errLine?.let { TelemetryScrubber.scrubText(it) },
        )
    }

    val hasFailed = taskRows.any { it.status == RunTaskDiagnostic.STATUS_FAILED } ||
        runLog.progress.any { it.kind == RunLogKind.Error }
    val started = liveMetrics.startedAtMs.takeIf { it > 0L }
        ?: runLog.all.firstOrNull()?.atMillis
        ?: System.currentTimeMillis()
    val ended = if (running) System.currentTimeMillis() else {
        maxOf(liveMetrics.updatedAtMs, runLog.all.lastOrNull()?.atMillis ?: started)
    }

    return RunDiagnosticReport(
        runId = liveMetrics.runId ?: LIVE_RUN_KEY,
        startedAtMs = started,
        durationMs = (ended - started).coerceAtLeast(0L),
        outcome = if (hasFailed) RunDiagnosticReport.OUTCOME_FAILED else RunDiagnosticReport.OUTCOME_OK,
        fpsAvg = liveMetrics.fps.avg,
        fpsP50 = liveMetrics.fps.p50,
        fpsP95 = liveMetrics.fps.p95,
        thermalPeakC = liveMetrics.thermalPeakC ?: liveMetrics.thermalTempC,
        thermalLevel = liveMetrics.thermalLevel.wire,
        tasks = taskRows,
        recentLogs = renderedProgress,
        stderrTail = renderedStderr,
    )
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun SummaryMetricsTab(
    report: RunDiagnosticReport,
    isLive: Boolean,
    timeFormatter: SimpleDateFormat,
    onInspectError: () -> Unit,
) {
    val scheme = MaterialTheme.colorScheme
    val outcomeLabel = when {
        isLive -> stringResource(R.string.diag_outcome_running)
        report.outcome == RunDiagnosticReport.OUTCOME_OK -> stringResource(R.string.diag_outcome_ok)
        report.outcome == RunDiagnosticReport.OUTCOME_FAILED -> stringResource(R.string.diag_outcome_failed)
        else -> stringResource(R.string.diag_outcome_cancelled)
    }
    val outcomeAccent = outcomeColor(report.outcome, isLive)
    val thermalEnum = ThermalLevel.entries.firstOrNull { it.wire == report.thermalLevel.lowercase(Locale.ROOT) }
        ?: ThermalLevel.NORMAL
    val (thermalLevelText, thermalFg, thermalBg) = thermalPillStyle(thermalEnum)

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
    ) {
        item(key = "hero") {
            Surface(
                shape = RoundedCornerShape(MaaTheme.style.radii.card),
                color = scheme.surfaceContainerLow,
                border = BorderStroke(MaaDesignTokens.Separator.thickness, outcomeAccent.copy(alpha = 0.45f)),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(MaaDesignTokens.Spacing.md),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                ) {
                    Box(
                        modifier = Modifier
                            .size(10.dp)
                            .clip(CircleShape)
                            .background(outcomeAccent),
                    )
                    Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Text(
                            text = outcomeLabel,
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.SemiBold,
                            color = outcomeAccent,
                        )
                        Text(
                            text = "${report.runId} · ${timeFormatter.format(Date(report.startedAtMs))}",
                            style = MaterialTheme.typography.labelSmall.copy(fontFamily = FontFamily.Monospace),
                            color = scheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    Text(
                        text = formatExactDurationMs(report.durationMs),
                        style = MaterialTheme.typography.titleSmall.copy(fontFamily = FontFamily.Monospace),
                        fontWeight = FontWeight.SemiBold,
                        color = scheme.onSurface,
                    )
                }
            }
        }

        item(key = "kpi_grid") {
            Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs)) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                ) {
                    DiagnosticKpiCard(
                        title = stringResource(R.string.diag_metric_fps_title),
                        value = stringResource(
                            R.string.diag_metric_fps_value,
                            formatOneDecimal(report.fpsAvg),
                            formatOneDecimal(report.fpsP50),
                            formatOneDecimal(report.fpsP95),
                        ),
                        modifier = Modifier.weight(1f),
                    )
                    DiagnosticKpiCard(
                        title = stringResource(R.string.diag_metric_thermal_title),
                        value = report.thermalPeakC?.let {
                            stringResource(R.string.diag_metric_thermal_peak, formatOneDecimal(it.toDouble()))
                        } ?: stringResource(R.string.diag_metric_thermal_na),
                        badgeText = thermalLevelText,
                        badgeFg = thermalFg,
                        badgeBg = thermalBg,
                        modifier = Modifier.weight(1f),
                    )
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                ) {
                    DiagnosticKpiCard(
                        title = stringResource(R.string.diag_metric_backend_title),
                        value = listOf(report.backend, report.displayMode)
                            .filter(String::isNotBlank)
                            .joinToString(" / ")
                            .ifBlank { "-" },
                        modifier = Modifier.weight(1f),
                    )
                    DiagnosticKpiCard(
                        title = stringResource(R.string.diag_metric_resolution_title),
                        value = report.resolution.ifBlank { "-" },
                        subtitle = stringResource(R.string.diag_metric_insets_fmt, report.safeInsets),
                        modifier = Modifier.weight(1f),
                    )
                }
            }
        }

        if (report.tasks.isNotEmpty()) {
            item(key = "tasks_header") {
                Text(
                    text = "${stringResource(R.string.diag_section_tasks)} (${report.tasks.size})",
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold,
                    color = scheme.onSurface,
                    modifier = Modifier.padding(top = MaaDesignTokens.Spacing.xs),
                )
            }
            itemsIndexed(report.tasks, key = { idx, t -> "${idx}_${t.taskId}" }) { _, task ->
                val statusEnum = when (task.status) {
                    RunTaskDiagnostic.STATUS_OK -> RunLogTaskStatus.Succeeded
                    RunTaskDiagnostic.STATUS_FAILED -> RunLogTaskStatus.Failed
                    RunTaskDiagnostic.STATUS_RUNNING -> RunLogTaskStatus.Running
                    else -> RunLogTaskStatus.Interrupted
                }
                val (statusLabel, fg, bg) = taskStatusBadgeStyle(statusEnum)
                MaaCard(
                    modifier = Modifier
                        .fillMaxWidth()
                        .then(
                            if (statusEnum == RunLogTaskStatus.Failed) {
                                Modifier.clickable(onClick = onInspectError)
                            } else {
                                Modifier
                            },
                        ),
                    contentPadding = PaddingValues(MaaDesignTokens.Spacing.sm),
                ) {
                    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            Text(
                                text = task.label.ifBlank { task.taskId },
                                style = MaterialTheme.typography.bodyMedium,
                                fontWeight = FontWeight.SemiBold,
                                color = scheme.onSurface,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                modifier = Modifier.weight(1f),
                            )
                            TaskInlineBadge(label = statusLabel, contentColor = fg, containerColor = bg)
                            Text(
                                text = formatExactDurationMs(task.durationMs),
                                style = MaterialTheme.typography.labelSmall.copy(fontFamily = FontFamily.Monospace),
                                color = scheme.onSurfaceVariant,
                            )
                        }
                        FlowRow(
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            if (task.group.isNotBlank()) {
                                TaskInlineBadge(
                                    label = task.group,
                                    contentColor = scheme.onSurfaceVariant,
                                    containerColor = scheme.surfaceContainerHigh,
                                )
                            }
                            TaskInlineBadge(
                                label = stringResource(R.string.diag_task_steps_fmt, task.stepCount),
                                contentColor = scheme.onSurfaceVariant,
                                containerColor = scheme.surfaceContainerHigh,
                                monospace = true,
                            )
                            task.errorCode?.takeIf(String::isNotBlank)?.let { code ->
                                TaskInlineBadge(
                                    label = code,
                                    contentColor = scheme.onErrorContainer,
                                    containerColor = scheme.errorContainer,
                                    monospace = true,
                                )
                            }
                            task.counters.entries.take(6).forEach { (k, v) ->
                                val num = if (v == v.toLong().toDouble()) v.toLong().toString() else formatOneDecimal(v)
                                TaskInlineBadge(
                                    label = "$k=$num",
                                    contentColor = MaaTheme.palette.info.content,
                                    containerColor = MaaTheme.palette.info.container,
                                    monospace = true,
                                )
                            }
                            task.matchScores.entries.take(4).forEach { (k, v) ->
                                TaskInlineBadge(
                                    label = "$k=${String.format(Locale.ROOT, "%.2f", v)}",
                                    contentColor = MaaTheme.palette.success.content,
                                    containerColor = MaaTheme.palette.success.container,
                                    monospace = true,
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun DiagnosticKpiCard(
    title: String,
    value: String,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    badgeText: String? = null,
    badgeFg: Color = Color.Unspecified,
    badgeBg: Color = Color.Unspecified,
) {
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(MaaTheme.style.radii.card),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outlineVariant),
    ) {
        Column(
            modifier = Modifier.padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = MaaDesignTokens.Spacing.sm),
            verticalArrangement = Arrangement.spacedBy(3.dp),
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.weight(1f),
                )
                if (badgeText != null) {
                    TaskInlineBadge(label = badgeText, contentColor = badgeFg, containerColor = badgeBg)
                }
            }
            Text(
                text = value,
                style = MaterialTheme.typography.bodyMedium.copy(
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.SemiBold,
                ),
                color = MaterialTheme.colorScheme.onSurface,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (subtitle != null) {
                Text(
                    text = subtitle,
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        fontSize = 10.sp,
                    ),
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

@Composable
private fun ErrorsAndLogsTab(
    report: RunDiagnosticReport?,
    runLog: RunLogSnapshot,
    isLiveReport: Boolean,
    focusTaskId: String?,
    onCopyRedacted: (String) -> Unit,
) {
    val context = LocalContext.current
    val scheme = MaterialTheme.colorScheme
    val palette = MaaTheme.palette
    var copied by remember { mutableStateOf(false) }
    var copiedJsonl by remember { mutableStateOf(false) }
    var severityFilterName by rememberSaveable { mutableStateOf(LogSeverityFilter.ALL.name) }
    val severityFilter = runCatching { LogSeverityFilter.valueOf(severityFilterName) }
        .getOrDefault(LogSeverityFilter.ALL)

    LaunchedEffect(copied) {
        if (copied) {
            delay(1_800L)
            copied = false
        }
    }
    LaunchedEffect(copiedJsonl) {
        if (copiedJsonl) {
            delay(1_800L)
            copiedJsonl = false
        }
    }

    if (report == null) {
        MaaEmptyState(
            icon = Icons.Outlined.CheckCircleOutline,
            title = stringResource(R.string.diag_errors_none_title),
            hint = stringResource(R.string.diag_errors_none_hint),
            modifier = Modifier.fillMaxSize(),
        )
        return
    }

    val useLiveEntries = isLiveReport && runLog.all.isNotEmpty()
    val metricTotal = remember(useLiveEntries, runLog, report) {
        if (useLiveEntries) runLog.all.size else report.recentLogs.size + report.stderrTail.size
    }
    val metricErrors = remember(useLiveEntries, runLog, report) {
        if (useLiveEntries) {
            runLog.all.count { it.kind.isErrorLevel() }
        } else {
            report.recentLogs.count { inferPlainLineSeverity(it) == AppLogLevelFilter.ERROR } + report.stderrTail.size
        }
    }
    val metricWarns = remember(useLiveEntries, runLog, report) {
        if (useLiveEntries) {
            runLog.all.count { it.kind == RunLogKind.Warning }
        } else {
            report.recentLogs.count { inferPlainLineSeverity(it) == AppLogLevelFilter.WARN }
        }
    }
    val metricDropped = if (useLiveEntries) runLog.omittedRaw else 0L

    val filteredRecentLogs = remember(report.recentLogs, severityFilter) {
        when (severityFilter) {
            LogSeverityFilter.ERROR -> report.recentLogs.filter { inferPlainLineSeverity(it) == AppLogLevelFilter.ERROR }
            LogSeverityFilter.WARN -> report.recentLogs.filter { inferPlainLineSeverity(it) == AppLogLevelFilter.WARN }
            else -> report.recentLogs
        }
    }

    val failedTasks = remember(report, focusTaskId) {
        val raw = report.tasks.filter {
            it.status == RunTaskDiagnostic.STATUS_FAILED || !it.errorCode.isNullOrBlank()
        }
        if (focusTaskId.isNullOrBlank()) {
            raw
        } else {
            raw.sortedByDescending { it.taskId == focusTaskId || it.label == focusTaskId }
        }
    }

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
    ) {
        item(key = "metrics_and_filter") {
            Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs)) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    TaskInlineBadge(
                        label = stringResource(R.string.log_console_diag_metric_total, metricTotal),
                        contentColor = scheme.onSurfaceVariant,
                        containerColor = scheme.surfaceContainerHighest,
                        monospace = true,
                    )
                    TaskInlineBadge(
                        label = stringResource(R.string.log_console_diag_metric_error, metricErrors),
                        contentColor = if (metricErrors > 0) scheme.onErrorContainer else scheme.onSurfaceVariant,
                        containerColor = if (metricErrors > 0) scheme.errorContainer else scheme.surfaceContainerHighest,
                        monospace = true,
                    )
                    TaskInlineBadge(
                        label = stringResource(R.string.log_console_diag_metric_warn, metricWarns),
                        contentColor = if (metricWarns > 0) palette.warning.content else scheme.onSurfaceVariant,
                        containerColor = if (metricWarns > 0) palette.warning.container else scheme.surfaceContainerHighest,
                        monospace = true,
                    )
                    TaskInlineBadge(
                        label = stringResource(R.string.log_console_diag_metric_dropped, metricDropped),
                        contentColor = if (metricDropped > 0L) palette.warning.content else scheme.onSurfaceVariant,
                        containerColor = if (metricDropped > 0L) palette.warning.container else scheme.surfaceContainerHighest,
                        monospace = true,
                    )
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    MaaChoiceChip(
                        label = stringResource(R.string.log_console_severity_all),
                        selected = severityFilter == LogSeverityFilter.ALL,
                        onClick = { severityFilterName = LogSeverityFilter.ALL.name },
                    )
                    MaaChoiceChip(
                        label = stringResource(R.string.log_console_severity_error, metricErrors),
                        selected = severityFilter == LogSeverityFilter.ERROR,
                        onClick = {
                            severityFilterName = if (severityFilter == LogSeverityFilter.ERROR) {
                                LogSeverityFilter.ALL.name
                            } else {
                                LogSeverityFilter.ERROR.name
                            }
                        },
                    )
                    MaaChoiceChip(
                        label = stringResource(R.string.log_console_severity_warn, metricWarns),
                        selected = severityFilter == LogSeverityFilter.WARN,
                        onClick = {
                            severityFilterName = if (severityFilter == LogSeverityFilter.WARN) {
                                LogSeverityFilter.ALL.name
                            } else {
                                LogSeverityFilter.WARN.name
                            }
                        },
                    )
                }
            }
        }

        item(key = "copy_bar") {
            val hasCopyableJsonl = when (severityFilter) {
                LogSeverityFilter.ERROR -> metricErrors > 0
                LogSeverityFilter.WARN -> metricWarns > 0
                else -> metricTotal > 0
            }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs, Alignment.End),
            ) {
                FilledTonalButton(
                    onClick = {
                        val jsonl = if (useLiveEntries) {
                            val taskByEntryId = inferEntryTaskNames(runLog.all)
                            val entries = runLog.all.filter { severityFilter.matches(it.kind) }
                            formatEntriesRedactedJsonl(
                                entries = entries,
                                textOf = { it.text.resolve(context) },
                                taskByEntryId = taskByEntryId,
                            )
                        } else {
                            formatDiagnosticTailRedactedJsonl(
                                recentLogs = filteredRecentLogs,
                                stderrTail = if (severityFilter == LogSeverityFilter.WARN) emptyList() else report.stderrTail,
                            )
                        }
                        onCopyRedacted(jsonl)
                        copiedJsonl = true
                    },
                    enabled = hasCopyableJsonl,
                ) {
                    Icon(
                        imageVector = if (copiedJsonl) Icons.Outlined.Check else Icons.Outlined.DataObject,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                    Spacer(Modifier.width(6.dp))
                    Text(
                        text = stringResource(
                            if (copiedJsonl) R.string.log_console_copied else R.string.log_console_copy_jsonl,
                        ),
                    )
                }
                FilledTonalButton(
                    onClick = {
                        onCopyRedacted(redactLogText(RunDiagnosticsStore.formatRedactedTextSummary(report)))
                        copied = true
                    },
                ) {
                    Icon(
                        imageVector = if (copied) Icons.Outlined.Check else Icons.Outlined.ContentCopy,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                    Spacer(Modifier.width(6.dp))
                    Text(
                        text = stringResource(
                            if (copied) R.string.diag_copied_redacted else R.string.diag_copy_redacted,
                        ),
                    )
                }
            }
        }

        if (failedTasks.isEmpty()) {
            item(key = "no_errors") {
                Surface(
                    shape = RoundedCornerShape(MaaTheme.style.radii.card),
                    color = MaaTheme.palette.success.container.copy(alpha = 0.5f),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Row(
                        modifier = Modifier.padding(MaaDesignTokens.Spacing.md),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.CheckCircleOutline,
                            contentDescription = null,
                            tint = MaaTheme.palette.success.content,
                        )
                        Column {
                            Text(
                                text = stringResource(R.string.diag_errors_none_title),
                                style = MaterialTheme.typography.titleSmall,
                                color = MaaTheme.palette.success.content,
                            )
                            Text(
                                text = stringResource(R.string.diag_errors_none_hint),
                                style = MaterialTheme.typography.bodySmall,
                                color = scheme.onSurfaceVariant,
                            )
                        }
                    }
                }
            }
        } else {
            itemsIndexed(failedTasks, key = { idx, t -> "err_${idx}_${t.taskId}" }) { _, task ->
                val hintKind = RunDiagnosticsStore.classifyErrorHint(
                    errorCode = task.errorCode,
                    errorMessage = task.errorMessage,
                    failureNode = task.failureNode,
                )
                val highlighted = !focusTaskId.isNullOrBlank() &&
                    (task.taskId == focusTaskId || task.label == focusTaskId)
                Surface(
                    shape = RoundedCornerShape(MaaTheme.style.radii.card),
                    color = scheme.errorContainer.copy(alpha = if (highlighted) 0.55f else 0.35f),
                    border = BorderStroke(
                        if (highlighted) 1.dp else MaaDesignTokens.Separator.thickness,
                        scheme.error.copy(alpha = if (highlighted) 0.8f else 0.45f),
                    ),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(
                        modifier = Modifier.padding(MaaDesignTokens.Spacing.md),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.ErrorOutline,
                                contentDescription = null,
                                tint = scheme.error,
                                modifier = Modifier.size(18.dp),
                            )
                            Text(
                                text = task.label.ifBlank { task.taskId },
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                                color = scheme.onErrorContainer,
                                modifier = Modifier.weight(1f),
                            )
                            task.errorCode?.takeIf(String::isNotBlank)?.let { code ->
                                TaskInlineBadge(
                                    label = stringResource(R.string.diag_error_code_fmt, code),
                                    contentColor = scheme.onError,
                                    containerColor = scheme.error,
                                    monospace = true,
                                )
                            }
                        }
                        if (!task.failureNode.isNullOrBlank()) {
                            Text(
                                text = stringResource(
                                    R.string.diag_error_node_fmt,
                                    task.failureNode,
                                    task.failureStage ?: "unknown",
                                ),
                                style = MaterialTheme.typography.labelSmall.copy(fontFamily = FontFamily.Monospace),
                                color = scheme.onErrorContainer.copy(alpha = 0.88f),
                            )
                        }
                        task.errorMessage?.takeIf(String::isNotBlank)?.let { rawMsg ->
                            Text(
                                text = redactLogText(rawMsg),
                                style = MaterialTheme.typography.bodySmall,
                                color = scheme.onErrorContainer,
                            )
                        }
                        Surface(
                            shape = RoundedCornerShape(MaaTheme.style.radii.inner),
                            color = scheme.surface.copy(alpha = 0.85f),
                            modifier = Modifier.fillMaxWidth(),
                        ) {
                            Row(
                                modifier = Modifier.padding(MaaDesignTokens.Spacing.sm),
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                                verticalAlignment = Alignment.Top,
                            ) {
                                Icon(
                                    imageVector = Icons.Outlined.Lightbulb,
                                    contentDescription = null,
                                    tint = MaaTheme.palette.warning.content,
                                    modifier = Modifier.size(16.dp),
                                )
                                Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                                    Text(
                                        text = stringResource(R.string.diag_error_hint_label),
                                        style = MaterialTheme.typography.labelSmall,
                                        fontWeight = FontWeight.SemiBold,
                                        color = MaaTheme.palette.warning.content,
                                    )
                                    Text(
                                        text = errorHintText(hintKind),
                                        style = MaterialTheme.typography.bodySmall,
                                        color = scheme.onSurface,
                                    )
                                }
                            }
                        }
                    }
                }
            }
        }

        item(key = "recent_logs") {
            MaaCard(
                title = "${stringResource(R.string.diag_section_recent_logs)} (${filteredRecentLogs.size}/${report.recentLogs.size})",
                collapsible = true,
                initiallyExpanded = failedTasks.isNotEmpty() || severityFilter != LogSeverityFilter.ALL,
            ) {
                val scrubbedText = remember(filteredRecentLogs) {
                    filteredRecentLogs.takeLast(60).joinToString("\n") { redactLogText(it) }
                }
                Text(
                    text = scrubbedText.ifBlank {
                        stringResource(
                            if (report.recentLogs.isEmpty()) R.string.diag_logs_empty else R.string.log_console_filter_empty,
                        )
                    },
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontFamily = FontFamily.Monospace,
                        lineHeight = 16.sp,
                    ),
                    color = scheme.onSurfaceVariant,
                )
            }
        }

        if (report.stderrTail.isNotEmpty() && severityFilter != LogSeverityFilter.WARN) {
            item(key = "stderr_tail") {
                MaaCard(
                    title = "${stringResource(R.string.diag_section_stderr)} (${report.stderrTail.size})",
                    collapsible = true,
                    initiallyExpanded = severityFilter == LogSeverityFilter.ERROR,
                ) {
                    val scrubbedStderr = remember(report.stderrTail) {
                        report.stderrTail.takeLast(60).joinToString("\n") { redactLogText(it) }
                    }
                    Text(
                        text = scrubbedStderr,
                        style = MaterialTheme.typography.labelSmall.copy(
                            fontFamily = FontFamily.Monospace,
                            lineHeight = 16.sp,
                        ),
                        color = scheme.error,
                    )
                }
            }
        }
    }
}

@Composable
private fun MaskedScreenshotsTab(
    snapshots: List<SnapshotItem>,
    timeFormatter: SimpleDateFormat,
    onOpenPreview: (SnapshotItem) -> Unit,
) {
    var filterSource by rememberSaveable { mutableStateOf<String?>(null) }
    val filtered = remember(snapshots, filterSource) {
        when (filterSource) {
            SnapshotSource.RUN_DIAGNOSTICS.name -> snapshots.filter { it.source == SnapshotSource.RUN_DIAGNOSTICS }
            SnapshotSource.ON_ERROR.name -> snapshots.filter { it.source == SnapshotSource.ON_ERROR }
            SnapshotSource.INSPECT.name -> snapshots.filter { it.source == SnapshotSource.INSPECT }
            else -> snapshots
        }
    }

    Column(
        modifier = Modifier.fillMaxSize(),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
    ) {
        Surface(
            shape = RoundedCornerShape(MaaTheme.style.radii.button),
            color = MaaTheme.palette.info.container.copy(alpha = 0.65f),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Row(
                modifier = Modifier.padding(horizontal = MaaDesignTokens.Spacing.sm, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Icon(
                    imageVector = Icons.Outlined.Shield,
                    contentDescription = null,
                    tint = MaaTheme.palette.info.content,
                    modifier = Modifier.size(16.dp),
                )
                Text(
                    text = stringResource(R.string.diag_shots_privacy_banner),
                    style = MaterialTheme.typography.labelSmall,
                    color = MaaTheme.palette.info.content,
                )
            }
        }

        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            MaaChoiceChip(
                label = stringResource(R.string.diag_shots_filter_all),
                selected = filterSource == null,
                onClick = { filterSource = null },
            )
            MaaChoiceChip(
                label = stringResource(R.string.diag_shots_filter_runs),
                selected = filterSource == SnapshotSource.RUN_DIAGNOSTICS.name,
                onClick = { filterSource = SnapshotSource.RUN_DIAGNOSTICS.name },
            )
            MaaChoiceChip(
                label = stringResource(R.string.diag_shots_filter_on_error),
                selected = filterSource == SnapshotSource.ON_ERROR.name,
                onClick = { filterSource = SnapshotSource.ON_ERROR.name },
            )
            MaaChoiceChip(
                label = stringResource(R.string.diag_shots_filter_inspect),
                selected = filterSource == SnapshotSource.INSPECT.name,
                onClick = { filterSource = SnapshotSource.INSPECT.name },
            )
        }

        if (filtered.isEmpty()) {
            MaaEmptyState(
                icon = Icons.Outlined.PhotoLibrary,
                title = stringResource(R.string.diag_shots_empty_title),
                hint = stringResource(R.string.diag_shots_empty_hint),
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            )
        } else {
            BoxWithConstraints(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth(),
            ) {
                val columns = if (maxWidth >= 560.dp) 3 else 2
                LazyVerticalGrid(
                    columns = GridCells.Fixed(columns),
                    modifier = Modifier.fillMaxSize(),
                    verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    contentPadding = PaddingValues(bottom = MaaDesignTokens.Spacing.sm),
                ) {
                    items(filtered, key = { it.file.absolutePath }) { item ->
                        MaskedSnapshotTile(
                            item = item,
                            timeLabel = timeFormatter.format(Date(item.modifiedAtMs)),
                            onClick = { onOpenPreview(item) },
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun MaskedSnapshotTile(
    item: SnapshotItem,
    timeLabel: String,
    onClick: () -> Unit,
) {
    var thumb by remember(item.file.absolutePath, item.modifiedAtMs) { mutableStateOf<ImageBitmap?>(null) }
    var failed by remember(item.file.absolutePath, item.modifiedAtMs) { mutableStateOf(false) }

    LaunchedEffect(item.file.absolutePath, item.modifiedAtMs) {
        val decoded = withContext(MaaDispatchers.IO) {
            // 无论来源是否已落盘脱敏，展示前一律经 UidMasker 涂黑右下角 UID
            RunDiagnosticsStore.decodeMaskedBitmap(item.file, maxSidePx = 480)?.asImageBitmap()
        }
        thumb = decoded
        failed = decoded == null
    }

    val sourceLabel = when (item.source) {
        SnapshotSource.RUN_DIAGNOSTICS -> stringResource(R.string.diag_shots_filter_runs)
        SnapshotSource.ON_ERROR -> stringResource(R.string.diag_shots_filter_on_error)
        SnapshotSource.INSPECT -> stringResource(R.string.diag_shots_filter_inspect)
    }
    val sizeKb = ((item.sizeBytes + 1023L) / 1024L).coerceAtLeast(1L)

    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(MaaTheme.style.radii.card))
            .clickable(onClick = onClick),
        shape = RoundedCornerShape(MaaTheme.style.radii.card),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outlineVariant),
    ) {
        Column {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .aspectRatio(16f / 9f)
                    .background(MaterialTheme.colorScheme.surfaceContainerHighest),
                contentAlignment = Alignment.Center,
            ) {
                val bmp = thumb
                when {
                    bmp != null -> Image(
                        bitmap = bmp,
                        contentDescription = item.name,
                        contentScale = ContentScale.Crop,
                        modifier = Modifier.fillMaxSize(),
                    )
                    failed -> Icon(
                        imageVector = Icons.Outlined.BrokenImage,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    else -> CircularProgressIndicator(
                        strokeWidth = 2.dp,
                        modifier = Modifier.size(20.dp),
                    )
                }
                TaskInlineBadge(
                    label = stringResource(R.string.diag_shots_badge_masked),
                    contentColor = Color.White,
                    containerColor = Color.Black.copy(alpha = 0.68f),
                    modifier = Modifier
                        .align(Alignment.BottomEnd)
                        .padding(4.dp),
                )
            }
            Column(
                modifier = Modifier.padding(horizontal = 8.dp, vertical = 6.dp),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Text(
                    text = item.name,
                    style = MaterialTheme.typography.labelSmall.copy(fontFamily = FontFamily.Monospace),
                    color = MaterialTheme.colorScheme.onSurface,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = "$sourceLabel · $timeLabel · ${sizeKb}KB",
                    style = MaterialTheme.typography.labelSmall.copy(fontSize = 10.sp),
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

/** Fullscreen pinch-to-zoom + pan + double-tap preview displaying UID-masked bitmap. */
@Composable
private fun PinchZoomSnapshotDialog(
    item: SnapshotItem,
    timeFormatter: SimpleDateFormat,
    onDismiss: () -> Unit,
) {
    var fullImage by remember(item.file.absolutePath, item.modifiedAtMs) { mutableStateOf<ImageBitmap?>(null) }
    var decodeFailed by remember(item.file.absolutePath, item.modifiedAtMs) { mutableStateOf(false) }
    var scale by remember(item.file.absolutePath) { mutableFloatStateOf(1f) }
    var offset by remember(item.file.absolutePath) { mutableStateOf(Offset.Zero) }
    var viewport by remember { mutableStateOf(IntSize.Zero) }

    LaunchedEffect(item.file.absolutePath, item.modifiedAtMs) {
        val bmp = withContext(MaaDispatchers.IO) {
            RunDiagnosticsStore.decodeMaskedBitmap(item.file, maxSidePx = 1920)?.asImageBitmap()
        }
        fullImage = bmp
        decodeFailed = bmp == null
    }

    fun clampOffset(raw: Offset, targetScale: Float): Offset {
        if (targetScale <= 1f || viewport.width == 0 || viewport.height == 0) return Offset.Zero
        val maxX = (viewport.width * (targetScale - 1f)) * 0.5f
        val maxY = (viewport.height * (targetScale - 1f)) * 0.5f
        return Offset(
            x = raw.x.coerceIn(-maxX, maxX),
            y = raw.y.coerceIn(-maxY, maxY),
        )
    }

    Dialog(
        onDismissRequest = onDismiss,
        properties = DialogProperties(usePlatformDefaultWidth = false),
    ) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color.Black.copy(alpha = 0.95f)),
        ) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .onSizeChanged { viewport = it }
                    .pointerInput(item.file.absolutePath) {
                        detectTransformGestures { _, pan, zoom, _ ->
                            val nextScale = (scale * zoom).coerceIn(1f, MAX_PREVIEW_ZOOM)
                            scale = nextScale
                            offset = if (nextScale <= 1.01f) {
                                Offset.Zero
                            } else {
                                clampOffset(offset + pan, nextScale)
                            }
                        }
                    }
                    .pointerInput(item.file.absolutePath) {
                        detectTapGestures(
                            onDoubleTap = {
                                if (scale > 1.2f) {
                                    scale = 1f
                                    offset = Offset.Zero
                                } else {
                                    scale = 2.5f
                                }
                            },
                        )
                    },
                contentAlignment = Alignment.Center,
            ) {
                val bmp = fullImage
                when {
                    bmp != null -> Image(
                        bitmap = bmp,
                        contentDescription = item.name,
                        contentScale = ContentScale.Fit,
                        modifier = Modifier
                            .fillMaxSize()
                            .graphicsLayer {
                                scaleX = scale
                                scaleY = scale
                                translationX = offset.x
                                translationY = offset.y
                            },
                    )
                    decodeFailed -> Column(
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.BrokenImage,
                            contentDescription = null,
                            tint = Color.White.copy(alpha = 0.7f),
                            modifier = Modifier.size(36.dp),
                        )
                        Text(
                            text = stringResource(R.string.diag_shots_decode_failed),
                            color = Color.White.copy(alpha = 0.8f),
                            style = MaterialTheme.typography.bodySmall,
                        )
                    }
                    else -> CircularProgressIndicator(color = Color.White)
                }
            }

            // Top overlay controls
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .align(Alignment.TopCenter)
                    .background(Color.Black.copy(alpha = 0.6f))
                    .padding(horizontal = 12.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = item.name,
                        style = MaterialTheme.typography.labelLarge.copy(fontFamily = FontFamily.Monospace),
                        color = Color.White,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        text = "${timeFormatter.format(Date(item.modifiedAtMs))} · ${stringResource(R.string.diag_shots_badge_masked)}",
                        style = MaterialTheme.typography.labelSmall,
                        color = Color.White.copy(alpha = 0.75f),
                        maxLines = 1,
                    )
                }
                TaskInlineBadge(
                    label = stringResource(R.string.diag_shots_preview_zoom_fmt, (scale * 100f).roundToInt()),
                    contentColor = Color.White,
                    containerColor = Color.White.copy(alpha = 0.16f),
                    monospace = true,
                )
                IconButton(
                    onClick = {
                        scale = 1f
                        offset = Offset.Zero
                    },
                ) {
                    Icon(
                        imageVector = Icons.Outlined.RestartAlt,
                        contentDescription = stringResource(R.string.diag_shots_preview_reset),
                        tint = Color.White,
                    )
                }
                IconButton(onClick = onDismiss) {
                    Icon(
                        imageVector = Icons.Outlined.Close,
                        contentDescription = stringResource(R.string.common_close),
                        tint = Color.White,
                    )
                }
            }
        }
    }
}

@Composable
private fun outcomeColor(outcome: String, isRunning: Boolean): Color {
    val palette = MaaTheme.palette
    val scheme = MaterialTheme.colorScheme
    return when {
        isRunning -> palette.info.content
        outcome == RunDiagnosticReport.OUTCOME_OK -> palette.success.content
        outcome == RunDiagnosticReport.OUTCOME_FAILED -> scheme.error
        else -> palette.warning.content
    }
}

@Composable
private fun errorHintText(kind: ErrorHintKind): String = when (kind) {
    ErrorHintKind.VIRTUAL_DISPLAY_DISCONNECTED -> stringResource(R.string.diag_hint_vd_disconnected)
    ErrorHintKind.WHITE_SPLASH_TIMEOUT -> stringResource(R.string.diag_hint_white_splash)
    ErrorHintKind.LOW_STAMINA -> stringResource(R.string.diag_hint_low_stamina)
    ErrorHintKind.ACCESSIBILITY_PINCH -> stringResource(R.string.diag_hint_a11y_pinch)
    ErrorHintKind.ADB_INPUT_RESTRICTED -> stringResource(R.string.diag_hint_adb_input)
    ErrorHintKind.AGENT_CRASH -> stringResource(R.string.diag_hint_agent_crash)
    ErrorHintKind.TEMPLATE_NOT_FOUND -> stringResource(R.string.diag_hint_template_not_found)
    ErrorHintKind.THERMAL_PAUSED -> stringResource(R.string.diag_hint_thermal_paused)
    ErrorHintKind.UNKNOWN -> stringResource(R.string.diag_hint_unknown)
}

private fun formatOneDecimal(value: Double): String = String.format(Locale.ROOT, "%.1f", value)

private const val LIVE_RUN_KEY = "__live__"
private const val MAX_PREVIEW_ZOOM = 5f
