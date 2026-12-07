# Live Calibration Guide

[简体中文](../../zh/user/calibration-guide.md) · **English** | [Home](../../../README.en.md) · [User Manual](manual.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

Because mobile builds of `《星布谷地》` (Petit Planet CN client) run across varied aspect ratios (16:9 / 19.5:9 / 20:9 / 21:9), display cutouts (safe insets), and game updates, button and HUD positions can shift relative to the default `1280×720` baseline. PetitMeow includes a fully offline **live box-select & template-capture Calibration Mode**. All calibration results are stored under `<piRoot>/overrides/` and are preserved across APK upgrades and hot-imported resource packs.

> Starting in **v0.2.0**, the calibration catalog includes **18 point slots (`points`) + 33 ROI slots (`rois`) = 51 slots total**, filterable via category chips at the top of the calibration screen.

---

## 1. Entry Points & Capture Modes

Open **Calibration Mode** from either location:

- The **Calibration Mode** button inside the foreground floating-ball expanded panel (`OverlayPanel`)
- The **Live Calibration** entry on the app Home / Settings screen

Supports **3 capture modes** (screenshots are cached temporarily under local `cacheDir/calibration/` and never uploaded):

| Capture Mode | Best Used For |
| :--- | :--- |
| **Instant Capture** | Standard HUD elements (cast button, food slot, hunger `0`, virtual joystick, tool wheel, phone menu, dialogue bubble) |
| **3-Second Countdown** | Switching back to the game first to open a popup, the title screen `「开始游戏 / 进入游戏」 (Start / Enter Game)`, or a press-and-hold charge state |
| **5-Frame Burst (300ms interval)** | Transient states: golden bite icon `bite_icon`, red fishing line `red_line`, yellow tongs/bug icons, rhythm banners and host poses, three-dot wait wave `○ ○ ○`, left-side catch toast |

Inside the fullscreen landscape frozen canvas:

- **Category filter**: Tap the top filter chips (All / Fishing / Movement / Exploration / Daily / Startup / Rhythm, etc.) to quickly filter the 51 slots.
- **Burst frame picker**: Use the top thumbnail / frame-switch controls to pick the sharpest frame.
- **Canvas zoom & pan**: Pinch with two fingers to zoom, drag empty space with one finger to pan.
- **Point calibration (`Point`)**: Select a point slot and drag the crosshair to the button center.
- **Region calibration (`ROI`)**: Select an ROI slot and drag the four rectangle corners to fit the detection box.
- **Crop & save template PNG**: Select a template-bound ROI and tap **Crop & Save as Template** to write `<piRoot>/overrides/images/<rel>`, immediately taking precedence over the built-in template.

### 1.1 1-Frame 4-Corner Auto-Calibration (`AutoCornerCalibrator`)

On a frozen overworld HUD screenshot, tap the **4-Corner Auto-Calibrate** button in the calibration toolbar to run offline landmark matching across four corner anchors (top-left phone icon `phone_button`, top-right HUD cluster `close_button`, right tool/food column `tool_wheel`, and bottom-left virtual joystick `joystick_center`) and estimate aspect-ratio / safe-inset offsets in a single pass:

1. Capture a clean idle overworld frame (no blocking popups; standard HUD buttons visible) before triggering.
2. When finished, a **preview confirmation dialog** displays detected landmark confidence and proposed offsets; overrides are written **only after you confirm** (canceling leaves existing calibration untouched).
3. You can continue fine-tuning any individual point or ROI on the canvas before saving.

---

## 2. Coordinate Scaling Specification (`MatchHeight` 9-Grid Safe Area)

The default preset lives at [default_anchors.json](../../../resource/resource/presets/default_anchors.json) (18 points + 33 ROIs). User-saved calibration profiles are written to:

```text
<piRoot>/overrides/profiles/<width>x<height>.json   # Priority match for current physical frame resolution
<piRoot>/overrides/profiles/default.json            # Fallback profile
```

Conversion formulas (reference height `refHeight = 720.0`):

```text
safeRect = [left, top, width - left - right, height - top - bottom]
scale    = safeH / 720.0

Point (px) = clamp((ax + dx * scale, ay + dy * scale), [0, width] × [0, height])
ROI   (px) = clamp((ax + x  * scale, ay + y  * scale, w * scale, h * scale), [0, width] × [0, height])
```

- In background virtual-display mode, `PETIT_SAFE_INSETS = 0,0,0,0`.
- In foreground mode, the client automatically reads display cutouts (`DisplayCutout`) and system gesture-bar insets from `WindowMetrics`.
- Nine-grid anchor `(ax, ay)` values: `top_left`, `top_center`, `top_right`, `center_left`, `center`, `center_right`, `bottom_left`, `bottom_center`, `bottom_right` (all computed relative to `safeRect`).

---

## 3. Complete Slot Reference (`1280×720`, `safe_insets = 0` Defaults, Mobile Virtual-Display Measured)

### 3.1 Point Slots (`points`, 18 Total)

| # | Slot Key | Label (CN / EN) | Group | Default Anchor | Default `(dx, dy)` | `1280×720` Pixel | Calibration Notes |
| ---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | `cast_button` | 抛竿 / 主工具按钮 (Cast / Primary Tool) | Fishing | `bottom_right` | `(-144, -174)` | `(1136, 546)` | Center on the bottom-right large round primary tool/cast button (`184×184`); long-press turns into a single-finger bobber aiming joystick |
| 2 | `eat_button` | 快捷吃食按钮 (Quick Eat) | Eating | `bottom_right` | `(-115, -463)` | `(1165, 257)` | Center on the right-side quick-food fork/spoon round button (`94×94`, auto-hides when idle) |
| 3 | `dialogue_continue` | 对话继续点击点 (Dialogue Continue) | Dialogue | `bottom_center` | `(0, -100)` | `(640, 620)` | Place inside the dialogue bubble, clear of right-side branch choice pills |
| 4 | `tool_wheel` | 工具栏切换按钮 (Tool Bar Toggle) | Fishing | `bottom_right` | `(-115, -360)` | `(1165, 360)` | Center on the right-side round tool-switch button (`96×96`) |
| 5 | `wheel_rod` | 工具栏钓竿槽位 (Fishing Rod Slot) | Fishing | `top_right` | `(-242, 63)` | `(1038, 63)` | Expand the right curved tool bar and center on the `「钓竿」 (Fishing Rod)` pill (frame-diff guard prevents accidentally tapping `「星湾」 (Stellar Bay)` when collapsed) |
| 6 | `overeat_cancel` | 过饱确认「取消」 (Overeat Cancel) | Eating | `center_right` | `(-482, 130)` | `(798, 490)` | Fallback tap point (normally OCR locates `「取消」 (Cancel)` first) |
| 7 | `joystick_center` | 左手虚拟摇杆中心 (Virtual Joystick Center) | Movement | `bottom_left` | `(266, -197)` | `(266, 523)` | Center on the fixed bottom-left joystick neutral position (`216×216`), clear of the system back-gesture zone |
| 8 | `camera_drag_center` | 右手视角拖动起点 (Camera Drag Origin) | Movement | `center_right` | `(-620, -70)` | `(660, 290)` | Place in a safe mid-right blank area; per-segment clamp `|dx|<=220, |dy|<=130` auto-splits and recenters (horizontal sensitivity `~5.0 px/deg`) |
| 9 | `interact_button` | 交互 / 拾取按钮 (Interact / Pickup) | Exploration | `center_right` | `(-482, 60)` | `(798, 420)` | Center on the right-side charcoal-brown interact capsule `(678,388,241,63)` that appears near items or NPCs |
| 10 | `jump_button` | 跳跃按钮 (Jump Button) | Movement | `bottom_right` | `(-288, -309)` | `(992, 411)` | Center on the measured glowing round jump button (`136×136`) |
| 11 | `sprint_button` | 冲刺按钮 (Sprint Button) | Movement | `bottom_right` | `(-318, -133)` | `(962, 587)` | Center on the bottom-right round sprint button (`84×84`) |
| 12 | `phone_button` | 手机菜单按钮 (Phone Menu Button) | Daily | `top_left` | `(62, 34)` | `(62, 34)` | Inside the top-left phone icon while avoiding the expanded close `×` box `(53..107, 43..95)` |
| 13 | `close_button` | 通用关闭「×」 (Generic Close ×) | Daily | `top_right` | `(-68, 46)` | `(1212, 46)` | Fallback tap point (normally matched via the `close_x` template first) |
| 14 | `title_start_button` | 标题开始 / 进入游戏 (Title Start / Enter) | Startup | `bottom_center` | `(0, -130)` | `(640, 590)` | Fallback tap point for `「开始游戏」 (Start Game)` / `「进入游戏」 (Enter Game)` on the title screen |
| 15 | `reward_dismiss` | 奖励弹窗继续点击点 (Reward Dismiss) | Daily | `bottom_center` | `(0, -45)` | `(640, 675)` | Blank area for `「点击屏幕继续」 (Tap screen to continue)`, avoiding background buttons |
| 16 | `rhythm_key_a` | 节拍演奏左键（A） (Rhythm Left Key A) | Rhythm | `bottom_center` | `(-180, -110)` | `(460, 610)` | Center on the left rhythm key |
| 17 | `rhythm_key_w` | 节拍演奏中键（W） (Rhythm Middle Key W) | Rhythm | `bottom_center` | `(0, -110)` | `(640, 610)` | Center on the middle rhythm key |
| 18 | `rhythm_key_d` | 节拍演奏右键（D） (Rhythm Right Key D) | Rhythm | `bottom_center` | `(180, -110)` | `(820, 610)` | Center on the right rhythm key |

### 3.2 ROI Slots (`rois`, 33 Total)

| # | Slot Key | Label (CN / EN) | Group | Default Anchor | Default `(x, y, w, h)` | `1280×720` Pixel Box | Optional Template Override (`overrides/images/`) |
| ---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | `bite_search` | 咬钩金光搜索区 (Bite Icon Search) | Fishing | `center` | `(-560, -320, 1120, 620)` | `(80, 40, 1120, 620)` | `fishing/bite_icon.png` |
| 2 | `red_line` | 鱼线变红检测区 (Red-Line Detection) | Fishing | `center` | `(-560, -260, 1120, 480)` | `(80, 100, 1120, 480)` | — |
| 3 | `fish_detect` | 鱼影检测区（YOLO） (Fish Shadow YOLO) | Fishing | `center` | `(-608, -268, 1216, 493)` | `(32, 92, 1216, 493)` | — |
| 4 | `rod_action` | 持竿动作图标框 (Rod Action Icon) | Fishing | `bottom_right` | `(-172, -416, 114, 112)` | `(1108, 304, 114, 112)` | `fishing/rod_action_icon.png` |
| 5 | `hunger_zero` | 零饥饿数字 `0` 框 (Zero-Stamina `0`) | Eating | `bottom_right` | `(-202, -486, 46, 46)` | `(1078, 234, 46, 46)` | `exploration/food_zero_mask.png` |
| 6 | `food_slot` | 快捷食物槽图标框 (Quick Food Slot) | Eating | `bottom_right` | `(-162, -510, 94, 94)` | `(1118, 210, 94, 94)` | `exploration/food_empty.png` |
| 7 | `low_stamina_strip` | 低体力暗条预检框 (Low-Stamina Dark Strip) | Eating | `top_center` | `(-55, 168, 110, 34)` | `(585, 168, 110, 34)` | `exploration/food_no_stamina.png` |
| 8 | `low_stamina_toast` | 低体力吐司框 (Low-Stamina Toast) | Eating | `top_center` | `(-260, 148, 520, 74)` | `(380, 148, 520, 74)` | — |
| 9 | `center_toast` | 中央提示吐司 OCR 框 (Center Toast OCR) | Core / Fishing | `top_center` | `(-380, 110, 760, 250)` | `(260, 110, 760, 250)` | — |
| 10 | `bubble_interior` | 对话气泡奶油底色框 (Bubble Cream Interior) | Dialogue | `bottom_center` | `(-280, -185, 560, 145)` | `(360, 535, 560, 145)` | — |
| 11 | `bubble_quote` | 对话气泡引号框 (Bubble Quote Mark) | Dialogue | `bottom_center` | `(286, -240, 68, 50)` | `(926, 480, 68, 50)` | `dialogue/bubble_quote.png` |
| 12 | `dialogue_choice` | 分支选项胶囊框 (Dialogue Choice Pills) | Dialogue | `center_right` | `(-630, -280, 560, 500)` | `(650, 80, 560, 500)` | — |
| 13 | `dialogue_dots` | 三点等待波浪框 (Wait Dots `○ ○ ○`) | Dialogue | `bottom_center` | `(-35, -58, 70, 33)` | `(605, 662, 70, 33)` | `dialogue/continue_dots.png` |
| 14 | `dialogue_arrow` | 泪滴继续箭头框 (Teardrop Continue Arrow) | Dialogue | `bottom_center` | `(-25, -38, 50, 36)` | `(615, 682, 50, 36)` | `dialogue/continue_cream.png` |
| 15 | `dialogue_text` | 新图鉴对白 OCR 框 (Dialogue Text OCR) | Fishing / Dialogue | `bottom_center` | `(-315, -200, 625, 145)` | `(325, 520, 625, 145)` | — |
| 16 | `catch_toast` | 左侧获得鱼名 OCR 框 (Catch Toast OCR) | Fishing | `center_left` | `(55, 20, 220, 68)` | `(55, 380, 220, 68)` | — |
| 17 | `overeat_choice` | 过饱确认选项框 (Overeat Confirm Choices) | Eating | `center_right` | `(-630, -100, 560, 280)` | `(650, 260, 560, 280)` | — |
| 18 | `title_btn` | 标题开始 / 进入按钮 OCR 框 (Title Button OCR) | Startup | `bottom_center` | `(-160, -175, 320, 95)` | `(480, 545, 320, 95)` | — |
| 19 | `top_right_hud` | 右上角主世界 HUD 框 (Top-Right HUD) | Startup / Core | `top_right` | `(-420, 0, 420, 120)` | `(860, 0, 420, 120)` | — |
| 20 | `phone_dock` | 手机底栏 Dock 框 (Phone Bottom Dock) | Daily | `bottom_left` | `(100, -155, 470, 140)` | `(100, 565, 470, 140)` | `ui/phone_mail.png` / `ui/phone_settings.png` |
| 21 | `phone_apps` | 手机应用网格 OCR 框 (Phone App Grid OCR) | Daily | `top_left` | `(90, 140, 505, 450)` | `(90, 140, 505, 450)` | — |
| 22 | `center_dialog` | 中央确认 / 更新 / 登录弹窗框 (Center Modal Dialog) | Startup / Daily | `center` | `(-320, -180, 640, 380)` | `(320, 180, 640, 380)` | — |
| 23 | `reward_prompt` | 奖励弹窗「点击继续」框 (Reward Tap-to-Continue) | Daily | `bottom_center` | `(-220, -160, 440, 150)` | `(420, 560, 440, 150)` | — |
| 24 | `reward_title` | 奖励弹窗标题 OCR 框 (Reward Title OCR) | Daily | `top_center` | `(-160, 110, 320, 95)` | `(480, 110, 320, 95)` | — |
| 25 | `close_x` | 右上角关闭按钮「×」框 (Top-Right Close ×) | Daily | `top_right` | `(-130, 0, 130, 100)` | `(1150, 0, 130, 100)` | `ui/close_x.png` |
| 26 | `catch_search` | 黄色钳子 / 捕虫图标搜索区 (Tongs / Bug Icon Search) | Exploration | `center` | `(-400, -260, 800, 460)` | `(240, 100, 800, 460)` | `exploration/tongs_catch_icon.png` / `bug_catch_icon.png` |
| 27 | `pickup_prompt` | 拾取 / 采集交互胶囊框 (Pickup / Interact Capsule) | Exploration | `center_right` | `(-630, -120, 500, 320)` | `(650, 240, 500, 320)` | `exploration/pickup_text.png` |
| 28 | `item_tag` | 地上物品名牌 OCR 框 (Ground Item Tag OCR) | Exploration | `center` | `(-320, -210, 640, 410)` | `(320, 150, 640, 410)` | — |
| 29 | `jump_prompt` | 黄色跳跃提示框 (Yellow Jump Prompt) | Exploration | `bottom_right` | `(-356, -377, 136, 136)` | `(924, 343, 136, 136)` | — |
| 30 | `cook_skip` | 烹饪跳过按钮框 (Cooking Skip Button) | Exploration | `top_right` | `(-200, 10, 180, 80)` | `(1080, 10, 180, 80)` | `exploration/cook_skip_icon.png` |
| 31 | `rhythm_banner` | 演奏听音 / 回放横幅框 (Rhythm Listen / Play Banner) | Rhythm | `top_center` | `(-140, 176, 280, 58)` | `(500, 176, 280, 58)` | `rhythm/banner_play.png` / `banner_listen.png` |
| 32 | `rhythm_host` | 演奏主持人姿态匹配框 (Rhythm Host Pose Box) | Rhythm | `center` | `(-70, -30, 140, 180)` | `(570, 330, 140, 180)` | `rhythm/host_idle_1.png` |
| 33 | `beacon_search` | 寻路信标靶心搜索区 (Beacon Bullseye Search) | Navigation | `center` | `(-620, -320, 1240, 610)` | `(20, 40, 1240, 610)` | `nav/beacon_bullseye.png` |

---

## 4. Recommended First-Time Calibration Order

1. **Startup & daily basics**: Verify `title_btn`, `title_start_button`, `top_right_hud`, `phone_button`, `phone_dock`, `phone_apps`, `close_x`, `close_button`, and `reward_dismiss`.
2. **Fishing & zero-stamina eating**: Check `cast_button`, `rod_action`, `eat_button`, `food_slot`, and `hunger_zero` first. If the equipped rod icon is missed, crop the white fishing rod inside `rod_action` and save it to `overrides/images/fishing/rod_action_icon.png`.
3. **Bite detection & red line**: Use **5-Frame Burst** to capture the bite moment, shrink `bite_search` to avoid bright gold UI accents, and crop `overrides/images/fishing/bite_icon.png` if needed.
4. **Patrol & navigation movement**: For coastal/river/bridge fishing, coastal pickup, or beacon navigation, verify `joystick_center`, `camera_drag_center`, `jump_button`, `sprint_button`, and `beacon_search`.
5. **Resident exploration assist**: As needed, verify `interact_button`, `pickup_prompt`, `item_tag`, `catch_search`, `cook_skip`, and `jump_prompt`.
6. **Dialogue & rhythm minigame**: If dialogue detection misbehaves, check `bubble_interior`, `bubble_quote`, `dialogue_choice`, `dialogue_dots`, and `dialogue_arrow`. If rhythm input drifts, check `rhythm_banner`, `rhythm_host`, and `rhythm_key_a` / `w` / `d` (you can also fine-tune `replay_bias_ms` in task options).

---

## 5. Offline Export / Import of Calibration Packs

- **Export Calibration Pack**: Packs the entire `<piRoot>/overrides/` directory into a `.zip` saved to a location you pick via Android SAF—handy for device migration backups or manual sharing with players on the same device model.
- **Import Calibration Pack**: Pick a local `.zip`; the client validates against zip-slip path traversal before extracting into `overrides/`.
- Entirely local file operations—no remote servers are contacted.
