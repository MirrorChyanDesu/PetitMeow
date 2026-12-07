package com.aliothmoon.maafw.overlay

import android.app.Application
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import android.provider.Settings
import android.view.ViewGroup
import android.view.WindowManager
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.CropFree
import androidx.compose.material.icons.outlined.Edit
import androidx.compose.material.icons.outlined.OpenInFull
import androidx.compose.material.icons.outlined.OpenWith
import androidx.compose.material.icons.outlined.PlayArrow
import androidx.compose.material.icons.outlined.TouchApp
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.ComposeView
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.lifecycle.setViewTreeLifecycleOwner
import androidx.lifecycle.setViewTreeViewModelStoreOwner
import androidx.savedstate.setViewTreeSavedStateRegistryOwner
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.map.DecodedPanorama
import com.aliothmoon.maafw.map.EvaluatedTargets
import com.aliothmoon.maafw.map.IslandGridData
import com.aliothmoon.maafw.map.IslandMapBundle
import com.aliothmoon.maafw.map.IslandMapCanvas
import com.aliothmoon.maafw.map.IslandMapRepository
import com.aliothmoon.maafw.map.IslandMeta
import com.aliothmoon.maafw.map.IslandTargetFilter
import com.aliothmoon.maafw.map.MapCameraMode
import com.aliothmoon.maafw.map.MapEditMode
import com.aliothmoon.maafw.map.MapFilterConstants
import com.aliothmoon.maafw.map.MapLayerVisibility
import com.aliothmoon.maafw.map.MapObject
import com.aliothmoon.maafw.map.MapZone
import com.aliothmoon.maafw.map.MinimapStateSnapshot
import com.aliothmoon.maafw.map.PanoCacheStamp
import com.aliothmoon.maafw.map.PanoCacheTracker
import com.aliothmoon.maafw.map.PanoReloadDecision
import com.aliothmoon.maafw.map.PanoReloadReason
import com.aliothmoon.maafw.map.UserMapOverrides
import com.aliothmoon.maafw.map.rememberIslandMapViewportState
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.settings.AppSettingsGateway
import com.aliothmoon.maafw.theme.MaaFwTheme
import com.aliothmoon.maafw.theme.ProvideUiScale
import com.petterp.floatingx.FloatingX
import com.petterp.floatingx.assist.FxDisplayMode
import com.petterp.floatingx.assist.FxGravity
import com.petterp.floatingx.assist.FxScopeType
import com.petterp.floatingx.compose.enableComposeSupport
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import timber.log.Timber
import java.util.Locale
import kotlin.math.roundToInt

/** 浮窗小地图尺寸档位。 */
enum class FloatingMinimapSize(val sizeDp: Int) {
    SMALL(160),
    MEDIUM(220),
    LARGE(280),
}

/** 浮窗小地图状态：运行态（半透明穿透 + 角落操作条）与快速编辑态（拖拽/缩放/透明度/点选/白名单框选）。 */
enum class FloatingMinimapMode {
    RUN,
    QUICK_EDIT,
}

/** 快速编辑态下的手势子模式：拖动窗口、单点排除/恢复树、白名单框选。 */
enum class FloatingQuickTool {
    DRAG_WINDOW,
    TAP_TOGGLE,
    BOX_INCLUDE,
}

private data class FloatingMinimapState(
    val islandId: String? = null,
    val meta: IslandMeta? = null,
    val rawObjects: List<MapObject> = emptyList(),
    val mergedObjects: List<MapObject> = emptyList(),
    val overrides: UserMapOverrides = UserMapOverrides(),
    val completedIds: Set<String> = emptySet(),
    val evaluated: EvaluatedTargets = EvaluatedTargets(),
    val minimapState: MinimapStateSnapshot? = null,
    val grid: IslandGridData? = null,
    val panoramaBitmap: Bitmap? = null,
    val mode: FloatingMinimapMode = FloatingMinimapMode.RUN,
    val quickTool: FloatingQuickTool = FloatingQuickTool.DRAG_WINDOW,
    val size: FloatingMinimapSize = FloatingMinimapSize.MEDIUM,
    val opacity: Float = DEFAULT_OPACITY,
) {
    companion object {
        const val MIN_OPACITY = 0.35f
        const val MAX_OPACITY = 0.95f
        const val DEFAULT_OPACITY = 0.78f
    }
}

/**
 * 基于 FloatingX 2.3.7 的透明实时小地图悬浮窗控制器。
 *
 * 物理隔离约束：
 * - 始终挂载在主屏 **Display #0**（使用 `Application` 上下文），与 `MaaFwVirtualDisplay` (`displayId > 0`) 物理隔离，零截图污染。
 * - 仅在 `(backendMode == "shizuku" || backendMode == "root") && activeVirtualDisplayId > 0` 时允许显示；
 *   在 `accessibility` 或 `displayId <= 0` 下调用 [show] 会安全拒绝返回 `false` 并立即清理任何残留窗口。
 */
class FloatingMinimapController(
    private val context: Application,
    private val repository: IslandMapRepository,
    private val appSettings: AppSettingsGateway,
    private val onExpandFullScreen: (islandId: String?) -> Unit = {},
) {
    private val scope = CoroutineScope(Dispatchers.Main + SupervisorJob())
    private val viewModelOwner = OverlayViewModelOwner()
    private val windowManager = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
    private val saveMutex = Mutex()

    private val _isShowing = MutableStateFlow(false)
    val isShowing: StateFlow<Boolean> = _isShowing.asStateFlow()

    private val _state = MutableStateFlow(FloatingMinimapState())
    private val panoCacheTracker = PanoCacheTracker(maxSidePx = FLOATING_PANO_MAX_SIDE_PX)
    private var pollJob: Job? = null
    private var loadGeneration = 0L
    private var watermarkReady = false
    private var siblingWatermarkUpdatedAtMs = 0L
    private var siblingWatermarkMtimeMs = Long.MIN_VALUE

    /**
     * 安全开启浮窗小地图。不满足虚拟屏隔离条件或缺少悬浮窗权限时立即关闭残留窗口并返回 `false`。
     */
    fun show(
        islandId: String?,
        backendMode: String,
        activeVirtualDisplayId: Int,
    ): Boolean {
        if (!canEnableFloatingMinimap(backendMode, activeVirtualDisplayId)) {
            Timber.w(
                "Refusing floating minimap: backend=%s, virtualDisplayId=%d",
                backendMode,
                activeVirtualDisplayId,
            )
            dismiss()
            return false
        }
        if (!Settings.canDrawOverlays(context)) {
            Timber.w("Refusing floating minimap: SYSTEM_ALERT_WINDOW permission not granted")
            dismiss()
            return false
        }
        val targetId = islandId?.takeIf { IslandMapRepository.isSafeIslandId(it) }
            ?: repository.listIslands().firstOrNull()?.islandId
        if (targetId == null) {
            Timber.w("Refusing floating minimap: no cached island available")
            dismiss()
            return false
        }

        loadGeneration++
        panoCacheTracker.reset()
        watermarkReady = false
        siblingWatermarkUpdatedAtMs = 0L
        siblingWatermarkMtimeMs = Long.MIN_VALUE
        _state.update {
            it.copy(
                islandId = targetId,
                mode = FloatingMinimapMode.RUN,
                quickTool = FloatingQuickTool.DRAG_WINDOW,
            )
        }
        ensureInstalled()
        viewModelOwner.start()
        FloatingX.controlOrNull(MINIMAP_TAG)?.show()
        applyModeWindowFlags(FloatingMinimapMode.RUN, FloatingQuickTool.DRAG_WINDOW)
        _isShowing.value = true
        loadIslandAsync(targetId)
        startPolling()
        return true
    }

    fun show(
        islandId: String?,
        backend: RemoteBackend,
        activeVirtualDisplayId: Int,
    ): Boolean = show(islandId, PetitAgentEnv.backendModeValue(backend), activeVirtualDisplayId)

    /** 后端或虚拟屏状态变化时调用；一旦不再满足隔离条件立即强制撤窗。 */
    fun enforceIsolation(backendMode: String, activeVirtualDisplayId: Int) {
        if (_isShowing.value && !canEnableFloatingMinimap(backendMode, activeVirtualDisplayId)) {
            Timber.i("Dismissing floating minimap due to backend/display isolation change")
            dismiss()
        }
    }

    /** 关闭并卸载小地图相关浮窗（不影响 [OverlayController] 的其他标签）。 */
    fun dismiss() {
        stopPolling()
        loadGeneration++
        panoCacheTracker.reset()
        watermarkReady = false
        siblingWatermarkUpdatedAtMs = 0L
        siblingWatermarkMtimeMs = Long.MIN_VALUE
        runCatching { FloatingX.controlOrNull(CHIP_TAG)?.cancel() }
        runCatching { FloatingX.controlOrNull(MINIMAP_TAG)?.cancel() }
        viewModelOwner.stop()
        _state.update { it.copy(panoramaBitmap = null, grid = null) }
        _isShowing.value = false
    }

    fun setMode(mode: FloatingMinimapMode) {
        val prev = _state.value.mode
        if (prev == mode) return
        val nextTool = if (mode == FloatingMinimapMode.QUICK_EDIT) {
            _state.value.quickTool
        } else {
            FloatingQuickTool.DRAG_WINDOW
        }
        _state.update { it.copy(mode = mode, quickTool = nextTool) }
        rebuildMinimapView()
        applyModeWindowFlags(mode, nextTool)
    }

    fun setQuickTool(tool: FloatingQuickTool) {
        _state.update { it.copy(quickTool = tool) }
        applyModeWindowFlags(_state.value.mode, tool)
    }

    fun setSize(size: FloatingMinimapSize) {
        if (_state.value.size == size) return
        _state.update { it.copy(size = size) }
        rebuildMinimapView()
        syncChipPosition()
    }

    fun setOpacity(opacity: Float) {
        val clamped = opacity.coerceIn(
            FloatingMinimapState.MIN_OPACITY,
            FloatingMinimapState.MAX_OPACITY,
        )
        _state.update { it.copy(opacity = clamped) }
    }

    private fun ensureInstalled() {
        if (!FloatingX.isInstalled(MINIMAP_TAG)) {
            FloatingX.install {
                enableComposeSupport()
                setContext(context)
                setTag(MINIMAP_TAG)
                setScopeType(FxScopeType.SYSTEM)
                setLayoutView(createMinimapView())
                setEnableEdgeAdsorption(false)
                setGravity(FxGravity.RIGHT_OR_TOP)
                setEnableSafeArea(true)
                setEnableAnimation(false)
                setDisplayMode(FxDisplayMode.DisplayOnly)
            }
        }
        if (!FloatingX.isInstalled(CHIP_TAG)) {
            FloatingX.install {
                enableComposeSupport()
                setContext(context)
                setTag(CHIP_TAG)
                setScopeType(FxScopeType.SYSTEM)
                setLayoutView(createCornerChipView())
                setEnableEdgeAdsorption(false)
                setGravity(FxGravity.RIGHT_OR_TOP)
                setEnableSafeArea(true)
                setEnableAnimation(false)
                setDisplayMode(FxDisplayMode.ClickOnly)
            }
        }
    }

    /** 尺寸或模式变更时重建视图：FloatingX 不会因 layoutParams 变化自动重新测量已挂载视图。 */
    private fun rebuildMinimapView() {
        val control = FloatingX.controlOrNull(MINIMAP_TAG) ?: return
        val wasShowing = control.isShow()
        control.updateView(createMinimapView())
        if (wasShowing && !control.isShow()) {
            control.show()
        }
    }

    private fun applyModeWindowFlags(mode: FloatingMinimapMode, tool: FloatingQuickTool) {
        val mapControl = FloatingX.controlOrNull(MINIMAP_TAG) ?: return
        val chipControl = FloatingX.controlOrNull(CHIP_TAG)
        when (mode) {
            FloatingMinimapMode.RUN -> {
                mapControl.updateConfig { setDisplayMode(FxDisplayMode.DisplayOnly) }
                setWindowClickThrough(mapControl.getManagerView(), clickThrough = true)
                chipControl?.show()
                syncChipPosition()
            }

            FloatingMinimapMode.QUICK_EDIT -> {
                chipControl?.hide()
                setWindowClickThrough(mapControl.getManagerView(), clickThrough = false)
                val fxMode = if (tool == FloatingQuickTool.DRAG_WINDOW) {
                    FxDisplayMode.Normal
                } else {
                    FxDisplayMode.ClickOnly
                }
                mapControl.updateConfig { setDisplayMode(fxMode) }
            }
        }
    }

    private fun setWindowClickThrough(managerView: ViewGroup?, clickThrough: Boolean) {
        val view = managerView ?: return
        val lp = view.layoutParams as? WindowManager.LayoutParams ?: return
        val nextFlags = if (clickThrough) {
            lp.flags or WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
        } else {
            (lp.flags and WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE.inv()) or
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
        }
        if (lp.flags == nextFlags) return
        lp.flags = nextFlags
        runCatching {
            if (view.isAttachedToWindow) {
                windowManager.updateViewLayout(view, lp)
            }
        }.onFailure {
            Timber.d(it, "Unable to update floating minimap click-through flag yet")
        }
    }

    private fun syncChipPosition() {
        val mapControl = FloatingX.controlOrNull(MINIMAP_TAG) ?: return
        val chipControl = FloatingX.controlOrNull(CHIP_TAG) ?: return
        if (!chipControl.isShow()) return
        val mx = mapControl.getX()
        val my = mapControl.getY()
        if (mx.isFinite() && my.isFinite() && (mx != 0f || my != 0f)) {
            chipControl.move(mx, my)
        }
    }

    private fun createMinimapView(): ComposeView {
        val st = _state.value
        val density = context.resources.displayMetrics.density
        val widthPx = (st.size.sizeDp * density).roundToInt()
        val extraHeightDp = if (st.mode == FloatingMinimapMode.QUICK_EDIT) EDIT_CHROME_HEIGHT_DP else 0
        val heightPx = ((st.size.sizeDp + extraHeightDp) * density).roundToInt()
        return newComposeView().apply {
            layoutParams = ViewGroup.LayoutParams(widthPx, heightPx)
            setContent {
                val themeStyle by appSettings.themeStyle.collectAsState()
                val uiScale by appSettings.uiScale.collectAsState()
                val cur by _state.collectAsState()
                ProvideUiScale(uiScale, overlay = true) {
                    MaaFwTheme(themeStyle = themeStyle) {
                        FloatingMinimapContent(
                            state = cur,
                            onSelectMode = ::setMode,
                            onSelectQuickTool = ::setQuickTool,
                            onSelectSize = ::setSize,
                            onOpacityChange = ::setOpacity,
                            onTapNode = ::quickCycleNode,
                            onCommitIncludeZone = ::quickAddIncludeZone,
                            onExpand = {
                                val id = cur.islandId
                                setMode(FloatingMinimapMode.RUN)
                                onExpandFullScreen(id)
                            },
                            onClose = ::dismiss,
                        )
                    }
                }
            }
        }
    }

    private fun createCornerChipView(): ComposeView = newComposeView().apply {
        setContent {
            val themeStyle by appSettings.themeStyle.collectAsState()
            val uiScale by appSettings.uiScale.collectAsState()
            val cur by _state.collectAsState()
            ProvideUiScale(uiScale, overlay = true) {
                MaaFwTheme(themeStyle = themeStyle) {
                    Surface(
                        shape = RoundedCornerShape(999.dp),
                        color = MaterialTheme.colorScheme.surface.copy(alpha = 0.88f),
                        border = BorderStroke(0.5.dp, MaterialTheme.colorScheme.outline),
                        shadowElevation = 2.dp,
                    ) {
                        Row(
                            modifier = Modifier.padding(horizontal = 4.dp, vertical = 2.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(2.dp),
                        ) {
                            Text(
                                text = stringResource(
                                    R.string.map_active_counter,
                                    cur.evaluated.activeIds.size,
                                    cur.evaluated.totalTrees,
                                ),
                                style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.SemiBold),
                                modifier = Modifier.padding(horizontal = 4.dp),
                            )
                            IconButton(
                                onClick = { setMode(FloatingMinimapMode.QUICK_EDIT) },
                                modifier = Modifier.size(22.dp),
                            ) {
                                Icon(
                                    imageVector = Icons.Outlined.Edit,
                                    contentDescription = stringResource(R.string.map_floating_mode_edit),
                                    modifier = Modifier.size(14.dp),
                                )
                            }
                            IconButton(
                                onClick = { onExpandFullScreen(cur.islandId) },
                                modifier = Modifier.size(22.dp),
                            ) {
                                Icon(
                                    imageVector = Icons.Outlined.OpenInFull,
                                    contentDescription = stringResource(R.string.map_floating_expand),
                                    modifier = Modifier.size(14.dp),
                                )
                            }
                            IconButton(
                                onClick = ::dismiss,
                                modifier = Modifier.size(22.dp),
                            ) {
                                Icon(
                                    imageVector = Icons.Outlined.Close,
                                    contentDescription = stringResource(R.string.common_close),
                                    modifier = Modifier.size(14.dp),
                                )
                            }
                        }
                    }
                }
            }
        }
    }

    private fun newComposeView(): ComposeView = ComposeView(context).apply {
        setBackgroundColor(Color.TRANSPARENT)
        setViewTreeLifecycleOwner(viewModelOwner)
        setViewTreeViewModelStoreOwner(viewModelOwner)
        setViewTreeSavedStateRegistryOwner(viewModelOwner)
    }

    private fun loadIslandAsync(islandId: String) {
        val capturedGen = ++loadGeneration
        watermarkReady = false
        scope.launch {
            val loaded = withContext(Dispatchers.IO) {
                val bundle = repository.loadIslandBundle(islandId)
                val decoded = if (bundle?.hasPanorama == true) {
                    repository.decodePanoramaWithBounds(islandId, maxSidePx = FLOATING_PANO_MAX_SIDE_PX)
                } else {
                    null
                }
                val stamp = repository.readPanoCacheStamp(islandId)
                val watermark = repository.readMaxMinimapWatermark()
                FloatingLoadPayload(bundle, decoded, stamp, watermark)
            }
            val bundle = loaded.bundle
            val decoded = loaded.decoded
            val stamp = loaded.stamp
            if (bundle == null || capturedGen != loadGeneration) return@launch
            val merged = IslandTargetFilter.mergeObjects(bundle.objects, bundle.overrides)
            val evaluated = IslandTargetFilter.evaluate(
                objects = bundle.objects,
                overrides = bundle.overrides,
                completedIds = bundle.dailyProgress.completedIds,
            )
            val bitmap = decoded?.bitmap
            if (_state.value.islandId != islandId) return@launch
            siblingWatermarkUpdatedAtMs = loaded.watermark.first
            siblingWatermarkMtimeMs = loaded.watermark.second
            watermarkReady = true
            panoCacheTracker.recordLoaded(
                islandId = islandId,
                stamp = stamp,
                minimapState = bundle.minimapState,
                bitmapWidth = bitmap?.width ?: 0,
                bitmapHeight = bitmap?.height ?: 0,
                sourceWidth = decoded?.sourceWidth ?: stamp?.panoW ?: 0,
                sourceHeight = decoded?.sourceHeight ?: stamp?.panoH ?: 0,
            )
            // 直接替换 state 中的 Bitmap 引用，待 Compose 换帧后由 GC 回收，绝不对在用 ImageBitmap 调用 recycle()
            _state.update {
                if (it.islandId != islandId) return@update it
                it.copy(
                    meta = bundle.meta,
                    rawObjects = bundle.objects,
                    mergedObjects = merged,
                    overrides = bundle.overrides,
                    completedIds = bundle.dailyProgress.completedIds,
                    evaluated = evaluated,
                    minimapState = bundle.minimapState,
                    grid = bundle.grid,
                    panoramaBitmap = bitmap,
                )
            }
        }
    }

    private fun startPolling() {
        if (pollJob?.isActive == true) return
        pollJob = scope.launch {
            while (currentCoroutineContext().isActive) {
                val id = _state.value.islandId
                if (id != null) {
                    pollOnce(id)
                }
                delay(POLL_INTERVAL_MS)
            }
        }
    }

    internal suspend fun pollOnce(id: String) {
        val capturedGen = loadGeneration
        val canFollowSibling = watermarkReady
        val minSiblingUpdatedAtMs = siblingWatermarkUpdatedAtMs
        val minSiblingFileMtimeMs = siblingWatermarkMtimeMs
        val poll = withContext(Dispatchers.IO) {
            val live = if (canFollowSibling) {
                repository.loadLatestActiveMinimapState(
                    currentIslandId = id,
                    minSiblingUpdatedAtMs = minSiblingUpdatedAtMs,
                    minSiblingFileMtimeMs = minSiblingFileMtimeMs,
                )
            } else {
                repository.loadMinimapState(id)
            }
            val progress = repository.loadDailyProgress(id)
            val diskOverrides = repository.loadOverrides(id)
            val diskStamp = repository.readPanoCacheStamp(id)
            FloatingPollSnapshot(live, progress.completedIds, diskOverrides, diskStamp)
        }
        if (capturedGen != loadGeneration || _state.value.islandId != id) return

        val decision = panoCacheTracker.evaluate(
            currentIslandId = id,
            minimapState = poll.live,
            diskStamp = poll.diskStamp,
            autoFollowActiveIsland = true,
            detectPhaseReadyBump = true,
        )
        if (decision != null) {
            val canSwitch = decision.reason != PanoReloadReason.ISLAND_SWITCHED ||
                withContext(Dispatchers.IO) {
                    repository.islandDirOrNull(decision.targetIslandId)?.isDirectory == true
                }
            if (canSwitch) {
                Timber.d(
                    "Invalidating floating minimap cache for %s -> %s (reason=%s)",
                    id,
                    decision.targetIslandId,
                    decision.reason,
                )
                reloadPanoramaInBackground(
                    expectedCurrentId = id,
                    decision = decision,
                    triggerMinimapState = poll.live,
                    capturedGen = capturedGen,
                )
                return
            }
        }

        val live = poll.live
        val completed = poll.completedIds
        val diskOverrides = poll.diskOverrides
        _state.update { cur ->
            if (cur.islandId != id) return@update cur
            val overrideUpdated = diskOverrides.revision > cur.overrides.revision && !saveMutex.isLocked
            val nextOverrides = if (overrideUpdated) diskOverrides else cur.overrides
            val nextMerged = if (overrideUpdated) {
                IslandTargetFilter.mergeObjects(cur.rawObjects, nextOverrides)
            } else {
                cur.mergedObjects
            }
            val nextEval = if (overrideUpdated || completed != cur.completedIds) {
                IslandTargetFilter.evaluate(cur.rawObjects, nextOverrides, completedIds = completed)
            } else {
                cur.evaluated
            }
            cur.copy(
                minimapState = live,
                completedIds = completed,
                overrides = nextOverrides,
                mergedObjects = nextMerged,
                evaluated = nextEval,
            )
        }
    }

    private suspend fun reloadPanoramaInBackground(
        expectedCurrentId: String,
        decision: PanoReloadDecision,
        triggerMinimapState: MinimapStateSnapshot?,
        capturedGen: Long,
    ) {
        val targetId = decision.targetIslandId
        val switchedIsland = targetId != expectedCurrentId
        val loaded = withContext(Dispatchers.IO) {
            val bundle = repository.loadIslandBundle(targetId)
            val decoded = if (bundle?.hasPanorama == true) {
                repository.decodePanoramaWithBounds(targetId, maxSidePx = FLOATING_PANO_MAX_SIDE_PX)
            } else {
                null
            }
            val stamp = repository.readPanoCacheStamp(targetId)
            val watermark = repository.readMaxMinimapWatermark()
            FloatingLoadPayload(bundle, decoded, stamp, watermark)
        }
        val bundle = loaded.bundle
        val decoded = loaded.decoded
        val stamp = loaded.stamp
        if (bundle == null || capturedGen != loadGeneration || _state.value.islandId != expectedCurrentId) {
            return
        }
        siblingWatermarkUpdatedAtMs = loaded.watermark.first
        siblingWatermarkMtimeMs = loaded.watermark.second
        watermarkReady = true
        val bitmap = decoded?.bitmap
        val effectiveLive = bundle.minimapState ?: if (switchedIsland) null else triggerMinimapState
        panoCacheTracker.recordLoaded(
            islandId = targetId,
            stamp = stamp,
            minimapState = bundle.minimapState,
            bitmapWidth = bitmap?.width ?: 0,
            bitmapHeight = bitmap?.height ?: 0,
            sourceWidth = decoded?.sourceWidth ?: stamp?.panoW ?: 0,
            sourceHeight = decoded?.sourceHeight ?: stamp?.panoH ?: 0,
            triggerMinimapState = if (switchedIsland) null else triggerMinimapState,
            triggeredDimReloadKey = decision.dimReloadKey,
        )
        // 先在 state 中切换为新 Bitmap，旧引用脱离 Compose 树后由 ART GC 安全释放
        _state.update { cur ->
            if (cur.islandId != expectedCurrentId) return@update cur
            val keepLocalOverrides = !switchedIsland &&
                (saveMutex.isLocked || bundle.overrides.revision < cur.overrides.revision)
            val nextOverrides = if (keepLocalOverrides) cur.overrides else bundle.overrides
            val nextMerged = IslandTargetFilter.mergeObjects(bundle.objects, nextOverrides)
            val nextEval = IslandTargetFilter.evaluate(
                objects = bundle.objects,
                overrides = nextOverrides,
                completedIds = bundle.dailyProgress.completedIds,
            )
            cur.copy(
                islandId = targetId,
                meta = bundle.meta,
                rawObjects = bundle.objects,
                mergedObjects = nextMerged,
                overrides = nextOverrides,
                completedIds = bundle.dailyProgress.completedIds,
                evaluated = nextEval,
                minimapState = effectiveLive,
                grid = bundle.grid,
                panoramaBitmap = bitmap,
            )
        }
    }

    private data class FloatingLoadPayload(
        val bundle: IslandMapBundle?,
        val decoded: DecodedPanorama?,
        val stamp: PanoCacheStamp?,
        val watermark: Pair<Long, Long>,
    )

    private data class FloatingPollSnapshot(
        val live: MinimapStateSnapshot?,
        val completedIds: Set<String>,
        val diskOverrides: UserMapOverrides,
        val diskStamp: PanoCacheStamp?,
    )

    private fun stopPolling() {
        pollJob?.cancel()
        pollJob = null
    }

    private fun quickCycleNode(nodeId: String) {
        mutateOverrides { cur ->
            val excluded = cur.excludedIds.toMutableList()
            val forced = cur.forceIncludedIds.toMutableList()
            when {
                nodeId in excluded -> {
                    excluded.removeAll { it == nodeId }
                }

                else -> {
                    forced.removeAll { it == nodeId }
                    excluded += nodeId
                }
            }
            cur.copy(excludedIds = excluded, forceIncludedIds = forced)
        }
    }

    private fun quickAddIncludeZone(x: Float, y: Float, w: Float, h: Float) {
        if (w < 0.25f && h < 0.25f) return
        val nextIdx = _state.value.overrides.includeZones.size + 1
        val label = context.getString(R.string.map_zone_default_include_label, nextIdx)
        mutateOverrides { cur ->
            val used = cur.includeZones.mapTo(HashSet()) { it.id }
            var seq = nextIdx
            while (String.format(Locale.ROOT, "inc_%03d", seq) in used) seq++
            val zone = MapZone(
                id = String.format(Locale.ROOT, "inc_%03d", seq),
                label = label,
                x = (x * 100f).roundToInt() / 100f,
                y = (y * 100f).roundToInt() / 100f,
                w = (w * 100f).roundToInt() / 100f,
                h = (h * 100f).roundToInt() / 100f,
                tasks = listOf(MapFilterConstants.TASK_WOODCUTTING),
            ).normalized()
            cur.copy(includeZones = cur.includeZones + zone)
        }
    }

    private fun mutateOverrides(transform: (UserMapOverrides) -> UserMapOverrides) {
        val id = _state.value.islandId ?: return
        val next = transform(_state.value.overrides)
        _state.update { cur ->
            val merged = IslandTargetFilter.mergeObjects(cur.rawObjects, next)
            val evaluated = IslandTargetFilter.evaluate(cur.rawObjects, next, completedIds = cur.completedIds)
            cur.copy(overrides = next, mergedObjects = merged, evaluated = evaluated)
        }
        scope.launch {
            saveMutex.withLock {
                runCatching {
                    withContext(Dispatchers.IO) { repository.saveOverrides(id, next) }
                }.onSuccess { saved ->
                    _state.update { cur ->
                        if (cur.islandId == id) cur.copy(overrides = cur.overrides.copy(revision = saved.revision)) else cur
                    }
                }.onFailure { err ->
                    Timber.w(err, "Failed to save quick floating minimap overrides")
                }
            }
        }
    }

    companion object {
        const val MINIMAP_TAG = "maafw_floating_minimap"
        const val CHIP_TAG = "maafw_floating_minimap_chip"
        private const val POLL_INTERVAL_MS = 250L
        private const val FLOATING_PANO_MAX_SIDE_PX = 1024
        private const val EDIT_CHROME_HEIGHT_DP = 104

        /**
         * 硬隔离守卫：仅允许 Shizuku / Root 后端且后台虚拟屏已激活（`displayId > 0`）时开启。
         * 无障碍模式与主屏前台模式一律返回 `false`，彻底避免悬浮窗污染截图。
         */
        fun canEnableFloatingMinimap(backendMode: String, activeVirtualDisplayId: Int): Boolean {
            val normalized = backendMode.trim().lowercase(Locale.ROOT)
            return (normalized == "shizuku" || normalized == "root") && activeVirtualDisplayId > 0
        }
    }
}

@Composable
private fun FloatingMinimapContent(
    state: FloatingMinimapState,
    onSelectMode: (FloatingMinimapMode) -> Unit,
    onSelectQuickTool: (FloatingQuickTool) -> Unit,
    onSelectSize: (FloatingMinimapSize) -> Unit,
    onOpacityChange: (Float) -> Unit,
    onTapNode: (String) -> Unit,
    onCommitIncludeZone: (Float, Float, Float, Float) -> Unit,
    onExpand: () -> Unit,
    onClose: () -> Unit,
) {
    val isEdit = state.mode == FloatingMinimapMode.QUICK_EDIT
    val shape = RoundedCornerShape(12.dp)
    val viewport = rememberIslandMapViewportState(initialZoom = if (isEdit) 1f else 1.8f)

    Surface(
        modifier = Modifier
            .width(state.size.sizeDp.dp)
            .alpha(if (isEdit) state.opacity.coerceAtLeast(0.65f) else state.opacity),
        shape = shape,
        color = MaterialTheme.colorScheme.surface.copy(alpha = if (isEdit) 0.94f else 0.45f),
        border = BorderStroke(
            width = if (isEdit) 1.5.dp else 1.dp,
            color = if (isEdit) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outline.copy(alpha = 0.7f),
        ),
    ) {
        Column(modifier = Modifier.fillMaxWidth()) {
            if (isEdit) {
                // 顶部快捷栏：返回运行态 / 展开全屏 / 关闭
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(30.dp)
                        .padding(horizontal = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    Text(
                        text = stringResource(
                            R.string.map_active_counter,
                            state.evaluated.activeIds.size,
                            state.evaluated.totalTrees,
                        ),
                        style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.SemiBold),
                        modifier = Modifier.padding(start = 4.dp),
                    )
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        IconButton(onClick = { onSelectMode(FloatingMinimapMode.RUN) }, modifier = Modifier.size(24.dp)) {
                            Icon(Icons.Outlined.PlayArrow, contentDescription = stringResource(R.string.map_floating_mode_run), modifier = Modifier.size(15.dp))
                        }
                        IconButton(onClick = onExpand, modifier = Modifier.size(24.dp)) {
                            Icon(Icons.Outlined.OpenInFull, contentDescription = stringResource(R.string.map_floating_expand), modifier = Modifier.size(14.dp))
                        }
                        IconButton(onClick = onClose, modifier = Modifier.size(24.dp)) {
                            Icon(Icons.Outlined.Close, contentDescription = stringResource(R.string.common_close), modifier = Modifier.size(14.dp))
                        }
                    }
                }
            }

            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(state.size.sizeDp.dp)
                    .clip(if (isEdit) RoundedCornerShape(0.dp) else shape),
            ) {
                val meta = state.meta
                if (meta != null) {
                    val canvasMode = when {
                        !isEdit -> MapEditMode.BROWSE
                        state.quickTool == FloatingQuickTool.TAP_TOGGLE -> MapEditMode.TAP_TOGGLE
                        state.quickTool == FloatingQuickTool.BOX_INCLUDE -> MapEditMode.BOX_INCLUDE
                        else -> MapEditMode.BROWSE
                    }
                    IslandMapCanvas(
                        meta = meta,
                        mergedObjects = state.mergedObjects,
                        overrides = state.overrides,
                        evaluated = state.evaluated,
                        minimapState = state.minimapState,
                        grid = state.grid,
                        panoramaBitmap = state.panoramaBitmap,
                        layers = MapLayerVisibility(obstacles = false),
                        editMode = canvasMode,
                        cameraMode = if (isEdit) MapCameraMode.OVERVIEW else MapCameraMode.FOLLOW_PLAYER,
                        viewport = viewport,
                        interactive = isEdit && state.quickTool != FloatingQuickTool.DRAG_WINDOW,
                        transparentBackground = !isEdit,
                        showZoneLabels = false,
                        showCompass = true,
                        onTapNode = onTapNode,
                        onCommitIncludeZone = onCommitIncludeZone,
                        modifier = Modifier.fillMaxSize(),
                    )
                }
            }

            if (isEdit) {
                // 快速工具切换（拖动窗口 / 点选树 / 白名单框选）
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(30.dp)
                        .padding(horizontal = 4.dp),
                    horizontalArrangement = Arrangement.spacedBy(3.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    CompactToolButton(
                        selected = state.quickTool == FloatingQuickTool.DRAG_WINDOW,
                        icon = Icons.Outlined.OpenWith,
                        contentDescription = stringResource(R.string.map_floating_drag_window),
                        onClick = { onSelectQuickTool(FloatingQuickTool.DRAG_WINDOW) },
                        modifier = Modifier.weight(1f),
                    )
                    CompactToolButton(
                        selected = state.quickTool == FloatingQuickTool.TAP_TOGGLE,
                        icon = Icons.Outlined.TouchApp,
                        contentDescription = stringResource(R.string.map_floating_quick_tap),
                        onClick = { onSelectQuickTool(FloatingQuickTool.TAP_TOGGLE) },
                        modifier = Modifier.weight(1f),
                    )
                    CompactToolButton(
                        selected = state.quickTool == FloatingQuickTool.BOX_INCLUDE,
                        icon = Icons.Outlined.CropFree,
                        contentDescription = stringResource(R.string.map_floating_quick_box),
                        onClick = { onSelectQuickTool(FloatingQuickTool.BOX_INCLUDE) },
                        modifier = Modifier.weight(1f),
                    )
                }

                // 尺寸档位（S 160 / M 220 / L 280）+ 透明度滑杆（35%..95%）
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(22.dp)
                        .padding(horizontal = 6.dp),
                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    for (sz in FloatingMinimapSize.entries) {
                        val labelRes = when (sz) {
                            FloatingMinimapSize.SMALL -> R.string.map_floating_size_small
                            FloatingMinimapSize.MEDIUM -> R.string.map_floating_size_medium
                            FloatingMinimapSize.LARGE -> R.string.map_floating_size_large
                        }
                        val selected = state.size == sz
                        Surface(
                            onClick = { onSelectSize(sz) },
                            shape = RoundedCornerShape(999.dp),
                            color = if (selected) {
                                MaterialTheme.colorScheme.primaryContainer
                            } else {
                                MaterialTheme.colorScheme.surfaceContainerHigh
                            },
                            modifier = Modifier
                                .weight(1f)
                                .height(20.dp),
                        ) {
                            Box(contentAlignment = Alignment.Center) {
                                Text(
                                    text = stringResource(labelRes),
                                    style = MaterialTheme.typography.labelSmall.copy(
                                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                                    ),
                                    color = if (selected) {
                                        MaterialTheme.colorScheme.onPrimaryContainer
                                    } else {
                                        MaterialTheme.colorScheme.onSurfaceVariant
                                    },
                                )
                            }
                        }
                    }
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(22.dp)
                        .padding(horizontal = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                ) {
                    Text(
                        text = stringResource(R.string.map_floating_opacity, (state.opacity * 100f).roundToInt()),
                        style = MaterialTheme.typography.labelSmall,
                    )
                    Slider(
                        value = state.opacity,
                        onValueChange = onOpacityChange,
                        valueRange = FloatingMinimapState.MIN_OPACITY..FloatingMinimapState.MAX_OPACITY,
                        modifier = Modifier.weight(1f),
                    )
                }
            }
        }
    }
}

@Composable
private fun CompactToolButton(
    selected: Boolean,
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    contentDescription: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    androidx.compose.material3.FilledTonalIconButton(
        onClick = onClick,
        modifier = modifier.height(24.dp),
        colors = if (selected) {
            androidx.compose.material3.IconButtonDefaults.filledTonalIconButtonColors(
                containerColor = MaterialTheme.colorScheme.primary,
                contentColor = MaterialTheme.colorScheme.onPrimary,
            )
        } else {
            androidx.compose.material3.IconButtonDefaults.filledTonalIconButtonColors()
        },
    ) {
        Icon(icon, contentDescription = contentDescription, modifier = Modifier.size(14.dp))
    }
}
