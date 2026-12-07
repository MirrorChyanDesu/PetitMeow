package com.aliothmoon.maafw.calibration

import android.graphics.Bitmap
import androidx.annotation.StringRes
import com.aliothmoon.maafw.R
import com.aliothmoon.maafw.project.ZipSafety
import com.aliothmoon.maafw.runner.PetitAgentEnv
import kotlinx.serialization.ExperimentalSerializationApi
import kotlinx.serialization.json.Json
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream

enum class SlotKind {
    POINT,
    ROI,
}

enum class SlotModule(@param:StringRes val labelRes: Int) {
    COMMON(R.string.cal_mod_common),
    FISHING(R.string.cal_mod_fishing),
    FOOD(R.string.cal_mod_food),
    DIALOGUE(R.string.cal_mod_dialogue),
    STARTUP(R.string.cal_mod_startup),
    DAILY(R.string.cal_mod_daily),
    MOVEMENT(R.string.cal_mod_movement),
    EXPLORATION(R.string.cal_mod_exploration),
    RHYTHM(R.string.cal_mod_rhythm),
    NAVIGATION(R.string.cal_mod_navigation),
}

data class CalibrationSlot(
    val key: String,
    val kind: SlotKind,
    val module: SlotModule,
    @param:StringRes val labelRes: Int,
    val defaultAnchor: Anchor,
    val defaultTemplateRelPath: String = "",
)

/**
 * 共享接口契约 v0.2（#5 + #19）定义的全部 18 个 points 槽位与 33 个 rois 槽位目录。
 */
object CalibrationCatalog {

    val pointSlots: List<CalibrationSlot> = listOf(
        CalibrationSlot("cast_button", SlotKind.POINT, SlotModule.FISHING, R.string.cal_pt_cast_button, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("eat_button", SlotKind.POINT, SlotModule.FOOD, R.string.cal_pt_eat_button, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("dialogue_continue", SlotKind.POINT, SlotModule.DIALOGUE, R.string.cal_pt_dialogue_continue, Anchor.BOTTOM_CENTER),
        CalibrationSlot("tool_wheel", SlotKind.POINT, SlotModule.COMMON, R.string.cal_pt_tool_wheel, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("wheel_rod", SlotKind.POINT, SlotModule.FISHING, R.string.cal_pt_wheel_rod, Anchor.TOP_RIGHT),
        CalibrationSlot("overeat_cancel", SlotKind.POINT, SlotModule.FOOD, R.string.cal_pt_overeat_cancel, Anchor.CENTER_RIGHT),
        // 契约 #19 新增 12 个点位
        CalibrationSlot("joystick_center", SlotKind.POINT, SlotModule.MOVEMENT, R.string.cal_pt_joystick_center, Anchor.BOTTOM_LEFT),
        CalibrationSlot("camera_drag_center", SlotKind.POINT, SlotModule.MOVEMENT, R.string.cal_pt_camera_drag_center, Anchor.CENTER_RIGHT),
        CalibrationSlot("interact_button", SlotKind.POINT, SlotModule.EXPLORATION, R.string.cal_pt_interact_button, Anchor.CENTER_RIGHT),
        CalibrationSlot("jump_button", SlotKind.POINT, SlotModule.MOVEMENT, R.string.cal_pt_jump_button, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("sprint_button", SlotKind.POINT, SlotModule.MOVEMENT, R.string.cal_pt_sprint_button, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("phone_button", SlotKind.POINT, SlotModule.COMMON, R.string.cal_pt_phone_button, Anchor.TOP_LEFT),
        CalibrationSlot("close_button", SlotKind.POINT, SlotModule.COMMON, R.string.cal_pt_close_button, Anchor.TOP_RIGHT),
        CalibrationSlot("title_start_button", SlotKind.POINT, SlotModule.STARTUP, R.string.cal_pt_title_start_button, Anchor.BOTTOM_CENTER),
        CalibrationSlot("reward_dismiss", SlotKind.POINT, SlotModule.DAILY, R.string.cal_pt_reward_dismiss, Anchor.BOTTOM_CENTER),
        CalibrationSlot("rhythm_key_a", SlotKind.POINT, SlotModule.RHYTHM, R.string.cal_pt_rhythm_key_a, Anchor.BOTTOM_CENTER),
        CalibrationSlot("rhythm_key_w", SlotKind.POINT, SlotModule.RHYTHM, R.string.cal_pt_rhythm_key_w, Anchor.BOTTOM_CENTER),
        CalibrationSlot("rhythm_key_d", SlotKind.POINT, SlotModule.RHYTHM, R.string.cal_pt_rhythm_key_d, Anchor.BOTTOM_CENTER),
    )

    val roiSlots: List<CalibrationSlot> = listOf(
        CalibrationSlot("bite_search", SlotKind.ROI, SlotModule.FISHING, R.string.cal_roi_bite_search, Anchor.CENTER, "fishing/bite_mark.png"),
        CalibrationSlot("red_line", SlotKind.ROI, SlotModule.FISHING, R.string.cal_roi_red_line, Anchor.CENTER, "fishing/red_line.png"),
        CalibrationSlot("fish_detect", SlotKind.ROI, SlotModule.FISHING, R.string.cal_roi_fish_detect, Anchor.CENTER, "fishing/fish_shadow.png"),
        CalibrationSlot("rod_action", SlotKind.ROI, SlotModule.FISHING, R.string.cal_roi_rod_action, Anchor.BOTTOM_RIGHT, "fishing/rod_action.png"),
        CalibrationSlot("catch_toast", SlotKind.ROI, SlotModule.FISHING, R.string.cal_roi_catch_toast, Anchor.CENTER_LEFT, "fishing/catch_toast.png"),
        CalibrationSlot("hunger_zero", SlotKind.ROI, SlotModule.FOOD, R.string.cal_roi_hunger_zero, Anchor.BOTTOM_RIGHT, "ui/hunger_zero.png"),
        CalibrationSlot("food_slot", SlotKind.ROI, SlotModule.FOOD, R.string.cal_roi_food_slot, Anchor.BOTTOM_RIGHT, "ui/food_slot.png"),
        CalibrationSlot("low_stamina_strip", SlotKind.ROI, SlotModule.FOOD, R.string.cal_roi_low_stamina_strip, Anchor.TOP_CENTER, "ui/low_stamina_strip.png"),
        CalibrationSlot("low_stamina_toast", SlotKind.ROI, SlotModule.FOOD, R.string.cal_roi_low_stamina_toast, Anchor.TOP_CENTER, "ui/low_stamina_toast.png"),
        CalibrationSlot("overeat_choice", SlotKind.ROI, SlotModule.FOOD, R.string.cal_roi_overeat_choice, Anchor.CENTER_RIGHT, "ui/overeat_choice.png"),
        CalibrationSlot("center_toast", SlotKind.ROI, SlotModule.COMMON, R.string.cal_roi_center_toast, Anchor.TOP_CENTER, "ui/center_toast.png"),
        CalibrationSlot("bubble_interior", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_bubble_interior, Anchor.BOTTOM_CENTER, "dialogue/bubble_interior.png"),
        CalibrationSlot("bubble_quote", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_bubble_quote, Anchor.BOTTOM_CENTER, "dialogue/bubble_quote.png"),
        CalibrationSlot("dialogue_choice", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_dialogue_choice, Anchor.CENTER_RIGHT, "dialogue/choice_icon.png"),
        CalibrationSlot("dialogue_dots", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_dialogue_dots, Anchor.BOTTOM_CENTER, "dialogue/dots.png"),
        CalibrationSlot("dialogue_arrow", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_dialogue_arrow, Anchor.BOTTOM_CENTER, "dialogue/arrow.png"),
        CalibrationSlot("dialogue_text", SlotKind.ROI, SlotModule.DIALOGUE, R.string.cal_roi_dialogue_text, Anchor.BOTTOM_CENTER, "dialogue/text_box.png"),
        // 契约 #19 新增 16 个 ROI（涉及模板裁剪的绑定 overrides/images/<rel> 默认路径）
        CalibrationSlot("title_btn", SlotKind.ROI, SlotModule.STARTUP, R.string.cal_roi_title_btn, Anchor.BOTTOM_CENTER),
        CalibrationSlot("top_right_hud", SlotKind.ROI, SlotModule.STARTUP, R.string.cal_roi_top_right_hud, Anchor.TOP_RIGHT),
        CalibrationSlot("phone_dock", SlotKind.ROI, SlotModule.DAILY, R.string.cal_roi_phone_dock, Anchor.BOTTOM_LEFT),
        CalibrationSlot("phone_apps", SlotKind.ROI, SlotModule.DAILY, R.string.cal_roi_phone_apps, Anchor.TOP_LEFT, "ui/phone_mail.png"),
        CalibrationSlot("center_dialog", SlotKind.ROI, SlotModule.COMMON, R.string.cal_roi_center_dialog, Anchor.CENTER),
        CalibrationSlot("reward_prompt", SlotKind.ROI, SlotModule.DAILY, R.string.cal_roi_reward_prompt, Anchor.BOTTOM_CENTER, "exploration/cook_reward_continue.png"),
        CalibrationSlot("reward_title", SlotKind.ROI, SlotModule.DAILY, R.string.cal_roi_reward_title, Anchor.TOP_CENTER, "exploration/cook_reward_title.png"),
        CalibrationSlot("close_x", SlotKind.ROI, SlotModule.COMMON, R.string.cal_roi_close_x, Anchor.TOP_RIGHT, "ui/close_x.png"),
        CalibrationSlot("catch_search", SlotKind.ROI, SlotModule.EXPLORATION, R.string.cal_roi_catch_search, Anchor.CENTER, "exploration/tongs_catch_icon.png"),
        CalibrationSlot("pickup_prompt", SlotKind.ROI, SlotModule.EXPLORATION, R.string.cal_roi_pickup_prompt, Anchor.CENTER_RIGHT, "exploration/pickup_text.png"),
        CalibrationSlot("item_tag", SlotKind.ROI, SlotModule.EXPLORATION, R.string.cal_roi_item_tag, Anchor.CENTER),
        CalibrationSlot("jump_prompt", SlotKind.ROI, SlotModule.MOVEMENT, R.string.cal_roi_jump_prompt, Anchor.BOTTOM_RIGHT),
        CalibrationSlot("cook_skip", SlotKind.ROI, SlotModule.EXPLORATION, R.string.cal_roi_cook_skip, Anchor.TOP_RIGHT, "exploration/cook_skip_icon.png"),
        CalibrationSlot("rhythm_banner", SlotKind.ROI, SlotModule.RHYTHM, R.string.cal_roi_rhythm_banner, Anchor.TOP_CENTER, "rhythm/banner_play.png"),
        CalibrationSlot("rhythm_host", SlotKind.ROI, SlotModule.RHYTHM, R.string.cal_roi_rhythm_host, Anchor.CENTER, "rhythm/host_idle_1.png"),
        CalibrationSlot("beacon_search", SlotKind.ROI, SlotModule.NAVIGATION, R.string.cal_roi_beacon_search, Anchor.CENTER, "nav/beacon_bullseye.png"),
    )

    val allSlots: List<CalibrationSlot> = pointSlots + roiSlots
}

/**
 * 校准 Profile、模板裁剪 PNG 与校准包 `.zip` 离线持久化（全部落在 `<piRoot>/overrides/` 下）。
 */
object CalibrationStorage {

    @OptIn(ExperimentalSerializationApi::class)
    private val json = Json {
        prettyPrint = true
        encodeDefaults = true
        ignoreUnknownKeys = true
        allowComments = true
        allowTrailingComma = true
    }

    fun profileFile(piRoot: File, width: Int, height: Int): File =
        File(File(PetitAgentEnv.overridesDir(piRoot), "profiles"), "${width}x${height}.json")

    fun imagesDir(piRoot: File): File =
        File(PetitAgentEnv.overridesDir(piRoot), "images")

    /**
     * 按优先级加载 Profile：
     * 1. `<piRoot>/overrides/profiles/<w>x<h>.json`
     * 2. `<piRoot>/overrides/profiles/default.json`
     * 3. `<piRoot>/resource/presets/default_anchors.json`
     * 4. 空默认 Profile
     */
    fun loadProfile(piRoot: File, width: Int, height: Int): CalibrationProfile {
        val candidates = listOf(
            profileFile(piRoot, width, height),
            File(File(PetitAgentEnv.overridesDir(piRoot), "profiles"), "default.json"),
            File(piRoot, "resource/presets/default_anchors.json"),
        )
        for (file in candidates) {
            if (file.isFile) {
                val parsed = runCatching {
                    json.decodeFromString<CalibrationProfile>(file.readText(Charsets.UTF_8))
                }.getOrNull()
                if (parsed != null) return parsed
            }
        }
        return CalibrationProfile(name = "${width}x${height}")
    }

    /** 原子写入 `<piRoot>/overrides/profiles/<w>x<h>.json` */
    @Throws(IOException::class)
    fun saveProfile(
        piRoot: File,
        width: Int,
        height: Int,
        profile: CalibrationProfile,
    ): File {
        val target = profileFile(piRoot, width, height)
        target.parentFile?.mkdirs()
        val named = profile.copy(
            schemaVersion = 1,
            name = "${width}x${height}",
            refHeight = CoordMath.REF_HEIGHT,
            scalingMode = "MatchHeight",
        )
        val encoded = json.encodeToString(CalibrationProfile.serializer(), named)
        val tmp = File(target.parentFile, "${target.name}.tmp")
        tmp.writeText(encoded + "\n", Charsets.UTF_8)
        if (!tmp.renameTo(target)) {
            target.writeText(encoded + "\n", Charsets.UTF_8)
            tmp.delete()
        }
        return target
    }

    /** 裁剪当前帧指定 ROI 并保存为 PNG 到 `<piRoot>/overrides/images/<relPath>`（带路径穿越校验） */
    @Throws(IOException::class)
    fun saveCroppedTemplate(
        piRoot: File,
        source: Bitmap,
        rect: PixelRect,
        relPath: String,
    ): File {
        val safeRel = relPath.trim().let { if (it.endsWith(".png", ignoreCase = true)) it else "$it.png" }
        val baseImages = imagesDir(piRoot).apply { mkdirs() }
        val target = ZipSafety.resolveSafeTarget(baseImages, safeRel)
        val x = rect.x.coerceIn(0, (source.width - 1).coerceAtLeast(0))
        val y = rect.y.coerceIn(0, (source.height - 1).coerceAtLeast(0))
        val w = rect.w.coerceIn(1, (source.width - x).coerceAtLeast(1))
        val h = rect.h.coerceIn(1, (source.height - y).coerceAtLeast(1))
        val cropped = Bitmap.createBitmap(source, x, y, w, h)
        try {
            target.parentFile?.mkdirs()
            target.outputStream().use { out ->
                if (!cropped.compress(Bitmap.CompressFormat.PNG, 100, out)) {
                    throw IOException("Failed to encode PNG template: $safeRel")
                }
            }
        } finally {
            if (cropped !== source) cropped.recycle()
        }
        return target
    }

    /** 离线导出 `<piRoot>/overrides/` 为 `.zip` */
    @Throws(IOException::class)
    fun exportCalibrationZip(piRoot: File, output: OutputStream): Int {
        val dir = PetitAgentEnv.overridesDir(piRoot)
        if (!dir.isDirectory) return 0
        return ZipSafety.zipDirectory(dir, output)
    }

    /** 离线导入校准包 `.zip` 至 `<piRoot>/overrides/`（带 zip-slip 防护与暂存校验） */
    @Throws(IOException::class)
    fun importCalibrationZip(piRoot: File, input: InputStream): Int {
        val overrides = PetitAgentEnv.overridesDir(piRoot)
        val staging = File(piRoot, "overrides.import.${System.currentTimeMillis()}")
        try {
            val extracted = ZipSafety.extractSafely(
                input = input,
                destDir = staging,
                maxEntries = 2_000,
                maxTotalBytes = 128L * 1024L * 1024L,
            )
            if (extracted.isEmpty()) return 0
            // 兼容 zip 内顶层包了一层 overrides/ 目录
            val top = staging.listFiles().orEmpty().filterNot { it.name == "__MACOSX" }
            val sourceRoot = if (top.size == 1 && top[0].isDirectory && top[0].name == PetitAgentEnv.OVERRIDES_DIR_NAME) {
                top[0]
            } else {
                staging
            }
            overrides.mkdirs()
            var copied = 0
            sourceRoot.walkTopDown().filter { it.isFile }.forEach { src ->
                val rel = src.relativeTo(sourceRoot).invariantSeparatorsPath
                val dest = ZipSafety.resolveSafeTarget(overrides, rel)
                dest.parentFile?.mkdirs()
                src.copyTo(dest, overwrite = true)
                copied++
            }
            return copied
        } finally {
            staging.deleteRecursively()
        }
    }
}
