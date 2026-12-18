#!/usr/bin/env python3
"""
capture.py - mirror a rectangle of the PC desktop on the badge (live display, nothing stored)

  pip install pyusb libusb-package pillow numpy

  python host/capture.py                          # drag a rectangle on the screen, then it streams
  python host/capture.py --region 100,100,480,480 # x,y,width,height (physical pixels)
  python host/capture.py --format rgb565 --fps 15
  python host/capture.py --format bc1              # BC1 4x4 blocks: finer colors, more USB data
  python host/capture.py --region 0,0,960,960 --seconds 10    # stop by itself (measuring)

Selecting: drag with the left button; the aspect ratio is locked to the LCD (GET_INFO). Release
to start. Esc or the right button cancels.
While streaming a red frame marks the captured area (yellow while paused).
  Ctrl+C here, or SW2 on the badge: stop; the badge goes back to its slideshow
  SW1: pause / resume (the picture stays)      SW3: mouse pointer on / off

Only what changed since the last frame is sent (up to MAX_RECTS rectangles, one per band of
changed rows), so a mostly still desktop costs little USB time. Full-screen motion is limited
by USB: about 25fps in BC1 and 7fps in RGB565 at 240x240 (README 15.4). The default format is
BC1 8x4 (3/4 the data of BC1 4x4, README 15.5).
Screen reading: Windows GDI (BitBlt) through ctypes, no extra package; elsewhere PIL.ImageGrab
(slow). The process is made DPI aware, so all coordinates are physical pixels of the virtual
screen (the primary monitor's top left is 0,0; monitors left of / above it are negative).
The badge leaves the live display by itself when no frame comes for --timeout ms (this tool
sends a small refresh every second while nothing changes), so a crashed tool does not leave it
frozen.

Protocol: src/usb/proto.h (LIVE_FRAME / LIVE_END / GET_INPUT), helpers from host/slides.py.
"""
import argparse
import ctypes
import os
import queue
import signal
import struct
import sys
import threading
import time

import numpy as np
from PIL import Image, ImageDraw
import usb.core

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import slides as S  # noqa: E402

IS_WIN = sys.platform == "win32"
GAP_ROWS = 16          # changed rows further apart than this go into separate rectangles
MAX_RECTS = 4          # more bands than this: one rectangle around all of them
FULL_RATIO = 0.6       # changed area above this share of the screen: send the whole frame
KEEPALIVE_S = 1.0      # nothing changed for this long: send a one-block refresh (device timeout)
INPUT_POLL_S = 0.1     # GET_INPUT period (switches)
MIN_SELECT = 16        # smallest selectable rectangle [px]

# Mouse pointer drawn into the frame (LCD pixels; white with a black outline)
POINTER = [(0, 0), (0, 13), (3, 10), (6, 15), (8, 14), (5, 9), (10, 9)]


class DeviceError(Exception):
    pass


# ---------------------------------------------------------------------------
# Screen access (Windows GDI, else PIL.ImageGrab)
# ---------------------------------------------------------------------------
if IS_WIN:
    from ctypes import wintypes

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
    user32.GetDC.argtypes = [wintypes.HWND]
    user32.GetDC.restype = wintypes.HDC
    user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
    user32.GetSystemMetrics.argtypes = [ctypes.c_int]
    user32.GetCursorPos.argtypes = [ctypes.POINTER(wintypes.POINT)]
    gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
    gdi32.CreateCompatibleDC.restype = wintypes.HDC
    gdi32.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT,
                                       ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE,
                                       wintypes.DWORD]
    gdi32.CreateDIBSection.restype = wintypes.HBITMAP
    gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
    gdi32.SelectObject.restype = wintypes.HGDIOBJ
    gdi32.BitBlt.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                             wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.DWORD]
    gdi32.BitBlt.restype = wintypes.BOOL
    gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
    gdi32.DeleteDC.argtypes = [wintypes.HDC]

    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG),
                    ("biHeight", wintypes.LONG), ("biPlanes", wintypes.WORD),
                    ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                    ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                    ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD),
                    ("biClrImportant", wintypes.DWORD)]

    SRCCOPY = 0x00CC0020


def make_dpi_aware():
    """Physical pixels everywhere (screen reading, Tk windows, pointer position)"""
    if not IS_WIN:
        return
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)   # per monitor
    except Exception:
        try:
            user32.SetProcessDPIAware()
        except Exception:
            pass


def virtual_screen():
    """(x, y, width, height) of all monitors together"""
    if IS_WIN:
        m = user32.GetSystemMetrics
        return m(76), m(77), m(78), m(79)   # SM_XVIRTUALSCREEN .. SM_CYVIRTUALSCREEN
    from PIL import ImageGrab
    img = ImageGrab.grab(all_screens=True)
    return 0, 0, img.width, img.height


def pointer_pos():
    if not IS_WIN:
        return None
    p = wintypes.POINT()
    return (p.x, p.y) if user32.GetCursorPos(ctypes.byref(p)) else None


class Grabber:
    """Reads one rectangle of the screen. Use it from one thread."""

    def __init__(self, x, y, w, h):
        self.x, self.y, self.w, self.h = x, y, w, h
        if not IS_WIN:
            return
        self.sdc = user32.GetDC(None)
        self.mdc = gdi32.CreateCompatibleDC(self.sdc)
        bi = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), w, -h, 1, 32, 0, 0, 0, 0, 0, 0)
        self.bits = ctypes.c_void_p()
        self.bmp = gdi32.CreateDIBSection(self.mdc, ctypes.byref(bi), 0, ctypes.byref(self.bits),
                                          None, 0)
        if not self.bmp:
            raise OSError("CreateDIBSection failed (%dx%d)" % (w, h))
        self.old = gdi32.SelectObject(self.mdc, self.bmp)

    def grab(self):
        """-> RGB image, or None when the screen cannot be read now (e.g. a UAC prompt)"""
        if not IS_WIN:
            from PIL import ImageGrab
            return ImageGrab.grab(bbox=(self.x, self.y, self.x + self.w, self.y + self.h),
                                  all_screens=True).convert("RGB")
        if not gdi32.BitBlt(self.mdc, 0, 0, self.w, self.h, self.sdc, self.x, self.y, SRCCOPY):
            return None
        buf = ctypes.string_at(self.bits, self.w * self.h * 4)
        return Image.frombuffer("RGB", (self.w, self.h), buf, "raw", "BGRX", 0, 1)

    def close(self):
        if IS_WIN and self.bmp:
            gdi32.SelectObject(self.mdc, self.old)
            gdi32.DeleteObject(self.bmp)
            gdi32.DeleteDC(self.mdc)
            user32.ReleaseDC(None, self.sdc)
            self.bmp = None


# ---------------------------------------------------------------------------
# Region selection
# ---------------------------------------------------------------------------
def select_region(aspect, lcd_w, lcd_h):
    """Full-screen overlay (a dimmed screenshot of all monitors): drag a rectangle with the
    LCD's aspect ratio. -> (x, y, w, h) in virtual-screen pixels, or None (cancelled)."""
    import tkinter as tk
    from PIL import ImageEnhance, ImageTk

    vx, vy, vw, vh = virtual_screen()
    g = Grabber(vx, vy, vw, vh)
    shot = g.grab()
    g.close()
    if shot is None:
        raise SystemExit("cannot read the screen")

    root = tk.Tk()
    root.overrideredirect(True)
    root.geometry("%dx%d+%d+%d" % (vw, vh, vx, vy))
    root.attributes("-topmost", True)
    cv = tk.Canvas(root, width=vw, height=vh, highlightthickness=0, cursor="crosshair")
    cv.pack()
    photo = ImageTk.PhotoImage(ImageEnhance.Brightness(shot).enhance(0.45))
    cv.create_image(0, 0, anchor="nw", image=photo)
    # the primary monitor's top left is (0, 0) of the virtual screen
    cv.create_text(-vx + 24, -vy + 24, anchor="nw", fill="white", font=("Segoe UI", 14),
                   text="Drag a rectangle to show on the badge (%d:%d, %dx%d LCD). "
                        "Release to start, Esc / right button to cancel." % (
                            lcd_w, lcd_h, lcd_w, lcd_h))
    rect = cv.create_rectangle(0, 0, 0, 0, outline="#ff3030", width=2, state="hidden")
    label = cv.create_text(0, 0, anchor="sw", fill="#ff3030", font=("Segoe UI", 11),
                           state="hidden")
    st = {"start": None, "result": None}

    def box(e):
        x0, y0 = st["start"]
        dx, dy = e.x - x0, e.y - y0
        max_w = vw - x0 if dx >= 0 else x0          # stay on the virtual screen
        max_h = vh - y0 if dy >= 0 else y0
        w = min(max(abs(dx), abs(dy) * aspect), max_w, max_h * aspect)
        w, h = int(round(w)), int(round(w / aspect))
        return (x0 if dx >= 0 else x0 - w), (y0 if dy >= 0 else y0 - h), w, h

    def press(e):
        st["start"] = (e.x, e.y)

    def motion(e):
        if st["start"] is None:
            return
        x, y, w, h = box(e)
        cv.coords(rect, x, y, x + w, y + h)
        cv.coords(label, x, y - 4)
        cv.itemconfigure(label, text="%d x %d" % (w, h))
        cv.itemconfigure(rect, state="normal")
        cv.itemconfigure(label, state="normal")

    def release(e):
        if st["start"] is None:
            return
        x, y, w, h = box(e)
        st["start"] = None
        if w >= MIN_SELECT and h >= MIN_SELECT:
            st["result"] = (x + vx, y + vy, w, h)
            root.destroy()
        else:
            cv.itemconfigure(rect, state="hidden")
            cv.itemconfigure(label, state="hidden")

    cv.bind("<ButtonPress-1>", press)
    cv.bind("<B1-Motion>", motion)
    cv.bind("<ButtonRelease-1>", release)
    cv.bind("<ButtonPress-3>", lambda e: root.destroy())
    root.bind("<Escape>", lambda e: root.destroy())
    root.after(50, root.focus_force)
    root.mainloop()
    return st["result"]


def fit_aspect(region, aspect):
    """Largest centered part of `region` with the LCD's aspect ratio"""
    x, y, w, h = region
    if w / h > aspect:
        nw = max(1, round(h * aspect))
        return x + (w - nw) // 2, y, nw, h
    nh = max(1, round(w / aspect))
    return x, y + (h - nh) // 2, w, nh


def parse_region(s):
    try:
        x, y, w, h = (int(v) for v in s.split(","))
    except ValueError:
        raise argparse.ArgumentTypeError("expected x,y,width,height")
    if w < MIN_SELECT or h < MIN_SELECT:
        raise argparse.ArgumentTypeError("at least %dx%d" % (MIN_SELECT, MIN_SELECT))
    return x, y, w, h


# ---------------------------------------------------------------------------
# Conversion
# ---------------------------------------------------------------------------
def rgb565_be(a):
    """uint8 (h, w, 3) -> RGB565 big-endian bytes (same rounding as tools/gen_image.py)"""
    a = a.astype(np.uint16)
    v = ((a[..., 0] & 0xF8) << 8) | ((a[..., 1] & 0xFC) << 3) | (a[..., 2] >> 3)
    return v.astype(">u2").tobytes()


def changed_rects(last, cur, align):
    """Rectangles (x, y, w, h) covering the pixels that differ, one per band of changed rows
    (aligned to align = (x, y), powers of 2: the BC1 block size). [] = no change."""
    h, w = cur.shape[:2]
    if last is None:
        return [(0, 0, w, h)]
    diff = (cur != last).any(2)
    rows = np.flatnonzero(diff.any(1))
    if rows.size == 0:
        return []
    out = []
    for band in np.split(rows, np.flatnonzero(np.diff(rows) > GAP_ROWS) + 1):
        y0, y1 = int(band[0]), int(band[-1]) + 1
        cols = np.flatnonzero(diff[y0:y1].any(0))
        x0, x1 = int(cols[0]), int(cols[-1]) + 1
        mx, my = align[0] - 1, align[1] - 1
        x0, y0, x1, y1 = x0 & ~mx, y0 & ~my, (x1 + mx) & ~mx, (y1 + my) & ~my
        out.append((x0, y0, x1 - x0, y1 - y0))
    if len(out) > MAX_RECTS:
        x0 = min(r[0] for r in out)
        x1 = max(r[0] + r[2] for r in out)
        out = [(x0, out[0][1], x1 - x0, out[-1][1] + out[-1][3] - out[0][1])]
    if sum(r[2] * r[3] for r in out) > FULL_RATIO * w * h:
        return [(0, 0, w, h)]
    return out


# ---------------------------------------------------------------------------
# Streaming: capture thread (screen -> LCD size -> changed rectangles -> encoded) and
# USB thread (frames, switches). The queue holds one frame's rectangles; the capture thread
# waits for the USB thread instead of dropping, so the badge always has what `last` says.
# ---------------------------------------------------------------------------
class Streamer:
    def __init__(self, dev, region, lcd, args):
        self.dev, self.region, args = dev, region, args
        self.lcd_w, self.lcd_h = lcd
        self.fmt = S.FORMATS[args.format]
        self.fps = args.fps
        self.timeout_ms = args.timeout
        self.cursor = not args.no_cursor
        self.paused = False
        self.stop = threading.Event()
        self.q = queue.Queue(maxsize=1)
        self.error = None
        self.resync = threading.Event()   # the badge may not show `last`: send a full frame
        self.sent = False                 # a frame went out (the badge should be live)
        self.frames = self.bytes = self.rects = 0   # counted by the USB thread
        self.lock = threading.Lock()
        self.bc1 = S.load_tool("bc1")

    # --- capture thread ---
    def draw_pointer(self, img):
        pos = pointer_pos()
        if pos is None:
            return
        x, y, w, h = self.region
        px = (pos[0] - x) * self.lcd_w / w
        py = (pos[1] - y) * self.lcd_h / h
        if -12 < px < self.lcd_w and -16 < py < self.lcd_h:
            ImageDraw.Draw(img).polygon([(px + a, py + b) for a, b in POINTER], fill="white",
                                        outline="black")

    def encode(self, cur, r):
        x, y, w, h = r
        part = cur[y:y + h, x:x + w]
        if self.fmt in S.BLOCKS:
            return self.bc1.encode(part, *S.BLOCKS[self.fmt])
        return rgb565_be(part)

    def put(self, item):
        while not self.stop.is_set():
            try:
                self.q.put(item, timeout=0.1)
                return
            except queue.Full:
                pass

    def capture_loop(self):
        grab = None
        try:
            grab = Grabber(*self.region)
            align = S.BLOCKS.get(self.fmt, (1, 1))
            resample = (Image.Resampling.LANCZOS if self.region[2] > self.lcd_w
                        else Image.Resampling.BILINEAR)
            last = None
            last_put = 0.0
            period = 1.0 / self.fps if self.fps else 0.0
            next_t = time.perf_counter()
            while not self.stop.is_set():
                if period:
                    wait = next_t - time.perf_counter()
                    if wait > 0 and self.stop.wait(wait):
                        break
                    next_t = max(next_t + period, time.perf_counter() - period)
                now = time.perf_counter()
                rects = []
                if self.resync.is_set():
                    self.resync.clear()
                    last = None                  # the next frame goes whole
                img = None if self.paused else grab.grab()
                if img is None and not self.paused:
                    self.stop.wait(0.1)          # screen not readable now (lock screen, UAC)
                if img is not None:
                    img = img.resize((self.lcd_w, self.lcd_h), resample, reducing_gap=2.0)
                    if self.cursor:
                        self.draw_pointer(img)
                    cur = np.asarray(img)
                    rects = changed_rects(last, cur, align)
                    if rects:
                        last = cur
                if last is None:
                    self.stop.wait(0.005)        # nothing on the badge to refresh yet
                    continue
                if not rects and now - last_put >= KEEPALIVE_S:
                    rects = [(0, 0, 8, 8)]       # keeps the badge in the live display (one
                                                 # block of every format)
                if rects:
                    self.put([(r, self.encode(last, r)) for r in rects])
                    last_put = now
                elif not period:
                    self.stop.wait(0.005)        # nothing changed: do not spin
        except Exception as e:
            self.error = self.error or e
            self.stop.set()
        finally:
            if grab:
                grab.close()

    # --- USB thread ---
    def send(self, r, data):
        x, y, w, h = r
        hdr = struct.pack(S.LIVE_FMT, self.fmt, 0, x, y, w, h, 0, len(data), self.timeout_ms)
        t0 = time.perf_counter()
        while True:
            try:
                self.dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_FRAME, 0, 0, hdr)
                break
            except usb.core.USBError as e:
                if e.errno == 19 or time.perf_counter() - t0 > 2.0:   # 19: no device
                    raise DeviceError("LIVE_FRAME rejected (%s)" % e)
                time.sleep(0.001)
        n = self.dev.write(S.EP_BULK_OUT, data, timeout=5000)
        if n != len(data):
            raise DeviceError("bulk OUT stopped after %d of %d bytes" % (n, len(data)))

    def poll_input(self, prev):
        inp = S.get_input(self.dev)
        # GET_STATUS frame = live frames drawn since the live display began: it goes back
        # when the badge left the live display and a frame of ours started it again
        inp["frame"] = S.get_status(self.dev)["frame"]
        if prev is not None and self.sent and ((inp["frame"] - prev["frame"]) & 0xFFFF) > 0x8000:
            self.resync.set()
        if prev is not None:
            d = [(a - b) & 0xFF for a, b in zip(inp["presses"], prev["presses"])]
            if d[0] % 2:
                self.paused = not self.paused
                print("\n%s (SW1)" % ("paused" if self.paused else "resumed"), flush=True)
            if d[2] % 2:
                self.cursor = not self.cursor
                print("\nmouse pointer %s (SW3)" % ("on" if self.cursor else "off"), flush=True)
            if d[1]:
                print("\nstop (SW2)", flush=True)
                self.stop.set()
            # The badge left the live display (PC sleep, timeout) or dropped a frame: what it
            # shows is no longer what `last` says
            if self.sent and (not inp["live"] or inp["live_errors"] != prev["live_errors"]):
                self.resync.set()
        return inp

    def usb_loop(self):
        try:
            prev = self.poll_input(None)
            next_poll = time.perf_counter() + INPUT_POLL_S
            while not self.stop.is_set():
                try:
                    frame = self.q.get(timeout=0.05)
                except queue.Empty:
                    frame = None
                if frame:
                    for r, data in frame:
                        self.send(r, data)
                    self.sent = True
                    with self.lock:
                        self.frames += 1
                        self.rects += len(frame)
                        self.bytes += sum(len(d) for _, d in frame)
                if time.perf_counter() >= next_poll:
                    prev = self.poll_input(prev)
                    next_poll = time.perf_counter() + INPUT_POLL_S
        except Exception as e:
            self.error = self.error or e
            self.stop.set()

    def take_stats(self):
        with self.lock:
            s = (self.frames, self.rects, self.bytes)
            self.frames = self.rects = self.bytes = 0
        return s


class StatsLine:
    def __init__(self, st):
        self.st, self.t0 = st, time.perf_counter()

    def tick(self):
        now = time.perf_counter()
        if now - self.t0 < 2.0:
            return
        frames, rects, nbytes = self.st.take_stats()
        dt, self.t0 = now - self.t0, now
        print("\r%5.1f updates/s  %6.0f KB/s  %4.1f rects/update%s   " % (
            frames / dt, nbytes / 1024 / dt, rects / frames if frames else 0,
            "  (paused)" if self.st.paused else ""), end="", flush=True)


def run_frame_ui(region, st, stats, seconds):
    """Red frame around the captured area (just outside it, so it is not captured), drawn
    by four borderless topmost windows; runs until st.stop."""
    import tkinter as tk
    root = tk.Tk()
    root.withdraw()
    x, y, w, h = region
    t, g = 3, 1                       # thickness, gap to the captured area
    bars = [(x - g - t, y - g - t, w + 2 * (g + t), t), (x - g - t, y + h + g, w + 2 * (g + t), t),
            (x - g - t, y - g, t, h + 2 * g), (x + w + g, y - g, t, h + 2 * g)]
    wins = []
    for bx, by, bw, bh in bars:
        top = tk.Toplevel(root)
        top.overrideredirect(True)
        top.attributes("-topmost", True)
        top.configure(bg="#ff3030")
        top.geometry("%dx%d+%d+%d" % (bw, bh, bx, by))
        wins.append(top)
    t_end = time.perf_counter() + seconds if seconds else None
    color = ["#ff3030"]

    def tick():     # also lets Python run the Ctrl+C handler
        if st.stop.is_set() or (t_end and time.perf_counter() >= t_end):
            st.stop.set()
            root.destroy()
            return
        c = "#ffd000" if st.paused else "#ff3030"
        if c != color[0]:
            color[0] = c
            for wdw in wins:
                wdw.configure(bg=c)
        stats.tick()
        root.after(100, tick)

    root.after(100, tick)
    root.mainloop()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--region", type=parse_region,
                    help="x,y,width,height in physical pixels of the virtual screen (no "
                         "selection; cut to the LCD's aspect ratio around its center)")
    ap.add_argument("--format", choices=S.FORMATS, default="bc1-8x4",
                    help="bc1-8x4 (default), bc1 (4x4 blocks: finer colors, 4/3 the data), "
                         "bc1-8x8 (5/6 the data of bc1-8x4, coarser colors) or rgb565 (exact "
                         "colors, 16/3 the data)")
    ap.add_argument("--fps", type=float, default=30,
                    help="screen reads per second at most (default 30; 0 = no limit)")
    ap.add_argument("--timeout", type=int, default=3000,
                    help="ms without frames after which the badge goes back to its slideshow "
                         "by itself (default 3000; 0 = never). A refresh goes every second")
    ap.add_argument("--no-cursor", action="store_true", help="do not draw the mouse pointer")
    ap.add_argument("--no-frame", action="store_true",
                    help="no red frame around the captured area")
    ap.add_argument("--seconds", type=float, help="stop after this many seconds")
    args = ap.parse_args()
    if args.timeout and args.timeout < 2000:
        raise SystemExit("--timeout must be 0 or at least 2000 (refresh every second)")

    make_dpi_aware()
    dev = S.open_device()
    info = S.get_info(dev)
    S.need_feature(info, S.FEAT_LIVE, "live display")
    S.need_feature(info, S.FEAT_INPUT, "switch input")
    S.need_format(info, S.FORMATS[args.format])
    lcd = info["lcd_w"], info["lcd_h"]
    aspect = lcd[0] / lcd[1]

    region = args.region or select_region(aspect, *lcd)
    if region is None:
        print("cancelled")
        return
    region = fit_aspect(region, aspect)
    print("capturing %dx%d at %+d%+d -> %dx%d %s, %s; Ctrl+C or SW2 stops, SW1 pauses, "
          "SW3 pointer" % (region[2], region[3], region[0], region[1], lcd[0], lcd[1],
                           S.FORMAT_NAMES[S.FORMATS[args.format]],
                           "%g fps max" % args.fps if args.fps else "no fps limit"), flush=True)
    time.sleep(0.3)                  # let the selection overlay disappear from the screen

    S.live_end(dev)                  # start clean (a previous host may have stopped mid-frame)
    st = Streamer(dev, region, lcd, args)
    threads = [threading.Thread(target=st.capture_loop, daemon=True),
               threading.Thread(target=st.usb_loop, daemon=True)]
    for t in threads:
        t.start()
    signal.signal(signal.SIGINT, lambda *a: st.stop.set())
    stats = StatsLine(st)
    if args.no_frame:
        t_end = time.perf_counter() + args.seconds if args.seconds else None
        while not st.stop.wait(0.1):
            stats.tick()
            if t_end and time.perf_counter() >= t_end:
                st.stop.set()
    else:
        run_frame_ui(region, st, stats, args.seconds)
    for t in threads:
        t.join(timeout=6)
    print()
    try:
        S.live_end(dev)
    except SystemExit:
        pass
    if st.error:
        raise SystemExit("stopped: %s" % st.error)
    print("stopped; the badge is back to its slideshow")


if __name__ == "__main__":
    main()
