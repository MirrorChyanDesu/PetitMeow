package com.aliothmoon.maafw.ui.calibration

import com.aliothmoon.maafw.calibration.Anchor
import com.aliothmoon.maafw.calibration.AutoCalibrationResult
import com.aliothmoon.maafw.calibration.AutoCornerCalibrator
import com.aliothmoon.maafw.calibration.CalibrationCatalog
import com.aliothmoon.maafw.calibration.CalibrationProfile
import com.aliothmoon.maafw.calibration.CalibrationStorage
import com.aliothmoon.maafw.calibration.CaptureMode
import com.aliothmoon.maafw.calibration.CoordMath
import com.aliothmoon.maafw.calibration.PixelPoint
import com.aliothmoon.maafw.calibration.PixelRect
import com.aliothmoon.maafw.calibration.SafeInsetsPx
import com.aliothmoon.maafw.calibration.SlotKind
import com.aliothmoon.maafw.calibration.SlotModule
import com.aliothmoon.maafw.ui.components.MaaButton
import com.aliothmoon.maafw.ui.components.MaaOutlinedButton

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.AutoFixHigh
import androidx.compose.material.icons.outlined.CameraAlt
import androidx.compose.material.icons.outlined.CenterFocusWeak
import androidx.compose.material.icons.outlined.ContentCut
import androidx.compose.material.icons.outlined.FileDownload
import androidx.compose.material.icons.outlined.FileUpload
import androidx.compose.material.icons.outlined.PhotoLibrary
import androidx.compose.material.icons.outlined.Save
import androidx.compose.material.icons.outlined.Timer
import androidx.compose.material.icons.outlined.BurstMode
import androidx.compose.material.icons.outlined.Visibility
import androidx.compose.material.icons.outlined.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.aliothmoon.maafw.R
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.serialization.ExperimentalSerializationApi
import kotlinx.serialization.json.Json
import java.io.File
import java.util.Locale
import kotlin.math.roundToInt

/**
 * 全屏横屏实机框选 / 采图校准界面。
 * 左侧为冻结帧交互画布（支持双指缩放、单指平移、点位准星与 ROI 四角拖拽）；
 * 右侧为可收起侧栏（3 种抓拍/选图、多帧切换、分类筛选 Chip、18 points + 33 rois 槽位列表、锚点、保存/裁剪/导入导出）。
 */
@Composable
fun CalibrationScreen(
    piRoot: File,
    initialFrames: List<File>,
    detectedInsets: SafeInsetsPx,
    onCapture: suspend (CaptureMode, (Int) -> Unit) -> List<File>,
    onPickImage: () -> Unit,
    onExportZip: () -> Unit,
    onImportZip: () -> Unit,
    onMessage: (String) -> Unit,
    onClose: () -> Unit,
    reloadProfileToken: Int,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    var frames by remember(initialFrames) { mutableStateOf(initialFrames) }
    var frameIndex by remember { mutableIntStateOf(0) }
    var activeBitmap by remember { mutableStateOf<Bitmap?>(null) }
    var useSafeInsets by remember {
        mutableStateOf(
            detectedInsets.left > 0 || detectedInsets.top > 0 || detectedInsets.right > 0 || detectedInsets.bottom > 0,
        )
    }
    val effectiveInsets = if (useSafeInsets) detectedInsets else SafeInsetsPx()

    var profile by remember { mutableStateOf(CalibrationProfile()) }
    var selectedSlot by remember { mutableStateOf(CalibrationCatalog.pointSlots.first()) }
    var moduleFilter by remember { mutableStateOf<SlotModule?>(null) }
    var panelVisible by remember { mutableStateOf(true) }
    var resetZoomToken by remember { mutableIntStateOf(0) }
    var countdownSeconds by remember { mutableIntStateOf(0) }
    var busyCapturing by remember { mutableStateOf(false) }
    var busyAutoCal by remember { mutableStateOf(false) }
    var autoCalPreview by remember { mutableStateOf<AutoCalibrationResult?>(null) }
    var cropDialogVisible by remember { mutableStateOf(false) }
    var cropRelPath by remember { mutableStateOf("") }

    val currentFrameFile = frames.getOrNull(frameIndex.coerceIn(0, (frames.size - 1).coerceAtLeast(0)))

    // 加载当前选中帧并回收上一张 Bitmap
    LaunchedEffect(currentFrameFile) {
        val loaded = withContext(Dispatchers.IO) {
            currentFrameFile?.takeIf { it.isFile }?.let { BitmapFactory.decodeFile(it.absolutePath) }
        }
        val prev = activeBitmap
        activeBitmap = loaded
        if (prev != null && prev !== loaded) prev.recycle()
    }
    DisposableEffect(Unit) {
        onDispose {
            activeBitmap?.recycle()
            activeBitmap = null
        }
    }

    val frameW = activeBitmap?.width ?: 1280
    val frameH = activeBitmap?.height ?: 720

    // 帧尺寸变化或外部导入校准包后重新加载对应分辨率的 Profile
    LaunchedEffect(frameW, frameH, reloadProfileToken) {
        profile = withContext(Dispatchers.IO) {
            CalibrationStorage.loadProfile(piRoot, frameW, frameH)
        }
    }

    val currentPointSpec = profile.points[selectedSlot.key]
    val currentRoiSpec = profile.rois[selectedSlot.key]
    val currentAnchor = when (selectedSlot.kind) {
        SlotKind.POINT -> Anchor.fromWire(currentPointSpec?.anchor ?: selectedSlot.defaultAnchor.wire)
        SlotKind.ROI -> Anchor.fromWire(currentRoiSpec?.anchor ?: selectedSlot.defaultAnchor.wire)
    }

    val currentPixelPoint = if (selectedSlot.kind == SlotKind.POINT) {
        currentPointSpec?.let { CoordMath.pointToPixel(it, frameW, frameH, effectiveInsets) }
            ?: PixelPoint(frameW / 2, frameH / 2)
    } else {
        null
    }

    val currentPixelRoi = if (selectedSlot.kind == SlotKind.ROI) {
        currentRoiSpec?.let { CoordMath.roiToPixel(it, frameW, frameH, effectiveInsets) }
            ?: PixelRect(frameW / 4, frameH / 4, frameW / 4, frameH / 4)
    } else {
        null
    }

    fun triggerCapture(mode: CaptureMode) {
        if (busyCapturing) return
        busyCapturing = true
        scope.launch {
            try {
                val captured = onCapture(mode) { sec -> countdownSeconds = sec }
                if (captured.isNotEmpty()) {
                    frames = captured
                    frameIndex = 0
                    resetZoomToken++
                    onMessage(context.getString(R.string.cal_msg_captured, captured.size))
                } else {
                    onMessage(context.getString(R.string.cal_msg_capture_empty))
                }
            } finally {
                countdownSeconds = 0
                busyCapturing = false
            }
        }
    }

    Box(modifier = Modifier.fillMaxSize().background(Color(0xFF101216))) {
        Row(modifier = Modifier.fillMaxSize()) {
            // ── 左侧冻结画布 ──
            Box(modifier = Modifier.weight(1f).fillMaxHeight()) {
                val bmp = activeBitmap
                val imgBitmap = remember(bmp) { bmp?.asImageBitmap() }
                if (imgBitmap != null) {
                    CalibrationCanvas(
                        bitmap = imgBitmap,
                        slotKind = selectedSlot.kind,
                        point = currentPixelPoint,
                        roi = currentPixelRoi,
                        safeInsets = effectiveInsets,
                        onPointChange = { pt ->
                            val spec = CoordMath.pixelToPoint(
                                pt.x.toDouble(),
                                pt.y.toDouble(),
                                currentAnchor,
                                frameW,
                                frameH,
                                effectiveInsets,
                            )
                            profile = profile.copy(points = profile.points + (selectedSlot.key to spec))
                        },
                        onRoiChange = { rect ->
                            val spec = CoordMath.pixelToRoi(
                                rect,
                                currentAnchor,
                                frameW,
                                frameH,
                                effectiveInsets,
                            )
                            profile = profile.copy(rois = profile.rois + (selectedSlot.key to spec))
                        },
                        resetZoomToken = resetZoomToken,
                    )
                } else {
                    Column(
                        modifier = Modifier.align(Alignment.Center).padding(24.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.cal_no_frame_hint),
                            color = Color.White,
                            style = MaterialTheme.typography.titleMedium,
                        )
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            MaaButton(onClick = { triggerCapture(CaptureMode.IMMEDIATE) }, enabled = !busyCapturing) {
                                Text(stringResource(R.string.cal_capture_now))
                            }
                            MaaOutlinedButton(onClick = { triggerCapture(CaptureMode.COUNTDOWN_3S) }, enabled = !busyCapturing) {
                                Text(stringResource(R.string.cal_capture_3s))
                            }
                            MaaOutlinedButton(onClick = { triggerCapture(CaptureMode.BURST_5) }, enabled = !busyCapturing) {
                                Text(stringResource(R.string.cal_capture_burst))
                            }
                            MaaOutlinedButton(onClick = onPickImage) {
                                Text(stringResource(R.string.cal_pick_image))
                            }
                        }
                    }
                }

                // 顶部悬浮操作条
                Surface(
                    color = Color(0xBB181A20),
                    shape = RoundedCornerShape(12.dp),
                    modifier = Modifier.align(Alignment.TopStart).padding(10.dp),
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(4.dp),
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
                    ) {
                        IconButton(onClick = onClose, modifier = Modifier.size(34.dp)) {
                            Icon(Icons.AutoMirrored.Outlined.ArrowBack, contentDescription = stringResource(R.string.common_back), tint = Color.White)
                        }
                        Text(
                            text = "${stringResource(selectedSlot.labelRes)} (${frameW}x${frameH})",
                            color = Color.White,
                            style = MaterialTheme.typography.labelLarge,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        IconButton(onClick = { resetZoomToken++ }, modifier = Modifier.size(34.dp)) {
                            Icon(Icons.Outlined.CenterFocusWeak, contentDescription = stringResource(R.string.cal_reset_zoom), tint = Color.White)
                        }
                        IconButton(onClick = { panelVisible = !panelVisible }, modifier = Modifier.size(34.dp)) {
                            Icon(
                                if (panelVisible) Icons.Outlined.VisibilityOff else Icons.Outlined.Visibility,
                                contentDescription = stringResource(R.string.cal_toggle_panel),
                                tint = Color.White,
                            )
                        }
                    }
                }

                // 底部坐标读数 & 连拍多帧切换条
                Surface(
                    color = Color(0xBB181A20),
                    shape = RoundedCornerShape(10.dp),
                    modifier = Modifier.align(Alignment.BottomStart).padding(10.dp),
                ) {
                    Column(modifier = Modifier.padding(horizontal = 10.dp, vertical = 6.dp)) {
                        val coordLine = when (selectedSlot.kind) {
                            SlotKind.POINT -> {
                                val pt = currentPixelPoint
                                val sp = currentPointSpec
                                if (pt != null && sp != null) {
                                    String.format(
                                        Locale.ROOT,
                                        "px=(%d,%d)  %s=(%.2f, %.2f)",
                                        pt.x, pt.y, sp.anchor, sp.dx, sp.dy,
                                    )
                                } else {
                                    "px=(${pt?.x ?: 0},${pt?.y ?: 0})"
                                }
                            }
                            SlotKind.ROI -> {
                                val r = currentPixelRoi
                                val sp = currentRoiSpec
                                if (r != null && sp != null) {
                                    String.format(
                                        Locale.ROOT,
                                        "px=[%d,%d %dx%d]  %s=[%.1f,%.1f %.1fx%.1f]",
                                        r.x, r.y, r.w, r.h, sp.anchor, sp.x, sp.y, sp.w, sp.h,
                                    )
                                } else {
                                    "px=[${r?.x ?: 0},${r?.y ?: 0} ${r?.w ?: 0}x${r?.h ?: 0}]"
                                }
                            }
                        }
                        Text(text = coordLine, color = Color(0xFF90CAF9), style = MaterialTheme.typography.labelSmall)

                        if (frames.size > 1) {
                            Spacer(Modifier.height(4.dp))
                            Row(
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                                modifier = Modifier.horizontalScroll(rememberScrollState()),
                            ) {
                                frames.indices.forEach { idx ->
                                    val selected = idx == frameIndex
                                    Box(
                                        modifier = Modifier
                                            .clip(RoundedCornerShape(6.dp))
                                            .background(if (selected) MaterialTheme.colorScheme.primary else Color(0xFF2B2F3A))
                                            .clickable { frameIndex = idx }
                                            .padding(horizontal = 8.dp, vertical = 3.dp),
                                    ) {
                                        Text(
                                            text = "${idx + 1}/${frames.size}",
                                            color = if (selected) MaterialTheme.colorScheme.onPrimary else Color.White,
                                            style = MaterialTheme.typography.labelSmall,
                                        )
                                    }
                                }
                            }
                        }
                    }
                }

                // 3 秒倒计时遮罩
                if (countdownSeconds > 0) {
                    Box(
                        modifier = Modifier.fillMaxSize().background(Color(0x66000000)),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            text = countdownSeconds.toString(),
                            color = Color.White,
                            style = MaterialTheme.typography.displayLarge,
                            fontWeight = FontWeight.Bold,
                        )
                    }
                }
            }

            // ── 右侧校准控制栏 ──
            if (panelVisible) {
                Surface(
                    modifier = Modifier.width(300.dp).fillMaxHeight(),
                    color = MaterialTheme.colorScheme.surface,
                    tonalElevation = 2.dp,
                ) {
                    Column(
                        modifier = Modifier.fillMaxSize().padding(10.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        // 抓拍工具行（立即 / 3s / 连拍5帧 / 选图）
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            IconButton(onClick = { triggerCapture(CaptureMode.IMMEDIATE) }, enabled = !busyCapturing) {
                                Icon(Icons.Outlined.CameraAlt, contentDescription = stringResource(R.string.cal_capture_now))
                            }
                            IconButton(onClick = { triggerCapture(CaptureMode.COUNTDOWN_3S) }, enabled = !busyCapturing) {
                                Icon(Icons.Outlined.Timer, contentDescription = stringResource(R.string.cal_capture_3s))
                            }
                            IconButton(onClick = { triggerCapture(CaptureMode.BURST_5) }, enabled = !busyCapturing) {
                                Icon(Icons.Outlined.BurstMode, contentDescription = stringResource(R.string.cal_capture_burst))
                            }
                            IconButton(onClick = onPickImage) {
                                Icon(Icons.Outlined.PhotoLibrary, contentDescription = stringResource(R.string.cal_pick_image))
                            }
                            IconButton(onClick = onExportZip) {
                                Icon(Icons.Outlined.FileUpload, contentDescription = stringResource(R.string.cal_export_zip))
                            }
                            IconButton(onClick = onImportZip) {
                                Icon(Icons.Outlined.FileDownload, contentDescription = stringResource(R.string.cal_import_zip))
                            }
                        }

                        // 一键四角 HUD 自动校准：拷贝当前冻结帧防切帧/销毁竞态，预览确认后再应用并保存
                        MaaOutlinedButton(
                            onClick = {
                                val bmp = activeBitmap ?: return@MaaOutlinedButton
                                if (busyAutoCal || busyCapturing || bmp.isRecycled) return@MaaOutlinedButton
                                busyAutoCal = true
                                scope.launch {
                                    try {
                                        val snapshot = runCatching {
                                            bmp.copy(Bitmap.Config.ARGB_8888, false)
                                        }.getOrNull()
                                        val analyzed = withContext(Dispatchers.Default) {
                                            if (snapshot == null) {
                                                Result.failure(IllegalStateException("Failed to snapshot active frame"))
                                            } else {
                                                try {
                                                    val baseline = loadBaselineProfileForAutoCal(piRoot, profile)
                                                    runCatching {
                                                        AutoCornerCalibrator.analyzeFrame(
                                                            width = snapshot.width,
                                                            height = snapshot.height,
                                                            bitmap = snapshot,
                                                            baseProfile = baseline,
                                                        )
                                                    }
                                                } finally {
                                                    snapshot.recycle()
                                                }
                                            }
                                        }
                                        analyzed.fold(
                                            onSuccess = { autoCalPreview = it },
                                            onFailure = { e ->
                                                onMessage(context.getString(R.string.cal_msg_error, e.message.orEmpty()))
                                            },
                                        )
                                    } finally {
                                        busyAutoCal = false
                                    }
                                }
                            },
                            enabled = activeBitmap != null && !busyCapturing && !busyAutoCal,
                            modifier = Modifier.fillMaxWidth(),
                        ) {
                            Icon(Icons.Outlined.AutoFixHigh, contentDescription = null, modifier = Modifier.size(16.dp))
                            Spacer(Modifier.width(6.dp))
                            Text(
                                text = stringResource(
                                    if (busyAutoCal) R.string.cal_auto_running else R.string.cal_auto_button,
                                ),
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                style = MaterialTheme.typography.labelSmall,
                            )
                        }

                        // 安全区开关
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            Text(
                                text = stringResource(
                                    R.string.cal_safe_insets_toggle,
                                    effectiveInsets.left,
                                    effectiveInsets.top,
                                    effectiveInsets.right,
                                    effectiveInsets.bottom,
                                ),
                                style = MaterialTheme.typography.labelSmall,
                                modifier = Modifier.weight(1f),
                            )
                            Switch(checked = useSafeInsets, onCheckedChange = { useSafeInsets = it })
                        }

                        // 九宫格锚点快选
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            Anchor.entries.forEach { anchor ->
                                FilterChip(
                                    selected = currentAnchor == anchor,
                                    onClick = {
                                        when (selectedSlot.kind) {
                                            SlotKind.POINT -> {
                                                val pt = currentPixelPoint ?: return@FilterChip
                                                val spec = CoordMath.pixelToPoint(
                                                    pt.x.toDouble(), pt.y.toDouble(), anchor, frameW, frameH, effectiveInsets,
                                                )
                                                profile = profile.copy(points = profile.points + (selectedSlot.key to spec))
                                            }
                                            SlotKind.ROI -> {
                                                val r = currentPixelRoi ?: return@FilterChip
                                                val spec = CoordMath.pixelToRoi(
                                                    r, anchor, frameW, frameH, effectiveInsets,
                                                )
                                                profile = profile.copy(rois = profile.rois + (selectedSlot.key to spec))
                                            }
                                        }
                                    },
                                    label = { Text(anchor.wire, style = MaterialTheme.typography.labelSmall) },
                                )
                            }
                        }

                        // 分类筛选 Chips（带各分组槽位计数，便于横屏在 51 个槽位中快速定位）
                        val moduleCounts = remember {
                            CalibrationCatalog.allSlots.groupingBy { it.module }.eachCount()
                        }
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            FilterChip(
                                selected = moduleFilter == null,
                                onClick = { moduleFilter = null },
                                label = {
                                    Text(
                                        text = "${stringResource(R.string.cal_mod_all)} (${CalibrationCatalog.allSlots.size})",
                                        style = MaterialTheme.typography.labelSmall,
                                        maxLines = 1,
                                    )
                                },
                            )
                            SlotModule.entries.forEach { mod ->
                                val count = moduleCounts[mod] ?: 0
                                FilterChip(
                                    selected = moduleFilter == mod,
                                    onClick = { moduleFilter = mod },
                                    label = {
                                        Text(
                                            text = "${stringResource(mod.labelRes)} ($count)",
                                            style = MaterialTheme.typography.labelSmall,
                                            maxLines = 1,
                                        )
                                    },
                                )
                            }
                        }

                        HorizontalDivider()

                        // 槽位列表（18 points + 33 rois）
                        val filtered = remember(moduleFilter) {
                            CalibrationCatalog.allSlots.filter { moduleFilter == null || it.module == moduleFilter }
                        }
                        LazyColumn(
                            modifier = Modifier.weight(1f).fillMaxWidth(),
                            verticalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            items(filtered, key = { "${it.kind}_${it.key}" }) { slot ->
                                val isSelected = slot.key == selectedSlot.key && slot.kind == selectedSlot.kind
                                val hasData = when (slot.kind) {
                                    SlotKind.POINT -> slot.key in profile.points
                                    SlotKind.ROI -> slot.key in profile.rois
                                }
                                Row(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .clip(RoundedCornerShape(8.dp))
                                        .background(
                                            if (isSelected) MaterialTheme.colorScheme.primaryContainer
                                            else MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.45f),
                                        )
                                        .border(
                                            width = if (isSelected) 1.5.dp else 0.dp,
                                            color = if (isSelected) MaterialTheme.colorScheme.primary else Color.Transparent,
                                            shape = RoundedCornerShape(8.dp),
                                        )
                                        .clickable { selectedSlot = slot }
                                        .padding(horizontal = 8.dp, vertical = 6.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = Arrangement.SpaceBetween,
                                ) {
                                    Column(modifier = Modifier.weight(1f)) {
                                        Text(
                                            text = stringResource(slot.labelRes),
                                            style = MaterialTheme.typography.bodySmall,
                                            fontWeight = if (isSelected) FontWeight.SemiBold else FontWeight.Normal,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                        Text(
                                            text = "${if (slot.kind == SlotKind.POINT) "PT" else "ROI"} · ${stringResource(slot.module.labelRes)} · ${slot.key}",
                                            style = MaterialTheme.typography.labelSmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                    }
                                    if (hasData) {
                                        Text(
                                            text = "✓",
                                            color = MaterialTheme.colorScheme.primary,
                                            style = MaterialTheme.typography.labelMedium,
                                            fontWeight = FontWeight.Bold,
                                        )
                                    }
                                }
                            }
                        }

                        HorizontalDivider()

                        // 保存 Profile 与裁剪模板 PNG
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            if (selectedSlot.kind == SlotKind.ROI && activeBitmap != null && currentPixelRoi != null) {
                                MaaOutlinedButton(
                                    onClick = {
                                        cropRelPath = selectedSlot.defaultTemplateRelPath.ifBlank { "${selectedSlot.key}.png" }
                                        cropDialogVisible = true
                                    },
                                    modifier = Modifier.weight(1f),
                                ) {
                                    Icon(Icons.Outlined.ContentCut, contentDescription = null, modifier = Modifier.size(16.dp))
                                    Spacer(Modifier.width(4.dp))
                                    Text(stringResource(R.string.cal_crop_template), maxLines = 1, style = MaterialTheme.typography.labelSmall)
                                }
                            }
                            MaaButton(
                                onClick = {
                                    scope.launch {
                                        val saved = withContext(Dispatchers.IO) {
                                            runCatching { CalibrationStorage.saveProfile(piRoot, frameW, frameH, profile) }
                                        }
                                        saved.fold(
                                            onSuccess = { f -> onMessage(context.getString(R.string.cal_msg_saved, f.name)) },
                                            onFailure = { e -> onMessage(context.getString(R.string.cal_msg_error, e.message.orEmpty())) },
                                        )
                                    }
                                },
                                modifier = Modifier.weight(1f),
                            ) {
                                Icon(Icons.Outlined.Save, contentDescription = null, modifier = Modifier.size(16.dp))
                                Spacer(Modifier.width(4.dp))
                                Text(stringResource(R.string.common_save), maxLines = 1, style = MaterialTheme.typography.labelSmall)
                            }
                        }
                    }
                }
            }
        }
    }

    if (cropDialogVisible) {
        val bmp = activeBitmap
        val rect = currentPixelRoi
        AlertDialog(
            onDismissRequest = { cropDialogVisible = false },
            title = { Text(stringResource(R.string.cal_crop_dialog_title)) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        text = stringResource(R.string.cal_crop_dialog_hint),
                        style = MaterialTheme.typography.bodySmall,
                    )
                    OutlinedTextField(
                        value = cropRelPath,
                        onValueChange = { cropRelPath = it },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        cropDialogVisible = false
                        if (bmp != null && rect != null) {
                            scope.launch {
                                val res = withContext(Dispatchers.IO) {
                                    runCatching { CalibrationStorage.saveCroppedTemplate(piRoot, bmp, rect, cropRelPath) }
                                }
                                res.fold(
                                    onSuccess = { f -> onMessage(context.getString(R.string.cal_msg_template_saved, f.name)) },
                                    onFailure = { e -> onMessage(context.getString(R.string.cal_msg_error, e.message.orEmpty())) },
                                )
                            }
                        }
                    },
                ) {
                    Text(stringResource(R.string.common_save))
                }
            },
            dismissButton = {
                TextButton(onClick = { cropDialogVisible = false }) {
                    Text(stringResource(R.string.dialog_cancel))
                }
            },
        )
    }

    autoCalPreview?.let { preview ->
        val confidencePct = (preview.confidence * 100.0).roundToInt().coerceIn(0, 100)
        val scaleText = String.format(Locale.ROOT, "%.4f", preview.uiScale)
        val residualText = String.format(Locale.ROOT, "%.2f", preview.rmsResidualPx)
        val lowConfidence = preview.landmarks.size < 2 || preview.confidence < 0.5
        AlertDialog(
            onDismissRequest = { autoCalPreview = null },
            title = { Text(stringResource(R.string.cal_auto_dialog_title)) },
            text = {
                Column(
                    modifier = Modifier.verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Text(
                        text = stringResource(R.string.cal_auto_dialog_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    HorizontalDivider()
                    Text(
                        text = stringResource(R.string.cal_auto_metric_scale, scaleText),
                        style = MaterialTheme.typography.bodyMedium,
                        fontWeight = FontWeight.Medium,
                    )
                    Text(
                        text = stringResource(
                            R.string.cal_auto_metric_insets,
                            preview.insetLeftPx,
                            preview.insetRightPx,
                        ),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                    Text(
                        text = stringResource(
                            R.string.cal_auto_metric_confidence,
                            confidencePct,
                            preview.landmarks.size,
                        ),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                    Text(
                        text = stringResource(R.string.cal_auto_metric_residual, residualText),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                    if (preview.residualsPx.isNotEmpty()) {
                        val detail = preview.residualsPx.entries.joinToString(" · ") { (slot, err) ->
                            String.format(Locale.ROOT, "%s: %.2f px", slot, err)
                        }
                        Text(
                            text = detail,
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    if (lowConfidence) {
                        Text(
                            text = stringResource(R.string.cal_auto_low_confidence),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                }
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        autoCalPreview = null
                        // AutoCornerCalibrator 已将安全边距反算进零 inset MatchHeight 偏移，关闭额外安全区防双重偏移
                        useSafeInsets = false
                        profile = preview.profile
                        scope.launch {
                            val saved = withContext(Dispatchers.IO) {
                                runCatching {
                                    CalibrationStorage.saveProfile(
                                        piRoot,
                                        preview.frameWidth,
                                        preview.frameHeight,
                                        preview.profile,
                                    )
                                }
                            }
                            saved.fold(
                                onSuccess = { f ->
                                    onMessage(context.getString(R.string.cal_auto_msg_applied, f.name))
                                },
                                onFailure = { e ->
                                    onMessage(context.getString(R.string.cal_msg_error, e.message.orEmpty()))
                                },
                            )
                        }
                    },
                ) {
                    Text(stringResource(R.string.cal_auto_apply_save))
                }
            },
            dismissButton = {
                TextButton(onClick = { autoCalPreview = null }) {
                    Text(stringResource(R.string.dialog_cancel))
                }
            },
        )
    }
}

@OptIn(ExperimentalSerializationApi::class)
private val autoCalBaselineJson = Json {
    ignoreUnknownKeys = true
    allowComments = true
    allowTrailingComma = true
}

/** 优先读取原始 1280x720 `default_anchors.json` 作为重投影基线，保证重复执行四角自动校准幂等不叠加偏移 */
private fun loadBaselineProfileForAutoCal(
    piRoot: File,
    fallback: CalibrationProfile,
): CalibrationProfile {
    val preset = File(piRoot, "resource/presets/default_anchors.json")
    if (preset.isFile) {
        val parsed = runCatching {
            autoCalBaselineJson.decodeFromString(
                CalibrationProfile.serializer(),
                preset.readText(Charsets.UTF_8),
            )
        }.getOrNull()
        if (parsed != null && (parsed.points.isNotEmpty() || parsed.rois.isNotEmpty())) {
            return parsed
        }
    }
    return fallback
}
