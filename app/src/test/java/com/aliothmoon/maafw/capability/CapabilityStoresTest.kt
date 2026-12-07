package com.aliothmoon.maafw.capability

import com.aliothmoon.maafw.calibration.PointSpec
import com.aliothmoon.maafw.calibration.RoiSpec
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class CapabilityStoresTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun `ConfigBackupManager rotates to max 20 backups and validates regex`() {
        val dir = tempFolder.newFolder("ai-backups")
        val manager = ConfigBackupManager(dir, maxBackups = 20)
        val created = mutableListOf<String>()
        for (i in 1..25) {
            val name = manager.backup("""{"seq":$i}""").getOrThrow()
            assertTrue("backup name must match strict regex: $name", manager.backupNameRegex.matches(name))
            // 调整 mtime 保证确定性轮转顺序
            File(dir, name).setLastModified(1_700_000_000_000L + i * 1_000L)
            created += name
        }

        val listed = manager.listBackups(50)
        assertEquals(20, listed.size)
        // 最老的 5 份应已自动清理，最新的 20 份保留
        assertEquals(created.last(), listed.first().name)
        assertFalse(File(dir, created.first()).exists())
        assertTrue(manager.readBackup(created.last()).getOrThrow().contains(""""seq":25"""))
    }

    @Test
    fun `ConfigBackupManager rejects traversal and malformed backup names`() {
        val dir = tempFolder.newFolder("ai-backups-sec")
        File(tempFolder.root, "secret.json").writeText("""{"secret":true}""")
        val manager = ConfigBackupManager(dir, maxBackups = 20)

        val badNames = listOf(
            "../secret.json",
            "..\\secret.json",
            "/etc/passwd",
            "sub/petitmeow-config-20261207-010203-abcdef.json",
            "petitmeow-config-20261207-010203-ABCDEF.json", // 大写 hex 非法
            "petitmeow-config-20261207-010203-abcde.json",  // 5 位 hex 非法
            "petitmeow-config-20261207-010203-abcdef.json\u0000.txt",
            "mxu-MaaPetit-20261207-010203-abcdef.json",
            "",
        )
        for (bad in badNames) {
            val res = manager.readBackup(bad)
            assertTrue("expected rejection for '$bad'", res.isFailure)
        }
    }

    @Test
    fun `SessionOverrideStore enforces 64-entry hard cap while allowing updates`() {
        val store = SessionOverrideStore()
        assertEquals(64, SessionOverrideStore.MAX_ENTRIES)

        for (i in 1..64) {
            val r = store.set("Node_$i", buildJsonObject { put("enabled", true) })
            assertTrue("entry $i should succeed", r.isSuccess)
        }
        assertEquals(64, store.getAll().size)

        // 更新已有键在满容时允许
        assertTrue(store.set("Node_1", buildJsonObject { put("enabled", false) }).isSuccess)
        assertEquals(64, store.getAll().size)

        // 新增第 65 条必须拒绝
        val overflow = store.set("Node_65", buildJsonObject { put("enabled", true) })
        assertTrue("65th entry must fail", overflow.isFailure)
        assertEquals(64, store.getAll().size)

        // 删除后释放 1 槽位
        assertTrue(store.delete("Node_64"))
        assertTrue(store.set("Node_65", buildJsonObject { put("enabled", true) }).isSuccess)
        assertEquals(64, store.getAll().size)

        store.clear()
        assertEquals(0, store.getAll().size)
    }

    @Test
    fun `RedeemCodeStore deduplicates against builtin and masks all summary outputs`() {
        val piRoot = tempFolder.newFolder("pi-redeem")
        val dataDir = File(piRoot, "resource/data").apply { mkdirs() }
        File(dataDir, "redeem_codes.json").writeText(
            """{"updated_at":"2026-12-04","codes":["XBGD1204","MWDX1204","xbgdMixed"]}""",
            Charsets.UTF_8,
        )
        val storeFile = File(tempFolder.root, "custom_codes.json")
        val store = RedeemCodeStore(storeFile) { piRoot }

        assertEquals(setOf("XBGD1204", "MWDX1204", "XBGDMIXED"), store.builtinCodesUpper())

        val addRes = store.addCodes(
            listOf(
                "xbgd1204",      // 与内置码大小写重复
                "CUSTOM998877",  // 新码
                "custom998877",  // 与同批自定义码重复
                "AB",            // 过短非法
                "NEWCODE55",     // 新码
            ),
        )
        assertEquals(2, addRes["added_count"]!!.jsonPrimitive.int)
        assertEquals(2, addRes["skipped_duplicates"]!!.jsonPrimitive.int)
        assertEquals(1, addRes["skipped_invalid"]!!.jsonPrimitive.int)
        assertEquals(2, addRes["total_custom"]!!.jsonPrimitive.int)
        assertEquals(3, addRes["total_builtin"]!!.jsonPrimitive.int)

        // 任何对外 JSON 摘要不得泄露完整明文码
        val serialized = addRes.toString() + store.list(true).toString()
        assertFalse(serialized.contains("CUSTOM998877"))
        assertFalse(serialized.contains("NEWCODE55"))
        assertFalse(serialized.contains("XBGD1204"))
        assertTrue(serialized.contains("CUST****"))
        assertTrue(serialized.contains("NEWC****"))
        assertTrue(serialized.contains("XBGD****"))

        assertEquals("CUSTOM998877,NEWCODE55", store.rawCustomCsv())

        val rmRes = store.removeCodes(listOf("custom998877"))
        assertEquals(1, rmRes["removed_count"]!!.jsonPrimitive.int)
        assertEquals("NEWCODE55", store.rawCustomCsv())

        val clearRes = store.clearCustom()
        assertEquals(1, clearRes["cleared_count"]!!.jsonPrimitive.int)
        assertEquals("", store.rawCustomCsv())
    }

    @Test
    fun `AnchorOverrideStore validates anchor enum, slot keys, and 720p bounds`() {
        val piRoot = tempFolder.newFolder("pi-anchors")
        val presetDir = File(piRoot, "resource/presets").apply { mkdirs() }
        File(presetDir, "default_anchors.json").writeText(
            """
            {
              "schema_version": 1,
              "points": {
                "cast_button": {"anchor": "bottom_right", "dx": -144.0, "dy": -174.0},
                "jump_button": {"anchor": "bottom_right", "dx": -288.0, "dy": -309.0}
              },
              "rois": {
                "pickup_prompt": {"anchor": "center_right", "x": -630.0, "y": -120.0, "w": 500.0, "h": 320.0}
              }
            }
            """.trimIndent(),
            Charsets.UTF_8,
        )
        val store = AnchorOverrideStore { piRoot }

        // 合法写入
        val ok = store.setOverrides(
            points = mapOf("cast_button" to PointSpec("bottom_right", -150.0, -180.0)),
            rois = mapOf("pickup_prompt" to RoiSpec("top_left", 650.0, 240.0, 500.0, 320.0)),
        )
        assertTrue(ok.isSuccess)
        val snap = store.getAll(1280, 720)
        assertEquals(18, snap["point_count"]!!.jsonPrimitive.int)
        assertEquals(33, snap["roi_count"]!!.jsonPrimitive.int)
        val effPx = snap["points"]!!.jsonObject["cast_button"]!!.jsonObject["effective_px"]!!.jsonArray
        assertEquals(1130, effPx[0].jsonPrimitive.int)
        assertEquals(540, effPx[1].jsonPrimitive.int)

        // 非法 Anchor 枚举必须拒绝（不静默回落 top_left）
        assertTrue(
            store.setOverrides(
                points = mapOf("cast_button" to PointSpec("invalid_corner", 10.0, 10.0)),
                rois = emptyMap(),
            ).isFailure,
        )
        // 未知键拒绝
        assertTrue(
            store.setOverrides(
                points = mapOf("nonexistent_btn" to PointSpec("top_left", 10.0, 10.0)),
                rois = emptyMap(),
            ).isFailure,
        )
        // 越出 720p 边界拒绝
        assertTrue(
            store.setOverrides(
                points = mapOf("cast_button" to PointSpec("bottom_right", 50.0, -10.0)),
                rois = emptyMap(),
            ).isFailure,
        )
        assertTrue(
            store.setOverrides(
                points = emptyMap(),
                rois = mapOf("pickup_prompt" to RoiSpec("top_left", 1000.0, 200.0, 400.0, 100.0)),
            ).isFailure,
        )
        // 非正宽高拒绝
        assertTrue(
            store.setOverrides(
                points = emptyMap(),
                rois = mapOf("pickup_prompt" to RoiSpec("top_left", 100.0, 100.0, 0.0, 50.0)),
            ).isFailure,
        )

        // 按模块重置 fishing 仅清 cast_button，保留 pickup_prompt
        val modReset = store.resetOverrides(keys = null, module = "fishing", resetAll = false).getOrThrow()
        assertEquals(0, modReset["remaining_override_points"]!!.jsonPrimitive.int)
        assertEquals(1, modReset["remaining_override_rois"]!!.jsonPrimitive.int)

        // 全量重置
        val allReset = store.resetOverrides(keys = null, module = null, resetAll = true).getOrThrow()
        assertEquals(0, allReset["remaining_override_rois"]!!.jsonPrimitive.int)
    }

    @Test
    fun `UidMasker isUidCornerBox filters bottom-right UID at 720p and 1080p only`() {
        // 720p 右下角 UID 区域 (x=1010..1280, y=675..720)
        assertTrue(UidMasker.isUidCornerBox("UID: 123456789", listOf(1060, 684, 180, 26), 1280, 720))
        assertTrue(UidMasker.isUidCornerBox("garbled", listOf(1040, 682, 120, 24), 1280, 720))
        // 1080p 等比映射 (1010*1.5=1515, 675*1.5=1012.5)
        assertTrue(UidMasker.isUidCornerBox("123456789", listOf(1580, 1025, 240, 38), 1920, 1080))
        // 显式 UID 标签在下半屏也过滤
        assertTrue(UidMasker.isUidCornerBox("UID:987654", listOf(900, 600, 120, 24), 1280, 720))

        // 正常游戏 HUD 按钮/胶囊不可误滤
        assertFalse(UidMasker.isUidCornerBox("Pickup", listOf(800, 320, 180, 40), 1280, 720))
        assertFalse(UidMasker.isUidCornerBox("Cast", listOf(1100, 510, 80, 80), 1280, 720))
        assertFalse(UidMasker.isUidCornerBox("12345", listOf(60, 30, 80, 24), 1280, 720))
        assertFalse(UidMasker.isUidCornerBox("Menu", listOf(1120, 40, 90, 40), 1280, 720))

        // 1080p UID 遮罩像素矩形校验
        assertEquals(listOf(1515, 1012, 405, 68), UidMasker.uidRectPx(1920, 1080))
    }

    @Test
    fun `OfflineOcrEngine builds valid 16x16 PNG and scrubs UID hits`() {
        val png = OfflineOcrEngine.buildSolidPng(16, 16)
        assertEquals(16 to 16, OfflineOcrEngine.readImageDimensions(png))

        val engine = OfflineOcrEngine(
            piRootProvider = { tempFolder.root },
            cacheDirProvider = { tempFolder.root },
            libraryLoader = { null },
        )
        val detailJson = """
            {
              "filtered": [
                {"text": "UID: 100234567", "score": 0.99, "box": [1050, 685, 190, 24]},
                {"text": "Claim XBGD1204", "score": 0.94567, "box": [520, 340, 140, 32]}
              ]
            }
        """.trimIndent()
        val hits = engine.parseAndFilterHits(detailJson, 1280, 720)
        assertEquals(1, hits.size)
        val text = hits[0]["text"]!!.jsonPrimitive.content
        assertFalse("redeem code must be scrubbed", text.contains("XBGD1204"))
        assertTrue(text.contains("[REDACTED_CODE]"))
    }

    @Test
    fun `PageLoopStore clamps values and persists round-trip`() {
        val file = File(tempFolder.root, "page_loops.json")
        val store = PageLoopStore(file)
        assertEquals(PageLoopSettings(), store.get("p1"))
        store.set("p1", PageLoopSettings(enabled = true, count = 1200, intervalSecs = -5, stopOnError = false))
        val loaded = store.get("p1")
        assertTrue(loaded.enabled)
        assertEquals(999, loaded.count)
        assertEquals(0, loaded.intervalSecs)
        assertFalse(loaded.stopOnError)
    }
}
