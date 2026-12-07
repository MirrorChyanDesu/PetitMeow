# PetitMeow 手机端全量图标资源索引与地图寻路架构报告

**简体中文** · [English](../../en/dev/mobile-asset-and-nav-index.md) | [返回首页](../../../README.md) · [用户手册](../user/manual.md) · [更新日志](../../../CHANGELOG.md) · [构建指南](../../../BUILDING.md)

> 更新日期：2026-12-07 | 基准分辨率：`1280 × 720`（横屏 16:9，Android 后台虚拟屏 `MaaFwVirtualDisplay`，未触碰主屏 `Display #0`）
> 只读参照基准：[`architect9331/MaaPetit`](https://github.com/architect9331/MaaPetit)（未作任何修改）

## 1. 图标与模板资源总览

| 分类 | 总数 | 已替换为手机原生（`1280×720`） | 仍沿用 PC 模板（场景门控待补采） | 孤儿（C++ 未引用） |
| :--- | ---: | ---: | ---: | ---: |
| `ui/` | 5 | **4** | 1 | 0 |
| `fishing/` | 5 | **5**（100% 完成） | 0 | 1（`wheel_rod_icon.png`） |
| `exploration/` | 10 | **3** | 7 | 0 |
| `dialogue/` | 4 | **3**（75% 完成） | 1 | 0 |
| `nav/` | 2 | **2**（100% 完成） | 0 | 1（`npc_aisashani.png`） |
| `rhythm/` | 11 | 0 | 11 | 0 |
| **合计** | **37** | **17**（45.9%） | **20**（54.1%） | **2** |

- **故意剔除的 PC 键帽模板（4 张，Android 无键盘键帽）**：`exploration/cook_skip_esc.png`、`exploration/food_z_key.png`、`exploration/interact_f.png`（手机端由炭棕交互胶囊快速检测器 `detect_dark_interact_pills` 替代）、`fishing/tool_tab.png`。
- **模型与数据文件**：
  - 已有：`model/detect/fishing/fish_n_640.onnx`（`9,795,159 B`）、`model/ocr/det.onnx`（`9,893,172 B`）、`model/ocr/rec.onnx`（`21,146,753 B`）、`model/ocr/keys.txt`、`icon.png`（`512×512 RGBA`）。
  - 相对 `MaaPetit` 暂缺：`model/coastal/coastal_seg.onnx`（`7,650,710 B`，`320×192` MobileNetV2-FPN 海岸/栈桥语义分割）、`data/bazaar_bridge_atlas.npz`、`data/diagnostic_images.json`。

---

## 2. 全量 37 张模板索引表

### 2.1 `ui/`（5 张：4 原生 / 1 PC 沿用）

| 相对路径 | 尺寸 / 通道 | 状态 | 来源样本 | C++ 主要调用点 | ROI / 尺度 / 阈值 | 触发与补采条件 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `ui/close_x.png` | `44×38 RGB` | **手机原生** | `03_settings.png` | `claim_vision.cpp:49,274`; `task_start_game.cpp:396` | `close_x (1150,0,130,100)` / 5 尺度 / 灰度 CC≥0.78 | 设置/邮件/活动/地图右上关闭 X（实测 ≥0.92） |
| `ui/phone_mail.png` | `39×31 RGB` | **手机原生** | `21b_phone_after_mail.png` | `claim_vision.cpp:52,278`; `task_routine.cpp:143` | `phone_dock (100,565,470,140)` / 5 尺度 / 灰度 CC≥0.74 | 手机底栏飞件箱（零「新」角标） |
| `ui/phone_settings.png` | `42×42 RGB` | **手机原生** | `21b_phone_after_mail.png` | `claim_vision.cpp:55,282`; `task_routine_extra.cpp:300` | `phone_dock (100,565,470,140)` / 5 尺度 / 灰度 CC≥0.74 | 手机底栏设置齿轮 |
| `ui/settings_account.png` | `40×40 RGB` | **手机原生** | `03_settings.png` | `claim_vision.cpp:58,286`; `task_routine_extra.cpp:320` | 左竖栏 `(20,95,100,420)` / 5 尺度 / 灰度 CC≥0.72 | 设置左侧竖排胶囊「账号」 |
| `ui/gift_badge.png` | `20×20 RGB` | PC 沿用 | — | `claim_vision.cpp:46,147`; `task_routine.cpp:476+` | 足迹/万象 ROI / 5 尺度 / HSV 橙色+灰度 CC≥0.78 | 测试抓拍（`125d_footprints_check`/`125e_encyclopedia_check`）复核时尚无橙色礼盒角标，待可领奖时补采 |

### 2.2 `fishing/`（5 张：5 原生 — 全部替换完成）

| 相对路径 | 尺寸 / 通道 | 状态 | 来源样本 | C++ 主要调用点 | ROI / 尺度 / 阈值 | 备注 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fishing/rod_action_icon.png` | `64×64 L` | **手机原生** | `30_holding_rod.png` | `tasks.cpp:221`; `task_fishing.cpp:30`; `task_patrol.cpp:45` | `rod_action (1108,304,114,112)` / 5 尺度 / 灰度 CC≥0.62 | 右侧 `(1165,360)` 换工具圆钮（抛竿等待时消失，正样本 `0.992~1.000`） |
| `fishing/cast_bobber_miss.png` | `30×38 RGB` | **手机原生** | `40_bobber_hold.png` | `bobber_vision.cpp:122` | `fish_detect (32,92,1216,493)` / 6 尺度 `0.80..1.16` / 白度高通 CC≥0.56 | 长按 `(1136,546)` 蓄力白色未锁定浮标 |
| `fishing/cast_bobber_hit.png` | `30×38 RGB` | **手机原生** | `81_aim_2.png` | `bobber_vision.cpp:115`; `task_fishing_aim.cpp:109` | 同上 + `classify_ring` (`rx≈58, ry≈40`) | 瞄准锁中鱼影弹出纯白实心椭圆环瞬间 |
| `fishing/bite_icon.png` | `26×34 RGB` | **手机原生** | `82_bite_hit.png` | `bite_detector.cpp:24`; `task_fishing.cpp:543` | `bite_search (80,40,1120,620)` / 8 尺度 `0.72..1.30` / BGR CC≥0.78 & Sq≥0.70 | 纯金水滴内部深棕鱼钩（独立帧 `81_bite_hit` 实测 `CC=0.995, Sq=0.998`）；另有 `(1136,546)` 外圈金环双保险 |
| `fishing/wheel_rod_icon.png` | `46×46 L` | **手机原生（孤儿）** | `29_tool_wheel.png` | C++ 未引用（`tasks.cpp:69` 用 OCR） | N/A | 工具栏展开态「钓竿」图标，保留供后续扩展 |

### 2.3 `exploration/`（10 张：3 原生 / 7 PC 沿用）

| 相对路径 | 尺寸 / 通道 | 状态 | 来源样本 | C++ 主要调用点 | ROI / 尺度 / 阈值 | 触发与补采条件 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `exploration/tongs_catch_icon.png` | `53×58 RGBA` | **手机原生** | `78a_urchin_icon.png` | `exploration_vision.cpp:477`; `task_assist.cpp:393`; `task_patrol_pickup.cpp:182` | `catch_search (240,100,800,460)` / 0.5× HSV 黄标+5 尺度 BGR+Alpha CC≥0.82 | 独立帧 `74b/79b/79d` 实测 `0.997~0.998`；水滴 Alpha 实心率 `0.690` |
| `exploration/bug_catch_icon.png` | `53×58 RGBA` | **手机原生** | `91_user_bug_1280x720.png` + 无损水滴掩膜 | `exploration_vision.cpp:480`; `task_assist.cpp:401` | 同上 + 与 `tongs` 同框互判防串触发 | 用户实机虚拟屏截图 16:9 还原，后续遇活虫可再替为无损 PNG 原帧 |
| `exploration/pickup_text.png` | `84×36 RGB` | **手机原生** | `66a_coral_near.png` | `exploration_vision.cpp:375`; `task_assist.cpp:325`; `task_patrol_pickup.cpp:194` | `pickup_prompt (650,240,500,320)` / 灰度 CC≥0.86 & Sq≥0.88 | 草地 `61a` 与沙滩 `66a` 均 `1.000`；非「拾取」胶囊由炭棕检测器+OCR 覆盖 |
| `exploration/food_empty.png` | `33×30 RGB` | PC 沿用 | — | `food_vision.cpp:151,352` | `food_slot (1118,210,94,94)` / 灰度 CC≥0.78 | 快捷食物槽清空显示叉勺占位符时补采（测试抓拍时槽位尚未清空） |
| `exploration/food_zero_mask.png` | `15×20 L` | PC 沿用 | — | `food_vision.cpp:143,194` | `hunger_zero (1078,234,46,46)` / HSV 橙色+CC≥0.76 | 体力耗尽为橙色 `0` 时补采（测试抓拍时体力尚未归零） |
| `exploration/food_no_stamina.png` | `66×24 L` | PC 沿用 | — | `food_vision.cpp:159,284` | `low_stamina_strip (585,168,110,34)` / 灰度 CC≥0.78 | 0 体力挥竿/挥钳触发「没有力气」提示条时补采 |
| `exploration/cook_skip_icon.png` | `22×21 RGBA` | PC 沿用 | — | `exploration_vision.cpp:101` | `cook_skip (1080,10,180,80)` / 灰度+Alpha CC≥0.76 | 灶台开火烹饪右上角「跳过」按钮 |
| `exploration/cook_reward_continue.png` | `102×21 RGB` | PC 沿用 | — | `exploration_vision.cpp:104` | `BottomCenter(-110,-100,220,80)` / 灰度 CC≥0.72 | 烹饪奖励弹窗底部「点击继续」 |
| `exploration/cook_reward_title.png` | `80×29 RGB` | PC 沿用 | — | `exploration_vision.cpp:107` | `TopCenter(-95,130,195,85)` / 灰度 CC≥0.72 | 烹饪奖励弹窗顶部金色标题 |
| `exploration/cook_showcase_leaves.png` | `210×44 RGB` | PC 沿用 | — | `exploration_vision.cpp:110` | `BottomLeft(0,-54,225,54)` / 灰度 CC≥0.76 | 烹饪展示左下角绿叶装饰条 |

### 2.4 `dialogue/`（4 张：3 原生 / 1 PC 沿用 — `bubble_quote` 与 `dialogue_text` ROI 已同步修正）

| 相对路径 | 尺寸 / 通道 | 状态 | 来源样本 | C++ 主要调用点 | ROI / 阈值 | 实测分数与 ROI 说明 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `dialogue/bubble_quote.png` | `31×21 RGBA` | **手机原生** | `126b_dlg_ready.png` `@(942,495)` | `dialogue_detector.cpp:24,306` | **`(926,480,68,50)`**（旧 `(890,512,52,42)`） / 1.0× BGR+Alpha Sq≥0.95 & CC≥0.88 | `opaque=0.998`；旧默认偏左 `-49px` 偏下 `+24px`（`CC=0.000` 必漏检），**已同步更新至 `coord_mapper.cpp` 与 `default_anchors.json`**；9/9 正样本 **`1.0000/1.0000`**，194 负样本 **0 误报**（最坏 `0.8890/0.5844`） |
| `dialogue/continue_cream.png` | `23×18 RGBA` | **手机原生** | `126b_dlg_ready.png` `@(629,687)` | `dialogue_detector.cpp:33,332` | `(615,682,50,36)` / 1.0× Sq≥0.91 & CC≥0.72 | 实心掩膜 `opaque=0.717`（零背景渗透，合成黑/白/绿/沙均 `1.0000`）；与 `gold` 为同一呼吸泪滴双极值，独立帧 `126e` `1.0000/0.9999`，194 负样本 **0 误报** |
| `dialogue/continue_gold.png` | `23×18 RGBA` | **手机原生** | `126c_dlg_gold.png` `@(629,693)` | `dialogue_detector.cpp:33,332` | `(615,682,50,36)` / 1.0× Sq≥0.91 & CC≥0.72 | 实心掩膜 `opaque=0.717`；12 帧呼吸周期（`y=687..710`）联判 **`12/12 HIT`**（最低 **`Sq=0.9637, CC=0.9213`**），`ready0` `0.9977/0.9968`、`ready5` `1.0000/1.0000` |
| `dialogue/continue_dots.png` | `46×16 RGBA` | PC 沿用 | — | `dialogue_detector.cpp:44,280` | `(605,662,70,33)` / 1.0× Sq≥0.91 & CC≥0.75 | 普通 NPC 聊天与逐字打字态（`126a`）全程无三点波浪 `○ ○ ○`，仅剧情演出不可跳过等待态出现；C++ 已有 `dialogue_dots_geom` 几何检测兜底 |

> **手机端 `dialogue` 全量 ROI 对照（`1280×720` 实测与 `coord_mapper.cpp` / `default_anchors.json` 现状）**：
> - `bubble_body` 干净框 `(281, 468, 720, 234)`（中心 `x=640.0`，奶油底 `RGB [236, 234, 212]`），`bubble_interior (360, 535, 560, 145)` 命中良好（`0.836~0.985 >= 0.62`）。
> - **`bubble_quote`（已落地）**：实测 `(942, 495, 31, 21)`，已由旧 `(890, 512, 52, 42)` 更新为 `{Anchor::BottomCenter, 286.0, -240.0, 68.0, 50.0}`（`(926, 480, 68, 50)`，`coord_mapper.cpp:89` & `default_anchors.json:170-176`）。
> - **`dialogue_text`（已落地）**：5 帧 3 行文字并集 `(340, 536, 430, 112)`，已由旧 `(370, 540, 530, 128)`（左裁 30px、顶切 4px）扩至 `{Anchor::BottomCenter, -315.0, -200.0, 625.0, 145.0}`（`(325, 520, 625, 145)`，`coord_mapper.cpp:93` & `default_anchors.json:198-204`）。
> - `dialogue_arrow`：默认 `(615, 682, 50, 36)` 已覆盖 `12/12` 呼吸帧（`x=629..651, y=687..710`），可选上扩至 `(615, 678, 50, 40)`。
> - `dialogue_choice`：`126d_dlg_choices.png` 5 条炭黑胶囊（`x=892..1102, y=103..418`）**5/5** 落在默认 `(650, 80, 560, 500)` 内并通过 `find_choice_pills` 判定。

### 2.5 `nav/`（2 张：2 原生 — 全部替换完成）

| 相对路径 | 尺寸 / 通道 | 状态 | 来源样本 | C++ 主要调用点 | ROI / 阈值 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `nav/beacon_bullseye.png` | `32×32 RGB` | **手机原生** | `57_world_beacon.png` | `claim_vision.cpp:402`; `task_patrol_pickup.cpp:436` | `beacon_search (20,40,1240,610)` / 0.5× 粗搜+1.0× 椭圆掩膜 CC≥0.82 |
| `nav/npc_aisashani.png` | `64×64 RGB` | **手机原生（孤儿）** | `54_map.png`（底栏第 5 格 `(594,602)`） | C++ 暂未引用（待 P1 `map_session` 接入） | 与旧 PC 模板 `1.15×` 对齐相关系数 `0.958` |

### 2.6 `rhythm/`（11 张：0 原生 / 11 PC 沿用）

| 相对路径 | 尺寸 / 通道 | 状态 | C++ 主要调用点 | 补采条件 |
| :--- | :--- | :--- | :--- | :--- |
| `rhythm/banner_listen.png` | `256×46 RGBA` | PC 沿用 | `rhythm_vision.cpp:58,112` | 派对节拍演奏「仔细聆听」横幅 |
| `rhythm/banner_play.png` | `148×46 RGBA` | PC 沿用 | `rhythm_vision.cpp:61,112` | 派对节拍演奏「演奏」横幅 |
| `rhythm/host_{idle_1,idle_2,a,a_on,d,d_on,w,w_in,w_on}.png`（9 张） | `140×180 RGB` | PC 沿用 | `rhythm_vision.cpp:67-84,135` | 派对节拍演奏主持人 9 种姿态 |

---

## 3. 手机端完整 18-App + 5-Dock 实机测绘表（后台虚拟屏 `MaaFwVirtualDisplay`，`1280×720`）

> 手机机身 `x=126..591, y=12..710`；左上关闭 `X (72,62)`（框 `(53,43,54,52)`）；4 列中心 `x = 198 / 305 / 412 / 519`。**安全覆盖：17/17 安全 App + 3/3 安全 Dock 全部实采完毕**。**严禁使用 `keyevent 4`**（会杀掉 Unity 进程）。

### 3.1 18-App 网格清单

| 位置（行×列） | 图标名称 | 实测坐标（顶态 / 底态） | 实采状态 | 代表样本 | 关闭 `X` / 备注 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Row 1 Col 1 | `奇物商城` | 顶 `(198,192)` | 已实采（全 5 页） | `104_shop_main`, `112a~d` | 含新人福利/种星月卡/热卖/海哨/星果；未付费 |
| Row 1 Col 2 | `星海唤舟` | 顶 `(305,192)` | 已实采 | `105_star_voyage` | 抽卡入口，未抽卡 |
| Row 1 Col 3 | `活动中心` | 顶 `(412,192)` | 已实采（全 8 页） | `106a~c`, `113a~c` | 推荐 4 胶囊 + 发现 4 胶囊 |
| Row 1 Col 4 | `络米足迹` | 顶 `(519,192)` | 已实采 + 复核 | `23`, `27`, `125d` | 右上 `(1212,47)`；常驻/每日均无橙色 `gift_badge` |
| Row 2 Col 1 | `万象收藏` | 顶 `(198,316)` | 已实采 + 复核 | `24`, `125e` | 右上 `(1212,47)`；测试抓拍时仅见黄色「新」角标，无橙色礼盒角标 |
| Row 2 Col 2 | `穿搭` | 顶 `(305,316)` | 已实采 | `107_wardrobe` | 含首次「妆发」引导高亮 |
| Row 2 Col 3 | `友呼` | 顶 `(412,316)` | 已实采（全 2 页） | `114`, `114b` | 星空过客 / 星空好友（无红绿拨号钮） |
| Row 2 Col 4 | `星湾` | 顶 `(519,316)` | 已实采 | `115_stellar_bay` | 对应右上 HUD `(1060,51)` |
| Row 3 Col 1 | `问田` | 顶 `(198,445)` / 底 `(198,266)` | 已实采 | `116_farming_app` | 奶油底负样本 |
| Row 3 Col 2 | `星订单` | 顶 `(305,445)` / 底 `(305,266)` | 已实采 | `117_star_express` | 点 `(1210,48)` **直接退回大世界** |
| Row 3 Col 3 | `备忘录` | 顶 `(412,445)` / 底 `(412,266)` | 已实采 | `118_memo` | — |
| Row 3 Col 4 | `小栖地` | 顶 `(519,445)` / 底 `(519,266)` | 已实采 | `119_habitat` | 点 `(1210,48)` **直接退回大世界** |
| Row 4 Col 1 | `创想卡集` | 底 `(198,392)` | 已实采 | `120_diy_handbook` | 奶油底负样本 |
| Row 4 Col 2 | `地图` | 底 `(305,392)`（中段 `(282,570)`） | 已实采 | `54/55/60b/60c/62` | 展开过渡 >1.2s，建议等 `2.0s` |
| Row 4 Col 3 | `生活指南` | 底 `(412,392)` | 已实采 | `121_life_guide` | 奶油底负样本 |
| Row 4 Col 4 | `相机` | 底 `(519,392)` | 已实采 | `122_camera` | 首次引导需先点左侧镜头栏 `(80,362)`，再点 `X (1230,44)` 退出 |
| Row 5 Col 1 | `相册` | 底 `(198,516)` | 已实采 | `123_album` | — |
| Row 5 Col 2 | `脱离` | 底 `(305,516)` | **禁止点击** | — | 强制脱离卡死传送，避免破坏当前位置 |

### 3.2 底部 5-Dock 清单（`(158,612,400,83)`）

| 槽位 | 图标名称 | 中心坐标 | 实采状态 | 代表样本 | 备注 |
| :---: | :--- | :--- | :--- | :--- | :--- |
| 1 | `设置` | `(200,650)` | 已实采（全 5 子页） | `03`, `04`, `125a`, `125a2`, `125b`, `125c` | 左竖栏 `x=70`：`控制(157)/画面(231)/声音(300)/语言(369)/账号(436)`；关闭 `X (1212,46)` |
| 2 | `公告` | `(278,650)` | 已实采（全 2 页） | `124`, `124b` | 关闭 `X (1090,95)` |
| 3 | `客服` | `(358,650)` | 跳过 | — | 外链 WebView，无需采集 |
| 4 | `邮件` | `(436,650)` | 已实采 | `21_mail` | 飞件箱；关闭 `X (1212,46)` |
| 5 | `切换/登出` | `(518,650)` | **严禁点击** | — | 避免清除登录态 |

### 3.3 关键系统核实与对照

- **「设置 → 画面」全量 13 项（`125a` + `125a2`）**：以「着色器质量」首尾衔接，依次为 `图像质量` / `渲染精度` / `抗锯齿` / `锐化` / `阴影质量` / `特效质量` / `着色器质量` / `贴图质量` / `街市最大同屏人数(10)` / `星球最大同屏人数(8)` / `泛光(关)` / `后期效果` / `UI缩进(0.0)`；**当前 Android 版本无独立「帧率」选项**。
- **「种星月卡」与全局刷新时钟**：
  - 测试抓拍（`112a_shop_tab2_card.png`）环境尚未开通月卡（¥18/30日：立刻得 180 星果、每日领 40 露芽、最多累积 3 天），故月卡每日领奖弹窗暂无法触发。
  - 全局日常刷新时钟为 **06:00 AM**（`DAILY_RESET_HOUR = 6`，日内刷新 `(0, 6, 10, 16, 18, 22)`，非 04:00 AM；见只读参照 `architect9331/MaaPetit` 的 `agent/daily/catalog.py:17-18`）。
- **PC 端实拍来电浮窗对照**：手机端「友呼」（`114` / `114b`）平时无红绿接听/挂断拨号钮；对照 `MaaPetit` PC 端来电浮窗草坡参考样本（`1280×720`），已完成红绿连通域基准分析并落地至 C++ `detect_incoming_call_popup` 与离线探针 `detect_incoming_call`（`0/199` 移动端负样本误报）。
- **仍缺时间 / 事件门控项清单（20 张 PC 沿用模板 + 动态弹窗）**：
  1. `ui/gift_badge.png`（1）：需足迹/万象出现可领橙色礼盒角标。
  2. `exploration/food_{empty,zero_mask,no_stamina}.png`（3）：需在体力归零并清空快捷食物槽时补采。
  3. `exploration/cook_{skip_icon,reward_title,reward_continue,showcase_leaves}.png`（4）：需在灶台开火烹饪消耗食材。
  4. `dialogue/continue_dots.png`（1）：需进入含不可跳过动画/转身等待的剧情对话。
  5. `rhythm/{banner_listen,banner_play,host_*.png}`（11）：需触发限时派对节拍演奏活动。
  6. 动态事件弹窗：种星月卡每日领取弹窗（需开通月卡后采集）、06:00 跨日刷新弹窗、手机端实拍 NPC 来电浮窗。

---

## 4. 地图与寻路架构对比（`MaaPetit` vs `PetitMeow`）

| 子模块 | `MaaPetit`（PC 只读基准） | `PetitMeow`（Android C++ 现状） | 状态 |
| :--- | :--- | :--- | :--- |
| **大地图定位 (`map_player_loc`)** | `MapViewSession` 开关图、海岸进度、`detect_map_player_arrow` 橙色三角、4 向扫图、`IslandPanoramaCache`、`CoastDeadReckoner`、240s 死路记忆 | **v0.3 M2 已落地核心引擎**（`agent/src/nav/` 6 模块）：`H_rect` 梯形校正 + 蛇形拼接 `IslandPanoramaCache`、`PoseEstimator2D`、`ClassicalVoxelObjectDetector`、连通分量 2-opt TSP + 加权 A*，驱动 `PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting`；旧巡钓/赶海任务待 M4 迁移 | **M2 已落地（旧任务待 M4 迁移）** |
| **小地图 / 朝向** | 游戏无角落小地图，靠大地图箭头 + 信标 | 游戏本身无小地图；**v0.3 M3 已落地客户端双模实时小地图**（应用内 `LiveMinimapCard` / `IslandMapEditorScreen` + 虚拟屏 `FloatingMinimapController` 透明悬浮窗，硬守卫 `(shizuku\|root) && activeVirtualDisplayId > 0`） | **M3 已落地** |
| **任务追踪信标 (`beacon_bullseye`)** | `start_map_tracking` 开图点亮 + `BeaconNavigator` + `SPRINT_GLOW_ROI` 金边闭环 + 海侧 `flank` | 已移植 `BeaconDetector` + `run_auto_navigate`；开图点亮、冲刺发光校验与海侧避障待 M4 接入全景定位 | 简化（待 M4） |
| **NPC 头像定位 / 河道跳转** | `map_session.py` (`npc_aisashani`) + `map_river_nav.py` | 已有手机原生 `npc_aisashani.png`（孤儿），待 M4 迁移接入 `IslandPanoramaCache` | **待 M4** |
| **手机端大地图入口与实测坐标** | PC `M` 键 | 左上手机 `(62,34)` → 第 4 行第 2 列地图 `(282,570)`（展开过渡 >1.2s，建议等 `2.0s`）；页签「友邻 `(152,497)` / 设施 `(302,497)` / 房屋 `(448,497)`」；设施 #2「港口一级」码头 `(242,602)`（仅居中定位，无传送）；NPC 卡片「寻找」`(1101,499)`（点击后自动退回手机菜单）；关闭 `X` `(1212,46)` | **已完成手机端测绘** |
| **摇杆移动 / 跳跃 / 跑速标定** | Win32 `WASD` + `Shift` + `Space` | `VirtualJoystick`（3 槽位 + 单指无障碍降级）；实测全推摇杆画面步速约 **`~360 px/s`**，最低缩放地图跑速约 **`~40–45 地图 px/s`**（M2 新增岛屿安全射线自动标定 `calibration.json`）；跳跃钮实测 **`(992,411)`**（`136×136`） | **已修复 + M2 自动标定** |
| **视角拖拽与钓鱼瞄准** | 鼠标相对移动 | 安全拖拽起点迁至 **`(660,290)`**（单段 `|dx|<=220, |dy|<=130`，实测灵敏度约 **`~5.0 px/deg`**）；钓鱼蓄力改为单指浮标摇杆（`~4.4 px/px`，下滑 `(1136,661)` 取消） | **已落地** |
| **卡死脱困与巡钓状态机** | 光流 + ORB 里程计 + 遮阳伞折返 + 桥钓 `BazaarBridgeLocalizer` IPM+SIFT | 海岸/河道保留单尺度光流与 5 季节分割；桥钓仍为开环定时移动（待 M4 迁移至 `PoseEstimator2D` 闭环） | 简化（待 M4 闭环） |
| **赶海拾取 / 赶海钳 / 捕虫** | 赶海主动趋近 `detect_beach_collectibles`；钳/虫原地被动 | **v0.3 M1 已修复 `detect_beach_collectibles`（`66a_coral_near` `0→3`，128 张非海滩负样本 `0 FP`）**；炭棕胶囊自动 F 采集与 `0.42s` 长按松手挥钳/挥网已落地；捕虫主动巡逻待 M4 迁移 | **M1 已修复（捕虫待 M4）** |
| **语义分割 / 多类检测模型** | `fish_n_640.onnx` + `coastal_seg.onnx` | `fish_n_640.onnx`（M1 新增 HUD 预遮罩与 `InferenceEp`）；海岸分割为纯 CV；多类 ONNX 检测/分割规划在 M5 | 缺 `coastal_seg.onnx`（M5） |

## 5. 分阶段演进路线

- **P0 / P0.5（`v0.2` 已落地）**：单指浮标瞄准与下滑取消；`ensure_rod_equipped` 展开帧差护栏（防误触「星湾」）；`bite_icon` 手机原生 + `(1136,546)` 外圈金环双保险；赶海钳/捕虫网 `0.42s` 长按松手 + 同框互判；手机端炭棕交互胶囊快速检测 + OCR 放行；`camera_drag_center (660,290)`、`jump_button (992,411)`、摇杆遮罩 `(x<=390, y>=405)`；`dialogue/{bubble_quote,continue_cream,continue_gold}.png` 原生替换（**`17/37`**, `45.9%`）；同步修正 `bubble_quote (926,480,68,50)` 与 `dialogue_text (325,520,625,145)` ROI；落地 `detect_incoming_call` 探针与自动挂断。
- **`v0.3` M1（已落地 — 视觉热路径与基准）**：`image_match.cpp` 整数 SAT + 零漂移方差 + ARMv8-A NEON + `2×` 金字塔；`ThermalPolicy` 提频至 `WaitBite 18 FPS / Reel 26 FPS`（降频 `9 / 13 FPS`）；`WaitBite` `<2,000 px` 门卫与 `Reel` `±96×±64` 动态跟踪窗；`fish_n_640.onnx` HUD 预遮罩 + `InferenceEp`；**修复 `detect_beach_collectibles`（`66a_coral_near` `0→3`，128 张非海滩负样本 `0 FP`）**；新增离线 `scripts/vision_benchmark.py`（`0 FP` 硬门禁）。
- **`v0.3` M2（已落地 — C++20 建图与自动砍树引擎）**：落地 `H_rect` 梯形校正、`IslandPanoramaCache`、`PoseEstimator2D`、`ClassicalVoxelObjectDetector`、连通分量 2-opt TSP + 加权 A*，`--probe nav_detect`（第 7 个离线探针操作），以及 `PetitIslandMapInit` / `PetitIslandMapUpdate` / `PetitAutoWoodcutting` 3 项任务（`nav_map.json`）。
- **`v0.3` M3（已落地 — 双模小地图、编辑器与工具链）**：应用内交互地图编辑器 `IslandMapEditorScreen`（白名单 `include_zones` / 黑名单 `exclude_zones` / 30 步撤销 / SAF `.zip` / `revision++` 热重载）+ `LiveMinimapCard`、虚拟屏 `FloatingMinimapController` 透明悬浮小地图、单帧四角自动校准 `AutoCornerCalibrator`、3 个 MCP 地图工具（总计 51 工具）。
- **M4（下一步 — 存量任务迁移）**：将海岸/河道/绕桥钓鱼、定时赶海、捕虫微巡逻与 NPC 寻路（接入原生 `npc_aisashani.png`、冲刺金边闭环与海侧 `flank`）迁移至 `IslandPanoramaCache` + `PoseEstimator2D`。
- **M5（远期 — 多类 ONNX 与门控模板）**：微调并轻量化多类别 ONNX 检测模型（含可选 `coastal_seg.onnx` 评估），择机补采剩余 **20/37** 张时间/事件门控手机原生模板（`continue_dots.png`、`gift_badge.png`、`food_*`、`cook_*`、`rhythm/*`）。
