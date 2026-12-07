# PetitMeow User Manual

[简体中文](../../zh/user/manual.md) · **English** | [Home](../../../README.en.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

Welcome to PetitMeow! This is an offline, open-source Android automation client and resource pack for *Petit Planet* (《星布谷地》), built on MaaFramework `v5.16.1` and Project Interface V2. It ships with **28 tasks** (**6 groups**), **6 one-tap presets**, and **120 configurable options**, supporting Shizuku, Root, and Accessibility + MediaProjection backends.

> PetitMeow is an independent open-source project. It interacts strictly through screen capture and simulated touch input—it never reads or modifies game memory or alters game files. Third-party automation tools may still conflict with a game's terms of service; please evaluate any risks before use.

## Contents

- [Quick Start](#quick-start)
- [Main Interface & Task Queue](#main-interface--task-queue)
- [Backends & Virtual Display](#backends--virtual-display)
- [Daily Claims & Rewards](#daily-claims--rewards)
- [Auto-Fishing & Coastal Pickup](#auto-fishing--coastal-pickup)
- [3D Beacon Navigation](#3d-beacon-navigation)
- [Resident Exploration Assist](#resident-exploration-assist)
- [Resource Packs & Live Calibration](#resource-packs--live-calibration)
- [Local MCP Server & BYOK AI Assistant](#local-mcp-server--byok-ai-assistant)
- [Safety Guards & Privacy Settings](#safety-guards--privacy-settings)
- [Updates, Logs & Diagnostics](#updates-logs--diagnostics)
- [FAQ](#faq)

---

## Quick Start

### System Requirements

- **OS**: Android 9 or higher (`minSdk 28`, `targetSdk 36`, application ID `io.github.huanxin886.petitmeow`). Background virtual display requires **Android 10+** with Shizuku or Root.
- **CPU Architecture**: Prebuilt CI packages target `arm64-v8a` and bundle the 16 KB (`0x4000`) aligned native agent `libpetit_agent.so`.
- **Game Client**: *Petit Planet* (《星布谷地》) CN Android client, default package `com.miHoYo.Planet` (editable in task options for other distribution channels; bundled OCR and templates target the Simplified Chinese UI).
- **Recommended Display Settings**:
  - Use the **`1280×720` (16:9 landscape, 240 DPI) background virtual display**, matching the baseline of all 37 bundled touch templates and 51 calibration slots.
  - Inside the game, open **Phone → Settings → Graphics (`画面`)** and set **`UI缩进` (UI Inset) to `0.0`**. Disable third-party color filters or heavy eye-care overlays that distort water/hue matching.

### First-Time Launch Steps

1. Download the latest `PetitMeow-<version>-arm64-v8a.apk` from [GitHub Releases](https://github.com/huanxin886/PetitMeow/releases) and install it.
2. Read and accept the welcome & privacy notice on first launch (telemetry is **off by default**).
3. Open **Settings → Backend** and choose your control mode (**Shizuku** recommended; choose **Accessibility + MediaProjection** if you prefer zero privilege elevation). Grant notifications (Android 13+), unrestricted battery usage, and overlay permission when prompted. See [Setup Backends](setup-backends.md) for step-by-step instructions.
4. Pick your display mode:
   - **Background Virtual Display (Recommended)**: Select `720P` (`1280×720`) and check **Launch & Enter Petit Planet (`PetitStartApp`)** at the top of your queue.
   - **Foreground Mode**: Open the game manually into the main playable world and use the floating overlay ball to start/stop tasks.
5. Choose a preset or check individual tasks, expand any options you want to tweak, and tap **Start Tasks**.

### APK Signature Notice for CI Previews

- Official releases (`release.yml`) and CI / nightly previews (`ci.yml`, `nightly-preview.yml`, builds after `v0.2.3-preview.20261207.562` labeled with official Release signing) all use `huanxin886/PetitMeow`'s persistent Release Keystore and **support direct in-place upgrades**. Official public certificate SHA-256: `38:87:D9:63:02:D8:7B:F1:8D:48:71:39:CD:4B:4B:33:7B:51:86:01:41:D1:31:B1:65:AB:8F:AD:14:5D:46:67` (compact: `3887d96302d87bf18d487139cd4b4b337b51860141d131b165ab8fad145d4667`).
- If you are currently on an older **ephemeral test-signed** preview (`≤ v0.2.3-preview.20261207.562`), a local `debug.keystore` build, a PR trial APK (`pr-check.yml` intentionally receives zero secrets), or a fork without `ANDROID_KEYSTORE_*` secrets, Android blocks cross-signature upgrades. Export your calibration `.zip` backup in **Calibration Mode** and island map overrides `.zip` in the **Island Map Editor**, uninstall the old APK, and install the new Release-signed APK once; subsequent updates install in place.

---

## Main Interface & Task Queue

### Single-Task & Queue Execution

- Tasks are organized into **6 groups** (`game_control`, `routine`, `periodic`, `mapping`, `assist`, and `developer` collapsed by default), totaling **28 tasks**.
- Check tasks and tap **Start Tasks** to run sequentially from top to bottom. You can also run a single task on demand, drag to reorder, or expand rows to customize their options (**120 options** total).
- **Category Filters, Search & Rich Details**: The Tasks screen includes a **category `FilterChip` bar**, keyword search, and **collapsible groups** (drag-to-reorder is automatically disabled while filtering/searching to avoid accidental moves), plus rich status badges and a shortcut to the **Island Map Editor**.
- **Page Loop**: Configure loop enablement, repeat count, interval between cycles (`interval_secs`), and stop-on-error behavior per profile tab.
- **Game Lifecycle Tasks**:
  - `PetitStartApp` (Launch & Enter *Petit Planet*): default package `com.miHoYo.Planet`, timeout `300s`, `StartApp_AutoRelaunch` enabled by default.
  - `PetitStopApp` (Close *Petit Planet*): place at the end of AFK queues; enforces target package allowlist validation before stopping.

### 6 Built-In One-Tap Presets

| Preset ID | Display Label | Included Tasks | Best For |
| :--- | :--- | :--- | :--- |
| `DailyClaims` | **Daily Claims** (`日常领奖一条龙`) | `PetitStartApp`, `PetitClaimMail`, `PetitClaimEvents`, `PetitClaimFootprints`, `PetitClaimEncyclopedia`, `PetitClaimBazaarDaily`, `PetitRedeemCodes`, `PetitStopApp` | Daily reward routine; launch, redeem codes, and close are unchecked by default so you can toggle them as needed |
| `FixedFishing` | **Fixed Spot Fishing** (`定点自动钓鱼`) | `PetitFixedFishing`, `PetitStopApp` | Stationary fishing facing water (default `20` casts, auto-aim, ONNX shadow fusion, auto-eat at 0 stamina, catch OCR, gentle red-line pulse) |
| `CoastalFishing` | **Coastal Patrol Fishing** (`海岸巡逻海钓`) | `PetitCoastalFishing`, `PetitStopApp` | Beach/shallows patrol sea fishing (default `20` catches / `15` min, auto U-turn at reefs or piers) |
| `CoastalPickup` | **Scheduled Coastal Pickup** (`定时自动赶海`) | `PetitCoastalPickup`, `PetitStopApp` | 5-minute dual-lane beach patrol picking up shells & coral only, blocking snowballs, chained with clamming tongs (default `1` cycle) |
| `ExplorationFull` | **Full Exploration Assist** (`常驻探索全开`) | `PetitExplorationAssist` | Companion helper while playing manually; enables 9 assist modules by default (rhythm, dialogue, auto-eat, auto-reel, pickup, jump, tongs, bug catch, cooking) |
| `AutoWoodcutting` | **Auto Woodcutting & Fruit Shake** (`自动砍树摇果`) | `PetitIslandMapInit`, `PetitAutoWoodcutting`, `PetitStopApp` | Reads the cached offline island panorama to shake fruit then chop trees and sweep drops (default map reprobe every `7` targets or `1.6`-cell uncertainty); init and stop tasks are unchecked by default (auto-initializes when cache is missing) |

### Live Metrics Strip, Bottom Docked Log, Minimap Card & Overlay

- **Live Telemetry Strip (`@@PETIT:METRIC@@`)**: Displays real-time **FPS (`cur / P50 / P95`)**, battery temperature & thermal tier, steps, targets, and match score while a task runs.
- **Compact Live Minimap Card (`LiveMinimapCard`)**: Embedded on the Tasks screen to show live pose and planned route over the cached island panorama; tap to open the full interactive **Island Map Editor (`IslandMapEditorScreen`)**.
- **Bottom Docked Run Log**: Streams live execution phases, detection hits, catch/pickup counters, and warnings directly at the bottom of the home screen, with quick access to **`RunDiagnosticsSheet`** for run reports and redacted screenshots.
- **Floating Announcement Dialog**: Surfaces version notes and usage notices on first launch or after a resource pack update; accessible again anytime from settings/about.
- **Schedules & Foreground Warning**: Schedule tabs to start automatically at configured times. Built-in health checks verify battery optimization whitelist status and display a **foreground warning** when using a foreground-only backend (such as Accessibility), since unattended scheduled runs cannot operate behind a locked screen—use Shizuku / Root virtual display for unattended schedules.
- **Overlay Ball & Transparent Floating Minimap (`FloatingX`)**: Provides a draggable edge-snapping bubble for starting/stopping tasks and launching calibration. During **Shizuku / Root background virtual-display** runs (hard guard `(shizuku|root) && activeVirtualDisplayId > 0`), you can also show a transparent floating minimap on primary `Display #0` (click-through run mode ↔ quick edit mode; auto-dismissed at process level on Accessibility).

---

## Backends & Virtual Display

PetitMeow supports **three capture and touch backends**, switchable anytime under **Settings → Backend**. The host passes the active mode to the native agent via `PETIT_BACKEND_MODE`:

| Feature | Shizuku (Recommended) | Root | Accessibility + MediaProjection |
| :--- | :--- | :--- | :--- |
| Privilege Level | Wireless Debugging / ADB (`shell` UID 2000) | Magisk / KernelSU / APatch | Standard app + Accessibility + Screen Capture |
| `PETIT_BACKEND_MODE` | `shizuku` | `root` | `accessibility` |
| Foreground Mode | Supported | Supported | Supported |
| Virtual Display (Android 10+) | Supported (`720P` / `1080P`) | Supported (`720P` / `1080P`) | **Unsupported** (auto-fallback to foreground) |
| Touch Pipeline | `MaaAndroidNativeController` | `MaaAndroidNativeController` | `MaaCustomController` (JNI + `dispatchGesture`) |
| Multi-Touch | Up to 5 concurrent contacts (`0..4`) | Up to 5 concurrent contacts (`0..4`) | Degrades to segmented single-touch (no conflicting contacts) |
| Red-Line Reel Pulse | `45ms` hold / `115ms` release | `45ms` hold / `115ms` release | Auto-relaxed to **`85ms` hold / `195ms` release** |

### Virtual Display Presets & `PetitStartApp` Requirement

- Two virtual display presets are declared in `petitmeow.pi-profile.yaml`:
  - **`720P` (Recommended)**: `1280×720`, `240 DPI`, `PETIT_SAFE_INSETS = 0,0,0,0`
  - **`1080P`**: `1920×1080`, `280 DPI`
- A freshly created virtual display (`MaaFwVirtualDisplay`) starts blank. When running on a virtual display, **you must check `PetitStartApp` at the start of the queue**: it launches `com.miHoYo.Planet` and automatically chains `PetitStartGame`, waits through white/black splash screens, pauses on `manual_login_guard` if account login appears, taps Start/Enter, and requires **2 consecutive main-world top-right HUD frames** before continuing.

> For Shizuku pairing, Root setup, Accessibility manual map zoom, and Android 14–16 MediaProjection details, see [Setup Backends](setup-backends.md). Note: under Accessibility foreground mode, the **FloatingX transparent floating minimap is automatically disabled/dismissed**, and map init/update prompts for manual two-finger pinch-out to minimum zoom.

---

## Daily Claims & Rewards

In-game daily cycles reset at **`06:00` AM** (`DAILY_RESET_HOUR = 6`, with intraday ticks at `0 / 6 / 10 / 16 / 18 / 22`, not `04:00`). All **7 routine tasks** live in the `routine` group and can run independently or as a queue:

| Task ID | Label | What It Does | Key Options & Safety Guards |
| :--- | :--- | :--- | :--- |
| `PetitClaimMail` | **Claim Mailbox** | Opens Mailbox from the phone dock, switches mail tabs, and claims all attachments | `Mail_DeleteRead` (default `off` to keep read mail; enable to delete after claiming) |
| `PetitClaimEvents` | **Event Center Check-In & Rewards** | Opens Event Center, handles check-ins, and scans red-dot pages prioritizing "Claim All" buttons | `Events_MaxRounds`; **strict spend-keyword exclusions** block `购买` (Buy), `充值` (Top-up), `前往` (Go to), `去完成` (Complete), `解锁` (Unlock), `兑换` (Exchange), `抽取` (Draw), and `祈愿` (Wish) |
| `PetitClaimFootprints` | **Claim Loomi Footprints** | Opens Loomi Footprints and claims completed permanent & daily footprint rewards | `Footprints_MaxRounds`; auto-dismisses reward popups |
| `PetitClaimEncyclopedia` | **Claim Encyclopedia** | Detects categories, sub-tabs, and milestones with orange gift badges (`gift_badge`) and claims them | `Encyclopedia_MaxRounds`; completed entries only |
| `PetitClaimBazaarDaily` | **Claim Bazaar Daily** | Opens the Bazaar Guide inside Galactic Bazaar and collects all Daily Social rewards | `BazaarDaily_MaxRounds`; start in Galactic Bazaar or pair with navigation |
| `PetitRedeemCodes` | **Redeem Gift Codes** | Navigates to **Phone → Settings → Account → Redeem** and submits codes in batch | `Redeem_UseBuiltin` (default `on`, loads **11 built-in CN beta codes** from `resource/data/redeem_codes.json`, updated 2026-12-04) + `Redeem_CustomCodes` (deduplicated) |
| `PetitNpcChat` | **Neighbor NPC Chat** | Initiates and advances multiple rounds of dialogue with a neighbor NPC | `NpcChat_TargetName`, `NpcChat_Rounds` (default `3`), `NpcChat_PreferGoldChoice` (default `on`); excludes risky menu options (`送礼`, `赠送`, `传送`, `商店`, `购买`, `委托`, `拍照`, `星海航行`, `出海`) |

---

## Auto-Fishing & Coastal Pickup

The `periodic` group includes **4 fishing tasks** and **1 scheduled coastal pickup task**. All 5 `fishing/` visual templates have been replaced with native mobile `1280×720` samples.

### Fishing & Coastal Pickup Tasks

| Task ID | Label | Scenario & Starting Position | Defaults & Highlights |
| :--- | :--- | :--- | :--- |
| `PetitFixedFishing` | **Fixed Spot Fishing** | Rivers, ponds, or fixed shore spots; stand facing water holding a rod | Default `20` casts, `350ms` hold, `18s` bite timeout, `45s` reel timeout; target quality `all` / `small` / `medium` / `large` / `golden` |
| `PetitCoastalFishing` | **Coastal Patrol Fishing** | Home planet or island beach / shallows | Default `20` catches / `15` min; `loop` (round-trip) or `one_way`; single-scale optical-flow stall check, auto U-turn at reefs/piers |
| `PetitRiverFishing` | **River Patrol Fishing** | Freshwater riverbanks | Default `20` catches / `15` min; `loop` or `one_way`; filters out map overlay frames to avoid false water masks |
| `PetitBazaarBridgeFishing` | **Bazaar Bridge Fishing** | Galactic Bazaar canal arch bridge | `BazaarFish_AvoidCompetition` (default `on`, yields when another player fishes the same spot); mobile currently uses open-loop timed bridge moves (closed-loop localization planned for v0.3) |
| `PetitCoastalPickup` | **Scheduled Coastal Pickup** | Timed beach gathering + clamming tongs | **Dual-lane anti-wade offset** (`±35px` alternating shoreline offset); default `shell_coral` filter (`shell_coral`/`all`/`shell`/`coral`), **snowball block (`on`)**, **tongs integration (`on`)**; default `5` min patrol, `30` min interval, `1` cycle |

### Mobile Touch & Vision Mechanics

- **Single-Finger Bobber Joystick Aim & Swipe-Down Cancel**: Long-pressing `cast_button` `(1136, 546)` turns it directly into a bobber steering joystick on mobile. The agent slides within a safe radius (`≤ 85px` at 720p, `~4.4 px/px`) to lock onto a fish shadow (`cast_bobber_hit` solid white ellipse ring) before releasing. To abort a cast, it swipes down to the cancel zone `(1136, 661)`, holds `0.20s`, and releases.
- **Dual Bite Detection**: Combines 8-scale (`0.72..1.30`) `bite_icon` template matching (`CC ≥ 0.78`, `Sq ≥ 0.70`) with a **golden ring fallback** around `cast_button` to handle glare and water splashes.
- **Adaptive Red-Line Tension Control**: With `*_GentleRedline` enabled (default `on`), the agent monitors `red_line` once initial hook-set finishes—pulsing **`45ms` hold / `115ms` release** on Shizuku/Root, or automatically downgrading to **`85ms` hold / `195ms` release** (releasing during frame capture) on Accessibility.
- **Multi-Illuminant Water Segmentation + Optional ONNX Detector**: 8× downsampled scene estimation classifies **`Neutral` / `WarmSunset` / `PinkDusk` / `CoolTwilight` / `DarkNight`** lighting. When `*_UseOnnx` is on (default) and `model/detect/fishing/fish_n_640.onnx` is present, YOLOv8n shadow detections fuse with classical water masks (`-lite` packs fall back gracefully without ONNX).
- **Auto Incoming-Call Hangup**: Checks the top-right corner every `1.5s` (pre-cast and while waiting for a bite) and automatically taps the red hangup button on neighbor call popups so HUD icons stay unobstructed.
- **Monthly-Card / Reward Overlay Guard**: Verifies idle main-world HUD before each cast and safely dismisses monthly-card daily reward or non-spending popups first.
- **Auto-Eat & Catch OCR**: `*_AutoEat` eats quick-slot food at low stamina; `*_OcrCatchName` reads the left catch toast when reeling completes and records it in the run log.

---

## 3D Beacon Navigation

`PetitAutoNavigate` (in the `assist` group) steers the character toward an active 3D tracking beacon on screen.

- **Key Options**: `Nav_TargetName`, `Nav_TimeoutS` (default `120s`), `Nav_AllowSprint`, `Nav_AllowJump`.
- **Beacon Detection**: Matches the native mobile template `nav/beacon_bullseye.png` (`0.5×` coarse search + `1.0×` elliptical mask, `CC ≥ 0.82`) within `beacon_search` `(20, 40, 1240, 610)`.
- **Pitch Polarity Auto-Adaptation**: Tracks `last_pitch_dy` against changes in the beacon's Y coordinate and automatically flips `pitch_sign` when consecutive vertical drags move the camera opposite to expectation.
- **Sprint & Stall Flanking**: Uses `sprint_button` `(962, 587)` and `jump_button` `(992, 411)` as configured; when forward progress stalls against obstacles, alternates right (`+1`) and left (`-1`) flanking maneuvers.
- **Backend Differences**:
  - **Shizuku / Root (Virtual Display or Foreground)**: Concurrent multi-touch combining the left virtual joystick `(266, 523)`, safe right-side camera drag `(660, 290)` (`|dx| ≤ 220, |dy| ≤ 130` per segment, `~5.0 px/deg`), jump, and sprint.
  - **Accessibility Foreground**: Automatically degrades to segmented single-touch short steps alternating with stop-and-turn camera drags—never sends conflicting simultaneous touches.

### Island Panorama Mapping, Auto-Woodcutting & Dual-Mode Minimap (`mapping` Group)

Starting with the `v0.3` core milestones (M2/M3), the new **`mapping`** group adds **3 panorama mapping and gathering tasks** backed by `<piRoot>/cache/islands/<island_id>/`:

| Task ID | Label | Core Behavior |
| :--- | :--- | :--- |
| `PetitIslandMapInit` | **Initialize Island Map** | Minimum-zoom `3×3`–`4×4` serpentine swipe, `H_rect` trapezoid rectification & panorama stitch, island fingerprinting, and safe-ray auto-calibration (automatic 2-finger pinch on Shizuku/Root; manual pinch prompt on Accessibility) |
| `PetitIslandMapUpdate` | **Incremental Map Update** | Rigidly aligns and resamples fresh captures into the previous panorama frame, applies `<= 0.45` tile anti-degradation for shaken fruit trees, and **100% preserves `user_overrides.json`** |
| `PetitAutoWoodcutting` | **Auto Woodcutting & Fruit Shake** | Reads `IslandPanoramaCache` + `user_overrides.json` (incl. `include_zones` whitelist **"chop only selected zones"** and `exclude_zones` blacklist), supports zero-restart `revision` hot-reload, connected-component 2-opt TSP + weighted A\*, and `PoseEstimator2D` reprobing; resets daily progress at **`06:00` (UTC+8)** |

- **In-App Interactive Map Editor (`IslandMapEditorScreen`)**: Tap trees to exclude, restore, or force-include; long-press to override species/type; drag-select **whitelist `include_zones` ("chop only selected zones")** and **blacklist `exclude_zones`**; add nodes manually; paint blocked cells; undo up to 30 steps; reset false positives; and export/import via Android SAF `.zip`. Saving atomically increments `revision++` for live agent hot-reload.
- **Dual-Mode Minimap & Primary-Screen Guard**: Alongside the compact in-app `LiveMinimapCard`, Shizuku / Root background virtual-display runs can display a **FloatingX transparent floating minimap** on primary `Display #0` (hard-guarded by `(shizuku|root) && activeVirtualDisplayId > 0`; process-level auto-dismiss on `accessibility`), switching seamlessly between click-through run mode and quick edit mode.

> **Current Scope**: `IslandPanoramaCache`, `PoseEstimator2D`, and `PetitAutoWoodcutting` landed in `v0.3` M2/M3. Legacy `PetitAutoNavigate` still tracks an already-lit on-screen beacon; migrating existing fishing, coastal pickup, bug catching, and NPC navigation onto `IslandPanoramaCache` is scheduled for **M4**. See [Mobile Asset & Navigation Index](../dev/mobile-asset-and-nav-index.md).

---

## Resident Exploration Assist

### `PetitExplorationAssist` 11-Priority Scheduler

Run **`PetitExplorationAssist`** while playing manually to automate repetitive exploration prompts (`Explore_MaxMinutes = 0` runs continuously until stopped). Higher-priority hits preempt lower ones, backed by cooldowns and exit guard windows:

| Priority | Module | Toggle Option | Cooldown / Guard Window | `ExplorationFull` Default |
| ---: | :--- | :--- | :--- | :---: |
| **1** | Rhythm Challenge | `Explore_EnableRhythm` | Exclusive block until song ends; `2.0s` cooldown | On |
| **2** | Auto-Dialogue | `Explore_EnableDialogue` | Blocks priorities 3–11 while open; `0.55s` action / `0.60s` eat exit guard | On |
| **3** | Auto-Eat | `Explore_EnableAutoEat` | `4.2s` cooldown (`8.0s` after 2 no-gain tries); `2.4s` eat guard | On |
| **4** | Auto-Reel | `Explore_EnableAutoReel` | `0.80s` cooldown; suppressed during eat guard | On |
| **5** | Auto-Pickup / Gather | `Explore_EnablePickup` | `0.24s` cooldown; template + dark-capsule local OCR + rejection signature cache | On |
| **6** | Auto-Jump | `Explore_EnableAutoJump` | `0.55s` cooldown; respects dialogue exit guard | On |
| **7** | Clamming Tongs | `Explore_EnableTongs` | `0.75s` cooldown; shares `0.5×` yellow candidates with bug net (mutually exclusive) | On |
| **8** | Bug Catching | `Explore_EnableBugCatch` | `0.75s` cooldown; cross-checked against tongs icon | On |
| **9** | Auto-Cooking | `Explore_EnableCooking` | `15s` armed window; runs only when main-world rod HUD is hidden | On |
| **10** | Footprints Quick-Claim | `Explore_EnableFootprints` | `1.60s` cooldown when Footprints UI is open; `header_signature` stall guard | Off (opt-in) |
| **11** | Encyclopedia Quick-Claim | `Explore_EnableEncyclopedia` | `1.60s` cooldown (exclusive with Footprints); `header_signature` stall guard | Off (opt-in) |

### 8 Standalone Assist Tasks

Each helper can also run individually:

- **`PetitAutoCooking`**: Start inside the stove cooking UI (default `Cooking_MaxDishes = 20`); supports `Cooking_SkipAnimation` and `Cooking_AutoConfirm` to close obtained-item and proficiency overlays.
- **`PetitAutoPickup`**: Mobile replacement for PC `[F]` keycap detection—pairs native `pickup_text.png` with a **dark-capsule interact detector** and local capsule OCR. Blocks snowballs by default (`Pickup_BlockSnowball`), supports custom `Pickup_Whitelist` / `Pickup_Blacklist`, and caches rejected prompt signatures (NPC chat, sit, store, etc.) to avoid repeated OCR or accidental taps.
- **`PetitAutoBugCatch`**: Triggers a **`0.42s` hold-and-release** on `cast_button` upon detecting the yellow butterfly icon, cross-checked against tongs. Options: `BugCatch_MaxCatches`, `BugCatch_AutoEat`, `BugCatch_MaxMinutes`.
- **`PetitAutoTongs`**: Triggers a **`0.42s` hold-and-release** on `cast_button` upon detecting the yellow clamming icon, cross-checked against bug catching. Options: `Tongs_MaxCatches`, `Tongs_AutoEat`, `Tongs_MaxMinutes`.
- **`PetitAutoRhythm`**: Tuned for the CN mobile client's **30 FPS lock** (`kLowFpsMedDtS = 0.034s`, `~33.3ms` per frame) with single-frame pose transitions and same-key repeat retrigger (`RETRIG`). Reads host poses visually and taps `rhythm_key_a` / `w` / `d` (`22ms` key hold, `95ms` capture lockout). Adjust device latency with `Rhythm_ReplayBiasMs` (default **`-15ms`**).
- **`PetitAutoReel`**: Cast manually and let PetitMeow monitor bites, reel with gentle red-line control, auto-eat at 0 stamina, and OCR catch names.
- **`PetitAutoEat`**: **Dual-track detection** checking both the bottom-right orange `0` stamina digit (`hunger_zero`) and the top low-stamina strip/toast (`low_stamina_strip` / `low_stamina_toast`), skipping empty slots. If an overeat confirmation dialog pops up, taps **Cancel** (`取消`) via OCR (or fallback `overeat_cancel`). Default `Food_MaxEatAttempts = 2`.
- **`PetitAutoDialogue`**: Combines cream bubble interior (`bubble_interior`), quote icon (`bubble_quote`), and breathing teardrop arrow (`continue_cream` / `continue_gold`). Waits automatically on unskippable three-dot waves `○ ○ ○` (`continue_dots`) and pauses on choice pills (`dialogue_choice`) when `Dialogue_PauseOnChoice` is enabled.

> **Template Note**: Event-gated templates (`rhythm/*.png`, `cook_*.png`, `food_*.png`, `gift_badge.png`, `continue_dots.png`) currently retain PC-derived crops until captured in-game on mobile; override any of them locally via **Live Calibration Mode**.

---

## Resource Packs & Live Calibration

### 3-Layer Resolution Order

Templates, anchor profiles, models, and pipelines resolve in strict priority order (first hit wins):

1. **`<piRoot>/overrides/` (Highest)**: User-calibrated `profiles/<width>x<height>.json`, `profiles/default.json`, and cropped template PNGs under `images/<rel>.png`. **Always preserved across APK upgrades and hot-imports.**
2. **Hot-Imported `resource.zip`**: Standalone resource pack imported in Settings—update templates, redeem codes, or pipelines without reinstalling the APK.
3. **Built-In `assets/pi.zip` (Fallback)**: Default offline bundle packaged inside the APK.

### Full vs. `-lite` Resource Packs

| Variant | Contents | How Built / Best For |
| :--- | :--- | :--- |
| **Full Pack (`.zip`)** | `interface.json`, `manifest.json`, 37 templates, pipelines, redeem codes, **PP-OCRv6 small** (`det.onnx`, `rec.onnx`, `keys.txt`), and optional **`fish_n_640.onnx`** | Default build; complete offline installation or full update |
| **Lite Pack (`*-lite.zip`)** | Excludes `resource/model/**/*.onnx` while keeping scripts, templates, anchors, dictionary, and data | `scripts/build-resource-pack.ps1 -NoModels` or Gradle `-PbundleModels=false`; smaller download for template/logic updates |

### Live Calibration Mode (3 Capture Modes + 51 Slots)

Open from the **Overlay Ball → Calibration Mode** or **Home / Settings → Calibration**. Captures stay strictly local in `cacheDir/calibration/` and are never uploaded:

- **3 Capture Modes**:
  1. **Immediate Capture**: Standard HUD elements (rod button, joystick, phone dock, dialogue bubble).
  2. **3-Second Countdown**: Time to switch back into the game to open popups, title screen, or hold a cast bobber.
  3. **5-Frame Burst (`300ms` interval)**: Transient cues such as golden `bite_icon`, red line tension, yellow tongs/bug icons, and rhythm banners.
- **51 Calibration Slots**: **`18` points + `33` ROIs** mapped with `MatchHeight` 9-grid safe-area scaling (`refHeight = 720.0`; reads `DisplayCutout` and gesture bar insets automatically in foreground mode, `0,0,0,0` on virtual display). Supports category filter chips, pinch-to-zoom, crosshair/corner drag, and one-tap PNG template cropping into `overrides/images/`.
- **1-Frame 4-Corner Auto-Calibration (`AutoCornerCalibrator`)**: On an idle overworld screenshot, tap **4-Corner Auto-Calibrate** to detect the top-left phone icon, top-right HUD cluster, right tool column, and bottom-left joystick offline, presenting a **preview confirmation dialog** before applying any offsets.
- **Offline Zip Export / Import**: Package `<piRoot>/overrides/` via Android SAF `.zip` for backup or sharing across identical device models. Imports run strict **zip-slip path traversal validation** before extracting.

> See the complete 51-slot reference table and recommended calibration order in [Calibration Guide](calibration-guide.md).

---

## Local MCP Server & BYOK AI Assistant

> **Strict Decoupling Statement**: The **Local MCP Server (`mcp/`)** and the **On-Device BYOK AI Assistant (`ai/`)** have **zero mutual dependency**. Both share only the protocol-agnostic `capability/` kernel, **both are off by default**, and each stores settings in its own `SharedPreferences` (`petit_mcp_settings` and `petit_ai_settings`), excluded from portable config exports. Disabling one never affects the other.

### Local MCP Server (`mcp/`, Off by Default)

Lets external desktop/local AI clients (Claude Code, Codex, Cursor, etc.) reuse PetitMeow's active backend and virtual display:

- **Pure Local, Zero Internet**: Built with zero third-party HTTP dependencies (Streamable HTTP) and never bundles or calls any LLM API.
- **51 Tools + 5 Read-Only Resources** (three independent permission tiers, hot-applied without restarting the listener):
  - `READ_ONLY` (**14 tools**, enabled once MCP turns on): setup status, task list, options, manual, backups, scrubbed logs, runtime health, anchor overrides, plus cached island map inspection (`list_cached_islands`, `get_island_map_summary` omitting `self_player_name`).
  - `CONFIG_WRITE` (**14 tools**, off by default): add/remove/reorder/update tasks, atomic batch updates (auto-backup), anchor overrides, in-memory `pipeline_override`, custom redeem codes, plus island map overrides (`set_map_overrides` with pre-write `user_overrides.backup.json` and atomic `revision++` hot-reload).
  - `VIRTUAL_DISPLAY_CONTROL` (**23 tools**, off by default): locked strictly to `MaaFwVirtualDisplay` (`displayId > 0`)—**unattended touch on primary `Display #0` is forbidden**; screenshots default to `mask_uid=true` (bottom-right UID blacked out). Underlying `--probe` now exposes 7 offline vision ops (incl. `nav_detect`).
  - **5 Read-Only Resources**: `petitmeow://status`, `petitmeow://tasks`, `petitmeow://anchors`, `petitmeow://templates`, `petitmeow://manual`.
- **Connection Methods**:
  - **`adb forward` Loopback Tunnel (Strongly Recommended)**: Binds only `127.0.0.1:18421`, bridged via the zero-dependency Python 3 stdio proxy `scripts/mcp/petitmeow_mcp_proxy.py` with a 64-character lowercase hex Bearer token.
  - **Opt-In LAN Binding**: Requires explicit risk confirmation dialog; listens on `0.0.0.0:<port>` over plaintext HTTP. **Use only temporarily on trusted private LANs—never on public Wi-Fi.**

> Full 51-tool catalog and JSON snippets are documented in [MCP Server Guide](mcp-guide.md).

### BYOK AI Assistant (`ai/`, Off by Default)

For users who want in-app troubleshooting powered by their own OpenAI-compatible API key (Bring Your Own Key):

- **Encrypted Key Storage**: Accepts `https://` endpoints (or explicit local loopback HTTP). API keys are encrypted via **`AndroidKeyStore` `AES/GCM/NoPadding`** (256-bit key, alias `maafw.ai-byok-key`, Keystore-generated 12-byte random IV per encryption). Exceptions and logs never emit plaintext or ciphertext fragments.
- **Explicit Consent Dialog**: No outbound API call occurs until you confirm `AiConsentDialog`.
- **Tool Approval Gate (`PendingToolApproval`)**: Read-only tools may run automatically in chat, while **every sensitive write or virtual-display control call pauses as an Approve/Reject card** displaying the tool name and redacted arguments. Approving grants only that single call's tier.
- **Scrubbed Log Diagnosis**: Logs pass through `TelemetryScrubber` before leaving the device.
- **Announcement Redeem-Code Extraction**: Extracts gift codes from pasted announcement text, masking raw codes by default with an optional reveal toggle.
- **VLM Slow-Path Fallback (Off by Default)**: Strictly limited to stuck-screen / unknown-popup recovery (never used for real-time fishing or navigation) under five hard guards:
  1. Requires master switch + consent + `vlmFallbackEnabled` + non-empty `visionModel`.
  2. **`≥ 15s` cooldown** (mutex-serialized) plus daily call quota.
  3. Forced **bottom-right UID blackout** (`UidMasker`) prior to JPEG encoding.
  4. **CAPTCHA / Anti-Bot Hard Block**: Any CAPTCHA, slider, or human-verification signal returns `BlockedCaptcha` with zero coordinates.
  5. **Default `ADVISE_ONLY`** text guidance; even under `SAFE_DISMISS`, hits on **payment, logout, consumption**, or out-of-bounds `1280×720` coordinates fail closed.

---

## Safety Guards & Privacy Settings

- **RAII `TouchGuard`**: Every press, move, and hold contact in the native agent is owned by `TouchGuard`. Normal exit, errors, timeouts, thermal pause, or emergency stop automatically release all active touches so inputs never stick.
- **Dual Volume-Key Emergency Stop (`300ms`)**: With the accessibility helper enabled, pressing **Volume Up + Volume Down within `300ms`** while a task is running (`isBusy`) immediately calls `stop()`, releases all contacts, and shows a toast.
- **Battery Thermal Guard** (thresholds customizable in Settings):
  - **`≥ 44.0°C` (`throttle`)**: Halves capture frame rate (`fps_scale = 0.5`: WaitBite `9 FPS`, Reel `13 FPS`) to cool down.
  - **`≥ 47.0°C` (`pause`)**: Stops active tasks, releases touches, and posts an overheat notification.
  - **`≤ 41.5°C` (`normal` hysteresis recovery)**: Restores normal rates (`2.5 FPS` idle/dialogue, `18 FPS` WaitBite, `26 FPS` Reel).
- **Dual-Opt-In Anonymous Telemetry (Both Strictly Off by Default)**: Powered by `sentry-android-core` with auto-init disabled (`isSendDefaultPii = false`, `isAttachViewHierarchy = false`, `traces_sample_rate = 0.0`). Both the master `telemetryEnabled` toggle and the secondary `telemetryAttachScreenshots` toggle **default to `false`**, each gated by its own consent dialog:
  - **Master `telemetryEnabled` only**: Uploads anonymized crash stacks, `TelemetryScrubber`-sanitized failure summaries, and scrubbed `run_metrics` (**zero screenshots by default**).
  - **Secondary `telemetryAttachScreenshots` explicitly enabled**: Allows a failure report to attach at most **1 JPEG (`<= 250 KiB`, `masked_error_snapshot.jpg`)** with the bottom-right UID masked via `UidMasker.maskBottomRightUid` prior to upload.
- **Cloud-Backup & Device-Transfer Exclusions**: Both `backup_rules.xml` (API ≤ 30) and `data_extraction_rules.xml` (API 31+) exclude `petit_mcp_settings.xml` (MCP Bearer token), `petit_ai_settings.xml` (encrypted BYOK AI key), and `unlock/` (recorded unlock gestures) from Android Auto Backup and device-to-device transfers.
- **`interface.json` URL Allowlist**: `scripts/build-resource-pack.ps1` and CI enforce a strict URL allowlist—only the top-level `github` repo URL and a standard HTTPS `telemetry.sentry.dsn` (with zero attachment sampling) are allowed; all other `http(s)://` URLs in keys or values fail validation.

---

## Updates, Logs & Diagnostics

### In-App Updates & ABI Matching

- Built-in GitHub Releases updater (`GitHubUpdate.kt` / `UpdateVersion.kt`) supports **SemVer 2.0.0 preview tags** (for example `v0.2.3-preview.<YYYYMMDD>.<commitCount>`) and strips download-table comment blocks from the release dialog.
- **Universal vs. `arm64-v8a` ABI Rule**:
  - Single-ABI installs (such as CI's `PetitMeow-<version>-arm64-v8a.apk`) pick matching ABI assets first (`arm64-v8a` → `arm64` → `aarch64`), falling back to `universal` if absent.
  - `universal` installs (APKs without ABI tags) **only match `universal` APKs** and never silently switch to a single-ABI split.
  - See [CI / CD Workflows](../dev/ci-workflows.md) for full release pipeline details.

### Log Export (Last 7 Days) & Run Diagnostics Inspector (`RunDiagnosticsSheet`)

- Every run writes a local diagnostic report to `<piRoot>/debug/runs/<run_id>/report.json` (**retaining the latest 30 runs**, bundled into the exported log ZIP).
- Open **`RunDiagnosticsSheet`** to inspect:
  - **Metrics**: live/summary FPS (`cur / P50 / P95`), thermal tier, steps, targets, and match score;
  - **Errors & hints**: contextual troubleshooting hints with one-tap **redacted copy**;
  - **UID-masked screenshot gallery**: pinch-to-zoom viewer for saved error/debug frames with the bottom-right UID blacked out.
- Export logs locally from Settings or the Logs screen. Per `petitmeow.pi-profile.yaml`, this bundles app logs, run reports, and agent **`debug/**/*.log` files from the last 7 days** into a user-chosen destination without uploading anything automatically.

### `PetitInspectUI` Offline Snapshot

- Expand the **`developer`** task group and run **`PetitInspectUI`** (optional label `Inspect_Tag`, default `manual`).
- Writes an offline **BMP diagnostic frame + OCR JSON report** under `<piRoot>/debug/inspect/` (`inspect_<tag>_<timestamp>.*`) for debugging coordinate offsets, OCR misses, or device adaptation issues.

---

## FAQ

### 1. Why must I avoid sending `keyevent 4` (Android Back)?

Sending `adb shell input keyevent 4` to the *Petit Planet* Android client **terminates the Unity process**. PetitMeow always exits overlays via the in-game `close_x` icon or fallback anchor; avoid sending `keyevent 4` in custom scripts or manual debugging.

### 2. Which MediaProjection option should I choose on Android 14–16?

When prompted during Accessibility backend startup, choose **Entire screen** instead of **A single app**, otherwise overlay transitions or system dialogs interrupt screen capture. Being re-prompted after restarting the service is a built-in Android 14–16 security restriction.

### 3. Android 13+ blocks the Accessibility service with "Restricted setting"?

Sideloaded APKs restrict Accessibility by default. Open Android **Settings → Apps → PetitMeow → `⋮` top-right menu → Allow restricted settings**, unlock with your PIN/biometrics, then return to **Accessibility → Downloaded apps** to enable the PetitMeow helper service.

### 4. Upgrading to a newer CI preview fails with a signature conflict?

`huanxin886/PetitMeow` now uses a persistent Release Keystore, so official previews and releases after `v0.2.3-preview.20261207.562` labeled with official Release signing install directly in place. A signature conflict means the installed APK came from an older ephemeral preview (`≤ v0.2.3-preview.20261207.562`), a local `debug.keystore` build, a PR trial build, or an unconfigured fork: export your calibration `.zip` and island map `.zip` backups first, uninstall the old APK, install the new build, and re-import your backups (future updates will upgrade in place).

### 5. Why is the CN mobile client locked at 30 FPS?

On the current CN Android client, **Settings → Graphics (`画面`)** exposes 13 items with no standalone FPS slider, locking rendering to 30 FPS. PetitMeow's bite detection, bobber aiming, and rhythm parser (`kLowFpsMedDtS = 0.034s`, default `replay_bias_ms = -15`) are tuned for 30 FPS; fine-tune `Rhythm_ReplayBiasMs` if beats land slightly early or late.

### 6. All taps appear shifted inward from HUD buttons?

Check **Phone → Settings → Graphics (`画面`) → `UI缩进` (UI Inset)** inside the game and set it to **`0.0`**. Non-zero inset pushes edge buttons inward away from default anchors. If you prefer keeping an inset for a punch-hole display, adjust slots in **Live Calibration Mode**.

### 7. `PetitStartApp` stays on the splash or login screen?

- Pure white/black loading screens are skipped patiently without false-positive HUD triggers.
- When a login, QR sign-in, agreement, or verification popup appears, the agent pauses safely in **`manual_login_guard`** so you can sign in manually. Increase `StartApp_TimeoutS` (default `300s`) if downloads take longer.

### 8. Android kills PetitMeow in the background during long AFK runs?

1. Set PetitMeow's battery usage to **Unrestricted** (also checked on the Schedule health banner).
2. Enable notifications on Android 13+ so the Foreground Service (FGS) stays visible.
3. On aggressive vendor ROMs (HyperOS / MIUI, ColorOS, OriginOS), lock PetitMeow in Recents and enable auto-start.

### 9. Where does `fish_n_640.onnx` go if a log mentions it is missing?

Place it at relative resource path **`model/detect/fishing/fish_n_640.onnx`** (`<piRoot>/resource/model/detect/fishing/fish_n_640.onnx`). It is **optional**—`-lite` packs omit `.onnx` files and fishing falls back automatically to multi-illuminant classical water segmentation. Required offline OCR files live under `model/ocr/{det.onnx, rec.onnx, keys.txt}`.

---

**Further Reading**: [Setup Backends](setup-backends.md) · [Calibration Guide](calibration-guide.md) · [MCP Server Guide](mcp-guide.md) · [Architecture & Repo Guide](../dev/architecture.md) · [CI / CD Workflows](../dev/ci-workflows.md) · [Mobile Asset & Navigation Index](../dev/mobile-asset-and-nav-index.md)
