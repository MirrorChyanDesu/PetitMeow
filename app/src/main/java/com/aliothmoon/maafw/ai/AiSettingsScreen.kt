package com.aliothmoon.maafw.ai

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
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.outlined.AutoAwesome
import androidx.compose.material.icons.outlined.Key
import androidx.compose.material.icons.outlined.RemoveRedEye
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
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
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.MaaDispatchers
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSettingNavRow
import com.aliothmoon.maafw.ui.components.MaaSettingRow
import com.aliothmoon.maafw.ui.components.MaaSettingSwitchRow
import com.aliothmoon.maafw.ui.components.MaaSettingsSection
import com.aliothmoon.maafw.ui.components.MaaSingleChoiceFlow
import com.aliothmoon.maafw.ui.components.maaVerticalScrollbar
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.koin.compose.koinInject

/**
 * 独立 BYOK AI 助手设置页（与 `mcp/` 零耦合、不修改主配置导出）。
 *
 * 首次开启总开关前强制弹出 [AiConsentDialog]；API Key 写入后立即清空输入框状态，
 * 避免明文长期滞留在 Compose 内存或 `rememberSaveable` Bundle 中。
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AiSettingsScreen(
    onBack: () -> Unit,
    onOpenAssistant: () -> Unit,
    settingsStore: AiSettingsStore = koinInject(),
    quotaTracker: DailyQuotaTracker = koinInject(),
    client: AiChatTransport = koinInject(),
) {
    val settings by settingsStore.settings.collectAsStateWithLifecycle()
    val quota by quotaTracker.usage.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val snackbarHostState = remember { SnackbarHostState() }
    val scrollState = rememberScrollState()

    var baseUrlDraft by rememberSaveable { mutableStateOf(settings.baseUrl) }
    var textModelDraft by rememberSaveable { mutableStateOf(settings.textModel) }
    var visionModelDraft by rememberSaveable { mutableStateOf(settings.visionModel) }
    var timeoutDraft by rememberSaveable { mutableStateOf(settings.timeoutSeconds.toString()) }
    var dailyLimitDraft by rememberSaveable { mutableStateOf(settings.dailyCallLimit.toString()) }
    // API Key 草稿刻意用 remember 而非 rememberSaveable，禁止序列化进 Activity savedInstanceState
    var apiKeyDraft by remember { mutableStateOf("") }
    var apiKeyVisible by remember { mutableStateOf(false) }

    var urlErrorReason by remember { mutableStateOf<BaseUrlInvalidReason?>(null) }
    var showConsentDialog by remember { mutableStateOf(false) }
    var consentDialogMode by remember { mutableStateOf(true) }
    var testingConnection by remember { mutableStateOf(false) }
    var testResult by remember { mutableStateOf<ConnectionTestResult?>(null) }

    val savedMsg = stringResource(R.string.ai_msg_saved)
    val keySavedMsg = stringResource(R.string.ai_msg_api_key_saved)
    val keyClearedMsg = stringResource(R.string.ai_msg_api_key_cleared)
    val keyEncryptFailMsg = stringResource(R.string.ai_msg_api_key_encrypt_failed)
    val consentRevokedMsg = stringResource(R.string.ai_msg_consent_revoked)

    LaunchedEffect(settings.baseUrl) {
        baseUrlDraft = settings.baseUrl
    }
    LaunchedEffect(settings.textModel) {
        textModelDraft = settings.textModel
    }
    LaunchedEffect(settings.visionModel) {
        visionModelDraft = settings.visionModel
    }
    LaunchedEffect(settings.timeoutSeconds) {
        timeoutDraft = settings.timeoutSeconds.toString()
    }
    LaunchedEffect(settings.dailyCallLimit) {
        dailyLimitDraft = settings.dailyCallLimit.toString()
    }

    if (showConsentDialog) {
        AiConsentDialog(
            consentMode = consentDialogMode,
            aiEnabled = settings.isMasterActive,
            onAgree = {
                showConsentDialog = false
                settingsStore.acceptConsentAndEnable()
            },
            onDismiss = { showConsentDialog = false },
        )
    }

    Scaffold(
        modifier = Modifier.fillMaxSize(),
        containerColor = MaterialTheme.colorScheme.background,
        snackbarHost = { SnackbarHost(snackbarHostState) },
        topBar = {
            TopAppBar(
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
                title = { Text(stringResource(R.string.ai_settings_title)) },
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
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .imePadding()
                .maaVerticalScrollbar(scrollState)
                .verticalScroll(scrollState)
                .padding(MaaDesignTokens.Spacing.lg),
            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.md),
        ) {
            // 1. 总开关、知情同意与工作台入口
            MaaSettingsSection(title = stringResource(R.string.ai_section_general)) {
                MaaSettingSwitchRow(
                    title = stringResource(R.string.ai_master_enable_title),
                    description = stringResource(R.string.ai_master_enable_desc),
                    icon = Icons.Outlined.AutoAwesome,
                    checked = settings.isMasterActive,
                    onCheckedChange = { target ->
                        if (target) {
                            if (settings.consentAccepted) {
                                settingsStore.setEnabled(true)
                            } else {
                                consentDialogMode = true
                                showConsentDialog = true
                            }
                        } else {
                            settingsStore.setEnabled(false)
                        }
                    },
                )
                MaaSettingNavRow(
                    title = stringResource(R.string.ai_open_workbench_title),
                    description = stringResource(R.string.ai_open_workbench_desc),
                    icon = MaaIcons.Contact,
                    onClick = onOpenAssistant,
                )
                MaaSettingNavRow(
                    title = stringResource(R.string.ai_review_consent_title),
                    description = stringResource(
                        if (settings.consentAccepted) R.string.ai_consent_badge_accepted
                        else R.string.ai_consent_badge_pending,
                    ),
                    icon = MaaIcons.Privileged,
                    onClick = {
                        consentDialogMode = false
                        showConsentDialog = true
                    },
                )
                if (settings.consentAccepted) {
                    MaaSettingRow(
                        title = stringResource(R.string.ai_revoke_consent_title),
                        description = stringResource(R.string.ai_revoke_consent_desc),
                        icon = MaaIcons.Lock,
                        footer = {
                            MaaOutlinedButton(
                                onClick = {
                                    settingsStore.revokeConsentAndDisable()
                                    scope.launch { snackbarHostState.showSnackbar(consentRevokedMsg) }
                                },
                                colors = ButtonDefaults.outlinedButtonColors(
                                    contentColor = MaterialTheme.colorScheme.error,
                                ),
                                border = BorderStroke(
                                    MaaDesignTokens.Border.selected,
                                    MaterialTheme.colorScheme.error.copy(alpha = 0.45f),
                                ),
                            ) {
                                Text(stringResource(R.string.ai_revoke_consent_action))
                            }
                        },
                    )
                }
            }

            // 2. OpenAI-Compatible BYOK 连接配置
            MaaSettingsSection(
                title = stringResource(R.string.ai_section_connection),
                info = stringResource(R.string.ai_section_connection_info),
            ) {
                MaaSettingRow(
                    title = stringResource(R.string.ai_base_url_title),
                    description = stringResource(R.string.ai_base_url_hint),
                    icon = MaaIcons.Link,
                    footerInset = false,
                    footer = {
                        Column(
                            modifier = Modifier.fillMaxWidth(),
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                        ) {
                            OutlinedTextField(
                                value = baseUrlDraft,
                                onValueChange = {
                                    baseUrlDraft = it
                                    urlErrorReason = null
                                },
                                modifier = Modifier.fillMaxWidth(),
                                singleLine = true,
                                label = { Text(stringResource(R.string.ai_base_url_label)) },
                                isError = urlErrorReason != null,
                                supportingText = urlErrorReason?.let { reason ->
                                    { Text(text = baseUrlErrorText(reason)) }
                                },
                                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                            ) {
                                MaaButton(
                                    onClick = {
                                        when (val res = settingsStore.updateBaseUrl(baseUrlDraft)) {
                                            is BaseUrlValidationResult.Valid -> {
                                                baseUrlDraft = res.normalizedUrl
                                                urlErrorReason = null
                                                scope.launch { snackbarHostState.showSnackbar(savedMsg) }
                                            }
                                            is BaseUrlValidationResult.Invalid -> {
                                                urlErrorReason = res.reason
                                            }
                                        }
                                    },
                                ) {
                                    Text(stringResource(R.string.common_save))
                                }
                                MaaOutlinedButton(
                                    onClick = {
                                        baseUrlDraft = AiSettingsStore.DEFAULT_BASE_URL
                                        urlErrorReason = null
                                        settingsStore.updateBaseUrl(AiSettingsStore.DEFAULT_BASE_URL)
                                        scope.launch { snackbarHostState.showSnackbar(savedMsg) }
                                    },
                                ) {
                                    Text(stringResource(R.string.ai_action_reset_default))
                                }
                            }
                        }
                    },
                )

                MaaSettingRow(
                    title = stringResource(R.string.ai_api_key_title),
                    description = stringResource(R.string.ai_api_key_desc),
                    value = stringResource(
                        if (settings.hasApiKey) R.string.ai_api_key_status_saved
                        else R.string.ai_api_key_status_empty,
                    ),
                    icon = Icons.Outlined.Key,
                    footerInset = false,
                    footer = {
                        Column(
                            modifier = Modifier.fillMaxWidth(),
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                        ) {
                            OutlinedTextField(
                                value = apiKeyDraft,
                                onValueChange = { apiKeyDraft = it },
                                modifier = Modifier.fillMaxWidth(),
                                singleLine = true,
                                label = {
                                    Text(
                                        stringResource(
                                            if (settings.hasApiKey) R.string.ai_api_key_replace_label
                                            else R.string.ai_api_key_input_label,
                                        ),
                                    )
                                },
                                visualTransformation = if (apiKeyVisible) {
                                    VisualTransformation.None
                                } else {
                                    PasswordVisualTransformation()
                                },
                                trailingIcon = {
                                    IconButton(onClick = { apiKeyVisible = !apiKeyVisible }) {
                                        Icon(
                                            imageVector = if (apiKeyVisible) {
                                                Icons.Outlined.VisibilityOff
                                            } else {
                                                Icons.Outlined.Visibility
                                            },
                                            contentDescription = stringResource(R.string.ai_api_key_toggle_visibility),
                                        )
                                    }
                                },
                                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                            ) {
                                MaaButton(
                                    enabled = apiKeyDraft.isNotBlank(),
                                    onClick = {
                                        val candidate = apiKeyDraft
                                        scope.launch {
                                            val ok = withContext(MaaDispatchers.IO) {
                                                runCatching { settingsStore.saveApiKey(candidate) }.isSuccess
                                            }
                                            if (ok) {
                                                apiKeyDraft = ""
                                                apiKeyVisible = false
                                                snackbarHostState.showSnackbar(keySavedMsg)
                                            } else {
                                                snackbarHostState.showSnackbar(keyEncryptFailMsg)
                                            }
                                        }
                                    },
                                ) {
                                    Text(stringResource(R.string.ai_api_key_save_action))
                                }
                                if (settings.hasApiKey) {
                                    MaaOutlinedButton(
                                        onClick = {
                                            settingsStore.clearApiKey()
                                            apiKeyDraft = ""
                                            scope.launch { snackbarHostState.showSnackbar(keyClearedMsg) }
                                        },
                                        colors = ButtonDefaults.outlinedButtonColors(
                                            contentColor = MaterialTheme.colorScheme.error,
                                        ),
                                        border = BorderStroke(
                                            MaaDesignTokens.Border.selected,
                                            MaterialTheme.colorScheme.error.copy(alpha = 0.45f),
                                        ),
                                    ) {
                                        Text(stringResource(R.string.ai_api_key_clear_action))
                                    }
                                }
                            }
                        }
                    },
                )

                MaaSettingRow(
                    title = stringResource(R.string.ai_models_title),
                    description = stringResource(R.string.ai_models_desc),
                    icon = MaaIcons.FrameworkVersion,
                    footerInset = false,
                    footer = {
                        Column(
                            modifier = Modifier.fillMaxWidth(),
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                        ) {
                            OutlinedTextField(
                                value = textModelDraft,
                                onValueChange = { textModelDraft = it },
                                modifier = Modifier.fillMaxWidth(),
                                singleLine = true,
                                label = { Text(stringResource(R.string.ai_text_model_label)) },
                            )
                            OutlinedTextField(
                                value = visionModelDraft,
                                onValueChange = { visionModelDraft = it },
                                modifier = Modifier.fillMaxWidth(),
                                singleLine = true,
                                label = { Text(stringResource(R.string.ai_vision_model_label)) },
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                            ) {
                                OutlinedTextField(
                                    value = timeoutDraft,
                                    onValueChange = { next ->
                                        timeoutDraft = next.filter { it.isDigit() }.take(3)
                                    },
                                    modifier = Modifier.weight(1f),
                                    singleLine = true,
                                    label = {
                                        Text(
                                            stringResource(
                                                R.string.ai_timeout_label,
                                                AiSettingsStore.MIN_TIMEOUT_SECONDS,
                                                AiSettingsStore.MAX_TIMEOUT_SECONDS,
                                            ),
                                        )
                                    },
                                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                                )
                                OutlinedTextField(
                                    value = dailyLimitDraft,
                                    onValueChange = { next ->
                                        dailyLimitDraft = next.filter { it.isDigit() }.take(4)
                                    },
                                    modifier = Modifier.weight(1f),
                                    singleLine = true,
                                    label = {
                                        Text(
                                            stringResource(
                                                R.string.ai_daily_limit_label,
                                                AiSettingsStore.MIN_DAILY_CALL_LIMIT,
                                                AiSettingsStore.MAX_DAILY_CALL_LIMIT,
                                            ),
                                        )
                                    },
                                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                                )
                            }
                            Text(
                                text = stringResource(
                                    R.string.ai_quota_usage_line,
                                    quota.used,
                                    settings.dailyCallLimit,
                                    quota.date,
                                ),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                                verticalAlignment = Alignment.CenterVertically,
                            ) {
                                MaaButton(
                                    onClick = {
                                        settingsStore.setTextModel(textModelDraft)
                                        settingsStore.setVisionModel(visionModelDraft)
                                        timeoutDraft.toIntOrNull()?.let { settingsStore.setTimeoutSeconds(it) }
                                        dailyLimitDraft.toIntOrNull()?.let { settingsStore.setDailyCallLimit(it) }
                                        timeoutDraft = settingsStore.current().timeoutSeconds.toString()
                                        dailyLimitDraft = settingsStore.current().dailyCallLimit.toString()
                                        scope.launch { snackbarHostState.showSnackbar(savedMsg) }
                                    },
                                ) {
                                    Text(stringResource(R.string.ai_action_save_params))
                                }
                                MaaOutlinedButton(
                                    enabled = !testingConnection,
                                    onClick = {
                                        if (!settings.consentAccepted) {
                                            consentDialogMode = true
                                            showConsentDialog = true
                                            return@MaaOutlinedButton
                                        }
                                        // 测试前先校验并同步未保存的 Base URL / 模型 / 超时字段
                                        when (val checked = settingsStore.updateBaseUrl(baseUrlDraft)) {
                                            is BaseUrlValidationResult.Valid -> {
                                                baseUrlDraft = checked.normalizedUrl
                                                urlErrorReason = null
                                            }
                                            is BaseUrlValidationResult.Invalid -> {
                                                urlErrorReason = checked.reason
                                                return@MaaOutlinedButton
                                            }
                                        }
                                        settingsStore.setTextModel(textModelDraft)
                                        settingsStore.setVisionModel(visionModelDraft)
                                        timeoutDraft.toIntOrNull()?.let { settingsStore.setTimeoutSeconds(it) }
                                        dailyLimitDraft.toIntOrNull()?.let { settingsStore.setDailyCallLimit(it) }
                                        testingConnection = true
                                        testResult = null
                                        scope.launch {
                                            testResult = client.testConnection()
                                            testingConnection = false
                                        }
                                    },
                                ) {
                                    if (testingConnection) {
                                        CircularProgressIndicator(
                                            modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                                            strokeWidth = MaaDesignTokens.Border.spinner,
                                        )
                                        Spacer(modifier = Modifier.width(MaaDesignTokens.Spacing.xs))
                                    }
                                    Text(stringResource(R.string.ai_action_test_connection))
                                }
                            }
                            testResult?.let { res ->
                                ConnectionResultBanner(res)
                            }
                        }
                    },
                )
            }

            // 3. 四项独立子开关与 VLM 策略
            MaaSettingsSection(title = stringResource(R.string.ai_section_features)) {
                MaaSettingSwitchRow(
                    title = stringResource(R.string.ai_feature_chat_title),
                    description = stringResource(R.string.ai_feature_chat_desc),
                    icon = MaaIcons.Contact,
                    checked = settings.chatAssistantEnabled,
                    onCheckedChange = settingsStore::setChatAssistantEnabled,
                )
                MaaSettingSwitchRow(
                    title = stringResource(R.string.ai_feature_log_diag_title),
                    description = stringResource(R.string.ai_feature_log_diag_desc),
                    icon = MaaIcons.Debug,
                    checked = settings.logDiagnosisEnabled,
                    onCheckedChange = settingsStore::setLogDiagnosisEnabled,
                )
                MaaSettingSwitchRow(
                    title = stringResource(R.string.ai_feature_redeem_title),
                    description = stringResource(R.string.ai_feature_redeem_desc),
                    icon = MaaIcons.ShareCode,
                    checked = settings.redeemExtractorEnabled,
                    onCheckedChange = settingsStore::setRedeemExtractorEnabled,
                )
                MaaSettingSwitchRow(
                    title = stringResource(R.string.ai_feature_vlm_title),
                    description = stringResource(R.string.ai_feature_vlm_desc),
                    icon = Icons.Outlined.RemoveRedEye,
                    checked = settings.vlmFallbackEnabled,
                    onCheckedChange = settingsStore::setVlmFallbackEnabled,
                    footer = {
                        Column(
                            modifier = Modifier.fillMaxWidth(),
                            verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
                        ) {
                            Text(
                                text = stringResource(R.string.ai_vlm_policy_title),
                                style = MaterialTheme.typography.labelMedium,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                            MaaSingleChoiceFlow(
                                options = listOf(
                                    VlmActionPolicy.ADVISE_ONLY to stringResource(R.string.ai_vlm_policy_advise_only),
                                    VlmActionPolicy.SAFE_DISMISS to stringResource(R.string.ai_vlm_policy_safe_dismiss),
                                ),
                                selected = settings.vlmPolicy,
                                enabled = settings.vlmFallbackEnabled,
                                onSelect = settingsStore::setVlmPolicy,
                            )
                            Text(
                                text = stringResource(
                                    if (settings.vlmPolicy == VlmActionPolicy.SAFE_DISMISS) {
                                        R.string.ai_vlm_policy_safe_dismiss_note
                                    } else {
                                        R.string.ai_vlm_policy_advise_only_note
                                    },
                                ),
                                style = MaterialTheme.typography.bodySmall,
                                color = if (settings.vlmPolicy == VlmActionPolicy.SAFE_DISMISS) {
                                    MaterialTheme.colorScheme.error
                                } else {
                                    MaterialTheme.colorScheme.onSurfaceVariant
                                },
                            )
                        }
                    },
                )
            }
        }
    }
}

@Composable
private fun ConnectionResultBanner(result: ConnectionTestResult) {
    val colorScheme = MaterialTheme.colorScheme
    val bg = if (result.ok) colorScheme.primaryContainer else colorScheme.errorContainer
    val fg = if (result.ok) colorScheme.onPrimaryContainer else colorScheme.onErrorContainer
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(10.dp),
        color = bg,
    ) {
        Column(
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            Text(
                text = if (result.ok) {
                    stringResource(
                        R.string.ai_test_ok,
                        result.latencyMs,
                        result.model ?: "-",
                    )
                } else {
                    stringResource(
                        R.string.ai_test_failed,
                        result.statusCode?.toString() ?: (result.errorCode ?: "-"),
                    )
                },
                style = MaterialTheme.typography.labelLarge,
                fontWeight = FontWeight.SemiBold,
                color = fg,
            )
            if (!result.ok && !result.errorMessage.isNullOrBlank()) {
                Text(
                    text = result.errorMessage,
                    style = MaterialTheme.typography.bodySmall,
                    color = fg.copy(alpha = 0.9f),
                )
            }
        }
    }
}

@Composable
private fun baseUrlErrorText(reason: BaseUrlInvalidReason): String = when (reason) {
    BaseUrlInvalidReason.BLANK -> stringResource(R.string.ai_error_url_blank)
    BaseUrlInvalidReason.MALFORMED -> stringResource(R.string.ai_error_url_malformed)
    BaseUrlInvalidReason.USERINFO_FORBIDDEN -> stringResource(R.string.ai_error_url_userinfo)
    BaseUrlInvalidReason.UNSUPPORTED_SCHEME -> stringResource(R.string.ai_error_url_scheme)
    BaseUrlInvalidReason.INSECURE_REMOTE_HTTP -> stringResource(R.string.ai_error_url_remote_http)
    BaseUrlInvalidReason.MISSING_HOST -> stringResource(R.string.ai_error_url_missing_host)
    BaseUrlInvalidReason.INVALID_PORT -> stringResource(R.string.ai_error_url_invalid_port)
    BaseUrlInvalidReason.QUERY_OR_FRAGMENT_FORBIDDEN -> stringResource(R.string.ai_error_url_query)
}
