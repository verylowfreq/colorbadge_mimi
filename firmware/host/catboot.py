#!/usr/bin/env python3
"""
catboot.py - write the internal flash of the CH32V203 over USB with the CAT Bootloader 2

  pip install pyusb libusb-package

  python host/catboot.py info                       # bootloader version, why it runs, chip
  python host/catboot.py flash build/firmware.bin   # application code at 0x08001000
  python host/catboot.py flash build/image.bin --address 0x08010000   # built-in image
  python host/catboot.py verify build/firmware.bin  # CRC-32 of the device against the file
  python host/catboot.py read 0x08000000 0x1000 -o boot.bin
  python host/catboot.py crc 0x08001000 0x1000
  python host/catboot.py erase 0x08010000 0x28000
  python host/catboot.py reset                      # start the application
  python host/catboot.py reset --boot               # restart the bootloader
  python host/catboot.py enter                      # running application -> bootloader
  python host/catboot.py --no-check erase 0x08000000 0x100   # expect PROTECTED from the device

When the application (1209:0001) is running instead of the bootloader, every command first
asks it to restart into the bootloader (SLD_VREQ_BOOTLOADER, src/usb/proto.h) and waits for
F055:6585. `flash` ends with a reset into the application unless --no-reset is given.

Writable: 0x08001000..0x08037FFF (application code 0x08001000.., non-zero-wait area
0x08010000..). The bootloader (0x08000000..0x08000FFF) and the factory bootloader are refused
by the device and by this tool. Writing the application's first page (0x08001000) is done
last, after erasing it first: an interrupted update leaves no application, so the
bootloader stays (and the update can simply be run again).

Protocol: boot/catboot_proto.h (keep the formats below in sync).
"""
import argparse
import struct
import sys
import time
import zlib

import usb.core
import usb.util
import libusb_package

VID, PID = 0xF055, 0x6585
APP_VID, APP_PID = 0x1209, 0x0001
APP_VREQ_BOOTLOADER = 0x16
VENDOR_OUT = 0x40
EP_OUT, EP_IN = 0x01, 0x81
PACKET = 64

FLASH_BASE = 0x08000000
BOOT_SIZE = 0x1000
APP_START = FLASH_BASE + BOOT_SIZE
FLASH_END = 0x08038000
PAGE = 256
WRITE_MAX = 4096
INFO_MAGIC = 0x42544143       # "CATB"
PROTO_VERSION = 2

CMD_INFO, CMD_READ, CMD_CRC32, CMD_ERASE, CMD_WRITE, CMD_RESET = range(0x10, 0x16)
ST_OK = 0
STATUS = {0: "OK", 0x7F: "BAD_CMD", 2: "BAD_ADDR", 3: "PROTECTED", 4: "BAD_LEN",
          5: "FLASH_ERR", 6: "VERIFY_ERR", 7: "NO_APP"}
REASONS = {1: "mark (application request / reset --boot)", 2: "PA0 (SW1) held",
           3: "no application", 4: "double reset"}
REQ_FMT = "<BBxxII52x"
RESP_FMT = "<BBBxI56s"
INFO_FMT = "<IBBHIIIHHHHI12s"   # catboot_info_t, 44 bytes


class CatbootError(Exception):
    pass


def backend():
    return libusb_package.get_libusb1_backend()


def find(vid, pid):
    return usb.core.find(idVendor=vid, idProduct=pid, backend=backend())


def parse_int(s):
    return int(s, 0)


class Bootloader:
    def __init__(self, dev):
        self.dev = dev
        self.seq = 0
        # libusb (WinUSB) clears a halt only on an endpoint of a claimed interface
        # (otherwise LIBUSB_ERROR_NOT_FOUND, "Entity not found"); pyusb does not claim for it.
        usb.util.claim_interface(dev, 0)
        # Restart both pipes: the device drops a half-received WRITE and a stale answer
        for ep in (EP_OUT, EP_IN):
            dev.clear_halt(ep)
        self.info = self.get_info()

    def close(self):
        usb.util.dispose_resources(self.dev)

    def send(self, cmd, addr=0, length=0, timeout=1000):
        self.seq = (self.seq + 1) & 0xFF
        self.dev.write(EP_OUT, struct.pack(REQ_FMT, cmd, self.seq, addr, length), timeout)
        return self.answer(cmd, timeout)

    def answer(self, cmd, timeout):
        raw = bytes(self.dev.read(EP_IN, PACKET, timeout))
        if len(raw) != PACKET:
            raise CatbootError("short answer (%d bytes)" % len(raw))
        status, rcmd, seq, value, data = struct.unpack(RESP_FMT, raw)
        if rcmd != cmd or seq != self.seq:
            raise CatbootError("answer out of step (cmd %02X seq %d, expected %02X %d)"
                               % (rcmd, seq, cmd, self.seq))
        return status, value, data

    def check(self, what, status, value=0):
        if status != ST_OK:
            name = STATUS.get(status, "status %d" % status)
            at = " at 0x%08X" % value if status in (5, 6) else ""
            raise CatbootError("%s: %s%s" % (what, name, at))

    def get_info(self):
        st, _, data = self.send(CMD_INFO)
        self.check("INFO", st)
        (magic, proto, reason, version, boot_size, app_start, flash_end, page, write_max,
         flash_kb, _, chip_id, uid) = struct.unpack_from(INFO_FMT, data)
        if magic != INFO_MAGIC:
            raise CatbootError("not a CAT Bootloader 2 (magic %08X)" % magic)
        if proto != PROTO_VERSION:
            raise CatbootError("bootloader protocol %d, this tool %d" % (proto, PROTO_VERSION))
        return dict(proto=proto, reason=reason, version=version, boot_size=boot_size,
                    app_start=app_start, flash_end=flash_end, page=page, write_max=write_max,
                    flash_kb=flash_kb, chip_id=chip_id, uid=uid)

    def read(self, addr, length):
        out = bytearray()
        while len(out) < length:
            n = min(56, length - len(out))
            st, value, data = self.send(CMD_READ, addr + len(out), n)
            self.check("READ 0x%08X" % (addr + len(out)), st)
            out += data[:n]
        return bytes(out)

    def crc32(self, addr, length):
        st, value, _ = self.send(CMD_CRC32, addr, length, timeout=2000 + length // 50)
        self.check("CRC32", st)
        return value

    def erase(self, addr, length):
        st, value, _ = self.send(CMD_ERASE, addr, length, timeout=2000 + length // 256 * 20)
        self.check("ERASE 0x%08X+0x%X" % (addr, length), st, value)

    def write(self, addr, data):
        assert len(data) % PAGE == 0 and 0 < len(data) <= WRITE_MAX
        st, value, _ = self.send(CMD_WRITE, addr, len(data))
        self.check("WRITE 0x%08X" % addr, st, value)        # "send the data"
        self.dev.write(EP_OUT, data, 2000)
        st, value, _ = self.answer(CMD_WRITE, 2000 + len(data) // PAGE * 20)
        self.check("WRITE 0x%08X" % addr, st, value)

    def reset(self, stay=False):
        self.seq = (self.seq + 1) & 0xFF
        self.dev.write(EP_OUT, struct.pack(REQ_FMT, CMD_RESET, self.seq, 0, 1 if stay else 0),
                       1000)
        try:
            st, value, _ = self.answer(CMD_RESET, 1000)
        except usb.core.USBTimeoutError:
            raise
        except usb.core.USBError:
            # The device answered and left the bus at once; the host saw the disconnect
            # before the answer (Windows then fails the read, "Pipe error"). It is resetting.
            return
        self.check("RESET", st)


# ---------------------------------------------------------------------------
# Connecting
# ---------------------------------------------------------------------------
def wait_bootloader(timeout):
    """Open the bootloader, retrying until `timeout` s (re-enumeration, driver binding).
    A running application found meanwhile is asked once to restart into the bootloader
    (it may still be starting when the wait begins, e.g. right after a reset)."""
    end = time.time() + timeout
    last = None
    asked = False
    app_seen = False
    while True:
        dev = find(VID, PID)
        if dev is not None:
            try:
                return Bootloader(dev)
            except CatbootError:
                raise
            except (usb.core.USBError, NotImplementedError, ValueError) as e:
                last = e
                usb.util.dispose_resources(dev)
        elif not asked:
            app = enter_from_app()
            if app is not None and not app_seen:    # an application is there: wait for it
                app_seen = True
                end = max(end, time.time() + 10)
            asked = bool(app)
        if time.time() >= end:
            break
        time.sleep(0.2)
    if last is not None:
        raise SystemExit("bootloader found but could not be opened: %s" % last)
    if app_seen and not asked:
        raise SystemExit("the application (%04X:%04X) could not be opened: is another program "
                         "(slides.py, the browser tool) using it?" % (APP_VID, APP_PID))
    raise SystemExit("bootloader (VID=%04X PID=%04X) not found" % (VID, PID))


def enter_from_app():
    """Ask a running application to restart into the bootloader.
    None: no application. False: one is there but cannot be opened yet (just enumerated,
    driver not bound). True: asked."""
    app = find(APP_VID, APP_PID)
    if app is None:
        return None
    try:
        usb.util.claim_interface(app, 0)
    except (usb.core.USBError, NotImplementedError, ValueError):
        usb.util.dispose_resources(app)
        return False
    print("application found: restarting it into the bootloader")
    try:
        app.ctrl_transfer(VENDOR_OUT, APP_VREQ_BOOTLOADER, 0, 0, None)
    except usb.core.USBError as e:
        raise SystemExit("the application refused (%s): busy writing, or a firmware without "
                         "the bootloader request (write it once with wlink)" % e)
    usb.util.dispose_resources(app)
    return True


def connect(wait):
    boot = wait_bootloader(wait)
    i = boot.info
    print("CAT Bootloader %x.%02x, protocol %d, %s" % (i["version"] >> 8, i["version"] & 0xFF,
                                                    i["proto"], REASONS.get(i["reason"], "?")))
    return boot


NO_CHECK = False   # --no-check: send ranges as given, to test the device's own protection


def check_range(addr, length, writable):
    if NO_CHECK:
        return addr
    if addr < 0x38000:
        addr += FLASH_BASE                      # the CPU alias 0x00000000
    lo = APP_START if writable else FLASH_BASE
    if not (FLASH_BASE <= addr and addr + length <= FLASH_END):
        raise SystemExit("0x%08X+0x%X is outside the internal flash (0x%08X..0x%08X)"
                         % (addr, length, FLASH_BASE, FLASH_END))
    if addr < lo:
        raise SystemExit("0x%08X+0x%X overlaps the bootloader (0x%08X..0x%08X): refused"
                         % (addr, length, FLASH_BASE, APP_START))
    return addr


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------
def cmd_info(boot, args):
    i = boot.info
    print("flash      0x%08X..0x%08X (ESIG: %d KB, the zero-wait part), bootloader %d bytes, "
          "application from 0x%08X" % (FLASH_BASE, i["flash_end"], i["flash_kb"],
                                       i["boot_size"], i["app_start"]))
    print("pages      %d bytes, WRITE up to %d bytes" % (i["page"], i["write_max"]))
    print("chip id    %08X, unique id %s" % (i["chip_id"], i["uid"].hex().upper()))
    first = struct.unpack("<I", boot.read(APP_START, 4))[0]
    print("app        %s (first word %08X)"
          % ("none" if first in (0xE339E339, 0xFFFFFFFF) else "present", first))


def load(path):
    with open(path, "rb") as f:
        data = f.read()
    if not data:
        raise SystemExit("%s is empty" % path)
    return data


def cmd_flash(boot, args):
    data = load(args.file)
    addr = check_range(args.address, len(data), True)
    if addr % PAGE:
        raise SystemExit("address must be a multiple of %d" % PAGE)
    padded = data + b"\xff" * (-len(data) % PAGE)
    end = addr + len(padded)
    print("write %s: %d bytes at 0x%08X..0x%08X" % (args.file, len(data), addr, end))

    # Chunks of <= 4KB on page boundaries. The application's first page goes last.
    chunks = []
    first = None
    a = addr
    if a == APP_START:
        first = (a, padded[:PAGE])
        boot.erase(APP_START, PAGE)     # no application until the very end
        a += PAGE
    while a < end:
        n = min(WRITE_MAX, end - a)
        chunks.append((a, padded[a - addr:a - addr + n]))
        a += n
    if first:
        chunks.append(first)

    t0 = time.time()
    done = 0
    for a, chunk in chunks:
        boot.write(a, chunk)
        done += len(chunk)
        print("\r  %3d%%  0x%08X" % (done * 100 // len(padded), a), end="", flush=True)
    print("\r  done in %.1f s          " % (time.time() - t0))

    crc = boot.crc32(addr, len(data))
    if crc != zlib.crc32(data):
        raise SystemExit("verify failed: device CRC-32 %08X, file %08X" % (crc, zlib.crc32(data)))
    print("verify OK (CRC-32 %08X)" % crc)
    if not args.no_reset:
        boot.reset()
        print("reset: starting the application")


def cmd_verify(boot, args):
    data = load(args.file)
    addr = check_range(args.address, len(data), False)
    crc = boot.crc32(addr, len(data))
    if crc != zlib.crc32(data):
        raise SystemExit("verify NG: device %08X, file %08X" % (crc, zlib.crc32(data)))
    print("verify OK (CRC-32 %08X, %d bytes at 0x%08X)" % (crc, len(data), addr))


def cmd_read(boot, args):
    addr = check_range(args.address, args.length, False)
    data = boot.read(addr, args.length)
    if args.output:
        with open(args.output, "wb") as f:
            f.write(data)
        print("%d bytes from 0x%08X -> %s" % (len(data), addr, args.output))
    else:
        for off in range(0, len(data), 16):
            print("%08X  %s" % (addr + off, data[off:off + 16].hex(" ")))


def cmd_crc(boot, args):
    addr = check_range(args.address, args.length, False)
    print("CRC-32 %08X (0x%08X+0x%X)" % (boot.crc32(addr, args.length), addr, args.length))


def cmd_erase(boot, args):
    addr = check_range(args.address, args.length, True)
    if ((addr | args.length) % PAGE or args.length == 0) and not NO_CHECK:
        raise SystemExit("address and length must be multiples of %d" % PAGE)
    boot.erase(addr, args.length)
    print("erased 0x%08X..0x%08X" % (addr, addr + args.length))


def cmd_reset(boot, args):
    boot.reset(stay=args.boot)
    print("reset: %s" % ("restarting the bootloader" if args.boot else "starting the application"))


def cmd_enter(boot, args):
    pass   # connect() already did it


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--wait", type=float, default=5,
                    help="seconds to wait for the bootloader or the application to appear "
                         "(default 5: the application is off USB for about 2 s after a reset; "
                         "at least 10 once a running application is asked to restart)")
    ap.add_argument("--no-check", action="store_true",
                    help="do not check ranges here, so the bootloader's own checks answer "
                         "(PROTECTED / BAD_ADDR). For testing the device")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("enter", help="restart a running application into the bootloader")
    p = sub.add_parser("flash", help="erase + write + verify, then start the application")
    p.add_argument("file")
    p.add_argument("--address", type=parse_int, default=APP_START,
                   help="default 0x%08X (application)" % APP_START)
    p.add_argument("--no-reset", action="store_true", help="stay in the bootloader")
    p = sub.add_parser("verify")
    p.add_argument("file")
    p.add_argument("--address", type=parse_int, default=APP_START)
    p = sub.add_parser("read")
    p.add_argument("address", type=parse_int)
    p.add_argument("length", type=parse_int)
    p.add_argument("-o", "--output", help="file (default: hex dump)")
    p = sub.add_parser("crc")
    p.add_argument("address", type=parse_int)
    p.add_argument("length", type=parse_int)
    p = sub.add_parser("erase")
    p.add_argument("address", type=parse_int)
    p.add_argument("length", type=parse_int)
    p = sub.add_parser("reset")
    p.add_argument("--boot", action="store_true", help="restart the bootloader instead")
    args = ap.parse_args()
    global NO_CHECK
    NO_CHECK = args.no_check

    boot = connect(args.wait)
    try:
        {"info": cmd_info, "enter": cmd_enter, "flash": cmd_flash, "verify": cmd_verify,
         "read": cmd_read, "crc": cmd_crc, "erase": cmd_erase,
         "reset": cmd_reset}[args.cmd](boot, args)
    except CatbootError as e:
        raise SystemExit(str(e))
    except usb.core.USBTimeoutError:
        raise SystemExit("timeout: the bootloader did not answer")
    finally:
        boot.close()


if __name__ == "__main__":
    main()
