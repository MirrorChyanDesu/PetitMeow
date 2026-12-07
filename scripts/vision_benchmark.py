#!/usr/bin/env python3
"""Offline/on-device anonymous vision benchmark harness for PetitMeow.

Stdlib-only Python 3 CLI that drives either host ``petit_probe.exe`` or on-device
``adb shell timeout <sec> <libpetit_agent.so> --probe -`` over a local gitignored
dataset manifest (default ``datasets/mobile_golden/manifest.json``).

Outputs strictly anonymous JSON matching ``scripts/vision_benchmark.schema.json``
(zero raw image data, zero absolute paths, zero UID/nickname/island strings) and
enforces a ``0 FP`` hard gate (exit code 1 on any gate failure).
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import math
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple

SCHEMA_VERSION = 1
DEFAULT_MANIFEST = "datasets/mobile_golden/manifest.json"
DEFAULT_DEVICE_BIN = "/data/local/tmp/libpetit_agent.so"
DEFAULT_DEVICE_PI_ROOT = "/data/local/tmp/petit_resource"
SAFE_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,96}$")
FORBIDDEN_REPORT_KEYS = frozenset({
    "image",
    "image_base64",
    "image_bytes",
    "image_path",
    "raw_pixels",
    "uid",
    "player_uid",
    "nickname",
    "island_name",
    "ocr_text",
})

ProbeInvokeFn = Callable[[Dict[str, Any]], Tuple[Dict[str, Any], float]]


@dataclass(frozen=True)
class SampleSpec:
    sample_id: str
    image_path: str
    category: str
    op: str
    request: Dict[str, Any]
    expected: Dict[str, Any]


def sanitize_sample_id(raw: Any, fallback_index: int) -> str:
    if isinstance(raw, str):
        cleaned = re.sub(r"[^A-Za-z0-9._-]+", "_", raw.strip())
        cleaned = cleaned.strip("._-")[:96]
        if cleaned and SAFE_ID_RE.match(cleaned):
            return cleaned
    return f"sample_{fallback_index:04d}"


def sanitize_token(raw: Any, fallback: str, max_len: int = 64) -> str:
    if isinstance(raw, str):
        cleaned = re.sub(r"[^A-Za-z0-9._:/-]+", "_", raw.strip())[:max_len]
        if cleaned:
            return cleaned
    return fallback


def compute_percentile(sorted_vals: Sequence[float], q: float) -> float:
    if not sorted_vals:
        return 0.0
    if len(sorted_vals) == 1:
        return float(sorted_vals[0])
    q_clamped = max(0.0, min(1.0, float(q)))
    pos = q_clamped * (len(sorted_vals) - 1)
    lo = int(math.floor(pos))
    hi = int(math.ceil(pos))
    if lo == hi:
        return float(sorted_vals[lo])
    frac = pos - lo
    return float(sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * frac)


def summarize_latencies(values_ms: Sequence[float]) -> Dict[str, Any]:
    clean = sorted(max(0.0, float(v)) for v in values_ms if math.isfinite(v))
    if not clean:
        return {
            "count": 0,
            "min_ms": 0.0,
            "mean_ms": 0.0,
            "p50_ms": 0.0,
            "p95_ms": 0.0,
            "max_ms": 0.0,
        }
    return {
        "count": len(clean),
        "min_ms": round(clean[0], 3),
        "mean_ms": round(sum(clean) / len(clean), 3),
        "p50_ms": round(compute_percentile(clean, 0.50), 3),
        "p95_ms": round(compute_percentile(clean, 0.95), 3),
        "max_ms": round(clean[-1], 3),
    }


def extract_field_path(payload: Dict[str, Any], path: str) -> Any:
    cur: Any = payload
    for part in path.split("."):
        if not part:
            continue
        if isinstance(cur, dict) and part in cur:
            cur = cur[part]
        else:
            return None
    return cur


def default_field_for_op(op: str, category: str) -> str:
    if op == "inspect_water_vision":
        if "river" in category:
            return "river.fishes"
        if "fish" in category:
            return "ocean.fishes"
        return "beach_collectibles"
    if op == "detect_incoming_call":
        return "detected"
    if op == "match_template_region":
        return "score"
    if op == "detect_game_state":
        cat_map = {
            "bite": "has_bite_icon",
            "bite_ring": "has_cast_gold_ring",
            "dialogue": "has_dialogue_bubble",
            "jump": "has_jump_prompt",
            "pickup": "pickup_hit",
            "tongs": "yellow_catch.tongs_hit",
            "bug": "yellow_catch.bug_hit",
            "beacon": "beacon.detected",
            "incoming_call": "incoming_call.detected",
            "bobber": "bobber.state",
        }
        return cat_map.get(category, "has_bite_icon")
    return "ok"


def _item_center(item: Any) -> Optional[Tuple[float, float]]:
    if not isinstance(item, dict):
        return None
    ctr = item.get("center")
    if isinstance(ctr, list) and len(ctr) >= 2:
        try:
            return float(ctr[0]), float(ctr[1])
        except (TypeError, ValueError):
            return None
    box = item.get("box")
    if isinstance(box, list) and len(box) >= 4:
        try:
            return float(box[0]) + float(box[2]) * 0.5, float(box[1]) + float(box[3]) * 0.5
        except (TypeError, ValueError):
            return None
    return None


def evaluate_prediction(
    response: Dict[str, Any],
    sample: SampleSpec,
) -> Tuple[bool, int, Optional[bool]]:
    """Return ``(predicted_positive, predicted_count, center_match)``."""
    exp = sample.expected
    field = str(exp.get("field") or default_field_for_op(sample.op, sample.category))
    val = extract_field_path(response, field)

    min_count = int(exp.get("min_count", 1))
    min_score = exp.get("min_score")
    equals = exp.get("equals")
    not_equals = exp.get("not_equals")

    predicted_count = 0
    predicted_positive = False
    center_match: Optional[bool] = None
    items_for_center: List[Any] = []

    if equals is not None:
        predicted_positive = (val == equals)
        predicted_count = 1 if predicted_positive else 0
    elif not_equals is not None:
        predicted_positive = (val is not None and val != not_equals)
        predicted_count = 1 if predicted_positive else 0
    elif isinstance(val, bool):
        predicted_positive = val
        predicted_count = 1 if val else 0
    elif isinstance(val, list):
        filtered = val
        if min_score is not None:
            thr = float(min_score)
            filtered = [
                it for it in val
                if isinstance(it, dict) and float(it.get("score", it.get("saliency", 0.0))) >= thr
            ]
        predicted_count = len(filtered)
        predicted_positive = predicted_count >= max(1, min_count)
        items_for_center = filtered
    elif isinstance(val, dict):
        if min_score is not None:
            score_v = float(val.get("score", val.get("cc_score", 0.0)))
            predicted_positive = score_v >= float(min_score)
        else:
            predicted_positive = True
        predicted_count = 1 if predicted_positive else 0
        items_for_center = [val]
    elif isinstance(val, (int, float)):
        if min_score is not None:
            predicted_positive = float(val) >= float(min_score)
            predicted_count = 1 if predicted_positive else 0
        else:
            predicted_count = max(0, int(val))
            predicted_positive = predicted_count >= max(1, min_count)
    elif isinstance(val, str):
        predicted_positive = bool(val) and val.lower() != "none"
        predicted_count = 1 if predicted_positive else 0

    # Optional spatial hit verification for positive ground-truth boxes/centers.
    exp_center = exp.get("expected_center")
    if isinstance(exp_center, list) and len(exp_center) >= 2 and bool(exp.get("positive", False)):
        max_dist = float(exp.get("max_center_dist_px", 80.0))
        tx, ty = float(exp_center[0]), float(exp_center[1])
        matched = False
        for it in items_for_center:
            pt = _item_center(it)
            if pt is not None and math.hypot(pt[0] - tx, pt[1] - ty) <= max_dist:
                matched = True
                break
        center_match = matched
        if not matched:
            predicted_positive = False

    return predicted_positive, predicted_count, center_match


def load_manifest(manifest_path: Path, dataset_root: Optional[Path] = None) -> Tuple[str, List[SampleSpec]]:
    if not manifest_path.is_file():
        raise ValueError(f"manifest not found: {manifest_path.name}")
    raw_text = manifest_path.read_text(encoding="utf-8")
    data = json.loads(raw_text)
    if not isinstance(data, dict):
        raise ValueError("manifest root must be a JSON object")
    samples_raw = data.get("samples")
    if not isinstance(samples_raw, list):
        raise ValueError("manifest 'samples' must be a list")

    base_dir = dataset_root if dataset_root is not None else manifest_path.parent
    dataset_name = sanitize_token(data.get("dataset_name"), manifest_path.parent.name or "mobile_golden", 128)
    specs: List[SampleSpec] = []
    for idx, entry in enumerate(samples_raw, start=1):
        if not isinstance(entry, dict):
            raise ValueError(f"sample #{idx} must be an object")
        raw_img = entry.get("image_path")
        if not isinstance(raw_img, str) or not raw_img.strip():
            raise ValueError(f"sample #{idx} missing 'image_path'")
        img_p = Path(raw_img)
        if not img_p.is_absolute() and not raw_img.startswith("/"):
            resolved = (base_dir / img_p).resolve()
            img_str = str(resolved)
        else:
            img_str = raw_img

        op = sanitize_token(entry.get("op"), "inspect_water_vision")
        category = sanitize_token(entry.get("category"), "default")
        req = entry.get("request")
        req_dict = dict(req) if isinstance(req, dict) else {}
        exp = entry.get("expected")
        exp_dict = dict(exp) if isinstance(exp, dict) else {"positive": False}
        sid = sanitize_sample_id(entry.get("id"), idx)
        specs.append(SampleSpec(sid, img_str, category, op, req_dict, exp_dict))
    return dataset_name, specs


def make_host_invoker(
    probe_bin: Path,
    pi_root: Path,
    overrides_dir: Optional[Path] = None,
    timeout_s: float = 5.0,
) -> ProbeInvokeFn:
    cmd = [str(probe_bin), "--probe", "-", "--pi-root", str(pi_root)]
    if overrides_dir is not None:
        cmd.extend(["--overrides-dir", str(overrides_dir)])

    def _invoke(request_obj: Dict[str, Any]) -> Tuple[Dict[str, Any], float]:
        payload = json.dumps(request_obj, ensure_ascii=False)
        t0 = time.perf_counter()
        try:
            proc = subprocess.run(
                cmd,
                input=payload,
                text=True,
                encoding="utf-8",
                capture_output=True,
                timeout=timeout_s,
                check=False,
            )
        except subprocess.TimeoutExpired:
            elapsed = (time.perf_counter() - t0) * 1000.0
            return {"ok": False, "error_code": "timeout"}, elapsed
        except OSError:
            elapsed = (time.perf_counter() - t0) * 1000.0
            return {"ok": False, "error_code": "exec_error"}, elapsed
        elapsed = (time.perf_counter() - t0) * 1000.0
        line = (proc.stdout or "").strip().splitlines()
        if not line:
            return {"ok": False, "error_code": f"empty_stdout_rc_{proc.returncode}"}, elapsed
        try:
            parsed = json.loads(line[-1])
        except json.JSONDecodeError:
            return {"ok": False, "error_code": "invalid_json"}, elapsed
        if not isinstance(parsed, dict):
            return {"ok": False, "error_code": "invalid_response_type"}, elapsed
        return parsed, elapsed

    return _invoke


def make_adb_invoker(
    serial: Optional[str] = None,
    device_bin: str = DEFAULT_DEVICE_BIN,
    device_pi_root: str = DEFAULT_DEVICE_PI_ROOT,
    timeout_s: float = 5.0,
) -> ProbeInvokeFn:
    timeout_int = max(1, int(math.ceil(timeout_s)))
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend([
        "shell",
        "timeout",
        str(timeout_int),
        device_bin,
        "--probe",
        "-",
        "--pi-root",
        device_pi_root,
    ])

    def _invoke(request_obj: Dict[str, Any]) -> Tuple[Dict[str, Any], float]:
        payload = json.dumps(request_obj, ensure_ascii=False)
        t0 = time.perf_counter()
        try:
            proc = subprocess.run(
                cmd,
                input=payload,
                text=True,
                encoding="utf-8",
                capture_output=True,
                timeout=timeout_s + 2.0,
                check=False,
            )
        except subprocess.TimeoutExpired:
            elapsed = (time.perf_counter() - t0) * 1000.0
            return {"ok": False, "error_code": "adb_timeout"}, elapsed
        except OSError:
            elapsed = (time.perf_counter() - t0) * 1000.0
            return {"ok": False, "error_code": "adb_exec_error"}, elapsed
        elapsed = (time.perf_counter() - t0) * 1000.0
        lines = [ln.strip() for ln in (proc.stdout or "").splitlines() if ln.strip()]
        for ln in reversed(lines):
            if ln.startswith("{") and ln.endswith("}"):
                try:
                    parsed = json.loads(ln)
                    if isinstance(parsed, dict):
                        return parsed, elapsed
                except json.JSONDecodeError:
                    pass
        return {"ok": False, "error_code": f"adb_bad_output_rc_{proc.returncode}"}, elapsed

    return _invoke


def build_metrics_block(records: Sequence[Dict[str, Any]], latencies_ms: Sequence[float]) -> Dict[str, Any]:
    tp = sum(1 for r in records if r["outcome"] == "tp")
    fn = sum(1 for r in records if r["outcome"] == "fn")
    fp = sum(1 for r in records if r["outcome"] == "fp")
    tn = sum(1 for r in records if r["outcome"] == "tn")
    errors = sum(1 for r in records if r["outcome"] == "error")
    positives = sum(1 for r in records if r["expected_positive"])
    negatives = len(records) - positives
    recall = (tp / positives) if positives > 0 else 1.0
    precision = (tp / (tp + fp)) if (tp + fp) > 0 else 1.0
    fpr = (fp / negatives) if negatives > 0 else 0.0
    return {
        "total_samples": len(records),
        "positives": positives,
        "negatives": negatives,
        "tp": tp,
        "fn": fn,
        "fp": fp,
        "tn": tn,
        "errors": errors,
        "recall": round(recall, 4),
        "precision": round(precision, 4),
        "fpr": round(fpr, 4),
        "latency_ms": summarize_latencies(latencies_ms),
    }


def assert_report_anonymous(report: Any) -> None:
    """Guardrail verifying zero forbidden PII / raw image keys appear anywhere."""
    if isinstance(report, dict):
        for k, v in report.items():
            if str(k).lower() in FORBIDDEN_REPORT_KEYS:
                raise AssertionError(f"forbidden non-anonymous key in report: {k}")
            assert_report_anonymous(v)
    elif isinstance(report, list):
        for item in report:
            assert_report_anonymous(item)


def run_benchmark(
    dataset_name: str,
    samples: Sequence[SampleSpec],
    invoker: ProbeInvokeFn,
    runner_mode: str = "host",
    repeat: int = 1,
    warmup: int = 0,
    max_fp: int = 0,
    min_recall: Optional[float] = None,
    max_p95_ms: Optional[float] = None,
) -> Dict[str, Any]:
    repeat = max(1, int(repeat))
    warmup = max(0, int(warmup))
    max_fp = max(0, int(max_fp))

    if warmup > 0 and samples:
        first = samples[0]
        wreq = dict(first.request)
        wreq["op"] = first.op
        wreq["image_path"] = first.image_path
        for _ in range(warmup):
            invoker(wreq)

    results: List[Dict[str, Any]] = []
    all_latencies: List[float] = []
    cat_records: Dict[str, List[Dict[str, Any]]] = {}
    cat_latencies: Dict[str, List[float]] = {}

    for sample in samples:
        req = dict(sample.request)
        req["op"] = sample.op
        req["image_path"] = sample.image_path

        sample_lats: List[float] = []
        last_resp: Dict[str, Any] = {"ok": False, "error_code": "no_run"}
        for _ in range(repeat):
            resp, elapsed_ms = invoker(req)
            last_resp = resp
            sample_lats.append(max(0.0, float(elapsed_ms)))

        median_lat = round(compute_percentile(sorted(sample_lats), 0.50), 3)
        expected_pos = bool(sample.expected.get("positive", False))
        ok = bool(last_resp.get("ok", False))

        if not ok:
            err_code = sanitize_token(last_resp.get("error_code"), "probe_error", 64)
            rec: Dict[str, Any] = {
                "id": sample.sample_id,
                "category": sample.category,
                "op": sample.op,
                "expected_positive": expected_pos,
                "predicted_positive": False,
                "predicted_count": 0,
                "outcome": "error",
                "latency_ms": median_lat,
                "ok": False,
                "center_match": None,
                "error_code": err_code,
            }
        else:
            pred_pos, pred_cnt, center_match = evaluate_prediction(last_resp, sample)
            if expected_pos and pred_pos:
                outcome = "tp"
            elif expected_pos and not pred_pos:
                outcome = "fn"
            elif not expected_pos and pred_pos:
                outcome = "fp"
            else:
                outcome = "tn"
            rec = {
                "id": sample.sample_id,
                "category": sample.category,
                "op": sample.op,
                "expected_positive": expected_pos,
                "predicted_positive": pred_pos,
                "predicted_count": int(pred_cnt),
                "outcome": outcome,
                "latency_ms": median_lat,
                "ok": True,
                "center_match": center_match,
                "error_code": None,
            }

        results.append(rec)
        all_latencies.extend(sample_lats)
        cat_records.setdefault(sample.category, []).append(rec)
        cat_latencies.setdefault(sample.category, []).extend(sample_lats)

    summary = build_metrics_block(results, all_latencies)
    by_category = {
        cat: build_metrics_block(cat_records[cat], cat_latencies[cat])
        for cat in sorted(cat_records.keys())
    }

    failures: List[str] = []
    if summary["fp"] > max_fp:
        failures.append(f"fp={summary['fp']} exceeds max_fp={max_fp}")
    if summary["errors"] > 0:
        failures.append(f"errors={summary['errors']} exceeds 0")
    if min_recall is not None and summary["positives"] > 0 and summary["recall"] < float(min_recall):
        failures.append(f"recall={summary['recall']:.4f} below min_recall={float(min_recall):.4f}")
    if max_p95_ms is not None and summary["latency_ms"]["p95_ms"] > float(max_p95_ms):
        failures.append(
            f"p95_ms={summary['latency_ms']['p95_ms']:.3f} exceeds max_p95_ms={float(max_p95_ms):.3f}"
        )

    now_utc = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    report: Dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "generated_at_utc": now_utc,
        "dataset_name": dataset_name,
        "runner_mode": runner_mode if runner_mode in ("host", "adb", "mock") else "host",
        "repeat": repeat,
        "warmup": warmup,
        "gate": {
            "passed": len(failures) == 0,
            "max_fp": max_fp,
            "min_recall": round(float(min_recall), 4) if min_recall is not None else None,
            "max_p95_ms": round(float(max_p95_ms), 3) if max_p95_ms is not None else None,
            "failures": failures,
        },
        "summary": summary,
        "by_category": by_category,
        "results": results,
    }
    assert_report_anonymous(report)
    return report


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    repo_root = Path(__file__).resolve().parent.parent
    default_probe = repo_root / "agent" / "build-host" / (
        "petit_probe.exe" if os.name == "nt" else "petit_probe"
    )
    parser = argparse.ArgumentParser(
        description="Run anonymous PetitMeow mobile vision benchmark over a local manifest."
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=repo_root / DEFAULT_MANIFEST,
        help="Path to local gitignored manifest JSON (default: datasets/mobile_golden/manifest.json)",
    )
    parser.add_argument(
        "--dataset-root",
        type=Path,
        default=None,
        help="Base directory for relative image_path entries (default: manifest parent dir)",
    )
    parser.add_argument(
        "--probe-bin",
        type=Path,
        default=default_probe,
        help="Path to host petit_probe executable",
    )
    parser.add_argument(
        "--pi-root",
        type=Path,
        default=repo_root / "resource",
        help="Path to resource pi_root directory for host probe",
    )
    parser.add_argument(
        "--overrides-dir",
        type=Path,
        default=None,
        help="Optional overrides directory for host probe",
    )
    parser.add_argument(
        "--adb",
        action="store_true",
        help="Run probe on Android device via 'adb shell timeout ... libpetit_agent.so --probe -'",
    )
    parser.add_argument("--serial", type=str, default=None, help="Optional ADB device serial")
    parser.add_argument("--device-bin", type=str, default=DEFAULT_DEVICE_BIN)
    parser.add_argument("--device-pi-root", type=str, default=DEFAULT_DEVICE_PI_ROOT)
    parser.add_argument("--timeout-s", type=float, default=5.0, help="Per-invocation timeout in seconds")
    parser.add_argument("--repeat", type=int, default=1, help="Repetitions per sample for timing")
    parser.add_argument("--warmup", type=int, default=0, help="Warmup probe calls before timing")
    parser.add_argument("--max-fp", type=int, default=0, help="Hard false-positive ceiling (default: 0)")
    parser.add_argument("--min-recall", type=float, default=None, help="Optional minimum recall gate [0..1]")
    parser.add_argument("--max-p95-ms", type=float, default=None, help="Optional maximum P95 latency (ms)")
    parser.add_argument("--output", type=Path, default=None, help="Write anonymous JSON report to path")
    parser.add_argument("--quiet", action="store_true", help="Suppress human-readable stderr summary")
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    try:
        dataset_name, samples = load_manifest(args.manifest, args.dataset_root)
    except (ValueError, OSError, json.JSONDecodeError) as exc:
        print(f"error: failed to load manifest: {exc}", file=sys.stderr)
        return 2

    if args.adb:
        invoker = make_adb_invoker(
            serial=args.serial,
            device_bin=args.device_bin,
            device_pi_root=args.device_pi_root,
            timeout_s=args.timeout_s,
        )
        runner_mode = "adb"
    else:
        if not args.probe_bin.is_file():
            print(f"error: probe binary not found: {args.probe_bin.name}", file=sys.stderr)
            return 2
        invoker = make_host_invoker(
            probe_bin=args.probe_bin,
            pi_root=args.pi_root,
            overrides_dir=args.overrides_dir,
            timeout_s=args.timeout_s,
        )
        runner_mode = "host"

    report = run_benchmark(
        dataset_name=dataset_name,
        samples=samples,
        invoker=invoker,
        runner_mode=runner_mode,
        repeat=args.repeat,
        warmup=args.warmup,
        max_fp=args.max_fp,
        min_recall=args.min_recall,
        max_p95_ms=args.max_p95_ms,
    )

    serialized = json.dumps(report, indent=2, ensure_ascii=False) + "\n"
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(serialized, encoding="utf-8", newline="\n")
    else:
        sys.stdout.write(serialized)

    if not args.quiet:
        s = report["summary"]
        lat = s["latency_ms"]
        status = "PASS" if report["gate"]["passed"] else "FAIL"
        print(
            f"[{status}] dataset={dataset_name} n={s['total_samples']} "
            f"tp={s['tp']} fn={s['fn']} fp={s['fp']} tn={s['tn']} err={s['errors']} "
            f"recall={s['recall']:.4f} p50={lat['p50_ms']:.2f}ms p95={lat['p95_ms']:.2f}ms",
            file=sys.stderr,
        )
    return 0 if report["gate"]["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
