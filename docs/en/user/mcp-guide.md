# PetitMeow Mobile MCP Server Guide

[简体中文](../../zh/user/mcp-guide.md) · **English** | [Home](../../../README.en.md) · [User Manual](manual.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

PetitMeow embeds a **purely local, zero-third-party-HTTP-dependency** MCP (Model Context Protocol) Streamable HTTP control bridge (package `com.aliothmoon.maafw.mcp`). External AI clients on your PC or local device (Claude Code, Codex, Cursor, etc.) can directly reuse PetitMeow's bound Shizuku / Root / Accessibility backend and background virtual display for configuration editing, log diagnostics, template calibration, and constrained game debugging.

> **Architecture Decoupling Note**: The external **MCP server (`mcp/`)** and the built-in mobile **BYOK AI assistant (`ai/`)** are completely separate with zero cross-dependency; both simply share the protocol-agnostic business layer `capability/`.
> - The MCP server is **off by default**, makes **zero outbound network requests**, and **neither bundles nor calls any LLM API**.
> - Disabling the built-in AI assistant does not affect the MCP server, and vice versa.
> - MCP settings are stored separately in `SharedPreferences("petit_mcp_settings")` and are **excluded from main config export (`PORTABLE_SETTINGS`)**.

---

## 1. Capability Overview (51 Tools + 5 Read-Only Resources)

All tools are gated by three independent permission tiers. Enabling the MCP server activates only the read-only tier by default; write and virtual-display control tiers remain off until explicitly toggled, and tier changes **take effect immediately without restarting the listening port**.

### 1.1 Read-Only Tier `READ_ONLY` (14 Tools, Enabled by Default)

| # | Tool Name | Purpose |
| ---: | :--- | :--- |
| 1 | `get_setup_status` | Version, run state, backend, permission tiers, virtual-display readiness, active config page, and prerequisite checks |
| 2 | `list_tasks` | List user-facing public tasks (hides `developer*` groups; explicitly allows `PetitInspectUI`) |
| 3 | `get_task_options` | Inspect task option schema, allowed values, defaults, and current configured values |
| 4 | `read_manual` | Read bundled user manual and calibration guide by section |
| 5 | `list_config_backups` | List automatic configuration backups in reverse chronological order (retains up to 20) |
| 6 | `read_recent_logs` | Read, filter, deduplicate, and fully scrub recent logs via `TelemetryScrubber` |
| 7 | `list_error_snapshots` | List `on_error/` and `mcp_captures/` screenshots with scrubbed metadata in reverse order |
| 8 | `verify_runtime_health` | Verify `libpetit_agent.so`, MaaFramework `.so` libraries, template integrity, model SHA-256 digests, and telemetry off state |
| 9 | `get_task_status` | Non-blocking query of task/queue execution phase, elapsed time, history, and scrubbed progress logs |
| 10 | `get_session_overrides` | Inspect current in-memory transient `pipeline_override` hot-override entries |
| 11 | `get_device_and_backend_info` | Device model, Android API level, resolution/safe-area insets, backend authorization, battery, thermal tier, and FGS state |
| 12 | `get_anchor_overrides` | Inspect 720p default baselines, mapped device pixels, and `overrides/` values for all 18 points + 33 ROIs |
| 13 | `list_cached_islands` | List cached island maps under `<piRoot>/cache/islands/` with display name, object/tree counts, override `revision`, zone counts, and updated timestamp |
| 14 | `get_island_map_summary` | Return species counts, active vs. excluded trees under current include/exclude zones, daily progress, calibration constants, and live pose for an `island_id` (**PII-safe**: omits `self_player_name` and emits boolean `has_self_player_name` instead) |

### 1.2 Configuration & Asset Write Tier `CONFIG_WRITE` (14 Tools, Off by Default)

| # | Tool Name | Purpose |
| ---: | :--- | :--- |
| 15 | `set_task_enabled` | Enable or disable a specified task (auto-backup) |
| 16 | `add_task` | Add a public task to a config page (optional insertion index and initial options) |
| 17 | `remove_task` | Remove a specified task from a config page (auto-backup) |
| 18 | `reorder_tasks` | Reorder tasks by passing the complete list (rejects missing, duplicate, or unknown entries) |
| 19 | `set_task_option` | Modify and validate a specified task option value |
| 20 | `set_page_loop` | Configure page queue loop settings (`enabled` / `count` / `interval_secs` / `stop_on_error`) |
| 21 | `apply_task_config_batch` | Atomically apply 1..50 config mutations; validates a deep copy first—zero writes on any failure, exactly 1 backup on success |
| 22 | `restore_config_backup` | Strictly validate backup filename via regex and restore (backs up current config first, then atomic swap) |
| 23 | `manage_session_overrides` | Manage in-memory `pipeline_override` hot overrides (`get`/`set`/`delete`/`clear`, max 64 entries) |
| 24 | `reload_runtime` | While idle, validate `interface.json`, hot-reload project resources, and refresh offline OCR sessions |
| 25 | `set_anchor_override` | Atomically write a point/ROI override (validates `Anchor` enum and 720p bounds, backs up first) |
| 26 | `reset_anchor_overrides` | Reset specific keys, a module, or all anchor overrides (backs up first) |
| 27 | `manage_redeem_codes` | Query, append, remove, or clear custom gift codes (deduplicated against built-in codes; returns scrubbed summary) |
| 28 | `set_map_overrides` | Atomically update `user_overrides.json` for a cached island (`include_zones`, `exclude_zones`, `excluded_ids`, `force_included_ids`, `reset_false_positives`, `clear_zones`); writes a pre-write backup **`user_overrides.backup.json`** and increments **`revision++`** for live zero-restart agent hot-reload |

### 1.3 Virtual Display, Game Control & Vision Probe Tier `VIRTUAL_DISPLAY_CONTROL` (23 Tools, Off by Default)

> Strictly locked by default to `MaaFwVirtualDisplay` (`displayId > 0`). **Unattended touch input on primary `Display #0` is strictly forbidden.** Screenshots default to `mask_uid=true`, automatically blacking out the bottom-right UID area. The Accessibility foreground backend supports single-finger input only; `game_multi_touch` returns `unsupported_backend`.
>
> **Underlying `--probe` note**: The offline Native Agent probe protocol (`libpetit_agent.so --probe` / host `petit_probe`) now exposes **7 ops**: `inspect_water_vision`, `match_template_region`, `sample_region_colors`, `detect_incoming_call`, `detect_game_state`, `test_template`, plus **`nav_detect`** (`mode = objects | arrow | dhash | all` for offline map voxel object, player arrow, and island fingerprint checks).

| # | Tool Name | Purpose |
| ---: | :--- | :--- |
| 29 | `get_virtual_display_status` | Query background virtual display `displayId`, resolution/DPI, target app install state, and top activity |
| 30 | `capture_game_screen` | Capture the game screen (bottom-right UID masked by default; optional `draw_grid`, `jpeg`, and `inline_base64` image block) |
| 31 | `move_camera` | Drag camera in equal clamped segments from safe origin `(660, 290)` (accepts `dx`/`dy` or `degrees`) |
| 32 | `game_click` | Normalized `1280×720` tap or long-press (`try/finally` guarantees finger release) |
| 33 | `run_task_entry` | Synchronously run a single public task (`5..300s` timeout guard) |
| 34 | `start_task` | Asynchronously start a single public task (`10..28800s`) |
| 35 | `start_task_queue` | Asynchronously run a sequential queue of 1..20 tasks (supports looping and start index) |
| 36 | `stop_task` | Gracefully stop the currently running task or queue |
| 37 | `restart_task` | Stop previous task + optional `reload_runtime` + relaunch config page or specified task |
| 38 | `inspect_water_vision` | Offline C++ probe: coastal/river water segmentation, fish shadows, and beach collectibles |
| 39 | `ocr_game_region` | MaaFramework PP-OCRv6 offline region OCR (filters out bottom-right UID box and scrubs output) |
| 40 | `sample_region_colors` | Sample ROI BGR/HSV stats, channel ratios/diffs, cream-bubble ratio, and dark-capsule ratio |
| 41 | `match_template_region` | Multi-scale template matching (`CCoeffNormed` + `1-SqDiffNormed`) |
| 42 | `detect_game_state` | Single-frame scene summary (dialogue/bubble/capsule/jump/bite/gold-ring/bug/bobber/stamina/incoming-call/fish shadows) |
| 43 | `manage_virtual_display` | Create, recreate, or close `MaaFwVirtualDisplay`, and launch, focus, or stop the target app inside it |
| 44 | `game_joystick_move` | Sustained virtual-joystick movement (center `(266, 523)`, supports angle / 8-direction / `dx,dy` and optional auto-jump) |
| 45 | `game_swipe` | Single-finger smoothly interpolated swipe (`try/finally` guarantees finger release) |
| 46 | `game_hold_and_capture` | Press-and-hold while capturing frames (for sampling fishing aim, sneaking, or other held states) |
| 47 | `game_multi_touch` | Restricted two-finger pinch gesture (contact slots `0/1`, duration `<= 2s`) |
| 48 | `game_input_text` | Input text into the virtual-display target window (optional auto-dismiss of Unity bottom bar; logs scrubbed) |
| 49 | `capture_burst_frames` | High-speed burst or condition-triggered frame capture (`2..20` frames, UID masked by default) |
| 50 | `crop_and_test_template` | Crop a candidate template, score it across positive/negative frames with C++ matching, and optionally save to `overrides/images/` |
| 51 | `wait_for_ui_state` | Server-side polling wait for OCR, template match, frame stability, or `detect_game_state` condition (`1..30s`) |

### 1.4 Read-Only MCP Resources (5 Total)

| URI | MIME Type | Description |
| :--- | :--- | :--- |
| `petitmeow://status` | `application/json` | Equivalent to `get_setup_status` |
| `petitmeow://tasks` | `application/json` | Equivalent to `list_tasks` |
| `petitmeow://anchors` | `application/json` | Equivalent to `get_anchor_overrides` (18 points + 33 ROIs) |
| `petitmeow://templates` | `application/json` | Inventory of built-in templates and `overrides/images/` overrides |
| `petitmeow://manual` | `text/markdown` | Aggregated user guide and calibration manual |

---

## 2. Secure Connection Methods

A pure Python 3 standard-library stdio proxy is provided at [`scripts/mcp/petitmeow_mcp_proxy.py`](../../../scripts/mcp/petitmeow_mcp_proxy.py) (zero `pip` packages required). It bypasses system proxies, disables HTTP 3xx redirects, omits the `Origin` header, and scrubs all `stderr` error messages.

### Method A: `adb forward` Loopback Tunnel (Strongly Recommended)

Keep **LAN Binding** turned **off** on the phone (listens only on `127.0.0.1:18421`). Traffic travels over the ADB tunnel directly to loopback without exposing the port to any other device on the LAN.

1. On your phone, go to **Settings → MCP Server**, enable the master switch, and tap **Copy Token**.
2. Set the token in the `PETITMEOW_MCP_TOKEN` environment variable (64 lowercase hex characters).
3. Add the following to your MCP client config (you can also copy the JSON template in one tap on the phone):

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

When multiple devices are connected, append `"--serial", "<device_serial>"`. If `adb` is not on your `PATH`, append `"--adb-path", "<path_to_adb>"`.

### Method B: Direct LAN Connection (Explicit Opt-In)

> **Security Warning**: LAN mode binds `0.0.0.0:<port>` over plaintext HTTP. **Use only temporarily on a trusted private LAN—never enable it on public Wi-Fi (cafes, hotels, campuses, etc.)!** Disable LAN binding or rotate the token as soon as you finish.

1. On your phone, go to **Settings → MCP Server**, toggle on **LAN Binding**, and confirm the risk dialog.
2. Check the phone's LAN IPv4 badge shown in the status bar (for example, `192.168.1.42`).
3. Configure your MCP client:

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

## 3. HTTP Endpoints & Security Gate

Protocol version: `2025-03-26` (MCP Streamable HTTP / JSON-RPC 2.0). Server identifier: `petitmeow-mobile-mcp`.

| Method & Path | Description |
| :--- | :--- |
| `POST /mcp` | JSON-RPC 2.0: `initialize`, `ping`, `notifications/initialized` (returns `202 Accepted`), `tools/list`, `tools/call` (supports `text` + base64 `image` blocks and `isError`), `resources/list`, `resources/read` |
| `GET /mcp/v1/health` | Authenticated health check returning `{"ok":true,"version":"...","port":...,"bind_host":"...","lan_opt_in":...,"tiers":[...]}` |
| `GET /mcp/v1/tools` | Authenticated tool summary list for the currently allowed permission tiers |

Every request passes through the following security gates in strict order:

1. **Reject any `Origin` header** (case-insensitive) → `403 Forbidden` (blocks DNS rebinding and browser CSRF).
2. **`Host` allowlist check** → Allows only `127.0.0.1:<port>`, `localhost:<port>`, and `[::1]:<port>` by default; when `lanOptIn=true`, additionally allows active non-loopback IPv4 `<lan_ip>:<port>` enumerated on the device. Missing or unmatched headers return `403 Forbidden`.
3. **Constant-time 256-bit Bearer Token check** → Must be strictly 64 lowercase hex characters, compared as UTF-8 bytes via `MessageDigest.isEqual`. Failures return `401 Unauthorized` + `WWW-Authenticate: Bearer` and never echo the token.
4. **Anti-smuggling & DoS limits** → Rejects requests carrying both `Transfer-Encoding` and `Content-Length`; header limit `16 KiB` (`431`); body limit `2 MiB` (`413 Payload Too Large`); per-connection `SO_TIMEOUT = 15s`; bounded thread-pool queue returns `503` when full.
5. **Hardened response headers & no redirects** → Both the server and PC proxy refuse HTTP 3xx redirects; every response includes `Cache-Control: no-store`, `X-Content-Type-Options: nosniff`, and `Connection: close`.
6. **Token hygiene** → Masked by default (first 4 + `...` + last 4 chars); marks clipboard `EXTRA_IS_SENSITIVE` on Android 13+ when copied; supports one-tap rotation (old token immediately yields `401` without restart) and one-tap emergency stop (in both the notification bar and Settings).

---

## 4. Backup & Device-Transfer Exclusion

The MCP token is stored in `shared_prefs/petit_mcp_settings.xml` and is a sensitive device-local credential that **must never leak via cloud backup or device transfer**. Release builds explicitly exclude it in Android's backup rules:

- [`app/src/main/res/xml/backup_rules.xml`](../../../app/src/main/res/xml/backup_rules.xml) (API ≤ 30):
  ```xml
  <exclude domain="sharedpref" path="petit_mcp_settings.xml" />
  ```
- [`app/src/main/res/xml/data_extraction_rules.xml`](../../../app/src/main/res/xml/data_extraction_rules.xml) (API 31+, excluded from both `cloud-backup` and `device-transfer`):
  ```xml
  <exclude domain="sharedpref" path="petit_mcp_settings.xml" />
  ```
- If you manually archive `Android/data/io.github.huanxin886.petitmeow/files/` for troubleshooting, clean or exclude the temporary capture directory `mcp_captures/` and automatic backup directory `ai-backups/` first so unrelated screenshots or personal configs are not shared.

---

## 5. Background Keep-Alive & FAQ

- **Dedicated foreground service**: While enabled, MCP runs a lightweight foreground service `McpControlBridgeService` (`foregroundServiceType="specialUse"`), separate from `RunForegroundService`, so the listener stays alive when backgrounded between tasks. Its persistent notification includes a **Stop MCP** one-tap kill button.
- **Android 14+ background-start fallback**: If system policy or `appop` denies starting the foreground service, MCP does not crash—it automatically degrades to **listening while the foreground process stays alive** and shows a status badge in Settings.
- **Port conflicts**: The default port is `18421` and can be changed in Settings to any free port in `1024..65535` (keep `adb forward` and proxy port arguments matched).
- **Verify the proxy script**:
  ```bash
  python -m unittest scripts/mcp/test_petitmeow_mcp_proxy.py
  ```
- **Pair with the Setup Skill**: Copy or symlink [`ai/skills/petitmeow-setup/SKILL.md`](../../../ai/skills/petitmeow-setup/SKILL.md) into your AI client's skills directory so the AI automatically follows inspect-first, confirm-before-write, and UID-masking workflows.
