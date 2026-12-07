package com.aliothmoon.maafw.map

import android.content.res.Configuration
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.Undo
import androidx.compose.material.icons.outlined.Add
import androidx.compose.material.icons.outlined.AddLocationAlt
import androidx.compose.material.icons.outlined.Block
import androidx.compose.material.icons.outlined.Brush
import androidx.compose.material.icons.outlined.CenterFocusStrong
import androidx.compose.material.icons.outlined.CropFree
import androidx.compose.material.icons.outlined.DeleteSweep
import androidx.compose.material.icons.outlined.Explore
import androidx.compose.material.icons.outlined.FitScreen
import androidx.compose.material.icons.outlined.Lock
import androidx.compose.material.icons.outlined.Map
import androidx.compose.material.icons.outlined.MyLocation
import androidx.compose.material.icons.outlined.PanTool
import androidx.compose.material.icons.outlined.PictureInPictureAlt
import androidx.compose.material.icons.outlined.Remove
import androidx.compose.material.icons.outlined.RestartAlt
import androidx.compose.material.icons.outlined.TouchApp
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.FilterChipDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.VerticalDivider
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.overlay.FloatingMinimapController
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton
import java.util.Locale

private data class RenameZoneTarget(
    val isInclude: Boolean,
    val zone: MapZone,
)

/**
 * 岛屿缓存地图交互编辑器主页面。
 *
 * 支持竖屏上下分布与横屏/平板左右分栏，完整适配 Material 3 亮/暗主题。
 * SAF 导出/导入与 `PetitIslandMapInit` / `PetitIslandMapUpdate` 任务拉起通过回调交给宿主路由接线。
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun IslandMapEditorScreen(
    viewModel: IslandMapViewModel,
    backendMode: String,
    activeVirtualDisplayId: Int,
    isFloatingMinimapActive: Boolean,
    onToggleFloatingMinimap: (Boolean) -> Unit,
    onRunInitMap: () -> Unit,
    onRunUpdateMap: () -> Unit,
    onRequestExportZip: (islandId: String) -> Unit,
    onRequestImportZip: () -> Unit,
    onNavigateBack: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val state by viewModel.uiState.collectAsStateWithLifecycle()
    val context = LocalContext.current
    val snackbarHostState = remember { SnackbarHostState() }
    val viewport = rememberIslandMapViewportState()
    val config = LocalConfiguration.current
    val isWide = config.orientation == Configuration.ORIENTATION_LANDSCAPE || config.screenWidthDp >= 720

    var islandMenuExpanded by remember { mutableStateOf(false) }
    var moreMenuExpanded by remember { mutableStateOf(false) }
    var confirmClearZones by remember { mutableStateOf(false) }
    var renameTarget by remember { mutableStateOf<RenameZoneTarget?>(null) }

    val isAccessibility = backendMode.trim().lowercase(Locale.ROOT) == "accessibility"
    val canFloat = FloatingMinimapController.canEnableFloatingMinimap(backendMode, activeVirtualDisplayId)

    DisposableEffect(viewModel) {
        viewModel.startLivePolling()
        onDispose { viewModel.stopLivePolling() }
    }

    LaunchedEffect(state.statusMessage?.id) {
        val msg = state.statusMessage ?: return@LaunchedEffect
        val formatted = if (msg.args.isEmpty()) {
            context.getString(msg.resId)
        } else {
            context.getString(msg.resId, *msg.args.toTypedArray())
        }
        snackbarHostState.showSnackbar(formatted)
        viewModel.clearStatusMessage()
    }

    Scaffold(
        modifier = modifier.fillMaxSize(),
        snackbarHost = { SnackbarHost(hostState = snackbarHostState) },
        topBar = {
            TopAppBar(
                navigationIcon = {
                    IconButton(onClick = onNavigateBack) {
                        Icon(
                            imageVector = MaaIcons.ArrowBack,
                            contentDescription = stringResource(R.string.common_back),
                        )
                    }
                },
                title = {
                    Box {
                        TextButton(
                            onClick = { if (state.islands.isNotEmpty()) islandMenuExpanded = true },
                            contentPadding = PaddingValues(horizontal = 6.dp, vertical = 2.dp),
                        ) {
                            Text(
                                text = state.meta?.displayName?.ifBlank { state.meta?.islandId.orEmpty() }
                                    ?: stringResource(R.string.map_editor_title),
                                style = MaterialTheme.typography.titleMedium,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            if (state.islands.isNotEmpty()) {
                                Icon(
                                    imageVector = MaaIcons.CaretDown,
                                    contentDescription = stringResource(R.string.map_select_island),
                                    modifier = Modifier.size(MaaDesignTokens.IconSize.md),
                                )
                            }
                        }
                        DropdownMenu(
                            expanded = islandMenuExpanded,
                            onDismissRequest = { islandMenuExpanded = false },
                        ) {
                            for (item in state.islands) {
                                DropdownMenuItem(
                                    text = {
                                        Column {
                                            Text(
                                                text = item.displayName,
                                                style = MaterialTheme.typography.bodyMedium,
                                                fontWeight = if (item.islandId == state.selectedIslandId) {
                                                    FontWeight.SemiBold
                                                } else {
                                                    FontWeight.Normal
                                                },
                                            )
                                            Text(
                                                text = stringResource(
                                                    R.string.map_island_item_meta,
                                                    item.treeCount,
                                                    item.overrideRevision,
                                                ),
                                                style = MaterialTheme.typography.labelSmall,
                                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                            )
                                        }
                                    },
                                    onClick = {
                                        islandMenuExpanded = false
                                        viewModel.selectIsland(
                                            islandId = item.islandId,
                                            forceReload = item.islandId == state.selectedIslandId,
                                        )
                                        viewport.reset()
                                    },
                                )
                            }
                        }
                    }
                },
                actions = {
                    if (state.meta != null) {
                        Surface(
                            shape = RoundedCornerShape(999.dp),
                            color = MaterialTheme.colorScheme.primaryContainer,
                            modifier = Modifier.padding(end = 4.dp),
                        ) {
                            Text(
                                text = stringResource(
                                    R.string.map_active_counter,
                                    state.evaluated.activeIds.size,
                                    state.evaluated.totalTrees,
                                ),
                                style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.SemiBold),
                                color = MaterialTheme.colorScheme.onPrimaryContainer,
                                modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp),
                            )
                        }
                    }
                    IconButton(
                        onClick = { viewModel.undo() },
                        enabled = state.canUndo,
                    ) {
                        Icon(
                            imageVector = Icons.AutoMirrored.Outlined.Undo,
                            contentDescription = if (state.canUndo) {
                                stringResource(R.string.map_action_undo_count, state.undoDepth)
                            } else {
                                stringResource(R.string.map_action_undo)
                            },
                        )
                    }
                    Box {
                        IconButton(onClick = { moreMenuExpanded = true }) {
                            Icon(
                                imageVector = MaaIcons.More,
                                contentDescription = stringResource(R.string.map_action_more),
                            )
                        }
                        DropdownMenu(
                            expanded = moreMenuExpanded,
                            onDismissRequest = { moreMenuExpanded = false },
                        ) {
                            DropdownMenuItem(
                                leadingIcon = { Icon(Icons.Outlined.Explore, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_init)) },
                                onClick = {
                                    moreMenuExpanded = false
                                    onRunInitMap()
                                },
                            )
                            DropdownMenuItem(
                                leadingIcon = { Icon(MaaIcons.Refresh, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_update)) },
                                enabled = state.selectedIslandId != null,
                                onClick = {
                                    moreMenuExpanded = false
                                    onRunUpdateMap()
                                },
                            )
                            DropdownMenuItem(
                                leadingIcon = { Icon(MaaIcons.Update, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_refresh)) },
                                onClick = {
                                    moreMenuExpanded = false
                                    viewModel.refreshIslands()
                                },
                            )
                            HorizontalDivider()
                            DropdownMenuItem(
                                leadingIcon = { Icon(MaaIcons.Export, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_export_zip)) },
                                enabled = state.selectedIslandId != null,
                                onClick = {
                                    moreMenuExpanded = false
                                    state.selectedIslandId?.let(onRequestExportZip)
                                },
                            )
                            DropdownMenuItem(
                                leadingIcon = { Icon(MaaIcons.Import, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_import_zip)) },
                                onClick = {
                                    moreMenuExpanded = false
                                    onRequestImportZip()
                                },
                            )
                            HorizontalDivider()
                            DropdownMenuItem(
                                leadingIcon = { Icon(Icons.Outlined.DeleteSweep, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_clear_zones)) },
                                enabled = state.overrides.includeZones.isNotEmpty() || state.overrides.excludeZones.isNotEmpty(),
                                onClick = {
                                    moreMenuExpanded = false
                                    confirmClearZones = true
                                },
                            )
                            DropdownMenuItem(
                                leadingIcon = { Icon(Icons.Outlined.RestartAlt, contentDescription = null) },
                                text = { Text(stringResource(R.string.map_action_reset_fp)) },
                                enabled = state.overrides.runtimeFalsePositives.isNotEmpty(),
                                onClick = {
                                    moreMenuExpanded = false
                                    viewModel.resetFalsePositives()
                                },
                            )
                        }
                    }
                },
            )
        },
    ) { innerPadding ->
        val meta = state.meta
        if (meta == null && state.isLoading) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .padding(innerPadding),
                contentAlignment = Alignment.Center,
            ) {
                CircularProgressIndicator()
            }
        } else if (meta == null) {
            EmptyIslandMapState(
                onRunInitMap = onRunInitMap,
                onRequestImportZip = onRequestImportZip,
                modifier = Modifier
                    .fillMaxSize()
                    .padding(innerPadding),
            )
        } else {
            val includeDefaultLabel = stringResource(
                R.string.map_zone_default_include_label,
                state.overrides.includeZones.size + 1,
            )
            val excludeDefaultLabel = stringResource(
                R.string.map_zone_default_exclude_label,
                state.overrides.excludeZones.size + 1,
            )

            val canvasPane: @Composable (Modifier) -> Unit = { paneModifier ->
                Box(modifier = paneModifier) {
                    IslandMapCanvas(
                        meta = meta,
                        mergedObjects = state.mergedObjects,
                        overrides = state.overrides,
                        evaluated = state.evaluated,
                        minimapState = state.minimapState,
                        grid = state.grid,
                        panoramaBitmap = state.panoramaBitmap,
                        layers = state.layers,
                        editMode = state.editMode,
                        cameraMode = state.cameraMode,
                        viewport = viewport,
                        onTapNode = viewModel::cycleNodeStatus,
                        onLongPressNode = viewModel::openNodeDialog,
                        onCommitIncludeZone = { x, y, w, h ->
                            viewModel.addIncludeZone(x, y, w, h, includeDefaultLabel)
                        },
                        onCommitExcludeZone = { x, y, w, h ->
                            viewModel.addExcludeZone(x, y, w, h, excludeDefaultLabel)
                        },
                        onAddCustomNode = { x, y -> viewModel.addCustomNode(x, y) },
                        onPaintCell = { gx, gy -> viewModel.toggleCellOverride(gx, gy) },
                        modifier = Modifier.fillMaxSize(),
                    )

                    // 当前编辑模式提示条
                    ModeHintPill(
                        mode = state.editMode,
                        activeIncludeCount = state.activeIncludeZoneCount,
                        modifier = Modifier
                            .align(Alignment.TopCenter)
                            .padding(top = MaaDesignTokens.Spacing.sm, start = 44.dp, end = 44.dp),
                    )

                    // 缩放与视角浮层按钮
                    CanvasCameraControls(
                        cameraMode = state.cameraMode,
                        onZoomIn = { viewport.zoomBy(1.3f) },
                        onZoomOut = { viewport.zoomBy(1f / 1.3f) },
                        onResetOverview = {
                            viewModel.setCameraMode(MapCameraMode.OVERVIEW)
                            viewport.reset()
                        },
                        onToggleFollow = { viewModel.toggleCameraMode() },
                        modifier = Modifier
                            .align(Alignment.BottomEnd)
                            .padding(MaaDesignTokens.Spacing.sm),
                    )

                    // 左下角统计与 revision 徽章
                    Surface(
                        shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
                        color = MaterialTheme.colorScheme.surface.copy(alpha = 0.86f),
                        tonalElevation = 2.dp,
                        modifier = Modifier
                            .align(Alignment.BottomStart)
                            .padding(MaaDesignTokens.Spacing.sm),
                    ) {
                        Text(
                            text = stringResource(
                                R.string.map_stats_summary,
                                state.evaluated.activeIds.size,
                                state.evaluated.completedIds.size,
                                state.evaluated.excludedManualIds.size + state.evaluated.excludedByZoneIds.size,
                                state.evaluated.falsePositiveIds.size,
                            ) + "  " + stringResource(R.string.map_revision_badge, state.overrides.revision),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurface,
                            modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                        )
                    }
                }
            }

            if (isWide) {
                Row(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(innerPadding),
                ) {
                    canvasPane(
                        Modifier
                            .weight(1f)
                            .fillMaxHeight(),
                    )
                    VerticalDivider(thickness = MaaDesignTokens.Separator.thickness)
                    EditorInspectorPanel(
                        state = state,
                        isAccessibility = isAccessibility,
                        canFloat = canFloat,
                        isFloatingActive = isFloatingMinimapActive,
                        onToggleFloating = onToggleFloatingMinimap,
                        onRunInitMap = onRunInitMap,
                        onRunUpdateMap = onRunUpdateMap,
                        onSelectMode = viewModel::setEditMode,
                        onSelectAddSpecies = viewModel::setAddNodeSpecies,
                        onSelectBrushKind = viewModel::setBlockBrushKind,
                        onUpdateLayers = viewModel::updateLayers,
                        onRenameZone = { isInc, zone -> renameTarget = RenameZoneTarget(isInc, zone) },
                        onSetZoneScope = viewModel::setZoneTaskScope,
                        onDeleteZone = viewModel::deleteZone,
                        onClearZones = { confirmClearZones = true },
                        onResetFalsePositives = viewModel::resetFalsePositives,
                        modifier = Modifier
                            .width(316.dp)
                            .fillMaxHeight(),
                    )
                }
            } else {
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(innerPadding),
                ) {
                    EditModeStrip(
                        currentMode = state.editMode,
                        addNodeSpecies = state.addNodeSpecies,
                        blockBrushKind = state.blockBrushKind,
                        onSelectMode = viewModel::setEditMode,
                        onSelectAddSpecies = viewModel::setAddNodeSpecies,
                        onSelectBrushKind = viewModel::setBlockBrushKind,
                    )
                    canvasPane(
                        Modifier
                            .fillMaxWidth()
                            .weight(1f),
                    )
                    HorizontalDivider(thickness = MaaDesignTokens.Separator.thickness)
                    EditorInspectorPanel(
                        state = state,
                        isAccessibility = isAccessibility,
                        canFloat = canFloat,
                        isFloatingActive = isFloatingMinimapActive,
                        onToggleFloating = onToggleFloatingMinimap,
                        onRunInitMap = onRunInitMap,
                        onRunUpdateMap = onRunUpdateMap,
                        onSelectMode = viewModel::setEditMode,
                        onSelectAddSpecies = viewModel::setAddNodeSpecies,
                        onSelectBrushKind = viewModel::setBlockBrushKind,
                        onUpdateLayers = viewModel::updateLayers,
                        onRenameZone = { isInc, zone -> renameTarget = RenameZoneTarget(isInc, zone) },
                        onSetZoneScope = viewModel::setZoneTaskScope,
                        onDeleteZone = viewModel::deleteZone,
                        onClearZones = { confirmClearZones = true },
                        onResetFalsePositives = viewModel::resetFalsePositives,
                        showModeChips = false,
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(236.dp),
                    )
                }
            }
        }
    }

    // 长按树木类型覆写弹窗
    state.selectedNodeForDialog?.let { node ->
        NodeTypeOverrideDialog(
            node = node,
            isCustom = state.isSelectedNodeCustom,
            onSelectSpecies = { sp -> viewModel.setNodeSpeciesOverride(node.id, sp) },
            onDeleteCustom = { viewModel.deleteCustomNode(node.id) },
            onDismiss = viewModel::dismissNodeDialog,
        )
    }

    // 区域重命名弹窗
    renameTarget?.let { target ->
        RenameZoneDialog(
            initialLabel = target.zone.label,
            onConfirm = { label ->
                viewModel.renameZone(target.isInclude, target.zone.id, label)
                renameTarget = null
            },
            onDismiss = { renameTarget = null },
        )
    }

    // 清空区域二次确认
    if (confirmClearZones) {
        AlertDialog(
            onDismissRequest = { confirmClearZones = false },
            title = { Text(stringResource(R.string.map_clear_zones_confirm_title)) },
            text = { Text(stringResource(R.string.map_clear_zones_confirm_body)) },
            confirmButton = {
                TextButton(
                    onClick = {
                        confirmClearZones = false
                        viewModel.clearZones()
                    },
                ) {
                    Text(stringResource(R.string.dialog_confirm), color = MaterialTheme.colorScheme.error)
                }
            },
            dismissButton = {
                TextButton(onClick = { confirmClearZones = false }) {
                    Text(stringResource(R.string.dialog_cancel))
                }
            },
        )
    }
}

@Composable
private fun EmptyIslandMapState(
    onRunInitMap: () -> Unit,
    onRequestImportZip: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(
        modifier = modifier.padding(MaaDesignTokens.Spacing.xxl),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(
            imageVector = Icons.Outlined.Map,
            contentDescription = null,
            tint = MaterialTheme.colorScheme.primary,
            modifier = Modifier.size(MaaDesignTokens.IconSize.xl),
        )
        Spacer(modifier = Modifier.height(MaaDesignTokens.Spacing.md))
        Text(
            text = stringResource(R.string.map_empty_title),
            style = MaterialTheme.typography.titleMedium,
            textAlign = TextAlign.Center,
        )
        Spacer(modifier = Modifier.height(MaaDesignTokens.Spacing.sm))
        Text(
            text = stringResource(R.string.map_empty_hint),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(modifier = Modifier.height(MaaDesignTokens.Spacing.xl))
        Row(horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.md)) {
            MaaButton(onClick = onRunInitMap) {
                Icon(Icons.Outlined.Explore, contentDescription = null, modifier = Modifier.size(MaaDesignTokens.IconSize.sm))
                Spacer(modifier = Modifier.width(6.dp))
                Text(stringResource(R.string.map_action_init))
            }
            MaaOutlinedButton(onClick = onRequestImportZip) {
                Icon(MaaIcons.Import, contentDescription = null, modifier = Modifier.size(MaaDesignTokens.IconSize.sm))
                Spacer(modifier = Modifier.width(6.dp))
                Text(stringResource(R.string.map_action_import_zip))
            }
        }
    }
}

@Composable
private fun ModeHintPill(
    mode: MapEditMode,
    activeIncludeCount: Int,
    modifier: Modifier = Modifier,
) {
    val hintRes = when (mode) {
        MapEditMode.BROWSE -> R.string.map_hint_browse
        MapEditMode.TAP_TOGGLE -> R.string.map_hint_tap_toggle
        MapEditMode.BOX_INCLUDE -> R.string.map_hint_box_include
        MapEditMode.BOX_EXCLUDE -> R.string.map_hint_box_exclude
        MapEditMode.ADD_NODE -> R.string.map_hint_add_node
        MapEditMode.BLOCK_BRUSH -> R.string.map_hint_block_brush
    }
    val container = when (mode) {
        MapEditMode.BOX_INCLUDE -> Color(0xD915803D)
        MapEditMode.BOX_EXCLUDE -> Color(0xD9B91C1C)
        else -> MaterialTheme.colorScheme.surface.copy(alpha = 0.88f)
    }
    val content = when (mode) {
        MapEditMode.BOX_INCLUDE, MapEditMode.BOX_EXCLUDE -> Color.White
        else -> MaterialTheme.colorScheme.onSurface
    }
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(999.dp),
        color = container,
        tonalElevation = 2.dp,
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Text(
                text = stringResource(hintRes),
                style = MaterialTheme.typography.labelSmall,
                color = content,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (activeIncludeCount > 0 && mode != MapEditMode.BOX_INCLUDE) {
                Surface(
                    shape = RoundedCornerShape(999.dp),
                    color = Color(0xFF16A34A).copy(alpha = 0.2f),
                ) {
                    Text(
                        text = stringResource(R.string.map_zone_whitelist_active_badge, activeIncludeCount),
                        style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.SemiBold),
                        color = if (mode == MapEditMode.BOX_EXCLUDE) Color.White else Color(0xFF15803D),
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 1.dp),
                    )
                }
            }
        }
    }
}

@Composable
private fun CanvasCameraControls(
    cameraMode: MapCameraMode,
    onZoomIn: () -> Unit,
    onZoomOut: () -> Unit,
    onResetOverview: () -> Unit,
    onToggleFollow: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
        color = MaterialTheme.colorScheme.surface.copy(alpha = 0.88f),
        tonalElevation = 3.dp,
    ) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            IconButton(onClick = onZoomIn, modifier = Modifier.size(34.dp)) {
                Icon(Icons.Outlined.Add, contentDescription = stringResource(R.string.map_zoom_in), modifier = Modifier.size(18.dp))
            }
            IconButton(onClick = onZoomOut, modifier = Modifier.size(34.dp)) {
                Icon(Icons.Outlined.Remove, contentDescription = stringResource(R.string.map_zoom_out), modifier = Modifier.size(18.dp))
            }
            IconButton(onClick = onResetOverview, modifier = Modifier.size(34.dp)) {
                Icon(Icons.Outlined.FitScreen, contentDescription = stringResource(R.string.map_camera_overview), modifier = Modifier.size(18.dp))
            }
            IconButton(onClick = onToggleFollow, modifier = Modifier.size(34.dp)) {
                Icon(
                    imageVector = if (cameraMode == MapCameraMode.FOLLOW_PLAYER) {
                        Icons.Outlined.MyLocation
                    } else {
                        Icons.Outlined.CenterFocusStrong
                    },
                    contentDescription = stringResource(R.string.map_camera_follow),
                    tint = if (cameraMode == MapCameraMode.FOLLOW_PLAYER) {
                        MaterialTheme.colorScheme.primary
                    } else {
                        MaterialTheme.colorScheme.onSurface
                    },
                    modifier = Modifier.size(18.dp),
                )
            }
        }
    }
}

@Composable
private fun EditModeStrip(
    currentMode: MapEditMode,
    addNodeSpecies: String,
    blockBrushKind: String,
    onSelectMode: (MapEditMode) -> Unit,
    onSelectAddSpecies: (String) -> Unit,
    onSelectBrushKind: (String) -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(MaterialTheme.colorScheme.surface)
            .padding(vertical = 4.dp),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState())
                .padding(horizontal = MaaDesignTokens.Spacing.sm),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            ModeChipItem(MapEditMode.BROWSE, currentMode, Icons.Outlined.PanTool, R.string.map_mode_browse, onSelectMode)
            ModeChipItem(MapEditMode.TAP_TOGGLE, currentMode, Icons.Outlined.TouchApp, R.string.map_mode_tap_toggle, onSelectMode)
            ModeChipItem(
                MapEditMode.BOX_INCLUDE,
                currentMode,
                Icons.Outlined.CropFree,
                R.string.map_mode_box_include,
                onSelectMode,
                accentColor = Color(0xFF16A34A),
            )
            ModeChipItem(
                MapEditMode.BOX_EXCLUDE,
                currentMode,
                Icons.Outlined.Block,
                R.string.map_mode_box_exclude,
                onSelectMode,
                accentColor = Color(0xFFDC2626),
            )
            ModeChipItem(MapEditMode.ADD_NODE, currentMode, Icons.Outlined.AddLocationAlt, R.string.map_mode_add_node, onSelectMode)
            ModeChipItem(MapEditMode.BLOCK_BRUSH, currentMode, Icons.Outlined.Brush, R.string.map_mode_block_brush, onSelectMode)
        }
        SubModeOptionRow(
            currentMode = currentMode,
            addNodeSpecies = addNodeSpecies,
            blockBrushKind = blockBrushKind,
            onSelectAddSpecies = onSelectAddSpecies,
            onSelectBrushKind = onSelectBrushKind,
            modifier = Modifier.padding(horizontal = MaaDesignTokens.Spacing.sm),
        )
    }
}

@Composable
private fun ModeChipItem(
    mode: MapEditMode,
    current: MapEditMode,
    icon: ImageVector,
    labelRes: Int,
    onSelect: (MapEditMode) -> Unit,
    accentColor: Color? = null,
) {
    val selected = mode == current
    FilterChip(
        selected = selected,
        onClick = { onSelect(mode) },
        leadingIcon = {
            Icon(imageVector = icon, contentDescription = null, modifier = Modifier.size(MaaDesignTokens.IconSize.sm))
        },
        label = { Text(stringResource(labelRes), maxLines = 1) },
        colors = if (accentColor != null && selected) {
            FilterChipDefaults.filterChipColors(
                selectedContainerColor = accentColor.copy(alpha = 0.2f),
                selectedLabelColor = accentColor,
                selectedLeadingIconColor = accentColor,
            )
        } else {
            FilterChipDefaults.filterChipColors()
        },
    )
}

@Composable
private fun SubModeOptionRow(
    currentMode: MapEditMode,
    addNodeSpecies: String,
    blockBrushKind: String,
    onSelectAddSpecies: (String) -> Unit,
    onSelectBrushKind: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    when (currentMode) {
        MapEditMode.ADD_NODE -> {
            Row(modifier = modifier, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                FilterChip(
                    selected = addNodeSpecies == MapSpecies.FRUIT,
                    onClick = { onSelectAddSpecies(MapSpecies.FRUIT) },
                    label = { Text(stringResource(R.string.map_species_fruit)) },
                )
                FilterChip(
                    selected = addNodeSpecies == MapSpecies.PLAIN,
                    onClick = { onSelectAddSpecies(MapSpecies.PLAIN) },
                    label = { Text(stringResource(R.string.map_species_plain)) },
                )
            }
        }

        MapEditMode.BLOCK_BRUSH -> {
            Row(modifier = modifier, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                FilterChip(
                    selected = blockBrushKind == CellOverrideKind.BLOCKED,
                    onClick = { onSelectBrushKind(CellOverrideKind.BLOCKED) },
                    label = { Text(stringResource(R.string.map_brush_blocked)) },
                )
                FilterChip(
                    selected = blockBrushKind == CellOverrideKind.WALKABLE,
                    onClick = { onSelectBrushKind(CellOverrideKind.WALKABLE) },
                    label = { Text(stringResource(R.string.map_brush_walkable)) },
                )
            }
        }

        else -> Unit
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun EditorInspectorPanel(
    state: IslandMapUiState,
    isAccessibility: Boolean,
    canFloat: Boolean,
    isFloatingActive: Boolean,
    onToggleFloating: (Boolean) -> Unit,
    onRunInitMap: () -> Unit,
    onRunUpdateMap: () -> Unit,
    onSelectMode: (MapEditMode) -> Unit,
    onSelectAddSpecies: (String) -> Unit,
    onSelectBrushKind: (String) -> Unit,
    onUpdateLayers: ((MapLayerVisibility) -> MapLayerVisibility) -> Unit,
    onRenameZone: (isInclude: Boolean, zone: MapZone) -> Unit,
    onSetZoneScope: (isInclude: Boolean, zoneId: String, tasks: List<String>) -> Unit,
    onDeleteZone: (isInclude: Boolean, zoneId: String) -> Unit,
    onClearZones: () -> Unit,
    onResetFalsePositives: () -> Unit,
    modifier: Modifier = Modifier,
    showModeChips: Boolean = true,
) {
    Column(
        modifier = modifier
            .background(MaterialTheme.colorScheme.surface)
            .verticalScroll(rememberScrollState())
            .padding(MaaDesignTokens.Spacing.md),
        verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
    ) {
        // 1-tap 建图 / 增量更新按钮 + 浮窗小地图隔离开关
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
        ) {
            MaaOutlinedButton(
                onClick = onRunInitMap,
                modifier = Modifier.weight(1f),
                contentPadding = PaddingValues(horizontal = 8.dp, vertical = 6.dp),
            ) {
                Icon(Icons.Outlined.Explore, contentDescription = null, modifier = Modifier.size(16.dp))
                Spacer(modifier = Modifier.width(4.dp))
                Text(stringResource(R.string.map_action_init), maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            MaaOutlinedButton(
                onClick = onRunUpdateMap,
                modifier = Modifier.weight(1f),
                contentPadding = PaddingValues(horizontal = 8.dp, vertical = 6.dp),
            ) {
                Icon(MaaIcons.Refresh, contentDescription = null, modifier = Modifier.size(16.dp))
                Spacer(modifier = Modifier.width(4.dp))
                Text(stringResource(R.string.map_action_update), maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }

        // 浮窗小地图开关（无障碍/非虚拟屏自动禁用并展示原因徽章）
        Surface(
            shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
            color = MaterialTheme.colorScheme.surfaceContainerHigh,
            modifier = Modifier.fillMaxWidth(),
        ) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 10.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Icon(
                    imageVector = if (canFloat) Icons.Outlined.PictureInPictureAlt else Icons.Outlined.Lock,
                    contentDescription = null,
                    tint = if (canFloat) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.size(18.dp),
                )
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = stringResource(R.string.map_floating_toggle_label),
                        style = MaterialTheme.typography.labelLarge,
                    )
                    if (!canFloat) {
                        Text(
                            text = stringResource(
                                if (isAccessibility) {
                                    R.string.map_floating_disabled_accessibility
                                } else {
                                    R.string.map_floating_disabled_no_vd
                                },
                            ),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                }
                Switch(
                    checked = isFloatingActive && canFloat,
                    onCheckedChange = onToggleFloating,
                    enabled = canFloat,
                )
            }
        }

        if (showModeChips) {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                ModeChipItem(MapEditMode.BROWSE, state.editMode, Icons.Outlined.PanTool, R.string.map_mode_browse, onSelectMode)
                ModeChipItem(MapEditMode.TAP_TOGGLE, state.editMode, Icons.Outlined.TouchApp, R.string.map_mode_tap_toggle, onSelectMode)
                ModeChipItem(
                    MapEditMode.BOX_INCLUDE,
                    state.editMode,
                    Icons.Outlined.CropFree,
                    R.string.map_mode_box_include,
                    onSelectMode,
                    accentColor = Color(0xFF16A34A),
                )
                ModeChipItem(
                    MapEditMode.BOX_EXCLUDE,
                    state.editMode,
                    Icons.Outlined.Block,
                    R.string.map_mode_box_exclude,
                    onSelectMode,
                    accentColor = Color(0xFFDC2626),
                )
                ModeChipItem(MapEditMode.ADD_NODE, state.editMode, Icons.Outlined.AddLocationAlt, R.string.map_mode_add_node, onSelectMode)
                ModeChipItem(MapEditMode.BLOCK_BRUSH, state.editMode, Icons.Outlined.Brush, R.string.map_mode_block_brush, onSelectMode)
            }
            SubModeOptionRow(
                currentMode = state.editMode,
                addNodeSpecies = state.addNodeSpecies,
                blockBrushKind = state.blockBrushKind,
                onSelectAddSpecies = onSelectAddSpecies,
                onSelectBrushKind = onSelectBrushKind,
            )
        }

        // 图层可见性开关
        Text(
            text = stringResource(R.string.map_layer_section),
            style = MaterialTheme.typography.labelMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        val layers = state.layers
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            LayerChip(R.string.map_layer_fruit, layers.fruit) { onUpdateLayers { it.copy(fruit = !it.fruit) } }
            LayerChip(R.string.map_layer_plain, layers.plain) { onUpdateLayers { it.copy(plain = !it.plain) } }
            LayerChip(R.string.map_layer_excluded, layers.excluded) { onUpdateLayers { it.copy(excluded = !it.excluded) } }
            LayerChip(R.string.map_layer_zones, layers.zones) { onUpdateLayers { it.copy(zones = !it.zones) } }
            LayerChip(R.string.map_layer_obstacles, layers.obstacles) { onUpdateLayers { it.copy(obstacles = !it.obstacles) } }
            LayerChip(R.string.map_layer_completed, layers.completedToday) { onUpdateLayers { it.copy(completedToday = !it.completedToday) } }
            LayerChip(R.string.map_layer_route, layers.route) { onUpdateLayers { it.copy(route = !it.route) } }
            LayerChip(R.string.map_layer_player, layers.player) { onUpdateLayers { it.copy(player = !it.player) } }
        }

        HorizontalDivider(thickness = MaaDesignTokens.Separator.thickness)

        // 区域管理列表（白名单 + 黑名单）
        val totalZones = state.overrides.includeZones.size + state.overrides.excludeZones.size
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                text = stringResource(R.string.map_zones_title, totalZones),
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                if (state.overrides.runtimeFalsePositives.isNotEmpty()) {
                    TextButton(
                        onClick = onResetFalsePositives,
                        contentPadding = PaddingValues(horizontal = 6.dp, vertical = 2.dp),
                    ) {
                        Text(stringResource(R.string.map_action_reset_fp), style = MaterialTheme.typography.labelSmall)
                    }
                }
                if (totalZones > 0) {
                    TextButton(
                        onClick = onClearZones,
                        contentPadding = PaddingValues(horizontal = 6.dp, vertical = 2.dp),
                    ) {
                        Text(
                            stringResource(R.string.map_action_clear_zones),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                }
            }
        }

        if (totalZones == 0) {
            Text(
                text = stringResource(R.string.map_zones_empty),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        } else {
            for (zone in state.overrides.includeZones) {
                ZoneRow(
                    zone = zone,
                    isInclude = true,
                    treeCount = IslandTargetFilter.countTreesInZone(state.mergedObjects, zone),
                    onRename = { onRenameZone(true, zone) },
                    onSelectScope = { tasks -> onSetZoneScope(true, zone.id, tasks) },
                    onDelete = { onDeleteZone(true, zone.id) },
                )
            }
            for (zone in state.overrides.excludeZones) {
                ZoneRow(
                    zone = zone,
                    isInclude = false,
                    treeCount = IslandTargetFilter.countTreesInZone(state.mergedObjects, zone),
                    onRename = { onRenameZone(false, zone) },
                    onSelectScope = { tasks -> onSetZoneScope(false, zone.id, tasks) },
                    onDelete = { onDeleteZone(false, zone.id) },
                )
            }
        }
    }
}

@Composable
private fun LayerChip(
    labelRes: Int,
    selected: Boolean,
    onClick: () -> Unit,
) {
    FilterChip(
        selected = selected,
        onClick = onClick,
        label = { Text(stringResource(labelRes), style = MaterialTheme.typography.labelSmall) },
    )
}

@Composable
private fun zoneTaskTagLabel(tag: String): String = when (tag.lowercase()) {
    MapFilterConstants.TASK_ALL -> stringResource(R.string.map_zone_scope_all)
    MapFilterConstants.TASK_WOODCUTTING -> stringResource(R.string.map_zone_scope_woodcutting)
    MapFilterConstants.TASK_COASTAL_FISHING -> stringResource(R.string.map_zone_scope_coastal_fishing)
    MapFilterConstants.TASK_RIVER_FISHING -> stringResource(R.string.map_zone_scope_river_fishing)
    MapFilterConstants.TASK_BAZAAR_FISHING -> stringResource(R.string.map_zone_scope_bazaar_fishing)
    MapFilterConstants.TASK_COASTAL_PICKUP -> stringResource(R.string.map_zone_scope_coastal_pickup)
    MapFilterConstants.TASK_BUG_CATCH -> stringResource(R.string.map_zone_scope_bug_catch)
    MapFilterConstants.TASK_TONGS -> stringResource(R.string.map_zone_scope_tongs)
    MapFilterConstants.TASK_NPC_CHAT -> stringResource(R.string.map_zone_scope_npc_chat)
    MapFilterConstants.TASK_AUTO_NAVIGATE -> stringResource(R.string.map_zone_scope_auto_navigate)
    else -> tag
}

@Composable
private fun ZoneRow(
    zone: MapZone,
    isInclude: Boolean,
    treeCount: Int,
    onRename: () -> Unit,
    onSelectScope: (List<String>) -> Unit,
    onDelete: () -> Unit,
) {
    val dotColor = if (isInclude) Color(0xFF16A34A) else Color(0xFFDC2626)
    val primaryTag = when {
        MapFilterConstants.TASK_ALL in zone.tasks -> MapFilterConstants.TASK_ALL
        zone.tasks.isNotEmpty() -> zone.tasks.first()
        else -> MapFilterConstants.TASK_WOODCUTTING
    }
    var scopeMenuExpanded by remember { mutableStateOf(false) }
    val selectableTags = remember {
        listOf(MapFilterConstants.TASK_ALL) + MapFilterConstants.ALL_NAVIGATION_TASK_TAGS
    }
    Surface(
        shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(MaaDesignTokens.Separator.thickness, MaterialTheme.colorScheme.outlineVariant),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 8.dp, vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Box(
                modifier = Modifier
                    .size(MaaDesignTokens.IconSize.dotMd)
                    .clip(CircleShape)
                    .background(dotColor),
            )
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = zone.label.ifBlank { zone.id },
                    style = MaterialTheme.typography.bodySmall.copy(fontWeight = FontWeight.Medium),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Text(
                    text = stringResource(
                        if (isInclude) R.string.map_zone_type_include else R.string.map_zone_type_exclude,
                    ) + " / " + stringResource(R.string.map_zone_tree_count, treeCount),
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Box {
                TextButton(
                    onClick = { scopeMenuExpanded = true },
                    contentPadding = PaddingValues(horizontal = 6.dp, vertical = 0.dp),
                ) {
                    Text(
                        text = zoneTaskTagLabel(primaryTag),
                        style = MaterialTheme.typography.labelSmall,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                DropdownMenu(
                    expanded = scopeMenuExpanded,
                    onDismissRequest = { scopeMenuExpanded = false },
                ) {
                    for (tag in selectableTags) {
                        DropdownMenuItem(
                            text = {
                                Text(
                                    text = zoneTaskTagLabel(tag),
                                    fontWeight = if (tag.equals(primaryTag, ignoreCase = true)) {
                                        FontWeight.SemiBold
                                    } else {
                                        FontWeight.Normal
                                    },
                                )
                            },
                            onClick = {
                                scopeMenuExpanded = false
                                onSelectScope(listOf(tag))
                            },
                        )
                    }
                }
            }
            IconButton(onClick = onRename, modifier = Modifier.size(28.dp)) {
                Icon(
                    imageVector = MaaIcons.Edit,
                    contentDescription = stringResource(R.string.common_rename),
                    modifier = Modifier.size(16.dp),
                )
            }
            IconButton(onClick = onDelete, modifier = Modifier.size(28.dp)) {
                Icon(
                    imageVector = MaaIcons.Delete,
                    contentDescription = stringResource(R.string.common_delete),
                    tint = MaterialTheme.colorScheme.error,
                    modifier = Modifier.size(16.dp),
                )
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun NodeTypeOverrideDialog(
    node: MapObject,
    isCustom: Boolean,
    onSelectSpecies: (String) -> Unit,
    onDeleteCustom: () -> Unit,
    onDismiss: () -> Unit,
) {
    val options = listOf(
        MapSpecies.FRUIT to R.string.map_species_fruit,
        MapSpecies.PLAIN to R.string.map_species_plain,
        MapSpecies.BUILDING to R.string.map_species_building,
        MapSpecies.LANDMARK to R.string.map_species_landmark,
    )
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.map_node_dialog_title, node.id)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm)) {
                Text(
                    text = stringResource(R.string.map_node_dialog_coords, node.x, node.y),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    for ((species, labelRes) in options) {
                        FilterChip(
                            selected = node.species == species,
                            onClick = { onSelectSpecies(species) },
                            label = { Text(stringResource(labelRes)) },
                        )
                    }
                }
                if (isCustom) {
                    TextButton(
                        onClick = onDeleteCustom,
                        colors = ButtonDefaults.textButtonColors(contentColor = MaterialTheme.colorScheme.error),
                    ) {
                        Icon(MaaIcons.Delete, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(modifier = Modifier.width(6.dp))
                        Text(stringResource(R.string.map_node_dialog_delete_custom))
                    }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.common_close))
            }
        },
    )
}

@Composable
private fun RenameZoneDialog(
    initialLabel: String,
    onConfirm: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    var text by remember(initialLabel) { mutableStateOf(initialLabel) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.map_zone_rename_title)) },
        text = {
            OutlinedTextField(
                value = text,
                onValueChange = { if (it.length <= 48) text = it },
                singleLine = true,
                label = { Text(stringResource(R.string.map_zone_rename_hint)) },
                modifier = Modifier.fillMaxWidth(),
            )
        },
        confirmButton = {
            TextButton(
                onClick = { onConfirm(text) },
                enabled = text.trim().isNotEmpty(),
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
