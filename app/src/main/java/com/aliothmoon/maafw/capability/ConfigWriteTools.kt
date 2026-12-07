package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.calibration.PointSpec
import com.aliothmoon.maafw.calibration.RoiSpec
import com.aliothmoon.maafw.config.withPasswordFieldsMarked
import com.aliothmoon.maafw.domain.ConfiguredTask
import com.aliothmoon.maafw.domain.OptionDefinition
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.RunConfiguration
import com.aliothmoon.maafw.domain.SECRET_MASK
import com.aliothmoon.maafw.domain.UserConfiguration
import com.aliothmoon.maafw.domain.newTaskInstanceId
import com.aliothmoon.maafw.domain.validateInputCandidate
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.isBusy
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import java.io.File
import java.util.Locale

private const val MAX_BATCH_OPERATIONS = 50

private val configBackupJson = Json {
    prettyPrint = true
    encodeDefaults = true
    ignoreUnknownKeys = true
}

/**
 * 13 个配置与资产写入工具（`PermissionTier.CONFIG_WRITE`，对齐冻结契约 §6.2）。
 * 每次修改前自动备份（保留 20 份），`apply_task_config_batch` 深拷贝全量校验，失败零写入。
 */
internal fun buildConfigWriteTools(platform: CapabilityPlatform): List<CapabilityTool> = listOf(
    CapabilityTool(
        name = "set_task_enabled",
        description = "Enable or disable a task on a configuration page (creates automatic backup).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Configuration page id or name."),
                "task" to propString("Task name."),
                "enabled" to propBool("Whether the task is enabled."),
                "task_id" to propString("Optional task instanceId when duplicates exist."),
            ),
            required = listOf("page", "task", "enabled"),
        ),
        execute = { _, args -> catchingArgs { executeSetTaskEnabled(platform, args) } },
    ),
    CapabilityTool(
        name = "add_task",
        description = "Add a public task to a configuration page at an optional index with optional initial option values.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Configuration page id or name."),
                "task" to propString("Public task name."),
                "index" to propInt("Optional 0-based insertion index.", min = 0, max = 500),
                "options" to propObject("Optional map of option key to value."),
            ),
            required = listOf("page", "task"),
        ),
        execute = { _, args -> catchingArgs { executeAddTask(platform, args) } },
    ),
    CapabilityTool(
        name = "remove_task",
        description = "Remove a task instance from a configuration page (creates automatic backup).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Configuration page id or name."),
                "task" to propString("Task name."),
                "task_id" to propString("Optional task instanceId when duplicates exist."),
            ),
            required = listOf("page", "task"),
        ),
        execute = { _, args -> catchingArgs { executeRemoveTask(platform, args) } },
    ),
    CapabilityTool(
        name = "reorder_tasks",
        description = "Reorder all tasks on a configuration page using the exact complete list of task names or task instanceIds.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Configuration page id or name."),
                "tasks" to propArray("Complete ordered list of task names or instanceIds.", propString("Task name or instanceId.")),
                "task_ids" to propArray("Optional alias for complete ordered list of instanceIds.", propString("Task instanceId.")),
            ),
            required = listOf("page"),
        ),
        execute = { _, args -> catchingArgs { executeReorderTasks(platform, args) } },
    ),
    CapabilityTool(
        name = "set_task_option",
        description = "Validate and update a single task option value on a configuration page (creates automatic backup).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Configuration page id or name."),
                "task" to propString("Task name."),
                "option" to propString("Option key."),
                "value" to propAny("Validated option value (string, boolean, array of strings, or field map)."),
                "task_id" to propString("Optional task instanceId when duplicates exist."),
            ),
            required = listOf("page", "task", "option", "value"),
        ),
        execute = { _, args -> catchingArgs { executeSetTaskOption(platform, args) } },
    ),
    CapabilityTool(
        name = "set_page_loop",
        description = "Configure queue loop settings (enabled, count, interval_secs, stop_on_error) for a configuration page.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Optional page id or name (defaults to active page)."),
                "enabled" to propBool("Enable or disable looping."),
                "count" to propInt("Loop count (0 = infinite, 0..999).", min = 0, max = 999),
                "interval_secs" to propInt("Delay between iterations in seconds (0..86400).", min = 0, max = 86_400),
                "stop_on_error" to propBool("Stop looping on task failure."),
            ),
            required = listOf("enabled"),
        ),
        execute = { _, args -> catchingArgs { executeSetPageLoop(platform, args) } },
    ),
    CapabilityTool(
        name = "apply_task_config_batch",
        description = "Atomically validate up to 50 task configuration operations on a deep copy; zero writes on any failure and only 1 backup on success.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "page" to propString("Target configuration page id or name."),
                "operations" to propArray(
                    "Ordered list of 1..50 operations ({op: add|remove|enable|option|reorder|loop, ...}).",
                    propObject("Batch operation object."),
                    minItems = 1,
                    maxItems = MAX_BATCH_OPERATIONS,
                ),
            ),
            required = listOf("page", "operations"),
        ),
        execute = { _, args -> catchingArgs { executeApplyBatch(platform, args) } },
    ),
    CapabilityTool(
        name = "restore_config_backup",
        description = "Validate backup_name against strict regex, back up the current configuration first, and atomically restore.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "backup_name" to propString("Backup file name matching petitmeow-config-YYYYMMDD-HHMMSS-xxxxxx.json."),
            ),
            required = listOf("backup_name"),
        ),
        execute = { _, args -> catchingArgs { executeRestoreBackup(platform, args) } },
    ),
    CapabilityTool(
        name = "manage_session_overrides",
        description = "Manage temporary in-memory pipeline_override hot overrides (get|set|delete|clear, max 64 entries).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "action" to propString("Action to perform.", listOf("get", "set", "delete", "clear")),
                "target" to propString("Target pipeline node name (required for set/delete)."),
                "override" to propObject("JSON override patch object (required for set)."),
            ),
            required = listOf("action"),
        ),
        execute = { _, args -> catchingArgs { executeManageSessionOverrides(platform, args) } },
    ),
    CapabilityTool(
        name = "reload_runtime",
        description = "Validate interface.json while idle, reload ProjectRepository resources/overrides, and clear OfflineOcrEngine cache.",
        category = ToolCategory.RUNTIME_EXECUTION,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(),
        execute = { _, _ -> executeReloadRuntime(platform) },
    ),
    CapabilityTool(
        name = "set_anchor_override",
        description = "Validate Anchor enum and 720p bounds, back up existing profile, and atomically write overrides/profiles/<w>x<h>.json.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "points" to propObject("Map of point key to {anchor, dx, dy}."),
                "rois" to propObject("Map of ROI key to {anchor, x, y, w, h}."),
                "width" to propInt("Profile frame width (default 1280).", min = 320, max = 4096),
                "height" to propInt("Profile frame height (default 720).", min = 240, max = 4096),
            ),
        ),
        execute = { _, args -> catchingArgs { executeSetAnchorOverride(platform, args) } },
    ),
    CapabilityTool(
        name = "reset_anchor_overrides",
        description = "Back up current profile and reset specified anchor keys, a calibration module, or all overrides back to defaults.",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "keys" to propArray("Optional list of point/ROI anchor keys to reset.", propString("Anchor key.")),
                "module" to propString("Optional calibration module name to reset."),
                "all" to propBool("Set true to reset all point and ROI overrides."),
                "width" to propInt("Profile frame width (default 1280).", min = 320, max = 4096),
                "height" to propInt("Profile frame height (default 720).", min = 240, max = 4096),
            ),
        ),
        execute = { _, args -> catchingArgs { executeResetAnchorOverrides(platform, args) } },
    ),
    CapabilityTool(
        name = "manage_redeem_codes",
        description = "List, add, remove, or clear custom PetitRedeemCodes entries (deduped against built-in codes; output masked as prefix+****).",
        category = ToolCategory.CONFIG_AND_ASSETS,
        tier = PermissionTier.CONFIG_WRITE,
        inputSchema = schemaObject(
            properties = mapOf(
                "action" to propString("Action to perform.", listOf("list", "add", "remove", "clear")),
                "codes" to propArray("List of redeem code strings (required for add/remove).", propString("Redeem code.")),
                "include_builtin" to propBool("Whether list includes built-in masked codes (default true)."),
            ),
            required = listOf("action"),
        ),
        execute = { _, args -> catchingArgs { executeManageRedeemCodes(platform, args) } },
    ),
)

private fun checkIdleForConfigWrite(platform: CapabilityPlatform): CapabilityResult.Failure? {
    if (platform.runnerPort.state.value.phase.isBusy) {
        return CapabilityResult.Failure(
            code = "runner_busy",
            message = "Cannot modify configuration while a task execution is active",
            retryable = true,
        )
    }
    return null
}

private suspend fun requireProjectReady(platform: CapabilityPlatform): ProjectDefinition {
    platform.projectRepository.ensureLoaded()
    return (platform.projectRepository.state.value as? ProjectState.Ready)?.definition
        ?: throw IllegalStateException("PI project definition is not loaded")
}

/** 备份前剥离所有已标 `secretFields` 的 password 明文，绝不把密码明文落进 `ai-backups/` */
internal fun stripSecretPlaintexts(config: UserConfiguration): UserConfiguration {
    fun stripMap(map: Map<String, OptionValue>): Map<String, OptionValue> = map.mapValues { (_, v) ->
        if (v is OptionValue.Inputs && v.secretFields.isNotEmpty()) {
            v.copy(values = v.values - v.secretFields, sealed = emptyMap())
        } else {
            v
        }
    }
    return config.copy(
        globalOptionValues = stripMap(config.globalOptionValues),
        controllerOptionValues = config.controllerOptionValues.mapValues { stripMap(it.value) },
        resourceOptionValues = config.resourceOptionValues.mapValues { stripMap(it.value) },
        configurations = config.configurations.map { rc ->
            rc.copy(tasks = rc.tasks.map { t -> t.copy(optionValues = stripMap(t.optionValues)) })
        },
    )
}

private fun backupUserConfig(platform: CapabilityPlatform, current: UserConfiguration): String {
    val safeJson = configBackupJson.encodeToString(UserConfiguration.serializer(), stripSecretPlaintexts(current))
    return platform.backupManager.backup(safeJson).getOrElse { err ->
        throw IllegalStateException("Failed to create config backup: ${err.message}")
    }
}

private fun replacePage(config: UserConfiguration, updated: RunConfiguration): UserConfiguration =
    config.copy(configurations = config.configurations.map { if (it.id == updated.id) updated else it })

private suspend fun executeSetTaskEnabled(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val pageRef = args.reqString("page")
    val taskName = args.reqString("task")
    val enabled = args.reqBool("enabled")
    val taskId = args.optString("task_id")

    val current = platform.configurationStore.data.first()
    val page = findPageOrThrow(current, pageRef)
    val (updatedPage, targetId) = applyEnableOnPage(page, taskName, enabled, taskId)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { replacePage(it, updatedPage) }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", updatedPage.name)
            put("page_id", updatedPage.id.value)
            put("task", taskName)
            put("task_id", targetId)
            put("enabled", enabled)
        },
    )
}

private suspend fun executeAddTask(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val def = try {
        requireProjectReady(platform)
    } catch (e: IllegalStateException) {
        return CapabilityResult.Failure("project_not_ready", e.message ?: "Project not ready")
    }
    val pageRef = args.reqString("page")
    val taskName = args.reqString("task")
    val index = args.optInt("index")
    val optionsObj = args.optObject("options")

    val current = platform.configurationStore.data.first()
    val page = findPageOrThrow(current, pageRef)
    val (updatedPage, created, insertedAt) = applyAddOnPage(page, def, taskName, index, optionsObj)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { replacePage(it, updatedPage).withPasswordFieldsMarked(def) }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", updatedPage.name)
            put("task_id", created.instanceId)
            put("task", created.taskName)
            put("index", insertedAt)
        },
    )
}

private suspend fun executeRemoveTask(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val pageRef = args.reqString("page")
    val taskName = args.reqString("task")
    val taskId = args.optString("task_id")

    val current = platform.configurationStore.data.first()
    val page = findPageOrThrow(current, pageRef)
    val (updatedPage, removedId) = applyRemoveOnPage(page, taskName, taskId)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { replacePage(it, updatedPage) }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", updatedPage.name)
            put("removed_task_id", removedId)
        },
    )
}

private suspend fun executeReorderTasks(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val pageRef = args.reqString("page")
    val orderTokens = args.optStringList("tasks") ?: args.optStringList("task_ids")
        ?: throw IllegalArgumentException("Missing required array argument 'tasks'")

    val current = platform.configurationStore.data.first()
    val page = findPageOrThrow(current, pageRef)
    val updatedPage = applyReorderOnPage(page, orderTokens)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { replacePage(it, updatedPage) }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", updatedPage.name)
            put("order", buildJsonArray { updatedPage.tasks.forEach { add(JsonPrimitive(it.taskName)) } })
            put("order_ids", buildJsonArray { updatedPage.tasks.forEach { add(JsonPrimitive(it.instanceId)) } })
        },
    )
}

private suspend fun executeSetTaskOption(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val def = try {
        requireProjectReady(platform)
    } catch (e: IllegalStateException) {
        return CapabilityResult.Failure("project_not_ready", e.message ?: "Project not ready")
    }
    val pageRef = args.reqString("page")
    val taskName = args.reqString("task")
    val optionKey = args.reqString("option")
    val rawValue = args["value"] ?: throw IllegalArgumentException("Missing required argument 'value'")
    val taskId = args.optString("task_id")

    val current = platform.configurationStore.data.first()
    val page = findPageOrThrow(current, pageRef)
    val (updatedPage, safeEcho) = applyOptionOnPage(page, def, taskName, optionKey, rawValue, taskId)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { replacePage(it, updatedPage).withPasswordFieldsMarked(def) }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", updatedPage.name)
            put("task", taskName)
            put("option", optionKey)
            put("value", safeEcho)
        },
    )
}

private suspend fun executeSetPageLoop(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val current = platform.configurationStore.data.first()
    val pageRef = args.optString("page")
    val page = if (pageRef != null) {
        findPageOrThrow(current, pageRef)
    } else {
        current.configuration(current.activeConfigurationId)
            ?: current.configurations.firstOrNull()
            ?: throw IllegalArgumentException("No active configuration page found; specify 'page'")
    }
    val existing = platform.pageLoopStore.get(page.id.value)
    val updatedLoop = parseLoopSettings(args, existing)
    val backupName = backupUserConfig(platform, current)
    platform.pageLoopStore.set(page.id.value, updatedLoop)

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", page.name)
            put("page_id", page.id.value)
            put("loop_settings", loopSettingsJson(updatedLoop))
        },
    )
}

private suspend fun executeApplyBatch(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val def = try {
        requireProjectReady(platform)
    } catch (e: IllegalStateException) {
        return CapabilityResult.Failure("project_not_ready", e.message ?: "Project not ready")
    }
    val pageRef = args.reqString("page")
    val opsEl = args["operations"] as? JsonArray
        ?: throw IllegalArgumentException("Argument 'operations' must be an array of 1..$MAX_BATCH_OPERATIONS items")
    require(opsEl.size in 1..MAX_BATCH_OPERATIONS) {
        "operations must contain 1..$MAX_BATCH_OPERATIONS items (got ${opsEl.size})"
    }

    val current = platform.configurationStore.data.first()
    // Kotlin 不可变数据类 + JSON 往返深拷贝，保证校验失败时零副作用
    var draftConfig = configBackupJson.decodeFromString(
        UserConfiguration.serializer(),
        configBackupJson.encodeToString(UserConfiguration.serializer(), current),
    )
    var draftPage = findPageOrThrow(draftConfig, pageRef)
    var draftLoop = platform.pageLoopStore.get(draftPage.id.value)
    var loopTouched = false
    val appliedSummaries = ArrayList<JsonObject>(opsEl.size)

    for ((idx, item) in opsEl.withIndex()) {
        val opObj = item as? JsonObject
            ?: throw IllegalArgumentException("operations[$idx] must be a JSON object")
        val op = (opObj.optString("op") ?: opObj.optString("action") ?: opObj.optString("type"))
            ?.lowercase(Locale.ROOT)
            ?: throw IllegalArgumentException("operations[$idx] is missing 'op'")
        try {
            when (op) {
                "add" -> {
                    val (next, created, insertedAt) = applyAddOnPage(
                        page = draftPage,
                        def = def,
                        taskName = opObj.reqString("task"),
                        index = opObj.optInt("index"),
                        optionsObj = opObj.optObject("options"),
                    )
                    draftPage = next
                    appliedSummaries += buildJsonObject {
                        put("op", "add")
                        put("task", created.taskName)
                        put("task_id", created.instanceId)
                        put("index", insertedAt)
                    }
                }

                "remove" -> {
                    val tName = opObj.reqString("task")
                    val (next, removedId) = applyRemoveOnPage(draftPage, tName, opObj.optString("task_id"))
                    draftPage = next
                    appliedSummaries += buildJsonObject {
                        put("op", "remove")
                        put("task", tName)
                        put("removed_task_id", removedId)
                    }
                }

                "enable", "set_enabled" -> {
                    val tName = opObj.reqString("task")
                    val enabled = opObj.reqBool("enabled")
                    val (next, tid) = applyEnableOnPage(draftPage, tName, enabled, opObj.optString("task_id"))
                    draftPage = next
                    appliedSummaries += buildJsonObject {
                        put("op", "enable")
                        put("task", tName)
                        put("task_id", tid)
                        put("enabled", enabled)
                    }
                }

                "option", "set_option" -> {
                    val tName = opObj.reqString("task")
                    val optKey = opObj.reqString("option")
                    val rawVal = opObj["value"] ?: throw IllegalArgumentException("Missing 'value'")
                    val (next, safeEcho) = applyOptionOnPage(draftPage, def, tName, optKey, rawVal, opObj.optString("task_id"))
                    draftPage = next
                    appliedSummaries += buildJsonObject {
                        put("op", "option")
                        put("task", tName)
                        put("option", optKey)
                        put("value", safeEcho)
                    }
                }

                "reorder" -> {
                    val tokens = opObj.optStringList("tasks") ?: opObj.optStringList("task_ids")
                        ?: throw IllegalArgumentException("Missing 'tasks'")
                    draftPage = applyReorderOnPage(draftPage, tokens)
                    appliedSummaries += buildJsonObject {
                        put("op", "reorder")
                        put("count", draftPage.tasks.size)
                    }
                }

                "loop", "set_loop" -> {
                    draftLoop = parseLoopSettings(opObj, draftLoop)
                    loopTouched = true
                    appliedSummaries += buildJsonObject {
                        put("op", "loop")
                        put("loop_settings", loopSettingsJson(draftLoop))
                    }
                }

                else -> throw IllegalArgumentException(
                    "Unsupported op '$op'; allowed: add, remove, enable, option, reorder, loop",
                )
            }
        } catch (e: IllegalArgumentException) {
            // 任何一项校验失败立即中止：不建备份、不写配置
            return CapabilityResult.Failure(
                code = "batch_validation_failed",
                message = "operations[$idx] ($op) failed validation; aborted with zero writes: ${e.message}",
            )
        }
    }

    // 全部校验通过：仅生成 1 份备份并原子落盘
    draftConfig = replacePage(draftConfig, draftPage).withPasswordFieldsMarked(def)
    val backupName = backupUserConfig(platform, current)
    platform.configurationStore.update { draftConfig }
    if (loopTouched) {
        platform.pageLoopStore.set(draftPage.id.value, draftLoop)
    }

    return CapabilityResult.Success(
        buildJsonObject {
            put("backup_name", backupName)
            put("page", draftPage.name)
            put("applied_count", appliedSummaries.size)
            put("applied", JsonArray(appliedSummaries))
        },
    )
}

private suspend fun executeRestoreBackup(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    checkIdleForConfigWrite(platform)?.let { return it }
    val backupName = args.reqString("backup_name")
    val raw = platform.backupManager.readBackup(backupName).getOrElse { err ->
        val code = if (err is IllegalArgumentException) "invalid_argument" else "backup_not_found"
        return CapabilityResult.Failure(code, err.message ?: "Failed to read backup")
    }
    val parsed = runCatching {
        configBackupJson.decodeFromString(UserConfiguration.serializer(), raw)
    }.getOrElse { err ->
        return CapabilityResult.Failure("invalid_backup", "Backup JSON is not a valid UserConfiguration: ${err.message}")
    }

    val current = platform.configurationStore.data.first()
    val currentBackup = backupUserConfig(platform, current)
    val restored = restorePreservingLiveSecrets(restored = parsed, live = current)
    platform.configurationStore.update { restored }

    return CapabilityResult.Success(
        buildJsonObject {
            put("restored_from", backupName)
            put("current_backup", currentBackup)
            put("page_count", restored.configurations.size)
        },
    )
}

private fun executeManageSessionOverrides(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val action = args.reqString("action").lowercase(Locale.ROOT)
    val store = platform.sessionOverrideStore
    when (action) {
        "get" -> Unit
        "set" -> {
            val target = args.reqString("target")
            val override = args.optObject("override")
                ?: throw IllegalArgumentException("Argument 'override' (JSON object) is required for action='set'")
            store.set(target, override).getOrElse { err ->
                return CapabilityResult.Failure("limit_exceeded", err.message ?: "Failed to set session override")
            }
        }

        "delete" -> {
            val target = args.reqString("target")
            store.delete(target)
        }

        "clear" -> store.clear()
        else -> throw IllegalArgumentException("Invalid action '$action'; expected get|set|delete|clear")
    }
    val all = store.getAll()
    return CapabilityResult.Success(
        buildJsonObject {
            put("action", action)
            put("count", all.size)
            put("max_entries", SessionOverrideStore.MAX_ENTRIES)
            put("overrides", JsonObject(all))
        },
    )
}

private suspend fun executeReloadRuntime(platform: CapabilityPlatform): CapabilityResult {
    if (platform.runnerPort.state.value.phase.isBusy) {
        return CapabilityResult.Failure(
            code = "runner_busy",
            message = "Stop the running task before calling reload_runtime",
            retryable = true,
        )
    }
    val piRoot = platform.piRootOrNull()
        ?: return CapabilityResult.Failure("pi_not_installed", "PI root directory is not installed")
    val interfaceFile = File(piRoot, "interface.json")
    if (!interfaceFile.isFile) {
        return CapabilityResult.Failure("invalid_interface", "interface.json not found under PI root")
    }
    val validJson = withContext(Dispatchers.IO) {
        runCatching {
            val el = configBackupJson.parseToJsonElement(interfaceFile.readText(Charsets.UTF_8))
            require(el is JsonObject) { "interface.json root must be a JSON object" }
            true
        }
    }
    if (validJson.isFailure) {
        return CapabilityResult.Failure(
            code = "invalid_interface",
            message = "interface.json validation failed: ${validJson.exceptionOrNull()?.message}",
        )
    }

    platform.projectRepository.reload()
    platform.ocrEngine.invalidate()

    return when (val st = platform.projectRepository.state.value) {
        is ProjectState.Ready -> CapabilityResult.Success(
            buildJsonObject {
                put("reloaded", true)
                put("project_name", st.definition.name)
                put("project_version", st.definition.version ?: "")
                put("tasks_count", st.definition.tasks.size)
                put("ocr_cache_cleared", true)
            },
        )

        is ProjectState.Error -> CapabilityResult.Failure(
            code = "reload_failed",
            message = "Project reload failed with ${st.diagnostics.size} diagnostic(s)",
        )

        ProjectState.Loading -> CapabilityResult.Failure(
            code = "reload_incomplete",
            message = "Project is still loading",
            retryable = true,
        )
    }
}

private fun executeSetAnchorOverride(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val w = args.optInt("width", UidMasker.REF_WIDTH) ?: UidMasker.REF_WIDTH
    val h = args.optInt("height", UidMasker.REF_HEIGHT) ?: UidMasker.REF_HEIGHT
    val pointsObj = args.optObject("points")
    val roisObj = args.optObject("rois")

    val points = LinkedHashMap<String, PointSpec>()
    if (pointsObj != null) {
        for ((k, v) in pointsObj) {
            val obj = v as? JsonObject ?: throw IllegalArgumentException("points['$k'] must be {anchor, dx, dy}")
            val anchor = obj.reqString("anchor")
            val dx = obj["dx"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("points['$k'].dx must be a number")
            val dy = obj["dy"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("points['$k'].dy must be a number")
            points[k] = PointSpec(anchor = anchor, dx = dx, dy = dy)
        }
    }

    val rois = LinkedHashMap<String, RoiSpec>()
    if (roisObj != null) {
        for ((k, v) in roisObj) {
            val obj = v as? JsonObject ?: throw IllegalArgumentException("rois['$k'] must be {anchor, x, y, w, h}")
            val anchor = obj.reqString("anchor")
            val x = obj["x"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("rois['$k'].x must be a number")
            val y = obj["y"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("rois['$k'].y must be a number")
            val rw = obj["w"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("rois['$k'].w must be a number")
            val rh = obj["h"]?.jsonPrimitive?.doubleOrNull
                ?: throw IllegalArgumentException("rois['$k'].h must be a number")
            rois[k] = RoiSpec(anchor = anchor, x = x, y = y, w = rw, h = rh)
        }
    }

    return platform.anchorStore.setOverrides(points, rois, frameWidth = w, frameHeight = h).fold(
        onSuccess = { CapabilityResult.Success(it) },
        onFailure = { invalidArg(it.message ?: "Invalid anchor override") },
    )
}

private fun executeResetAnchorOverrides(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val keys = args.optStringList("keys")
    val module = args.optString("module")
    val resetAll = args.optBool("all", false)
    val w = args.optInt("width", UidMasker.REF_WIDTH) ?: UidMasker.REF_WIDTH
    val h = args.optInt("height", UidMasker.REF_HEIGHT) ?: UidMasker.REF_HEIGHT
    return platform.anchorStore.resetOverrides(keys, module, resetAll, frameWidth = w, frameHeight = h).fold(
        onSuccess = { CapabilityResult.Success(it) },
        onFailure = { invalidArg(it.message ?: "Invalid anchor reset request") },
    )
}

private fun executeManageRedeemCodes(platform: CapabilityPlatform, args: JsonObject): CapabilityResult {
    val action = args.reqString("action").lowercase(Locale.ROOT)
    val store = platform.redeemCodeStore
    val result = when (action) {
        "list" -> store.list(includeBuiltin = args.optBool("include_builtin", true))
        "add" -> {
            val codes = args.optStringList("codes")
                ?: throw IllegalArgumentException("Argument 'codes' (string array) is required for action='add'")
            store.addCodes(codes)
        }

        "remove" -> {
            val codes = args.optStringList("codes")
                ?: throw IllegalArgumentException("Argument 'codes' (string array) is required for action='remove'")
            store.removeCodes(codes)
        }

        "clear" -> store.clearCustom()
        else -> throw IllegalArgumentException("Invalid action '$action'; expected list|add|remove|clear")
    }
    return CapabilityResult.Success(result)
}

