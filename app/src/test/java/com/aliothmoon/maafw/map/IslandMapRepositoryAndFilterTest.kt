package com.aliothmoon.maafw.map

import com.aliothmoon.maafw.calibration.AutoCornerCalibrator
import com.aliothmoon.maafw.calibration.CoordMath
import com.aliothmoon.maafw.calibration.CornerLandmarkKind
import com.aliothmoon.maafw.calibration.DetectedCornerLandmark
import com.aliothmoon.maafw.capability.CapabilityContext
import com.aliothmoon.maafw.capability.CapabilityPlatform
import com.aliothmoon.maafw.capability.CapabilityResult
import com.aliothmoon.maafw.capability.PermissionTier
import com.aliothmoon.maafw.capability.buildIslandMapTools
import com.aliothmoon.maafw.overlay.FloatingMinimapController
import com.aliothmoon.maafw.project.UnsafeZipEntryException
import io.mockk.every
import io.mockk.mockk
import kotlinx.coroutines.test.runTest
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long
import kotlinx.serialization.json.put
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class IslandMapRepositoryAndFilterTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    // ── IslandTargetFilter 优先级与区域白/黑名单 ──

    @Test
    fun `include_zones acts as strict whitelist when non-empty`() {
        val objects = listOf(
            tree("t_in_1", 15f, 10f, MapSpecies.FRUIT),
            tree("t_in_2", 20f, 14f, MapSpecies.PLAIN),
            tree("t_out", 45f, 40f, MapSpecies.FRUIT),
            MapObject(id = "b_house", species = MapSpecies.BUILDING, x = 16f, y = 11f),
        )
        val overrides = UserMapOverrides(
            islandId = "home_a1b2",
            includeZones = listOf(
                MapZone(id = "z1", label = "Orchard", x = 12f, y = 8f, w = 18.5f, h = 11f, tasks = listOf("woodcutting")),
            ),
        )

        val eval = IslandTargetFilter.evaluate(objects, overrides, taskTag = "woodcutting")
        assertEquals(3, eval.totalTrees)
        assertEquals(setOf("t_in_1", "t_in_2"), eval.activeIds)
        assertEquals(setOf("t_out"), eval.excludedByZoneIds)
        assertTrue(eval.excludedManualIds.isEmpty())
        assertTrue(eval.falsePositiveIds.isEmpty())
    }

    @Test
    fun `precedence honors completed, excluded_ids, force_included_ids, zones, and false positives`() {
        val objects = listOf(
            tree("t_done", 15f, 10f),
            tree("t_manual_ex", 16f, 10f),
            tree("t_both_ex_and_force", 16.5f, 10f),
            tree("t_force_outside", 55f, 55f),
            tree("t_force_in_exclude_zone", 19f, 10f),
            tree("t_in_exclude_zone", 19.5f, 10f),
            tree("t_fp_normal", 17f, 10f),
            tree("t_fp_forced", 17.5f, 10f),
            tree("t_ok", 14f, 10f),
            tree("t_outside", 50f, 50f),
            MapObject(id = "b_to_fruit", species = MapSpecies.BUILDING, x = 14.5f, y = 10f),
            tree("t_to_building", 14.8f, 10f),
        )
        val overrides = UserMapOverrides(
            islandId = "home_01",
            includeZones = listOf(
                MapZone(id = "inc_1", label = "North", x = 10f, y = 8f, w = 12f, h = 6f, tasks = listOf("woodcutting")),
            ),
            excludeZones = listOf(
                MapZone(id = "exc_1", label = "Deco", x = 18.5f, y = 8f, w = 3f, h = 6f, tasks = listOf("*")),
            ),
            excludedIds = listOf("t_manual_ex", "t_both_ex_and_force"),
            forceIncludedIds = listOf("t_both_ex_and_force", "t_force_outside", "t_force_in_exclude_zone", "t_fp_forced"),
            customNodes = listOf(
                CustomMapNode(id = "user_001", species = MapSpecies.FRUIT, x = 13f, y = 11f),
            ),
            typeOverrides = mapOf(
                "b_to_fruit" to MapSpecies.FRUIT,
                "t_to_building" to MapSpecies.BUILDING,
            ),
            runtimeFalsePositives = listOf("t_fp_normal", "t_fp_forced"),
        )

        val eval = IslandTargetFilter.evaluate(
            objects = objects,
            overrides = overrides,
            taskTag = "woodcutting",
            completedIds = setOf("t_done"),
        )

        assertEquals(12, eval.totalTrees)
        assertEquals(setOf("t_done"), eval.completedIds)
        assertEquals(setOf("t_manual_ex", "t_both_ex_and_force"), eval.excludedManualIds)
        assertEquals(
            setOf("t_force_outside", "t_force_in_exclude_zone", "t_fp_forced", "t_ok", "b_to_fruit", "user_001"),
            eval.activeIds,
        )
        assertEquals(setOf("t_in_exclude_zone", "t_outside"), eval.excludedByZoneIds)
        assertEquals(setOf("t_fp_normal"), eval.falsePositiveIds)
        val bucketSum = eval.activeIds.size +
            eval.excludedByZoneIds.size +
            eval.excludedManualIds.size +
            eval.falsePositiveIds.size +
            eval.completedIds.size
        assertEquals(eval.totalTrees, bucketSum)
    }

    @Test
    fun `task tag matching distinguishes woodcutting vs wildcard vs unrelated tag`() {
        val objects = listOf(
            tree("t_in", 5f, 5f),
            tree("t_out", 40f, 40f),
        )
        val overrides = UserMapOverrides(
            islandId = "island_tags",
            includeZones = listOf(
                MapZone(id = "z_wc", label = "WC", x = 0f, y = 0f, w = 10f, h = 10f, tasks = listOf("woodcutting")),
            ),
            excludeZones = listOf(
                MapZone(id = "z_any", label = "Any", x = 35f, y = 35f, w = 10f, h = 10f, tasks = listOf("*")),
            ),
        )

        val wcEval = IslandTargetFilter.evaluate(objects, overrides, taskTag = "woodcutting")
        assertEquals(setOf("t_in"), wcEval.activeIds)
        assertEquals(setOf("t_out"), wcEval.excludedByZoneIds)

        // foraging 不命中 woodcutting 白名单，但仍命中 "*" 黑名单
        val forageEval = IslandTargetFilter.evaluate(objects, overrides, taskTag = "foraging")
        assertEquals(setOf("t_in"), forageEval.activeIds)
        assertEquals(setOf("t_out"), forageEval.excludedByZoneIds)

        // 移除 "*" 黑名单后，foraging 保留全部树
        val noWildcard = overrides.copy(excludeZones = emptyList())
        val forageAll = IslandTargetFilter.evaluate(objects, noWildcard, taskTag = "foraging")
        assertEquals(setOf("t_in", "t_out"), forageAll.activeIds)
    }

    // ── IslandMapRepository 原子保存、JSON 往返、安全校验与 Zip-Slip 防护 ──

    @Test
    fun `saveOverrides increments revision monotonically and preserves full JSON round-trip`() {
        val piRoot = tempFolder.newFolder("pi_root")
        val repo = IslandMapRepository(piRoot)
        val initial = UserMapOverrides(
            islandId = "home_c0ffee",
            revision = 0L,
            includeZones = listOf(
                // 含负宽高，验证保存时自动规范化
                MapZone("z1", "Orchard", 30.5f, 19f, -18.5f, -11f, listOf("woodcutting")),
            ),
            excludeZones = listOf(
                MapZone("z2", "Deco", 40f, 22f, 6f, 6f, listOf("*")),
            ),
            excludedIds = listOf("tree_014", "tree_014"),
            forceIncludedIds = listOf("tree_003"),
            customNodes = listOf(CustomMapNode("user_001", "fruit", 19.2f, 13.4f, "near bridge")),
            typeOverrides = mapOf("tree_009" to "fruit"),
            cellOverrides = listOf(CellOverride(21, 15, "blocked")),
            runtimeFalsePositives = listOf("tree_041"),
        )

        val saved1 = repo.saveOverrides("home_c0ffee", initial)
        assertEquals(1L, saved1.revision)
        val tmpFile = File(repo.islandDirOrNull("home_c0ffee"), "user_overrides.json.tmp")
        assertFalse("Temp file must not remain after atomic replace", tmpFile.exists())

        // 即使传入较低的 revision（如并发旧快照），磁盘 revision 仍严格单调递增
        val saved2 = repo.saveOverrides("home_c0ffee", saved1.copy(revision = 0L))
        assertEquals(2L, saved2.revision)

        val reloaded = repo.loadOverrides("home_c0ffee")
        assertEquals(2L, reloaded.revision)
        assertEquals(1, reloaded.schemaVersion)
        assertEquals("include_only_if_nonempty", reloaded.zoneMode)
        assertEquals(12f, reloaded.includeZones.single().x, 1e-4f)
        assertEquals(8f, reloaded.includeZones.single().y, 1e-4f)
        assertEquals(18.5f, reloaded.includeZones.single().w, 1e-4f)
        assertEquals(11f, reloaded.includeZones.single().h, 1e-4f)
        assertEquals(listOf("tree_014"), reloaded.excludedIds)
        assertEquals(listOf("tree_003"), reloaded.forceIncludedIds)
        assertEquals("near bridge", reloaded.customNodes.single().note)
        assertEquals(mapOf("tree_009" to "fruit"), reloaded.typeOverrides)
        assertEquals(listOf(CellOverride(21, 15, "blocked")), reloaded.cellOverrides)
        assertEquals(listOf("tree_041"), reloaded.runtimeFalsePositives)

        // 验证线格式字段名与 C++20 契约一致
        val rawText = File(repo.islandDirOrNull("home_c0ffee"), "user_overrides.json").readText(Charsets.UTF_8)
        assertTrue(rawText.contains("\"schema_version\""))
        assertTrue(rawText.contains("\"include_zones\""))
        assertTrue(rawText.contains("\"exclude_zones\""))
        assertTrue(rawText.contains("\"runtime_false_positives\""))
        assertTrue(rawText.contains("\"zone_mode\""))
    }

    @Test
    fun `isSafeIslandId rejects path traversal, separators, empty, NUL, and oversize ids`() {
        assertTrue(IslandMapRepository.isSafeIslandId("home_a1b2c3d4"))
        assertTrue(IslandMapRepository.isSafeIslandId("planet-01.cache"))
        assertTrue(IslandMapRepository.isSafeIslandId("a".repeat(96)))

        val bad = listOf(
            "",
            "   ",
            ".",
            "..",
            "../x",
            "foo..bar",
            "a/b",
            "a\\b",
            "C:evil",
            "bad\u0000id",
            " leading",
            "trailing ",
            "line\nbreak",
            "a".repeat(97),
        )
        for (id in bad) {
            assertFalse("Expected unsafe id to be rejected: [$id]", IslandMapRepository.isSafeIslandId(id))
        }
    }

    @Test
    fun `importIslandZip rejects zip-slip attack and round-trips clean island archive`() {
        val piRoot = tempFolder.newFolder("pi_zip")
        val repo = IslandMapRepository(piRoot)

        // 1. 构造含 ../../evil.txt 穿越条目的恶意 zip
        val maliciousBytes = ByteArrayOutputStream().apply {
            ZipOutputStream(this).use { zip ->
                zip.putNextEntry(ZipEntry("../../evil.txt"))
                zip.write("pwned".toByteArray(Charsets.UTF_8))
                zip.closeEntry()
            }
        }.toByteArray()

        try {
            repo.importIslandZip(ByteArrayInputStream(maliciousBytes))
            fail("Expected UnsafeZipEntryException for zip-slip entry")
        } catch (_: UnsafeZipEntryException) {
            // expected
        }
        assertFalse(File(piRoot, "evil.txt").exists())

        // 2. 正常导出 + 导入往返（含非白名单文件 minimap_state.json 不会被打包）
        val srcId = "island_roundtrip"
        val srcDir = File(IslandMapRepository.islandsRoot(piRoot), srcId).apply { mkdirs() }
        File(srcDir, IslandMapRepository.FILE_PANO_META).writeText(
            """{"island_id":"island_roundtrip","display_name":"Pine","tile_size_px":32,"grid_w":48,"grid_h":48,"updated_at":"2026-12-07T00:00:00Z"}""",
            Charsets.UTF_8,
        )
        File(srcDir, IslandMapRepository.FILE_OBJECTS).writeText(
            """[{"id":"tree_001","species":"fruit","has_fruit_now":true,"x":10.0,"y":12.0}]""",
            Charsets.UTF_8,
        )
        File(srcDir, IslandMapRepository.FILE_MINIMAP_STATE).writeText(
            """{"island_id":"island_roundtrip","player_x":1.0,"player_y":2.0}""",
            Charsets.UTF_8,
        )
        repo.saveOverrides(srcId, UserMapOverrides(islandId = srcId, excludedIds = listOf("tree_001")))

        val exported = ByteArrayOutputStream()
        val exportedCount = repo.exportIslandZip(srcId, exported)
        assertEquals(3, exportedCount)

        val importRoot = tempFolder.newFolder("pi_zip_dest")
        val destRepo = IslandMapRepository(importRoot)
        val result = destRepo.importIslandZip(ByteArrayInputStream(exported.toByteArray()))
        assertEquals(srcId, result.islandId)
        assertEquals(3, result.importedFiles.size)
        assertEquals(1, destRepo.loadObjects(srcId).size)
        assertEquals(listOf("tree_001"), destRepo.loadOverrides(srcId).excludedIds)
        assertFalse(File(destRepo.islandDirOrNull(srcId), IslandMapRepository.FILE_MINIMAP_STATE).exists())
    }

    @Test
    fun `minimap state and compressed grid bin parse cleanly`() {
        val piRoot = tempFolder.newFolder("pi_live")
        val repo = IslandMapRepository(piRoot)
        val dir = File(IslandMapRepository.islandsRoot(piRoot), "live_01").apply { mkdirs() }
        File(dir, IslandMapRepository.FILE_MINIMAP_STATE).writeText(
            """
            {
              "island_id": "live_01",
              "revision": 4,
              "player_x": 12.5,
              "player_y": 18.25,
              "player_yaw_deg": 135.0,
              "sigma_xy": 0.65,
              "w_vo": 0.72,
              "target_id": "tree_005",
              "active_path": [[12.5, 18.25], [14.0, 19.0], {"x": 15.5, "y": 20.0}],
              "tsp_order": ["tree_005", "tree_008"],
              "updated_at_ms": 1733550000123
            }
            """.trimIndent(),
            Charsets.UTF_8,
        )
        val live = repo.loadMinimapState("live_01")
        assertNotNull(live)
        assertEquals(3, live!!.activePath.size)
        assertEquals(12.5f to 18.25f, live.activePath[0])
        assertEquals(15.5f to 20.0f, live.activePath[2])
        assertEquals(listOf("tree_005", "tree_008"), live.tspOrder)

        val cells = byteArrayOf(0, 1, 2, 4, 0, 5)
        val compressed = ByteArrayOutputStream().use { out ->
            val deflater = Deflater()
            deflater.setInput(cells)
            deflater.finish()
            val buf = ByteArray(64)
            while (!deflater.finished()) {
                val n = deflater.deflate(buf)
                out.write(buf, 0, n)
            }
            deflater.end()
            out.toByteArray()
        }
        val header = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN)
            .put("PMGD".toByteArray(Charsets.US_ASCII))
            .putShort(1)
            .putShort(1)
            .putInt(3)
            .putInt(2)
            .putFloat(32f)
            .putInt(compressed.size)
            .array()
        File(dir, IslandMapRepository.FILE_GRID_BIN).writeBytes(header + compressed)
        val grid = repo.loadGrid("live_01")
        assertNotNull(grid)
        assertEquals(3, grid!!.width)
        assertEquals(2, grid.height)
        assertEquals(4, grid.cellAt(0, 1))
        assertEquals(5, grid.cellAt(2, 1))
    }

    // ── FloatingMinimapController 物理隔离硬守卫 ──

    @Test
    fun `canEnableFloatingMinimap enforces privileged backend and active virtual display`() {
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("accessibility", 8))
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("ACCESSIBILITY", 12))
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("shizuku", 0))
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("shizuku", -1))
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("root", 0))
        assertFalse(FloatingMinimapController.canEnableFloatingMinimap("", 8))

        assertTrue(FloatingMinimapController.canEnableFloatingMinimap("shizuku", 8))
        assertTrue(FloatingMinimapController.canEnableFloatingMinimap("SHIZUKU", 1))
        assertTrue(FloatingMinimapController.canEnableFloatingMinimap("root", 8))
    }

    // ── AutoCornerCalibrator 合成分辨率最小二乘求解 ──

    @Test
    fun `solveScaleAndInset recovers exact scale and inset on 1280x720, 2400x1080, and 1920x1080`() {
        assertSyntheticSolve(width = 1280, height = 720, expectedScale = 1.0, insetL = 0, insetR = 0)
        assertSyntheticSolve(width = 2400, height = 1080, expectedScale = 1.5, insetL = 60, insetR = 60)
        assertSyntheticSolve(width = 1920, height = 1080, expectedScale = 1.5, insetL = 0, insetR = 0)
        assertSyntheticSolve(width = 2400, height = 1080, expectedScale = 1.5, insetL = 84, insetR = 24)
    }

    @Test
    fun `analyzeFrame projects CalibrationProfile matching observed ultrawide insets`() {
        val landmarks = syntheticLandmarks(2400, 1080, uiScale = 1.5, insetL = 60.0, insetR = 60.0)
        val result = AutoCornerCalibrator.analyzeFrame(
            width = 2400,
            height = 1080,
            detectedLandmarks = landmarks,
        )
        assertEquals(1.5, result.uiScale, 1e-3)
        assertEquals(60, result.insetLeftPx)
        assertEquals(60, result.insetRightPx)
        assertTrue(result.confidence > 0.99)

        val phoneSpec = result.profile.points["phone_button"]!!
        val mapped = CoordMath.pointToPixel(phoneSpec, frameWidth = 2400, frameHeight = 1080)
        // 60 + 62 * 1.5 = 153, 34 * 1.5 = 51
        assertEquals(153, mapped.x)
        assertEquals(51, mapped.y)
        assertEquals(mapped, result.previewOffsets["phone_button"])
    }

    // ── MCP IslandMapTools 端到端校验 ──

    @Test
    fun `buildIslandMapTools lists, summarizes, and atomically updates overrides`() = runTest {
        val piRoot = tempFolder.newFolder("pi_mcp")
        val id = "home_mcp"
        val dir = File(IslandMapRepository.islandsRoot(piRoot), id).apply { mkdirs() }
        File(dir, IslandMapRepository.FILE_PANO_META).writeText(
            """{"island_id":"home_mcp","display_name":"Oak","tile_size_px":32,"grid_w":64,"grid_h":64}""",
            Charsets.UTF_8,
        )
        File(dir, IslandMapRepository.FILE_OBJECTS).writeText(
            """[
                {"id":"tree_1","species":"fruit","has_fruit_now":true,"x":10,"y":10},
                {"id":"tree_2","species":"plain","has_fruit_now":false,"x":50,"y":50}
            ]""",
            Charsets.UTF_8,
        )
        File(dir, IslandMapRepository.FILE_CALIBRATION).writeText(
            """{"v_walk":3.2,"v_sprint":5.1,"deg_per_camera_px":0.2,"arrow_foot_offset_px":14.0,"self_player_name":"SecretNick"}""",
            Charsets.UTF_8,
        )

        val platform = mockk<CapabilityPlatform>()
        every { platform.piRootOrNull() } returns piRoot
        val ctx = mockk<CapabilityContext>(relaxed = true)
        val tools = buildIslandMapTools(platform).associateBy { it.name }

        assertEquals(PermissionTier.READ_ONLY, tools.getValue("list_cached_islands").tier)
        assertEquals(PermissionTier.READ_ONLY, tools.getValue("get_island_map_summary").tier)
        assertEquals(PermissionTier.CONFIG_WRITE, tools.getValue("set_map_overrides").tier)

        val listRes = tools.getValue("list_cached_islands").execute(ctx, buildJsonObject {})
        assertTrue(listRes is CapabilityResult.Success)
        assertEquals(1, (listRes as CapabilityResult.Success).data["count"]!!.jsonPrimitive.int)

        val setRes = tools.getValue("set_map_overrides").execute(
            ctx,
            buildJsonObject {
                put("island_id", id)
                put(
                    "include_zones",
                    buildJsonArray {
                        add(
                            buildJsonObject {
                                put("id", "z_west")
                                put("label", "West")
                                put("x", 0.0)
                                put("y", 0.0)
                                put("w", 20.0)
                                put("h", 20.0)
                                put("tasks", buildJsonArray { add(JsonPrimitive("woodcutting")) })
                            },
                        )
                    },
                )
            },
        )
        assertTrue(setRes is CapabilityResult.Success)
        val setData = (setRes as CapabilityResult.Success).data
        assertEquals(1L, setData["revision"]!!.jsonPrimitive.long)
        assertEquals(1, setData["active_count"]!!.jsonPrimitive.int)
        assertEquals(1, setData["excluded_by_zone_count"]!!.jsonPrimitive.int)

        val sumRes = tools.getValue("get_island_map_summary").execute(
            ctx,
            buildJsonObject { put("island_id", id) },
        )
        assertTrue(sumRes is CapabilityResult.Success)
        val sumData = (sumRes as CapabilityResult.Success).data
        assertEquals(
            listOf("tree_1"),
            sumData["targets"]!!.jsonObject["active_ids"]!!.jsonArray.map { it.jsonPrimitive.content },
        )
        // 确保不会回显玩家昵称 PII
        assertFalse(sumData.toString().contains("SecretNick"))

        // Second mutation produces an atomic pre-write backup file
        val setRes2 = tools.getValue("set_map_overrides").execute(
            ctx,
            buildJsonObject {
                put("island_id", id)
                put("clear_zones", true)
            },
        )
        assertTrue(setRes2 is CapabilityResult.Success)
        val setData2 = (setRes2 as CapabilityResult.Success).data
        assertEquals(2L, setData2["revision"]!!.jsonPrimitive.long)
        assertEquals(IslandMapRepository.FILE_OVERRIDES_BACKUP, setData2["backup_file"]!!.jsonPrimitive.content)
        assertTrue(File(dir, IslandMapRepository.FILE_OVERRIDES_BACKUP).isFile)

        val badRes = tools.getValue("get_island_map_summary").execute(
            ctx,
            buildJsonObject { put("island_id", "../escape") },
        )
        assertTrue(badRes is CapabilityResult.Failure)
    }

    @Test
    fun `loadDailyProgress resets completedIds at 06_00 UTC+8 game-day rollover`() {
        val piRoot = tempFolder.newFolder("pi_day_rollover")
        val id = "isle_roll"
        val dir = File(IslandMapRepository.islandsRoot(piRoot), id).apply { mkdirs() }
        // 2026-12-07 05:59:59 UTC+8 == 2026-12-06 21:59:59 UTC
        val beforeReset = java.time.Instant.parse("2026-12-06T21:59:59Z").epochSecond
        val atReset = java.time.Instant.parse("2026-12-06T22:00:00Z").epochSecond
        assertEquals("2026-12-06", IslandMapRepository.computeGameDayKeyUtc8(beforeReset))
        assertEquals("2026-12-07", IslandMapRepository.computeGameDayKeyUtc8(atReset))

        File(dir, IslandMapRepository.FILE_PANO_META).writeText(
            """{"island_id":"isle_roll","tile_size_px":32,"grid_w":10,"grid_h":6,"pano_w":320,"pano_h":180,"origin_px_x":16,"origin_px_y":8}""",
            Charsets.UTF_8,
        )
        File(dir, IslandMapRepository.FILE_DAILY_PROGRESS).writeText(
            """{"game_day":"2026-12-06","completed_ids":["tree_1","tree_2"]}""",
            Charsets.UTF_8,
        )
        val repo = IslandMapRepository { piRoot }
        val meta = requireNotNull(repo.loadMeta(id))
        assertEquals(320, meta.panoW)
        assertEquals(180, meta.panoH)
        assertEquals(setOf("tree_1", "tree_2"), repo.loadDailyProgress(id, expectedGameDay = "2026-12-06").completedIds)
        val rolled = repo.loadDailyProgress(id, expectedGameDay = "2026-12-07")
        assertEquals("2026-12-07", rolled.gameDay)
        assertTrue(rolled.completedIds.isEmpty())
    }

    @Test
    fun `backupOverrides writes byte-identical snapshot without stray tmp files and returns null when absent`() {
        val piRoot = tempFolder.newFolder("pi_backup_overrides")
        val repo = IslandMapRepository(piRoot)
        val id = "home_backup"

        // Absent source file and unsafe island id both return null cleanly
        assertNull(repo.backupOverrides(id))
        assertNull(repo.backupOverrides("../escape"))

        val dir = File(IslandMapRepository.islandsRoot(piRoot), id).apply { mkdirs() }
        val src = File(dir, IslandMapRepository.FILE_USER_OVERRIDES)
        val initialBytes = """{"schema_version":1,"revision":3,"island_id":"home_backup"}"""
            .plus("\n")
            .toByteArray(Charsets.UTF_8)
        src.writeBytes(initialBytes)

        val backup1 = repo.backupOverrides(id)
        assertNotNull(backup1)
        assertEquals(IslandMapRepository.FILE_OVERRIDES_BACKUP, backup1!!.name)
        assertArrayEquals(initialBytes, backup1.readBytes())
        val strayTmp1 = dir.listFiles().orEmpty().filter { ".tmp" in it.name }
        assertTrue("Unexpected temp files after backup: $strayTmp1", strayTmp1.isEmpty())

        // Subsequent backup atomically replaces existing backup with latest bytes
        val updatedBytes = """{"schema_version":1,"revision":4,"island_id":"home_backup","excluded_ids":["t1"]}"""
            .plus("\n")
            .toByteArray(Charsets.UTF_8)
        src.writeBytes(updatedBytes)

        val backup2 = repo.backupOverrides(id)
        assertNotNull(backup2)
        assertArrayEquals(updatedBytes, backup2!!.readBytes())
        val strayTmp2 = dir.listFiles().orEmpty().filter { ".tmp" in it.name }
        assertTrue("Unexpected temp files after second backup: $strayTmp2", strayTmp2.isEmpty())
    }

    private fun assertSyntheticSolve(
        width: Int,
        height: Int,
        expectedScale: Double,
        insetL: Int,
        insetR: Int,
    ) {
        val landmarks = syntheticLandmarks(width, height, expectedScale, insetL.toDouble(), insetR.toDouble())
        val sol = AutoCornerCalibrator.solveScaleAndInset(width, height, landmarks)
        assertEquals("uiScale mismatch for ${width}x${height}", expectedScale, sol.uiScale, 1e-3)
        assertEquals("insetLeft mismatch for ${width}x${height}", insetL, sol.insetLeftPx)
        assertEquals("insetRight mismatch for ${width}x${height}", insetR, sol.insetRightPx)
        assertEquals(0.0, sol.rmsResidualPx, 0.05)
        assertTrue(sol.confidence > 0.99)
    }

    private fun syntheticLandmarks(
        width: Int,
        height: Int,
        uiScale: Double,
        insetL: Double,
        insetR: Double,
    ): List<DetectedCornerLandmark> = CornerLandmarkKind.entries.map { kind ->
        val (px, py) = AutoCornerCalibrator.predictPixel(
            anchor = kind.anchor,
            refDx = kind.refDx,
            refDy = kind.refDy,
            width = width.toDouble(),
            height = height.toDouble(),
            uiScale = uiScale,
            insetLeft = insetL,
            insetRight = insetR,
        )
        DetectedCornerLandmark(kind = kind, observedX = px, observedY = py)
    }

    private fun tree(
        id: String,
        x: Float,
        y: Float,
        species: String = MapSpecies.PLAIN,
    ): MapObject = MapObject(
        id = id,
        species = species,
        hasFruitNow = species == MapSpecies.FRUIT,
        x = x,
        y = y,
    )
}
