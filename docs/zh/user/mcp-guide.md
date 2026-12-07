# PetitMeow 手机端 MCP Server 使用指南

**简体中文** · [English](../../en/user/mcp-guide.md) | [返回首页](../../../README.md) · [用户手册](manual.md) · [更新日志](../../../CHANGELOG.md) · [构建指南](../../../BUILDING.md)

PetitMeow 内置了一个**纯本地、零第三方 HTTP 依赖**的 MCP（Model Context Protocol）Streamable HTTP 控制桥（包名 `com.aliothmoon.maafw.mcp`），让 PC 或本机上的外部 AI 工具（Claude Code、Codex、Cursor 等）可以直接复用 PetitMeow 已绑定的 Shizuku / Root / 无障碍后端与后台虚拟屏，完成配置编辑、日志诊断、模板校准与受限游戏调试。

> **架构解耦说明**：外部 **MCP 服务（`mcp/`）** 与手机端内置 **BYOK AI 助手（`ai/`）** 彻底分离、零互相依赖，仅共同复用底层无协议业务能力层 `capability/`。
> - MCP 服务 **默认关闭**、**零联网**、**不内置也不调用任何大模型 API**；
> - 关闭内置 AI 助手不影响 MCP 服务；关闭 MCP 服务也不影响内置 AI 助手；
> - MCP 配置独立存储在 `SharedPreferences("petit_mcp_settings")`，**不进入主配置导出（`PORTABLE_SETTINGS`）**。

---

## 1. 能力概览（51 个工具 + 5 个只读资源）

所有工具按三档独立权限控制；开启 MCP 服务后仅默认开放只读档，写入档与虚拟屏调试控制档均默认关闭，且切换后**无需重启监听端口即可热生效**。

### 1.1 只读档 `READ_ONLY`（14 个工具，默认开启）

| # | 工具名 | 用途 |
| ---: | :--- | :--- |
| 1 | `get_setup_status` | 版本、运行状态、后端、权限档、虚拟屏就绪态、当前配置页与前置检查项 |
| 2 | `list_tasks` | 列出面向用户的公开任务（屏蔽 `developer*` 组，显式放行 `PetitInspectUI`） |
| 3 | `get_task_options` | 查询任务选项 schema、可选值、默认值与当前配置值 |
| 4 | `read_manual` | 按章节读取打包用户手册与校准指南 |
| 5 | `list_config_backups` | 倒序列出自动配置备份（最多保留 20 份） |
| 6 | `read_recent_logs` | 读取、过滤、去重并经 `TelemetryScrubber` 全量脱敏的近期日志 |
| 7 | `list_error_snapshots` | 倒序列出 `on_error/` 与 `mcp_captures/` 截图及脱敏元信息 |
| 8 | `verify_runtime_health` | 检查 `libpetit_agent.so`、MaaFramework `.so`、模板完整性、模型 SHA-256 与遥测关闭态 |
| 9 | `get_task_status` | 非阻塞查询任务/队列运行阶段、耗时、历史记录与脱敏进度日志 |
| 10 | `get_session_overrides` | 查看当前内存态临时 `pipeline_override` 热覆盖条目 |
| 11 | `get_device_and_backend_info` | 机型、Android API、屏幕分辨率/安全区 insets、控制后端授权、电量、热控档位与 FGS 状态 |
| 12 | `get_anchor_overrides` | 查询 18 点位 + 33 ROI 的 720p 默认基准、实机映射像素与 `overrides/` 覆盖值 |
| 13 | `list_cached_islands` | 列出 `<piRoot>/cache/islands/` 下已缓存岛屿地图（显示名、对象/树木计数、覆盖 `revision`、选区数与更新时间） |
| 14 | `get_island_map_summary` | 查询指定 `island_id` 的树种计数、当前白/黑名单生效与排除树数、每日进度、标定常量与实时位姿（**隐私脱敏**：省略 `self_player_name`，仅输出布尔标记 `has_self_player_name`） |

### 1.2 配置与资产写入档 `CONFIG_WRITE`（14 个工具，默认关闭）

| # | 工具名 | 用途 |
| ---: | :--- | :--- |
| 15 | `set_task_enabled` | 启用或停用指定任务（自动备份） |
| 16 | `add_task` | 向配置页添加公开任务（可选插入位置与初始选项） |
| 17 | `remove_task` | 从配置页移除指定任务（自动备份） |
| 18 | `reorder_tasks` | 按完整列表重排任务顺序（拒绝缺项、重复或未知项） |
| 19 | `set_task_option` | 修改并校验指定任务选项值 |
| 20 | `set_page_loop` | 配置页面队列循环参数（`enabled` / `count` / `interval_secs` / `stop_on_error`） |
| 21 | `apply_task_config_batch` | 原子批量执行 1..50 项配置修改；深拷贝全校验，任一失败零写入，全通过仅生成 1 份备份 |
| 22 | `restore_config_backup` | 按严格文件名正则校验并恢复备份（先备份当前配置再原子替换） |
| 23 | `manage_session_overrides` | 管理内存态 `pipeline_override` 热覆盖（`get`/`set`/`delete`/`clear`，上限 64 条） |
| 24 | `reload_runtime` | 空闲时校验 `interface.json`、热重载项目资源并刷新离线 OCR 会话 |
| 25 | `set_anchor_override` | 原子写入点位/ROI 覆盖（校验 `Anchor` 枚举与 720p 边界，先备份） |
| 26 | `reset_anchor_overrides` | 重置指定键、模块或全部锚点覆盖（先备份） |
| 27 | `manage_redeem_codes` | 查询/追加/移除/清空自定义礼包码（与内置码去重，输出脱敏摘要） |
| 28 | `set_map_overrides` | 原子更新指定缓存岛屿的 `user_overrides.json`（`include_zones`、`exclude_zones`、`excluded_ids`、`force_included_ids`、`reset_false_positives`、`clear_zones`）；写前自动备份为 **`user_overrides.backup.json`** 并递增 **`revision++`** 供 Agent 零重启热重载 |

### 1.3 虚拟屏、游戏控制与视觉探针档 `VIRTUAL_DISPLAY_CONTROL`（23 个工具，默认关闭）

> 默认严格锁定 `MaaFwVirtualDisplay`（`displayId > 0`），**严禁对主屏 `Display #0` 做无人值守触控**；截屏默认 `mask_uid=true` 自动涂黑右下角 UID 区域。无障碍前台后端仅支持单指，`game_multi_touch` 会直接返回 `unsupported_backend`。
>
> **底层 `--probe` 说明**：Native Agent 离线探针协议（`libpetit_agent.so --probe` / 宿主机 `petit_probe`）已扩展至 **7 项操作**：`inspect_water_vision`、`match_template_region`、`sample_region_colors`、`detect_incoming_call`、`detect_game_state`、`test_template` 以及新增的 **`nav_detect`**（支持 `mode = objects | arrow | dhash | all`，用于离线验证地图体素对象、玩家箭头与岛屿指纹）。

| # | 工具名 | 用途 |
| ---: | :--- | :--- |
| 29 | `get_virtual_display_status` | 查询后台虚拟屏 `displayId`、分辨率/DPI、目标应用安装与顶层状态 |
| 30 | `capture_game_screen` | 截取游戏画面（默认遮黑右下角 UID，可选 `draw_grid`、`jpeg` 与 `inline_base64` 图像块） |
| 31 | `move_camera` | 从安全区 `(660, 290)` 等步长拆段滑动转动镜头（支持 `dx`/`dy` 或 `degrees`） |
| 32 | `game_click` | 归一化 `1280×720` 单点或长按（`try/finally` 保证抬手） |
| 33 | `run_task_entry` | 同步执行单个公开任务（`5..300s` 超时保护） |
| 34 | `start_task` | 异步启动单个公开任务（`10..28800s`） |
| 35 | `start_task_queue` | 异步顺序执行 1..20 项任务队列（支持循环与起始索引） |
| 36 | `stop_task` | 优雅停止当前运行中的任务/队列 |
| 37 | `restart_task` | 停止旧任务 + 可选 `reload_runtime` + 重新拉起配置页/指定任务 |
| 38 | `inspect_water_vision` | C++ 离线探针：海岸/河流分割、鱼影与海滩采集物检测 |
| 39 | `ocr_game_region` | MaaFramework PP-OCRv6 离线区域识别（过滤右下角 UID 框并脱敏） |
| 40 | `sample_region_colors` | 采样 ROI 的 BGR/HSV 统计、通道比差、米白气泡与炭棕胶囊占比 |
| 41 | `match_template_region` | 多尺度模板匹配（`CCoeffNormed` + `1-SqDiffNormed`） |
| 42 | `detect_game_state` | 单帧全场景状态汇总（对话/气泡/胶囊/跳跃/咬钩/金环/捕虫/浮标/体力/来电/鱼影） |
| 43 | `manage_virtual_display` | 创建/重建/关闭 `MaaFwVirtualDisplay` 及在虚拟屏内拉起/切回/停止目标应用 |
| 44 | `game_joystick_move` | 虚拟摇杆持续移动（中心 `(266, 523)`，支持角度/8 方位/`dx,dy` 与可选自动跳跃） |
| 45 | `game_swipe` | 单指平滑插值滑动（`try/finally` 保证抬手） |
| 46 | `game_hold_and_capture` | 蓄力按住并截帧（用于钓鱼瞄准、潜行等按住态采样） |
| 47 | `game_multi_touch` | 受限双指捏合手势（接触槽 `0/1`，时长 `<= 2s`） |
| 48 | `game_input_text` | 向虚拟屏目标窗口输入文本（可选自动收起 Unity 底部栏，日志脱敏） |
| 49 | `capture_burst_frames` | 高速连拍 / 条件触发抓帧（2..20 帧，默认遮黑 UID） |
| 50 | `crop_and_test_template` | 裁剪候选模板并在正/负样本帧上运行 C++ 匹配评分，可选保存至 `overrides/images/` |
| 51 | `wait_for_ui_state` | 服务端轮询等待 OCR、模板、画面稳定或 `detect_game_state` 达标（`1..30s`） |

### 1.4 只读 MCP Resources（5 个）

| URI | MIME 类型 | 说明 |
| :--- | :--- | :--- |
| `petitmeow://status` | `application/json` | 等同 `get_setup_status` |
| `petitmeow://tasks` | `application/json` | 等同 `list_tasks` |
| `petitmeow://anchors` | `application/json` | 等同 `get_anchor_overrides`（18 点位 + 33 ROI） |
| `petitmeow://templates` | `application/json` | 内置模板与 `overrides/images/` 覆盖清单 |
| `petitmeow://manual` | `text/markdown` | 聚合用户指南与校准手册 |

---

## 2. 安全接入方式

PC 端提供纯 Python 3 标准库 stdio 代理 [`scripts/mcp/petitmeow_mcp_proxy.py`](../../../scripts/mcp/petitmeow_mcp_proxy.py)（无需安装任何 pip 包），自动绕过系统代理、禁用 HTTP 3xx 重定向、不发送 `Origin` 头，并对全部 stderr 错误信息脱敏。

### 方式 A：`adb forward` 回环隧道（强烈推荐）

手机端保持 **「局域网 LAN 绑定」关闭**（仅监听 `127.0.0.1:18421`），流量经 ADB 隧道直达本机回环端口，不暴露给局域网任何其他设备。

1. 在手机端 **设置 → MCP 服务** 开启总开关，点击 **复制令牌**；
2. 将令牌写入环境变量 `PETITMEOW_MCP_TOKEN`（64 位小写 hex）；
3. 在 MCP 客户端配置中加入（也可在手机端一键复制 JSON 模板）：

```json
{
  "mcpServers": {
    "petitmeow-mobile": {
      "command": "python",
      "args": [
        "scripts/mcp/petitmeow_mcp_proxy.py",
        "--adb-forward",
        "--local-port",
        "18421",
        "--remote-port",
        "18421",
        "--token-env",
        "PETITMEOW_MCP_TOKEN"
      ],
      "env": {
        "PETITMEOW_MCP_TOKEN": "<PASTE_64_HEX_TOKEN>"
      }
    }
  }
}
```

多设备连接时可追加 `"--serial", "<device_serial>"`；若 `adb` 不在 `PATH` 中，可追加 `"--adb-path", "<path_to_adb>"`。

### 方式 B：局域网 LAN 直连（需显式 Opt-in）

> **风险提示**：LAN 模式监听 `0.0.0.0:<port>` 且使用明文 HTTP。**仅限在受信任的私有局域网中临时使用，严禁在咖啡馆/酒店/校园等公共 Wi-Fi 开启！** 使用完毕请关闭 LAN 开关或轮换令牌。

1. 在手机端 **设置 → MCP 服务** 打开 **局域网 LAN 绑定**，阅读并确认风险弹窗；
2. 查看状态栏展示的手机局域网 IPv4 徽章（例如 `192.168.1.42`）；
3. 配置 MCP 客户端：

```json
{
  "mcpServers": {
    "petitmeow-mobile": {
      "command": "python",
      "args": [
        "scripts/mcp/petitmeow_mcp_proxy.py",
        "--url",
        "http://192.168.1.42:18421/mcp",
        "--token-env",
        "PETITMEOW_MCP_TOKEN"
      ],
      "env": {
        "PETITMEOW_MCP_TOKEN": "<PASTE_64_HEX_TOKEN>"
      }
    }
  }
}
```

---

## 3. HTTP 端点与安全门禁

协议版本：`2025-03-26`（MCP Streamable HTTP / JSON-RPC 2.0），服务端标识：`petitmeow-mobile-mcp`。

| 方法与路径 | 说明 |
| :--- | :--- |
| `POST /mcp` | JSON-RPC 2.0：`initialize`、`ping`、`notifications/initialized`（返回 `202 Accepted`）、`tools/list`、`tools/call`（支持 `text` + `image` base64 块与 `isError`）、`resources/list`、`resources/read` |
| `GET /mcp/v1/health` | 认证后返回 `{"ok":true,"version":"...","port":...,"bind_host":"...","lan_opt_in":...,"tiers":[...]}` |
| `GET /mcp/v1/tools` | 认证后返回当前允许权限档的工具摘要列表 |

所有请求均按严格顺序经过以下安全门禁：

1. **拒绝任意 `Origin` 头**（不区分大小写）→ `403 Forbidden`（防 DNS Rebinding / 浏览器 CSRF）。
2. **`Host` 白名单校验** → 默认仅放行 `127.0.0.1:<port>`、`localhost:<port>`、`[::1]:<port>`；仅当 `lanOptIn=true` 时额外放行本机枚举到的活跃非回环 IPv4 `<lan_ip>:<port>`；缺失或不匹配返回 `403 Forbidden`。
3. **256-bit Bearer Token 常量时间校验** → 必须严格为 64 位小写 hex，使用 `MessageDigest.isEqual` 比对 UTF-8 字节；失败返回 `401 Unauthorized` + `WWW-Authenticate: Bearer`，绝不回显令牌。
4. **防走私与防 DoS 限流** → 拒绝同时携带 `Transfer-Encoding` 与 `Content-Length`；请求头上限 `16 KiB`（`431`），请求体上限 `2 MiB`（`413 Payload Too Large`）；单连接 `SO_TIMEOUT = 15s`；有界线程池队列满返回 `503`。
5. **安全响应头与禁重定向** → 服务端与 PC 代理双向禁止任何 HTTP 3xx 重定向；所有响应强制携带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`Connection: close`。
6. **令牌保护** → 默认掩码显示（前 4 + `...` + 后 4）；复制时在 Android 13+ 标记剪贴板 `EXTRA_IS_SENSITIVE`；支持一键轮换（旧令牌立即 `401` 无需重启）与一键急停（通知栏及设置页均提供）。

---

## 4. 备份与数据迁移排除提醒

MCP 令牌保存在 `shared_prefs/petit_mcp_settings.xml`，属于设备本地敏感凭据，**不得随云备份或换机迁移外泄**。发布包已在 Android 备份规则中显式排除：

- [`app/src/main/res/xml/backup_rules.xml`](../../../app/src/main/res/xml/backup_rules.xml)（API ≤ 30）：
  ```xml
  <exclude domain="sharedpref" path="petit_mcp_settings.xml" />
  ```
- [`app/src/main/res/xml/data_extraction_rules.xml`](../../../app/src/main/res/xml/data_extraction_rules.xml)（API 31+，`cloud-backup` 与 `device-transfer` 均已排除）：
  ```xml
  <exclude domain="sharedpref" path="petit_mcp_settings.xml" />
  ```
- 若手动打包 `Android/data/io.github.huanxin886.petitmeow/files/` 排查问题，也请先清理或排除临时抓帧目录 `mcp_captures/` 与自动备份目录 `ai-backups/`，避免分享无关截图或个人配置。

---

## 5. 后台保活与常见问题

- **独立前台服务**：MCP 开启期间会启动轻量前台服务 `McpControlBridgeService`（`foregroundServiceType="specialUse"`），与 `RunForegroundService` 相互独立，避免任务空闲退后台时被系统回收。通知栏常驻「停止 MCP」按钮，可一键急停。
- **Android 14+ 后台拉起降级**：若系统策略或 `appop` 拒绝启动前台服务，MCP 不会崩溃，会自动降级为**仅在前台进程存活期间继续监听**，并在设置页显示提示徽章。
- **端口冲突**：默认端口为 `18421`，可在设置页修改为 `1024..65535` 范围内任意空闲端口（修改 `adb forward` 与代理参数中的端口号保持一致）。
- **验证代理脚本**：
  ```bash
  python -m unittest scripts/mcp/test_petitmeow_mcp_proxy.py
  ```
- **配合 Setup Skill 使用**：将 [`ai/skills/petitmeow-setup/SKILL.md`](../../../ai/skills/petitmeow-setup/SKILL.md) 复制或链接到 AI 客户端的 skills 目录，即可让 AI 自动遵循先查状态、写前确认与 UID 脱敏规范。
