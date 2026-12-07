# PetitMeow Architecture & Repository Guide

[简体中文](../../zh/dev/architecture.md) · **English** | [Home](../../../README.en.md) · [User Manual](../user/manual.md) · [Build Guide](../../../BUILDING.en.md)

This document summarizes PetitMeow's layered architecture, Gradle submodules, decoupled MCP / BYOK AI boundaries, self-contained C++20 Native Agent, and Project Interface V2 resource layout.

---

## 1. High-Level Architecture

```mermaid
flowchart LR
    UI["Jetpack Compose UI (:app)"] --> Cap["capability/ Protocol-Agnostic Kernel"]

    subgraph ExtMCP["External MCP Bridge (Default Off)"]
        Proxy["scripts/mcp/petitmeow_mcp_proxy.py (stdio)"] -->|"adb forward / opt-in LAN"| MCP["mcp/ Local Streamable HTTP (51 tools + 5 resources)"]
    end

    subgraph OnDeviceAI["On-Device BYOK AI Assistant (Default Off)"]
        AI["ai/ OpenAI-Compatible Client + Keystore AES-GCM + Approval Gate + VLM Fallback"]
    end

    MCP --> Cap
    AI --> Cap

    Cap --> Runner["MaaFramework v5.16.1 Runner"]
    Runner --> Priv["Shizuku / Root (MaaAndroidNativeController + Virtual Display 720P/1080P)"]
    Runner --> A11y["Accessibility + MediaProjection (MaaCustomController JNI)"]
    Runner -->|"IPC"| Agent["agent/ libpetit_agent.so (C++20, links only libMaaAgentServer.so)"]
    Cap -->|"--probe 7 ops"| Agent

    subgraph PIV2["3-Layer PI V2 Resource Resolution"]
        Res1["1. overrides/ (Calibration & Cropped Templates)"] --> Res2["2. Hot-Imported resource.zip"] --> Res3["3. Built-In assets/pi.zip"]
    end

    Agent --> PIV2
```

### Core Design Principles

1. **Protocol-Agnostic `capability/` Kernel with Zero-Coupling Adapters**
   - `com.aliothmoon.maafw.capability` implements all shared operations: atomic task config mutations, scrubbed log reads, runtime health checks, offline OCR, UID masking, `AgentProbeBridge`, virtual display lifecycle, and guarded touch input.
   - `mcp/` and `ai/` have **zero mutual dependency**, are **both off by default**, persist settings in separate `SharedPreferences` files (`petit_mcp_settings` and `petit_ai_settings`), are excluded from portable config exports, and are blocked from Android cloud backup and device transfer.
2. **Unified Dual Control Backends**
   - **Shizuku / Root**: Bridges privileged processes to `MaaAndroidNativeController`, enabling Android 10+ background virtual displays (`MaaFwVirtualDisplay`, `720P` `1280×720 @ 240dpi` / `1080P` `1920×1080 @ 280dpi`) and up to 5 concurrent touch contacts.
   - **Accessibility + MediaProjection**: Registers `MaaCustomController` JNI callbacks via `app/src/main/native/custom_controller.cpp`, dispatching strokes through `AccessibilityService.dispatchGesture()` with API 26+ `willContinue` continuation. The agent automatically degrades to foreground single-touch moves and conservative red-line pulses (`85ms / 195ms`).
3. **Self-Contained C++20 Native Agent (`agent/`)**
   - The static core library `petit_core` has zero OpenCV dependency and provides **27 C++ custom actions**, exact integer SAT + zero-drift variance + ARMv8-A NEON + `2×` pyramid template matching (`image_match.cpp`), PNG decoding, multi-illuminant estimation, single-scale optical flow, water/fish segmentation, `WaitBite` `<2,000 px` gatekeeper pre-check and `Reel` `±96×±64` dynamic tracking window, island panorama mapping & navigation (`nav/`), lightweight JSON parsing, virtual joystick, RAII `TouchGuard`, and thermal throttling (normal `WaitBite 18 FPS` / `Reel 26 FPS`, throttled `9 / 13 FPS`).
   - The `arm64-v8a` executable `libpetit_agent.so` (enforced **16 KB `0x4000` ELF alignment**) **dynamically links only `libMaaAgentServer.so`** (plus standard Android `log` / `z` / `dl`); optional `fish_n_640.onnx` inference includes HUD joystick/button pre-masking and `InferenceEp` (`auto/cpu/ncnn`), loading ONNX Runtime dynamically at runtime.
   - Exposes an offline **`--probe` protocol** (also built as the host binary `petit_probe`) supporting **7 offline vision operations**:
     - `inspect_water_vision`: Coastal/river segmentation, fish shadow, and beach pickup detection
     - `match_template_region`: Multi-scale template matching (`CCoeffNormed` + `1-SqDiffNormed`)
     - `sample_region_colors`: ROI BGR/HSV statistics, cream bubble, and dark-capsule ratios
     - `detect_incoming_call`: Top-right neighbor incoming-call red/green blob detection
     - `detect_game_state`: Single-frame whole-scene summary (dialogue, bubble, capsule, jump, bite, gold ring, bug/tongs, bobber, stamina, incoming call, fish shadows)
     - `test_template`: Crop a candidate template and score it across positive/negative frames
     - `nav_detect`: Offline map/navigation detector (`mode = objects | arrow | dhash | all` for voxel objects, player arrow, and island fingerprint)
4. **3-Layer PI V2 Resource Resolution**
   - `overrides/` (user-calibrated `profiles/*.json` and `images/*.png`, preserved across APK upgrades and hot-imports) **>** hot-imported `resource.zip` **>** APK built-in `assets/pi.zip`.

---

## 2. Gradle Modules

| Module / Build | Path | Responsibility |
| :--- | :--- | :--- |
| `:app` | `app/` | Main Android client (Kotlin + Jetpack Compose + Material 3 + Koin + JNI `src/main/native/`), housing `capability/`, `mcp/`, `ai/`, `map/`, `calibration/`, `accessibility/`, `overlay/`, `privileged/`, `root/`, `telemetry/`, `update/`, and `ui/` |
| `:hidden-api` | `modules/hidden-api/` | Compile-only Android hidden API stubs (also mocked in JVM unit tests) for privileged virtual display and input APIs |
| `:annotation-api` | `modules/annotation-api/` | Preferences DataStore schema annotations (`@PrefSchema` / `@PrefKey`) |
| `:ksp-processor` | `modules/ksp-processor/` | KSP code generator producing type-safe DataStore accessors |
| `:semi-icons` | `modules/semi-icons/` | Semi Design vector drawables and `SemiIconRes` bindings |
| `:macrobenchmark` | `modules/macrobenchmark/` | On-device performance benchmarks and Baseline Profile producer (`mergeIntoMain = true`) |
| `:testapp` | `modules/testapp/` | Minimal landscape text-input target app used for on-device end-to-end control verification (e.g., `InputText`) |
| `build-logic` | `build-logic/` | Included build hosting convention plugins (`maafw.android.*`, `maafw.pi.assets`, `maafw.agent.runtime`, `PiAssetsValidator`, `VerifyR8KeepsTask`, `GitVersion`) |

> SDK and toolchain baselines are centralized in `build-logic`'s `AndroidCommon.kt`: `compileSdk = 37`, `targetSdk = 36`, `minSdk = 28`, Java / Kotlin JVM target `17`. MaaFramework is pinned in `.maafwversion` (`v5.16.1`).

---

## 3. Repository Layout

```text
PetitMeow/
├── app/                          # Main Android app (Compose UI / Koin / backends / MCP / AI)
│   └── src/main/
│       ├── java/com/aliothmoon/maafw/
│       │   ├── accessibility/    # Accessibility controller bridge & MediaProjection capture session
│       │   ├── ai/               # Independent BYOK AI assistant (default off; Keystore AES-GCM / approvals / VLM)
│       │   ├── bridge/           # Privileged input & screen capture bridge
│       │   ├── calibration/      # 51-slot live calibration, AutoCornerCalibrator (1-frame 4-corner) & SAF zip
│       │   ├── capability/       # Protocol-agnostic kernel (incl. IslandMapTools; sole layer shared by mcp/ & ai/)
│       │   ├── map/              # Island map models/repo, interactive canvas, box-select editor & ViewModel
│       │   ├── mcp/              # Independent local Streamable HTTP MCP server (51 tools + 5 resources, default off)
│       │   ├── overlay/          # FloatingX ball, FloatingMinimapController, border, and screensaver
│       │   ├── privileged/       # Shizuku / Root lifecycle, permission gateway, watchdog
│       │   ├── project/          # PI V2 parsing, 3-layer loader, ETag description fetcher
│       │   ├── root/             # Root UserService bootstrap
│       │   ├── runner/           # MaaFramework task/queue runner & LiveRunMetrics (@@PETIT:METRIC@@)
│       │   ├── schedule/         # Scheduled execution & health checks
│       │   ├── telemetry/        # Dual-opt-in Sentry, TelemetryScrubber & RunDiagnosticsStore (30-run retention)
│       │   ├── ui/               # Compose screens (home, tasks FilterChips + LiveMinimapCard + RunDiagnosticsSheet, calibration, logs, schedules, settings)
│       │   └── update/           # GitHub Releases updater & SemVer 2.0.0 ABI asset matching
│       ├── native/               # JNI layer (custom_controller.cpp, bridge_*.cpp, agent_exec.c)
│       └── res/xml/              # backup_rules.xml, data_extraction_rules.xml, accessibility XML
├── agent/                        # Self-contained C++20 Native Agent (CMake + Ninja + CTest)
│   ├── CMakeLists.txt            # petit_core / libpetit_agent.so / petit_agent_tests / petit_probe
│   ├── include/petit/            # Public headers (incl. nav/ with nav_types + 6 module headers)
│   ├── src/                      # 27 custom actions, vision kernels, ONNX fish engine & --probe (7 ops)
│   │   └── nav/                  # 6 modules: homography_stitch / island_cache / pose_estimator / route_planner / task_nav_actions / voxel_detector
│   └── tests/                    # Host unit tests & probe_main.cpp
├── resource/                     # PI V2 resource root (packaged into assets/pi.zip & standalone zips)
│   ├── interface.json            # 28 tasks / 6 groups / 6 presets / 120 options schema
│   ├── manifest.json             # Version, template counts & model SHA-256 manifest
│   ├── LICENSE & THIRD_PARTY_NOTICES.md
│   └── resource/
│       ├── data/redeem_codes.json            # 11 built-in CN beta redeem codes
│       ├── image/{dialogue,exploration,fishing,nav,rhythm,ui}/  # 37 touch visual templates
│       ├── model/ocr/{det.onnx,rec.onnx,keys.txt}               # PP-OCRv6 small (required)
│       ├── model/detect/fishing/fish_n_640.onnx                 # YOLOv8n fish shadow detector (optional)
│       ├── pipeline/*.json                   # 9 MaaFramework pipeline definitions (incl. nav_map.json)
│       └── presets/default_anchors.json      # 18 points + 33 ROIs default safe-area anchors
├── ai/skills/petitmeow-setup/    # Setup skill (SKILL.md) for external AI MCP clients
├── scripts/                      # Build, validation, benchmark & MCP proxy scripts
│   ├── build-agent.ps1           # Cross-compile arm64-v8a libpetit_agent.so & run host ctest
│   ├── build-resource-pack.ps1   # Build full / -lite zips, validate URL allowlist & SHA-256
│   ├── check_i18n_strings.py     # i18n literal check (with chinese_literal_allowlist.tsv)
│   ├── ci_preview_version.py     # SemVer 2.0.0 preview tag computation (with test_ci_preview_version.py)
│   ├── setup_maa_framework.py    # Fetch & cache pinned MaaFramework prebuilts
│   ├── vision_benchmark.py       # Offline vision benchmark (0 FP hard gate, schema & unit tests)
│   └── mcp/                      # Stdlib-only Python 3 MCP stdio proxy & tests
│       ├── petitmeow_mcp_proxy.py
│       └── test_petitmeow_mcp_proxy.py
├── build-logic/                  # Gradle convention plugins, R8 keep check & PI validator
├── gradle/                       # Gradle wrapper & libs.versions.toml
├── licenses/                     # Upstream & third-party license texts
├── modules/                      # Internal Gradle helper modules (same :project paths)
│   └── {annotation-api,hidden-api,ksp-processor,macrobenchmark,semi-icons,testapp}/
├── docs/                         # Categorized bilingual docs (README.md + zh/{user,dev} + en/{user,dev})
├── .github/                      # CI/CD workflows & bilingual ISSUE_TEMPLATE / PR template
├── petitmeow.pi-profile.yaml     # PI V2 packaging profile, virtual display presets & log rules
└── THIRD_PARTY_NOTICES.md        # Third-party attributions & checksums (3-copy LF synced)
```

### Runtime Island Cache Disk Schema (`<piRoot>/cache/islands/<island_id>/`)

C++ `island_cache` and Kotlin `IslandMapRepository` share one atomic on-disk directory (OOM-safe `pano_rect.png` decode capped at `<= 2048px`):

| File | Purpose |
| :--- | :--- |
| `pano_rect.png` | Rectified orthographic island panorama stitched via `H_rect` and serpentine sweep |
| `pano_meta.json` | Island metadata, dimensions, fingerprint, and update timestamp (MCP summary omits `self_player_name`, emits `has_self_player_name`) |
| `grid.bin` | Traversability / cost grid (binary magic `"PMGD"`, version `1`, optional compression) |
| `objects.json` | Trees, fruit trees, obstacles, and objects detected by `ClassicalVoxelObjectDetector` |
| `user_overrides.json` | User edits (`include_zones` whitelist, `exclude_zones` blacklist, `excluded_ids`, `force_included_ids`, type overrides, block cells, and monotonic `revision` for zero-restart agent hot-reload) |
| `user_overrides.backup.json` | Pre-write atomic backup written by `set_map_overrides` |
| `calibration.json` | Per-island speed / camera safe-ray auto-calibration constants |
| `daily_progress.json` | Daily woodcutting / fruit-shake progress (resets at `06:00` UTC+8) |
| `minimap_state.json` | Live pose, target, and planned route snapshot rendered by `LiveMinimapCard` and `FloatingMinimapController` |

---

## 4. Security & Privacy Boundaries

| Boundary | Location | Enforcement |
| :--- | :--- | :--- |
| Anti-stuck touch | `agent/src/touch_guard.cpp` | RAII `TouchGuard` releases all contacts on exit, error, timeout, or emergency stop |
| Primary screen isolation | `capability/VirtualDisplayTools.kt` + `overlay/FloatingMinimapController.kt` | `VIRTUAL_DISPLAY_CONTROL` locks to `displayId > 0` (forbids unattended touch on `Display #0`); `FloatingMinimapController` requires `(shizuku\|root) && activeVirtualDisplayId > 0` and auto-dismisses at process level on `accessibility` |
| UID redaction | `capability/UidMasker.kt` | MCP captures default to `mask_uid=true`; BYOK VLM, `RunDiagnosticsSheet`, and optional failure snapshot uploads always black out the bottom-right UID |
| Secrets & tokens | `ai/AiSecretCipher.kt` + `res/xml/*backup*` | `AndroidKeyStore` `AES/GCM/NoPadding` key wrapping; MCP/AI prefs & `unlock/` excluded from cloud backup & device transfer |
| Telemetry & logs | `telemetry/TelemetryController.kt` + `TelemetryScrubber.kt` | **Dual opt-in (both default off)**: master `telemetryEnabled` enriches failures with scrubbed `run_metrics` (**zero screenshots by default**); only when the separate `telemetryAttachScreenshots` toggle is explicitly consented does a failure attach at most 1 JPEG (`<= 250 KiB`, `masked_error_snapshot.jpg`) masked via `UidMasker.maskBottomRightUid` (`isSendDefaultPii=false`, `isAttachViewHierarchy=false`) |
| Resource integrity | `scripts/build-resource-pack.ps1` + calibration import | Strict `interface.json` URL allowlist; model SHA-256 checks; zip-slip validation on calibration imports |
| CI PR gate | `.github/workflows/pr-check.yml` | Requires manual `pr-approval` review; `contents: read` only with zero secrets exposed |

---

## 5. `v0.3` Evolution Status

- **Landed (M1–M3 Core Milestones + Task UI / Diagnostics / Dual-Opt-In Telemetry)**:
  - **M1 Vision Hot Path & Benchmark**: Exact integer SAT + zero-drift variance + ARMv8-A NEON + `2×` pyramid in `image_match.cpp`; `ThermalPolicy` raised to `WaitBite 18 FPS / Reel 26 FPS` (throttled `9 / 13 FPS`); `WaitBite` `<2,000 px` gatekeeper and `Reel` `±96×±64` dynamic tracking window; `fish_n_640.onnx` HUD pre-mask + `InferenceEp` (`auto/cpu/ncnn`); fixed `detect_beach_collectibles` (`66a_coral_near` `0→3`, `0 FP` on 128 negatives); added offline `scripts/vision_benchmark.py` (`0 FP` hard gate).
  - **M2 C++20 Mapping & Navigation Engine**: 6 modules under `agent/src/nav/` (`H_rect` trapezoid rectification & serpentine stitch, `IslandPanoramaCache`, `PoseEstimator2D`, `ClassicalVoxelObjectDetector`, connected-component 2-opt TSP + weighted A\*), adding `nav_map.json`, `PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting`, and `--probe nav_detect`.
  - **M3 Dual-Mode Minimap, Editor & 4-Corner Auto-Cal**: `IslandMapEditorScreen` + `LiveMinimapCard` (with `include_zones` whitelist "chop only selected zones" and `revision++` hot-reload), `FloatingMinimapController`, `AutoCornerCalibrator`, `RunDiagnosticsStore` / `RunDiagnosticsSheet`, `LiveRunMetrics`, and 3 MCP map tools (51 tools total).
- **Next Steps (M4–M5)**:
  - **M4 Legacy Task Migration**: Migrate coastal/river/bridge fishing, coastal pickup, bug catching, and NPC navigation onto `IslandPanoramaCache` + `PoseEstimator2D` closed-loop localization (wiring native `npc_aisashani.png`).
  - **M5 Multi-Class ONNX & Gated Assets**: Fine-tune and slim a multi-class ONNX detector and capture the remaining 20/37 scene-gated native mobile templates (tracked in [Mobile Asset & Navigation Index](mobile-asset-and-nav-index.md)).

---

**Related Guides**: [User Manual](../user/manual.md) · [Setup Backends](../user/setup-backends.md) · [Calibration Guide](../user/calibration-guide.md) · [MCP Server Guide](../user/mcp-guide.md) · [CI / CD Workflows](ci-workflows.md) · [Mobile Asset & Navigation Index](mobile-asset-and-nav-index.md)
