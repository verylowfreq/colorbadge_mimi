#!/usr/bin/env python3
"""
hwtest.py - regression tests on the real badge over USB (firmware 0.7.0 and later)

  python tools/hwtest.py                       # all groups
  python tools/hwtest.py --only live,speed     # some of them
  python tools/hwtest.py --list

Groups (README 14.3):
  write    a still in every format the badge has (BC1, BC1 8x4, BC1 8x8, RGB565) into free
           slots, SHOW the BC1 ones, VERIFY, delete them again (needs 4 free item places and a
           free run of 2 + 1 + 1 + 5 slots at 320x240; touches nothing else)
  live     live display: windows, invalid frames, resync with LIVE_END, a stalled frame,
           extra data, timeout, a slideshow command (README 9.5)
  speed    full-screen live frames as fast as the badge takes them, in every format
  capture  host/capture.py streams a screen area and sends a whole frame again when the
           badge left the live display (Windows only; reads the top left of the screen)

Prints PASS / FAIL / SKIP per check; exit code 1 when anything failed. The badge goes back to
its slideshow at the end. Close the browser tool and other programs using the badge first.
What a person has to check (the pictures, the switches) is listed in README 14.3.
"""
import argparse
import os
import struct
import sys
import threading
import time
from types import SimpleNamespace

import numpy as np
import usb.core

HOST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host")
sys.path.insert(0, os.path.abspath(HOST))
import slides as S  # noqa: E402

GROUPS = ("write", "live", "speed", "capture")
SPEED_MIN_FPS = {S.FMT_BC1: 15.0, S.FMT_RGB565_BE: 4.0,   # 240x240 measured 25 / 7 (README 15.4)
                 S.FMT_BC1_8X4: 15.0, S.FMT_BC1_8X8: 15.0}  # less data than BC1: at least as fast
STILL_FORMATS = (S.FMT_BC1, S.FMT_BC1_8X4, S.FMT_BC1_8X8, S.FMT_RGB565_BE)


class Results:
    def __init__(self):
        self.rows = []

    def check(self, name, ok, detail=""):
        tag = "PASS" if ok else "FAIL"
        self.rows.append((tag, name))
        print("  %s  %s%s" % (tag, name, ("  (" + detail + ")") if detail else ""), flush=True)
        return ok

    def skip(self, name, why):
        self.rows.append(("SKIP", name))
        print("  SKIP  %s  (%s)" % (name, why), flush=True)

    def failed(self):
        return [n for t, n in self.rows if t == "FAIL"]


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
def solid565(w, h, rgb):
    r, g, b = rgb
    v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
    return bytes([v >> 8, v & 255]) * (w * h)


def solid_bc1(bc1, w, h, rgb, fmt=S.FMT_BC1):
    a = np.zeros((h, w, 3), np.uint8)
    a[:, :] = rgb
    return bc1.encode(a, *S.BLOCKS[fmt])


def has(info, fmt):
    return bool(info["formats"] & (1 << fmt))


def live_hdr(fmt, x, y, w, h, length, timeout_ms=0):
    return struct.pack(S.LIVE_FMT, fmt, 0, x, y, w, h, 0, length, timeout_ms)


def try_header(dev, hdr):
    """LIVE_FRAME once: True = accepted, False = STALL"""
    try:
        dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_FRAME, 0, 0, hdr)
        return True
    except usb.core.USBError:
        return False


def send_frame(dev, fmt, x, y, w, h, data, timeout_ms=0, retry_s=2.5):
    """LIVE_FRAME (retried while it STALLs) + data -> seconds until the header was taken"""
    hdr = live_hdr(fmt, x, y, w, h, len(data), timeout_ms)
    t0 = time.perf_counter()
    while not try_header(dev, hdr):
        if time.perf_counter() - t0 > retry_s:
            raise RuntimeError("LIVE_FRAME still refused after %.1f s" % retry_s)
        time.sleep(0.001)
    took = time.perf_counter() - t0
    n = dev.write(S.EP_BULK_OUT, data, timeout=5000)
    if n != len(data):
        raise RuntimeError("bulk OUT stopped after %d of %d bytes" % (n, len(data)))
    return took


def errors(dev):
    return S.get_input(dev)["live_errors"]


def wait_drawn(dev, frame, timeout_s=1.0):
    """Wait until GET_STATUS frame (live frames since live began) reaches `frame`"""
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout_s:
        st = S.get_status(dev)
        if st["frame"] >= frame:
            return st
        time.sleep(0.01)
    return S.get_status(dev)


# ---------------------------------------------------------------------------
# write: stills into free slots, VERIFY, delete
# ---------------------------------------------------------------------------
def test_write(dev, info, R):
    print("[write]")
    if not info["flash_ok"]:
        return R.skip("write", "no external flash")
    w, h = info["lcd_w"], info["lcd_h"]
    m, items = S.get_items(dev)
    fmts = [f for f in STILL_FORMATS if has(info, f)]
    for f in STILL_FORMATS:
        if f not in fmts:
            R.skip("write %s" % S.FORMAT_NAMES[f], "not in the firmware's formats")
    spans = [S.item_span(S.picture_bytes(f, w, h)) for f in fmts]
    need = sum(spans)
    if len(items) + len(fmts) > info["max_items"]:
        return R.skip("write", "already %d items, %d more do not fit" % (len(items), len(fmts)))
    runs = [r for r in S.free_runs(m, 0, len(m)) if r[1] >= need]
    if not runs:
        return R.skip("write", "no free run of %d slots" % need)
    first = runs[0][0]
    written = []
    try:
        slot = first
        for fmt, span in zip(fmts, spans):
            data = S.make_image_bytes("pattern", False, fmt, w, h, "HWTEST")
            name = "hwtest-" + S.FORMAT_NAMES[fmt].lower()
            try:
                S.send_item(dev, slot, fmt, w, h, data, name, span)
                written.append(slot)
                hdr = S.get_slot(dev, slot)
                R.check("write %s at slot %d" % (S.FORMAT_NAMES[fmt], slot),
                        hdr is not None and hdr["crc32"] == (S.zlib.crc32(data) & 0xFFFFFFFF))
                if fmt in S.BLOCKS:   # the badge decodes it (look at the screen: the pattern)
                    S.vendor_out(dev, S.VREQ_SHOW, 0, slot, what="SHOW")
                    time.sleep(0.3)
                    st = S.get_status(dev)
                    R.check("show %s" % S.FORMAT_NAMES[fmt], st["shown"] == slot and st["draw_us"] > 0,
                            "shown=%s, drawn in %.1f ms" % (S.shown_name(st["shown"]),
                                                            st["draw_us"] / 1000))
            except SystemExit as e:
                R.check("write %s at slot %d" % (S.FORMAT_NAMES[fmt], slot), False, str(e))
            slot += span

        S.vendor_out(dev, S.VREQ_VERIFY, 1, 0, what="VERIFY")
        st = S.wait_state(dev, (4,), timeout_s=60)
        raw = bytes(dev.ctrl_transfer(S.VENDOR_IN, S.VREQ_GET_VERIFY, 0, 0, 16))
        n_items, bad, _, _, nbytes, ms, _ = struct.unpack(S.VERIFY_FMT, raw)
        R.check("verify all stored items", st["state"] == 4 and bad == 0,
                "%d items, %d bytes, %d ms, %d bad" % (n_items, nbytes, ms, bad))
    finally:
        for slot in written:
            S.vendor_out(dev, S.VREQ_DELETE, 0, slot, what="DELETE")
            time.sleep(0.4)
    m2 = S.get_map(dev)
    R.check("test items deleted", all(m2[s] is None for s in range(first, first + need)))


# ---------------------------------------------------------------------------
# live: protocol behaviour (README 9.5)
# ---------------------------------------------------------------------------
def test_live(dev, info, R):
    print("[live]")
    W, H = info["lcd_w"], info["lcd_h"]
    bc1 = S.load_tool("bc1")
    S.live_end(dev)
    time.sleep(0.1)
    e0 = errors(dev)

    # 1. full frame and windows in both formats
    send_frame(dev, S.FMT_RGB565_BE, 0, 0, W, H, solid565(W, H, (0, 0, 0)))
    send_frame(dev, S.FMT_RGB565_BE, 10, 20, 50, 30, solid565(50, 30, (255, 0, 0)))
    send_frame(dev, S.FMT_RGB565_BE, 61, 21, 1, 1, solid565(1, 1, (255, 255, 255)))
    send_frame(dev, S.FMT_BC1, 100, 100, 64, 32, solid_bc1(bc1, 64, 32, (0, 255, 0)))
    send_frame(dev, S.FMT_BC1, W - 8, H - 4, 8, 4, solid_bc1(bc1, 8, 4, (0, 0, 255)))
    n = 5
    if has(info, S.FMT_BC1_8X4):   # yellow 64x32 below the green one, blue 8x4 bottom left
        send_frame(dev, S.FMT_BC1_8X4, 100, 136, 64, 32,
                   solid_bc1(bc1, 64, 32, (255, 255, 0), S.FMT_BC1_8X4))
        send_frame(dev, S.FMT_BC1_8X4, 0, H - 4, 8, 4, solid_bc1(bc1, 8, 4, (0, 0, 255), S.FMT_BC1_8X4))
        n += 2
    if has(info, S.FMT_BC1_8X8):   # magenta 64x32 right of the green one, blue 8x8 top right
        send_frame(dev, S.FMT_BC1_8X8, 168, 100, 64, 32,
                   solid_bc1(bc1, 64, 32, (255, 0, 255), S.FMT_BC1_8X8))
        send_frame(dev, S.FMT_BC1_8X8, W - 8, 0, 8, 8, solid_bc1(bc1, 8, 8, (0, 0, 255), S.FMT_BC1_8X8))
        n += 2
    st = wait_drawn(dev, n)
    inp = S.get_input(dev)
    R.check("full frame + %d windows drawn" % (n - 1), st["shown"] == S.SHOWN_LIVE and st["frame"] == n
            and inp["live"] == 1 and inp["live_errors"] == e0,
            "shown=%s frame=%d" % (S.shown_name(st["shown"]), st["frame"]))

    # 2. invalid frames are refused
    bad = {"window outside the LCD": live_hdr(S.FMT_RGB565_BE, W - 10, 0, 20, 10, 400),
           "BC1 width not a multiple of 4": live_hdr(S.FMT_BC1, 0, 0, 30, 32, 480),
           "length does not match": live_hdr(S.FMT_RGB565_BE, 0, 0, 16, 16, 500),
           "video format": live_hdr(S.FMT_VIDEO_BC1, 0, 0, 16, 16, 128)}
    if has(info, S.FMT_BC1_8X4):
        bad["BC1 8x4 width not a multiple of 8"] = live_hdr(S.FMT_BC1_8X4, 0, 0, 12, 4, 18)
    if has(info, S.FMT_BC1_8X8):
        bad["BC1 8x8 height not a multiple of 8"] = live_hdr(S.FMT_BC1_8X8, 0, 0, 16, 12, 60)
        bad["BC1 8x8 video format"] = live_hdr(S.FMT_VIDEO_BC1_8X8, 0, 0, 16, 16, 80)
    for name, hdr in bad.items():
        R.check("refused: " + name, not try_header(dev, hdr))

    # 3. host stops mid-frame, then LIVE_END and a new frame right away
    full = solid565(W, H, (255, 255, 0))
    dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_FRAME, 0, 0,
                      live_hdr(S.FMT_RGB565_BE, 0, 0, W, H, len(full)))
    dev.write(S.EP_BULK_OUT, full[:len(full) // 2], timeout=5000)
    t0 = time.perf_counter()
    S.live_end(dev)
    send_frame(dev, S.FMT_RGB565_BE, 0, 0, W, H, solid565(W, H, (0, 255, 255)))
    dt = time.perf_counter() - t0
    R.check("LIVE_END mid-frame, next frame at once", dt < 1.0 and errors(dev) == e0,
            "%.0f ms" % (dt * 1000))

    # 4. data stops mid-frame without LIVE_END: abandoned after LIVE_STALL_MS (1 s)
    dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_FRAME, 0, 0,
                      live_hdr(S.FMT_RGB565_BE, 0, 0, W, H, len(full)))
    dev.write(S.EP_BULK_OUT, full[:4096], timeout=5000)
    took = send_frame(dev, S.FMT_RGB565_BE, 0, 0, W, H, solid565(W, H, (255, 0, 255)))
    e1 = errors(dev)
    R.check("stalled frame abandoned after about 1 s", 0.9 <= took <= 2.0 and e1 == e0 + 1,
            "next frame after %.2f s, live_errors +%d" % (took, e1 - e0))

    # 5. more data than announced: held off (NAK), never mixed into the next frame
    small = solid565(32, 32, (255, 255, 255))
    f0 = S.get_status(dev)["frame"]
    dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_FRAME, 0, 0,
                      live_hdr(S.FMT_RGB565_BE, 0, 0, 32, 32, len(small)))
    try:
        n = dev.write(S.EP_BULK_OUT, small + bytes(64), timeout=1000)
    except usb.core.USBTimeoutError:
        n = len(small)                  # backend raised instead of returning the count
    send_frame(dev, S.FMT_RGB565_BE, 40, 0, 32, 32, solid565(32, 32, (0, 255, 0)))
    st = wait_drawn(dev, f0 + 2)
    R.check("extra data not accepted", n == len(small) and st["frame"] == f0 + 2
            and errors(dev) == e1, "%d of %d bytes taken" % (n, len(small) + 64))

    # 6. timeout_ms: back to the slideshow when no frame follows
    send_frame(dev, S.FMT_BC1, 0, 0, W, H, solid_bc1(bc1, W, H, (128, 128, 128)), timeout_ms=1500)
    time.sleep(1.0)
    live1 = S.get_input(dev)["live"]
    time.sleep(1.0)
    live2 = S.get_input(dev)["live"]
    shown = S.get_status(dev)["shown"]
    R.check("timeout 1500 ms ends the live display", live1 == 1 and live2 == 0
            and shown != S.SHOWN_LIVE, "live at 1 s=%d, at 2 s=%d" % (live1, live2))

    # 7. a slideshow command ends it
    _, items = S.get_items(dev)
    shows = [f for f, h in items.items() if (h["width"], h["height"]) == (W, H)]
    if shows:
        send_frame(dev, S.FMT_BC1, 0, 0, W, H, solid_bc1(bc1, W, H, (64, 0, 0)))
        S.vendor_out(dev, S.VREQ_SHOW, 0, shows[0], what="SHOW")
        time.sleep(0.3)
        st = S.get_status(dev)
        R.check("SHOW ends the live display", S.get_input(dev)["live"] == 0
                and st["shown"] == shows[0], "shown=%s" % S.shown_name(st["shown"]))
    else:
        R.skip("SHOW ends the live display", "no stored item of the LCD size")

    # 8. LIVE_END while not live is harmless
    S.live_end(dev)
    R.check("LIVE_END outside the live display", S.get_input(dev)["live"] == 0)


# ---------------------------------------------------------------------------
# speed: full-screen frames as fast as possible
# ---------------------------------------------------------------------------
def test_speed(dev, info, R, n_frames):
    print("[speed]")
    W, H = info["lcd_w"], info["lcd_h"]
    bc1 = S.load_tool("bc1")
    rng = np.random.default_rng(1)
    pics = [rng.integers(0, 256, (H // 8, W // 8, 3), dtype=np.uint8).repeat(8, 0).repeat(8, 1)
            for _ in range(4)]
    S.live_end(dev)
    for fmt in [f for f in STILL_FORMATS if has(info, f)]:
        frames = [bc1.encode(p, *S.BLOCKS[fmt]) if fmt in S.BLOCKS else _rgb565(p) for p in pics]
        e0 = errors(dev)
        t0 = time.perf_counter()
        for i in range(n_frames):
            send_frame(dev, fmt, 0, 0, W, H, frames[i % len(frames)])
        dt = time.perf_counter() - t0
        fps = n_frames / dt
        ok = fps >= SPEED_MIN_FPS[fmt] and errors(dev) == e0
        R.check("%s full screen x %d" % (S.FORMAT_NAMES[fmt], n_frames), ok,
                "%.2f fps, %.0f KB/s, frame %.1f ms (at least %.0f fps expected at 240x240)" % (
                    fps, n_frames * len(frames[0]) / 1024 / dt, S.get_status(dev)["draw_us"] / 1000,
                    SPEED_MIN_FPS[fmt]))
    S.live_end(dev)


def _rgb565(a):
    a = a.astype(np.uint16)
    v = ((a[..., 0] & 0xF8) << 8) | ((a[..., 1] & 0xFC) << 3) | (a[..., 2] >> 3)
    return v.astype(">u2").tobytes()


# ---------------------------------------------------------------------------
# capture: host/capture.py resends a whole frame after the badge left the live display
# ---------------------------------------------------------------------------
def test_capture(dev, info, R):
    print("[capture]")
    if sys.platform != "win32":
        return R.skip("capture", "Windows only (GDI screen reading)")
    import capture as C
    C.make_dpi_aware()
    W, H = info["lcd_w"], info["lcd_h"]
    full = S.picture_bytes(S.FMT_BC1, W, H)
    args = SimpleNamespace(format="bc1", fps=30, timeout=3000, no_cursor=True)
    st = C.Streamer(dev, C.fit_aspect((0, 0, 4 * W, 4 * H), W / H), (W, H), args)
    S.live_end(dev)
    threads = [threading.Thread(target=st.capture_loop, daemon=True),
               threading.Thread(target=st.usb_loop, daemon=True)]
    for t in threads:
        t.start()
    try:
        time.sleep(2.0)
        frames, _, nbytes = st.take_stats()
        R.check("streams the screen area", frames >= 1 and nbytes >= full and st.error is None,
                "%d updates, %d bytes in 2 s" % (frames, nbytes))
        dev.ctrl_transfer(S.VENDOR_OUT, S.VREQ_LIVE_END, 0, 0, None)   # badge drops out
        time.sleep(1.0)
        frames, _, nbytes = st.take_stats()
        live = S.get_input(dev)["live"]
        R.check("whole frame again after the badge left the live display",
                live == 1 and nbytes >= full and st.error is None,
                "live=%d, %d bytes in 1 s (whole frame %d)" % (live, nbytes, full))
    finally:
        st.stop.set()
        for t in threads:
            t.join(timeout=6)
        S.live_end(dev)
    if st.error:
        R.check("capture threads", False, str(st.error))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", help="comma-separated groups: " + ",".join(GROUPS))
    ap.add_argument("--frames", type=int, default=60, help="frames per format in speed (60)")
    ap.add_argument("--list", action="store_true", help="list the groups and exit")
    args = ap.parse_args()
    if args.list:
        print("\n".join(GROUPS))
        return
    groups = GROUPS if not args.only else tuple(g.strip() for g in args.only.split(","))
    unknown = [g for g in groups if g not in GROUPS]
    if unknown:
        raise SystemExit("unknown group(s): %s (%s)" % (", ".join(unknown), ", ".join(GROUPS)))

    dev = S.open_device()
    info = S.get_info(dev)
    print("device: LCD %dx%d, protocol %d, features %#x, uptime %.1f s" % (
        info["lcd_w"], info["lcd_h"], info["proto"], info["features"], info["uptime_ms"] / 1000))
    R = Results()
    need = S.FEAT_LIVE | S.FEAT_INPUT
    t0 = time.perf_counter()
    try:
        for g in groups:
            if g != "write" and (info["features"] & need) != need:
                R.skip(g, "firmware without live display / GET_INPUT")
                continue
            try:
                if g == "write":
                    test_write(dev, info, R)
                elif g == "live":
                    test_live(dev, info, R)
                elif g == "speed":
                    test_speed(dev, info, R, args.frames)
                elif g == "capture":
                    test_capture(dev, info, R)
            except (RuntimeError, usb.core.USBError, SystemExit) as e:
                R.check("%s: ran to the end" % g, False, str(e))
    finally:
        try:
            S.live_end(dev)
        except (SystemExit, usb.core.USBError):
            pass
    counts = {t: sum(1 for x, _ in R.rows if x == t) for t in ("PASS", "FAIL", "SKIP")}
    print("\n%d passed, %d failed, %d skipped in %.1f s" % (
        counts["PASS"], counts["FAIL"], counts["SKIP"], time.perf_counter() - t0))
    for name in R.failed():
        print("  failed: " + name)
    sys.exit(1 if R.failed() else 0)


if __name__ == "__main__":
    main()
