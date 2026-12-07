---
name: petitmeow-setup
description: Configure, connect, and troubleshoot the PetitMeow Android mobile MCP server for Petit Planet (星布谷地).
---

# PetitMeow Mobile MCP 配置与协作指南

本技能用于指导外部 AI 客户端（Claude Code / Codex / Cursor 等）通过 `petitmeow-mobile-mcp` 安全地协助用户完成 Android 端 **PetitMeow（《星布谷地》移动端自动化外壳）** 的首次配置、校准与故障排查。

## 前置准备

1. 在手机端打开 **PetitMeow → 设置 → MCP 服务**（与内置 BYOK AI 助手完全独立，互不影响）。
2. 开启 **MCP 服务** 总开关（默认关闭，默认仅监听 `127.0.0.1:18421`）。
3. 按最小权限原则开启所需权限档（共 **51 个工具 + 5 个只读资源**）：
   - **只读（`READ_ONLY`）**：默认启用（14 个只读工具，含 `list_cached_islands` / `get_island_map_summary` + 5 个只读资源）。
   - **配置写入（`CONFIG_WRITE`）**：仅在需要调整任务/选项/锚点/兑换码/岛屿地图覆写时开启（+14 个工具，含 `set_map_overrides`）。
   - **虚拟屏调试控制（`VIRTUAL_DISPLAY_CONTROL`）**：仅在需要截屏、视觉探针（`--probe` 7 项操作，含 `nav_detect`）、任务托管或虚拟屏触控调试时开启（+23 个工具）。
4. 在「访问令牌」区复制 64 位小写十六进制 256-bit Bearer Token，存入本机环境变量 `PETITMEOW_MCP_TOKEN`（**切勿写入 Git 仓库、聊天记录或日志**）。
5. 接入方式二选一：
   - **推荐 `adb forward`（回环安全通道）**：通过 USB 或无线 ADB 连接手机，使用 `python scripts/mcp/petitmeow_mcp_proxy.py --adb-forward` 自动映射 `127.0.0.1:18421`。
   - **可选局域网 LAN 直连**：仅在可信家庭 Wi-Fi 下开启手机端「局域网 LAN 绑定（`0.0.0.0`）」开关，使用 `--url http://<手机局域网IP>:18421/mcp`。**严禁在公共 Wi-Fi 开启 LAN 绑定。**

## 交互铁律

1. **先查状态再动手**：任何会话第一步先调用 `get_setup_status`（必要时补充 `get_device_and_backend_info` 与 `verify_runtime_health`），不要凭猜测假定用户的后端（Shizuku / Root / 无障碍）、分辨率或已勾选任务。
2. **以实时工具与资源为准**：任务选项、默认锚点与手册内容通过 `list_tasks`、`get_task_options`、`get_anchor_overrides`、`read_manual` 或只读资源 `petitmeow://*` 读取，不凭记忆编造字段名。
3. **写操作前先确认**：调用任何 `CONFIG_WRITE` 工具修改配置页、任务顺序、锚点覆盖、岛屿地图覆写（`set_map_overrides`，写入前自动生成 `user_overrides.backup.json` 并原子递增 `revision`）或兑换码前，先简述将要改动的内容并取得用户同意；配置写入均会自动备份（最多保留 20 份），出错可用 `list_config_backups` + `restore_config_backup` 安全回滚。批量改动优先使用 `apply_task_config_batch`（原子校验，失败零写入）。
4. **严守虚拟屏与防破坏边界**：
   - `VIRTUAL_DISPLAY_CONTROL` 默认严格锁定 `MaaFwVirtualDisplay`（`displayId > 0`），绝不对主屏 `Display #0` 做无人值守触控。
   - 若后端为前台无障碍模式（`ACCESSIBILITY`），仅支持单指操作，`game_multi_touch` 会返回不支持错误。
   - **绝不**代用户执行付费/抽卡/消耗货币/删除不可恢复数据/退出登录操作，也**绝不**尝试绕过人机验证（CAPTCHA）。
5. **隐私与脱敏**：
   - 调用 `capture_game_screen` 与 `capture_burst_frames` 时保持 `mask_uid=true`（默认自动遮黑右下角 UID 区域）。
   - 切勿在回复、文档或外部请求中暴露玩家 UID、昵称、岛名、兑换码明文或 MCP Bearer Token。
   - 调试结束后提醒用户关闭不再需要的高权限档或点击「一键急停」。

## 常用排查路径

- **首次建档 / 日常配置**：`get_setup_status` → `list_tasks` → `get_task_options` →（确认后）`apply_task_config_batch` / `set_page_loop`。
- **任务报错 / 卡死诊断**：`get_task_status` → `read_recent_logs`（已自动经 `TelemetryScrubber` 脱敏）→ `list_error_snapshots` → `detect_game_state` / `ocr_game_region` / `inspect_water_vision`。
- **异形屏 / 坐标偏移校准**：`get_device_and_backend_info` → `get_anchor_overrides` → `capture_game_screen(draw_grid=true)` → `match_template_region` / `sample_region_colors` →（确认后）`set_anchor_override`（或 `crop_and_test_template` 写入 `overrides/images/`）。
- **岛屿地图缓存与框选覆写**：`list_cached_islands` → `get_island_map_summary`（已自动脱敏，不返回 `self_player_name` 明文）→（确认后）`set_map_overrides` 调整白名单 `include_zones` / 黑名单 `exclude_zones` 或树位节点。
- **连接 401 / 403 / 无法连接**：
  - `401 Unauthorized`：核对 `PETITMEOW_MCP_TOKEN` 是否为最新 64 位小写 hex（手机端轮换后旧令牌立即失效）。
  - `403 Forbidden`：检查是否误带浏览器 `Origin` 请求头，或 `Host` 头与端口/本机 LAN IP 不匹配。
  - 退后台断连：确认已允许 PetitMeow 通知与 `specialUse` 前台保活服务；若被系统策略降级，保持 App 在前台或关闭省电限制。
