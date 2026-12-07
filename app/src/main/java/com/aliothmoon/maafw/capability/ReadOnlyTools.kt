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

private const val MAX_OPTION_DEPTH = 8

/**
 * 12 个只读工具（`PermissionTier.READ_ONLY`，对齐冻结契约 §6.1）。
 */
internal fun buildReadOnlyTools(platform: CapabilityPlatform): List<CapabilityTool> = listOf(
    CapabilityTool(
        name = "get_setup_status",
        description = "Return app version, running state, active backend, permission tiers, virtual display readiness, pages, and setup requirements.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { ctx, _ -> CapabilityResult.Success(buildSetupStatusJson(platform, ctx)) },
    ),
    CapabilityTool(
        name = "list_tasks",
        description = "List public user-facing tasks (excludes developer* groups except PetitInspectUI) with labels, descriptions, groups, and option keys.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { _, _ -> buildListTasksResult(platform) },
    ),
    CapabilityTool(
        name = "get_task_options",
        description = "Return option schemas, allowed cases/fields, defaults, and optionally current saved values for a public task.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "task" to propString("Public task name (see list_tasks)."),
                "page" to propString("Optional configuration page id or name to include current values."),
                "task_id" to propString("Optional task instanceId when a page contains duplicate tasks."),
            ),
            required = listOf("task"),
        ),
        execute = { _, args -> catchingArgs { executeGetTaskOptions(platform, args) } },
    ),
    CapabilityTool(
        name = "read_manual",
        description = "List manual sections when section is omitted, or read the content of a specific section.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "section" to propString("Optional section id or heading substring."),
            ),
        ),
        execute = { _, args -> catchingArgs { executeReadManual(platform, args) } },
    ),
    CapabilityTool(
        name = "list_config_backups",
        description = "List automatic configuration backups in reverse chronological order (up to 20 retained).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "limit" to propInt("Maximum entries to return (1..50, default 20).", min = 1, max = 50),
            ),
        ),
        execute = { _, args ->
            catchingArgs {
                val limit = (args.optInt("limit", 20) ?: 20).coerceIn(1, 50)
                val entries = platform.backupManager.listBackups(limit)
                CapabilityResult.Success(
                    buildJsonObject {
                        put("count", entries.size)
                        put(
                            "backups",
                            buildJsonArray {
                                for (b in entries) {
                                    add(
                                        buildJsonObject {
                                            put("name", b.name)
                                            put("size_bytes", b.sizeBytes)
                                            put("modified_at", b.modifiedAt)
                                        },
                                    )
                                }
                            },
                        )
                    },
                )
            }
        },
    ),
    CapabilityTool(
        name = "read_recent_logs",
        description = "Read, filter, deduplicate, and scrub recent runtime/error/OCR logs via TelemetryScrubber.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "source" to propString("Log filter source.", listOf("messages", "errors", "ocr", "all")),
                "limit" to propInt("Maximum lines to return (1..100, default 30).", min = 1, max = 100),
                "keyword" to propString("Optional case-insensitive substring filter."),
                "tail_kb" to propInt("Maximum kilobytes to read from log file tail (4..512, default 64).", min = 4, max = 512),
            ),
        ),
        execute = { _, args -> catchingArgs { executeReadRecentLogs(platform, args) } },
    ),
    CapabilityTool(
        name = "list_error_snapshots",
        description = "List recent screenshots from on_error and/or mcp_captures directories in reverse chronological order.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "folder" to propString("Folder selector.", listOf("both", "on_error", "mcp_captures")),
                "limit" to propInt("Maximum snapshots to return (1..50, default 15).", min = 1, max = 50),
            ),
        ),
        execute = { _, args -> catchingArgs { executeListErrorSnapshots(platform, args) } },
    ),
    CapabilityTool(
        name = "verify_runtime_health",
        description = "Verify libpetit_agent.so, MaaFramework library, template inventory, model SHA-256 digests, telemetry-off policy, and registered actions.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { _, _ -> CapabilityResult.Success(executeVerifyRuntimeHealth(platform)) },
    ),
    CapabilityTool(
        name = "get_task_status",
        description = "Query current runner phase, active execution, elapsed milliseconds, recent history, and scrubbed log lines without blocking.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "log_limit" to propInt("Recent scrubbed log lines to include (0..100, default 10).", min = 0, max = 100),
            ),
        ),
        execute = { _, args -> catchingArgs { executeGetTaskStatus(platform, args) } },
    ),
    CapabilityTool(
        name = "get_session_overrides",
        description = "Inspect temporary in-memory pipeline_override hot overrides (max 64 entries).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { _, _ ->
            val overrides = platform.sessionOverrideStore.getAll()
            CapabilityResult.Success(
                buildJsonObject {
                    put("count", overrides.size)
                    put("max_entries", SessionOverrideStore.MAX_ENTRIES)
                    put("overrides", JsonObject(overrides))
                },
            )
        },
    ),
    CapabilityTool(
        name = "get_device_and_backend_info",
        description = "Return device model, Android API level, screen size, safe insets, active control backend, battery, thermal state, and FGS status.",
        category = ToolCategory.STATUS_AND_HEALTH,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(),
        execute = { _, _ -> CapabilityResult.Success(buildDeviceInfoJson(platform)) },
    ),
    CapabilityTool(
        name = "get_anchor_overrides",
        description = "Return normalized 720p defaults, active overrides, and effective pixel mappings for calibration points (18) and ROIs (33).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.READ_ONLY,
        inputSchema = schemaObject(
            properties = mapOf(
                "module" to propString("Optional calibration module filter (e.g. fishing, food, dialogue, movement, exploration)."),
                "width" to propInt("Target frame width for pixel projection (default 1280).", min = 320, max = 4096),
                "height" to propInt("Target frame height for pixel projection (default 720).", min = 240, max = 4096),
            ),
        ),
        execute = { _, args ->
            catchingArgs {
                val module = args.optString("module")
                val w = args.optInt("width", UidMasker.REF_WIDTH) ?: UidMasker.REF_WIDTH
                val h = args.optInt("height", UidMasker.REF_HEIGHT) ?: UidMasker.REF_HEIGHT
                CapabilityResult.Success(platform.anchorStore.getFiltered(module = module, frameWidth = w, frameHeight = h))
            }
        },
    ),
)

/**
 * 5 个只读 MCP Resource（对齐冻结契约 §6.4）。
 */
internal fun buildCapabilityResources(platform: CapabilityPlatform): List<CapabilityResource> = listOf(
    CapabilityResource(
        uri = "petitmeow://status",
        name = "Setup Status",
        description = "Current app version, backend authorization, permission tiers, virtual display state, and configuration pages.",
        mimeType = "application/json",
        read = { ctx -> runCatching { buildSetupStatusJson(platform, ctx).toString() } },
    ),
    CapabilityResource(
        uri = "petitmeow://tasks",
        name = "Public Tasks",
        description = "Public user-facing tasks catalog with labels, descriptions, groups, and option keys.",
        mimeType = "application/json",
        read = { _ ->
            when (val res = buildListTasksResult(platform)) {
                is CapabilityResult.Success -> Result.success(res.data.toString())
                is CapabilityResult.Failure -> Result.failure(IllegalStateException(res.message))
            }
        },
    ),
    CapabilityResource(
        uri = "petitmeow://anchors",
        name = "Calibration Anchors",
        description = "18 point slots and 33 ROI slots with 720p defaults, overrides, and effective pixel coordinates.",
        mimeType = "application/json",
        read = { _ -> runCatching { platform.anchorStore.getAll().toString() } },
    ),
    CapabilityResource(
        uri = "petitmeow://templates",
        name = "Template Inventory",
        description = "Built-in resource/image/ and custom overrides/images/ template list with override status.",
        mimeType = "application/json",
        read = { _ -> runCatching { buildTemplatesInventoryJson(platform).toString() } },
    ),
    CapabilityResource(
        uri = "petitmeow://manual",
        name = "User & Calibration Manual",
        description = "Aggregated setup guide, backend instructions, and calibration anchor reference.",
        mimeType = "text/markdown",
        read = { _ -> runCatching { buildFullManualMarkdown(platform) } },
    ),
)

private suspend fun buildSetupStatusJson(platform: CapabilityPlatform, ctx: CapabilityContext): JsonObject {
    val info = platform.deviceInfo()
    val vd = platform.virtualDisplayInfo()
    val config = runCatching { platform.configurationStore.data.first() }.getOrDefault(UserConfiguration())
    val projectReady = platform.projectRepository.state.value is ProjectState.Ready
    val runnerPhase = platform.runnerPort.state.value.phase
    val activePage = config.configuration(config.activeConfigurationId)

    val requirements = buildList {
        if (!projectReady) add("PI resource bundle is not loaded yet.")
        if (!info.backendGranted) add("Control backend ${info.backend.display} permission is not granted.")
        if (info.backend != com.aliothmoon.maafw.domain.RemoteBackend.ACCESSIBILITY && !info.serviceConnected) {
            add("Privileged RemoteService is not connected.")
        }
        if (info.backend != com.aliothmoon.maafw.domain.RemoteBackend.ACCESSIBILITY && !vd.active) {
            add("Background virtual display is not active yet.")
        }
        if (info.backend == com.aliothmoon.maafw.domain.RemoteBackend.ACCESSIBILITY && !info.foregroundDebugAllowed) {
            add("Foreground Accessibility debug control requires explicit in-app confirmation.")
        }
        if (config.configurations.isEmpty()) add("No configuration page has been created yet.")
    }

    return buildJsonObject {
        put("version", info.appVersion)
        put("app_running", true)
        put("project_ready", projectReady)
        put("runner_phase", phaseName(runnerPhase))
        put("runner_busy", runnerPhase.isBusy)
        put("backend", info.backend.name.lowercase(Locale.ROOT))
        put("backend_granted", info.backendGranted)
        put("service_connected", info.serviceConnected)
        put(
            "permissions",
            buildJsonObject {
                put("read_only", ctx.isPermissionAllowed(PermissionTier.READ_ONLY))
                put("config_write", ctx.isPermissionAllowed(PermissionTier.CONFIG_WRITE))
                put("virtual_display_control", ctx.isPermissionAllowed(PermissionTier.VIRTUAL_DISPLAY_CONTROL))
            },
        )
        put("virtual_display_ready", vd.active)
        put("virtual_display_id", vd.displayId)
        put("active_page", activePage?.name ?: activePage?.id?.value)
        put("active_page_id", activePage?.id?.value)
        put(
            "pages",
            buildJsonArray {
                for (page in config.configurations) {
                    val loop = platform.pageLoopStore.get(page.id.value)
                    add(
                        buildJsonObject {
                            put("id", page.id.value)
                            put("name", page.name)
                            put("active", page.id == config.activeConfigurationId)
                            put("task_count", page.tasks.size)
                            put("enabled_count", page.tasks.count { it.enabled })
                            put(
                                "loop_settings",
                                buildJsonObject {
                                    put("enabled", loop.enabled)
                                    put("count", loop.count)
                                    put("interval_secs", loop.intervalSecs)
                                    put("stop_on_error", loop.stopOnError)
                                },
                            )
                        },
                    )
                }
            },
        )
        put("requirements", buildJsonArray { requirements.forEach { add(JsonPrimitive(it)) } })
    }
}

private suspend fun buildListTasksResult(platform: CapabilityPlatform): CapabilityResult {
    platform.projectRepository.ensureLoaded()
    val state = platform.projectRepository.state.value
    val def = (state as? ProjectState.Ready)?.definition
        ?: return CapabilityResult.Failure("project_not_ready", "PI project definition is not loaded")
    val publicTasks = def.tasks.filter(::isPublicTask)
    return CapabilityResult.Success(
        buildJsonObject {
            put("count", publicTasks.size)
            put(
                "tasks",
                buildJsonArray {
                    for (task in publicTasks) {
                        add(
                            buildJsonObject {
                                put("name", task.name)
                                put("label", task.label)
                                put("description", task.description ?: "")
                                put("default_enabled", task.defaultCheck)
                                put("groups", buildJsonArray { task.groups.forEach { add(JsonPrimitive(it)) } })
                                put("options", buildJsonArray { task.optionNames.forEach { add(JsonPrimitive(it)) } })
                            },
                        )
                    }
                },
            )
        },
    )
}

private suspend fun executeGetTaskOptions(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val taskName = args.reqString("task")
    val pageRef = args.optString("page")
    val taskId = args.optString("task_id")

    platform.projectRepository.ensureLoaded()
    val def = (platform.projectRepository.state.value as? ProjectState.Ready)?.definition
        ?: return CapabilityResult.Failure("project_not_ready", "PI project definition is not loaded")
    val taskDef = def.task(taskName)
    if (taskDef == null || !isPublicTask(taskDef)) {
        return CapabilityResult.Failure("task_not_found", "Unknown or hidden task '$taskName'; call list_tasks first")
    }

    val orderedKeys = collectTaskOptionKeys(def, taskDef.optionNames)
    val savedValues: Map<String, OptionValue>? = if (pageRef != null) {
        val cfg = platform.configurationStore.data.first()
        val page = findPageOrThrow(cfg, pageRef)
        val configured = findConfiguredTaskOrThrow(page, taskName, taskId)
        configured.optionValues
    } else {
        null
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("task", taskDef.name)
            put("label", taskDef.label)
            if (pageRef != null) put("page", pageRef)
            put(
                "options",
                buildJsonArray {
                    for (key in orderedKeys) {
                        val optDef = def.options[key] ?: continue
                        val saved = savedValues?.get(key)
                        add(describeOptionDefinition(optDef, saved))
                    }
                },
            )
        },
    )
}

internal fun collectTaskOptionKeys(def: ProjectDefinition, roots: List<String>): List<String> {
    val visited = LinkedHashSet<String>()
    fun walk(key: String, depth: Int) {
        if (depth > MAX_OPTION_DEPTH || !visited.add(key)) return
        val opt = def.options[key] ?: return
        val cases = when (opt) {
            is OptionDefinition.Choice -> opt.cases
            is OptionDefinition.Checkbox -> opt.cases
            is OptionDefinition.Input -> emptyList()
        }
        for (c in cases) {
            for (child in c.childOptionNames) {
                walk(child, depth + 1)
            }
        }
    }
    for (root in roots) walk(root, 0)
    return visited.toList()
}

private fun describeOptionDefinition(opt: OptionDefinition, saved: OptionValue?): JsonObject = buildJsonObject {
    put("key", opt.name)
    put("label", opt.label)
    if (!opt.description.isNullOrBlank()) put("description", opt.description)
    when (opt) {
        is OptionDefinition.Select -> {
            put("type", "select")
            put("default", opt.effectiveDefaultCase ?: "")
            put("cases", casesJson(opt.cases))
            if (saved is OptionValue.SingleCase) put("current_value", saved.case)
        }

        is OptionDefinition.Switch -> {
            put("type", "switch")
            put("default", opt.effectiveDefaultCase ?: "")
            put("cases", casesJson(opt.cases))
            if (saved is OptionValue.SingleCase) put("current_value", saved.case)
        }

        is OptionDefinition.Checkbox -> {
            put("type", "checkbox")
            put("min_count", opt.minCount)
            if (opt.maxCount != null) put("max_count", opt.maxCount)
            put("default", buildJsonArray { opt.defaultCases.forEach { add(JsonPrimitive(it)) } })
            put("cases", casesJson(opt.cases))
            if (saved is OptionValue.MultipleCases) {
                put("current_value", buildJsonArray { saved.cases.forEach { add(JsonPrimitive(it)) } })
            }
        }

        is OptionDefinition.Input -> {
            put("type", "input")
            put(
                "default",
                buildJsonObject {
                    for (f in opt.fields) put(f.name, if (f.password) "" else f.default)
                },
            )
            put(
                "fields",
                buildJsonArray {
                    for (f in opt.fields) {
                        add(
                            buildJsonObject {
                                put("name", f.name)
                                put("label", f.label)
                                put("pipeline_type", f.pipelineType.name)
                                put("default", if (f.password) "" else f.default)
                                put("password", f.password)
                                if (f.verify != null) put("verify", f.verify.pattern)
                                if (!f.patternMessage.isNullOrBlank()) put("pattern_message", f.patternMessage)
                                if (!f.description.isNullOrBlank()) put("description", f.description)
                            },
                        )
                    }
                },
            )
            if (saved is OptionValue.Inputs) {
                val passwordNames = opt.fields.filter { it.password }.mapTo(HashSet()) { it.name } + saved.secretFields
                put(
                    "current_value",
                    buildJsonObject {
                        for ((fk, fv) in saved.values) {
                            put(fk, if (fk in passwordNames && fv.isNotEmpty()) SECRET_MASK else fv)
                        }
                    },
                )
            }
        }
    }
}

private fun casesJson(cases: List<com.aliothmoon.maafw.domain.OptionCaseDefinition>): JsonArray = buildJsonArray {
    for (c in cases) {
        add(
            buildJsonObject {
                put("name", c.name)
                put("label", c.label)
                if (!c.description.isNullOrBlank()) put("description", c.description)
                if (c.childOptionNames.isNotEmpty()) {
                    put("child_options", buildJsonArray { c.childOptionNames.forEach { add(JsonPrimitive(it)) } })
                }
            },
        )
    }
}

