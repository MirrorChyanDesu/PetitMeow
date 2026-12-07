# GitHub Actions CI / CD 工作流说明

**简体中文** · [English](../../en/dev/ci-workflows.md) | [返回首页](../../../README.md) · [用户手册](../user/manual.md) · [更新日志](../../../CHANGELOG.md) · [构建指南](../../../BUILDING.md)

## 1. 工作流总览

| 文件 | 触发条件 | 核心职责 | 权限 / 密钥 |
| :--- | :--- | :--- | :--- |
| [`_build-and-check.yml`](../../../.github/workflows/_build-and-check.yml) | 复用工作流 (`workflow_call`) | 统一执行 i18n/BOM/资源包校验、C++20 `ctest`、NDK 29 `arm64-v8a` `libpetit_agent.so`（强制 16KB `0x4000` 对齐校验）、`:app:testDebugUnitTest`、`:app:assembleRelease` + `:app:verifyReleaseR8Keeps`、独立资源包与 `SHA256SUMS.txt` | `contents: read`；密钥按调用方显式透传 |
| [`ci.yml`](../../../.github/workflows/ci.yml) | `push` 到 `main` / 手动触发 | 自动运行全套校验、构建 `arm64-v8a` Release APK 与资源包并上传 Artifact（保留 14 天）；若 `HEAD` 相对上次发布有新提交，**零重复编译自动发布 GitHub Pre-release** `v<base>-preview.<YYYYMMDD>.<commitCount>`（幂等更新，并写入 `<!-- petitmeow-commit: <sha> -->`） | 检查与构建 `contents: read`；仅发布作业 `contents: write`；继承可选签名 Secrets |
| [`pr-check.yml`](../../../.github/workflows/pr-check.yml) | 指向 `main` 的 `pull_request` | 先停在 **`approval-gate`（`environment: pr-approval`）等待仓库所有者批准**（当前仓库已启用），批准后才执行静态校验、C++/JVM 单测与试构建（保留 7 天） | 严格 `contents: read`，**绝不传入任何 Secrets**，禁用 `pull_request_target` |
| [`nightly-preview.yml`](../../../.github/workflows/nightly-preview.yml) | 每日 **UTC 19:00（北京时间 03:00）** / 手动触发（`force` / `dry_run`） | 调用 [`scripts/ci_preview_version.py`](../../../scripts/ci_preview_version.py) 比对 `main` `HEAD` 与上次非草稿发布（正式版或预览版）的 `<!-- petitmeow-commit: <sha> -->`；**若 `ci.yml` 已发布或无新提交则 5 秒内直接跳过**，否则兜底构建并发布 SemVer 2.0.0 Pre-release | 检查与构建 `contents: read`；仅发布作业 `contents: write` |
| [`release.yml`](../../../.github/workflows/release.yml) | 推送 `v*` Tag（排除预览版 Tag）/ 手动触发 | 正式版 / `alpha` / `beta` / `rc` 发版；**正式版默认强制要求配置 `ANDROID_KEYSTORE_*` Secrets** | 仅发布作业 `contents: write` |

> **提示**：公开仓库连续 60 天无任何提交活动时，GitHub 会自动暂停 `schedule` 定时工作流，在 Actions 页面点击「Enable workflow」即可恢复。

## 2. PR 人工审批门禁（已启用 / 自建配置参考）

> **当前状态**：`huanxin886/PetitMeow` 仓库已启用 **`pr-approval` 审批门禁**；以下两层保护步骤保留供维护核查或 Fork 自建仓库时首次配置（公开仓库免费支持）。

为确保 **所有 PR（包括外部 Fork 与同仓/老贡献者 PR）都必须经维护者批准才能运行检查**，需同时开启以下两层保护：

1. **创建受保护 Environment `pr-approval` 并指定 Required Reviewer（`huanxin886`）**
   - 网页路径：`Settings → Environments → New environment` 命名为 `pr-approval` → 勾选 **Required reviewers** → 添加 `huanxin886` → 保存。
   - 或使用 `gh` CLI 一键配置：
     ```bash
     USER_ID=$(gh api user --jq .id)
     gh api -X PUT repos/huanxin886/PetitMeow/environments/pr-approval \
       --input - <<EOF
     {
       "reviewers": [{"type": "User", "id": ${USER_ID}}]
     }
     EOF
     ```
2. **收紧外部 Fork PR 审批策略（防止恶意 Fork 修改 `.github/workflows/pr-check.yml` 绕过 `environment`）**
   - 网页路径：`Settings → Actions → General → Fork pull request workflows from outside collaborators` → 选择 **Require approval for all outside collaborators**。
   - 或使用 `gh` CLI 一键配置：
     ```bash
     gh api -X PUT repos/huanxin886/PetitMeow/actions/permissions/fork-pr-contributor-approval \
       -f approval_policy=all_external_contributors
     ```

## 3. 配置 Release 签名 Secrets（可选，推荐）

在 `Settings → Secrets and variables → Actions` 新增以下 4 个 Repository Secrets：

| Secret 名称 | 说明 |
| :--- | :--- |
| `ANDROID_KEYSTORE_BASE64` | 签名 `.jks` / `.keystore` 文件的 Base64 编码（单行无换行） |
| `ANDROID_KEYSTORE_PASSWORD` | Keystore 密码 |
| `ANDROID_KEY_ALIAS` | Key 别名 |
| `ANDROID_KEY_PASSWORD` | Key 密码 |

- **未配置时**：`ci.yml`、`pr-check.yml` 与 `nightly-preview.yml` 会自动使用 `keytool` 生成的**临时测试签名**并在 Release Notes 显著提示（跨签名覆盖安装前需先卸载旧包）；`release.yml` 正式发版则会**主动报错拦截**。
- **应用内更新兼容**：预览版版本号 `v0.2.3-preview.<YYYYMMDD>.<commitCount>` 严格符合 SemVer 2.0.0，且 APK 命名为 `PetitMeow-<version>-arm64-v8a.apk`，与 `GitHubUpdate.kt` / `UpdateVersion.kt` 自动匹配（且 `<!-- downloads:start --> ... <!-- downloads:end -->` 下载表会在 App 更新弹窗内自动剥离）。首个正式 Tag 须 `>= v0.2.3`。
