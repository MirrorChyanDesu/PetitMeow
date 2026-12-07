package com.aliothmoon.maafw.telemetry

import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.TelemetryDefinition
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.settings.FakeAppSettingsGateway
import com.aliothmoon.maafw.update.UpdateChannel
import io.sentry.Breadcrumb
import io.sentry.ISpan
import io.sentry.NoOpSpan
import io.sentry.SentryEvent
import io.sentry.SentryLogLevel
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.test.TestScope
import kotlinx.coroutines.test.UnconfinedTestDispatcher
import kotlinx.coroutines.test.advanceUntilIdle
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

@OptIn(ExperimentalCoroutinesApi::class)
class TelemetryPolicyAndControllerTest {

    private val sentryDsn =
        "https://f918cc826e6f0f7b75e2506cf5c30427@o4512555836047360.ingest.us.sentry.io/4512555853873152"
    private val glitchTipDsn = "https://0123456789abcdef@glitchtip.example.org:8443/7"

    private class RecordingRuntime : TelemetryRuntime {
        val inits = mutableListOf<ActiveTelemetry>()
        var closes = 0
        val events = mutableListOf<SentryEvent>()
        val breadcrumbs = mutableListOf<Breadcrumb>()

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
        override fun addBreadcrumb(breadcrumb: Breadcrumb) {
            breadcrumbs += breadcrumb
        }

        override fun captureEvent(event: SentryEvent): String {
            events += event
            return event.eventId.toString()
        }

        override fun captureLog(level: SentryLogLevel, attributes: Map<String, Any>, body: String) = Unit
    }

    private fun readyProject(telemetry: TelemetryDefinition?): ProjectState.Ready =
        ProjectState.Ready(
            definition = ProjectDefinition(
                name = "PetitMeow",
                version = "0.2.0",
                telemetry = telemetry,
                tasks = emptyList(),
                groups = emptyList(),
                options = emptyMap(),
                resources = emptyList(),
                controllers = emptyList(),
                templates = emptyList(),
            ),
            diagnostics = emptyList(),
        )

    private fun TestScope.newController(
        projectState: MutableStateFlow<ProjectState>,
        settings: FakeAppSettingsGateway,
        runtime: RecordingRuntime,
    ): TelemetryController = TelemetryController(
        projectState = projectState,
        settings = settings,
        runnerEvents = MutableSharedFlow<RunnerEventEnvelope>(),
        scope = backgroundScope,
        secrets = { emptyList() },
        runtime = runtime,
        logSources = { emptyList() },
        crashDir = { File("nonexistent") },
        collectRunTags = { emptyMap() },
        buildProjectVersion = "0.2.0",
        clientAppVersion = "0.2.0",
        clientBuildType = "debug",
    )

    @Test
    fun `dsn validator accepts Sentry and GlitchTip HTTPS DSNs and rejects others`() {
        assertTrue(TelemetryPolicy.isValidDsn(sentryDsn))
        assertTrue(TelemetryPolicy.isValidDsn(glitchTipDsn))
        assertTrue(TelemetryPolicy.isValidDsn("https://ABCDEF01@errors.selfhost.local/12"))

        assertFalse(TelemetryPolicy.isValidDsn(null))
        assertFalse(TelemetryPolicy.isValidDsn(""))
        assertFalse(TelemetryPolicy.isValidDsn("   "))
        assertFalse(TelemetryPolicy.isValidDsn("http://0123456789abcdef@glitchtip.example.org/1"))
        assertFalse(TelemetryPolicy.isValidDsn("https://not-hex!@o1.ingest.sentry.io/1"))
        assertFalse(TelemetryPolicy.isValidDsn("https://0123456789abcdef@o1.ingest.sentry.io/abc"))
        assertFalse(TelemetryPolicy.isValidDsn("https://github.com/huanxin886/PetitMeow"))
    }

    @Test
    fun `never initializes by default when telemetryEnabled is false even with valid DSN`() =
        runTest(UnconfinedTestDispatcher()) {
            val settings = FakeAppSettingsGateway()
            assertFalse("Default fake telemetryEnabled must be false", settings.telemetryEnabled.value)

            val project = MutableStateFlow<ProjectState>(
                readyProject(
                    TelemetryDefinition(
                        dsn = sentryDsn,
                        tracing = false,
                        tracesSampleRate = 0.0,
                        failureAttachmentsSampleRate = 0.0,
                        environment = "production",
                    ),
                ),
            )
            val runtime = RecordingRuntime()
            val controller = newController(project, settings, runtime)
            controller.setup()
            advanceUntilIdle()

            assertTrue(runtime.inits.isEmpty())
            assertEquals(0, runtime.closes)
            assertNull(controller.currentActive())
        }

    @Test
    fun `waits for settings loaded and closes immediately when toggled off`() =
        runTest(UnconfinedTestDispatcher()) {
            val settings = FakeAppSettingsGateway().apply {
                loaded.value = false
                telemetryEnabled.value = true
            }
            val project = MutableStateFlow<ProjectState>(
                readyProject(
                    TelemetryDefinition(
                        dsn = sentryDsn,
                        tracing = false,
                        tracesSampleRate = 0.0,
                        // 即使 PI 声明 1.0，本地策略也强制零截图附件
                        failureAttachmentsSampleRate = 1.0,
                        environment = "production",
                    ),
                ),
            )
            val runtime = RecordingRuntime()
            val controller = newController(project, settings, runtime)
            controller.setup()
            advanceUntilIdle()

            // 设置尚未读盘前绝不初始化
            assertTrue(runtime.inits.isEmpty())

            // 读盘完成后才按 opt-in 状态初始化
            settings.loaded.value = true
            advanceUntilIdle()

            assertEquals(1, runtime.inits.size)
            val active = controller.currentActive()
            assertNotNull(active)
            assertEquals(sentryDsn, active!!.dsn)
            assertEquals(0.0, active.tracesSampleRate, 0.0)
            assertFalse(active.tracing)
            assertFalse(active.failureAttachmentsEnabled)
            assertFalse(active.sendDefaultPii)
            assertFalse(active.attachScreenshot)
            assertFalse(active.attachViewHierarchy)

            // 用户关闭开关 -> 立即 endSession + close
            settings.setTelemetryEnabled(false)
            advanceUntilIdle()

            assertEquals(1, runtime.closes)
            assertNull(controller.currentActive())

            // 切换到 GlitchTip DSN 并重新开启 -> 再次初始化
            project.value = readyProject(
                TelemetryDefinition(
                    dsn = glitchTipDsn,
                    tracing = false,
                    tracesSampleRate = 0.0,
                    failureAttachmentsSampleRate = 0.0,
                    environment = null,
                ),
            )
            settings.setUpdateChannel(UpdateChannel.BETA)
            settings.setTelemetryEnabled(true)
            advanceUntilIdle()

            assertEquals(2, runtime.inits.size)
            assertEquals(glitchTipDsn, runtime.inits.last().dsn)
            assertEquals("beta", runtime.inits.last().environment)
        }

    @Test
    fun `never initializes when dsn is missing or invalid even if enabled`() =
        runTest(UnconfinedTestDispatcher()) {
            val settings = FakeAppSettingsGateway().apply { telemetryEnabled.value = true }
            val project = MutableStateFlow<ProjectState>(readyProject(null))
            val runtime = RecordingRuntime()
            val controller = newController(project, settings, runtime)
            controller.setup()
            advanceUntilIdle()

            assertTrue(runtime.inits.isEmpty())

            project.value = readyProject(
                TelemetryDefinition(dsn = "http://01234567@insecure.example/1"),
            )
            advanceUntilIdle()

            assertTrue(runtime.inits.isEmpty())
            assertNull(controller.currentActive())
        }
}
