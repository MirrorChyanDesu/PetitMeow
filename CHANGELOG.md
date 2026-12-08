# 更新日志

**简体中文** · [English](CHANGELOG.en.md)

[返回首页](README.md) · [用户手册](docs/zh/user/manual.md) · [构建指南](BUILDING.md)

> **版本编号说明**：本仓库基于 `MaaFwApp` 二次开发（完整保留 `AGPL-3.0-only` 许可与上游署名），现已整理为干净的单提交基线，并通过 `VERSION_CODE_OFFSET = 560` 保持 `versionCode` 与 `v0.2.3-preview.<YYYYMMDD>.<build>` 严格单调递增（高于此前已发布的预览版 `553`/`554`）；首个正式 Git Tag 须 `>= v0.2.3`。下方 `0.1.0` 与 `0.2.0` 对应星布喵独立分叉后的历史里程碑与资源包版本（`resource/manifest.json`）。

## [待发布]

## [0.3.0] - 2026-12-08

### ✨ 新功能

- (统一寻路架构全面升级、自动寻海与友邻聊天全特性) 完整移植并移动端适配 `pr/woodcutting-minimap` 全部 9 轮实机调教算法与上游 `MaaPetit v0.2.0` / PR `#33` 核心特性，将全部 9 项导航相关任务统一规整至 `petit::nav::NavSession`（`Woodcutting` / `CoastalFishing` / `RiverFishing` / `BazaarFishing` / `CoastalPickup` / `BugCatch` / `TongsCatch` / `NpcChat` / `AutoNavigate` / `NavigateToCoast`）：
  - **球面全景建图与地形升级**：四边见海自适应扫图（最高 `12×8`，暗角深海与角落重试）、球面+针孔解析逆投影 LUT、同态高通去暗角、3-DOF 多父节点图 + Huber SE(2) IRLS 闭环平差、6-DOF 仿射海礁精配、紧包围盒 Voronoi 窄缝去条纹融合、折叠/退化缓存与更新失配拒写守卫；升级展平果树找回、青顶屋保真、4 向悬崖/深海/测地线瀑布栅格、危险边软绕行缓冲（`>=2.2`/`>=4.5`）与平地标定走廊搜索。
  - **全屏零盲区定位、多速度标定、夜间砍树与自动寻海**：全屏 3 级定位器 + 4 向离屏箭头环（修 `by=81` 顶边与 `x<54` 左下盲区，实机圆角箭头最小外接三角形 + 对称离群边比规则）、统一视口→全景高通配准映射、VO 空间分桶防浮标假卡与防雪地假停滞、非正前移动航向护栏、多速度平地标定、未知朝向校准、暗夜 3D 树干检测与单挥试探砍树；新增 `NavSession::navigate_to_coast` / `PetitAutoNavigate(target_type="coast")`（实机已见海直出 → 缓存岛外海 A* 直达 → 无缓存 M 图 360° 外海方位兜底）并在「一键海钓」/「赶海」开局默认启用 `auto_nav_to_coast`。
  - **上游 `v0.2.0` 巡海钓鱼与 PR `#33` 友邻聊天**：移植纯 C++20 精确 L2 EDT 2D 距离场等高线纯追踪（`shore_mode="contour_2d"` 默认）、半岛对岸海忽略、脚前水走廊凹湾门控、旋转感知弧线进度、远海地平线返海、绕障中止海向回退、`SmoothTurnServo` `0.48s` 后退掉头、日落 `13×13` Top-Hat 红圈、`#52` 空闲防吞食预检、`#53` 抛竿缺体力收竿补食重锁、做菜蓝品放行 + `(590,660)` 安全点击与 `【焕彩】` 识别；补齐 `PetitNpcChat` 17 位友邻预设、4 对双向异体字别名、手机端 M 图自动选人点追踪、非目标名牌 1 次退出拒接、`2×` 硬超时 + 取消弹窗 3 次熔断、免输入偏好规则与暗色胶囊兜底。
  - **Android 小地图全景缓存自动失效与配置同步**：新增 `PanoCacheTracker` 与 `loadLatestActiveMinimapState` 水位线防劫持机制，重扫/切岛后自动热替换 `IslandMapViewModel` 与 `FloatingMinimapController` 全景底图与格网；`interface.json` 扩展至 136 项选项并对齐 9 项任务区域标签。
- (岛屿建图与自动砍树摇果 · M2) 扩展 MAA PI V2 资源包至 **28 项任务、6 大分组（新增 `mapping` 地图与采集）、6 套一键预设（新增 `AutoWoodcutting` 自动砍树摇果）、120 个选项、27 个 C++ 自定义动作与 9 份 Pipeline JSON（新增 `nav_map.json`）**：
  - `PetitIslandMapInit`：最小缩放 `3×3`–`4×4` 蛇形拖扫、`H_rect` 梯形矫正拼接、岛屿指纹识别与安全射线步速自标定（Shizuku/Root 自动双指捏合，无障碍提示手动缩放）。
  - `PetitIslandMapUpdate`：刚体配准重采样至上一版全景帧，摇空果树 `<=0.45` 格防退化，100% 保留 `user_overrides.json`。
  - `PetitAutoWoodcutting`：读取 `IslandPanoramaCache` 与 `user_overrides.json`（支持白名单 `include_zones`「仅砍框选区域」与 `revision` 实时热重载），结合 `PoseEstimator2D`、连通分量 2-opt TSP + 加权 A* 与 `06:00` UTC+8 日切完成摇果/砍树与地面掉落物清扫。
- (双模小地图与四角自校准 · M3) 新增应用内 Compose 交互地图编辑器（`IslandMapEditorScreen` + `TasksScreen` 紧凑 `LiveMinimapCard`：点按排除/恢复/强选、长按改类、拖拽白名单 `include_zones` 与黑名单 `exclude_zones`、新增节点、禁行刷、30 步撤销、重置误报、SAF `.zip` 导出/导入与原子 `revision++` 热重载）；新增 `Display #0` 虚拟屏 **FloatingX** 透明悬浮小地图（硬守卫 `(shizuku|root) && activeVirtualDisplayId > 0`，无障碍模式进程级自动收起，支持穿透运行 ↔ 快捷编辑）；校准模式新增单帧 **四角自动校准**（`AutoCornerCalibrator`）。
- (任务界面与调试截图检视器) 任务页新增分类 `FilterChip` 栏、搜索框与可折叠分组（筛选态禁用拖拽重排）、详情徽章与地图编辑器快捷入口；新增 `@@PETIT:METRIC@@` 实时指标条（FPS `cur/P50/P95`、电池温度与热控档位、步数、目标数、匹配分）；新增本地 `debug/runs/<run_id>/report.json`（保留近 30 次，随诊断 ZIP 导出）与 `RunDiagnosticsSheet`（指标、错误与上下文提示、脱敏复制及双指缩放 UID 遮黑截图画廊）。
- (双重 Opt-In 遥测隐私) 升级诊断上报为双重默认关闭（`telemetryEnabled` 与二次 `telemetryAttachScreenshots` 均默认 `false`，配有各自独立知情同意弹窗）：主开关仅在失败上报中附加本地脱敏 `run_metrics`（默认零截图）；仅当显式开启二次截图开关后，单次失败才会附加至多 1 张经 `UidMasker.maskBottomRightUid` 遮黑右下角 UID 的 JPEG（`<= 250 KiB`，`masked_error_snapshot.jpg`，`isSendDefaultPii=false`、`isAttachViewHierarchy=false`）。
- (MCP 与 `--probe` 扩展) MCP 服务扩展至 **51 个工具 + 5 个只读资源**（`READ_ONLY` `14`：新增 `list_cached_islands`、`get_island_map_summary`；`CONFIG_WRITE` `14`：新增 `set_map_overrides`；`VIRTUAL_DISPLAY_CONTROL` `23`）；`libpetit_agent.so --probe` 扩展至 **7 项操作**（新增 `nav_detect`）。

### 🚀 优化

- (鱼影检测模型瘦身) 正式采纳 `fp16-weights` 量化版 `fish_n_640.onnx`（`9.34 MiB -> 4.75 MiB`，APK 净减约 `3.88 MiB`，20 帧真机海钓实测 `mean_iou=0.9995`、`18/18` 召回零误框、CPU `p50=28.7 ms`，兼容全量 ARMv8 设备），同步更新 `manifest.json`、`THIRD_PARTY_NOTICES.md` 三副本与双语构建清单校验值。
- (全应用大厂风 UI 样式选择与 Debug 日志控制台) 扩展 `ThemeStyle` 为 **5 套可即时切换的全应用样式**（原生星布 `DEFAULT`、飞书简约 `SEMI_DESIGN`、苹果风极简液态 `APPLE_HIG`、谷歌风质感跃动 `MATERIAL_EXPRESSIVE`、控制台精密工坊 `LINEAR_STUDIO`），涵盖真实色阶/圆角/描边/阴影/按压弹簧/等宽数字 `tnum`、4 种底栏形态与设置页微缩实时预览选择器（`ThemeStylePicker`，完整适配亮/暗/纯黑 OLED 与横竖屏）；全面升级实时与历史 Debug 日志控制台（`RunLogFilter` + `LogConsoleBar`：级别/6 通道筛选、关键词与带步数预算防 ReDoS 正则搜索、折叠组错误上下跳转、舒适/紧凑/等宽终端密度、时钟/`+Δms`/累计时间切换、`debugMode` 缓冲扩容至 2000、`details_json` 格式化与单条/全量保留任务归属的脱敏文本/JSONL 复制，`LogExportService` 调试态附匿名 `diagnostics_index.json`）；同步修复 `train_petit_detector.py` opset 18 `fp16` 动态 `Resize`、`fp16-weights` 权重存储（实测省 `3.88 MiB`、`mean_iou=0.9995`）与旧 3 类 `[7, 8400]` 自动转置。
- (多类 ONNX 底座、金标基准与技术债清零 · M5 离线部分) 扩展 `fish_onnx` / `ort_fish_engine` 支持 9 类统一 YOLO 解码（`[1, N, 6]` / `[1, 4+C, N]` / `[1, N, 4+C]`，兼容旧 3 类 `fish_n_640.onnx` `0..2`）与 `MaaNeuralDetect` 多类参数/解析；在 `maa_agent_main.cpp` 接入 `PETIT_INFERENCE_EP`（`MaaResourceSetOption` `Auto/Cpu/Ncnn`）与 `petit_multi_n.onnx → fish_n_640.onnx` 自动回退；`task_nav_actions.cpp` 接入 `FallbackVoxelObjectDetector`（缺模型/异常/空输出自动回退经典检测器）；`inspect_water_vision` 新增匿名 `nn_models` 元数据；新增 `scripts/{petit_detector_classes.json,build_mobile_golden.py,train_petit_detector.py,test_m5_ml_scripts.py}`（UID 强制涂黑金标集生成、RTX 4060 训练/伪标注/FP16-INT8 量化与一致性校验、`70 MiB` 体积门禁，`.gitignore` 增加 `/.venv-ml/`）；同步清零 3 项 Kotlin 低优技术债（`TelemetryController` 注入 `ioDispatcher`、`IslandMapRepository.backupOverrides` 加锁原子写、`ReadOnlyDiagnostics` 双语路径修正与去重）。
- (既有任务导航统一迁移 · M4) 抽出共享 `petit::nav::NavSession`（`nav_session.{hpp,cpp}`，消除 `task_nav_actions.cpp` 305 行重复实现与巡逻重复辅助函数，含停止窗口 RAII 关图与零标定 `0.25°/px` 回退），将 `PetitCoastalFishing`、`PetitCoastalPickup`、`PetitAutoBugCatch`、`PetitNpcChat` 及 `run_auto_navigate_with_nav` 统一接入 `IslandPanoramaCache`、`PoseEstimator2D`、`include_zones`/`exclude_zones` 热重载与 `<=12 Hz` 实时 `minimap_state.json`（兼容 `BackendMode::Accessibility` 单指 260ms 步进、消除同行走同转镜头 `yaw` 重复累计、无缓存 100% 静默回退旧逻辑；`NpcChat`/`AutoNavigate` 原始目标名与自由输入 OCR 文本全量脱敏，改用 FNV-1a 进程内锚点键）。
- (视觉热路径 · M1) `image_match.cpp` 升级为精确整数 SAT + 零漂移方差 + ARMv8-A NEON + `2×` 金字塔；`ThermalPolicy` 提升至 `WaitBite=18 FPS`（降频 `9`）/ `Reel=26 FPS`（降频 `13`）；`WaitBite` 引入 `<2,000 px` 守门员快筛（宿主机 `0.0039 ms/frame`）+ 周期性安全精检；`Reel` 引入 `±96×±64` 动态追踪窗；`fish_n_640.onnx` 新增 HUD 摇杆/按键预遮罩与 `InferenceEp`（`auto/cpu/ncnn`）。

### 🐛 Bug 修复

- (沙滩采集物识别 · M1) 修复 `detect_beach_collectibles` 漏检问题（`66a_coral_near` `0 -> 3`，128 张非沙滩负样本保持 `0 FP`）。

### 📚 文档

- (CI 持久化签名) 为 `huanxin886/PetitMeow` 启用持久化 Release Keystore（`ANDROID_KEYSTORE_*` Secrets，RSA-4096），`v0.2.3-preview.20261207.562` 之后的官方预览版与正式版共用同一证书支持直接覆盖升级，并在双语文档公示公钥证书 SHA-256 指纹与一次性迁移说明（`pr-check.yml` 保持零 Secrets）。
- (v0.3 双语同步) 同步更新根目录 `README`、`CHANGELOG`、`BUILDING`、分类 `docs/{zh,en}/{user,dev}/`、`.github` 模板与 `ai/skills/petitmeow-setup/SKILL.md`，覆盖 M1–M3、28 任务 / 6 分组 / 6 预设 / 120 选项、MCP 51 工具、双模小地图、调试检视器与双重 opt-in 遥测说明。
- (双语文档) 参考 `architect9331/MaaPetit` 的视觉排版与章节结构，全面重写并补齐中英双语根目录文档（`README`、`CHANGELOG`、`BUILDING`）及 `docs/` 专项手册。
- (社区模板) 新增 `.github/ISSUE_TEMPLATE/`（Bug 反馈、功能建议、机型校准与模板补采、文档改进与 `config.yml`）与 `.github/PULL_REQUEST_TEMPLATE.md` 标准化中英双语预设模板。
- (资产校正) 同步文档中过期的 `bubble_quote` / `dialogue_text` 锚点 ROI 坐标，并将鱼影模型路径统一更正为 `resource/model/detect/fishing/fish_n_640.onnx`。

### 🔧 CI 与工程

- (离线视觉基准 · M1) 新增 `scripts/vision_benchmark.py`（`0 FP` 硬门禁）、`scripts/vision_benchmark.schema.json` 与 `scripts/test_vision_benchmark.py`，并纳入 CI Python 单元测试流水线。
- (目录规整) 将 6 个内部 Gradle 辅助子模块收拢至 `modules/`（`settings.gradle.kts` 保持原模块坐标不变），将 MCP stdio 代理脚本移入 `scripts/mcp/`，并将 `docs/` 分类整理为 `zh/{user,dev}` 与 `en/{user,dev}`（附 `docs/README.md` 双语总导航）；`THIRD_PARTY_NOTICES.md` 三副本同步修正 `resource/model/detect/fishing/fish_n_640.onnx` 路径。
- (历史整合) 整合为干净的单初始 GPG 签名提交（保留完整 `AGPL-3.0-only` 许可与上游署名），新增 `VERSION_CODE_OFFSET = 560` 防止 `versionCode` 与预览版号降级，并将 MCP 代理单测纳入 CI。
- (仓库清理) 归档本地调试样本目录 `samples/`、构建输出 `dist/` 以及已废弃的上游 `MaaFwApp` 模板文件。
- (忽略规则) 扩展 `.gitignore`，补充本地签名密钥与凭据文件、Gradle/NDK/CMake 构建产物、抓帧缓存与临时文件拦截规则。

## [0.2.3-preview.20261207.553] - 2026-12-07

### ✨ 新功能

- (本地 MCP 服务) 新增零第三方 HTTP 依赖、默认关闭的本地 Streamable HTTP（JSON-RPC 2.0）控制桥 `mcp/`（默认监听 `127.0.0.1:18421`，支持 opt-in 局域网），强制拒绝任意 `Origin`、校验 `Host` 白名单、禁用 HTTP 3xx 重定向，采用 256-bit 恒定时间 Bearer 令牌与独立 `specialUse` 前台服务；配套纯 Python 3 标准库 PC stdio 代理 `scripts/mcp/petitmeow_mcp_proxy.py` 与 `ai/skills/` 技能说明。（`e8b6a80`） @huanxin886
- (能力内核) 新增无协议业务能力层 `capability/`，统一暴露 **48 个工具**（`READ_ONLY` 12 / `CONFIG_WRITE` 13 / `VIRTUAL_DISPLAY_CONTROL` 23，三档热生效）与 **5 个只读资源**，提供 AIDL `94..104` 文件型截帧、`UidMasker` 右下角 UID 遮黑、20 份自动配置备份轮转、原子批量配置编辑、`OfflineOcrEngine`（MaaFramework PP-OCRv6）与 `AgentProbeBridge`。（`e8b6a80`） @huanxin886
- (BYOK AI 助手) 新增与 MCP **彻底解耦、默认关闭**的内置 BYOK AI 助手 `ai/`：使用 AndroidKeyStore `AES/GCM/NoPadding` 加密保存用户自有 API Key（排除出云备份与换机迁移）、禁用重定向、通过 `MaaFloatingNoticeDialog` 完成知情同意；支持 `PendingToolApproval` 人工确认对话、一键脱敏日志诊断、公告兑换码提取以及默认关闭的 UID 遮黑 VLM 慢通路兜底（硬拦截 CAPTCHA、付费与登出）。（`e8b6a80`） @huanxin886
- (离线视觉探针) 为 `libpetit_agent.so` 新增离线 `--probe` 命令行模式（6 项视觉探测操作，NDK 29 16KB 页对齐），便于无实机侵入下批量回归模板与分割算法。（`e8b6a80`） @huanxin886
- (结构化实时日志) 新增 stdout `@@PETIT:INFO|OK|WARN|ERR@@` 结构化日志通道并接入默认进度页，覆盖全部 24 个 C++ 自定义动作的中文实时进度、心跳、汇总、取消状态与计数器。（`072219e`） @huanxin886
- (自动拾取) 完成移动端自动拾取/采集（对应桌面端自动 `[F]`）：新增不透明炭棕胶囊检测器 + OCR 门控 + 扩展安全交互词表（含「采摘 / 摇树 / 挖掘」）。（`072219e`） @huanxin886
- (可选匿名诊断) 引入默认关闭（opt-in）的 `sentry-android-core` `8.58.0` 崩溃与失败诊断上报（兼容自建 GlitchTip），强制禁用 `auto-init`、零截图/零附件（`failure_attachments_sample_rate = 0.0`）、本地 PII 脱敏并配备知情同意弹窗。（`072219e`） @huanxin886

### 🚀 优化

- (原生手游模板) 在 `MaaFwVirtualDisplay`（`1280×720`）上系统采图，累计将 **17/37** 张模板替换为原生手游裁图：首批完成 14 张（含全部 `fishing/` 与 `nav/` 模板，C++ 探针 `112/112 PASS`），随后新增 3 张原生对话模板（`0/194 FP`），并同步 `camera_drag_center (660, 290)`、`jump_button (992, 411)`、`bubble_quote` 与 `dialogue_text` 等实机锚点。（`072219e`、`e8b6a80`） @huanxin886
- (自动钓鱼与防干扰) 移植弹性 HSV 连通域「友邻来电」检测器（`0/199 FP`）并在钓鱼/巡逻任务中接入 1.5s 节流自动挂断；收紧月卡推广遮罩弹窗拦截；新增单指浮漂瞄准摇杆与取消滑动、工具栏帧差防误触星湾图标、抛竿按钮金环咬钩兜底（`0/149 FP`）、0.42s 蓄力松手捕虫/钳子赶海与竞争边距校验、分段 `drag_camera`、摇杆遮罩及沙滩采集物转向。（`072219e`、`e8b6a80`） @huanxin886
- (界面交互) 将 `RunLogPanel` 底部停靠到 `TaskWorkspace`（支持全屏/分屏/折叠切换与底部折叠摘要栏），并在 `RunLogRows` 中将任务间尾部 `Info` 进度行归入下一张任务卡；将欢迎公告由底部弹窗改为居中悬浮 `MaaAnnouncementDialog`（1085/1085 i18n 键一致）。（`1591900`） @huanxin886
- (更新与合规) 应用内更新源默认指向 GitHub Releases（未配置 RID 时置灰不可选通道）；随包内嵌完整 `AGPL-3.0-only` `LICENSE` 与 `THIRD_PARTY_NOTICES.md`，支持原生 Compose `MaaFloatingNoticeDialog` 查阅；移除 `resource/interface.json` 欢迎语与任务描述中的 PC 键帽措辞。（`072219e`、`3db9737`） @huanxin886

### 🐛 Bug 修复

- (启动白屏误判) 修复 `image_match.cpp` `CCoeffNormed` 中 IEEE-754 float32 截断与积分图相消导致纯白（255）启动闪屏误得 `+1.0` 的缺陷：全 3 条路径补齐最小方差守卫，要求 `TemplateHudProbe::rod_match_score` 局部标准差 `>= 12`；加固 `PetitStartGame` 对健康忠告/加载文本/隐私协议/进服公告的拦截，仅在非白屏（中心标准差 `>= 18` 且已点击进入或耗时 `>= 8s`）时允许纯图标 HUD 兜底（C++ 单测 34/34 PASS）。（`1591900`） @huanxin886
- (日常任务适配) 适配手机端布局下的手机菜单入口、多尺度 UI 模板匹配与礼包码兑换流程，补齐 `test_v2_tasks.cpp` 与 `CoordMathTest.kt` 回归用例。（`9e34a9c`） @huanxin886
- (特权后端竞态) 修复 `ProcessServiceConnectorBackend.kt` 写入 `activeLaunch` 前即启动连接协程的竞态条件，改为惰性启动。（`7ed2cca`） @huanxin886
- (能力层与 AI 修复) 修复 `RoutingRunnerPort.start()` 状态同步竞态、`AiChatOrchestrator` 的 `tool_calls` 闭包与 `CancellationException` 传播问题，以及 C++ 路径反斜杠穿越校验与月卡推广弹窗误判。（`e8b6a80`） @huanxin886

### 📚 文档

- (资产与工作流文档) 新增 [docs/zh/dev/mobile-asset-and-nav-index.md](docs/zh/dev/mobile-asset-and-nav-index.md)（37 张模板资产索引与导航架构对比）、[docs/zh/dev/ci-workflows.md](docs/zh/dev/ci-workflows.md)（CI/CD 与审批门禁说明）与 [docs/zh/user/mcp-guide.md](docs/zh/user/mcp-guide.md)（48 工具 + 5 资源使用指南）。（`072219e`、`3db9737`、`e8b6a80`） @huanxin886

### 🔧 CI 与工程

- (完整 CI/CD 流水线) 新增 `_build-and-check.yml`（复用校验/编译/打包）、`ci.yml`（push 自动构建）、`pr-check.yml`（`environment: pr-approval` 人工审批门禁、零 Secrets）、`nightly-preview.yml`（每日 03:00 UTC+8 条件兜底预发布）、`release.yml`（正式 Tag 强签名发版）以及 `scripts/ci_preview_version.py` 及其单元测试。（`3db9737`） @huanxin886
- (推送自动预发布) `ci.yml` 在 `main` push 构建完成后零重复编译自动发布 GitHub Pre-release（幂等更新并写入 `<!-- petitmeow-commit: <sha> -->` 标记），`nightly-preview.yml` 自动跳过已发布提交。（`959a092`） @huanxin886
- (跨平台与换行符修复) 修复 `build-agent.ps1` / `build-resource-pack.ps1` 在 Linux `pwsh` 下的反斜杠路径、剥离 `build-agent.ps1` 既有 UTF-8 BOM 并加入跨平台 16KB（`0x4000`）ELF `PT_LOAD` 对齐校验；新增 `.gitattributes` 锁定 `keys.txt`、`data/*.json`、三份 `THIRD_PARTY_NOTICES.md`、`gradlew` 与 `*.sh` 为 LF，并在 `BuildSettings.kt` 中优先采纳 `-Pbuild.releaseAbi`；以 `PETIT_REPO_RESOURCE_DIR` 替换 C++ 单测中的硬编码 Windows 路径；CI 改用预装 Android `cmdline-tools`（替代 `setup-android@v3`）并固定 `sdkmanager` 包名为 `platforms;android-37.0` 与 `build-tools;36.1.0`。（`3db9737`、`614a5a8`、`a3c9507`、`355f250`、`15c28cc`） @huanxin886

## [0.2.0] - 2026-12-06

### ✨ 新功能

- (任务矩阵扩展) 将 MAA PI V2 资源包扩展至 **5 大分组、25 项任务、5 套一键预设、97 个选项**与 **51 个校准槽位**（18 点位 + 33 ROI，10 个校准分类 Chip，1081/1081 i18n 键一致）。（`f01a3ca`） @huanxin886
- (进服状态机) 升级 `PetitStartApp` → `PetitStartGame` 状态机：点击「开始游戏」与「进入游戏/点击进入」、支持热更新/重启自动重拉起、遇登录/短信验证弹窗安全暂停、关闭进服弹窗，连续 2 帧确认主世界 HUD 后方才成功。（`f01a3ca`） @huanxin886
- (C++20 Agent 全面扩展) 扩展至 24 个自定义动作（宿主机单测 33/33 PASS，`arm64-v8a` 16KB 页对齐）：
  - 多指 `VirtualJoystick`（`contact 0` 摇杆、`contact 1` 镜头拖动、`contact 2` 动作按键、RAII `TouchGuard` 与无障碍单指降级）。
  - 全套日常领奖（飞件箱、活动中心消费词拦截、络米足迹、万象收藏图鉴、星空街市日常、内置 11 个公测兑换码、友邻 NPC 对话）。
  - 海岸 / 河道 / 星空街市绕桥巡逻钓鱼、多光照水域与鱼影融合（解除 `B-G >= 12` 硬锁），以及 `NeuralNetworkDetect` 接入 `model/detect/fishing/fish_n_640.onnx`。
  - 定时双道防涉水沙滩赶海、3D 信标寻路、11 级优先级综合常驻探索辅助（烹饪 / 拾取 / 捕虫 / 钳子 / 30 FPS 节拍演奏 / 自动收线）与 `PetitInspectUI` 离线诊断快照。（`f01a3ca`） @huanxin886

### 🚀 优化

- (30 FPS 锁帧调优) 在 `GameFpsWatcher` 中静音 `<30 FPS` 低帧率警告（保留实时 FPS 显示），并将 `TapHoldPolicy` 的 `PAD_BELOW_FPS` 从 `30f` 下调至 `18f`。（`f01a3ca`） @huanxin886
- (切页流畅度) 将 `ResourcePackManager.isCustomPackInstalled()` 与 `ThermalPreferences.load()` 移至 `Dispatchers.IO` 并改用 `collectAsStateWithLifecycle()`；首帧 350ms 后常驻 4 个顶层 `HorizontalPager` 页签消除切换掉帧；仅在 `ACCESSIBILITY` 后端注册 `MediaProjection` 启动器；将 debug Compose tracing 收到 `-PenableComposeTracing=true` 开关后。（`bc1d4fd`） @huanxin886

### 🔧 CI 与工程

- (NDK 29 与默认包名) `scripts/build-agent.ps1` 优先选择 **Android NDK 29+（LLVM 20）**，避免 NDK 27（LLVM 18）`llvm-strip` 破坏 `patchelf` 处理后的 `libopencv_world4.so` 16KB `PT_LOAD` 对齐；将 `PetitStartApp` / `PetitStopApp` 默认包名设为实测国服包名 `com.miHoYo.Planet`。（`bc1d4fd`） @huanxin886

## [0.1.0] - 2026-12-06

### ✨ 新功能

- (Android MVP 首发) 基于 `Aliothmoon/MaaFwApp` 独立分叉并重塑为 **星布喵 (PetitMeow)**（`io.github.huanxin886.petitmeow`），采用 `AGPL-3.0-only` 许可并附带 `THIRD_PARTY_NOTICES.md` 与 `licenses/`。（`65c671b`） @huanxin886
- (零遥测改造) 移除上游默认遥测并默认关闭 `autoCheckUpdate`，确保零静默联网。（`65c671b`） @huanxin886
- (三后端支持) 在 Shizuku 与 Root 之外新增第三后端 **无障碍服务 + MediaProjection**（通过 MaaFramework `CustomController` JNI `libcustom_controller.so` 实现）。（`65c671b`） @huanxin886
- (C++20 Native Agent) 新增自包含 `agent/` → `libpetit_agent.so`（16KB 页对齐），包含 `MatchHeight` 安全区 `CoordMapper`、三层 `ResourceResolver`、RAII `TouchGuard`、`BackendCapability` 自适应节拍、日落适配咬钩与红线脉冲钓鱼、零饥饿自动吃食、自动对话推进与 `FishOnnxDetector` 预留接口。（`65c671b`） @huanxin886
- (实机校准模式) 内置冻结抓帧校准界面（立即 / 3 秒 / 5 帧连拍、双指缩放、拖拽点位与 ROI、模板 PNG 裁剪及 `.zip` 离线导入导出）。（`65c671b`） @huanxin886
- (三层资源包与安全护机) 落地解耦 MAA PI V2 资源包（37 张无 PC 键帽模板、`PP-OCRv6 small`、`fish_n_640.onnx`）、保留 `overrides/` 的 SAF 热导入与 `-PbundleModels=false` 构建开关；在 `RunForegroundService` 中实现电池温控守卫（`≥44°C` 降频 / `≥47°C` 暂停）与双音量键急停。（`65c671b`） @huanxin886
