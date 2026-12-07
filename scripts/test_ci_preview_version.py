#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ci_preview_version.py 的离线单元测试。"""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_preview_version as mod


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


if __name__ == "__main__":
    unittest.main(verbosity=2)
