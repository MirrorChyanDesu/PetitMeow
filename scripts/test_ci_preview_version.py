#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ci_preview_version.py 的离线单元测试。"""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_preview_version as mod


def _init_git_repo(root: Path) -> None:
    subprocess.run(["git", "init", "-b", "main"], cwd=str(root), check=True, capture_output=True)
    subprocess.run(["git", "config", "user.name", "PetitMeow Test"], cwd=str(root), check=True, capture_output=True)
    subprocess.run(["git", "config", "user.email", "test@petitmeow.local"], cwd=str(root), check=True, capture_output=True)
    subprocess.run(["git", "config", "commit.gpgsign", "false"], cwd=str(root), check=True, capture_output=True)
    subprocess.run(["git", "config", "tag.gpgsign", "false"], cwd=str(root), check=True, capture_output=True)


def _git_commit(root: Path, rel_path: str, content: str, message: str) -> str:
    target = root / rel_path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(content, encoding="utf-8", newline="\n")
    subprocess.run(["git", "add", rel_path], cwd=str(root), check=True, capture_output=True)
    subprocess.run(["git", "commit", "-m", message], cwd=str(root), check=True, capture_output=True)
    res = subprocess.run(["git", "rev-parse", "HEAD"], cwd=str(root), check=True, capture_output=True, text=True)
    return res.stdout.strip().lower()


class CiPreviewVersionTest(unittest.TestCase):
    def test_extract_commit_from_body(self) -> None:
        sha = "072219e4d48b9a478b78488978871816d1f29a83"
        body = f"## 变更说明\n- test\n\n<!-- petitmeow-commit: {sha.upper()} -->\n"
        self.assertEqual(mod.extract_commit_from_body(body), sha)
        self.assertIsNone(mod.extract_commit_from_body("no marker here"))
        self.assertIsNone(mod.extract_commit_from_body("<!-- petitmeow-commit: deadbeef -->"))

    def test_find_last_release_ignores_drafts_and_picks_newest(self) -> None:
        sha_old = "a" * 40
        sha_new = "b" * 40
        releases = [
            {
                "tag_name": "v0.2.3-preview.20261209.550",
                "draft": True,
                "prerelease": True,
                "published_at": "2026-12-09T03:00:00Z",
                "body": f"<!-- petitmeow-commit: {'c'*40} -->",
            },
            {
                "tag_name": "v0.2.3-preview.20261207.545",
                "draft": False,
                "prerelease": True,
                "published_at": "2026-12-07T03:00:00Z",
                "body": f"<!-- petitmeow-commit: {sha_old} -->",
            },
            {
                "tag_name": "v0.2.3",
                "draft": False,
                "prerelease": False,
                "published_at": "2026-12-08T03:00:00Z",
                "body": "stable release without marker",
            },
        ]
        tag, sha, is_pre = mod.find_last_release_commit(
            releases,
            resolve_tag_sha=lambda t: sha_new if t == "v0.2.3" else None,
        )
        self.assertEqual(tag, "v0.2.3")
        self.assertEqual(sha, sha_new)
        self.assertFalse(is_pre)

    def test_compute_preview_version_bumps_release_tag(self) -> None:
        v = mod.compute_preview_version(
            latest_non_preview_tag="v0.2.2",
            manifest_version="0.2.0",
            commit_count=546,
            date_yyyymmdd="20261207",
        )
        self.assertEqual(v, "0.2.3-preview.20261207.546")

    def test_compute_preview_version_respects_floor_without_tags(self) -> None:
        v = mod.compute_preview_version(
            latest_non_preview_tag=None,
            manifest_version="0.2.0",
            commit_count=546,
            date_yyyymmdd="20261207",
        )
        self.assertEqual(v, "0.2.3-preview.20261207.546")

    def test_compute_preview_version_handles_beta_and_rc_ordering(self) -> None:
        v_beta = mod.compute_preview_version(
            latest_non_preview_tag="v0.3.0-beta.2",
            manifest_version="0.3.0",
            commit_count=600,
            date_yyyymmdd="20261210",
        )
        self.assertEqual(v_beta, "0.3.0-preview.20261210.600")

        v_rc = mod.compute_preview_version(
            latest_non_preview_tag="v0.3.0-rc.1",
            manifest_version="0.3.0",
            commit_count=605,
            date_yyyymmdd="20261211",
        )
        self.assertEqual(v_rc, "0.3.0-rc.1.preview.20261211.605")

        v_minor_bump = mod.compute_preview_version(
            latest_non_preview_tag="v0.2.3",
            manifest_version="0.3.0",
            commit_count=610,
            date_yyyymmdd="20261212",
        )
        self.assertEqual(v_minor_bump, "0.3.0-preview.20261212.610")

    def test_compute_preview_version_disambiguates_existing_tag_on_force(self) -> None:
        existing = {"v0.2.3-preview.20261207.546", "v0.2.3-preview.20261207.546.12"}
        v = mod.compute_preview_version(
            latest_non_preview_tag="v0.2.2",
            manifest_version="0.2.0",
            commit_count=546,
            date_yyyymmdd="20261207",
            existing_tags=existing,
            run_number=12,
        )
        self.assertEqual(v, "0.2.3-preview.20261207.546.12.2")

    def test_version_code_offset_keeps_orphan_commit_monotonic(self) -> None:
        self.assertGreaterEqual(mod.VERSION_CODE_OFFSET, 560)
        v = mod.compute_preview_version(
            latest_non_preview_tag=None,
            manifest_version="0.2.0",
            commit_count=mod.VERSION_CODE_OFFSET + 1,
            date_yyyymmdd="20261207",
        )
        self.assertEqual(v, f"0.2.3-preview.20261207.{mod.VERSION_CODE_OFFSET + 1}")

    def test_is_release_tag_distinguishes_formal_and_preview_tags(self) -> None:
        self.assertTrue(mod.is_release_tag("v0.3.0"))
        self.assertTrue(mod.is_release_tag("v0.3.0-beta.1"))
        self.assertTrue(mod.is_release_tag("v0.3.0-rc.1"))
        self.assertFalse(mod.is_release_tag("v0.3.0-preview.20261208.570"))
        self.assertFalse(mod.is_release_tag("v0.3.0-rc.1.preview.20261208.570"))
        self.assertFalse(mod.is_release_tag("0.3.0"))
        self.assertFalse(mod.is_release_tag("notes-v1"))

    def test_is_build_relevant_path_filters_ci_and_docs(self) -> None:
        self.assertTrue(mod.is_build_relevant_path("app/src/main/java/Foo.kt"))
        self.assertTrue(mod.is_build_relevant_path("agent\\src\\nav\\route_planner.cpp"))
        self.assertTrue(mod.is_build_relevant_path("./resource/manifest.json"))
        self.assertTrue(mod.is_build_relevant_path("gradle.properties"))
        self.assertTrue(mod.is_build_relevant_path("scripts/build-agent.ps1"))
        self.assertTrue(mod.is_build_relevant_path("scripts/build-resource-pack.ps1"))
        self.assertFalse(mod.is_build_relevant_path(".github/workflows/ci.yml"))
        self.assertFalse(mod.is_build_relevant_path("scripts/ci_preview_version.py"))
        self.assertFalse(mod.is_build_relevant_path("docs/zh/dev/ci-workflows.md"))
        self.assertFalse(mod.is_build_relevant_path("README.md"))
        self.assertFalse(mod.is_build_relevant_path("CHANGELOG.md"))

    def test_main_skips_release_tag_and_ci_only_commits(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _init_git_repo(root)
            sha1 = _git_commit(root, "resource/manifest.json", '{"version": "0.3.0"}\n', "chore(release): prepare v0.3.0")
            subprocess.run(["git", "tag", "v0.3.0", sha1], cwd=str(root), check=True, capture_output=True)

            releases_file = root / "releases.json"
            releases_file.write_text("[]", encoding="utf-8")

            # 1) HEAD 带正式发版 tag 且尚无历史 GitHub Release：应跳过重复预览构建
            out1 = root / "out1.txt"
            res1 = subprocess.run(
                [
                    sys.executable,
                    str(Path(__file__).resolve().parent / "ci_preview_version.py"),
                    "--repo",
                    str(root),
                    "--releases-json",
                    str(releases_file),
                    "--date",
                    "20261208",
                    "--github-output",
                    str(out1),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            kv1 = dict(line.split("=", 1) for line in out1.read_text(encoding="utf-8").splitlines() if "=" in line)
            self.assertEqual(kv1["head_release_tag"], "v0.3.0")
            self.assertEqual(kv1["skip_for_release_tag"], "true")
            self.assertEqual(kv1["should_build"], "false", res1.stdout)

            # 2) 记录 v0.3.0 已发布，再提交仅改 CI/文档的提交：has_changes=true，但 has_build_changes=false -> should_build=false
            releases_file.write_text(
                json.dumps(
                    [
                        {
                            "tag_name": "v0.3.0",
                            "draft": False,
                            "prerelease": False,
                            "published_at": "2026-12-08T04:00:00Z",
                            "body": f"<!-- petitmeow-commit: {sha1} -->",
                        }
                    ]
                ),
                encoding="utf-8",
            )
            _git_commit(root, ".github/workflows/ci.yml", "name: CI\n", "fix(ci): update workflow")
            out2 = root / "out2.txt"
            subprocess.run(
                [
                    sys.executable,
                    str(Path(__file__).resolve().parent / "ci_preview_version.py"),
                    "--repo",
                    str(root),
                    "--releases-json",
                    str(releases_file),
                    "--date",
                    "20261208",
                    "--github-output",
                    str(out2),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            kv2 = dict(line.split("=", 1) for line in out2.read_text(encoding="utf-8").splitlines() if "=" in line)
            self.assertEqual(kv2["skip_for_release_tag"], "false")
            self.assertEqual(kv2["has_changes"], "true")
            self.assertEqual(kv2["has_build_changes"], "false")
            self.assertEqual(kv2["should_build"], "false")

            # 3) --force 覆盖 CI-only 跳过
            out3 = root / "out3.txt"
            subprocess.run(
                [
                    sys.executable,
                    str(Path(__file__).resolve().parent / "ci_preview_version.py"),
                    "--repo",
                    str(root),
                    "--releases-json",
                    str(releases_file),
                    "--date",
                    "20261208",
                    "--force",
                    "--github-output",
                    str(out3),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            kv3 = dict(line.split("=", 1) for line in out3.read_text(encoding="utf-8").splitlines() if "=" in line)
            self.assertEqual(kv3["should_build"], "true")

            # 4) 再提交代码改动：has_build_changes=true -> should_build=true
            _git_commit(root, "app/src/main/Test.kt", "class Test\n", "feat: add test")
            out4 = root / "out4.txt"
            subprocess.run(
                [
                    sys.executable,
                    str(Path(__file__).resolve().parent / "ci_preview_version.py"),
                    "--repo",
                    str(root),
                    "--releases-json",
                    str(releases_file),
                    "--date",
                    "20261208",
                    "--github-output",
                    str(out4),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            kv4 = dict(line.split("=", 1) for line in out4.read_text(encoding="utf-8").splitlines() if "=" in line)
            self.assertEqual(kv4["has_build_changes"], "true")
            self.assertEqual(kv4["should_build"], "true")
            self.assertEqual(kv4["preview_tag"], f"v0.3.1-preview.20261208.{mod.VERSION_CODE_OFFSET + 3}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
