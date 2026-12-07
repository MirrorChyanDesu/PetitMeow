package com.aliothmoon.maafw.calibration

import android.graphics.Bitmap
import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.round
import kotlin.math.roundToInt

/** 四角自动校准地标类型，对应 `1280x720` 基线 `default_anchors.json`。 */
enum class CornerLandmarkKind(
    val slotKey: String,
    val anchor: Anchor,
    val refDx: Double,
    val refDy: Double,
) {
    /** 左上角手机图标 (`phone_button`: top_left, +62, +34) */
    TOP_LEFT_PHONE("phone_button", Anchor.TOP_LEFT, 62.0, 34.0),

    /** 右上角 HUD 簇 (`close_button`: top_right, -68, +46) */
    TOP_RIGHT_HUD("close_button", Anchor.TOP_RIGHT, -68.0, 46.0),

    /** 右侧工具/食物纵列 (`tool_wheel`: bottom_right, -115, -360) */
    RIGHT_TOOL_COLUMN("tool_wheel", Anchor.BOTTOM_RIGHT, -115.0, -360.0),

    /** 左下角摇杆区 (`joystick_center`: bottom_left, +266, -197) */
    BOTTOM_LEFT_JOYSTICK("joystick_center", Anchor.BOTTOM_LEFT, 266.0, -197.0),
}

/** 单个观测到的 HUD 地标像素点（支持图像启发式检测或外部 OCR 锚点注入）。 */
data class DetectedCornerLandmark(
    val kind: CornerLandmarkKind,
    val observedX: Double,
    val observedY: Double,
    val weight: Double = 1.0,
    val source: String = "vision",
    val refDxOverride: Double? = null,
    val refDyOverride: Double? = null,
) {
    val refDx: Double get() = refDxOverride ?: kind.refDx
    val refDy: Double get() = refDyOverride ?: kind.refDy
}

/** 轻量最小二乘求解输出（纯 JVM 可测）。 */
data class ScaleInsetSolution(
    val uiScale: Double,
    val insetLeftPx: Int,
    val insetRightPx: Int,
    val insetLeftExact: Double,
    val insetRightExact: Double,
    val confidence: Double,
    val residualsPx: Map<String, Double>,
    val rmsResidualPx: Double,
)

/** 一帧四角自动校准完整结果，供 UI 一键预览并确认后再调 [CalibrationStorage.saveProfile]。 */
data class AutoCalibrationResult(
    val frameWidth: Int,
    val frameHeight: Int,
    val uiScale: Double,
    val insetLeftPx: Int,
    val insetRightPx: Int,
    val confidence: Double,
    val residualsPx: Map<String, Double>,
    val rmsResidualPx: Double,
    val landmarks: List<DetectedCornerLandmark>,
    val profile: CalibrationProfile,
    val previewOffsets: Map<String, PixelPoint>,
)

/**
 * 单帧 4 角 HUD 自动校准器。
 *
 * 相对 `1280x720` 基线（`refH = 720.0`），以加权线性最小二乘求解 `(uiScale, insetLeftPx, insetRightPx)`：
 * - 左锚点：`x = insetLeft + refDx * uiScale`
 * - 右锚点：`width - x = insetRight + (-refDx) * uiScale`
 * - 顶锚点：`y = refDy * uiScale`
 * - 底锚点：`height - y = (-refDy) * uiScale`
 *
 * 求解后将基线点位与 ROI 重新投影为标准 schema v1 [CalibrationProfile]，
 * 使 C++20 `coord_mapper.cpp` 在虚拟屏 `DisplayCutout=0` 下也能精确补偿游戏内置 UI 安全边距。
 */
object AutoCornerCalibrator {

    const val REF_WIDTH = 1280
    const val REF_HEIGHT = CoordMath.REF_HEIGHT

    /**
     * `1280x720` 默认基线点位（与 `resource/resource/presets/default_anchors.json` 保持一致），
     * 供未传入自定义 [CalibrationProfile] 时直接生成完整预览 Profile。
     */
    val defaultBaselinePoints: Map<String, PointSpec> = mapOf(
        "cast_button" to PointSpec("bottom_right", -144.0, -174.0),
        "eat_button" to PointSpec("bottom_right", -115.0, -463.0),
        "dialogue_continue" to PointSpec("bottom_center", 0.0, -100.0),
        "tool_wheel" to PointSpec("bottom_right", -115.0, -360.0),
        "wheel_rod" to PointSpec("top_right", -242.0, 63.0),
        "overeat_cancel" to PointSpec("center_right", -482.0, 130.0),
        "joystick_center" to PointSpec("bottom_left", 266.0, -197.0),
        "camera_drag_center" to PointSpec("center_right", -620.0, -70.0),
        "interact_button" to PointSpec("center_right", -482.0, 60.0),
        "jump_button" to PointSpec("bottom_right", -288.0, -309.0),
        "sprint_button" to PointSpec("bottom_right", -318.0, -133.0),
        "phone_button" to PointSpec("top_left", 62.0, 34.0),
        "close_button" to PointSpec("top_right", -68.0, 46.0),
        "title_start_button" to PointSpec("bottom_center", 0.0, -130.0),
        "reward_dismiss" to PointSpec("bottom_center", 0.0, -45.0),
        "rhythm_key_a" to PointSpec("bottom_center", -180.0, -110.0),
        "rhythm_key_w" to PointSpec("bottom_center", 0.0, -110.0),
        "rhythm_key_d" to PointSpec("bottom_center", 180.0, -110.0),
    )

    /**
     * 纯 JVM 可测入口：若传入 [detectedLandmarks] 则直接求解；否则从 [bitmap] 自动探测 4 角地标。
     */
    fun analyzeFrame(
        width: Int,
        height: Int,
        bitmap: Bitmap? = null,
        detectedLandmarks: List<DetectedCornerLandmark>? = null,
        optionalOcrAnchors: Map<CornerLandmarkKind, PixelPoint> = emptyMap(),
        baseProfile: CalibrationProfile? = null,
        symmetricInset: Boolean = false,
    ): AutoCalibrationResult {
        val safeW = width.coerceAtLeast(1)
        val safeH = height.coerceAtLeast(1)
        val landmarks = detectedLandmarks ?: if (bitmap != null) {
            detectFourCornerLandmarks(bitmap, optionalOcrAnchors)
        } else {
            optionalOcrAnchors.map { (kind, pt) ->
                DetectedCornerLandmark(
                    kind = kind,
                    observedX = pt.x.toDouble(),
                    observedY = pt.y.toDouble(),
                    weight = 1.5,
                    source = "ocr",
                )
            }
        }
        val solution = solveScaleAndInset(
            width = safeW,
            height = safeH,
            landmarks = landmarks,
            symmetricInset = symmetricInset,
        )
        val sourceProfile = baseProfile?.takeIf { it.points.isNotEmpty() || it.rois.isNotEmpty() }
            ?: CalibrationProfile(
                schemaVersion = 1,
                name = "${safeW}x${safeH}",
                refWidth = REF_WIDTH,
                refHeight = REF_HEIGHT,
                scalingMode = "MatchHeight",
                points = defaultBaselinePoints,
                rois = emptyMap(),
            )
        val (projectedProfile, previewOffsets) = projectProfile(
            base = sourceProfile,
            width = safeW,
            height = safeH,
            uiScale = solution.uiScale,
            insetLeft = solution.insetLeftExact,
            insetRight = solution.insetRightExact,
        )
        return AutoCalibrationResult(
            frameWidth = safeW,
            frameHeight = safeH,
            uiScale = solution.uiScale,
            insetLeftPx = solution.insetLeftPx,
            insetRightPx = solution.insetRightPx,
            confidence = solution.confidence,
            residualsPx = solution.residualsPx,
            rmsResidualPx = solution.rmsResidualPx,
            landmarks = landmarks,
            profile = projectedProfile,
            previewOffsets = previewOffsets,
        )
    }

    /**
     * 加权最小二乘求解 `(uiScale, insetLeftPx, insetRightPx)`。
     *
     * 未知量 `x = [uiScale, insetLeft, insetRight]`（当 `symmetricInset=true` 时退化为 2 未知量 `[uiScale, inset]`）。
     * 对缺失单侧地标的退化输入自动复用另一侧边距或回落至理论 `height / 720.0`。
     */
    fun solveScaleAndInset(
        width: Int,
        height: Int,
        landmarks: List<DetectedCornerLandmark>,
        symmetricInset: Boolean = false,
    ): ScaleInsetSolution {
        val safeW = width.coerceAtLeast(1).toDouble()
        val safeH = height.coerceAtLeast(1).toDouble()
        val nominalScale = safeH / REF_HEIGHT
        val valid = landmarks.filter {
            it.weight > 0.0 &&
                it.observedX.isFinite() &&
                it.observedY.isFinite() &&
                it.observedX in 0.0..safeW &&
                it.observedY in 0.0..safeH
        }
        if (valid.isEmpty()) {
            return ScaleInsetSolution(
                uiScale = round4(nominalScale),
                insetLeftPx = 0,
                insetRightPx = 0,
                insetLeftExact = 0.0,
                insetRightExact = 0.0,
                confidence = 0.0,
                residualsPx = emptyMap(),
                rmsResidualPx = 0.0,
            )
        }

        val hasLeft = valid.any { isLeftAnchor(it.kind.anchor) }
        val hasRight = valid.any { isRightAnchor(it.kind.anchor) }
        val maxInset = safeW * 0.25

        val solved: Triple<Double, Double, Double> = if (symmetricInset || !hasLeft || !hasRight) {
            solveTwoParam(safeW, safeH, valid, nominalScale, hasLeft, hasRight, maxInset)
        } else {
            solveThreeParam(safeW, safeH, valid, nominalScale, maxInset)
        }

        val uiScale = solved.first.coerceIn(nominalScale * 0.5, nominalScale * 1.8)
        val insetL = solved.second.coerceIn(0.0, maxInset)
        val insetR = solved.third.coerceIn(0.0, maxInset)

        val residuals = LinkedHashMap<String, Double>(valid.size)
        var sumSq = 0.0
        for (lm in valid) {
            val (px, py) = predictPixel(lm.kind.anchor, lm.refDx, lm.refDy, safeW, safeH, uiScale, insetL, insetR)
            val err = hypot(lm.observedX - px, lm.observedY - py)
            residuals[lm.kind.slotKey] = round2(err)
            sumSq += err * err
        }
        val rms = kotlin.math.sqrt(sumSq / valid.size)
        val coverageFactor = (valid.size.coerceAtMost(4) / 4.0)
        val balanceBonus = if (hasLeft && hasRight) 1.0 else 0.72
        // RMS 残差按 nominalScale 归一化：0px -> 1.0，~12*s px -> 0.5
        val normalizedErr = rms / (18.0 * nominalScale.coerceAtLeast(0.5))
        val residualScore = exp(-normalizedErr * normalizedErr)
        val confidence = (coverageFactor * balanceBonus * residualScore).coerceIn(0.0, 1.0)

        return ScaleInsetSolution(
            uiScale = round4(uiScale),
            insetLeftPx = insetL.roundToInt(),
            insetRightPx = insetR.roundToInt(),
            insetLeftExact = round2(insetL),
            insetRightExact = round2(insetR),
            confidence = round4(confidence),
            residualsPx = residuals,
            rmsResidualPx = round2(rms),
        )
    }

    /**
     * 从单帧截图轻量探测 4 角 HUD 地标：
     * 优先采用调用方提供的 [optionalOcrAnchors]（高权重），其余角落基于亮度/边缘梯度能量质心定位。
     */
    fun detectFourCornerLandmarks(
        bitmap: Bitmap,
        optionalOcrAnchors: Map<CornerLandmarkKind, PixelPoint> = emptyMap(),
    ): List<DetectedCornerLandmark> {
        val w = bitmap.width
        val h = bitmap.height
        if (w < 64 || h < 64) return emptyList()
        val estScale = h.toDouble() / REF_HEIGHT
        val maxExtraInset = max(0.0, (w - REF_WIDTH * estScale) * 0.5).coerceAtMost(w * 0.22)
        val results = ArrayList<DetectedCornerLandmark>(4)

        for (kind in CornerLandmarkKind.entries) {
            val ocrPt = optionalOcrAnchors[kind]
            if (ocrPt != null) {
                results += DetectedCornerLandmark(
                    kind = kind,
                    observedX = ocrPt.x.toDouble().coerceIn(0.0, w.toDouble()),
                    observedY = ocrPt.y.toDouble().coerceIn(0.0, h.toDouble()),
                    weight = 2.0,
                    source = "ocr",
                )
                continue
            }
            val detected = findCornerEnergyCentroid(bitmap, kind, estScale, maxExtraInset)
            if (detected != null) {
                results += detected
            }
        }
        return results
    }

    private fun findCornerEnergyCentroid(
        bitmap: Bitmap,
        kind: CornerLandmarkKind,
        estScale: Double,
        maxExtraInset: Double,
    ): DetectedCornerLandmark? {
        val w = bitmap.width
        val h = bitmap.height
        val padX = (42.0 * estScale).roundToInt()
        val padY = (36.0 * estScale).roundToInt()
        val nominalX = when (kind.anchor) {
            Anchor.TOP_LEFT, Anchor.CENTER_LEFT, Anchor.BOTTOM_LEFT -> kind.refDx * estScale
            Anchor.TOP_RIGHT, Anchor.CENTER_RIGHT, Anchor.BOTTOM_RIGHT -> w + kind.refDx * estScale
            Anchor.TOP_CENTER, Anchor.CENTER, Anchor.BOTTOM_CENTER -> w * 0.5 + kind.refDx * estScale
        }
        val nominalY = when (kind.anchor) {
            Anchor.TOP_LEFT, Anchor.TOP_CENTER, Anchor.TOP_RIGHT -> kind.refDy * estScale
            Anchor.BOTTOM_LEFT, Anchor.BOTTOM_CENTER, Anchor.BOTTOM_RIGHT -> h + kind.refDy * estScale
            Anchor.CENTER_LEFT, Anchor.CENTER, Anchor.CENTER_RIGHT -> h * 0.5 + kind.refDy * estScale
        }
        val xMin = when {
            isLeftAnchor(kind.anchor) -> (nominalX - padX).roundToInt()
            isRightAnchor(kind.anchor) -> (nominalX - maxExtraInset - padX).roundToInt()
            else -> (nominalX - padX).roundToInt()
        }.coerceIn(1, w - 2)
        val xMax = when {
            isLeftAnchor(kind.anchor) -> (nominalX + maxExtraInset + padX).roundToInt()
            isRightAnchor(kind.anchor) -> (nominalX + padX).roundToInt()
            else -> (nominalX + padX).roundToInt()
        }.coerceIn(xMin, w - 2)
        val yMin = (nominalY - padY).roundToInt().coerceIn(1, h - 2)
        val yMax = (nominalY + padY).roundToInt().coerceIn(yMin, h - 2)

        val roiW = xMax - xMin + 1
        val roiH = yMax - yMin + 1
        if (roiW < 4 || roiH < 4) return null
        val stride = if (estScale >= 1.4) 2 else 1
        val pixels = IntArray(roiW * roiH)
        bitmap.getPixels(pixels, 0, roiW, xMin, yMin, roiW, roiH)

        var sumW = 0.0
        var sumX = 0.0
        var sumY = 0.0
        var peakGrad = 0.0
        var y = 1
        while (y < roiH - 1) {
            val rowOff = y * roiW
            var x = 1
            while (x < roiW - 1) {
                val idx = rowOff + x
                val lC = luma(pixels[idx])
                val gx = abs(luma(pixels[idx + 1]) - luma(pixels[idx - 1]))
                val gy = abs(luma(pixels[idx + roiW]) - luma(pixels[idx - roiW]))
                val grad = gx + gy
                // HUD 图标普遍带高亮描边或清晰对比边缘，过滤低梯度平地背景
                if (grad >= 48.0) {
                    val brightBoost = if (lC >= 190.0) 1.35 else 1.0
                    val weight = (grad - 44.0) * brightBoost
                    sumW += weight
                    sumX += (xMin + x) * weight
                    sumY += (yMin + y) * weight
                    if (grad > peakGrad) peakGrad = grad
                }
                x += stride
            }
            y += stride
        }
        if (sumW < 600.0 || peakGrad < 70.0) return null
        val cx = sumX / sumW
        val cy = sumY / sumW
        val confWeight = (min(sumW / 12_000.0, 1.0) * 0.8 + 0.2).coerceIn(0.2, 1.0)
        return DetectedCornerLandmark(
            kind = kind,
            observedX = cx,
            observedY = cy,
            weight = confWeight,
            source = "vision",
        )
    }

    private fun luma(argb: Int): Double {
        val r = (argb ushr 16) and 0xFF
        val g = (argb ushr 8) and 0xFF
        val b = argb and 0xFF
        return 0.299 * r + 0.587 * g + 0.114 * b
    }

    private fun solveTwoParam(
        w: Double,
        h: Double,
        landmarks: List<DetectedCornerLandmark>,
        nominalScale: Double,
        hasLeft: Boolean,
        hasRight: Boolean,
        maxInset: Double,
    ): Triple<Double, Double, Double> {
        // 未知量 [s, inset]
        var a00 = 0.0
        var a01 = 0.0
        var a11 = 0.0
        var b0 = 0.0
        var b1 = 0.0

        fun addEq(c0: Double, c1: Double, rhs: Double, wt: Double) {
            a00 += wt * c0 * c0
            a01 += wt * c0 * c1
            a11 += wt * c1 * c1
            b0 += wt * c0 * rhs
            b1 += wt * c1 * rhs
        }

        for (lm in landmarks) {
            val wt = lm.weight
            when {
                isLeftAnchor(lm.kind.anchor) -> addEq(lm.refDx, 1.0, lm.observedX, wt)
                isRightAnchor(lm.kind.anchor) -> addEq(-lm.refDx, 1.0, w - lm.observedX, wt)
                else -> addEq(lm.refDx, 0.0, lm.observedX - w * 0.5, wt)
            }
            when {
                isTopAnchor(lm.kind.anchor) -> addEq(lm.refDy, 0.0, lm.observedY, wt)
                isBottomAnchor(lm.kind.anchor) -> addEq(-lm.refDy, 0.0, h - lm.observedY, wt)
                else -> addEq(lm.refDy, 0.0, lm.observedY - h * 0.5, wt)
            }
        }

        val det = a00 * a11 - a01 * a01
        val (s, inset) = if (abs(det) > 1e-6) {
            val solS = (b0 * a11 - b1 * a01) / det
            val solI = (a00 * b1 - a01 * b0) / det
            solS to solI.coerceIn(0.0, maxInset)
        } else if (a00 > 1e-6) {
            (b0 / a00) to 0.0
        } else {
            nominalScale to 0.0
        }
        return when {
            hasLeft && !hasRight -> Triple(s, inset, inset)
            !hasLeft && hasRight -> Triple(s, inset, inset)
            else -> Triple(s, inset, inset)
        }
    }

    private fun solveThreeParam(
        w: Double,
        h: Double,
        landmarks: List<DetectedCornerLandmark>,
        nominalScale: Double,
        maxInset: Double,
    ): Triple<Double, Double, Double> {
        // 未知量 [s, insetLeft, insetRight]
        val m = Array(3) { DoubleArray(3) }
        val rhs = DoubleArray(3)

        fun addEq(c0: Double, c1: Double, c2: Double, y: Double, wt: Double) {
            val c = doubleArrayOf(c0, c1, c2)
            for (r in 0..2) {
                rhs[r] += wt * c[r] * y
                for (k in 0..2) {
                    m[r][k] += wt * c[r] * c[k]
                }
            }
        }

        for (lm in landmarks) {
            val wt = lm.weight
            when {
                isLeftAnchor(lm.kind.anchor) -> addEq(lm.refDx, 1.0, 0.0, lm.observedX, wt)
                isRightAnchor(lm.kind.anchor) -> addEq(-lm.refDx, 0.0, 1.0, w - lm.observedX, wt)
                else -> addEq(lm.refDx, 0.5, -0.5, lm.observedX - w * 0.5, wt)
            }
            when {
                isTopAnchor(lm.kind.anchor) -> addEq(lm.refDy, 0.0, 0.0, lm.observedY, wt)
                isBottomAnchor(lm.kind.anchor) -> addEq(-lm.refDy, 0.0, 0.0, h - lm.observedY, wt)
                else -> addEq(lm.refDy, 0.0, 0.0, lm.observedY - h * 0.5, wt)
            }
        }

        val sol = solveLinear3x3(m, rhs)
            ?: return solveTwoParam(w, h, landmarks, nominalScale, hasLeft = true, hasRight = true, maxInset = maxInset)
        return Triple(sol[0], sol[1].coerceIn(0.0, maxInset), sol[2].coerceIn(0.0, maxInset))
    }

    /** 列主元高斯消元解 3x3 线性方程组，奇异时返回 `null`。 */
    private fun solveLinear3x3(a: Array<DoubleArray>, b: DoubleArray): DoubleArray? {
        val aug = Array(3) { r -> doubleArrayOf(a[r][0], a[r][1], a[r][2], b[r]) }
        for (col in 0..2) {
            var pivot = col
            for (r in (col + 1)..2) {
                if (abs(aug[r][col]) > abs(aug[pivot][col])) pivot = r
            }
            if (abs(aug[pivot][col]) < 1e-9) return null
            if (pivot != col) {
                val tmp = aug[col]
                aug[col] = aug[pivot]
                aug[pivot] = tmp
            }
            val pVal = aug[col][col]
            for (k in col..3) aug[col][k] /= pVal
            for (r in 0..2) {
                if (r == col) continue
                val factor = aug[r][col]
                for (k in col..3) aug[r][k] -= factor * aug[col][k]
            }
        }
        return doubleArrayOf(aug[0][3], aug[1][3], aug[2][3])
    }

    internal fun predictPixel(
        anchor: Anchor,
        refDx: Double,
        refDy: Double,
        width: Double,
        height: Double,
        uiScale: Double,
        insetLeft: Double,
        insetRight: Double,
    ): Pair<Double, Double> {
        val safeW = (width - insetLeft - insetRight).coerceAtLeast(1.0)
        val ax = when (anchor) {
            Anchor.TOP_LEFT, Anchor.CENTER_LEFT, Anchor.BOTTOM_LEFT -> insetLeft
            Anchor.TOP_CENTER, Anchor.CENTER, Anchor.BOTTOM_CENTER -> insetLeft + safeW * 0.5
            Anchor.TOP_RIGHT, Anchor.CENTER_RIGHT, Anchor.BOTTOM_RIGHT -> width - insetRight
        }
        val ay = when (anchor) {
            Anchor.TOP_LEFT, Anchor.TOP_CENTER, Anchor.TOP_RIGHT -> 0.0
            Anchor.CENTER_LEFT, Anchor.CENTER, Anchor.CENTER_RIGHT -> height * 0.5
            Anchor.BOTTOM_LEFT, Anchor.BOTTOM_CENTER, Anchor.BOTTOM_RIGHT -> height
        }
        return (ax + refDx * uiScale) to (ay + refDy * uiScale)
    }

    private fun projectProfile(
        base: CalibrationProfile,
        width: Int,
        height: Int,
        uiScale: Double,
        insetLeft: Double,
        insetRight: Double,
    ): Pair<CalibrationProfile, Map<String, PixelPoint>> {
        val wD = width.toDouble()
        val hD = height.toDouble()
        val points = LinkedHashMap<String, PointSpec>(base.points.size)
        val previews = LinkedHashMap<String, PixelPoint>(base.points.size)

        for ((key, spec) in base.points) {
            val anchor = Anchor.fromWire(spec.anchor)
            val (px, py) = predictPixel(anchor, spec.dx, spec.dy, wD, hD, uiScale, insetLeft, insetRight)
            val clampedX = px.coerceIn(0.0, wD)
            val clampedY = py.coerceIn(0.0, hD)
            previews[key] = PixelPoint(clampedX.roundToInt(), clampedY.roundToInt())
            // 反算为无额外 safeInsets 的标准 MatchHeight PointSpec，兼容既有 C++ coord_mapper
            points[key] = CoordMath.pixelToPoint(
                pixelX = clampedX,
                pixelY = clampedY,
                anchor = anchor,
                frameWidth = width,
                frameHeight = height,
                insets = SafeInsetsPx(),
                refHeight = REF_HEIGHT,
            )
        }

        val rois = LinkedHashMap<String, RoiSpec>(base.rois.size)
        for ((key, spec) in base.rois) {
            val anchor = Anchor.fromWire(spec.anchor)
            val (x1, y1) = predictPixel(anchor, spec.x, spec.y, wD, hD, uiScale, insetLeft, insetRight)
            val (x2, y2) = predictPixel(anchor, spec.x + spec.w, spec.y + spec.h, wD, hD, uiScale, insetLeft, insetRight)
            val rx1 = x1.roundToInt().coerceIn(0, width)
            val ry1 = y1.roundToInt().coerceIn(0, height)
            val rx2 = x2.roundToInt().coerceIn(rx1, width)
            val ry2 = y2.roundToInt().coerceIn(ry1, height)
            rois[key] = CoordMath.pixelToRoi(
                rect = PixelRect(rx1, ry1, rx2 - rx1, ry2 - ry1),
                anchor = anchor,
                frameWidth = width,
                frameHeight = height,
                insets = SafeInsetsPx(),
                refHeight = REF_HEIGHT,
            )
        }

        val outProfile = CalibrationProfile(
            schemaVersion = 1,
            name = "${width}x${height}",
            refWidth = REF_WIDTH,
            refHeight = REF_HEIGHT,
            scalingMode = "MatchHeight",
            points = points,
            rois = rois,
        )
        return outProfile to previews
    }

    private fun isLeftAnchor(anchor: Anchor): Boolean =
        anchor == Anchor.TOP_LEFT || anchor == Anchor.CENTER_LEFT || anchor == Anchor.BOTTOM_LEFT

    private fun isRightAnchor(anchor: Anchor): Boolean =
        anchor == Anchor.TOP_RIGHT || anchor == Anchor.CENTER_RIGHT || anchor == Anchor.BOTTOM_RIGHT

    private fun isTopAnchor(anchor: Anchor): Boolean =
        anchor == Anchor.TOP_LEFT || anchor == Anchor.TOP_CENTER || anchor == Anchor.TOP_RIGHT

    private fun isBottomAnchor(anchor: Anchor): Boolean =
        anchor == Anchor.BOTTOM_LEFT || anchor == Anchor.BOTTOM_CENTER || anchor == Anchor.BOTTOM_RIGHT

    private fun round2(v: Double): Double = round(v * 100.0) / 100.0
    private fun round4(v: Double): Double = round(v * 10_000.0) / 10_000.0
}
