package com.aliothmoon.maafw.ui.settings

import android.app.Activity
import android.content.Intent
import android.provider.Settings
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ScreenShare
import androidx.compose.material.icons.outlined.CropFree
import androidx.compose.material.icons.outlined.FolderZip
import androidx.compose.material.icons.outlined.Restore
import androidx.compose.material.icons.outlined.Thermostat
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import com.aliothmoon.maafw.BuildConfig
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.accessibility.ScreenCaptureSession
import com.aliothmoon.maafw.ui.calibration.CalibrationActivity
import com.aliothmoon.maafw.privileged.RemoteAccessCoordinator
import com.aliothmoon.maafw.project.PiInstallCoordinator
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ResourcePackManager
import com.aliothmoon.maafw.service.AccessibilityHelperService
import com.aliothmoon.maafw.service.ThermalPreferences
import com.aliothmoon.maafw.service.ThermalThresholds
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import com.aliothmoon.maafw.ui.components.MaaSettingNavRow
import com.aliothmoon.maafw.ui.components.MaaSettingRow
import com.aliothmoon.maafw.ui.components.MaaSettingsSection
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.koin.compose.koinInject
import java.util.Locale

/** 无障碍模式说明与 MediaProjection / 系统无障碍快捷授权条（供设置页复用） */
@Composable
internal fun AccessibilityBackendFooter() {
    val context = LocalContext.current
    val accessibilityConnected by AccessibilityHelperService.isConnected.collectAsStateWithLifecycle()
    val captureConsent by ScreenCaptureSession.hasConsent.collectAsStateWithLifecycle()

    val projectionLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        if (result.resultCode == Activity.RESULT_OK && result.data != null) {
            ScreenCaptureSession.storeConsent(result.resultCode, result.data)
            RemoteAccessCoordinator.refresh()
            Toast.makeText(context, R.string.accessibility_capture_granted, Toast.LENGTH_SHORT).show()
        } else {
            Toast.makeText(context, R.string.msg_backend_accessibility_capture_denied, Toast.LENGTH_SHORT).show()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = MaaDesignTokens.Spacing.xs),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.xs),
    ) {
        Text(
            text = stringResource(R.string.backend_accessibility_notice),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            MaaOutlinedButton(
                onClick = {
                    val intent = Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    runCatching { context.startActivity(intent) }
                },
                modifier = Modifier.weight(1f),
            ) {
                Text(
                    text = stringResource(
                        if (accessibilityConnected) R.string.accessibility_service_ready
                        else R.string.accessibility_open_settings,
                    ),
                    maxLines = 1,
                    style = MaterialTheme.typography.labelMedium,
                )
            }
            MaaOutlinedButton(
                onClick = {
                    runCatching {
                        projectionLauncher.launch(ScreenCaptureSession.createConsentIntent(context))
                    }
                },
                modifier = Modifier.weight(1f),
            ) {
                Text(
                    text = stringResource(
                        if (captureConsent) R.string.accessibility_capture_ready
                        else R.string.accessibility_grant_capture,
                    ),
                    maxLines = 1,
                    style = MaterialTheme.typography.labelMedium,
                )
            }
        }
    }
}

/**
 * PetitMeow 专属设置分区：
 * - 本地资源包 `resource.zip` 热导入 / 恢复内置资源包（严格保留 `overrides/`）
 * - 实机框选 / 采图校准模式
 * - 电池温控守卫阈值配置
 */
@Composable
internal fun PetitToolsSection(
    locked: Boolean,
    onRestoreBundled: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val piCoordinator: PiInstallCoordinator = koinInject()
    val projectRepository: ProjectRepository = koinInject()

    // 避免切到设置页首帧在主线程同步读外部存储与 SharedPreferences XML
    var isCustomPack by remember { mutableStateOf(false) }
    var importing by remember { mutableStateOf(false) }
    var thresholds by remember { mutableStateOf(ThermalThresholds()) }
    var thermalDialogVisible by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) {
        val (custom, loadedThresholds) = withContext(Dispatchers.IO) {
            ResourcePackManager.isCustomPackInstalled() to ThermalPreferences.load(context)
        }
        isCustomPack = custom
        thresholds = loadedThresholds
    }

    val importPackLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null || importing) return@rememberLauncherForActivityResult
        importing = true
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching {
                    ResourcePackManager.importFromUri(context, uri, BuildConfig.VERSION_CODE)
                }
            }
            result.fold(
                onSuccess = { info ->
                    piCoordinator.notifyCustomImported()
                    projectRepository.reload()
                    isCustomPack = true
                    Toast.makeText(
                        context,
                        context.getString(R.string.settings_respack_import_success, info.fileCount),
                        Toast.LENGTH_LONG,
                    ).show()
                },
                onFailure = { err ->
                    Toast.makeText(
                        context,
                        context.getString(R.string.settings_respack_import_failed, err.message.orEmpty()),
                        Toast.LENGTH_LONG,
                    ).show()
                },
            )
            importing = false
        }
    }

    MaaSettingsSection(title = stringResource(R.string.settings_petit_section)) {
        MaaSettingNavRow(
            title = stringResource(R.string.settings_calibration_mode),
            icon = Icons.Outlined.CropFree,
            info = stringResource(R.string.settings_calibration_mode_desc),
            onClick = { CalibrationActivity.launch(context) },
        )
        MaaSettingNavRow(
            title = stringResource(R.string.settings_respack_import),
            icon = Icons.Outlined.FolderZip,
            info = stringResource(
                if (isCustomPack) R.string.settings_respack_source_custom
                else R.string.settings_respack_source_bundled,
            ),
            enabled = !locked && !importing,
            onClick = { importPackLauncher.launch(arrayOf("application/zip", "application/octet-stream")) },
        )
        MaaSettingNavRow(
            title = stringResource(R.string.settings_respack_restore),
            icon = Icons.Outlined.Restore,
            info = stringResource(R.string.settings_respack_restore_desc),
            enabled = !locked && !importing,
            onClick = {
                isCustomPack = false
                onRestoreBundled()
            },
        )
        MaaSettingRow(
            title = stringResource(R.string.settings_thermal_guard),
            icon = Icons.Outlined.Thermostat,
            value = String.format(
                Locale.ROOT,
                "%.1f / %.1f / %.1f °C",
                thresholds.throttleTempC,
                thresholds.pauseTempC,
                thresholds.recoverTempC,
            ),
            info = stringResource(R.string.settings_thermal_guard_desc),
            onClick = { thermalDialogVisible = true },
        )
        MaaSettingRow(
            title = stringResource(R.string.settings_volume_estop),
            icon = Icons.AutoMirrored.Outlined.ScreenShare,
            info = stringResource(R.string.settings_volume_estop_desc),
        )
    }

    if (thermalDialogVisible) {
        ThermalThresholdsDialog(
            initial = thresholds,
            onDismiss = { thermalDialogVisible = false },
            onSave = { updated ->
                thresholds = ThermalPreferences.save(context, updated)
                thermalDialogVisible = false
                Toast.makeText(context, R.string.settings_thermal_saved, Toast.LENGTH_SHORT).show()
            },
        )
    }
}

@Composable
private fun ThermalThresholdsDialog(
    initial: ThermalThresholds,
    onDismiss: () -> Unit,
    onSave: (ThermalThresholds) -> Unit,
) {
    var throttleText by remember { mutableStateOf(String.format(Locale.ROOT, "%.1f", initial.throttleTempC)) }
    var pauseText by remember { mutableStateOf(String.format(Locale.ROOT, "%.1f", initial.pauseTempC)) }
    var recoverText by remember { mutableStateOf(String.format(Locale.ROOT, "%.1f", initial.recoverTempC)) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.settings_thermal_guard)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                OutlinedTextField(
                    value = throttleText,
                    onValueChange = { throttleText = it },
                    label = { Text(stringResource(R.string.settings_thermal_throttle_label)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = pauseText,
                    onValueChange = { pauseText = it },
                    label = { Text(stringResource(R.string.settings_thermal_pause_label)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = recoverText,
                    onValueChange = { recoverText = it },
                    label = { Text(stringResource(R.string.settings_thermal_recover_label)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
        },
        confirmButton = {
            TextButton(
                onClick = {
                    val next = ThermalThresholds(
                        throttleTempC = throttleText.toFloatOrNull() ?: initial.throttleTempC,
                        pauseTempC = pauseText.toFloatOrNull() ?: initial.pauseTempC,
                        recoverTempC = recoverText.toFloatOrNull() ?: initial.recoverTempC,
                    )
                    onSave(next)
                },
            ) {
                Text(stringResource(R.string.common_save))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.dialog_cancel))
            }
        },
    )
}
