#!/usr/bin/env python3
"""Generate the codec benchmark data for bench.elf (ninja bench).

  python tools/gen_bench.py -o build/bench/bench_data.bin [--sheet sheet.png]
        [--image NAME=PATH[@x0,y0,x1,y1]] ...

Each image is cropped to 240x240 (gen_image.load_image; with @box the box is cut out of
the original first) and encoded as
  - BC1 (DXT1, tools/bc1.py)                  -> decoded on the board by src/codec/bc1.c
  - baseline JPEG q75/q90, 4:2:0 and 4:4:4    -> decoded on the board by TJpgDec
The blob goes to the internal non-zero-wait flash (0x08010000) through bench_data.S.

Blob layout (little-endian):
  header  16B : magic "BNCH", version 1, entry count, total bytes
  entry   32B : type u8 (1 BC1, 2 JPEG), subsampling u8 (Pillow code: 0 4:4:4, 2 4:2:0),
                quality u8, rsv u8, offset u32 (from blob start), length u32,
                crc u32 (BC1: CRC-32 of the expected RGB565 BE output, see tools/bc1.py),
                width u16, height u16, name char[12]
  data        : each entry 8-byte aligned

Also prints size and PSNR (vs. the 8-bit source) per entry. JPEG PSNR uses Pillow's
decoder, so it only approximates TJpgDec's output.
"""
import argparse
import io
import os
import struct
import sys
import zlib

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_image import load_image  # noqa: E402
import bc1  # noqa: E402

W = H = 240
NZW_SIZE = 160 * 1024
T_BC1, T_JPEG = 1, 2

DEFAULT_IMAGES = [
    "forest=C:/Windows/Web/Wallpaper/ThemeC/img29.jpg",
    "forest_zoom=C:/Windows/Web/Wallpaper/ThemeC/img29.jpg@1680,1120,2160,1600",
    "bubbles=C:/Windows/Web/Wallpaper/ThemeB/img27.jpg",
]
BC1_IMAGES = {"forest_zoom"}  # BC1 time does not depend on the content (and NZW is 160KB)
JPEG_VARIANTS = [(75, 2), (90, 2), (90, 0)]  # (quality, Pillow subsampling)
JPEG_SKIP = {("bubbles", 90, 0)}             # keeps the blob within the 160KB NZW area


def parse_image(spec):
    name, rest = spec.split("=", 1)
    box = None
    if "@" in rest:
        rest, b = rest.rsplit("@", 1)
        box = tuple(int(v) for v in b.split(","))
    return name, rest, box


def load(path, box):
    if box is None:
        return load_image(path, W, H)
    img = Image.open(path).convert("RGB").crop(box)
    return img.resize((W, H), Image.LANCZOS)


# ---- RGB565 helpers ----------------------------------------------------------
def to565(rgb):
    """uint8 HxWx3 -> uint16 RGB565 (truncation, as gen_image.to_rgb565_be)"""
    r, g, b = (rgb[..., i].astype(np.uint16) for i in range(3))
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def from565(v):
    r = (v >> 11) & 31
    g = (v >> 5) & 63
    b = v & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)],
                    axis=-1).astype(np.uint8)


def psnr(a, b):
    mse = np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2)
    return 99.0 if mse == 0 else 10 * np.log10(255.0 ** 2 / mse)


# ---- BC1 (tools/bc1.py: same encoder as host/slides.py and the web tool) ----
def bc1_encode(img):
    return bc1.encode(np.asarray(img.convert("RGB")))


def bc1_decode(data, w, h):
    return bc1.decode(data, w, h)


# ---- JPEG --------------------------------------------------------------------
def jpeg_encode(img, quality, subsampling):
    buf = io.BytesIO()
    img.save(buf, "JPEG", quality=quality, subsampling=subsampling, optimize=True,
             progressive=False)
    return buf.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--image", action="append", help="NAME=PATH[@x0,y0,x1,y1] (repeatable)")
    ap.add_argument("--sheet", help="write a comparison sheet PNG")
    a = ap.parse_args()

    entries = []   # (type, ss, q, data, crc, name)
    report = []
    sheet_rows = []
    for spec in a.image or DEFAULT_IMAGES:
        name, path, box = parse_image(spec)
        assert len(name.encode()) < 12, name
        img = load(path, box)
        src = np.asarray(img)
        raw565 = from565(to565(src))
        row = [("src", src), ("raw565 %.1fdB" % psnr(src, raw565), raw565)]
        report.append("%-12s raw565  %6d B  ratio 1.00  PSNR %.2f dB" % (name, W * H * 2, psnr(src, raw565)))

        if name in BC1_IMAGES:
            data = bc1_encode(img)
            dec = bc1_decode(data, W, H)
            crc = zlib.crc32(dec.astype(">u2").tobytes())
            rgb = from565(dec)
            entries.append((T_BC1, 0, 0, data, crc, name))
            report.append("%-12s BC1     %6d B  ratio %.2f  PSNR %.2f dB  crc %08x"
                          % (name, len(data), W * H * 2 / len(data), psnr(src, rgb), crc))
            row.append(("BC1 %.1fdB" % psnr(src, rgb), rgb))

        for q, ss in JPEG_VARIANTS:
            if (name, q, ss) in JPEG_SKIP:
                continue
            data = jpeg_encode(img, q, ss)
            rgb = from565(to565(np.asarray(Image.open(io.BytesIO(data)).convert("RGB"))))
            tag = "q%d %s" % (q, "420" if ss == 2 else "444")
            entries.append((T_JPEG, ss, q, data, 0, name))
            report.append("%-12s JPEG %s %6d B  ratio %.2f  PSNR %.2f dB (Pillow decode, RGB565)"
                          % (name, tag, len(data), W * H * 2 / len(data), psnr(src, rgb)))
            row.append(("%s %dB %.1fdB" % (tag, len(data), psnr(src, rgb)), rgb))
        sheet_rows.append((name, row))

    # ---- blob ----
    hdr_size = 16 + 32 * len(entries)
    off = (hdr_size + 7) & ~7
    toc = b""
    body = b""
    for t, ss, q, data, crc, name in entries:
        pad = (-(off + len(body))) % 8
        body += b"\0" * pad
        toc += struct.pack("<BBBBIIIHH12s", t, ss, q, 0, off + len(body), len(data), crc,
                           W, H, name.encode())
        body += data
    total = off + len(body)
    blob = struct.pack("<4sIII", b"BNCH", 1, len(entries), total) + toc
    blob += b"\0" * (off - len(blob)) + body
    assert len(blob) == total
    if total > NZW_SIZE:
        sys.exit("bench data too large: %d > %d bytes" % (total, NZW_SIZE))

    os.makedirs(os.path.dirname(os.path.abspath(a.output)), exist_ok=True)
    with open(a.output, "wb") as f:
        f.write(blob)
    report.append("blob: %d entries, %d / %d bytes" % (len(entries), total, NZW_SIZE))
    text = "\n".join(report)
    print(text)
    with open(os.path.splitext(a.output)[0] + "_info.txt", "w", encoding="utf-8") as f:
        f.write(text + "\n")

    if a.sheet:
        cols = max(len(r) for _, r in sheet_rows)
        lab = 14
        sheet = Image.new("RGB", (cols * W, len(sheet_rows) * (H + lab)), (32, 32, 32))
        d = ImageDraw.Draw(sheet)
        for y, (name, row) in enumerate(sheet_rows):
            for x, (label, rgb) in enumerate(row):
                sheet.paste(Image.fromarray(rgb), (x * W, y * (H + lab) + lab))
                d.text((x * W + 2, y * (H + lab) + 1), "%s: %s" % (name, label) if x == 0 else label,
                       fill=(255, 255, 255))
        sheet.save(a.sheet)


if __name__ == "__main__":
    main()
