## 变更摘要 / Summary

<!-- 请简述本次 PR 解决的问题、核心改动及设计取舍。/ Briefly describe what this PR solves, key changes, and design trade-offs. -->

- 关联 Issue / Related Issue: <!-- e.g. Closes #123 或 无 / None -->

> **CI 提示 / CI Notice**：本仓库所有 PR 检查（`pr-check.yml`）默认停在 `approval-gate`（`pr-approval` 环境），需维护者人工批准后才会运行自动化测试与试构建。PR 工作流严禁读取任何仓库 Secrets。

---

## 变更类型 / Change Type

- [ ] `feat`: 新功能 / New feature
- [ ] `fix`: Bug 修复 / Bug fix
- [ ] `perf`: 性能或帧率优化 / Performance or FPS improvement
- [ ] `refactor`: 重构（无行为变更）/ Refactoring (no functional change)
- [ ] `docs`: 文档或双语翻译 / Documentation or localization
- [ ] `test`: 测试用例 / Tests
- [ ] `ci`: CI / 构建脚本 / CI or build workflow
- [ ] `chore`: 杂项维护 / Maintenance

## 影响范围 / Scope

- [ ] `app/` & `modules/`（Kotlin / Jetpack Compose / Android 后端与内部子模块）
- [ ] `agent/`（自包含 C++20 Native Agent / `--probe`）
- [ ] `resource/`（MAA PI V2 `interface.json` / 模板 / 模型 / 锚点）
- [ ] `capability/` / `mcp/` / `ai/`（能力内核 / 本地 MCP / BYOK AI）
- [ ] `docs/` & `README` / `CHANGELOG` / `BUILDING`（中英对照文档）
- [ ] `scripts/` / `.github/`（构建、校验、MCP 代理与工作流）

---

## 验证结果 / Verification

<!-- 如实勾选已执行的检查，未执行的请保持未勾选并在下方注明原因，切勿省略或伪造结果。/ Check only what you actually ran; list unexecuted checks honestly below. -->

- [ ] `python scripts/check_i18n_strings.py`（中英字符串与中文字面量白名单）
- [ ] `python -m unittest scripts/test_ci_preview_version.py scripts/mcp/test_petitmeow_mcp_proxy.py scripts/test_vision_benchmark.py`
- [ ] `pwsh -NoProfile -File scripts/build-resource-pack.ps1 -VerifyOnly`（完整版 + `-NoModels` 精简版）
- [ ] `pwsh -NoProfile -File scripts/build-agent.ps1 -HostOnly`（C++20 `ctest`）
- [ ] `pwsh -NoProfile -File scripts/build-agent.ps1`（NDK 29 `arm64-v8a` `libpetit_agent.so`，`PT_LOAD` `0x4000` 16KB 页对齐）
- [ ] `./gradlew :app:testDebugUnitTest`
- [ ] `./gradlew :app:assembleRelease :app:verifyReleaseR8Keeps`
- [ ] 真机 / 后台虚拟屏实测（机型与 Android 版本：<!-- e.g. Android 16, 720P VD -->）

**未执行项与原因 / Unexecuted Checks & Notes**：
- <!-- e.g. 仅修改文档，未运行 Gradle / NDK 编译 -->

---

## 截图或录屏（可选）/ Screenshots (Optional)

<!-- 涉及界面改动建议附亮/暗主题对比截图；**务必遮黑游戏右下角 UID、昵称与岛名！** / For UI changes, light/dark screenshots are helpful. **Mask any in-game UID, nicknames, and island names!** -->

---

## 安全、隐私与规范清单 / Safety, Privacy & Quality Checklist

- [ ] **纯视觉与外部触控 / Pure Vision & Touch**：无进程内存读写、注入或网络封包修改；无自动付费/抽卡/登出操作。
- [ ] **隐私与密钥 / Privacy & Secrets**：未提交任何密钥、令牌、API Key、真实玩家 UID、个人绝对路径或未脱敏游戏截图；敏感配置已排除出云备份与换机迁移。
- [ ] **零静默联网 / No Silent Network Calls**：未新增默认开启的遥测或未登记外链（`interface.json` 严格遵守 URL 白名单；遥测主开关 `telemetryEnabled` 与二次截图开关 `telemetryAttachScreenshots` 均保持默认关闭）。
- [ ] **编码与换行 / Encoding & EOL**：所有修改文本文件均为 **UTF-8 无 BOM**；hash 校验文件与 Markdown 保持 LF；Windows 脚本仅使用 `pwsh`（PowerShell 7+）。
- [ ] **中英双语同步 / Bilingual Parity**：`app/` 新增界面文案已同步 `values/` 与 `values-en/`（无未登记硬编码中文）；面向用户的文档已同步中英对照（根目录 `*.md` / `*.en.md`，`docs/zh/...` 与 `docs/en/...`）。
- [ ] **许可与三副本一致 / Licensing**：如变更模型或第三方依赖，已同步更新 `resource/manifest.json` SHA-256 及三副本 LF `THIRD_PARTY_NOTICES.md`；提交内容兼容 `AGPL-3.0-only`。
- [ ] **更新日志 / Changelog**：如为用户可见变更，已在 `CHANGELOG.md` 与 `CHANGELOG.en.md` 顶部 `[待发布]` / `[Unreleased]` 补充条目。
- [ ] **提交签名 / Signed Commits**（推荐）：提交已附 GPG 签名（`git commit -S`）。
