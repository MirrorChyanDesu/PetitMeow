# Android (arm64-v8a) 构建指南

**简体中文** · [English](BUILDING.en.md)

[返回首页](README.md) · [用户手册](docs/zh/user/manual.md) · [更新日志](CHANGELOG.md) · [架构文档](docs/zh/dev/architecture.md)

本文说明星布喵（PetitMeow）Android 端（`arm64-v8a`）的本地开发环境配置、四步构建流程、宿主机测试校验、GitHub Actions CI 发布与模型/许可同步规范。

## 构建环境

- **操作系统**：Windows 10/11 x64、Linux x64 或 macOS（CI 运行于 `ubuntu-latest`）。
- **JDK 17**：推荐使用 Eclipse Temurin 17；Gradle Wrapper 固定为 **Gradle 9.4.1**，搭配 **AGP 9.2.1** 与 **Kotlin 2.3.21**。
- **Android SDK**（`compileSdk 37` / `targetSdk 36` / `minSdk 28`，即 Android 9+）：
  - `platforms;android-37.0`
  - `build-tools;36.1.0`
  - `cmake;3.22.1`
- **Android NDK 29（强制推荐 `29.0.13599879`，LLVM 20）**。

> [!CAUTION]
> **为何必须使用 Android NDK 29（禁止 NDK 27）**：NDK 27（LLVM 18）自带的 `llvm-strip` 会破坏经 `patchelf` 处理的 `libopencv_world4.so` 的 ELF `PT_LOAD` 16KB（`0x4000`）页对齐，导致 Android 15/16+ 16KB 页设备链接加载报错或 CI/Release 校验失败。`scripts/build-agent.ps1` 会优先自动探测 `ndk/29.0.13599879`；Gradle 构建时也请显式指定 `BUILD_NDK_VERSION=29.0.13599879`（或在 `local.properties` 写入 `build.ndkVersion=29.0.13599879`）。

- **PowerShell 7+ (`pwsh`)**：用于运行 `scripts/*.ps1`。

> [!WARNING]
> **严禁在 Windows 上使用 PowerShell 5.1（`powershell.exe`）**：PowerShell 5.1 默认按系统 ANSI 代码页解码脚本，会导致无 BOM UTF-8 中文文本乱码；仓库脚本均强制校验 PowerShell 7+，请统一使用 `pwsh -NoProfile -File ...`。

- **Python 3**（CI 使用 **3.12**）：用于拉取 MaaFramework Android 预编译库、执行 i18n 门禁与 Python 单元测试。
- **CMake（3.22+）+ Ninja**：用于编译 C++20 Native Agent 与宿主机单测。运行 `-HostOnly` 宿主机单测还需本地 C++20 编译器与 `zlib` 开发头文件（Linux：`g++` + `zlib1g-dev`；Windows：WinLibs MinGW64 + Ninja）。
- **`unzip`**（Linux / macOS 用于解压 MaaFramework 头文件缓存；Windows 下脚本可直接解压）。

可通过 `sdkmanager` 一次性安装所需 Android SDK 组件：

```bash
sdkmanager --sdk_root="${ANDROID_HOME}" --install \
  "platforms;android-37.0" \
  "build-tools;36.1.0" \
  "cmake;3.22.1" \
  "ndk;29.0.13599879"
```

## 从干净源码构建（四步）

以下命令均在仓库根目录执行。

### 1. 拉取 MaaFramework 动态库

```powershell
python scripts/setup_maa_framework.py --tag v5.16.1 --abi arm64-v8a
```

脚本会从 GitHub Releases 下载并缓存 `MAA-android-aarch64-v5.16.1.zip` 至 `.maa-cache/`，展开 `arm64-v8a` `jniLibs` 并将版本号写入 `.maafwversion`。

### 2. 编译 C++20 Native Agent（`libpetit_agent.so`）

```powershell
# 默认同时执行宿主机单测 + Android arm64-v8a 交叉编译
pwsh -NoProfile -File scripts/build-agent.ps1

# 仅交叉编译 Android 产物（跳过宿主机单测）
pwsh -NoProfile -File scripts/build-agent.ps1 -AndroidOnly -MaaVersion v5.16.1

# 显式指定 NDK 路径与清理重编
pwsh -NoProfile -File scripts/build-agent.ps1 -Clean -NdkDir "<path-to-android-sdk>/ndk/29.0.13599879"
```

可选参数：`-HostOnly`、`-AndroidOnly`、`-Clean`、`-BuildType <Release|RelWithDebInfo|Debug>`（默认 `Release`）、`-NdkDir`、`-ApiLevel`（默认 `28`）、`-MaaVersion`（默认 `v5.16.1`）。

产物输出至 `agent-dist/arm64-v8a/jniLibs/libpetit_agent.so`，并会在脚本内自动执行跨平台 **16KB（`0x4000`）ELF `PT_LOAD` 对齐校验**。

### 3. 打包独立离线资源包（可选）

若需生成供 App 设置页通过 SAF 热导入或独立分发的离线资源包：

```powershell
# 完整版（含 PP-OCRv6 small 与 fish_n_640.onnx）-> dist/petitmeow-resource-v0.2.0.zip + .sha256
pwsh -NoProfile -File scripts/build-resource-pack.ps1

# 精简版（排除 resource/model/**/*.onnx，保留 keys.txt 与全部模板/锚点）-> dist/petitmeow-resource-v0.2.0-lite.zip + .sha256
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -NoModels
```

> `dist/`、`agent-dist/` 与 `.maa-cache/` 均为 `.gitignore` 排除的构建产物/缓存目录，切勿提交到 Git。

### 4. 使用 Gradle 构建 Android APK

在根目录 `local.properties` 中配置配方与 ABI（若省略 `pi.profile`，`build-logic` 会自动回落识别根目录 [petitmeow.pi-profile.yaml](petitmeow.pi-profile.yaml)，也可通过环境变量 `PI_PROFILE` 指定）：

```properties
pi.profile=petitmeow.pi-profile.yaml
build.debugAbi=arm64-v8a
build.releaseAbi=arm64-v8a
build.ndkVersion=29.0.13599879
```

**构建 Debug APK（Windows `pwsh`）**：

```powershell
$env:JAVA_HOME = '<path-to-jdk-17>'
$env:BUILD_NDK_VERSION = '29.0.13599879'
.\gradlew.bat :app:assembleDebug -Pbuild.debugAbi=arm64-v8a

# 轻量版 APK（不内嵌 resource/model/**/*.onnx）
.\gradlew.bat :app:assembleDebug -Pbuild.debugAbi=arm64-v8a -PbundleModels=false
```

**构建 Debug APK（Linux / macOS）**：

```bash
export JAVA_HOME='<path-to-jdk-17>'
export BUILD_NDK_VERSION='29.0.13599879'
./gradlew :app:assembleDebug -Pbuild.debugAbi=arm64-v8a

# 轻量版 APK（同样支持 -Pbuild.bundleModels=false 或 BUILD_BUNDLE_MODELS=false）
./gradlew :app:assembleDebug -Pbuild.debugAbi=arm64-v8a -PbundleModels=false
```

**构建签名 Release APK**（未提供签名凭据时将生成未签名包，不会中断本地构建；签名项中**环境变量优先于 `local.properties`**）：

```powershell
$env:BUILD_NDK_VERSION = '29.0.13599879'
$env:KEYSTORE_PATH = '<path-to-release.jks>'
$env:KEYSTORE_PASSWORD = '<keystore-password>'
$env:KEY_ALIAS = '<key-alias>'
$env:KEY_PASSWORD = '<key-password>'
# 可选覆盖 versionName（不含前导 v）：$env:BUILD_VERSION_NAME = '0.2.3'

.\gradlew.bat :app:assembleRelease :app:verifyReleaseR8Keeps -Pbuild.releaseAbi=arm64-v8a
```

常用 Gradle 开关与说明：

- `gradle.properties` 已默认配置 `org.gradle.jvmargs=-Xmx4096m -XX:MaxMetaspaceSize=1g` 并开启并行与构建缓存；因 `BuildProfile` 在配置期直接读取 YAML 配方，**有意禁用 configuration-cache** 以防修改配方后命中过期缓存。
- `-PbundleModels=false`（或 `-Pbuild.bundleModels=false` / `BUILD_BUNDLE_MODELS=false`）：构建不含 `.onnx` 的轻量 APK（用户可后续通过 SAF 热导入完整资源包）。
- `-PenableComposeTracing=true`：仅在需要采集 Compose Perfetto trace 时启用 debug 追踪依赖。

## 宿主机校验与测试

提交 PR 或发版前建议依次运行以下全套检查（与 CI 复用工作流保持一致）：

```powershell
# 1. 双语 i18n 键一致性与中文字面量白名单检查
python scripts/check_i18n_strings.py

# 2. Python 单元测试（CI 预览版号、本地 MCP stdio 代理、离线视觉基准脚本）
python -m unittest scripts/test_ci_preview_version.py scripts/mcp/test_petitmeow_mcp_proxy.py scripts/test_vision_benchmark.py

# 3. 资源包完整性、模型 SHA-256、interface.json 外链白名单、禁入键帽图与许可三副本校验
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -VerifyOnly
pwsh -NoProfile -File scripts/build-resource-pack.ps1 -NoModels -VerifyOnly

# 4. C++20 宿主机核心库编译与 ctest 单测（通过 PETIT_REPO_RESOURCE_DIR 定位资源，无硬编码路径）
pwsh -NoProfile -File scripts/build-agent.ps1 -HostOnly

# 5. Android JVM 单元测试
.\gradlew.bat :app:testDebugUnitTest -Pbuild.debugAbi=arm64-v8a

# 6. Release R8 保留类校验（:app:assembleRelease 会自动触发 finalizedBy）
.\gradlew.bat :app:verifyReleaseR8Keeps -Pbuild.releaseAbi=arm64-v8a
```

> **编码与换行符要求**：所有已追踪文本文件（`.kt`、`.kts`、`.java`、`.cpp`、`.hpp`、`.h`、`.c`、`.xml`、`.json`、`.md`、`.ps1`、`.py`、`.yaml`、`.yml`、`.toml`、`.txt`、`.gradle`、`.properties`）必须使用 **UTF-8 无 BOM** 保存；CI 会在 `static-and-cpp` 阶段拒绝任何含 UTF-8 BOM 的文件。

## GitHub Actions CI 与发布签名

工作流定义位于 `.github/workflows/`，核心分工如下（完整配置、审批门禁与 `gh` CLI 命令见 [docs/zh/dev/ci-workflows.md](docs/zh/dev/ci-workflows.md)）：

| 工作流 | 触发方式 | 作用 |
| :--- | :--- | :--- |
| `_build-and-check.yml` | `workflow_call` 复用 | 统一执行静态校验、C++ `ctest`、NDK 29 `arm64-v8a` 交叉编译与 16KB 对齐校验、JVM 单测、Release APK + R8 保留校验、完整/精简资源包与 `SHA256SUMS.txt` |
| `ci.yml` | `push` 到 `main` / 手动 | 全套校验与构建并上传 Artifact（保留 14 天）；若有新提交，零重复编译自动发布幂等 GitHub Pre-release（`v<base>-preview.<YYYYMMDD>.<commitCount>`） |
| `pr-check.yml` | 指向 `main` 的 `pull_request` | 经受保护 Environment `pr-approval` 人工批准后运行；严格 `contents: read`、**零 Secrets** |
| `nightly-preview.yml` | 每日 03:00 UTC+8 / 手动 | 基于 `<!-- petitmeow-commit: <sha> -->` 标记查重；若 `ci.yml` 已发版则直接跳过，否则兜底发布预览版 |
| `release.yml` | 推送正式 `v*` Tag / 手动 | 正式版或 `alpha`/`beta`/`rc` 发版；**正式版强制要求配置签名 Secrets** |

- **版本基线与 `versionCode` 偏移**：仓库已整理为干净的单初始提交历史（保留完整 `AGPL-3.0-only` 上游署名与许可文件），通过 `VERSION_CODE_OFFSET = 560`（`build-logic/.../GitVersion.kt`、`scripts/ci_preview_version.py`、`.github/workflows/_build-and-check.yml` 三处同步）与 `MIN_BASE_VERSION = (0, 2, 3)` 保证 `versionCode` 与 `v0.2.3-preview.*` 严格单调递增（高于此前已发布的 `554`）；首个正式 Tag 须 `>= v0.2.3`。
- **Release 签名 Secrets（已启用）**：`huanxin886/PetitMeow` 已在 `Settings → Secrets and variables → Actions` 配置 `ANDROID_KEYSTORE_BASE64`、`ANDROID_KEYSTORE_PASSWORD`、`ANDROID_KEY_ALIAS`、`ANDROID_KEY_PASSWORD` 四项持久化密钥，`ci.yml` / `nightly-preview.yml` / `release.yml` 共用同一 RSA-4096 证书（公钥 SHA-256 与核验命令见 [docs/zh/dev/ci-workflows.md](docs/zh/dev/ci-workflows.md)）。`pr-check.yml` 有意不继承 Secrets 仍使用临时签名；未配置密钥的 Fork 仓库在 `ci.yml` / `nightly-preview.yml` 下会自动回退为 `keytool` **临时测试签名**，而 `release.yml` 会直接报错拦截。
- **发布产物命名**：`PetitMeow-<version>-arm64-v8a.apk`（不含前导 `v`）、对应 `.sha256`、`petitmeow-resource-v<manifest版本>.zip`、`petitmeow-resource-v<manifest版本>-lite.zip` 与 `SHA256SUMS.txt`。

## 运行时依赖、模型校验与许可同步

### 核心依赖版本

- **MaaFramework Android SDK**：`v5.16.1`（`arm64-v8a`，记录于 `.maafwversion`）
- **主要 Android / Gradle 依赖**（固定于 `gradle/libs.versions.toml`）：
  - Compose BOM `2026.05.01`、Koin `4.2.1`、OkHttp `5.1.0`、JNA `5.18.1`
  - Shizuku `13.1.5`、`libsu` `6.0.0`
  - `sentry-android-core` `8.58.0`（`MIT`，双重默认关闭 opt-in：`telemetryEnabled` 与二次 `telemetryAttachScreenshots` 均默认 `false`，在 `AndroidManifest.xml` 禁用 `auto-init`，`isSendDefaultPii=false`、`isAttachViewHierarchy=false`）

### 模型与数据清单校验值（`resource/manifest.json`）

以下路径均相对仓库 `resource/`（即解包后的 `<piRoot>`），打包与 `-VerifyOnly` 会逐项核对小写 SHA-256：

| 路径（相对 `<piRoot>`） | 角色 | 必需 | 体积（Bytes） | SHA-256 | 许可 |
| :--- | :--- | :---: | ---: | :--- | :--- |
| `resource/model/ocr/det.onnx` | PP-OCRv6 small 文本检测 | 是 | `9893172` | `66c0f34caaf432553710fd9973a7134d8cf924db7109310c3d2562dcc39b209d` | `MIT AND Apache-2.0` |
| `resource/model/ocr/rec.onnx` | PP-OCRv6 small 文本识别 | 是 | `21146753` | `7dcf6298d77d2a6eb44c1ebeed990826ca895a9c68d955a3eace00763d052949` | `MIT AND Apache-2.0` |
| `resource/model/ocr/keys.txt` | PP-OCRv6 词典 | 是 | `74947` | `b5f2bfe2bdd9448429e3e82b51c789775d9b42f2403d082b00662eb77e401c5d` | `MIT AND Apache-2.0` |
| `resource/model/detect/fishing/fish_n_640.onnx` | 鱼影 YOLO 检测（640×640，`fp16-weights`） | 否 | `4978850` | `5d434b9de5d5c10d2b2dc042fa358d0d2124a37d5e0f5738b5cb5bd6ac307639` | `GPL-3.0-only / AGPL-3.0-only` |
| `resource/data/redeem_codes.json` | 11 个内置公测兑换码（`2026-12-04`） | 是 | `235` | `d5548256f305be9e16d9627c19ee8bcf07a146cc7c8691050d48a96f7909a9bf` | `AGPL-3.0-only` |
| `resource/icon.png` | 默认应用与资源包图标 | 否 | `331983` | `6ba1cdd4d4d22c68fbfa89868aa546b449625e81adf413ce26ba460493e9a153` | 见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) |

更新任意模型或数据文件时，必须同步更新 `resource/manifest.json` 中的体积与 SHA-256，并在 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 记录来源与许可。

### LF 换行符锁定与许可三副本同步

`.gitattributes` 将以下哈希校验文件与 POSIX 脚本强制锁定为 **LF**（避免 Windows CRLF 导致 SHA-256 不一致）：

- `resource/resource/model/ocr/keys.txt`
- `resource/resource/data/*.json`
- `THIRD_PARTY_NOTICES.md`、`resource/THIRD_PARTY_NOTICES.md`、`app/src/main/assets/legal/THIRD_PARTY_NOTICES.md`
- `gradlew`、`*.sh`

修改 `LICENSE` 或 `THIRD_PARTY_NOTICES.md` 时，**必须同步保持以下 3 份副本逐字节一致**（由 `scripts/build-resource-pack.ps1 -VerifyOnly` 强制校验）：

1. 仓库根目录：`LICENSE`、`THIRD_PARTY_NOTICES.md`
2. PI 资源包目录：`resource/LICENSE`、`resource/THIRD_PARTY_NOTICES.md`（打入 `assets/pi.zip` 与独立资源包）
3. APK 兜底许可目录：`app/src/main/assets/legal/LICENSE`、`app/src/main/assets/legal/THIRD_PARTY_NOTICES.md`（供应用内 `MaaFloatingNoticeDialog` 查阅）

## 开发与调试

- 模块分层、AIDL 通道、三层资源解析与核心数据结构见 [docs/zh/dev/architecture.md](docs/zh/dev/architecture.md)。
- 本地 MCP Server（51 工具 + 5 资源）及 PC stdio 代理接入见 [docs/zh/user/mcp-guide.md](docs/zh/user/mcp-guide.md)。
- 18 点位 + 33 ROI 校准槽位与单帧四角自动校准说明见 [docs/zh/user/calibration-guide.md](docs/zh/user/calibration-guide.md)。
- `libpetit_agent.so --probe` 支持离线批量验证 **7 项**视觉探针操作（含 `nav_detect`），无需反复手动触发游戏任务；配合 `scripts/vision_benchmark.py`（模式定义见 `scripts/vision_benchmark.schema.json`）可在本地样本集上执行含 **`0 FP` 硬门禁**的离线视觉基准回归。

## 源码范围与开源许可

仓库主要源码与模块构成：

- **Gradle 模块**：`:app`，位于 `modules/` 下的 6 个内部辅助子模块（`:hidden-api`、`:annotation-api`、`:ksp-processor`、`:semi-icons`、`:macrobenchmark`、`:testapp`），以及约定插件独立构建 `build-logic/`。
- **核心目录**：`agent/`（C++20 Native Agent、NEON 视觉热路径、`nav/` 岛屿全景/位姿/A*/TSP 模块与离线单测）、`resource/`（MAA PI V2 资源包根：28 任务 / 6 分组 / 6 预设 / 120 选项 / 9 个 Pipeline JSON）、`scripts/`（构建/校验/版本/离线视觉基准 `vision_benchmark.py` 与 `scripts/mcp/` Python stdio 代理及单测）、`ai/`（MCP Agent 技能定义）、`docs/`（`zh/{user,dev}` 与 `en/{user,dev}` 分类双语文档及 `docs/README.md` 总导航）、`licenses/`（上游许可原文）、`.github/`（CI/CD 工作流与双语 Issue/PR 模板）与根目录配方 `petitmeow.pi-profile.yaml`。

本项目源码采用 **[AGPL-3.0-only](LICENSE)**；上游组件与模型/素材保留各自独立许可，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 与 [licenses/](licenses/)。
