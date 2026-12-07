package com.aliothmoon.maafw.ai

import android.content.ClipboardManager
import android.content.Context
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSingleChoiceFlow
import com.aliothmoon.maafw.ui.components.maaVerticalScrollbar
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** AI 工作台 Tab 2：脱敏日志一键诊断（拆出以保持单文件精简 <= 800 行）。 */
@Composable
internal fun LogDiagnosisTabContent(
    settings: AiSettings,
    logDiagnostics: AiLogDiagnostics,
    onOpenSettings: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val scope = rememberCoroutineScope()
    val scrollState = rememberScrollState()
    var maxLines by rememberSaveable { mutableIntStateOf(AiLogDiagnostics.DEFAULT_MAX_LINES) }
    var running by remember { mutableStateOf(false) }
    var outcome by remember { mutableStateOf<LogDiagnosisOutcome?>(null) }
    var showScrubbedPreview by rememberSaveable { mutableStateOf(false) }

    Column(
        modifier = modifier
            .fillMaxSize()
            .maaVerticalScrollbar(scrollState)
            .verticalScroll(scrollState)
            .padding(MaaDesignTokens.Spacing.lg),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.md),
    ) {
        if (settings.isMasterActive && !settings.logDiagnosisEnabled) {
            NoticeActionBanner(
                text = stringResource(R.string.ai_diag_disabled_banner),
                actionLabel = stringResource(R.string.ai_banner_open_settings),
                onAction = onOpenSettings,
            )
        }

        Surface(
            modifier = Modifier.fillMaxWidth(),
            shape = RoundedCornerShape(MaaTheme.style.radii.card),
            color = MaterialTheme.colorScheme.surface,
            border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outline),
        ) {
            Column(
                modifier = Modifier.padding(MaaDesignTokens.Spacing.lg),
                verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            ) {
                Text(
                    text = stringResource(R.string.ai_diag_intro_title),
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold,
                )
                Text(
                    text = stringResource(R.string.ai_diag_intro_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                MaaSingleChoiceFlow(
                    options = listOf(
                        50 to stringResource(R.string.ai_diag_lines_option, 50),
                        80 to stringResource(R.string.ai_diag_lines_option, 80),
                        150 to stringResource(R.string.ai_diag_lines_option, 150),
                    ),
                    selected = maxLines,
                    enabled = !running,
                    onSelect = { maxLines = it },
                )
                MaaButton(
                    enabled = !running && settings.isLogDiagnosisReady && settings.textModel.isNotBlank(),
                    onClick = {
                        running = true
                        outcome = null
                        scope.launch {
                            outcome = logDiagnostics.diagnoseRecentLogs(maxLines = maxLines)
                            running = false
                        }
                    },
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    if (running) {
                        CircularProgressIndicator(
                            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            strokeWidth = MaaDesignTokens.Border.spinner,
                            color = MaterialTheme.colorScheme.onPrimary,
                        )
                        Spacer(modifier = Modifier.width(MaaDesignTokens.Spacing.xs))
                    }
                    Text(stringResource(R.string.ai_diag_run_action))
                }
            }
        }

        when (val current = outcome) {
            is LogDiagnosisOutcome.Skipped -> {
                val msg = when (current.reason) {
                    LogDiagnosisSkipReason.CONSENT_REQUIRED -> stringResource(R.string.ai_banner_consent_needed)
                    LogDiagnosisSkipReason.MASTER_DISABLED -> stringResource(R.string.ai_banner_master_off)
                    LogDiagnosisSkipReason.SUBSWITCH_OFF -> stringResource(R.string.ai_diag_disabled_banner)
                    LogDiagnosisSkipReason.MISSING_TEXT_MODEL -> stringResource(R.string.ai_error_missing_text_model)
                    LogDiagnosisSkipReason.NO_LOGS -> stringResource(R.string.ai_diag_no_logs)
                }
                StatusBanner(text = msg, isError = false)
            }
            is LogDiagnosisOutcome.Failed -> {
                StatusBanner(text = clientErrorLabel(current.error), isError = true)
            }
            is LogDiagnosisOutcome.Success -> {
                val report = current.report
                Surface(
                    modifier = Modifier.fillMaxWidth(),
                    shape = RoundedCornerShape(MaaTheme.style.radii.card),
                    color = MaterialTheme.colorScheme.surface,
                    border = BorderStroke(
                        MaaDesignTokens.Separator.thickness,
                        MaterialTheme.colorScheme.outline,
                    ),
                ) {
                    Column(
                        modifier = Modifier.padding(MaaDesignTokens.Spacing.lg),
                        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    ) {
                        Text(
                            text = stringResource(
                                R.string.ai_diag_meta_line,
                                report.severity.name,
                                report.confidence.name,
                                report.scrubbedLineCount,
                                report.latencyMs,
                            ),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        Text(
                            text = stringResource(R.string.ai_diag_summary_heading),
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.SemiBold,
                        )
                        Text(
                            text = report.summary,
                            style = MaterialTheme.typography.bodyMedium,
                        )
                        if (report.rootCauses.isNotEmpty()) {
                            Text(
                                text = stringResource(R.string.ai_diag_causes_heading),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                            )
                            report.rootCauses.forEach { cause ->
                                Text(text = "- $cause", style = MaterialTheme.typography.bodySmall)
                            }
                        }
                        if (report.calibrationSuggestions.isNotEmpty()) {
                            Text(
                                text = stringResource(R.string.ai_diag_suggestions_heading),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                            )
                            report.calibrationSuggestions.forEach { tip ->
                                Text(text = "- $tip", style = MaterialTheme.typography.bodySmall)
                            }
                        }
                        TextButton(onClick = { showScrubbedPreview = !showScrubbedPreview }) {
                            Text(
                                stringResource(
                                    if (showScrubbedPreview) R.string.ai_diag_hide_scrubbed
                                    else R.string.ai_diag_show_scrubbed,
                                ),
                            )
                        }
                        AnimatedVisibility(visible = showScrubbedPreview) {
                            Surface(
                                modifier = Modifier.fillMaxWidth(),
                                shape = RoundedCornerShape(8.dp),
                                color = MaterialTheme.colorScheme.surfaceContainerLow,
                            ) {
                                Text(
                                    text = report.scrubbedLogPreview,
                                    style = MaterialTheme.typography.bodySmall,
                                    fontFamily = FontFamily.Monospace,
                                    modifier = Modifier.padding(10.dp),
                                )
                            }
                        }
                    }
                }
            }
            null -> Unit
        }
    }
}

/** AI 工作台 Tab 3：公告 / 文本提取兑换码（预览勾选确认后才写入 `RedeemCodeStore`）。 */
@Composable
internal fun RedeemExtractorTabContent(
    settings: AiSettings,
    extractor: AiRedeemCodeExtractor,
    snackbarHostState: SnackbarHostState,
    modifier: Modifier = Modifier,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val scrollState = rememberScrollState()

    var rawText by rememberSaveable { mutableStateOf("") }
    var useLlm by rememberSaveable { mutableStateOf(true) }
    var revealRawCodes by remember { mutableStateOf(false) }
    var extracting by remember { mutableStateOf(false) }
    var candidates by remember { mutableStateOf<List<ExtractedCodeCandidate>>(emptyList()) }
    var lastUsedLlm by remember { mutableStateOf<Boolean?>(null) }
    var lastLlmError by remember { mutableStateOf<AiClientError?>(null) }

    val llmAvailable = settings.isRedeemExtractorReady && settings.textModel.isNotBlank()
    val emptyResultMsg = stringResource(R.string.ai_redeem_none_found)
    val selectedCount = candidates.count { it.selected && !it.alreadyExists }

    Column(
        modifier = modifier
            .fillMaxSize()
            .imePadding()
            .maaVerticalScrollbar(scrollState)
            .verticalScroll(scrollState)
            .padding(MaaDesignTokens.Spacing.lg),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.md),
    ) {
        Surface(
            modifier = Modifier.fillMaxWidth(),
            shape = RoundedCornerShape(MaaTheme.style.radii.card),
            color = MaterialTheme.colorScheme.surface,
            border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outline),
        ) {
            Column(
                modifier = Modifier.padding(MaaDesignTokens.Spacing.lg),
                verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            ) {
                Text(
                    text = stringResource(R.string.ai_redeem_intro_title),
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold,
                )
                Text(
                    text = stringResource(R.string.ai_redeem_intro_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                OutlinedTextField(
                    value = rawText,
                    onValueChange = { rawText = it },
                    modifier = Modifier.fillMaxWidth(),
                    minLines = 4,
                    maxLines = 8,
                    placeholder = { Text(stringResource(R.string.ai_redeem_input_placeholder)) },
                )
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Text(
                        text = stringResource(R.string.ai_redeem_use_llm_label),
                        style = MaterialTheme.typography.bodySmall,
                        color = if (llmAvailable) {
                            MaterialTheme.colorScheme.onSurface
                        } else {
                            MaterialTheme.colorScheme.onSurfaceVariant
                        },
                        modifier = Modifier.weight(1f),
                    )
                    Switch(
                        checked = useLlm && llmAvailable,
                        enabled = llmAvailable,
                        onCheckedChange = { useLlm = it },
                    )
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                ) {
                    MaaOutlinedButton(
                        onClick = {
                            val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                            val clip = cm?.primaryClip?.takeIf { it.itemCount > 0 }
                                ?.getItemAt(0)?.coerceToText(context)?.toString()
                            if (!clip.isNullOrBlank()) {
                                rawText = clip
                            }
                        },
                    ) {
                        Text(stringResource(R.string.ai_redeem_paste_action))
                    }
                    MaaOutlinedButton(
                        enabled = rawText.isNotEmpty() || candidates.isNotEmpty(),
                        onClick = {
                            rawText = ""
                            candidates = emptyList()
                            lastUsedLlm = null
                            lastLlmError = null
                        },
                    ) {
                        Text(stringResource(R.string.ai_redeem_clear_action))
                    }
                    MaaButton(
                        enabled = !extracting && rawText.isNotBlank(),
                        onClick = {
                            extracting = true
                            lastLlmError = null
                            scope.launch {
                                val res = extractor.extract(
                                    rawText = rawText,
                                    useLlm = useLlm && llmAvailable,
                                )
                                candidates = res.candidates
                                lastUsedLlm = res.usedLlm
                                lastLlmError = res.llmError
                                extracting = false
                                if (res.candidates.isEmpty()) {
                                    snackbarHostState.showSnackbar(emptyResultMsg)
                                }
                            }
                        },
                        modifier = Modifier.weight(1f),
                    ) {
                        if (extracting) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                                strokeWidth = MaaDesignTokens.Border.spinner,
                                color = MaterialTheme.colorScheme.onPrimary,
                            )
                            Spacer(modifier = Modifier.width(MaaDesignTokens.Spacing.xs))
                        }
                        Text(stringResource(R.string.ai_redeem_extract_action))
                    }
                }
            }
        }

        lastLlmError?.let { err ->
            StatusBanner(
                text = stringResource(R.string.ai_redeem_llm_fallback_note, clientErrorLabel(err)),
                isError = false,
            )
        }

        if (candidates.isNotEmpty()) {
            Surface(
                modifier = Modifier.fillMaxWidth(),
                shape = RoundedCornerShape(MaaTheme.style.radii.card),
                color = MaterialTheme.colorScheme.surface,
                border = BorderStroke(
                    MaaDesignTokens.Separator.thickness,
                    MaterialTheme.colorScheme.outline,
                ),
            ) {
                Column(
                    modifier = Modifier.padding(MaaDesignTokens.Spacing.md),
                    verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        Text(
                            text = stringResource(
                                R.string.ai_redeem_candidates_header,
                                candidates.size,
                                stringResource(
                                    if (lastUsedLlm == true) R.string.ai_redeem_mode_llm
                                    else R.string.ai_redeem_mode_offline,
                                ),
                            ),
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.SemiBold,
                            modifier = Modifier.weight(1f),
                        )
                        IconButton(onClick = { revealRawCodes = !revealRawCodes }) {
                            Icon(
                                imageVector = if (revealRawCodes) {
                                    Icons.Outlined.VisibilityOff
                                } else {
                                    Icons.Outlined.Visibility
                                },
                                contentDescription = stringResource(R.string.ai_redeem_toggle_mask),
                            )
                        }
                    }

                    candidates.forEachIndexed { idx, item ->
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                        ) {
                            Checkbox(
                                checked = item.selected && !item.alreadyExists,
                                enabled = !item.alreadyExists,
                                onCheckedChange = { checked ->
                                    candidates = candidates.mapIndexed { i, c ->
                                        if (i == idx) c.copy(selected = checked) else c
                                    }
                                },
                            )
                            Text(
                                text = if (revealRawCodes) item.code else item.masked,
                                style = MaterialTheme.typography.bodyMedium,
                                fontFamily = FontFamily.Monospace,
                                modifier = Modifier.weight(1f),
                            )
                            if (item.alreadyExists) {
                                Surface(
                                    shape = RoundedCornerShape(6.dp),
                                    color = MaterialTheme.colorScheme.surfaceContainerHighest,
                                ) {
                                    Text(
                                        text = stringResource(R.string.ai_redeem_badge_exists),
                                        style = MaterialTheme.typography.labelSmall,
                                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
                                    )
                                }
                            }
                        }
                    }

                    val importedMsgTemplate = stringResource(R.string.ai_redeem_imported_msg, selectedCount)
                    MaaButton(
                        enabled = selectedCount > 0,
                        onClick = {
                            val snapshot = candidates
                            scope.launch {
                                val result = withContext(MaaDispatchers.IO) {
                                    extractor.confirmAndImport(snapshot)
                                }
                                if (result.requestedCount > 0) {
                                    val importedSet = snapshot
                                        .filter { it.selected && !it.alreadyExists }
                                        .map { it.code }
                                        .toSet()
                                    candidates = candidates.map { c ->
                                        if (c.code in importedSet) c.copy(alreadyExists = true, selected = false)
                                        else c
                                    }
                                    snackbarHostState.showSnackbar(importedMsgTemplate)
                                }
                            }
                        },
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(top = MaaDesignTokens.Spacing.xs),
                    ) {
                        Text(stringResource(R.string.ai_redeem_import_action, selectedCount))
                    }
                }
            }
        }
    }
}

@Composable
internal fun NoticeActionBanner(
    text: String,
    actionLabel: String,
    onAction: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(10.dp),
        color = MaterialTheme.colorScheme.surfaceContainerHigh,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outline),
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Text(
                text = text,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurface,
                modifier = Modifier.weight(1f),
            )
            TextButton(onClick = onAction) {
                Text(actionLabel)
            }
        }
    }
}

@Composable
internal fun StatusBanner(
    text: String,
    isError: Boolean,
) {
    val bg = if (isError) {
        MaterialTheme.colorScheme.errorContainer
    } else {
        MaterialTheme.colorScheme.surfaceContainerHigh
    }
    val fg = if (isError) {
        MaterialTheme.colorScheme.onErrorContainer
    } else {
        MaterialTheme.colorScheme.onSurface
    }
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(10.dp),
        color = bg,
    ) {
        Text(
            text = text,
            style = MaterialTheme.typography.bodySmall,
            color = fg,
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 10.dp),
        )
    }
}

@Composable
internal fun clientErrorLabel(error: AiClientError): String = when (error) {
    is AiClientError.InvalidConfig -> error.message
    is AiClientError.QuotaExceeded -> stringResource(R.string.ai_error_quota_exceeded, error.used, error.limit)
    is AiClientError.RedirectBlocked -> stringResource(R.string.ai_error_redirect_blocked, error.statusCode)
    is AiClientError.HttpError -> stringResource(R.string.ai_error_http, error.statusCode, error.message)
    is AiClientError.NetworkError -> stringResource(R.string.ai_error_network, error.message)
    is AiClientError.ParseError -> stringResource(R.string.ai_error_parse, error.message)
}
