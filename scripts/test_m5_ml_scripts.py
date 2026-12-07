#!/usr/bin/env python3
"""Stdlib-only unit tests for M5 Track B ML schema, golden builder, and training CLI."""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any, Dict, List, Tuple

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import build_mobile_golden as bmg  # noqa: E402
import train_petit_detector as tpd  # noqa: E402
import vision_benchmark as vb  # noqa: E402

SCHEMA_PATH = SCRIPTS_DIR / "petit_detector_classes.json"


def _make_solid_png(
    path: Path,
    width: int,
    height: int,
    color: Tuple[int, ...],
) -> None:
    bpp = len(color)
    assert bpp in (3, 4)
    pixel = bytes(color)
    bmg._write_png_stdlib(path, width, height, bpp, pixel * (width * height))


class CanonicalSchemaTests(unittest.TestCase):
    def setUp(self) -> None:
        self.schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))

    def test_classes_and_legacy_parity(self) -> None:
        self.assertEqual(self.schema["schema_version"], 1)
        self.assertEqual(self.schema["input_size"], 640)
        classes = self.schema["classes"]
        self.assertEqual(len(classes), 9)
        expected_names = [
            "fish",
            "bobber_idle",
            "bobber_bite",
            "coral",
            "shell",
            "bug",
            "tree_plain",
            "tree_fruit",
            "building",
        ]
        self.assertEqual([c["id"] for c in classes], list(range(9)))
        self.assertEqual([c["name"] for c in classes], expected_names)
        self.assertEqual(self.schema["labels"], expected_names)
        self.assertEqual(self.schema["legacy_labels"], ["fishA", "yupiao", "yupiao2"])
        self.assertEqual([c["legacy_name"] for c in classes[:3]], ["fishA", "yupiao", "yupiao2"])
        self.assertTrue(all(c["legacy_name"] is None for c in classes[3:]))

    def test_budget_hud_and_uid_rects(self) -> None:
        self.assertEqual(self.schema["apk_budget_bytes"], 73400320)
        self.assertEqual(self.schema["target_model_raw_max_bytes"], 6291456)
        self.assertEqual(self.schema["target_model_zip_max_bytes"], 5242880)
        self.assertEqual(
            self.schema["hud_mask_boxes_720"],
            [[0, 405, 391, 315], [960, 520, 320, 200]],
        )
        for bx, by, bw, bh in self.schema["hud_mask_boxes_720"]:
            self.assertGreaterEqual(bx, 0)
            self.assertGreaterEqual(by, 0)
            self.assertGreater(bw, 0)
            self.assertGreater(bh, 0)
            self.assertLessEqual(bx + bw, 1280)
            self.assertLessEqual(by + bh, 720)

        uid = self.schema["uid_mask_rect"]
        self.assertEqual(uid["ref_width"], 1280)
        self.assertEqual(uid["ref_height"], 720)
        self.assertEqual(uid["x"], 1010)
        self.assertEqual(uid["y"], 675)
        self.assertEqual(uid["width"], 270)
        self.assertEqual(uid["height"], 45)
        self.assertEqual(uid["box_720"], [1010, 675, 270, 45])
        self.assertAlmostEqual(uid["x_ratio"], 1010.0 / 1280.0, places=12)
        self.assertAlmostEqual(uid["y_ratio"], 675.0 / 720.0, places=12)
        self.assertEqual(uid["fill_rgb"], [0, 0, 0])


class BuildMobileGoldenTests(unittest.TestCase):
    def test_uid_rect_scaling_matches_uid_masker_kt(self) -> None:
        spec = bmg.load_uid_mask_spec(SCHEMA_PATH)
        self.assertEqual(bmg.compute_uid_rect_px(1280, 720, spec), (1010, 675, 270, 45))
        self.assertEqual(bmg.compute_uid_rect_px(2560, 1440, spec), (2020, 1350, 540, 90))
        self.assertEqual(bmg.compute_uid_rect_px(640, 360, spec), (505, 337, 135, 23))
        self.assertEqual(bmg.compute_uid_rect_px(1600, 720, spec), (1262, 675, 338, 45))

    def test_uid_blackout_and_verify_only_detects_unmasked_pixel(self) -> None:
        spec = bmg.load_uid_mask_spec(SCHEMA_PATH)
        backends = ["stdlib"] + (["pil"] if bmg.HAS_PIL else [])
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for backend in backends:
                for label, color in (("rgb", (210, 140, 75)), ("rgba", (50, 180, 220, 200))):
                    src = root / f"src_{backend}_{label}.png"
                    dst = root / f"dst_{backend}_{label}.png"
                    w, h = 128, 72
                    _make_solid_png(src, w, h, color)

                    ok_before, non_black_before, rect = bmg.verify_png_uid_masked(src, spec, backend=backend)
                    self.assertFalse(ok_before)
                    self.assertEqual(rect, (101, 67, 27, 5))
                    self.assertEqual(non_black_before, 27 * 5)

                    mw, mh, mrect = bmg.mask_uid_in_png(src, dst, spec, backend=backend)
                    self.assertEqual((mw, mh, mrect), (w, h, rect))

                    ok_after, non_black_after, _ = bmg.verify_png_uid_masked(dst, spec, backend=backend)
                    self.assertTrue(ok_after)
                    self.assertEqual(non_black_after, 0)

                    # 验证非 UID 区域像素（含边界外相邻 1px）原样保留，未被误涂黑。
                    rw, rh, bpp, pixels = bmg._read_png_stdlib(dst)
                    self.assertEqual((rw, rh, bpp), (w, h, len(color)))
                    for px, py in ((0, 0), (100, 67), (101, 66), (64, 36)):
                        off = (py * rw + px) * bpp
                        self.assertEqual(tuple(pixels[off:off + 3]), color[:3])
                    br_off = ((h - 1) * rw + (w - 1)) * bpp
                    self.assertEqual(tuple(pixels[br_off:br_off + 3]), (0, 0, 0))
                    if bpp == 4:
                        self.assertEqual(pixels[br_off + 3], 255)

            # 单像素漏遮必须触发 --verify-only 非零退出码。
            ds = root / "ds"
            imgs = ds / "images"
            imgs.mkdir(parents=True)
            img_p = imgs / "01_main_world_hud.png"
            _make_solid_png(img_p, 128, 72, (12, 34, 56))
            bmg.mask_uid_in_png(img_p, img_p, spec, backend="stdlib")
            manifest = {
                "schema_version": 1,
                "dataset_name": "mobile_golden",
                "samples": [
                    {
                        "id": "smoke_01",
                        "image_path": "images/01_main_world_hud.png",
                        "category": "incoming_call",
                        "op": "detect_incoming_call",
                        "request": {},
                        "expected": {"positive": False, "field": "detected"},
                    }
                ],
            }
            (ds / "manifest.json").write_text(json.dumps(manifest) + "\n", encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(bmg.main(["--out-dir", str(ds), "--verify-only"]), 0)

            rw, rh, bpp, pixels = bmg._read_png_stdlib(img_p)
            pixels[((rh - 1) * rw + (rw - 1)) * bpp] = 1
            bmg._write_png_stdlib(img_p, rw, rh, bpp, bytes(pixels))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = bmg.main(["--out-dir", str(ds), "--verify-only"])
            self.assertEqual(rc, 1)
            report = json.loads(buf.getvalue())
            self.assertFalse(report["ok"])
            self.assertEqual(report["failed_images"][0]["non_black_pixels"], 1)

    def test_generate_synthetic_golden_and_manifest_validation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "archive"
            out = root / "golden"
            src.mkdir()
            names = [
                "01_main_world_hud.png",
                "02_phone_menu.png",
                "03_settings.png",
                "04_account.png",
                "54_map.png",
                "65b_coral_tongs.png",
                "66a_coral_near.png",
                "66a2_after_pickup.png",
                "82_bite_hit.png",
                "110b_start_title.png",
                "114b_friend_call_friends.png",
                "126a_dlg_typing.png",
            ]
            for name in names:
                _make_solid_png(src / name, 128, 72, (90, 120, 150))

            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = bmg.main(["--source-dir", str(src), "--out-dir", str(out), "--max-negatives", "5"])
            self.assertEqual(rc, 0)
            summary = json.loads(buf.getvalue())
            self.assertTrue(summary["ok"])
            self.assertFalse((out / "images" / "04_account.png").exists())
            self.assertFalse((out / "images" / "114b_friend_call_friends.png").exists())

            ds_name, specs = vb.load_manifest(out / "manifest.json")
            self.assertEqual(ds_name, "mobile_golden")
            ops = {s.op for s in specs}
            self.assertEqual(
                ops,
                {
                    "nav_detect",
                    "inspect_water_vision",
                    "detect_game_state",
                    "detect_incoming_call",
                    "match_template_region",
                },
            )
            tpl_pos = [s for s in specs if s.op == "match_template_region" and s.expected.get("positive")]
            self.assertEqual(len(tpl_pos), 1)
            self.assertEqual(tpl_pos[0].request["template_path"], "dialogue/bubble_quote.png")
            self.assertEqual(tpl_pos[0].request["roi"], [926, 480, 68, 50])
            self.assertEqual(tpl_pos[0].expected["field"], "cc_score")
            self.assertAlmostEqual(tpl_pos[0].expected["min_score"], 0.90)

            bad_manifest = out / "bad_manifest.json"
            bad_manifest.write_text(
                json.dumps({
                    "dataset_name": "mobile_golden",
                    "player_uid": "123456",
                    "samples": [{"id": "a", "image_path": "C:\\secret\\01.png"}],
                }),
                encoding="utf-8",
            )
            issues = bmg.validate_manifest_anonymity(bad_manifest, out)
            self.assertGreaterEqual(len(issues), 3)

    def test_stdlib_png_reader_rejects_corrupted_crc32(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            png = Path(td) / "crc_test.png"
            _make_solid_png(png, 16, 16, (10, 20, 30))
            raw = bytearray(png.read_bytes())
            # 翻转 IHDR 尾部 CRC32 的最低位，确认 _read_png_stdlib 拒绝损坏 chunk。
            raw[8 + 4 + 4 + 13 + 3] ^= 0x01
            bad_crc = Path(td) / "bad_ihdr_crc.png"
            bad_crc.write_bytes(bytes(raw))
            with self.assertRaisesRegex(ValueError, "CRC32"):
                bmg._read_png_stdlib(bad_crc)


class TrainPetitDetectorTests(unittest.TestCase):
    def setUp(self) -> None:
        self.schema = tpd.load_classes_schema(SCHEMA_PATH)

    def test_yolo_bbox_normalization_and_clamping(self) -> None:
        self.assertEqual(tpd.normalize_xywh_to_yolo(640, 360, 128, 72, 1280, 720), (0.55, 0.55, 0.1, 0.1))
        clamped = tpd.normalize_xywh_to_yolo(-20, 700, 120, 60, 1280, 720)
        self.assertIsNotNone(clamped)
        assert clamped is not None
        cx, cy, nw, nh = clamped
        self.assertAlmostEqual(cx, 50.0 / 1280.0, places=6)
        self.assertAlmostEqual(cy, 710.0 / 720.0, places=6)
        self.assertAlmostEqual(nw, 100.0 / 1280.0, places=6)
        self.assertAlmostEqual(nh, 20.0 / 720.0, places=6)
        self.assertIsNone(tpd.normalize_xywh_to_yolo(1300, 100, 50, 50, 1280, 720))
        self.assertIsNone(tpd.normalize_xywh_to_yolo(100, 100, 0, 50, 1280, 720))

    def test_pseudo_label_conversion_and_data_yaml(self) -> None:
        water_resp: Dict[str, Any] = {
            "ok": True,
            "width": 1280,
            "height": 720,
            "ocean": {
                "fishes": [
                    {"box": [100, 200, 80, 40], "score": 0.88},
                    {"box": [200, 200, 40, 40], "score": 0.10},
                ]
            },
            "river": {"fishes": [{"box": [1260, 300, 60, 40], "score": 0.65}]},
            "beach_collectibles": [{"box": [550, 400, 70, 50], "saliency": 42.5}],
        }
        w_rows = tpd.water_vision_to_yolo_rows(water_resp, 1280, 720, beach_class_id=3, min_conf=0.25)
        self.assertEqual([r[0] for r in w_rows], [0, 0, 3])
        for _, cx, cy, nw, nh in w_rows:
            for v in (cx, cy, nw, nh):
                self.assertGreaterEqual(v, 0.0)
                self.assertLessEqual(v, 1.0)

        nav_resp: Dict[str, Any] = {
            "ok": True,
            "width": 1280,
            "height": 720,
            "grid_w": 40,
            "grid_h": 23,
            "objects": [
                {"id": "tree_1", "species": "plain", "has_fruit_now": False, "x": 10.0, "y": 5.0, "confidence": 0.8},
                {"id": "tree_2", "species": "apple", "has_fruit_now": True, "x": 20.0, "y": 10.0, "confidence": 0.9},
                {"id": "bldg_1", "species": "building", "has_fruit_now": False, "bbox_px": [300, 120, 160, 140], "confidence": 0.92},
                {"id": "tree_low", "species": "plain", "has_fruit_now": False, "x": 3.0, "y": 3.0, "confidence": 0.1},
            ],
        }
        n_rows = tpd.nav_detect_to_yolo_rows(nav_resp, 1280, 720, min_conf=0.25)
        self.assertEqual([r[0] for r in n_rows], [6, 7, 8])

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            imgs = root / "images"
            imgs.mkdir()
            _make_solid_png(imgs / "sample_01.png", 64, 36, (10, 20, 30))

            def fake_runner(req: Dict[str, Any]) -> Dict[str, Any]:
                return water_resp if req["op"] == "inspect_water_vision" else nav_resp

            # 未传 out_dir 且开启 --emit-data-yaml 时默认落到 images_dir.parent，并写绝对 POSIX path。
            summary = tpd.run_pseudo_label(
                imgs, None, self.schema, fake_runner, ops="both", beach_class="coral", min_conf=0.25, emit_data_yaml=True
            )
            self.assertTrue(summary["ok"])
            self.assertEqual(summary["total_boxes"], 6)
            lbl_lines = (root / "labels" / "sample_01.txt").read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lbl_lines), 6)
            yaml_text = (root / "data.yaml").read_text(encoding="utf-8")
            self.assertIn(f"path: {root.resolve().as_posix()}", yaml_text)
            self.assertIn("train: images", yaml_text)
            self.assertIn("val: images", yaml_text)
            self.assertIn("nc: 9", yaml_text)
            self.assertIn("0: fish", yaml_text)
            self.assertIn("8: building", yaml_text)

            # 若自定义 out_dir 下不存在同级 images/，必须拒绝而非静默生成损坏的 data.yaml。
            broken_out = root / "isolated_out"
            with self.assertRaises(ValueError):
                tpd.run_pseudo_label(
                    imgs, broken_out, self.schema, fake_runner, ops="water", emit_data_yaml=True
                )
            self.assertFalse((broken_out / "data.yaml").exists())

            # 显式 --images-rel 支持自定义相对图片子目录名。
            custom_root = root / "custom_ds"
            custom_imgs = custom_root / "frames"
            custom_imgs.mkdir(parents=True)
            _make_solid_png(custom_imgs / "sample_02.png", 64, 36, (10, 20, 30))
            c_summary = tpd.run_pseudo_label(
                custom_imgs,
                custom_root,
                self.schema,
                fake_runner,
                ops="water",
                emit_data_yaml=True,
                images_rel="frames",
            )
            self.assertTrue(c_summary["ok"])
            c_yaml = (custom_root / "data.yaml").read_text(encoding="utf-8")
            self.assertIn(f"path: {custom_root.resolve().as_posix()}", c_yaml)
            self.assertIn("train: frames", c_yaml)

    def test_budget_check_pass_and_overflow_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            small_model = root / "small.onnx"
            small_model.write_bytes(b"\x00" * (2 * 1024 * 1024))
            buf_ok = io.StringIO()
            with contextlib.redirect_stdout(buf_ok):
                rc_ok = tpd.main([
                    "budget-check",
                    "--model", str(small_model),
                    "--baseline-apk-bytes", "70791959",
                    "--strict-target",
                    "--json",
                ])
            self.assertEqual(rc_ok, 0)
            rep_ok = json.loads(buf_ok.getvalue())
            self.assertTrue(rep_ok["passed"])
            self.assertLess(rep_ok["delta_zip_bytes"], 0)

            # 不可压缩随机字节确保 deflate 压缩后仍超过 baseline_zip + 2.49 MiB 余量。
            huge_model = root / "huge.onnx"
            huge_model.write_bytes(os.urandom(12 * 1024 * 1024))
            buf_fail = io.StringIO()
            with contextlib.redirect_stdout(buf_fail):
                rc_fail = tpd.main([
                    "budget-check",
                    "--model", str(huge_model),
                    "--baseline-apk-bytes", "70791959",
                    "--json",
                ])
            self.assertEqual(rc_fail, 1)
            rep_fail = json.loads(buf_fail.getvalue())
            self.assertFalse(rep_fail["passed"])
            self.assertGreater(rep_fail["projected_apk_bytes"], 73400320)

    def test_update_manifest_dry_run_and_apply_lf_no_bom(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest_p = root / "manifest.json"
            model_p = root / "fish_n_640.onnx"
            payload = b"onnx-fake-binary-payload-v0.3"
            model_p.write_bytes(payload)
            expected_sha = hashlib.sha256(payload).hexdigest()

            initial = {
                "name": "petitmeow-resource",
                "models": [
                    {
                        "path": "resource/model/ocr/det.onnx",
                        "role": "ocr_det",
                        "size": 100,
                        "sha256": "0" * 64,
                    },
                    {
                        "path": "resource/model/detect/fishing/fish_n_640.onnx",
                        "role": "fish_shadow_detector",
                        "size": 999,
                        "sha256": "f" * 64,
                    },
                ],
            }
            initial_bytes = (json.dumps(initial, indent=2) + "\n").encode("utf-8")
            manifest_p.write_bytes(initial_bytes)

            # 默认 dry-run 不得修改磁盘文件。
            buf_dry = io.StringIO()
            with contextlib.redirect_stdout(buf_dry):
                rc_dry = tpd.main(["update-manifest", "--model", str(model_p), "--manifest", str(manifest_p)])
            self.assertEqual(rc_dry, 0)
            self.assertEqual(manifest_p.read_bytes(), initial_bytes)
            dry_res = json.loads(buf_dry.getvalue())
            self.assertEqual(dry_res["mode"], "dry-run")
            self.assertTrue(dry_res["changed"])
            self.assertEqual(dry_res["new_size"], len(payload))
            self.assertEqual(dry_res["new_sha256"], expected_sha)

            # 显式 --apply 写入 UTF-8 无 BOM 纯 LF，且不改动无关条目。
            buf_apply = io.StringIO()
            with contextlib.redirect_stdout(buf_apply):
                rc_apply = tpd.main([
                    "update-manifest",
                    "--model", str(model_p),
                    "--manifest", str(manifest_p),
                    "--apply",
                ])
            self.assertEqual(rc_apply, 0)
            raw_after = manifest_p.read_bytes()
            self.assertFalse(raw_after.startswith(b"\xef\xbb\xbf"))
            self.assertNotIn(b"\r", raw_after)
            updated = json.loads(raw_after.decode("utf-8"))
            self.assertEqual(updated["models"][0]["size"], 100)
            self.assertEqual(updated["models"][1]["size"], len(payload))
            self.assertEqual(updated["models"][1]["sha256"], expected_sha)

            with contextlib.redirect_stderr(io.StringIO()):
                rc_miss = tpd.main([
                    "update-manifest",
                    "--model", str(model_p),
                    "--manifest", str(manifest_p),
                    "--entry-path", "resource/model/does_not_exist.onnx",
                ])
            self.assertEqual(rc_miss, 1)

    def test_hud_scaling_letterbox_filter_and_decode_disambiguation(self) -> None:
        scaled = tpd.hud_mask_boxes_scaled(640, 360, self.schema["hud_mask_boxes_720"])
        self.assertEqual(scaled, [(0, 202, 196, 158), (480, 260, 160, 100)])

        # 1280x720 -> 640x640 letterbox: scale=0.5, pad_y=140, 有效区 y=140..500, 灰边 0..140 & 500..640 不触碰。
        lb = tpd.hud_mask_boxes_letterbox(640, 640, self.schema["hud_mask_boxes_720"])
        self.assertEqual(lb, [(0, 342, 196, 158), (480, 400, 160, 100)])
        for rx, ry, rw, rh in lb:
            self.assertGreaterEqual(ry, 140)
            self.assertLessEqual(ry + rh, 500)

        # 验证 80% 覆盖阈值过滤：完全/85% 遮挡剔除，50% 与未遮挡保留。
        bboxes_norm = [
            [560 / 640, 450 / 640, 80 / 640, 60 / 640],   # 100% 落入右下 HUD (480..640, 400..500)
            [520 / 640, 435 / 640, 40 / 640, 100 / 640],  # y=385..485 -> 85px/100px = 0.85 遮挡 -> 剔除
            [520 / 640, 400 / 640, 40 / 640, 80 / 640],   # y=360..440 -> 40px/80px = 0.50 遮挡 -> 保留
            [320 / 640, 300 / 640, 60 / 640, 40 / 640],   # 画面中央 -> 保留
        ]
        self.assertEqual(tpd.filter_hud_masked_boxes(bboxes_norm, lb, 640, 640, max_covered_ratio=0.80), [2, 3])

        # 验证重叠遮罩不会重复累加面积（两块 50% 几乎完全重合的遮罩实际并集为 60% < 80%）。
        overlap_masks = [(0, 0, 50, 100), (10, 0, 50, 100)]
        self.assertEqual(
            tpd.filter_hud_masked_boxes([[0.5, 0.5, 1.0, 1.0]], overlap_masks, 100, 100, max_covered_ratio=0.80),
            [0],
        )

        # [13, 6] (4+9 通道, N=6) 必须优先走 Ultralytics [4+C, N] 分支而非误入 end2end [N, 6]。
        mat_13x6 = [[0.0] * 6 for _ in range(13)]
        mat_13x6[0][2] = 320.0
        mat_13x6[1][2] = 240.0
        mat_13x6[2][2] = 40.0
        mat_13x6[3][2] = 20.0
        mat_13x6[4 + 3][2] = 0.91  # class 3 (coral)
        decoded_u = tpd.decode_yolo_output_2d(mat_13x6, num_classes=9, conf_threshold=0.25)
        self.assertEqual(len(decoded_u), 1)
        self.assertEqual(decoded_u[0][0], 3)
        self.assertAlmostEqual(decoded_u[0][1], 0.91, places=5)
        self.assertEqual(decoded_u[0][2], (300.0, 230.0, 340.0, 250.0))

        # 旧版 3 类 fish_n_640 ([7, 8400]) 在默认 9 类 schema 下也必须自动转置为 [N, 7]。
        mat_7x20 = [[0.0] * 20 for _ in range(7)]
        mat_7x20[0][5] = 200.0
        mat_7x20[1][5] = 180.0
        mat_7x20[2][5] = 30.0
        mat_7x20[3][5] = 24.0
        mat_7x20[4 + 2][5] = 0.88
        decoded_legacy = tpd.decode_yolo_output_2d(mat_7x20, num_classes=9, conf_threshold=0.25)
        self.assertEqual(len(decoded_legacy), 1)
        self.assertEqual(decoded_legacy[0][0], 2)
        self.assertAlmostEqual(decoded_legacy[0][1], 0.88, places=5)

        # end2end [N, 6] 过滤损坏超大/NaN 类别 ID。
        end2end = [
            [10.0, 20.0, 50.0, 60.0, 0.90, 1.0],
            [10.0, 20.0, 50.0, 60.0, 0.95, 1e20],
            [10.0, 20.0, 50.0, 60.0, 0.95, float("nan")],
        ]
        decoded_e = tpd.decode_yolo_output_2d(end2end, num_classes=9, conf_threshold=0.25)
        self.assertEqual(len(decoded_e), 1)
        self.assertEqual(decoded_e[0][0], 1)

        self.assertAlmostEqual(tpd.compute_box_iou_xyxy((0, 0, 10, 10), (0, 0, 10, 10)), 1.0)
        self.assertAlmostEqual(tpd.compute_box_iou_xyxy((0, 0, 10, 10), (10, 10, 20, 20)), 0.0)

        ref: List[List[tpd.DecodedDet]] = [[(0, 0.90, (10.0, 10.0, 50.0, 50.0))]]
        good_q: List[List[tpd.DecodedDet]] = [[(0, 0.88, (10.5, 10.0, 50.0, 50.0))]]
        bad_q: List[List[tpd.DecodedDet]] = [[(0, 0.70, (30.0, 30.0, 70.0, 70.0))]]
        self.assertTrue(tpd.evaluate_parity_summary(ref, good_q, max_score_diff=0.05, min_top1_iou=0.90)["passed"])
        self.assertFalse(tpd.evaluate_parity_summary(ref, bad_q, max_score_diff=0.05, min_top1_iou=0.90)["passed"])

        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = tpd.main(["check-env", "--json"])
        self.assertEqual(rc, 0)
        env = json.loads(buf.getvalue())
        self.assertEqual(env["recommended_rtx4060_8gib"]["batch"], 8)
        self.assertEqual(env["recommended_rtx4060_8gib"]["imgsz"], 640)

    def test_12_onnx_fp16_graph_transforms(self) -> None:
        import importlib.util

        if importlib.util.find_spec("onnx") is None or importlib.util.find_spec("onnxruntime") is None:
            self.skipTest("onnx / onnxruntime not installed in this interpreter")
        import numpy as np
        import onnx
        import onnxruntime as ort
        from onnx import TensorProto, helper, numpy_helper

        # 1. fp16-weights: initializer 同时声明在 graph.input（keep_initializers_as_inputs）时不得违反 SSA。
        w_arr = np.linspace(-0.5, 0.5, 128, dtype=np.float32).reshape(8, 16)
        w_init = numpy_helper.from_array(w_arr, name="W")
        g_wt = helper.make_graph(
            nodes=[helper.make_node("MatMul", ["X", "W"], ["Y"])],
            name="wt_ssa_test",
            inputs=[
                helper.make_tensor_value_info("X", TensorProto.FLOAT, [1, 8]),
                helper.make_tensor_value_info("W", TensorProto.FLOAT, [8, 16]),
            ],
            outputs=[helper.make_tensor_value_info("Y", TensorProto.FLOAT, [1, 16])],
            initializer=[w_init],
        )
        m_wt = helper.make_model(g_wt, opset_imports=[helper.make_opsetid("", 18)])
        m_wt_q = tpd.convert_model_fp16_weights(m_wt)
        onnx.checker.check_model(m_wt_q)
        self.assertNotIn("W", [i.name for i in m_wt_q.graph.input])
        sess_wt = ort.InferenceSession(m_wt_q.SerializeToString(), providers=["CPUExecutionProvider"])
        x_in = np.ones((1, 8), dtype=np.float32)
        y_out = sess_wt.run(None, {"X": x_in})[0]
        self.assertTrue(np.allclose(y_out, x_in @ w_arr, atol=1e-2))

        # 2. fp16: 覆盖动态 Concat 产出的 Resize scales（补 Cast to FLOAT）。
        if importlib.util.find_spec("onnxconverter_common") is None:
            self.skipTest("onnxconverter_common not installed")
        s_hi = numpy_helper.from_array(np.array([1.0, 1.0], dtype=np.float32), name="s_hi")
        s_lo = numpy_helper.from_array(np.array([2.0, 2.0], dtype=np.float32), name="s_lo")
        g_rs = helper.make_graph(
            nodes=[
                helper.make_node("Concat", ["s_hi", "s_lo"], ["dyn_scales"], axis=0),
                helper.make_node("Resize", ["X", "", "dyn_scales"], ["Y"], mode="nearest"),
            ],
            name="fp16_dyn_resize_test",
            inputs=[helper.make_tensor_value_info("X", TensorProto.FLOAT, [1, 1, 2, 2])],
            outputs=[helper.make_tensor_value_info("Y", TensorProto.FLOAT, [1, 1, 4, 4])],
            initializer=[s_hi, s_lo],
        )
        m_rs = helper.make_model(g_rs, opset_imports=[helper.make_opsetid("", 18)])
        m_rs_q = tpd.convert_model_fp16_safe(m_rs)
        onnx.checker.check_model(m_rs_q)
        sess_rs = ort.InferenceSession(m_rs_q.SerializeToString(), providers=["CPUExecutionProvider"])
        y_rs = sess_rs.run(None, {"X": np.ones((1, 1, 2, 2), dtype=np.float32)})[0]
        self.assertEqual(y_rs.shape, (1, 1, 4, 4))


if __name__ == "__main__":
    unittest.main()
