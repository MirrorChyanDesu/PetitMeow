package com.aliothmoon.maafw.capability

import android.graphics.Bitmap
import android.graphics.Color
import com.aliothmoon.maafw.calibration.CalibrationStorage
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.domain.TaskDefinition
import com.aliothmoon.maafw.project.ZipSafety
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.put
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.Locale
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

internal const val DEFAULT_GAME_PACKAGE = "com.miHoYo.Planet"
internal const val MCP_CAPTURES_DIR_NAME = "mcp_captures"
internal const val AI_BACKUPS_DIR_NAME = "ai-backups"
internal const val CAMERA_DRAG_CENTER_X = 660
internal const val CAMERA_DRAG_CENTER_Y = 290
internal const val CAMERA_MAX_STEP_DX = 220
internal const val CAMERA_MAX_STEP_DY = 130
internal const val CAMERA_PX_PER_DEG = 5.0
internal const val JOYSTICK_CENTER_X = 266
internal const val JOYSTICK_CENTER_Y = 523
internal const val JOYSTICK_MAX_RADIUS = 110.0
internal const val JUMP_BUTTON_X = 992
internal const val JUMP_BUTTON_Y = 411
internal const val UNITY_BAR_DISMISS_X = 1215
internal const val UNITY_BAR_DISMISS_Y = 668
internal const val CAST_BUTTON_X = 1136
internal const val CAST_BUTTON_Y = 546
internal const val PUBLIC_ALLOWED_DEV_TASK = "PetitInspectUI"

/** 过滤 `developer*` 开发组任务，显式放行 `PetitInspectUI`（契约 §6.1 #2） */
internal fun isPublicTask(task: TaskDefinition): Boolean {
    if (task.name == PUBLIC_ALLOWED_DEV_TASK) return true
    return task.groups.none { it.trim().lowercase(Locale.ROOT).startsWith("developer") }
}

// ── JSON Schema 构造辅助 ──

internal fun schemaObject(
    properties: Map<String, JsonObject> = emptyMap(),
    required: List<String> = emptyList(),
): JsonObject = buildJsonObject {
    put("type", "object")
    put(
        "properties",
        buildJsonObject {
            for ((k, v) in properties) put(k, v)
        },
    )
    if (required.isNotEmpty()) {
        put("required", buildJsonArray { required.forEach { add(JsonPrimitive(it)) } })
    }
    put("additionalProperties", false)
}

internal fun propString(description: String, enumValues: List<String>? = null): JsonObject = buildJsonObject {
    put("type", "string")
    put("description", description)
    if (enumValues != null) {
        put("enum", buildJsonArray { enumValues.forEach { add(JsonPrimitive(it)) } })
    }
}

internal fun propInt(description: String, min: Int? = null, max: Int? = null): JsonObject = buildJsonObject {
    put("type", "integer")
    put("description", description)
    if (min != null) put("minimum", min)
    if (max != null) put("maximum", max)
}

internal fun propNumber(description: String, min: Double? = null, max: Double? = null): JsonObject = buildJsonObject {
    put("type", "number")
    put("description", description)
    if (min != null) put("minimum", min)
    if (max != null) put("maximum", max)
}

internal fun propBool(description: String): JsonObject = buildJsonObject {
    put("type", "boolean")
    put("description", description)
}

internal fun propArray(description: String, itemSchema: JsonObject, minItems: Int? = null, maxItems: Int? = null): JsonObject =
    buildJsonObject {
        put("type", "array")
        put("description", description)
        put("items", itemSchema)
        if (minItems != null) put("minItems", minItems)
        if (maxItems != null) put("maxItems", maxItems)
    }

internal fun propObject(description: String): JsonObject = buildJsonObject {
    put("type", "object")
    put("description", description)
}

internal fun propAny(description: String): JsonObject = buildJsonObject {
    put("description", description)
}

// ── 参数解析与校验 ──

internal fun JsonObject.reqString(key: String): String {
    val el = this[key] as? JsonPrimitive
    require(el != null && el.isString && el.content.trim().isNotEmpty()) {
        "Missing or empty required string argument '$key'"
    }
    return el.content.trim()
}

internal fun JsonObject.reqRawString(key: String): String {
    val el = this[key] as? JsonPrimitive
    require(el != null && el.isString) {
        "Missing required string argument '$key'"
    }
    return el.content
}

internal fun JsonObject.optString(key: String): String? {
    val el = this[key] ?: return null
    if (el is JsonNull) return null
    val prim = el as? JsonPrimitive ?: throw IllegalArgumentException("Argument '$key' must be a string")
    require(prim.isString) { "Argument '$key' must be a string" }
    return prim.content.trim().takeIf { it.isNotEmpty() }
}

internal fun JsonObject.reqInt(key: String): Int {
    val el = this[key] as? JsonPrimitive
    val value = el?.takeIf { !it.isString }?.intOrNull
    require(value != null) { "Missing or invalid required integer argument '$key'" }
    return value
}

internal fun JsonObject.optInt(key: String, default: Int? = null): Int? {
    val el = this[key] ?: return default
    if (el is JsonNull) return default
    val prim = el as? JsonPrimitive ?: throw IllegalArgumentException("Argument '$key' must be an integer")
    val value = prim.takeIf { !it.isString }?.intOrNull
        ?: throw IllegalArgumentException("Argument '$key' must be an integer")
    return value
}

internal fun JsonObject.reqDouble(key: String): Double {
    val el = this[key] as? JsonPrimitive
    val value = el?.takeIf { !it.isString }?.doubleOrNull
    require(value != null && value.isFinite()) { "Missing or invalid required number argument '$key'" }
    return value
}

internal fun JsonObject.optDouble(key: String, default: Double? = null): Double? {
    val el = this[key] ?: return default
    if (el is JsonNull) return default
    val prim = el as? JsonPrimitive ?: throw IllegalArgumentException("Argument '$key' must be a number")
    val value = prim.takeIf { !it.isString }?.doubleOrNull
        ?: throw IllegalArgumentException("Argument '$key' must be a number")
    require(value.isFinite()) { "Argument '$key' must be finite" }
    return value
}

internal fun JsonObject.reqBool(key: String): Boolean {
    val el = this[key] as? JsonPrimitive
    val value = el?.takeIf { !it.isString }?.booleanOrNull
    require(value != null) { "Missing or invalid required boolean argument '$key'" }
    return value
}

internal fun JsonObject.optBool(key: String, default: Boolean): Boolean {
    val el = this[key] ?: return default
    if (el is JsonNull) return default
    val prim = el as? JsonPrimitive ?: throw IllegalArgumentException("Argument '$key' must be a boolean")
    return prim.takeIf { !it.isString }?.booleanOrNull
        ?: throw IllegalArgumentException("Argument '$key' must be a boolean")
}

internal fun JsonObject.optStringList(key: String): List<String>? {
    val el = this[key] ?: return null
    if (el is JsonNull) return null
    val arr = el as? JsonArray ?: throw IllegalArgumentException("Argument '$key' must be an array of strings")
    return arr.mapIndexed { idx, item ->
        val prim = item as? JsonPrimitive
        require(prim != null && prim.isString) { "Argument '$key[$idx]' must be a string" }
        prim.content
    }
}

internal fun JsonObject.optObject(key: String): JsonObject? {
    val el = this[key] ?: return null
    if (el is JsonNull) return null
    return el as? JsonObject ?: throw IllegalArgumentException("Argument '$key' must be a JSON object")
}

internal fun JsonObject.optRoi(key: String, default: List<Int>? = null): List<Int>? {
    val el = this[key] ?: return default
    if (el is JsonNull) return default
    val arr = el as? JsonArray ?: throw IllegalArgumentException("Argument '$key' must be [x, y, w, h]")
    require(arr.size == 4) { "Argument '$key' must contain exactly 4 integers [x, y, w, h]" }
    val vals = arr.mapIndexed { idx, item ->
        val prim = item as? JsonPrimitive
        prim?.takeIf { !it.isString }?.intOrNull
            ?: throw IllegalArgumentException("Argument '$key[$idx]' must be an integer")
    }
    require(vals[0] >= 0 && vals[1] >= 0 && vals[2] > 0 && vals[3] > 0) {
        "Argument '$key' must have x>=0, y>=0, w>0, h>0"
    }
    require(vals[0] < 4096 && vals[1] < 4096 && vals[2] <= 4096 && vals[3] <= 4096) {
        "Argument '$key' exceeds allowed coordinate bounds"
    }
    return vals
}

internal fun invalidArg(message: String): CapabilityResult.Failure =
    CapabilityResult.Failure(code = "invalid_argument", message = message)

internal inline fun catchingArgs(block: () -> CapabilityResult): CapabilityResult = try {
    block()
} catch (e: IllegalArgumentException) {
    invalidArg(e.message ?: "Invalid argument")
} catch (e: IOException) {
    CapabilityResult.Failure(code = "io_error", message = e.message ?: "I/O error")
}

// ── 路径防穿越解析 ──

/** 校验待读取图像路径 canonical 严格落在允许的截图/模板目录内 */
internal fun resolveSafeReadImageFile(
    rawPath: String,
    appFilesRoot: File,
    piRoot: File?,
): File {
    val trimmed = rawPath.trim()
    require(trimmed.isNotEmpty() && '\u0000' !in trimmed) { "image_path must not be empty or contain NUL" }
    val allowedDirs = buildList {
        add(File(appFilesRoot, MCP_CAPTURES_DIR_NAME))
        add(File(File(appFilesRoot, AppFiles.LOG_DIR), "on_error"))
        add(File(File(appFilesRoot, AppFiles.LOG_DIR), AppFiles.MANUAL_SCREENSHOT_DIR))
        add(File(File(appFilesRoot, AppFiles.LOG_DIR), AppFiles.FOCUS_DIR))
        if (piRoot != null) {
            add(CalibrationStorage.imagesDir(piRoot))
            add(File(piRoot, "resource/image"))
        }
    }
    val candidate = File(trimmed)
    if (candidate.isAbsolute) {
        val canon = candidate.canonicalFile
        val ok = allowedDirs.any { base -> isInsideDir(canon, base) }
        require(ok) { "image_path escapes allowed capture/template directories" }
        if (!canon.isFile) throw IOException("Image file not found")
        return canon
    }
    for (dir in allowedDirs) {
        val resolved = runCatching { ZipSafety.resolveSafeTarget(dir, trimmed) }.getOrNull()
        if (resolved != null && resolved.isFile) return resolved
    }
    // 先显式跑一遍 sanitizeEntryName，让 `../` 越界给出明确 invalid_argument
    runCatching { ZipSafety.sanitizeEntryName(trimmed) }.getOrElse {
        throw IllegalArgumentException("Path traversal rejected in image_path")
    }
    throw IOException("Image file not found in allowed directories")
}

/** 校验模板路径：优先 `<piRoot>/overrides/images/`，其次 `<piRoot>/resource/image/` */
internal fun resolveSafeTemplateFile(
    rawTemplate: String,
    piRoot: File,
): File {
    val trimmed = rawTemplate.trim()
    require(trimmed.isNotEmpty() && '\u0000' !in trimmed) { "template must not be empty or contain NUL" }
    val overrideImages = CalibrationStorage.imagesDir(piRoot)
    val builtinImages = File(piRoot, "resource/image")
    val candidate = File(trimmed)
    if (candidate.isAbsolute) {
        val canon = candidate.canonicalFile
        require(isInsideDir(canon, overrideImages) || isInsideDir(canon, builtinImages)) {
            "template path escapes allowed template directories"
        }
        if (!canon.isFile) throw IOException("Template file not found")
        return canon
    }
    val cleanRel = try {
        ZipSafety.sanitizeEntryName(trimmed)
    } catch (_: IOException) {
        throw IllegalArgumentException("Path traversal rejected in template path")
    }
    val withExt = if (cleanRel.endsWith(".png", ignoreCase = true)) cleanRel else "$cleanRel.png"
    val overrideTarget = ZipSafety.resolveSafeTarget(overrideImages, withExt)
    if (overrideTarget.isFile) return overrideTarget
    val builtinTarget = ZipSafety.resolveSafeTarget(builtinImages, withExt)
    if (builtinTarget.isFile) return builtinTarget
    throw IOException("Template not found: $withExt")
}

/** 校验 `save_override_rel` 并返回 `<piRoot>/overrides/images/<rel>.png` */
internal fun resolveSafeOverrideImageTarget(
    rawRel: String,
    piRoot: File,
): File {
    val trimmed = rawRel.trim()
    require(trimmed.isNotEmpty() && '\u0000' !in trimmed) {
        "save_override_rel must not be empty or contain NUL"
    }
    val cleanRel = try {
        ZipSafety.sanitizeEntryName(trimmed)
    } catch (e: IOException) {
        throw IllegalArgumentException("Path traversal rejected in save_override_rel: ${e.message}")
    }
    val withExt = if (cleanRel.endsWith(".png", ignoreCase = true)) cleanRel else "$cleanRel.png"
    val base = CalibrationStorage.imagesDir(piRoot)
    return try {
        ZipSafety.resolveSafeTarget(base, withExt)
    } catch (e: IOException) {
        throw IllegalArgumentException("save_override_rel escapes overrides/images directory")
    }
}

internal fun isInsideDir(targetCanon: File, baseDir: File): Boolean {
    val baseCanon = runCatching { baseDir.canonicalFile }.getOrNull() ?: return false
    val prefix = baseCanon.path.trimEnd(File.separatorChar) + File.separatorChar
    return targetCanon.path.startsWith(prefix)
}

internal fun sanitizeTag(raw: String?): String {
    val cleaned = raw.orEmpty().trim().replace(Regex("[^A-Za-z0-9_-]"), "_").take(32)
    return cleaned.ifEmpty { "frame" }
}

internal fun sha256Hex(file: File): String {
    val digest = MessageDigest.getInstance("SHA-256")
    val buf = ByteArray(16 * 1024)
    file.inputStream().use { input ->
        while (true) {
            val n = input.read(buf)
            if (n < 0) break
            digest.update(buf, 0, n)
        }
    }
    return digest.digest().joinToString("") { "%02x".format(Locale.ROOT, it.toInt() and 0xFF) }
}

internal fun round4(v: Double): Double = (v * 10_000.0).roundToInt() / 10_000.0

// ── 相机拆段与纯 Kotlin 像素计算（无 Android 依赖部分可直接 JVM 单测） ──

internal data class CameraSegment(
    val x1: Int,
    val y1: Int,
    val x2: Int,
    val y2: Int,
    val dx: Int,
    val dy: Int,
)

/**
 * 将相机位移拆分为单段 `|dx| <= 220, |dy| <= 130` 的多段回中滑动（起点 `(660, 290)`）。
 * 水平灵敏度实机约 `5.0 px/deg`。
 */
internal fun planCameraSegments(
    dx: Int,
    dy: Int,
    requestedSegments: Int? = null,
    centerX: Int = CAMERA_DRAG_CENTER_X,
    centerY: Int = CAMERA_DRAG_CENTER_Y,
    maxStepDx: Int = CAMERA_MAX_STEP_DX,
    maxStepDy: Int = CAMERA_MAX_STEP_DY,
): List<CameraSegment> {
    if (dx == 0 && dy == 0) return emptyList()
    val minSegX = if (dx == 0) 1 else (abs(dx) + maxStepDx - 1) / maxStepDx
    val minSegY = if (dy == 0) 1 else (abs(dy) + maxStepDy - 1) / maxStepDy
    val segCount = maxOf(minSegX, minSegY, requestedSegments?.coerceIn(1, 24) ?: 1)

    val out = ArrayList<CameraSegment>(segCount)
    var accX = 0
    var accY = 0
    for (i in 1..segCount) {
        val targetX = ((dx.toLong() * i).toDouble() / segCount).roundToInt()
        val targetY = ((dy.toLong() * i).toDouble() / segCount).roundToInt()
        val stepX = (targetX - accX).coerceIn(-maxStepDx, maxStepDx)
        val stepY = (targetY - accY).coerceIn(-maxStepDy, maxStepDy)
        accX += stepX
        accY += stepY
        val endX = (centerX + stepX).coerceIn(0, UidMasker.REF_WIDTH - 1)
        val endY = (centerY + stepY).coerceIn(0, UidMasker.REF_HEIGHT - 1)
        out += CameraSegment(centerX, centerY, endX, endY, endX - centerX, endY - centerY)
    }
    return out
}

/** 方向/角度/向量 -> 摇杆终点 `(x, y)`（720p 坐标系，中心 `(266, 523)`） */
internal fun resolveJoystickVector(args: JsonObject): Pair<Double, Double> {
    val dir = args.optString("direction")?.uppercase(Locale.ROOT)
    val angle = args.optDouble("angle_deg")
    val dx = args.optDouble("dx")
    val dy = args.optDouble("dy")
    return when {
        dir != null -> when (dir) {
            "N" -> 0.0 to -1.0
            "NE" -> 0.70710678 to -0.70710678
            "E" -> 1.0 to 0.0
            "SE" -> 0.70710678 to 0.70710678
            "S" -> 0.0 to 1.0
            "SW" -> -0.70710678 to 0.70710678
            "W" -> -1.0 to 0.0
            "NW" -> -0.70710678 to -0.70710678
            else -> throw IllegalArgumentException("Invalid direction '$dir'; expected N/NE/E/SE/S/SW/W/NW")
        }

        angle != null -> {
            // 0 deg = right (E), 90 deg = up (N) -> screen y inverted
            val rad = angle * PI / 180.0
            cos(rad) to -sin(rad)
        }

        dx != null || dy != null -> {
            val vx = dx ?: 0.0
            val vy = dy ?: 0.0
            val norm = kotlin.math.hypot(vx, vy)
            require(norm > 1e-6) { "Joystick dx/dy vector must be non-zero" }
            (vx / norm) to (vy / norm)
        }

        else -> throw IllegalArgumentException("Specify direction, angle_deg, or dx/dy for game_joystick_move")
    }
}

/**
 * 纯 Kotlin Bitmap 颜色采样、连拍触发器检测与模板裁剪掩膜（避免不必要的子进程开销）。
 */
internal object BitmapVisionUtils {

    fun sampleRegionColors(bitmap: Bitmap, roi: List<Int>): JsonObject {
        val x = roi[0].coerceIn(0, (bitmap.width - 1).coerceAtLeast(0))
        val y = roi[1].coerceIn(0, (bitmap.height - 1).coerceAtLeast(0))
        val w = roi[2].coerceIn(1, (bitmap.width - x).coerceAtLeast(1))
        val h = roi[3].coerceIn(1, (bitmap.height - y).coerceAtLeast(1))
        val count = w * h
        val pixels = IntArray(count)
        bitmap.getPixels(pixels, 0, w, x, y, w, h)

        val bArr = IntArray(count)
        val gArr = IntArray(count)
        val rArr = IntArray(count)
        val hArr = IntArray(count)
        val sArr = IntArray(count)
        val vArr = IntArray(count)
        var sumB = 0.0
        var sumG = 0.0
        var sumR = 0.0
        var sumH = 0.0
        var sumS = 0.0
        var sumV = 0.0
        var creamCount = 0
        var charcoalCount = 0
        val hsvTmp = FloatArray(3)

        for (i in 0 until count) {
            val px = pixels[i]
            val r = Color.red(px)
            val g = Color.green(px)
            val b = Color.blue(px)
            bArr[i] = b
            gArr[i] = g
            rArr[i] = r
            sumB += b
            sumG += g
            sumR += r

            Color.RGBToHSV(r, g, b, hsvTmp)
            // 对齐 OpenCV HSV 范围：H in [0..179], S/V in [0..255]
            val oh = (hsvTmp[0] * 0.5f).roundToInt().coerceIn(0, 179)
            val os = (hsvTmp[1] * 255f).roundToInt().coerceIn(0, 255)
            val ov = (hsvTmp[2] * 255f).roundToInt().coerceIn(0, 255)
            hArr[i] = oh
            sArr[i] = os
            vArr[i] = ov
            sumH += oh
            sumS += os
            sumV += ov

            if (r >= 220 && g >= 210 && b >= 175 && r >= b) {
                creamCount++
            }
            if (isCharcoalPillPixel(r, g, b)) {
                charcoalCount++
            }
        }

        bArr.sort()
        gArr.sort()
        rArr.sort()
        hArr.sort()
        sArr.sort()
        vArr.sort()

        val medB = percentile(bArr, 0.5)
        val medG = percentile(gArr, 0.5)
        val medR = percentile(rArr, 0.5)

        return buildJsonObject {
            put("ok", true)
            put("source", "kotlin_bitmap")
            put("roi", buildJsonArray { add(JsonPrimitive(x)); add(JsonPrimitive(y)); add(JsonPrimitive(w)); add(JsonPrimitive(h)) })
            put("pixel_count", count)
            put(
                "bgr",
                buildJsonObject {
                    put("mean", doubleArrayJson(sumB / count, sumG / count, sumR / count))
                    put("p10", doubleArrayJson(percentile(bArr, 0.1), percentile(gArr, 0.1), percentile(rArr, 0.1)))
                    put("p50", doubleArrayJson(medB, medG, medR))
                    put("p90", doubleArrayJson(percentile(bArr, 0.9), percentile(gArr, 0.9), percentile(rArr, 0.9)))
                },
            )
            put(
                "hsv",
                buildJsonObject {
                    put("mean", doubleArrayJson(sumH / count, sumS / count, sumV / count))
                    put("p10", doubleArrayJson(percentile(hArr, 0.1), percentile(sArr, 0.1), percentile(vArr, 0.1)))
                    put("p50", doubleArrayJson(percentile(hArr, 0.5), percentile(sArr, 0.5), percentile(vArr, 0.5)))
                    put("p90", doubleArrayJson(percentile(hArr, 0.9), percentile(sArr, 0.9), percentile(vArr, 0.9)))
                },
            )
            put("median_r_over_b", round4(medR / max(1.0, medB)))
            put("median_b_minus_g", round4(medB - medG))
            put("median_g_minus_r", round4(medG - medR))
            put("cream_bubble_ratio", round4(creamCount.toDouble() / count))
            put("charcoal_pill_ratio", round4(charcoalCount.toDouble() / count))
        }
    }

    /** 炭棕交互胶囊实机恒定底色 RGB(54,47,43) / BGR(43,47,54) ±18 */
    fun isCharcoalPillPixel(r: Int, g: Int, b: Int): Boolean =
        abs(b - 43) <= 18 && abs(g - 47) <= 18 && abs(r - 54) <= 18 && r >= g - 2 && g >= b - 3

    /** 检测抛竿钮 (1136,546) 外圈 r=84 咬钩金环占比 */
    fun goldRingRatio(bitmap: Bitmap): Double {
        val sx = bitmap.width.toDouble() / UidMasker.REF_WIDTH
        val sy = bitmap.height.toDouble() / UidMasker.REF_HEIGHT
        val cx = CAST_BUTTON_X * sx
        val cy = CAST_BUTTON_Y * sy
        val radius = 84.0 * sy
        val samples = 36
        var hits = 0
        for (i in 0 until samples) {
            val angle = 2.0 * PI * i / samples
            val px = (cx + radius * cos(angle)).roundToInt().coerceIn(0, bitmap.width - 1)
            val py = (cy + radius * sin(angle)).roundToInt().coerceIn(0, bitmap.height - 1)
            val c = bitmap.getPixel(px, py)
            val r = Color.red(c)
            val g = Color.green(c)
            val b = Color.blue(c)
            if (r >= 200 && g >= 155 && (r - b) >= 85 && (g - b) >= 50) {
                hits++
            }
        }
        return round4(hits.toDouble() / samples)
    }

    /** 检测画面中部赶海钳/捕虫网亮黄水滴像素占比 */
    fun yellowBlobRatio(bitmap: Bitmap): Double {
        val x1 = (bitmap.width * 0.18).roundToInt().coerceIn(0, bitmap.width - 1)
        val y1 = (bitmap.height * 0.14).roundToInt().coerceIn(0, bitmap.height - 1)
        val x2 = (bitmap.width * 0.82).roundToInt().coerceIn(x1 + 1, bitmap.width)
        val y2 = (bitmap.height * 0.78).roundToInt().coerceIn(y1 + 1, bitmap.height)
        var hits = 0
        var total = 0
        var y = y1
        while (y < y2) {
            var x = x1
            while (x < x2) {
                val c = bitmap.getPixel(x, y)
                val r = Color.red(c)
                val g = Color.green(c)
                val b = Color.blue(c)
                if (r >= 210 && g >= 170 && b <= 110 && (r - b) >= 110) hits++
                total++
                x += 3
            }
            y += 3
        }
        return if (total == 0) 0.0 else round4(hits.toDouble() / total)
    }

    /** 检测右侧拾取区 `(650,240,500,320)` 炭棕交互胶囊占比 */
    fun brownPillRatio(bitmap: Bitmap): Double {
        val sx = bitmap.width.toDouble() / UidMasker.REF_WIDTH
        val sy = bitmap.height.toDouble() / UidMasker.REF_HEIGHT
        val x1 = (650 * sx).roundToInt().coerceIn(0, bitmap.width - 1)
        val y1 = (240 * sy).roundToInt().coerceIn(0, bitmap.height - 1)
        val x2 = (1150 * sx).roundToInt().coerceIn(x1 + 1, bitmap.width)
        val y2 = (560 * sy).roundToInt().coerceIn(y1 + 1, bitmap.height)
        var hits = 0
        var total = 0
        var y = y1
        while (y < y2) {
            var x = x1
            while (x < x2) {
                val c = bitmap.getPixel(x, y)
                if (isCharcoalPillPixel(Color.red(c), Color.green(c), Color.blue(c))) hits++
                total++
                x += 2
            }
            y += 2
        }
        return if (total == 0) 0.0 else round4(hits.toDouble() / total)
    }

    /** 两帧下采样平均绝对 RGB 帧差 */
    fun meanFrameDiff(a: Bitmap, b: Bitmap, roi: List<Int>? = null): Double {
        val minW = min(a.width, b.width)
        val minH = min(a.height, b.height)
        if (minW <= 0 || minH <= 0) return 0.0
        val x1 = roi?.get(0)?.coerceIn(0, minW - 1) ?: 0
        val y1 = roi?.get(1)?.coerceIn(0, minH - 1) ?: 0
        val x2 = roi?.let { (it[0] + it[2]).coerceIn(x1 + 1, minW) } ?: minW
        val y2 = roi?.let { (it[1] + it[3]).coerceIn(y1 + 1, minH) } ?: minH
        val step = max(1, min(x2 - x1, y2 - y1) / 80)
        var sum = 0.0
        var count = 0
        var y = y1
        while (y < y2) {
            var x = x1
            while (x < x2) {
                val ca = a.getPixel(x, y)
                val cb = b.getPixel(x, y)
                sum += (abs(Color.red(ca) - Color.red(cb)) +
                    abs(Color.green(ca) - Color.green(cb)) +
                    abs(Color.blue(ca) - Color.blue(cb))) / 3.0
                count++
                x += step
            }
            y += step
        }
        return if (count == 0) 0.0 else round4(sum / count)
    }

    /** 裁剪候选模板并按 `rgb | l | rgba_waterdrop` 处理掩膜 */
    fun cropWithMask(source: Bitmap, roi: List<Int>, maskMode: String): Bitmap {
        val x = roi[0].coerceIn(0, (source.width - 1).coerceAtLeast(0))
        val y = roi[1].coerceIn(0, (source.height - 1).coerceAtLeast(0))
        val w = roi[2].coerceIn(1, (source.width - x).coerceAtLeast(1))
        val h = roi[3].coerceIn(1, (source.height - y).coerceAtLeast(1))
        val raw = Bitmap.createBitmap(source, x, y, w, h)
        val mode = maskMode.lowercase(Locale.ROOT)
        if (mode == "rgb") return raw

        val out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        val pixels = IntArray(w * h)
        raw.getPixels(pixels, 0, w, 0, 0, w, h)
        if (raw !== source) raw.recycle()

        when (mode) {
            "l" -> {
                for (i in pixels.indices) {
                    val p = pixels[i]
                    val lum = (0.299 * Color.red(p) + 0.587 * Color.green(p) + 0.114 * Color.blue(p))
                        .roundToInt()
                        .coerceIn(0, 255)
                    pixels[i] = Color.argb(255, lum, lum, lum)
                }
            }

            "rgba_waterdrop" -> {
                // 保留水滴形前景（亮黄外环 + 中心图标区域），四角外背景置透明
                val cx = (w - 1) * 0.5
                val cy = (h - 1) * 0.44
                val rx = max(1.0, w * 0.48)
                val ry = max(1.0, h * 0.44)
                for (py in 0 until h) {
                    for (px in 0 until w) {
                        val idx = py * w + px
                        val c = pixels[idx]
                        val r = Color.red(c)
                        val g = Color.green(c)
                        val b = Color.blue(c)
                        val dx = (px - cx) / rx
                        val dy = (py - cy) / ry
                        val inUpperCircle = dx * dx + dy * dy <= 1.0
                        val inLowerTip = py >= cy && abs(px - cx) <= rx * (1.0 - ((py - cy) / max(1.0, h - cy))).coerceAtLeast(0.0)
                        val isWarmIcon = r >= 185 && g >= 145 && (r - b) >= 70
                        val keep = inUpperCircle || inLowerTip || isWarmIcon
                        pixels[idx] = if (keep) Color.argb(255, r, g, b) else Color.argb(0, 0, 0, 0)
                    }
                }
            }

            else -> {
                out.recycle()
                throw IllegalArgumentException("Invalid mask_mode '$maskMode'; expected rgb, l, or rgba_waterdrop")
            }
        }
        out.setPixels(pixels, 0, w, 0, 0, w, h)
        return out
    }

    private fun percentile(sorted: IntArray, q: Double): Double {
        if (sorted.isEmpty()) return 0.0
        val idx = ((sorted.size - 1) * q).roundToInt().coerceIn(0, sorted.size - 1)
        return sorted[idx].toDouble()
    }

    private fun doubleArrayJson(a: Double, b: Double, c: Double): JsonArray = buildJsonArray {
        add(JsonPrimitive(round4(a)))
        add(JsonPrimitive(round4(b)))
        add(JsonPrimitive(round4(c)))
    }
}
