package com.aliothmoon.maafw.ai

import com.aliothmoon.maafw.capability.RedeemCodeStore
import com.aliothmoon.maafw.telemetry.TelemetryScrubber
import io.mockk.every
import io.mockk.mockk
import io.mockk.verify
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AiLogDiagnosticsAndRedeemTest {

    private val fakeApiKey = "sk-test-fake-diag-key-5544332211"

    private fun enabledStore(): AiSettingsStore =
        AiSettingsStore(InMemorySharedPreferences(), JvmAesGcmSecretCipher()).apply {
            acceptConsentAndEnable()
            setTextModel("gpt-test")
            saveApiKey(fakeApiKey)
        }

    @Test
    fun `logDiagnostics scrubs secrets before sending and parses structured JSON`() = runTest {
        val transport = FakeAiChatTransport(
            AiClientResult.Success(
                AiChatResponse(
                    content = """
                        ```json
                        {
                          "summary": "Rod equip check timed out.",
                          "root_causes": ["Tool wheel did not open before click."],
                          "calibration_suggestions": ["Verify tool_wheel anchor near (1165, 360)."],
                          "severity": "warning",
                          "confidence": "high"
                        }
                        ```
                    """.trimIndent(),
                    toolCalls = emptyList(),
                    finishReason = "stop",
                    model = "gpt-test",
                    usage = null,
                    latencyMs = 45L,
                ),
            ),
        )
        val rawLogs = listOf(
            "[12:00:01][Info] Player UID: 987654321 nickname=SecretIslandGuy",
            "[12:00:02][Warning] Retry with $fakeApiKey Bearer topSecretToken1234",
            "[12:00:03][Error] Match miss at /data/user/0/app/frame.png",
            "[12:00:03][Error] Match miss at /data/user/0/app/frame.png",
            "[12:00:04][Info] Code XBGD2026SECRET email=player@example.com pin=654321",
        )
        val diag = AiLogDiagnostics(
            settingsStore = enabledStore(),
            client = transport,
            tailLogsProvider = { rawLogs },
        )

        val outcome = diag.diagnoseRecentLogs(maxLines = 50)
        assertTrue(outcome is LogDiagnosisOutcome.Success)
        val report = (outcome as LogDiagnosisOutcome.Success).report
        assertEquals("Rod equip check timed out.", report.summary)
        assertEquals(DiagnosisSeverity.WARNING, report.severity)
        assertEquals(DiagnosisConfidence.HIGH, report.confidence)
        assertEquals(1, report.rootCauses.size)
        assertEquals(1, report.calibrationSuggestions.size)

        val sentPrompt = transport.recordedRequests.single().messages.last().content.orEmpty()
        assertFalse(sentPrompt.contains("987654321"))
        assertFalse(sentPrompt.contains("SecretIslandGuy"))
        assertFalse(sentPrompt.contains(fakeApiKey))
        assertFalse(sentPrompt.contains("topSecretToken1234"))
        assertFalse(sentPrompt.contains("/data/user/0/app/frame.png"))
        assertFalse(sentPrompt.contains("XBGD2026SECRET"))
        assertFalse(sentPrompt.contains("player@example.com"))
        assertFalse(sentPrompt.contains("654321"))
        assertTrue(sentPrompt.contains("(x2)"))
        assertTrue(sentPrompt.contains(TelemetryScrubber.REDACTED_UID))
    }

    @Test
    fun `logDiagnostics skips when subswitch disabled or no logs`() = runTest {
        val store = enabledStore().apply { setLogDiagnosisEnabled(false) }
        val transport = FakeAiChatTransport()
        val diag = AiLogDiagnostics(store, transport) { listOf("line 1") }
        assertEquals(
            LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.SUBSWITCH_OFF),
            diag.diagnoseRecentLogs(),
        )
        assertTrue(transport.recordedRequests.isEmpty())

        store.setLogDiagnosisEnabled(true)
        val emptyDiag = AiLogDiagnostics(store, transport) { emptyList() }
        assertEquals(
            LogDiagnosisOutcome.Skipped(LogDiagnosisSkipReason.NO_LOGS),
            emptyDiag.diagnoseRecentLogs(),
        )
    }

    @Test
    fun `redeemExtractor extracts offline candidates filters noise and never writes before confirm`() = runTest {
        val store = mockk<RedeemCodeStore>()
        every { store.rawCustomCsv() } returns "xbgd2026old,ALREADY123"
        every { store.addCodes(any()) } returns buildJsonObject { put("added", 2) }

        val transport = FakeAiChatTransport()
        val extractor = AiRedeemCodeExtractor(
            settingsStore = enabledStore(),
            client = transport,
            redeemCodeStore = store,
        )

        val announcement = """
            Official Notice 20261207 (Android14, 1280x720, v120):
            Visit https://example.com/news/ABC123DEF456 for details.
            My UID: 100234567 email test@example.com
            \u5151\u6362\u7801\uFF1AXBGD2026OLD
            \u793C\u5305\u7801: MWDX88SPRING
            Redeem code: STAR2026GIFT
            Bonus token: MEOW7788
        """.trimIndent()
            .replace("\\u5151\\u6362\\u7801\\uFF1A", "\u5151\u6362\u7801\uFF1A")
            .replace("\\u793C\\u5305\\u7801", "\u793C\u5305\u7801")

        val extracted = extractor.extract(announcement, useLlm = false)
        assertFalse(extracted.usedLlm)
        // 提取阶段严禁写入 RedeemCodeStore
        verify(exactly = 0) { store.addCodes(any()) }

        val byCode = extracted.candidates.associateBy { it.code }
        assertTrue("XBGD2026OLD" in byCode)
        assertTrue(byCode["XBGD2026OLD"]!!.alreadyExists)
        assertFalse(byCode["XBGD2026OLD"]!!.selected)

        assertTrue("MWDX88SPRING" in byCode)
        assertFalse(byCode["MWDX88SPRING"]!!.alreadyExists)
        assertTrue(byCode["MWDX88SPRING"]!!.selected)
        assertEquals("MWDX****", byCode["MWDX88SPRING"]!!.masked)

        assertTrue("STAR2026GIFT" in byCode)
        assertTrue("MEOW7788" in byCode)

        // 噪声项绝不被误提取
        assertFalse("ABC123DEF456" in byCode)
        assertFalse("1280X720" in byCode)
        assertFalse("20261207" in byCode)
        assertFalse("ANDROID14" in byCode)
        assertFalse("V120" in byCode)
        assertFalse("100234567" in byCode)

        // 仅导入用户保留勾选的新码
        val updated = extracted.candidates.map { c ->
            if (c.code == "MEOW7788") c.copy(selected = false) else c
        }
        val imported = extractor.confirmAndImport(updated)
        assertEquals(2, imported.requestedCount)
        verify(exactly = 1) { store.addCodes(listOf("MWDX88SPRING", "STAR2026GIFT")) }
    }

    @Test
    fun `redeemExtractor with LLM preserves public codes while scrubbing PII and still delays write`() = runTest {
        val store = mockk<RedeemCodeStore>()
        every { store.rawCustomCsv() } returns ""
        val transport = FakeAiChatTransport(
            AiClientResult.Success(
                AiChatResponse(
                    content = """{"codes":["PETITLIVE","XBGD2026NEW"]}""",
                    toolCalls = emptyList(),
                    finishReason = "stop",
                    model = "gpt-test",
                    usage = null,
                    latencyMs = 30L,
                ),
            ),
        )
        val extractor = AiRedeemCodeExtractor(enabledStore(), transport, store)

        val result = extractor.extract(
            rawText = "UID: 999111222 api=$fakeApiKey Code: XBGD2026NEW livestream phrase PETITLIVE",
            useLlm = true,
        )
        assertTrue(result.usedLlm)
        verify(exactly = 0) { store.addCodes(any()) }

        val sent = transport.recordedRequests.single().messages.last().content.orEmpty()
        assertTrue("Public code must remain visible to LLM", sent.contains("XBGD2026NEW"))
        assertFalse("UID must be scrubbed", sent.contains("999111222"))
        assertFalse("API key must be scrubbed", sent.contains(fakeApiKey))

        val codes = result.candidates.map { it.code }.toSet()
        assertTrue("XBGD2026NEW" in codes)
        assertTrue("PETITLIVE" in codes)

        // 全部取消勾选后 confirmAndImport 零写入
        val noneSelected = extractor.confirmAndImport(result.candidates.map { it.copy(selected = false) })
        assertEquals(0, noneSelected.requestedCount)
        verify(exactly = 0) { store.addCodes(any()) }
    }

    @Test
    fun `redeemExtractor marks builtinCodesProvider entries as alreadyExists during preview`() = runTest {
        val store = mockk<RedeemCodeStore>()
        every { store.rawCustomCsv() } returns ""
        val extractor = AiRedeemCodeExtractor(
            settingsStore = enabledStore(),
            client = FakeAiChatTransport(),
            redeemCodeStore = store,
            builtinCodesProvider = { setOf("XBGD2026BUILTIN") },
        )

        val result = extractor.extract(
            rawText = "Codes: xbgd2026builtin and XBGD2026FRESH",
            useLlm = false,
        )
        val byCode = result.candidates.associateBy { it.code }
        assertTrue(byCode["XBGD2026BUILTIN"]!!.alreadyExists)
        assertFalse(byCode["XBGD2026BUILTIN"]!!.selected)
        assertFalse(byCode["XBGD2026FRESH"]!!.alreadyExists)
        assertTrue(byCode["XBGD2026FRESH"]!!.selected)
        verify(exactly = 0) { store.addCodes(any()) }
    }
}
