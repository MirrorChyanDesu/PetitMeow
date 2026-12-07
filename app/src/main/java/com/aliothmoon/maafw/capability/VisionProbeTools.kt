package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.runner.PetitAgentEnv
import kotlinx.coroutines.delay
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
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.File
import java.util.Locale

private val FULL_FRAME_ROI = listOf(0, 0, UidMasker.REF_WIDTH, UidMasker.REF_HEIGHT)

/**
 * 8 个离线视觉探针、OCR、连拍、模板裁剪与状态轮询工具（`PermissionTier.VIRTUAL_DISPLAY_CONTROL`，契约 §6.3 后半部分）。
 * 与 `VirtualDisplayTools.kt` 的 15 个工具合共 23 个。
 */
internal fun buildVisionProbeTools(platform: CapabilityPlatform): List<CapabilityTool> = listOf(
    CapabilityTool(
        name = "inspect_water_vision",
        description = "Inspect ocean/river segmentation, fish shadow detection, and beach collectibles via libpetit_agent.so --probe.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "image_path" to propString("Optional path inside mcp_captures/on_error/templates; captures a fresh frame when omitted."),
                "mode" to propString("Water segmentation mode (default both).", listOf("both", "ocean", "river")),
                "use_onnx" to propBool("Enable ONNX fish shadow detector if present (default true)."),
                "include_beach_collectibles" to propBool("Include beach collectible candidates (default true)."),
            ),
        ),
        execute = { ctx, args -> catchingArgs { executeInspectWaterVision(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "ocr_game_region",
        description = "Run offline PP-OCRv6 over a live or saved screenshot ROI; automatically filters bottom-right UID boxes and scrubs text via TelemetryScrubber.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "image_path" to propString("Optional image path inside allowed directories; captures live frame when omitted."),
                "roi" to propArray("Region [x, y, w, h] (default [0, 0, 1280, 720]).", propInt("Pixel coordinate."), 4, 4),
                "expected" to propArray("Non-empty list of regex patterns (default [\".*\"]).", propString("Regex pattern."), 1, 32),
            ),
        ),
        execute = { ctx, args -> catchingArgs { executeOcrGameRegion(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "sample_region_colors",
        description = "Compute BGR/HSV statistics, channel ratios, cream bubble ratio, and charcoal interact pill ratio via fast Kotlin Bitmap sampling or optional --probe.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "roi" to propArray("Required region [x, y, w, h].", propInt("Pixel coordinate."), 4, 4),
                "image_path" to propString("Optional image path inside allowed directories; captures live frame when omitted."),
                "use_probe" to propBool("Set true to force C++ libpetit_agent.so --probe instead of fast Kotlin Bitmap sampling (default false)."),
            ),
            required = listOf("roi"),
        ),
        execute = { ctx, args -> catchingArgs { executeSampleRegionColors(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "match_template_region",
        description = "Run multi-scale template matching (CCoeffNormed + SqDiffNormed) via libpetit_agent.so --probe.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "template" to propString("Template path relative to overrides/images or resource/image (e.g. fishing/bite_icon.png)."),
                "roi" to propArray("Optional search region [x, y, w, h] (default full frame).", propInt("Pixel coordinate."), 4, 4),
                "image_path" to propString("Optional image path; captures live frame when omitted."),
                "mode" to propString("Channel matching mode (default auto).", listOf("auto", "bgr", "gray", "rgba")),
                "scales" to propArray("Optional scale factors (default [1.0]).", propNumber("Scale factor.", 0.25, 4.0), 1, 16),
            ),
            required = listOf("template"),
        ),
        execute = { ctx, args -> catchingArgs { executeMatchTemplateRegion(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "detect_game_state",
        description = "Summarize single-frame game state (dialogue, choices, text modal, pickup pills, jump, sprint, bite/gold ring, catch icons, bobber, food, beacon, incoming call, ocean/river) via --probe.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "image_path" to propString("Optional image path; captures live frame when omitted."),
            ),
        ),
        execute = { ctx, args -> catchingArgs { executeDetectGameState(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "capture_burst_frames",
        description = "Capture 2..20 consecutive frames to mcp_captures/ (UID masked by default) with optional transient event trigger (gold_ring|yellow_blob|brown_pill|frame_diff).",
        category = ToolCategory.VIRTUAL_DISPLAY,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "count" to propInt("Number of frames to capture (2..20, default 5).", min = 2, max = 20),
                "interval_ms" to propInt("Interval between frames in ms (50..1000, default 150).", min = 50, max = 1000),
                "trigger" to propString(
                    "Optional trigger metric.",
                    listOf("none", "gold_ring", "yellow_blob", "brown_pill", "frame_diff"),
                ),
                "timeout_s" to propNumber("Overall burst timeout in seconds (1..15, default 10).", min = 1.0, max = 15.0),
                "mask_uid" to propBool("Mask bottom-right UID corner (default true)."),
                "stop_on_trigger" to propBool("Stop early as soon as a frame triggers (default false)."),
            ),
        ),
        execute = { ctx, args -> catchingArgs { executeCaptureBurstFrames(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "crop_and_test_template",
        description = "Crop candidate template from an image (rgb|l|rgba_waterdrop), benchmark against positive/negative frames via --probe test_template, and optionally save to overrides/images/<rel> with backup.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "image_path" to propString("Source screenshot path inside allowed directories."),
                "roi" to propArray("Crop rectangle [x, y, w, h].", propInt("Pixel coordinate."), 4, 4),
                "mask_mode" to propString("Output mask mode (default rgb).", listOf("rgb", "l", "rgba_waterdrop")),
                "positive_frames" to propArray("Optional list of positive frame paths.", propString("Frame path."), 0, 50),
                "negative_frames" to propArray("Optional list of negative frame paths.", propString("Frame path."), 0, 50),
                "test_roi" to propArray("Optional search ROI [x, y, w, h] for test_template.", propInt("Pixel coordinate."), 4, 4),
                "scales" to propArray("Optional scale list (e.g. [0.85, 0.92, 1.0, 1.08, 1.15]).", propNumber("Scale.", 0.25, 4.0), 1, 16),
                "save_override_rel" to propString("Optional relative path under overrides/images/ to save template (strict path traversal guard)."),
            ),
            required = listOf("image_path", "roi"),
        ),
        execute = { ctx, args -> catchingArgs { executeCropAndTestTemplate(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "wait_for_ui_state",
        description = "Poll the live display server-side (1..30s) until an ocr, template, game_state, or frame stability condition matches.",
        category = ToolCategory.VISION_AND_OCR,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "condition" to propString("Wait condition type.", listOf("ocr", "template", "game_state", "stable")),
                "roi" to propArray("Optional region [x, y, w, h].", propInt("Pixel coordinate."), 4, 4),
                "expected" to propArray("Expected regex list for condition='ocr'.", propString("Regex."), 1, 16),
                "template" to propString("Template relative path for condition='template'."),
                "min_score" to propNumber("Minimum CC score for condition='template' (0..1, default 0.75).", min = 0.0, max = 1.0),
                "state_field" to propString("Dot-separated JSON path for condition='game_state' (e.g. has_bite_icon, incoming_call.detected)."),
                "state_value" to propAny("Optional expected value for state_field (default checks truthy / non-null)."),
                "max_diff" to propNumber("Maximum mean frame diff for condition='stable' (default 1.5).", min = 0.0, max = 100.0),
                "timeout_s" to propNumber("Maximum wait duration in seconds (1..30, default 10).", min = 1.0, max = 30.0),
                "poll_interval_ms" to propInt("Polling interval in ms (150..1000, default 300).", min = 150, max = 1000),
            ),
            required = listOf("condition"),
        ),
        execute = { ctx, args -> catchingArgs { executeWaitForUiState(platform, ctx, args) } },
    ),
)

private suspend fun resolveOrCaptureFrame(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    rawImagePath: String?,
    tag: String,
): Result<File> {
    if (!rawImagePath.isNullOrBlank()) {
        return runCatching {
            resolveSafeReadImageFile(rawImagePath, platform.appFilesRoot(), platform.piRootOrNull())
        }
    }
    return ctx.captureScreen(tag = tag, maskUid = true, drawGrid = false, format = "png", quality = 100)
        .map { File(it.path) }
}

private suspend fun executeInspectWaterVision(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val mode = (args.optString("mode") ?: "both").lowercase(Locale.ROOT)
    require(mode in setOf("both", "ocean", "river")) { "mode must be both, ocean, or river" }
    val useOnnx = args.optBool("use_onnx", true)
    val includeBeach = args.optBool("include_beach_collectibles", true)
    val imageFile = resolveOrCaptureFrame(platform, ctx, args.optString("image_path"), "water")
        .getOrElse { return mapPlatformFailure(it) }

    val req = buildJsonObject {
        put("op", "inspect_water_vision")
        put("image_path", imageFile.absolutePath)
        put("mode", mode)
        put("use_onnx", useOnnx)
        put("include_beach_collectibles", includeBeach)
    }
    val probeRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(withImagePath(probeRes, imageFile.absolutePath))
}

private suspend fun executeOcrGameRegion(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val roi = args.optRoi("roi", FULL_FRAME_ROI) ?: FULL_FRAME_ROI
    val expected = args.optStringList("expected") ?: listOf(".*")
    require(expected.isNotEmpty() && expected.all { it.isNotEmpty() }) {
        "expected must be a non-empty array of regex strings"
    }
    for (pat in expected) {
        runCatching { Regex(pat) }.getOrElse { err ->
            throw IllegalArgumentException("Invalid regex pattern '$pat': ${err.message}")
        }
    }
    val imageFile = resolveOrCaptureFrame(platform, ctx, args.optString("image_path"), "ocr")
        .getOrElse { return mapPlatformFailure(it) }

    return ctx.runOcr(imageFile.absolutePath, roi, expected).fold(
        onSuccess = { CapabilityResult.Success(it) },
        onFailure = ::mapPlatformFailure,
    )
}

private suspend fun executeSampleRegionColors(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val roi = args.optRoi("roi")
        ?: throw IllegalArgumentException("Missing required argument 'roi' [x, y, w, h]")
    val useProbe = args.optBool("use_probe", false)
    val imageFile = resolveOrCaptureFrame(platform, ctx, args.optString("image_path"), "color")
        .getOrElse { return mapPlatformFailure(it) }

    if (!useProbe) {
        val fast = platform.sampleColorsBitmap(imageFile, roi)
        if (fast.isSuccess) {
            return CapabilityResult.Success(withImagePath(fast.getOrThrow(), imageFile.absolutePath))
        }
    }

    val req = buildJsonObject {
        put("op", "sample_region_colors")
        put("image_path", imageFile.absolutePath)
        put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
    }
    val probeRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(withImagePath(probeRes, imageFile.absolutePath))
}

private suspend fun executeMatchTemplateRegion(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val piRoot = platform.piRootOrNull()
        ?: return CapabilityResult.Failure("pi_not_installed", "PI root directory is not installed")
    val tplFile = resolveSafeTemplateFile(args.reqString("template"), piRoot)
    val roi = args.optRoi("roi")
    val mode = (args.optString("mode") ?: "auto").lowercase(Locale.ROOT)
    require(mode in setOf("auto", "bgr", "gray", "rgba")) {
        "mode must be auto, bgr, gray, or rgba"
    }
    val scales = parseScales(args["scales"]) ?: listOf(1.0)
    val imageFile = resolveOrCaptureFrame(platform, ctx, args.optString("image_path"), "match")
        .getOrElse { return mapPlatformFailure(it) }

    val req = buildJsonObject {
        put("op", "match_template_region")
        put("image_path", imageFile.absolutePath)
        put("template_path", tplFile.absolutePath)
        if (roi != null) put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
        put("mode", mode)
        put("scales", buildJsonArray { scales.forEach { add(JsonPrimitive(it)) } })
    }
    val probeRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(withImagePath(probeRes, imageFile.absolutePath))
}

private suspend fun executeDetectGameState(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val imageFile = resolveOrCaptureFrame(platform, ctx, args.optString("image_path"), "state")
        .getOrElse { return mapPlatformFailure(it) }
    val req = buildJsonObject {
        put("op", "detect_game_state")
        put("image_path", imageFile.absolutePath)
    }
    val probeRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(withImagePath(probeRes, imageFile.absolutePath))
}

private suspend fun executeCaptureBurstFrames(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val count = args.optInt("count", 5) ?: 5
    require(count in 2..20) { "count must be in 2..20" }
    val intervalMs = args.optInt("interval_ms", 150) ?: 150
    require(intervalMs in 50..1000) { "interval_ms must be in 50..1000" }
    val trigger = (args.optString("trigger") ?: "none").lowercase(Locale.ROOT)
    require(trigger in setOf("none", "gold_ring", "yellow_blob", "brown_pill", "frame_diff")) {
        "trigger must be none|gold_ring|yellow_blob|brown_pill|frame_diff"
    }
    val timeoutS = args.optDouble("timeout_s", 10.0) ?: 10.0
    require(timeoutS in 1.0..15.0) { "timeout_s must be in 1.0..15.0" }
    val maskUid = args.optBool("mask_uid", true)
    val stopOnTrigger = args.optBool("stop_on_trigger", false)

    val deadline = System.currentTimeMillis() + (timeoutS * 1000.0).toLong()
    val frames = ArrayList<JsonObject>(count)
    var prevFile: File? = null
    var triggeredCount = 0

    for (i in 0 until count) {
        if (i > 0 && System.currentTimeMillis() >= deadline) break
        val captured = ctx.captureScreen(
            tag = "burst_${i + 1}",
            maskUid = maskUid,
            drawGrid = false,
            format = "png",
            quality = 100,
        ).getOrElse { return mapPlatformFailure(it) }

        val curFile = File(captured.path)
        val (triggered, metric) = if (trigger == "none") {
            false to 0.0
        } else {
            platform.computeBurstMetric(curFile, prevFile, trigger)
                .getOrElse { return mapPlatformFailure(it) }
        }
        if (triggered) triggeredCount++
        frames += buildJsonObject {
            put("index", i)
            put("path", captured.path)
            put("triggered", triggered)
            put("metric", round4(metric))
            put("uid_masked", captured.uidMasked)
            put("timestamp_ms", System.currentTimeMillis())
        }
        prevFile = curFile
        if (stopOnTrigger && triggered) break
        if (i + 1 < count) {
            val remaining = deadline - System.currentTimeMillis()
            if (remaining <= 0L) break
            delay(minOf(intervalMs.toLong(), remaining))
        }
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("count", frames.size)
            put("requested_count", count)
            put("trigger", trigger)
            put("triggered_count", triggeredCount)
            put("frames", JsonArray(frames))
        },
    )
}

private suspend fun executeCropAndTestTemplate(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val rawImage = args.reqString("image_path")
    val roi = args.optRoi("roi")
        ?: throw IllegalArgumentException("Missing required argument 'roi' [x, y, w, h]")
    val maskMode = (args.optString("mask_mode") ?: "rgb").lowercase(Locale.ROOT)
    require(maskMode in setOf("rgb", "l", "rgba_waterdrop")) {
        "mask_mode must be rgb, l, or rgba_waterdrop"
    }
    val saveOverrideRel = args.optString("save_override_rel")
    val piRoot = platform.piRootOrNull()
    // 提前校验保存路径防穿越，任何越界在读图/落盘前直接拒绝
    val overrideTarget: File? = if (saveOverrideRel != null) {
        val root = piRoot ?: return CapabilityResult.Failure("pi_not_installed", "PI root directory is not installed")
        resolveSafeOverrideImageTarget(saveOverrideRel, root)
    } else {
        null
    }

    val sourceFile = resolveSafeReadImageFile(rawImage, platform.appFilesRoot(), piRoot)
    val positiveFiles = args.optStringList("positive_frames").orEmpty().map {
        resolveSafeReadImageFile(it, platform.appFilesRoot(), piRoot)
    }
    val negativeFiles = args.optStringList("negative_frames").orEmpty().map {
        resolveSafeReadImageFile(it, platform.appFilesRoot(), piRoot)
    }
    val testRoi = args.optRoi("test_roi")
    val scales = parseScales(args["scales"])

    val tmpDir = File(platform.cacheDir(), "probe-tmp").apply { mkdirs() }
    val tmpTemplate = File(tmpDir, "crop_tpl_${System.nanoTime()}.png")
    try {
        val (tw, th) = platform.cropTemplateFile(sourceFile, roi, maskMode, tmpTemplate)
            .getOrElse { return mapPlatformFailure(it) }

        val probeMode = when (maskMode) {
            "l" -> "gray"
            "rgba_waterdrop" -> "rgba"
            else -> "bgr"
        }

        val probeData: JsonObject? = if (positiveFiles.isNotEmpty() || negativeFiles.isNotEmpty()) {
            val req = buildJsonObject {
                put("op", "test_template")
                put("image_path", sourceFile.absolutePath)
                put("template_path", tmpTemplate.absolutePath)
                put("mode", probeMode)
                if (testRoi != null) put("roi", buildJsonArray { testRoi.forEach { add(JsonPrimitive(it)) } })
                if (scales != null) put("scales", buildJsonArray { scales.forEach { add(JsonPrimitive(it)) } })
                put("positive_frames", buildJsonArray { positiveFiles.forEach { add(JsonPrimitive(it.absolutePath)) } })
                put("negative_frames", buildJsonArray { negativeFiles.forEach { add(JsonPrimitive(it.absolutePath)) } })
            }
            ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
        } else {
            null
        }

        var backupPath: String? = null
        if (overrideTarget != null && piRoot != null) {
            if (overrideTarget.isFile) {
                val backupDir = File(PetitAgentEnv.overridesDir(piRoot), "backups/images").apply { mkdirs() }
                val backupFile = File(backupDir, "${overrideTarget.nameWithoutExtension}_${System.currentTimeMillis()}.png")
                overrideTarget.copyTo(backupFile, overwrite = true)
                backupPath = backupFile.name
            }
            overrideTarget.parentFile?.mkdirs()
            val staged = File(overrideTarget.parentFile, "${overrideTarget.name}.tmp")
            tmpTemplate.copyTo(staged, overwrite = true)
            if (!staged.renameTo(overrideTarget)) {
                staged.copyTo(overrideTarget, overwrite = true)
                staged.delete()
            }
        }

        return CapabilityResult.Success(
            buildJsonObject {
                put("ok", true)
                put("source_image", sourceFile.absolutePath)
                put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
                put("mask_mode", maskMode)
                put("probe_mode", probeMode)
                put("template_size", buildJsonArray { add(JsonPrimitive(tw)); add(JsonPrimitive(th)) })
                if (overrideTarget != null) {
                    put("saved_override", saveOverrideRel)
                    put("saved_path", overrideTarget.absolutePath)
                    if (backupPath != null) put("previous_backup", backupPath)
                }
                if (probeData != null) {
                    put("test_result", probeData)
                    probeData["min_positive_cc"]?.let { put("min_positive_cc", it) }
                    probeData["max_negative_cc"]?.let { put("max_negative_cc", it) }
                    probeData["separation_margin"]?.let { put("separation_margin", it) }
                }
            },
        )
    } finally {
        runCatching { tmpTemplate.delete() }
    }
}

private suspend fun executeWaitForUiState(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val condition = args.reqString("condition").lowercase(Locale.ROOT)
    require(condition in setOf("ocr", "template", "game_state", "stable")) {
        "condition must be ocr|template|game_state|stable"
    }
    val roi = args.optRoi("roi")
    val timeoutS = args.optDouble("timeout_s", 10.0) ?: 10.0
    require(timeoutS in 1.0..30.0) { "timeout_s must be in 1.0..30.0" }
    val pollMs = args.optInt("poll_interval_ms", 300) ?: 300
    require(pollMs in 150..1000) { "poll_interval_ms must be in 150..1000" }

    // 启动轮询前先校验条件专属参数
    val expected = if (condition == "ocr") {
        val list = args.optStringList("expected")
        require(!list.isNullOrEmpty() && list.all { it.isNotEmpty() }) {
            "expected regex list is required for condition='ocr'"
        }
        list.forEach { pat ->
            runCatching { Regex(pat) }.getOrElse { throw IllegalArgumentException("Invalid regex '$pat'") }
        }
        list
    } else {
        emptyList()
    }

    val tplFile: File? = if (condition == "template") {
        val piRoot = platform.piRootOrNull()
            ?: return CapabilityResult.Failure("pi_not_installed", "PI root directory is not installed")
        resolveSafeTemplateFile(args.reqString("template"), piRoot)
    } else {
        null
    }
    val minScore = (args.optDouble("min_score", 0.75) ?: 0.75).coerceIn(0.0, 1.0)
    val stateField = if (condition == "game_state") args.reqString("state_field") else null
    val stateValue = args["state_value"]
    val maxDiff = (args.optDouble("max_diff", 1.5) ?: 1.5).coerceAtLeast(0.0)

    val startMs = System.currentTimeMillis()
    val deadline = startMs + (timeoutS * 1000.0).toLong()
    var polls = 0
    var lastFrame: File? = null
    var lastDetail: JsonObject = buildJsonObject {}

    while (true) {
        val captured = ctx.captureScreen(
            tag = "wait_$condition",
            maskUid = true,
            drawGrid = false,
            format = "png",
            quality = 100,
        ).getOrElse { return mapPlatformFailure(it) }
        val curFile = File(captured.path)
        polls++

        val matched = when (condition) {
            "ocr" -> {
                val ocrRes = ctx.runOcr(curFile.absolutePath, roi ?: FULL_FRAME_ROI, expected)
                    .getOrElse { return mapPlatformFailure(it) }
                lastDetail = ocrRes
                (ocrRes["count"]?.jsonPrimitive?.intOrNull ?: 0) > 0
            }

            "template" -> {
                val req = buildJsonObject {
                    put("op", "match_template_region")
                    put("image_path", curFile.absolutePath)
                    put("template_path", tplFile!!.absolutePath)
                    if (roi != null) put("roi", buildJsonArray { roi.forEach { add(JsonPrimitive(it)) } })
                    put("mode", "auto")
                }
                val matchRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
                lastDetail = matchRes
                val cc = matchRes["cc_score"]?.jsonPrimitive?.doubleOrNull ?: 0.0
                cc >= minScore
            }

            "game_state" -> {
                val req = buildJsonObject {
                    put("op", "detect_game_state")
                    put("image_path", curFile.absolutePath)
                }
                val stRes = ctx.runProbe(req).getOrElse { return mapPlatformFailure(it) }
                lastDetail = stRes
                val actual = lookupDotPath(stRes, stateField!!)
                matchesExpectedState(actual, stateValue)
            }

            "stable" -> {
                val prev = lastFrame
                if (prev == null) {
                    lastDetail = buildJsonObject { put("diff", -1.0) }
                    false
                } else {
                    val diff = platform.meanFrameDiff(prev, curFile, roi)
                        .getOrElse { return mapPlatformFailure(it) }
                    lastDetail = buildJsonObject { put("diff", round4(diff)); put("max_diff", round4(maxDiff)) }
                    diff <= maxDiff
                }
            }

            else -> false
        }

        if (matched) {
            return CapabilityResult.Success(
                buildJsonObject {
                    put("matched", true)
                    put("condition", condition)
                    put("polls", polls)
                    put("elapsed_ms", (System.currentTimeMillis() - startMs).coerceAtLeast(0L))
                    put("detail", lastDetail)
                    put("frame_path", curFile.absolutePath)
                },
            )
        }

        // 清理中间轮询帧，只保留上一帧与最终帧
        if (lastFrame != null && lastFrame != curFile) {
            runCatching { lastFrame.delete() }
        }
        lastFrame = curFile

        val remaining = deadline - System.currentTimeMillis()
        if (remaining <= 0L) {
            return CapabilityResult.Success(
                buildJsonObject {
                    put("matched", false)
                    put("condition", condition)
                    put("polls", polls)
                    put("elapsed_ms", (System.currentTimeMillis() - startMs).coerceAtLeast(0L))
                    put("detail", lastDetail)
                    put("frame_path", curFile.absolutePath)
                },
            )
        }
        delay(minOf(pollMs.toLong(), remaining))
    }
}

private fun parseScales(el: JsonElement?): List<Double>? {
    if (el == null || el is JsonNull) return null
    val arr = el as? JsonArray ?: throw IllegalArgumentException("scales must be an array of numbers")
    require(arr.size in 1..16) { "scales must contain 1..16 factors" }
    return arr.mapIndexed { idx, item ->
        val p = item as? JsonPrimitive
        val v = p?.takeIf { !it.isString }?.doubleOrNull
            ?: throw IllegalArgumentException("scales[$idx] must be a number")
        require(v.isFinite() && v in 0.25..4.0) { "scales[$idx] must be in 0.25..4.0" }
        v
    }
}

private fun withImagePath(obj: JsonObject, imagePath: String): JsonObject {
    if ("image_path" in obj) return obj
    val map = LinkedHashMap<String, JsonElement>(obj.size + 1)
    map["image_path"] = JsonPrimitive(imagePath)
    map.putAll(obj)
    return JsonObject(map)
}

internal fun lookupDotPath(root: JsonObject, path: String): JsonElement? {
    var cur: JsonElement? = root
    for (seg in path.split('.')) {
        val key = seg.trim()
        if (key.isEmpty()) return null
        cur = (cur as? JsonObject)?.get(key) ?: return null
    }
    return cur
}

internal fun matchesExpectedState(actual: JsonElement?, expected: JsonElement?): Boolean {
    if (expected == null) {
        return when (actual) {
            null, is JsonNull -> false
            is JsonPrimitive -> actual.booleanOrNull
                ?: actual.doubleOrNull?.let { it != 0.0 }
                ?: actual.content.isNotEmpty()
            is JsonArray -> actual.isNotEmpty()
            is JsonObject -> actual.isNotEmpty()
        }
    }
    if (expected is JsonNull) return actual == null || actual is JsonNull
    if (actual == null || actual is JsonNull) return false
    if (expected is JsonPrimitive && actual is JsonPrimitive) {
        if (expected.booleanOrNull != null && actual.booleanOrNull != null) {
            return expected.booleanOrNull == actual.booleanOrNull
        }
        if (!expected.isString && !actual.isString && expected.doubleOrNull != null && actual.doubleOrNull != null) {
            return kotlin.math.abs(expected.doubleOrNull!! - actual.doubleOrNull!!) < 1e-6
        }
        return expected.content == actual.content
    }
    return actual == expected
}
