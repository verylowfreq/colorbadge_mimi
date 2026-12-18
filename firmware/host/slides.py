#!/usr/bin/env python3
"""
slides.py - manage the images of the CH32V203 LCD slideshow over USB (WinUSB, no driver install)

  pip install pyusb libusb-package pillow numpy      (+ ffmpeg on PATH for videos)

  python host/slides.py info                      # flash ID, LCD size, stored items, free slots
  python host/slides.py write photo.jpg           # convert (center crop to the LCD size) to BC1
  python host/slides.py write photo.jpg --format rgb565     # uncompressed
  python host/slides.py write photo.jpg --format bc1-8x4    # 8x4 blocks: 3/4 the size of BC1
  python host/slides.py write pattern --slot 0    # generated test pattern labelled "SLOT 0"
  python host/slides.py write image.bin --raw     # already raw RGB565 big-endian, LCD size
  python host/slides.py video clip.mp4            # BC1 video, 15fps
  python host/slides.py video clip.mp4 --fps 30 --start 1.5 --duration 3
  python host/slides.py video clip.mp4 --slot 0   # from slot 0: may use the whole flash
  python host/slides.py video clip.mp4 --fps 50 --format rgb565 --frames 20   # uncompressed
  python host/slides.py video clip.mp4 --format bc1-8x8   # 8x8 blocks: 5/8 the size of BC1
  python host/slides.py measure --seconds 5       # frame rate of the item on screen
  python host/slides.py delete 0                  # any slot of a still image or video
  python host/slides.py show 2                    # show the item covering slot 2 now
  python host/slides.py interval 3000             # slideshow interval in ms (0 = pause)
  python host/slides.py status
  python host/slides.py verify --rounds 20        # flash read test: re-read everything, check CRCs
  python host/slides.py bootloader                # restart into the CAT Bootloader (host/catboot.py)
  python host/slides.py live photo.jpg            # live display: straight to the LCD, not stored
  python host/slides.py live clip.mp4 --fps 0     # stream a video as fast as it goes (BC1)
  python host/slides.py live-end                  # back to the slideshow
  python host/slides.py buttons --watch           # switch state (GET_INPUT)

Slots: 128 x 32KB (4MB). Every item (still image or video) starts at a slot and takes
ceil((256 + data bytes) / 32KB) consecutive slots, e.g. 320x240: a BC1 still 2 slots, a
BC1 8x4 or 8x8 one 1, an uncompressed one 5; 240x240: 1 (any BC1) and 4. At most 20 items (GET_INFO max_items). Without --slot
an item goes to the first free run of slots that is large enough (a video that fits nowhere
is cut to the largest free run). With --slot N it is written from slot N and the items it
overlaps are deleted. Pictures are converted to the LCD size the device reports.
Measuring: `interval 0` (so the item loops), `show SLOT`, then `measure`.
Formats (--format): bc1 = 4x4 blocks, 4 bits per pixel; bc1-8x4 / bc1-8x8 = the same two
colors per 8x4 / 8x8 block (3 / 2.5 bits per pixel, coarser colors); rgb565 = uncompressed.
The device lists the ones it decodes (info); older firmware has only bc1 and rgb565.
Live display: frames go over USB straight to the LCD (LIVE_FRAME + Bulk OUT), nothing is
written to the flash. The slideshow stands still until LIVE_END, a slideshow command, USB
unplugged or the frame timeout; the switches then only report to the PC (`buttons`).

Protocol: src/usb/proto.h (keep the struct formats below in sync).
"""
import argparse
import os
import struct
import sys
import time
import zlib

import usb.core
import usb.util
import libusb_package

VID, PID = 0x1209, 0x0001
EP_BULK_OUT = 0x01
VENDOR_IN, VENDOR_OUT = 0xC0, 0x40

VREQ_GET_INFO = 0x01
VREQ_GET_STATUS = 0x02
VREQ_GET_SLOT = 0x03
VREQ_GET_MAP = 0x04
VREQ_GET_VERIFY = 0x05
VREQ_WRITE_BEGIN = 0x10
VREQ_ABORT = 0x11
VREQ_DELETE = 0x12
VREQ_SHOW = 0x13
VREQ_SET_INTERVAL = 0x14
VREQ_VERIFY = 0x15
VREQ_BOOTLOADER = 0x16
VREQ_LIVE_FRAME = 0x17
VREQ_LIVE_END = 0x18
VREQ_GET_INPUT = 0x19

INFO_MAGIC = 0x53444C53
ITEM_MAGIC = 0x34494C53           # item header "SLI4"
PROTO_VERSION = 5
LOOPS_FOREVER = 0                 # video loops: play it until switched on the device
TOTAL_SLOTS = 128
SLOT_SIZE = 0x8000
DATA_OFFSET = 0x100               # data starts after the header page
NO_SLOT = 0xFF
SHOWN_LIVE = 0xFE                 # GET_STATUS shown while live frames are on screen
FEAT_LIVE = 0x01                  # GET_INFO features: LIVE_FRAME / LIVE_END
FEAT_INPUT = 0x02                 # GET_INPUT
FMT_RGB565_BE = 0
FMT_BC1 = 1
FMT_VIDEO_BC1 = 2
FMT_VIDEO_RGB565 = 3
FMT_BC1_8X4 = 4
FMT_VIDEO_BC1_8X4 = 5
FMT_BC1_8X8 = 6
FMT_VIDEO_BC1_8X8 = 7
VIDEO_FORMATS = (FMT_VIDEO_BC1, FMT_VIDEO_RGB565, FMT_VIDEO_BC1_8X4, FMT_VIDEO_BC1_8X8)
FORMATS = {"bc1": FMT_BC1, "bc1-8x4": FMT_BC1_8X4, "bc1-8x8": FMT_BC1_8X8,
           "rgb565": FMT_RGB565_BE}
VIDEO_FORMAT_ARGS = {"bc1": FMT_VIDEO_BC1, "bc1-8x4": FMT_VIDEO_BC1_8X4,
                     "bc1-8x8": FMT_VIDEO_BC1_8X8, "rgb565": FMT_VIDEO_RGB565}
FORMAT_NAMES = {FMT_RGB565_BE: "RGB565", FMT_BC1: "BC1", FMT_VIDEO_BC1: "VIDEO",
                FMT_VIDEO_RGB565: "VIDEO565", FMT_BC1_8X4: "BC1-8x4", FMT_VIDEO_BC1_8X4: "VID-8x4",
                FMT_BC1_8X8: "BC1-8x8", FMT_VIDEO_BC1_8X8: "VID-8x8"}
# BC1 family: block width, height (bytes per block = 4 + w*h/4)
BLOCKS = {FMT_BC1: (4, 4), FMT_VIDEO_BC1: (4, 4), FMT_BC1_8X4: (8, 4),
          FMT_VIDEO_BC1_8X4: (8, 4), FMT_BC1_8X8: (8, 8), FMT_VIDEO_BC1_8X8: (8, 8)}
MIN_FRAME_US, MAX_FRAME_US = 20000, 1000000

INFO_FMT = "<IBBBBIIBBHHHIIII"    # sld_info_t (40)
STATUS_FMT = "<BBBBIIIIIHHI"      # sld_status_t (32)
HDR_FMT = "<IBBHHHII32sBBHII"     # sld_header_t (64)
BEGIN_FMT = "<BBHHHII32sIB3x"     # sld_write_begin_t (56)
VERIFY_FMT = "<BBBBIII"           # sld_verify_t (16)
LIVE_FMT = "<BBHHHHHII"           # sld_live_frame_t (20)
INPUT_FMT = "<BB3sBHI"            # sld_input_t (12)
assert struct.calcsize(LIVE_FMT) == 20 and struct.calcsize(INPUT_FMT) == 12
assert struct.calcsize(INFO_FMT) == 40 and struct.calcsize(STATUS_FMT) == 32
assert struct.calcsize(HDR_FMT) == 64 and struct.calcsize(BEGIN_FMT) == 56

STATES = {0: "IDLE", 1: "ERASING", 2: "RECEIVING", 3: "VERIFYING", 4: "DONE", 5: "ERROR"}
ERRORS = {0: "none", 1: "no flash", 2: "bad param", 3: "erase failed", 4: "program failed",
          5: "overrun", 6: "CRC mismatch", 7: "aborted", 8: "USB reset"}

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools")


def item_span(length):
    """slots an item with `length` data bytes occupies (header page + data)"""
    return (DATA_OFFSET + length + SLOT_SIZE - 1) // SLOT_SIZE


def picture_bytes(fmt, w, h):
    """bytes of one picture (still image or video frame)"""
    if fmt in BLOCKS:
        bw, bh = BLOCKS[fmt]
        return (w // bw) * (h // bh) * (4 + bw * bh // 4)
    return w * h * 2


def need_format(info, fmt):
    """Stops when the firmware does not decode `fmt` (GET_INFO formats)"""
    if not info["formats"] & (1 << fmt):
        raise SystemExit("the firmware does not support the %s format (update it)"
                         % FORMAT_NAMES[fmt])


def encode_picture(rgb, fmt):
    """uint8 (h, w, 3) -> one picture in `fmt` (still or video format)"""
    if fmt in BLOCKS:
        return load_tool("bc1").encode(rgb, *BLOCKS[fmt])
    from PIL import Image
    return load_tool("gen_image").to_rgb565_be(Image.fromarray(rgb))


# ---------------------------------------------------------------------------
# Device access
# ---------------------------------------------------------------------------
def open_device():
    dev = usb.core.find(idVendor=VID, idProduct=PID, backend=libusb_package.get_libusb1_backend())
    if dev is None:
        raise SystemExit("device not found (VID=%04X PID=%04X)" % (VID, PID))
    info = get_info(dev)
    if info["magic"] != INFO_MAGIC:
        raise SystemExit("unexpected firmware (GET_INFO magic %08X)" % info["magic"])
    if info["proto"] != PROTO_VERSION:
        raise SystemExit("firmware speaks protocol %d, this tool %d: update the firmware or the tool"
                         % (info["proto"], PROTO_VERSION))
    return dev


def get_info(dev):
    raw = bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_INFO, 0, 0, 40))
    if len(raw) < 40:   # an older firmware (protocol 2 sends 32 bytes)
        magic, proto = struct.unpack_from("<IB", raw)
        return dict(magic=magic, proto=proto)
    (magic, proto, max_items, flash_ok, formats, jedec, slot_size, total_slots, features,
     map_gen, lcd_w, lcd_h, interval_ms, uptime_ms, flash_size, _) = struct.unpack(INFO_FMT, raw)
    return dict(magic=magic, proto=proto, max_items=max_items, flash_ok=flash_ok,
                formats=formats, jedec=jedec, slot_size=slot_size, total_slots=total_slots,
                features=features, map_gen=map_gen, lcd_w=lcd_w, lcd_h=lcd_h,
                interval_ms=interval_ms, uptime_ms=uptime_ms, flash_size=flash_size)


def get_status(dev):
    raw = bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_STATUS, 0, 0, 32))
    (state, error, slot, shown, expected, received, programmed, draw_us, draw_max_us, frame,
     late, drawn) = struct.unpack(STATUS_FMT, raw)
    return dict(state=state, error=error, slot=slot, shown=shown, expected=expected,
                received=received, programmed=programmed, draw_us=draw_us,
                draw_max_us=draw_max_us, frame=frame, late=late, drawn=drawn)


def get_map(dev):
    """first slot of the item covering each of the 128 slots (None = free)"""
    raw = bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_MAP, 0, 0, TOTAL_SLOTS))
    return [None if b == NO_SLOT else b for b in raw]


def parse_header(raw):
    (magic, ver, loops, fmt, w, h, length, crc, name, first, span, frames, frame_us,
     _) = struct.unpack(HDR_FMT, raw)
    if magic != ITEM_MAGIC:
        return None
    if ver < 2:
        loops = 1      # header version 1 (protocol 4): videos played once
    return dict(format=fmt, width=w, height=h, length=length, crc32=crc, slot=first, span=span,
                frames=frames, frame_us=frame_us, loops=loops, video=fmt in VIDEO_FORMATS,
                name=name.split(b"\0", 1)[0].decode("utf-8", "replace"))


def get_slot(dev, slot):
    """Header of the item covering `slot` (its "slot" is the item's first slot) or None"""
    return parse_header(bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_SLOT, 0, slot, 64)))


def get_items(dev):
    """-> (map, {first slot: header}) for everything stored"""
    m = get_map(dev)
    return m, {f: get_slot(dev, f) for f in sorted({x for x in m if x is not None})}


def vendor_out(dev, req, value=0, index=0, data=None, what=""):
    try:
        dev.ctrl_transfer(VENDOR_OUT, req, value, index, data)
    except usb.core.USBError as e:
        raise SystemExit("%s rejected by the device (%s). Busy, or invalid parameter?" % (what, e))


def fmt_status(st):
    s = "%s" % STATES.get(st["state"], st["state"])
    if st["state"] == 5:
        s += " (%s)" % ERRORS.get(st["error"], st["error"])
    return s


def wait_state(dev, done_states, timeout_s):
    t0 = time.perf_counter()
    while True:
        st = get_status(dev)
        if st["state"] in done_states or st["state"] == 5:
            return st
        if time.perf_counter() - t0 > timeout_s:
            raise SystemExit("timeout waiting for the device (state %s)" % fmt_status(st))
        time.sleep(0.05)


def need_feature(info, bit, what):
    if not info.get("features", 0) & bit:
        raise SystemExit("the firmware has no %s: update it (host/catboot.py)" % what)


def check_flash(info):
    if not info["flash_ok"]:
        raise SystemExit("device reports no external flash")


# ---------------------------------------------------------------------------
# Image preparation (reuses tools/gen_image.py and tools/bc1.py)
# ---------------------------------------------------------------------------
def load_tool(name):
    sys.path.insert(0, os.path.abspath(TOOLS))
    return __import__(name)


def make_image_bytes(src, raw, fmt, w, h, label):
    """-> data of one still picture in `fmt` (raw: the file as-is, RGB565)"""
    if raw:
        data = open(src, "rb").read()
        if len(data) != w * h * 2:
            raise SystemExit("raw file must be %d bytes (%dx%d RGB565), got %d"
                             % (w * h * 2, w, h, len(data)))
        return data
    g = load_tool("gen_image")
    if src == "pattern":
        img = g.test_pattern(w, h)
        from PIL import ImageDraw, ImageFont
        d = ImageDraw.Draw(img)
        font = ImageFont.load_default(size=40)
        box = d.textbbox((0, 0), label, font=font)
        tw, th = box[2] - box[0], box[3] - box[1]
        x, y = (w - tw) // 2, h // 2 - th - 8
        d.rectangle([x - 6, y - 4, x + tw + 6, y + th + 10], fill=(0, 0, 0))
        d.text((x, y), label, font=font, fill=(255, 255, 255))
    else:
        img = g.load_image(src, w, h)
    if fmt in BLOCKS:
        import numpy as np
        return encode_picture(np.asarray(img.convert("RGB")), fmt)
    return g.to_rgb565_be(img)


# ---------------------------------------------------------------------------
# Placement
# ---------------------------------------------------------------------------
def free_runs(m, lo, hi):
    """[(first, length)] of free slots in [lo, hi)"""
    runs, i = [], lo
    while i < hi:
        if m[i] is None:
            j = i
            while j < hi and m[j] is None:
                j += 1
            runs.append((i, j - i))
            i = j
        else:
            i += 1
    return runs


def pick_slots(m, slot, need):
    """-> (first slot, slots available from there). slot=None: the first free run that fits,
    else the largest one (the caller cuts a video, or gives up on a still)."""
    if slot is not None:
        return slot, len(m) - slot
    runs = free_runs(m, 0, len(m))
    if not runs:
        raise SystemExit("no free slot: delete an item, or give --slot to overwrite")
    for a, n in runs:
        if n >= need:
            return a, n
    return max(runs, key=lambda r: (r[1], -r[0]))


def check_room(info, items, first, span):
    """the items the new one does not overlap must leave room under max_items"""
    keep = [x for x in items.values() if x["slot"] + x["span"] <= first or x["slot"] >= first + span]
    if len(keep) >= info["max_items"]:
        raise SystemExit("already %d items: delete one first" % len(keep))


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------
def describe(h):
    if h["video"]:
        fps = 1e6 / h["frame_us"] if h["frame_us"] else 0
        loops = "forever" if h["loops"] == LOOPS_FOREVER else "x%d" % h["loops"]
        return "%-8s %dx%d %4d frames %5.2ffps %5.1fs %-7s %8d bytes crc %08X  %s" % (
            FORMAT_NAMES.get(h["format"], h["format"]), h["width"], h["height"], h["frames"],
            fps, h["frames"] * h["frame_us"] / 1e6, loops, h["length"], h["crc32"], h["name"])
    return "%-8s %dx%d %8d bytes crc %08X  %s" % (
        FORMAT_NAMES.get(h["format"], h["format"]), h["width"], h["height"], h["length"],
        h["crc32"], h["name"])


def cmd_info(dev, args):
    info = get_info(dev)
    print("protocol %d, uptime %.1f s" % (info["proto"], info["uptime_ms"] / 1000))
    print("flash: JEDEC %06X %s, %d KB" % (info["jedec"], "OK" if info["flash_ok"] else "NOT FOUND",
                                           info["flash_size"] // 1024))
    print("LCD %dx%d, %d slots x %d KB, up to %d items" % (
        info["lcd_w"], info["lcd_h"], info["total_slots"], info["slot_size"] // 1024,
        info["max_items"]))
    print("slideshow interval: %s" % ("paused" if info["interval_ms"] == 0
                                       else "%d ms" % info["interval_ms"]))
    feats = [n for b, n in ((FEAT_LIVE, "live display"), (FEAT_INPUT, "switch input"))
             if info["features"] & b]
    print("features: %s" % (", ".join(feats) or "-"))
    print("formats: %s" % (" ".join(FORMAT_NAMES.get(b, str(b)) for b in range(8)
                                     if info["formats"] & (1 << b)) or "-"))
    st = get_status(dev)
    if st["shown"] == SHOWN_LIVE:
        print("live display on screen")
    m, items = get_items(dev)
    for f, h in items.items():
        mark = "*" if st["shown"] == f else " "
        size_note = "" if (h["width"], h["height"]) == (info["lcd_w"], info["lcd_h"]) \
            else "  (not shown: other LCD size)"
        print("%s slots %3d-%3d: %s%s" % (mark, f, f + h["span"] - 1, describe(h), size_note))
    runs = free_runs(m, 0, len(m))
    print("%d of %d item(s), %d of %d slots free%s" % (
        len(items), info["max_items"], sum(n for _, n in runs), len(m),
        (", free: " + " ".join("%d-%d" % (a, a + n - 1) for a, n in runs)) if runs else ""))


def shown_name(shown):
    return "-" if shown == NO_SLOT else "live" if shown == SHOWN_LIVE else str(shown)


def cmd_status(dev, args):
    st = get_status(dev)
    print("%s slot=%d shown=%s expected=%d received=%d programmed=%d" % (
        fmt_status(st), st["slot"], shown_name(st["shown"]),
        st["expected"], st["received"], st["programmed"]))
    print("drawing: last %.1f ms, max %.1f ms since shown, frame %d, late frames %d, "
          "%d pictures drawn since power-up" % (
              st["draw_us"] / 1000, st["draw_max_us"] / 1000, st["frame"], st["late"],
              st["drawn"]))


def cmd_write(dev, args):
    info = get_info(dev)
    check_flash(info)
    w, h = info["lcd_w"], info["lcd_h"]
    fmt = FMT_RGB565_BE if args.raw else FORMATS[args.format]
    need_format(info, fmt)
    span = item_span(picture_bytes(fmt, w, h))
    m, items = get_items(dev)
    first, avail = pick_slots(m, args.slot, span)
    if avail < span:
        if args.slot is not None:
            raise SystemExit("a %dx%d %s image takes %d slots: slot %d is too close to the end"
                             % (w, h, FORMAT_NAMES[fmt], span, first))
        raise SystemExit("no free run of %d slots: delete an item, or give --slot to overwrite"
                         % span)
    check_room(info, items, first, span)
    data = make_image_bytes(args.image, args.raw, fmt, w, h, "SLOT %d" % first)
    name = args.name or ("pattern" if args.image == "pattern" else os.path.basename(args.image))
    send_item(dev, first, fmt, w, h, data, name, span)


def loop_count(s):
    n = int(s, 0)
    if not 0 <= n <= 255:
        raise argparse.ArgumentTypeError("loops must be 0..255 (0 = forever)")
    return n


def utf8_name(name):
    """max 31 bytes + NUL, cut on a UTF-8 character boundary"""
    return name.encode("utf-8")[:31].decode("utf-8", "ignore").encode("utf-8")


def pack_begin(slot, fmt, w, h, data, name, frames=0, frame_us=0, loops=1):
    crc = zlib.crc32(data) & 0xFFFFFFFF
    return struct.pack(BEGIN_FMT, slot, fmt, w, h, frames, len(data), crc, utf8_name(name),
                       frame_us, loops), crc


def send_item(dev, slot, fmt, w, h, data, name, span, frames=0, frame_us=0, loops=1):
    begin, crc = pack_begin(slot, fmt, w, h, data, name, frames, frame_us, loops)

    m, items = get_items(dev)
    for first in sorted({m[i] for i in range(slot, slot + span) if m[i] is not None}):
        it = items[first]
        print('replaces slot %d: %s "%s"' % (first, FORMAT_NAMES.get(it["format"], "?"), it["name"]))

    t0 = time.perf_counter()
    vendor_out(dev, VREQ_WRITE_BEGIN, data=begin, what="WRITE_BEGIN")
    st = wait_state(dev, (2,), timeout_s=30)               # ERASING -> RECEIVING
    if st["state"] != 2:
        raise SystemExit("erase failed: %s" % fmt_status(st))
    t1 = time.perf_counter()

    # The device NAKs while it programs pages and erases the next block; keep timeouts
    # generous (cancelling a NAKed bulk OUT can upset hubs, see usb_stack tutorial chapter 09).
    step = 4096
    for off in range(0, len(data), step):
        dev.write(EP_BULK_OUT, data[off:off + step], timeout=10000)
        if len(data) > 256 * 1024 and (off // step) % 64 == 63:
            print("  %3d%% sent" % ((off + step) * 100 // len(data)), flush=True)
    t2 = time.perf_counter()

    st = wait_state(dev, (4,), timeout_s=60)               # VERIFYING -> DONE
    t3 = time.perf_counter()
    if st["state"] != 4:
        raise SystemExit("write failed: %s" % fmt_status(st))
    print("slots %d-%d <- %s %s (%d bytes, crc %08X): erase %.2fs, transfer %.2fs (%.0f KB/s), "
          "verify %.2fs, total %.2fs" % (
              slot, slot + span - 1, FORMAT_NAMES[fmt], name, len(data), crc, t1 - t0, t2 - t1,
              len(data) / 1024 / max(t2 - t1, 1e-6), t3 - t2, t3 - t0))


# ---------------------------------------------------------------------------
# Video
# ---------------------------------------------------------------------------
def extract_frames(path, w, h, fps, start, duration, max_frames):
    """ffmpeg: scale to cover w x h, center crop, resample to `fps`
    -> uint8 array (n, h, w, 3)"""
    import shutil
    import subprocess
    import numpy as np
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise SystemExit("ffmpeg not found on PATH (needed to read videos)")
    cmd = [ffmpeg, "-v", "error"]
    if start:
        cmd += ["-ss", str(start)]
    cmd += ["-i", path]
    if duration:
        cmd += ["-t", str(duration)]
    cmd += ["-vf", "fps=%s,scale=%d:%d:force_original_aspect_ratio=increase:flags=area,crop=%d:%d"
            % (fps, w, h, w, h),
            "-frames:v", str(max_frames), "-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise SystemExit("ffmpeg failed: %s" % r.stderr.decode(errors="replace").strip())
    n = len(r.stdout) // (w * h * 3)
    if n == 0:
        raise SystemExit("no frames decoded from %s" % path)
    return np.frombuffer(r.stdout[:n * w * h * 3], dtype=np.uint8).reshape(n, h, w, 3)


def encode_video(path, w, h, fps, start, duration, max_frames, fmt=FMT_VIDEO_BC1):
    """-> (bytes of all frames in `fmt`, frame count)"""
    frames = extract_frames(path, w, h, fps, start, duration, max_frames)
    return b"".join(encode_picture(f, fmt) for f in frames), len(frames)


def cmd_video(dev, args):
    info = get_info(dev)
    check_flash(info)
    w, h = info["lcd_w"], info["lcd_h"]
    fmt = VIDEO_FORMAT_ARGS[args.format]
    need_format(info, fmt)
    pic = picture_bytes(fmt, w, h)
    frame_us = round(1e6 / args.fps)
    if not MIN_FRAME_US <= frame_us <= MAX_FRAME_US:
        raise SystemExit("--fps must be between 1 and 50")
    max_all = (info["total_slots"] * info["slot_size"] - DATA_OFFSET) // pic
    if args.frames:
        max_all = min(max_all, args.frames)

    t0 = time.perf_counter()
    data, n = encode_video(args.file, w, h, args.fps, args.start, args.duration, max_all, fmt)
    t_enc = time.perf_counter() - t0
    m, items = get_items(dev)
    first, avail = pick_slots(m, args.slot, item_span(n * pic))
    fit = (avail * info["slot_size"] - DATA_OFFSET) // pic
    if fit == 0:
        raise SystemExit("not even one frame fits from slot %d" % first)
    if n > fit:
        print("%d frames (%.1fs) do not fit from slot %d: cut to %d frames (%.1fs)"
              % (n, n / args.fps, first, fit, fit / args.fps))
        n = fit
        data = data[:n * pic]
    span = item_span(n * pic)
    check_room(info, items, first, span)
    print("%s: %dx%d %s, %d frames at %g fps (%.2fs), %s, %d bytes, slots %d-%d (convert %.1fs)"
          % (args.file, w, h, FORMAT_NAMES[fmt], n, args.fps, n / args.fps,
             "played until switched" if args.loops == LOOPS_FOREVER else "played %d time(s)"
             % args.loops, len(data), first, first + span - 1, t_enc))
    name = args.name or os.path.splitext(os.path.basename(args.file))[0]
    send_item(dev, first, fmt, w, h, data, name, span, frames=n, frame_us=frame_us,
              loops=args.loops)


def cmd_measure(dev, args):
    """Frame rate of the item on screen, from the device's count of pictures drawn"""
    info = get_info(dev)
    st0 = get_status(dev)
    if st0["shown"] == NO_SLOT:
        raise SystemExit("no stored item on screen")
    if st0["shown"] == SHOWN_LIVE:
        return measure_live(dev, args)
    h = get_slot(dev, st0["shown"])
    m, items = get_items(dev)
    print("slot %d: %s" % (st0["shown"], describe(h)))
    if not h["video"]:
        print("a still image is drawn once: measure a video (a one-frame video repeats its "
              "frame at its frame rate)")
    if info["interval_ms"] and len(items) > 1:
        print("note: the slideshow moves on after the video; run `interval 0` so it loops")

    st0 = get_status(dev)      # again: the queries above took time
    t0 = time.perf_counter()
    time.sleep(args.seconds)
    st1 = get_status(dev)
    t1 = time.perf_counter()
    if st1["shown"] != st0["shown"]:
        print("note: slot %s is on screen now: the item changed during the measurement"
              % ("-" if st1["shown"] == NO_SLOT else st1["shown"]))
    n = (st1["drawn"] - st0["drawn"]) & 0xFFFFFFFF
    fps = n / (t1 - t0)
    pic = h["length"] // max(h["frames"], 1)
    print("%d pictures in %.2f s: %.2f fps (%.1f ms per picture)" % (
        n, t1 - t0, fps, 1000 / fps if fps else 0))
    if st1["shown"] == SHOWN_LIVE:
        return
    print("drawing: last %.2f ms, max %.2f ms since shown, late frames %d" % (
        st1["draw_us"] / 1000, st1["draw_max_us"] / 1000, st1["late"]))
    if fps:
        print("data: flash %.0f KB/s (%d bytes per picture), LCD %.0f KB/s (%d bytes per picture)"
              % (pic * fps / 1024, pic, h["width"] * h["height"] * 2 * fps / 1024,
                 h["width"] * h["height"] * 2))
    if h["video"] and h["frame_us"]:
        want = 1e6 / h["frame_us"]
        if fps >= want * 0.97:
            print("limited by the video's frame period (%.2f fps): the maximum is higher, "
                  "write it with --fps 50" % want)
        else:
            print("slower than the video's %.2f fps: every frame is late, this is the maximum"
                  % want)


def measure_live(dev, args):
    """Frame rate of the live display (frames streamed by another program)"""
    st0 = get_status(dev)
    t0 = time.perf_counter()
    time.sleep(args.seconds)
    st1 = get_status(dev)
    t1 = time.perf_counter()
    n = (st1["drawn"] - st0["drawn"]) & 0xFFFFFFFF
    fps = n / (t1 - t0)
    print("live display: %d frames in %.2f s: %.2f fps" % (n, t1 - t0, fps))
    print("frame time (receive + draw): last %.2f ms, max %.2f ms" % (
        st1["draw_us"] / 1000, st1["draw_max_us"] / 1000))


def cmd_delete(dev, args):
    vendor_out(dev, VREQ_DELETE, 0, args.slot, what="DELETE")
    time.sleep(0.4)   # 4KB sector erase, max 250ms
    print("slot %d deleted" % args.slot)


def cmd_show(dev, args):
    vendor_out(dev, VREQ_SHOW, 0, args.slot, what="SHOW")


def cmd_interval(dev, args):
    ms = args.ms
    vendor_out(dev, VREQ_SET_INTERVAL, ms & 0xFFFF, (ms >> 16) & 0xFFFF, what="SET_INTERVAL")


def cmd_verify(dev, args):
    """Re-read every stored item on the device and compare its CRC (tests the flash SPI clock)"""
    rounds = max(1, min(255, args.rounds))
    vendor_out(dev, VREQ_VERIFY, rounds, 0, what="VERIFY")
    t0 = time.perf_counter()
    last = -1
    while True:
        st = get_status(dev)
        if st["state"] in (4, 5) and time.perf_counter() - t0 > 0.05:
            break
        if st["expected"]:
            pct = st["programmed"] * 100 // st["expected"]
            if pct // 10 != last // 10:
                print("  %3d%% (%.1f / %.1f MB)" % (pct, st["programmed"] / 1048576,
                                                    st["expected"] / 1048576), flush=True)
                last = pct
        if time.perf_counter() - t0 > 30 + 10 * rounds:
            raise SystemExit("timeout waiting for the device (state %s)" % fmt_status(st))
        time.sleep(0.1)
    raw = bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_VERIFY, 0, 0, 16))
    items, bad, first_bad, rnds, nbytes, ms, _ = struct.unpack(VERIFY_FMT, raw)
    rate = nbytes / 1024 / (ms / 1000) if ms else 0
    print("%d item(s) x %d round(s): %.1f MB in %.2f s (%.0f KB/s incl. CRC), %s" % (
        items, rnds, nbytes / 1048576, ms / 1000, rate,
        "all CRCs OK" if bad == 0 else "%d CRC error(s), first at slot %d" % (bad, first_bad)))
    if bad:
        raise SystemExit(1)


def cmd_abort(dev, args):
    vendor_out(dev, VREQ_ABORT, what="ABORT")
    cmd_status(dev, args)


def cmd_bootloader(dev, args):
    vendor_out(dev, VREQ_BOOTLOADER, what="BOOTLOADER")
    print("restarting into the CAT Bootloader (USB F055:6585); write with host/catboot.py")


# ---------------------------------------------------------------------------
# Live display, switches
# ---------------------------------------------------------------------------
def live_end(dev):
    vendor_out(dev, VREQ_LIVE_END, what="LIVE_END")


def live_frame(dev, fmt, x, y, w, h, data, timeout_ms=0):
    """One frame straight to the LCD window (x, y, w, h). LIVE_FRAME STALLs while the device
    still takes the previous frame: retry for a while (longer than the device's 1s stall
    timeout), then send the data in one Bulk OUT transfer."""
    hdr = struct.pack(LIVE_FMT, fmt, 0, x, y, w, h, 0, len(data), timeout_ms)
    t0 = time.perf_counter()
    while True:
        try:
            dev.ctrl_transfer(VENDOR_OUT, VREQ_LIVE_FRAME, 0, 0, hdr)
            break
        except usb.core.USBError as e:
            if time.perf_counter() - t0 > 2.0:
                raise SystemExit("LIVE_FRAME rejected by the device (%s). Writing, or invalid "
                                 "frame?" % e)
            time.sleep(0.001)
    dev.write(EP_BULK_OUT, data, timeout=5000)


def is_still(path):
    """An image file with one frame (else: a video for ffmpeg)"""
    if path == "pattern":
        return True
    try:
        from PIL import Image
        with Image.open(path) as img:
            return getattr(img, "n_frames", 1) == 1
    except Exception:
        return False


def cmd_live(dev, args):
    info = get_info(dev)
    need_feature(info, FEAT_LIVE, "live display")
    w, h = info["lcd_w"], info["lcd_h"]
    fmt = FORMATS[args.format]
    need_format(info, fmt)
    live_end(dev)   # start clean (a previous host may have stopped mid-frame)

    if is_still(args.file):
        data = make_image_bytes(args.file, False, fmt, w, h, "LIVE")
        t0 = time.perf_counter()
        live_frame(dev, fmt, 0, 0, w, h, data, args.timeout)
        print("%s: %dx%d %s, %d bytes in %.1f ms; stays on screen%s" % (
            args.file, w, h, FORMAT_NAMES[fmt], len(data), (time.perf_counter() - t0) * 1000,
            " for %d ms" % args.timeout if args.timeout else " (live-end: back to the slideshow)"))
        return

    t0 = time.perf_counter()
    fps_src = args.fps if args.fps else 15
    raw = extract_frames(args.file, w, h, fps_src, args.start, args.duration,
                         args.frames or 1000000)
    frames = [encode_picture(f, fmt) for f in raw]
    print("%s: %d frames %dx%d %s, %d bytes each (convert %.1fs); %s" % (
        args.file, len(frames), w, h, FORMAT_NAMES[fmt], len(frames[0]),
        time.perf_counter() - t0,
        "at %g fps" % args.fps if args.fps else "as fast as possible"), flush=True)

    sent = nbytes = 0
    t0 = time.perf_counter()
    try:
        while True:
            for f in frames:
                if args.fps:
                    wait = t0 + sent / args.fps - time.perf_counter()
                    if wait > 0:
                        time.sleep(wait)
                live_frame(dev, fmt, 0, 0, w, h, f, args.timeout)
                sent += 1
                nbytes += len(f)
            if not args.loop:
                break
    except KeyboardInterrupt:
        print("stopped")
        args.hold = False
    dt = time.perf_counter() - t0
    print("%d frames in %.2f s: %.2f fps, %.0f KB/s" % (
        sent, dt, sent / dt if dt else 0, nbytes / 1024 / dt if dt else 0))
    if args.hold:
        print("the last frame stays (live-end: back to the slideshow)")
    else:
        live_end(dev)


def cmd_live_end(dev, args):
    live_end(dev)


def get_input(dev):
    raw = bytes(dev.ctrl_transfer(VENDOR_IN, VREQ_GET_INPUT, 0, 0, 12))
    held, live, presses, live_errors, _, uptime_ms = struct.unpack(INPUT_FMT, raw)
    return dict(held=held, live=live, presses=list(presses), live_errors=live_errors,
                uptime_ms=uptime_ms)


def fmt_input(inp):
    held = " ".join("SW%d" % (i + 1) if inp["held"] & (1 << i) else "---" for i in range(3))
    return "held [%s]  presses SW1 %3d SW2 %3d SW3 %3d  %s%s" % (
        held, *inp["presses"], "live" if inp["live"] else "slideshow",
        ", %d live frame error(s)" % inp["live_errors"] if inp["live_errors"] else "")


def cmd_buttons(dev, args):
    need_feature(get_info(dev), FEAT_INPUT, "switch input")
    last = get_input(dev)
    print(fmt_input(last))
    if not args.watch:
        return
    print("watching, Ctrl+C to stop")
    try:
        while True:
            time.sleep(0.02)
            inp = get_input(dev)
            if (inp["held"], inp["presses"], inp["live"], inp["live_errors"]) != (
                    last["held"], last["presses"], last["live"], last["live_errors"]):
                print("%8.3f s  %s" % (inp["uptime_ms"] / 1000, fmt_input(inp)), flush=True)
                last = inp
    except KeyboardInterrupt:
        pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("status")
    sub.add_parser("abort")
    sub.add_parser("bootloader", help="restart into the CAT Bootloader (firmware update)")
    all_slots = range(TOTAL_SLOTS)
    p = sub.add_parser("write")
    p.add_argument("image", help='image file, or "pattern"')
    p.add_argument("--slot", type=int, choices=all_slots, metavar="SLOT",
                   help="first slot 0..127 (default: first free run that fits). Items it "
                        "overlaps are deleted")
    p.add_argument("--format", choices=FORMATS, default="bc1",
                   help="bc1 (default), bc1-8x4 / bc1-8x8 (larger blocks: smaller, coarser) "
                        "or rgb565 (uncompressed, 4x the slots)")
    p.add_argument("--raw", action="store_true",
                   help="file is raw RGB565 BE of the LCD size already (stored uncompressed)")
    p.add_argument("--name", help="name stored in the header (max 31 bytes)")
    p = sub.add_parser("video")
    p.add_argument("file", help="video file (anything ffmpeg reads; an image gives a still frame)")
    p.add_argument("--fps", type=float, default=15, help="frame rate on the device (default 15)")
    p.add_argument("--start", type=float, help="start time in the file [s]")
    p.add_argument("--duration", type=float, help="length to take from the file [s]")
    p.add_argument("--slot", type=int, choices=all_slots, metavar="SLOT",
                   help="first slot 0..127 (default: first free run that fits, else the "
                        "largest). The video may run up to slot 127; items it overlaps are "
                        "deleted")
    p.add_argument("--name", help="name stored in the header (max 31 bytes)")
    p.add_argument("--format", choices=VIDEO_FORMAT_ARGS, default="bc1",
                   help="bc1 (default), bc1-8x4 / bc1-8x8 (3/4 / 5/8 the size of bc1: "
                        "longer videos, coarser colors) or rgb565 (uncompressed, for measuring)")
    p.add_argument("--frames", type=int, help="at most this many frames")
    p.add_argument("--loops", type=loop_count, default=1,
                   help="times the slideshow plays it before the next item, 1..255 (default 1); "
                        "0 = forever (until switched with SW2 / SW3)")
    p = sub.add_parser("measure", help="frame rate of the item on screen")
    p.add_argument("--seconds", type=float, default=5, help="measuring time (default 5)")
    p = sub.add_parser("delete")
    p.add_argument("slot", type=int, choices=all_slots, metavar="SLOT",
                   help="any slot of the image or video (0..127)")
    p = sub.add_parser("show")
    p.add_argument("slot", type=int, choices=all_slots, metavar="SLOT", help="0..127")
    p = sub.add_parser("interval")
    p.add_argument("ms", type=int)
    p = sub.add_parser("verify", help="re-read every stored item on the device and check its CRC")
    p.add_argument("--rounds", type=int, default=1, help="repeat count (1..255)")
    p = sub.add_parser("live", help="show an image or a video straight on the LCD (not stored)")
    p.add_argument("file", help='image file, "pattern", or a video (anything ffmpeg reads)')
    p.add_argument("--format", choices=FORMATS, default="bc1",
                   help="bc1 (default), bc1-8x4 / bc1-8x8 (less data, coarser colors) or "
                        "rgb565 (uncompressed, 4x the data)")
    p.add_argument("--fps", type=float, default=15,
                   help="video: frame rate (default 15); 0 = as fast as the device takes them "
                        "(frames taken at 15fps)")
    p.add_argument("--start", type=float, help="video: start time in the file [s]")
    p.add_argument("--duration", type=float, help="video: length to take from the file [s]")
    p.add_argument("--frames", type=int, help="video: at most this many frames")
    p.add_argument("--loop", action="store_true", help="video: repeat until Ctrl+C")
    p.add_argument("--timeout", type=int, default=0,
                   help="ms without a new frame after which the device goes back to the "
                        "slideshow (default 0 = stay)")
    p.add_argument("--hold", action="store_true",
                   help="video: keep the last frame on screen (default: back to the slideshow)")
    sub.add_parser("live-end", help="leave the live display, back to the slideshow")
    p = sub.add_parser("buttons", help="switch state (held, presses since power-up)")
    p.add_argument("--watch", action="store_true", help="print every change until Ctrl+C")
    args = ap.parse_args()

    dev = open_device()
    {"info": cmd_info, "status": cmd_status, "abort": cmd_abort, "write": cmd_write,
     "video": cmd_video, "measure": cmd_measure, "delete": cmd_delete, "show": cmd_show,
     "interval": cmd_interval, "verify": cmd_verify,
     "bootloader": cmd_bootloader, "live": cmd_live, "live-end": cmd_live_end,
     "buttons": cmd_buttons}[args.cmd](dev, args)


if __name__ == "__main__":
    main()
