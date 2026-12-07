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

/** 备份不含 password 明文；恢复时若同 instanceId / option 存在现役密码值则保留 */
internal fun restorePreservingLiveSecrets(
    restored: UserConfiguration,
    live: UserConfiguration,
): UserConfiguration {
    fun mergeOptionMap(target: Map<String, OptionValue>, source: Map<String, OptionValue>): Map<String, OptionValue> =
        target.mapValues { (k, v) ->
            val src = source[k]
            if (v is OptionValue.Inputs && src is OptionValue.Inputs && v.secretFields.isNotEmpty()) {
                val kept = v.secretFields.mapNotNull { field ->
                    val existing = v.values[field]?.takeIf { it.isNotEmpty() } ?: src.values[field]?.takeIf { it.isNotEmpty() }
                    existing?.let { field to it }
                }.toMap()
                v.copy(values = v.values + kept)
            } else {
                v
            }
        }

    val liveTaskMap = live.configurations.flatMap { it.tasks }.associateBy { it.instanceId }
    return restored.copy(
        globalOptionValues = mergeOptionMap(restored.globalOptionValues, live.globalOptionValues),
        controllerOptionValues = restored.controllerOptionValues.mapValues { (ck, m) ->
            mergeOptionMap(m, live.controllerOptionValues[ck].orEmpty())
        },
        resourceOptionValues = restored.resourceOptionValues.mapValues { (rk, m) ->
            mergeOptionMap(m, live.resourceOptionValues[rk].orEmpty())
        },
        configurations = restored.configurations.map { rc ->
            rc.copy(
                tasks = rc.tasks.map { t ->
                    val liveTask = liveTaskMap[t.instanceId]
                    if (liveTask != null) t.copy(optionValues = mergeOptionMap(t.optionValues, liveTask.optionValues)) else t
                },
            )
        },
    )
}


// ── 纯函数配置变更原语（单步与批量共用） ──

internal fun applyEnableOnPage(
    page: RunConfiguration,
    taskName: String,
    enabled: Boolean,
    taskId: String?,
): Pair<RunConfiguration, String> {
    val target = findConfiguredTaskOrThrow(page, taskName, taskId)
    val nextTasks = page.tasks.map { if (it.instanceId == target.instanceId) it.copy(enabled = enabled) else it }
    return page.copy(tasks = nextTasks) to target.instanceId
}

internal fun applyAddOnPage(
    page: RunConfiguration,
    def: ProjectDefinition,
    taskName: String,
    index: Int?,
    optionsObj: JsonObject?,
): Triple<RunConfiguration, ConfiguredTask, Int> {
    val taskDef = def.task(taskName)
    require(taskDef != null && isPublicTask(taskDef)) {
        "Unknown or hidden task '$taskName'; call list_tasks first"
    }
    val allowedKeys = collectTaskOptionKeys(def, taskDef.optionNames).toSet()
    val optionValues = LinkedHashMap<String, OptionValue>()
    if (optionsObj != null) {
        for ((k, rawVal) in optionsObj) {
            require(k in allowedKeys) { "Option '$k' does not belong to task '$taskName'" }
            val optDef = def.options[k] ?: throw IllegalArgumentException("Unknown option definition '$k'")
            optionValues[k] = parseAndValidateOptionValue(optDef, rawVal).first
        }
    }
    val created = ConfiguredTask(
        taskName = taskDef.name,
        enabled = true,
        optionValues = optionValues,
        instanceId = newTaskInstanceId(),
    )
    val mutable = page.tasks.toMutableList()
    val insertIdx = if (index == null) {
        mutable.size
    } else {
        require(index in 0..mutable.size) { "index $index out of range 0..${mutable.size}" }
        index
    }
    mutable.add(insertIdx, created)
    return Triple(page.copy(tasks = mutable), created, insertIdx)
}

internal fun applyRemoveOnPage(
    page: RunConfiguration,
    taskName: String,
    taskId: String?,
): Pair<RunConfiguration, String> {
    val target = findConfiguredTaskOrThrow(page, taskName, taskId)
    return page.copy(tasks = page.tasks.filterNot { it.instanceId == target.instanceId }) to target.instanceId
}

internal fun applyReorderOnPage(page: RunConfiguration, tokens: List<String>): RunConfiguration {
    require(tokens.size == page.tasks.size) {
        "tasks list must contain exactly ${page.tasks.size} items (got ${tokens.size}); missing or extra entries rejected"
    }
    require(tokens.toSet().size == tokens.size) {
        "tasks list contains duplicate entries; when duplicate task names exist use task instanceIds"
    }
    val byId = page.tasks.associateBy { it.instanceId }
    if (tokens.all { it in byId }) {
        return page.copy(tasks = tokens.map { byId.getValue(it) })
    }
    val byName = page.tasks.groupBy { it.taskName }
    require(byName.values.all { it.size == 1 }) {
        "Page contains duplicate task names; pass exact task instanceIds to reorder_tasks"
    }
    val reordered = tokens.map { name ->
        byName[name]?.firstOrNull()
            ?: throw IllegalArgumentException("Unknown task '$name' not present on page '${page.name}'")
    }
    return page.copy(tasks = reordered)
}

internal fun applyOptionOnPage(
    page: RunConfiguration,
    def: ProjectDefinition,
    taskName: String,
    optionKey: String,
    rawValue: JsonElement,
    taskId: String?,
): Pair<RunConfiguration, JsonElement> {
    val taskDef = def.task(taskName)
    require(taskDef != null && isPublicTask(taskDef)) { "Unknown or hidden task '$taskName'" }
    val allowedKeys = collectTaskOptionKeys(def, taskDef.optionNames).toSet()
    require(optionKey in allowedKeys) { "Option '$optionKey' is not declared on task '$taskName'" }
    val optDef = def.options[optionKey]
        ?: throw IllegalArgumentException("Option definition '$optionKey' not found")
    val target = findConfiguredTaskOrThrow(page, taskName, taskId)
    val (validated, safeEcho) = parseAndValidateOptionValue(optDef, rawValue, target.optionValues[optionKey])
    val nextTasks = page.tasks.map { t ->
        if (t.instanceId == target.instanceId) {
            t.copy(optionValues = t.optionValues + (optionKey to validated))
        } else {
            t
        }
    }
    return page.copy(tasks = nextTasks) to safeEcho
}

internal fun parseAndValidateOptionValue(
    opt: OptionDefinition,
    raw: JsonElement,
    existing: OptionValue? = null,
): Pair<OptionValue, JsonElement> = when (opt) {
    is OptionDefinition.Select -> {
        val prim = raw as? JsonPrimitive
        require(prim != null && prim.isString) { "Option '${opt.name}' expects a string case name" }
        val names = opt.cases.map { it.name }
        require(prim.content in names) { "Option '${opt.name}' must be one of $names" }
        OptionValue.SingleCase(prim.content) to JsonPrimitive(prim.content)
    }

    is OptionDefinition.Switch -> {
        val prim = raw as? JsonPrimitive
            ?: throw IllegalArgumentException("Option '${opt.name}' expects a boolean or case string")
        val names = opt.cases.map { it.name }
        val resolvedCase = when {
            prim.isString -> {
                require(prim.content in names) { "Option '${opt.name}' must be one of $names" }
                prim.content
            }

            prim.booleanOrNull != null -> {
                val b = prim.booleanOrNull!!
                resolveSwitchBoolCase(opt, b)
            }

            else -> throw IllegalArgumentException("Option '${opt.name}' expects boolean or string")
        }
        OptionValue.SingleCase(resolvedCase) to JsonPrimitive(resolvedCase)
    }

    is OptionDefinition.Checkbox -> {
        val arr = raw as? JsonArray
            ?: throw IllegalArgumentException("Option '${opt.name}' expects an array of case names")
        val valid = opt.cases.mapTo(HashSet()) { it.name }
        val selected = arr.mapIndexed { idx, el ->
            val p = el as? JsonPrimitive
            require(p != null && p.isString) { "Option '${opt.name}[$idx]' must be a string" }
            require(p.content in valid) { "Option '${opt.name}' invalid case '${p.content}'; valid: ${opt.cases.map { it.name }}" }
            p.content
        }.distinct()
        require(opt.acceptsCount(selected.size)) {
            "Option '${opt.name}' selection count ${selected.size} violates bounds [${opt.minCount}..${opt.maxCount ?: "unbounded"}]"
        }
        OptionValue.MultipleCases(selected) to buildJsonArray { selected.forEach { add(JsonPrimitive(it)) } }
    }

    is OptionDefinition.Input -> {
        val obj = raw as? JsonObject
            ?: throw IllegalArgumentException("Option '${opt.name}' expects an object mapping field name to string")
        val allowedFields = opt.fields.associateBy { it.name }
        val baseValues = LinkedHashMap<String, String>()
        val existingInputs = existing as? OptionValue.Inputs
        for (f in opt.fields) {
            baseValues[f.name] = existingInputs?.values?.get(f.name) ?: if (f.password) "" else f.default
        }
        for ((fk, fv) in obj) {
            val fieldDef = allowedFields[fk]
                ?: throw IllegalArgumentException("Option '${opt.name}' has no field '$fk'")
            val prim = fv as? JsonPrimitive
                ?: throw IllegalArgumentException("Option '${opt.name}.$fk' must be a scalar value")
            val text = prim.content
            require(validateInputCandidate(fieldDef.pipelineType, fieldDef.verify, text)) {
                "Option '${opt.name}.$fk' value failed validation (${fieldDef.patternMessage ?: fieldDef.pipelineType.name})"
            }
            baseValues[fk] = text
        }
        val secretFields = (existingInputs?.secretFields.orEmpty()) +
            opt.fields.filter { it.password }.map { it.name }
        val echo = buildJsonObject {
            for ((fk, fv) in baseValues) {
                put(fk, if (fk in secretFields && fv.isNotEmpty()) SECRET_MASK else fv)
            }
        }
        OptionValue.Inputs(values = baseValues, secretFields = secretFields) to echo
    }
}

private fun resolveSwitchBoolCase(opt: OptionDefinition.Switch, value: Boolean): String {
    val candidates = if (value) {
        listOf("Yes", "yes", "true", "True", "ON", "on", "1", "enabled")
    } else {
        listOf("No", "no", "false", "False", "OFF", "off", "0", "disabled")
    }
    for (c in candidates) {
        if (opt.cases.any { it.name == c }) return c
    }
    if (opt.cases.size == 2) {
        return if (value) opt.cases[0].name else opt.cases[1].name
    }
    throw IllegalArgumentException("Cannot map boolean $value to switch '${opt.name}' cases ${opt.cases.map { it.name }}")
}

internal fun parseLoopSettings(args: JsonObject, existing: PageLoopSettings): PageLoopSettings {
    val enabled = args.reqBool("enabled")
    val count = args.optInt("count", existing.count) ?: existing.count
    val intervalSecs = args.optInt("interval_secs", existing.intervalSecs) ?: existing.intervalSecs
    val stopOnError = args.optBool("stop_on_error", existing.stopOnError)
    require(count in 0..999) { "count must be in 0..999 (got $count)" }
    require(intervalSecs in 0..86_400) { "interval_secs must be in 0..86400 (got $intervalSecs)" }
    return PageLoopSettings(
        enabled = enabled,
        count = count,
        intervalSecs = intervalSecs,
        stopOnError = stopOnError,
    )
}

internal fun loopSettingsJson(s: PageLoopSettings): JsonObject = buildJsonObject {
    put("enabled", s.enabled)
    put("count", s.count)
    put("interval_secs", s.intervalSecs)
    put("stop_on_error", s.stopOnError)
}
