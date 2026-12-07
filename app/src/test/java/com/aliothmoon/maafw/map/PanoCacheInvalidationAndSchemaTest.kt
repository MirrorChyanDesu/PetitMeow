package com.aliothmoon.maafw.map

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.advanceUntilIdle
import kotlinx.coroutines.test.resetMain
import kotlinx.coroutines.test.runTest
import kotlinx.coroutines.test.setMain
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

@OptIn(ExperimentalCoroutinesApi::class)
class PanoCacheInvalidationAndSchemaTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    private val testDispatcher = StandardTestDispatcher()

    @Before
    fun setUp() {
        Dispatchers.setMain(testDispatcher)
    }

    @After
    fun tearDown() {
        Dispatchers.resetMain()
    }

    // ── MinimapStateSnapshot 与 DailyProgress Schema 兼容与新字段测试 ──

    @Test
    fun `MinimapStateSnapshot preserves backward compatibility and decodes all new C++20 fields`() {
        val piRoot = tempFolder.newFolder("pi_schema_minimap")
        val repo = IslandMapRepository(piRoot)
        val dir = File(IslandMapRepository.islandsRoot(piRoot), "isle_schema").apply { mkdirs() }

        // 1. 旧版精简 JSON（缺省所有新字段）必须无缝反序列化并填充安全默认值
        File(dir, IslandMapRepository.FILE_MINIMAP_STATE).writeText(
            """
            {
              "island_id": "isle_schema",
              "revision": 2,
              "player_x": 8.5,
              "player_y": 11.25
            }
            """.trimIndent(),
            Charsets.UTF_8,
        )
        val legacy = requireNotNull(repo.loadMinimapState("isle_schema"))
        assertEquals("isle_schema", legacy.islandId)
        assertEquals(2L, legacy.revision)
        assertEquals(0, legacy.panoW)
        assertEquals(0, legacy.panoH)
        assertEquals(0L, legacy.panoUpdatedAt)
        assertEquals("idle", legacy.phase)
        assertEquals(0, legacy.targetsTotal)
        assertEquals(0, legacy.targetsDone)
        assertEquals("idle", legacy.status)

        // 2. 新版完整 C++20 nav_types.hpp JSON 精确解析所有字段
        File(dir, IslandMapRepository.FILE_MINIMAP_STATE).writeText(
            """
            {
              "island_id": "isle_schema",
              "revision": 7,
              "pano_w": 2400,
              "pano_h": 1600,
              "pano_updated_at": 1765065600,
              "phase": "ready",
              "player_x": 15.0,
              "player_y": 21.5,
              "player_yaw_deg": 90.0,
              "sigma_xy": 0.45,
              "w_vo": 0.8,
              "target_id": "tree_007",
              "active_path": [[15.0, 21.5], [16.0, 22.0]],
              "tsp_order": ["tree_007", "tree_009"],
              "targets_total": 14,
              "targets_done": 6,
              "status": "running",
              "updated_at_ms": 1765065600999
            }
            """.trimIndent(),
            Charsets.UTF_8,
        )
        val modern = requireNotNull(repo.loadMinimapState("isle_schema"))
        assertEquals(2400, modern.panoW)
        assertEquals(1600, modern.panoH)
        assertEquals(1765065600L, modern.panoUpdatedAt)
        assertEquals("ready", modern.phase)
        assertEquals(14, modern.targetsTotal)
        assertEquals(6, modern.targetsDone)
        assertEquals("running", modern.status)
        assertEquals(1765065600999L, modern.updatedAtMs)
    }

    @Test
    fun `DailyProgress preserves backward compatibility, decodes shaken_ids, and clears on day rollover`() {
        val piRoot = tempFolder.newFolder("pi_schema_daily")
        val repo = IslandMapRepository(piRoot)
        val dir = File(IslandMapRepository.islandsRoot(piRoot), "isle_daily").apply { mkdirs() }

        // 旧格式不含 shaken_ids
        File(dir, IslandMapRepository.FILE_DAILY_PROGRESS).writeText(
            """{"game_day":"2026-12-07","completed_ids":["t_1"]}""",
            Charsets.UTF_8,
        )
        val legacy = repo.loadDailyProgress("isle_daily", expectedGameDay = "2026-12-07")
        assertEquals(setOf("t_1"), legacy.completedIds)
        assertTrue(legacy.shakenIds.isEmpty())

        // 新格式包含 shaken_ids
        File(dir, IslandMapRepository.FILE_DAILY_PROGRESS).writeText(
            """{"game_day":"2026-12-07","completed_ids":["t_1","t_2"],"shaken_ids":["t_3","t_4"]}""",
            Charsets.UTF_8,
        )
        val modern = repo.loadDailyProgress("isle_daily", expectedGameDay = "2026-12-07")
        assertEquals(setOf("t_1", "t_2"), modern.completedIds)
        assertEquals(listOf("t_3", "t_4"), modern.shakenIds)

        // 跨日重置同时清空 completedIds 与 shakenIds
        val nextDay = repo.loadDailyProgress("isle_daily", expectedGameDay = "2026-12-08")
        assertEquals("2026-12-08", nextDay.gameDay)
        assertTrue(nextDay.completedIds.isEmpty())
        assertTrue(nextDay.shakenIds.isEmpty())
    }

    // ── PanoCacheStamp 磁盘读取与变更检测 ──

    @Test
    fun `readPanoCacheStamp parses ISO-8601 and epoch updated_at and detects disk changes`() {
        assertEquals(1765065600L, IslandMapRepository.parseMetaUpdatedAtEpochSec("1765065600"))
        assertEquals(1765065600L, IslandMapRepository.parseMetaUpdatedAtEpochSec("2025-12-07T00:00:00Z"))
        assertEquals(1765065600L, IslandMapRepository.parseMetaUpdatedAtEpochSec("2025-12-07T08:00:00+08:00"))
        assertEquals(0L, IslandMapRepository.parseMetaUpdatedAtEpochSec(""))
        assertEquals(0L, IslandMapRepository.parseMetaUpdatedAtEpochSec("not-a-timestamp"))

        val piRoot = tempFolder.newFolder("pi_stamp")
        val repo = IslandMapRepository(piRoot)
        assertNull(repo.readPanoCacheStamp("../escape"))
        assertNull(repo.readPanoCacheStamp("missing_island"))

        val id = "isle_stamp"
        val dir = File(IslandMapRepository.islandsRoot(piRoot), id).apply { mkdirs() }
        val metaFile = File(dir, IslandMapRepository.FILE_PANO_META)
        val panoFile = File(dir, IslandMapRepository.FILE_PANO_RECT)
        metaFile.writeText(
            """{"island_id":"$id","pano_w":1280,"pano_h":720,"updated_at":"2025-12-07T00:00:00Z"}""",
            Charsets.UTF_8,
        )
        panoFile.writeBytes(byteArrayOf(1, 2, 3, 4))
        assertTrue(panoFile.setLastModified(1_700_000_000_000L))

        val stamp1 = requireNotNull(repo.readPanoCacheStamp(id))
        assertEquals(id, stamp1.islandId)
        assertEquals(1765065600L, stamp1.metaUpdatedAt)
        assertEquals(4L, stamp1.panoFileLength)
        assertEquals(1280, stamp1.panoW)
        assertEquals(720, stamp1.panoH)
        assertFalse(stamp1.hasChangedSince(stamp1))

        // 1. 修改 pano_rect.png mtime
        assertTrue(panoFile.setLastModified(1_700_000_005_000L))
        val stampMtime = requireNotNull(repo.readPanoCacheStamp(id))
        assertTrue(stampMtime.hasChangedSince(stamp1))

        // 2. 修改 pano_rect.png 长度
        panoFile.writeBytes(byteArrayOf(1, 2, 3, 4, 5, 6, 7, 8))
        assertTrue(panoFile.setLastModified(1_700_000_005_000L))
        val stampLen = requireNotNull(repo.readPanoCacheStamp(id))
        assertTrue(stampLen.hasChangedSince(stampMtime))

        // 3. 修改 pano_meta.json updated_at（整数 epoch 格式）
        metaFile.writeText(
            """{"island_id":"$id","pano_w":1920,"pano_h":1080,"updated_at":1765065999}""",
            Charsets.UTF_8,
        )
        val stampMeta = requireNotNull(repo.readPanoCacheStamp(id))
        assertEquals(1765065999L, stampMeta.metaUpdatedAt)
        assertEquals(1920, stampMeta.panoW)
        assertEquals(1080, stampMeta.panoH)
        assertTrue(stampMeta.hasChangedSince(stampLen))
    }

    // ── PanoCacheTracker 全条件失效判定与维度不匹配去重 ──

    @Test
    fun `PanoCacheTracker detects island switch, pano_updated_at, phase ready bump, and disk stamp`() {
        val tracker = PanoCacheTracker(maxSidePx = 1024)
        val initialStamp = PanoCacheStamp(
            islandId = "isle_a",
            metaUpdatedAt = 1000L,
            panoFileLastModified = 50_000L,
            panoFileLength = 4096L,
            panoW = 2048,
            panoH = 1024,
        )
        val initialLive = MinimapStateSnapshot(
            islandId = "isle_a",
            panoW = 2048,
            panoH = 1024,
            panoUpdatedAt = 1000L,
            phase = "ready",
            updatedAtMs = 10_000L,
        )
        // 2048x1024 在 maxSidePx=1024 下采样为 1024x512，不应误报维度不匹配
        tracker.recordLoaded(
            islandId = "isle_a",
            stamp = initialStamp,
            minimapState = initialLive,
            bitmapWidth = 1024,
            bitmapHeight = 512,
            sourceWidth = 2048,
            sourceHeight = 1024,
        )
        assertNull(tracker.evaluate("isle_a", initialLive, initialStamp))

        // 运行态高频心跳推进 updatedAtMs 绝不应触发重载
        val runningHeartbeat = initialLive.copy(phase = "running", updatedAtMs = 10_250L)
        assertNull(tracker.evaluate("isle_a", runningHeartbeat, initialStamp))

        // 1. island_id 切换（自动跟随开启 vs 关闭 vs 路径穿越防御）
        val switchedLive = initialLive.copy(islandId = "isle_b")
        val switchDecision = tracker.evaluate("isle_a", switchedLive, initialStamp, autoFollowActiveIsland = true)
        assertEquals(PanoReloadReason.ISLAND_SWITCHED, switchDecision?.reason)
        assertEquals("isle_b", switchDecision?.targetIslandId)
        assertNull(tracker.evaluate("isle_a", switchedLive, initialStamp, autoFollowActiveIsland = false))
        assertNull(tracker.evaluate("isle_a", initialLive.copy(islandId = "../evil"), initialStamp))

        // 2. pano_updated_at 变更
        val updatedTsLive = initialLive.copy(panoUpdatedAt = 1060L, phase = "running")
        val tsDecision = tracker.evaluate("isle_a", updatedTsLive, initialStamp)
        assertEquals(PanoReloadReason.PANO_UPDATED_AT_CHANGED, tsDecision?.reason)

        // 3. phase == "ready" 时间戳推进
        val readyBumpLive = initialLive.copy(phase = "ready", updatedAtMs = 12_000L)
        val readyDecision = tracker.evaluate("isle_a", readyBumpLive, initialStamp)
        assertEquals(PanoReloadReason.PHASE_READY_BUMPED, readyDecision?.reason)

        // 4. 磁盘文件 mtime / length 变化
        val modifiedStamp = initialStamp.copy(panoFileLastModified = 55_000L)
        val diskDecision = tracker.evaluate("isle_a", initialLive, modifiedStamp)
        assertEquals(PanoReloadReason.DISK_STAMP_CHANGED, diskDecision?.reason)
    }

    @Test
    fun `PanoCacheTracker deduplicates transient dimension mismatch without infinite reload loop`() {
        val tracker = PanoCacheTracker(maxSidePx = 2048)
        val oldStamp = PanoCacheStamp(
            islandId = "isle_dim",
            metaUpdatedAt = 2000L,
            panoFileLastModified = 100_000L,
            panoFileLength = 8192L,
            panoW = 1280,
            panoH = 720,
        )
        tracker.recordLoaded(
            islandId = "isle_dim",
            stamp = oldStamp,
            minimapState = null,
            bitmapWidth = 1280,
            bitmapHeight = 720,
            sourceWidth = 1280,
            sourceHeight = 720,
        )

        // minimap_state 先上报了新尺寸 1920x1080，但磁盘 pano_rect.png 尚未写完
        val transientLive = MinimapStateSnapshot(
            islandId = "isle_dim",
            panoW = 1920,
            panoH = 1080,
            panoUpdatedAt = 2000L,
            phase = "running",
            updatedAtMs = 20_000L,
        )
        val first = tracker.evaluate("isle_dim", transientLive, oldStamp)
        assertNotNull(first)
        assertEquals(PanoReloadReason.DIMENSION_MISMATCH, first!!.reason)
        assertNotNull(first.dimReloadKey)

        // 模拟此次重载读到的仍是旧磁盘图 1280x720
        tracker.recordLoaded(
            islandId = "isle_dim",
            stamp = oldStamp,
            minimapState = transientLive,
            bitmapWidth = 1280,
            bitmapHeight = 720,
            sourceWidth = 1280,
            sourceHeight = 720,
            triggerMinimapState = transientLive,
            triggeredDimReloadKey = first.dimReloadKey,
        )

        // 同尺寸再次轮询必须被 lastDimReloadKey 去重，禁止无限重载循环
        assertNull(tracker.evaluate("isle_dim", transientLive, oldStamp))

        // 待磁盘新图真正落盘（mtime 与长度改变），DISK_STAMP_CHANGED 立即触发加载新图
        val newStamp = oldStamp.copy(
            panoFileLastModified = 101_000L,
            panoFileLength = 16384L,
            panoW = 1920,
            panoH = 1080,
        )
        val diskTrigger = tracker.evaluate("isle_dim", transientLive, newStamp)
        assertEquals(PanoReloadReason.DISK_STAMP_CHANGED, diskTrigger?.reason)

        tracker.recordLoaded(
            islandId = "isle_dim",
            stamp = newStamp,
            minimapState = transientLive,
            bitmapWidth = 1920,
            bitmapHeight = 1080,
            sourceWidth = 1920,
            sourceHeight = 1080,
        )
        assertNull(tracker.evaluate("isle_dim", transientLive, newStamp))
    }

    // ── IslandMapViewModel selectIsland(forceReload) 与 pollOnce 自动失效集成测试 ──

    @Test
    fun `IslandMapViewModel selectIsland forceReload and pollOnce reload updated meta, objects, grid, and island switch`() =
        runTest(testDispatcher) {
            val piRoot = tempFolder.newFolder("pi_vm_reload")
            val repo = IslandMapRepository(piRoot)
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_1",
                displayName = "OldName",
                updatedAt = "2025-12-07T00:00:00Z",
                panoW = 1280,
                panoH = 720,
                objectIds = listOf("tree_a"),
                gridWidth = 4,
                gridHeight = 4,
            )
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_2",
                displayName = "SecondIsland",
                updatedAt = "2025-12-07T01:00:00Z",
                panoW = 1600,
                panoH = 900,
                objectIds = listOf("tree_b1", "tree_b2"),
                gridWidth = 6,
                gridHeight = 5,
            )

            val vm = IslandMapViewModel(repository = repo, ioDispatcher = testDispatcher)
            advanceUntilIdle()
            vm.selectIsland("isle_1")
            advanceUntilIdle()
            assertEquals("isle_1", vm.uiState.value.selectedIslandId)
            assertEquals("OldName", vm.uiState.value.meta?.displayName)
            assertEquals(1, vm.uiState.value.rawObjects.size)
            assertEquals(4, vm.uiState.value.grid?.width)

            // 磁盘改写同岛数据：forceReload=false 保持缓存，forceReload=true 立即重载
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_1",
                displayName = "ForceReloaded",
                updatedAt = "2025-12-07T00:10:00Z",
                panoW = 1400,
                panoH = 800,
                objectIds = listOf("tree_a", "tree_a2"),
                gridWidth = 5,
                gridHeight = 5,
            )
            vm.selectIsland("isle_1", forceReload = false)
            advanceUntilIdle()
            assertEquals("OldName", vm.uiState.value.meta?.displayName)

            vm.selectIsland("isle_1", forceReload = true)
            advanceUntilIdle()
            assertEquals("ForceReloaded", vm.uiState.value.meta?.displayName)
            assertEquals(2, vm.uiState.value.rawObjects.size)
            assertEquals(5, vm.uiState.value.grid?.width)

            // pollOnce 通过 pano_updated_at 与磁盘 stamp 检测热重载同岛更新
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_1",
                displayName = "PollReloaded",
                updatedAt = "2025-12-07T00:20:00Z",
                panoW = 1500,
                panoH = 850,
                objectIds = listOf("tree_a", "tree_a2", "tree_a3"),
                gridWidth = 7,
                gridHeight = 6,
            )
            File(repo.islandDirOrNull("isle_1"), IslandMapRepository.FILE_MINIMAP_STATE).writeText(
                """{"island_id":"isle_1","pano_w":1500,"pano_h":850,"pano_updated_at":1765066800,"phase":"ready","updated_at_ms":99000}""",
                Charsets.UTF_8,
            )
            vm.pollOnce("isle_1")
            advanceUntilIdle()
            assertEquals("PollReloaded", vm.uiState.value.meta?.displayName)
            assertEquals(3, vm.uiState.value.rawObjects.size)
            assertEquals(7, vm.uiState.value.grid?.width)

            // pollOnce 在同级目录 cache/islands/isle_2/minimap_state.json 写入更新快照时自动切换至 isle_2
            val isle1LiveFile = File(repo.islandDirOrNull("isle_1"), IslandMapRepository.FILE_MINIMAP_STATE)
            val baseMtime = isle1LiveFile.lastModified()
            val isle2LiveFile = File(repo.islandDirOrNull("isle_2"), IslandMapRepository.FILE_MINIMAP_STATE)
            isle2LiveFile.writeText(
                """{"island_id":"isle_2","pano_w":1600,"pano_h":900,"pano_updated_at":1765069200,"phase":"ready","status":"running","updated_at_ms":100000}""",
                Charsets.UTF_8,
            )
            assertTrue(isle2LiveFile.setLastModified(baseMtime + 5_000L))
            vm.pollOnce("isle_1")
            advanceUntilIdle()
            assertEquals("isle_2", vm.uiState.value.selectedIslandId)
            assertEquals("SecondIsland", vm.uiState.value.meta?.displayName)
            assertEquals(2, vm.uiState.value.rawObjects.size)
            assertEquals(6, vm.uiState.value.grid?.width)
        }

    @Test
    fun `loadLatestActiveMinimapState discovers newer active sibling and ignores idle or older siblings`() {
        val piRoot = tempFolder.newFolder("pi_sibling_minimap")
        val repo = IslandMapRepository(piRoot)

        writeMinimalIsland(
            piRoot = piRoot,
            islandId = "isle_a",
            displayName = "Alpha",
            updatedAt = "2025-12-07T00:00:00Z",
            panoW = 1280,
            panoH = 720,
            objectIds = listOf("t1"),
            gridWidth = 4,
            gridHeight = 4,
            useSphericalUnwarp = true,
        )
        assertTrue(requireNotNull(repo.loadMeta("isle_a")).useSphericalUnwarp)

        val liveA = File(repo.islandDirOrNull("isle_a"), IslandMapRepository.FILE_MINIMAP_STATE)
        liveA.writeText(
            """{"island_id":"isle_a","pano_w":1280,"pano_h":720,"pano_updated_at":1000,"phase":"running","status":"running","updated_at_ms":50000}""",
            Charsets.UTF_8,
        )
        assertTrue(liveA.setLastModified(1_700_000_010_000L))

        // 1. 同级 isle_idle 虽 mtime/updated_at_ms 更晚，但 status=idle 且 phase=idle，不得劫持活动岛
        val dirIdle = File(IslandMapRepository.islandsRoot(piRoot), "isle_idle").apply { mkdirs() }
        val liveIdle = File(dirIdle, IslandMapRepository.FILE_MINIMAP_STATE)
        liveIdle.writeText(
            """{"island_id":"isle_idle","phase":"idle","status":"idle","updated_at_ms":90000}""",
            Charsets.UTF_8,
        )
        assertTrue(liveIdle.setLastModified(1_700_000_020_000L))

        // 2. 同级 isle_old 虽 active 但 mtime 与 updated_at_ms 均较旧，不得抢占
        val dirOld = File(IslandMapRepository.islandsRoot(piRoot), "isle_old").apply { mkdirs() }
        val liveOld = File(dirOld, IslandMapRepository.FILE_MINIMAP_STATE)
        liveOld.writeText(
            """{"island_id":"isle_old","phase":"ready","status":"running","updated_at_ms":40000}""",
            Charsets.UTF_8,
        )
        assertTrue(liveOld.setLastModified(1_700_000_005_000L))

        assertEquals("isle_a", repo.loadLatestActiveMinimapState("isle_a")?.islandId)

        // 3. 新建同级目录 isle_dhash01 写入活跃快照（即使 JSON 省略 island_id，也按安全目录名补齐）
        val dirNew = File(IslandMapRepository.islandsRoot(piRoot), "isle_dhash01").apply { mkdirs() }
        val liveNew = File(dirNew, IslandMapRepository.FILE_MINIMAP_STATE)
        liveNew.writeText(
            """{"island_id":"","pano_w":1920,"pano_h":1080,"pano_updated_at":2000,"phase":"ready","status":"idle","updated_at_ms":65000}""",
            Charsets.UTF_8,
        )
        assertTrue(liveNew.setLastModified(1_700_000_030_000L))

        val latest = requireNotNull(repo.loadLatestActiveMinimapState("isle_a"))
        assertEquals("isle_dhash01", latest.islandId)
        assertEquals(65000L, latest.updatedAtMs)

        // 验证 PanoCacheTracker.evaluate 正确产出 ISLAND_SWITCHED
        val tracker = PanoCacheTracker()
        val stampA = repo.readPanoCacheStamp("isle_a")
        tracker.recordLoaded("isle_a", stampA, repo.loadMinimapState("isle_a"), 1280, 720, 1280, 720)
        val decision = tracker.evaluate("isle_a", latest, stampA, autoFollowActiveIsland = true)
        assertEquals(PanoReloadReason.ISLAND_SWITCHED, decision?.reason)
        assertEquals("isle_dhash01", decision?.targetIslandId)
    }

    @Test
    fun `selecting older or imported island is not hijacked by pre-existing sibling ready snapshot, then follows newer writes`() =
        runTest(testDispatcher) {
            val piRoot = tempFolder.newFolder("pi_watermark_no_hijack")
            val repo = IslandMapRepository(piRoot)
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_1",
                displayName = "OlderIsland",
                updatedAt = "2025-12-07T00:00:00Z",
                panoW = 1280,
                panoH = 720,
                objectIds = listOf("t1"),
                gridWidth = 4,
                gridHeight = 4,
            )
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_2",
                displayName = "ReadyIsland",
                updatedAt = "2025-12-07T01:00:00Z",
                panoW = 1600,
                panoH = 900,
                objectIds = listOf("t2a", "t2b"),
                gridWidth = 6,
                gridHeight = 6,
            )
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_imported",
                displayName = "ImportedIsland",
                updatedAt = "2025-12-06T12:00:00Z",
                panoW = 1024,
                panoH = 768,
                objectIds = listOf("t3"),
                gridWidth = 5,
                gridHeight = 5,
            )

            // isle_2 磁盘上已存在静态 phase="ready", updated_at_ms=65000 快照；isle_1 只有更旧快照；isle_imported 无快照
            val live1 = File(repo.islandDirOrNull("isle_1"), IslandMapRepository.FILE_MINIMAP_STATE)
            live1.writeText(
                """{"island_id":"isle_1","pano_w":1280,"pano_h":720,"pano_updated_at":1000,"phase":"ready","status":"ready","updated_at_ms":50000}""",
                Charsets.UTF_8,
            )
            assertTrue(live1.setLastModified(1_700_000_010_000L))

            val live2 = File(repo.islandDirOrNull("isle_2"), IslandMapRepository.FILE_MINIMAP_STATE)
            live2.writeText(
                """{"island_id":"isle_2","pano_w":1600,"pano_h":900,"pano_updated_at":2000,"phase":"ready","status":"ready","updated_at_ms":65000}""",
                Charsets.UTF_8,
            )
            assertTrue(live2.setLastModified(1_700_000_030_000L))

            val (wmTs, wmMtime) = repo.readMaxMinimapWatermark()
            assertEquals(65000L, wmTs)
            assertEquals(1_700_000_030_000L, wmMtime)

            val vm = IslandMapViewModel(repository = repo, ioDispatcher = testDispatcher)
            advanceUntilIdle()

            // 1. 用户手动下拉切换回旧岛 isle_1，轮询不得被 isle_2 历史静态 ready 快照劫持弹回
            vm.selectIsland("isle_1")
            advanceUntilIdle()
            assertEquals("isle_1", vm.uiState.value.selectedIslandId)
            vm.pollOnce("isle_1")
            advanceUntilIdle()
            assertEquals("isle_1", vm.uiState.value.selectedIslandId)
            assertEquals("OlderIsland", vm.uiState.value.meta?.displayName)

            // 2. 用户导入/切换至无 minimap_state.json 的离线岛 isle_imported，轮询同样不得被劫持
            vm.refreshIslands(preferredIslandId = "isle_imported")
            advanceUntilIdle()
            assertEquals("isle_imported", vm.uiState.value.selectedIslandId)
            vm.pollOnce("isle_imported")
            advanceUntilIdle()
            assertEquals("isle_imported", vm.uiState.value.selectedIslandId)
            assertEquals("ImportedIsland", vm.uiState.value.meta?.displayName)

            // 3. 当 C++ Agent 在选岛之后真正写出更新快照 (updated_at_ms=70000 > 65000)，pollOnce 正常自动跟随切至 isle_2
            live2.writeText(
                """{"island_id":"isle_2","pano_w":1600,"pano_h":900,"pano_updated_at":2000,"phase":"running","status":"running","updated_at_ms":70000}""",
                Charsets.UTF_8,
            )
            assertTrue(live2.setLastModified(1_700_000_035_000L))
            vm.pollOnce("isle_imported")
            advanceUntilIdle()
            assertEquals("isle_2", vm.uiState.value.selectedIslandId)
            assertEquals("ReadyIsland", vm.uiState.value.meta?.displayName)
        }

    @Test
    fun `MapFilterConstants exposes all normalized navigation task tags and zone scope persists`() =
        runTest(testDispatcher) {
            val expectedTags = setOf(
                "woodcutting",
                "coastal_fishing",
                "river_fishing",
                "bazaar_fishing",
                "coastal_pickup",
                "bug_catch",
                "tongs",
                "npc_chat",
                "auto_navigate",
            )
            assertEquals(expectedTags, MapFilterConstants.ALL_NAVIGATION_TASK_TAGS.toSet())
            assertTrue(MapFilterConstants.TASK_ALL in MapFilterConstants.KNOWN_ZONE_TASK_TAGS)

            val piRoot = tempFolder.newFolder("pi_zone_tags")
            val repo = IslandMapRepository(piRoot)
            writeMinimalIsland(
                piRoot = piRoot,
                islandId = "isle_tags",
                displayName = "Tags",
                updatedAt = "2025-12-07T00:00:00Z",
                panoW = 640,
                panoH = 480,
                objectIds = listOf("tree_1"),
                gridWidth = 8,
                gridHeight = 8,
            )
            val vm = IslandMapViewModel(repository = repo, ioDispatcher = testDispatcher)
            advanceUntilIdle()
            vm.addIncludeZone(0f, 0f, 5f, 5f, "River Zone")
            advanceUntilIdle()
            val zoneId = vm.uiState.value.overrides.includeZones.single().id

            vm.setZoneTaskScope(isInclude = true, zoneId = zoneId, tasks = listOf(MapFilterConstants.TASK_RIVER_FISHING))
            advanceUntilIdle()
            assertEquals(
                listOf("river_fishing"),
                repo.loadOverrides("isle_tags").includeZones.single().tasks,
            )

            vm.setZoneTaskScope(isInclude = true, zoneId = zoneId, tasks = listOf(MapFilterConstants.TASK_TONGS))
            advanceUntilIdle()
            assertEquals(
                listOf("tongs"),
                repo.loadOverrides("isle_tags").includeZones.single().tasks,
            )
        }

    private fun writeMinimalIsland(
        piRoot: File,
        islandId: String,
        displayName: String,
        updatedAt: String,
        panoW: Int,
        panoH: Int,
        objectIds: List<String>,
        gridWidth: Int,
        gridHeight: Int,
        useSphericalUnwarp: Boolean = false,
    ) {
        val dir = File(IslandMapRepository.islandsRoot(piRoot), islandId).apply { mkdirs() }
        File(dir, IslandMapRepository.FILE_PANO_META).writeText(
            """
            {
              "island_id": "$islandId",
              "display_name": "$displayName",
              "tile_size_px": 32.0,
              "grid_w": $gridWidth,
              "grid_h": $gridHeight,
              "pano_w": $panoW,
              "pano_h": $panoH,
              "use_spherical_unwarp": $useSphericalUnwarp,
              "updated_at": "$updatedAt"
            }
            """.trimIndent(),
            Charsets.UTF_8,
        )
        val objectsJson = objectIds.mapIndexed { idx, id ->
            """{"id":"$id","species":"fruit","has_fruit_now":true,"x":${idx + 1}.0,"y":2.0}"""
        }.joinToString(prefix = "[", postfix = "]")
        File(dir, IslandMapRepository.FILE_OBJECTS).writeText(objectsJson, Charsets.UTF_8)
        val cells = ByteArray(gridWidth * gridHeight)
        val header = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN)
            .put("PMGD".toByteArray(Charsets.US_ASCII))
            .putShort(1)
            .putShort(0)
            .putInt(gridWidth)
            .putInt(gridHeight)
            .putFloat(32f)
            .putInt(cells.size)
            .array()
        File(dir, IslandMapRepository.FILE_GRID_BIN).writeBytes(header + cells)
    }
}
