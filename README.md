<div align="center">

<img src="resource/resource/icon.png" alt="PetitMeow" width="180" height="180" />

# 星布喵 (PetitMeow)

**简体中文** · [English](README.en.md)

✨ 一款面向《星布谷地》（*Petit Planet*）的 Android 端独立开源小助手 ✨

[![版本](https://img.shields.io/github/v/release/huanxin886/PetitMeow?include_prereleases&label=release&color=2f7d57)](https://github.com/huanxin886/PetitMeow/releases)
[![CI](https://img.shields.io/github/actions/workflow/status/huanxin886/PetitMeow/ci.yml?branch=main&label=CI)](https://github.com/huanxin886/PetitMeow/actions/workflows/ci.yml)
[![Stars](https://img.shields.io/github/stars/huanxin886/PetitMeow?color=d6a24a)](https://github.com/huanxin886/PetitMeow/stargazers)
[![下载量](https://img.shields.io/github/downloads/huanxin886/PetitMeow/total?color=4a9f76)](https://github.com/huanxin886/PetitMeow/releases)
[![平台](https://img.shields.io/badge/platform-Android%209%2B%20arm64--v8a-237483)](https://github.com/huanxin886/PetitMeow/releases)
[![许可](https://img.shields.io/badge/license-AGPL--3.0--only-54665e)](LICENSE)

基于 **MaaFramework v5.16.1**（Project Interface V2）与自包含 **C++20 Native Agent** 构建，覆盖《星布谷地》国服（`com.miHoYo.Planet`）进服启动、日常领奖、多场景自动钓鱼、定时双道赶海、3D 信标寻路与常驻探索辅助，并提供实机校准、本地 MCP 服务与独立 BYOK AI 助手。

Powered by [MaaFramework](https://github.com/MaaXYZ/MaaFramework) & [MaaFwApp](https://github.com/Aliothmoon/MaaFwApp)

[下载最新版](https://github.com/huanxin886/PetitMeow/releases) · [用户手册](docs/zh/user/manual.md) · [更新日志](CHANGELOG.md) · [构建指南](BUILDING.md)

</div>

> **应用包名**：`io.github.huanxin886.petitmeow` · **目标游戏**：`com.miHoYo.Planet`（简体中文界面） · **开源许可**：[AGPL-3.0-only](LICENSE)

## 独立开源免责声明与安全红线

- **独立项目**：星布喵（PetitMeow）是由独立开发者维护的免费开源项目，基于 [Aliothmoon/MaaFwApp](https://github.com/Aliothmoon/MaaFwApp) 二次开发，并参考 [architect9331/MaaPetit](https://github.com/architect9331/MaaPetit) 与 [mywen35-beep/XXB](https://github.com/mywen35-beep/XXB) 的视觉算法、通用模板与公测兑换码清单，**与 Aliothmoon、architect9331、mywen35-beep 及游戏官方均无任何隶属、授权或合作关系**。
- **纯视觉模拟触控**：仅通过系统截屏与触控输入接口运行，**不读取、不注入、不修改任何游戏进程内存或网络封包**。
- **默认关闭遥测（零截图、零附件）**：内置可选匿名崩溃与失败诊断上报（`sentry-android-core` `8.58.0`，`MIT` 许可，兼容自建 GlitchTip），默认关闭（opt-in）且在 `AndroidManifest.xml` 强制禁用自动初始化；仅在用户于设置页主动开启并同意知情弹窗后生效，严格本地脱敏且**零截图、零附件上传**（`failure_attachments_sample_rate = 0.0`）。
- **零静默联网与外链白名单**：默认关闭启动自动检查更新；`interface.json` 仅放行顶层 `github` 仓库地址与 `telemetry.sentry.dsn`，其余任意 `http(s)://` 外链 URL 均在校验阶段直接拦截；所有截图、OCR、ONNX 模型推理与校准数据均在本地完成。
- **风险自担**：请合理使用并自行承担账号与设备相关风险；《星布谷地》名称与相关游戏素材权利归原权利人所有。

## 下载与安装

前往 [GitHub Releases](https://github.com/huanxin886/PetitMeow/releases) 下载 **Android `arm64-v8a` 安装包**（`PetitMeow-<version>-arm64-v8a.apk`，当前为 `v0.2.3-preview.*` 自动预览系列，具体以 Releases 页面最新预发行版为准），并可按需核对同页提供的 `.sha256` / `SHA256SUMS.txt`。应用内更新默认从 GitHub Releases 检查与下载。

- **可选离线资源包**（供设置页通过系统文件选择器 SAF 热导入，不覆盖用户 `overrides/`）：
  - 完整版：`petitmeow-resource-v0.2.0.zip`（含 `PP-OCRv6 small` 与可选 `fish_n_640.onnx`）
  - 精简版：`petitmeow-resource-v0.2.0-lite.zip`（排除 `.onnx` 模型，保留字典、模板与锚点）

> [!WARNING]
> **关于 CI 预览版临时签名**：未配置持久化 Release Keystore 的 CI 预览版会使用每次构建临时生成的测试证书签名。跨签名升级或切换正式版前**必须先卸载旧包**；卸载会清除应用私有外部目录，如需保留实机校准数据，请先在「实机校准模式」中离线导出 `.zip` 备份。

**推荐显示基准**：虚拟屏或设备渲染采用 **720P（`1280×720`，16:9）**、游戏内 **`UI缩进 = 0`**、简体中文界面（`com.miHoYo.Planet`）。首次安装请先阅读[快速开始](docs/zh/user/manual.md#快速开始)完成后端授权与预设核对。

## 功能一览

- 🚀 **完整进服状态机（`PetitStartApp` → `PetitStartGame`）**：先以标准 `StartApp` 拉起 `com.miHoYo.Planet` 兼容后台虚拟屏，再自动点击「开始游戏 / 进入游戏」、处理热更新与重启自动重拉起、拦截白屏闪屏误匹配、遇到登录验证弹窗安全暂停，**连续 2 帧确认主世界 HUD 后才返回成功**。
- 📅 **日常与福利（7 项）**：覆盖飞件箱、活动中心签到与领奖（严格排除购买/充值/前往/解锁/兑换/抽取/祈愿）、络米足迹、万象收藏图鉴、星空街市日常、批量兑换礼包码（内置 11 个公测码 + 自定义码）与友邻 NPC 对话。
- 🎣 **多场景自动钓鱼**：覆盖**定点自动钓鱼**、**海岸巡逻海钓**、**河道巡逻钓鱼**与**星空街市绕桥钓鱼**；解除晴天深海 `B-G >= 12` 硬锁以适配多光照水域，可选融合 `fish_n_640.onnx` 鱼影检测（缺模型自动降级），支持单指瞄准摇杆、抛竿金环咬钩兜底、红线脉冲控线、零饥饿自动补食与 1.5s 节流友邻来电自动挂断。
- 🐚 **定时双道沙滩赶海**：`PetitCoastalPickup` 沿双道沙滩防涉水巡逻，默认仅拾取贝壳与珊瑚枝、屏蔽雪球、联动钳子赶海并支持轮间等待。
- 🗺️ **3D 信标寻路**：`PetitAutoNavigate` 追踪靶心信标，支持俯仰极性自适应、分段镜头滑动、自动冲刺与卡死侧翼绕行。
- 🧭 **常驻探索辅助（11 级优先级调度）**：支持 `PetitExplorationAssist` 综合并发调度及 8 项独立子任务，包含炭棕胶囊 + OCR 门控自动拾取（支持采摘 / 摇树 / 挖掘与黑白名单）、自动烹饪、0.42s 按住松手自动捕虫与钳子赶海、30 FPS 适配自动节拍演奏、手动抛竿自动收线、零饥饿双轨自动吃食与奶油气泡自动对话推进。
- 📱 **手机 30 FPS 锁帧与原生触屏模板**：针对移动端锁 30 FPS 静音 `<30 FPS` 警告、下调点击补足阈值并启用低帧率单帧切姿确认；内置 37 张无 PC 键帽模板（其中 **17/37** 已替换为 `1280×720` 虚拟屏原生裁图），进度页底部停靠实时 `@@PETIT:...@@` 结构化中文日志。
- 🔌 **三后端与多指虚拟摇杆**：支持 **Shizuku（推荐）**、**Root** 与 **无障碍 + MediaProjection**；提权模式支持后台虚拟屏与 `contact 0/1/2` 三指并发操作，无障碍模式自动降级为分段单指移动与保守红线脉冲。
- 🎯 **三层资源包与实机校准**：`overrides/` 覆写层独立于 APK 升级与资源包热导入；内置冻结抓帧校准器（立即 / 3 秒倒计时 / 5 帧连拍、10 分类 Chip、双指缩放、拖拽 `18 点位 + 33 ROI`、裁剪模板 PNG 与 `.zip` 离线导入导出）。
- 🛡️ **安全护机机制**：RAII `TouchGuard` 异常/退出强制抬手；**双音量键急停**（同时按下音量上下键 300ms 立即中止）；**电池温控守卫**（`≥44.0°C` 降频 `fps_scale=0.5`、`≥47.0°C` 自动暂停、`≤41.5°C` 回滞恢复）。
- 🤖 **本地 MCP 服务与独立 BYOK AI 助手**：二者**默认关闭、零互相耦合**，共享底层 `capability/` 能力内核；MCP 提供 **48 个工具 + 5 个只读资源**供外部 AI 客户端连接调试，BYOK AI 助手支持用户自带 OpenAI 兼容 API Key 完成受控对话、脱敏日志诊断、公告兑换码提取与默认关闭的 UID 遮黑 VLM 兜底。

<details>
<summary>📋 查看全部 25 项任务与 5 套一键预设</summary>

### 一键预设（5 套）

| 预设标识 | 中文名称 | 默认编排内容 |
| :--- | :--- | :--- |
| `DailyClaims` | 日常领奖一条龙 | 飞件箱 + 活动中心 + 络米足迹 + 万象收藏图鉴 + 星空街市日常（附可选启动 / 兑换码 / 关游戏） |
| `FixedFishing` | 定点自动钓鱼 | `PetitFixedFishing` 默认 20 竿，开启自动瞄准、ONNX 融合、补食、OCR 与红线温和脉冲 |
| `CoastalFishing` | 海岸巡逻海钓 | `PetitCoastalFishing` 默认 20 条 / 15 分钟往返巡逻 |
| `CoastalPickup` | 定时自动赶海 | `PetitCoastalPickup` 默认 5 分钟、仅拾取贝壳与珊瑚枝、屏蔽雪球并联动钳子赶海 |
| `ExplorationFull` | 常驻探索全开 | `PetitExplorationAssist` 开启节拍演奏、对话、吃食、收线、拾取、跳跃、钳子、捕虫、烹饪 9 项伴随辅助 |

### 任务清单（25 项 · 5 大分组 · 97 个选项）

| 分组 | # | Task 名 | 中文名称 | 说明 |
| :--- | ---: | :--- | :--- | :--- |
| **游戏启停** (`game_control`) | 1 | `PetitStartApp` | 启动并进入星布谷地 | `StartApp` 拉起 `com.miHoYo.Planet` 后串联 `PetitStartGame` 完成标题点击、热更新/重启重拉起与 2 帧 HUD 确认 |
| | 2 | `PetitStopApp` | 关闭星布谷地 | 强制停止游戏进程（默认 `com.miHoYo.Planet`） |
| **日常领取** (`routine`) | 3 | `PetitClaimMail` | 领取飞件箱 | 依次领取日常飞件与系统飞件，可选删除已读 |
| | 4 | `PetitClaimEvents` | 活动中心签到与领奖 | 遍历红点页签与七日七盏茶，严格排除购买/充值/前往/解锁/兑换/抽取/祈愿 |
| | 5 | `PetitClaimFootprints` | 领取络米足迹 | 常驻页 + 橙色跳转箭头 + 侧栏礼物角标循环领取并核验按钮消失 |
| | 6 | `PetitClaimEncyclopedia` | 领取万象收藏图鉴 | 礼物角标扫描 + 页签签名防死循环领取 |
| | 7 | `PetitClaimBazaarDaily` | 领取星空街市日常 | 自动领取星空街市日常面板奖励 |
| | 8 | `PetitRedeemCodes` | 批量兑换礼包码 | 读取内置 `redeem_codes.json`（11 个公测码）+ 自定义码并汇总结果 |
| | 9 | `PetitNpcChat` | 友邻 NPC 对话 | 与当前或指定友邻多轮对话，可选优先金色选项 |
| **钓鱼与赶海** (`periodic`) | 10 | `PetitFixedFishing` | 定点自动钓鱼 | 支持鱼影自动瞄准、品质筛选、ONNX 融合、补食、OCR 与红线脉冲 |
| | 11 | `PetitCoastalFishing` | 海岸巡逻海钓 | 多光照海岸往返/单程寻鱼海钓（推荐 Shizuku / Root） |
| | 12 | `PetitRiverFishing` | 河道巡逻钓鱼 | 内陆河道水域分割沿岸巡逻钓鱼（推荐 Shizuku / Root） |
| | 13 | `PetitBazaarBridgeFishing` | 星空街市绕桥钓鱼 | H 形路线四桥角巡航，可选避让其他玩家（推荐 Shizuku / Root） |
| | 14 | `PetitCoastalPickup` | 定时自动赶海 | 双道沙滩防涉水拾取贝壳与珊瑚枝、屏蔽雪球、联动钳子与轮间等待（推荐 Shizuku / Root） |
| **常驻探索辅助** (`assist`) | 15 | `PetitExplorationAssist` | 综合常驻探索辅助 | 11 级优先级并发调度，含互斥与冷却保护期 |
| | 16 | `PetitAutoCooking` | 自动烹饪 | 无 PC 键帽模板跳过烹饪动画并确认出锅奖励 |
| | 17 | `PetitAutoPickup` | 自动拾取 | 炭棕胶囊检测 + OCR 门控（含采摘/摇树/挖掘）、雪球屏蔽与黑白名单 |
| | 18 | `PetitAutoBugCatch` | 自动捕虫 | 半分辨率黄色预筛 + 5 尺度透明掩膜匹配 `bug_catch_icon.png` + 0.42s 蓄力松手 |
| | 19 | `PetitAutoTongs` | 自动钳子赶海 | 半分辨率黄色预筛 + 5 尺度透明掩膜匹配 `tongs_catch_icon.png` + 0.42s 蓄力松手 |
| | 20 | `PetitAutoRhythm` | 自动节拍演奏 | 听音记录主持人 9 态动作与脉冲，30 FPS 优化，A/W/D 三键回放 |
| | 21 | `PetitAutoReel` | 手动抛竿自动收线 | 手动抛竿后自动监测咬钩（含金环兜底）并脉冲控线收竿 |
| | 22 | `PetitAutoEat` | 零饥饿自动吃食 | 双轨检测空心 `0` 饥饿值与低体力吐司，过饱自动取消熔断 |
| | 23 | `PetitAutoDialogue` | 自动对话推进 | 奶油底色气泡与引号识别，三点波浪与分支选项自动暂停 |
| | 24 | `PetitAutoNavigate` | 自动信标寻路 | 靶心信标追踪、俯仰极性自适应、自动冲刺与卡死侧翼绕行（推荐 Shizuku / Root） |
| **开发与调试** (`developer`) | 25 | `PetitInspectUI` | 界面诊断快照 | 纯离线保存诊断图像与 OCR JSON 报告至 `debug/inspect/` |

</details>

<details>
<summary>🔌 查看三后端支持对比</summary>

详细授权步骤与 Android 14–16 权限说明见 [后端配置指南](docs/zh/user/setup-backends.md)。

| 后端模式 | 需要 Root / 电脑 | 后台虚拟屏 | 多指巡逻移动 | 钓鱼红线脉冲 | 适用建议 |
| :--- | :--- | :---: | :--- | :--- | :--- |
| **Shizuku（推荐）** | 无线调试即可（Android 11+ 免电脑） | 支持（720P / 1080P） | 并发多指（摇杆 + 视角 + 动作） | 精准 `45ms` 按住 / `115ms` 松开 | 综合体验最佳，支持息屏 / 切后台挂机 |
| **Root** | 需要 Root 授权 | 支持（720P / 1080P） | 并发多指（摇杆 + 视角 + 动作） | 精准 `45ms` 按住 / `115ms` 松开 | 已 Root 设备免无线调试配对 |
| **无障碍 + MediaProjection** | 无需 Root、无需 Shizuku | 仅前台模式 | 自动降级为分段单指移动 | 自动降级保守 `85ms` / `195ms` | 零提权快速体验；防 `dispatchGesture` 队列堆积 |

</details>

<details>
<summary>📦 查看三层资源包与目录结构</summary>

客户端与 C++ Agent 严格按**高优先级覆写低优先级**顺序解析资源：

1. **用户实机覆写层（`<piRoot>/overrides/`）**：位于设备私有外部目录，**不随 APK 覆盖升级、重新解压或热导入 `resource.zip` 被清空**（`profiles/<w>x<h>.json`、`images/<rel>`、`model/<rel>`）。
2. **热导入资源包（可选）**：设置页通过 SAF 离线导入 `petitmeow-resource-v0.2.0.zip`（带 zip-slip 路径穿越防护与暂存原子替换），支持一键恢复内置包。
3. **APK 内置资源包（`assets/pi.zip`）**：构建期按 [petitmeow.pi-profile.yaml](petitmeow.pi-profile.yaml) 从仓库 `resource/` 同步打包。

```text
resource/                                  # PI 根目录（对应 petitmeow.pi-profile.yaml）
├── interface.json                         # MAA PI V2 声明（25 任务、5 分组、5 预设、97 选项）
├── manifest.json                          # 版本、任务/锚点摘要、兑换码与全部模型 SHA-256 清单
├── LICENSE                                # AGPL-3.0-only 许可副本（与根目录逐字节校验一致）
├── THIRD_PARTY_NOTICES.md                 # 第三方声明副本（与根目录逐字节校验一致）
└── resource/                              # 解包后即 <piRoot>/resource（传给 MaaResourcePostBundle）
    ├── icon.png                           # 默认应用与资源包图标
    ├── data/
    │   └── redeem_codes.json              # 内置 11 个公测兑换码（2026-12-04 更新）
    ├── image/                             # 37 张无 PC 键帽模板（17 张已替换为原生手游裁图）
    ├── model/
    │   ├── ocr/                           # PP-OCRv6 small（det.onnx, rec.onnx, keys.txt）
    │   └── detect/
    │       └── fishing/
    │           └── fish_n_640.onnx        # 可选鱼影 YOLO 检测模型（缺失时自动优雅降级）
    ├── pipeline/                          # assist / common / dialogue / fishing / food / ocr / pickup_nav / routine.json
    └── presets/
        └── default_anchors.json           # 18 个点位 + 33 个 ROI 的 MatchHeight 九宫格默认锚点
```

完整 51 个校准槽位说明见 [实机校准指南](docs/zh/user/calibration-guide.md)。

</details>

<details>
<summary>🤖 查看本地 MCP 服务（48 工具 + 5 资源）与 BYOK AI 助手亮点</summary>

- **本地 MCP Server（`mcp/`，默认关闭）**：纯 JDK `ServerSocket` Streamable HTTP（JSON-RPC 2.0），零第三方 HTTP 依赖、零静默联网；默认仅监听 `127.0.0.1:18421`（支持 opt-in 局域网），强制拒绝任意 `Origin`、校验 `Host` 白名单、禁用 HTTP 3xx 重定向，并使用 256-bit 恒定时间比对 Bearer 令牌（Token 排除出云备份与换机迁移）。
  - **三档热生效权限**：`READ_ONLY`（12 工具，开启后默认启用）/ `CONFIG_WRITE`（13 工具，默认关闭，含 20 份自动备份与原子批改）/ `VIRTUAL_DISPLAY_CONTROL`（23 工具，默认关闭，锁定 `MaaFwVirtualDisplay`，严禁无人值守操控主屏 `Display #0`，截帧默认遮黑右下角 UID，内置 C++ `--probe` 离线探针）。
  - **5 个只读资源**：`petitmeow://status`、`petitmeow://tasks`、`petitmeow://anchors`、`petitmeow://templates`、`petitmeow://manual`。
  - **PC 端 stdio 代理**：提供零依赖 Python 3 标准库脚本 [scripts/mcp/petitmeow_mcp_proxy.py](scripts/mcp/petitmeow_mcp_proxy.py)，便于接入 Claude Code、Codex、Cursor 等客户端。详见 [MCP 使用指南](docs/zh/user/mcp-guide.md)。
- **独立 BYOK AI 助手（`ai/`，默认关闭，与 MCP 零耦合）**：使用用户自填的 OpenAI 兼容接口与自有 API Key（AndroidKeyStore `AES/GCM/NoPadding` 加密存储且排除出云备份/换机迁移），首次开启需通过 `MaaFloatingNoticeDialog` 独立知情同意弹窗；支持受控对话（敏感写入/控制工具经 `PendingToolApproval` 人工确认）、一键脱敏日志诊断、公告兑换码提取（勾选确认后导入）以及默认关闭的 VLM 慢通路兜底（发图强制遮黑右下角 UID，硬拦截 CAPTCHA、付费与登出操作）。

</details>

## 使用说明

完整安装步骤、功能详解与问题排查统一收录在[用户手册](docs/zh/user/manual.md)，按章节直达：

[快速开始](docs/zh/user/manual.md#快速开始) · [主界面与任务队列](docs/zh/user/manual.md#主界面与任务队列) · [运行后端与虚拟屏](docs/zh/user/manual.md#运行后端与虚拟屏) · [日常领奖与福利](docs/zh/user/manual.md#日常领奖与福利) · [自动钓鱼与定时赶海](docs/zh/user/manual.md#自动钓鱼与定时赶海) · [3D 信标寻路](docs/zh/user/manual.md#3d-信标寻路) · [常驻探索辅助](docs/zh/user/manual.md#常驻探索辅助) · [资源包热导入与实机校准](docs/zh/user/manual.md#资源包热导入与实机校准) · [本地 MCP 服务与 BYOK AI 助手](docs/zh/user/manual.md#本地-mcp-服务与-byok-ai-助手) · [安全护机与隐私设置](docs/zh/user/manual.md#安全护机与隐私设置) · [更新日志与诊断](docs/zh/user/manual.md#更新日志与诊断) · [常见问题](docs/zh/user/manual.md#常见问题)

专项文档：

- [运行后端配置指南（Shizuku / Root / 无障碍）](docs/zh/user/setup-backends.md)
- [实机校准模式与 51 槽位手册](docs/zh/user/calibration-guide.md)
- [本地 MCP Server 使用指南](docs/zh/user/mcp-guide.md)
- [GitHub Actions CI / CD 工作流说明](docs/zh/dev/ci-workflows.md)
- [移动端模板资产与导航架构索引](docs/zh/dev/mobile-asset-and-nav-index.md)
- [架构设计与模块说明](docs/zh/dev/architecture.md)

## 路线图

- **v0.1（已完成）**：Android 三后端（Shizuku / Root / 无障碍 + MediaProjection）、零遥测改造、自包含 C++20 Agent（`libpetit_agent.so`，16KB 页对齐）、定点自动钓鱼、零饥饿自动吃食、自动对话推进、三层资源包热导入、冻结抓帧实机校准、双音量键急停与电池温控守卫。
- **v0.2（已完成）**：扩展至全量 **25 项任务 + 5 套一键预设 + 97 选项 + 51 校准槽位**；补齐 `PetitStartApp` → `PetitStartGame` 进服状态机、7 项日常领奖与兑换码、海岸/河道/星空街市巡逻钓鱼、定时双道赶海、信标寻路、综合常驻探索辅助（11 级调度）、30 FPS 锁帧适配、17/37 原生手游裁图、`@@PETIT:...@@` 结构化实时日志、本地 MCP 服务（48 工具 + 5 资源）、独立 BYOK AI 助手与 CI 自动预发布。
- **v0.3（规划中）**：混合 MaaFramework / C++20 NEON 视觉流水线、单帧四角自动校准、多类别 ONNX 目标检测器、统一矫正海岛全景图 + `PoseEstimator2D` + 加权 A*/TSP 小地图导航与 `AutoWoodcutting` 自动伐木。

## 参与开发

欢迎提交 Pull Request、实机 `1280×720` 模板样本与缺陷反馈。开发环境、NDK 29 构建流程与校验命令见[构建指南](BUILDING.md)，模块划分与目录说明见[架构文档](docs/zh/dev/architecture.md)。

## 交流与反馈

- 🐛 **问题反馈与建议**：请直接提交 [GitHub Issue](https://github.com/huanxin886/PetitMeow/issues)（提交前请确认截图已遮盖右下角 UID 且不含账号敏感信息）。
- 🚫 **免费开源防倒卖声明**：星布喵（PetitMeow）**永久免费开源**，唯一官方发布渠道为 [huanxin886/PetitMeow](https://github.com/huanxin886/PetitMeow)。如果您在任何第三方平台或个人处付费购买了本软件，说明遭遇了倒卖，请立即申请退款并举报。

如果星布喵帮你省下了时间，欢迎点个 [⭐ Star](https://github.com/huanxin886/PetitMeow) 支持！

## 致谢

- [Aliothmoon/MaaFwApp](https://github.com/Aliothmoon/MaaFwApp)（`AGPL-3.0-only`）：Android 宿主客户端基础框架。
- [architect9331/MaaPetit](https://github.com/architect9331/MaaPetit)（`AGPL-3.0-only`）：核心视觉算法参考、通用无键帽模板、默认图标与公测兑换码清单。
- [mywen35-beep/XXB](https://github.com/mywen35-beep/XXB)（`GPL-3.0-only`）：钓鱼咬钩图标、红线张力检测思路与可选 `fish_n_640.onnx` 鱼影模型来源。
- [MaaXYZ/MaaFramework](https://github.com/MaaXYZ/MaaFramework)（`LGPL-3.0-only`）：跨平台图像识别与自动化核心运行时。
- [MaaXYZ/MaaCommonAssets](https://github.com/MaaXYZ/MaaCommonAssets)（`MIT`） / [PaddlePaddle/PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR)（`Apache-2.0`）：`PP-OCRv6 small` 离线 OCR 模型与字典。
- [RikkaApps/Shizuku](https://github.com/RikkaApps/Shizuku)：免 Root ADB 提权运行时。
- [getsentry/sentry-java](https://github.com/getsentry/sentry-java)（`sentry-android-core`，`MIT`）：默认关闭的可选匿名崩溃与脱敏失败诊断 SDK。

感谢所有参与开发、测试与反馈问题的朋友！

<a href="https://github.com/huanxin886/PetitMeow/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=huanxin886/PetitMeow" alt="Contributors" />
</a>

## Star History

<a href="https://www.star-history.com/#huanxin886/PetitMeow&Date">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=huanxin886/PetitMeow&type=Date&theme=dark" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/svg?repos=huanxin886/PetitMeow&type=Date" />
   <img alt="Star History Chart" src="https://api.star-history.com/svg?repos=huanxin886/PetitMeow&type=Date" />
 </picture>
</a>

## 开源许可

本项目源码采用 **[AGPL-3.0-only](LICENSE)** 许可协议。第三方组件、图像模板与模型文件的来源及独立许可详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 和 [licenses/](licenses/)。
