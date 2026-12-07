package com.aliothmoon.maafw.mcp

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.outlined.ScreenShare
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.Edit
import androidx.compose.material.icons.outlined.Key
import androidx.compose.material.icons.outlined.Lan
import androidx.compose.material.icons.outlined.Lock
import androidx.compose.material.icons.outlined.PowerSettingsNew
import androidx.compose.material.icons.outlined.Refresh
import androidx.compose.material.icons.outlined.Security
import androidx.compose.material.icons.outlined.StopCircle
import androidx.compose.material.icons.outlined.Terminal
import androidx.compose.material.icons.outlined.Tune
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSemanticOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSettingRow
import com.aliothmoon.maafw.ui.components.MaaSettingSwitchRow
import com.aliothmoon.maafw.ui.components.MaaSettingsSection
import kotlinx.coroutines.launch
import org.koin.compose.koinInject

/**
 * 外部 MCP 服务独立设置子页（与内置 BYOK AI 助手完全解耦）。
 *
 * 所有可见文案严格通过 `stringResource(R.string.mcp_*)` 加载，源码注释外不含任何中文/全角字符。
 * 令牌显隐状态刻意使用 `remember` 而非 `rememberSaveable`，避免退出/重建时将明文态写入状态包。
 */
@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun McpSettingsScreen(
    onBack: () -> Unit,
    modifier: Modifier = Modifier,
    settingsStore: McpSettingsStore = koinInject(),
    serverManager: McpServerManager = koinInject(),
) {
    val settings by settingsStore.settings.collectAsStateWithLifecycle()
    val runtime by serverManager.runtimeState.collectAsStateWithLifecycle()
    val snackbarHostState = remember { SnackbarHostState() }
    val scope = rememberCoroutineScope()
    val context = LocalContext.current

    var tokenVisible by remember { mutableStateOf(false) }
    var showLanRiskDialog by remember { mutableStateOf(false) }
    var showRotateTokenDialog by remember { mutableStateOf(false) }
    var showPortDialog by remember { mutableStateOf(false) }

    LaunchedEffect(serverManager) {
        serverManager.refreshLanAddresses()
    }

    fun showToastMessage(message: String) {
        scope.launch {
            snackbarHostState.currentSnackbarData?.dismiss()
            snackbarHostState.showSnackbar(message)
        }
    }

    Scaffold(
        modifier = modifier.fillMaxSize(),
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { SnackbarHost(snackbarHostState) },
        topBar = {
            TopAppBar(
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
                title = { Text(stringResource(R.string.mcp_settings_title)) },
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
        LazyColumn(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
            contentPadding = PaddingValues(MaaDesignTokens.Spacing.lg),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.md),
        ) {
            item(key = "overview") {
                McpStatusAndPowerSection(
                    settings = settings,
                    runtime = runtime,
                    onToggleEnabled = { enabled ->
                        serverManager.setEnabled(enabled)
                    },
                    onEmergencyStop = {
                        serverManager.emergencyStop()
                        showToastMessage(context.getString(R.string.mcp_emergency_stop_done))
                    },
                    onRefreshLan = {
                        serverManager.refreshLanAddresses()
                    },
                )
            }

            item(key = "network") {
                McpNetworkSection(
                    settings = settings,
                    runtime = runtime,
                    onEditPort = { showPortDialog = true },
                    onRequestLanToggle = { target ->
                        if (target) {
                            showLanRiskDialog = true
                        } else {
                            serverManager.setLanOptIn(false)
                            showToastMessage(context.getString(R.string.mcp_lan_disabled_toast))
                        }
                    },
                )
            }

            item(key = "permissions") {
                McpPermissionsSection(
                    settings = settings,
                    onToggleWrite = serverManager::setAllowConfigWrite,
                    onToggleVirtualDisplay = serverManager::setAllowVirtualDisplayControl,
                )
            }

            item(key = "token") {
                McpTokenSection(
                    token = settings.bearerToken,
                    tokenVisible = tokenVisible,
                    onToggleVisible = { tokenVisible = !tokenVisible },
                    onCopyToken = {
                        copyMcpClipboardText(
                            context = context,
                            label = context.getString(R.string.mcp_token_clip_label),
                            text = settings.bearerToken,
                            sensitive = true,
                        )
                        showToastMessage(context.getString(R.string.mcp_token_copied))
                    },
                    onRequestRotate = { showRotateTokenDialog = true },
                )
            }

            item(key = "templates") {
                McpClientTemplatesSection(
                    port = runtime.port,
                    primaryLanIp = runtime.lanAddresses.firstOrNull(),
                    lanOptIn = settings.lanOptIn,
                    onCopyText = { labelRes, content, toastRes ->
                        copyMcpClipboardText(
                            context = context,
                            label = context.getString(labelRes),
                            text = content,
                            sensitive = false,
                        )
                        showToastMessage(context.getString(toastRes))
                    },
                )
            }

            item(key = "decoupling_note") {
                Surface(
                    shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
                    color = MaterialTheme.colorScheme.surfaceContainerLow,
                    border = BorderStroke(
                        MaaDesignTokens.Separator.thickness,
                        MaterialTheme.colorScheme.outlineVariant,
                    ),
                ) {
                    Text(
                        text = stringResource(R.string.mcp_decoupling_footer),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(MaaDesignTokens.Spacing.md),
                    )
                }
            }
        }
    }

    if (showLanRiskDialog) {
        McpLanWarningDialog(
            port = settings.port,
            onConfirm = {
                showLanRiskDialog = false
                serverManager.setLanOptIn(true)
                showToastMessage(context.getString(R.string.mcp_lan_enabled_toast))
            },
            onDismiss = { showLanRiskDialog = false },
        )
    }

    if (showRotateTokenDialog) {
        AlertDialog(
            onDismissRequest = { showRotateTokenDialog = false },
            title = { Text(stringResource(R.string.mcp_token_rotate_dialog_title)) },
            text = { Text(stringResource(R.string.mcp_token_rotate_dialog_body)) },
            confirmButton = {
                TextButton(
                    onClick = {
                        showRotateTokenDialog = false
                        tokenVisible = false
                        serverManager.rotateToken()
                        showToastMessage(context.getString(R.string.mcp_token_rotated))
                    },
                ) {
                    Text(stringResource(R.string.mcp_token_rotate_confirm))
                }
            },
            dismissButton = {
                TextButton(onClick = { showRotateTokenDialog = false }) {
                    Text(stringResource(R.string.mcp_action_cancel))
                }
            },
        )
    }

    if (showPortDialog) {
        McpPortEditDialog(
            initialPort = settings.port,
            onConfirm = { newPort ->
                showPortDialog = false
                serverManager.setPort(newPort)
                showToastMessage(context.getString(R.string.mcp_port_updated, newPort))
            },
            onDismiss = { showPortDialog = false },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun McpStatusAndPowerSection(
    settings: McpSettings,
    runtime: McpRuntimeState,
    onToggleEnabled: (Boolean) -> Unit,
    onEmergencyStop: () -> Unit,
    onRefreshLan: () -> Unit,
) {
    val colorScheme = MaterialTheme.colorScheme
    val statusColor = when {
        runtime.lastError != null -> colorScheme.error
        runtime.running && runtime.fgsDegraded -> colorScheme.tertiary
        runtime.running -> colorScheme.primary
        else -> colorScheme.onSurfaceVariant
    }
    val statusLabel = when {
        runtime.lastError != null -> stringResource(R.string.mcp_status_error)
        runtime.running && runtime.fgsDegraded -> stringResource(R.string.mcp_status_running_foreground_only)
        runtime.running -> stringResource(R.string.mcp_status_running)
        else -> stringResource(R.string.mcp_status_stopped)
    }

    MaaSettingsSection(
        title = stringResource(R.string.mcp_section_service),
        info = stringResource(R.string.mcp_section_service_info),
    ) {
        MaaSettingSwitchRow(
            title = stringResource(R.string.mcp_enable_title),
            description = stringResource(R.string.mcp_enable_desc),
            icon = Icons.Outlined.PowerSettingsNew,
            checked = settings.enabled,
            onCheckedChange = onToggleEnabled,
            footer = {
                Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                    FlowRow(
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    ) {
                        McpStatusBadge(label = statusLabel, accent = statusColor)
                        McpStatusBadge(
                            label = "${runtime.bindHost}:${runtime.port}",
                            accent = colorScheme.secondary,
                            mono = true,
                        )
                        McpStatusBadge(
                            label = stringResource(R.string.mcp_requests_badge, runtime.requestCount),
                            accent = colorScheme.onSurfaceVariant,
                        )
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                    ) {
                        FlowRow(
                            modifier = Modifier.weight(1f),
                            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                        ) {
                            if (runtime.lanAddresses.isEmpty()) {
                                McpStatusBadge(
                                    label = stringResource(R.string.mcp_lan_ip_unavailable),
                                    accent = colorScheme.onSurfaceVariant,
                                )
                            } else {
                                runtime.lanAddresses.forEach { ip ->
                                    McpStatusBadge(
                                        label = stringResource(R.string.mcp_lan_ip_badge, ip),
                                        accent = if (settings.lanOptIn) colorScheme.primary else colorScheme.onSurfaceVariant,
                                        mono = true,
                                    )
                                }
                            }
                        }
                        IconButton(
                            onClick = onRefreshLan,
                            modifier = Modifier.size(32.dp),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.Refresh,
                                contentDescription = stringResource(R.string.mcp_refresh_lan_ips),
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                        }
                    }

                    if (runtime.running && runtime.fgsDegraded) {
                        McpNoticeBanner(
                            text = stringResource(R.string.mcp_fgs_degraded_notice),
                            containerColor = colorScheme.tertiaryContainer,
                            contentColor = colorScheme.onTertiaryContainer,
                        )
                    }

                    runtime.lastError?.let { err ->
                        McpNoticeBanner(
                            text = stringResource(R.string.mcp_last_error_prefix, err),
                            containerColor = colorScheme.errorContainer,
                            contentColor = colorScheme.onErrorContainer,
                        )
                    }

                    MaaSemanticOutlinedButton(
                        onClick = onEmergencyStop,
                        semantic = colorScheme.error,
                        enabled = settings.enabled || runtime.running,
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.StopCircle,
                            contentDescription = null,
                            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                        )
                        Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                        Text(stringResource(R.string.mcp_emergency_stop_button))
                    }
                }
            },
        )
    }
}

@Composable
private fun McpNetworkSection(
    settings: McpSettings,
    runtime: McpRuntimeState,
    onEditPort: () -> Unit,
    onRequestLanToggle: (Boolean) -> Unit,
) {
    MaaSettingsSection(
        title = stringResource(R.string.mcp_section_network),
    ) {
        MaaSettingRow(
            title = stringResource(R.string.mcp_port_title),
            description = stringResource(
                R.string.mcp_port_desc,
                McpNetworkUtil.MIN_PORT,
                McpNetworkUtil.MAX_PORT,
            ),
            value = settings.port.toString(),
            icon = Icons.Outlined.Tune,
            onClick = onEditPort,
            trailing = {
                Icon(
                    imageVector = Icons.Outlined.Edit,
                    contentDescription = stringResource(R.string.mcp_port_edit_cd),
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                )
            },
        )
        MaaSettingSwitchRow(
            title = stringResource(R.string.mcp_lan_opt_in_title),
            description = if (settings.lanOptIn) {
                stringResource(R.string.mcp_lan_opt_in_desc_on, runtime.bindHost)
            } else {
                stringResource(R.string.mcp_lan_opt_in_desc_off)
            },
            info = stringResource(R.string.mcp_lan_opt_in_info),
            icon = Icons.Outlined.Lan,
            checked = settings.lanOptIn,
            onCheckedChange = onRequestLanToggle,
        )
    }
}

@Composable
private fun McpPermissionsSection(
    settings: McpSettings,
    onToggleWrite: (Boolean) -> Unit,
    onToggleVirtualDisplay: (Boolean) -> Unit,
) {
    MaaSettingsSection(
        title = stringResource(R.string.mcp_section_permissions),
        info = stringResource(R.string.mcp_section_permissions_info),
    ) {
        MaaSettingSwitchRow(
            title = stringResource(R.string.mcp_tier_read_title),
            description = stringResource(R.string.mcp_tier_read_desc),
            icon = Icons.Outlined.Lock,
            checked = true,
            enabled = false,
            onCheckedChange = {},
        )
        MaaSettingSwitchRow(
            title = stringResource(R.string.mcp_tier_write_title),
            description = stringResource(R.string.mcp_tier_write_desc),
            icon = Icons.Outlined.Security,
            checked = settings.allowConfigWrite,
            onCheckedChange = onToggleWrite,
        )
        MaaSettingSwitchRow(
            title = stringResource(R.string.mcp_tier_control_title),
            description = stringResource(R.string.mcp_tier_control_desc),
            icon = Icons.AutoMirrored.Outlined.ScreenShare,
            checked = settings.allowVirtualDisplayControl,
            onCheckedChange = onToggleVirtualDisplay,
        )
    }
}

@Composable
private fun McpTokenSection(
    token: String,
    tokenVisible: Boolean,
    onToggleVisible: () -> Unit,
    onCopyToken: () -> Unit,
    onRequestRotate: () -> Unit,
) {
    val displayed = if (tokenVisible) token else McpTokenCodec.maskToken(token)
    MaaSettingsSection(
        title = stringResource(R.string.mcp_section_token),
        info = stringResource(R.string.mcp_section_token_info),
    ) {
        MaaSettingRow(
            title = stringResource(R.string.mcp_token_title),
            description = stringResource(R.string.mcp_token_desc),
            icon = Icons.Outlined.Key,
            footerInset = false,
            footer = {
                Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                    Surface(
                        shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
                        color = MaterialTheme.colorScheme.surfaceContainerHighest,
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(
                                    horizontal = MaaDesignTokens.Spacing.md,
                                    vertical = MaaDesignTokens.Spacing.sm,
                                ),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            SelectionContainer(modifier = Modifier.weight(1f)) {
                                Text(
                                    text = displayed,
                                    style = MaterialTheme.typography.bodySmall.copy(
                                        fontFamily = FontFamily.Monospace,
                                    ),
                                    color = MaterialTheme.colorScheme.onSurface,
                                    maxLines = if (tokenVisible) 3 else 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                            IconButton(onClick = onToggleVisible) {
                                Icon(
                                    imageVector = if (tokenVisible) {
                                        Icons.Outlined.VisibilityOff
                                    } else {
                                        Icons.Outlined.Visibility
                                    },
                                    contentDescription = stringResource(
                                        if (tokenVisible) R.string.mcp_token_hide else R.string.mcp_token_reveal,
                                    ),
                                    modifier = Modifier.size(MaaDesignTokens.IconSize.md),
                                )
                            }
                        }
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    ) {
                        MaaOutlinedButton(
                            onClick = onCopyToken,
                            modifier = Modifier.weight(1f),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.ContentCopy,
                                contentDescription = null,
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                            Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                            Text(stringResource(R.string.mcp_token_copy), maxLines = 1)
                        }
                        MaaOutlinedButton(
                            onClick = onRequestRotate,
                            modifier = Modifier.weight(1f),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.Refresh,
                                contentDescription = null,
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                            Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                            Text(stringResource(R.string.mcp_token_rotate), maxLines = 1)
                        }
                    }
                }
            },
        )
    }
}

@Composable
private fun McpClientTemplatesSection(
    port: Int,
    primaryLanIp: String?,
    lanOptIn: Boolean,
    onCopyText: (labelRes: Int, content: String, toastRes: Int) -> Unit,
) {
    val adbCommand = remember(port) { McpConfigTemplates.buildAdbForwardCommand(port) }
    val adbJson = remember(port) { McpConfigTemplates.buildAdbProxyJson(port) }
    val lanJson = remember(primaryLanIp, port) { McpConfigTemplates.buildLanProxyJson(primaryLanIp, port) }

    MaaSettingsSection(
        title = stringResource(R.string.mcp_section_templates),
        info = stringResource(R.string.mcp_section_templates_info),
    ) {
        MaaSettingRow(
            title = stringResource(R.string.mcp_template_adb_title),
            description = stringResource(R.string.mcp_template_adb_desc),
            icon = Icons.Outlined.Terminal,
            footerInset = false,
            footer = {
                Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                    McpCodeSnippetBox(text = adbCommand)
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                    ) {
                        MaaOutlinedButton(
                            onClick = {
                                onCopyText(
                                    R.string.mcp_template_adb_cmd_label,
                                    adbCommand,
                                    R.string.mcp_template_adb_cmd_copied,
                                )
                            },
                            modifier = Modifier.weight(1f),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.ContentCopy,
                                contentDescription = null,
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                            Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                            Text(
                                text = stringResource(R.string.mcp_copy_adb_cmd),
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                        MaaOutlinedButton(
                            onClick = {
                                onCopyText(
                                    R.string.mcp_template_adb_json_label,
                                    adbJson,
                                    R.string.mcp_template_adb_json_copied,
                                )
                            },
                            modifier = Modifier.weight(1f),
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.ContentCopy,
                                contentDescription = null,
                                modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                            )
                            Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                            Text(
                                text = stringResource(R.string.mcp_copy_adb_json),
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }
                    McpCodeSnippetBox(text = adbJson)
                }
            },
        )
        MaaSettingRow(
            title = stringResource(R.string.mcp_template_lan_title),
            description = stringResource(
                if (lanOptIn) R.string.mcp_template_lan_desc_ready
                else R.string.mcp_template_lan_desc_disabled,
            ),
            icon = Icons.Outlined.Lan,
            footerInset = false,
            footer = {
                Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                    McpCodeSnippetBox(text = lanJson)
                    MaaOutlinedButton(
                        onClick = {
                            onCopyText(
                                R.string.mcp_template_lan_json_label,
                                lanJson,
                                R.string.mcp_template_lan_json_copied,
                            )
                        },
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.ContentCopy,
                            contentDescription = null,
                            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                        )
                        Spacer(Modifier.width(MaaDesignTokens.Spacing.xs))
                        Text(stringResource(R.string.mcp_copy_lan_json), maxLines = 1)
                    }
                }
            },
        )
    }
}

