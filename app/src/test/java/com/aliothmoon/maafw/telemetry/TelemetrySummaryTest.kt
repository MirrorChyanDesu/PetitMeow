package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.domain.InputFieldDefinition
import com.aliothmoon.maafw.domain.OptionCaseDefinition
import com.aliothmoon.maafw.domain.OptionDefinition
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.PipelineType
import com.aliothmoon.maafw.domain.ProjectDefinition
import kotlinx.serialization.json.JsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

class TelemetrySummaryTest {

    private fun case(name: String) = OptionCaseDefinition(
        name = name,
        label = name,
        description = null,
        pipelineOverride = JsonObject(emptyMap()),
        childOptionNames = emptyList(),
    )

    private fun field(
        name: String,
        type: PipelineType,
        default: String = "",
        password: Boolean = false,
    ) = InputFieldDefinition(
        name = name,
        pipelineType = type,
        default = default,
        verify = null,
        patternMessage = null,
        description = null,
        password = password,
    )

    @Test
    fun `summarizes choices and collapses free text and password inputs to filled or empty`() {
        val definition = ProjectDefinition(
            name = "PetitMeow",
            version = "0.2.0",
            tasks = emptyList(),
            groups = emptyList(),
            resources = emptyList(),
            controllers = emptyList(),
            templates = emptyList(),
            options = mapOf(
                "auto_eat" to OptionDefinition.Switch(
                    name = "auto_eat",
                    label = "Auto Eat",
                    description = null,
                    cases = listOf(case("Yes"), case("No")),
                    defaultCase = "No",
                ),
                "redeem" to OptionDefinition.Input(
                    name = "redeem",
                    label = "Redeem",
                    description = null,
                    pipelineOverride = JsonObject(emptyMap()),
                    fields = listOf(
                        field(name = "custom_code", type = PipelineType.StringType),
                        field(name = "pin", type = PipelineType.IntType, password = true),
                        field(name = "empty_text", type = PipelineType.StringType),
                        field(name = "max_rounds", type = PipelineType.IntType, default = "5"),
                    ),
                ),
            ),
        )

        val summary = TelemetrySummary.summarize(
            definition = definition,
            optionNames = listOf("auto_eat", "redeem"),
            values = mapOf(
                "auto_eat" to OptionValue.SingleCase("Yes"),
                "redeem" to OptionValue.Inputs(
                    mapOf(
                        "custom_code" to "XBGD_SECRET_CODE",
                        "pin" to "123456",
                        "empty_text" to "   ",
                        "max_rounds" to "10",
                    ),
                ),
            ),
        )

        assertEquals("true", summary["auto_eat"])
        assertEquals("filled", summary["redeem.custom_code"])
        assertEquals("filled", summary["redeem.pin"])
        assertEquals("empty", summary["redeem.empty_text"])
        assertEquals("10", summary["redeem.max_rounds"])
        assertFalse(summary.values.any { it.contains("XBGD") || it.contains("123456") })
    }
}
