#!/usr/bin/env python3
"""RTX 4060 Laptop (8 GiB) training, pseudo-labeling, quantization & budget CLI.

Pure-stdlib importable CLI: heavy ML dependencies (``torch``, ``ultralytics``,
``onnx``, ``onnxruntime``, ``onnxconverter_common``) are lazy-imported strictly
inside ``train`` and ``quantize`` so ``--help``, ``check-env``, ``budget-check``,
``pseudo-label``, and ``update-manifest`` work without GPU packages installed.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import io
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple

SCRIPTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPTS_DIR.parent
DEFAULT_SCHEMA_PATH = SCRIPTS_DIR / "petit_detector_classes.json"
DEFAULT_MANIFEST_PATH = REPO_ROOT / "resource" / "manifest.json"
DEFAULT_PROBE_BIN = REPO_ROOT / "agent" / "build-host" / "petit_probe.exe"
DEFAULT_PI_ROOT = REPO_ROOT / "resource"
DEFAULT_RELEASE_APK = REPO_ROOT / "app" / "build" / "outputs" / "apk" / "release" / "app-release.apk"

# 与 Java/Gradle Zip 任务默认 Deflater.DEFAULT_COMPRESSION (-1 -> zlib 6) 对齐。
DEFAULT_ZIP_COMPRESS_LEVEL = 6
RTX4060_DEFAULTS = {
    "weights": "yolo11n.pt",
    "imgsz": 640,
    "batch": 8,
    "amp": True,
    "workers": 4,
    "epochs": 80,
    "opset": 17,
    "simplify": True,
}

ProbeRunnerFn = Callable[[Dict[str, Any]], Dict[str, Any]]
YoloRow = Tuple[int, float, float, float, float]
BoxXYXY = Tuple[float, float, float, float]
DecodedDet = Tuple[int, float, BoxXYXY]


def load_classes_schema(schema_path: Path = DEFAULT_SCHEMA_PATH) -> Dict[str, Any]:
    if not schema_path.is_file():
        raise FileNotFoundError(f"classes schema not found: {schema_path}")
    data = json.loads(schema_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or not isinstance(data.get("classes"), list):
        raise ValueError(f"invalid classes schema: {schema_path}")
    return data


def _atomic_write_text_lf(target: Path, text: str) -> None:
    normalized = text.replace("\r\n", "\n").replace("\r", "\n")
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".tmp_", suffix=target.suffix or ".tmp", dir=str(target.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(normalized.encode("utf-8"))
            fh.flush()
        os.replace(str(tmp_path), str(target))
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest().lower()


def measure_zip_deflate_size(path: Path, compress_level: int = DEFAULT_ZIP_COMPRESS_LEVEL) -> Tuple[int, int]:
    """Return ``(raw_bytes, zip_deflated_bytes)`` matching ``pi.zip`` entry math."""
    raw_bytes = path.stat().st_size
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=compress_level) as zf:
        zf.write(path, arcname=path.name)
        info = zf.getinfo(path.name)
        return raw_bytes, int(info.compress_size)


def evaluate_model_budget(
    model_path: Path,
    schema: Dict[str, Any],
    *,
    baseline_apk_bytes: Optional[int] = None,
    baseline_model_raw_bytes: Optional[int] = None,
    baseline_model_zip_bytes: Optional[int] = None,
    mode: str = "replace",
    compress_level: int = DEFAULT_ZIP_COMPRESS_LEVEL,
    strict_target: bool = False,
) -> Dict[str, Any]:
    if not model_path.is_file():
        raise FileNotFoundError(f"model file not found: {model_path}")
    if mode not in ("replace", "add"):
        raise ValueError(f"invalid budget mode '{mode}', expected 'replace' or 'add'")

    baseline = schema.get("baseline", {})
    apk_budget = int(schema["apk_budget_bytes"])
    target_raw_max = int(schema["target_model_raw_max_bytes"])
    target_zip_max = int(schema["target_model_zip_max_bytes"])
    base_apk = int(baseline_apk_bytes if baseline_apk_bytes is not None else baseline["apk_bytes"])
    base_raw = int(baseline_model_raw_bytes if baseline_model_raw_bytes is not None else baseline["model_raw_bytes"])
    base_zip = int(baseline_model_zip_bytes if baseline_model_zip_bytes is not None else baseline["model_zip_bytes"])

    raw_bytes, zip_bytes = measure_zip_deflate_size(model_path, compress_level=compress_level)
    delta_raw = raw_bytes - base_raw if mode == "replace" else raw_bytes
    delta_zip = zip_bytes - base_zip if mode == "replace" else zip_bytes
    # app/build.gradle.kts sets noCompress += "zip", so pi.zip delta lands 1:1 in APK size.
    projected_apk = base_apk + delta_zip
    headroom_bytes = apk_budget - projected_apk

    within_apk_budget = projected_apk <= apk_budget
    within_target_raw = raw_bytes <= target_raw_max
    within_target_zip = zip_bytes <= target_zip_max
    failures: List[str] = []
    if not within_apk_budget:
        failures.append(
            f"projected APK {projected_apk} B exceeds 70 MiB cap {apk_budget} B "
            f"(overflow {projected_apk - apk_budget} B)"
        )
    if strict_target and not within_target_raw:
        failures.append(f"raw model {raw_bytes} B exceeds target {target_raw_max} B")
    if strict_target and not within_target_zip:
        failures.append(f"zipped model {zip_bytes} B exceeds target {target_zip_max} B")

    return {
        "passed": not failures,
        "mode": mode,
        "model_name": model_path.name,
        "compress_level": compress_level,
        "raw_bytes": raw_bytes,
        "raw_mib": round(raw_bytes / (1024 * 1024), 3),
        "zip_bytes": zip_bytes,
        "zip_mib": round(zip_bytes / (1024 * 1024), 3),
        "baseline_model_raw_bytes": base_raw,
        "baseline_model_zip_bytes": base_zip,
        "delta_raw_bytes": delta_raw,
        "delta_zip_bytes": delta_zip,
        "baseline_apk_bytes": base_apk,
        "projected_apk_bytes": projected_apk,
        "projected_apk_mib": round(projected_apk / (1024 * 1024), 3),
        "apk_budget_bytes": apk_budget,
        "apk_headroom_bytes": headroom_bytes,
        "apk_headroom_mib": round(headroom_bytes / (1024 * 1024), 3),
        "target_model_raw_max_bytes": target_raw_max,
        "target_model_zip_max_bytes": target_zip_max,
        "within_apk_budget": within_apk_budget,
        "within_target_raw": within_target_raw,
        "within_target_zip": within_target_zip,
        "strict_target": strict_target,
        "failures": failures,
    }


def hud_mask_boxes_scaled(
    width: int,
    height: int,
    boxes_720: Sequence[Sequence[int]],
    ref_width: int = 1280,
    ref_height: int = 720,
) -> List[Tuple[int, int, int, int]]:
    """Map 1280x720 HUD exclusion rectangles ``[x, y, w, h]`` onto ``width x height``."""
    w = max(1, int(width))
    h = max(1, int(height))
    sx = w / float(ref_width)
    sy = h / float(ref_height)
    out: List[Tuple[int, int, int, int]] = []
    for box in boxes_720:
        bx, by, bw, bh = int(box[0]), int(box[1]), int(box[2]), int(box[3])
        x0 = max(0, min(w, int(math.floor(bx * sx))))
        y0 = max(0, min(h, int(math.floor(by * sy))))
        x1 = max(0, min(w, int(math.ceil((bx + bw) * sx))))
        y1 = max(0, min(h, int(math.ceil((by + bh) * sy))))
        if x1 > x0 and y1 > y0:
            out.append((x0, y0, x1 - x0, y1 - y0))
    return out


def hud_mask_boxes_letterbox(
    dst_w: int,
    dst_h: int,
    boxes_720: Sequence[Sequence[int]],
    ref_width: int = 1280,
    ref_height: int = 720,
) -> List[Tuple[int, int, int, int]]:
    """Map 1280x720 HUD boxes into a centered letterboxed ``dst_w x dst_h`` frame.

    Matches ``fish_onnx.cpp`` letterbox geometry (``scale = min(dst_w/ref_w, dst_h/ref_h)``
    with centered ``pad_x``/``pad_y``) and clamps strictly inside the active image
    rectangle so ``114`` gray border pads remain untouched.
    """
    w = max(1, int(dst_w))
    h = max(1, int(dst_h))
    rw = max(1, int(ref_width))
    rh = max(1, int(ref_height))
    scale = min(w / float(rw), h / float(rh))
    scaled_w = max(1, int(round(rw * scale)))
    scaled_h = max(1, int(round(rh * scale)))
    pad_x = (w - scaled_w) // 2
    pad_y = (h - scaled_h) // 2
    img_x1 = pad_x + scaled_w
    img_y1 = pad_y + scaled_h

    out: List[Tuple[int, int, int, int]] = []
    for box in boxes_720:
        bx, by, bw, bh = int(box[0]), int(box[1]), int(box[2]), int(box[3])
        x0 = max(pad_x, min(img_x1, pad_x + int(math.floor(bx * scale))))
        y0 = max(pad_y, min(img_y1, pad_y + int(math.floor(by * scale))))
        x1 = max(pad_x, min(img_x1, pad_x + int(math.ceil((bx + bw) * scale))))
        y1 = max(pad_y, min(img_y1, pad_y + int(math.ceil((by + bh) * scale))))
        if x1 > x0 and y1 > y0:
            out.append((x0, y0, x1 - x0, y1 - y0))
    return out


def _box_covered_ratio(
    box_xyxy: BoxXYXY,
    mask_boxes_px: Sequence[Tuple[int, int, int, int]],
) -> float:
    """Exact fraction of ``box_xyxy`` area covered by the union of ``mask_boxes_px``."""
    bx0, by0, bx1, by1 = box_xyxy
    area = max(0.0, bx1 - bx0) * max(0.0, by1 - by0)
    if area <= 0.0:
        return 1.0
    clips: List[BoxXYXY] = []
    for mx, my, mw, mh in mask_boxes_px:
        ix0, iy0 = max(bx0, float(mx)), max(by0, float(my))
        ix1, iy1 = min(bx1, float(mx + mw)), min(by1, float(my + mh))
        if ix1 > ix0 and iy1 > iy0:
            clips.append((ix0, iy0, ix1, iy1))
    if not clips:
        return 0.0
    if len(clips) == 1:
        c = clips[0]
        return ((c[2] - c[0]) * (c[3] - c[1])) / area
    # 使用 x 轴扫描线求多遮罩并集面积，避免重叠矩形重复累加。
    xs = sorted({x for c in clips for x in (c[0], c[2])})
    covered = 0.0
    for x_left, x_right in zip(xs, xs[1:]):
        if x_right <= x_left:
            continue
        intervals = sorted((c[1], c[3]) for c in clips if c[0] <= x_left and c[2] >= x_right)
        if not intervals:
            continue
        cur_y0, cur_y1 = intervals[0]
        span_y = 0.0
        for y0, y1 in intervals[1:]:
            if y0 <= cur_y1:
                cur_y1 = max(cur_y1, y1)
            else:
                span_y += cur_y1 - cur_y0
                cur_y0, cur_y1 = y0, y1
        span_y += cur_y1 - cur_y0
        covered += (x_right - x_left) * span_y
    return min(1.0, covered / area)


def filter_hud_masked_boxes(
    bboxes_xywh_norm: Sequence[Sequence[float]],
    mask_boxes_px: Sequence[Tuple[int, int, int, int]],
    img_w: int,
    img_h: int,
    *,
    max_covered_ratio: float = 0.80,
) -> List[int]:
    """Return kept indices of normalized ``[cx, cy, w, h]`` boxes with HUD overlap ``< max_covered_ratio``."""
    if img_w <= 0 or img_h <= 0:
        return []
    fw, fh = float(img_w), float(img_h)
    keep: List[int] = []
    for idx, row in enumerate(bboxes_xywh_norm):
        cx = float(row[0]) * fw
        cy = float(row[1]) * fh
        bw = float(row[2]) * fw
        bh = float(row[3]) * fh
        if not all(math.isfinite(v) for v in (cx, cy, bw, bh)):
            continue
        box = (cx - bw * 0.5, cy - bh * 0.5, cx + bw * 0.5, cy + bh * 0.5)
        if _box_covered_ratio(box, mask_boxes_px) < max_covered_ratio:
            keep.append(idx)
    return keep


def normalize_xywh_to_yolo(
    x: float,
    y: float,
    w: float,
    h: float,
    img_w: int,
    img_h: int,
) -> Optional[Tuple[float, float, float, float]]:
    """Clamp pixel ``[x, y, w, h]`` to image bounds and normalize to YOLO ``(cx, cy, nw, nh)``."""
    if img_w <= 0 or img_h <= 0 or w <= 0.0 or h <= 0.0:
        return None
    if not all(math.isfinite(v) for v in (x, y, w, h)):
        return None
    x0 = max(0.0, min(float(img_w), float(x)))
    y0 = max(0.0, min(float(img_h), float(y)))
    x1 = max(0.0, min(float(img_w), float(x + w)))
    y1 = max(0.0, min(float(img_h), float(y + h)))
    cw = x1 - x0
    ch = y1 - y0
    if cw <= 0.0 or ch <= 0.0:
        return None
    cx = max(0.0, min(1.0, (x0 + cw * 0.5) / float(img_w)))
    cy = max(0.0, min(1.0, (y0 + ch * 0.5) / float(img_h)))
    nw = max(0.0, min(1.0, cw / float(img_w)))
    nh = max(0.0, min(1.0, ch / float(img_h)))
    return (cx, cy, nw, nh)


def water_vision_to_yolo_rows(
    response: Dict[str, Any],
    img_w: int,
    img_h: int,
    *,
    beach_class_id: int = 3,
    min_conf: float = 0.0,
) -> List[YoloRow]:
    """Convert ``inspect_water_vision`` probe response into canonical YOLO label rows."""
    if not response.get("ok"):
        return []
    w = int(response.get("width") or img_w)
    h = int(response.get("height") or img_h)
    rows: List[YoloRow] = []

    for water_key in ("ocean", "river"):
        block = response.get(water_key)
        if not isinstance(block, dict):
            continue
        fishes = block.get("fishes")
        if not isinstance(fishes, list):
            continue
        for item in fishes:
            if not isinstance(item, dict):
                continue
            score = float(item.get("score", 1.0))
            if score < min_conf:
                continue
            box = item.get("box")
            if not isinstance(box, list) or len(box) < 4:
                continue
            norm = normalize_xywh_to_yolo(float(box[0]), float(box[1]), float(box[2]), float(box[3]), w, h)
            if norm is not None:
                rows.append((0, norm[0], norm[1], norm[2], norm[3]))

    collectibles = response.get("beach_collectibles")
    if isinstance(collectibles, list):
        for item in collectibles:
            if not isinstance(item, dict):
                continue
            raw_score = item.get("score")
            if raw_score is not None and float(raw_score) < min_conf:
                continue
            box = item.get("box")
            if not isinstance(box, list) or len(box) < 4:
                continue
            norm = normalize_xywh_to_yolo(float(box[0]), float(box[1]), float(box[2]), float(box[3]), w, h)
            if norm is not None:
                rows.append((int(beach_class_id), norm[0], norm[1], norm[2], norm[3]))
    return rows


def nav_detect_to_yolo_rows(
    response: Dict[str, Any],
    img_w: int,
    img_h: int,
    *,
    min_conf: float = 0.25,
    default_tree_tiles: float = 1.5,
    default_building_tiles: float = 2.5,
) -> List[YoloRow]:
    """Convert ``nav_detect`` probe response into canonical YOLO label rows (classes 6..8)."""
    if not response.get("ok"):
        return []
    w = int(response.get("width") or img_w)
    h = int(response.get("height") or img_h)
    objects = response.get("objects")
    if not isinstance(objects, list) or w <= 0 or h <= 0:
        return []

    grid_w = int(response.get("grid_w") or 0)
    grid_h = int(response.get("grid_h") or 0)
    tile_w = (w / float(grid_w)) if grid_w > 0 else 32.0
    tile_h = (h / float(grid_h)) if grid_h > 0 else 32.0
    rows: List[YoloRow] = []

    for obj in objects:
        if not isinstance(obj, dict):
            continue
        conf = float(obj.get("confidence", 1.0))
        if conf < min_conf:
            continue
        species = str(obj.get("species", "")).strip().lower()
        oid = str(obj.get("id", "")).strip().lower()
        has_fruit = bool(obj.get("has_fruit_now", False))
        if species == "building" or oid.startswith("bldg"):
            cls_id = 8
            footprint = default_building_tiles
        elif has_fruit or "fruit" in species:
            cls_id = 7
            footprint = default_tree_tiles
        else:
            cls_id = 6
            footprint = default_tree_tiles

        px_box = obj.get("box") or obj.get("bbox_px")
        if isinstance(px_box, list) and len(px_box) >= 4:
            bx, by, bw, bh = float(px_box[0]), float(px_box[1]), float(px_box[2]), float(px_box[3])
        else:
            tx = obj.get("x")
            ty = obj.get("y")
            if tx is None or ty is None:
                continue
            bw = footprint * tile_w
            bh = footprint * tile_h
            bx = float(tx) * tile_w - bw * 0.5
            by = float(ty) * tile_h - bh * 0.5

        norm = normalize_xywh_to_yolo(bx, by, bw, bh, w, h)
        if norm is not None:
            rows.append((cls_id, norm[0], norm[1], norm[2], norm[3]))
    return rows


def format_yolo_line(row: YoloRow) -> str:
    cls_id, cx, cy, nw, nh = row
    return f"{int(cls_id)} {cx:.6f} {cy:.6f} {nw:.6f} {nh:.6f}"


def build_ultralytics_data_yaml(
    dataset_path: str,
    schema: Dict[str, Any],
    *,
    train_rel: str = "images",
    val_rel: str = "images",
) -> str:
    lines = [
        f"path: {dataset_path}",
        f"train: {train_rel}",
        f"val: {val_rel}",
        f"nc: {len(schema['classes'])}",
        "names:",
    ]
    for entry in sorted(schema["classes"], key=lambda c: int(c["id"])):
        lines.append(f"  {int(entry['id'])}: {entry['name']}")
    return "\n".join(lines) + "\n"


def make_probe_runner(probe_bin: Path, pi_root: Path, timeout_s: float = 5.0) -> ProbeRunnerFn:
    if not probe_bin.is_file():
        raise FileNotFoundError(f"petit_probe executable not found: {probe_bin}")
    cmd = [str(probe_bin), "--probe", "-", "--pi-root", str(pi_root)]

    def _run(req: Dict[str, Any]) -> Dict[str, Any]:
        proc = subprocess.run(
            cmd,
            input=json.dumps(req, ensure_ascii=False),
            text=True,
            encoding="utf-8",
            capture_output=True,
            timeout=timeout_s,
            check=False,
        )
        lines = (proc.stdout or "").strip().splitlines()
        if not lines:
            return {"ok": False, "error_code": f"empty_stdout_rc_{proc.returncode}"}
        try:
            parsed = json.loads(lines[-1])
        except json.JSONDecodeError:
            return {"ok": False, "error_code": "invalid_json"}
        return parsed if isinstance(parsed, dict) else {"ok": False, "error_code": "non_object_json"}

    return _run


def run_pseudo_label(
    images_dir: Path,
    out_dir: Optional[Path],
    schema: Dict[str, Any],
    runner: ProbeRunnerFn,
    *,
    ops: str = "both",
    beach_class: str = "coral",
    min_conf: float = 0.25,
    emit_data_yaml: bool = False,
    images_rel: Optional[str] = None,
) -> Dict[str, Any]:
    if not images_dir.is_dir():
        raise FileNotFoundError(f"images directory not found: {images_dir}")
    class_id_by_name = {str(c["name"]): int(c["id"]) for c in schema["classes"]}
    if beach_class not in ("coral", "shell"):
        raise ValueError(f"beach_class must be 'coral' or 'shell', got '{beach_class}'")
    beach_cls_id = class_id_by_name[beach_class]

    resolved_out = (images_dir.parent if emit_data_yaml else images_dir.parent / "pseudo_labels") if out_dir is None else out_dir
    train_rel = "images" if images_rel is None else images_rel.replace("\\", "/").strip()
    if emit_data_yaml:
        if not train_rel or Path(train_rel).is_absolute() or ".." in Path(train_rel).parts:
            raise ValueError(f"invalid --images-rel '{train_rel}'; must be a safe relative subdirectory")
        expected_imgs_dir = resolved_out / train_rel
        # Ultralytics 通过同级 images/ <-> labels/ 路径替换关联标注，写 data.yaml 前必须确保目录存在。
        if not expected_imgs_dir.is_dir():
            raise ValueError(
                f"--emit-data-yaml requires '{expected_imgs_dir}' to exist next to labels/; "
                f"omit --out-dir to default to '{images_dir.parent}' or pass --images-rel"
            )

    pngs = sorted(p for p in images_dir.iterdir() if p.is_file() and p.suffix.lower() == ".png")
    labels_dir = resolved_out / "labels" if emit_data_yaml else resolved_out
    labels_dir.mkdir(parents=True, exist_ok=True)

    counts_by_class: Dict[str, int] = {str(c["name"]): 0 for c in schema["classes"]}
    id_to_name = {int(c["id"]): str(c["name"]) for c in schema["classes"]}
    total_boxes = 0
    errors = 0
    ref_w, ref_h = int(schema["ref_resolution"][0]), int(schema["ref_resolution"][1])

    for png in pngs:
        rows: List[YoloRow] = []
        img_str = str(png.resolve())
        if ops in ("both", "water"):
            w_resp = runner({
                "op": "inspect_water_vision",
                "image_path": img_str,
                "mode": "both",
                "use_onnx": False,
                "include_beach_collectibles": True,
            })
            if w_resp.get("ok"):
                rows.extend(
                    water_vision_to_yolo_rows(w_resp, ref_w, ref_h, beach_class_id=beach_cls_id, min_conf=min_conf)
                )
            else:
                errors += 1
        if ops in ("both", "nav"):
            n_resp = runner({
                "op": "nav_detect",
                "image_path": img_str,
                "mode": "objects",
            })
            if n_resp.get("ok"):
                rows.extend(nav_detect_to_yolo_rows(n_resp, ref_w, ref_h, min_conf=min_conf))
            else:
                errors += 1

        content = "".join(format_yolo_line(r) + "\n" for r in rows)
        _atomic_write_text_lf(labels_dir / f"{png.stem}.txt", content)
        total_boxes += len(rows)
        for r in rows:
            counts_by_class[id_to_name[r[0]]] += 1

    yaml_path: Optional[Path] = None
    if emit_data_yaml:
        yaml_path = resolved_out / "data.yaml"
        # 写入绝对 POSIX 路径，防止 Ultralytics check_det_dataset 将相对 path 解析到全局 datasets_dir。
        abs_root = resolved_out.resolve().as_posix()
        _atomic_write_text_lf(
            yaml_path,
            build_ultralytics_data_yaml(abs_root, schema, train_rel=train_rel, val_rel=train_rel),
        )

    return {
        "ok": errors == 0,
        "images_processed": len(pngs),
        "total_boxes": total_boxes,
        "errors": errors,
        "counts_by_class": counts_by_class,
        "labels_dir": str(labels_dir),
        "data_yaml": str(yaml_path) if yaml_path is not None else None,
    }


def compute_box_iou_xyxy(a: BoxXYXY, b: BoxXYXY) -> float:
    ix0 = max(a[0], b[0])
    iy0 = max(a[1], b[1])
    ix1 = min(a[2], b[2])
    iy1 = min(a[3], b[3])
    iw = max(0.0, ix1 - ix0)
    ih = max(0.0, iy1 - iy0)
    inter = iw * ih
    area_a = max(0.0, a[2] - a[0]) * max(0.0, a[3] - a[1])
    area_b = max(0.0, b[2] - b[0]) * max(0.0, b[3] - b[1])
    union = area_a + area_b - inter
    if union <= 0.0:
        return 0.0
    return inter / union


def decode_yolo_output_2d(
    rows: Sequence[Sequence[float]],
    num_classes: int,
    conf_threshold: float = 0.25,
) -> List[DecodedDet]:
    """Decode squeezed 2D YOLO ONNX output (``[N, 6]``, ``[4+C, N]``, or ``[N, 4+C]``)."""
    if not rows:
        return []
    r_cnt = len(rows)
    c_cnt = len(rows[0])
    expected = 4 + num_classes
    dets: List[DecodedDet] = []

    # 对齐 fish_onnx.cpp：当 r_cnt == 4+C 且 4+C != 6（例如 [13, 6]）时优先按 Ultralytics [4+C, N] 解析。
    is_ultralytics_transposed = expected >= 5 and r_cnt == expected and expected != 6
    if c_cnt == 6 and not is_ultralytics_transposed:
        for row in rows:
            score = float(row[4])
            raw_cls = float(row[5])
            coords = (float(row[0]), float(row[1]), float(row[2]), float(row[3]))
            if (
                not math.isfinite(score)
                or score < conf_threshold
                or not math.isfinite(raw_cls)
                or raw_cls < -0.5
                or raw_cls > 1e6
                or not all(math.isfinite(v) for v in coords)
            ):
                continue
            dets.append((int(round(raw_cls)), score, coords))
    else:
        if (
            is_ultralytics_transposed
            or (r_cnt == expected and c_cnt != expected)
            or (c_cnt != expected and 5 <= r_cnt <= 128 and r_cnt < c_cnt)
        ):
            iter_rows = ([float(rows[k][j]) for k in range(r_cnt)] for j in range(c_cnt))
        elif c_cnt == expected or c_cnt > 4:
            iter_rows = ([float(v) for v in row] for row in rows)
        else:
            return []
        for vec in iter_rows:
            scores = vec[4:]
            best_cls = -1
            best_score = -math.inf
            for idx, sc in enumerate(scores):
                if math.isfinite(sc) and sc > best_score:
                    best_score = sc
                    best_cls = idx
            if best_cls < 0 or best_score < conf_threshold:
                continue
            cx, cy, bw, bh = vec[0], vec[1], vec[2], vec[3]
            if not all(math.isfinite(v) for v in (cx, cy, bw, bh)):
                continue
            dets.append((best_cls, best_score, (cx - bw * 0.5, cy - bh * 0.5, cx + bw * 0.5, cy + bh * 0.5)))

    dets.sort(key=lambda item: item[1], reverse=True)
    return dets


def evaluate_parity_summary(
    fp32_per_frame: Sequence[Sequence[DecodedDet]],
    quant_per_frame: Sequence[Sequence[DecodedDet]],
    *,
    max_score_diff: float,
    min_top1_iou: float,
    raw_tensor_max_abs_diff: Optional[float] = None,
) -> Dict[str, Any]:
    if len(fp32_per_frame) != len(quant_per_frame):
        raise ValueError("fp32 and quantized prediction frame counts differ")
    observed_score_diff = 0.0
    observed_min_iou: Optional[float] = None
    top1_compared = 0
    failures: List[str] = []

    for idx, (ref_dets, q_dets) in enumerate(zip(fp32_per_frame, quant_per_frame)):
        if not ref_dets and not q_dets:
            continue
        if bool(ref_dets) != bool(q_dets):
            top1 = ref_dets[0] if ref_dets else q_dets[0]
            observed_score_diff = max(observed_score_diff, abs(top1[1]))
            observed_min_iou = 0.0
            failures.append(f"frame {idx}: top-1 detection presence mismatch")
            continue
        r_cls, r_score, r_box = ref_dets[0]
        q_cls, q_score, q_box = q_dets[0]
        top1_compared += 1
        diff = abs(r_score - q_score)
        iou = compute_box_iou_xyxy(r_box, q_box)
        observed_score_diff = max(observed_score_diff, diff)
        observed_min_iou = iou if observed_min_iou is None else min(observed_min_iou, iou)
        if r_cls != q_cls:
            failures.append(f"frame {idx}: top-1 class changed {r_cls} -> {q_cls}")
        if diff > max_score_diff:
            failures.append(f"frame {idx}: score diff {diff:.4f} > {max_score_diff:.4f}")
        if iou < min_top1_iou:
            failures.append(f"frame {idx}: top-1 IoU {iou:.4f} < {min_top1_iou:.4f}")

    if raw_tensor_max_abs_diff is not None and top1_compared == 0 and not failures:
        observed_score_diff = max(observed_score_diff, float(raw_tensor_max_abs_diff))
        if raw_tensor_max_abs_diff > max_score_diff:
            failures.append(
                f"raw output max_abs_diff {raw_tensor_max_abs_diff:.4f} > {max_score_diff:.4f}"
            )

    return {
        "passed": not failures,
        "frames_evaluated": len(fp32_per_frame),
        "top1_compared": top1_compared,
        "max_score_diff": round(observed_score_diff, 6),
        "min_top1_iou": round(observed_min_iou, 6) if observed_min_iou is not None else None,
        "raw_tensor_max_abs_diff": round(raw_tensor_max_abs_diff, 6) if raw_tensor_max_abs_diff is not None else None,
        "thresholds": {"max_score_diff": max_score_diff, "min_top1_iou": min_top1_iou},
        "failures": failures,
    }


def update_manifest_entry(
    manifest_path: Path,
    model_path: Path,
    *,
    entry_path: Optional[str] = None,
    role: Optional[str] = None,
    source: Optional[str] = None,
    license_id: Optional[str] = None,
    apply: bool = False,
) -> Dict[str, Any]:
    if not manifest_path.is_file():
        raise FileNotFoundError(f"manifest not found: {manifest_path}")
    if not model_path.is_file():
        raise FileNotFoundError(f"model file not found: {model_path}")

    doc = json.loads(manifest_path.read_text(encoding="utf-8"))
    models = doc.get("models")
    if not isinstance(models, list):
        raise ValueError("manifest missing 'models' array")

    matches: List[Dict[str, Any]] = []
    if entry_path is not None:
        norm_target = entry_path.replace("\\", "/").strip()
        matches = [m for m in models if isinstance(m, dict) and str(m.get("path", "")).replace("\\", "/") == norm_target]
    elif role is not None:
        matches = [m for m in models if isinstance(m, dict) and str(m.get("role", "")) == role]
    else:
        base = model_path.name
        matches = [m for m in models if isinstance(m, dict) and Path(str(m.get("path", ""))).name == base]

    if len(matches) != 1:
        raise ValueError(f"expected exactly 1 matching model entry in manifest, found {len(matches)}")

    entry = matches[0]
    new_size = int(model_path.stat().st_size)
    new_sha = sha256_file(model_path)
    old_size = entry.get("size")
    old_sha = entry.get("sha256")
    changed = (old_size != new_size) or (str(old_sha or "").lower() != new_sha)

    entry["size"] = new_size
    entry["sha256"] = new_sha
    if source is not None and entry.get("source") != source:
        entry["source"] = source
        changed = True
    if license_id is not None and entry.get("license") != license_id:
        entry["license"] = license_id
        changed = True

    if apply:
        _atomic_write_text_lf(manifest_path, json.dumps(doc, indent=2, ensure_ascii=False) + "\n")

    return {
        "mode": "applied" if apply else "dry-run",
        "entry_path": entry.get("path"),
        "role": entry.get("role"),
        "changed": changed,
        "old_size": old_size,
        "new_size": new_size,
        "old_sha256": old_sha,
        "new_sha256": new_sha,
    }


def inspect_ml_environment() -> Dict[str, Any]:
    pkg_names = (
        "torch",
        "torchvision",
        "ultralytics",
        "onnx",
        "onnxslim",
        "onnxruntime",
        "onnxconverter_common",
        "numpy",
        "PIL",
    )
    packages: Dict[str, Dict[str, Any]] = {}
    for name in pkg_names:
        found = importlib.util.find_spec(name) is not None
        packages[name] = {"installed": found}

    cuda_info: Dict[str, Any] = {"torch_cuda_available": False, "device_count": 0, "devices": []}
    if packages["torch"]["installed"]:
        import torch  # type: ignore[import-not-found]

        packages["torch"]["version"] = getattr(torch, "__version__", "unknown")
        cuda_ok = bool(torch.cuda.is_available())
        cuda_info["torch_cuda_available"] = cuda_ok
        if cuda_ok:
            cnt = int(torch.cuda.device_count())
            cuda_info["device_count"] = cnt
            for idx in range(cnt):
                props = torch.cuda.get_device_properties(idx)
                cuda_info["devices"].append({
                    "index": idx,
                    "name": props.name,
                    "vram_mib": round(props.total_memory / (1024 * 1024), 1),
                })

    nvidia_smi_path = shutil.which("nvidia-smi")
    nvidia_gpus: List[str] = []
    if nvidia_smi_path:
        try:
            proc = subprocess.run(
                [nvidia_smi_path, "--query-gpu=name,memory.total,driver_version", "--format=csv,noheader"],
                text=True,
                encoding="utf-8",
                capture_output=True,
                timeout=5.0,
                check=False,
            )
            if proc.returncode == 0:
                nvidia_gpus = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip()]
        except (OSError, subprocess.TimeoutExpired):
            pass

    setup_commands = [
        "uv venv .venv-ml --python 3.12",
        r".\.venv-ml\Scripts\Activate.ps1",
        "uv pip install --index-url https://download.pytorch.org/whl/cu124 torch torchvision",
        "uv pip install ultralytics onnx onnxslim onnxruntime onnxconverter-common pillow",
    ]
    return {
        "python": sys.version.split()[0],
        "nvidia_smi_found": bool(nvidia_smi_path),
        "nvidia_gpus": nvidia_gpus,
        "packages": packages,
        "cuda": cuda_info,
        "recommended_rtx4060_8gib": dict(RTX4060_DEFAULTS),
        "setup_commands": setup_commands,
    }


def _cmd_check_env(args: argparse.Namespace) -> int:
    report = inspect_ml_environment()
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0
    print(f"Python: {report['python']}")
    print(f"nvidia-smi: {'found' if report['nvidia_smi_found'] else 'not found'}")
    for line in report["nvidia_gpus"]:
        print(f"  GPU: {line}")
    print("Packages:")
    for pkg, meta in report["packages"].items():
        status = "OK" if meta["installed"] else "MISSING"
        ver = f" ({meta['version']})" if "version" in meta else ""
        print(f"  - {pkg}: {status}{ver}")
    print(f"PyTorch CUDA available: {report['cuda']['torch_cuda_available']}")
    print("Recommended RTX 4060 Laptop (8 GiB VRAM) defaults:")
    print(f"  {json.dumps(report['recommended_rtx4060_8gib'])}")
    print("Setup instructions:")
    for cmd in report["setup_commands"]:
        print(f"  {cmd}")
    return 0


def _cmd_pseudo_label(args: argparse.Namespace) -> int:
    try:
        schema = load_classes_schema(args.classes_schema)
        runner = make_probe_runner(args.probe_bin, args.pi_root, timeout_s=args.timeout)
        summary = run_pseudo_label(
            args.images_dir,
            args.out_dir,
            schema,
            runner,
            ops=args.ops,
            beach_class=args.beach_class,
            min_conf=args.min_conf,
            emit_data_yaml=args.emit_data_yaml,
            images_rel=args.images_rel,
        )
    except (FileNotFoundError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(summary, indent=2, ensure_ascii=False))
    return 0 if summary["ok"] else 1


def _cmd_train(args: argparse.Namespace) -> int:
    try:
        from ultralytics import YOLO  # type: ignore[import-not-found]
    except ImportError:
        print("error: 'ultralytics' is not installed. Run 'python scripts/train_petit_detector.py check-env'.", file=sys.stderr)
        return 2

    schema = load_classes_schema(args.classes_schema)
    model = YOLO(args.weights)
    train_kwargs: Dict[str, Any] = {
        "data": str(args.data),
        "epochs": args.epochs,
        "imgsz": args.imgsz,
        "batch": args.batch,
        "workers": args.workers,
        "device": args.device,
        "amp": args.amp,
        "project": str(args.project),
        "name": args.name,
    }
    if args.hud_mask_aug:
        boxes_720 = schema["hud_mask_boxes_720"]
        ref_w, ref_h = int(schema["ref_resolution"][0]), int(schema["ref_resolution"][1])
        # 关闭 Mosaic 与水平翻转，确保 batch["img"] 保持未翻转 letterbox 几何，HUD 遮罩与真值框对齐。
        train_kwargs["mosaic"] = 0.0
        train_kwargs["fliplr"] = 0.0
        print(
            "notice: --hud-mask-aug enabled -> forcing mosaic=0.0 and fliplr=0.0 to preserve letterbox HUD alignment",
            file=sys.stderr,
        )

        def _mask_batch(trainer: Any) -> None:
            batch = getattr(trainer, "batch", None)
            if not isinstance(batch, dict) or "img" not in batch:
                return
            img = batch["img"]
            h, w = int(img.shape[-2]), int(img.shape[-1])
            mask_boxes = hud_mask_boxes_letterbox(w, h, boxes_720, ref_w, ref_h)
            for rx, ry, rw, rh in mask_boxes:
                img[..., ry:ry + rh, rx:rx + rw] = 0
            bboxes = batch.get("bboxes")
            if bboxes is None or len(bboxes) == 0:
                return
            bbox_rows = bboxes.detach().cpu().tolist() if hasattr(bboxes, "detach") else list(bboxes)
            keep = filter_hud_masked_boxes(bbox_rows, mask_boxes, w, h, max_covered_ratio=0.80)
            if len(keep) != len(bbox_rows):
                keep_mask = [False] * len(bbox_rows)
                for k in keep:
                    keep_mask[k] = True
                batch["bboxes"] = bboxes[keep_mask]
                if "cls" in batch:
                    batch["cls"] = batch["cls"][keep_mask]
                if "batch_idx" in batch:
                    batch["batch_idx"] = batch["batch_idx"][keep_mask]

        model.add_callback("on_train_batch_start", _mask_batch)

    model.train(**train_kwargs)

    if not args.export_onnx:
        return 0
    exported = Path(model.export(format="onnx", opset=args.opset, simplify=args.simplify, imgsz=args.imgsz))
    final_onnx = exported
    if args.export_out is not None:
        args.export_out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(exported, args.export_out)
        final_onnx = args.export_out

    out: Dict[str, Any] = {"exported_onnx": str(final_onnx)}
    if args.check_budget:
        budget = evaluate_model_budget(final_onnx, schema, strict_target=args.strict_target)
        out["budget"] = budget
        print(json.dumps(out, indent=2, ensure_ascii=False))
        return 0 if budget["passed"] else 1
    print(json.dumps(out, indent=2, ensure_ascii=False))
    return 0


def _load_letterbox_nchw(png_path: Path, imgsz: int, pad_value: int) -> Any:
    import numpy as np  # type: ignore[import-not-found]
    from PIL import Image  # type: ignore[import-not-found]

    with Image.open(png_path) as im:
        rgb = im.convert("RGB")
        ow, oh = rgb.size
        scale = min(imgsz / float(ow), imgsz / float(oh))
        nw, nh = max(1, int(round(ow * scale))), max(1, int(round(oh * scale)))
        resized = rgb.resize((nw, nh), Image.Resampling.BILINEAR)
        canvas = Image.new("RGB", (imgsz, imgsz), (pad_value, pad_value, pad_value))
        dx = (imgsz - nw) // 2
        dy = (imgsz - nh) // 2
        canvas.paste(resized, (dx, dy))
        arr = np.asarray(canvas, dtype=np.float32) / 255.0
        return np.transpose(arr, (2, 0, 1))[None, ...]


def _verify_onnx_parity(
    fp32_path: Path,
    quant_path: Path,
    schema: Dict[str, Any],
    *,
    sample_dir: Optional[Path],
    max_samples: int,
    max_score_diff: float,
    min_top1_iou: float,
    conf_threshold: float,
) -> Dict[str, Any]:
    import numpy as np  # type: ignore[import-not-found]
    import onnxruntime as ort  # type: ignore[import-not-found]

    imgsz = int(schema["input_size"])
    pad_val = int(schema.get("letterbox_pad_value", 114))
    num_classes = len(schema["classes"])

    inputs: List[Any] = []
    source_kind = "synthetic_seeded"
    if sample_dir is not None and sample_dir.is_dir():
        pngs = sorted(p for p in sample_dir.iterdir() if p.is_file() and p.suffix.lower() == ".png")[:max_samples]
        if pngs:
            inputs = [_load_letterbox_nchw(p, imgsz, pad_val) for p in pngs]
            source_kind = "sample_dir"
    if not inputs:
        rng = np.random.default_rng(42)
        inputs = [rng.random((1, 3, imgsz, imgsz), dtype=np.float32) for _ in range(max(1, min(max_samples, 4)))]

    sess_fp32 = ort.InferenceSession(str(fp32_path), providers=["CPUExecutionProvider"])
    sess_quant = ort.InferenceSession(str(quant_path), providers=["CPUExecutionProvider"])
    in_fp32 = sess_fp32.get_inputs()[0].name
    in_quant = sess_quant.get_inputs()[0].name

    fp32_dets: List[List[DecodedDet]] = []
    quant_dets: List[List[DecodedDet]] = []
    raw_max_diff = 0.0
    for tensor in inputs:
        ref_out = np.asarray(sess_fp32.run(None, {in_fp32: tensor})[0], dtype=np.float32)
        q_out = np.asarray(sess_quant.run(None, {in_quant: tensor})[0], dtype=np.float32)
        if ref_out.shape == q_out.shape:
            raw_max_diff = max(raw_max_diff, float(np.max(np.abs(ref_out - q_out))))
        ref_2d = np.squeeze(ref_out, axis=0) if ref_out.ndim == 3 else ref_out
        q_2d = np.squeeze(q_out, axis=0) if q_out.ndim == 3 else q_out
        fp32_dets.append(decode_yolo_output_2d(ref_2d.tolist(), num_classes, conf_threshold))
        quant_dets.append(decode_yolo_output_2d(q_2d.tolist(), num_classes, conf_threshold))

    summary = evaluate_parity_summary(
        fp32_dets,
        quant_dets,
        max_score_diff=max_score_diff,
        min_top1_iou=min_top1_iou,
        raw_tensor_max_abs_diff=raw_max_diff,
    )
    summary["input_source"] = source_kind
    return summary


def convert_model_fp16_safe(model: Any) -> Any:
    """Convert ONNX model to FP16 (FP32 I/O) while preserving FP32 Resize roi/scales."""
    import numpy as np  # type: ignore[import-not-found]
    from onnx import TensorProto, helper, numpy_helper  # type: ignore[import-not-found]
    from onnxconverter_common import float16  # type: ignore[import-not-found]

    resize_aux = {
        node.input[idx]
        for node in model.graph.node
        if node.op_type == "Resize"
        for idx in (1, 2)
        if idx < len(node.input) and node.input[idx]
    }
    model_fp16 = float16.convert_float_to_float16(
        model,
        keep_io_types=True,
        op_block_list=[],
        disable_shape_infer=True,
    )
    restored_fp32: set[str] = set()
    for node in model_fp16.graph.node:
        if node.op_type == "Constant" and any(o in resize_aux for o in node.output):
            for attr in node.attribute:
                if attr.name == "value" and attr.t.data_type == TensorProto.FLOAT16:
                    attr.t.CopyFrom(numpy_helper.from_array(numpy_helper.to_array(attr.t).astype(np.float32)))
                    restored_fp32.update(node.output)
                elif attr.name == "value" and attr.t.data_type == TensorProto.FLOAT:
                    restored_fp32.update(node.output)
    for init in model_fp16.graph.initializer:
        if init.name in resize_aux:
            if init.data_type == TensorProto.FLOAT16:
                init.CopyFrom(numpy_helper.from_array(numpy_helper.to_array(init).astype(np.float32), name=init.name))
            if init.data_type == TensorProto.FLOAT:
                restored_fp32.add(init.name)

    # 非 Constant/initializer 动态算子产出的 Resize roi/scales，在 Resize 前补 Cast(to=FLOAT)。
    dynamic_aux = resize_aux - restored_fp32
    if dynamic_aux:
        used_names = (
            {i.name for i in model_fp16.graph.initializer}
            | {i.name for i in model_fp16.graph.input}
            | {o.name for o in model_fp16.graph.output}
        )
        for n in model_fp16.graph.node:
            used_names.update(n.input)
            used_names.update(n.output)
        cast_cache: Dict[str, str] = {}
        rebuilt = []
        cast_idx = 0
        for node in model_fp16.graph.node:
            if node.op_type == "Resize":
                for idx in (1, 2):
                    if idx < len(node.input) and node.input[idx] in dynamic_aux:
                        src_name = node.input[idx]
                        fp32_name = cast_cache.get(src_name)
                        if fp32_name is None:
                            fp32_name = f"{src_name}__resize_fp32"
                            while fp32_name in used_names:
                                fp32_name += "_1"
                            used_names.add(fp32_name)
                            cast_cache[src_name] = fp32_name
                            rebuilt.append(
                                helper.make_node(
                                    "Cast",
                                    [src_name],
                                    [fp32_name],
                                    to=TensorProto.FLOAT,
                                    name=f"resize_aux_fp32_{cast_idx}",
                                )
                            )
                            cast_idx += 1
                        node.input[idx] = fp32_name
            rebuilt.append(node)
        del model_fp16.graph.node[:]
        model_fp16.graph.node.extend(rebuilt)

    del model_fp16.graph.value_info[:]
    return model_fp16


def convert_model_fp16_weights(model: Any) -> Any:
    """Store large FP32 initializers as FP16 with leading Cast-to-FP32 (SSA-safe)."""
    import numpy as np  # type: ignore[import-not-found]
    from onnx import TensorProto, helper, numpy_helper  # type: ignore[import-not-found]

    used_names = (
        {i.name for i in model.graph.initializer}
        | {i.name for i in model.graph.input}
        | {o.name for o in model.graph.output}
    )
    for node in model.graph.node:
        used_names.update(node.input)
        used_names.update(node.output)

    new_inits = []
    cast_nodes = []
    converted_names: set[str] = set()
    for init in model.graph.initializer:
        if init.data_type == TensorProto.FLOAT:
            arr = numpy_helper.to_array(init)
            if arr.size >= 64 and bool(np.all(np.isfinite(arr))) and float(np.max(np.abs(arr))) <= 65000.0:
                fp16_name = init.name + "__fp16"
                while fp16_name in used_names:
                    fp16_name += "_1"
                used_names.add(fp16_name)
                converted_names.add(init.name)
                new_inits.append(numpy_helper.from_array(arr.astype(np.float16), name=fp16_name))
                cast_nodes.append(
                    helper.make_node(
                        "Cast",
                        [fp16_name],
                        [init.name],
                        to=TensorProto.FLOAT,
                        name=f"deq_fp16_{len(cast_nodes)}",
                    )
                )
                continue
        new_inits.append(init)

    del model.graph.initializer[:]
    model.graph.initializer.extend(new_inits)
    if converted_names:
        kept_inputs = [inp for inp in model.graph.input if inp.name not in converted_names]
        del model.graph.input[:]
        model.graph.input.extend(kept_inputs)
    existing_nodes = list(model.graph.node)
    del model.graph.node[:]
    model.graph.node.extend(cast_nodes)
    model.graph.node.extend(existing_nodes)
    del model.graph.value_info[:]
    return model


def _cmd_quantize(args: argparse.Namespace) -> int:
    schema = load_classes_schema(args.classes_schema)
    if not args.input.is_file():
        print(f"error: input model not found: {args.input}", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".tmp_quant_", suffix=".onnx", dir=str(args.output.parent))
    os.close(fd)
    tmp_path = Path(tmp_name)
    try:
        if args.mode in ("fp16", "fp16-weights"):
            try:
                import numpy as _np  # noqa: F401  # type: ignore[import-not-found]
                import onnx  # type: ignore[import-not-found]
            except ImportError:
                print(
                    "error: 'onnx' and 'numpy' are required for fp16 / fp16-weights quantization. "
                    "Run 'python scripts/train_petit_detector.py check-env'.",
                    file=sys.stderr,
                )
                return 2
            model = onnx.load(str(args.input))
            if args.mode == "fp16":
                try:
                    import onnxconverter_common  # noqa: F401  # type: ignore[import-not-found]
                except ImportError:
                    print(
                        "error: 'onnxconverter-common' is required for fp16 quantization. "
                        "Run 'python scripts/train_petit_detector.py check-env'.",
                        file=sys.stderr,
                    )
                    return 2
                onnx.save(convert_model_fp16_safe(model), str(tmp_path))
            else:
                onnx.save(convert_model_fp16_weights(model), str(tmp_path))
        else:
            try:
                from onnxruntime.quantization import QuantType, quantize_dynamic  # type: ignore[import-not-found]
            except ImportError:
                print(
                    "error: 'onnxruntime' is required for int8-dynamic quantization. "
                    "Run 'python scripts/train_petit_detector.py check-env'.",
                    file=sys.stderr,
                )
                return 2
            quantize_dynamic(
                model_input=str(args.input),
                model_output=str(tmp_path),
                weight_type=QuantType.QUInt8,
            )

        budget = evaluate_model_budget(tmp_path, schema, strict_target=not args.allow_over_budget)
        parity: Optional[Dict[str, Any]] = None
        if args.verify_parity:
            default_diff = 0.05 if args.mode in ("fp16", "fp16-weights") else 0.12
            try:
                parity = _verify_onnx_parity(
                    args.input,
                    tmp_path,
                    schema,
                    sample_dir=args.sample_dir,
                    max_samples=args.max_samples,
                    max_score_diff=args.max_score_diff if args.max_score_diff is not None else default_diff,
                    min_top1_iou=args.min_top1_iou,
                    conf_threshold=args.conf_threshold,
                )
            except ImportError as exc:
                print(
                    f"error: parity verification requires numpy and onnxruntime ({exc}). "
                    "Run 'python scripts/train_petit_detector.py check-env'.",
                    file=sys.stderr,
                )
                return 2

        passed = budget["passed"] and (parity["passed"] if parity is not None else True)
        if passed:
            os.replace(str(tmp_path), str(args.output))
        report = {
            "passed": passed,
            "mode": args.mode,
            "output": str(args.output) if passed else None,
            "budget": budget,
            "parity": parity,
        }
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0 if passed else 1
    finally:
        tmp_path.unlink(missing_ok=True)


def _cmd_budget_check(args: argparse.Namespace) -> int:
    schema = load_classes_schema(args.classes_schema)
    apk_bytes = args.baseline_apk_bytes
    if apk_bytes is None and args.baseline_apk is not None:
        if not args.baseline_apk.is_file():
            print(f"error: baseline APK not found: {args.baseline_apk}", file=sys.stderr)
            return 1
        apk_bytes = int(args.baseline_apk.stat().st_size)
    elif apk_bytes is None and DEFAULT_RELEASE_APK.is_file():
        apk_bytes = int(DEFAULT_RELEASE_APK.stat().st_size)

    try:
        res = evaluate_model_budget(
            args.model,
            schema,
            baseline_apk_bytes=apk_bytes,
            baseline_model_raw_bytes=args.baseline_model_raw_bytes,
            baseline_model_zip_bytes=args.baseline_model_zip_bytes,
            mode=args.mode,
            compress_level=args.compress_level,
            strict_target=args.strict_target,
        )
    except (FileNotFoundError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(res, indent=2, ensure_ascii=False))
    else:
        status = "PASS" if res["passed"] else "FAIL"
        print(f"[{status}] {res['model_name']} (mode={res['mode']}, zip_level={res['compress_level']})")
        print(f"  raw:           {res['raw_bytes']:,} B ({res['raw_mib']:.3f} MiB)  delta={res['delta_raw_bytes']:+,} B  target<=6 MiB: {res['within_target_raw']}")
        print(f"  zip (deflate): {res['zip_bytes']:,} B ({res['zip_mib']:.3f} MiB)  delta={res['delta_zip_bytes']:+,} B  target<=5 MiB: {res['within_target_zip']}")
        print(
            f"  projected APK: {res['projected_apk_bytes']:,} B ({res['projected_apk_mib']:.3f} MiB) "
            f"/ {res['apk_budget_bytes']:,} B (70.000 MiB)  headroom={res['apk_headroom_bytes']:+,} B ({res['apk_headroom_mib']:+.3f} MiB)"
        )
        for msg in res["failures"]:
            print(f"  FAILURE: {msg}", file=sys.stderr)
    return 0 if res["passed"] else 1


def _cmd_update_manifest(args: argparse.Namespace) -> int:
    try:
        res = update_manifest_entry(
            args.manifest,
            args.model,
            entry_path=args.entry_path,
            role=args.role,
            source=args.source,
            license_id=args.license,
            apply=args.apply,
        )
    except (FileNotFoundError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="PetitMeow 9-class detector training, pseudo-labeling, quantization & APK budget CLI.",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_env = sub.add_parser("check-env", help="Inspect GPU, CUDA, ML packages and print RTX 4060 setup steps.")
    p_env.add_argument("--json", action="store_true", help="Print machine-readable JSON output.")
    p_env.set_defaults(func=_cmd_check_env)

    p_pl = sub.add_parser("pseudo-label", help="Bootstrap YOLO .txt labels via host petit_probe.exe.")
    p_pl.add_argument("--images-dir", type=Path, default=Path("datasets/mobile_golden/images"))
    p_pl.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="Output dir (default: <images-dir>/.. when --emit-data-yaml, else <images-dir>/../pseudo_labels).",
    )
    p_pl.add_argument(
        "--images-rel",
        default=None,
        help="Relative images subdir under --out-dir when --emit-data-yaml is set (default: images).",
    )
    p_pl.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    p_pl.add_argument("--pi-root", type=Path, default=DEFAULT_PI_ROOT)
    p_pl.add_argument("--classes-schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_pl.add_argument("--ops", choices=("both", "water", "nav"), default="both")
    p_pl.add_argument("--beach-class", choices=("coral", "shell"), default="coral")
    p_pl.add_argument("--min-conf", type=float, default=0.25)
    p_pl.add_argument("--emit-data-yaml", action="store_true")
    p_pl.add_argument("--timeout", type=float, default=5.0)
    p_pl.set_defaults(func=_cmd_pseudo_label)

    p_tr = sub.add_parser("train", help="Fine-tune Ultralytics YOLO with RTX 4060 8 GiB defaults & export ONNX.")
    p_tr.add_argument("--data", type=Path, required=True, help="Path to Ultralytics data.yaml.")
    p_tr.add_argument("--weights", default=RTX4060_DEFAULTS["weights"], help="Base weights (yolo11n.pt / yolov8n.pt).")
    p_tr.add_argument("--epochs", type=int, default=RTX4060_DEFAULTS["epochs"])
    p_tr.add_argument("--imgsz", type=int, default=RTX4060_DEFAULTS["imgsz"])
    p_tr.add_argument("--batch", type=int, default=RTX4060_DEFAULTS["batch"])
    p_tr.add_argument("--workers", type=int, default=RTX4060_DEFAULTS["workers"])
    p_tr.add_argument("--device", default="0")
    p_tr.add_argument("--amp", action=argparse.BooleanOptionalAction, default=True)
    p_tr.add_argument("--project", type=Path, default=Path("datasets/runs"))
    p_tr.add_argument("--name", default="petit_detector_v1")
    p_tr.add_argument("--hud-mask-aug", action="store_true", help="Zero out hud_mask_boxes_720 on training batches.")
    p_tr.add_argument("--export-onnx", action=argparse.BooleanOptionalAction, default=True)
    p_tr.add_argument("--opset", type=int, default=RTX4060_DEFAULTS["opset"])
    p_tr.add_argument("--simplify", action=argparse.BooleanOptionalAction, default=True)
    p_tr.add_argument("--export-out", type=Path, default=None)
    p_tr.add_argument("--classes-schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_tr.add_argument("--check-budget", action=argparse.BooleanOptionalAction, default=True)
    p_tr.add_argument("--strict-target", action="store_true")
    p_tr.set_defaults(func=_cmd_train)

    p_q = sub.add_parser("quantize", help="Quantize ONNX model (fp16 / fp16-weights / int8-dynamic) with parity & budget gates.")
    p_q.add_argument("--input", type=Path, required=True)
    p_q.add_argument("--output", type=Path, required=True)
    p_q.add_argument("--mode", choices=("fp16", "fp16-weights", "int8-dynamic"), required=True)
    p_q.add_argument("--verify-parity", action=argparse.BooleanOptionalAction, default=True)
    p_q.add_argument("--sample-dir", type=Path, default=None)
    p_q.add_argument("--max-samples", type=int, default=8)
    p_q.add_argument("--max-score-diff", type=float, default=None)
    p_q.add_argument("--min-top1-iou", type=float, default=0.90)
    p_q.add_argument("--conf-threshold", type=float, default=0.25)
    p_q.add_argument("--classes-schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_q.add_argument("--allow-over-budget", action="store_true", help="Check 70 MiB APK cap only (skip 6/5 MiB target).")
    p_q.set_defaults(func=_cmd_quantize)

    p_bc = sub.add_parser("budget-check", help="Check raw/zip size delta vs legacy fish_n_640.onnx and 70 MiB APK cap.")
    p_bc.add_argument("--model", type=Path, required=True)
    p_bc.add_argument("--classes-schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_bc.add_argument("--baseline-apk", type=Path, default=None)
    p_bc.add_argument("--baseline-apk-bytes", type=int, default=None)
    p_bc.add_argument("--baseline-model-raw-bytes", type=int, default=None)
    p_bc.add_argument("--baseline-model-zip-bytes", type=int, default=None)
    p_bc.add_argument("--mode", choices=("replace", "add"), default="replace")
    p_bc.add_argument("--compress-level", type=int, choices=range(1, 10), default=DEFAULT_ZIP_COMPRESS_LEVEL)
    p_bc.add_argument("--strict-target", action="store_true", help="Also fail if raw > 6 MiB or zip > 5 MiB.")
    p_bc.add_argument("--json", action="store_true")
    p_bc.set_defaults(func=_cmd_budget_check)

    p_um = sub.add_parser("update-manifest", help="Update SHA-256 & byte size in resource/manifest.json (dry-run default).")
    p_um.add_argument("--model", type=Path, required=True)
    p_um.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST_PATH)
    p_um.add_argument("--entry-path", default=None, help="Exact 'path' inside manifest models[].")
    p_um.add_argument("--role", default=None, help="Match model entry by 'role'.")
    p_um.add_argument("--source", default=None, help="Optional replacement 'source' string.")
    p_um.add_argument("--license", default=None, help="Optional replacement 'license' string.")
    mode_grp = p_um.add_mutually_exclusive_group()
    mode_grp.add_argument("--dry-run", dest="apply", action="store_false", help="Preview update without writing (default).")
    mode_grp.add_argument("--apply", dest="apply", action="store_true", help="Write updated manifest atomically (UTF-8 LF).")
    p_um.set_defaults(apply=False, func=_cmd_update_manifest)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
