package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.config.UserConfigurationStore
import com.aliothmoon.maafw.domain.ConfiguredTask
import com.aliothmoon.maafw.domain.InputFieldDefinition
import com.aliothmoon.maafw.domain.OptionCaseDefinition
import com.aliothmoon.maafw.domain.OptionDefinition
import com.aliothmoon.maafw.domain.OptionValue
import com.aliothmoon.maafw.domain.PipelineType
import com.aliothmoon.maafw.domain.ProjectDefinition
import com.aliothmoon.maafw.domain.RemoteBackend
import com.aliothmoon.maafw.domain.ResourceDefinition
import com.aliothmoon.maafw.domain.RunConfiguration
import com.aliothmoon.maafw.domain.RunConfigurationId
import com.aliothmoon.maafw.domain.RunMode
import com.aliothmoon.maafw.domain.TaskDefinition
import com.aliothmoon.maafw.domain.TaskGroupDefinition
import com.aliothmoon.maafw.domain.UserConfiguration
import com.aliothmoon.maafw.i18n.UiText
import com.aliothmoon.maafw.project.ProjectRepository
import com.aliothmoon.maafw.project.ProjectState
import com.aliothmoon.maafw.runner.PetitAgentEnv
import com.aliothmoon.maafw.runner.RunLauncher
import com.aliothmoon.maafw.runner.RunLogKind
import com.aliothmoon.maafw.runner.RunSessionLogStore
import com.aliothmoon.maafw.runner.RunnerCommandResult
import com.aliothmoon.maafw.runner.RunnerEventEnvelope
import com.aliothmoon.maafw.runner.RunnerPhase
import com.aliothmoon.maafw.runner.RunnerPort
import com.aliothmoon.maafw.runner.RunnerState
import io.mockk.coEvery
import io.mockk.coVerify
import io.mockk.every
import io.mockk.mockk
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.boolean
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import kotlin.math.abs

class CapabilityRegistryAndToolsTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    private lateinit var filesRoot: File
    private lateinit var piRoot: File
    private lateinit var cacheDir: File
    private lateinit var backupDir: File
    private lateinit var configFlow: MutableStateFlow<UserConfiguration>
    private lateinit var configStore: UserConfigurationStore
    private lateinit var projectRepo: ProjectRepository
    private lateinit var runnerState: MutableStateFlow<RunnerState>
    private lateinit var runnerPort: RunnerPort
    private lateinit var platform: CapabilityPlatform
    private lateinit var registry: CapabilityRegistry
    private var backend: RemoteBackend = RemoteBackend.SHIZUKU
    private val swipeCalls = mutableListOf<List<Int>>()
    private val tapCalls = mutableListOf<List<Int>>()
    private var sampleLogs: List<LogLineRecord> = emptyList()

    @Before
    fun setUp() {
        filesRoot = tempFolder.newFolder("files")
        piRoot = File(filesRoot, "pi").apply { mkdirs() }
        File(piRoot, "resource/image").mkdirs()
        File(piRoot, "resource/presets").mkdirs()
        File(piRoot, "resource/data").mkdirs()
        File(piRoot, "interface.json").writeText("""{"interface_version":2,"task":[]}""", Charsets.UTF_8)
        cacheDir = tempFolder.newFolder("cache")
        backupDir = tempFolder.newFolder("ai-backups")

        val sampleDef = ProjectDefinition(
            name = "PetitMeow",
            version = "0.2.0",
            resources = listOf(ResourceDefinition(name = "Default", paths = listOf("resource"))),
            groups = listOf(
                TaskGroupDefinition("routine", "Routine"),
                TaskGroupDefinition("developer", "Developer"),
            ),
            tasks = listOf(
                TaskDefinition(
                    name = "PetitFixedFishing",
                    entry = "PetitFixedFishing",
                    label = "Fixed Fishing",
                    description = "Fish in place",
                    groups = listOf("routine"),
                    optionNames = listOf("Fish_Mode", "Fish_Secret"),
                    pipelineOverride = JsonObject(emptyMap()),
                    controllers = emptyList(),
                    resources = emptyList(),
                    defaultCheck = true,
                ),
                TaskDefinition(
                    name = "PetitClaimMail",
                    entry = "PetitClaimMail",
                    label = "Claim Mail",
                    description = "Claim mail rewards",
                    groups = listOf("routine"),
                    optionNames = emptyList(),
                    pipelineOverride = JsonObject(emptyMap()),
                    controllers = emptyList(),
                    resources = emptyList(),
                    defaultCheck = true,
                ),
                TaskDefinition(
                    name = "PetitInspectUI",
                    entry = "PetitInspectUI",
                    label = "Inspect UI",
                    description = "Allowed dev task",
                    groups = listOf("developer"),
                    optionNames = emptyList(),
                    pipelineOverride = JsonObject(emptyMap()),
                    controllers = emptyList(),
                    resources = emptyList(),
                    defaultCheck = false,
                ),
                TaskDefinition(
                    name = "PetitHiddenDevTool",
                    entry = "PetitHiddenDevTool",
                    label = "Hidden Dev",
                    description = "Must be filtered",
                    groups = listOf("developer_internal"),
                    optionNames = emptyList(),
                    pipelineOverride = JsonObject(emptyMap()),
                    controllers = emptyList(),
                    resources = emptyList(),
                    defaultCheck = false,
                ),
            ),
            options = mapOf(
                "Fish_Mode" to OptionDefinition.Select(
                    name = "Fish_Mode",
                    label = "Mode",
                    description = null,
                    cases = listOf(
                        OptionCaseDefinition("normal", "Normal", null, JsonObject(emptyMap()), emptyList()),
                        OptionCaseDefinition("fast", "Fast", null, JsonObject(emptyMap()), emptyList()),
                    ),
                    defaultCase = "normal",
                ),
                "Fish_Secret" to OptionDefinition.Input(
                    name = "Fish_Secret",
                    label = "Secret",
                    description = null,
                    fields = listOf(
                        InputFieldDefinition(
                            name = "token",
                            pipelineType = PipelineType.StringType,
                            default = "",
                            verify = null,
                            patternMessage = null,
                            description = null,
                            password = true,
                        ),
                    ),
                    pipelineOverride = JsonObject(emptyMap()),
                ),
            ),
            templates = emptyList(),
        )

        val initialConfig = UserConfiguration(
            initialized = true,
            activeConfigurationId = RunConfigurationId("page-1"),
            configurations = listOf(
                RunConfiguration(
                    id = RunConfigurationId("page-1"),
                    name = "Daily",
                    tasks = listOf(
                        ConfiguredTask(
                            taskName = "PetitFixedFishing",
                            enabled = true,
                            optionValues = mapOf(
                                "Fish_Mode" to OptionValue.SingleCase("normal"),
                                "Fish_Secret" to OptionValue.Inputs(
                                    values = mapOf("token" to "SuperSecretPass99"),
                                    secretFields = setOf("token"),
                                ),
                            ),
                            instanceId = "inst-1",
                        ),
                        ConfiguredTask(
                            taskName = "PetitClaimMail",
                            enabled = false,
                            instanceId = "inst-2",
                        ),
                    ),
                ),
            ),
        )
        configFlow = MutableStateFlow(initialConfig)
        configStore = object : UserConfigurationStore {
            override val data: Flow<UserConfiguration> = configFlow
            override suspend fun update(transform: (UserConfiguration) -> UserConfiguration): UserConfiguration {
                val next = transform(configFlow.value)
                configFlow.value = next
                return next
            }
        }

        val projFlow = MutableStateFlow<ProjectState>(ProjectState.Ready(sampleDef, emptyList()))
        projectRepo = object : ProjectRepository {
            override val state: StateFlow<ProjectState> = projFlow
            override suspend fun reload() = Unit
            override suspend fun ensureLoaded() = Unit
        }

        runnerState = MutableStateFlow(RunnerState(phase = RunnerPhase.Idle))
        runnerPort = object : RunnerPort {
            override val state: StateFlow<RunnerState> = runnerState
            override val events: Flow<RunnerEventEnvelope> = MutableSharedFlow()
            override suspend fun start(plan: com.aliothmoon.maafw.runner.RunPlan, executionId: String): RunnerCommandResult =
                RunnerCommandResult.Accepted
            override suspend fun stop(): RunnerCommandResult = RunnerCommandResult.Accepted
        }

        val backupManager = ConfigBackupManager(backupDir, maxBackups = 20)
        val anchorStore = AnchorOverrideStore { piRoot }
        val redeemStore = RedeemCodeStore(File(tempFolder.root, "redeem.json")) { piRoot }
        val pageLoopStore = PageLoopStore(File(tempFolder.root, "loops.json"))
        val sessionOverrideStore = SessionOverrideStore()
        val probeBridge = AgentProbeBridge(
            nativeLibraryDirProvider = { tempFolder.root },
            piRootProvider = { piRoot },
            cacheDirProvider = { cacheDir },
        )
        val ocrEngine = OfflineOcrEngine(
            piRootProvider = { piRoot },
            cacheDirProvider = { cacheDir },
            libraryLoader = { null },
        )
        val tracker = CapabilityExecutionTracker()
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Unconfined)

        platform = mockk(relaxed = true)
        every { platform.projectRepository } returns projectRepo
        every { platform.configurationStore } returns configStore
        every { platform.runnerPort } returns runnerPort
        every { platform.runLauncher } returns null
        every { platform.sessionLogStore } returns null
        every { platform.backupManager } returns backupManager
        every { platform.anchorStore } returns anchorStore
        every { platform.redeemCodeStore } returns redeemStore
        every { platform.pageLoopStore } returns pageLoopStore
        every { platform.sessionOverrideStore } returns sessionOverrideStore
        every { platform.probeBridge } returns probeBridge
        every { platform.ocrEngine } returns ocrEngine
        every { platform.executionTracker } returns tracker
        every { platform.backgroundScope } returns scope
        every { platform.appFilesRoot() } returns filesRoot
        every { platform.piRootOrNull() } returns piRoot
        every { platform.cacheDir() } returns cacheDir
        every { platform.nativeLibraryDir() } returns tempFolder.root
        every { platform.appVersion() } returns "0.2.0-test"
        every { platform.renderUiText(any<UiText>()) } returns "rendered"
        every { platform.recentRunLogLines(any()) } answers { sampleLogs.takeLast(firstArg()) }
        every { platform.currentBackend() } answers { backend }
        every { platform.isForegroundAccessibilityControlAllowed() } returns false
        every { platform.isMaaFrameworkLoaded() } returns true
        every { platform.readBundledAssetText(any()) } returns null
        every { platform.deviceInfo() } answers {
            DeviceRuntimeInfo(
                device = "TestPhone",
                apiLevel = 35,
                screenWidth = 2400,
                screenHeight = 1080,
                safeInsets = PetitAgentEnv.SafeInsets.ZERO,
                backend = backend,
                backendGranted = true,
                serviceConnected = true,
                batteryPct = 85,
                batteryCharging = false,
                thermalLevel = "normal",
                thermalTempC = 34.5,
                thermalFpsScale = 1.0,
                fgsActive = false,
                telemetryEnabled = false,
                runMode = RunMode.BACKGROUND,
                appVersion = "0.2.0-test",
                foregroundDebugAllowed = false,
            )
        }
        coEvery { platform.virtualDisplayInfo() } returns VirtualDisplayInfoSnapshot(
            displayId = 7,
            width = 1280,
            height = 720,
            dpi = 240,
            flagTier = 0,
            mode = 2,
        )
        coEvery { platform.swipe(any(), any(), any(), any(), any(), any(), any()) } answers {
            swipeCalls += listOf(arg<Int>(0), arg<Int>(1), arg<Int>(2), arg<Int>(3))
            Result.success(true)
        }
        coEvery { platform.tap(any(), any(), any(), any()) } answers {
            tapCalls += listOf(arg<Int>(0), arg<Int>(1), arg<Int>(2), arg<Int>(3))
            Result.success(true)
        }
        coEvery { platform.pinch(any(), any(), any(), any(), any(), any()) } returns Result.success(true)
        coEvery { platform.inputText(any()) } returns Result.success(true)

        registry = CapabilityFactory.createRegistry(platform)
    }

    private fun contextWith(tiers: Set<PermissionTier>): CapabilityContext =
        DefaultCapabilityContext(platform, permissionChecker = { it in tiers })

    @Test
    fun `registry exposes exact 51 tools across 3 permission tiers and 5 read-only resources`() {
        val allTiers = PermissionTier.entries.toSet()
        val allTools = registry.listTools(allTiers)
        assertEquals(51, allTools.size)

        val expectedReadOnly = setOf(
            "get_setup_status",
            "list_tasks",
            "get_task_options",
            "read_manual",
            "list_config_backups",
            "read_recent_logs",
            "list_error_snapshots",
            "verify_runtime_health",
            "get_task_status",
            "get_session_overrides",
            "get_device_and_backend_info",
            "get_anchor_overrides",
            "list_cached_islands",
            "get_island_map_summary",
        )
        val expectedConfigWrite = setOf(
            "set_task_enabled",
            "add_task",
            "remove_task",
            "reorder_tasks",
            "set_task_option",
            "set_page_loop",
            "apply_task_config_batch",
            "restore_config_backup",
            "manage_session_overrides",
            "reload_runtime",
            "set_anchor_override",
            "reset_anchor_overrides",
            "manage_redeem_codes",
            "set_map_overrides",
        )
        val expectedVdControl = setOf(
            "get_virtual_display_status",
            "capture_game_screen",
            "move_camera",
            "game_click",
            "run_task_entry",
            "start_task",
            "start_task_queue",
            "stop_task",
            "restart_task",
            "inspect_water_vision",
            "ocr_game_region",
            "sample_region_colors",
            "match_template_region",
            "detect_game_state",
            "manage_virtual_display",
            "game_joystick_move",
            "game_swipe",
            "game_hold_and_capture",
            "game_multi_touch",
            "game_input_text",
            "capture_burst_frames",
            "crop_and_test_template",
            "wait_for_ui_state",
        )

        assertEquals(14, expectedReadOnly.size)
        assertEquals(14, expectedConfigWrite.size)
        assertEquals(23, expectedVdControl.size)

        assertEquals(expectedReadOnly, registry.listTools(setOf(PermissionTier.READ_ONLY)).map { it.name }.toSet())
        assertEquals(expectedConfigWrite, registry.listTools(setOf(PermissionTier.CONFIG_WRITE)).map { it.name }.toSet())
        assertEquals(expectedVdControl, registry.listTools(setOf(PermissionTier.VIRTUAL_DISPLAY_CONTROL)).map { it.name }.toSet())

        // AI 确认标志：只读默认 false，写/虚拟屏控制默认 true
        for (tool in allTools) {
            assertEquals(tool.tier != PermissionTier.READ_ONLY, tool.requiresConfirmationInAi)
        }

        val expectedResources = listOf(
            "petitmeow://status",
            "petitmeow://tasks",
            "petitmeow://anchors",
            "petitmeow://templates",
            "petitmeow://manual",
        )
        val resources = registry.listResources()
        assertEquals(5, resources.size)
        assertEquals(expectedResources, resources.map { it.uri })
    }

    @Test
    fun `CapabilityRegistry denies unauthorized tiers via both allowedTiers and context check`() = runTest {
        val readOnlyCtx = contextWith(setOf(PermissionTier.READ_ONLY))
        val denied1 = registry.invokeTool(
            name = "set_task_enabled",
            args = buildJsonObject {
                put("page", "Daily")
                put("task", "PetitClaimMail")
                put("enabled", true)
            },
            allowedTiers = setOf(PermissionTier.READ_ONLY),
            ctx = readOnlyCtx,
        )
        assertTrue(denied1 is CapabilityResult.Failure)
        assertEquals("permission_denied", (denied1 as CapabilityResult.Failure).code)

        // 即使 allowedTiers 放行，ctx.isPermissionAllowed 返回 false 也必须拒绝
        val denied2 = registry.invokeTool(
            name = "game_click",
            args = buildJsonObject { put("x", 100); put("y", 100) },
            allowedTiers = PermissionTier.entries.toSet(),
            ctx = readOnlyCtx,
        )
        assertTrue(denied2 is CapabilityResult.Failure)
        assertEquals("permission_denied", (denied2 as CapabilityResult.Failure).code)

        val unknown = registry.invokeTool("no_such_tool", JsonObject(emptyMap()), PermissionTier.entries.toSet(), readOnlyCtx)
        assertEquals("unknown_tool", (unknown as CapabilityResult.Failure).code)

        val deniedRes = registry.readResource("petitmeow://status", contextWith(emptySet()))
        assertTrue(deniedRes.isFailure)
    }

    @Test
    fun `list_tasks hides developer group but explicitly exposes PetitInspectUI`() = runTest {
        val ctx = contextWith(setOf(PermissionTier.READ_ONLY))
        val res = registry.invokeTool("list_tasks", JsonObject(emptyMap()), setOf(PermissionTier.READ_ONLY), ctx)
        val names = (res as CapabilityResult.Success).data["tasks"]!!.jsonArray
            .map { it.jsonObject["name"]!!.jsonPrimitive.content }
            .toSet()
        assertTrue("PetitFixedFishing" in names)
        assertTrue("PetitClaimMail" in names)
        assertTrue("PetitInspectUI" in names)
        assertFalse("PetitHiddenDevTool" in names)
    }

    @Test
    fun `apply_task_config_batch rolls back with zero writes on error and writes 1 backup on success`() = runTest {
        val writeTiers = setOf(PermissionTier.READ_ONLY, PermissionTier.CONFIG_WRITE)
        val ctx = contextWith(writeTiers)
        val before = configFlow.value

        // 第 1 项合法，第 2 项非法 -> 整批回滚，零备份零写入
        val badBatch = registry.invokeTool(
            name = "apply_task_config_batch",
            args = buildJsonObject {
                put("page", "Daily")
                put(
                    "operations",
                    buildJsonArray {
                        add(buildJsonObject {
                            put("op", "enable")
                            put("task", "PetitClaimMail")
                            put("enabled", true)
                        })
                        add(buildJsonObject {
                            put("op", "option")
                            put("task", "PetitFixedFishing")
                            put("option", "Fish_Mode")
                            put("value", "illegal_case")
                        })
                    },
                )
            },
            allowedTiers = writeTiers,
            ctx = ctx,
        )
        assertTrue(badBatch is CapabilityResult.Failure)
        assertEquals("batch_validation_failed", (badBatch as CapabilityResult.Failure).code)
        assertEquals(before, configFlow.value)
        assertEquals(0, platform.backupManager.listBackups().size)

        // 超过 50 项拒绝
        val tooMany = registry.invokeTool(
            name = "apply_task_config_batch",
            args = buildJsonObject {
                put("page", "Daily")
                put(
                    "operations",
                    buildJsonArray {
                        repeat(51) {
                            add(buildJsonObject {
                                put("op", "enable")
                                put("task", "PetitClaimMail")
                                put("enabled", true)
                            })
                        }
                    },
                )
            },
            allowedTiers = writeTiers,
            ctx = ctx,
        )
        assertEquals("invalid_argument", (tooMany as CapabilityResult.Failure).code)
        assertEquals(0, platform.backupManager.listBackups().size)

        // 全合法批量 -> 仅生成 1 份备份，且不把 password 明文写入备份
        val goodBatch = registry.invokeTool(
            name = "apply_task_config_batch",
            args = buildJsonObject {
                put("page", "Daily")
                put(
                    "operations",
                    buildJsonArray {
                        add(buildJsonObject {
                            put("op", "enable")
                            put("task", "PetitClaimMail")
                            put("enabled", true)
                        })
                        add(buildJsonObject {
                            put("op", "option")
                            put("task", "PetitFixedFishing")
                            put("option", "Fish_Mode")
                            put("value", "fast")
                        })
                        add(buildJsonObject {
                            put("op", "loop")
                            put("enabled", true)
                            put("count", 3)
                            put("interval_secs", 60)
                        })
                    },
                )
            },
            allowedTiers = writeTiers,
            ctx = ctx,
        )
        val okData = (goodBatch as CapabilityResult.Success).data
        assertEquals(3, okData["applied_count"]!!.jsonPrimitive.int)
        assertEquals(1, platform.backupManager.listBackups().size)
        val backupName = okData["backup_name"]!!.jsonPrimitive.content
        val backupText = platform.backupManager.readBackup(backupName).getOrThrow()
        assertFalse("password plaintext must never be stored in backup", backupText.contains("SuperSecretPass99"))
        assertTrue(configFlow.value.configurations.first().tasks.first { it.taskName == "PetitClaimMail" }.enabled)
        assertEquals(3, platform.pageLoopStore.get("page-1").count)

        // restore_config_backup 先备份当前再原子恢复，并保留现役 password 明文
        val restored = registry.invokeTool(
            name = "restore_config_backup",
            args = buildJsonObject { put("backup_name", backupName) },
            allowedTiers = writeTiers,
            ctx = ctx,
        )
        assertTrue(restored is CapabilityResult.Success)
        assertEquals(2, platform.backupManager.listBackups().size)
        assertFalse(configFlow.value.configurations.first().tasks.first { it.taskName == "PetitClaimMail" }.enabled)
        val keptSecret = (configFlow.value.configurations.first().tasks
            .first { it.instanceId == "inst-1" }.optionValues["Fish_Secret"] as OptionValue.Inputs).values["token"]
        assertEquals("SuperSecretPass99", keptSecret)
    }

    @Test
    fun `move_camera splits large drags into safe segments and converts degrees at 5 px per deg`() = runTest {
        val tiers = PermissionTier.entries.toSet()
        val ctx = contextWith(tiers)
        swipeCalls.clear()

        val res = registry.invokeTool(
            name = "move_camera",
            args = buildJsonObject {
                put("dx", 600)
                put("dy", -300)
            },
            allowedTiers = tiers,
            ctx = ctx,
        )
        val data = (res as CapabilityResult.Success).data
        assertTrue(data["succeeded"]!!.jsonPrimitive.boolean)
        assertEquals(600, data["dx"]!!.jsonPrimitive.int)
        assertEquals(-300, data["dy"]!!.jsonPrimitive.int)
        assertEquals(3, swipeCalls.size)
        for (call in swipeCalls) {
            assertEquals(CAMERA_DRAG_CENTER_X, call[0])
            assertEquals(CAMERA_DRAG_CENTER_Y, call[1])
            assertTrue(abs(call[2] - call[0]) <= CAMERA_MAX_STEP_DX)
            assertTrue(abs(call[3] - call[1]) <= CAMERA_MAX_STEP_DY)
        }

        // degrees 换算：90 deg * 5.0 = 450 px -> 3 段
        swipeCalls.clear()
        val degRes = registry.invokeTool(
            name = "move_camera",
            args = buildJsonObject { put("degrees", 90.0) },
            allowedTiers = tiers,
            ctx = ctx,
        )
        val degData = (degRes as CapabilityResult.Success).data
        assertEquals(450, degData["dx"]!!.jsonPrimitive.int)
        assertEquals(3, degData["steps"]!!.jsonPrimitive.int)

        // dx 与 degrees 互斥
        val both = registry.invokeTool(
            name = "move_camera",
            args = buildJsonObject { put("dx", 100); put("degrees", 20.0) },
            allowedTiers = tiers,
            ctx = ctx,
        )
        assertEquals("invalid_argument", (both as CapabilityResult.Failure).code)
    }

    @Test
    fun `game_multi_touch explicitly fails with unsupported_backend on Accessibility backend`() = runTest {
        val tiers = PermissionTier.entries.toSet()
        val ctx = contextWith(tiers)
        backend = RemoteBackend.ACCESSIBILITY

        val res = registry.invokeTool(
            name = "game_multi_touch",
            args = buildJsonObject {
                put("gesture", "pinch")
                put("cx", 640)
                put("cy", 360)
                put("start_radius", 200)
                put("end_radius", 80)
                put("duration_ms", 400)
            },
            allowedTiers = tiers,
            ctx = ctx,
        )
        assertTrue(res is CapabilityResult.Failure)
        assertEquals("unsupported_backend", (res as CapabilityResult.Failure).code)
        coVerify(exactly = 0) { platform.pinch(any(), any(), any(), any(), any(), any()) }

        // 切回 Shizuku 正常调用
        backend = RemoteBackend.SHIZUKU
        val okRes = registry.invokeTool(
            name = "game_multi_touch",
            args = buildJsonObject {
                put("gesture", "pinch")
                put("cx", 640)
                put("cy", 360)
                put("start_radius", 200)
                put("end_radius", 80)
                put("duration_ms", 400)
            },
            allowedTiers = tiers,
            ctx = ctx,
        )
        assertTrue(okRes is CapabilityResult.Success)
        coVerify(exactly = 1) { platform.pinch(640, 360, 200, 80, 400, 16) }
    }

    @Test
    fun `crop_and_test_template rejects path traversal in save_override_rel and image_path`() = runTest {
        val tiers = PermissionTier.entries.toSet()
        val ctx = contextWith(tiers)
        val captures = File(filesRoot, MCP_CAPTURES_DIR_NAME).apply { mkdirs() }
        val validImg = File(captures, "sample.png").apply {
            writeBytes(OfflineOcrEngine.buildSolidPng(16, 16))
        }
        val outsideImg = File(tempFolder.root, "outside.png").apply {
            writeBytes(OfflineOcrEngine.buildSolidPng(16, 16))
        }

        val badRelPaths = listOf("../escape.png", "a/../../escape.png", "/etc/evil.png", "C:\\evil.png", "bad\u0000.png")
        for (bad in badRelPaths) {
            val res = registry.invokeTool(
                name = "crop_and_test_template",
                args = buildJsonObject {
                    put("image_path", validImg.absolutePath)
                    put("roi", buildJsonArray { add(JsonPrimitive(0)); add(JsonPrimitive(0)); add(JsonPrimitive(8)); add(JsonPrimitive(8)) })
                    put("save_override_rel", bad)
                },
                allowedTiers = tiers,
                ctx = ctx,
            )
            assertTrue("expected failure for save_override_rel='$bad'", res is CapabilityResult.Failure)
            assertEquals("invalid_argument", (res as CapabilityResult.Failure).code)
        }

        // 越界 image_path 也必须拒绝
        val badImgRes = registry.invokeTool(
            name = "crop_and_test_template",
            args = buildJsonObject {
                put("image_path", outsideImg.absolutePath)
                put("roi", buildJsonArray { add(JsonPrimitive(0)); add(JsonPrimitive(0)); add(JsonPrimitive(8)); add(JsonPrimitive(8)) })
            },
            allowedTiers = tiers,
            ctx = ctx,
        )
        assertEquals("invalid_argument", (badImgRes as CapabilityResult.Failure).code)
    }

    @Test
    fun `game_input_text redacts text from output and optionally dismisses Unity bar`() = runTest {
        val tiers = PermissionTier.entries.toSet()
        val ctx = contextWith(tiers)
        tapCalls.clear()

        val res = registry.invokeTool(
            name = "game_input_text",
            args = buildJsonObject {
                put("text", "XBGD9988SECRET")
                put("dismiss_unity_bar", true)
            },
            allowedTiers = tiers,
            ctx = ctx,
        )
        val data = (res as CapabilityResult.Success).data
        assertFalse(data.toString().contains("XBGD9988SECRET"))
        assertEquals(14, data["char_count"]!!.jsonPrimitive.int)
        assertTrue(data["dismissed_unity_bar"]!!.jsonPrimitive.boolean)
        assertEquals(1, tapCalls.size)
        assertEquals(UNITY_BAR_DISMISS_X, tapCalls[0][0])
        assertEquals(UNITY_BAR_DISMISS_Y, tapCalls[0][1])
    }

    @Test
    fun `read_recent_logs scrubs UIDs, secrets, and deduplicates consecutive lines`() = runTest {
        sampleLogs = listOf(
            LogLineRecord(1L, RunLogKind.Info, "Player UID: 123456789 token=SuperSecretPass99"),
            LogLineRecord(2L, RunLogKind.Info, "Player UID: 123456789 token=SuperSecretPass99"),
            LogLineRecord(3L, RunLogKind.Error, "Failed code XBGD1204"),
        )
        val ctx = contextWith(setOf(PermissionTier.READ_ONLY))
        val res = registry.invokeTool(
            name = "read_recent_logs",
            args = buildJsonObject { put("source", "all"); put("limit", 10) },
            allowedTiers = setOf(PermissionTier.READ_ONLY),
            ctx = ctx,
        )
        val lines = (res as CapabilityResult.Success).data["lines"]!!.jsonArray.map { it.jsonPrimitive.content }
        assertEquals(2, lines.size)
        assertFalse(lines.joinToString("\n").contains("123456789"))
        assertFalse(lines.joinToString("\n").contains("SuperSecretPass99"))
        assertFalse(lines.joinToString("\n").contains("XBGD1204"))
    }

    @Test
    fun `read_manual resolves zh and en user docs with graceful built-in fallback`() = runTest {
        val tiers = setOf(PermissionTier.READ_ONLY)
        val ctx = contextWith(tiers)

        fun listSectionIds(): List<String> {
            val res = executeReadManual(platform, buildJsonObject { })
            assertTrue(res is CapabilityResult.Success)
            return (res as CapabilityResult.Success).data["sections"]!!.jsonArray
                .map { it.jsonObject["id"]!!.jsonPrimitive.content }
        }

        fun readSectionContent(section: String): String {
            val res = executeReadManual(platform, buildJsonObject { put("section", section) })
            assertTrue("Expected section '$section' to resolve, got $res", res is CapabilityResult.Success)
            return (res as CapabilityResult.Success).data["content"]!!.jsonPrimitive.content
        }

        // 1) Missing docs fall back cleanly to built-in sections
        assertEquals(
            listOf("overview", "setup-backends", "permission-tiers", "calibration-guide", "troubleshooting"),
            listSectionIds(),
        )

        // 2) Stale legacy docs/*.md paths are ignored
        val staleBackends = File(piRoot, "docs/setup-backends.md").apply {
            parentFile!!.mkdirs()
            writeText("## Stale Backends\n\nLegacy path.", Charsets.UTF_8)
        }
        val staleCalib = File(piRoot, "docs/calibration-guide.md").apply {
            writeText("## Stale Calibration\n\nLegacy path.", Charsets.UTF_8)
        }
        assertEquals(
            listOf("overview", "setup-backends", "permission-tiers", "calibration-guide", "troubleshooting"),
            listSectionIds(),
        )
        staleBackends.delete()
        staleCalib.delete()

        // 3) Localized docs/zh/user/*.md resolve and take precedence over docs/en/user/*.md
        val zhManual = File(piRoot, "docs/zh/user/manual.md").apply {
            parentFile!!.mkdirs()
            writeText("## Zh Start\n\nZh manual body.", Charsets.UTF_8)
        }
        File(piRoot, "docs/en/user/manual.md").apply {
            parentFile!!.mkdirs()
            writeText("## En Start\n\nEn manual body.", Charsets.UTF_8)
        }
        val zhBackends = File(piRoot, "docs/zh/user/setup-backends.md").apply {
            writeText("## Zh Backends\n\nShizuku zh guide.", Charsets.UTF_8)
        }
        val zhCalib = File(piRoot, "docs/zh/user/calibration-guide.md").apply {
            writeText("## Zh Anchors\n\nAnchor zh guide.", Charsets.UTF_8)
        }

        assertEquals(
            listOf("manual/zh-start", "setup-backends/zh-backends", "calibration-guide/zh-anchors"),
            listSectionIds(),
        )
        assertTrue(readSectionContent("manual/zh-start").contains("Zh manual body."))
        assertTrue(readSectionContent("setup-backends/zh-backends").contains("Shizuku zh guide."))
        assertTrue(readSectionContent("calibration-guide/zh-anchors").contains("Anchor zh guide."))

        // 3b) Bundled asset with same doc prefix is skipped when external piRoot doc is already loaded
        every { platform.readBundledAssetText("docs/zh/user/manual.md") } returns "## Asset Zh\n\nDuplicate asset body."
        assertEquals(
            listOf("manual/zh-start", "setup-backends/zh-backends", "calibration-guide/zh-anchors"),
            listSectionIds(),
        )
        every { platform.readBundledAssetText("docs/zh/user/manual.md") } returns null

        // 4) Removing zh docs falls back cleanly to docs/en/user/*.md
        assertTrue(zhManual.delete())
        assertTrue(zhBackends.delete())
        assertTrue(zhCalib.delete())
        File(piRoot, "docs/en/user/setup-backends.md").writeText("## En Backends\n\nShizuku en guide.", Charsets.UTF_8)
        File(piRoot, "docs/en/user/calibration-guide.md").writeText("## En Anchors\n\nAnchor en guide.", Charsets.UTF_8)

        val enViaRegistry = registry.invokeTool(
            name = "read_manual",
            args = buildJsonObject { put("section", "manual/en-start") },
            allowedTiers = tiers,
            ctx = ctx,
        )
        assertTrue(enViaRegistry is CapabilityResult.Success)
        assertTrue((enViaRegistry as CapabilityResult.Success).data["content"]!!.jsonPrimitive.content.contains("En manual body."))
        assertTrue(readSectionContent("setup-backends/en-backends").contains("Shizuku en guide."))
        assertTrue(readSectionContent("calibration-guide/en-anchors").contains("Anchor en guide."))

        // 5) Bundled asset fallback also resolves docs/en/user/manual.md
        File(piRoot, "docs").deleteRecursively()
        every { platform.readBundledAssetText("docs/en/user/manual.md") } returns "## Asset En\n\nBundled manual body."
        assertTrue(readSectionContent("manual/asset-en").contains("Bundled manual body."))
    }
}
