# PetitMeow 系统架构与目录导览

**简体中文** · [English](../../en/dev/architecture.md) | [返回首页](../../../README.md) · [用户手册](../user/manual.md) · [构建指南](../../../BUILDING.md)

本文档概述 PetitMeow（星布喵）的分层架构、Gradle 多模块职责、解耦的 MCP / BYOK AI 边界、自包含 C++20 Native Agent 与 PI V2 资源目录结构。

---

## 1. 总体分层架构

```mermaid
flowchart LR
    UI["Jetpack Compose UI (:app)"] --> Cap["capability/ 无协议业务内核"]

    subgraph ExtMCP["外部 MCP 通道 (默认关闭)"]
        Proxy["scripts/mcp/petitmeow_mcp_proxy.py (stdio)"] -->|"adb forward / opt-in LAN"| MCP["mcp/ 本地 Streamable HTTP (51 工具 + 5 资源)"]
    end

    subgraph OnDeviceAI["内置 BYOK AI 助手 (默认关闭)"]
        AI["ai/ OpenAI 兼容客户端 + Keystore AES-GCM + 审批门禁 + VLM 兜底"]
    end

    MCP --> Cap
    AI --> Cap

    Cap --> Runner["MaaFramework v5.16.1 Runner"]
    Runner --> Priv["Shizuku / Root (MaaAndroidNativeController + 虚拟屏 720P/1080P)"]
    Runner --> A11y["无障碍 + MediaProjection (MaaCustomController JNI)"]
    Runner -->|"IPC"| Agent["agent/ libpetit_agent.so (C++20, 仅链接 libMaaAgentServer.so)"]
    Cap -->|"--probe 7 ops"| Agent

    subgraph PIV2["三层 PI V2 资源解析"]
        Res1["1. overrides/ (校准与裁剪模板)"] --> Res2["2. 热导入 resource.zip"] --> Res3["3. 内置 assets/pi.zip"]
    end

    Agent --> PIV2
```

### 核心设计原则

1. **`capability/` 与双上层适配器彻底解耦**
   - `com.aliothmoon.maafw.capability` 封装全部无协议业务能力（任务配置原子读写、日志脱敏读取、健康检查、离线 OCR、UID 遮黑、`AgentProbeBridge`、虚拟屏生命周期与受限触控）。
   - `mcp/` 与 `ai/` **零互相依赖**、**均默认关闭**、各自持久化到独立 `SharedPreferences`（`petit_mcp_settings` / `petit_ai_settings`），均不进入便携配置导出，且被 Android 云备份与换机迁移排除。
2. **双控后端统一抽象**
   - **Shizuku / Root**：经特权进程桥接 `MaaAndroidNativeController`，支持 Android 10+ 后台虚拟屏（`MaaFwVirtualDisplay`，`720P` `1280×720 @ 240dpi` / `1080P` `1920×1080 @ 280dpi`）与最多 5 触点并发多指。
   - **无障碍 + MediaProjection**：通过 `app/src/main/native/custom_controller.cpp` 注册 `MaaCustomController` JNI 回调，调用 `AccessibilityService.dispatchGesture()` 与分段续接笔画；Agent 自动降级为前台单指与保守红线脉冲（`85ms / 195ms`）。
3. **自包含 C++20 Native Agent（`agent/`）**
   - 静态核心库 `petit_core` 零 OpenCV 依赖，提供 **27 个 C++ 自定义动作**、整数积分图（SAT）+ 零漂移方差 + ARMv8-A NEON + `2×` 金字塔模板匹配（`image_match.cpp`）、PNG 解码、多光照估测、单尺度光流、水域/鱼影分割、`WaitBite` `<2,000 px` 门卫预检与 `Reel` `±96×±64` 动态跟踪窗、岛屿全景建图与寻路模块（`nav/`）、JSON 解析、虚拟摇杆、RAII `TouchGuard` 与温控策略（正常 `WaitBite 18 FPS` / `Reel 26 FPS`，降频 `9 / 13 FPS`）。
   - 可执行目标 `libpetit_agent.so`（Android `arm64-v8a`，强制 **16 KB `0x4000` ELF 段对齐**）**仅动态链接 `libMaaAgentServer.so`**（及系统库 `log` / `z` / `dl`）；可选 `fish_n_640.onnx` 推理带 HUD 摇杆/按钮预遮罩与 `InferenceEp`（`auto/cpu/ncnn`），运行时动态加载 ONNX Runtime。
   - 内置离线 **`--probe` 协议**（同时提供宿主机 `petit_probe` 可执行文件），开放 **7 项纯离线视觉探针操作**：
     - `inspect_water_vision`：海岸/河道分割、鱼影与海滩采集物检测
     - `match_template_region`：多尺度模板匹配（`CCoeffNormed` + `1-SqDiffNormed`）
     - `sample_region_colors`：ROI 的 BGR/HSV 统计、奶油气泡与炭棕胶囊占比
     - `detect_incoming_call`：右上角友邻来电红绿连通域检测
     - `detect_game_state`：单帧全场景状态汇总（对话/气泡/胶囊/跳跃/咬钩/金环/捕虫/浮标/体力/来电/鱼影）
     - `test_template`：裁剪候选模板并在正/负样本帧上批量评分
     - `nav_detect`：离线地图/导航检测（`mode = objects | arrow | dhash | all`，输出体素对象、玩家箭头与岛屿指纹）
4. **三层 PI V2 资源解析**
   - `overrides/`（用户实机校准的 `profiles/*.json` 与 `images/*.png`，升级/热导入永久保留） **>** 热导入 `resource.zip` **>** APK 内置 `assets/pi.zip`。

---

## 2. Gradle 模块清单

| 模块 / 构建 | 路径 | 职责 |
| :--- | :--- | :--- |
| `:app` | `app/` | 主 Android 应用（Kotlin + Jetpack Compose + Material 3 + Koin + JNI `src/main/native/`），聚合 `capability/`、`mcp/`、`ai/`、`map/`、`calibration/`、`accessibility/`、`overlay/`、`privileged/`、`root/`、`telemetry/`、`update/`、`ui/` |
| `:hidden-api` | `modules/hidden-api/` | Android 隐藏 API 编译期存根（`compileOnly` / 单测 mock），供特权服务调用虚拟屏与输入注入接口 |
| `:annotation-api` | `modules/annotation-api/` | Preferences DataStore schema 注解声明（`@PrefSchema` / `@PrefKey`） |
| `:ksp-processor` | `modules/ksp-processor/` | 编译期 KSP 处理器，根据注解生成类型安全的 DataStore 偏好读写代码 |
| `:semi-icons` | `modules/semi-icons/` | Semi Design 矢量图标资源与 `SemiIconRes` 封装 |
| `:macrobenchmark` | `modules/macrobenchmark/` | 真机启动/渲染基准测试与 Baseline Profile 生成器（`mergeIntoMain = true`） |
| `:testapp` | `modules/testapp/` | 端到端真机控制链路靶子应用（横屏输入框页，用于验证 `InputText` 等控制通路） |
| `build-logic` | `build-logic/` | 独立 included build 约定插件（`maafw.android.*`、`maafw.pi.assets`、`maafw.agent.runtime`、`PiAssetsValidator`、`VerifyR8KeepsTask`、`GitVersion`） |

> SDK 与工具链基线集中定义在 `build-logic` 的 `AndroidCommon.kt`：`compileSdk = 37`、`targetSdk = 36`、`minSdk = 28`、Java / Kotlin JVM Target `17`；MaaFramework 版本锁定于 `.maafwversion`（`v5.16.1`）。

---

## 3. 仓库目录树

```text
PetitMeow/
├── app/                          # 主 Android 客户端（Compose UI / Koin / 后端 / MCP / AI）
│   └── src/main/
│       ├── java/com/aliothmoon/maafw/
│       │   ├── accessibility/    # 无障碍控制器桥接与 MediaProjection 截屏会话
│       │   ├── ai/               # 独立 BYOK AI 助手（默认关闭，Keystore AES-GCM / 审批门禁 / VLM）
│       │   ├── bridge/           # 特权进程输入/截屏桥接
│       │   ├── calibration/      # 51 槽位实机校准、AutoCornerCalibrator 四角自动校准与 SAF zip 导出/导入
│       │   ├── capability/       # 无协议业务能力内核（含 IslandMapTools；MCP 与 AI 唯一共享层）
│       │   ├── map/              # 岛屿地图模型/仓库、交互画布、框选编辑器与 ViewModel
│       │   ├── mcp/              # 独立本地 Streamable HTTP MCP Server（51 工具 + 5 资源，默认关闭）
│       │   ├── overlay/          # FloatingX 悬浮球、FloatingMinimapController 悬浮小地图、边框与息屏保护
│       │   ├── privileged/       # Shizuku / Root 生命周期、权限网关与守护
│       │   ├── project/          # PI V2 解析、三层资源加载与 ETag 描述拉取
│       │   ├── root/             # Root UserService 启动引导
│       │   ├── runner/           # MaaFramework 任务/队列调度器与 LiveRunMetrics（@@PETIT:METRIC@@）
│       │   ├── schedule/         # 定时任务与健康检查
│       │   ├── telemetry/        # 双 Opt-in Sentry 上报、TelemetryScrubber 与 RunDiagnosticsStore（30 次报告）
│       │   ├── ui/               # Compose 页面（主页/任务 FilterChip + LiveMinimapCard + RunDiagnosticsSheet/校准/日志/定时/设置）
│       │   └── update/           # GitHub Releases 更新与 SemVer 2.0.0 ABI 挑包
│       ├── native/               # JNI 层（custom_controller.cpp、bridge_*.cpp、agent_exec.c）
│       └── res/xml/              # backup_rules.xml / data_extraction_rules.xml 等安全配置
├── agent/                        # 自包含 C++20 Native Agent（CMake + Ninja + CTest）
│   ├── CMakeLists.txt            # petit_core / libpetit_agent.so / petit_agent_tests / petit_probe
│   ├── include/petit/            # 公共头文件（含 nav/ 下 nav_types + 6 模块头文件）
│   ├── src/                      # 27 个自定义动作、视觉算子、ONNX 鱼影引擎与 --probe（7 ops）
│   │   └── nav/                  # 6 模块：homography_stitch / island_cache / pose_estimator / route_planner / task_nav_actions / voxel_detector
│   └── tests/                    # 宿主机离线单元测试与 probe_main.cpp
├── resource/                     # PI V2 资源根目录（打包为 assets/pi.zip 与独立资源包）
│   ├── interface.json            # 28 任务 / 6 分组 / 6 预设 / 120 选项声明
│   ├── manifest.json             # 版本、模板计数与模型 SHA-256 清单
│   ├── LICENSE & THIRD_PARTY_NOTICES.md
│   └── resource/
│       ├── data/redeem_codes.json            # 内置 11 个国服公测兑换码
│       ├── image/{dialogue,exploration,fishing,nav,rhythm,ui}/  # 37 张触屏视觉模板
│       ├── model/ocr/{det.onnx,rec.onnx,keys.txt}               # PP-OCRv6 small（必需）
│       ├── model/detect/fishing/fish_n_640.onnx                 # YOLOv8n 鱼影检测（可选）
│       ├── pipeline/*.json                   # 9 份 MaaFramework Pipeline 入口定义（含 nav_map.json）
│       └── presets/default_anchors.json      # 18 点位 + 33 ROI 默认安全区锚点
├── ai/skills/petitmeow-setup/    # 面向外部 AI 客户端的 MCP 接入 Skill（SKILL.md）
├── scripts/                      # 构建、校验、视觉基准与 MCP 代理脚本
│   ├── build-agent.ps1           # 交叉编译 arm64-v8a libpetit_agent.so 与宿主机 ctest
│   ├── build-resource-pack.ps1   # 组装完整 / -lite 资源包、校验 URL 白名单与 SHA-256
│   ├── check_i18n_strings.py     # i18n 字符串与允许表校验（配 chinese_literal_allowlist.tsv）
│   ├── ci_preview_version.py     # SemVer 2.0.0 预览版号计算（配 test_ci_preview_version.py）
│   ├── setup_maa_framework.py    # 拉取并缓存指定版本 MaaFramework 预编译库
│   ├── vision_benchmark.py       # 离线视觉回归基准（0 FP 硬门禁，配 schema 与单测）
│   └── mcp/                      # 纯 Python 3 标准库 MCP stdio 代理及单测
│       ├── petitmeow_mcp_proxy.py
│       └── test_petitmeow_mcp_proxy.py
├── build-logic/                  # Gradle 约定插件与 R8 / PI 资产校验任务
├── gradle/                       # Gradle Wrapper 与 libs.versions.toml
├── licenses/                     # 上游与第三方开源许可原文
├── modules/                      # 内部 Gradle 辅助子模块（坐标不变）
│   └── {annotation-api,hidden-api,ksp-processor,macrobenchmark,semi-icons,testapp}/
├── docs/                         # 分类双语文档（README.md + zh/{user,dev} + en/{user,dev}）
├── .github/                      # CI/CD workflows 与双语 ISSUE_TEMPLATE / PR 模板
├── petitmeow.pi-profile.yaml     # PI V2 打包配方、虚拟屏预设与日志收集规则
└── THIRD_PARTY_NOTICES.md        # 第三方组件与模型校验清单（三副本 LF 同步）
```

### 运行时岛屿缓存磁盘布局（`<piRoot>/cache/islands/<island_id>/`）

C++ `island_cache` 与 Kotlin `IslandMapRepository` 共享同一原子落盘目录（OOM 安全 `pano_rect.png` 解码限幅 `<= 2048px`）：

| 文件 | 用途 |
| :--- | :--- |
| `pano_rect.png` | 经 `H_rect` 梯形校正与蛇形拼接的全岛正射全景图 |
| `pano_meta.json` | 岛屿元数据、尺寸、指纹与更新时间（MCP 摘要省略 `self_player_name`，仅输出 `has_self_player_name`） |
| `grid.bin` | 通行/代价栅格（二进制 magic `"PMGD"`，version `1`，支持压缩） |
| `objects.json` | `ClassicalVoxelObjectDetector` 检出的树木、果树、障碍等对象清单 |
| `user_overrides.json` | 用户编辑覆写（`include_zones` 白名单、`exclude_zones` 黑名单、`excluded_ids`、`force_included_ids`、类型改写、阻挡格与自增 `revision` 供 Agent 零重启热重载） |
| `user_overrides.backup.json` | `set_map_overrides` 写入前生成的上一份原子备份 |
| `calibration.json` | 岛屿跑速/视角安全射线自动标定常量 |
| `daily_progress.json` | 按 `06:00`（UTC+8）重置的每日砍树/摇果进度 |
| `minimap_state.json` | 实时位姿、目标与路径状态快照（供 `LiveMinimapCard` 与 `FloatingMinimapController` 渲染） |

---

## 4. 安全与隐私边界速查

| 边界项 | 实现位置 | 保障措施 |
| :--- | :--- | :--- |
| 触点防粘连 | `agent/src/touch_guard.cpp` | RAII `TouchGuard` 退出/异常/急停必然抬手 |
| 主屏隔离 | `capability/VirtualDisplayTools.kt` + `overlay/FloatingMinimapController.kt` | `VIRTUAL_DISPLAY_CONTROL` 强制锁定 `displayId > 0`，禁止无人值守触控 `Display #0`；`FloatingMinimapController` 透明悬浮小地图硬守卫 `(shizuku\|root) && activeVirtualDisplayId > 0`，`accessibility` 下进程级自动关闭 |
| UID 隐私保护 | `capability/UidMasker.kt` | MCP 截屏默认 `mask_uid=true`；BYOK VLM、`RunDiagnosticsSheet` 与可选失败截图上报前强制涂黑右下角 UID |
| 密钥与令牌 | `ai/AiSecretCipher.kt` + `res/xml/*backup*` | API Key 经 `AndroidKeyStore` `AES/GCM/NoPadding` 加密；MCP/AI `SharedPreferences` 与 `unlock/` 排除云备份与换机迁移 |
| 遥测与日志 | `telemetry/TelemetryController.kt` + `TelemetryScrubber.kt` | **双 Opt-in（均默认关闭）**：主开关 `telemetryEnabled` 仅附脱敏 `run_metrics`（**默认零截图**）；仅当独立二级开关 `telemetryAttachScreenshots` 经单独同意弹窗开启后，失败最多附 1 张 `<= 250 KiB` 经 `UidMasker.maskBottomRightUid` 遮黑的 `masked_error_snapshot.jpg`（`isSendDefaultPii=false`、`isAttachViewHierarchy=false`） |
| 资源包安全 | `scripts/build-resource-pack.ps1` + 校准导入 | `interface.json` 严格外链白名单；模型 SHA-256 校验；校准包 `.zip` 导入防 zip-slip |
| CI 审批隔离 | `.github/workflows/pr-check.yml` | PR 须经 `pr-approval` 人工批准，严格 `contents: read` 且绝不透传 Secrets |

---

## 5. `v0.3` 架构演进状态

- **已落地（M1–M3 核心里程碑 + 任务 UI / 诊断 / 双 Opt-in 遥测）**：
  - **M1 视觉热路径与基准**：`image_match.cpp` 整数 SAT + 零漂移方差 + ARMv8-A NEON + `2×` 金字塔；`ThermalPolicy` 提频至 `WaitBite 18 FPS / Reel 26 FPS`（降频 `9 / 13 FPS`）；`WaitBite` `<2,000 px` 门卫预检与 `Reel` `±96×±64` 动态跟踪窗；`fish_n_640.onnx` HUD 预遮罩 + `InferenceEp`（`auto/cpu/ncnn`）；修复 `detect_beach_collectibles`（`66a_coral_near` `0→3`，128 负样本 `0 FP`）；新增离线 `scripts/vision_benchmark.py`（`0 FP` 硬门禁）。
  - **M2 C++20 建图与导航引擎**：`agent/src/nav/` 6 模块落地（`H_rect` 梯形校正与蛇形拼接、`IslandPanoramaCache`、`PoseEstimator2D`、`ClassicalVoxelObjectDetector`、连通分量 2-opt TSP + 加权 A*），新增 `nav_map.json`、`PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting` 与 `--probe nav_detect`。
  - **M3 双模小地图、编辑器与四角自动校准**：`IslandMapEditorScreen` + `LiveMinimapCard`（含 `include_zones` 白名单「仅砍框选区域」与 `revision++` 热重载）、`FloatingMinimapController`、`AutoCornerCalibrator`、`RunDiagnosticsStore` / `RunDiagnosticsSheet`、`LiveRunMetrics` 与 3 个 MCP 地图工具（总计 51 工具）。
- **下一步（M4–M5）**：
  - **M4 存量任务迁移**：将海岸/河道/绕桥钓鱼、定时赶海、捕虫与 NPC 寻路迁移至 `IslandPanoramaCache` + `PoseEstimator2D` 闭环定位（接入 `npc_aisashani.png`）。
  - **M5 多类 ONNX 与门控资产**：多类别 ONNX 检测模型微调与轻量化；补采剩余 20/37 张场景门控手机原生模板（详见 [移动端图标资产与寻路索引](mobile-asset-and-nav-index.md)）。

---

**相关文档**：[用户手册](../user/manual.md) · [后端配置与降级说明](../user/setup-backends.md) · [实机校准指南](../user/calibration-guide.md) · [MCP 服务使用指南](../user/mcp-guide.md) · [CI / CD 工作流说明](ci-workflows.md) · [移动端图标资产与寻路索引](mobile-asset-and-nav-index.md)
