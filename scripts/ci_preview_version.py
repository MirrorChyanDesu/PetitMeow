#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""CI 辅助工具：检查 main 距上次发布是否有新提交，并计算兼容 SemVer 2.0.0 的预览版号。

供 `.github/workflows/nightly-preview.yml` 调用，也支持本地离线单测。
- 预览版 tag 格式：`v<major>.<minor>.<patch>-preview.<YYYYMMDD>.<commit_count>`
  （若当前最新基线为 `-rc.N` 等字典序高于 `preview` 的预发布 tag，则生成
  `v<major>.<minor>.<patch>-<pre>.preview.<YYYYMMDD>.<commit_count>` 以保持严格单调递增）。
- 在 release body 中写入不可见 HTML 注释 `<!-- petitmeow-commit: <40-hex-sha> -->`，
  用于每日定时任务精确判断是否已有新提交（零误判、无更新直接跳过构建）。
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any

COMMIT_MARKER_RE = re.compile(r"<!--\s*petitmeow-commit:\s*([0-9a-fA-F]{40})\s*-->")
TAG_SEMVER_RE = re.compile(r"^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.]+))?$")
PREVIEW_TAG_RE = re.compile(r"^v?\d+\.\d+\.\d+(?:-[0-9A-Za-z.]+)?\.preview\.\d+|^v?\d+\.\d+\.\d+-preview\.\d+")
HEX_SHA_RE = re.compile(r"^[0-9a-fA-F]{40}$")
TZ_SHANGHAI = dt.timezone(dt.timedelta(hours=8))

# 仓库首次发版保底基线：高于本地已测版本 0.2.3-alpha.119，防止无上游旧 tag 时退化为 0.2.1。
MIN_BASE_VERSION = (0, 2, 3)

# 历史压平为全新孤儿初始提交后的单调递增偏移量，保证 versionCode 与预览序号严格高于已发布的 554。
# 须与 build-logic/.../GitVersion.kt 及 .github/workflows/_build-and-check.yml 保持一致。
VERSION_CODE_OFFSET = 560


def parse_semver_tuple(raw: str) -> tuple[int, int, int, str] | None:
    m = TAG_SEMVER_RE.match(raw.strip())
    if not m:
        return None
    return int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4) or ""


def is_preview_tag(tag: str) -> bool:
    return bool(PREVIEW_TAG_RE.match(tag.strip()))


def extract_commit_from_body(body: str | None) -> str | None:
    if not body:
        return None
    m = COMMIT_MARKER_RE.search(body)
    return m.group(1).lower() if m else None


def find_last_release_commit(
    releases: list[dict[str, Any]],
    resolve_tag_sha: Any = None,
) -> tuple[str | None, str | None, bool]:
    """返回最近一次非草稿发布（正式版或预览版）的 (tag_name, commit_sha, is_prerelease)。

    同时检查正式版与预览版，避免刚发完正式版且无新提交时重复打一个多余的预览版。
    """
    candidates = [r for r in releases if isinstance(r, dict) and not r.get("draft", False)]
    # GitHub Releases API 默认按 created_at/published_at 倒序，这里显式兜底排序保证确定性。
    candidates.sort(
        key=lambda r: (str(r.get("published_at") or ""), str(r.get("created_at") or "")),
        reverse=True,
    )
    for rel in candidates:
        tag = str(rel.get("tag_name") or "").strip()
        if not tag:
            continue
        is_pre = bool(rel.get("prerelease", False))
        sha = extract_commit_from_body(rel.get("body"))
        if not sha and resolve_tag_sha is not None:
            resolved = resolve_tag_sha(tag)
            if resolved and HEX_SHA_RE.match(resolved):
                sha = resolved.lower()
        if not sha:
            tc = str(rel.get("target_commitish") or "").strip()
            if HEX_SHA_RE.match(tc):
                sha = tc.lower()
        return tag, sha, is_pre
    return None, None, False


def compute_preview_version(
    *,
    latest_non_preview_tag: str | None,
    manifest_version: str | None,
    commit_count: int,
    date_yyyymmdd: str,
    existing_tags: set[str] | None = None,
    run_number: int | None = None,
) -> str:
    """计算严格合法且单调递增的 SemVer 2.0.0 预览版本号（不含前导 `v`）。"""
    if commit_count < 1:
        raise ValueError(f"commit_count must be >= 1, got {commit_count}")
    if not re.fullmatch(r"\d{8}", date_yyyymmdd):
        raise ValueError(f"date_yyyymmdd must be 8 digits, got {date_yyyymmdd!r}")

    base_core = MIN_BASE_VERSION
    pre_prefix = ""
    tv = parse_semver_tuple(latest_non_preview_tag) if latest_non_preview_tag else None
    mv = parse_semver_tuple(manifest_version) if manifest_version else None

    if tv is not None:
        t_core = (tv[0], tv[1], tv[2])
        t_pre = tv[3]
        if not t_pre:
            bumped = (t_core[0], t_core[1], t_core[2] + 1)
            if bumped > base_core:
                base_core = bumped
        else:
            if t_core >= base_core:
                base_core = t_core
                # SemVer 字典序：preview > alpha/beta，但 preview < rc/z*，
                # 若当前已在 rc 等更高预发布阶段则挂在其后保持递增。
                first_ident = t_pre.split(".")[0].lower()
                if first_ident >= "preview":
                    pre_prefix = f"{t_pre}."
        # 若 manifest.json 已提前抬升到尚未发布的更高目标版本（例如已发 v0.2.3，开发版写 0.3.0），
        # 直接瞄准 0.3.0-preview.*（不额外 +1，确保排在正式版 0.3.0 之前）。
        if mv is not None:
            m_core = (mv[0], mv[1], mv[2])
            if m_core > base_core:
                base_core = m_core
                pre_prefix = ""
    elif mv is not None:
        m_core = (mv[0], mv[1], mv[2])
        if m_core > base_core:
            base_core = m_core

    core_str = f"{base_core[0]}.{base_core[1]}.{base_core[2]}"
    # 去掉可能的前导零（虽 YYYYMMDD 与 >=1 的 commit_count 均无前导零），确保符合 SemVer 2.0.0。
    date_num = str(int(date_yyyymmdd))
    count_num = str(int(commit_count))
    version = f"{core_str}-{pre_prefix}preview.{date_num}.{count_num}"

    tags = existing_tags or set()
    if f"v{version}" in tags or version in tags:
        suffix = str(int(run_number)) if run_number and run_number > 0 else "1"
        candidate = f"{version}.{suffix}"
        extra = 1
        while f"v{candidate}" in tags or candidate in tags:
            extra += 1
            candidate = f"{version}.{suffix}.{extra}"
        version = candidate

    return version


def _git(repo: Path, *args: str, check: bool = True) -> str:
    res = subprocess.run(
        ["git", *args],
        cwd=str(repo),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if check and res.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed ({res.returncode}): {res.stderr.strip()}")
    return res.stdout.strip()


def read_manifest_version(repo: Path) -> str | None:
    mf = repo / "resource" / "manifest.json"
    if not mf.is_file():
        return None
    try:
        data = json.loads(mf.read_text(encoding="utf-8"))
        v = str(data.get("version") or "").strip()
        return v or None
    except Exception:
        return None


def find_latest_non_preview_tag(repo: Path) -> str | None:
    out = _git(
        repo,
        "describe",
        "--tags",
        "--abbrev=0",
        "--match",
        "v*",
        "--exclude",
        "v*-preview.*",
        "--exclude",
        "v*.preview.*",
        check=False,
    )
    return out if out and parse_semver_tuple(out) is not None else None


def build_changelog(repo: Path, last_sha: str | None, head_sha: str, limit: int = 60) -> tuple[str, int]:
    """生成上次发布到 HEAD 的提交清单（Markdown 列表）及总提交数。"""
    has_ancestor = False
    if last_sha and HEX_SHA_RE.match(last_sha):
        chk = subprocess.run(
            ["git", "merge-base", "--is-ancestor", last_sha, head_sha],
            cwd=str(repo),
            capture_output=True,
        )
        has_ancestor = chk.returncode == 0

    if has_ancestor and last_sha != head_sha:
        rev_range = f"{last_sha}..{head_sha}"
        total = int(_git(repo, "rev-list", "--count", "--no-merges", rev_range) or "0")
        lines = _git(
            repo,
            "log",
            "--no-merges",
            f"-n{limit}",
            "--pretty=format:- %s (`%h`)",
            rev_range,
        ).splitlines()
        if not lines:
            # 仅有 merge 提交时退回包含 merge 的日志
            total = int(_git(repo, "rev-list", "--count", rev_range) or "0")
            lines = _git(repo, "log", f"-n{limit}", "--pretty=format:- %s (`%h`)", rev_range).splitlines()
        if total > len(lines):
            lines.append(f"- ……其余 {total - len(lines)} 条提交请查看完整 Compare 对比")
        return ("\n".join(lines) if lines else "- （强制触发重建，无新增提交）"), total

    if last_sha == head_sha:
        return "- （强制触发重建，距上次发布无新增提交）", 0

    # 首次发布或历史分叉：列最近 15 条提交
    lines = _git(repo, "log", "--no-merges", "-n15", "--pretty=format:- %s (`%h`)", head_sha).splitlines()
    return ("\n".join(lines) if lines else f"- 初始预览版 (`{head_sha[:7]}`)"), len(lines)


def write_github_output(path: Path, values: dict[str, str]) -> None:
    with path.open("a", encoding="utf-8", newline="\n") as f:
        for k, v in values.items():
            if "\n" in v:
                delim = "__PETITMEOW_EOF__"
                f.write(f"{k}<<{delim}\n{v}\n{delim}\n")
            else:
                f.write(f"{k}={v}\n")


def main() -> int:
    parser = argparse.ArgumentParser(description="检查是否有新提交并计算每日预览版号")
    parser.add_argument("--repo", default=".", help="Git 仓库根目录")
    parser.add_argument("--releases-json", default="", help="GitHub Releases API JSON 文件路径（为空视为无历史发布）")
    parser.add_argument("--force", action="store_true", help="即使无新提交也强制构建")
    parser.add_argument("--dry-run", action="store_true", help="仅检查与计算，标记 should_build=false")
    parser.add_argument("--run-number", type=int, default=int(os.environ.get("GITHUB_RUN_NUMBER", "0") or "0"))
    parser.add_argument("--date", default="", help="覆盖 UTC+8 日期 YYYYMMDD（测试用）")
    parser.add_argument("--github-output", default=os.environ.get("GITHUB_OUTPUT", ""))
    parser.add_argument("--changelog-out", default="", help="将 Markdown 变更日志写入该文件")
    args = parser.parse_args()

    repo = Path(args.repo).resolve()
    head_sha = _git(repo, "rev-parse", "HEAD").lower()
    head_short = head_sha[:7]
    raw_commit_count = int(_git(repo, "rev-list", "--count", "HEAD"))
    commit_count = VERSION_CODE_OFFSET + raw_commit_count
    date_str = args.date or dt.datetime.now(TZ_SHANGHAI).strftime("%Y%m%d")

    releases: list[dict[str, Any]] = []
    if args.releases_json and Path(args.releases_json).is_file():
        raw = Path(args.releases_json).read_text(encoding="utf-8").strip()
        if raw:
            parsed = json.loads(raw)
            if isinstance(parsed, list):
                releases = parsed

    existing_tags = set(_git(repo, "tag", "--list", check=False).splitlines())
    for rel in releases:
        t = str(rel.get("tag_name") or "").strip()
        if t:
            existing_tags.add(t)

    def resolve_tag(tag: str) -> str | None:
        out = _git(repo, "rev-list", "-n", "1", f"refs/tags/{tag}", check=False)
        return out if out and HEX_SHA_RE.match(out) else None

    last_tag, last_sha, last_is_pre = find_last_release_commit(releases, resolve_tag_sha=resolve_tag)
    has_changes = (last_sha is None) or (last_sha != head_sha)
    should_build = (has_changes or args.force) and (not args.dry_run)

    latest_base_tag = find_latest_non_preview_tag(repo)
    manifest_ver = read_manifest_version(repo) or "0.2.0"
    preview_version = compute_preview_version(
        latest_non_preview_tag=latest_base_tag,
        manifest_version=manifest_ver,
        commit_count=commit_count,
        date_yyyymmdd=date_str,
        existing_tags=existing_tags,
        run_number=args.run_number,
    )
    preview_tag = f"v{preview_version}"
    changelog_md, new_commit_count = build_changelog(repo, last_sha, head_sha)

    if args.changelog_out:
        Path(args.changelog_out).write_text(changelog_md + "\n", encoding="utf-8", newline="\n")

    if not has_changes and not args.force:
        reason = f"HEAD ({head_short}) 与上次发布 {last_tag} 一致，无新提交"
    elif args.dry_run:
        reason = f"dry-run 模式（has_changes={has_changes}, next={preview_tag}）"
    elif not has_changes and args.force:
        reason = f"无新提交，但已指定 force=true 强制构建 {preview_tag}"
    elif last_tag:
        reason = f"检测到距 {last_tag} ({(last_sha or 'unknown')[:7]}) 新增 {new_commit_count} 条提交"
    else:
        reason = f"尚无历史发布，首次构建预览版 {preview_tag}"

    outputs = {
        "should_build": "true" if should_build else "false",
        "has_changes": "true" if has_changes else "false",
        "head_sha": head_sha,
        "head_short": head_short,
        "commit_count": str(commit_count),
        "last_tag": last_tag or "",
        "last_sha": last_sha or "",
        "last_is_prerelease": "true" if last_is_pre else "false",
        "preview_version": preview_version,
        "preview_tag": preview_tag,
        "manifest_version": manifest_ver,
        "new_commit_count": str(new_commit_count),
        "reason": reason,
    }

    if args.github_output:
        write_github_output(Path(args.github_output), outputs)

    for k, v in outputs.items():
        print(f"{k}={v}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
