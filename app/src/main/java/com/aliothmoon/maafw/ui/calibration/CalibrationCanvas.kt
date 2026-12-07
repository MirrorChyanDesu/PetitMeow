package com.aliothmoon.maafw.ui.calibration

import com.aliothmoon.maafw.calibration.PixelPoint
import com.aliothmoon.maafw.calibration.PixelRect
import com.aliothmoon.maafw.calibration.SafeInsetsPx
import com.aliothmoon.maafw.calibration.SlotKind

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.calculateCentroid
import androidx.compose.foundation.gestures.calculatePan
import androidx.compose.foundation.gestures.calculateZoom
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChanged
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.roundToInt

private enum class DragTarget {
    NONE,
    PAN_CANVAS,
    POINT_CROSSHAIR,
    ROI_MOVE,
    ROI_TOP_LEFT,
    ROI_TOP_RIGHT,
    ROI_BOTTOM_LEFT,
    ROI_BOTTOM_RIGHT,
}

/**
 * 冻结帧交互画布：
 * - 双指捏合缩放（1x–6x）与平移
 * - 单指命中准星时拖动点位；命中 ROI 四角手柄时缩放矩形，命中框内时平移矩形；其余区域单指平移画布
 * - 实时绘制安全区虚框提示与当前所选槽位的高亮准星 / 四角手柄
 */
@Composable
fun CalibrationCanvas(
    bitmap: ImageBitmap,
    slotKind: SlotKind,
    point: PixelPoint?,
    roi: PixelRect?,
    safeInsets: SafeInsetsPx,
    onPointChange: (PixelPoint) -> Unit,
    onRoiChange: (PixelRect) -> Unit,
    resetZoomToken: Int,
    modifier: Modifier = Modifier,
) {
    var viewSize by remember { mutableStateOf(IntSize.Zero) }
    var zoom by remember(resetZoomToken, bitmap) { mutableFloatStateOf(1f) }
    var pan by remember(resetZoomToken, bitmap) { mutableStateOf(Offset.Zero) }

    val latestSlotKind by rememberUpdatedState(slotKind)
    val latestPoint by rememberUpdatedState(point)
    val latestRoi by rememberUpdatedState(roi)
    val latestOnPointChange by rememberUpdatedState(onPointChange)
    val latestOnRoiChange by rememberUpdatedState(onRoiChange)

    val imgW = bitmap.width.coerceAtLeast(1)
    val imgH = bitmap.height.coerceAtLeast(1)

    fun fitParams(): Triple<Float, Float, Float> {
        if (viewSize.width <= 0 || viewSize.height <= 0) return Triple(1f, 0f, 0f)
        val baseScale = min(viewSize.width.toFloat() / imgW, viewSize.height.toFloat() / imgH)
        val totalScale = baseScale * zoom
        val drawW = imgW * totalScale
        val drawH = imgH * totalScale
        val originX = (viewSize.width - drawW) * 0.5f + pan.x
        val originY = (viewSize.height - drawH) * 0.5f + pan.y
        return Triple(totalScale, originX, originY)
    }

    Box(
        modifier = modifier
            .fillMaxSize()
            .background(Color(0xFF101216))
            .onSizeChanged { viewSize = it }
            .pointerInput(bitmap) {
                awaitEachGesture {
                    val firstDown = awaitFirstDown(requireUnconsumed = false)
                    val (scale0, ox0, oy0) = fitParams()
                    val downPos = firstDown.position
                    val hitRadiusPx = 44f
                    var target = when (latestSlotKind) {
                        SlotKind.POINT -> {
                            val pt = latestPoint
                            if (pt != null) {
                                val sx = ox0 + pt.x * scale0
                                val sy = oy0 + pt.y * scale0
                                if (hypot(downPos.x - sx, downPos.y - sy) <= hitRadiusPx) {
                                    DragTarget.POINT_CROSSHAIR
                                } else {
                                    DragTarget.PAN_CANVAS
                                }
                            } else {
                                DragTarget.POINT_CROSSHAIR
                            }
                        }

                        SlotKind.ROI -> {
                            val r = latestRoi
                            if (r != null) {
                                val x1 = ox0 + r.x * scale0
                                val y1 = oy0 + r.y * scale0
                                val x2 = ox0 + (r.x + r.w) * scale0
                                val y2 = oy0 + (r.y + r.h) * scale0
                                when {
                                    hypot(downPos.x - x1, downPos.y - y1) <= hitRadiusPx -> DragTarget.ROI_TOP_LEFT
                                    hypot(downPos.x - x2, downPos.y - y1) <= hitRadiusPx -> DragTarget.ROI_TOP_RIGHT
                                    hypot(downPos.x - x1, downPos.y - y2) <= hitRadiusPx -> DragTarget.ROI_BOTTOM_LEFT
                                    hypot(downPos.x - x2, downPos.y - y2) <= hitRadiusPx -> DragTarget.ROI_BOTTOM_RIGHT
                                    downPos.x in x1..x2 && downPos.y in y1..y2 -> DragTarget.ROI_MOVE
                                    else -> DragTarget.PAN_CANVAS
                                }
                            } else {
                                DragTarget.PAN_CANVAS
                            }
                        }
                    }

                    // 轻点画布空白处可直接落点（点位模式）
                    var moved = false
                    var lastSinglePos = downPos
                    var workingRoi = latestRoi

                    while (true) {
                        val event = awaitPointerEvent()
                        val pressed = event.changes.filter { it.pressed }
                        if (pressed.isEmpty()) {
                            if (!moved && latestSlotKind == SlotKind.POINT && target == DragTarget.PAN_CANVAS) {
                                val (sc, ox, oy) = fitParams()
                                val ix = ((downPos.x - ox) / sc).roundToInt().coerceIn(0, imgW)
                                val iy = ((downPos.y - oy) / sc).roundToInt().coerceIn(0, imgH)
                                latestOnPointChange(PixelPoint(ix, iy))
                            }
                            break
                        }

                        if (pressed.size >= 2) {
                            moved = true
                            target = DragTarget.PAN_CANVAS
                            val zoomDelta = event.calculateZoom()
                            val panDelta = event.calculatePan()
                            val centroid = event.calculateCentroid(useCurrent = false)
                            val oldZoom = zoom
                            val newZoom = (oldZoom * zoomDelta).coerceIn(1f, 6f)
                            val factor = newZoom / oldZoom
                            val center = Offset(viewSize.width * 0.5f, viewSize.height * 0.5f)
                            val rel = centroid - center - pan
                            pan = pan + panDelta - rel * (factor - 1f)
                            zoom = newZoom
                            pressed.forEach { if (it.positionChanged()) it.consume() }
                            continue
                        }

                        val change = pressed.first()
                        val delta = change.position - lastSinglePos
                        if (hypot(delta.x, delta.y) > 2f) {
                            moved = true
                        }
                        lastSinglePos = change.position
                        if (!change.positionChanged()) continue
                        val (sc, ox, oy) = fitParams()
                        val invScale = if (sc > 0f) 1f / sc else 1f

                        when (target) {
                            DragTarget.PAN_CANVAS -> {
                                pan = Offset(pan.x + delta.x, pan.y + delta.y)
                            }

                            DragTarget.POINT_CROSSHAIR -> {
                                val ix = ((change.position.x - ox) * invScale).roundToInt().coerceIn(0, imgW)
                                val iy = ((change.position.y - oy) * invScale).roundToInt().coerceIn(0, imgH)
                                latestOnPointChange(PixelPoint(ix, iy))
                            }

                            DragTarget.ROI_MOVE -> {
                                val cur = workingRoi ?: continue
                                val dx = (delta.x * invScale).roundToInt()
                                val dy = (delta.y * invScale).roundToInt()
                                val nx = (cur.x + dx).coerceIn(0, (imgW - cur.w).coerceAtLeast(0))
                                val ny = (cur.y + dy).coerceIn(0, (imgH - cur.h).coerceAtLeast(0))
                                val updated = cur.copy(x = nx, y = ny)
                                workingRoi = updated
                                latestOnRoiChange(updated)
                            }

                            DragTarget.ROI_TOP_LEFT,
                            DragTarget.ROI_TOP_RIGHT,
                            DragTarget.ROI_BOTTOM_LEFT,
                            DragTarget.ROI_BOTTOM_RIGHT -> {
                                val cur = workingRoi ?: continue
                                val ix = ((change.position.x - ox) * invScale).roundToInt().coerceIn(0, imgW)
                                val iy = ((change.position.y - oy) * invScale).roundToInt().coerceIn(0, imgH)
                                val x1 = cur.x
                                val y1 = cur.y
                                val x2 = cur.x + cur.w
                                val y2 = cur.y + cur.h
                                val minEdge = 4
                                val updated = when (target) {
                                    DragTarget.ROI_TOP_LEFT -> {
                                        val nx1 = ix.coerceIn(0, (x2 - minEdge).coerceAtLeast(0))
                                        val ny1 = iy.coerceIn(0, (y2 - minEdge).coerceAtLeast(0))
                                        PixelRect(nx1, ny1, x2 - nx1, y2 - ny1)
                                    }
                                    DragTarget.ROI_TOP_RIGHT -> {
                                        val nx2 = ix.coerceIn((x1 + minEdge).coerceAtMost(imgW), imgW)
                                        val ny1 = iy.coerceIn(0, (y2 - minEdge).coerceAtLeast(0))
                                        PixelRect(x1, ny1, nx2 - x1, y2 - ny1)
                                    }
                                    DragTarget.ROI_BOTTOM_LEFT -> {
                                        val nx1 = ix.coerceIn(0, (x2 - minEdge).coerceAtLeast(0))
                                        val ny2 = iy.coerceIn((y1 + minEdge).coerceAtMost(imgH), imgH)
                                        PixelRect(nx1, y1, x2 - nx1, ny2 - y1)
                                    }
                                    DragTarget.ROI_BOTTOM_RIGHT -> {
                                        val nx2 = ix.coerceIn((x1 + minEdge).coerceAtMost(imgW), imgW)
                                        val ny2 = iy.coerceIn((y1 + minEdge).coerceAtMost(imgH), imgH)
                                        PixelRect(x1, y1, nx2 - x1, ny2 - y1)
                                    }
                                }
                                workingRoi = updated
                                latestOnRoiChange(updated)
                            }

                            DragTarget.NONE -> Unit
                        }
                        change.consume()
                    }
                }
            },
    ) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            val (sc, ox, oy) = fitParams()
            val dstW = (imgW * sc).roundToInt().coerceAtLeast(1)
            val dstH = (imgH * sc).roundToInt().coerceAtLeast(1)
            drawImage(
                image = bitmap,
                dstOffset = IntOffset(ox.roundToInt(), oy.roundToInt()),
                dstSize = IntSize(dstW, dstH),
            )

            // 绘制安全区参考框（若存在非零安全区）
            if (safeInsets.left > 0 || safeInsets.top > 0 || safeInsets.right > 0 || safeInsets.bottom > 0) {
                val sl = ox + safeInsets.left * sc
                val st = oy + safeInsets.top * sc
                val sw = (imgW - safeInsets.left - safeInsets.right).coerceAtLeast(1) * sc
                val sh = (imgH - safeInsets.top - safeInsets.bottom).coerceAtLeast(1) * sc
                drawRect(
                    color = Color(0x8829B6F6),
                    topLeft = Offset(sl, st),
                    size = Size(sw, sh),
                    style = Stroke(width = 2f),
                )
            }

            when (slotKind) {
                SlotKind.POINT -> {
                    val pt = point ?: return@Canvas
                    val sx = ox + pt.x * sc
                    val sy = oy + pt.y * sc
                    val arm = 28f
                    drawLine(Color(0xFF00E676), Offset(sx - arm, sy), Offset(sx + arm, sy), strokeWidth = 3f)
                    drawLine(Color(0xFF00E676), Offset(sx, sy - arm), Offset(sx, sy + arm), strokeWidth = 3f)
                    drawCircle(Color(0x3300E676), radius = 18f, center = Offset(sx, sy))
                    drawCircle(Color(0xFF00E676), radius = 18f, center = Offset(sx, sy), style = Stroke(width = 3f))
                    drawCircle(Color.White, radius = 4f, center = Offset(sx, sy))
                }

                SlotKind.ROI -> {
                    val r = roi ?: return@Canvas
                    val x1 = ox + r.x * sc
                    val y1 = oy + r.y * sc
                    val rw = r.w * sc
                    val rh = r.h * sc
                    val x2 = x1 + rw
                    val y2 = y1 + rh
                    drawRect(
                        color = Color(0x28FFAB00),
                        topLeft = Offset(x1, y1),
                        size = Size(rw, rh),
                    )
                    drawRect(
                        color = Color(0xFFFFAB00),
                        topLeft = Offset(x1, y1),
                        size = Size(rw, rh),
                        style = Stroke(width = 3f),
                    )
                    val corners = listOf(
                        Offset(x1, y1),
                        Offset(x2, y1),
                        Offset(x1, y2),
                        Offset(x2, y2),
                    )
                    corners.forEach { c ->
                        drawCircle(Color(0xFFFFAB00), radius = 12f, center = c)
                        drawCircle(Color.White, radius = 5f, center = c)
                    }
                }
            }
        }
    }
}
