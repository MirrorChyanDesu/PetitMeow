package com.aliothmoon.maafw.calibration

import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable
import kotlin.math.round
import kotlin.math.roundToInt

/** 九宫格锚点（wire 值与共享接口契约 #5 及 default_anchors.json 严格一致） */
enum class Anchor(val wire: String) {
    TOP_LEFT("top_left"),
    TOP_CENTER("top_center"),
    TOP_RIGHT("top_right"),
    CENTER_LEFT("center_left"),
    CENTER("center"),
    CENTER_RIGHT("center_right"),
    BOTTOM_LEFT("bottom_left"),
    BOTTOM_CENTER("bottom_center"),
    BOTTOM_RIGHT("bottom_right");

    companion object {
        fun fromWire(value: String?): Anchor =
            entries.firstOrNull { it.wire == value } ?: TOP_LEFT
    }
}

data class SafeInsetsPx(
    val left: Int = 0,
    val top: Int = 0,
    val right: Int = 0,
    val bottom: Int = 0,
)

data class PixelPoint(val x: Int, val y: Int)

data class PixelRect(val x: Int, val y: Int, val w: Int, val h: Int)

@Serializable
data class PointSpec(
    val anchor: String,
    val dx: Double,
    val dy: Double,
)

@Serializable
data class RoiSpec(
    val anchor: String,
    val x: Double,
    val y: Double,
    val w: Double,
    val h: Double,
)

@Serializable
data class CalibrationProfile(
    @SerialName("schema_version")
    val schemaVersion: Int = 1,
    val name: String = "custom",
    @SerialName("ref_width")
    val refWidth: Int = 1280,
    @SerialName("ref_height")
    val refHeight: Double = CoordMath.REF_HEIGHT,
    @SerialName("scaling_mode")
    val scalingMode: String = "MatchHeight",
    val points: Map<String, PointSpec> = emptyMap(),
    val rois: Map<String, RoiSpec> = emptyMap(),
)

/**
 * `MatchHeight (refHeight = 720.0)` 归一化锚点坐标正反换算。
 *
 * 公式严格对齐共享接口契约 #5 与 C++ `agent/src/coord_mapper.cpp`：
 * - `safeRect = [left, top, w - left - right, h - top - bottom]`
 * - `scale = safeH / refHeight`
 * - 点：`(ax + dx * scale, ay + dy * scale)`，裁剪至 `[0, width] × [0, height]`
 * - 框：`(ax + x * scale, ay + y * scale, w * scale, h * scale)`，裁剪至 `[0, width] × [0, height]`
 */
object CoordMath {

    const val REF_HEIGHT = 720.0

    private fun safeRect(
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx,
    ): DoubleArray {
        val w = frameWidth.coerceAtLeast(1)
        val h = frameHeight.coerceAtLeast(1)
        val left = insets.left.coerceIn(0, w - 1)
        val top = insets.top.coerceIn(0, h - 1)
        val right = insets.right.coerceIn(0, w - left - 1)
        val bottom = insets.bottom.coerceIn(0, h - top - 1)
        val safeW = (w - left - right).coerceAtLeast(1)
        val safeH = (h - top - bottom).coerceAtLeast(1)
        return doubleArrayOf(left.toDouble(), top.toDouble(), safeW.toDouble(), safeH.toDouble())
    }

    fun anchorOrigin(
        anchor: Anchor,
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
    ): Pair<Double, Double> {
        val (sl, st, sw, sh) = safeRect(frameWidth, frameHeight, insets)
        val ax = when (anchor) {
            Anchor.TOP_LEFT, Anchor.CENTER_LEFT, Anchor.BOTTOM_LEFT -> sl
            Anchor.TOP_CENTER, Anchor.CENTER, Anchor.BOTTOM_CENTER -> sl + sw * 0.5
            Anchor.TOP_RIGHT, Anchor.CENTER_RIGHT, Anchor.BOTTOM_RIGHT -> sl + sw
        }
        val ay = when (anchor) {
            Anchor.TOP_LEFT, Anchor.TOP_CENTER, Anchor.TOP_RIGHT -> st
            Anchor.CENTER_LEFT, Anchor.CENTER, Anchor.CENTER_RIGHT -> st + sh * 0.5
            Anchor.BOTTOM_LEFT, Anchor.BOTTOM_CENTER, Anchor.BOTTOM_RIGHT -> st + sh
        }
        return ax to ay
    }

    fun scaleOf(
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
        refHeight: Double = REF_HEIGHT,
    ): Double {
        val (_, _, _, sh) = safeRect(frameWidth, frameHeight, insets)
        val safeRef = if (refHeight > 0.0) refHeight else REF_HEIGHT
        return sh / safeRef
    }

    /** 归一化点位 -> 物理像素点（裁剪至 [0, frameWidth] × [0, frameHeight]） */
    fun pointToPixel(
        spec: PointSpec,
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
        refHeight: Double = REF_HEIGHT,
    ): PixelPoint {
        val anchor = Anchor.fromWire(spec.anchor)
        val (ax, ay) = anchorOrigin(anchor, frameWidth, frameHeight, insets)
        val scale = scaleOf(frameWidth, frameHeight, insets, refHeight)
        val px = (ax + spec.dx * scale).roundToInt().coerceIn(0, frameWidth.coerceAtLeast(0))
        val py = (ay + spec.dy * scale).roundToInt().coerceIn(0, frameHeight.coerceAtLeast(0))
        return PixelPoint(px, py)
    }

    /** 物理像素点 -> 归一化点位（保留 2 位小数，往返误差 <= 1px） */
    fun pixelToPoint(
        pixelX: Double,
        pixelY: Double,
        anchor: Anchor,
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
        refHeight: Double = REF_HEIGHT,
    ): PointSpec {
        val (ax, ay) = anchorOrigin(anchor, frameWidth, frameHeight, insets)
        val scale = scaleOf(frameWidth, frameHeight, insets, refHeight)
        val clampedX = pixelX.coerceIn(0.0, frameWidth.coerceAtLeast(0).toDouble())
        val clampedY = pixelY.coerceIn(0.0, frameHeight.coerceAtLeast(0).toDouble())
        return PointSpec(
            anchor = anchor.wire,
            dx = round2((clampedX - ax) / scale),
            dy = round2((clampedY - ay) / scale),
        )
    }

    /** 归一化 ROI -> 物理像素框（裁剪至 [0, frameWidth] × [0, frameHeight]） */
    fun roiToPixel(
        spec: RoiSpec,
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
        refHeight: Double = REF_HEIGHT,
    ): PixelRect {
        val wMax = frameWidth.coerceAtLeast(0)
        val hMax = frameHeight.coerceAtLeast(0)
        val anchor = Anchor.fromWire(spec.anchor)
        val (ax, ay) = anchorOrigin(anchor, frameWidth, frameHeight, insets)
        val scale = scaleOf(frameWidth, frameHeight, insets, refHeight)
        val rawX1 = (ax + spec.x * scale).roundToInt()
        val rawY1 = (ay + spec.y * scale).roundToInt()
        val rawX2 = (ax + (spec.x + spec.w) * scale).roundToInt()
        val rawY2 = (ay + (spec.y + spec.h) * scale).roundToInt()
        val x1 = rawX1.coerceIn(0, wMax)
        val y1 = rawY1.coerceIn(0, hMax)
        val x2 = rawX2.coerceIn(x1, wMax)
        val y2 = rawY2.coerceIn(y1, hMax)
        return PixelRect(x = x1, y = y1, w = x2 - x1, h = y2 - y1)
    }

    /** 物理像素框 -> 归一化 ROI（保留 2 位小数，往返误差 <= 1px） */
    fun pixelToRoi(
        rect: PixelRect,
        anchor: Anchor,
        frameWidth: Int,
        frameHeight: Int,
        insets: SafeInsetsPx = SafeInsetsPx(),
        refHeight: Double = REF_HEIGHT,
    ): RoiSpec {
        val wMax = frameWidth.coerceAtLeast(0)
        val hMax = frameHeight.coerceAtLeast(0)
        val x1 = rect.x.coerceIn(0, wMax)
        val y1 = rect.y.coerceIn(0, hMax)
        val x2 = (rect.x + rect.w).coerceIn(x1, wMax)
        val y2 = (rect.y + rect.h).coerceIn(y1, hMax)
        val (ax, ay) = anchorOrigin(anchor, frameWidth, frameHeight, insets)
        val scale = scaleOf(frameWidth, frameHeight, insets, refHeight)
        return RoiSpec(
            anchor = anchor.wire,
            x = round2((x1 - ax) / scale),
            y = round2((y1 - ay) / scale),
            w = round2((x2 - x1) / scale),
            h = round2((y2 - y1) / scale),
        )
    }

    /** 仅保留两位小数，兼顾可读 JSON 与亚像素往返精度 */
    private fun round2(value: Double): Double = round(value * 100.0) / 100.0
}
