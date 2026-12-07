package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.project.ZipSafety
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.io.File
import java.io.IOException
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

internal const val MAX_QUEUE_ITEMS = 20

/**
 * 15 个虚拟屏管理、输入控制与任务执行工具（`PermissionTier.VIRTUAL_DISPLAY_CONTROL`，契约 §6.3 前半部分）。
 * 与 `VisionProbeTools.kt` 的 8 个探针/视觉工具合共 23 个。
 */
internal fun buildVirtualDisplayTools(platform: CapabilityPlatform): List<CapabilityTool> = listOf(
    CapabilityTool(
        name = "get_virtual_display_status",
        description = "Return active MaaFwVirtualDisplay id, resolution, DPI, flag tier, target package installation, occupancy, and visible packages.",
        category = ToolCategory.VIRTUAL_DISPLAY,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "package_name" to propString("Optional target package name (default com.miHoYo.Planet)."),
            ),
        ),
        execute = { _, args -> catchingArgs { executeGetVirtualDisplayStatus(platform, args) } },
    ),
    CapabilityTool(
        name = "capture_game_screen",
        description = "Capture the game display to mcp_captures/ (UID masked by default), with optional 40/80px grid overlay, PNG/JPEG format, and inline_base64.",
        category = ToolCategory.VIRTUAL_DISPLAY,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "tag" to propString("Optional filename tag prefix."),
                "mask_uid" to propBool("Black out bottom-right UID corner (default true)."),
                "draw_grid" to propBool("Draw normalized 720p coordinate grid overlay (default false)."),
                "grid_step" to propInt("Grid spacing in 720p px when draw_grid=true (40 or 80, default 80).", min = 20, max = 320),
                "format" to propString("Output format (default png).", listOf("png", "jpeg")),
                "quality" to propInt("JPEG quality 1..100 (default 92).", min = 1, max = 100),
                "inline_base64" to propBool("Include inline base64 image block in response (default false)."),
            ),
        ),
        execute = { ctx, args -> catchingArgs { executeCaptureGameScreen(platform, ctx, args) } },
    ),
    CapabilityTool(
        name = "move_camera",
        description = "Rotate/pan camera from safe center (660,290), splitting large moves into segments (|dx|<=220, |dy|<=130). Supports degrees (~5.0 px/deg).",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "dx" to propInt("Horizontal pixel delta in 720p space (-4000..4000).", min = -4000, max = 4000),
                "dy" to propInt("Vertical pixel delta in 720p space (-1500..1500).", min = -1500, max = 1500),
                "degrees" to propNumber("Horizontal angle in degrees (converted via 5.0 px/deg; mutually exclusive with dx).", min = -720.0, max = 720.0),
                "steps" to propInt("Optional minimum drag segments (1..24).", min = 1, max = 24),
            ),
        ),
        execute = { _, args -> catchingArgs { executeMoveCamera(platform, args) } },
    ),
    CapabilityTool(
        name = "game_click",
        description = "Tap or long-press at normalized 1280x720 coordinates (hold_seconds 0.02..2.5) with try/finally release.",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "x" to propInt("Normalized X coordinate (0..1279).", min = 0, max = 1279),
                "y" to propInt("Normalized Y coordinate (0..719).", min = 0, max = 719),
                "hold_seconds" to propNumber("Press duration in seconds (0.02..2.5, default 0.04).", min = 0.02, max = 2.5),
                "contact" to propInt("Touch contact slot (0..1, default 0).", min = 0, max = 1),
            ),
            required = listOf("x", "y"),
        ),
        execute = { _, args -> catchingArgs { executeGameClick(platform, args) } },
    ),
    CapabilityTool(
        name = "run_task_entry",
        description = "Synchronously execute a single public task entry with timeout protection (5..300s) and return scrubbed logs.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "task" to propString("Public task name to run."),
                "param_override" to propObject("Optional pipeline_override JSON patch merged after session overrides."),
                "timeout_seconds" to propInt("Execution timeout in seconds (5..300, default 60).", min = 5, max = 300),
            ),
            required = listOf("task"),
        ),
        execute = { _, args -> catchingArgs { executeRunTaskEntry(platform, args) } },
    ),
    CapabilityTool(
        name = "start_task",
        description = "Asynchronously start a single public task (timeout 10..28800s, default 1800s).",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "task" to propString("Public task name to start."),
                "use_saved_config" to propBool("Inherit option values from active configuration page when present (default true)."),
                "param_override" to propObject("Optional pipeline_override JSON patch."),
                "timeout_seconds" to propInt("Max duration in seconds (10..28800, default 1800).", min = 10, max = 28_800),
            ),
            required = listOf("task"),
        ),
        execute = { _, args -> catchingArgs { executeStartTask(platform, args) } },
    ),
    CapabilityTool(
        name = "start_task_queue",
        description = "Asynchronously execute a sequential queue of 1..20 public tasks with optional stop_on_error, loop_config, and start_from_index.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "items" to propArray(
                    "List of 1..20 task names or objects {task, use_saved_config?, param_override?}.",
                    propAny("Task name string or object."),
                    minItems = 1,
                    maxItems = MAX_QUEUE_ITEMS,
                ),
                "stop_on_error" to propBool("Stop remaining items on first failure (default true)."),
                "loop_config" to propObject("Optional loop config {enabled, count, interval_secs, stop_on_error}."),
                "start_from_index" to propInt("0-based starting item index (default 0).", min = 0, max = MAX_QUEUE_ITEMS - 1),
            ),
            required = listOf("items"),
        ),
        execute = { _, args -> catchingArgs { executeStartTaskQueue(platform, args) } },
    ),
    CapabilityTool(
        name = "stop_task",
        description = "Gracefully stop the currently running task or queue and wait until idle.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "wait_seconds" to propNumber("Seconds to wait for shutdown (0.5..20, default 8).", min = 0.5, max = 20.0),
            ),
        ),
        execute = { _, args -> catchingArgs { executeStopTask(platform, args) } },
    ),
    CapabilityTool(
        name = "restart_task",
        description = "Stop any running task, optionally reload runtime resources, and relaunch specified task/queue or the active configuration page.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "task" to propString("Optional single public task name to relaunch."),
                "items" to propArray("Optional queue items to relaunch (1..20).", propAny("Task name or object."), minItems = 1, maxItems = MAX_QUEUE_ITEMS),
                "reload_resources" to propBool("Reload ProjectRepository and clear OCR cache before starting (default false)."),
                "wait_seconds" to propNumber("Seconds to wait for previous task stop (0.5..20, default 8).", min = 0.5, max = 20.0),
            ),
        ),
        execute = { _, args -> catchingArgs { executeRestartTask(platform, args) } },
    ),
    CapabilityTool(
        name = "manage_virtual_display",
        description = "Create, recreate, or stop MaaFwVirtualDisplay, or launch/focus/stop a whitelisted game package on it.",
        category = ToolCategory.VIRTUAL_DISPLAY,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "action" to propString(
                    "Lifecycle action.",
                    listOf("create", "recreate", "stop", "launch_app", "focus_app", "stop_app"),
                ),
                "preset" to propString("Optional resolution preset for create/recreate.", listOf("720P", "1080P")),
                "package_name" to propString("Whitelisted target package (default com.miHoYo.Planet)."),
                "force_stop" to propBool("Force-stop target before launch if running on another display (default true)."),
            ),
            required = listOf("action"),
        ),
        execute = { _, args -> catchingArgs { executeManageVirtualDisplay(platform, args) } },
    ),
    CapabilityTool(
        name = "game_joystick_move",
        description = "Hold and drag virtual joystick centered at (266,523) by angle_deg, direction (N..NW), or dx/dy with optional auto_jump at (992,411).",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "angle_deg" to propNumber("Angle in degrees (0=E, 90=N, 180=W, 270=S)."),
                "direction" to propString("8-way cardinal direction.", listOf("N", "NE", "E", "SE", "S", "SW", "W", "NW")),
                "dx" to propNumber("Direction vector X component."),
                "dy" to propNumber("Direction vector Y component."),
                "duration_s" to propNumber("Move duration in seconds (0.05..8.0).", min = 0.05, max = 8.0),
                "radius_ratio" to propNumber("Stick deflection ratio (0.1..1.0, default 1.0).", min = 0.1, max = 1.0),
                "auto_jump" to propBool("Periodically tap jump button (992,411) while moving (default false)."),
            ),
            required = listOf("duration_s"),
        ),
        execute = { _, args -> catchingArgs { executeJoystickMove(platform, args) } },
    ),
    CapabilityTool(
        name = "game_swipe",
        description = "Perform a smooth single-finger swipe in normalized 1280x720 coordinates with optional hold_before_s and hold_after_s.",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "x1" to propInt("Start X (0..1279).", min = 0, max = 1279),
                "y1" to propInt("Start Y (0..719).", min = 0, max = 719),
                "x2" to propInt("End X (0..1279).", min = 0, max = 1279),
                "y2" to propInt("End Y (0..719).", min = 0, max = 719),
                "duration_ms" to propInt("Swipe duration in ms (50..5000).", min = 50, max = 5000),
                "steps" to propInt("Interpolation steps (2..60, default 12).", min = 2, max = 60),
                "hold_before_s" to propNumber("Optional hold before moving in seconds (0..2.0).", min = 0.0, max = 2.0),
                "hold_after_s" to propNumber("Optional hold after reaching target in seconds (0..2.0).", min = 0.0, max = 2.0),
                "contact" to propInt("Touch contact slot (0..1, default 0).", min = 0, max = 1),
            ),
            required = listOf("x1", "y1", "x2", "y2", "duration_ms"),
        ),
        execute = { _, args -> catchingArgs { executeGameSwipe(platform, args) } },
    ),
    CapabilityTool(
        name = "game_hold_and_capture",
        description = "Press and hold (with optional drag to move_to_x/move_to_y), capture frame while holding, and release in try/finally when release_after=true.",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "x" to propInt("Start X (0..1279).", min = 0, max = 1279),
                "y" to propInt("Start Y (0..719).", min = 0, max = 719),
                "move_to_x" to propInt("Optional drag target X (0..1279).", min = 0, max = 1279),
                "move_to_y" to propInt("Optional drag target Y (0..719).", min = 0, max = 719),
                "hold_seconds" to propNumber("Hold duration before capture in seconds (0.05..5.0).", min = 0.05, max = 5.0),
                "release_after" to propBool("Release finger after capturing frame (default true)."),
                "mask_uid" to propBool("Mask bottom-right UID corner in saved frame (default true)."),
                "inline_base64" to propBool("Include inline base64 image block (default false)."),
                "format" to propString("Output format (default png).", listOf("png", "jpeg")),
                "quality" to propInt("JPEG quality 1..100 (default 92).", min = 1, max = 100),
                "contact" to propInt("Touch contact slot (0..1, default 0).", min = 0, max = 1),
            ),
            required = listOf("x", "y", "hold_seconds"),
        ),
        execute = { _, args -> catchingArgs { executeHoldAndCapture(platform, args) } },
    ),
    CapabilityTool(
        name = "game_multi_touch",
        description = "Perform a two-finger pinch gesture (contacts 0/1, duration_ms <= 2000). Explicitly fails with unsupported_backend on Accessibility backend.",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "gesture" to propString("Supported multi-touch gesture.", listOf("pinch")),
                "cx" to propInt("Center X (0..1279).", min = 0, max = 1279),
                "cy" to propInt("Center Y (0..719).", min = 0, max = 719),
                "start_radius" to propInt("Initial half-distance between fingers in px (0..600).", min = 0, max = 600),
                "end_radius" to propInt("Final half-distance between fingers in px (0..600).", min = 0, max = 600),
                "duration_ms" to propInt("Gesture duration in ms (100..2000).", min = 100, max = 2000),
                "steps" to propInt("Interpolation steps (2..60, default 16).", min = 2, max = 60),
            ),
            required = listOf("gesture", "cx", "cy", "start_radius", "end_radius", "duration_ms"),
        ),
        execute = { _, args -> catchingArgs { executeMultiTouch(platform, args) } },
    ),
    CapabilityTool(
        name = "game_input_text",
        description = "Inject text into the active virtual display window (never echoes text plaintext in logs or response), optionally tapping (1215,668) to dismiss Unity bar.",
        category = ToolCategory.INPUT_CONTROL,
        tier = PermissionTier.VIRTUAL_DISPLAY_CONTROL,
        inputSchema = schemaObject(
            properties = mapOf(
                "text" to propString("Text content to input (redacted from logs and output)."),
                "dismiss_unity_bar" to propBool("Tap (1215,668) after input to collapse Unity bottom white bar (default false)."),
            ),
            required = listOf("text"),
        ),
        execute = { _, args -> catchingArgs { executeInputText(platform, args) } },
    ),
)

internal fun mapPlatformFailure(err: Throwable): CapabilityResult.Failure = when (err) {
    is UnsupportedBackendException -> CapabilityResult.Failure("unsupported_backend", err.message ?: "Unsupported backend")
    is VirtualDisplayUnavailableException -> CapabilityResult.Failure(
        "virtual_display_unavailable",
        err.message ?: "Virtual display is not active",
        retryable = true,
    )
    is ProbeException -> CapabilityResult.Failure(err.errorCode, TelemetryScrubber.scrubText(err.message ?: "Probe failed"))
    is IllegalArgumentException -> invalidArg(err.message ?: "Invalid argument")
    is IOException -> CapabilityResult.Failure("io_error", TelemetryScrubber.scrubText(err.message ?: "I/O error"))
    else -> CapabilityResult.Failure(
        "execution_failed",
        TelemetryScrubber.scrubText(err.message ?: err.javaClass.simpleName),
    )
}

private suspend fun executeGetVirtualDisplayStatus(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val pkg = args.optString("package_name") ?: DEFAULT_GAME_PACKAGE
    val info = platform.virtualDisplayInfo()
    val installed = platform.isPackageInstalled(pkg)
    val onDisplay = if (info.active) platform.isAppOnVirtualDisplay(pkg) else false
    val visible = if (info.active) platform.visiblePackages(info.displayId) else emptyList()
    return CapabilityResult.Success(
        buildJsonObject {
            put("display_id", info.displayId)
            put("active", info.active)
            put("width", info.width)
            put("height", info.height)
            put("dpi", info.dpi)
            put("flag_tier", info.flagTier)
            put("mode", info.mode)
            put("package_name", pkg)
            put("target_installed", installed)
            put("target_on_display", onDisplay)
            put("visible_packages", buildJsonArray { visible.forEach { add(JsonPrimitive(it)) } })
        },
    )
}

private suspend fun executeCaptureGameScreen(
    platform: CapabilityPlatform,
    ctx: CapabilityContext,
    args: JsonObject,
): CapabilityResult {
    val tag = args.optString("tag") ?: "screen"
    val maskUid = args.optBool("mask_uid", true)
    val drawGrid = args.optBool("draw_grid", false)
    val gridStep = (args.optInt("grid_step", 80) ?: 80).coerceIn(20, 320)
    val format = (args.optString("format") ?: "png").lowercase(Locale.ROOT)
    require(format == "png" || format == "jpeg") { "format must be 'png' or 'jpeg'" }
    val quality = (args.optInt("quality", 92) ?: 92).coerceIn(1, 100)
    val inlineBase64 = args.optBool("inline_base64", false)

    val captured = if (drawGrid && gridStep != 80) {
        val base = ctx.captureScreen(tag = tag, maskUid = maskUid, drawGrid = false, format = "png", quality = 100)
            .getOrElse { return mapPlatformFailure(it) }
        val baseFile = File(base.path)
        val outExt = if (format == "jpeg") "jpg" else "png"
        val outFile = if (outExt == "png") baseFile else File(baseFile.parentFile, baseFile.nameWithoutExtension + ".jpg")
        val (w, h) = platform.postProcessFrame(
            rawFile = baseFile,
            outFile = outFile,
            maskUid = false,
            drawGrid = true,
            gridStepPx = gridStep,
            format = format,
            quality = quality,
        ).getOrElse { return mapPlatformFailure(it) }
        if (outFile != baseFile) runCatching { baseFile.delete() }
        CapturedFrame(
            path = outFile.absolutePath,
            width = w,
            height = h,
            format = format,
            uidMasked = maskUid,
            gridDrawn = true,
            sizeBytes = outFile.length(),
        )
    } else {
        ctx.captureScreen(tag = tag, maskUid = maskUid, drawGrid = drawGrid, format = format, quality = quality)
            .getOrElse { return mapPlatformFailure(it) }
    }

    val images = if (inlineBase64) {
        val inline = platform.readInlineImage(File(captured.path), captured.format)
            .getOrElse { return mapPlatformFailure(it) }
        listOf(inline)
    } else {
        emptyList()
    }

    return CapabilityResult.Success(
        data = buildJsonObject {
            put("path", captured.path)
            put("width", captured.width)
            put("height", captured.height)
            put("format", captured.format)
            put("uid_masked", captured.uidMasked)
            put("draw_grid", captured.gridDrawn)
            if (captured.gridDrawn) put("grid_step", gridStep)
            put("size_bytes", captured.sizeBytes)
        },
        imageBlocks = images,
    )
}

private suspend fun executeMoveCamera(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val rawDx = args.optInt("dx")
    val rawDy = args.optInt("dy")
    val degrees = args.optDouble("degrees")
    val requestedSteps = args.optInt("steps")
    require(!(rawDx != null && degrees != null)) {
        "Specify either 'dx' or 'degrees', not both"
    }
    val dx = when {
        degrees != null -> (degrees * CAMERA_PX_PER_DEG).roundToInt()
        rawDx != null -> rawDx
        else -> 0
    }
    val dy = rawDy ?: 0
    require(rawDx != null || rawDy != null || degrees != null) {
        "Specify at least one of dx, dy, or degrees"
    }
    require(abs(dx) <= 4000 && abs(dy) <= 1500) {
        "Camera delta out of bounds (|dx|<=4000, |dy|<=1500)"
    }
    if (requestedSteps != null) {
        require(requestedSteps in 1..24) { "steps must be in 1..24" }
    }

    val segments = planCameraSegments(dx = dx, dy = dy, requestedSegments = requestedSteps)
    var succeeded = true
    var appliedDx = 0
    var appliedDy = 0
    for ((idx, seg) in segments.withIndex()) {
        val dist = kotlin.math.hypot(seg.dx.toDouble(), seg.dy.toDouble())
        val durMs = (dist * 1.4).roundToInt().coerceIn(80, 420)
        val swipeSteps = (dist / 18.0).roundToInt().coerceIn(4, 16)
        val ok = platform.swipe(seg.x1, seg.y1, seg.x2, seg.y2, durMs, swipeSteps, contact = 0)
            .getOrElse { return mapPlatformFailure(it) }
        if (!ok) {
            succeeded = false
            break
        }
        appliedDx += seg.dx
        appliedDy += seg.dy
        if (idx + 1 < segments.size) {
            delay(45L)
        }
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("dx", appliedDx)
            put("dy", appliedDy)
            if (degrees != null) put("degrees", round4(degrees))
            put("steps", segments.size)
            put("succeeded", succeeded)
            put(
                "segments",
                buildJsonArray {
                    for (seg in segments) {
                        add(
                            buildJsonObject {
                                put("x1", seg.x1)
                                put("y1", seg.y1)
                                put("x2", seg.x2)
                                put("y2", seg.y2)
                                put("dx", seg.dx)
                                put("dy", seg.dy)
                            },
                        )
                    }
                },
            )
        },
    )
}

private suspend fun executeGameClick(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val x = args.reqInt("x")
    val y = args.reqInt("y")
    require(x in 0 until UidMasker.REF_WIDTH && y in 0 until UidMasker.REF_HEIGHT) {
        "Coordinates ($x, $y) out of 1280x720 bounds"
    }
    val holdSeconds = args.optDouble("hold_seconds", 0.04) ?: 0.04
    require(holdSeconds in 0.02..2.5) { "hold_seconds must be in 0.02..2.5" }
    val contact = args.optInt("contact", 0) ?: 0
    require(contact in 0..1) { "contact must be 0 or 1" }

    val durationMs = (holdSeconds * 1000.0).roundToInt().coerceIn(20, 2500)
    val ok = platform.tap(x, y, durationMs, contact).getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(
        buildJsonObject {
            put("x", x)
            put("y", y)
            put("hold_seconds", round4(holdSeconds))
            put("contact", contact)
            put("succeeded", ok)
        },
    )
}

private suspend fun executeManageVirtualDisplay(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val action = args.reqString("action").lowercase(Locale.ROOT)
    val preset = args.optString("preset")
    val pkg = args.optString("package_name") ?: DEFAULT_GAME_PACKAGE
    val forceStop = args.optBool("force_stop", true)
    return platform.manageVirtualDisplay(action, preset, pkg, forceStop).fold(
        onSuccess = { CapabilityResult.Success(it) },
        onFailure = ::mapPlatformFailure,
    )
}

private suspend fun executeJoystickMove(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val (ux, uy) = resolveJoystickVector(args)
    val durationS = args.reqDouble("duration_s")
    require(durationS in 0.05..8.0) { "duration_s must be in 0.05..8.0" }
    val radiusRatio = args.optDouble("radius_ratio", 1.0) ?: 1.0
    require(radiusRatio in 0.1..1.0) { "radius_ratio must be in 0.1..1.0" }
    val autoJump = args.optBool("auto_jump", false)

    val radius = JOYSTICK_MAX_RADIUS * radiusRatio
    val targetX = (JOYSTICK_CENTER_X + ux * radius).roundToInt().coerceIn(0, UidMasker.REF_WIDTH - 1)
    val targetY = (JOYSTICK_CENTER_Y + uy * radius).roundToInt().coerceIn(0, UidMasker.REF_HEIGHT - 1)
    val totalMs = (durationS * 1000.0).roundToInt().coerceIn(50, 8000)
    val isAccessibility = platform.currentBackend() == RemoteBackend.ACCESSIBILITY

    val downOk = platform.touchDown(JOYSTICK_CENTER_X, JOYSTICK_CENTER_Y, contact = 0)
        .getOrElse { return mapPlatformFailure(it) }
    if (!downOk) {
        return CapabilityResult.Failure("touch_failed", "Failed to press virtual joystick center")
    }

    var jumpCount = 0
    try {
        // 3 步平滑推杆，确保游戏摇杆死区正常触发
        val rampSteps = 3
        for (i in 1..rampSteps) {
            val t = i.toDouble() / rampSteps
            val mx = (JOYSTICK_CENTER_X + (targetX - JOYSTICK_CENTER_X) * t).roundToInt()
            val my = (JOYSTICK_CENTER_Y + (targetY - JOYSTICK_CENTER_Y) * t).roundToInt()
            platform.touchMove(mx, my, contact = 0).getOrElse { return mapPlatformFailure(it) }
            delay(15L)
        }
        val remainingMs = (totalMs - 45L).coerceAtLeast(10L)
        val deadline = System.currentTimeMillis() + remainingMs
        var nextJumpAt = System.currentTimeMillis() + 350L
        while (true) {
            val now = System.currentTimeMillis()
            if (now >= deadline) break
            if (autoJump && !isAccessibility && now >= nextJumpAt) {
                platform.tap(JUMP_BUTTON_X, JUMP_BUTTON_Y, durationMs = 50, contact = 1)
                jumpCount++
                nextJumpAt = now + 700L
            }
            delay(minOf(60L, deadline - now).coerceAtLeast(1L))
        }
    } finally {
        withContext(NonCancellable) {
            runCatching { platform.touchMove(JOYSTICK_CENTER_X, JOYSTICK_CENTER_Y, contact = 0) }
            runCatching { platform.touchUp(JOYSTICK_CENTER_X, JOYSTICK_CENTER_Y, contact = 0) }
        }
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("succeeded", true)
            put("center", buildJsonArray { add(JsonPrimitive(JOYSTICK_CENTER_X)); add(JsonPrimitive(JOYSTICK_CENTER_Y)) })
            put("target", buildJsonArray { add(JsonPrimitive(targetX)); add(JsonPrimitive(targetY)) })
            put("duration_s", round4(durationS))
            put("radius_ratio", round4(radiusRatio))
            put("auto_jump", autoJump)
            put("jump_taps", jumpCount)
            if (autoJump && isAccessibility) {
                put("auto_jump_skipped_single_finger", true)
            }
        },
    )
}

private suspend fun executeGameSwipe(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val x1 = args.reqInt("x1")
    val y1 = args.reqInt("y1")
    val x2 = args.reqInt("x2")
    val y2 = args.reqInt("y2")
    require(
        x1 in 0 until UidMasker.REF_WIDTH && x2 in 0 until UidMasker.REF_WIDTH &&
            y1 in 0 until UidMasker.REF_HEIGHT && y2 in 0 until UidMasker.REF_HEIGHT,
    ) { "Swipe coordinates out of 1280x720 bounds" }
    val durationMs = args.reqInt("duration_ms")
    require(durationMs in 50..5000) { "duration_ms must be in 50..5000" }
    val steps = (args.optInt("steps", 12) ?: 12)
    require(steps in 2..60) { "steps must be in 2..60" }
    val holdBeforeS = args.optDouble("hold_before_s", 0.0) ?: 0.0
    val holdAfterS = args.optDouble("hold_after_s", 0.0) ?: 0.0
    require(holdBeforeS in 0.0..2.0 && holdAfterS in 0.0..2.0) {
        "hold_before_s and hold_after_s must be in 0.0..2.0"
    }
    val contact = args.optInt("contact", 0) ?: 0
    require(contact in 0..1) { "contact must be 0 or 1" }

    val ok = if (holdBeforeS == 0.0 && holdAfterS == 0.0) {
        platform.swipe(x1, y1, x2, y2, durationMs, steps, contact)
            .getOrElse { return mapPlatformFailure(it) }
    } else {
        val started = platform.touchDown(x1, y1, contact).getOrElse { return mapPlatformFailure(it) }
        if (!started) return CapabilityResult.Failure("touch_failed", "touchDown failed at ($x1, $y1)")
        var lastX = x1
        var lastY = y1
        try {
            if (holdBeforeS > 0.0) delay((holdBeforeS * 1000.0).roundToInt().toLong())
            val stepDelay = (durationMs.toLong() / steps).coerceAtLeast(1L)
            var moved = true
            for (i in 1..steps) {
                val t = i.toDouble() / steps
                lastX = (x1 + (x2 - x1) * t).roundToInt()
                lastY = (y1 + (y2 - y1) * t).roundToInt()
                delay(stepDelay)
                if (!platform.touchMove(lastX, lastY, contact).getOrElse { return mapPlatformFailure(it) }) {
                    moved = false
                    break
                }
            }
            if (moved && holdAfterS > 0.0) delay((holdAfterS * 1000.0).roundToInt().toLong())
            moved
        } finally {
            withContext(NonCancellable) {
                runCatching { platform.touchUp(lastX, lastY, contact) }
            }
        }
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("succeeded", ok)
            put("duration_ms", durationMs)
            put("steps", steps)
        },
    )
}

private suspend fun executeHoldAndCapture(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val x = args.reqInt("x")
    val y = args.reqInt("y")
    require(x in 0 until UidMasker.REF_WIDTH && y in 0 until UidMasker.REF_HEIGHT) {
        "Coordinates ($x, $y) out of 1280x720 bounds"
    }
    val moveToX = args.optInt("move_to_x")
    val moveToY = args.optInt("move_to_y")
    require((moveToX == null) == (moveToY == null)) {
        "move_to_x and move_to_y must be specified together"
    }
    if (moveToX != null && moveToY != null) {
        require(moveToX in 0 until UidMasker.REF_WIDTH && moveToY in 0 until UidMasker.REF_HEIGHT) {
            "move_to ($moveToX, $moveToY) out of 1280x720 bounds"
        }
    }
    val holdSeconds = args.reqDouble("hold_seconds")
    require(holdSeconds in 0.05..5.0) { "hold_seconds must be in 0.05..5.0" }
    val releaseAfter = args.optBool("release_after", true)
    val maskUid = args.optBool("mask_uid", true)
    val inlineBase64 = args.optBool("inline_base64", false)
    val format = (args.optString("format") ?: "png").lowercase(Locale.ROOT)
    require(format == "png" || format == "jpeg") { "format must be 'png' or 'jpeg'" }
    val quality = (args.optInt("quality", 92) ?: 92).coerceIn(1, 100)
    val contact = args.optInt("contact", 0) ?: 0
    require(contact in 0..1) { "contact must be 0 or 1" }

    val holdMs = (holdSeconds * 1000.0).roundToInt().coerceIn(50, 5000)
    val capturesDir = File(platform.appFilesRoot(), MCP_CAPTURES_DIR_NAME).apply { mkdirs() }
    val stamp = Instant.now().atZone(ZoneId.systemDefault())
        .format(DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss_SSS", Locale.ROOT))
    val ext = if (format == "jpeg") "jpg" else "png"
    val outFile = ZipSafety.resolveSafeTarget(capturesDir, "hold_${stamp}.$ext")
    val rawFile = if (maskUid || format == "jpeg") {
        ZipSafety.resolveSafeTarget(capturesDir, ".raw_hold_${stamp}.png")
    } else {
        outFile
    }

    try {
        val ok = platform.holdAndCapture(
            x = x,
            y = y,
            moveToX = moveToX ?: -1,
            moveToY = moveToY ?: -1,
            holdMs = holdMs,
            framePath = rawFile.absolutePath,
            releaseAfter = releaseAfter,
            contact = contact,
        ).getOrElse { return mapPlatformFailure(it) }
        if (!ok || !rawFile.isFile) {
            return CapabilityResult.Failure("capture_failed", "holdAndCapture failed to save display frame")
        }
        val (w, h) = if (rawFile != outFile) {
            platform.postProcessFrame(
                rawFile = rawFile,
                outFile = outFile,
                maskUid = maskUid,
                drawGrid = false,
                gridStepPx = 80,
                format = format,
                quality = quality,
            ).getOrElse { return mapPlatformFailure(it) }
        } else {
            OfflineOcrEngine.readImageDimensions(outFile.readBytes()) ?: (UidMasker.REF_WIDTH to UidMasker.REF_HEIGHT)
        }
        val images = if (inlineBase64) {
            listOf(platform.readInlineImage(outFile, format).getOrElse { return mapPlatformFailure(it) })
        } else {
            emptyList()
        }
        return CapabilityResult.Success(
            data = buildJsonObject {
                put("path", outFile.absolutePath)
                put("width", w)
                put("height", h)
                put("held_ms", holdMs)
                put("released", releaseAfter)
                put("uid_masked", maskUid)
                put("format", format)
            },
            imageBlocks = images,
        )
    } finally {
        if (rawFile != outFile) runCatching { rawFile.delete() }
    }
}

private suspend fun executeMultiTouch(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    // 无障碍单指后端硬拒绝，绝不静默降级
    if (platform.currentBackend() == RemoteBackend.ACCESSIBILITY) {
        return CapabilityResult.Failure(
            code = "unsupported_backend",
            message = "game_multi_touch is not supported on single-finger Accessibility backend",
        )
    }
    val gesture = args.reqString("gesture").lowercase(Locale.ROOT)
    require(gesture == "pinch") { "Unsupported gesture '$gesture'; only 'pinch' is allowed" }
    val cx = args.reqInt("cx")
    val cy = args.reqInt("cy")
    require(cx in 0 until UidMasker.REF_WIDTH && cy in 0 until UidMasker.REF_HEIGHT) {
        "Center ($cx, $cy) out of 1280x720 bounds"
    }
    val startRadius = args.reqInt("start_radius")
    val endRadius = args.reqInt("end_radius")
    require(startRadius in 0..600 && endRadius in 0..600) {
        "start_radius and end_radius must be in 0..600"
    }
    val durationMs = args.reqInt("duration_ms")
    require(durationMs in 100..2000) { "duration_ms must be in 100..2000" }
    val steps = args.optInt("steps", 16) ?: 16
    require(steps in 2..60) { "steps must be in 2..60" }

    val ok = platform.pinch(cx, cy, startRadius, endRadius, durationMs, steps)
        .getOrElse { return mapPlatformFailure(it) }
    return CapabilityResult.Success(
        buildJsonObject {
            put("gesture", gesture)
            put("cx", cx)
            put("cy", cy)
            put("start_radius", startRadius)
            put("end_radius", endRadius)
            put("duration_ms", durationMs)
            put("steps", steps)
            put("succeeded", ok)
        },
    )
}

private suspend fun executeInputText(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val text = args.reqRawString("text")
    require(text.length <= 512) { "text length exceeds limit (512 chars)" }
    val dismissUnityBar = args.optBool("dismiss_unity_bar", false)

    val ok = platform.inputText(text).getOrElse { return mapPlatformFailure(it) }
    var dismissed = false
    if (ok && dismissUnityBar) {
        delay(80L)
        dismissed = platform.tap(UNITY_BAR_DISMISS_X, UNITY_BAR_DISMISS_Y, durationMs = 40, contact = 0)
            .getOrDefault(false)
    }
    // 严格脱敏：绝不在响应中回显 text 明文
    return CapabilityResult.Success(
        buildJsonObject {
            put("succeeded", ok)
            put("char_count", text.length)
            put("redacted", true)
            put("dismissed_unity_bar", dismissed)
        },
    )
}

