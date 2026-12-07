package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.project.PiParser
import com.aliothmoon.maafw.project.isProjectFileCandidate
import com.aliothmoon.maafw.session.SessionUiState
import com.aliothmoon.maafw.settings.AppSettings
import com.aliothmoon.maafw.ui.components.parseAnnouncementSections
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 遥测方案 C 安全红线边界测试：
 * - 默认关闭（opt-in）
 * - `AndroidManifest.xml` 强制 `io.sentry.auto-init = false`
 * - 零截图、零视图树、零附件上传
 * - `resource/interface.json` 合法 DSN、零采样率与合规多胶囊 `welcome`
 */
class TelemetryBoundaryTest {

    private fun locateRepoRoot(): File {
        var dir = File(System.getProperty("user.dir") ?: ".").absoluteFile
        repeat(4) {
            if (File(dir, "LICENSE").isFile && File(dir, "resource/interface.json").isFile) return dir
            dir = dir.parentFile ?: return dir
        }
        error("Cannot locate repository root from ${System.getProperty("user.dir")}")
    }

    @Test
    fun `telemetry defaults to off in settings and session ui state`() {
        assertEquals("false", AppSettings().telemetryEnabled)
        val initialUi = SessionUiState()
        assertFalse(initialUi.telemetryDeclared)
        assertFalse(initialUi.telemetryEnabled)
    }

    @Test
    fun `manifest forcibly disables sentry auto init`() {
        val manifest = File(locateRepoRoot(), "app/src/main/AndroidManifest.xml").readText(Charsets.UTF_8)
        val autoInitBlock = Regex(
            """<meta-data\s+[^>]*android:name="io\.sentry\.auto-init"[^>]*android:value="false"[^>]*/>""",
            RegexOption.DOT_MATCHES_ALL,
        )
        assertTrue(
            "AndroidManifest.xml must declare io.sentry.auto-init = false",
            autoInitBlock.containsMatchIn(manifest),
        )
    }

    @Test
    fun `telemetry package forbids screenshots, view hierarchy, default PII, and attachments`() {
        val telemetryDir = File(locateRepoRoot(), "app/src/main/java/com/aliothmoon/maafw/telemetry")
        val files = telemetryDir.walkTopDown().filter { it.isFile && it.extension == "kt" }.toList()
        assertTrue(files.isNotEmpty())

        val forbiddenPatterns = listOf(
            "isAttachScreenshot = true",
            "isAttachViewHierarchy = true",
            "isSendDefaultPii = true",
            "import io.sentry.Attachment",
            "Hint.withAttachment",
            "Hint.withAttachments",
            "ZipOutputStream",
            "buildImageBundle",
        )
        for (file in files) {
            val code = file.readText(Charsets.UTF_8)
            for (pattern in forbiddenPatterns) {
                assertFalse(
                    "Forbidden telemetry pattern '$pattern' found in ${file.name}",
                    code.contains(pattern),
                )
            }
        }

        val policyCode = File(telemetryDir, "TelemetryPolicy.kt").readText(Charsets.UTF_8)
        assertTrue(policyCode.contains("options.isSendDefaultPii = false"))
        assertTrue(policyCode.contains("options.isAttachScreenshot = false"))
        assertTrue(policyCode.contains("options.isAttachViewHierarchy = false"))
        assertTrue(policyCode.contains("TelemetryScrubber.stripAttachments(hint)"))
        assertTrue(policyCode.contains("TelemetryScrubber.scrubEvent"))
        assertTrue(policyCode.contains("TelemetryScrubber.scrubBreadcrumb"))
        assertTrue(policyCode.contains("TelemetryScrubber.scrubLogEvent"))
    }

    @Test
    fun `diagnostic log tail rejects image and binary files`() {
        assertTrue(DiagnosticLogTail.isTextLogFile(File("maafw.log")))
        assertTrue(DiagnosticLogTail.isTextLogFile(File("app.log.1")))
        assertTrue(DiagnosticLogTail.isTextLogFile(File("agent_stderr.txt")))

        listOf("error.png", "frame.jpg", "shot.jpeg", "a.webp", "bundle.zip", "model.onnx", "core.dmp").forEach { name ->
            assertFalse("Must reject non-text file $name", DiagnosticLogTail.isTextLogFile(File(name)))
        }
    }

    @Test
    fun `interface json configures zero-screenshot sentry telemetry and multi-pill welcome`() {
        val raw = File(locateRepoRoot(), "resource/interface.json").readText(Charsets.UTF_8)
        val root = Json.parseToJsonElement(raw).jsonObject

        val telemetry = PiParser.parseTelemetry(root)
        assertNotNull("interface.json must declare telemetry.sentry", telemetry)
        assertTrue("DSN must match Sentry/GlitchTip HTTPS allowlist", TelemetryPolicy.isValidDsn(telemetry!!.dsn))
        assertFalse(telemetry.tracing)
        assertEquals(0.0, telemetry.tracesSampleRate, 0.0)
        assertEquals(0.0, telemetry.failureAttachmentsSampleRate, 0.0)
        assertEquals("production", telemetry.environment)

        // 保留 #28 与 #32 的顶层字段
        assertEquals("LICENSE", root["license"]?.jsonPrimitive?.content)
        assertEquals("https://github.com/huanxin886/PetitMeow", root["github"]?.jsonPrimitive?.content)

        val welcome = root["welcome"]!!.jsonArray.map { it.jsonPrimitive.content }
        assertEquals(3, welcome.size)
        welcome.forEach { entry ->
            assertFalse("welcome entry must not be parsed as file path", isProjectFileCandidate(entry))
            assertFalse("welcome entry should avoid '/'", entry.contains('/'))
            assertFalse("welcome entry should avoid '\\'", entry.contains('\\'))
        }
        val sections = parseAnnouncementSections(welcome)
        assertEquals(listOf("欢迎使用", "独立开源与隐私声明", "首次使用提示"), sections.map { it.pillLabel })
    }
}
