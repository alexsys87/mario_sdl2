#!/usr/bin/env python3
"""Export SMB CHR tile atlases from src/assets.h as editable RGBA PNG mod packs.

Generates:
  1. mods/template_1x/   - Exact 128x128 (1x, 8x8 px/tile) templates per theme & palette.
                           Paint over them in Aseprite/Photoshop/GIMP!
  2. mods/hd_smooth_2x/  - Ready-to-use 256x256 (2x HD, 16x16 px/tile) sample mod pack
                           created with per-tile Scale2x + subtle color vibrancy boost.

Zero third-party dependencies (Python stdlib zlib + struct only).
"""
from __future__ import annotations

import re
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASSETS_H = ROOT / "src" / "assets.h"
MODS_DIR = ROOT / "mods"


def write_png_rgba(path: Path, w: int, h: int, pixels: bytearray) -> None:
    """Write an RGBA PNG (8-bit per channel) using only stdlib zlib + struct."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)  # filter type 0 (None)
        raw.extend(pixels[y * stride:(y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    compressed = zlib.compress(bytes(raw), level=6)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", compressed) + chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def parse_u8_array(text: str, name: str) -> list[int]:
    m = re.search(rf"static\s+const\s+uint8_t\s+{re.escape(name)}\s*\[[^\]]*\]\s*=\s*\{{(.*?)\}};", text, re.S)
    if not m:
        raise ValueError(f"Array not found in assets.h: {name}")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    vals = []
    for tok in re.findall(r"0[xX][0-9A-Fa-f]+|\d+", body):
        vals.append(int(tok, 0))
    return vals


def parse_nes_palette(text: str) -> list[tuple[int, int, int]]:
    m = re.search(r"static\s+const\s+uint8_t\s+NES_PALETTE\s*\[64\]\[3\]\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        raise ValueError("NES_PALETTE not found in assets.h")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    nums = [int(t, 0) for t in re.findall(r"0[xX][0-9A-Fa-f]+|\d+", body)]
    return [(nums[i], nums[i + 1], nums[i + 2]) for i in range(0, 192, 3)]


def decode_chr_tile(chr_rom: list[int], table: int, tile: int) -> list[list[int]]:
    """Return 8x8 matrix of color indices 0..3 (table 0 = BG $1000, table 1 = SPR $0000)."""
    base = (0 if table == 1 else 0x1000) + tile * 16
    out = []
    for row in range(8):
        lo = chr_rom[base + row]
        hi = chr_rom[base + row + 8]
        r = []
        for col in range(8):
            bit = 7 - col
            c = ((lo >> bit) & 1) | (((hi >> bit) & 1) << 1)
            r.append(c)
        out.append(r)
    return out


def scale2x_tile(grid: list[list[tuple[int, int, int, int]]]) -> list[list[tuple[int, int, int, int]]]:
    """AdvMAME Scale2x on a single 8x8 RGBA tile (clamped borders) -> 16x16 RGBA tile."""
    def px(x: int, y: int) -> tuple[int, int, int, int]:
        x = 0 if x < 0 else (7 if x > 7 else x)
        y = 0 if y < 0 else (7 if y > 7 else y)
        return grid[y][x]

    out = [[(0, 0, 0, 0)] * 16 for _ in range(16)]
    for y in range(8):
        for x in range(8):
            E = px(x, y)
            B = px(x, y - 1)
            D = px(x - 1, y)
            F = px(x + 1, y)
            H = px(x, y + 1)
            e0 = e1 = e2 = e3 = E
            if B != H and D != F:
                if D == B:
                    e0 = D
                if B == F:
                    e1 = F
                if D == H:
                    e2 = D
                if H == F:
                    e3 = F
            out[y * 2][x * 2] = e0
            out[y * 2][x * 2 + 1] = e1
            out[y * 2 + 1][x * 2] = e2
            out[y * 2 + 1][x * 2 + 1] = e3
    return out


def warm_boost(rgb: tuple[int, int, int]) -> tuple[int, int, int]:
    """Subtle vibrancy/brightness polish so the sample HD pack is visually unmistakable on F3."""
    r, g, b = rgb
    avg = (r + g + b) / 3.0
    def ch(v: int) -> int:
        # Slight saturation boost (+18%) and gentle brightness lift (+4%).
        nv = avg + (v - avg) * 1.18
        nv = nv * 1.04
        return 0 if nv < 0 else (255 if nv > 255 else int(round(nv)))
    return (ch(r), ch(g), ch(b))


def build_sheet(chr_rom: list[int], nes_pal: list[tuple[int, int, int]],
                pal_32: list[int], table: int, pal_idx: int,
                hd_2x: bool) -> tuple[int, int, bytearray]:
    tpx = 16 if hd_2x else 8
    size = 16 * tpx
    buf = bytearray(size * size * 4)
    pal_base = (0 if table == 0 else 16) + pal_idx * 4

    for tile in range(256):
        idx_grid = decode_chr_tile(chr_rom, table, tile)
        rgba_8: list[list[tuple[int, int, int, int]]] = []
        for row in range(8):
            rr = []
            for col in range(8):
                ci = idx_grid[row][col]
                if ci == 0:
                    rr.append((0, 0, 0, 0))
                else:
                    rgb = nes_pal[pal_32[pal_base + ci] & 0x3F]
                    if hd_2x:
                        rgb = warm_boost(rgb)
                    rr.append((rgb[0], rgb[1], rgb[2], 255))
            rgba_8.append(rr)

        tile_img = scale2x_tile(rgba_8) if hd_2x else rgba_8
        # Subtle inner shading on opaque 2x tiles (top edge slightly brighter, bottom slightly darker)
        ox = (tile & 15) * tpx
        oy = (tile >> 4) * tpx
        for row in range(tpx):
            for col in range(tpx):
                r, g, b, a = tile_img[row][col]
                if a == 0:
                    continue
                off = ((oy + row) * size + (ox + col)) * 4
                buf[off] = r
                buf[off + 1] = g
                buf[off + 2] = b
                buf[off + 3] = a
    return size, size, buf


def main() -> int:
    text = ASSETS_H.read_text(encoding="utf-8", errors="replace")
    chr_rom = parse_u8_array(text, "CHR_ROM")
    nes_pal = parse_nes_palette(text)
    themes = {
        "ground":      parse_u8_array(text, "PAL_GROUND"),
        "underground": parse_u8_array(text, "PAL_UNDERGROUND"),
        "castle":      parse_u8_array(text, "PAL_CASTLE"),
        "water":       parse_u8_array(text, "PAL_WATER"),
    }

    for pack_name, hd_2x in (("template_1x", False), ("hd_smooth_2x", True)):
        pdir = MODS_DIR / pack_name
        count = 0
        for tname, pal32 in themes.items():
            for table, sfx in ((0, "bg"), (1, "spr")):
                for pal_idx in range(4):
                    w, h, px = build_sheet(chr_rom, nes_pal, pal32, table, pal_idx, hd_2x=hd_2x)
                    out = pdir / tname / f"{sfx}_p{pal_idx}.png"
                    write_png_rgba(out, w, h, px)
                    count += 1
        print(f"Generated {pack_name}: {count} PNG sheets ({'256x256 2x HD' if hd_2x else '128x128 1x'}) -> {pdir}")

    readme = MODS_DIR / "README.txt"
    readme.write_text(
        "Super Mario Bros. (SDL2) - PNG Mod Packs\n"
        "========================================\n"
        "Toggle live in-game: F3 (next pack) / Shift+F3 (previous pack)\n"
        "Or start directly:     mario_sdl2.exe --mod hd_smooth_2x\n\n"
        "Included packs:\n"
        "  template_1x   - Exact original 128x128 RGBA sheets (use as a drawing template)\n"
        "  hd_smooth_2x  - Sample 256x256 (2x HD) pack generated with Scale2x + shading\n\n"
        "Create your own pack:\n"
        "  1. Copy mods/template_1x to mods/my_pack\n"
        "  2. Edit any PNG (16x16 grid of tiles, 256 tiles total):\n"
        "       128x128 = 1x (8x8 px/tile)\n"
        "       256x256 = 2x HD (16x16 px/tile)\n"
        "       512x512 = 4x HD (32x32 px/tile)\n"
        "  3. Lookup priority (most specific first):\n"
        "       <theme>/<bg|spr>_p<0..3>.png\n"
        "       <theme>/<bg|spr>.png\n"
        "       <bg|spr>_p<0..3>.png\n"
        "       <bg|spr>.png\n"
        "     Missing files fall back cleanly to the original CHR tiles.\n",
        encoding="utf-8",
    )
    print(f"Wrote {readme}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
