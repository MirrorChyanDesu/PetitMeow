# Building for Android (arm64-v8a)

[简体中文](BUILDING.md) · **English**

[Home](README.en.md) · [User Manual](docs/en/user/manual.md) · [Changelog](CHANGELOG.en.md) · [Architecture](docs/en/dev/architecture.md)

This guide covers the local Android (`arm64-v8a`) build environment, the 4-step clean build flow, host checks & unit tests, GitHub Actions CI/CD signing, and model/license synchronization rules for PetitMeow.

## Prerequisites

- **OS**: Windows 10/11 x64, Linux x64, or macOS (CI runs on `ubuntu-latest`).
- **JDK 17**: Eclipse Temurin 17 recommended. The Gradle wrapper pins **Gradle 9.4.1** with **AGP 9.2.1** and **Kotlin 2.3.21**.
- **Android SDK** (`compileSdk 37` / `targetSdk 36` / `minSdk 28`, Android 9+):
  - `platforms;android-37.0`
  - `build-tools;36.1.0`
  - `cmake;3.22.1`
- **Android NDK 29 (strongly recommended: `29.0.13599879`, LLVM 20)**.

> [!CAUTION]
> **Why Android NDK 29 is required (do NOT use NDK 27)**: The `llvm-strip` bundled in NDK 27 (LLVM 18) corrupts the 16KB (`0x4000`) ELF `PT_LOAD` page alignment of `patchelf`-processed `libopencv_world4.so`, causing linker load errors on Android 15/16+ 16KB-page devices and failing CI/Release verification. `scripts/build-agent.ps1` auto-prefers `ndk/29.0.13599879`; for Gradle builds, also set `BUILD_NDK_VERSION=29.0.13599879` (or `build.ndkVersion=29.0.13599879` in `local.properties`).

- **PowerShell 7+ (`pwsh`)**: Required to execute `scripts/*.ps1`.

> [!WARNING]
> **Never use Windows PowerShell 5.1 (`powershell.exe`)**: PowerShell 5.1 decodes BOM-less UTF-8 scripts using the system ANSI code page, corrupting Chinese strings. All scripts enforce PowerShell 7+ — always invoke `pwsh -NoProfile -File ...`.

- **Python 3** (CI uses **3.12**): Fetches prebuilt MaaFramework binaries and runs i18n checks and Python unit tests.
- **CMake (3.22+) + Ninja**: Builds the C++20 Native Agent and host tests. Running `-HostOnly` tests also requires a local C++20 compiler and `zlib` headers (Linux: `g++` + `zlib1g-dev`; Windows: WinLibs MinGW64 + Ninja).
- **`unzip`** (Linux / macOS, for extracting MaaFramework SDK headers; Windows uses built-in extraction).

Install the required Android SDK packages via `sdkmanager`:

```bash
sdkmanager --sdk_root="${ANDROID_HOME}" --install \
  "platforms;android-37.0" \
  "build-tools;36.1.0" \
  "cmake;3.22.1" \
  "ndk;29.0.13599879"
```

## Building from Clean Source (4 Steps)

Run all commands from the repository root.

### 1. Fetch MaaFramework Android Libraries

```powershell
python scripts/setup_maa_framework.py --tag v5.16.1 --abi arm64-v8a
```

Downloads and caches `MAA-android-aarch64-v5.16.1.zip` into `.maa-cache/`, lays out `arm64-v8a` `jniLibs`, and writes `.maafwversion`.

### 2. Build the C++20 Native Agent (`libpetit_agent.so`)

```powershell
# Default: host unit tests + Android arm64-v8a cross-compile
pwsh -NoProfile -File scripts/build-agent.ps1

# Android cross-compile only (skip host tests)
pwsh -NoProfile -File scripts/build-agent.ps1 -AndroidOnly -MaaVersion v5.16.1

# Clean build with explicit NDK path
pwsh -NoProfile -File scripts/build-agent.ps1 -Clean -NdkDir "<path-to-android-sdk>/ndk/29.0.13599879"
```

Supported flags: `-HostOnly`, `-AndroidOnly`, `-Clean`, `-BuildType <Release|RelWithDebInfo|Debug>` (default `Release`), `-NdkDir`, `-ApiLevel` (default `28`), `-MaaVersion` (default `v5.16.1`).

Outputs `agent-dist/arm64-v8a/jniLibs/libpetit_agent.so` and runs a cross-platform **16KB (`0x4000`) ELF `PT_LOAD` alignment check**.

### 3. Build Standalone Offline Resource Packs (Optional)

To produce standalone archives for SAF hot-import in Settings or separate distribution:

```powershell
# Full pack (with PP-OCRv6 small & fish_n_640.onnx) -> dist/petitmeow-resource-v0.2.0.zip + .sha256
pwsh -NoProfile -File scripts/build-resource-pack.ps1

# Lite pack (excludes resource/model/**/*.onnx; keeps keys.txt, templates & anchors) -> dist/petitmeow-resource-v0.2.0-lite.zip + .sha256
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -NoModels
```

> `dist/`, `agent-dist/`, and `.maa-cache/` are ignored build/cache directories and must never be committed.

### 4. Build the Android APK with Gradle

Configure `local.properties` at the repo root (if `pi.profile` is omitted, `build-logic` automatically falls back to [petitmeow.pi-profile.yaml](petitmeow.pi-profile.yaml), or reads the `PI_PROFILE` environment variable):

```properties
pi.profile=petitmeow.pi-profile.yaml
build.debugAbi=arm64-v8a
build.releaseAbi=arm64-v8a
build.ndkVersion=29.0.13599879
```

**Debug APK (Windows `pwsh`)**:

```powershell
$env:JAVA_HOME = '<path-to-jdk-17>'
$env:BUILD_NDK_VERSION = '29.0.13599879'
.\gradlew.bat :app:assembleDebug -Pbuild.debugAbi=arm64-v8a

# Lightweight APK (omits resource/model/**/*.onnx)
.\gradlew.bat :app:assembleDebug -Pbuild.debugAbi=arm64-v8a -PbundleModels=false
```

**Debug APK (Linux / macOS)**:

```bash
export JAVA_HOME='<path-to-jdk-17>'
export BUILD_NDK_VERSION='29.0.13599879'
./gradlew :app:assembleDebug -Pbuild.debugAbi=arm64-v8a

# Lightweight APK (also accepts -Pbuild.bundleModels=false or BUILD_BUNDLE_MODELS=false)
./gradlew :app:assembleDebug -Pbuild.debugAbi=arm64-v8a -PbundleModels=false
```

**Signed Release APK** (omitting keystore settings yields an unsigned local APK without failing the build; for signing values, **environment variables take precedence over `local.properties`**):

```powershell
$env:BUILD_NDK_VERSION = '29.0.13599879'
$env:KEYSTORE_PATH = '<path-to-release.jks>'
$env:KEYSTORE_PASSWORD = '<keystore-password>'
$env:KEY_ALIAS = '<key-alias>'
$env:KEY_PASSWORD = '<key-password>'
# Optional versionName override (without leading 'v'): $env:BUILD_VERSION_NAME = '0.2.3'

.\gradlew.bat :app:assembleRelease :app:verifyReleaseR8Keeps -Pbuild.releaseAbi=arm64-v8a
```

Key Gradle notes:

- `gradle.properties` sets `org.gradle.jvmargs=-Xmx4096m -XX:MaxMetaspaceSize=1g` with parallel execution and build cache enabled. **Configuration cache is intentionally disabled** because `BuildProfile` reads the YAML profile directly at configuration time.
- `-PbundleModels=false` (or `-Pbuild.bundleModels=false` / `BUILD_BUNDLE_MODELS=false`) excludes `.onnx` models from `assets/pi.zip` (users can later hot-import the full pack via SAF).
- `-PenableComposeTracing=true` enables debug Compose Perfetto tracing dependencies when profiling.

## Host Checks & Tests

Run these verification checks before opening a PR or cutting a release (matching the reusable CI workflow):

```powershell
# 1. Bilingual i18n parity & Chinese literal allowlist check
python scripts/check_i18n_strings.py

# 2. Python unit tests (CI preview versioning, local MCP stdio proxy, offline vision benchmark)
python -m unittest scripts/test_ci_preview_version.py scripts/mcp/test_petitmeow_mcp_proxy.py scripts/test_vision_benchmark.py

# 3. Resource pack manifest, model SHA-256, interface.json URL allowlist, forbidden keycap & 3-copy license checks
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -VerifyOnly
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -NoModels -VerifyOnly

# 4. C++20 host library build & ctest (uses PETIT_REPO_RESOURCE_DIR; no hardcoded paths)
pwsh -NoProfile -File scripts/build-agent.ps1 -HostOnly

# 5. Android JVM unit tests
.\gradlew.bat :app:testDebugUnitTest -Pbuild.debugAbi=arm64-v8a

# 6. Release R8 keep verification (also wired via finalizedBy on :app:assembleRelease)
.\gradlew.bat :app:verifyReleaseR8Keeps -Pbuild.releaseAbi=arm64-v8a
```

> **Encoding Rule**: Every tracked text file (`.kt`, `.kts`, `.java`, `.cpp`, `.hpp`, `.h`, `.c`, `.xml`, `.json`, `.md`, `.ps1`, `.py`, `.yaml`, `.yml`, `.toml`, `.txt`, `.gradle`, `.properties`) must be saved as **UTF-8 without BOM**. The `static-and-cpp` CI job fails on any UTF-8 BOM.

## GitHub Actions CI & Release Signing

Workflows live under `.github/workflows/` (see [docs/en/dev/ci-workflows.md](docs/en/dev/ci-workflows.md) for full details, approval-gate setup, and `gh` CLI commands):

| Workflow | Trigger | Responsibility |
| :--- | :--- | :--- |
| `_build-and-check.yml` | `workflow_call` (reusable) | Runs static checks, C++ `ctest`, NDK 29 `arm64-v8a` cross-compile + 16KB alignment check, JVM tests, Release APK + R8 keep verification, full/lite resource packs, and `SHA256SUMS.txt` |
| `ci.yml` | `push` to `main` / manual | Runs full build & checks, uploads artifacts (14-day retention), and auto-publishes an idempotent GitHub Pre-release (`v<base>-preview.<YYYYMMDD>.<commitCount>`) without rebuilding when new commits exist |
| `pr-check.yml` | `pull_request` targeting `main` | Pauses on protected `environment: pr-approval` for maintainer approval; strictly `contents: read` with **zero secrets** |
| `nightly-preview.yml` | Daily 03:00 UTC+8 / manual | Checks `<!-- petitmeow-commit: <sha> -->`; skips immediately if `ci.yml` already published `HEAD`, otherwise publishes a fallback preview |
| `release.yml` | Formal `v*` tag push / manual | Formal or `alpha`/`beta`/`rc` release; **enforces persistent keystore secrets for formal releases** |

- **Version Baseline & `versionCode` Offset**: The repository uses a squashed clean initial history (preserving complete `AGPL-3.0-only` upstream attributions and license files). `VERSION_CODE_OFFSET = 560` (kept in sync across `build-logic/.../GitVersion.kt`, `scripts/ci_preview_version.py`, and `.github/workflows/_build-and-check.yml`) together with `MIN_BASE_VERSION = (0, 2, 3)` ensures `versionCode` and `v0.2.3-preview.*` stay strictly monotonic above earlier published builds (`554`); the first formal tag must be `>= v0.2.3`.
- **Release Signing Secrets (Active)**: `huanxin886/PetitMeow` has persistent `ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, and `ANDROID_KEY_PASSWORD` secrets configured under `Settings → Secrets and variables → Actions`, shared by `ci.yml`, `nightly-preview.yml`, and `release.yml` (RSA-4096; see [docs/en/dev/ci-workflows.md](docs/en/dev/ci-workflows.md) for the public SHA-256 fingerprint & verification command). `pr-check.yml` intentionally receives zero secrets and stays ephemerally signed; unconfigured forks fall back to an **ephemeral `keytool` test certificate** on `ci.yml` / `nightly-preview.yml`, whereas `release.yml` aborts with an error.
- **Artifact Naming**: `PetitMeow-<version>-arm64-v8a.apk` (no leading `v`), `.sha256`, `petitmeow-resource-v<manifest-ver>.zip`, `petitmeow-resource-v<manifest-ver>-lite.zip`, and `SHA256SUMS.txt`.

## Runtime Dependencies, Model Checksums & License Sync

### Core Dependency Versions

- **MaaFramework Android SDK**: `v5.16.1` (`arm64-v8a`, recorded in `.maafwversion`)
- **Key Android / Gradle Dependencies** (pinned in `gradle/libs.versions.toml`):
  - Compose BOM `2026.05.01`, Koin `4.2.1`, OkHttp `5.1.0`, JNA `5.18.1`
  - Shizuku `13.1.5`, `libsu` `6.0.0`
  - `sentry-android-core` `8.58.0` (`MIT`, dual default-off opt-in: both `telemetryEnabled` and secondary `telemetryAttachScreenshots` default to `false`; `auto-init` disabled in `AndroidManifest.xml`, `isSendDefaultPii=false`, `isAttachViewHierarchy=false`)

### Model & Data Checksums (`resource/manifest.json`)

All paths are relative to `resource/` (extracted `<piRoot>`). Both packing and `-VerifyOnly` verify lowercase SHA-256 digests:

| Path (relative to `<piRoot>`) | Role | Required | Size (Bytes) | SHA-256 | License |
| :--- | :--- | :---: | ---: | :--- | :--- |
| `resource/model/ocr/det.onnx` | PP-OCRv6 small text detection | Yes | `9893172` | `66c0f34caaf432553710fd9973a7134d8cf924db7109310c3d2562dcc39b209d` | `MIT AND Apache-2.0` |
| `resource/model/ocr/rec.onnx` | PP-OCRv6 small text recognition | Yes | `21146753` | `7dcf6298d77d2a6eb44c1ebeed990826ca895a9c68d955a3eace00763d052949` | `MIT AND Apache-2.0` |
| `resource/model/ocr/keys.txt` | PP-OCRv6 dictionary | Yes | `74947` | `b5f2bfe2bdd9448429e3e82b51c789775d9b42f2403d082b00662eb77e401c5d` | `MIT AND Apache-2.0` |
| `resource/model/detect/fishing/fish_n_640.onnx` | YOLO fish-shadow detector (640×640, `fp16-weights`) | No | `4978850` | `5d434b9de5d5c10d2b2dc042fa358d0d2124a37d5e0f5738b5cb5bd6ac307639` | `GPL-3.0-only / AGPL-3.0-only` |
| `resource/data/redeem_codes.json` | 11 built-in open-beta gift codes (`2026-12-04`) | Yes | `235` | `d5548256f305be9e16d9627c19ee8bcf07a146cc7c8691050d48a96f7909a9bf` | `AGPL-3.0-only` |
| `resource/icon.png` | Default app & resource pack icon | No | `524219` | `480bf808781592c2b163c92c4f7e30329267893f9235fb36829ca1ec2a4985ee` | See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) |

Whenever updating a model or data asset, update both byte size and SHA-256 in `resource/manifest.json` and document source/license in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

### LF Line-Ending Lock & 3-Copy License Sync

`.gitattributes` pins hash-verified text files and POSIX scripts to **LF** across Windows, Linux, and macOS:

- `resource/resource/model/ocr/keys.txt`
- `resource/resource/data/*.json`
- `THIRD_PARTY_NOTICES.md`, `resource/THIRD_PARTY_NOTICES.md`, `app/src/main/assets/legal/THIRD_PARTY_NOTICES.md`
- `gradlew`, `*.sh`

When editing `LICENSE` or `THIRD_PARTY_NOTICES.md`, **all 3 copies must remain byte-for-byte identical** (enforced by `scripts/build-resource-pack.ps1 -VerifyOnly`):

1. Repository root: `LICENSE`, `THIRD_PARTY_NOTICES.md`
2. PI resource root: `resource/LICENSE`, `resource/THIRD_PARTY_NOTICES.md` (packed into `assets/pi.zip` and standalone resource archives)
3. APK fallback legal assets: `app/src/main/assets/legal/LICENSE`, `app/src/main/assets/legal/THIRD_PARTY_NOTICES.md` (rendered inside `MaaFloatingNoticeDialog`)

## Development & Debugging

- Module boundaries, AIDL frame channels, 3-layer resource resolution, and key components: [docs/en/dev/architecture.md](docs/en/dev/architecture.md).
- Local MCP Server (51 tools + 5 resources) & PC stdio proxy: [docs/en/user/mcp-guide.md](docs/en/user/mcp-guide.md).
- Full 18-point + 33-ROI calibration slot reference & 1-frame 4-corner auto-calibration: [docs/en/user/calibration-guide.md](docs/en/user/calibration-guide.md).
- Offline `libpetit_agent.so --probe` supports **7** vision probe operations (including `nav_detect`) for rapid regression testing without live runs; pair it with `scripts/vision_benchmark.py` (schema in `scripts/vision_benchmark.schema.json`) to run local dataset regressions with a **`0 FP` hard gate**.

## Source Scope & Licensing

Main source layout:

- **Gradle modules**: `:app`, six internal helper modules under `modules/` (`:hidden-api`, `:annotation-api`, `:ksp-processor`, `:semi-icons`, `:macrobenchmark`, `:testapp`), plus convention plugins under `build-logic/`.
- **Core directories**: `agent/` (C++20 Native Agent, NEON vision hot path, `nav/` island panorama/pose/A*/TSP modules & host tests), `resource/` (MAA PI V2 resource root: 28 tasks / 6 groups / 6 presets / 120 options / 9 pipeline JSONs), `scripts/` (build, verification, versioning & offline vision benchmark `vision_benchmark.py` plus `scripts/mcp/` Python MCP stdio proxy & tests), `ai/` (MCP agent skill definitions), `docs/` (categorized `zh/{user,dev}` & `en/{user,dev}` bilingual docs with `docs/README.md` index), `licenses/` (upstream license texts), `.github/` (CI/CD workflows & bilingual Issue/PR templates), and root build profile `petitmeow.pi-profile.yaml`.

This project's source code is licensed under **[AGPL-3.0-only](LICENSE)**. Third-party dependencies, OCR models, and templates remain under their respective licenses as recorded in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [licenses/](licenses/).
