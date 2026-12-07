package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.domain.InputFieldDefinition
import com.aliothmoon.maafw.domain.OptionDefinition
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.PipelineType
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.casesOrEmpty

/**
 * 任务级选项的脱敏摘要，随失败诊断事件上报（不传特权进程）：
 *
 * - `select`：`key = case`；`switch`：`key = true/false`（无法识别的 case 保留原 case 名）；
 * - `checkbox`：每个选中 case 记 `key.case = true`，未选记 `key = none`；
 * - `input`：自由文本与 `password` 字段只报 `filled` / `empty`，绝不上报明文（避免泄露兑换码、路径、账号、PIN 等）。
 */
object TelemetrySummary {

    private const val MAX_ENTRIES = 100
    private const val MAX_VALUE_LENGTH = 256
    private const val FILLED = "filled"
    private const val EMPTY = "empty"
    private const val NONE = "none"

    private val YES_CASES = setOf("Yes", "yes", "Y", "y")
    private val NO_CASES = setOf("No", "no", "N", "n")

    fun summarize(
        definition: ProjectDefinition,
        optionNames: List<String>,
        values: Map<String, OptionValue>,
    ): Map<String, String> = buildMap {
        optionNames.forEach { collect(definition, it, values, this, visited = emptySet()) }
    }

    private fun collect(
        definition: ProjectDefinition,
        optionName: String,
        values: Map<String, OptionValue>,
        into: MutableMap<String, String>,
        visited: Set<String>,
    ) {
        if (into.size >= MAX_ENTRIES || optionName in visited) return
        val option = definition.options[optionName] ?: return
        val value = values[optionName]

        fun put(key: String, text: String) {
            if (into.size < MAX_ENTRIES) {
                into[key] = TelemetryScrubber.scrubText(text).take(MAX_VALUE_LENGTH)
            }
        }

        val selected = when (option) {
            is OptionDefinition.Choice -> {
                val case = option.selectedCase(value)?.name
                if (case != null) {
                    put(optionName, if (option is OptionDefinition.Switch) switchValue(case) else case)
                }
                listOfNotNull(case)
            }

            is OptionDefinition.Checkbox -> {
                val cases = option.selectedCases(value)
                if (cases.isEmpty()) put(optionName, NONE)
                cases.forEach { put("$optionName.$it", "true") }
                cases
            }

            is OptionDefinition.Input -> {
                val inputs = (value as? OptionValue.Inputs)?.values.orEmpty()
                option.fields.forEach { field ->
                    put("$optionName.${field.name}", summarizeInput(field, inputs[field.name] ?: field.default))
                }
                return
            }
        }

        option.casesOrEmpty()
            .filter { it.name in selected }
            .flatMap { it.childOptionNames }
            .forEach { collect(definition, it, values, into, visited + optionName) }
    }

    private fun switchValue(case: String): String = when (case) {
        in YES_CASES -> "true"
        in NO_CASES -> "false"
        else -> case
    }

    /** 自由文本与 password（含纯数字 PIN）永不出设备，仅记录是否已填 */
    private fun summarizeInput(field: InputFieldDefinition, value: String): String = when {
        field.password || field.pipelineType == PipelineType.StringType ||
            TelemetryScrubber.isSensitiveKey(field.name) -> if (value.isBlank()) EMPTY else FILLED
        else -> value.ifBlank { EMPTY }
    }
}
