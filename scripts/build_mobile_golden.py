#!/usr/bin/env python3
"""UID-masked offline golden dataset builder for PetitMeow mobile vision benchmarks.

Copies curated mobile sample frames into ``<out-dir>/images/`` after applying a
mandatory pure-black ``(0, 0, 0)`` bottom-right UID mask matching ``UidMasker.kt``
(``1280x720`` reference rect ``x=1010..1280, y=675..720``, proportionally scaled
with ``floor`` for any resolution), and emits an anonymous ``manifest.json``
conforming to ``scripts/vision_benchmark.py``.

Uses Pillow (``PIL.Image``) when available and includes a pure-stdlib PNG
(non-interlaced 8-bit RGB/RGBA) fallback so bare Python 3.12 CI environments
can run full masking and ``--verify-only`` unit tests with zero external deps.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import struct
import sys
import tempfile
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

try:
    from PIL import Image as _PilImage  # type: ignore[import-not-found]
    from PIL import ImageDraw as _PilImageDraw  # type: ignore[import-not-found]

    HAS_PIL = True
except ImportError:
    _PilImage = None
    _PilImageDraw = None
    HAS_PIL = False

SCRIPTS_DIR = Path(__file__).resolve().parent
DEFAULT_SCHEMA_PATH = SCRIPTS_DIR / "petit_detector_classes.json"
DEFAULT_SOURCE_DIR = r"d:\Work\_archive\2026-12\PetitMeow\samples\2026-12-07_mobile"
DEFAULT_OUT_DIR = "datasets/mobile_golden"
DEFAULT_MAX_NEGATIVES = 40

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
SAFE_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,96}$")
ABS_WIN_PATH_RE = re.compile(r"(?:^|[\s\"'])[A-Za-z]:[/\\]")
ABS_UNIX_PATH_RE = re.compile(r"(?:^|[\s\"'])/(?:Users|home|data|tmp|var|opt|mnt|root)/")
FORBIDDEN_MANIFEST_KEYS = frozenset({
    "uid",
    "player_uid",
    "nickname",
    "island_name",
    "friend_name",
    "friend_list",
    "ocr_text",
    "image_base64",
    "image_bytes",
    "raw_pixels",
})

# 排除可能含账号/兑换码/好友列表等敏感界面的抓拍帧，避免进入本地黄金集。
PRIVACY_EXCLUDED_FILES = frozenset({
    "04_account.png",
    "06_redeem_focused.png",
    "07_redeem_typed.png",
    "08_redeem_committed.png",
    "09_redeem_result.png",
    "11_redeem_result_2.png",
    "114_friend_call.png",
    "114b_friend_call_friends.png",
})
PRIVACY_EXCLUDED_PREFIXES = ("onerror_",)

# 明确非海滩（或已确认拾取后/深水咬钩）负样本池：绝不包含可能带珊瑚/贝壳的沙滩帧。
BEACH_NEGATIVE_CANDIDATES: Tuple[str, ...] = (
    "66a2_after_pickup.png",
    "82_bite_hit.png",
    "02_phone_menu.png",
    "03_settings.png",
    "05_redeem_dialog.png",
    "21_mail.png",
    "21b_phone_after_mail.png",
    "22_events.png",
    "23_footprints.png",
    "24_encyclopedia.png",
    "26_backpack.png",
    "27_footprints_daily.png",
    "28_custom_hud_layout.png",
    "29_tool_wheel.png",
    "34_near_stove.png",
    "35_stove_interact.png",
    "53_phone_for_map.png",
    "54_map.png",
    "55_map_npc.png",
    "58a_plaza.png",
    "60b_map.png",
    "60c_map_fac.png",
    "62_map_pier.png",
    "81_bite_hit.png",
    "86b_plaza.png",
    "101_phone_top.png",
    "102_phone_mid.png",
    "103_phone_bottom.png",
    "104_shop_main.png",
    "105_star_voyage.png",
    "106a_events_home.png",
    "106b_events_pill2.png",
    "106c_events_cat2.png",
    "107_wardrobe.png",
    "110a_login_load.png",
    "110b_start_title.png",
    "112a_shop_tab2_card.png",
    "112b_shop_tab3_bag.png",
    "112c_shop_tab4_coupon.png",
    "112d_shop_tab5_flower.png",
    "116_farming_app.png",
    "117_star_express.png",
    "118_memo.png",
    "119_habitat.png",
    "120_diy_handbook.png",
    "121_life_guide.png",
    "123_album.png",
    "124_announcement.png",
    "124b_announcement_events.png",
    "125a_settings_graphics.png",
    "125a2_settings_graphics_bottom.png",
    "125b_settings_audio.png",
    "125c_settings_lang.png",
    "125d_footprints_check.png",
    "125e_encyclopedia_check.png",
    "126a_dlg_typing.png",
    "126b_dlg_ready.png",
    "126c_dlg_gold.png",
    "126d_dlg_choices.png",
    "126e_dlg_alt_ready.png",
    "126f_dlg_tutorial_popup.png",
)

# 来电弹窗零误报（0 FP）负样本覆盖主世界、菜单、商店、地图、对话、海滩与钓鱼场景。
INCOMING_CALL_NEGATIVE_CANDIDATES: Tuple[str, ...] = (
    "01_main_world_hud.png",
    "02_phone_menu.png",
    "03_settings.png",
    "21_mail.png",
    "22_events.png",
    "23_footprints.png",
    "24_encyclopedia.png",
    "26_backpack.png",
    "28_custom_hud_layout.png",
    "29_tool_wheel.png",
    "30_holding_rod.png",
    "31_holding_net.png",
    "32_holding_tongs.png",
    "34_near_stove.png",
    "40_bobber_hold.png",
    "46_bobber_hit.png",
    "54_map.png",
    "55_map_npc.png",
    "57_world_beacon.png",
    "58a_plaza.png",
    "65b_coral_tongs.png",
    "66a_coral_near.png",
    "66a2_after_pickup.png",
    "78a_urchin_icon.png",
    "81_bite_hit.png",
    "82_bite_hit.png",
    "86b_plaza.png",
    "101_phone_top.png",
    "104_shop_main.png",
    "105_star_voyage.png",
    "106a_events_home.png",
    "107_wardrobe.png",
    "110a_login_load.png",
    "110b_start_title.png",
    "116_farming_app.png",
    "120_diy_handbook.png",
    "124_announcement.png",
    "125a_settings_graphics.png",
    "126a_dlg_typing.png",
    "126b_dlg_ready.png",
    "126c_dlg_gold.png",
    "126d_dlg_choices.png",
)

TEMPLATE_QUOTE_NEGATIVE_CANDIDATES: Tuple[str, ...] = (
    "01_main_world_hud.png",
    "02_phone_menu.png",
    "03_settings.png",
    "21_mail.png",
    "26_backpack.png",
    "34_near_stove.png",
    "54_map.png",
    "58a_plaza.png",
    "66a_coral_near.png",
    "82_bite_hit.png",
    "104_shop_main.png",
    "110b_start_title.png",
)

BUBBLE_QUOTE_TEMPLATE = "dialogue/bubble_quote.png"
BUBBLE_QUOTE_ROI: Tuple[int, int, int, int] = (926, 480, 68, 50)
BUBBLE_QUOTE_MIN_SCORE = 0.90


@dataclass(frozen=True)
class UidMaskSpec:
    """Bottom-right UID blackout region mirrored from ``UidMasker.kt``."""

    ref_width: int = 1280
    ref_height: int = 720
    x: int = 1010
    y: int = 675

    @property
    def width(self) -> int:
        return max(0, self.ref_width - self.x)

    @property
    def height(self) -> int:
        return max(0, self.ref_height - self.y)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "ref_width": self.ref_width,
            "ref_height": self.ref_height,
            "x": self.x,
            "y": self.y,
            "width": self.width,
            "height": self.height,
            "box_720": [self.x, self.y, self.width, self.height],
            "x_ratio": self.x / float(self.ref_width),
            "y_ratio": self.y / float(self.ref_height),
            "fill_rgb": [0, 0, 0],
        }


def load_uid_mask_spec(schema_path: Optional[Path] = None) -> UidMaskSpec:
    target = schema_path if schema_path is not None else DEFAULT_SCHEMA_PATH
    if not target.is_file():
        return UidMaskSpec()
    data = json.loads(target.read_text(encoding="utf-8"))
    rect = data.get("uid_mask_rect")
    if not isinstance(rect, dict):
        raise ValueError(f"missing 'uid_mask_rect' in {target.name}")
    ref_w = int(rect["ref_width"])
    ref_h = int(rect["ref_height"])
    x = int(rect["x"])
    y = int(rect["y"])
    if ref_w <= 0 or ref_h <= 0 or not (0 <= x < ref_w) or not (0 <= y < ref_h):
        raise ValueError(f"invalid 'uid_mask_rect' bounds in {target.name}")
    return UidMaskSpec(ref_width=ref_w, ref_height=ref_h, x=x, y=y)


def compute_uid_rect_px(
    frame_width: int,
    frame_height: int,
    spec: UidMaskSpec = UidMaskSpec(),
) -> Tuple[int, int, int, int]:
    """Return ``(x, y, w, h)`` matching ``UidMasker.uidRectPx`` exactly."""
    w = max(1, int(frame_width))
    h = max(1, int(frame_height))
    # 使用 floor 与 UidMasker.kt:42-43/178-179 保持逐像素一致，宁可多遮 1px 不漏遮。
    x = max(0, min(w, int(math.floor(w * (spec.x / float(spec.ref_width))))))
    y = max(0, min(h, int(math.floor(h * (spec.y / float(spec.ref_height))))))
    return (x, y, max(0, w - x), max(0, h - y))


def is_privacy_excluded(filename: str) -> bool:
    if filename in PRIVACY_EXCLUDED_FILES:
        return True
    return any(filename.startswith(prefix) for prefix in PRIVACY_EXCLUDED_PREFIXES)


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _read_png_stdlib(path: Path) -> Tuple[int, int, int, bytearray]:
    """Decode non-interlaced 8-bit RGB (type 2) or RGBA (type 6) PNG using stdlib."""
    raw = path.read_bytes()
    if len(raw) < 8 or raw[:8] != PNG_SIGNATURE:
        raise ValueError(f"not a valid PNG file: {path.name}")
    pos = 8
    width = height = bit_depth = color_type = interlace = -1
    idat_parts: List[bytes] = []
    while pos + 12 <= len(raw):
        length = struct.unpack(">I", raw[pos:pos + 4])[0]
        ctype = raw[pos + 4:pos + 8]
        data_start = pos + 8
        data_end = data_start + length
        if data_end + 4 > len(raw):
            raise ValueError(f"truncated PNG chunk in {path.name}")
        chunk = raw[data_start:data_end]
        expected_crc = struct.unpack(">I", raw[data_end:data_end + 4])[0]
        actual_crc = zlib.crc32(chunk, zlib.crc32(ctype)) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            tag = ctype.decode("ascii", errors="replace")
            raise ValueError(
                f"corrupted PNG chunk CRC32 ({tag}) in {path.name}: "
                f"expected 0x{expected_crc:08x}, got 0x{actual_crc:08x}"
            )
        pos = data_end + 4
        if ctype == b"IHDR":
            if length != 13:
                raise ValueError(f"invalid IHDR length in {path.name}")
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", chunk)
            if comp != 0 or filt != 0:
                raise ValueError(f"unsupported PNG compression/filter method in {path.name}")
        elif ctype == b"IDAT":
            idat_parts.append(chunk)
        elif ctype == b"IEND":
            break

    if width <= 0 or height <= 0:
        raise ValueError(f"missing IHDR in {path.name}")
    if bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
        raise RuntimeError(
            f"PNG {path.name} requires Pillow (bit_depth={bit_depth}, color_type={color_type}, "
            f"interlace={interlace}); install via: python -m pip install pillow"
        )

    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    decomp = zlib.decompress(b"".join(idat_parts))
    expected_len = height * (1 + stride)
    if len(decomp) != expected_len:
        raise ValueError(f"unexpected PNG IDAT size in {path.name}: {len(decomp)} != {expected_len}")

    pixels = bytearray(height * stride)
    prev = bytes(stride)
    in_off = 0
    for row_idx in range(height):
        ftype = decomp[in_off]
        in_off += 1
        src_row = decomp[in_off:in_off + stride]
        in_off += stride
        out_row = bytearray(stride)
        if ftype == 0:
            out_row[:] = src_row
        elif ftype == 1:
            for i in range(stride):
                left = out_row[i - bpp] if i >= bpp else 0
                out_row[i] = (src_row[i] + left) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                out_row[i] = (src_row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = out_row[i - bpp] if i >= bpp else 0
                out_row[i] = (src_row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = out_row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                out_row[i] = (src_row[i] + _paeth_predictor(left, up, up_left)) & 0xFF
        else:
            raise ValueError(f"unsupported PNG filter type {ftype} in {path.name}")
        row_start = row_idx * stride
        pixels[row_start:row_start + stride] = out_row
        prev = out_row
    return width, height, bpp, pixels


def _png_chunk(ctype: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(ctype)
    crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)


def _write_png_stdlib(path: Path, width: int, height: int, bpp: int, pixels: bytes) -> None:
    if bpp not in (3, 4):
        raise ValueError(f"unsupported bpp={bpp}")
    color_type = 2 if bpp == 3 else 6
    stride = width * bpp
    raw_rows = bytearray(height * (1 + stride))
    for row_idx in range(height):
        dst_off = row_idx * (1 + stride)
        src_off = row_idx * stride
        raw_rows[dst_off] = 0
        raw_rows[dst_off + 1:dst_off + 1 + stride] = pixels[src_off:src_off + stride]
    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=6)
    blob = PNG_SIGNATURE + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")
    _atomic_write_bytes(path, blob)


def _atomic_write_bytes(target: Path, data: bytes) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".tmp_", suffix=target.suffix or ".tmp", dir=str(target.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
        os.replace(str(tmp_path), str(target))
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


def _resolve_backend(backend: str) -> str:
    if backend == "auto":
        return "pil" if HAS_PIL else "stdlib"
    if backend == "pil":
        if not HAS_PIL:
            raise RuntimeError("Pillow is not installed; install via: python -m pip install pillow")
        return "pil"
    if backend == "stdlib":
        return "stdlib"
    raise ValueError(f"unknown PNG backend: {backend}")


def mask_uid_in_png(
    src_path: Path,
    dst_path: Path,
    spec: UidMaskSpec = UidMaskSpec(),
    *,
    backend: str = "auto",
) -> Tuple[int, int, Tuple[int, int, int, int]]:
    """Copy ``src_path`` to ``dst_path`` with pure-black ``(0, 0, 0)`` UID blackout."""
    chosen = _resolve_backend(backend)
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    if chosen == "pil":
        assert _PilImage is not None and _PilImageDraw is not None
        with _PilImage.open(src_path) as raw_im:
            # 调色板或灰度图统一转为 RGB/RGBA，避免索引表或 alpha 导致遮罩不彻底。
            if raw_im.mode == "RGBA":
                im = raw_im.copy()
                fill: Any = (0, 0, 0, 255)
            elif raw_im.mode == "RGB":
                im = raw_im.copy()
                fill = (0, 0, 0)
            elif "A" in raw_im.getbands():
                im = raw_im.convert("RGBA")
                fill = (0, 0, 0, 255)
            else:
                im = raw_im.convert("RGB")
                fill = (0, 0, 0)
        w, h = im.size
        rx, ry, rw, rh = compute_uid_rect_px(w, h, spec)
        if rw > 0 and rh > 0:
            draw = _PilImageDraw.Draw(im)
            # Pillow rectangle 右下角为闭区间坐标，故减 1 精确对应 [rx, rx+rw) x [ry, ry+rh)。
            draw.rectangle([rx, ry, rx + rw - 1, ry + rh - 1], fill=fill)
        fd, tmp_name = tempfile.mkstemp(prefix=".tmp_", suffix=".png", dir=str(dst_path.parent))
        os.close(fd)
        tmp_path = Path(tmp_name)
        try:
            im.save(tmp_path, format="PNG")
            os.replace(str(tmp_path), str(dst_path))
        except BaseException:
            tmp_path.unlink(missing_ok=True)
            raise
        return w, h, (rx, ry, rw, rh)

    w, h, bpp, pixels = _read_png_stdlib(src_path)
    rx, ry, rw, rh = compute_uid_rect_px(w, h, spec)
    stride = w * bpp
    row_fill = (b"\x00\x00\x00" if bpp == 3 else b"\x00\x00\x00\xff") * rw
    for y in range(ry, ry + rh):
        start = y * stride + rx * bpp
        pixels[start:start + rw * bpp] = row_fill
    _write_png_stdlib(dst_path, w, h, bpp, bytes(pixels))
    return w, h, (rx, ry, rw, rh)


def verify_png_uid_masked(
    png_path: Path,
    spec: UidMaskSpec = UidMaskSpec(),
    *,
    backend: str = "auto",
) -> Tuple[bool, int, Tuple[int, int, int, int]]:
    """Verify every pixel in the UID blackout rect has RGB ``(0, 0, 0)``."""
    chosen = _resolve_backend(backend)
    if chosen == "pil":
        assert _PilImage is not None
        with _PilImage.open(png_path) as im:
            w, h = im.size
            rx, ry, rw, rh = compute_uid_rect_px(w, h, spec)
            if rw <= 0 or rh <= 0:
                return True, 0, (rx, ry, rw, rh)
            crop = im.crop((rx, ry, rx + rw, ry + rh)).convert("RGB")
            extrema = crop.getextrema()
            if extrema == ((0, 0), (0, 0), (0, 0)):
                return True, 0, (rx, ry, rw, rh)
            raw = crop.tobytes()
            non_black = sum(
                1 for i in range(0, len(raw), 3) if raw[i] != 0 or raw[i + 1] != 0 or raw[i + 2] != 0
            )
            return False, non_black, (rx, ry, rw, rh)

    w, h, bpp, pixels = _read_png_stdlib(png_path)
    rx, ry, rw, rh = compute_uid_rect_px(w, h, spec)
    if rw <= 0 or rh <= 0:
        return True, 0, (rx, ry, rw, rh)
    stride = w * bpp
    non_black = 0
    for y in range(ry, ry + rh):
        row_start = y * stride + rx * bpp
        row_end = row_start + rw * bpp
        for off in range(row_start, row_end, bpp):
            if pixels[off] != 0 or pixels[off + 1] != 0 or pixels[off + 2] != 0:
                non_black += 1
    return non_black == 0, non_black, (rx, ry, rw, rh)


def _pick_existing(available: set[str], candidates: Sequence[str], limit: int) -> List[str]:
    out: List[str] = []
    seen: set[str] = set()
    for name in candidates:
        if len(out) >= limit:
            break
        if name in seen or is_privacy_excluded(name):
            continue
        if name in available:
            out.append(name)
            seen.add(name)
    return out


def build_manifest_spec(
    available_pngs: Iterable[str],
    *,
    max_negatives: int = DEFAULT_MAX_NEGATIVES,
    spec: UidMaskSpec = UidMaskSpec(),
) -> Tuple[Dict[str, Any], List[str]]:
    """Build anonymous ``vision_benchmark.py`` manifest dict and sorted image list."""
    available = {name for name in available_pngs if name.lower().endswith(".png") and not is_privacy_excluded(name)}
    required = (
        "54_map.png",
        "66a_coral_near.png",
        "65b_coral_tongs.png",
        "66a2_after_pickup.png",
        "82_bite_hit.png",
        "01_main_world_hud.png",
        "126a_dlg_typing.png",
        "110b_start_title.png",
    )
    missing = [name for name in required if name not in available]
    if missing:
        raise FileNotFoundError(f"missing required mobile golden source frames: {', '.join(missing)}")

    max_neg = max(2, int(max_negatives))
    samples: List[Dict[str, Any]] = []
    selected_files: set[str] = set()

    def add_sample(
        sample_id: str,
        filename: str,
        category: str,
        op: str,
        request: Dict[str, Any],
        expected: Dict[str, Any],
    ) -> None:
        if not SAFE_ID_RE.match(sample_id):
            raise ValueError(f"unsafe sample id: {sample_id}")
        selected_files.add(filename)
        samples.append({
            "id": sample_id,
            "image_path": f"images/{filename}",
            "category": category,
            "op": op,
            "request": request,
            "expected": expected,
        })

    # 1. nav_detect: map arrow & voxel objects check
    add_sample(
        "nav_arrow_pos_01",
        "54_map.png",
        "nav_arrow",
        "nav_detect",
        {"mode": "arrow"},
        {"positive": True, "field": "arrows", "min_count": 1},
    )
    add_sample(
        "nav_objects_pos_01",
        "54_map.png",
        "nav_objects",
        "nav_detect",
        {"mode": "objects"},
        {"positive": True, "field": "objects", "min_count": 1},
    )

    # 2. inspect_water_vision (beach collectibles): 2 positives + unambiguous non-beach negatives (0 FP hard gate)
    water_req = {"mode": "ocean", "use_onnx": False, "include_beach_collectibles": True}
    add_sample(
        "beach_pos_01",
        "66a_coral_near.png",
        "beach_collectible",
        "inspect_water_vision",
        dict(water_req),
        {"positive": True, "field": "beach_collectibles", "min_count": 1},
    )
    add_sample(
        "beach_pos_02",
        "65b_coral_tongs.png",
        "beach_collectible",
        "inspect_water_vision",
        dict(water_req),
        {"positive": True, "field": "beach_collectibles", "min_count": 1},
    )
    beach_negs = _pick_existing(available, BEACH_NEGATIVE_CANDIDATES, max_neg)
    for idx, fname in enumerate(beach_negs, start=1):
        add_sample(
            f"beach_neg_{idx:02d}",
            fname,
            "beach_collectible",
            "inspect_water_vision",
            dict(water_req),
            {"positive": False, "field": "beach_collectibles"},
        )

    # 3. detect_game_state: beacon + dialogue positive/negatives
    add_sample(
        "state_beacon_pos_01",
        "01_main_world_hud.png",
        "beacon",
        "detect_game_state",
        {},
        {"positive": True, "field": "beacon.detected"},
    )
    add_sample(
        "state_dialogue_pos_01",
        "126a_dlg_typing.png",
        "dialogue",
        "detect_game_state",
        {},
        {"positive": True, "field": "has_dialogue_bubble"},
    )
    add_sample(
        "state_dialogue_neg_01",
        "110b_start_title.png",
        "dialogue",
        "detect_game_state",
        {},
        {"positive": False, "field": "has_dialogue_bubble"},
    )
    add_sample(
        "state_dialogue_neg_02",
        "54_map.png",
        "dialogue",
        "detect_game_state",
        {},
        {"positive": False, "field": "has_dialogue_bubble"},
    )

    # 4. detect_incoming_call: batch of archive frames all positive=false (0 FP hard gate)
    call_negs = _pick_existing(available, INCOMING_CALL_NEGATIVE_CANDIDATES, max_neg)
    for idx, fname in enumerate(call_negs, start=1):
        add_sample(
            f"call_neg_{idx:02d}",
            fname,
            "incoming_call",
            "detect_incoming_call",
            {},
            {"positive": False, "field": "detected"},
        )

    # 5. match_template_region: probe_runner.cpp:431 returns 'cc_score' (not 'score')
    tpl_req = {
        "template_path": BUBBLE_QUOTE_TEMPLATE,
        "roi": list(BUBBLE_QUOTE_ROI),
    }
    add_sample(
        "tpl_quote_pos_01",
        "126a_dlg_typing.png",
        "template_dialogue_quote",
        "match_template_region",
        dict(tpl_req),
        {"positive": True, "field": "cc_score", "min_score": BUBBLE_QUOTE_MIN_SCORE},
    )
    tpl_negs = _pick_existing(available, TEMPLATE_QUOTE_NEGATIVE_CANDIDATES, min(max_neg, 12))
    for idx, fname in enumerate(tpl_negs, start=1):
        add_sample(
            f"tpl_quote_neg_{idx:02d}",
            fname,
            "template_dialogue_quote",
            "match_template_region",
            dict(tpl_req),
            {"positive": False, "field": "cc_score", "min_score": BUBBLE_QUOTE_MIN_SCORE},
        )

    manifest: Dict[str, Any] = {
        "schema_version": 1,
        "dataset_name": "mobile_golden",
        "uid_mask_rect": spec.to_dict(),
        "samples": samples,
    }
    return manifest, sorted(selected_files)


def _walk_forbidden_keys(node: Any, path: str, issues: List[str]) -> None:
    if isinstance(node, dict):
        for k, v in node.items():
            key_lower = str(k).lower()
            child_path = f"{path}.{k}" if path else str(k)
            if key_lower in FORBIDDEN_MANIFEST_KEYS:
                issues.append(f"forbidden manifest key: {child_path}")
            _walk_forbidden_keys(v, child_path, issues)
    elif isinstance(node, list):
        for idx, item in enumerate(node):
            _walk_forbidden_keys(item, f"{path}[{idx}]", issues)


def validate_manifest_anonymity(manifest_path: Path, out_dir: Path) -> List[str]:
    issues: List[str] = []
    if not manifest_path.is_file():
        return [f"manifest missing: {manifest_path.name}"]
    raw = manifest_path.read_text(encoding="utf-8")
    if ABS_WIN_PATH_RE.search(raw) or ABS_UNIX_PATH_RE.search(raw):
        issues.append("manifest contains an absolute filesystem path")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as exc:
        return [f"invalid manifest JSON: {exc}"]
    if not isinstance(data, dict):
        return ["manifest root must be a JSON object"]
    _walk_forbidden_keys(data, "", issues)
    samples = data.get("samples")
    if not isinstance(samples, list) or not samples:
        issues.append("manifest 'samples' must be a non-empty list")
        return issues

    seen_ids: set[str] = set()
    for idx, entry in enumerate(samples, start=1):
        if not isinstance(entry, dict):
            issues.append(f"sample #{idx} is not an object")
            continue
        sid = entry.get("id")
        if not isinstance(sid, str) or not SAFE_ID_RE.match(sid):
            issues.append(f"sample #{idx} has unsafe id")
        elif sid in seen_ids:
            issues.append(f"duplicate sample id: {sid}")
        else:
            seen_ids.add(sid)

        rel = entry.get("image_path")
        if not isinstance(rel, str) or not rel.startswith("images/") or "\\" in rel or ".." in rel or ":" in rel:
            issues.append(f"sample '{sid}' image_path must be relative under 'images/'")
            continue
        fname = rel[len("images/"):]
        if "/" in fname or not fname.lower().endswith(".png"):
            issues.append(f"sample '{sid}' image_path must point directly to a PNG in 'images/'")
            continue
        if is_privacy_excluded(fname):
            issues.append(f"sample '{sid}' references privacy-excluded frame: {fname}")
        if not (out_dir / "images" / fname).is_file():
            issues.append(f"sample '{sid}' references missing image: {rel}")
    return issues


def verify_dataset(
    out_dir: Path,
    spec: UidMaskSpec = UidMaskSpec(),
    *,
    backend: str = "auto",
    check_manifest: bool = True,
) -> Dict[str, Any]:
    images_dir = out_dir / "images"
    if not images_dir.is_dir():
        return {"ok": False, "checked_images": 0, "failed_images": [], "manifest_issues": ["images/ directory missing"]}
    pngs = sorted(p for p in images_dir.iterdir() if p.is_file() and p.suffix.lower() == ".png")
    if not pngs:
        return {"ok": False, "checked_images": 0, "failed_images": [], "manifest_issues": ["no PNG files under images/"]}

    failed_images: List[Dict[str, Any]] = []
    for png_path in pngs:
        ok, non_black, rect = verify_png_uid_masked(png_path, spec, backend=backend)
        if not ok:
            failed_images.append({
                "file": png_path.name,
                "non_black_pixels": non_black,
                "uid_rect": list(rect),
            })

    manifest_issues: List[str] = []
    if check_manifest:
        manifest_issues = validate_manifest_anonymity(out_dir / "manifest.json", out_dir)

    return {
        "ok": not failed_images and not manifest_issues,
        "checked_images": len(pngs),
        "failed_images": failed_images,
        "manifest_issues": manifest_issues,
    }


def generate_dataset(
    source_dir: Path,
    out_dir: Path,
    *,
    max_negatives: int = DEFAULT_MAX_NEGATIVES,
    spec: UidMaskSpec = UidMaskSpec(),
    backend: str = "auto",
) -> Dict[str, Any]:
    if not source_dir.is_dir():
        raise FileNotFoundError(f"source directory does not exist: {source_dir}")
    available = sorted(p.name for p in source_dir.iterdir() if p.is_file() and p.suffix.lower() == ".png")
    manifest, selected_files = build_manifest_spec(available, max_negatives=max_negatives, spec=spec)

    images_dir = out_dir / "images"
    images_dir.mkdir(parents=True, exist_ok=True)
    for fname in selected_files:
        mask_uid_in_png(source_dir / fname, images_dir / fname, spec, backend=backend)

    # 清理旧生成残留的未引用 PNG，确保 verify-only 与 manifest 一一对应且无遗留未遮罩文件。
    selected_set = set(selected_files)
    removed_stale = 0
    for existing in list(images_dir.iterdir()):
        if existing.is_file() and existing.suffix.lower() == ".png" and existing.name not in selected_set:
            existing.unlink()
            removed_stale += 1

    manifest_text = json.dumps(manifest, indent=2, ensure_ascii=False) + "\n"
    _atomic_write_bytes(out_dir / "manifest.json", manifest_text.encode("utf-8"))

    by_op: Dict[str, Dict[str, int]] = {}
    for s in manifest["samples"]:
        op = s["op"]
        bucket = by_op.setdefault(op, {"positives": 0, "negatives": 0})
        if s["expected"].get("positive"):
            bucket["positives"] += 1
        else:
            bucket["negatives"] += 1

    verify_res = verify_dataset(out_dir, spec, backend=backend, check_manifest=True)
    return {
        "ok": verify_res["ok"],
        "backend": _resolve_backend(backend),
        "masked_images": len(selected_files),
        "removed_stale_images": removed_stale,
        "total_samples": len(manifest["samples"]),
        "by_op": by_op,
        "uid_mask_rect_720": [spec.x, spec.y, spec.width, spec.height],
        "verification": verify_res,
    }


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Build or verify a UID-masked anonymous mobile golden vision dataset.",
    )
    parser.add_argument(
        "--source-dir",
        type=Path,
        default=Path(DEFAULT_SOURCE_DIR),
        help="Archive directory containing raw mobile PNG frames.",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path(DEFAULT_OUT_DIR),
        help="Output gitignored dataset directory (default: datasets/mobile_golden).",
    )
    parser.add_argument(
        "--classes-schema",
        type=Path,
        default=DEFAULT_SCHEMA_PATH,
        help="Path to canonical petit_detector_classes.json defining uid_mask_rect.",
    )
    parser.add_argument(
        "--max-negatives",
        type=int,
        default=DEFAULT_MAX_NEGATIVES,
        help=f"Maximum negative samples per op category (default: {DEFAULT_MAX_NEGATIVES}).",
    )
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="Verify every PNG under <out-dir>/images/ has 100%% (0,0,0) UID blackout and valid manifest.",
    )
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    spec = load_uid_mask_spec(args.classes_schema)
    if args.verify_only:
        res = verify_dataset(args.out_dir, spec, check_manifest=True)
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 0 if res["ok"] else 1
    try:
        summary = generate_dataset(
            args.source_dir,
            args.out_dir,
            max_negatives=args.max_negatives,
            spec=spec,
        )
    except (FileNotFoundError, ValueError, RuntimeError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(summary, indent=2, ensure_ascii=False))
    return 0 if summary["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
