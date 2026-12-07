# PetitMeow Architecture & Repository Guide

[简体中文](../../zh/dev/architecture.md) · **English** | [Home](../../../README.en.md) · [User Manual](../user/manual.md) · [Build Guide](../../../BUILDING.en.md)

This document summarizes PetitMeow's layered architecture, Gradle submodules, decoupled MCP / BYOK AI boundaries, self-contained C++20 Native Agent, and Project Interface V2 resource layout.

---

## 1. High-Level Architecture

```mermaid
flowchart LR
    UI["Jetpack Compose UI (:app)"] --> Cap["capability/ Protocol-Agnostic Kernel"]

    subgraph ExtMCP["External MCP Bridge (Default Off)"]
        Proxy["scripts/mcp/petitmeow_mcp_proxy.py (stdio)"] -->|"adb forward / opt-in LAN"| MCP["mcp/ Local Streamable HTTP (48 tools + 5 resources)"]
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
    Cap -->|"--probe 6 ops"| Agent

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
   - The static core library `petit_core` has zero OpenCV dependency and provides custom image ops, PNG decoding, multi-illuminant estimation, single-scale optical flow, water/fish segmentation, template matching, lightweight JSON parsing, virtual joystick, RAII `TouchGuard`, and thermal throttling.
   - The `arm64-v8a` executable `libpetit_agent.so` (enforced **16 KB `0x4000` ELF alignment**) **dynamically links only `libMaaAgentServer.so`** (plus standard Android `log` / `z` / `dl`); optional `fish_n_640.onnx` inference loads ONNX Runtime dynamically at runtime.
   - Exposes an offline **`--probe` protocol** (also built as the host binary `petit_probe`) supporting **6 offline vision operations**:
     - `inspect_water_vision`: Coastal/river segmentation, fish shadow, and beach pickup detection
     - `match_template_region`: Multi-scale template matching (`CCoeffNormed` + `1-SqDiffNormed`)
     - `sample_region_colors`: ROI BGR/HSV statistics, cream bubble, and dark-capsule ratios
     - `detect_incoming_call`: Top-right neighbor incoming-call red/green blob detection
     - `detect_game_state`: Single-frame whole-scene summary (dialogue, bubble, capsule, jump, bite, gold ring, bug/tongs, bobber, stamina, incoming call, fish shadows)
     - `test_template`: Crop a candidate template and score it across positive/negative frames
4. **3-Layer PI V2 Resource Resolution**
   - `overrides/` (user-calibrated `profiles/*.json` and `images/*.png`, preserved across APK upgrades and hot-imports) **>** hot-imported `resource.zip` **>** APK built-in `assets/pi.zip`.

---

## 2. Gradle Modules

| Module / Build | Path | Responsibility |
| :--- | :--- | :--- |
| `:app` | `app/` | Main Android client (Kotlin + Jetpack Compose + Material 3 + Koin + JNI `src/main/native/`), housing `capability/`, `mcp/`, `ai/`, `calibration/`, `accessibility/`, `privileged/`, `root/`, `telemetry/`, `update/`, and `ui/` |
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
│       │   ├── calibration/      # 51-slot live calibration & SAF zip export/import
│       │   ├── capability/       # Protocol-agnostic business kernel (sole layer shared by mcp/ & ai/)
│       │   ├── mcp/              # Independent local Streamable HTTP MCP server (48 tools + 5 resources, default off)
│       │   ├── overlay/          # FloatingX overlay ball, border, and screensaver
│       │   ├── privileged/       # Shizuku / Root lifecycle, permission gateway, watchdog
│       │   ├── project/          # PI V2 parsing, 3-layer loader, ETag description fetcher
│       │   ├── root/             # Root UserService bootstrap
│       │   ├── runner/           # MaaFramework task & queue runner
│       │   ├── schedule/         # Scheduled execution & health checks
│       │   ├── telemetry/        # Opt-in Sentry integration & TelemetryScrubber redaction
│       │   ├── ui/               # Compose screens (home, tasks, calibration, logs, schedules, settings)
│       │   └── update/           # GitHub Releases updater & SemVer 2.0.0 ABI asset matching
│       ├── native/               # JNI layer (custom_controller.cpp, bridge_*.cpp, agent_exec.c)
│       └── res/xml/              # backup_rules.xml, data_extraction_rules.xml, accessibility XML
├── agent/                        # Self-contained C++20 Native Agent (CMake + Ninja + CTest)
│   ├── CMakeLists.txt            # petit_core / libpetit_agent.so / petit_agent_tests / petit_probe
│   ├── include/petit/            # Public headers (coord_mapper, touch_guard, illuminant, vision, etc.)
│   ├── src/                      # Task state machines, vision modules, ONNX fish engine, --probe runner
│   └── tests/                    # Host unit tests & probe_main.cpp
├── resource/                     # PI V2 resource root (packaged into assets/pi.zip & standalone zips)
│   ├── interface.json            # 25 tasks / 5 groups / 5 presets / 97 options schema
│   ├── manifest.json             # Version, template counts & model SHA-256 manifest
│   ├── LICENSE & THIRD_PARTY_NOTICES.md
│   └── resource/
│       ├── data/redeem_codes.json            # 11 built-in CN beta redeem codes
│       ├── image/{dialogue,exploration,fishing,nav,rhythm,ui}/  # 37 touch visual templates
│       ├── model/ocr/{det.onnx,rec.onnx,keys.txt}               # PP-OCRv6 small (required)
│       ├── model/detect/fishing/fish_n_640.onnx                 # YOLOv8n fish shadow detector (optional)
│       ├── pipeline/*.json                   # 8 MaaFramework pipeline definitions
│       └── presets/default_anchors.json      # 18 points + 33 ROIs default safe-area anchors
├── ai/skills/petitmeow-setup/    # Setup skill (SKILL.md) for external AI MCP clients
├── scripts/                      # Build, validation & MCP proxy scripts
│   ├── build-agent.ps1           # Cross-compile arm64-v8a libpetit_agent.so & run host ctest
│   ├── build-resource-pack.ps1   # Build full / -lite zips, validate URL allowlist & SHA-256
│   ├── check_i18n_strings.py     # i18n literal check (with chinese_literal_allowlist.tsv)
│   ├── ci_preview_version.py     # SemVer 2.0.0 preview tag computation (with test_ci_preview_version.py)
│   ├── setup_maa_framework.py    # Fetch & cache pinned MaaFramework prebuilts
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

---

## 4. Security & Privacy Boundaries

| Boundary | Location | Enforcement |
| :--- | :--- | :--- |
| Anti-stuck touch | `agent/src/touch_guard.cpp` | RAII `TouchGuard` releases all contacts on exit, error, timeout, or emergency stop |
| Primary screen isolation | `capability/VirtualDisplayTools.kt` | `VIRTUAL_DISPLAY_CONTROL` locks to `displayId > 0`; forbids unattended touch on `Display #0` |
| UID redaction | `capability/UidMasker.kt` | MCP captures default to `mask_uid=true`; BYOK VLM always blacks out bottom-right UID before upload |
| Secrets & tokens | `ai/AiSecretCipher.kt` + `res/xml/*backup*` | `AndroidKeyStore` `AES/GCM/NoPadding` key wrapping; MCP/AI prefs & `unlock/` excluded from cloud backup & device transfer |
| Telemetry & logs | `telemetry/TelemetryScrubber.kt` | Opt-in only (default off); zero screenshot attachments (`failure_attachments_sample_rate = 0.0`); scrubbed prior to upload |
| Resource integrity | `scripts/build-resource-pack.ps1` + calibration import | Strict `interface.json` URL allowlist; model SHA-256 checks; zip-slip validation on calibration imports |
| CI PR gate | `.github/workflows/pr-check.yml` | Requires manual `pr-approval` review; `contents: read` only with zero secrets exposed |

---

## 5. `v0.3` Roadmap Note

- **Hybrid MaaFramework / C++20 Vision Pipeline**: Further separate declarative pipeline orchestration from high-frequency native C++20 vision/control kernels to simplify device adaptation and scene expansion.
- **Rectified Island Panorama & `PoseEstimator2D` Navigation**: Add automated in-game map-session tracking (wiring native `npc_aisashani.png` and neighbor pins), rectified island panorama caching, and closed-loop `PoseEstimator2D` localization, upgrading Galactic Bazaar bridge fishing from open-loop timed movement to closed-loop patrol.
- **Assets & Presets**: Capture the remaining event-gated native mobile templates (tracked in [Mobile Asset & Navigation Index](mobile-asset-and-nav-index.md)) and expand community offline calibration presets across aspect ratios.

---

**Related Guides**: [User Manual](../user/manual.md) · [Setup Backends](../user/setup-backends.md) · [Calibration Guide](../user/calibration-guide.md) · [MCP Server Guide](../user/mcp-guide.md) · [CI / CD Workflows](ci-workflows.md) · [Mobile Asset & Navigation Index](mobile-asset-and-nav-index.md)
