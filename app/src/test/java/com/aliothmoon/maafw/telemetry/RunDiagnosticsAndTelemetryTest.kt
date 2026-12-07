package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.capability.UidMasker
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.TaskDefinition
import com.aliothmoon.maafw.domain.TelemetryDefinition
import com.aliothmoon.maafw.log.LogExportCollector
import com.aliothmoon.maafw.maa.MaaMsg
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.ExecutionResult
import com.aliothmoon.maafw.runner.LiveRunMetricsAccumulator
import com.aliothmoon.maafw.runner.ParsedMetricPayload
import com.aliothmoon.maafw.runner.RunLogComposer
import com.aliothmoon.maafw.runner.RunLogContext
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunPlan
import com.aliothmoon.maafw.runner.RunnerEvent
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.runner.SlidingFpsTracker
import com.aliothmoon.maafw.runner.ThermalStateReader
import com.aliothmoon.maafw.runner.isPetitMetricLine
import com.aliothmoon.maafw.runner.parsePetitMetricLine
import com.aliothmoon.maafw.runner.parseStructuredAgentLine
import com.aliothmoon.maafw.runner.splitUserFacing
import com.aliothmoon.maafw.runner.toLogText
import com.aliothmoon.maafw.service.ThermalLevel
import com.aliothmoon.maafw.service.ThermalSnapshot
import com.aliothmoon.maafw.settings.AppSettings
import com.aliothmoon.maafw.settings.FakeAppSettingsGateway
import com.aliothmoon.maafw.update.UpdateChannel
import io.mockk.mockk
import io.sentry.Attachment
import io.sentry.Breadcrumb
import io.sentry.Hint
import io.sentry.ISpan
import io.sentry.NoOpSpan
import io.sentry.SentryEvent
import io.sentry.SentryLogLevel
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.test.UnconfinedTestDispatcher
import kotlinx.coroutines.test.advanceUntilIdle
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.buildJsonObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File
import java.util.concurrent.atomic.AtomicInteger
import kotlin.coroutines.CoroutineContext
import kotlin.io.path.createTempDirectory

@OptIn(ExperimentalCoroutinesApi::class)
class RunDiagnosticsAndTelemetryTest {

    private lateinit var tempRoot: File
    private val validDsn = "https://0123456789abcdef@o12345.ingest.us.sentry.io/999"

    private class CapturingRuntime : TelemetryRuntime {
        val inits = java.util.concurrent.CopyOnWriteArrayList<ActiveTelemetry>()
        val events = java.util.concurrent.CopyOnWriteArrayList<SentryEvent>()
        val maskedAttachments = java.util.concurrent.CopyOnWriteArrayList<ByteArray?>()
        @Volatile
        var closes = 0

        override fun init(
            telemetry: ActiveTelemetry,
            release: String,
            appVersion: String,
            buildType: String,
            secretsProvider: () -> List<String>,
        ) {
            inits += telemetry
        }

        override fun endSessionAndClose() {
            closes++
        }

        override fun startTransaction(name: String, op: String): ISpan = NoOpSpan.getInstance()
        override fun setTag(key: String, value: String) = Unit
        override fun addBreadcrumb(breadcrumb: Breadcrumb) = Unit

        override fun captureEvent(event: SentryEvent): String {
            maskedAttachments += null
            events += event
            return event.eventId.toString()
        }

        override fun captureEventWithMaskedSnapshot(event: SentryEvent, jpegBytes: ByteArray?): String {
            maskedAttachments += jpegBytes
            events += event
            return event.eventId.toString()
        }

        fun awaitEvents(expectedCount: Int, timeoutMs: Long = 3_000L) {
            val deadline = System.nanoTime() + timeoutMs * 1_000_000L
            while (events.size < expectedCount && System.nanoTime() < deadline) {
                Thread.sleep(10L)
            }
        }

        override fun captureLog(level: SentryLogLevel, attributes: Map<String, Any>, body: String) = Unit
    }

    @Before
    fun setUp() {
        tempRoot = createTempDirectory("petit-diag-test").toFile()
    }

    @After
    fun tearDown() {
        tempRoot.deleteRecursively()
    }

    private fun sampleProject(dsn: String = validDsn): ProjectState.Ready =
        ProjectState.Ready(
            definition = ProjectDefinition(
                name = "PetitMeow",
                version = "0.3.0",
                telemetry = TelemetryDefinition(
                    dsn = dsn,
                    tracing = false,
                    tracesSampleRate = 0.0,
                    failureAttachmentsSampleRate = 1.0,
                    environment = "production",
                ),
                tasks = listOf(
                    TaskDefinition(
                        name = "PetitAutoWoodcutting",
                        entry = "PetitAutoWoodcutting",
                        label = "Auto Woodcutting",
                        description = null,
                        groups = listOf("mapping"),
                        optionNames = emptyList(),
                        pipelineOverride = buildJsonObject {},
                        controllers = emptyList(),
                        resources = emptyList(),
                        defaultCheck = false,
                    ),
                ),
                groups = emptyList(),
                options = emptyMap(),
                resources = emptyList(),
                controllers = emptyList(),
                templates = emptyList(),
            ),
            diagnostics = emptyList(),
        )

    @Test
    fun `telemetryEnabled and telemetryAttachScreenshots strictly default to false`() {
        val defaults = AppSettings()
        assertEquals("false", defaults.telemetryEnabled)
        assertEquals("false", defaults.telemetryAttachScreenshots)

        val inactive = TelemetryPolicy.resolveActive(
            project = sampleProject(),
            settingsLoaded = true,
            enabled = false,
            channel = UpdateChannel.STABLE,
            buildProjectVersion = "0.3.0",
            attachScreenshots = true,
        )
        assertNull("Secondary toggle must never activate telemetry when master is off", inactive)

        val defaultActive = TelemetryPolicy.resolveActive(
            project = sampleProject(),
            settingsLoaded = true,
            enabled = true,
            channel = UpdateChannel.STABLE,
            buildProjectVersion = "0.3.0",
        )
        assertNotNull(defaultActive)
        assertFalse(defaultActive!!.attachMaskedScreenshot)
        assertFalse(defaultActive.failureAttachmentsEnabled)
        assertFalse(defaultActive.attachScreenshot)
        assertFalse(defaultActive.attachViewHierarchy)
        assertFalse(defaultActive.sendDefaultPii)

        val dualOptIn = TelemetryPolicy.resolveActive(
            project = sampleProject(),
            settingsLoaded = true,
            enabled = true,
            channel = UpdateChannel.STABLE,
            buildProjectVersion = "0.3.0",
            attachScreenshots = true,
        )
        assertNotNull(dualOptIn)
        assertTrue(dualOptIn!!.attachMaskedScreenshot)
        assertTrue(dualOptIn.failureAttachmentsEnabled)
        // SDK auto-screenshot (unmasked), view hierarchy, and default PII remain permanently disabled
        assertFalse(dualOptIn.attachScreenshot)
        assertFalse(dualOptIn.attachViewHierarchy)
        assertFalse(dualOptIn.sendDefaultPii)
    }

    @Test
    fun `sanitizeAttachments strips everything when off and retains at most 1 masked jpeg when on`() {
        val validBytes = ByteArray(1024) { 0x42 }
        val secondValidBytes = ByteArray(512) { 0x24 }
        val oversizedBytes = ByteArray(RunDiagnosticsStore.MAX_SCREENSHOT_BYTES + 1) { 0x11 }

        // Toggle OFF -> strips all attachments including valid masked snapshot
        val offHint = Hint().apply {
            screenshot = Attachment(validBytes, "auto.png", "image/png")
            viewHierarchy = Attachment(validBytes, "vh.json", "application/json")
            addAttachment(Attachment(validBytes, RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME, "image/jpeg"))
        }
        TelemetryScrubber.sanitizeAttachments(offHint, allowMaskedSnapshot = false)
        assertNull(offHint.screenshot)
        assertNull(offHint.viewHierarchy)
        assertTrue(offHint.attachments.isEmpty())

        // Toggle ON -> drops auto screenshot, viewHierarchy, non-jpeg, wrong name, oversized, and extra copies
        val onHint = Hint().apply {
            screenshot = Attachment(validBytes, "auto.png", "image/png")
            viewHierarchy = Attachment(validBytes, "vh.json", "application/json")
            addAttachment(Attachment(validBytes, "raw_error.png", "image/png"))
            addAttachment(Attachment(oversizedBytes, RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME, "image/jpeg"))
            addAttachment(Attachment(validBytes, RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME, "image/jpeg"))
            addAttachment(Attachment(secondValidBytes, RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME, "image/jpeg"))
        }
        TelemetryScrubber.sanitizeAttachments(onHint, allowMaskedSnapshot = true)
        assertNull(onHint.screenshot)
        assertNull(onHint.viewHierarchy)
        assertEquals(1, onHint.attachments.size)
        val kept = onHint.attachments.single()
        assertEquals(RunDiagnosticsStore.MASKED_ATTACHMENT_FILENAME, kept.filename)
        assertEquals("image/jpeg", kept.contentType)
        assertEquals(validBytes.size, kept.bytes!!.size)
    }

    @Test
    fun `bottom-right UID pixel blackout sets Color BLACK inside exact scaled rect`() {
        val black = 0xFF000000.toInt()
        val white = 0xFFFFFFFF.toInt()

        // 1280x720 baseline: (1010..1280, 675..720)
        assertEquals(listOf(1010, 675, 270, 45), UidMasker.uidRectPx(1280, 720))
        val w720 = 1280
        val h720 = 720
        val src720 = IntArray(w720 * h720) { white }
        val masked720 = RunDiagnosticsStore.maskPixelsBottomRightUid(src720, w720, h720)
        assertEquals(white, masked720[0])
        assertEquals(white, masked720[360 * w720 + 640])
        assertEquals(white, masked720[674 * w720 + 1009])
        assertEquals(white, masked720[675 * w720 + 1009])
        assertEquals(white, masked720[674 * w720 + 1010])
        assertEquals(black, masked720[675 * w720 + 1010])
        assertEquals(black, masked720[719 * w720 + 1279])
        for (y in 675 until 720) {
            for (x in 1010 until 1280) {
                assertEquals("Pixel ($x,$y) must be blacked out", black, masked720[y * w720 + x])
            }
        }

        // Scaled high-res 640x360 check (half of 1280x720 -> x=505, y=337)
        val rectScaled = UidMasker.uidRectPx(640, 360)
        val srcScaled = IntArray(640 * 360) { white }
        val maskedScaled = RunDiagnosticsStore.maskPixelsBottomRightUid(srcScaled, 640, 360)
        assertEquals(black, maskedScaled[rectScaled[1] * 640 + rectScaled[0]])
        assertEquals(black, maskedScaled[359 * 640 + 639])
        assertEquals(white, maskedScaled[(rectScaled[1] - 1) * 640 + (rectScaled[0] - 1)])
    }

    @Test
    fun `selectCompressedPayload walks quality 82-68-52 and downscales under 250 KiB`() {
        val attempts = mutableListOf<Triple<Int, Int, Int>>()
        val maxBytes = RunDiagnosticsStore.MAX_SCREENSHOT_BYTES
        val result = RunDiagnosticsStore.selectCompressedPayload(1280, 720, maxBytes) { w, h, q ->
            attempts += Triple(w, h, q)
            // Simulate size proportional to pixels * quality; fits only after first 0.75x downscale at q=52
            val simulated = ((w.toLong() * h * q) / 150L).toInt()
            ByteArray(simulated)
        }
        assertNotNull(result)
        assertTrue("Encoded bytes must be <= 250 KiB", result!!.size <= maxBytes)
        assertEquals(Triple(1280, 720, 82), attempts[0])
        assertEquals(Triple(1280, 720, 68), attempts[1])
        assertEquals(Triple(1280, 720, 52), attempts[2])
        assertEquals(960, attempts[3].first)
        assertEquals(540, attempts[3].second)
        assertEquals(82, attempts[3].third)

        // If encoder always exceeds maxBytes, returns null rather than violating hard budget
        val impossible = RunDiagnosticsStore.selectCompressedPayload(640, 360, maxBytes) { _, _, _ ->
            ByteArray(maxBytes + 10)
        }
        assertNull(impossible)
    }

    @Test
    fun `petit metric lines parse accurately and never spam user log rows or flood window`() {
        val line = """@@PETIT:METRIC@@ {"phase":"reel","fps":29.5,"gate_ms":14.2,"bite_cc":0.89,"gold_ratio":0.14,"sigma_xy":3.4,"targets_done":7,"targets_total":12,"reprobes":2,"revision":5,"island_id":"home_01","error_code":"NONE","counters":{"fish_caught":7,"casts":9},"match_scores":{"bobber":0.93},"extra_hits":4}"""
        assertTrue(isPetitMetricLine(line))
        val parsed = parsePetitMetricLine(line)
        assertNotNull(parsed)
        assertEquals("reel", parsed!!.phase)
        assertEquals(29.5, parsed.fps!!, 1e-6)
        assertEquals(14.2, parsed.gateMs!!, 1e-6)
        assertEquals(0.89, parsed.biteCc!!, 1e-6)
        assertEquals(0.14, parsed.goldRatio!!, 1e-6)
        assertEquals(3.4, parsed.sigmaXy!!, 1e-6)
        assertEquals(7, parsed.targetsDone)
        assertEquals(12, parsed.targetsTotal)
        assertEquals(2, parsed.reprobes)
        assertEquals(5L, parsed.revision)
        assertEquals("home_01", parsed.islandId)
        assertEquals("NONE", parsed.errorCode)
        assertEquals(7.0, parsed.counters["fish_caught"]!!, 1e-6)
        assertEquals(4.0, parsed.counters["extra_hits"]!!, 1e-6)
        assertEquals(0.93, parsed.matchScores["bobber"]!!, 1e-6)
        assertEquals(0.89, parsed.matchScores["bite_cc"]!!, 1e-6)

        // Malformed JSON metric line is still detected (suppressed from logs) and parses to null
        val badLine = "@@PETIT:METRIC@@ {not valid json"
        assertTrue(isPetitMetricLine(badLine))
        assertNull(parsePetitMetricLine(badLine))

        // Mixed stdout batch splits metrics alongside @@PETIT:INFO|OK|WARN|ERR@@
        val batch = RunnerEvent.AgentOutput(
            listOf(
                "@@PETIT:INFO@@ starting cast",
                line,
                "@@PETIT:OK@@ caught bass",
                badLine,
                "@@PETIT:WARN@@ low bait",
                "@@PETIT:ERR@@ hook missed",
            ).joinToString("\n"),
            fromStderr = false,
        )
        val parts = batch.splitUserFacing()
        assertEquals(6, parts.size)
        assertEquals("", parts[1].toLogText())
        assertEquals("caught bass", parseStructuredAgentLine(parts[2].line)?.text)

        val collected = mutableListOf<ParsedMetricPayload>()
        val composer = RunLogComposer(onMetric = { collected += it })
        // Send 30 metric lines at identical timestamp -> zero log entries, zero flood warning
        repeat(30) { i ->
            assertNull(composer.compose(RunnerEvent.AgentOutput(line, fromStderr = false), i.toLong(), 1_000L, RunLogContext()))
        }
        assertEquals(30, collected.size)
        val infoEntry = composer.compose(parts[0], 100L, 1_000L, RunLogContext())
        assertEquals(RunLogKind.Info, infoEntry?.kind)
        val rawAfterMetrics = composer.compose(RunnerEvent.AgentOutput("normal log", fromStderr = false), 101L, 1_000L, RunLogContext())
        assertEquals(RunLogKind.Agent, rawAfterMetrics?.kind)
    }

    @Test
    fun `sliding fps tracker computes exact avg p50 p95 and rejects invalid samples`() {
        val tracker = SlidingFpsTracker(windowSize = 5)
        // Invalid samples ignored
        tracker.record(Double.NaN)
        tracker.record(Double.POSITIVE_INFINITY)
        tracker.record(-5.0)
        tracker.record(500.0)
        assertEquals(0, tracker.snapshot().sampleCount)

        // Feed 10, 20, 30, 40, 50
        listOf(30.0, 10.0, 50.0, 20.0, 40.0).forEach(tracker::record)
        val s1 = tracker.snapshot()
        assertEquals(5, s1.sampleCount)
        assertEquals(40.0, s1.current, 1e-6)
        assertEquals(30.0, s1.avg, 1e-6)
        assertEquals(30.0, s1.p50, 1e-6)
        // pos = 0.95 * (5 - 1) = 3.8 -> 40 + 0.8 * (50 - 40) = 48.0
        assertEquals(48.0, s1.p95, 1e-6)

        // Evict oldest (30.0), window becomes [10, 20, 40, 50, 60]
        tracker.record(60.0)
        val s2 = tracker.snapshot()
        assertEquals(5, s2.sampleCount)
        assertEquals(60.0, s2.current, 1e-6)
        assertEquals(36.0, s2.avg, 1e-6)
        assertEquals(40.0, s2.p50, 1e-6)
        assertEquals(58.0, s2.p95, 1e-6)
    }

    @Test
    fun `thermal json parser parses all levels safely`() {
        val snap = ThermalStateReader.parseThermalJson(
            """{"level":"throttle","temp_c":44.6,"fps_scale":0.5,"updated_ms":1700000000000}""",
        )
        assertNotNull(snap)
        assertEquals(ThermalLevel.THROTTLE, snap!!.level)
        assertEquals(44.6f, snap.tempC, 0.01f)
        assertEquals(0.5, snap.fpsScale, 1e-6)
        assertNull(ThermalStateReader.parseThermalJson("not-json"))
    }

    @Test
    fun `run diagnostics store saves scrubs loads prunes to 30 and scans snapshots`() {
        val runsDir = File(tempRoot, "debug/runs")
        val logDir = File(tempRoot, "log")
        val piRoot = File(tempRoot, "pi")
        val store = RunDiagnosticsStore(runsDir, maxRetainedRuns = 30)

        assertFalse(RunDiagnosticsStore.isSafeRunId("../escape"))
        assertFalse(RunDiagnosticsStore.isSafeRunId("a/b"))
        assertFalse(RunDiagnosticsStore.isSafeRunId("a\\b"))
        assertFalse(RunDiagnosticsStore.isSafeRunId("run:1"))
        assertFalse(RunDiagnosticsStore.isSafeRunId(""))
        assertFalse(RunDiagnosticsStore.isSafeRunId("a".repeat(97)))
        assertTrue(RunDiagnosticsStore.isSafeRunId("run_2026_01"))

        // Save 35 reports -> automatically prunes oldest 5, retaining 30 newest
        for (i in 1..35) {
            store.saveReport(
                RunDiagnosticReport(
                    runId = "run_%02d".format(i),
                    startedAtMs = 1_000_000L + i * 1_000L,
                    durationMs = 5_200L,
                    outcome = if (i == 35) RunDiagnosticReport.OUTCOME_FAILED else RunDiagnosticReport.OUTCOME_OK,
                    backend = "shizuku",
                    displayMode = "virtual",
                    resolution = "1280x720",
                    fpsAvg = 29.4,
                    fpsP50 = 30.0,
                    fpsP95 = 30.0,
                    thermalPeakC = 41.2f,
                    thermalLevel = "normal",
                    tasks = listOf(
                        RunTaskDiagnostic(
                            taskId = "PetitAutoWoodcutting",
                            group = "mapping",
                            status = if (i == 35) RunTaskDiagnostic.STATUS_FAILED else RunTaskDiagnostic.STATUS_OK,
                            durationMs = 5_000L,
                            stepCount = 14,
                            counters = mapOf("trees_cut" to 6.0),
                            matchScores = mapOf("trunk" to 0.91),
                            errorCode = if (i == 35) "LOW_STAMINA" else null,
                            errorMessage = if (i == 35) "UID: 99887766 token=super_secret_tok at /sdcard/pic.png" else null,
                        ),
                    ),
                    recentLogs = listOf("redeem=XBGD2026 email=alice@example.com MyDynPass123"),
                    stderrTail = listOf("unlock_pin=2580 Authorization: Bearer abcdef1234567890"),
                ),
                dynamicSecrets = listOf("MyDynPass123"),
            )
        }

        val all = store.listReports(limit = 50)
        assertEquals(30, all.size)
        assertEquals("run_35", all.first().runId)
        assertEquals("run_06", all.last().runId)
        assertNull(store.loadReport("run_01"))

        // Verify persisted report was scrubbed
        val latest = store.loadReport("run_35")!!
        val errMsg = latest.tasks.single().errorMessage!!
        assertFalse(errMsg.contains("99887766"))
        assertFalse(errMsg.contains("super_secret_tok"))
        assertFalse(errMsg.contains("/sdcard/pic.png"))
        val logLine = latest.recentLogs.single()
        assertFalse(logLine.contains("XBGD2026"))
        assertFalse(logLine.contains("alice@example.com"))
        assertFalse(logLine.contains("MyDynPass123"))
        val errTail = latest.stderrTail.single()
        assertFalse(errTail.contains("2580"))
        assertFalse(errTail.contains("abcdef1234567890"))

        val summary = RunDiagnosticsStore.formatRedactedTextSummary(latest)
        assertTrue(summary.contains("run_35"))
        assertTrue(summary.contains("LOW_STAMINA"))
        assertFalse(summary.contains("99887766"))

        // Verify snapshot scanning across debug/runs, log/on_error, and debug/inspect
        val now = System.currentTimeMillis()
        val runShot = File(runsDir, "run_35/err_1.jpg").apply { writeBytes(byteArrayOf(1, 2, 3)); setLastModified(now - 1_000L) }
        val onErrShot = File(logDir, "on_error/node_fail.png").apply { parentFile?.mkdirs(); writeBytes(byteArrayOf(4, 5)); setLastModified(now - 2_000L) }
        val inspectShot = File(piRoot, "debug/inspect/frame_0.png").apply { parentFile?.mkdirs(); writeBytes(byteArrayOf(6, 7)); setLastModified(now - 3_000L) }
        val scanned = store.scanAvailableSnapshots(logDir, piRoot)
        assertEquals(listOf(runShot.name, onErrShot.name, inspectShot.name), scanned.map { it.name })
        assertEquals(listOf(true, false, false), scanned.map { it.alreadyMasked })

        // Verify LogExportCollector picks up debug/runs/<run_id>/report.json & masked jpg
        val collected = LogExportCollector.collect(listOf(logDir, File(tempRoot, "debug")), now)
            .map { it.relativeTo(tempRoot).invariantSeparatorsPath }
        assertTrue("debug/runs/run_35/report.json" in collected)
        assertTrue("debug/runs/run_35/err_1.jpg" in collected)

        // Verify contextual hint classifier
        assertEquals(ErrorHintKind.LOW_STAMINA, RunDiagnosticsStore.classifyErrorHint("LOW_STAMINA", null))
        assertEquals(ErrorHintKind.VIRTUAL_DISPLAY_DISCONNECTED, RunDiagnosticsStore.classifyErrorHint(null, "virtual_display lost"))
        assertEquals(ErrorHintKind.WHITE_SPLASH_TIMEOUT, RunDiagnosticsStore.classifyErrorHint("WHITE_SCREEN", "boot_timeout"))
        assertEquals(ErrorHintKind.ACCESSIBILITY_PINCH, RunDiagnosticsStore.classifyErrorHint(null, "a11y pinch unsupported"))
    }

    @Test
    fun `telemetry controller writes local offline report when disabled and enriches sentry events when opted in`() =
        runTest(UnconfinedTestDispatcher()) {
            val eventsFlow = MutableSharedFlow<RunnerEventEnvelope>()
            val projectFlow = MutableStateFlow<ProjectState>(sampleProject())
            val settings = FakeAppSettingsGateway().apply {
                loaded.value = true
                telemetryEnabled.value = false
            }
            val attachFlow = MutableStateFlow(false)
            val runtime = CapturingRuntime()
            val metrics = LiveRunMetricsAccumulator(clock = { 10_000L })
            val store = RunDiagnosticsStore(File(tempRoot, "debug/runs"))
            val fakeMaskedJpeg = ByteArray(2048) { 0x7F }

            val controller = TelemetryController(
                projectState = projectFlow,
                settings = settings,
                runnerEvents = eventsFlow,
                scope = backgroundScope,
                secrets = { listOf("TopSecretDyn99") },
                runtime = runtime,
                logSources = { emptyList() },
                crashDir = { File(tempRoot, "log/crash") },
                collectRunTags = { emptyMap() },
                buildProjectVersion = "0.3.0",
                clientAppVersion = "0.3.0",
                clientBuildType = "debug",
                attachScreenshotsFlow = attachFlow,
                metricsAccumulator = metrics,
                diagnosticsStoreProvider = { store },
                maskedScreenshotProvider = { fakeMaskedJpeg },
                clock = { 10_000L },
                ioDispatcher = UnconfinedTestDispatcher(testScheduler),
            )
            controller.setup()
            advanceUntilIdle()

            // 1) Telemetry OFF -> zero Sentry init, yet local report.json is persisted
            metrics.updateThermal(ThermalSnapshot(ThermalLevel.THROTTLE, 44.5f, 0.5, 10_000L))
            eventsFlow.emit(RunnerEventEnvelope("run-offline", "Woodcut", RunnerEvent.Progress("PetitAutoWoodcutting", 0, 1)))
            eventsFlow.emit(
                RunnerEventEnvelope(
                    "run-offline",
                    "Woodcut",
                    RunnerEvent.AgentOutput("""@@PETIT:METRIC@@ {"phase":"chop","fps":28.0,"counters":{"trees":3}}""", false),
                ),
            )
            eventsFlow.emit(RunnerEventEnvelope("run-offline", "Woodcut", RunnerEvent.TaskFinished(0, success = true)))
            eventsFlow.emit(RunnerEventEnvelope("run-offline", "Woodcut", RunnerEvent.ExecutionFinished(ExecutionResult.Completed(emptyList()))))
            advanceUntilIdle()
            assertTrue(runtime.inits.isEmpty())
            val offlineReport = store.loadReport("run-offline")
            assertNotNull(offlineReport)
            assertEquals("ok", offlineReport!!.outcome)
            assertEquals(28.0, offlineReport.fpsAvg, 1e-6)
            assertEquals("throttle", offlineReport.thermalLevel)

            // 2) Telemetry ON + attachScreenshots OFF -> rich run_metrics context, ZERO screenshot attachment
            settings.setTelemetryEnabled(true)
            advanceUntilIdle()
            assertEquals(1, runtime.inits.size)

            eventsFlow.emit(RunnerEventEnvelope("run-fail-1", "Woodcut", RunnerEvent.Progress("PetitAutoWoodcutting", 0, 1)))
            eventsFlow.emit(
                RunnerEventEnvelope(
                    "run-fail-1",
                    "Woodcut",
                    RunnerEvent.AgentOutput(
                        """@@PETIT:METRIC@@ {"phase":"search","fps":25.0,"error_code":"LOW_STAMINA","island_id":"isle_7","match_scores":{"tree":0.82}}""",
                        false,
                    ),
                ),
            )
            eventsFlow.emit(
                RunnerEventEnvelope(
                    "run-fail-1",
                    "Woodcut",
                    RunnerEvent.Callback(MaaMsg.NODE_PIPELINE_NODE_STARTING, """{"task_id":1,"node_id":10,"name":"FindTree"}"""),
                ),
            )
            eventsFlow.emit(
                RunnerEventEnvelope(
                    "run-fail-1",
                    "Woodcut",
                    RunnerEvent.Callback(MaaMsg.NODE_PIPELINE_NODE_FAILED, """{"task_id":1,"node_id":10,"name":"FindTree"}"""),
                ),
            )
            eventsFlow.emit(RunnerEventEnvelope("run-fail-1", "Woodcut", RunnerEvent.TaskFinished(0, success = false)))
            advanceUntilIdle()
            runtime.awaitEvents(1)

            assertEquals(1, runtime.events.size)
            assertNull("Must NOT attach screenshot when secondary toggle is off", runtime.maskedAttachments[0])
            val ev1 = runtime.events[0]
            assertEquals(ATTACHMENT_STATUS_DISABLED, ev1.getExtra("attachment.status"))
            @Suppress("UNCHECKED_CAST")
            val runMetrics = ev1.contexts["run_metrics"] as Map<String, Any>
            assertEquals("mapping", runMetrics["task_group"])
            assertEquals("LOW_STAMINA", runMetrics["error_code"])
            assertEquals(1, runMetrics["step_count"])
            assertEquals("throttle", runMetrics["thermal_level"])

            // 3) Telemetry ON + attachScreenshots ON -> attaches 1 UID-masked JPEG <= 250 KiB
            attachFlow.value = true
            advanceUntilIdle()
            assertEquals(2, runtime.inits.size)
            assertTrue(runtime.inits.last().attachMaskedScreenshot)

            eventsFlow.emit(RunnerEventEnvelope("run-fail-2", "Woodcut", RunnerEvent.Progress("PetitAutoWoodcutting", 0, 1)))
            eventsFlow.emit(RunnerEventEnvelope("run-fail-2", "Woodcut", RunnerEvent.TaskFinished(0, success = false)))
            advanceUntilIdle()
            runtime.awaitEvents(2)

            assertEquals(2, runtime.events.size)
            assertNotNull(runtime.maskedAttachments[1])
            assertEquals(fakeMaskedJpeg.size, runtime.maskedAttachments[1]!!.size)
            assertEquals(ATTACHMENT_STATUS_MASKED_SNAPSHOT, runtime.events[1].getExtra("attachment.status"))
        }

    @Test
    fun `scrubber redacts secrets while keeping allowlisted metric keys`() {
        val failure = TaskFailure(
            runId = "run-scrub",
            task = "PetitAutoWoodcutting",
            taskId = 7L,
            startedAtMs = 1_000L,
            durationMs = 2_000L,
            failedNodes = 1,
            root = FailureSignal("Node_UID_123456", "recognition", 7L, 1L, 500L),
            terminal = null,
            options = mapOf("redeem_code" to "XBGD9999", "safe_opt" to "ok"),
            tags = mapOf("run.id" to "run-scrub"),
            span = NoOpSpan.getInstance(),
            stepCount = 4,
            taskGroup = "mapping",
            metrics = RunTelemetryMetrics(
                fpsAvg = 29.0,
                fpsP50 = 30.0,
                fpsP95 = 30.0,
                fpsSamples = 10,
                thermalPeakC = 39.5f,
                thermalLevel = "normal",
                backend = "shizuku",
                displayMode = "virtual",
                resolution = "1280x720",
                taskGroup = "mapping",
                stepCount = 4,
                errorCode = "NODE_RECO_TIMEOUT",
                phase = "token=secret_phase_val \u5151\u6362\u7801:MWDX777",
            ),
        )
        val scrubbed = TelemetryScrubber.scrubEvent(failure.toSentryEvent("PetitMeow"), listOf("DynSecretXYZ"))
        @Suppress("UNCHECKED_CAST")
        val metricsCtx = scrubbed.contexts["run_metrics"] as Map<String, Any>
        assertEquals("NODE_RECO_TIMEOUT", metricsCtx["error_code"])
        assertEquals("mapping", metricsCtx["task_group"])
        assertEquals(4, metricsCtx["step_count"])
        val phase = metricsCtx["phase"] as String
        assertFalse(phase.contains("secret_phase_val"))
        assertFalse(phase.contains("MWDX777"))
        assertEquals(TelemetryScrubber.REDACTED_CODE, scrubbed.getExtra("option.redeem_code"))
    }

    @Test
    fun `telemetry controller dispatches apply and begin work on injected ioDispatcher`() =
        runTest(UnconfinedTestDispatcher()) {
            val pending = ArrayDeque<Runnable>()
            val dispatchCount = AtomicInteger(0)
            val countingIo = object : CoroutineDispatcher() {
                override fun dispatch(context: CoroutineContext, block: Runnable) {
                    dispatchCount.incrementAndGet()
                    pending.addLast(block)
                }
            }
            fun drainIo() {
                while (pending.isNotEmpty()) {
                    pending.removeFirst().run()
                }
            }
            val secretCalls = AtomicInteger(0)
            val tagCalls = AtomicInteger(0)
            val settings = FakeAppSettingsGateway().apply {
                loaded.value = true
                telemetryEnabled.value = false
            }
            val controller = TelemetryController(
                projectState = MutableStateFlow<ProjectState>(sampleProject()),
                settings = settings,
                runnerEvents = MutableSharedFlow(),
                scope = backgroundScope,
                secrets = {
                    secretCalls.incrementAndGet()
                    listOf("DynSecret")
                },
                runtime = CapturingRuntime(),
                logSources = { emptyList() },
                crashDir = { File(tempRoot, "log/crash") },
                collectRunTags = {
                    tagCalls.incrementAndGet()
                    mapOf("backend" to "shizuku")
                },
                ioDispatcher = countingIo,
            )
            controller.setup()
            assertEquals(0, dispatchCount.get())

            // apply() schedules secret loading via injected ioDispatcher
            settings.setTelemetryEnabled(true)
            assertEquals(1, dispatchCount.get())
            assertEquals(0, secretCalls.get())
            drainIo()
            assertEquals(1, secretCalls.get())

            // begin() schedules secret + run-tag loading via injected ioDispatcher
            controller.begin("run-io-check", mockk<RunPlan>(relaxed = true))
            assertEquals(2, dispatchCount.get())
            assertEquals(0, tagCalls.get())
            drainIo()
            assertEquals(2, secretCalls.get())
            assertEquals(1, tagCalls.get())
        }
}
