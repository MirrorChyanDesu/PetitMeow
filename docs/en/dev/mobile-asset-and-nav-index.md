# PetitMeow Mobile Icon Asset Index & Map Navigation Architecture Report

[简体中文](../../zh/dev/mobile-asset-and-nav-index.md) · **English** | [Home](../../../README.en.md) · [User Manual](../user/manual.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

> Updated: 2026-12-07 | Reference Resolution: `1280 × 720` (landscape 16:9, Android background virtual display `MaaFwVirtualDisplay`; primary `Display #0` untouched)
> Read-only upstream reference: [`architect9331/MaaPetit`](https://github.com/architect9331/MaaPetit) (unmodified)

## 1. Icon & Template Asset Overview

| Category | Total | Replaced with Mobile Native (`1280×720`) | Still Using PC Template (Scene-Gated) | Orphan (Unreferenced in C++) |
| :--- | ---: | ---: | ---: | ---: |
| `ui/` | 5 | **4** | 1 | 0 |
| `fishing/` | 5 | **5** (100% done) | 0 | 1 (`wheel_rod_icon.png`) |
| `exploration/` | 10 | **3** | 7 | 0 |
| `dialogue/` | 4 | **3** (75% done) | 1 | 0 |
| `nav/` | 2 | **2** (100% done) | 0 | 1 (`npc_aisashani.png`) |
| `rhythm/` | 11 | 0 | 11 | 0 |
| **Total** | **37** | **17** (45.9%) | **20** (54.1%) | **2** |

- **Intentionally excluded PC keycap templates (4 files; Android has no keyboard keycaps)**: `exploration/cook_skip_esc.png`, `exploration/food_z_key.png`, `exploration/interact_f.png` (replaced on mobile by the fast charcoal-brown interact capsule detector `detect_dark_interact_pills`), and `fishing/tool_tab.png`.
- **Models & data files**:
  - Present: `model/detect/fishing/fish_n_640.onnx` (`9,795,159 B`), `model/ocr/det.onnx` (`9,893,172 B`), `model/ocr/rec.onnx` (`21,146,753 B`), `model/ocr/keys.txt`, `icon.png` (`512×512 RGBA`).
  - Not yet ported vs. `MaaPetit`: `model/coastal/coastal_seg.onnx` (`7,650,710 B`, `320×192` MobileNetV2-FPN coastal/pier semantic segmentation), `data/bazaar_bridge_atlas.npz`, `data/diagnostic_images.json`.

---

## 2. Complete 37-Template Index

### 2.1 `ui/` (5 Templates: 4 Native / 1 PC Carryover)

| Relative Path | Size / Mode | Status | Source Sample | Primary C++ Call Sites | ROI / Scales / Threshold | Trigger & Capture Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `ui/close_x.png` | `44×38 RGB` | **Mobile Native** | `03_settings.png` | `claim_vision.cpp:49,274`; `task_start_game.cpp:396` | `close_x (1150,0,130,100)` / 5 scales / gray CC≥0.78 | Top-right close `X` on Settings/Mail/Events/Map (measured ≥0.92) |
| `ui/phone_mail.png` | `39×31 RGB` | **Mobile Native** | `21b_phone_after_mail.png` | `claim_vision.cpp:52,278`; `task_routine.cpp:143` | `phone_dock (100,565,470,140)` / 5 scales / gray CC≥0.74 | Phone dock `飞件箱 (Mailbox)` with zero `「新」 (New)` badge |
| `ui/phone_settings.png` | `42×42 RGB` | **Mobile Native** | `21b_phone_after_mail.png` | `claim_vision.cpp:55,282`; `task_routine_extra.cpp:300` | `phone_dock (100,565,470,140)` / 5 scales / gray CC≥0.74 | Phone dock Settings gear icon |
| `ui/settings_account.png` | `40×40 RGB` | **Mobile Native** | `03_settings.png` | `claim_vision.cpp:58,286`; `task_routine_extra.cpp:320` | Left rail `(20,95,100,420)` / 5 scales / gray CC≥0.72 | Settings left vertical capsule `「账号」 (Account)` |
| `ui/gift_badge.png` | `20×20 RGB` | PC Carryover | — | `claim_vision.cpp:46,147`; `task_routine.cpp:476+` | Footprints/Encyclopedia ROI / 5 scales / HSV orange + gray CC≥0.78 | Test captures (`125d_footprints_check` / `125e_encyclopedia_check`) had no orange gift badge yet; recapture when claimable |

### 2.2 `fishing/` (5 Templates: 5 Native — 100% Complete)

| Relative Path | Size / Mode | Status | Source Sample | Primary C++ Call Sites | ROI / Scales / Threshold | Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fishing/rod_action_icon.png` | `64×64 L` | **Mobile Native** | `30_holding_rod.png` | `tasks.cpp:221`; `task_fishing.cpp:30`; `task_patrol.cpp:45` | `rod_action (1108,304,114,112)` / 5 scales / gray CC≥0.62 | Right-side `(1165,360)` tool-switch round button (disappears while cast line waits; positives `0.992~1.000`) |
| `fishing/cast_bobber_miss.png` | `30×38 RGB` | **Mobile Native** | `40_bobber_hold.png` | `bobber_vision.cpp:122` | `fish_detect (32,92,1216,493)` / 6 scales `0.80..1.16` / whiteness high-pass CC≥0.56 | White unlocked bobber while long-pressing `(1136,546)` to aim |
| `fishing/cast_bobber_hit.png` | `30×38 RGB` | **Mobile Native** | `81_aim_2.png` | `bobber_vision.cpp:115`; `task_fishing_aim.cpp:109` | Same as above + `classify_ring` (`rx≈58, ry≈40`) | Moment aim locks onto a fish shadow and shows a solid white oval ring |
| `fishing/bite_icon.png` | `26×34 RGB` | **Mobile Native** | `82_bite_hit.png` | `bite_detector.cpp:24`; `task_fishing.cpp:543` | `bite_search (80,40,1120,620)` / 8 scales `0.72..1.30` / BGR CC≥0.78 & Sq≥0.70 | Solid gold teardrop with dark-brown hook (independent frame `81_bite_hit` scored `CC=0.995, Sq=0.998`); paired with `(1136,546)` outer golden-ring fallback |
| `fishing/wheel_rod_icon.png` | `46×46 L` | **Mobile Native (Orphan)** | `29_tool_wheel.png` | Unreferenced in C++ (`tasks.cpp:69` uses OCR) | N/A | Expanded tool-bar `「钓竿」 (Fishing Rod)` icon; kept for future use |

### 2.3 `exploration/` (10 Templates: 3 Native / 7 PC Carryover)

| Relative Path | Size / Mode | Status | Source Sample | Primary C++ Call Sites | ROI / Scales / Threshold | Trigger & Capture Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `exploration/tongs_catch_icon.png` | `53×58 RGBA` | **Mobile Native** | `78a_urchin_icon.png` | `exploration_vision.cpp:477`; `task_assist.cpp:393`; `task_patrol_pickup.cpp:182` | `catch_search (240,100,800,460)` / 0.5× HSV yellow blob + 5 scales BGR+Alpha CC≥0.82 | Independent frames `74b/79b/79d` scored `0.997~0.998`; teardrop alpha opacity ratio `0.690` |
| `exploration/bug_catch_icon.png` | `53×58 RGBA` | **Mobile Native** | `91_user_bug_1280x720.png` + lossless teardrop mask | `exploration_vision.cpp:480`; `task_assist.cpp:401` | Same as above + cross-checked against `tongs` in the same box to prevent false triggers | Restored at 16:9 from live virtual-display capture; can be replaced with a lossless raw frame on next live bug sighting |
| `exploration/pickup_text.png` | `84×36 RGB` | **Mobile Native** | `66a_coral_near.png` | `exploration_vision.cpp:375`; `task_assist.cpp:325`; `task_patrol_pickup.cpp:194` | `pickup_prompt (650,240,500,320)` / gray CC≥0.86 & Sq≥0.88 | Scored `1.000` on both grass (`61a`) and sand (`66a`); non-`「拾取」 (Pick up)` capsules handled by dark-capsule detector + OCR |
| `exploration/food_empty.png` | `33×30 RGB` | PC Carryover | — | `food_vision.cpp:151,352` | `food_slot (1118,210,94,94)` / gray CC≥0.78 | Capture when the quick-food slot is empty and displays the fork/spoon placeholder (slot was non-empty during test capture) |
| `exploration/food_zero_mask.png` | `15×20 L` | PC Carryover | — | `food_vision.cpp:143,194` | `hunger_zero (1078,234,46,46)` / HSV orange + CC≥0.76 | Capture when stamina reaches orange `0` (stamina was above `0` during test capture) |
| `exploration/food_no_stamina.png` | `66×24 L` | PC Carryover | — | `food_vision.cpp:159,284` | `low_stamina_strip (585,168,110,34)` / gray CC≥0.78 | Capture when casting/grabbing at `0` stamina triggers the `「没有力气」 (No stamina)` strip |
| `exploration/cook_skip_icon.png` | `22×21 RGBA` | PC Carryover | — | `exploration_vision.cpp:101` | `cook_skip (1080,10,180,80)` / gray+Alpha CC≥0.76 | Top-right `「跳过」 (Skip)` button while actively cooking at a stove |
| `exploration/cook_reward_continue.png` | `102×21 RGB` | PC Carryover | — | `exploration_vision.cpp:104` | `BottomCenter(-110,-100,220,80)` / gray CC≥0.72 | Bottom `「点击继续」 (Tap to continue)` prompt on cooking reward popup |
| `exploration/cook_reward_title.png` | `80×29 RGB` | PC Carryover | — | `exploration_vision.cpp:107` | `TopCenter(-95,130,195,85)` / gray CC≥0.72 | Top gold header on cooking reward popup |
| `exploration/cook_showcase_leaves.png` | `210×44 RGB` | PC Carryover | — | `exploration_vision.cpp:110` | `BottomLeft(0,-54,225,54)` / gray CC≥0.76 | Bottom-left green leaf ornament on cooking showcase screen |

### 2.4 `dialogue/` (4 Templates: 3 Native / 1 PC Carryover — `bubble_quote` & `dialogue_text` ROIs Synced)

| Relative Path | Size / Mode | Status | Source Sample | Primary C++ Call Sites | ROI / Threshold | Measured Scores & ROI Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `dialogue/bubble_quote.png` | `31×21 RGBA` | **Mobile Native** | `126b_dlg_ready.png` `@(942,495)` | `dialogue_detector.cpp:24,306` | **`(926,480,68,50)`** (was `(890,512,52,42)`) / 1.0× BGR+Alpha Sq≥0.95 & CC≥0.88 | `opaque=0.998`; legacy default was offset `-49px` left and `+24px` down (`CC=0.000`, guaranteed miss); **synced in `coord_mapper.cpp` and `default_anchors.json`**; 9/9 positives **`1.0000/1.0000`**, **0/194 false positives** (worst negative `0.8890/0.5844`) |
| `dialogue/continue_cream.png` | `23×18 RGBA` | **Mobile Native** | `126b_dlg_ready.png` `@(629,687)` | `dialogue_detector.cpp:33,332` | `(615,682,50,36)` / 1.0× Sq≥0.91 & CC≥0.72 | Solid mask `opaque=0.717` (zero background bleed; synthetic black/white/green/sand all `1.0000`); dual extreme of the same pulsing teardrop as `gold`; independent frame `126e` `1.0000/0.9999`; **0/194 false positives** |
| `dialogue/continue_gold.png` | `23×18 RGBA` | **Mobile Native** | `126c_dlg_gold.png` `@(629,693)` | `dialogue_detector.cpp:33,332` | `(615,682,50,36)` / 1.0× Sq≥0.91 & CC≥0.72 | Solid mask `opaque=0.717`; joint check over 12-frame pulse cycle (`y=687..710`) scored **`12/12 HIT`** (min **`Sq=0.9637, CC=0.9213`**), `ready0` `0.9977/0.9968`, `ready5` `1.0000/1.0000` |
| `dialogue/continue_dots.png` | `46×16 RGBA` | PC Carryover | — | `dialogue_detector.cpp:44,280` | `(605,662,70,33)` / 1.0× Sq≥0.91 & CC≥0.75 | Regular NPC chat and typewriter frames (`126a`) never show the three-dot wave `○ ○ ○`—it appears only during unskippable cutscene waits; C++ includes `dialogue_dots_geom` geometric fallback |

> **Full Mobile `dialogue` ROI Comparison (`1280×720` Measured vs. Current [`coord_mapper.cpp`](../../../agent/src/coord_mapper.cpp) / [`default_anchors.json`](../../../resource/resource/presets/default_anchors.json))**:
> - `bubble_body` clean box `(281, 468, 720, 234)` (center `x=640.0`, cream background `RGB [236, 234, 212]`); `bubble_interior (360, 535, 560, 145)` hits reliably (`0.836~0.985 >= 0.62`).
> - **`bubble_quote` (landed)**: Measured `(942, 495, 31, 21)`. Updated from `(890, 512, 52, 42)` to `{Anchor::BottomCenter, 286.0, -240.0, 68.0, 50.0}` (`(926, 480, 68, 50)`, `coord_mapper.cpp:89` & `default_anchors.json:170-176`).
> - **`dialogue_text` (landed)**: 5-frame 3-line text union `(340, 536, 430, 112)`. Expanded from `(370, 540, 530, 128)` (clipped 30px on the left and 4px on top) to `{Anchor::BottomCenter, -315.0, -200.0, 625.0, 145.0}` (`(325, 520, 625, 145)`, `coord_mapper.cpp:93` & `default_anchors.json:198-204`).
> - `dialogue_arrow`: Default `(615, 682, 50, 36)` already covers `12/12` pulsing frames (`x=629..651, y=687..710`); optional upward pad to `(615, 678, 50, 40)`.
> - `dialogue_choice`: On `126d_dlg_choices.png`, **5/5** dark choice capsules (`x=892..1102, y=103..418`) fall inside default `(650, 80, 560, 500)` and pass `find_choice_pills`.

### 2.5 `nav/` (2 Templates: 2 Native — 100% Complete)

| Relative Path | Size / Mode | Status | Source Sample | Primary C++ Call Sites | ROI / Threshold |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nav/beacon_bullseye.png` | `32×32 RGB` | **Mobile Native** | `57_world_beacon.png` | `claim_vision.cpp:402`; `task_patrol_pickup.cpp:436` | `beacon_search (20,40,1240,610)` / 0.5× coarse + 1.0× ellipse mask CC≥0.82 |
| `nav/npc_aisashani.png` | `64×64 RGB` | **Mobile Native (Orphan)** | `54_map.png` (bottom bar slot 5 `(594,602)`) | Not yet referenced in C++ (pending P1 `map_session`) | Correlation `0.958` aligned at `1.15×` against legacy PC template |

### 2.6 `rhythm/` (11 Templates: 0 Native / 11 PC Carryover)

| Relative Path | Size / Mode | Status | Primary C++ Call Sites | Capture Conditions |
| :--- | :--- | :--- | :--- | :--- |
| `rhythm/banner_listen.png` | `256×46 RGBA` | PC Carryover | `rhythm_vision.cpp:58,112` | Party rhythm event `「仔细聆听」 (Listen Carefully)` banner |
| `rhythm/banner_play.png` | `148×46 RGBA` | PC Carryover | `rhythm_vision.cpp:61,112` | Party rhythm event `「演奏」 (Play)` banner |
| `rhythm/host_{idle_1,idle_2,a,a_on,d,d_on,w,w_in,w_on}.png` (9 files) | `140×180 RGB` | PC Carryover | `rhythm_vision.cpp:67-84,135` | 9 host poses during the party rhythm minigame |

---

## 3. Complete Mobile 18-App + 5-Dock Mapping (`MaaFwVirtualDisplay`, `1280×720`)

> Phone bezel `x=126..591, y=12..710`; top-left close `X (72,62)` (box `(53,43,54,52)`); 4 column centers `x = 198 / 305 / 412 / 519`. **Safe coverage: 17/17 safe apps + 3/3 safe dock slots captured.** **Never send `keyevent 4`** (kills the Unity process).

### 3.1 18-App Grid Inventory

| Position (Row × Col) | Icon Name (CN / EN) | Measured Coords (Top / Scrolled) | Status | Representative Samples | Close `X` / Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Row 1 Col 1 | `奇物商城` (Curio Shop) | Top `(198,192)` | Captured (all 5 tabs) | `104_shop_main`, `112a~d` | Includes starter offers / monthly card / hot / sea whistle / star fruit; no purchases made |
| Row 1 Col 2 | `星海唤舟` (Star Voyage / Gacha) | Top `(305,192)` | Captured | `105_star_voyage` | Gacha portal; no pulls performed |
| Row 1 Col 3 | `活动中心` (Event Center) | Top `(412,192)` | Captured (all 8 tabs) | `106a~c`, `113a~c` | 4 Recommended + 4 Discover capsules |
| Row 1 Col 4 | `络米足迹` (Loomi Footprints) | Top `(519,192)` | Captured + rechecked | `23`, `27`, `125d` | Top-right `(1212,47)`; neither permanent nor daily tab showed orange `gift_badge` |
| Row 2 Col 1 | `万象收藏` (Encyclopedia) | Top `(198,316)` | Captured + rechecked | `24`, `125e` | Top-right `(1212,47)`; test capture showed only yellow `「新」 (New)` badge, no orange gift badge |
| Row 2 Col 2 | `穿搭` (Wardrobe) | Top `(305,316)` | Captured | `107_wardrobe` | Shows first-time `「妆发」 (Makeup/Hair)` tutorial highlight |
| Row 2 Col 3 | `友呼` (Friend Call) | Top `(412,316)` | Captured (all 2 tabs) | `114`, `114b` | Visitors / Friends (no red/green call buttons when idle) |
| Row 2 Col 4 | `星湾` (Stellar Bay) | Top `(519,316)` | Captured | `115_stellar_bay` | Matches top-right HUD `(1060,51)` |
| Row 3 Col 1 | `问田` (Farming) | Top `(198,445)` / Bottom `(198,266)` | Captured | `116_farming_app` | Cream-background negative sample |
| Row 3 Col 2 | `星订单` (Star Orders) | Top `(305,445)` / Bottom `(305,266)` | Captured | `117_star_express` | Tapping `(1210,48)` **exits straight to overworld** |
| Row 3 Col 3 | `备忘录` (Memo) | Top `(412,445)` / Bottom `(412,266)` | Captured | `118_memo` | — |
| Row 3 Col 4 | `小栖地` (Habitat) | Top `(519,445)` / Bottom `(519,266)` | Captured | `119_habitat` | Tapping `(1210,48)` **exits straight to overworld** |
| Row 4 Col 1 | `创想卡集` (DIY Handbook) | Bottom `(198,392)` | Captured | `120_diy_handbook` | Cream-background negative sample |
| Row 4 Col 2 | `地图` (Map) | Bottom `(305,392)` (mid `(282,570)`) | Captured | `54/55/60b/60c/62` | Expand transition `>1.2s`; wait `2.0s` |
| Row 4 Col 3 | `生活指南` (Life Guide) | Bottom `(412,392)` | Captured | `121_life_guide` | Cream-background negative sample |
| Row 4 Col 4 | `相机` (Camera) | Bottom `(519,392)` | Captured | `122_camera` | First-time tutorial requires tapping left lens bar `(80,362)` before closing via `X (1230,44)` |
| Row 5 Col 1 | `相册` (Album) | Bottom `(198,516)` | Captured | `123_album` | — |
| Row 5 Col 2 | `脱离` (Unstuck / Teleport) | Bottom `(305,516)` | **Do Not Tap** | — | Forced unstuck teleport; alters current world position |

### 3.2 Bottom 5-Dock Inventory (`(158,612,400,83)`)

| Slot | Icon Name (CN / EN) | Center Coord | Status | Representative Samples | Notes |
| :---: | :--- | :--- | :--- | :--- | :--- |
| 1 | `设置` (Settings) | `(200,650)` | Captured (all 5 sub-pages) | `03`, `04`, `125a`, `125a2`, `125b`, `125c` | Left rail `x=70`: `控制 (Controls, 157)` / `画面 (Graphics, 231)` / `声音 (Audio, 300)` / `语言 (Language, 369)` / `账号 (Account, 436)`; close `X (1212,46)` |
| 2 | `公告` (Announcements) | `(278,650)` | Captured (all 2 pages) | `124`, `124b` | Close `X (1090,95)` |
| 3 | `客服` (Customer Support) | `(358,650)` | Skipped | — | External WebView; no capture needed |
| 4 | `邮件` (Mail) | `(436,650)` | Captured | `21_mail` | `飞件箱 (Mailbox)`; close `X (1212,46)` |
| 5 | `切换/登出` (Switch / Logout) | `(518,650)` | **Strictly Forbidden** | — | Avoids clearing login session |

### 3.3 Key System Verification & Cross-Checks

- **All 13 items in `「设置 → 画面」 (Settings → Graphics)` (`125a` + `125a2`)**: Joined end-to-end on `着色器质量 (Shader Quality)`: `图像质量 (Overall Quality)` / `渲染精度 (Render Resolution)` / `抗锯齿 (Anti-Aliasing)` / `锐化 (Sharpening)` / `阴影质量 (Shadow Quality)` / `特效质量 (Effects Quality)` / `着色器质量 (Shader Quality)` / `贴图质量 (Texture Quality)` / `街市最大同屏人数 (Bazaar Max Players: 10)` / `星球最大同屏人数 (Planet Max Players: 8)` / `泛光 (Bloom: Off)` / `后期效果 (Post-Processing)` / `UI缩进 (UI Safe Inset: 0.0)`. **The current Android build exposes no standalone FPS setting.**
- **Monthly card (`「种星月卡」`) & global reset clock**:
  - The test capture environment (`112a_shop_tab2_card.png`) did not have an active monthly card (¥18 / 30 days: 180 Star Fruit immediately, 40 Dew Buds daily, up to 3 days stacked), so the daily monthly-card popup could not be triggered yet.
  - Global daily reset is **06:00 AM** (`DAILY_RESET_HOUR = 6`, intraday refreshes `(0, 6, 10, 16, 18, 22)`, **not** 04:00 AM; see read-only reference `architect9331/MaaPetit`, `agent/daily/catalog.py:17-18`).
- **PC incoming-call popup reference**: Mobile `「友呼」 (Friend Call)` (`114` / `114b`) has no red/green answer/decline buttons outside an active call. Using the `MaaPetit` PC incoming-call grass-slope reference sample (`1280×720`), red/green connected-component baselines were analyzed and implemented in C++ `detect_incoming_call_popup` and the offline probe `detect_incoming_call` (**`0/199` false positives** across mobile negative frames).
- **Remaining time- / event-gated items (20 PC carryover templates + dynamic popups)**:
  1. `ui/gift_badge.png` (1): Needs an orange claimable gift badge in Footprints/Encyclopedia.
  2. `exploration/food_{empty,zero_mask,no_stamina}.png` (3): Capture when stamina reaches `0` and the quick-food slot is empty.
  3. `exploration/cook_{skip_icon,reward_title,reward_continue,showcase_leaves}.png` (4): Requires cooking at a stove with ingredients.
  4. `dialogue/continue_dots.png` (1): Requires entering story dialogue with an unskippable animation/turn wait.
  5. `rhythm/{banner_listen,banner_play,host_*.png}` (11): Requires a timed party rhythm minigame session.
  6. Dynamic event popups: daily monthly-card claim popup (requires an active card), `06:00` daily-reset popup, and a live mobile NPC incoming-call popup.

---

## 4. Map & Navigation Architecture Comparison (`MaaPetit` vs. `PetitMeow`)

| Subsystem | `MaaPetit` (PC Read-Only Reference) | `PetitMeow` (Android C++ Current State) | Status |
| :--- | :--- | :--- | :--- |
| **World map localization (`map_player_loc`)** | `MapViewSession` open/close, coast progress, `detect_map_player_arrow` orange triangle, 4-way map scan, `IslandPanoramaCache`, `CoastDeadReckoner`, 240s dead-end memory | **Core engine landed in v0.3 M2** (6 modules in `agent/src/nav/`): `H_rect` trapezoid rectification + serpentine `IslandPanoramaCache`, `PoseEstimator2D`, `ClassicalVoxelObjectDetector`, connected-component 2-opt TSP + weighted A\*, powering `PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting`; legacy fishing/pickup tasks pending M4 migration | **M2 Landed (legacy tasks in M4)** |
| **Minimap / heading** | No corner minimap in game; relies on world-map arrow + beacons | Game itself has no minimap; **v0.3 M3 landed a dual-mode client minimap** (in-app `LiveMinimapCard` / `IslandMapEditorScreen` + virtual-display `FloatingMinimapController` transparent overlay, hard-guarded by `(shizuku\|root) && activeVirtualDisplayId > 0`) | **M3 Landed** |
| **Quest tracking beacon (`beacon_bullseye`)** | `start_map_tracking` map pin + `BeaconNavigator` + `SPRINT_GLOW_ROI` golden-rim closed loop + sea-side `flank` | Ported `BeaconDetector` + `run_auto_navigate`; auto map pinning, sprint-glow verify, and sea-side flanking scheduled for M4 | Simplified (M4) |
| **NPC portrait lookup / river jump** | `map_session.py` (`npc_aisashani`) + `map_river_nav.py` | Has mobile-native `npc_aisashani.png` (orphan); pending M4 integration with `IslandPanoramaCache` | **Pending M4** |
| **Mobile world-map entry & measured coords** | PC `M` key | Top-left phone `(62,34)` → Row 4 Col 2 Map `(282,570)` (expand `>1.2s`, wait `2.0s`); tabs `友邻 (Neighbors, 152,497)` / `设施 (Facilities, 302,497)` / `房屋 (Houses, 448,497)`; Facility #2 `港口一级 (Harbor Lv.1)` pier `(242,602)` (centers map only, no teleport); NPC card `寻找 (Locate)` `(1101,499)` (auto-returns to phone menu on tap); close `X (1212,46)` | **Mobile-mapped** |
| **Joystick movement / jump / speed calibration** | Win32 `WASD` + `Shift` + `Space` | `VirtualJoystick` (3 slots + single-finger Accessibility fallback); full deflection yields `~360 px/s` screen step speed and `~40–45 map px/s` at min zoom (M2 adds per-island safe-ray auto-calibration `calibration.json`); jump button measured at **`(992,411)`** (`136×136`) | **Fixed + M2 auto-cal** |
| **Camera drag & fishing aim** | Relative mouse movement | Safe drag origin moved to **`(660,290)`** (`|dx|<=220, |dy|<=130` per segment; measured sensitivity `~5.0 px/deg`); charged fishing switched to single-finger bobber joystick (`~4.4 px/px`, swipe down to `(1136,661)` to cancel) | **Landed** |
| **Unstuck & patrol-fishing FSM** | Optical flow + ORB odometry + parasol turnaround + bridge `BazaarBridgeLocalizer` IPM+SIFT | Coastal/river keep single-scale optical flow and 5-season segmentation; bridge fishing remains open-loop timed movement (closed-loop `PoseEstimator2D` planned in M4) | Simplified (M4 closed-loop) |
| **Coastal pickup / tongs / bug net** | Coastal pickup actively approaches `detect_beach_collectibles`; tongs/bug passive in place | **v0.3 M1 fixed `detect_beach_collectibles` (`66a_coral_near` `0→3`, `0 FP` on 128 non-beach negatives)**; dark-capsule auto-F pickup and `0.42s` hold-release tongs/net landed; active bug micro-patrol pending M4 | **M1 Fixed (bug patrol in M4)** |
| **Semantic segmentation / multi-class model** | `fish_n_640.onnx` + `coastal_seg.onnx` | `fish_n_640.onnx` (M1 adds HUD pre-mask & `InferenceEp`); coastal segmentation is classic CV; multi-class ONNX detector/seg planned for M5 | Missing `coastal_seg.onnx` (M5) |

## 5. Phased Roadmap

- **P0 / P0.5 (`v0.2` Landed)**: Single-finger bobber aiming and swipe-down cancel; `ensure_rod_equipped` expand frame-diff guard (prevents mis-tapping `「星湾」 (Stellar Bay)`); mobile-native `bite_icon` + `(1136,546)` outer golden-ring dual insurance; `0.42s` hold-release tongs/bug net with same-box cross-check; fast charcoal-brown interact capsule detection + OCR allowlist; `camera_drag_center (660,290)`, `jump_button (992,411)`, joystick mask `(x<=390, y>=405)`; native `dialogue/{bubble_quote,continue_cream,continue_gold}.png` (**`17/37`**, `45.9%`); synced `bubble_quote (926,480,68,50)` & `dialogue_text (325,520,625,145)` ROIs; `detect_incoming_call` probe and automatic hangup.
- **`v0.3` M1 (Landed — Vision Hot Path & Benchmark)**: Exact integer SAT + zero-drift variance + ARMv8-A NEON + `2×` pyramid in `image_match.cpp`; `ThermalPolicy` raised to `WaitBite 18 FPS / Reel 26 FPS` (throttled `9 / 13 FPS`); `WaitBite` `<2,000 px` gatekeeper & `Reel` `±96×±64` dynamic tracking window; `fish_n_640.onnx` HUD pre-mask + `InferenceEp`; **fixed `detect_beach_collectibles` (`66a_coral_near` `0→3`, `0 FP` on 128 non-beach negatives)**; added offline `scripts/vision_benchmark.py` (`0 FP` hard gate).
- **`v0.3` M2 (Landed — C++20 Mapping & Auto-Woodcutting Engine)**: Landed `H_rect` trapezoid rectification, `IslandPanoramaCache`, `PoseEstimator2D`, `ClassicalVoxelObjectDetector`, connected-component 2-opt TSP + weighted A\*, `--probe nav_detect` (7th offline probe op), plus `PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting` (`nav_map.json`).
- **`v0.3` M3 (Landed — Dual-Mode Minimap, Editor & Tooling)**: In-app interactive map editor `IslandMapEditorScreen` (whitelist `include_zones` / blacklist `exclude_zones` / 30-step undo / SAF `.zip` / `revision++` hot-reload) + `LiveMinimapCard`, virtual-display `FloatingMinimapController` transparent overlay, 1-frame 4-corner `AutoCornerCalibrator`, and 3 MCP map tools (51 tools total).
- **M4 (Next — Legacy Task Migration)**: Migrate coastal/river/bridge fishing, coastal pickup, active bug micro-patrol, and NPC navigation (wiring native `npc_aisashani.png`, golden sprint-rim verify, and sea-side flanking) onto `IslandPanoramaCache` + `PoseEstimator2D`.
- **M5 (Long-Term — Multi-Class ONNX & Gated Templates)**: Fine-tune and slim a multi-class ONNX detector (plus optional `coastal_seg.onnx` evaluation), and opportunistically capture the remaining **20/37** scene-gated mobile-native templates (`continue_dots.png`, `gift_badge.png`, `food_*`, `cook_*`, `rhythm/*`).
