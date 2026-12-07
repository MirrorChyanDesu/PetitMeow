package com.aliothmoon.maafw.map

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.calculateCentroid
import androidx.compose.foundation.gestures.calculatePan
import androidx.compose.foundation.gestures.calculateZoom
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Lock
import androidx.compose.material.icons.outlined.Map
import androidx.compose.material.icons.outlined.PictureInPictureAlt
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChanged
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalViewConfiguration
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.TextMeasurer
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.overlay.FloatingMinimapController
import com.aliothmoon.maafw.theme.MaaDesignTokens
import com.aliothmoon.maafw.theme.MaaIcons
import java.util.Locale
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

const val MAP_MIN_ZOOM = 0.6f
const val MAP_MAX_ZOOM = 6.0f

/** 画布相机状态，便于外部按钮（+/-、总览、跟随）与手势同步控制。 */
class IslandMapViewportState(
    initialZoom: Float = 1f,
) {
    var zoom by mutableFloatStateOf(initialZoom.coerceIn(MAP_MIN_ZOOM, MAP_MAX_ZOOM))
    var pan by mutableStateOf(Offset.Zero)

    fun zoomBy(factor: Float) {
        zoom = (zoom * factor).coerceIn(MAP_MIN_ZOOM, MAP_MAX_ZOOM)
    }

    fun reset() {
        zoom = 1f
        pan = Offset.Zero
    }
}

@Composable
fun rememberIslandMapViewportState(initialZoom: Float = 1f): IslandMapViewportState =
    remember { IslandMapViewportState(initialZoom) }

/** 地图语义色板（区分亮/暗主题保持高对比度）。 */
private data class MapCanvasPalette(
    val background: Color,
    val gridLine: Color,
    val fruitFill: Color,
    val fruitDot: Color,
    val plainFill: Color,
    val buildingFill: Color,
    val landmarkFill: Color,
    val completedRing: Color,
    val excludedFill: Color,
    val falsePositiveRing: Color,
    val forcedHalo: Color,
    val nodeStroke: Color,
    val includeFill: Color,
    val includeStroke: Color,
    val excludeFill: Color,
    val excludeStroke: Color,
    val blockedCell: Color,
    val walkableCell: Color,
    val gridObstacle: Color,
    val gridJump: Color,
    val tspLine: Color,
    val activePath: Color,
    val targetReticle: Color,
    val playerArrow: Color,
    val playerSigmaFill: Color,
    val playerSigmaStroke: Color,
    val labelBg: Color,
    val labelFg: Color,
)

@Composable
private fun rememberMapCanvasPalette(transparentBackground: Boolean): MapCanvasPalette {
    val dark = isSystemInDarkTheme()
    val scheme = MaterialTheme.colorScheme
    return remember(dark, transparentBackground, scheme.surfaceContainerLowest) {
        if (dark) {
            MapCanvasPalette(
                background = if (transparentBackground) Color(0x55101418) else Color(0xFF141A1D),
                gridLine = Color(0x26FFFFFF),
                fruitFill = Color(0xFFF59E0B),
                fruitDot = Color(0xFFEF4444),
                plainFill = Color(0xFF22C55E),
                buildingFill = Color(0xFF94A3B8),
                landmarkFill = Color(0xFF38BDF8),
                completedRing = Color(0xFF2DD4BF),
                excludedFill = Color(0xFF64748B),
                falsePositiveRing = Color(0xFFFBBF24),
                forcedHalo = Color(0xFFFDE047),
                nodeStroke = Color(0xFF0B1116),
                includeFill = Color(0x3322C55E),
                includeStroke = Color(0xFF4ADE80),
                excludeFill = Color(0x33EF4444),
                excludeStroke = Color(0xFFF87171),
                blockedCell = Color(0x66EF4444),
                walkableCell = Color(0x4D22C55E),
                gridObstacle = Color(0x44334155),
                gridJump = Color(0x38F59E0B),
                tspLine = Color(0x6660A5FA),
                activePath = Color(0xFF38BDF8),
                targetReticle = Color(0xFFFDE047),
                playerArrow = Color(0xFFFF6B1A),
                playerSigmaFill = Color(0x2EFF8C3A),
                playerSigmaStroke = Color(0x99FF9E57),
                labelBg = Color(0xCC0F172A),
                labelFg = Color(0xFFF8FAFC),
            )
        } else {
            MapCanvasPalette(
                background = if (transparentBackground) Color(0x55F1F5F2) else Color(0xFFE9EFEA),
                gridLine = Color(0x1F0F172A),
                fruitFill = Color(0xFFD97706),
                fruitDot = Color(0xFFDC2626),
                plainFill = Color(0xFF16A34A),
                buildingFill = Color(0xFF64748B),
                landmarkFill = Color(0xFF0284C7),
                completedRing = Color(0xFF0D9488),
                excludedFill = Color(0xFF94A3B8),
                falsePositiveRing = Color(0xFFD97706),
                forcedHalo = Color(0xFFEAB308),
                nodeStroke = Color(0xFFFFFFFF),
                includeFill = Color(0x2E16A34A),
                includeStroke = Color(0xFF15803D),
                excludeFill = Color(0x2EDC2626),
                excludeStroke = Color(0xFFB91C1C),
                blockedCell = Color(0x5CE11D48),
                walkableCell = Color(0x4016A34A),
                gridObstacle = Color(0x33475569),
                gridJump = Color(0x33D97706),
                tspLine = Color(0x732563EB),
                activePath = Color(0xFF0284C7),
                targetReticle = Color(0xFFEA580C),
                playerArrow = Color(0xFFFF5F15),
                playerSigmaFill = Color(0x2EFF7A29),
                playerSigmaStroke = Color(0xAAEA580C),
                labelBg = Color(0xD9FFFFFF),
                labelFg = Color(0xFF0F172A),
            )
        }
    }
}

private data class DraftBox(
    val startWorld: Offset,
    val endWorld: Offset,
) {
    fun toZone(): MapZone = MapZone(
        id = "draft",
        x = min(startWorld.x, endWorld.x),
        y = min(startWorld.y, endWorld.y),
        w = abs(endWorld.x - startWorld.x),
        h = abs(endWorld.y - startWorld.y),
    )
}

/**
 * 岛屿地图交互画布：支持双指缩放/平移（全编辑模式可用）、单点切换树状态、长按改种、
 * 白名单/黑名单拖拽框选（含实时树数标签）、添加自定义节点、通行网格笔刷、A* 路线与玩家箭头渲染。
 */
@Composable
fun IslandMapCanvas(
    meta: IslandMeta,
    mergedObjects: List<MapObject>,
    overrides: UserMapOverrides,
    evaluated: EvaluatedTargets,
    minimapState: MinimapStateSnapshot?,
    grid: IslandGridData?,
    panoramaBitmap: Bitmap?,
    layers: MapLayerVisibility,
    editMode: MapEditMode,
    cameraMode: MapCameraMode,
    modifier: Modifier = Modifier,
    viewport: IslandMapViewportState = rememberIslandMapViewportState(),
    interactive: Boolean = true,
    transparentBackground: Boolean = false,
    showZoneLabels: Boolean = true,
    showCompass: Boolean = true,
    onTapNode: (String) -> Unit = {},
    onLongPressNode: (MapObject) -> Unit = {},
    onCommitIncludeZone: (x: Float, y: Float, w: Float, h: Float) -> Unit = { _, _, _, _ -> },
    onCommitExcludeZone: (x: Float, y: Float, w: Float, h: Float) -> Unit = { _, _, _, _ -> },
    onAddCustomNode: (x: Float, y: Float) -> Unit = { _, _ -> },
    onPaintCell: (gx: Int, gy: Int) -> Unit = { _, _ -> },
) {
    val palette = rememberMapCanvasPalette(transparentBackground)
    val textMeasurer = rememberTextMeasurer()
    val density = LocalDensity.current
    val viewConfig = LocalViewConfiguration.current
    val imageBitmap = remember(panoramaBitmap) { panoramaBitmap?.asImageBitmap() }
    val customIds = remember(overrides.customNodes) {
        overrides.customNodes.mapTo(HashSet(overrides.customNodes.size)) { it.id }
    }
    val forceIds = remember(overrides.forceIncludedIds) { overrides.forceIncludedIds.toHashSet() }
    val objectById = remember(mergedObjects) { mergedObjects.associateBy { it.id } }

    var canvasSize by remember { mutableStateOf(IntSize.Zero) }
    var draftBox by remember { mutableStateOf<DraftBox?>(null) }

    val gridW = meta.gridW.coerceAtLeast(1).toFloat()
    val gridH = meta.gridH.coerceAtLeast(1).toFloat()

    // 跟随模式下自动把玩家居中（仍保持北向上）
    LaunchedEffect(cameraMode, minimapState?.playerX, minimapState?.playerY, canvasSize, viewport.zoom) {
        if (cameraMode == MapCameraMode.FOLLOW_PLAYER && minimapState != null && canvasSize.width > 0 && canvasSize.height > 0) {
            val baseScale = computeBaseScale(canvasSize.width.toFloat(), canvasSize.height.toFloat(), gridW, gridH)
            val totalScale = baseScale * viewport.zoom
            val dx = (gridW * 0.5f - minimapState.playerX) * totalScale
            val dy = (gridH * 0.5f - minimapState.playerY) * totalScale
            viewport.pan = Offset(dx, dy)
        }
    }

    val latestEditMode by rememberUpdatedState(editMode)
    val latestObjects by rememberUpdatedState(mergedObjects)
    val latestOnTapNode by rememberUpdatedState(onTapNode)
    val latestOnLongPressNode by rememberUpdatedState(onLongPressNode)
    val latestOnInclude by rememberUpdatedState(onCommitIncludeZone)
    val latestOnExclude by rememberUpdatedState(onCommitExcludeZone)
    val latestOnAddNode by rememberUpdatedState(onAddCustomNode)
    val latestOnPaintCell by rememberUpdatedState(onPaintCell)

    val hitRadiusPx = with(density) { 22.dp.toPx() }
    val touchSlopPx = viewConfig.touchSlop
    val longPressTimeoutMs = viewConfig.longPressTimeoutMillis

    val gestureModifier = if (!interactive) {
        Modifier
    } else {
        Modifier.pointerInput(gridW, gridH, viewport) {
            awaitEachGesture {
                val firstDown = awaitFirstDown(requireUnconsumed = false)
                val downPos = firstDown.position
                val downTime = firstDown.uptimeMillis
                var lastPos = downPos
                var movedBeyondSlop = false
                var isMultiTouch = false
                var longPressTriggered = false
                var lastPaintedCell: Pair<Int, Int>? = null

                fun toWorld(screen: Offset): Offset {
                    val w = size.width.toFloat().coerceAtLeast(1f)
                    val h = size.height.toFloat().coerceAtLeast(1f)
                    val totalScale = computeBaseScale(w, h, gridW, gridH) * viewport.zoom
                    val originX = w * 0.5f + viewport.pan.x - (gridW * 0.5f) * totalScale
                    val originY = h * 0.5f + viewport.pan.y - (gridH * 0.5f) * totalScale
                    return Offset(
                        x = ((screen.x - originX) / totalScale).coerceIn(0f, gridW),
                        y = ((screen.y - originY) / totalScale).coerceIn(0f, gridH),
                    )
                }

                fun toScreen(wx: Float, wy: Float): Offset {
                    val w = size.width.toFloat().coerceAtLeast(1f)
                    val h = size.height.toFloat().coerceAtLeast(1f)
                    val totalScale = computeBaseScale(w, h, gridW, gridH) * viewport.zoom
                    val originX = w * 0.5f + viewport.pan.x - (gridW * 0.5f) * totalScale
                    val originY = h * 0.5f + viewport.pan.y - (gridH * 0.5f) * totalScale
                    return Offset(originX + wx * totalScale, originY + wy * totalScale)
                }

                fun hitTestNode(screen: Offset): MapObject? {
                    var best: MapObject? = null
                    var bestDist = hitRadiusPx
                    for (obj in latestObjects) {
                        val sp = toScreen(obj.x, obj.y)
                        val d = hypot(sp.x - screen.x, sp.y - screen.y)
                        if (d <= bestDist) {
                            bestDist = d
                            best = obj
                        }
                    }
                    return best
                }

                val modeAtDown = latestEditMode
                if (modeAtDown == MapEditMode.BLOCK_BRUSH) {
                    val world = toWorld(downPos)
                    val cell = floor(world.x).toInt() to floor(world.y).toInt()
                    lastPaintedCell = cell
                    latestOnPaintCell(cell.first, cell.second)
                }

                while (true) {
                    val event = awaitPointerEvent()
                    val pressed = event.changes.filter { it.pressed }
                    if (pressed.isEmpty()) break

                    if (pressed.size >= 2) {
                        isMultiTouch = true
                        draftBox = null
                        val zoomChange = event.calculateZoom()
                        val panChange = event.calculatePan()
                        val centroid = event.calculateCentroid(useCurrent = true)
                        val oldZoom = viewport.zoom
                        val newZoom = (oldZoom * zoomChange).coerceIn(MAP_MIN_ZOOM, MAP_MAX_ZOOM)
                        val scaleRatio = if (oldZoom > 0f) newZoom / oldZoom else 1f
                        val center = Offset(size.width * 0.5f, size.height * 0.5f)
                        val pivotOffset = centroid - center
                        viewport.zoom = newZoom
                        viewport.pan = (viewport.pan - pivotOffset) * scaleRatio + pivotOffset + panChange
                        event.changes.forEach { if (it.positionChanged()) it.consume() }
                        continue
                    }

                    if (isMultiTouch) {
                        event.changes.forEach { it.consume() }
                        continue
                    }

                    val change = pressed.first()
                    val delta = change.position - lastPos
                    lastPos = change.position
                    val totalDist = hypot(change.position.x - downPos.x, change.position.y - downPos.y)
                    if (totalDist > touchSlopPx) {
                        movedBeyondSlop = true
                    }

                    when (modeAtDown) {
                        MapEditMode.BROWSE -> {
                            if (movedBeyondSlop) {
                                viewport.pan += delta
                                change.consume()
                            }
                        }

                        MapEditMode.TAP_TOGGLE -> {
                            if (movedBeyondSlop) {
                                viewport.pan += delta
                                change.consume()
                            } else if (!longPressTriggered && change.uptimeMillis - downTime >= longPressTimeoutMs) {
                                val hit = hitTestNode(downPos)
                                if (hit != null) {
                                    longPressTriggered = true
                                    latestOnLongPressNode(hit)
                                    change.consume()
                                }
                            }
                        }

                        MapEditMode.BOX_INCLUDE, MapEditMode.BOX_EXCLUDE -> {
                            if (movedBeyondSlop) {
                                draftBox = DraftBox(toWorld(downPos), toWorld(change.position))
                                change.consume()
                            }
                        }

                        MapEditMode.ADD_NODE -> {
                            if (movedBeyondSlop) {
                                viewport.pan += delta
                                change.consume()
                            }
                        }

                        MapEditMode.BLOCK_BRUSH -> {
                            val world = toWorld(change.position)
                            val cell = floor(world.x).toInt() to floor(world.y).toInt()
                            if (cell != lastPaintedCell) {
                                lastPaintedCell = cell
                                latestOnPaintCell(cell.first, cell.second)
                            }
                            change.consume()
                        }
                    }
                }

                // 抬手收尾
                val finishedDraft = draftBox
                draftBox = null
                if (!isMultiTouch && !longPressTriggered) {
                    when (modeAtDown) {
                        MapEditMode.TAP_TOGGLE -> {
                            if (!movedBeyondSlop) {
                                val hit = hitTestNode(downPos)
                                if (hit != null) {
                                    latestOnTapNode(hit.id)
                                }
                            }
                        }

                        MapEditMode.BOX_INCLUDE -> {
                            if (finishedDraft != null) {
                                val z = finishedDraft.toZone()
                                if (z.w >= 0.25f || z.h >= 0.25f) {
                                    latestOnInclude(z.x, z.y, z.w, z.h)
                                }
                            }
                        }

                        MapEditMode.BOX_EXCLUDE -> {
                            if (finishedDraft != null) {
                                val z = finishedDraft.toZone()
                                if (z.w >= 0.25f || z.h >= 0.25f) {
                                    latestOnExclude(z.x, z.y, z.w, z.h)
                                }
                            }
                        }

                        MapEditMode.ADD_NODE -> {
                            if (!movedBeyondSlop) {
                                val world = toWorld(downPos)
                                latestOnAddNode(world.x, world.y)
                            }
                        }

                        MapEditMode.BROWSE, MapEditMode.BLOCK_BRUSH -> Unit
                    }
                }
            }
        }
    }

    Box(
        modifier = modifier
            .background(palette.background)
            .onSizeChanged { canvasSize = it }
            .then(gestureModifier),
    ) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            if (size.width <= 0f || size.height <= 0f) return@Canvas
            val baseScale = computeBaseScale(size.width, size.height, gridW, gridH)
            val totalScale = baseScale * viewport.zoom
            val originX = size.width * 0.5f + viewport.pan.x - (gridW * 0.5f) * totalScale
            val originY = size.height * 0.5f + viewport.pan.y - (gridH * 0.5f) * totalScale

            fun wx(x: Float) = originX + x * totalScale
            fun wy(y: Float) = originY + y * totalScale

            // 1. 全景底图（按 pano_w/pano_h 与 origin_px 精确映射到 tile 坐标系，避免非整格拉伸错位）
            if (imageBitmap != null) {
                val safeTilePx = meta.tileSizePx.takeIf { it > 0.01f } ?: 32f
                val panoTilesW = if (meta.panoW > 0) meta.panoW / safeTilePx else gridW
                val panoTilesH = if (meta.panoH > 0) meta.panoH / safeTilePx else gridH
                val dstX = wx(-meta.originPxX / safeTilePx).roundToInt()
                val dstY = wy(-meta.originPxY / safeTilePx).roundToInt()
                val dstW = (panoTilesW * totalScale).roundToInt().coerceAtLeast(1)
                val dstH = (panoTilesH * totalScale).roundToInt().coerceAtLeast(1)
                drawImage(
                    image = imageBitmap,
                    dstOffset = IntOffset(dstX, dstY),
                    dstSize = IntSize(dstW, dstH),
                )
            }

            // 2. 轻量 tile 网格线（按缩放自适应步长，避免高密糊成一片）
            val gridStep = when {
                totalScale >= 18f -> 1
                totalScale >= 8f -> 4
                else -> 8
            }
            val rightPx = wx(gridW)
            val bottomPx = wy(gridH)
            var gx = 0
            while (gx <= meta.gridW) {
                val x = wx(gx.toFloat())
                if (x in -1f..(size.width + 1f)) {
                    drawLine(palette.gridLine, Offset(x, max(0f, originY)), Offset(x, min(size.height, bottomPx)), 1f)
                }
                gx += gridStep
            }
            var gy = 0
            while (gy <= meta.gridH) {
                val y = wy(gy.toFloat())
                if (y in -1f..(size.height + 1f)) {
                    drawLine(palette.gridLine, Offset(max(0f, originX), y), Offset(min(size.width, rightPx), y), 1f)
                }
                gy += gridStep
            }

            // 3. 障碍物与用户网格覆写
            if (layers.obstacles) {
                if (grid != null) {
                    val startX = floor((-originX) / totalScale).toInt().coerceIn(0, grid.width - 1)
                    val endX = floor((size.width - originX) / totalScale).toInt().coerceIn(0, grid.width - 1)
                    val startY = floor((-originY) / totalScale).toInt().coerceIn(0, grid.height - 1)
                    val endY = floor((size.height - originY) / totalScale).toInt().coerceIn(0, grid.height - 1)
                    val cellStride = if (totalScale < 3.5f) 2 else 1
                    var cy = startY
                    while (cy <= endY) {
                        var cx = startX
                        while (cx <= endX) {
                            val v = grid.cellAt(cx, cy)
                            // 约定：0/1 为平地，2/3 为跳跃（矮崖/窄河），>=4 为不可通行障碍
                            val cellColor = when {
                                v >= 4 -> palette.gridObstacle
                                v == 2 || v == 3 -> palette.gridJump
                                else -> null
                            }
                            if (cellColor != null) {
                                drawRect(
                                    color = cellColor,
                                    topLeft = Offset(wx(cx.toFloat()), wy(cy.toFloat())),
                                    size = Size(totalScale * cellStride, totalScale * cellStride),
                                )
                            }
                            cx += cellStride
                        }
                        cy += cellStride
                    }
                }
                for (co in overrides.cellOverrides) {
                    val left = wx(co.gx.toFloat())
                    val top = wy(co.gy.toFloat())
                    val cellSz = totalScale.coerceAtLeast(3f)
                    if (co.kind == CellOverrideKind.BLOCKED) {
                        drawRect(palette.blockedCell, Offset(left, top), Size(cellSz, cellSz))
                        drawLine(palette.excludeStroke, Offset(left, top), Offset(left + cellSz, top + cellSz), 1.2f)
                        drawLine(palette.excludeStroke, Offset(left + cellSz, top), Offset(left, top + cellSz), 1.2f)
                    } else {
                        drawRect(palette.walkableCell, Offset(left, top), Size(cellSz, cellSz))
                        drawRect(
                            palette.includeStroke,
                            Offset(left, top),
                            Size(cellSz, cellSz),
                            style = Stroke(width = 1.2f),
                        )
                    }
                }
            }

            // 4. 白名单 / 黑名单框选区域
            if (layers.zones) {
                for (zone in overrides.includeZones) {
                    val norm = zone.normalized()
                    val rect = Rect(wx(norm.x), wy(norm.y), wx(norm.x + norm.w), wy(norm.y + norm.h))
                    val count = IslandTargetFilter.countTreesInZone(mergedObjects, norm)
                    drawZoneRect(
                        rect = rect,
                        fill = palette.includeFill,
                        stroke = palette.includeStroke,
                        dashed = true,
                        hatched = false,
                        label = if (showZoneLabels) {
                            val name = norm.label.ifBlank { norm.id }
                            "$name ($count)"
                        } else {
                            null
                        },
                        textMeasurer = textMeasurer,
                        palette = palette,
                    )
                }
                for (zone in overrides.excludeZones) {
                    val norm = zone.normalized()
                    val rect = Rect(wx(norm.x), wy(norm.y), wx(norm.x + norm.w), wy(norm.y + norm.h))
                    val count = IslandTargetFilter.countTreesInZone(mergedObjects, norm)
                    drawZoneRect(
                        rect = rect,
                        fill = palette.excludeFill,
                        stroke = palette.excludeStroke,
                        dashed = false,
                        hatched = true,
                        label = if (showZoneLabels) {
                            val name = norm.label.ifBlank { norm.id }
                            "$name ($count)"
                        } else {
                            null
                        },
                        textMeasurer = textMeasurer,
                        palette = palette,
                    )
                }
            }

            // 拖拽中的实时预览框
            draftBox?.let { draft ->
                val z = draft.toZone()
                val rect = Rect(wx(z.x), wy(z.y), wx(z.x + z.w), wy(z.y + z.h))
                val isInc = editMode == MapEditMode.BOX_INCLUDE
                val count = IslandTargetFilter.countTreesInZone(mergedObjects, z)
                drawZoneRect(
                    rect = rect,
                    fill = if (isInc) palette.includeFill.copy(alpha = 0.35f) else palette.excludeFill.copy(alpha = 0.35f),
                    stroke = if (isInc) palette.includeStroke else palette.excludeStroke,
                    dashed = isInc,
                    hatched = !isInc,
                    label = String.format(Locale.ROOT, "%.1fx%.1f (%d)", z.w, z.h, count),
                    textMeasurer = textMeasurer,
                    palette = palette,
                )
            }

            // 5. TSP 巡回顺序 & A* 活跃路径
            if (layers.route && minimapState != null) {
                if (minimapState.tspOrder.size >= 2) {
                    val tspPath = Path()
                    var started = false
                    for (id in minimapState.tspOrder) {
                        val obj = objectById[id] ?: continue
                        val pt = Offset(wx(obj.x), wy(obj.y))
                        if (!started) {
                            tspPath.moveTo(pt.x, pt.y)
                            started = true
                        } else {
                            tspPath.lineTo(pt.x, pt.y)
                        }
                    }
                    if (started) {
                        drawPath(
                            path = tspPath,
                            color = palette.tspLine,
                            style = Stroke(
                                width = 2f,
                                pathEffect = PathEffect.dashPathEffect(floatArrayOf(8f, 6f)),
                            ),
                        )
                    }
                }
                if (minimapState.activePath.size >= 2) {
                    val activePath = Path()
                    minimapState.activePath.forEachIndexed { idx, (px, py) ->
                        val pt = Offset(wx(px), wy(py))
                        if (idx == 0) activePath.moveTo(pt.x, pt.y) else activePath.lineTo(pt.x, pt.y)
                    }
                    drawPath(
                        path = activePath,
                        color = palette.activePath,
                        style = Stroke(width = 3.5f, cap = StrokeCap.Round, join = StrokeJoin.Round),
                    )
                }
            }

            // 6. 树木与建筑/地标节点
            val baseRadius = (totalScale * 0.34f).coerceIn(3.5f, 11.5f)
            val activeTargetId = minimapState?.targetId.orEmpty()
            for (obj in mergedObjects) {
                val center = Offset(wx(obj.x), wy(obj.y))
                if (center.x < -20f || center.y < -20f || center.x > size.width + 20f || center.y > size.height + 20f) {
                    continue
                }
                if (!obj.isTree) {
                    if (!layers.obstacles && obj.species == MapSpecies.BUILDING) continue
                    val color = if (obj.species == MapSpecies.LANDMARK) palette.landmarkFill else palette.buildingFill
                    val side = baseRadius * 1.4f
                    drawRoundRect(
                        color = color.copy(alpha = 0.85f),
                        topLeft = Offset(center.x - side * 0.5f, center.y - side * 0.5f),
                        size = Size(side, side),
                        cornerRadius = CornerRadius(3f, 3f),
                    )
                    continue
                }

                val isCompleted = obj.id in evaluated.completedIds
                val isExcludedManual = obj.id in evaluated.excludedManualIds
                val isExcludedByZone = obj.id in evaluated.excludedByZoneIds
                val isFp = obj.id in evaluated.falsePositiveIds
                val isActive = obj.id in evaluated.activeIds
                val isForced = obj.id in forceIds

                if (isCompleted && !layers.completedToday) continue
                if ((isExcludedManual || isExcludedByZone || isFp) && !layers.excluded) continue
                if (isActive && obj.species == MapSpecies.FRUIT && !layers.fruit) continue
                if (isActive && obj.species == MapSpecies.PLAIN && !layers.plain) continue

                when {
                    isCompleted -> {
                        drawCircle(palette.completedRing.copy(alpha = 0.25f), baseRadius, center)
                        drawCircle(palette.completedRing, baseRadius, center, style = Stroke(width = 1.8f))
                    }

                    isExcludedManual -> {
                        drawCircle(palette.excludedFill.copy(alpha = 0.38f), baseRadius * 0.9f, center)
                        val r = baseRadius * 0.55f
                        drawLine(palette.excludeStroke, center + Offset(-r, -r), center + Offset(r, r), 1.8f)
                        drawLine(palette.excludeStroke, center + Offset(r, -r), center + Offset(-r, r), 1.8f)
                    }

                    isFp -> {
                        drawCircle(
                            color = palette.falsePositiveRing,
                            radius = baseRadius * 0.95f,
                            center = center,
                            style = Stroke(width = 1.8f, pathEffect = PathEffect.dashPathEffect(floatArrayOf(4f, 3f))),
                        )
                    }

                    isExcludedByZone -> {
                        drawCircle(palette.excludedFill.copy(alpha = 0.28f), baseRadius * 0.8f, center)
                        drawCircle(
                            palette.excludedFill.copy(alpha = 0.65f),
                            baseRadius * 0.8f,
                            center,
                            style = Stroke(width = 1.1f),
                        )
                    }

                    else -> {
                        val fill = if (obj.species == MapSpecies.FRUIT) palette.fruitFill else palette.plainFill
                        if (isForced) {
                            drawCircle(palette.forcedHalo, baseRadius + 3.2f, center, style = Stroke(width = 2.2f))
                        }
                        drawCircle(fill, baseRadius, center)
                        drawCircle(palette.nodeStroke, baseRadius, center, style = Stroke(width = 1.4f))
                        if (obj.species == MapSpecies.FRUIT) {
                            if (obj.hasFruitNow) {
                                drawCircle(palette.fruitDot, (baseRadius * 0.36f).coerceAtLeast(1.8f), center)
                            } else {
                                // 已摇果但防退化保留为果树：空心内点
                                drawCircle(
                                    palette.nodeStroke,
                                    (baseRadius * 0.36f).coerceAtLeast(1.6f),
                                    center,
                                    style = Stroke(width = 1.2f),
                                )
                            }
                        }
                    }
                }

                if (obj.id in customIds) {
                    val tick = baseRadius + 2.5f
                    drawCircle(palette.landmarkFill, 2.2f, center + Offset(tick * 0.65f, -tick * 0.65f))
                }

                if (obj.id == activeTargetId) {
                    val reticle = baseRadius + 5.5f
                    drawCircle(palette.targetReticle, reticle, center, style = Stroke(width = 2.4f))
                }
            }

            // 7. 玩家实时位姿箭头 + sigma_xy 不确定度圆
            if (layers.player && minimapState != null && minimapState.updatedAtMs > 0L) {
                val pCenter = Offset(wx(minimapState.playerX), wy(minimapState.playerY))
                val sigmaPx = (minimapState.sigmaXy * totalScale).coerceAtLeast(0f)
                if (sigmaPx >= 2f) {
                    drawCircle(palette.playerSigmaFill, sigmaPx, pCenter)
                    drawCircle(
                        palette.playerSigmaStroke,
                        sigmaPx,
                        pCenter,
                        style = Stroke(width = 1.4f, pathEffect = PathEffect.dashPathEffect(floatArrayOf(6f, 4f))),
                    )
                }
                drawPlayerArrow(
                    center = pCenter,
                    yawDeg = minimapState.playerYawDeg,
                    radius = (baseRadius * 1.45f).coerceIn(7f, 15f),
                    fill = palette.playerArrow,
                    stroke = Color.White,
                )
            }
        }

        if (showCompass) {
            Surface(
                modifier = Modifier
                    .align(Alignment.TopStart)
                    .padding(MaaDesignTokens.Spacing.sm),
                shape = CircleShape,
                color = MaterialTheme.colorScheme.surface.copy(alpha = 0.82f),
                tonalElevation = 2.dp,
            ) {
                Text(
                    text = stringResource(R.string.map_compass_north),
                    style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.Bold),
                    color = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.padding(horizontal = 7.dp, vertical = 3.dp),
                )
            }
        }
    }
}

private fun computeBaseScale(canvasW: Float, canvasH: Float, gridW: Float, gridH: Float): Float {
    val safeW = (canvasW * 0.94f).coerceAtLeast(1f)
    val safeH = (canvasH * 0.94f).coerceAtLeast(1f)
    return min(safeW / gridW.coerceAtLeast(1f), safeH / gridH.coerceAtLeast(1f))
}

private fun DrawScope.drawZoneRect(
    rect: Rect,
    fill: Color,
    stroke: Color,
    dashed: Boolean,
    hatched: Boolean,
    label: String?,
    textMeasurer: TextMeasurer,
    palette: MapCanvasPalette,
) {
    val w = rect.width
    val h = rect.height
    if (w < 1f || h < 1f) return
    drawRect(color = fill, topLeft = rect.topLeft, size = rect.size)
    if (hatched && w >= 8f && h >= 8f) {
        clipRect(left = rect.left, top = rect.top, right = rect.right, bottom = rect.bottom) {
            val step = 12f
            var offset = -h
            while (offset < w + h) {
                drawLine(
                    color = stroke.copy(alpha = 0.35f),
                    start = Offset(rect.left + offset, rect.top),
                    end = Offset(rect.left + offset - h, rect.bottom),
                    strokeWidth = 1.2f,
                )
                offset += step
            }
        }
    }
    drawRect(
        color = stroke,
        topLeft = rect.topLeft,
        size = rect.size,
        style = Stroke(
            width = 2.2f,
            pathEffect = if (dashed) PathEffect.dashPathEffect(floatArrayOf(12f, 7f)) else null,
        ),
    )
    if (label != null && w >= 28f && h >= 18f) {
        val measured = textMeasurer.measure(
            text = label,
            style = TextStyle(
                fontSize = 10.sp,
                fontWeight = FontWeight.SemiBold,
                color = palette.labelFg,
            ),
            maxLines = 1,
        )
        val padH = 4f
        val padV = 2f
        val pillW = measured.size.width + padH * 2
        val pillH = measured.size.height + padV * 2
        val lx = rect.left + 4f
        val ly = rect.top + 4f
        drawRoundRect(
            color = palette.labelBg,
            topLeft = Offset(lx, ly),
            size = Size(pillW, pillH),
            cornerRadius = CornerRadius(4f, 4f),
        )
        drawText(measured, topLeft = Offset(lx + padH, ly + padV))
    }
}

private fun DrawScope.drawPlayerArrow(
    center: Offset,
    yawDeg: Float,
    radius: Float,
    fill: Color,
    stroke: Color,
) {
    // 0 deg 朝北（-Y），顺时针递增；与北向上小地图航向直观一致
    val rad = (yawDeg - 90f) * (PI / 180.0)
    val cosA = cos(rad).toFloat()
    val sinA = sin(rad).toFloat()
    fun rot(lx: Float, ly: Float) = Offset(
        x = center.x + lx * cosA - ly * sinA,
        y = center.y + lx * sinA + ly * cosA,
    )
    val tip = rot(radius * 1.15f, 0f)
    val wingL = rot(-radius * 0.85f, -radius * 0.68f)
    val tail = rot(-radius * 0.35f, 0f)
    val wingR = rot(-radius * 0.85f, radius * 0.68f)
    val path = Path().apply {
        moveTo(tip.x, tip.y)
        lineTo(wingL.x, wingL.y)
        lineTo(tail.x, tail.y)
        lineTo(wingR.x, wingR.y)
        close()
    }
    drawPath(path = path, color = fill)
    drawPath(path = path, color = stroke, style = Stroke(width = 2f, join = StrokeJoin.Round))
}

/**
 * 紧凑型实时小地图卡片，供 `TasksScreen` 或实时预览区直接嵌入。
 */
@Composable
fun LiveMinimapCard(
    state: IslandMapUiState,
    backendMode: String,
    activeVirtualDisplayId: Int,
    isFloatingActive: Boolean,
    onOpenEditor: () -> Unit,
    onToggleFloating: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
    mapHeight: Dp = 148.dp,
) {
    val canFloat = FloatingMinimapController.canEnableFloatingMinimap(backendMode, activeVirtualDisplayId)
    val shape = RoundedCornerShape(MaaDesignTokens.CornerRadius.card)
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceContainer,
        tonalElevation = 1.dp,
        border = androidx.compose.foundation.BorderStroke(
            MaaDesignTokens.Separator.thickness,
            MaterialTheme.colorScheme.outline,
        ),
    ) {
        Column(modifier = Modifier.padding(MaaDesignTokens.Spacing.md)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
            ) {
                Icon(
                    imageVector = Icons.Outlined.Map,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(MaaDesignTokens.IconSize.md),
                )
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = state.meta?.displayName?.ifBlank { state.meta.islandId }
                            ?: stringResource(R.string.map_live_card_title),
                        style = MaterialTheme.typography.titleSmall,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    val subtitle = when {
                        state.meta == null -> stringResource(R.string.map_live_card_no_cache)
                        state.minimapState != null && state.minimapState.updatedAtMs > 0L ->
                            stringResource(
                                R.string.map_live_card_pose_meta,
                                state.minimapState.sigmaXy,
                                state.minimapState.wVo,
                            )

                        else -> stringResource(
                            R.string.map_live_card_idle_meta,
                            state.overrides.includeZones.size,
                            state.overrides.revision,
                        )
                    }
                    Text(
                        text = subtitle,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                if (state.meta != null) {
                    Surface(
                        shape = RoundedCornerShape(999.dp),
                        color = MaterialTheme.colorScheme.primaryContainer,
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
            }

            Spacer(modifier = Modifier.height(MaaDesignTokens.Spacing.sm))

            val meta = state.meta
            if (meta != null) {
                val previewCamera = if (state.minimapState != null && state.minimapState.updatedAtMs > 0L) {
                    MapCameraMode.FOLLOW_PLAYER
                } else {
                    MapCameraMode.OVERVIEW
                }
                val previewViewport = rememberIslandMapViewportState(initialZoom = if (previewCamera == MapCameraMode.FOLLOW_PLAYER) 1.6f else 1f)
                IslandMapCanvas(
                    meta = meta,
                    mergedObjects = state.mergedObjects,
                    overrides = state.overrides,
                    evaluated = state.evaluated,
                    minimapState = state.minimapState,
                    grid = state.grid,
                    panoramaBitmap = state.panoramaBitmap,
                    layers = state.layers,
                    editMode = MapEditMode.BROWSE,
                    cameraMode = previewCamera,
                    viewport = previewViewport,
                    interactive = false,
                    showZoneLabels = false,
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(mapHeight)
                        .clip(RoundedCornerShape(MaaDesignTokens.CornerRadius.inner))
                        .border(
                            MaaDesignTokens.Separator.thickness,
                            MaterialTheme.colorScheme.outlineVariant,
                            RoundedCornerShape(MaaDesignTokens.CornerRadius.inner),
                        ),
                )
                Spacer(modifier = Modifier.height(MaaDesignTokens.Spacing.sm))
            }

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(MaaDesignTokens.Spacing.sm),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                FilledTonalButton(
                    onClick = onOpenEditor,
                    modifier = Modifier.weight(1f),
                    contentPadding = ButtonDefaults.ContentPadding,
                ) {
                    Icon(
                        imageVector = MaaIcons.Edit,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                    Spacer(modifier = Modifier.width(6.dp))
                    Text(
                        text = stringResource(R.string.map_action_open_editor),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                FilledTonalButton(
                    onClick = { onToggleFloating(!isFloatingActive) },
                    enabled = canFloat,
                    colors = if (isFloatingActive && canFloat) {
                        ButtonDefaults.filledTonalButtonColors(
                            containerColor = MaterialTheme.colorScheme.primary,
                            contentColor = MaterialTheme.colorScheme.onPrimary,
                        )
                    } else {
                        ButtonDefaults.filledTonalButtonColors()
                    },
                ) {
                    Icon(
                        imageVector = if (canFloat) Icons.Outlined.PictureInPictureAlt else Icons.Outlined.Lock,
                        contentDescription = null,
                        modifier = Modifier.size(MaaDesignTokens.IconSize.sm),
                    )
                    Spacer(modifier = Modifier.width(6.dp))
                    Text(
                        text = stringResource(
                            if (isFloatingActive && canFloat) R.string.map_floating_on else R.string.map_floating_off,
                        ),
                        maxLines = 1,
                    )
                }
            }
        }
    }
}
