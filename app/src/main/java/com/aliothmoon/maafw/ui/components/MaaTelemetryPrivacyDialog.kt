package com.aliothmoon.maafw.ui.components

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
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
import com.aliothmoon.maafw.theme.MaaIcons

/**
 * 复用 [MaaFloatingNoticeDialog] 居中悬浮大圆角风格的遥测与隐私知情同意 / 说明弹窗。
 *
 * - [consentMode] 为 true：用户从「关」切到「开」时弹出，展示「会上报 / 绝不上报 / 随时可关」三块内容，
 *   提供「暂不开启」与「同意并开启」双按钮；点击遮罩、返回键或「暂不开启」均保持关闭态。
 * - [consentMode] 为 false：用户主动点「查看遥测与隐私说明」时弹出，附带当前状态徽章与单按钮「我知道了」。
 */
@Composable
fun MaaTelemetryPrivacyDialog(
    consentMode: Boolean,
    telemetryDeclared: Boolean,
    telemetryEnabled: Boolean,
    onAgree: () -> Unit,
    onDismiss: () -> Unit,
    screenshotConsentMode: Boolean = false,
    attachScreenshotsEnabled: Boolean = false,
) {
    val listState = rememberLazyListState()
    val colorScheme = MaterialTheme.colorScheme
    val isDark = colorScheme.surface.luminance() < 0.5f

    val title = when {
        screenshotConsentMode -> stringResource(R.string.telemetry_dialog_screenshot_consent_title)
        consentMode -> stringResource(R.string.telemetry_dialog_consent_title)
        else -> stringResource(R.string.telemetry_dialog_info_title)
    }
    val confirmText = when {
        screenshotConsentMode -> stringResource(R.string.telemetry_dialog_screenshot_agree)
        consentMode -> stringResource(R.string.telemetry_dialog_agree)
        else -> stringResource(R.string.announcement_got_it)
    }
    val dismissText = if (consentMode || screenshotConsentMode) {
        stringResource(R.string.telemetry_dialog_decline)
    } else {
        null
    }

    val statusText = when {
        !telemetryDeclared -> stringResource(R.string.telemetry_dialog_status_unavailable)
        telemetryEnabled -> stringResource(R.string.telemetry_dialog_status_enabled)
        else -> stringResource(R.string.telemetry_dialog_status_disabled)
    }
    val statusAccent = when {
        !telemetryDeclared -> colorScheme.onSurfaceVariant
        telemetryEnabled -> colorScheme.primary
        else -> colorScheme.secondary
    }
    val screenshotStatusText = if (telemetryEnabled && attachScreenshotsEnabled) {
        stringResource(R.string.telemetry_dialog_status_screenshots_on)
    } else {
        stringResource(R.string.telemetry_dialog_status_screenshots_off)
    }

    MaaFloatingNoticeDialog(
        title = title,
        icon = if (screenshotConsentMode) MaaIcons.DebugImage else MaaIcons.Telemetry,
        tabs = emptyList(),
        selectedTabIndex = 0,
        onSelectTab = {},
        confirmText = confirmText,
        onConfirm = if (consentMode || screenshotConsentMode) onAgree else onDismiss,
        onDismissRequest = onDismiss,
        dismissText = dismissText,
        onDismissAction = onDismiss,
    ) {
        LazyColumn(
            state = listState,
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f, fill = false)
                .noticeLazyScrollbar(listState),
            verticalArrangement = Arrangement.spacedBy(10.dp),
            contentPadding = PaddingValues(end = 8.dp, bottom = 4.dp),
        ) {
            item(key = "subtitle") {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        text = stringResource(
                            if (screenshotConsentMode) {
                                R.string.telemetry_dialog_screenshot_subtitle
                            } else {
                                R.string.telemetry_dialog_subtitle
                            },
                        ),
                        style = MaterialTheme.typography.bodySmall.copy(
                            fontSize = 13.sp,
                            lineHeight = 19.sp,
                        ),
                        color = colorScheme.onSurfaceVariant,
                    )
                    if (!consentMode && !screenshotConsentMode) {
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
                                        .size(7.dp)
                                        .clip(CircleShape)
                                        .background(statusAccent),
                                )
                                Text(
                                    text = "$statusText · $screenshotStatusText",
                                    style = MaterialTheme.typography.labelSmall.copy(
                                        fontSize = 11.5.sp,
                                        fontWeight = FontWeight.Medium,
                                    ),
                                    color = colorScheme.onSurface.copy(alpha = 0.85f),
                                )
                            }
                        }
                    }
                }
            }

            if (screenshotConsentMode) {
                item(key = "screenshot_opt_in") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_screenshot_title),
                        body = stringResource(R.string.telemetry_dialog_section_screenshot_body),
                        accentColor = colorScheme.primary,
                        isDark = isDark,
                    )
                }
                item(key = "screenshot_never") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_never_title),
                        body = stringResource(R.string.telemetry_dialog_screenshot_never_body),
                        accentColor = colorScheme.error,
                        isDark = isDark,
                    )
                }
                item(key = "screenshot_control") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_control_title),
                        body = stringResource(R.string.telemetry_dialog_section_control_body),
                        accentColor = colorScheme.tertiary,
                        isDark = isDark,
                    )
                }
            } else {
                item(key = "collect") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_collect_title),
                        body = stringResource(R.string.telemetry_dialog_section_collect_body),
                        accentColor = colorScheme.primary,
                        isDark = isDark,
                    )
                }

                item(key = "metrics") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_metrics_title),
                        body = stringResource(R.string.telemetry_dialog_section_metrics_body),
                        accentColor = colorScheme.primary,
                        isDark = isDark,
                    )
                }

                item(key = "screenshot_secondary") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_screenshot_title),
                        body = stringResource(R.string.telemetry_dialog_section_screenshot_body),
                        accentColor = colorScheme.secondary,
                        isDark = isDark,
                    )
                }

                item(key = "never") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_never_title),
                        body = stringResource(R.string.telemetry_dialog_section_never_body),
                        accentColor = colorScheme.error,
                        isDark = isDark,
                    )
                }

                item(key = "control") {
                    TelemetryPolicyCard(
                        title = stringResource(R.string.telemetry_dialog_section_control_title),
                        body = stringResource(R.string.telemetry_dialog_section_control_body),
                        accentColor = colorScheme.tertiary,
                        isDark = isDark,
                    )
                }
            }
        }
    }
}

@Composable
private fun TelemetryPolicyCard(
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
                        .size(8.dp)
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
