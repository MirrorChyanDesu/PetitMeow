# Changelog

[简体中文](CHANGELOG.md) · **English**

[Home](README.en.md) · [User Manual](docs/en/user/manual.md) · [Build Guide](BUILDING.en.md)

> **Versioning Note**: Built on `MaaFwApp` with full `AGPL-3.0-only` license and upstream attributions preserved, this repository now uses a clean squashed initial commit baseline with `VERSION_CODE_OFFSET = 560` so `versionCode` and `v0.2.3-preview.<YYYYMMDD>.<build>` stay strictly monotonic above earlier published previews (`553`/`554`). The first formal Git tag must be `>= v0.2.3`. The `0.1.0` and `0.2.0` sections below record PetitMeow's historical milestones and resource-pack versions (`resource/manifest.json`).

## [Unreleased]

### 📚 Documentation

- (Bilingual Overhaul) Rewrote and completed full Chinese/English documentation modeled on `architect9331/MaaPetit`'s layout and style across root docs (`README`, `CHANGELOG`, `BUILDING`) and `docs/` topic guides.
- (Issue & PR Templates) Added standardized bilingual GitHub Issue Forms under `.github/ISSUE_TEMPLATE/` (`bug_report.yml`, `feature_request.yml`, `calibration_feedback.yml`, `documentation.yml`, `config.yml`) and `.github/PULL_REQUEST_TEMPLATE.md`.
- (Asset Reference Sync) Synced stale `bubble_quote` / `dialogue_text` anchor ROI values and corrected the optional fish-shadow model path in documentation to `resource/model/detect/fishing/fish_n_640.onnx`.

### 🔧 CI & Engineering

- (Directory Layout) Grouped all 6 internal Gradle helper modules under `modules/` (keeping `:project` coordinates unchanged via `settings.gradle.kts`), moved the MCP stdio proxy under `scripts/mcp/`, organized `docs/` into mirrored `zh/{user,dev}` and `en/{user,dev}` trees with a bilingual `docs/README.md` index, and synced the `resource/model/detect/fishing/fish_n_640.onnx` path across all 3 `THIRD_PARTY_NOTICES.md` copies.
- (History Squash) Consolidated history into a clean GPG-signed initial commit (preserving full `AGPL-3.0-only` attributions), added `VERSION_CODE_OFFSET = 560` to prevent `versionCode` or preview downgrades, and wired MCP proxy unit tests into CI.
- (Repository Cleanup) Archived local `samples/`, build artifacts in `dist/`, and legacy upstream `MaaFwApp` template files.
- (Ignore Rules) Expanded `.gitignore` to cover local signing keys & credentials, Gradle/NDK/CMake outputs, capture caches, and scratch files.

## [0.2.3-preview.20261207.553] - 2026-12-07

### ✨ Features

- (Local MCP Server) Added a zero-dependency, default-off local Streamable HTTP (JSON-RPC 2.0) bridge under `mcp/` (listens on `127.0.0.1:18421` by default with opt-in LAN), rejecting any `Origin`, enforcing a `Host` allowlist, blocking HTTP 3xx redirects, using a 256-bit constant-time Bearer token, and running in a dedicated `specialUse` foreground service; shipped a pure-stdlib Python 3 PC stdio proxy (`scripts/mcp/petitmeow_mcp_proxy.py`) and agent skill under `ai/skills/`. (`e8b6a80`) @huanxin886
- (Capability Kernel) Added the protocol-agnostic `capability/` layer exposing **48 tools** (`READ_ONLY`: 12 / `CONFIG_WRITE`: 13 / `VIRTUAL_DISPLAY_CONTROL`: 23, hot-toggleable) and **5 read-only resources**, with AIDL `94..104` file-backed frame capture, `UidMasker`, 20-slot automatic config backup rotation, atomic batch edits, `OfflineOcrEngine` (MaaFramework PP-OCRv6), and `AgentProbeBridge`. (`e8b6a80`) @huanxin886
- (BYOK AI Assistant) Added a **fully decoupled, default-off** built-in BYOK AI assistant (`ai/`): encrypts user-supplied API keys with AndroidKeyStore `AES/GCM/NoPadding` (excluded from cloud backup/transfer), blocks redirects, requires explicit `MaaFloatingNoticeDialog` consent, and provides `PendingToolApproval`-gated chat, scrubbed log diagnosis, announcement gift-code extraction, and a default-off UID-masked VLM slow-path fallback (hard-blocking CAPTCHA, payment, and logout actions). (`e8b6a80`) @huanxin886
- (Offline Vision Probe) Added offline `libpetit_agent.so --probe` CLI support (6 vision ops, NDK 29 16KB page-aligned) for repeatable off-device template and segmentation checks. (`e8b6a80`) @huanxin886
- (Structured Live Logs) Added the stdout `@@PETIT:INFO|OK|WARN|ERR@@` structured log channel routed to the default progress tab, adding live Chinese progress updates, heartbeats, summaries, cancellation fixes, and counters across all 24 C++ custom actions. (`072219e`) @huanxin886
- (Mobile Auto-Pickup) Completed mobile auto-pickup/gather (Android equivalent of desktop auto-`[F]`): opaque charcoal-brown capsule detector + OCR gating + expanded safe interaction labels (including harvest, shake tree, and dig). (`072219e`) @huanxin886
- (Opt-In Diagnostics) Added default-off opt-in crash and scrubbed failure diagnostics via `sentry-android-core` `8.58.0` (compatible with self-hosted GlitchTip), disabling auto-init in `AndroidManifest.xml`, enforcing zero screenshots/attachments (`failure_attachments_sample_rate = 0.0`), scrubbing PII locally, and requiring informed consent. (`072219e`) @huanxin886

### 🚀 Improvements

- (Native Mobile Templates) Captured safe UI screens on `MaaFwVirtualDisplay` (`1280×720`) and replaced **17/37** templates with native mobile crops: first 14 templates (completing all `fishing/` and `nav/` templates, `112/112 PASS` on C++ probe) plus 3 native dialogue templates (`0/194 FP`); synced verified anchors including `camera_drag_center (660, 290)`, `jump_button (992, 411)`, `bubble_quote`, and `dialogue_text`. (`072219e`, `e8b6a80`) @huanxin886
- (Fishing & Overlay Guards) Ported the flexible HSV connected-component incoming-call detector (`0/199 FP`) with 1.5s-throttled auto-hangup across fishing/patrol tasks; tightened monthly-card blocking overlay guards; improved single-finger bobber aim joystick & cancel swipe, tool-bar diff guard against accidental StarBay taps, cast-button gold-ring bite fallback (`0/149 FP`), 0.42s hold-release tongs/bug catch with rival-margin checks, segmented `drag_camera`, joystick mask, and coastal collectible steering. (`072219e`, `e8b6a80`) @huanxin886
- (Workspace UI) Docked `RunLogPanel` at the bottom of `TaskWorkspace` (full/split/collapsed toggles + bottom summary bar) and attached trailing inter-task `Info` lines to the following task card in `RunLogRows`; switched the welcome announcement from a bottom sheet to a centered floating `MaaAnnouncementDialog` (1085/1085 i18n keys). (`1591900`) @huanxin886
- (Updates & Compliance) Defaulted the in-app update source to GitHub Releases (disabling empty-RID channels); bundled verbatim `AGPL-3.0-only` `LICENSE` and `THIRD_PARTY_NOTICES.md` viewable via `MaaFloatingNoticeDialog`; removed PC keycap wording from `resource/interface.json` welcome messages and descriptions. (`072219e`, `3db9737`) @huanxin886

### 🐛 Bug Fixes

- (White-Splash False HUD Match) Fixed IEEE-754 float32 truncation and integral-image cancellation in `image_match.cpp` `CCoeffNormed` that scored solid white (`255`) splash screens as `+1.0`: added minimum-variance guards on all 3 paths and required patch std `>= 12` in `TemplateHudProbe::rod_match_score`. Hardened `PetitStartGame` against health notices, loading screens, privacy prompts, and post-entry popups, gating icon-only HUD fallback on non-blank screens (`center std >= 18` and entered or `>= 8s` elapsed; 34/34 C++ tests passing). (`1591900`) @huanxin886
- (Mobile Routine Layout) Adapted phone menu navigation, multi-scale UI template matching, and gift-code redemption flows to the mobile layout with regression tests in `test_v2_tasks.cpp` and `CoordMathTest.kt`. (`9e34a9c`) @huanxin886
- (Privileged Backend Race) Started the connection coroutine lazily after storing `activeLaunch` in `ProcessServiceConnectorBackend.kt`. (`7ed2cca`) @huanxin886
- (Capability & AI Fixes) Resolved a state-sync race in `RoutingRunnerPort.start()`, fixed `AiChatOrchestrator` `tool_calls` closure and `CancellationException` propagation, blocked C++ backslash path traversal, and tightened the monthly-card promo guard. (`e8b6a80`) @huanxin886

### 📚 Documentation

- (Guides & Asset Index) Added [docs/en/dev/mobile-asset-and-nav-index.md](docs/en/dev/mobile-asset-and-nav-index.md) (37-template asset index & navigation comparison), [docs/en/dev/ci-workflows.md](docs/en/dev/ci-workflows.md), and [docs/en/user/mcp-guide.md](docs/en/user/mcp-guide.md) (48 tools + 5 resources). (`072219e`, `3db9737`, `e8b6a80`) @huanxin886

### 🔧 CI & Engineering

- (CI/CD Workflows) Added `_build-and-check.yml` (reusable checks/build/packaging), `ci.yml` (push builds), `pr-check.yml` (`environment: pr-approval` manual gate, zero secrets), `nightly-preview.yml` (daily 03:00 UTC+8 conditional fallback pre-release), `release.yml` (signed tag releases), and `scripts/ci_preview_version.py` with unit tests. (`3db9737`) @huanxin886
- (Auto Pre-Release on Push) Extended `ci.yml` to publish GitHub Pre-releases directly on `main` push without rebuilding, using idempotent `<!-- petitmeow-commit: <sha> -->` markers so `nightly-preview.yml` skips already-published commits. (`959a092`) @huanxin886
- (Cross-Platform & LF Fixes) Fixed Windows backslash paths in `build-agent.ps1` and `build-resource-pack.ps1` for Linux `pwsh`, stripped UTF-8 BOM from `build-agent.ps1`, and enforced cross-platform 16KB (`0x4000`) ELF `PT_LOAD` alignment checks; added `.gitattributes` locking LF endings for `keys.txt`, `data/*.json`, all 3 copies of `THIRD_PARTY_NOTICES.md`, `gradlew`, and `*.sh`; honored `-Pbuild.releaseAbi` precedence in `BuildSettings.kt`; replaced hardcoded Windows paths in C++ unit tests with `PETIT_REPO_RESOURCE_DIR`; switched CI to preinstalled Android `cmdline-tools` (instead of `setup-android@v3`) and pinned `platforms;android-37.0` + `build-tools;36.1.0`. (`3db9737`, `614a5a8`, `a3c9507`, `355f250`, `15c28cc`) @huanxin886

## [0.2.0] - 2026-12-06

### ✨ Features

- (Task Matrix Expansion) Expanded the MAA PI V2 resource pack to **5 groups, 25 tasks, 5 one-click presets, 97 options**, and **51 calibration slots** (18 points + 33 ROIs across 10 category chips, 1081/1081 i18n keys). (`f01a3ca`) @huanxin886
- (Launch State Machine) Upgraded `PetitStartApp` → `PetitStartGame`: taps start/enter buttons, handles hot-updates/restarts with optional auto-relaunch, pauses safely on login/SMS prompts, dismisses post-entry popups, and requires 2 consecutive main-world HUD frames before succeeding. (`f01a3ca`) @huanxin886
- (C++20 Agent Expansion) Expanded to 24 custom actions (33/33 host unit tests passing, 16KB-aligned `arm64-v8a`):
  - Multi-touch `VirtualJoystick` (`contact 0` stick, `contact 1` camera drag, `contact 2` actions, RAII `TouchGuard`, Accessibility single-touch fallback).
  - Full routine claims (mailbox, event center with forbidden spend-keyword guard, footprints, encyclopedia, bazaar daily, 11 built-in open-beta gift codes, NPC chat).
  - Coastal, river, and bazaar-bridge patrol fishing; multi-illuminant water & fish-shadow fusion (dropping the hard `B-G >= 12` lock); `NeuralNetworkDetect` wiring for `model/detect/fishing/fish_n_640.onnx`.
  - Timed dual-lane anti-wade coastal pickup, 3D beacon navigation, 11-level priority exploration assist (cooking / pickup / bug catch / tongs / 30 FPS rhythm / auto-reel), and `PetitInspectUI` offline diagnostic snapshots. (`f01a3ca`) @huanxin886

### 🚀 Improvements

- (30 FPS Mobile Tuning) Muted `<30 FPS` low-framerate warnings in `GameFpsWatcher` (keeping the live FPS badge) and lowered `TapHoldPolicy` `PAD_BELOW_FPS` from `30f` to `18f`. (`f01a3ca`) @huanxin886
- (Tab-Switch Performance) Moved `ResourcePackManager.isCustomPackInstalled()` and `ThermalPreferences.load()` off the main thread onto `Dispatchers.IO` with `collectAsStateWithLifecycle()`; kept all 4 top-level `HorizontalPager` tabs alive 350ms after first frame; registered the `MediaProjection` launcher only on the `ACCESSIBILITY` backend; gated debug Compose tracing behind `-PenableComposeTracing=true`. (`bc1d4fd`) @huanxin886

### 🔧 CI & Engineering

- (NDK 29 & Verified Package Name) Preferred **Android NDK 29+ (LLVM 20)** in `scripts/build-agent.ps1` to prevent NDK 27 (LLVM 18) `llvm-strip` from corrupting `patchelf` 16KB `PT_LOAD` alignment on `libopencv_world4.so`; set default `PetitStartApp` / `PetitStopApp` target package to verified CN package `com.miHoYo.Planet`. (`bc1d4fd`) @huanxin886

## [0.1.0] - 2026-12-06

### ✨ Features

- (Initial Android MVP) Forked from `Aliothmoon/MaaFwApp` and branded as **PetitMeow** (`io.github.huanxin886.petitmeow`) under `AGPL-3.0-only`, complete with `THIRD_PARTY_NOTICES.md` and `licenses/`. (`65c671b`) @huanxin886
- (Zero-Telemetry Hardening) Stripped upstream default telemetry and disabled `autoCheckUpdate` by default for zero silent network traffic. (`65c671b`) @huanxin886
- (Three Backends) Added a third backend — **AccessibilityService + MediaProjection** via MaaFramework `CustomController` JNI (`libcustom_controller.so`) — alongside Shizuku and Root. (`65c671b`) @huanxin886
- (C++20 Native Agent) Introduced self-contained `agent/` → `libpetit_agent.so` (16KB page-aligned) with `MatchHeight` safe-area `CoordMapper`, 3-layer `ResourceResolver`, RAII `TouchGuard`, `BackendCapability` adaptive pacing, sunset-aware bite & red-line gentle-tap fishing, zero-hunger auto-eat, auto-dialogue, and reserved `FishOnnxDetector` interface. (`65c671b`) @huanxin886
- (Live Calibration UI) Added freeze-frame calibration UI (instant / 3s / 5-frame burst capture, pinch-zoom, drag-editing for points/ROIs, PNG template cropping, offline `.zip` import/export). (`65c671b`) @huanxin886
- (3-Layer Resource Pack & Safety Guards) Shipped decoupled MAA PI V2 resource pack (37 keyless templates, `PP-OCRv6 small`, `fish_n_640.onnx`), SAF hot-import preserving `overrides/`, and `-PbundleModels=false` flag; added `RunForegroundService` battery thermal guard (`≥44°C` throttle / `≥47°C` pause) and dual volume-key emergency stop. (`65c671b`) @huanxin886
