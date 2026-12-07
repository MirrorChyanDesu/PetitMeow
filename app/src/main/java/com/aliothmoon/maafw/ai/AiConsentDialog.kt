package com.aliothmoon.maafw.ai

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.AutoAwesome
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.ui.components.MaaFloatingNoticeDialog
import com.aliothmoon.maafw.ui.components.maaVerticalScrollbar

/**
 * 独立 BYOK AI 助手知情同意 / 隐私说明弹窗。
 *
 * 复用 [MaaFloatingNoticeDialog] 大圆角居中浮层骨架，风格与 `MaaTelemetryPrivacyDialog` 对齐：
 * - [consentMode] = `true`：首次开启 AI 总开关或未同意前测试连通性时弹出，提供「暂不开启 / 同意并开启」双按钮；
 *   点遮罩、返回键或取消均保持关闭态。
 * - [consentMode] = `false`：在设置页随时复查数据流与安全边界，展示当前状态徽章与单按钮「我知道了」。
 */
@Composable
fun AiConsentDialog(
    consentMode: Boolean,
    aiEnabled: Boolean,
    onAgree: () -> Unit,
    onDismiss: () -> Unit,
) {
    val scrollState = rememberScrollState()
    val colorScheme = MaterialTheme.colorScheme
    val isDark = colorScheme.surface.luminance() < 0.5f

    val title = if (consentMode) {
        stringResource(R.string.ai_consent_title)
    } else {
        stringResource(R.string.ai_consent_info_title)
    }
    val confirmText = if (consentMode) {
        stringResource(R.string.ai_consent_agree)
    } else {
        stringResource(R.string.ai_consent_got_it)
    }
    val dismissText = if (consentMode) {
        stringResource(R.string.ai_consent_decline)
    } else {
        null
    }

    MaaFloatingNoticeDialog(
        title = title,
        icon = Icons.Outlined.AutoAwesome,
        tabs = emptyList(),
        selectedTabIndex = 0,
        onSelectTab = {},
        confirmText = confirmText,
        onConfirm = if (consentMode) onAgree else onDismiss,
        onDismissRequest = onDismiss,
        dismissText = dismissText,
        onDismissAction = onDismiss,
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f, fill = false)
                .maaVerticalScrollbar(scrollState)
                .verticalScroll(scrollState)
                .padding(end = MaaDesignTokens.Spacing.sm, bottom = MaaDesignTokens.Spacing.xs),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Text(
                text = stringResource(R.string.ai_consent_subtitle),
                style = MaterialTheme.typography.bodySmall.copy(
                    fontSize = 13.sp,
                    lineHeight = 19.sp,
                ),
                color = colorScheme.onSurfaceVariant,
            )

            if (!consentMode) {
                val statusAccent = if (aiEnabled) colorScheme.primary else colorScheme.secondary
                val statusLabel = stringResource(
                    if (aiEnabled) R.string.ai_status_enabled else R.string.ai_status_disabled,
                )
                Surface(
                    shape = RoundedCornerShape(8.dp),
                    color = colorScheme.surfaceContainerHighest,
                ) {
                    Row(
                        modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Box(
                            modifier = Modifier
                                .size(MaaDesignTokens.IconSize.dotSm)
                                .clip(CircleShape)
                                .background(statusAccent),
                        )
                        Text(
                            text = statusLabel,
                            style = MaterialTheme.typography.labelSmall.copy(
                                fontSize = 11.5.sp,
                                fontWeight = FontWeight.Medium,
                            ),
                            color = colorScheme.onSurface.copy(alpha = 0.85f),
                        )
                    }
                }
            }

            AiPolicyCard(
                title = stringResource(R.string.ai_consent_section_endpoint_title),
                body = stringResource(R.string.ai_consent_section_endpoint_body),
                accentColor = colorScheme.primary,
                isDark = isDark,
            )
            AiPolicyCard(
                title = stringResource(R.string.ai_consent_section_isolation_title),
                body = stringResource(R.string.ai_consent_section_isolation_body),
                accentColor = colorScheme.tertiary,
                isDark = isDark,
            )
            AiPolicyCard(
                title = stringResource(R.string.ai_consent_section_privacy_title),
                body = stringResource(R.string.ai_consent_section_privacy_body),
                accentColor = colorScheme.primary,
                isDark = isDark,
            )
            AiPolicyCard(
                title = stringResource(R.string.ai_consent_section_safety_title),
                body = stringResource(R.string.ai_consent_section_safety_body),
                accentColor = colorScheme.error,
                isDark = isDark,
            )
        }
    }
}

@Composable
private fun AiPolicyCard(
    title: String,
    body: String,
    accentColor: Color,
    isDark: Boolean,
) {
    val colorScheme = MaterialTheme.colorScheme
    val containerColor = if (isDark) {
        colorScheme.surfaceContainerHighest.copy(alpha = 0.65f)
    } else {
        colorScheme.surfaceContainerLow
    }
    val borderColor = colorScheme.onSurfaceVariant.copy(alpha = if (isDark) 0.16f else 0.12f)

    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(14.dp),
        color = containerColor,
        border = BorderStroke(1.dp, borderColor),
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 14.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Box(
                    modifier = Modifier
                        .size(MaaDesignTokens.IconSize.dotMd)
                        .clip(CircleShape)
                        .background(accentColor),
                )
                Text(
                    text = title,
                    style = MaterialTheme.typography.titleSmall.copy(
                        fontSize = 14.sp,
                        lineHeight = 20.sp,
                        fontWeight = FontWeight.SemiBold,
                    ),
                    color = colorScheme.onSurface,
                )
            }
            Text(
                text = body,
                style = MaterialTheme.typography.bodySmall.copy(
                    fontSize = 12.5.sp,
                    lineHeight = 19.sp,
                ),
                color = colorScheme.onSurface.copy(alpha = 0.86f),
            )
        }
    }
}
