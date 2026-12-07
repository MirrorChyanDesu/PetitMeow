# Control Backends & Degradation Guide

[简体中文](../../zh/user/setup-backends.md) · **English** | [Home](../../../README.en.md) · [User Manual](manual.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

PetitMeow supports **three touch and screen-capture backends**, switchable at any time in the app under **Settings → Execution Backend**:

1. **Shizuku (Wireless Debugging / ADB)** — **Recommended**
2. **Root**
3. **Accessibility Service + MediaProjection (No Root / No Shizuku)**

---

## 1. Capabilities & Behavior Comparison

| Item | Shizuku | Root | Accessibility + MediaProjection |
| :--- | :--- | :--- | :--- |
| Privilege level | `shell` (UID 2000) | `root` (hosted privileged service) | Regular app process |
| Foreground mode | Supported | Supported | Supported |
| Background virtual display (720P / 1080P) | Supported (Android 10+) | Supported (Android 10+) | **Not supported** (auto-falls back / prompts foreground-only) |
| Touch channel | `MaaAndroidNativeController` | `MaaAndroidNativeController` | `MaaCustomController` + `dispatchGesture` |
| Fishing red-line pulse | `45ms` hold / `115ms` release | `45ms` hold / `115ms` release | **Auto-degraded to `85ms` hold / `195ms` release** |
| Concurrent multi-touch | Up to 5 contacts (`contact 0..4`) | Up to 5 contacts (`contact 0..4`) | Segmented stroke continuation (queue deduplication to prevent pile-up) |
| Environment variable `PETIT_BACKEND_MODE` | `shizuku` | `root` | `accessibility` |

---

## 2. Common Prerequisites (Required for All Backends)

1. **Notification permission**: Required on Android 13+ for foreground keep-alive service progress, thermal-guard pause alerts, and emergency-stop notices.
2. **Battery optimization exemption**: Set PetitMeow to **Unrestricted** so the system does not kill it in the background during unattended runs.
3. **Overlay permission (Foreground / Calibration mode)**: Allow **Display over other apps** to show the floating ball and quickly enter Calibration mode.
4. **Required for background virtual display**: When using a virtual display, enable **「启动并进入星布谷地」 (Launch & Enter Game, `PetitStartApp`)** in the task list first (pre-filled with the CN package name `com.miHoYo.Planet`; for other distribution channels, inspect via `adb shell pm list packages` or App Info and update accordingly). Without it, no game window will appear on the virtual display. After launching the app, this task automatically chains `PetitStartGame` to tap `「开始游戏」 (Start Game)` / `「进入游戏」 (Enter Game)` and completes only after 2 consecutive frames confirm the overworld HUD.

---

## 3. Per-Backend Setup Steps

### 3.1 Shizuku (Recommended, PC-Free on Android 11+)

1. Install and open [Shizuku](https://shizuku.rikka.app/).
2. On your phone, go to **Settings → About phone** and tap **Build number** repeatedly to enable **Developer options**.
3. Open **Developer options** and enable **Wireless debugging** (some OEM ROMs also require **USB debugging (Security settings)** or **Disable permission monitoring**).
4. Follow Shizuku's guide to complete **pairing-code pairing** and tap **Start**.
5. Open PetitMeow, select the **Shizuku** backend, tap **Allow all the time** in the permission dialog, and wait until the status shows connected.

> On Android 9 / 10, or if wireless debugging stops after a reboot, restore Shizuku using the `adb` start command provided by Shizuku from a computer.

### 3.2 Root

1. Make sure Magisk, KernelSU, APatch, or another Root manager is installed.
2. Open PetitMeow and switch the backend to **Root** in Settings.
3. Grant superuser permission to PetitMeow in your Root manager prompt and wait for the privileged service to connect.

### 3.3 Accessibility Service + MediaProjection (Zero Elevation)

1. Open PetitMeow and switch the backend to **Accessibility (Foreground Only)** in Settings.
2. Go to system **Settings → Accessibility → Downloaded apps** and enable **PetitMeow Accessibility Service** (if Android 13+ blocks a sideloaded APK with **Restricted settings**, unlock it first under **App info → top-right menu (⋮) → Allow restricted settings**).
3. When starting a task or taking a calibration capture, Android shows a **screen recording / casting permission prompt (MediaProjection)**:
   - **Android 14–16 note**: Choose **Entire screen** (do **not** choose **A single app**), otherwise screen capture may break during floating-ball switches or popups. Android requests this permission again whenever the service restarts—this is a platform security restriction.
4. Switch back to the `《星布谷地》` foreground screen and start your task via the floating ball.

---

## 4. Accessibility Auto-Degradation Details

Because Android's `AccessibilityService.dispatchGesture()` introduces IPC scheduling latency and cannot reliably sustain 45ms high-frequency short pulses, both the Agent and host automatically apply the following safeguards when `PETIT_BACKEND_MODE=accessibility`:

- **Foreground mode only**: Selecting the background virtual display triggers a notice and automatically falls back to foreground mode.
- **Conservative fishing red-line pulse**: Relaxes the hold/release cycle from `45ms / 115ms` to `85ms / 195ms`, and keeps the touch released throughout frame capture to prevent gesture-queue pile-up that could snap the line or delay stopping.
- **Multi-touch patrol auto-degradation**: Under Shizuku / Root, coastal / river / bridge fishing, scheduled coastal pickup, and beacon navigation support concurrent multi-touch (virtual joystick + camera drag + action). Under Accessibility, they automatically degrade to segmented single-finger short steps and stop-to-turn camera drags—never issuing conflicting concurrent contacts.
- **Stroke continuation & emergency-stop cleanup**: Long-press reeling uses API 26+ `StrokeDescription(..., willContinue=true)` segmented continuation. Stopping a task, encountering an error, or triggering emergency stop cancels active strokes immediately.
- **Floating minimap & map-zoom degradation**: Accessibility foreground mode automatically disables and dismisses the **FloatingX transparent floating minimap** overlay on `Display #0` (restricted to active Shizuku / Root virtual displays). During `PetitIslandMapInit` / `PetitIslandMapUpdate`, where automated two-finger pinch-out is unavailable, the agent prompts you to manually pinch out the map to minimum zoom before continuing.

> For steadier high-tension red-line control on large/rare fish, or for unattended background virtual-display runs, switch to the **Shizuku** backend.

---

## 5. Emergency Stop & Thermal Safety Guard

- **Volume-key emergency stop**: With the Accessibility service enabled, pressing **Volume Up + Volume Down together within `300ms`** while a task is running (`isBusy`) immediately calls `stop()`, terminates the task, releases all touch contacts, and shows a confirmation notice.
- **Battery thermal guard**: Monitors system battery temperature while tasks are running (default thresholds are configurable in Settings):
  - `≥ 44.0°C`: Enters `throttle` state (`fps_scale = 0.5`, halving sampling frame rate to cool down: WaitBite `9 FPS`, Reel `13 FPS`).
  - `≥ 47.0°C`: Enters `pause` overheat protection, immediately stops the task, releases all contacts, and posts a system notification.
  - `≤ 41.5°C`: Hysteresis recovery back to `normal` sampling cadence (idle/dialogue `2.5 FPS`, WaitBite `18 FPS`, Reel `26 FPS`).
