# 实机校准指南（Calibration Guide）

**简体中文** · [English](../../en/user/calibration-guide.md) | [返回首页](../../../README.md) · [用户手册](manual.md) · [更新日志](../../../CHANGELOG.md) · [构建指南](../../../BUILDING.md)

由于《星布谷地》移动端在不同设备比例（16:9 / 19.5:9 / 20:9 / 21:9）、挖孔屏安全区及游戏版本更新下，按钮与 HUD 位置可能与默认 `1280×720` 基准存在偏移，PetitMeow 内置了纯离线的 **实机框选 / 采图校准模式**。所有校准结果保存在 `<piRoot>/overrides/`，升级 APK 或热导入新资源包时均会被保留。

> 自 **v0.2.0** 起，校准目录已扩展为 **18 个点位（`points`）+ 33 个识别框（`rois`）共 51 个槽位**，并可在校准页顶部通过分类筛选 Chip 快速定位。

---

## 1. 进入方式与抓拍模式

可在以下位置打开 **校准模式**：

- 前台悬浮球展开面板（`OverlayPanel`）中的「校准模式」按钮
- App 主页 / 设置页中的「实机校准」入口

支持 **3 种抓拍方式**（截屏仅暂存于本地 `cacheDir/calibration/`，不上传）：

| 抓拍方式 | 适用场景 |
| :--- | :--- |
| **立即抓拍** | 常规 HUD（钓竿按钮、食物槽、饥饿值 `0`、虚拟摇杆、工具轮盘、手机菜单、对话气泡） |
| **3 秒倒计时** | 需要先切回游戏打开弹窗、标题页「开始游戏 / 进入游戏」或按住蓄力的画面 |
| **连拍 5 帧（300ms 间隔）** | 瞬时状态：金光咬钩图标 `bite_icon`、鱼线变红 `red_line`、黄色钳子/捕虫图标、节拍演奏横幅与主持人姿态、三点等待波浪 `○ ○ ○`、左侧渔获提示吐司 |

进入全屏横屏冻结画布后：

- **分类筛选**：点击顶部筛选 Chip（全部 / 钓鱼 / 移动 / 探索 / 日常 / 启停 / 演奏等）快速过滤 51 个槽位。
- **连拍选帧**：使用顶部缩略 / 切帧按钮挑选最清晰的一帧。
- **画布缩放与平移**：双指缩放、单指拖动画布空白处查看细节。
- **点位校准（Point）**：选择点位槽位后拖拽准星至按钮中心。
- **区域校准（ROI）**：选择 ROI 槽位后拖拽矩形四角调整识别框。
- **裁剪保存模板 PNG**：选中绑定模板的 ROI 后点击「裁剪保存为模板」，自动写入 `<piRoot>/overrides/images/<rel>` 并立即优先于内置模板生效。

### 1.1 单帧四角自动校准（`AutoCornerCalibrator`）

在已冻结的主世界 HUD 抓拍帧上，可点击校准页工具栏中的 **四角自动校准** 按钮，纯离线定位 4 处基准地标（左上角手机图标 `phone_button`、右上角 HUD 簇 `close_button`、右侧工具/食物纵列 `tool_wheel`、左下角虚拟摇杆 `joystick_center`），一次推算当前机型比例与安全区偏移：

1. 建议在游戏内主世界空闲画面（无弹窗遮挡、持竿或常驻按钮可见）抓拍 1 帧后触发。
2. 计算完成后会先弹出 **预览确认对话框**，展示各地标命中置信度与建议偏移量；**确认后才写入覆写**，取消则保持原有校准不变。
3. 自动校准后仍可在画布上对任意单个点位或 ROI 微调，再执行保存。

---

## 2. 坐标换算规范（MatchHeight 九宫格安全区）

默认预设位于 [default_anchors.json](../../../resource/resource/presets/default_anchors.json)（18 个点位 + 33 个 ROI），用户保存的校准文件写入：

```text
<piRoot>/overrides/profiles/<width>x<height>.json   # 优先匹配当前帧物理分辨率
<piRoot>/overrides/profiles/default.json            # 兜底方案
```

换算公式（基准高度 `refHeight = 720.0`）：

```text
safeRect = [left, top, width - left - right, height - top - bottom]
scale    = safeH / 720.0

点位 (px) = clamp((ax + dx * scale, ay + dy * scale), [0, width] × [0, height])
ROI  (px) = clamp((ax + x  * scale, ay + y  * scale, w * scale, h * scale), [0, width] × [0, height])
```

- 后台虚拟屏模式下 `PETIT_SAFE_INSETS = 0,0,0,0`。
- 前台模式下客户端自动从 `WindowMetrics` 读取挖孔（`DisplayCutout`）与系统手势条 insets。
- 九宫格锚点 `(ax, ay)` 取值：`top_left`、`top_center`、`top_right`、`center_left`、`center`、`center_right`、`bottom_left`、`bottom_center`、`bottom_right`（均相对 `safeRect` 计算）。

---

## 3. 全部槽位参考（1280×720、`safe_insets = 0` 默认值，基于手机端虚拟屏实测）

### 3.1 点位槽位（`points`，共 18 个）

| # | 槽位键名 | 中文名称 | 所属分组 | 默认锚点 | 默认 `(dx, dy)` | `1280×720` 像素坐标 | 校准建议 |
| ---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | `cast_button` | 抛竿 / 主工具按钮 | 钓鱼 | `bottom_right` | `(-144, -174)` | `(1136, 546)` | 对准移动端右下角主工具/抛竿大圆钮中心（`184×184`）；长按变为单指浮标瞄准摇杆 |
| 2 | `eat_button` | 快捷吃食按钮 | 吃食 | `bottom_right` | `(-115, -463)` | `(1165, 257)` | 对准右侧快捷食物叉勺圆钮中心（`94×94`，静置后自动隐藏） |
| 3 | `dialogue_continue` | 对话继续点击点 | 对话 | `bottom_center` | `(0, -100)` | `(640, 620)` | 落在对话气泡内部，避开右侧分支选项 |
| 4 | `tool_wheel` | 工具栏切换按钮 | 钓鱼 | `bottom_right` | `(-115, -360)` | `(1165, 360)` | 对准右侧工具切换圆钮中心（`96×96`） |
| 5 | `wheel_rod` | 工具栏钓竿槽位 | 钓鱼 | `top_right` | `(-242, 63)` | `(1038, 63)` | 展开右侧微弧工具栏后对准「钓竿」胶囊中心（未展开时代码有帧差护栏防误触「星湾」） |
| 6 | `overeat_cancel` | 过饱确认「取消」 | 吃食 | `center_right` | `(-482, 130)` | `(798, 490)` | 兜底点击点（正常优先由 OCR 定位「取消」） |
| 7 | `joystick_center` | 左手虚拟摇杆中心 | 移动摇杆 | `bottom_left` | `(266, -197)` | `(266, 523)` | 对准左下角固定摇杆静止中心（`216×216`），避开系统返回手势区 |
| 8 | `camera_drag_center` | 右手视角拖动起点 | 移动摇杆 | `center_right` | `(-620, -70)` | `(660, 290)` | 置于中右空白安全区；单段限幅 `|dx|<=220, |dy|<=130` 自动拆段回中（水平约 `~5.0 px/deg`） |
| 9 | `interact_button` | 交互 / 拾取按钮 | 探索采集 | `center_right` | `(-482, 60)` | `(798, 420)` | 对准靠近物品或 NPC 时出现的右侧炭棕交互胶囊 `(678,388,241,63)` 中心 |
| 10 | `jump_button` | 跳跃按钮 | 移动摇杆 | `bottom_right` | `(-288, -309)` | `(992, 411)` | 对准实测发光跳跃圆钮中心（`136×136`） |
| 11 | `sprint_button` | 冲刺按钮 | 移动摇杆 | `bottom_right` | `(-318, -133)` | `(962, 587)` | 对准右下角奔跑冲刺圆钮中心（`84×84`） |
| 12 | `phone_button` | 手机菜单按钮 | 日常领奖 | `top_left` | `(62, 34)` | `(62, 34)` | 对准左上角手机图标内并避开展开后的关闭 `×` `(53..107, 43..95)` |
| 13 | `close_button` | 通用关闭「×」 | 日常领奖 | `top_right` | `(-68, 46)` | `(1212, 46)` | 兜底点击点（正常优先匹配 `close_x` 模板） |
| 14 | `title_start_button` | 标题开始 / 进入游戏 | 启动 | `bottom_center` | `(0, -130)` | `(640, 590)` | 标题页「开始游戏」「进入游戏」兜底点击点 |
| 15 | `reward_dismiss` | 奖励弹窗继续点击点 | 日常领奖 | `bottom_center` | `(0, -45)` | `(640, 675)` | 落在「点击屏幕继续」空白区域，避免误点背景按钮 |
| 16 | `rhythm_key_a` | 节拍演奏左键（A） | 节拍演奏 | `bottom_center` | `(-180, -110)` | `(460, 610)` | 对准演奏界面左侧按键中心 |
| 17 | `rhythm_key_w` | 节拍演奏中键（W） | 节拍演奏 | `bottom_center` | `(0, -110)` | `(640, 610)` | 对准演奏界面中间按键中心 |
| 18 | `rhythm_key_d` | 节拍演奏右键（D） | 节拍演奏 | `bottom_center` | `(180, -110)` | `(820, 610)` | 对准演奏界面右侧按键中心 |

### 3.2 识别框槽位（`rois`，共 33 个）

| # | 槽位键名 | 中文名称 | 所属分组 | 默认锚点 | 默认 `(x, y, w, h)` | `1280×720` 像素框 | 可选模板覆写路径（`overrides/images/`） |
| ---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | `bite_search` | 咬钩金光搜索区 | 钓鱼 | `center` | `(-560, -320, 1120, 620)` | `(80, 40, 1120, 620)` | `fishing/bite_icon.png` |
| 2 | `red_line` | 鱼线变红检测区 | 钓鱼 | `center` | `(-560, -260, 1120, 480)` | `(80, 100, 1120, 480)` | — |
| 3 | `fish_detect` | 鱼影检测区（YOLO） | 钓鱼 | `center` | `(-608, -268, 1216, 493)` | `(32, 92, 1216, 493)` | — |
| 4 | `rod_action` | 持竿动作图标框 | 钓鱼 | `bottom_right` | `(-172, -416, 114, 112)` | `(1108, 304, 114, 112)` | `fishing/rod_action_icon.png` |
| 5 | `hunger_zero` | 零饥饿数字 `0` 框 | 吃食 | `bottom_right` | `(-202, -486, 46, 46)` | `(1078, 234, 46, 46)` | `exploration/food_zero_mask.png` |
| 6 | `food_slot` | 快捷食物槽图标框 | 吃食 | `bottom_right` | `(-162, -510, 94, 94)` | `(1118, 210, 94, 94)` | `exploration/food_empty.png` |
| 7 | `low_stamina_strip` | 低体力暗条预检框 | 吃食 | `top_center` | `(-55, 168, 110, 34)` | `(585, 168, 110, 34)` | `exploration/food_no_stamina.png` |
| 8 | `low_stamina_toast` | 低体力吐司框 | 吃食 | `top_center` | `(-260, 148, 520, 74)` | `(380, 148, 520, 74)` | — |
| 9 | `center_toast` | 中央提示吐司 OCR 框 | 基础 / 钓鱼 | `top_center` | `(-380, 110, 760, 250)` | `(260, 110, 760, 250)` | — |
| 10 | `bubble_interior` | 对话气泡奶油底色框 | 对话 | `bottom_center` | `(-280, -185, 560, 145)` | `(360, 535, 560, 145)` | — |
| 11 | `bubble_quote` | 对话气泡引号框 | 对话 | `bottom_center` | `(286, -240, 68, 50)` | `(926, 480, 68, 50)` | `dialogue/bubble_quote.png` |
| 12 | `dialogue_choice` | 分支选项胶囊框 | 对话 | `center_right` | `(-630, -280, 560, 500)` | `(650, 80, 560, 500)` | — |
| 13 | `dialogue_dots` | 三点等待波浪框 | 对话 | `bottom_center` | `(-35, -58, 70, 33)` | `(605, 662, 70, 33)` | `dialogue/continue_dots.png` |
| 14 | `dialogue_arrow` | 泪滴继续箭头框 | 对话 | `bottom_center` | `(-25, -38, 50, 36)` | `(615, 682, 50, 36)` | `dialogue/continue_cream.png` |
| 15 | `dialogue_text` | 新图鉴对白 OCR 框 | 钓鱼 / 对话 | `bottom_center` | `(-315, -200, 625, 145)` | `(325, 520, 625, 145)` | — |
| 16 | `catch_toast` | 左侧获得鱼名 OCR 框 | 钓鱼 | `center_left` | `(55, 20, 220, 68)` | `(55, 380, 220, 68)` | — |
| 17 | `overeat_choice` | 过饱确认选项框 | 吃食 | `center_right` | `(-630, -100, 560, 280)` | `(650, 260, 560, 280)` | — |
| 18 | `title_btn` | 标题开始 / 进入按钮 OCR 框 | 启动 | `bottom_center` | `(-160, -175, 320, 95)` | `(480, 545, 320, 95)` | — |
| 19 | `top_right_hud` | 右上角主世界 HUD 框 | 启动 / 基础 | `top_right` | `(-420, 0, 420, 120)` | `(860, 0, 420, 120)` | — |
| 20 | `phone_dock` | 手机底栏 Dock 框 | 日常领奖 | `bottom_left` | `(100, -155, 470, 140)` | `(100, 565, 470, 140)` | `ui/phone_mail.png` / `ui/phone_settings.png` |
| 21 | `phone_apps` | 手机应用网格 OCR 框 | 日常领奖 | `top_left` | `(90, 140, 505, 450)` | `(90, 140, 505, 450)` | — |
| 22 | `center_dialog` | 中央确认 / 更新 / 登录弹窗框 | 启动 / 日常 | `center` | `(-320, -180, 640, 380)` | `(320, 180, 640, 380)` | — |
| 23 | `reward_prompt` | 奖励弹窗「点击继续」框 | 日常领奖 | `bottom_center` | `(-220, -160, 440, 150)` | `(420, 560, 440, 150)` | — |
| 24 | `reward_title` | 奖励弹窗标题 OCR 框 | 日常领奖 | `top_center` | `(-160, 110, 320, 95)` | `(480, 110, 320, 95)` | — |
| 25 | `close_x` | 右上角关闭按钮「×」框 | 日常领奖 | `top_right` | `(-130, 0, 130, 100)` | `(1150, 0, 130, 100)` | `ui/close_x.png` |
| 26 | `catch_search` | 黄色钳子 / 捕虫图标搜索区 | 探索采集 | `center` | `(-400, -260, 800, 460)` | `(240, 100, 800, 460)` | `exploration/tongs_catch_icon.png` / `bug_catch_icon.png` |
| 27 | `pickup_prompt` | 拾取 / 采集交互胶囊框 | 探索采集 | `center_right` | `(-630, -120, 500, 320)` | `(650, 240, 500, 320)` | `exploration/pickup_text.png` |
| 28 | `item_tag` | 地上物品名牌 OCR 框 | 探索采集 | `center` | `(-320, -210, 640, 410)` | `(320, 150, 640, 410)` | — |
| 29 | `jump_prompt` | 黄色跳跃提示框 | 探索采集 | `bottom_right` | `(-356, -377, 136, 136)` | `(924, 343, 136, 136)` | — |
| 30 | `cook_skip` | 烹饪跳过按钮框 | 探索采集 | `top_right` | `(-200, 10, 180, 80)` | `(1080, 10, 180, 80)` | `exploration/cook_skip_icon.png` |
| 31 | `rhythm_banner` | 演奏听音 / 回放横幅框 | 节拍演奏 | `top_center` | `(-140, 176, 280, 58)` | `(500, 176, 280, 58)` | `rhythm/banner_play.png` / `banner_listen.png` |
| 32 | `rhythm_host` | 演奏主持人姿态匹配框 | 节拍演奏 | `center` | `(-70, -30, 140, 180)` | `(570, 330, 140, 180)` | `rhythm/host_idle_1.png` |
| 33 | `beacon_search` | 寻路信标靶心搜索区 | 寻路 | `center` | `(-620, -320, 1240, 610)` | `(20, 40, 1240, 610)` | `nav/beacon_bullseye.png` |

---

## 4. 首次实机校准推荐顺序

1. **进服与日常基础**：核对 `title_btn`、`title_start_button`、`top_right_hud`、`phone_button`、`phone_dock`、`phone_apps`、`close_x`、`close_button`、`reward_dismiss`。
2. **钓鱼与零饥饿补食**：优先核对 `cast_button`、`rod_action`、`eat_button`、`food_slot`、`hunger_zero`。如无法识别持竿图标，裁剪 `rod_action` 内白色钓竿保存为 `overrides/images/fishing/rod_action_icon.png`。
3. **咬钩与红线**：用「连拍 5 帧」抓咬钩瞬间，缩小 `bite_search` 避开 UI 亮金装饰，必要时裁剪保存 `overrides/images/fishing/bite_icon.png`。
4. **巡逻与寻路移动**：如使用海岸/河道/绕桥钓鱼、赶海或信标寻路，核对 `joystick_center`、`camera_drag_center`、`jump_button`、`sprint_button` 与 `beacon_search`。
5. **常驻探索辅助**：按需核对 `interact_button`、`pickup_prompt`、`item_tag`、`catch_search`、`cook_skip` 与 `jump_prompt`。
6. **对话与节拍演奏**：对话异常时核对 `bubble_interior`、`bubble_quote`、`dialogue_choice`、`dialogue_dots`、`dialogue_arrow`；节拍演奏偏移时核对 `rhythm_banner`、`rhythm_host` 与 `rhythm_key_a` / `w` / `d`（并可在任务选项微调 `replay_bias_ms`）。

---

## 5. 离线导出 / 导入校准包

- 在校准页点击 **导出校准包**：通过 Android SAF 将整个 `<piRoot>/overrides/` 打包为 `.zip` 保存到你指定的位置，方便换机备份或手动分享给同机型玩家。
- 点击 **导入校准包**：选择本地 `.zip`，客户端会先执行 zip-slip 路径安全校验，再解包写入 `overrides/`。
- 全程纯本地文件操作，不连接任何远端服务器。
