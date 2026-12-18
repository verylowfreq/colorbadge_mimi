#!/usr/bin/env python3
"""Generate a raw RGB565 big-endian bitmap for the ST7789 (default 240x240).

  python tools/gen_image.py -o build/image.bin                 # test pattern
  python tools/gen_image.py -o build/image.bin -i photo.png    # convert an image
  python tools/gen_image.py -o build/image.bin --preview p.png # also save a PNG preview

The output is width*height*2 bytes, pixel order left->right, top->bottom,
each pixel as 2 bytes MSB first (exactly the order ST7789 expects on RAMWR).
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageOps


def test_pattern(w, h):
    img = Image.new("RGB", (w, h), (0, 0, 0))
    d = ImageDraw.Draw(img)

    # Upper half: 8 color bars
    bars = [(255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0),
            (255, 0, 255), (255, 0, 0), (0, 0, 255), (0, 0, 0)]
    top = h // 2
    for i, c in enumerate(bars):
        x0 = i * w // len(bars)
        x1 = (i + 1) * w // len(bars) - 1
        d.rectangle([x0, 0, x1, top - 1], fill=c)

    # Lower half: R / G / B / gray gradients (shows RGB565 banding and byte order)
    rows = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 1)]
    band = (h - top) // len(rows)
    for r, (mr, mg, mb) in enumerate(rows):
        y0 = top + r * band
        y1 = h - 1 if r == len(rows) - 1 else y0 + band - 1
        for x in range(w):
            v = x * 255 // (w - 1)
            d.line([x, y0, x, y1], fill=(v * mr, v * mg, v * mb))

    # Orientation markers: red square top-left, green square top-right
    m = 24
    d.rectangle([4, 4, 4 + m - 1, 4 + m - 1], fill=(255, 0, 0), outline=(0, 0, 0))
    d.rectangle([w - 5 - m + 1, 4, w - 5, 4 + m - 1], fill=(0, 255, 0), outline=(0, 0, 0))

    # 1px white frame (checks window offsets / edges)
    d.rectangle([0, 0, w - 1, h - 1], outline=(255, 255, 255))
    return img


def load_image(path, w, h):
    img = Image.open(path).convert("RGB")
    return ImageOps.fit(img, (w, h), method=Image.LANCZOS, centering=(0.5, 0.5))


def to_rgb565_be(img):
    raw = img.convert("RGB").tobytes()
    out = bytearray(len(raw) // 3 * 2)
    for i in range(len(raw) // 3):
        r, g, b = raw[3 * i], raw[3 * i + 1], raw[3 * i + 2]
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out[2 * i] = v >> 8
        out[2 * i + 1] = v & 0xFF
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True, help="output raw .bin file")
    ap.add_argument("-i", "--input", help="source image (PNG/JPG...); omitted = test pattern")
    ap.add_argument("--width", type=int, default=240)
    ap.add_argument("--height", type=int, default=240)
    ap.add_argument("--preview", help="also write the (pre-quantization) image as PNG")
    a = ap.parse_args()

    img = load_image(a.input, a.width, a.height) if a.input else test_pattern(a.width, a.height)
    data = to_rgb565_be(img)
    assert len(data) == a.width * a.height * 2

    os.makedirs(os.path.dirname(os.path.abspath(a.output)), exist_ok=True)
    with open(a.output, "wb") as f:
        f.write(data)
    if a.preview:
        img.save(a.preview)
    print(f"{a.output}: {a.width}x{a.height} RGB565 BE, {len(data)} bytes", file=sys.stderr)


if __name__ == "__main__":
    main()
