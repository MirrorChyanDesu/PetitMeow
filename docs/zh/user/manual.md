# PetitMeow（星布喵）用户手册

**简体中文** · [English](../../en/user/manual.md) | [返回首页](../../../README.md) · [更新日志](../../../CHANGELOG.md) · [构建指南](../../../BUILDING.md)

欢迎使用 PetitMeow（星布喵）。这是一款面向《星布谷地》（*Petit Planet*）Android 端的纯离线开源自动化客户端与资源包（基于 MaaFramework `v5.16.1` 与 Project Interface V2），内置 **28 项任务**（**6 个分组**）、**6 套一键预设** 与 **120 项可调参数**，支持 Shizuku、Root 以及无障碍 + MediaProjection 三种运行后端。

> PetitMeow 是独立开源项目，仅通过图像识别与模拟触控交互，不读取或修改游戏内存、不篡改游戏文件。第三方自动化工具仍可能不符合游戏服务条款，使用前请自行评估风险。

## 目录

- [快速开始](#快速开始)
- [主界面与任务队列](#主界面与任务队列)
- [运行后端与虚拟屏](#运行后端与虚拟屏)
- [日常领奖与福利](#日常领奖与福利)
- [自动钓鱼与定时赶海](#自动钓鱼与定时赶海)
- [3D 信标寻路](#3d-信标寻路)
- [常驻探索辅助](#常驻探索辅助)
- [资源包热导入与实机校准](#资源包热导入与实机校准)
- [本地 MCP 服务与 BYOK AI 助手](#本地-mcp-服务与-byok-ai-助手)
- [安全护机与隐私设置](#安全护机与隐私设置)
- [更新、日志与诊断](#更新日志与诊断)
- [常见问题](#常见问题)

---

## 快速开始

### 环境要求

- **系统版本**：Android 9 及以上（`minSdk 28`，`targetSdk 36`，应用 ID `io.github.huanxin886.petitmeow`）。后台虚拟屏需 **Android 10+** 及 Shizuku / Root 后端。
- **设备架构**：当前 CI 预构建提供 `arm64-v8a` 版本，内置 16 KB（`0x4000`）对齐的原生 Agent `libpetit_agent.so`。
- **游戏客户端**：《星布谷地》（*Petit Planet*）国服 Android 端，默认包名 `com.miHoYo.Planet`（若使用其他渠道包，可在任务选项中修改）。
- **推荐画面配置**：
  - 优先使用 **`1280×720`（16:9 横屏，240 DPI）后台虚拟屏**，与内置 37 张触屏视觉模板及 51 个校准槽位基准完全一致。
  - 在游戏内打开 **手机 → 设置 → 画面**，将 **`UI缩进` 设为 `0.0`**，并尽量关闭会大幅改变色温或亮度的第三方滤镜与系统护眼叠加层。

### 首次启动步骤

1. 前往 [GitHub Releases](https://github.com/huanxin886/PetitMeow/releases) 下载最新的 `PetitMeow-<version>-arm64-v8a.apk` 并安装。
2. 首次启动会弹出欢迎与隐私声明（默认关闭遥测），阅读确认后进入主界面。
3. 前往 **设置 → 运行后端** 选择运行模式（推荐 **Shizuku**；无电脑或不想提权可选 **无障碍 + MediaProjection**），按引导授予通知（Android 13+）、电池优化「不受限制」及悬浮窗权限。详细步骤见 [后端配置与降级说明](setup-backends.md)。
4. 确认显示模式：
   - **后台虚拟屏（推荐）**：选择 `720P`（`1280×720`），并在任务队列顶部勾选 **启动并进入星布谷地（`PetitStartApp`）**。
   - **前台模式**：手动打开游戏并进入主世界可操作画面，可通过悬浮球启停任务。
5. 切换内置预设或勾选所需任务，展开调整参数后点击 **开始任务**。

### CI 预览版 APK 签名提示

- 正式版（`release.yml`）与官方 CI / 每日预览版（`ci.yml`、`nightly-preview.yml`，自 `v0.2.3-preview.20261207.562` 之后标注「正式 Release 签名」的构建）均使用 `huanxin886/PetitMeow` 持久化 Release Keystore 签名，**支持预览版与正式版之间直接覆盖升级**。官方签名公钥证书 SHA-256：`38:87:D9:63:02:D8:7B:F1:8D:48:71:39:CD:4B:4B:33:7B:51:86:01:41:D1:31:B1:65:AB:8F:AD:14:5D:46:67`（紧凑格式 `3887d96302d87bf18d487139cd4b4b337b51860141d131b165ab8fad145d4667`）。
- 若你当前安装的是更早期的**临时测试签名**预览版（`≤ v0.2.3-preview.20261207.562`）、本地 `debug.keystore` 包、PR 试构建包（`pr-check.yml` 有意不传入任何 Secrets）或未配置 `ANDROID_KEYSTORE_*` 的 Fork 仓库产物，跨签名升级时 Android 会拒绝覆盖安装。请先在 **校准模式** 导出校准包 `.zip`、在 **岛屿地图编辑器** 导出地图覆写 `.zip` 备份，卸载旧包后再安装新包，后续即可持续覆盖升级。

---

## 主界面与任务队列

### 单任务与队列执行

- 任务按 **6 个分组**组织（`game_control` 游戏启停、`routine` 日常领取、`periodic` 钓鱼与赶海、`mapping` 地图与采集、`assist` 常驻探索辅助、`developer` 开发与调试，默认折叠），共 **28 项任务**。
- 在主界面勾选任务后点击 **开始任务**，客户端会按列表自上而下顺序执行；也可单独触发某一条任务、拖拽调整执行顺序，或展开每条任务调整专属选项（共 **120 项参数**）。
- **分类筛选、搜索与富详情**：任务页顶部提供 **分类 `FilterChip` 筛选栏**、关键词搜索框与**可折叠分组**（筛选或搜索激活时自动禁用拖拽排序以防误排）；任务卡片支持富状态徽章与直达 **岛屿地图编辑器** 的快捷入口。
- **页面队列循环**：支持为配置页设置循环开关、循环次数、轮次间隔秒数与遇错停止策略。
- **游戏启停任务**：
  - `PetitStartApp`（启动并进入星布谷地）：默认包名 `com.miHoYo.Planet`、超时 `300s`、默认开启 `StartApp_AutoRelaunch`。
  - `PetitStopApp`（关闭星布谷地）：建议放在挂机队列末尾，仅按白名单关闭目标游戏包。

### 6 套内置一键预设

| 预设 ID | 中文名称 | 默认编排任务 | 适用场景 |
| :--- | :--- | :--- | :--- |
| `DailyClaims` | **日常领奖一条龙** | `PetitStartApp`、`PetitClaimMail`、`PetitClaimEvents`、`PetitClaimFootprints`、`PetitClaimEncyclopedia`、`PetitClaimBazaarDaily`、`PetitRedeemCodes`、`PetitStopApp` | 一键串联每日福利与签到；启动、兑换码与关闭默认取消勾选，按需开启 |
| `FixedFishing` | **定点自动钓鱼** | `PetitFixedFishing`、`PetitStopApp` | 面向水面持竿定点挂机（默认 `20` 竿，开启自动瞄准、ONNX 鱼影融合、零饥饿吃食、渔获 OCR 与红线温和脉冲） |
| `CoastalFishing` | **海岸巡逻海钓** | `PetitCoastalFishing`、`PetitStopApp` | 海边沙滩往返巡逻海钓（默认 `20` 条 / `15` 分钟，遇礁石或栈桥自动掉头） |
| `CoastalPickup` | **定时自动赶海** | `PetitCoastalPickup`、`PetitStopApp` | 沿沙滩双道巡逻 `5` 分钟，仅拾取贝壳与珊瑚枝、屏蔽雪球并联动钳子赶海（默认 `1` 轮） |
| `ExplorationFull` | **常驻探索全开** | `PetitExplorationAssist` | 手动跑图伴随辅助，默认开启节拍演奏、对话、吃食、收线、拾取、跳跃、钳子、捕虫与烹饪 9 项子功能 |
| `AutoWoodcutting` | **自动砍树摇果** | `PetitIslandMapInit`、`PetitAutoWoodcutting`、`PetitStopApp` | 读取当前岛屿离线全景缓存，按先摇果后砍树策略遍历并清扫掉落物（默认每 `7` 棵或不确定度超 `1.6` 格开图纠偏）；首次建图与关闭默认取消勾选（无缓存时自动建图） |

### 实时指标条、底部停靠日志、小地图卡片与悬浮球

- **实时遥测指标条（`@@PETIT:METRIC@@`）**：运行期间顶部/任务页实时展示 **FPS（当前 / P50 / P95）**、电池温度与热控档位、已执行步数、目标进度与模板匹配分。
- **紧凑实时小地图卡片（`LiveMinimapCard`）**：任务页内嵌当前缓存岛屿的缩略实时位姿与路径视图，点击即可进入全屏交互式 **岛屿地图编辑器（`IslandMapEditorScreen`）**。
- **底部停靠运行日志**：主界面底部实时展示当前阶段、识别命中、钓获/拾取计数与异常告警，可随时展开排查，或打开 **运行诊断面板（`RunDiagnosticsSheet`）** 查看历史报告与脱敏截图。
- **浮动公告弹窗**：首次加载或资源包版本更新时以浮动弹窗呈现说明与注意事项，确认后可随时在设置/关于页重看。
- **定时任务与前台提醒**：定时页支持按时间计划自动启动指定配置页。系统会检查电池优化白名单等健康项；若当前处于**仅前台模式**（例如无障碍后端），会显示提醒——锁屏或未处于游戏前台时无法无人值守操作，建议定时挂机搭配 Shizuku / Root 后台虚拟屏使用。
- **悬浮球与透明悬浮小地图（`FloatingX`）**：提供可拖拽吸边悬浮球用于启停任务与一键进入校准；在 **Shizuku / Root 后台虚拟屏** 运行时（硬守卫 `(shizuku|root) && activeVirtualDisplayId > 0`），还可在主屏 `Display #0` 上开启透明悬浮小地图（支持点击穿透运行 ↔ 快捷编辑切换；无障碍模式下进程级自动隐藏）。

---

## 运行后端与虚拟屏

PetitMeow 支持 **三种截屏与触控后端**，可在 **设置 → 运行后端** 随时切换，底层通过环境变量 `PETIT_BACKEND_MODE` 告知 Native Agent：

| 对比项 | Shizuku（推荐） | Root | 无障碍 + MediaProjection |
| :--- | :--- | :--- | :--- |
| 权限来源 | 无线调试 / ADB（`shell` UID 2000） | Magisk / KernelSU / APatch | 普通应用 + 无障碍 + 录屏授权 |
| `PETIT_BACKEND_MODE` | `shizuku` | `root` | `accessibility` |
| 前台模式 | 支持 | 支持 | 支持 |
| 后台虚拟屏（Android 10+） | 支持（`720P` / `1080P`） | 支持（`720P` / `1080P`） | **不支持**（自动回退前台） |
| 触控通道 | `MaaAndroidNativeController` | `MaaAndroidNativeController` | `MaaCustomController`（JNI + `dispatchGesture`） |
| 多指并发 | 最多 5 触点（`contact 0..4`） | 最多 5 触点（`contact 0..4`） | 自动降级为分段单指（禁止冲突并发） |
| 钓鱼红线控线脉冲 | `45ms` 按住 / `115ms` 松开 | `45ms` 按住 / `115ms` 松开 | 自动放宽为 **`85ms` 按住 / `195ms` 松开** |

### 虚拟屏规格与 `PetitStartApp` 必选要求

- 内置两档虚拟屏预设（定义于 `petitmeow.pi-profile.yaml`）：
  - **`720P`（推荐）**：`1280×720`，`240 DPI`，`PETIT_SAFE_INSETS = 0,0,0,0`
  - **`1080P`**：`1920×1080`，`280 DPI`
- 新建的后台虚拟屏（`MaaFwVirtualDisplay`）初始没有任何应用画面。使用虚拟屏挂机时，**必须在队列开头勾选 `PetitStartApp`（启动并进入星布谷地）**：它会拉起 `com.miHoYo.Planet` 并自动串联 `PetitStartGame`，跳过白屏/黑屏过场、在检测到登录/验证弹窗时暂停等待手动处理、点击「开始游戏 / 进入游戏」，并**连续 2 帧确认主世界右上 HUD** 后才进入后续任务。

> 完整配对步骤、Root 授权、无障碍建图手动缩放与 Android 14–16 MediaProjection 细节请阅读 [后端配置与降级说明](setup-backends.md)。注意：无障碍前台模式下 **FloatingX 透明悬浮小地图会自动禁用并关闭**，执行建图/更新任务时会提示手动双指缩放到最小地图视角。

---

## 日常领奖与福利

游戏内日常周期均按每日 **`06:00` AM** 刷新（`DAILY_RESET_HOUR = 6`，日内节点为 `0 / 6 / 10 / 16 / 18 / 22` 点，非 `04:00`）。以下 **7 项**任务均位于 `routine`（日常领取）分组，可独立运行或组合编排：

| 任务 ID | 中文名称 | 核心行为 | 关键选项与安全护栏 |
| :--- | :--- | :--- | :--- |
| `PetitClaimMail` | **领取飞件箱** | 打开手机底栏飞件箱，自动切换分类并一键领取全部附件 | `Mail_DeleteRead`（默认 `off`，保留已读邮件；开启后领完删除） |
| `PetitClaimEvents` | **活动中心签到与领奖** | 进入活动中心处理签到页，并安全扫描其余带红点/可领按钮的活动页，优先点击「一键领取 / 全部领取」 | `Events_MaxRounds`；**严格排除付费与跳转关键词**：`购买`、`充值`、`前往`、`去完成`、`解锁`、`兑换`、`抽取`、`祈愿`，绝不误触商城或氪金项 |
| `PetitClaimFootprints` | **领取络米足迹** | 打开络米足迹手册，逐页领取已达成的常驻与每日足迹奖励 | `Footprints_MaxRounds`；自动关闭获得物品弹窗 |
| `PetitClaimEncyclopedia` | **领取万象收藏图鉴** | 进入万象收藏，识别带橙色礼盒角标（`gift_badge`）的分类、子页与里程碑并领取 | `Encyclopedia_MaxRounds`；仅领取已完成项 |
| `PetitClaimBazaarDaily` | **领取星空街市日常** | 在星空街市打开街市导览，领取「每日交游」下全部可领奖励 | `BazaarDaily_MaxRounds`；若当前位于本星，请先前往星空街市或配合寻路使用 |
| `PetitRedeemCodes` | **批量兑换礼包码** | 自动进入 **手机 → 设置 → 账号 → 兑换** 批量输入并提交 | `Redeem_UseBuiltin`（默认 `on`，读取 `resource/data/redeem_codes.json` 内置 **11 个国服公测兑换码**，2026-12-04 更新）+ `Redeem_CustomCodes`（自定义补充码，自动去重） |
| `PetitNpcChat` | **友邻 NPC 对话** | 面向友邻发起并推进多轮对话 | `NpcChat_TargetName`、`NpcChat_Rounds`（默认 `3`）、`NpcChat_PreferGoldChoice`（默认 `on`）；自动避开 `送礼`、`赠送`、`传送`、`商店`、`购买`、`委托`、`拍照`、`星海航行`、`出海` 等高风险选项 |

---

## 自动钓鱼与定时赶海

本分组（`periodic`）包含 **4 项钓鱼任务** 与 **1 项定时赶海任务**。全部 5 张 `fishing/` 视觉模板均已替换为手机端 `1280×720` 原生样本。

### 4 项钓鱼任务与 1 项赶海任务

| 任务 ID | 中文名称 | 适用场景与站位 | 默认参数与特点 |
| :--- | :--- | :--- | :--- |
| `PetitFixedFishing` | **定点自动钓鱼** | 河塘、水池或固定海边钓点；面向水面持竿启动 | 默认 `20` 竿、蓄力 `350ms`、等咬钩超时 `18s`、拉线超时 `45s`；可选目标品质 `all` / `small` / `medium` / `large` / `golden` |
| `PetitCoastalFishing` | **海岸巡逻海钓** | 本星或海岛沙滩/浅滩；沿海岸线巡逻 | 默认 `20` 条 / `15` 分钟；巡逻模式 `loop`（往返）或 `one_way`（单程）；单尺度光流防卡死，遇礁石/栈桥自动掉头 |
| `PetitRiverFishing` | **河道巡逻钓鱼** | 淡水河岸沿线巡逻钓河鱼 | 默认 `20` 条 / `15` 分钟；支持 `loop` / `one_way`，自动过滤地图覆盖帧避免误判水面 |
| `PetitBazaarBridgeFishing` | **星空街市绕桥钓鱼** | 星空街市运河拱桥附近 | 支持 `BazaarFish_AvoidCompetition`（默认 `on`，检测到同点位抢鱼时避让）；当前手机端为开环定时移动，闭环定位规划在 v0.3 |
| `PetitCoastalPickup` | **定时自动赶海** | 沙滩定时巡逻拾取与钳子赶海 | **双道防涉水偏移**（偶/奇轮按 `±35px` 相对岸线偏移）；默认 `shell_coral` 仅捡贝壳与珊瑚枝（可选 `all`/`shell`/`coral`）、**屏蔽雪球（`on`）**、**联动钳子赶海（`on`）**；默认巡逻 `5` 分钟、轮次间隔 `30` 分钟、循环 `1` 轮 |

### 手机端核心触控与视觉机制

- **单指浮标摇杆瞄准与下滑取消**：移动端长按右下主工具按钮 `cast_button` `(1136, 546)` 后直接化为浮标瞄准摇杆。Agent 在安全半径 `≤ 85px`（720p 基准）内平移触点微调浮标落点（灵敏度约 `4.4 px/px`），识别 `cast_bobber_hit` 纯白实心椭圆环锁中鱼影后松手抛竿；若需放弃本竿，自动下滑至取消区 `(1136, 661)` 停顿 `0.20s` 后松手。
- **双通道咬钩检测**：同时运行 8 尺度（`0.72..1.30`）`bite_icon` 模板匹配（`CC ≥ 0.78` 且 `Sq ≥ 0.70`）与 `cast_button` 外圈**金环兜底检测**，降低强光或水花遮挡导致的漏提竿。
- **红线张力控线（按后端自适应）**：开启 `*_GentleRedline`（默认 `on`）后，初始提竿保压结束即持续监测 `red_line` 区域。Shizuku / Root 执行 `45ms` 按住 / `115ms` 松开的高频温和点按；无障碍后端自动降级为 `85ms` 按住 / `195ms` 松开的保守脉冲并在抓帧期松手。
- **多光照水域分割 + 可选 ONNX 鱼影融合**：通过 8× 下采样色偏估计自动区分 **`Neutral` / `WarmSunset` / `PinkDusk` / `CoolTwilight` / `DarkNight`** 五种光照；开启 `*_UseOnnx`（默认 `on`）且资源包内存在 `model/detect/fishing/fish_n_640.onnx` 时，自动融合 YOLOv8n 鱼影检测结果（精简无模型包自动回退传统分割）。
- **自动挂断友邻来电**：抛竿前与等咬钩期间按 `1.5s` 节流检测右上角来电浮窗，命中后自动点击红色挂断按钮，避免遮挡 HUD 与打断收线。
- **月卡 / 奖励遮挡弹窗护栏**：每竿抛竿前检查是否处于空闲主世界 HUD；若被种星月卡每日领取或安全奖励提示遮挡，先尝试安全关闭再继续抛竿。
- **零饥饿自动吃食与渔获 OCR**：开启 `*_AutoEat` 后低体力自动吃快捷栏食物；开启 `*_OcrCatchName` 后在起竿时识别左侧渔获名吐司并写入运行日志。

---

## 3D 信标寻路

`PetitAutoNavigate`（自动信标寻路，位于 `assist` 分组）通过追踪屏幕内的任务/友邻 3D 靶心信标引导角色奔跑前往目标位置。

- **主要选项**：`Nav_TargetName`（目标友邻或地点名称）、`Nav_TimeoutS`（默认 `120s`）、`Nav_AllowSprint`（允许冲刺）、`Nav_AllowJump`（允许跳跃）。
- **信标识别**：使用手机端原生模板 `nav/beacon_bullseye.png`（`0.5×` 粗搜 + `1.0×` 椭圆掩膜精匹配，`CC ≥ 0.82`）在 `beacon_search` `(20, 40, 1240, 610)` 内定位目标。
- **俯仰极性自适应**：部分设备或控制设置下纵向拖屏与镜头上下方向相反。Agent 会记录 `last_pitch_dy` 与信标 Y 坐标变化方向，连续反向时自动翻转 `pitch_sign`（无需手动改配置）。
- **冲刺与卡死侧绕（Flanking）**：跑动期间按需点击 `sprint_button` `(962, 587)` 与 `jump_button` `(992, 411)`；若画面停滞卡在树木、栏杆或礁石前，自动交替向右（`+1`）/ 向左（`-1`）侧向绕行脱困。
- **后端差异**：
  - **Shizuku / Root（含后台虚拟屏）**：左手虚拟摇杆 `(266, 523)`、右手安全视角拖拽 `(660, 290)`（单段限幅 `|dx| ≤ 220, |dy| ≤ 130`，约 `5.0 px/deg`）与跳跃/冲刺可多指并发。
  - **无障碍前端**：自动降级为「单指短步推进 → 停步转视角 → 继续推进」，绝不注入冲突多指。

### 岛屿全景建图、自动砍树与双模小地图（`mapping` 分组）

自 `v0.3` 核心里程碑（M2/M3）起，新增 **`mapping`（地图与采集）** 分组下的 **3 项全景建图与自动采集任务**（缓存于 `<piRoot>/cache/islands/<island_id>/`）：

| 任务 ID | 中文名称 | 核心能力 |
| :--- | :--- | :--- |
| `PetitIslandMapInit` | **初始化岛屿地图** | 最小缩放下 `3×3`–`4×4` 蛇形扫图、`H_rect` 梯形校正与正射全景拼接、岛屿指纹识别、安全射线自动标定；Shizuku/Root 自动双指捏合，无障碍模式提示手动捏合 |
| `PetitIslandMapUpdate` | **增量更新岛屿地图** | 刚体配准并重采样回旧全景坐标系，内置摇果树 `<= 0.45` 瓦片防退化保护，**100% 保留 `user_overrides.json`** |
| `PetitAutoWoodcutting` | **自动砍树与摇果** | 读取 `IslandPanoramaCache` + `user_overrides.json`（支持 `include_zones` 白名单 **「仅砍框选区域」** 与 `exclude_zones` 黑名单）、`revision` 零重启热重载、连通分量 2-opt TSP + 加权 A* 规划与 `PoseEstimator2D` 闭环纠偏；每日进度按 **`06:00`（UTC+8）** 自动重置 |

- **应用内交互式地图编辑器（`IslandMapEditorScreen`）**：支持点击排除/恢复/强制包含单棵树、长按改写树种类型、拖拽框选 **白名单 `include_zones`（仅砍框选区域）** 与 **黑名单 `exclude_zones`**、手动新增节点、阻挡格画笔、30 步撤销、重置误报、SAF `.zip` 离线导出/导入，保存时原子递增 `revision++` 供运行中的 Agent 实时热重载。
- **双模小地图与主屏硬隔离**：除任务页内嵌的紧凑 `LiveMinimapCard` 外，Shizuku / Root 后台虚拟屏运行时可在主屏 `Display #0` 开启 **FloatingX 透明悬浮小地图**（硬守卫 `(shizuku|root) && activeVirtualDisplayId > 0`，`accessibility` 进程级自动隐藏），支持点击穿透运行态 ↔ 快捷编辑态一键切换。

> **当前版本边界**：`IslandPanoramaCache`、`PoseEstimator2D` 与自动砍树摇果已在 `v0.3` M2/M3 落地；传统 `PetitAutoNavigate` 仍追踪已点亮的屏幕信标，存量钓鱼/赶海/捕虫/NPC 寻路向全景定位的迁移计划在 **M4** 完成。详见 [移动端图标资产与寻路索引](../dev/mobile-asset-and-nav-index.md)。

---

## 常驻探索辅助

### 综合调度器 `PetitExplorationAssist`（11 级优先级）

手动跑图游玩时，运行 **综合常驻探索辅助（`PetitExplorationAssist`）** 即可在后台轮询画面并按严格优先级执行伴随动作（`Explore_MaxMinutes = 0` 表示持续运行直到手动停止）。高优先级激活时会阻塞低优先级，并带冷却与退出保护期防止连环误触：

| 优先级 | 子功能 | 开关选项 | 冷却 / 保护机制 | `ExplorationFull` 默认 |
| ---: | :--- | :--- | :--- | :---: |
| **1** | 节拍演奏 | `Explore_EnableRhythm` | 命中即独占阻塞至本场结束，冷却 `2.0s` | 开 |
| **2** | 自动对话 | `Explore_EnableDialogue` | 激活时阻塞 3–11 项；退出后保留 `0.55s` 动作 / `0.60s` 吃食保护期 | 开 |
| **3** | 自动吃食 | `Explore_EnableAutoEat` | 冷却 `4.2s`（连续 2 次无恢复拉长至 `8.0s`），进食保护期 `2.4s` | 开 |
| **4** | 钓鱼自动收线 | `Explore_EnableAutoReel` | 冷却 `0.80s`，进食保护期内暂停 | 开 |
| **5** | 自动拾取 / 采集 | `Explore_EnablePickup` | 冷却 `0.24s`；模板 + 炭棕胶囊局部 OCR + 拒收签名缓存 | 开 |
| **6** | 自动跳跃 | `Explore_EnableAutoJump` | 冷却 `0.55s`，避开对话退出保护期 | 开 |
| **7** | 赶海钳子 | `Explore_EnableTongs` | 冷却 `0.75s`，与捕虫共享 `0.5×` 黄色候选且同帧互斥 | 开 |
| **8** | 自动捕虫 | `Explore_EnableBugCatch` | 冷却 `0.75s`，与钳子同框互判防串触发 | 开 |
| **9** | 自动烹饪 | `Explore_EnableCooking` | `15s` 武装窗，仅在主世界持竿 HUD 隐藏时触发 | 开 |
| **10** | 络米足迹顺手领 | `Explore_EnableFootprints` | 冷却 `1.60s`，仅打开足迹界面时触发，带 `header_signature` 防死循环 | 关（可手动开） |
| **11** | 万象收藏顺手领 | `Explore_EnableEncyclopedia` | 冷却 `1.60s`，与足迹同帧互斥，带 `header_signature` 防死循环 | 关（可手动开） |

### 8 项独立探索辅助任务

若只需要单一能力，也可以直接勾选以下独立任务：

- **`PetitAutoCooking`（自动烹饪）**：在灶台界面启动，默认上限 `20` 道（`Cooking_MaxDishes`），支持 `Cooking_SkipAnimation` 跳过动画与 `Cooking_AutoConfirm` 关闭「获得物品」和熟练度展示页。
- **`PetitAutoPickup`（自动拾取 / 采集）**：替代 PC 端 `[F]` 键帽检测，结合手机原生 `pickup_text.png` 模板与**炭棕交互胶囊快速检测器**，仅对胶囊局部运行离线 OCR；默认开启 `Pickup_BlockSnowball` 拦截「拾取雪球」，并支持 `Pickup_Whitelist` / `Pickup_Blacklist` 自定义词表。NPC 对话、坐下、收回等非安全词会写入短期签名缓存，避免重复 OCR 或误触。
- **`PetitAutoBugCatch`（自动捕虫）**：在 `catch_search` 区域检测到黄色捕虫图标后，对 `cast_button` 执行 **`0.42s` 长按松手**捕获，并与钳子模板互判防止误触发。支持 `BugCatch_MaxCatches`、`BugCatch_AutoEat`、`BugCatch_MaxMinutes`。
- **`PetitAutoTongs`（自动钳子赶海）**：检测到黄色赶海钳图标后执行 **`0.42s` 长按松手**捕获，同样与捕虫图标同框互判防串触发。支持 `Tongs_MaxCatches`、`Tongs_AutoEat`、`Tongs_MaxMinutes`。
- **`PetitAutoRhythm`（自动节拍演奏）**：针对国服移动端 **30 FPS 锁帧**（`kLowFpsMedDtS = 0.034s`，单帧约 `33.3ms`）调优，支持单帧切姿确认与同键连击 `RETRIG`；视觉读取主持人姿态并在演奏阶段点击 `rhythm_key_a` / `w` / `d`（按键按住 `22ms`，抓帧锁止 `95ms`）。可通过 `Rhythm_ReplayBiasMs`（默认 **`-15ms`**）微调设备触控延迟。
- **`PetitAutoReel`（手动抛竿自动收线）**：手动抛竿后自动监测咬钩、高速收线、红线温和控线、零饥饿吃食与渔获名 OCR 统计。
- **`PetitAutoEat`（零饥饿自动吃食）**：**双轨检测**——同时监测右下角 `0` 体力橙色数字（`hunger_zero`）与顶部低体力暗条/提示吐司（`low_stamina_strip` / `low_stamina_toast`），空槽自动跳过；若误触发过饱确认弹窗，优先通过 OCR 定位「取消」（兜底点 `overeat_cancel`）安全取消。默认 `Food_MaxEatAttempts = 2`。
- **`PetitAutoDialogue`（自动对话推进）**：联合识别奶油底色气泡（`bubble_interior`）、右上引号（`bubble_quote`）与底部呼吸泪滴箭头（`continue_cream` / `continue_gold`）；遇到不可跳过演出三点波浪 `○ ○ ○`（`continue_dots`）自动等待，遇到右侧分支选项胶囊（`dialogue_choice`）时按 `Dialogue_PauseOnChoice` 默认暂停交由玩家选择。

> **模板采集提示**：部分场景门控模板（如 `rhythm/*.png`、`cook_*.png`、`food_*.png`、`gift_badge.png`、`continue_dots.png`）在当前版本暂沿用 PC 基准裁剪；如在真机命中偏低，可使用下方 **实机校准模式** 连拍裁剪覆写。

---

## 资源包热导入与实机校准

### 三层资源解析优先级

Native Agent 与客户端按以下顺序解析图像模板、锚点配置、模型与 Pipeline（高优先级命中即覆盖低优先级）：

1. **`<piRoot>/overrides/`（最高优先）**：存放用户实机校准的 `profiles/<width>x<height>.json`、`profiles/default.json` 与裁剪模板 `images/<rel>.png`。**升级 APK 或热导入新资源包时绝不清空。**
2. **热导入的 `resource.zip`**：在设置页导入的新版独立资源包，无需等待重新编译 APK 即可更新模板、兑换码或 Pipeline。
3. **APK 内置 `assets/pi.zip`（兜底）**：随安装包打包的默认离线资源包。

### 完整包与 `-lite` 精简包

| 资源包类型 | 包含内容 | 构建方式 / 适用场景 |
| :--- | :--- | :--- |
| **完整包（`.zip`）** | `interface.json`、`manifest.json`、37 张模板、Pipeline、兑换码、**PP-OCRv6 small 模型**（`det.onnx`、`rec.onnx`、`keys.txt`）与可选 **`fish_n_640.onnx`** | 默认打包；适合首次安装或离线完整热更新 |
| **精简包（`*-lite.zip`）** | 排除 `resource/model/**/*.onnx`，保留脚本、模板、锚点、词典与数据文件 | `scripts/build-resource-pack.ps1 -NoModels` 或 Gradle `-PbundleModels=false`；体积更小，适合快速分发模板/逻辑更新 |

### 实机校准模式（3 种抓拍 + 51 个槽位）

通过 **悬浮球面板 → 校准模式** 或 **App 主页/设置 → 实机校准** 进入纯离线全屏横屏画布（抓拍图仅暂存本地 `cacheDir/calibration/`，绝不上传）：

- **3 种抓拍方式**：
  1. **立即抓拍**：适合常规常驻 HUD（钓竿钮、摇杆、手机菜单、对话气泡）。
  2. **3 秒倒计时**：适合切回游戏打开弹窗、标题页或按住蓄力浮标的画面。
  3. **连拍 5 帧（`300ms` 间隔）**：适合咬钩金光 `bite_icon`、鱼线变红、黄色钳子/捕虫图标、节拍横幅等瞬时状态。
- **51 个校准槽位**：覆盖 **`18` 个点位（`points`）+ `33` 个识别框（`rois`）**，采用 `MatchHeight` 九宫格安全区换算（基准高度 `refHeight = 720.0`，前台自动读取挖孔 `DisplayCutout` 与手势条 insets，虚拟屏 insets 为 `0,0,0,0`）。支持顶部按分组筛选、双指缩放、拖拽准星/矩形四角，以及直接裁剪保存模板 PNG 到 `overrides/images/`。
- **单帧四角自动校准（`AutoCornerCalibrator`）**：在空闲主世界抓拍帧上点击 **四角自动校准**，纯离线识别左上手机、右上 HUD、右侧工具列与左下摇杆 4 处地标并弹出 **预览确认对话框**，确认后才写入偏移覆写。
- **离线 Zip 导出 / 导入**：通过 Android SAF 将整个 `overrides/` 导出为 `.zip` 备份或分享给同机型玩家；导入时强制执行 **zip-slip 路径穿越校验**。

> 全部 51 个槽位的坐标表、默认锚点与首次校准推荐顺序见 [实机校准指南](calibration-guide.md)。

---

## 本地 MCP 服务与 BYOK AI 助手

> **彻底解耦声明**：**本地 MCP 服务（`mcp/`）** 与 **手机端 BYOK AI 助手（`ai/`）** 互相零依赖、完全独立，仅共同复用底层无协议业务内核 `capability/`。**两者均默认关闭**，配置分别存储在独立的 `SharedPreferences`（`petit_mcp_settings` 与 `petit_ai_settings`）中，且**不随主配置导出**。关闭其一不会影响另一项。

### 本地 MCP 服务（`mcp/`，默认关闭）

供 PC 或本机外部 AI 工具（Claude Code、Codex、Cursor 等）直接复用 PetitMeow 的运行后端与虚拟屏：

- **纯本地、零联网**：内置纯 JDK Streamable HTTP 服务，不依赖第三方 HTTP 库，不内置也不调用任何大模型 API。
- **51 个工具 + 5 个只读资源**（三档独立权限热生效，无需重启端口）：
  - `READ_ONLY`（**14 个工具**，开启 MCP 后默认放行）：状态、任务列表、选项、手册、备份、脱敏日志、健康检查、锚点，以及缓存岛屿地图查询（`list_cached_islands`、`get_island_map_summary`，省略 `self_player_name`）。
  - `CONFIG_WRITE`（**14 个工具**，默认关闭）：增删改排任务、原子批量修改（自动备份）、锚点覆写、会话热覆盖、自定义礼包码，以及岛屿地图覆写（`set_map_overrides`，写前备份 `user_overrides.backup.json` 并递增 `revision++` 热重载）。
  - `VIRTUAL_DISPLAY_CONTROL`（**23 个工具**，默认关闭）：严格锁定 `MaaFwVirtualDisplay`（`displayId > 0`），**禁止对主屏 `Display #0` 做无人值守触控**；截屏默认 `mask_uid=true` 涂黑右下角 UID（底层 `--probe` 支持 7 项离线视觉操作，含 `nav_detect`）。
  - **5 个只读资源**：`petitmeow://status`、`petitmeow://tasks`、`petitmeow://anchors`、`petitmeow://templates`、`petitmeow://manual`。
- **接入方式**：
  - **`adb forward` 回环隧道（强烈推荐）**：仅监听 `127.0.0.1:18421`，搭配纯 Python 3 标准库 stdio 代理 `scripts/mcp/petitmeow_mcp_proxy.py` 与 `64` 位小写 hex Bearer 令牌使用。
  - **局域网 LAN 直连（需显式 Opt-in）**：开启前弹出风险确认，监听 `0.0.0.0:<port>`（明文 HTTP），**仅限受信任的私有局域网临时使用**，严禁在公共 Wi-Fi 下开启。

> 全部 51 个工具清单与客户端 JSON 配置模板见 [MCP 服务使用指南](mcp-guide.md)。

### 手机端 BYOK AI 助手（`ai/`，默认关闭）

面向希望在手机内直接用自有大模型做诊断与问答的用户（Bring Your Own Key）：

- **自填 OpenAI 兼容接口与硬件级密钥加密**：仅允许 `https://` 或显式本机 loopback HTTP 的 `baseUrl`。API Key 使用 **`AndroidKeyStore` + `AES/GCM/NoPadding`**（`256-bit` 密钥，别名 `maafw.ai-byok-key`，每次加密由 Keystore 生成 12-byte 随机 IV）封装后落盘，日志与异常严禁回显明文或密文片段。
- **显式知情同意弹窗**：总开关开启后必须先同意 `AiConsentDialog` 告知才会发起任何请求。
- **敏感工具人工审批门禁（`PendingToolApproval`）**：AI 对话可自动调用只读工具，但任何涉及配置写入或虚拟屏控制的工具调用都会挂起为**批准 / 拒绝卡片**，展示工具名与脱敏参数摘要，仅在用户手动点击「批准」后才按单一档位放行该次调用。
- **脱敏日志诊断**：发送前全量经 `TelemetryScrubber` 脱敏，过滤密钥、路径与隐私字段。
- **公告礼包码提取**：从粘贴的官方公告文本中提取兑换码，默认**掩码显示**（可手动切换显示明文），并可按需写入自定义兑换码列表。
- **VLM 慢通路异常兜底（默认关闭）**：仅用于异常卡死或未知弹窗研判，禁止用于高频钓鱼/寻路。强制执行五道硬守卫：
  1. 需同时开启总开关、知情同意、`vlmFallbackEnabled` 并配置 `visionModel`；
  2. **`≥ 15s` 冷却**（互斥锁防并发穿透）+ 每日调用额度限制；
  3. 发图前**强制经 `UidMasker` 涂黑右下角 UID**；
  4. **CAPTCHA / 反机器人硬阻断**：一旦命中验证码、滑块或人机验证特征立即返回 `BlockedCaptcha`，绝不返回任何点击坐标；
  5. **默认 `ADVISE_ONLY` 仅给文字建议**；即使切到 `SAFE_DISMISS`，命中 **付费 / 登出 / 消耗** 关键词或 `1280×720` 越界坐标时也会 fail-closed 拦截。

---

## 安全护机与隐私设置

- **RAII `TouchGuard` 触点保护**：Native Agent 所有按下/滑动/长按触控槽均由 `TouchGuard` 生命周期托管。无论任务正常结束、抛错、超时、温控暂停还是手动急停，析构时必然释放全部活跃触点，防止虚拟摇杆卡死或长按不抬手。
- **双音量键急停（`300ms`）**：开启辅助服务后，在任务运行期间（`isBusy`）**`300ms` 内同时按下音量上键 + 音量下键**，立即终止当前任务、释放全部触点并弹出提示。
- **电池温控守卫**（默认阈值可在设置页微调）：
  - **`≥ 44.0°C`（`throttle`）**：采样帧率减半（`fps_scale = 0.5`，等咬钩 `9 FPS`、拉线 `13 FPS`）降温。
  - **`≥ 47.0°C`（`pause`）**：立即停止任务、释放触点并推送系统过热通知。
  - **`≤ 41.5°C`（回滞恢复 `normal`）**：恢复正常采样频率（空闲/对话 `2.5 FPS`、等咬钩 `18 FPS`、拉线 `26 FPS`）。
- **双 Opt-in 可选匿名遥测（均严格默认关闭）**：集成 `sentry-android-core`（已禁用 auto-init，锁定 `isSendDefaultPii = false`、`isAttachViewHierarchy = false`、`traces_sample_rate = 0.0`），主开关 `telemetryEnabled` 与独立二级开关 `telemetryAttachScreenshots` **均为默认 `false`** 且各自配有独立知情同意弹窗：
  - 仅开启 **主开关 `telemetryEnabled`** 时：匿名上报崩溃堆栈、经 `TelemetryScrubber` 脱敏的失败摘要与 `run_metrics`（**默认零截图**）。
  - 仅当用户额外主动开启 **二级开关 `telemetryAttachScreenshots`** 并确认后：失败事件才最多附带 **1 张 `<= 250 KiB` 的 JPEG 截图（`masked_error_snapshot.jpg`）**，上传前强制经 `UidMasker.maskBottomRightUid` 涂黑右下角 UID。
- **云备份与换机迁移排除**：`backup_rules.xml`（API ≤ 30）与 `data_extraction_rules.xml`（API 31+）已将 `petit_mcp_settings.xml`（MCP Bearer 令牌）、`petit_ai_settings.xml`（BYOK 加密 API Key）与 `unlock/`（录制的解锁手势）同时排除出 Android 云备份与换机数据迁移，敏感凭证永不离开本机。
- **`interface.json` 外链白名单**：资源包校验脚本（`scripts/build-resource-pack.ps1`）与 CI 强制限制 `interface.json` 中的 `http(s)://` 外链——仅放行顶层 `github` 仓库地址与 `telemetry.sentry.dsn`（标准 HTTPS Sentry / GlitchTip DSN），并校验零附件采样率；其余任何键名或键值出现外链均直接拦截报错。

---

## 更新、日志与诊断

### 应用内更新与 ABI 匹配规则

- 客户端内置 GitHub Releases 更新检查（`GitHubUpdate.kt` / `UpdateVersion.kt`），完整兼容 **SemVer 2.0.0 预览版**（例如 `v0.2.3-preview.<YYYYMMDD>.<commitCount>`），并在更新弹窗中自动剥离 Release 正文的下载表注释块。
- **ABI 挑包规则**：
  - 安装**单 ABI 包**（如 CI 默认产出的 `PetitMeow-<version>-arm64-v8a.apk`）时，优先匹配同 ABI 资产（`arm64-v8a` → `arm64` → `aarch64`），找不到时回退到 `universal` 通用包。
  - 安装 **`universal` 通用包**（文件名不含任何 ABI 标记）时，**只匹配 `universal` 包**，不会自动降级换成单 ABI 包。
  - 详见 [CI / CD 工作流说明](../dev/ci-workflows.md)。

### 诊断日志导出（近 7 天）与运行诊断面板（`RunDiagnosticsSheet`）

- 每次运行会自动向 `<piRoot>/debug/runs/<run_id>/report.json` 写入本地诊断报告（**最多保留近 30 次运行**，并在日志导出 ZIP 中一并打包）。
- 打开 **运行诊断面板（`RunDiagnosticsSheet`）** 可按标签查看：
  - **指标摘要**：FPS（当前 / P50 / P95）、热控档位、步数、目标与匹配分；
  - **错误与建议**：附上下文排查提示，支持一键 **脱敏复制**；
  - **UID 涂黑截图画廊**：支持双指缩放查看本次运行保存的错误/调试截帧（右下角 UID 已遮黑）。
- 在设置或日志页点击 **导出日志**，客户端会按 `petitmeow.pi-profile.yaml` 的配置收集 App 运行日志、运行报告与 **`debug/**/*.log`（仅保留近 7 天）** 并打包到你选择的本地位置，全程不自动上传。提交 GitHub Issue 前请确认已隐藏个人账号信息。

### `PetitInspectUI` 离线界面快照

- 展开任务分组末尾的 **`developer`（开发与调试）**，运行 **界面诊断快照（`PetitInspectUI`）**（可自定义标签 `Inspect_Tag`，默认 `manual`）。
- 它会纯离线抓取当前帧并向 `<piRoot>/debug/inspect/` 写出 **BMP 诊断图 + OCR JSON 报告**（文件名 `inspect_<tag>_<timestamp>.*`），方便排查按钮偏移、OCR 误识或提交机型适配反馈。

---

## 常见问题

### 1. 为什么切勿对游戏发送系统返回键（`keyevent 4`）？

在《星布谷地》Android 客户端中，发送系统返回键（`adb shell input keyevent 4`）会**直接终止 Unity 进程**导致闪退。PetitMeow 所有返回/关闭操作均通过识别界面右上角 `close_x` 按钮或安全兜底点位完成；请勿在手动调试或外部脚本中发送 `keyevent 4`。

### 2. Android 14–16 使用无障碍后端时，MediaProjection 怎么选？

弹出录屏/投屏授权框时，请务必选择 **「整个屏幕」**，不要选「单个应用」，否则悬浮球切页或弹出系统窗口会导致截屏中断。此外，每次重启服务后系统重新请求一次授权属于 Android 14–16 原生安全限制，并非 Bug。

### 3. Android 13+ 开启无障碍服务提示「受限设置」怎么办？

侧载 APK 默认会被系统锁定无障碍权限。请打开系统 **设置 → 应用 → PetitMeow（应用信息）→ 点击右上角 `⋮` 菜单 → 允许受限设置**，验证锁屏密码后再返回 **无障碍 → 已下载的应用** 开启 **PetitMeow 辅助服务**。

### 4. 安装新的 CI 预览版 APK 提示「应用未安装 / 签名冲突」？

`huanxin886/PetitMeow` 现已配置持久化 Release Keystore，自 `v0.2.3-preview.20261207.562` 之后标注「正式 Release 签名」的预览版与正式版可直接覆盖升级。若遇签名冲突，通常是因为旧包为早期临时签名预览版（`≤ v0.2.3-preview.20261207.562`）、本地 `debug.keystore` 包、PR 试构建包或未配置密钥的 Fork 产物：请先在 **实机校准模式** 导出校准 `.zip` 并在 **岛屿地图编辑器** 导出地图 `.zip` 备份，卸载旧版 PetitMeow 后安装新 APK，再导入备份恢复（此后即可直接覆盖升级）。

### 5. 为什么游戏画面锁定在 30 FPS？会影响识别或节拍演奏吗？

经实机核查，当前国服 Android 版 **设置 → 画面**（共 13 项设置）没有独立「帧率」选项，客户端默认 30 FPS。PetitMeow 的咬钩采样、单指浮标瞄准与节拍演奏音符解析器（`kLowFpsMedDtS = 0.034s`、默认 `replay_bias_ms = -15`）均已按 30 FPS 调优；如节拍略早或略晚，可在任务选项微调 `Rhythm_ReplayBiasMs`。

### 6. 按钮点击整体向内偏移怎么处理？

请先检查游戏内 **手机 → 设置 → 画面 → `UI缩进`** 是否为 **`0.0`**。非零缩进会把四周 HUD 按钮向屏幕中央推挤，造成默认锚点偏移。若确需保留挖孔屏缩进，请进入 **实机校准模式** 拖动对应点位与 ROI 并保存。

### 7. `PetitStartApp` 一直停在启动或登录画面不往下走？

- 若画面处于纯白/纯黑加载过场，Agent 会自动等待（不会误判进服）。
- 若弹出账号登录、扫码、协议确认或人机验证窗口，Agent 会主动进入 **`manual_login_guard` 暂停状态**并输出提示，请手动完成登录后继续（如超时可适当调大 `StartApp_TimeoutS`，默认 `300s`）。

### 8. 挂机一段时间后 PetitMeow 被系统杀后台怎么办？

1. 在系统设置中将 PetitMeow 电池策略设为 **「不受限制 / 无限制」**（定时页健康检查可直达）。
2. 允许 PetitMeow 发送通知（Android 13+），保证前台保活服务（FGS）持续可见。
3. 在国产 ROM（如 HyperOS / MIUI、ColorOS、OriginOS）中，建议同时在多任务界面锁定 PetitMeow 卡片并开启自启动权限。

### 9. 提示缺少 `fish_n_640.onnx` 或鱼影模型应该放在哪里？

鱼影检测模型位于资源包相对路径 **`model/detect/fishing/fish_n_640.onnx`**（对应解包目录 `<piRoot>/resource/model/detect/fishing/fish_n_640.onnx`）。该模型为**可选项**：若你导入了 `*-lite.zip` 精简包，钓鱼任务会自动回退到多光照传统水域分割正常运行；如需启用 YOLOv8n 鱼影融合，请导入完整版资源包或补齐该文件。离线 OCR 必需文件位于 `model/ocr/{det.onnx, rec.onnx, keys.txt}`。

---

**延伸阅读**：[后端配置与降级说明](setup-backends.md) · [实机校准指南](calibration-guide.md) · [MCP 服务使用指南](mcp-guide.md) · [系统架构与目录导览](../dev/architecture.md) · [CI / CD 工作流说明](../dev/ci-workflows.md) · [移动端图标资产与寻路索引](../dev/mobile-asset-and-nav-index.md)
