#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Icefeather HUD Minimal (Transparent Edition - C++20)
File: tools_generate_minimal_assets.py

Optional asset-atlas builder for generating the 1024x1024 RGBA8 native icon atlas
(`src/render/res_blobs/native_icons1024_rgba.deflate`), the compile-time lookup
table (`src/render/native_icon_atlas_table.hpp`), and the optional RCDATA header
(`src/render/lossless_atlas_rc.hpp`) from user-extracted game PNG icon assets.

Note:
  This open-source repository intentionally ships ZERO binary `.deflate` blobs.
  The C++20 source compiles and runs cleanly without running this script by using
  the built-in `DecodeNativeIconsFallback1024RGBA` fallback path.

Usage:
  python tools_generate_minimal_assets.py --assets-dir <path/to/extracted_textures>
  # Or configure via environment variables:
  #   ICEFEATHER_ASSETS_DIR=<path/to/extracted_textures>
  #   ICEFEATHER_EXTRA_ICONS_DIR=<optional/path/to/supply_icons>
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import zlib
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageDraw

PROJ_DIR = Path(__file__).resolve().parent
OUT_BLOB_DIR = PROJ_DIR / "src" / "render" / "res_blobs"
AUDIO_BLOB_DIR = PROJ_DIR / "src" / "audio" / "res_blobs"
RC_HPP_PATH = PROJ_DIR / "src" / "render" / "lossless_atlas_rc.hpp"
NATIVE_TABLE_HPP_PATH = PROJ_DIR / "src" / "render" / "native_icon_atlas_table.hpp"
DEFAULT_ASSETS_DIR = PROJ_DIR / "assets" / "extracted_textures"
DEFAULT_PREVIEW_DIR = PROJ_DIR / "build" / "preview_atlases"

ATLAS_DIM = 1024
GUARD_PAD = 4

# Top-row 4 supply icon slots (with 4px guard strictly inside y in [0, 104), 8px gap to Zone A)
# (name, cell_box(x,y,w,h), fallback_sheet_box(x,y,w,h), stretch_fill, src_atlas_box)
TOP_ICON_SLOTS = [
    ("ammo",     (4,   4, 96, 96), (192, 40, 19, 23), True,  (1380, 660, 96, 96)),
    ("stim",     (112, 4, 96, 96), (215, 40, 14, 23), False, (1484, 660, 96, 96)),
    ("grenade",  (220, 4, 96, 96), (233, 40, 18, 24), False, (1588, 660, 96, 96)),
    ("backpack", (328, 4, 72, 72), (255, 40, 22, 24), False, (1692, 660, 72, 72)),
]

# Static Zone A & runtime dynamic reservation Zone B (8px aligned, 40 slots)
NATIVE_ZONE_A = (0, 112, 1024, 496)   # [0, 1024) x [112, 608)
NATIVE_ZONE_B = (0, 624, 960, 400)    # [0, 960)  x [624, 1024) - all (0,0,0,0) at build time

# Optional audio RCDATA 204/205 metadata fallback (verified from blob when present)
AUDIO_RCDATA_SPECS = [
    ("prox_normal_wav", 204, "proximity_normal_wav.deflate", 5634506, 0xFBCE995D),
    ("prox_boss_wav",   205, "proximity_boss_wav.deflate",   7554518, 0x9D48B721),
]


def get_zone_b_slots() -> List[Tuple[int, str, Tuple[int, int, int, int]]]:
    """Return all 40 8px-aligned Zone B dynamic slots (16 wide B1 + 24 square B2)."""
    slots: List[Tuple[int, str, Tuple[int, int, int, int]]] = []
    idx = 0
    for y, count in ((624, 6), (704, 6), (784, 4)):
        for c in range(count):
            slots.append((idx, "B1", (c * 160, y, 160, 80)))
            idx += 1
    for c in range(4):
        slots.append((idx, "B2", (640 + c * 80, 784, 80, 80)))
        idx += 1
    for c in range(12):
        slots.append((idx, "B2", (c * 80, 864, 80, 80)))
        idx += 1
    for c in range(8):
        slots.append((idx, "B2", (c * 80, 944, 80, 80)))
        idx += 1
    assert len(slots) == 40, f"Unexpected Zone B slot count: {len(slots)}"
    return slots


def paste_with_extrude(canvas: Image.Image, patch: Image.Image, x: int, y: int, pad: int = 4) -> None:
    """Paste color patch at (x, y) and extrude border pixels by `pad` to prevent bilinear bleed."""
    w, h = patch.size
    canvas.paste(patch, (x, y))
    if pad <= 0:
        return
    cw, ch = canvas.size
    top_pad = min(pad, y)
    bot_pad = min(pad, ch - (y + h))
    left_pad = min(pad, x)
    right_pad = min(pad, cw - (x + w))

    if top_pad > 0:
        canvas.paste(patch.crop((0, 0, w, 1)).resize((w, top_pad), Image.Resampling.NEAREST), (x, y - top_pad))
    if bot_pad > 0:
        canvas.paste(patch.crop((0, h - 1, w, h)).resize((w, bot_pad), Image.Resampling.NEAREST), (x, y + h))
    if left_pad > 0:
        canvas.paste(patch.crop((0, 0, 1, h)).resize((left_pad, h), Image.Resampling.NEAREST), (x - left_pad, y))
    if right_pad > 0:
        canvas.paste(patch.crop((w - 1, 0, w, h)).resize((right_pad, h), Image.Resampling.NEAREST), (x + w, y))

    if top_pad > 0 and left_pad > 0:
        canvas.paste(Image.new("RGBA", (left_pad, top_pad), patch.getpixel((0, 0))), (x - left_pad, y - top_pad))
    if top_pad > 0 and right_pad > 0:
        canvas.paste(Image.new("RGBA", (right_pad, top_pad), patch.getpixel((w - 1, 0))), (x + w, y - top_pad))
    if bot_pad > 0 and left_pad > 0:
        canvas.paste(Image.new("RGBA", (left_pad, bot_pad), patch.getpixel((0, h - 1))), (x - left_pad, y + h))
    if bot_pad > 0 and right_pad > 0:
        canvas.paste(Image.new("RGBA", (right_pad, bot_pad), patch.getpixel((w - 1, h - 1))), (x + w, y + h))


def bleed_transparent_rgb(im: Image.Image, iterations: int = 8) -> Image.Image:
    """Dilate RGB into adjacent Alpha==0 pixels while keeping Alpha==0 to eliminate dark fringes."""
    arr = np.array(im, dtype=np.uint8).copy()
    rgb = arr[:, :, :3]
    alpha = arr[:, :, 3]
    valid = alpha > 0
    if not np.any(valid) or np.all(valid):
        return im

    offsets = [(-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1)]
    h, w = alpha.shape
    for _ in range(iterations):
        empty = ~valid
        if not np.any(empty):
            break
        acc = np.zeros((h, w, 3), dtype=np.int32)
        cnt = np.zeros((h, w), dtype=np.int32)
        for dy, dx in offsets:
            sy0 = max(0, -dy)
            sy1 = min(h, h - dy)
            sx0 = max(0, -dx)
            sx1 = min(w, w - dx)
            dy0 = sy0 + dy
            dy1 = sy1 + dy
            dx0 = sx0 + dx
            dx1 = sx1 + dx
            m = valid[sy0:sy1, sx0:sx1]
            acc[dy0:dy1, dx0:dx1][m] += rgb[sy0:sy1, sx0:sx1][m]
            cnt[dy0:dy1, dx0:dx1][m] += 1
        fill_mask = empty & (cnt > 0)
        if not np.any(fill_mask):
            break
        rgb[fill_mask] = (acc[fill_mask] // cnt[fill_mask, None]).astype(np.uint8)
        valid[fill_mask] = True

    arr[:, :, :3] = rgb
    return Image.fromarray(arr, mode="RGBA")


def srgb_u8_to_linear_f32(u8: np.ndarray) -> np.ndarray:
    """Exact IEC 61966-2-1 sRGB [0..255] -> linear light [0.0..1.0]."""
    v = u8.astype(np.float32) * (1.0 / 255.0)
    return np.where(v <= 0.04045, v * (1.0 / 12.92), ((v + 0.055) * (1.0 / 1.055)) ** 2.4).astype(np.float32)


def linear_f32_to_srgb_u8(lin: np.ndarray) -> np.ndarray:
    """Exact IEC 61966-2-1 linear light [0.0..1.0] -> sRGB [0..255]."""
    v = np.clip(lin, 0.0, 1.0)
    s = np.where(v <= 0.0031308, v * 12.92, 1.055 * (np.maximum(v, 1e-12) ** (1.0 / 2.4)) - 0.055)
    return np.clip(np.floor(s * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)


def resize_rgba_linear_premul(im: Image.Image, size: Tuple[int, int]) -> Image.Image:
    """Linear-light premultiplied-alpha Lanczos resampling to avoid edge darkening."""
    tw, th = size
    if im.size == (tw, th):
        return im.convert("RGBA")
    arr = np.array(im.convert("RGBA"), dtype=np.uint8)
    a_f = arr[:, :, 3].astype(np.float32) * (1.0 / 255.0)
    lin_rgb = srgb_u8_to_linear_f32(arr[:, :, :3])

    valid = arr[:, :, 3] > 0
    if np.any(valid):
        min_rgb = lin_rgb[valid].min(axis=0)
        max_rgb = lin_rgb[valid].max(axis=0)
    else:
        min_rgb = np.zeros(3, dtype=np.float32)
        max_rgb = np.ones(3, dtype=np.float32)

    pa = np.array(Image.fromarray(a_f, mode="F").resize((tw, th), Image.Resampling.LANCZOS), dtype=np.float32)
    out_lin = np.zeros((th, tw, 3), dtype=np.float32)
    nz = pa > 1e-4
    inv_pa = np.zeros_like(pa)
    inv_pa[nz] = 1.0 / pa[nz]

    for c in range(3):
        pr_c = lin_rgb[:, :, c] * a_f
        res_c = np.array(Image.fromarray(pr_c, mode="F").resize((tw, th), Image.Resampling.LANCZOS), dtype=np.float32)
        unp_c = res_c * inv_pa
        out_lin[:, :, c] = np.where(nz, np.clip(unp_c, min_rgb[c], max_rgb[c]), 0.0)

    out_rgb_u8 = linear_f32_to_srgb_u8(out_lin)
    out_a_u8 = np.clip(np.floor(np.clip(pa, 0.0, 1.0) * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)
    out_rgb_u8[out_a_u8 == 0] = 0
    return Image.fromarray(np.dstack([out_rgb_u8, out_a_u8]), mode="RGBA")


def extract_native_white_alpha(png_path: Path, channel_mode: str) -> Tuple[np.ndarray, Dict[str, Any]]:
    """Extract clean foreground alpha mask with tight bounding box and corner haze suppression."""
    im = Image.open(png_path)
    if im.mode == "RGBA":
        arr = np.array(im, dtype=np.uint8)
        fg = arr[:, :, 3]
    else:
        arr = np.array(im.convert("RGB"), dtype=np.uint8)
        if channel_mode == "max_rg":
            fg = np.maximum(arr[:, :, 0], arr[:, :, 1])
        else:
            fg = np.minimum(arr[:, :, 0], arr[:, :, 1])

    c4 = [int(fg[0, 0]), int(fg[0, -1]), int(fg[-1, 0]), int(fg[-1, -1])]
    bg_haze = max(c4) if (min(c4) > 0 and max(c4) < 64) else 0
    if bg_haze > 0:
        floor = max(16, bg_haze + 8)
        f = fg.astype(np.float32)
        alpha = np.where(
            fg <= floor,
            0,
            np.clip(np.round((f - float(floor)) * (255.0 / float(255 - floor))), 0.0, 255.0),
        ).astype(np.uint8)
    else:
        floor = 8
        alpha = np.where(fg <= floor, 0, fg).astype(np.uint8)

    ys, xs = np.where(alpha > 12)
    if len(xs) == 0:
        raise ValueError(f"Extracted icon alpha is empty: {png_path} (mode={channel_mode}, c4={c4})")
    x0, y0, x1, y1 = int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())
    tight_a = alpha[y0 : y1 + 1, x0 : x1 + 1].copy()
    meta = {
        "src_size": (im.width, im.height),
        "tight_bbox_in_src": (x0, y0, x1 - x0 + 1, y1 - y0 + 1),
        "corners4": c4,
        "bg_haze": bg_haze,
        "floor": floor,
    }
    return tight_a, meta


def resize_white_alpha_to_rgba(alpha_2d: np.ndarray, target_w: int, target_h: int) -> Image.Image:
    """Scale white alpha silhouette with Lanczos into pure RGB=(255,255,255) RGBA."""
    sh, sw = alpha_2d.shape
    if (sw, sh) == (target_w, target_h):
        a_out = alpha_2d.copy()
    else:
        af = Image.fromarray(alpha_2d.astype(np.float32), mode="F").resize(
            (target_w, target_h), Image.Resampling.LANCZOS
        )
        a_arr = np.clip(np.floor(np.array(af, dtype=np.float32) + 0.5), 0.0, 255.0).astype(np.uint8)
        a_out = np.where(a_arr <= 4, 0, a_arr).astype(np.uint8)

    out = np.empty((target_h, target_w, 4), dtype=np.uint8)
    out[:, :, 0] = 255
    out[:, :, 1] = 255
    out[:, :, 2] = 255
    out[:, :, 3] = a_out
    return Image.fromarray(out, mode="RGBA")


def paste_white_icon_with_guard(
    canvas: Image.Image,
    icon_rgba: Image.Image,
    x: int,
    y: int,
    guard_pad: int = GUARD_PAD,
) -> None:
    """Paste pure-white RGBA icon with transparent white (255,255,255,0) guard ring."""
    w, h = icon_rgba.size
    guard = Image.new("RGBA", (w + 2 * guard_pad, h + 2 * guard_pad), (255, 255, 255, 0))
    guard.paste(icon_rgba, (guard_pad, guard_pad))
    canvas.paste(guard, (x - guard_pad, y - guard_pad))


def pack_zone_a_native_icons(
    atlas: Image.Image,
    manifest: Dict[str, Any],
    native_icons_dir: Path,
) -> Tuple[List[Dict[str, Any]], List[Tuple[int, Tuple[int, int, int, int], str]], List[Tuple[int, Tuple[int, int, int, int], str]]]:
    """Deterministically shelf-pack Zone A native icons inside [0, 1024) x [112, 608)."""
    zx, zy, zw, zh = NATIVE_ZONE_A
    pad = GUARD_PAD

    prepared: List[Dict[str, Any]] = []

    def prepare_item(kind: str, entry: Dict[str, Any], max_w: int, max_h: int) -> None:
        png_path = native_icons_dir / entry["file"]
        alpha_2d, meta = extract_native_white_alpha(png_path, entry["channel_mode"])
        sh, sw = alpha_2d.shape
        scale = min(max_w / float(sw), max_h / float(sh), 1.0)
        tw = max(1, int(round(sw * scale)))
        th = max(1, int(round(sh * scale)))
        rgba = resize_white_alpha_to_rgba(alpha_2d, tw, th)
        prepared.append({
            "kind": kind,
            "entry": entry,
            "rgba": rgba,
            "w": tw,
            "h": th,
            "meta": meta,
        })

    for entry in manifest["throwables"]:
        prepare_item("throwable", entry, max_w=112, max_h=64)

    for entry in manifest["gear"]:
        if entry["is_backpack"]:
            prepare_item("backpack", entry, max_w=64, max_h=64)
        else:
            prepare_item("weapon", entry, max_w=192, max_h=56)

    group_order = {"throwable": 0, "weapon": 1, "backpack": 2}
    prepared.sort(key=lambda it: (group_order[it["kind"]], -it["h"], -it["w"], it["entry"]["texture_hash"]))

    cur_x = zx + pad
    cur_y = zy + pad
    row_h = 0
    placements: List[Dict[str, Any]] = []

    for it in prepared:
        w, h = it["w"], it["h"]
        if cur_x + w + pad > zx + zw:
            cur_x = zx + pad
            cur_y += row_h + 2 * pad
            row_h = 0
        if cur_y + h + pad > zy + zh:
            raise RuntimeError(
                f"Zone A ({zw}x{zh}) overflow while packing {it['kind']} "
                f"{it['entry']['texture_hash']} ({w}x{h}) at y={cur_y + h + pad} > {zy + zh}"
            )
        paste_white_icon_with_guard(atlas, it["rgba"], cur_x, cur_y, guard_pad=pad)
        box = (cur_x, cur_y, w, h)
        placements.append({
            "kind": it["kind"],
            "texture_hash": it["entry"]["texture_hash"],
            "names": it["entry"]["names"],
            "box": box,
            "meta": it["meta"],
        })
        it["box"] = box
        cur_x += w + 2 * pad
        row_h = max(row_h, h)

    used_bottom = cur_y + row_h + pad
    cnt_throw = sum(1 for p in placements if p["kind"] == "throwable")
    cnt_weap = sum(1 for p in placements if p["kind"] == "weapon")
    cnt_pack = sum(1 for p in placements if p["kind"] == "backpack")
    print(
        f"[ZoneA] Packed {len(placements)} icons ({cnt_throw} throwables, {cnt_weap} weapons, {cnt_pack} backpacks): "
        f"y=[{zy}, {used_bottom}) / {zy + zh}"
    )

    throwable_map: List[Tuple[int, Tuple[int, int, int, int], str]] = []
    gear_map: List[Tuple[int, Tuple[int, int, int, int], str]] = []

    for it in prepared:
        e = it["entry"]
        box = it["box"]
        label = " / ".join(e["names"]) if e["names"] else e["texture_hash"]
        if it["kind"] == "throwable":
            tex_int = int(e["texture_hash"], 16)
            throwable_map.append((tex_int, box, f"tex {label}"))
            for ah in e.get("alias_texture_hashes", []):
                throwable_map.append((int(ah, 16), box, f"alias_tex {label}"))
            for eh in e["entity_hashes"]:
                throwable_map.append((int(eh, 16), box, f"entity {label}"))
        else:
            tex_int = int(e["texture_hash"], 16)
            gear_map.append((tex_int, box, f"tex {label}"))
            for eh in e["entity_hashes"]:
                gear_map.append((int(eh, 16), box, f"entity {label}"))

    throwable_map.sort(key=lambda r: r[0])
    gear_map.sort(key=lambda r: r[0])

    for i in range(1, len(throwable_map)):
        assert throwable_map[i - 1][0] < throwable_map[i][0], f"Duplicate throwable hash: 0x{throwable_map[i][0]:016X}"
    for i in range(1, len(gear_map)):
        assert gear_map[i - 1][0] < gear_map[i][0], f"Duplicate gear hash: 0x{gear_map[i][0]:016X}"

    return placements, throwable_map, gear_map


def build_native_icons1024(
    assets_dir: Path,
    extra_icons_dir: Optional[Path],
) -> Tuple[Image.Image, Dict[str, Any]]:
    """Build the 1024x1024 minimal native icon atlas (top 4 supplies + Zone A + empty Zone B)."""
    native_icons_dir = assets_dir / "native_hud_icons"
    manifest_path = native_icons_dir / "manifest.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(
            f"Missing native icons manifest: {manifest_path}\n"
            f"Pass --assets-dir <dir> or set ICEFEATHER_ASSETS_DIR."
        )

    atlas = Image.new("RGBA", (ATLAS_DIM, ATLAS_DIM), (0, 0, 0, 0))

    src_atlas = None
    src_atlas_path: Optional[Path] = None
    if extra_icons_dir is not None:
        cand_atlas = extra_icons_dir / "atlas.png"
        if cand_atlas.is_file():
            src_atlas_path = cand_atlas
            src_atlas = Image.open(cand_atlas).convert("RGBA")

    cards_sheet_path = assets_dir / "shiratama_cards_and_icons.png"
    cards_sheet = Image.open(cards_sheet_path).convert("RGBA") if cards_sheet_path.is_file() else None

    with manifest_path.open("r", encoding="utf-8") as mf:
        native_manifest = json.load(mf)

    icon_boxes_4: List[Tuple[int, int, int, int]] = [(0, 0, 0, 0)] * 4
    top_cell_boxes: List[Tuple[str, Tuple[int, int, int, int]]] = []

    for slot_idx, (icon_name, (ix, iy, iw, ih), fallback_sheet_box, stretch_fill, src_atlas_box) in enumerate(TOP_ICON_SLOTS):
        top_cell_boxes.append((f"top_{icon_name}", (ix, iy, iw, ih)))

        if icon_name == "stim":
            stim_info = native_manifest["hud"]["stim"]
            stim_path = native_icons_dir / stim_info["file"]
            stim_a, _ = extract_native_white_alpha(stim_path, stim_info["channel_mode"])
            sh, sw = stim_a.shape
            k = min(96.0 / float(sw), 32.0 / float(sh))
            tw = max(1, int(round(sw * k)))
            th = max(1, int(round(sh * k)))
            stim_rgba = resize_white_alpha_to_rgba(stim_a, tw, th)
            ox = (iw - tw) // 2
            oy = (ih - th) // 2
            cell = Image.new("RGBA", (iw, ih), (255, 255, 255, 0))
            cell.paste(stim_rgba, (ox, oy))
            paste_white_icon_with_guard(atlas, cell, ix, iy, guard_pad=GUARD_PAD)
            icon_boxes_4[slot_idx] = (ix + ox, iy + oy, tw, th)
            print(f"[native1024] Stim 0-deg horizontal: src={sw}x{sh} -> box={icon_boxes_4[slot_idx]}")
            continue

        if icon_name == "grenade":
            gren_info = native_manifest["hud"]["grenade_default"]
            gren_path = native_icons_dir / gren_info["file"]
            gren_a, _ = extract_native_white_alpha(gren_path, gren_info["channel_mode"])
            gh, gw = gren_a.shape
            k = min(86.0 / float(gw), 86.0 / float(gh))
            tw = max(1, int(round(gw * k)))
            th = max(1, int(round(gh * k)))
            gren_rgba = resize_white_alpha_to_rgba(gren_a, tw, th)
            ox = (iw - tw) // 2
            oy = (ih - th) // 2
            cell = Image.new("RGBA", (iw, ih), (255, 255, 255, 0))
            cell.paste(gren_rgba, (ox, oy))
            paste_white_icon_with_guard(atlas, cell, ix, iy, guard_pad=GUARD_PAD)
            icon_boxes_4[slot_idx] = (ix + ox, iy + oy, tw, th)
            print(f"[native1024] Grenade (G-12 HE): src={gw}x{gh} -> box={icon_boxes_4[slot_idx]}")
            continue

        icon_file = (extra_icons_dir / f"{icon_name}-icon.png") if extra_icons_dir is not None else None
        if icon_file is not None and icon_file.is_file():
            raw_icon = Image.open(icon_file).convert("RGBA")
            used_src = icon_file.name
        elif src_atlas is not None and src_atlas_path is not None:
            sx, sy, sw_s, sh_s = src_atlas_box
            raw_icon = src_atlas.crop((sx, sy, sx + sw_s, sy + sh_s))
            used_src = src_atlas_path.name
        elif cards_sheet is not None:
            fx, fy, fw, fh = fallback_sheet_box
            raw_icon = cards_sheet.crop((fx, fy, fx + fw, fy + fh))
            used_src = cards_sheet_path.name
        else:
            raise FileNotFoundError(
                f"Missing supply icon source for '{icon_name}'. Provide {cards_sheet_path} "
                f"or --extra-icons-dir containing {icon_name}-icon.png."
            )

        bbox = raw_icon.getbbox()
        tight = raw_icon.crop(bbox) if bbox else raw_icon
        slot_im = Image.new("RGBA", (iw, ih), (0, 0, 0, 0))

        if stretch_fill:
            margin = 1
            tw, th = iw - 2 * margin, ih - 2 * margin
            fitted = resize_rgba_linear_premul(tight, (tw, th))
            slot_im.paste(fitted, (margin, margin))
            icon_boxes_4[slot_idx] = (ix + margin, iy + margin, tw, th)
        else:
            margin = 2
            avail_w, avail_h = iw - 2 * margin, ih - 2 * margin
            k = min(avail_w / float(tight.width), avail_h / float(tight.height))
            tw = max(1, int(round(tight.width * k)))
            th = max(1, int(round(tight.height * k)))
            fitted = resize_rgba_linear_premul(tight, (tw, th))
            ox = (iw - tw) // 2
            oy = (ih - th) // 2
            slot_im.paste(fitted, (ox, oy))
            icon_boxes_4[slot_idx] = (ix + ox, iy + oy, tw, th)

        slot_im = bleed_transparent_rgb(slot_im, iterations=8)
        paste_with_extrude(atlas, slot_im, ix, iy, pad=GUARD_PAD)
        print(f"[native1024] Supply {icon_name:8s}: src={used_src} -> box={icon_boxes_4[slot_idx]}")

    zone_a_placements, throwable_map, gear_map = pack_zone_a_native_icons(atlas, native_manifest, native_icons_dir)

    atlas_layout = {
        "icon_boxes_4": icon_boxes_4,
        "top_cell_boxes": top_cell_boxes,
        "zone_a_placements": zone_a_placements,
        "throwable_map": throwable_map,
        "gear_map": gear_map,
        "zone_b_slots": get_zone_b_slots(),
    }
    return atlas, atlas_layout


def verify_atlas_geometry_and_pixels(atlas: Image.Image, atlas_layout: Dict[str, Any]) -> None:
    """Pixel & geometry assertions: zero out-of-bounds, zero overlap, clean guard rings, empty Zone B."""
    assert atlas.size == (ATLAS_DIM, ATLAS_DIM), f"Unexpected atlas size: {atlas.size}"
    arr = np.array(atlas, dtype=np.uint8)
    assert arr.shape == (ATLAS_DIM, ATLAS_DIM, 4)

    rects: List[Tuple[str, int, int, int, int]] = []
    for name, (x, y, w, h) in atlas_layout["top_cell_boxes"]:
        x0, y0, x1, y1 = x - GUARD_PAD, y - GUARD_PAD, x + w + GUARD_PAD, y + h + GUARD_PAD
        assert 0 <= x0 < x1 <= ATLAS_DIM and 0 <= y0 < y1 <= 608, f"{name} out of bounds: {(x0, y0, x1, y1)}"
        rects.append((name, x0, y0, x1, y1))

    zx, zy, zw, zh = NATIVE_ZONE_A
    for p in atlas_layout["zone_a_placements"]:
        x, y, w, h = p["box"]
        x0, y0, x1, y1 = x - GUARD_PAD, y - GUARD_PAD, x + w + GUARD_PAD, y + h + GUARD_PAD
        assert zx <= x0 < x1 <= zx + zw and zy <= y0 < y1 <= zy + zh, (
            f"ZoneA {p['texture_hash']} out of bounds: {(x0, y0, x1, y1)}"
        )
        rects.append((f"zoneA_{p['kind']}_{p['texture_hash']}", x0, y0, x1, y1))

    zbx, zby, zbw, zbh = NATIVE_ZONE_B
    for sidx, skind, (x, y, w, h) in atlas_layout["zone_b_slots"]:
        assert (x & 7) == 0 and (y & 7) == 0 and (w & 7) == 0 and (h & 7) == 0
        assert zbx <= x and y >= zby and x + w <= zbx + zbw and y + h <= zby + zbh
        rects.append((f"zoneB_{skind}_{sidx}", x, y, x + w, y + h))

    for i in range(len(rects)):
        n1, ax0, ay0, ax1, ay1 = rects[i]
        for j in range(i + 1, len(rects)):
            n2, bx0, by0, bx1, by1 = rects[j]
            if ax0 < bx1 and bx0 < ax1 and ay0 < by1 and by0 < ay1:
                raise AssertionError(
                    f"[native_icons1024] Overlapping boxes: {n1}({ax0},{ay0},{ax1},{ay1}) vs {n2}({bx0},{by0},{bx1},{by1})"
                )

    def assert_white_box(label: str, box: Tuple[int, int, int, int], pad: int = GUARD_PAD) -> None:
        x, y, w, h = box
        gx0, gy0, gx1, gy1 = x - pad, y - pad, x + w + pad, y + h + pad
        region = arr[gy0:gy1, gx0:gx1]
        assert int(np.count_nonzero(region[:, :, :3] != 255)) == 0, f"[{label}] non-white RGB detected"
        inner_mask = np.zeros((gy1 - gy0, gx1 - gx0), dtype=bool)
        inner_mask[pad : pad + h, pad : pad + w] = True
        assert int(np.count_nonzero(region[~inner_mask, 3])) == 0, f"[{label}] non-zero alpha in guard ring"
        assert int(np.count_nonzero(region[inner_mask, 3] >= 128)) >= 16, f"[{label}] insufficient foreground"

    assert_white_box("Stim[1]", atlas_layout["icon_boxes_4"][1], GUARD_PAD)
    assert_white_box("Grenade[2]", atlas_layout["icon_boxes_4"][2], GUARD_PAD)
    for p in atlas_layout["zone_a_placements"]:
        assert_white_box(f"ZoneA_{p['kind']}_{p['texture_hash']}", p["box"], GUARD_PAD)

    mask = np.zeros((ATLAS_DIM, ATLAS_DIM), dtype=bool)
    for _, (x, y, w, h) in atlas_layout["top_cell_boxes"]:
        mask[y - GUARD_PAD : y + h + GUARD_PAD, x - GUARD_PAD : x + w + GUARD_PAD] = True
    for p in atlas_layout["zone_a_placements"]:
        x, y, w, h = p["box"]
        mask[y - GUARD_PAD : y + h + GUARD_PAD, x - GUARD_PAD : x + w + GUARD_PAD] = True

    assert int(np.count_nonzero(arr[608:ATLAS_DIM, :])) == 0, "Zone B / buffer band must be transparent (0,0,0,0)"
    assert int(np.count_nonzero(arr[~mask])) == 0, "Unexpected non-zero pixels outside static icon regions"
    print(f"[ASSERT] Verified {len(rects)} boxes, pure-white guard rings, and empty Zone B.")


def write_native_icon_atlas_table_header(atlas_layout: Dict[str, Any]) -> None:
    """Emit `src/render/native_icon_atlas_table.hpp` with constexpr lookup tables and consteval checks."""
    icon_boxes_4 = atlas_layout["icon_boxes_4"]
    throwable_map = atlas_layout["throwable_map"]
    gear_map = atlas_layout["gear_map"]
    zx, zy, zw, zh = NATIVE_ZONE_A
    bx, by, bw, bh = NATIVE_ZONE_B

    lines: List[str] = [
        "#pragma once",
        "// ============================================================================",
        "// Auto-generated by tools_generate_minimal_assets.py - DO NOT EDIT MANUALLY",
        "// Module: native_icons1024 (1024x1024) single-source-of-truth icon table",
        "// ============================================================================",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace icefeather::textures {",
        "",
        f"inline constexpr std::uint32_t kNativeIconAtlasDim = {ATLAS_DIM}u;",
        "",
        "struct AtlasPixelBox {",
        "    std::uint16_t x;",
        "    std::uint16_t y;",
        "    std::uint16_t w;",
        "    std::uint16_t h;",
        "};",
        'static_assert(sizeof(AtlasPixelBox) == 8u, "AtlasPixelBox must remain 8-byte POD");',
        "",
        "struct NativeIconHashEntry {",
        "    std::uint64_t hash;",
        "    AtlasPixelBox box;",
        "};",
        'static_assert(sizeof(NativeIconHashEntry) == 16u, "NativeIconHashEntry must remain 16-byte POD");',
        "using Squad2048IconHashEntry = NativeIconHashEntry;",
        "",
        "inline constexpr AtlasPixelBox kNativeIconBoxes[4] = {",
        f"    {{{icon_boxes_4[0][0]}u, {icon_boxes_4[0][1]}u, {icon_boxes_4[0][2]}u, {icon_boxes_4[0][3]}u}}, // [0] Ammo",
        f"    {{{icon_boxes_4[1][0]}u, {icon_boxes_4[1][1]}u, {icon_boxes_4[1][2]}u, {icon_boxes_4[1][3]}u}}, // [1] Stim",
        f"    {{{icon_boxes_4[2][0]}u, {icon_boxes_4[2][1]}u, {icon_boxes_4[2][2]}u, {icon_boxes_4[2][3]}u}}, // [2] Grenade",
        f"    {{{icon_boxes_4[3][0]}u, {icon_boxes_4[3][1]}u, {icon_boxes_4[3][2]}u, {icon_boxes_4[3][3]}u}}, // [3] Backpack",
        "};",
        "inline constexpr const AtlasPixelBox (&kSquad2048IconBoxes)[4] = kNativeIconBoxes;",
        "",
        f"inline constexpr AtlasPixelBox kNativeIconZoneA = {{{zx}u, {zy}u, {zw}u, {zh}u}};",
        f"inline constexpr AtlasPixelBox kNativeIconZoneB = {{{bx}u, {by}u, {bw}u, {bh}u}};",
        f"inline constexpr std::uint16_t kNativeIconZoneAGuardPad = {GUARD_PAD}u;",
        "",
        "inline constexpr AtlasPixelBox kSquad2048ZoneA = kNativeIconZoneA;",
        "inline constexpr AtlasPixelBox kSquad2048ZoneB = kNativeIconZoneB;",
        "inline constexpr std::uint16_t kSquad2048ZoneAGuardPad = kNativeIconZoneAGuardPad;",
        "",
        "inline constexpr std::uint32_t kNativeIconZoneBWideCount   = 16u;",
        "inline constexpr std::uint32_t kNativeIconZoneBSquareCount = 24u;",
        "inline constexpr std::uint32_t kNativeIconZoneBTotalSlots  = 40u;",
        "",
        "[[nodiscard]] constexpr AtlasPixelBox GetNativeIconZoneBCellBox(std::uint32_t slot_idx) noexcept {",
        "    if (slot_idx < 6u)  return AtlasPixelBox{static_cast<std::uint16_t>(slot_idx * 160u), 624u, 160u, 80u};",
        "    if (slot_idx < 12u) return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 6u) * 160u), 704u, 160u, 80u};",
        "    if (slot_idx < 16u) return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 12u) * 160u), 784u, 160u, 80u};",
        "    if (slot_idx < 20u) return AtlasPixelBox{static_cast<std::uint16_t>(640u + (slot_idx - 16u) * 80u), 784u, 80u, 80u};",
        "    if (slot_idx < 32u) return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 20u) * 80u), 864u, 80u, 80u};",
        "    if (slot_idx < 40u) return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 32u) * 80u), 944u, 80u, 80u};",
        "    return AtlasPixelBox{0u, 0u, 0u, 0u};",
        "}",
        "",
        f"inline constexpr std::size_t kNativeIconThrowableMapCount = {len(throwable_map)}u;",
        "inline constexpr NativeIconHashEntry kNativeIconThrowableMap[kNativeIconThrowableMapCount] = {",
    ]
    for h_int, (px, py, pw, ph), comment in throwable_map:
        safe_c = comment.replace("*/", "").replace("\n", " ")
        lines.append(f"    {{0x{h_int:016X}ULL, {{{px}u, {py}u, {pw}u, {ph}u}}}}, // {safe_c}")
    lines.append("};")
    lines.append("inline constexpr std::size_t kSquad2048ThrowableMapCount = kNativeIconThrowableMapCount;")
    lines.append("inline constexpr const NativeIconHashEntry (&kSquad2048ThrowableMap)[kNativeIconThrowableMapCount] = kNativeIconThrowableMap;")
    lines.append("")

    lines.append(f"inline constexpr std::size_t kNativeIconGearOverrideMapCount = {len(gear_map)}u;")
    lines.append("inline constexpr NativeIconHashEntry kNativeIconGearOverrideMap[kNativeIconGearOverrideMapCount] = {")
    for h_int, (px, py, pw, ph), comment in gear_map:
        safe_c = comment.replace("*/", "").replace("\n", " ")
        lines.append(f"    {{0x{h_int:016X}ULL, {{{px}u, {py}u, {pw}u, {ph}u}}}}, // {safe_c}")
    lines.append("};")
    lines.append("inline constexpr std::size_t kSquad2048GearOverrideMapCount = kNativeIconGearOverrideMapCount;")
    lines.append("inline constexpr const NativeIconHashEntry (&kSquad2048GearOverrideMap)[kNativeIconGearOverrideMapCount] = kNativeIconGearOverrideMap;")
    lines.append("")

    lines.extend([
        "consteval bool AtlasBoxesEqual(const AtlasPixelBox& a, const AtlasPixelBox& b) noexcept {",
        "    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;",
        "}",
        "",
        "consteval bool AtlasBoxesOverlapWithPad(const AtlasPixelBox& a, const AtlasPixelBox& b, std::uint32_t pad) noexcept {",
        "    const std::uint32_t ax0 = (a.x >= pad) ? (static_cast<std::uint32_t>(a.x) - pad) : 0u;",
        "    const std::uint32_t ay0 = (a.y >= pad) ? (static_cast<std::uint32_t>(a.y) - pad) : 0u;",
        "    const std::uint32_t ax1 = static_cast<std::uint32_t>(a.x) + a.w + pad;",
        "    const std::uint32_t ay1 = static_cast<std::uint32_t>(a.y) + a.h + pad;",
        "    const std::uint32_t bx0 = (b.x >= pad) ? (static_cast<std::uint32_t>(b.x) - pad) : 0u;",
        "    const std::uint32_t by0 = (b.y >= pad) ? (static_cast<std::uint32_t>(b.y) - pad) : 0u;",
        "    const std::uint32_t bx1 = static_cast<std::uint32_t>(b.x) + b.w + pad;",
        "    const std::uint32_t by1 = static_cast<std::uint32_t>(b.y) + b.h + pad;",
        "    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;",
        "}",
        "",
        "consteval bool ValidateNativeIconBoxInZoneA(const AtlasPixelBox& b) noexcept {",
        "    if (b.w == 0u || b.h == 0u) return false;",
        "    const std::uint32_t x0 = b.x, y0 = b.y, x1 = x0 + b.w, y1 = y0 + b.h;",
        "    const std::uint32_t zx0 = static_cast<std::uint32_t>(kNativeIconZoneA.x) + kNativeIconZoneAGuardPad;",
        "    const std::uint32_t zy0 = static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneAGuardPad;",
        "    const std::uint32_t zx1 = static_cast<std::uint32_t>(kNativeIconZoneA.x) + kNativeIconZoneA.w - kNativeIconZoneAGuardPad;",
        "    const std::uint32_t zy1 = static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneA.h - kNativeIconZoneAGuardPad;",
        "    if (y1 + kNativeIconZoneAGuardPad > kNativeIconZoneB.y) return false;",
        "    return x0 >= zx0 && y0 >= zy0 && x1 <= zx1 && y1 <= zy1;",
        "}",
        "",
        "consteval bool ValidateSquad2048BoxInZoneA(const AtlasPixelBox& b) noexcept {",
        "    return ValidateNativeIconBoxInZoneA(b);",
        "}",
        "",
        "consteval bool ValidateNativeIconTables() noexcept {",
        "    if (kNativeIconAtlasDim != 1024u) return false;",
        "    if (kNativeIconZoneB.x != 0u || kNativeIconZoneB.y != 624u || kNativeIconZoneB.w != 960u || kNativeIconZoneB.h != 400u) return false;",
        "    if (static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneA.h > kNativeIconZoneB.y) return false;",
        "    for (std::size_t i = 0u; i < 4u; ++i) {",
        "        const auto& b = kNativeIconBoxes[i];",
        "        if (b.w == 0u || b.h == 0u) return false;",
        "        if (b.x < kNativeIconZoneAGuardPad || b.y < kNativeIconZoneAGuardPad) return false;",
        "        if (static_cast<std::uint32_t>(b.x) + b.w + kNativeIconZoneAGuardPad > kNativeIconAtlasDim) return false;",
        "        if (static_cast<std::uint32_t>(b.y) + b.h + kNativeIconZoneAGuardPad > kNativeIconZoneA.y) return false;",
        "        for (std::size_t j = i + 1u; j < 4u; ++j) {",
        "            if (AtlasBoxesOverlapWithPad(b, kNativeIconBoxes[j], kNativeIconZoneAGuardPad)) return false;",
        "        }",
        "    }",
        "    if (kNativeIconThrowableMapCount == 0u || kNativeIconGearOverrideMapCount == 0u) return false;",
        "    for (std::size_t i = 0u; i < kNativeIconThrowableMapCount; ++i) {",
        "        if (kNativeIconThrowableMap[i].hash == 0u || !ValidateNativeIconBoxInZoneA(kNativeIconThrowableMap[i].box)) return false;",
        "        if (i > 0u && !(kNativeIconThrowableMap[i - 1u].hash < kNativeIconThrowableMap[i].hash)) return false;",
        "    }",
        "    for (std::size_t i = 0u; i < kNativeIconGearOverrideMapCount; ++i) {",
        "        if (kNativeIconGearOverrideMap[i].hash == 0u || !ValidateNativeIconBoxInZoneA(kNativeIconGearOverrideMap[i].box)) return false;",
        "        if (i > 0u && !(kNativeIconGearOverrideMap[i - 1u].hash < kNativeIconGearOverrideMap[i].hash)) return false;",
        "    }",
        "    for (std::uint32_t i = 0u; i < kNativeIconZoneBTotalSlots; ++i) {",
        "        const AtlasPixelBox a = GetNativeIconZoneBCellBox(i);",
        "        if (a.w == 0u || a.h == 0u) return false;",
        "        if ((a.x & 7u) != 0u || (a.y & 7u) != 0u || (a.w & 7u) != 0u || (a.h & 7u) != 0u) return false;",
        "    }",
        "    return true;",
        "}",
        'static_assert(ValidateNativeIconTables(), "native_icons1024 tables validation failed");',
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconHashInTable(const NativeIconHashEntry* table, std::size_t count, std::uint64_t hash) noexcept {",
        "    if (table == nullptr || count == 0u || hash == 0u) return nullptr;",
        "    std::size_t lo = 0u, hi = count;",
        "    while (lo < hi) {",
        "        const std::size_t mid = lo + (hi - lo) / 2u;",
        "        if (table[mid].hash == hash) return &table[mid].box;",
        "        if (table[mid].hash < hash) lo = mid + 1u; else hi = mid;",
        "    }",
        "    return nullptr;",
        "}",
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048HashInTable(const Squad2048IconHashEntry* table, std::size_t count, std::uint64_t hash) noexcept {",
        "    return LookupNativeIconHashInTable(table, count, hash);",
        "}",
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconThrowableBox(std::uint64_t item_hash, std::uint64_t icon_hash = 0u) noexcept {",
        "    if (const auto* hit = LookupNativeIconHashInTable(kNativeIconThrowableMap, kNativeIconThrowableMapCount, item_hash)) return hit;",
        "    return LookupNativeIconHashInTable(kNativeIconThrowableMap, kNativeIconThrowableMapCount, icon_hash);",
        "}",
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconGearBox(std::uint64_t item_hash, std::uint64_t icon_hash = 0u) noexcept {",
        "    if (const auto* hit = LookupNativeIconHashInTable(kNativeIconGearOverrideMap, kNativeIconGearOverrideMapCount, item_hash)) return hit;",
        "    return LookupNativeIconHashInTable(kNativeIconGearOverrideMap, kNativeIconGearOverrideMapCount, icon_hash);",
        "}",
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048ThrowableBox(std::uint64_t item_hash, std::uint64_t icon_hash = 0u) noexcept {",
        "    return LookupNativeIconThrowableBox(item_hash, icon_hash);",
        "}",
        "",
        "[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048GearBox(std::uint64_t item_hash, std::uint64_t icon_hash = 0u) noexcept {",
        "    return LookupNativeIconGearBox(item_hash, icon_hash);",
        "}",
        "",
        "} // namespace icefeather::textures",
        "",
    ])

    NATIVE_TABLE_HPP_PATH.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print(f"[DONE] Wrote {NATIVE_TABLE_HPP_PATH}")


def pack_raw_deflate_and_update_rc_header(atlas: Image.Image, out_blob_dir: Path) -> Tuple[int, int]:
    """Compress native_icons1024 using raw DEFLATE (wbits=-15) and emit `lossless_atlas_rc.hpp`."""
    out_blob_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_blob_dir / "native_icons1024_rgba.deflate"

    raw = atlas.tobytes()
    assert len(raw) == ATLAS_DIM * ATLAS_DIM * 4
    crc = zlib.crc32(raw) & 0xFFFFFFFF
    comp_obj = zlib.compressobj(level=9, method=zlib.DEFLATED, wbits=-15)
    comp = comp_obj.compress(raw) + comp_obj.flush()

    verify_raw = zlib.decompress(comp, wbits=-15)
    assert len(verify_raw) == len(raw) and (zlib.crc32(verify_raw) & 0xFFFFFFFF) == crc

    out_path.write_bytes(comp)
    print(f"[PACK] {out_path} ({len(comp) / 1024.0:.1f} KB, crc32=0x{crc:08X})")

    rc_lines = [
        "#pragma once",
        "#include <cstddef>",
        "#include <cstdint>",
        '#if __has_include("render/native_icon_atlas_table.hpp")',
        '#include "render/native_icon_atlas_table.hpp"',
        '#elif __has_include("native_icon_atlas_table.hpp")',
        '#include "native_icon_atlas_table.hpp"',
        "#endif",
        "namespace icefeather::textures::lossless_rc {",
        "inline constexpr int kRcId_native_icons1024 = 201;",
        f"inline constexpr std::size_t kRawBytes_native_icons1024 = {len(raw)}u;",
        f"inline constexpr std::uint32_t kCrc32_native_icons1024 = 0x{crc:08X}u;",
    ]

    for audio_stem, rc_id, blob_name, fallback_raw_bytes, fallback_crc in AUDIO_RCDATA_SPECS:
        blob_path = AUDIO_BLOB_DIR / blob_name
        if blob_path.is_file():
            raw_wav = zlib.decompress(blob_path.read_bytes(), wbits=-15)
            assert len(raw_wav) >= 44 and raw_wav[:4] == b"RIFF" and raw_wav[8:12] == b"WAVE"
            raw_bytes = len(raw_wav)
            audio_crc = zlib.crc32(raw_wav) & 0xFFFFFFFF
        else:
            raw_bytes = fallback_raw_bytes
            audio_crc = fallback_crc
        rc_lines.append(f"inline constexpr int kRcId_{audio_stem} = {rc_id};")
        rc_lines.append(f"inline constexpr std::size_t kRawBytes_{audio_stem} = {raw_bytes}u;")
        rc_lines.append(f"inline constexpr std::uint32_t kCrc32_{audio_stem} = 0x{audio_crc:08X}u;")

    rc_lines.append("} // namespace icefeather::textures::lossless_rc")
    RC_HPP_PATH.write_text("\n".join(rc_lines) + "\n", encoding="utf-8", newline="\n")
    print(f"[DONE] Wrote {RC_HPP_PATH}")
    return len(comp), crc


def render_checkerboard_bg(w: int, h: int, cell: int = 16) -> Image.Image:
    yy, xx = np.indices((h, w))
    grid = ((xx // cell) + (yy // cell)) % 2
    bg = np.where(
        grid[:, :, None] == 0,
        np.array([28, 32, 40, 255], dtype=np.uint8),
        np.array([44, 50, 62, 255], dtype=np.uint8),
    )
    return Image.fromarray(bg, mode="RGBA")


def save_check_preview(atlas: Image.Image, atlas_layout: Dict[str, Any], preview_dir: Path) -> None:
    preview_dir.mkdir(parents=True, exist_ok=True)
    out_png = preview_dir / "minimal_native_icons1024_check.png"
    cb = render_checkerboard_bg(ATLAS_DIM, ATLAS_DIM, cell=16)
    cb.alpha_composite(atlas)
    draw = ImageDraw.Draw(cb)

    top_names = ["[0]Ammo", "[1]Stim 96x32", "[2]Gren 52x86", "[3]Pack"]
    for idx, (bx, by, bw, bh) in enumerate(atlas_layout["icon_boxes_4"]):
        draw.rectangle([bx, by, bx + bw - 1, by + bh - 1], outline=(255, 225, 80, 230), width=1)
        draw.text((bx, max(0, by - 11)), top_names[idx], fill=(255, 240, 150, 255))

    zx, zy, zw, zh = NATIVE_ZONE_A
    draw.rectangle([zx, zy, zx + zw - 1, zy + zh - 1], outline=(0, 220, 255, 220), width=1)
    color_by_kind = {
        "throwable": (110, 255, 140, 210),
        "weapon": (255, 190, 90, 210),
        "backpack": (130, 195, 255, 210),
    }
    for p in atlas_layout["zone_a_placements"]:
        bx, by, bw, bh = p["box"]
        draw.rectangle([bx, by, bx + bw - 1, by + bh - 1], outline=color_by_kind.get(p["kind"], (255, 255, 255, 200)), width=1)

    for sidx, skind, (x, y, w, h) in atlas_layout["zone_b_slots"]:
        col = (240, 110, 220, 200) if skind == "B1" else (90, 235, 200, 200)
        draw.rectangle([x, y, x + w - 1, y + h - 1], outline=col, width=1)
        draw.text((x + 4, y + 4), f"{skind}#{sidx:02d}", fill=col)

    cb.save(out_png)
    print(f"[PREVIEW] Saved {out_png}")


def parse_args(argv: Optional[List[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Build optional 1024x1024 native icon atlas (.deflate) and C++20 lookup headers."
    )
    parser.add_argument(
        "--assets-dir",
        type=Path,
        default=Path(os.environ.get("ICEFEATHER_ASSETS_DIR", str(DEFAULT_ASSETS_DIR))),
        help="Directory containing extracted native_hud_icons/manifest.json and icon PNGs "
             "(or set ICEFEATHER_ASSETS_DIR).",
    )
    parser.add_argument(
        "--extra-icons-dir",
        type=Path,
        default=Path(os.environ["ICEFEATHER_EXTRA_ICONS_DIR"])
        if os.environ.get("ICEFEATHER_EXTRA_ICONS_DIR")
        else None,
        help="Optional directory containing high-res supply icons (<name>-icon.png or atlas.png).",
    )
    parser.add_argument(
        "--out-blob-dir",
        type=Path,
        default=OUT_BLOB_DIR,
        help="Output directory for native_icons1024_rgba.deflate.",
    )
    parser.add_argument(
        "--preview-dir",
        type=Path,
        default=DEFAULT_PREVIEW_DIR,
        help="Output directory for visual inspection checkerboard PNG.",
    )
    parser.add_argument(
        "--no-preview",
        action="store_true",
        help="Skip exporting the checkerboard inspection PNG.",
    )
    return parser.parse_args(argv)


def main(argv: Optional[List[str]] = None) -> int:
    args = parse_args(argv)
    assets_dir = args.assets_dir.resolve()
    extra_dir = args.extra_icons_dir.resolve() if args.extra_icons_dir else None

    if not (assets_dir / "native_hud_icons" / "manifest.json").is_file():
        print(
            f"[ERROR] Extracted icon assets not found under: {assets_dir}\n"
            f"        Provide --assets-dir <path> or set ICEFEATHER_ASSETS_DIR.\n"
            f"        Note: The C++20 source builds without `.deflate` blobs via built-in fallbacks.",
            file=sys.stderr,
        )
        return 1

    print("=== Building Minimal Transparent 1024x1024 Native Icon Atlas ===")
    atlas, atlas_layout = build_native_icons1024(assets_dir, extra_dir)
    verify_atlas_geometry_and_pixels(atlas, atlas_layout)
    write_native_icon_atlas_table_header(atlas_layout)
    pack_raw_deflate_and_update_rc_header(atlas, args.out_blob_dir.resolve())
    if not args.no_preview:
        save_check_preview(atlas, atlas_layout, args.preview_dir.resolve())
    print("=== Minimal atlas, header tables, and RCDATA metadata generated successfully ===")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
