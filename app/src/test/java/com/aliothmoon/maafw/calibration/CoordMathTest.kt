package com.aliothmoon.maafw.calibration

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

class CoordMathTest {

    private val resolutions = listOf(
        1280 to 720,
        1920 to 1080,
        2400 to 1080,
        2712 to 1220,
        2780 to 1264,
        3200 to 1440,
    )

    private val insetCases = listOf(
        SafeInsetsPx(0, 0, 0, 0),
        SafeInsetsPx(96, 0, 0, 48),
        SafeInsetsPx(112, 24, 64, 52),
    )

    @Test
    fun `点位正反换算在全分辨率与全锚点下误差不超过1px`() {
        for ((w, h) in resolutions) {
            for (insets in insetCases) {
                val samples = listOf(
                    PixelPoint(0, 0),
                    PixelPoint(w / 2, h / 2),
                    PixelPoint(w - 1, h - 1),
                    PixelPoint(insets.left + 123, insets.top + 87),
                    PixelPoint((w * 0.85).toInt(), (h * 0.78).toInt()),
                )
                for (anchor in Anchor.entries) {
                    for (pt in samples) {
                        val spec = CoordMath.pixelToPoint(pt.x.toDouble(), pt.y.toDouble(), anchor, w, h, insets)
                        val roundTrip = CoordMath.pointToPixel(spec, w, h, insets)
                        assertTrue(
                            "w=$w h=$h insets=$insets anchor=$anchor pt=$pt -> $spec -> $roundTrip",
                            abs(roundTrip.x - pt.x) <= 1 && abs(roundTrip.y - pt.y) <= 1,
                        )
                    }
                }
            }
        }
    }

    @Test
    fun `ROI正反换算在全分辨率与全锚点下误差不超过1px`() {
        for ((w, h) in resolutions) {
            for (insets in insetCases) {
                val samples = listOf(
                    PixelRect(0, 0, 200, 120),
                    PixelRect(w / 4, h / 4, w / 2, h / 2),
                    PixelRect(w - 300, h - 220, 280, 200),
                    PixelRect(insets.left + 32, insets.top + 40, 412, 195),
                )
                for (anchor in Anchor.entries) {
                    for (rect in samples) {
                        val spec = CoordMath.pixelToRoi(rect, anchor, w, h, insets)
                        val roundTrip = CoordMath.roiToPixel(spec, w, h, insets)
                        assertTrue(
                            "w=$w h=$h insets=$insets anchor=$anchor rect=$rect -> $spec -> $roundTrip",
                            abs(roundTrip.x - rect.x) <= 1 &&
                                abs(roundTrip.y - rect.y) <= 1 &&
                                abs(roundTrip.w - rect.w) <= 1 &&
                                abs(roundTrip.h - rect.h) <= 1,
                        )
                    }
                }
            }
        }
    }

    @Test
    fun `1280x720零安全区精确对齐基准像素`() {
        val cast = PointSpec(anchor = "bottom_right", dx = -125.0, dy = -48.0)
        assertEquals(PixelPoint(1155, 672), CoordMath.pointToPixel(cast, 1280, 720))

        val bite = RoiSpec(anchor = "center", x = -560.0, y = -320.0, w = 1120.0, h = 620.0)
        assertEquals(PixelRect(80, 40, 1120, 620), CoordMath.roiToPixel(bite, 1280, 720))
    }

    @Test
    fun `超界坐标裁剪至画面边界`() {
        val outPt = PointSpec(anchor = "top_left", dx = -500.0, dy = 2000.0)
        assertEquals(PixelPoint(0, 720), CoordMath.pointToPixel(outPt, 1280, 720))

        val outRoi = RoiSpec(anchor = "bottom_right", x = -100.0, y = -100.0, w = 500.0, h = 500.0)
        assertEquals(PixelRect(1180, 620, 100, 100), CoordMath.roiToPixel(outRoi, 1280, 720))
    }

    private val contractPoints: Map<String, PointSpec> = mapOf(
        // 原有 6 个点位（#5）
        "cast_button" to PointSpec("bottom_right", -144.0, -174.0),
        "eat_button" to PointSpec("bottom_right", -115.0, -463.0),
        "dialogue_continue" to PointSpec("bottom_center", 0.0, -100.0),
        "tool_wheel" to PointSpec("bottom_right", -115.0, -360.0),
        "wheel_rod" to PointSpec("top_right", -242.0, 63.0),
        "overeat_cancel" to PointSpec("center_right", -482.0, 130.0),
        // 新增 12 个点位（#19）
        "joystick_center" to PointSpec("bottom_left", 266.0, -197.0),
        "camera_drag_center" to PointSpec("center_right", -620.0, -70.0),
        "interact_button" to PointSpec("center_right", -482.0, 60.0),
        "jump_button" to PointSpec("bottom_right", -288.0, -309.0),
        "sprint_button" to PointSpec("bottom_right", -318.0, -133.0),
        "phone_button" to PointSpec("top_left", 62.0, 34.0),
        "close_button" to PointSpec("top_right", -68.0, 46.0),
        "title_start_button" to PointSpec("bottom_center", 0.0, -130.0),
        "reward_dismiss" to PointSpec("bottom_center", 0.0, -45.0),
        "rhythm_key_a" to PointSpec("bottom_center", -180.0, -110.0),
        "rhythm_key_w" to PointSpec("bottom_center", 0.0, -110.0),
        "rhythm_key_d" to PointSpec("bottom_center", 180.0, -110.0),
    )

    private val contractRois: Map<String, RoiSpec> = mapOf(
        // 原有 17 个 ROI（#5）
        "bite_search" to RoiSpec("center", -560.0, -320.0, 1120.0, 620.0),
        "red_line" to RoiSpec("center", -560.0, -260.0, 1120.0, 480.0),
        "fish_detect" to RoiSpec("center", -608.0, -268.0, 1216.0, 493.0),
        "rod_action" to RoiSpec("bottom_right", -172.0, -416.0, 114.0, 112.0),
        "hunger_zero" to RoiSpec("bottom_right", -202.0, -486.0, 46.0, 46.0),
        "food_slot" to RoiSpec("bottom_right", -162.0, -510.0, 94.0, 94.0),
        "low_stamina_strip" to RoiSpec("top_center", -55.0, 168.0, 110.0, 34.0),
        "low_stamina_toast" to RoiSpec("top_center", -260.0, 148.0, 520.0, 74.0),
        "center_toast" to RoiSpec("top_center", -380.0, 110.0, 760.0, 250.0),
        "bubble_interior" to RoiSpec("bottom_center", -280.0, -185.0, 560.0, 145.0),
        "bubble_quote" to RoiSpec("bottom_center", 286.0, -240.0, 68.0, 50.0),
        "dialogue_choice" to RoiSpec("center_right", -630.0, -280.0, 560.0, 500.0),
        "dialogue_dots" to RoiSpec("bottom_center", -35.0, -58.0, 70.0, 33.0),
        "dialogue_arrow" to RoiSpec("bottom_center", -25.0, -38.0, 50.0, 36.0),
        "dialogue_text" to RoiSpec("bottom_center", -315.0, -200.0, 625.0, 145.0),
        "catch_toast" to RoiSpec("center_left", 55.0, 20.0, 220.0, 68.0),
        "overeat_choice" to RoiSpec("center_right", -630.0, -100.0, 560.0, 280.0),
        // 新增 16 个 ROI（#19）
        "title_btn" to RoiSpec("bottom_center", -160.0, -175.0, 320.0, 95.0),
        "top_right_hud" to RoiSpec("top_right", -420.0, 0.0, 420.0, 120.0),
        "phone_dock" to RoiSpec("bottom_left", 100.0, -155.0, 470.0, 140.0),
        "phone_apps" to RoiSpec("top_left", 90.0, 140.0, 505.0, 450.0),
        "center_dialog" to RoiSpec("center", -320.0, -180.0, 640.0, 380.0),
        "reward_prompt" to RoiSpec("bottom_center", -220.0, -160.0, 440.0, 150.0),
        "reward_title" to RoiSpec("top_center", -160.0, 110.0, 320.0, 95.0),
        "close_x" to RoiSpec("top_right", -130.0, 0.0, 130.0, 100.0),
        "catch_search" to RoiSpec("center", -400.0, -260.0, 800.0, 460.0),
        "pickup_prompt" to RoiSpec("center_right", -630.0, -120.0, 500.0, 320.0),
        "item_tag" to RoiSpec("center", -320.0, -210.0, 640.0, 410.0),
        "jump_prompt" to RoiSpec("bottom_right", -356.0, -377.0, 136.0, 136.0),
        "cook_skip" to RoiSpec("top_right", -200.0, 10.0, 180.0, 80.0),
        "rhythm_banner" to RoiSpec("top_center", -140.0, 176.0, 280.0, 58.0),
        "rhythm_host" to RoiSpec("center", -70.0, -30.0, 140.0, 180.0),
        "beacon_search" to RoiSpec("center", -620.0, -320.0, 1240.0, 610.0),
    )

    @Test
    fun `槽位目录完整覆盖契约18个点位与33个ROI及默认锚点与模板路径`() {
        assertEquals(18, CalibrationCatalog.pointSlots.size)
        assertEquals(33, CalibrationCatalog.roiSlots.size)
        assertEquals(51, CalibrationCatalog.allSlots.size)
        assertEquals(contractPoints.keys, CalibrationCatalog.pointSlots.map { it.key }.toSet())
        assertEquals(contractRois.keys, CalibrationCatalog.roiSlots.map { it.key }.toSet())

        for (slot in CalibrationCatalog.pointSlots) {
            assertEquals("point anchor mismatch: ${slot.key}", contractPoints.getValue(slot.key).anchor, slot.defaultAnchor.wire)
        }
        val roiByKey = CalibrationCatalog.roiSlots.associateBy { it.key }
        for (slot in CalibrationCatalog.roiSlots) {
            assertEquals("roi anchor mismatch: ${slot.key}", contractRois.getValue(slot.key).anchor, slot.defaultAnchor.wire)
            if (slot.defaultTemplateRelPath.isNotEmpty()) {
                assertTrue(
                    "invalid template path for ${slot.key}: ${slot.defaultTemplateRelPath}",
                    slot.defaultTemplateRelPath.endsWith(".png") && !slot.defaultTemplateRelPath.contains(".."),
                )
            }
        }
        assertEquals("ui/close_x.png", roiByKey.getValue("close_x").defaultTemplateRelPath)
        assertEquals("exploration/tongs_catch_icon.png", roiByKey.getValue("catch_search").defaultTemplateRelPath)
        assertEquals("exploration/pickup_text.png", roiByKey.getValue("pickup_prompt").defaultTemplateRelPath)
        assertEquals("exploration/cook_skip_icon.png", roiByKey.getValue("cook_skip").defaultTemplateRelPath)
        assertEquals("rhythm/banner_play.png", roiByKey.getValue("rhythm_banner").defaultTemplateRelPath)
        assertEquals("rhythm/host_idle_1.png", roiByKey.getValue("rhythm_host").defaultTemplateRelPath)
        assertEquals("nav/beacon_bullseye.png", roiByKey.getValue("beacon_search").defaultTemplateRelPath)
    }

    @Test
    fun `全部18点位与33ROI在1280x720与2780x1264安全区下正反换算误差不超过1px且无越界`() {
        val targets = listOf(
            Triple(1280, 720, SafeInsetsPx(0, 0, 0, 0)),
            Triple(2780, 1264, SafeInsetsPx(left = 96, top = 0, right = 0, bottom = 48)),
        )
        for ((w, h, insets) in targets) {
            val scale = CoordMath.scaleOf(w, h, insets)

            for ((key, spec) in contractPoints) {
                val anchor = Anchor.fromWire(spec.anchor)
                val (ax, ay) = CoordMath.anchorOrigin(anchor, w, h, insets)
                val rawX = ax + spec.dx * scale
                val rawY = ay + spec.dy * scale
                assertTrue(
                    "point out of bounds key=$key frame=${w}x${h} raw=($rawX,$rawY)",
                    rawX in 0.0..w.toDouble() && rawY in 0.0..h.toDouble(),
                )
                val px = CoordMath.pointToPixel(spec, w, h, insets)
                assertTrue("point pixel out of bounds key=$key px=$px", px.x in 0..w && px.y in 0..h)
                val backSpec = CoordMath.pixelToPoint(px.x.toDouble(), px.y.toDouble(), anchor, w, h, insets)
                val roundTrip = CoordMath.pointToPixel(backSpec, w, h, insets)
                assertTrue(
                    "point roundTrip error > 1px key=$key frame=${w}x${h} px=$px -> $backSpec -> $roundTrip",
                    abs(roundTrip.x - px.x) <= 1 && abs(roundTrip.y - px.y) <= 1,
                )
            }

            for ((key, spec) in contractRois) {
                val anchor = Anchor.fromWire(spec.anchor)
                val (ax, ay) = CoordMath.anchorOrigin(anchor, w, h, insets)
                val rawX1 = ax + spec.x * scale
                val rawY1 = ay + spec.y * scale
                val rawX2 = ax + (spec.x + spec.w) * scale
                val rawY2 = ay + (spec.y + spec.h) * scale
                assertTrue(
                    "roi out of bounds key=$key frame=${w}x${h} raw=[$rawX1,$rawY1..$rawX2,$rawY2]",
                    rawX1 in 0.0..w.toDouble() &&
                        rawY1 in 0.0..h.toDouble() &&
                        rawX2 in rawX1..w.toDouble() &&
                        rawY2 in rawY1..h.toDouble(),
                )
                val rect = CoordMath.roiToPixel(spec, w, h, insets)
                assertTrue(
                    "roi pixel out of bounds key=$key rect=$rect",
                    rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0 &&
                        rect.x + rect.w <= w && rect.y + rect.h <= h,
                )
                val backSpec = CoordMath.pixelToRoi(rect, anchor, w, h, insets)
                val roundTrip = CoordMath.roiToPixel(backSpec, w, h, insets)
                assertTrue(
                    "roi roundTrip error > 1px key=$key frame=${w}x${h} rect=$rect -> $backSpec -> $roundTrip",
                    abs(roundTrip.x - rect.x) <= 1 &&
                        abs(roundTrip.y - rect.y) <= 1 &&
                        abs(roundTrip.w - rect.w) <= 1 &&
                        abs(roundTrip.h - rect.h) <= 1,
                )
            }
        }
    }
}
