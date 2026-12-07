# 第三方组件与上游许可声明（THIRD_PARTY_NOTICES）

**PetitMeow（星布喵）** 是独立开源项目，整体源码采用 **[AGPL-3.0-only](LICENSE)** 许可发布。本项目与 **Aliothmoon**（`MaaFwApp`）、**architect9331**（`MaaPetit`）、**mywen35-beep**（`XXB`）及游戏版权方均无隶属或官方合作关系。

第三方代码、图像模板、数据清单与模型文件各自保留原作者的版权与原始许可。以下清单基于当前仓库实测文件整理，不替代对应许可证全文。

---

## 1. 上游与核心依赖组件

| 组件 | 上游仓库 / 版本 | 许可证 | 许可文件 | 用途说明 |
| :--- | :--- | :--- | :--- | :--- |
| **MaaFwApp** | [Aliothmoon/MaaFwApp](https://github.com/Aliothmoon/MaaFwApp) | `AGPL-3.0-only` | [LICENSE](LICENSE) · [licenses/MaaFwApp-AGPL-3.0.txt](licenses/MaaFwApp-AGPL-3.0.txt) | Android 宿主客户端基础框架（本项目在此基础上独立二开：默认关闭遥测与截图上报且全量本地脱敏、新增无障碍后端、三层资源覆写、实机校准与温控守卫） |
| **MaaPetit** | [architect9331/MaaPetit](https://github.com/architect9331/MaaPetit) | `AGPL-3.0-only` | [LICENSE](LICENSE) | 进服启动状态机、日常领奖、钓鱼与多光照水域分割、海岸赶海巡逻、信标寻路、常驻探索辅助（烹饪/拾取/捕虫/钳子/节拍演奏）等算法参考；37 张无键帽图像模板、默认应用图标与 `redeem_codes.json` 内置兑换码清单来源 |
| **XXB** | [mywen35-beep/XXB](https://github.com/mywen35-beep/XXB)（2026-12-05 `main` 分支） | `GPL-3.0-only` / 模型导出元数据标注 `Ultralytics AGPL-3.0` | [LICENSE](LICENSE) | 咬钩图标模板（`bite_icon.png`）、鱼线变红防断线思路，以及可选鱼影检测模型 `fish_n_640.onnx`（与本项目 AGPL-3.0-only 第 13 条兼容；模型缺失时自动降级） |
| **MaaFramework** | [MaaXYZ/MaaFramework](https://github.com/MaaXYZ/MaaFramework) `v5.16.1`（`arm64-v8a`） | `LGPL-3.0-only` | [licenses/MaaFramework-LGPL-3.0.md](licenses/MaaFramework-LGPL-3.0.md) | 图像识别与自动化核心运行时、Native Controller、Custom Controller、AgentServer 与内置 OCR / ONNX 推理 |
| **MaaCommonAssets** | [MaaXYZ/MaaCommonAssets](https://github.com/MaaXYZ/MaaCommonAssets/tree/dabcd4681ac990dc4361de26416d986abd80e4aa/OCR/ppocr_v6/small)（`dabcd4681ac990dc4361de26416d986abd80e4aa`） | `MIT` | [licenses/MaaCommonAssets-MIT.txt](licenses/MaaCommonAssets-MIT.txt) | 预打包 `PP-OCRv6 small` ONNX 模型与字典分发 |
| **PaddleOCR** | [PaddlePaddle/PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR) | `Apache-2.0` | [licenses/PaddleOCR-Apache-2.0.txt](licenses/PaddleOCR-Apache-2.0.txt) | `PP-OCRv6 small` 模型上游权重与词典来源 |
| **sentry-android-core** | [getsentry/sentry-java](https://github.com/getsentry/sentry-java) `8.58.0` | `MIT` | [licenses/Sentry-MIT.txt](licenses/Sentry-MIT.txt) | 可选匿名崩溃与脱敏失败诊断上报 SDK（默认关闭 opt-in，禁用 `auto-init`，默认零截图与零附件；仅在额外单独开启二级故障截图开关后附带最多 1 张涂黑右下角 UID 且 `<= 250 KiB` 的 JPEG，兼容自建 GlitchTip；与 `AGPL-3.0-only` 兼容） |

> 注：上游 `MaaPetit` 桌面客户端使用的 `MistEO/MXU` **未被** PetitMeow 引入，因此本仓库未复制 `MXU-AGPL-3.0.txt`。

---

## 2. 模型、数据清单与图标实测校验值（SHA-256）

以下路径均相对仓库 `resource/`（即解包后的 `<piRoot>` 根目录）：

| 路径（相对 `<piRoot>`） | 角色 | 是否必需 | 体积（Bytes） | SHA-256（小写） | 来源与许可 |
| :--- | :--- | :---: | ---: | :--- | :--- |
| `resource/model/ocr/det.onnx` | PP-OCRv6 文本检测 | 是（OCR） | `9893172` | `66c0f34caaf432553710fd9973a7134d8cf924db7109310c3d2562dcc39b209d` | MaaCommonAssets (`MIT`) / PaddleOCR (`Apache-2.0`) |
| `resource/model/ocr/rec.onnx` | PP-OCRv6 文本识别 | 是（OCR） | `21146753` | `7dcf6298d77d2a6eb44c1ebeed990826ca895a9c68d955a3eace00763d052949` | MaaCommonAssets (`MIT`) / PaddleOCR (`Apache-2.0`) |
| `resource/model/ocr/keys.txt` | PP-OCRv6 字典 | 是（OCR） | `74947` | `b5f2bfe2bdd9448429e3e82b51c789775d9b42f2403d082b00662eb77e401c5d` | MaaCommonAssets (`MIT`) / PaddleOCR (`Apache-2.0`) |
| `resource/model/detect/fishing/fish_n_640.onnx` | 鱼影检测（640×640 YOLO，`fp16-weights`） | 否（可选） | `4978850` | `5d434b9de5d5c10d2b2dc042fa358d0d2124a37d5e0f5738b5cb5bd6ac307639` | `mywen35-beep/XXB`（`GPL-3.0-only` / Ultralytics `AGPL-3.0`） |
| `resource/data/redeem_codes.json` | 内置公测兑换码清单（11 项，更新于 `2026-12-04`） | 是（兑换任务） | `235` | `d5548256f305be9e16d9627c19ee8bcf07a146cc7c8691050d48a96f7909a9bf` | 只读复制自 `architect9331/MaaPetit` `resource/data/redeem_codes.json`（`AGPL-3.0-only`，仅本地离线读取） |
| `resource/icon.png` | 默认应用与 PI 图标 | 否 | `524219` | `480bf808781592c2b163c92c4f7e30329267893f9235fb36829ca1ec2a4985ee` | 复用自 `architect9331/MaaPetit` `resource/icon.png`（保留原作者及相关权利人权益） |

---

## 3. 图像模板来源与剔除清单

### 3.1 已复用的 37 张无 PC 键帽模板

以下 **37 张** 模板只读复制自 `architect9331/MaaPetit` 的 `resource/image/`（其中 `fishing/bite_icon.png` 上游源自 `mywen35-beep/XXB` 并按 `1280×720` 等比缩放），均不含 PC 键盘键帽图案，仅用于界面图像识别：

- **`dialogue/`（4 张）**：`bubble_quote.png`、`continue_cream.png`、`continue_dots.png`、`continue_gold.png`
- **`exploration/`（10 张）**：`bug_catch_icon.png`、`cook_reward_continue.png`、`cook_reward_title.png`、`cook_showcase_leaves.png`、`cook_skip_icon.png`、`food_empty.png`、`food_no_stamina.png`、`food_zero_mask.png`、`pickup_text.png`、`tongs_catch_icon.png`
- **`fishing/`（5 张）**：`bite_icon.png`、`cast_bobber_hit.png`、`cast_bobber_miss.png`、`rod_action_icon.png`、`wheel_rod_icon.png`
- **`nav/`（2 张）**：`beacon_bullseye.png`、`npc_aisashani.png`
- **`rhythm/`（11 张）**：`banner_listen.png`、`banner_play.png`、`host_a.png`、`host_a_on.png`、`host_d.png`、`host_d_on.png`、`host_idle_1.png`、`host_idle_2.png`、`host_w.png`、`host_w_in.png`、`host_w_on.png`
- **`ui/`（5 张）**：`close_x.png`、`gift_badge.png`、`phone_mail.png`、`phone_settings.png`、`settings_account.png`

### 3.2 严格排除的文件（5 个）

Android 端不存在 PC 键盘键帽提示，以下 **4 张含 PC 键帽的模板** 与 **1 个无效占位文件** 已被排除，且在打包脚本 `scripts/build-resource-pack.ps1` 中强制拦截：

- `fishing/tool_tab.png`（含 `Tab` 键帽）
- `exploration/food_z_key.png`（含 `[Z]` 键帽）
- `exploration/interact_f.png`（含 `[F]` 键帽）
- `exploration/cook_skip_esc.png`（含 `[Esc]` 键帽）
- `empty.png`（1 字节无效占位文件）

---

## 4. 游戏素材与商标声明

《星布谷地》（*Petit Planet*）的名称、界面截图、图标及相关美术资源的知识产权归其各自权利人所有。本仓库包含的局部识别模板与公开公测兑换码清单仅用于合法的个人辅助图像匹配与离线便利输入，不构成对任何游戏资产的权利主张。如涉及权利异议，请通过仓库 Issues 联系处理。
