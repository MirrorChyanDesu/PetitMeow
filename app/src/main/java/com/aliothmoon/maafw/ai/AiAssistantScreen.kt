package com.aliothmoon.maafw.ai

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.outlined.Send
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.theme.MaaTheme
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import kotlinx.coroutines.launch
import org.koin.compose.koinInject

private enum class AiWorkbenchTab(val index: Int) {
    CHAT(0),
    LOG_DIAGNOSIS(1),
    REDEEM_CODES(2),
}

/**
 * 独立 BYOK AI 助手 3-Tab 工作台：
 * 1. 对话助手（含 `PendingToolApproval` 敏感工具批准/拒绝卡片）；
 * 2. 脱敏日志一键诊断（见 [LogDiagnosisTabContent]）；
 * 3. 公告/文本提取兑换码（见 [RedeemExtractorTabContent]）。
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AiAssistantScreen(
    onBack: () -> Unit,
    onOpenSettings: () -> Unit,
    settingsStore: AiSettingsStore = koinInject(),
    chatOrchestrator: AiChatOrchestrator = koinInject(),
    logDiagnostics: AiLogDiagnostics = koinInject(),
    redeemExtractor: AiRedeemCodeExtractor = koinInject(),
) {
    val settings by settingsStore.settings.collectAsStateWithLifecycle()
    val chatState by chatOrchestrator.state.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val snackbarHostState = remember { SnackbarHostState() }
    var selectedTabIndex by rememberSaveable { mutableIntStateOf(AiWorkbenchTab.CHAT.index) }
    val activeTab = AiWorkbenchTab.entries.getOrElse(selectedTabIndex) { AiWorkbenchTab.CHAT }

    Scaffold(
        modifier = Modifier.fillMaxSize(),
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { SnackbarHost(snackbarHostState) },
        topBar = {
            TopAppBar(
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
                title = { Text(stringResource(R.string.ai_workbench_title)) },
                navigationIcon = {
                    IconButton(onClick = onBack) {
                        Icon(
                            imageVector = Icons.AutoMirrored.Filled.ArrowBack,
                            contentDescription = stringResource(R.string.common_back),
                        )
                    }
                },
                actions = {
                    if (activeTab == AiWorkbenchTab.CHAT && chatState.messages.isNotEmpty()) {
                        IconButton(
                            enabled = !chatState.isBusy,
                            onClick = { scope.launch { chatOrchestrator.clearConversation() } },
                        ) {
                            Icon(
                                imageVector = MaaIcons.Delete,
                                contentDescription = stringResource(R.string.ai_chat_clear_action),
                            )
                        }
                    }
                    IconButton(onClick = onOpenSettings) {
                        Icon(
                            imageVector = MaaIcons.Settings,
                            contentDescription = stringResource(R.string.ai_settings_title),
                        )
                    }
                },
            )
        },
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
        ) {
            WorkbenchTabBar(
                selected = activeTab,
                onSelect = { selectedTabIndex = it.index },
                modifier = Modifier.padding(
                    horizontal = MaaDesignTokens.Spacing.lg,
                    vertical = MaaDesignTokens.Spacing.xs,
                ),
            )

            if (!settings.isMasterActive) {
                NoticeActionBanner(
                    text = stringResource(
                        if (!settings.consentAccepted) R.string.ai_banner_consent_needed
                        else R.string.ai_banner_master_off,
                    ),
                    actionLabel = stringResource(R.string.ai_banner_open_settings),
                    onAction = onOpenSettings,
                    modifier = Modifier.padding(
                        horizontal = MaaDesignTokens.Spacing.lg,
                        vertical = MaaDesignTokens.Spacing.xs,
                    ),
                )
            }

            when (activeTab) {
                AiWorkbenchTab.CHAT -> ChatTabContent(
                    settings = settings,
                    state = chatState,
                    onOpenSettings = onOpenSettings,
                    onSend = { text -> scope.launch { chatOrchestrator.sendUserMessage(text) } },
                    onApprove = { id -> scope.launch { chatOrchestrator.approvePending(id) } },
                    onReject = { id -> scope.launch { chatOrchestrator.rejectPending(id) } },
                    modifier = Modifier.weight(1f),
                )
                AiWorkbenchTab.LOG_DIAGNOSIS -> LogDiagnosisTabContent(
                    settings = settings,
                    logDiagnostics = logDiagnostics,
                    onOpenSettings = onOpenSettings,
                    modifier = Modifier.weight(1f),
                )
                AiWorkbenchTab.REDEEM_CODES -> RedeemExtractorTabContent(
                    settings = settings,
                    extractor = redeemExtractor,
                    snackbarHostState = snackbarHostState,
                    modifier = Modifier.weight(1f),
                )
            }
        }
    }
}

@Composable
private fun WorkbenchTabBar(
    selected: AiWorkbenchTab,
    onSelect: (AiWorkbenchTab) -> Unit,
    modifier: Modifier = Modifier,
) {
    val shape = RoundedCornerShape(MaaTheme.style.radii.button)
    val tabs = listOf(
        AiWorkbenchTab.CHAT to stringResource(R.string.ai_tab_chat),
        AiWorkbenchTab.LOG_DIAGNOSIS to stringResource(R.string.ai_tab_log_diag),
        AiWorkbenchTab.REDEEM_CODES to stringResource(R.string.ai_tab_redeem),
    )
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceContainerHigh,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outline),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .selectableGroup()
                .padding(3.dp),
            horizontalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            tabs.forEach { (tab, label) ->
                val isSelected = tab == selected
                Surface(
                    modifier = Modifier
                        .weight(1f)
                        .selectable(
                            selected = isSelected,
                            role = Role.Tab,
                            onClick = { onSelect(tab) },
                        ),
                    shape = shape,
                    color = if (isSelected) {
                        MaterialTheme.colorScheme.primaryContainer
                    } else {
                        MaterialTheme.colorScheme.surfaceContainerHigh
                    },
                ) {
                    Box(
                        modifier = Modifier.padding(vertical = 8.dp, horizontal = 6.dp),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            text = label,
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = if (isSelected) FontWeight.SemiBold else FontWeight.Medium,
                            color = if (isSelected) {
                                MaterialTheme.colorScheme.onPrimaryContainer
                            } else {
                                MaterialTheme.colorScheme.onSurfaceVariant
                            },
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun ChatTabContent(
    settings: AiSettings,
    state: AiChatState,
    onOpenSettings: () -> Unit,
    onSend: (String) -> Unit,
    onApprove: (String) -> Unit,
    onReject: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val listState = rememberLazyListState()
    var draft by rememberSaveable { mutableStateOf("") }

    val totalItems = state.messages.size + state.pendingApprovals.size
    LaunchedEffect(totalItems) {
        if (totalItems > 0) {
            listState.animateScrollToItem(totalItems - 1)
        }
    }

    Column(
        modifier = modifier
            .fillMaxSize()
            .imePadding(),
    ) {
        if (settings.isMasterActive && !settings.chatAssistantEnabled) {
            NoticeActionBanner(
                text = stringResource(R.string.ai_chat_disabled_banner),
                actionLabel = stringResource(R.string.ai_banner_open_settings),
                onAction = onOpenSettings,
                modifier = Modifier.padding(
                    horizontal = MaaDesignTokens.Spacing.lg,
                    vertical = MaaDesignTokens.Spacing.xs,
                ),
            )
        }

        state.lastError?.let { err ->
            Surface(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = MaaDesignTokens.Spacing.lg, vertical = MaaDesignTokens.Spacing.xs),
                shape = RoundedCornerShape(10.dp),
                color = MaterialTheme.colorScheme.errorContainer,
            ) {
                Text(
                    text = chatErrorLabel(err),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onErrorContainer,
                    modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
                )
            }
        }

        LazyColumn(
            state = listState,
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth(),
            contentPadding = PaddingValues(MaaDesignTokens.Spacing.lg),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            if (state.messages.isEmpty() && state.pendingApprovals.isEmpty()) {
                item(key = "empty_hint") {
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
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                        ) {
                            Text(
                                text = stringResource(R.string.ai_chat_empty_title),
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                            )
                            Text(
                                text = stringResource(R.string.ai_chat_empty_desc),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                }
            }

            items(state.messages, key = { it.id }) { msg ->
                when (msg) {
                    is ChatDisplayMessage.User -> UserBubble(msg.text)
                    is ChatDisplayMessage.Assistant -> AssistantBubble(msg.text)
                    is ChatDisplayMessage.ToolEvent -> ToolEventCard(msg)
                }
            }

            items(state.pendingApprovals, key = { "pending_${it.id}" }) { card ->
                PendingApprovalCard(
                    approval = card,
                    busy = state.isBusy,
                    onApprove = { onApprove(card.id) },
                    onReject = { onReject(card.id) },
                )
            }

            if (state.isBusy) {
                item(key = "busy_indicator") {
                    Row(
                        modifier = Modifier.padding(vertical = MaaDesignTokens.Spacing.xs),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    ) {
                        CircularProgressIndicator(
                            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            strokeWidth = MaaDesignTokens.Border.spinner,
                        )
                        Text(
                            text = stringResource(R.string.ai_chat_thinking),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
        }

        HorizontalDivider(
            thickness = MaaDesignTokens.Separator.thickness,
            color = MaterialTheme.colorScheme.outlineVariant,
        )
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = MaaDesignTokens.Spacing.md, vertical = MaaDesignTokens.Spacing.sm),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            val canSend = settings.isChatReady &&
                settings.textModel.isNotBlank() &&
                !state.isBusy &&
                state.pendingApprovals.isEmpty() &&
                draft.isNotBlank()
            OutlinedTextField(
                value = draft,
                onValueChange = { draft = it },
                modifier = Modifier.weight(1f),
                maxLines = 4,
                placeholder = { Text(stringResource(R.string.ai_chat_input_placeholder)) },
            )
            IconButton(
                enabled = canSend,
                onClick = {
                    val toSend = draft.trim()
                    if (toSend.isNotEmpty()) {
                        draft = ""
                        onSend(toSend)
                    }
                },
            ) {
                Icon(
                    imageVector = Icons.AutoMirrored.Outlined.Send,
                    contentDescription = stringResource(R.string.ai_chat_send_action),
                    tint = if (canSend) {
                        MaterialTheme.colorScheme.primary
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.4f)
                    },
                )
            }
        }
    }
}

@Composable
private fun UserBubble(text: String) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.End,
    ) {
        Surface(
            modifier = Modifier.widthIn(max = 320.dp),
            shape = RoundedCornerShape(14.dp),
            color = MaterialTheme.colorScheme.primaryContainer,
        ) {
            Text(
                text = text,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onPrimaryContainer,
                modifier = Modifier.padding(horizontal = 12.dp, vertical = 9.dp),
            )
        }
    }
}

@Composable
private fun AssistantBubble(text: String) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.Start,
    ) {
        Surface(
            modifier = Modifier.widthIn(max = 340.dp),
            shape = RoundedCornerShape(14.dp),
            color = MaterialTheme.colorScheme.surface,
            border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outline),
        ) {
            Text(
                text = text,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurface,
                modifier = Modifier.padding(horizontal = 12.dp, vertical = 9.dp),
            )
        }
    }
}

@Composable
private fun ToolEventCard(event: ChatDisplayMessage.ToolEvent) {
    val statusText = when (event.status) {
        ToolExecutionStatus.AUTO_SUCCEEDED -> stringResource(R.string.ai_tool_status_auto_ok)
        ToolExecutionStatus.AUTO_FAILED -> stringResource(R.string.ai_tool_status_auto_fail)
        ToolExecutionStatus.APPROVED_SUCCEEDED -> stringResource(R.string.ai_tool_status_approved_ok)
        ToolExecutionStatus.APPROVED_FAILED -> stringResource(R.string.ai_tool_status_approved_fail)
        ToolExecutionStatus.REJECTED -> stringResource(R.string.ai_tool_status_rejected)
    }
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(10.dp),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outlineVariant),
    ) {
        Column(
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = event.toolName,
                    style = MaterialTheme.typography.labelMedium,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.SemiBold,
                    color = MaterialTheme.colorScheme.onSurface,
                )
                Text(
                    text = statusText,
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            if (event.summary.isNotBlank()) {
                Text(
                    text = event.summary,
                    style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 4,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}

@Composable
private fun PendingApprovalCard(
    approval: PendingToolApproval,
    busy: Boolean,
    onApprove: () -> Unit,
    onReject: () -> Unit,
) {
    val colorScheme = MaterialTheme.colorScheme
    val tierLabel = when (approval.tier) {
        PermissionTier.READ_ONLY -> stringResource(R.string.ai_tier_read_only)
        PermissionTier.CONFIG_WRITE -> stringResource(R.string.ai_tier_config_write)
        PermissionTier.VIRTUAL_DISPLAY_CONTROL -> stringResource(R.string.ai_tier_virtual_display)
    }
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(MaaTheme.style.radii.card),
        color = colorScheme.surfaceContainerHigh,
        border = BorderStroke(1.dp, colorScheme.error.copy(alpha = 0.5f)),
    ) {
        Column(
            modifier = Modifier.padding(MaaDesignTokens.Spacing.md),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
            ) {
                Icon(
                    imageVector = MaaIcons.WarningAmber,
                    contentDescription = null,
                    tint = colorScheme.error,
                    modifier = Modifier.size(MaaDesignTokens.IconSize.md),
                )
                Text(
                    text = stringResource(R.string.ai_approval_title),
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold,
                    color = colorScheme.onSurface,
                    modifier = Modifier.weight(1f),
                )
                Surface(
                    shape = RoundedCornerShape(6.dp),
                    color = colorScheme.errorContainer,
                ) {
                    Text(
                        text = tierLabel,
                        style = MaterialTheme.typography.labelSmall,
                        color = colorScheme.onErrorContainer,
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
                    )
                }
            }
            Text(
                text = approval.toolName,
                style = MaterialTheme.typography.bodyMedium,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.SemiBold,
                color = colorScheme.onSurface,
            )
            if (approval.description.isNotBlank()) {
                Text(
                    text = approval.description,
                    style = MaterialTheme.typography.bodySmall,
                    color = colorScheme.onSurfaceVariant,
                )
            }
            Surface(
                modifier = Modifier.fillMaxWidth(),
                shape = RoundedCornerShape(8.dp),
                color = colorScheme.surfaceContainerLowest,
            ) {
                Text(
                    text = approval.redactedArgsSummary,
                    style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace,
                    color = colorScheme.onSurface.copy(alpha = 0.88f),
                    modifier = Modifier.padding(horizontal = 10.dp, vertical = 8.dp),
                )
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            ) {
                MaaOutlinedButton(
                    enabled = !busy,
                    onClick = onReject,
                    modifier = Modifier.weight(1f),
                    colors = ButtonDefaults.outlinedButtonColors(contentColor = colorScheme.error),
                    border = BorderStroke(
                        MaaDesignTokens.Border.selected,
                        colorScheme.error.copy(alpha = 0.45f),
                    ),
                ) {
                    Text(stringResource(R.string.ai_approval_reject))
                }
                MaaButton(
                    enabled = !busy,
                    onClick = onApprove,
                    modifier = Modifier.weight(1f),
                ) {
                    Text(stringResource(R.string.ai_approval_approve))
                }
            }
        }
    }
}

@Composable
private fun chatErrorLabel(error: AiChatError): String = when (error.code) {
    AiChatErrorCode.CONSENT_REQUIRED -> stringResource(R.string.ai_banner_consent_needed)
    AiChatErrorCode.MASTER_DISABLED -> stringResource(R.string.ai_banner_master_off)
    AiChatErrorCode.SUBSWITCH_OFF -> stringResource(R.string.ai_chat_disabled_banner)
    AiChatErrorCode.MISSING_TEXT_MODEL -> stringResource(R.string.ai_error_missing_text_model)
    AiChatErrorCode.PENDING_APPROVALS_FIRST -> stringResource(R.string.ai_chat_error_pending_first)
    AiChatErrorCode.UNKNOWN_APPROVAL_ID -> stringResource(R.string.ai_chat_error_unknown_approval)
    AiChatErrorCode.CLIENT_ERROR -> error.clientError?.let { clientErrorLabel(it) }
        ?: (error.detail ?: stringResource(R.string.ai_error_unknown))
}
