package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.calibration.CalibrationCatalog
import com.aliothmoon.maafw.calibration.CalibrationStorage
import com.aliothmoon.maafw.config.passwordPlaintexts
import com.aliothmoon.maafw.constant.AppFiles
import com.aliothmoon.maafw.domain.OptionDefinition
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.RunConfiguration
import com.aliothmoon.maafw.domain.SECRET_MASK
import com.aliothmoon.maafw.domain.UserConfiguration
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunSessionRecord
import com.aliothmoon.maafw.runner.RunnerPhase
import com.aliothmoon.maafw.runner.isBusy
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.File
import java.io.RandomAccessFile
import java.util.Locale

private val readOnlyJson = Json {
    ignoreUnknownKeys = true
    prettyPrint = false
}

private const val EXPECTED_ACTIONS_COUNT = 24
private const val EXPECTED_TEMPLATES_DEFAULT = 37

internal fun executeReadManual(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val sections = loadManualSections(platform)
    val requested = args.optString("section")
    if (requested == null) {
        return CapabilityResult.Success(
            buildJsonObject {
                put("count", sections.size)
                put(
                    "sections",
                    buildJsonArray {
                        for ((id, title, body) in sections) {
                            add(
                                buildJsonObject {
                                    put("id", id)
                                    put("title", title)
                                    put("length", body.length)
                                },
                            )
                        }
                    },
                )
            },
        )
    }
    val needle = requested.lowercase(Locale.ROOT)
    val matched = sections.firstOrNull { it.first.equals(needle, ignoreCase = true) }
        ?: sections.firstOrNull { it.first.lowercase(Locale.ROOT).contains(needle) || it.second.lowercase(Locale.ROOT).contains(needle) }
        ?: return CapabilityResult.Failure(
            code = "section_not_found",
            message = "Manual section '$requested' not found; call read_manual without section to list sections",
        )
    return CapabilityResult.Success(
        buildJsonObject {
            put("section", matched.first)
            put("title", matched.second)
            put("content", matched.third)
        },
    )
}

private fun loadManualSections(platform: CapabilityPlatform): List<Triple<String, String, String>> {
    val sections = mutableListOf<Triple<String, String, String>>()
    val piRoot = platform.piRootOrNull()
    val externalDocs = listOfNotNull(
        piRoot?.let { File(it, "docs/zh/user/manual.md") },
        piRoot?.let { File(it, "docs/zh/user/setup-backends.md") },
        piRoot?.let { File(it, "docs/zh/user/calibration-guide.md") },
        piRoot?.let { File(it, "docs/setup-backends.md") },
        piRoot?.let { File(it, "docs/calibration-guide.md") },
        piRoot?.let { File(it, "README.md") },
    ).filter { it.isFile }.distinctBy { it.nameWithoutExtension }

    for (doc in externalDocs) {
        val text = runCatching { doc.readText(Charsets.UTF_8) }.getOrNull().orEmpty()
        splitMarkdownSections(doc.nameWithoutExtension, text).forEach { sections += it }
    }

    val assetDocs = listOf(
        "docs/zh/user/manual.md",
        "docs/zh/user/setup-backends.md",
        "docs/zh/user/calibration-guide.md",
        "docs/setup-backends.md",
        "docs/calibration-guide.md",
    )
    val loadedAssetPrefixes = mutableSetOf<String>()
    for (assetPath in assetDocs) {
        val prefix = assetPath.substringAfterLast('/').substringBeforeLast('.')
        if (prefix in loadedAssetPrefixes) continue
        val text = platform.readBundledAssetText(assetPath) ?: continue
        loadedAssetPrefixes += prefix
        splitMarkdownSections(prefix, text).forEach { sections += it }
    }

    if (sections.isEmpty()) {
        sections += Triple(
            "overview",
            "PetitMeow Mobile Overview",
            "PetitMeow runs Star Valley automation on Android via MaaFramework and libpetit_agent.so.\n" +
                "Supported control backends: Shizuku (background virtual display), Root (background virtual display), and Accessibility (foreground single-finger only).\n" +
                "Virtual display coordinates are normalized to 1280x720 (MatchHeight scaling) with bottom-right UID auto-masking.",
        )
        sections += Triple(
            "setup-backends",
            "Control Backends & Permissions",
            "- Shizuku (recommended): Starts an isolated MaaFwVirtualDisplay (displayId > 0). Primary Display #0 is never touched unattended.\n" +
                "- Root: Starts the privileged RemoteService via su with the same isolated MaaFwVirtualDisplay.\n" +
                "- Accessibility: Single-finger foreground control via MediaProjection + AccessibilityService. Requires explicit in-app confirmation; multi-touch pinch is rejected.",
        )
        sections += Triple(
            "permission-tiers",
            "Capability Permission Tiers",
            "- READ_ONLY (12 tools + 5 resources): Status, task catalog, logs, backups, anchors, and runtime health.\n" +
                "- CONFIG_WRITE (13 tools): Task toggles/order/options, atomic batch (up to 50 ops), 20-slot backup & restore, session overrides (max 64), runtime reload, anchor overrides, redeem codes.\n" +
                "- VIRTUAL_DISPLAY_CONTROL (23 tools): Virtual display lifecycle, screen capture (UID masked by default), camera/joystick/click/swipe/hold/pinch/text input, task execution, offline C++ probe, and offline PP-OCRv6.",
        )
        sections += Triple(
            "calibration-guide",
            "Calibration Anchors & Safe Zones",
            "Base reference: 1280x720, MatchHeight scaling, 9-grid anchors (top_left..bottom_right).\n" +
                "- Total point slots: ${CalibrationCatalog.pointSlots.size} (${CalibrationCatalog.pointSlots.joinToString { it.key }})\n" +
                "- Total ROI slots: ${CalibrationCatalog.roiSlots.size}\n" +
                "- Key mobile defaults: camera_drag_center=(660,290), joystick_center=(266,523), jump_button=(992,411), cast_button=(1136,546), unity_bar_dismiss=(1215,668).\n" +
                "- Custom overrides are stored under <piRoot>/overrides/profiles/<w>x<h>.json and templates under <piRoot>/overrides/images/.",
        )
        sections += Triple(
            "troubleshooting",
            "Safety & Troubleshooting",
            "- If virtual display touch fails, call get_virtual_display_status and ensure display_id > 0.\n" +
                "- Run verify_runtime_health to confirm libpetit_agent.so, libMaaFramework.so, template inventory, and ONNX SHA-256 digests.\n" +
                "- All log outputs and OCR hits are filtered for bottom-right UID and scrubbed with TelemetryScrubber.\n" +
                "- Before any configuration write, an automatic backup is created in ai-backups/ (latest 20 retained).",
        )
    }
    return sections
}

private fun splitMarkdownSections(prefix: String, markdown: String): List<Triple<String, String, String>> {
    if (markdown.isBlank()) return emptyList()
    val chunks = markdown.split(Regex("(?m)^(?=##\\s+)"))
    val out = mutableListOf<Triple<String, String, String>>()
    chunks.forEachIndexed { idx, chunk ->
        val trimmed = chunk.trim()
        if (trimmed.isEmpty()) return@forEachIndexed
        val firstLine = trimmed.lineSequence().first().trimStart('#').trim()
        val slug = firstLine.lowercase(Locale.ROOT)
            .replace(Regex("[^a-z0-9]+"), "-")
            .trim('-')
            .ifEmpty { "section-$idx" }
        out += Triple("$prefix/$slug", firstLine.ifEmpty { prefix }, trimmed)
    }
    return out
}

internal fun buildFullManualMarkdown(platform: CapabilityPlatform): String =
    loadManualSections(platform).joinToString("\n\n") { (id, title, body) ->
        if (body.startsWith("##")) body else "## $title ($id)\n\n$body"
    }

internal suspend fun executeReadRecentLogs(platform: CapabilityPlatform, args: JsonObject): CapabilityResult =
    withContext(Dispatchers.IO) {
        val source = (args.optString("source") ?: "all").lowercase(Locale.ROOT)
        require(source in setOf("messages", "errors", "ocr", "all")) {
            "Invalid source '$source'; expected messages|errors|ocr|all"
        }
        val limit = (args.optInt("limit", 30) ?: 30).coerceIn(1, 100)
        val keyword = args.optString("keyword")?.lowercase(Locale.ROOT)
        val tailKb = (args.optInt("tail_kb", 64) ?: 64).coerceIn(4, 512)

        val cfg = runCatching { platform.configurationStore.data.first() }.getOrDefault(UserConfiguration())
        val secrets = cfg.passwordPlaintexts()

        val rawLines = mutableListOf<String>()
        for (entry in platform.recentRunLogLines(500)) {
            val include = when (source) {
                "errors" -> entry.kind == RunLogKind.Error || entry.kind == RunLogKind.Warning || entry.kind == RunLogKind.AgentError
                "ocr" -> entry.text.contains("ocr", ignoreCase = true)
                "messages" -> entry.kind != RunLogKind.Verbose
                else -> true
            }
            if (include) {
                rawLines += "[${entry.kind.name.uppercase(Locale.ROOT)}] ${entry.text}"
            }
        }

        // 若内存缓冲不足，回退读取最新会话 .jsonl 与 maafw.log 尾部
        if (rawLines.size < limit) {
            val latestSession = runCatching { platform.sessionLogStore?.list()?.firstOrNull() }.getOrNull()
            if (latestSession != null) {
                val records = runCatching { platform.sessionLogStore?.read(latestSession.fileName).orEmpty() }.getOrDefault(emptyList())
                for (rec in records) {
                    if (rec is RunSessionRecord.Line) {
                        val include = when (source) {
                            "errors" -> rec.kind == RunLogKind.Error || rec.kind == RunLogKind.Warning || rec.kind == RunLogKind.AgentError
                            "ocr" -> rec.text.contains("ocr", ignoreCase = true)
                            "messages" -> rec.kind != RunLogKind.Verbose
                            else -> true
                        }
                        if (include) rawLines += "[${rec.kind.name.uppercase(Locale.ROOT)}] ${rec.text}"
                    }
                }
            }
        }

        if (source == "ocr" || source == "errors" || (source == "all" && rawLines.size < limit)) {
            val logDir = File(platform.appFilesRoot(), AppFiles.LOG_DIR)
            val fileCandidates = listOf(File(logDir, "maa.log"), File(logDir, "maafw.log"), File(logDir, "app.log"))
            for (logFile in fileCandidates) {
                if (!logFile.isFile) continue
                for (line in readFileTailLines(logFile, tailKb * 1024)) {
                    val include = when (source) {
                        "errors" -> line.contains("ERR", ignoreCase = true) || line.contains("WARN", ignoreCase = true) || line.contains("FAIL", ignoreCase = true)
                        "ocr" -> line.contains("ocr", ignoreCase = true)
                        else -> true
                    }
                    if (include) rawLines += line
                }
            }
        }

        val deduped = ArrayList<String>(limit)
        var lastLine: String? = null
        for (raw in rawLines) {
            val scrubbed = TelemetryScrubber.scrubText(raw.trim(), secrets)
            if (scrubbed.isEmpty()) continue
            if (keyword != null && !scrubbed.lowercase(Locale.ROOT).contains(keyword)) continue
            if (scrubbed == lastLine) continue
            lastLine = scrubbed
            deduped += scrubbed
        }
        val tail = deduped.takeLast(limit)

        CapabilityResult.Success(
            buildJsonObject {
                put("source", source)
                put("count", tail.size)
                put("lines", buildJsonArray { tail.forEach { add(JsonPrimitive(it)) } })
            },
        )
    }

private fun readFileTailLines(file: File, maxBytes: Int): List<String> = runCatching {
    RandomAccessFile(file, "r").use { raf ->
        val len = raf.length()
        val toRead = minOf(len, maxBytes.toLong()).toInt()
        if (toRead <= 0) return emptyList()
        raf.seek(len - toRead)
        val buf = ByteArray(toRead)
        raf.readFully(buf)
        buf.toString(Charsets.UTF_8).lineSequence().filter { it.isNotBlank() }.toList()
    }
}.getOrDefault(emptyList())

internal suspend fun executeListErrorSnapshots(platform: CapabilityPlatform, args: JsonObject): CapabilityResult =
    withContext(Dispatchers.IO) {
        val folder = (args.optString("folder") ?: "both").lowercase(Locale.ROOT)
        require(folder in setOf("both", "on_error", "mcp_captures")) {
            "Invalid folder '$folder'; expected both|on_error|mcp_captures"
        }
        val limit = (args.optInt("limit", 15) ?: 15).coerceIn(1, 50)
        val root = platform.appFilesRoot()
        val targets = buildList {
            if (folder == "both" || folder == "on_error") {
                add("on_error" to File(File(root, AppFiles.LOG_DIR), "on_error"))
            }
            if (folder == "both" || folder == "mcp_captures") {
                add("mcp_captures" to File(root, MCP_CAPTURES_DIR_NAME))
            }
        }

        data class SnapItem(val folder: String, val relPath: String, val file: File)
        val found = mutableListOf<SnapItem>()
        for ((tag, dir) in targets) {
            if (!dir.isDirectory) continue
            val dirCanon = runCatching { dir.canonicalFile }.getOrDefault(dir)
            dirCanon.walkTopDown()
                .maxDepth(3)
                .filter { it.isFile && !it.name.startsWith(".raw_") && it.extension.lowercase(Locale.ROOT) in IMAGE_EXTS }
                .forEach { f ->
                    val rel = f.relativeTo(dirCanon).path.replace('\\', '/')
                    found += SnapItem(tag, "$tag/$rel", f)
                }
        }

        val sorted = found.sortedByDescending { it.file.lastModified() }.take(limit)
        CapabilityResult.Success(
            buildJsonObject {
                put("folder", folder)
                put("count", sorted.size)
                put(
                    "snapshots",
                    buildJsonArray {
                        for (item in sorted) {
                            add(
                                buildJsonObject {
                                    put("name", item.file.name)
                                    put("rel_path", item.relPath)
                                    put("folder", item.folder)
                                    put("size_bytes", item.file.length())
                                    put("modified_at", item.file.lastModified())
                                },
                            )
                        }
                    },
                )
            },
        )
    }

internal suspend fun executeVerifyRuntimeHealth(platform: CapabilityPlatform): JsonObject =
    withContext(Dispatchers.IO) {
        val piRoot = platform.piRootOrNull()
        val agentReady = platform.probeBridge.isAvailable()
        val maafwReady = platform.isMaaFrameworkLoaded()
        val info = platform.deviceInfo()
        val telemetryOff = !info.telemetryEnabled

        val manifestFile = piRoot?.let { File(it, "manifest.json") }?.takeIf { it.isFile }
        val manifestObj = manifestFile?.let { f ->
            runCatching { readOnlyJson.parseToJsonElement(f.readText(Charsets.UTF_8)).jsonObject }.getOrNull()
        }

        val imageDir = piRoot?.let { File(it, "resource/image") }
        val actualTemplates = if (imageDir != null && imageDir.isDirectory) {
            imageDir.walkTopDown().count { it.isFile && it.extension.lowercase(Locale.ROOT) == "png" }
        } else {
            0
        }
        val expectedTemplates = manifestObj?.get("templates")?.jsonObject?.get("count")?.jsonPrimitive?.intOrNull
            ?: EXPECTED_TEMPLATES_DEFAULT
        val missingTemplates = (expectedTemplates - actualTemplates).coerceAtLeast(0)

        val overrideDir = piRoot?.let { CalibrationStorage.imagesDir(it) }
        val overrideTemplates = if (overrideDir != null && overrideDir.isDirectory) {
            overrideDir.walkTopDown().count { it.isFile && it.extension.lowercase(Locale.ROOT) == "png" }
        } else {
            0
        }

        var modelsShaOk = true
        val modelChecks = mutableListOf<JsonObject>()
        val manifestModels = manifestObj?.get("models")?.jsonArray
        if (piRoot != null && manifestModels != null) {
            for (el in manifestModels) {
                val m = el as? JsonObject ?: continue
                val rel = m["path"]?.jsonPrimitive?.content ?: continue
                val expectedHash = m["sha256"]?.jsonPrimitive?.content?.lowercase(Locale.ROOT) ?: ""
                val required = m["required"]?.jsonPrimitive?.content?.toBooleanStrictOrNull() ?: true
                val file = File(piRoot, rel)
                val exists = file.isFile
                val actualHash = if (exists && expectedHash.isNotEmpty()) sha256Hex(file) else ""
                val ok = if (exists) (expectedHash.isEmpty() || actualHash == expectedHash) else !required
                if (!ok) modelsShaOk = false
                modelChecks += buildJsonObject {
                    put("path", rel)
                    put("required", required)
                    put("exists", exists)
                    put("sha256_ok", ok)
                }
            }
        } else if (piRoot != null) {
            val requiredModels = listOf(
                "resource/model/ocr/det.onnx",
                "resource/model/ocr/rec.onnx",
                "resource/model/ocr/keys.txt",
            )
            modelsShaOk = requiredModels.all { File(piRoot, it).isFile }
        } else {
            modelsShaOk = false
        }

        val interfaceOk = piRoot != null && File(piRoot, "interface.json").isFile
        val healthy = agentReady && maafwReady && interfaceOk && missingTemplates == 0 && modelsShaOk && telemetryOff

        buildJsonObject {
            put("healthy", healthy)
            put("agent_so_ready", agentReady)
            put("maafw_ready", maafwReady)
            put("interface_ready", interfaceOk)
            put(
                "templates",
                buildJsonObject {
                    put("total", actualTemplates)
                    put("expected", expectedTemplates)
                    put("missing", missingTemplates)
                    put("overrides", overrideTemplates)
                },
            )
            put("models_sha256_ok", modelsShaOk)
            put("models", JsonArray(modelChecks))
            put("telemetry_off", telemetryOff)
            put("actions_count", EXPECTED_ACTIONS_COUNT)
        }
    }

internal suspend fun executeGetTaskStatus(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val logLimit = (args.optInt("log_limit", 10) ?: 10).coerceIn(0, 100)
    val state = platform.runnerPort.state.value
    val active = state.activeExecution
    val startedAt = platform.executionTracker.activeStartedAtMs
    val elapsedMs = if (state.phase.isBusy && startedAt != null) {
        (System.currentTimeMillis() - startedAt).coerceAtLeast(0L)
    } else {
        0L
    }
    val cfg = runCatching { platform.configurationStore.data.first() }.getOrDefault(UserConfiguration())
    val secrets = cfg.passwordPlaintexts()
    val recentLogs = if (logLimit == 0) {
        emptyList()
    } else {
        platform.recentRunLogLines(logLimit).map {
            TelemetryScrubber.scrubText("[${it.kind.name.uppercase(Locale.ROOT)}] ${it.text}", secrets)
        }
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("phase", phaseName(state.phase))
            put("busy", state.phase.isBusy)
            put(
                "active_execution",
                if (active != null) {
                    buildJsonObject {
                        put("execution_id", active.executionId)
                        put("configuration_id", active.runConfigurationId.value)
                        put("current_task", active.currentTaskName ?: "")
                        put("current_task_label", active.currentTaskLabel ?: "")
                        put("completed_tasks", active.completedTaskCount)
                        put("total_tasks", active.totalTaskCount)
                    }
                } else {
                    JsonNull
                },
            )
            put("latest_result", state.latestResult?.let(::executionResultName) ?: "")
            put("elapsed_ms", elapsedMs)
            put(
                "history",
                buildJsonArray {
                    for (h in platform.executionTracker.snapshotHistory(15)) {
                        add(
                            buildJsonObject {
                                put("execution_id", h.executionId)
                                put("label", h.label)
                                put("tasks", buildJsonArray { h.tasks.forEach { add(JsonPrimitive(it)) } })
                                put("started_at_ms", h.startedAtMs)
                                if (h.endedAtMs != null) put("ended_at_ms", h.endedAtMs)
                                put("status", h.status)
                                if (!h.message.isNullOrBlank()) {
                                    put("message", TelemetryScrubber.scrubText(h.message, secrets))
                                }
                            },
                        )
                    }
                },
            )
            put("recent_logs", buildJsonArray { recentLogs.forEach { add(JsonPrimitive(it)) } })
        },
    )
}

internal fun buildDeviceInfoJson(platform: CapabilityPlatform): JsonObject {
    val info = platform.deviceInfo()
    return buildJsonObject {
        put("device", info.device)
        put("api_level", info.apiLevel)
        put("app_version", info.appVersion)
        put(
            "screen",
            buildJsonObject {
                put("width", info.screenWidth)
                put("height", info.screenHeight)
            },
        )
        put(
            "safe_insets",
            buildJsonObject {
                put("left", info.safeInsets.left)
                put("top", info.safeInsets.top)
                put("right", info.safeInsets.right)
                put("bottom", info.safeInsets.bottom)
            },
        )
        put("backend", info.backend.name.lowercase(Locale.ROOT))
        put("backend_granted", info.backendGranted)
        put("service_connected", info.serviceConnected)
        put("run_mode", info.runMode.name.lowercase(Locale.ROOT))
        put("foreground_debug_allowed", info.foregroundDebugAllowed)
        put(
            "battery",
            buildJsonObject {
                put("pct", info.batteryPct)
                put("charging", info.batteryCharging)
            },
        )
        put(
            "thermal",
            buildJsonObject {
                put("level", info.thermalLevel)
                put("temp_c", round4(info.thermalTempC))
                put("fps_scale", round4(info.thermalFpsScale))
            },
        )
        put("fgs_active", info.fgsActive)
    }
}

internal fun buildTemplatesInventoryJson(platform: CapabilityPlatform): JsonObject {
    val piRoot = platform.piRootOrNull()
    val builtinDir = piRoot?.let { File(it, "resource/image") }
    val overrideDir = piRoot?.let { CalibrationStorage.imagesDir(it) }

    val builtinMap = collectPngFiles(builtinDir)
    val overrideMap = collectPngFiles(overrideDir)
    val allKeys = (builtinMap.keys + overrideMap.keys).sorted()

    return buildJsonObject {
        put("builtin_count", builtinMap.size)
        put("override_count", overrideMap.size)
        put("total_unique", allKeys.size)
        put(
            "templates",
            buildJsonArray {
                for (rel in allKeys) {
                    val b = builtinMap[rel]
                    val o = overrideMap[rel]
                    add(
                        buildJsonObject {
                            put("rel_path", rel)
                            put("has_builtin", b != null)
                            put("has_override", o != null)
                            if (b != null) put("builtin_bytes", b.length())
                            if (o != null) put("override_bytes", o.length())
                        },
                    )
                }
            },
        )
    }
}

private fun collectPngFiles(dir: File?): Map<String, File> {
    if (dir == null || !dir.isDirectory) return emptyMap()
    val root = runCatching { dir.canonicalFile }.getOrDefault(dir)
    val out = LinkedHashMap<String, File>()
    root.walkTopDown()
        .filter { it.isFile && it.extension.lowercase(Locale.ROOT) == "png" }
        .forEach { f ->
            out[f.relativeTo(root).path.replace('\\', '/')] = f
        }
    return out
}

internal fun phaseName(phase: RunnerPhase): String = when (phase) {
    is RunnerPhase.Unavailable -> "unavailable"
    RunnerPhase.Idle -> "idle"
    RunnerPhase.Preparing -> "preparing"
    RunnerPhase.Running -> "running"
    RunnerPhase.Stopping -> "stopping"
}

internal fun executionResultName(result: ExecutionResult): String = when (result) {
    is ExecutionResult.Completed -> "completed"
    is ExecutionResult.CompletedWithFailures -> "completed_with_failures"
    is ExecutionResult.Cancelled -> "cancelled"
    is ExecutionResult.Failed -> "failed"
}

internal fun findPageOrThrow(config: UserConfiguration, pageRef: String): RunConfiguration {
    val key = pageRef.trim()
    require(key.isNotEmpty()) { "page must not be blank" }
    config.configurations.firstOrNull { it.id.value == key }?.let { return it }
    val byName = config.configurations.filter { it.name == key }
    if (byName.size == 1) return byName.first()
    if (byName.size > 1) {
        throw IllegalArgumentException("Ambiguous page name '$key'; specify configuration id instead")
    }
    throw IllegalArgumentException("Configuration page '$key' not found")
}

internal fun findConfiguredTaskOrThrow(
    page: RunConfiguration,
    taskName: String,
    taskId: String?,
): com.aliothmoon.maafw.domain.ConfiguredTask {
    if (!taskId.isNullOrBlank()) {
        val byId = page.tasks.firstOrNull { it.instanceId == taskId }
            ?: throw IllegalArgumentException("Task instance '$taskId' not found on page '${page.name}'")
        require(byId.taskName == taskName) {
            "Task instance '$taskId' belongs to '${byId.taskName}', not '$taskName'"
        }
        return byId
    }
    val matches = page.tasks.filter { it.taskName == taskName }
    if (matches.isEmpty()) {
        throw IllegalArgumentException("Task '$taskName' not found on page '${page.name}'")
    }
    if (matches.size > 1) {
        throw IllegalArgumentException(
            "Multiple instances of task '$taskName' found on page '${page.name}'; specify task_id",
        )
    }
    return matches.first()
}

private val IMAGE_EXTS = setOf("png", "jpg", "jpeg", "webp")
