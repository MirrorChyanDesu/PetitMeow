# GitHub Actions CI / CD Workflows

[简体中文](../../zh/dev/ci-workflows.md) · **English** | [Home](../../../README.en.md) · [User Manual](../user/manual.md) · [Changelog](../../../CHANGELOG.en.md) · [Build Guide](../../../BUILDING.en.md)

## 1. Workflow Overview

| File | Trigger | Core Responsibilities | Permissions / Secrets |
| :--- | :--- | :--- | :--- |
| [`_build-and-check.yml`](../../../.github/workflows/_build-and-check.yml) | Reusable workflow (`workflow_call`) | Runs i18n/BOM/resource-pack validation, C++20 `ctest`, NDK 29 `arm64-v8a` `libpetit_agent.so` (enforces 16KB `0x4000` page-alignment check), `:app:testDebugUnitTest`, `:app:assembleRelease` + `:app:verifyReleaseR8Keeps`, standalone resource packs, and `SHA256SUMS.txt` | `contents: read`; secrets passed explicitly by callers |
| [`ci.yml`](../../../.github/workflows/ci.yml) | `push` to `main` / manual dispatch | Runs the full check suite, builds the `arm64-v8a` Release APK and resource packs, uploads artifacts (14-day retention); if `HEAD` has new commits since the last release, **publishes a GitHub Pre-release with zero rebuild** as `v<base>-preview.<YYYYMMDD>.<commitCount>` (idempotent update with `<!-- petitmeow-commit: <sha> -->`) | Check/build: `contents: read`; publish job only: `contents: write`; inherits optional signing secrets |
| [`pr-check.yml`](../../../.github/workflows/pr-check.yml) | `pull_request` targeting `main` | Pauses at **`approval-gate` (`environment: pr-approval`) awaiting maintainer approval** (active on this repository); after approval, runs static checks, C++/JVM unit tests, and trial APK build (7-day retention) | Strictly `contents: read`, **never receives any secrets**, `pull_request_target` forbidden |
| [`nightly-preview.yml`](../../../.github/workflows/nightly-preview.yml) | Daily **19:00 UTC (03:00 CST / UTC+8)** / manual dispatch (`force` / `dry_run`) | Calls [`scripts/ci_preview_version.py`](../../../scripts/ci_preview_version.py) to compare `main` `HEAD` against the `<!-- petitmeow-commit: <sha> -->` marker of the last non-draft release (stable or preview); **skips within 5 seconds if `ci.yml` already published or there are no new commits**, otherwise builds and publishes a fallback SemVer 2.0.0 Pre-release | Check/build: `contents: read`; publish job only: `contents: write` |
| [`release.yml`](../../../.github/workflows/release.yml) | Push of `v*` tag (excluding preview tags) / manual dispatch | Publishes stable, `alpha`, `beta`, or `rc` releases; **stable releases require `ANDROID_KEYSTORE_*` secrets by default** | Publish job only: `contents: write` |

> **Tip**: GitHub automatically suspends `schedule` workflows on public repositories after 60 consecutive days without commits. Click **Enable workflow** on the Actions tab to re-enable it.

## 2. PR Manual Approval Gate (Active / Self-Host Setup Reference)

> **Current status**: The **`pr-approval` environment gate is already active** on `huanxin886/PetitMeow`. The two-layer setup below is kept for maintenance audits or initial setup when deploying on a fork (free on public repositories).

To ensure **every PR (including external forks and repeat contributors) requires maintainer approval before running checks**, enable both layers:

1. **Create protected Environment `pr-approval` with Required Reviewer (`huanxin886`)**
   - Web UI: `Settings → Environments → New environment`, name it `pr-approval` → check **Required reviewers** → add `huanxin886` → save.
   - Or configure via `gh` CLI:
     ```bash
     USER_ID=$(gh api user --jq .id)
     gh api -X PUT repos/huanxin886/PetitMeow/environments/pr-approval \
       --input - <<EOF
     {
       "reviewers": [{"type": "User", "id": ${USER_ID}}]
     }
     EOF
     ```
2. **Tighten external fork PR approval policy (prevents a malicious fork from editing `.github/workflows/pr-check.yml` to strip `environment`)**
   - Web UI: `Settings → Actions → General → Fork pull request workflows from outside collaborators` → select **Require approval for all outside collaborators**.
   - Or configure via `gh` CLI:
     ```bash
     gh api -X PUT repos/huanxin886/PetitMeow/actions/permissions/fork-pr-contributor-approval \
       -f approval_policy=all_external_contributors
     ```

## 3. Configure Release Signing Secrets (Optional, Recommended)

Add the following 4 repository secrets under `Settings → Secrets and variables → Actions`:

| Secret Name | Description |
| :--- | :--- |
| `ANDROID_KEYSTORE_BASE64` | Single-line Base64-encoded `.jks` / `.keystore` signing file (no line breaks) |
| `ANDROID_KEYSTORE_PASSWORD` | Keystore password |
| `ANDROID_KEY_ALIAS` | Key alias |
| `ANDROID_KEY_PASSWORD` | Key password |

- **When unconfigured**: `ci.yml`, `pr-check.yml`, and `nightly-preview.yml` automatically generate an **ephemeral test keystore** via `keytool` and highlight this in the Release Notes (uninstall the old package before switching across different signatures). Stable builds in `release.yml` **fail fast and block release**.
- **In-app updater compatibility**: Preview version strings (`v0.2.3-preview.<YYYYMMDD>.<commitCount>`) strictly follow SemVer 2.0.0, and APKs are named `PetitMeow-<version>-arm64-v8a.apk` to match `GitHubUpdate.kt` / `UpdateVersion.kt` automatically (the `<!-- downloads:start --> ... <!-- downloads:end -->` download table is stripped cleanly inside the in-app update dialog). The first stable tag must be `>= v0.2.3`.
