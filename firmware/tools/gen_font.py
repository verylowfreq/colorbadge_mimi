#!/usr/bin/env python3
"""Generate the bitmap font of the settings menu (src/font.h) from a TrueType font.

  python tools/gen_font.py -o build/gen/menu_font.c --src src/menu.c \\
      --font C:/Windows/Fonts/BIZ-UDGothicB.ttc --size 20 --preview build/gen/menu_font.png

Characters: printable ASCII (0x20..0x7E) always, plus every other character that appears in
a string literal of the --src files (UTF-8). Editing the menu strings and rebuilding is all
it takes to get new characters.

Each glyph is cropped to its ink and stored with 2 bits per pixel (4 levels of coverage,
anti-aliased), row by row, 4 pixels per byte with the first pixel in the low bits. Glyph
positions are relative to the top of the line box (the ascender line) and to the pen.
"""
import argparse
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

ASCII = [chr(c) for c in range(0x20, 0x7F)]


def chars_from_sources(paths):
    """Non-ASCII characters of the string literals in the C sources (comments skipped)."""
    found = set()
    for p in paths:
        with open(p, encoding="utf-8") as f:
            src = f.read()
        src = re.sub(r"/\*.*?\*/", " ", src, flags=re.S)
        src = re.sub(r"//[^\n]*", " ", src)
        for lit in re.findall(r'"((?:[^"\\\n]|\\.)*)"', src):
            for ch in lit:
                if ord(ch) > 0x7E:
                    found.add(ch)
    return found


def render(font, ch, ascent, descent, bpp):
    """Returns (w, h, x_off, y_off, advance, levels[]) of one glyph."""
    pad = 8
    adv = int(round(font.getlength(ch)))
    img = Image.new("L", (adv + 2 * pad, ascent + descent + 2 * pad), 0)
    ImageDraw.Draw(img).text((pad, pad), ch, font=font, fill=255)  # anchor 'la': ascender
    box = img.getbbox()
    if box is None:
        return 0, 0, 0, 0, adv, []
    img = img.crop(box)
    top = (1 << bpp) - 1
    levels = [(v * top + 127) // 255 for v in img.tobytes()]
    return img.width, img.height, box[0] - pad, box[1] - pad, adv, levels


def pack(levels, bpp):
    per = 8 // bpp
    out = bytearray((len(levels) + per - 1) // per)
    for i, v in enumerate(levels):
        out[i // per] |= v << ((i % per) * bpp)
    return bytes(out)


def c_array(data, per_line=16):
    lines = []
    for i in range(0, len(data), per_line):
        lines.append("    " + ", ".join("0x%02X" % b for b in data[i:i + per_line]) + ",")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--output", required=True, help="generated C source")
    ap.add_argument("--font", required=True, help="TrueType / OpenType font (.ttf/.otf/.ttc)")
    ap.add_argument("--size", type=int, default=20, help="pixel size")
    ap.add_argument("--src", nargs="+", default=[], help="C sources to take characters from")
    ap.add_argument("--name", default="font_menu", help="C name of the font_t")
    ap.add_argument("--max-bytes", type=int, default=16384,
                    help="fail when the font data is larger (flash budget)")
    ap.add_argument("--preview", help="also write a PNG sheet of all glyphs")
    a = ap.parse_args()
    bpp = 2

    if not os.path.isfile(a.font):
        raise SystemExit("gen_font: font file not found: %s\n"
                         "  set menu_font in build.ninja to a font that exists on this PC "
                         "(e.g. BIZ UDGothic, OFL: C:/Windows/Fonts/BIZ-UDGothicB.ttc)" % a.font)
    font = ImageFont.truetype(a.font, a.size)
    ascent, descent = font.getmetrics()

    chars = sorted(set(ASCII) | chars_from_sources(a.src))
    too_big = [c for c in chars if ord(c) > 0xFFFF]
    if too_big:
        raise SystemExit("gen_font: characters outside the BMP are not supported: %r" % too_big)

    # Characters the font lacks come out as its .notdef box: refuse them
    notdef = bytes(font.getmask("\U0010FFFD"))
    missing = [c for c in chars if c != " " and bytes(font.getmask(c)) == notdef]
    if missing:
        raise SystemExit("gen_font: %s has no glyph for %s"
                         % (os.path.basename(a.font),
                            " ".join("U+%04X" % ord(c) for c in missing)))

    glyphs, bits = [], bytearray()
    for ch in chars:
        w, h, x, y, adv, levels = render(font, ch, ascent, descent, bpp)
        if not (0 <= w < 256 and 0 <= h < 256 and -128 <= x < 128 and -128 <= y < 128
                and 0 <= adv < 256):
            raise SystemExit("gen_font: glyph U+%04X does not fit the table" % ord(ch))
        glyphs.append((ord(ch), len(bits), w, h, x, y, adv, levels))
        bits += pack(levels, bpp)
    if len(bits) > 0xFFFF:
        raise SystemExit("gen_font: glyph data over 64KB (16-bit offsets)")

    total = len(bits) + len(glyphs) * (2 + 8)
    print("%s: %d glyphs (%d non-ASCII), %dpx, line %d, %d bytes"
          % (a.output, len(glyphs), len(chars) - len(ASCII), a.size, ascent + descent, total),
          file=sys.stderr)
    if total > a.max_bytes:
        raise SystemExit("gen_font: %d bytes, more than --max-bytes %d" % (total, a.max_bytes))

    src = []
    src.append("/* Generated by tools/gen_font.py: do not edit.")
    src.append(" * Font: %s, %dpx, %d bpp. Characters: ASCII + %s */"
               % (os.path.basename(a.font), a.size, bpp, " ".join(a.src) or "-"))
    src.append('#include "font.h"')
    src.append("")
    src.append("static const uint16_t cmap[%d] = {" % len(glyphs))
    for i in range(0, len(glyphs), 8):
        src.append("    " + ", ".join("0x%04X" % g[0] for g in glyphs[i:i + 8]) + ",")
    src.append("};")
    src.append("")
    src.append("static const font_glyph_t glyphs[%d] = {" % len(glyphs))
    for cp, off, w, h, x, y, adv, _ in glyphs:
        name = chr(cp) if cp > 0x20 and cp not in (0x2A, 0x2F, 0x5C) else ""
        src.append("    { %5d, %2d, %2d, %3d, %3d, %2d }, /* U+%04X %s */"
                   % (off, w, h, x, y, adv, cp, name))
    src.append("};")
    src.append("")
    src.append("static const uint8_t bits[%d] = {" % len(bits))
    src.append(c_array(bits))
    src.append("};")
    src.append("")
    src.append("const font_t %s = {" % a.name)
    src.append("    .cmap = cmap, .glyphs = glyphs, .bits = bits, .count = %d," % len(glyphs))
    src.append("    .line_h = %d, .ascent = %d," % (ascent + descent, ascent))
    src.append("};")
    os.makedirs(os.path.dirname(os.path.abspath(a.output)), exist_ok=True)
    with open(a.output, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(src) + "\n")

    if a.preview:
        cols, cell_w, cell_h = 16, a.size + 4, ascent + descent + 4
        rows = (len(glyphs) + cols - 1) // cols
        sheet = Image.new("L", (cols * cell_w, rows * cell_h), 40)
        top = (1 << bpp) - 1
        for i, (cp, off, w, h, x, y, adv, levels) in enumerate(glyphs):
            ox, oy = (i % cols) * cell_w + 2, (i // cols) * cell_h + 2
            for n, v in enumerate(levels):
                if v:
                    sheet.putpixel((ox + x + n % w, oy + y + n // w), 40 + v * 215 // top)
        sheet = sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST)
        sheet.save(a.preview)


if __name__ == "__main__":
    main()
