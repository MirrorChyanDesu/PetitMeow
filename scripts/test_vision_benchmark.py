#!/usr/bin/env python3
"""Unit tests for scripts/vision_benchmark.py (stdlib-only, mocked probes)."""

from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any, Dict, List, Tuple
from unittest import mock

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import vision_benchmark as vb  # noqa: E402

SCHEMA_PATH = SCRIPTS_DIR / "vision_benchmark.schema.json"


def _validate_against_schema_subset(report: Dict[str, Any], schema: Dict[str, Any]) -> None:
    """Lightweight stdlib validator checking required fields, enums, patterns, and no extra keys."""
    req_top = set(schema["required"])
    props_top = set(schema["properties"].keys())
    assert set(report.keys()) >= req_top, f"missing top keys: {req_top - set(report.keys())}"
    assert set(report.keys()) <= props_top, f"unexpected top keys: {set(report.keys()) - props_top}"
    assert report["schema_version"] == 1
    assert re.match(schema["properties"]["generated_at_utc"]["pattern"], report["generated_at_utc"])
    assert report["runner_mode"] in schema["properties"]["runner_mode"]["enum"]

    gate_schema = schema["properties"]["gate"]
    assert set(report["gate"].keys()) == set(gate_schema["required"])
    assert isinstance(report["gate"]["passed"], bool)

    def check_metrics(block: Dict[str, Any]) -> None:
        m_schema = schema["$defs"]["metrics_block"]
        assert set(block.keys()) == set(m_schema["required"])
        l_schema = schema["$defs"]["latency_stats"]
        assert set(block["latency_ms"].keys()) == set(l_schema["required"])
        assert 0.0 <= block["recall"] <= 1.0
        assert 0.0 <= block["precision"] <= 1.0
        assert 0.0 <= block["fpr"] <= 1.0

    check_metrics(report["summary"])
    for cat_block in report["by_category"].values():
        check_metrics(cat_block)

    res_schema = schema["properties"]["results"]["items"]
    allowed_res = set(res_schema["properties"].keys())
    required_res = set(res_schema["required"])
    id_pat = re.compile(res_schema["properties"]["id"]["pattern"])
    for item in report["results"]:
        assert set(item.keys()) >= required_res
        assert set(item.keys()) <= allowed_res
        assert id_pat.match(item["id"]), f"bad id: {item['id']}"
        assert item["outcome"] in res_schema["properties"]["outcome"]["enum"]
        assert item["latency_ms"] >= 0.0


class VisionBenchmarkTests(unittest.TestCase):
    def setUp(self) -> None:
        self.schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))

    def test_percentiles_and_latency_summary(self) -> None:
        vals = [10.0, 2.0, 4.0, 6.0, 8.0, 12.0, 14.0, 16.0, 18.0, 20.0]
        stats = vb.summarize_latencies(vals)
        self.assertEqual(stats["count"], 10)
        self.assertEqual(stats["min_ms"], 2.0)
        self.assertEqual(stats["max_ms"], 20.0)
        self.assertAlmostEqual(stats["p50_ms"], 11.0, places=3)
        self.assertAlmostEqual(stats["p95_ms"], 19.1, places=3)
        self.assertAlmostEqual(stats["mean_ms"], 11.0, places=3)

        empty = vb.summarize_latencies([])
        self.assertEqual(empty["count"], 0)
        self.assertEqual(empty["p95_ms"], 0.0)

    def test_zero_fp_pass_multi_op_and_schema_anonymity(self) -> None:
        secret_path = "/Users/secret_player_uid_99998888/my_island/66a_coral_near.png"
        samples = [
            vb.SampleSpec(
                sample_id="coral_pos_01",
                image_path=secret_path,
                category="beach_collectible",
                op="inspect_water_vision",
                request={"mode": "ocean", "use_onnx": False, "include_beach_collectibles": True},
                expected={
                    "positive": True,
                    "min_count": 1,
                    "field": "beach_collectibles",
                    "expected_center": [585, 422],
                    "max_center_dist_px": 40,
                },
            ),
            vb.SampleSpec(
                sample_id="indoor_neg_01",
                image_path="/tmp/uid_123456/02_phone_menu.png",
                category="beach_collectible",
                op="inspect_water_vision",
                request={"mode": "ocean", "include_beach_collectibles": True},
                expected={"positive": False, "field": "beach_collectibles"},
            ),
            vb.SampleSpec(
                sample_id="bite_ring_pos_01",
                image_path="/tmp/81_bite_hit.png",
                category="bite_ring",
                op="detect_game_state",
                request={},
                expected={"positive": True},
            ),
            vb.SampleSpec(
                sample_id="bobber_hit_01",
                image_path="/tmp/46_bobber_hit.png",
                category="bobber",
                op="detect_game_state",
                request={},
                expected={"positive": True, "equals": "hit"},
            ),
            vb.SampleSpec(
                sample_id="tpl_neg_01",
                image_path="/tmp/03_settings.png",
                category="template",
                op="match_template_region",
                request={},
                expected={"positive": False, "min_score": 0.78},
            ),
        ]

        responses: Dict[str, Tuple[Dict[str, Any], float]] = {
            secret_path: (
                {
                    "ok": True,
                    "beach_collectibles": [
                        {"center": [582, 420], "box": [560, 404, 44, 36], "saliency": 41.2, "area_px_720": 1312}
                    ],
                },
                12.4,
            ),
            "/tmp/uid_123456/02_phone_menu.png": ({"ok": True, "beach_collectibles": []}, 9.8),
            "/tmp/81_bite_hit.png": ({"ok": True, "has_cast_gold_ring": True}, 18.2),
            "/tmp/46_bobber_hit.png": ({"ok": True, "bobber": {"state": "hit", "score": 0.91}}, 15.0),
            "/tmp/03_settings.png": ({"ok": True, "score": 0.21}, 4.5),
        }

        def mock_invoker(req: Dict[str, Any]) -> Tuple[Dict[str, Any], float]:
            return responses[req["image_path"]]

        report = vb.run_benchmark(
            dataset_name="mobile_golden",
            samples=samples,
            invoker=mock_invoker,
            runner_mode="mock",
            repeat=2,
            warmup=1,
            max_fp=0,
            min_recall=1.0,
            max_p95_ms=25.0,
        )

        _validate_against_schema_subset(report, self.schema)
        self.assertTrue(report["gate"]["passed"])
        self.assertEqual(report["summary"]["tp"], 3)
        self.assertEqual(report["summary"]["tn"], 2)
        self.assertEqual(report["summary"]["fp"], 0)
        self.assertEqual(report["summary"]["fn"], 0)
        self.assertEqual(report["summary"]["errors"], 0)
        self.assertAlmostEqual(report["summary"]["recall"], 1.0)
        self.assertAlmostEqual(report["summary"]["precision"], 1.0)
        self.assertAlmostEqual(report["summary"]["fpr"], 0.0)
        self.assertEqual(report["results"][0]["center_match"], True)
        self.assertIn("beach_collectible", report["by_category"])

        dumped = json.dumps(report, ensure_ascii=False)
        self.assertNotIn("secret_player", dumped)
        self.assertNotIn("99998888", dumped)
        self.assertNotIn("my_island", dumped)
        self.assertNotIn("123456", dumped)
        self.assertNotIn("image_path", dumped)

    def test_false_positive_fails_hard_gate_with_exit_code_1(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            manifest = tmp / "manifest.json"
            manifest.write_text(
                json.dumps({
                    "schema_version": 1,
                    "dataset_name": "fp_gate_test",
                    "samples": [
                        {
                            "id": "neg_phone",
                            "image_path": "02_phone_menu.png",
                            "category": "beach_collectible",
                            "op": "inspect_water_vision",
                            "expected": {"positive": False, "field": "beach_collectibles"},
                        }
                    ],
                }),
                encoding="utf-8",
            )
            fake_probe = tmp / "petit_probe.exe"
            fake_probe.write_bytes(b"stub")
            out_json = tmp / "report.json"

            fake_proc = subprocess.CompletedProcess(
                args=[],
                returncode=0,
                stdout=json.dumps({
                    "ok": True,
                    "beach_collectibles": [{"center": [410, 320], "saliency": 35.0, "area_px_720": 400}],
                }) + "\n",
                stderr="",
            )
            with mock.patch("vision_benchmark.subprocess.run", return_value=fake_proc):
                rc = vb.main([
                    "--manifest", str(manifest),
                    "--probe-bin", str(fake_probe),
                    "--pi-root", str(tmp),
                    "--output", str(out_json),
                    "--quiet",
                ])

            self.assertEqual(rc, 1)
            rep = json.loads(out_json.read_text(encoding="utf-8"))
            _validate_against_schema_subset(rep, self.schema)
            self.assertFalse(rep["gate"]["passed"])
            self.assertEqual(rep["summary"]["fp"], 1)
            self.assertTrue(any("fp=1" in f for f in rep["gate"]["failures"]))

    def test_center_mismatch_counts_as_fn_and_recall_gate_triggers(self) -> None:
        samples = [
            vb.SampleSpec(
                sample_id="coral_far_off",
                image_path="a.png",
                category="beach_collectible",
                op="inspect_water_vision",
                request={},
                expected={
                    "positive": True,
                    "field": "beach_collectibles",
                    "expected_center": [585, 422],
                    "max_center_dist_px": 30,
                },
            )
        ]

        def invoker(_req: Dict[str, Any]) -> Tuple[Dict[str, Any], float]:
            return {"ok": True, "beach_collectibles": [{"center": [900, 500], "saliency": 50.0}]}, 5.0

        report = vb.run_benchmark("t", samples, invoker, runner_mode="mock", min_recall=0.8)
        self.assertFalse(report["gate"]["passed"])
        self.assertEqual(report["summary"]["fn"], 1)
        self.assertEqual(report["results"][0]["center_match"], False)

    def test_probe_error_and_adb_command_shape(self) -> None:
        captured_cmds: List[List[str]] = []

        def fake_run(cmd: List[str], **_kwargs: Any) -> subprocess.CompletedProcess[str]:
            captured_cmds.append(cmd)
            return subprocess.CompletedProcess(
                args=cmd,
                returncode=0,
                stdout='banner line\n{"ok":true,"detected":false}\n',
                stderr="",
            )

        with mock.patch("vision_benchmark.subprocess.run", side_effect=fake_run):
            inv = vb.make_adb_invoker(
                serial="emulator-5554",
                device_bin="/data/local/tmp/libpetit_agent.so",
                device_pi_root="/data/local/tmp/res",
                timeout_s=5.0,
            )
            resp, elapsed = inv({"op": "detect_incoming_call", "image_path": "/data/local/tmp/f.png"})

        self.assertTrue(resp["ok"])
        self.assertFalse(resp["detected"])
        self.assertGreaterEqual(elapsed, 0.0)
        self.assertEqual(
            captured_cmds[0],
            [
                "adb", "-s", "emulator-5554", "shell", "timeout", "5",
                "/data/local/tmp/libpetit_agent.so", "--probe", "-",
                "--pi-root", "/data/local/tmp/res",
            ],
        )

        # Timeout fails gate via error count.
        sample = vb.SampleSpec("s1", "x.png", "call", "detect_incoming_call", {}, {"positive": False})
        rep = vb.run_benchmark("t", [sample], lambda _r: ({"ok": False, "error_code": "timeout"}, 5000.0), "adb")
        self.assertFalse(rep["gate"]["passed"])
        self.assertEqual(rep["summary"]["errors"], 1)
        self.assertEqual(rep["results"][0]["error_code"], "timeout")

    def test_assert_report_anonymous_catches_pii(self) -> None:
        with self.assertRaises(AssertionError):
            vb.assert_report_anonymous({"results": [{"uid": "12345"}]})
        with self.assertRaises(AssertionError):
            vb.assert_report_anonymous({"image_base64": "AAAA"})


if __name__ == "__main__":
    unittest.main()
