/*
 * slides-core.js - protocol, CRC-32, RGB565 and BC1 conversion for the CH32V203 LCD slideshow.
 * No DOM / WebUSB here, so it also runs under Node (web/test-core.js).
 * Loaded as a classic script (works from file:// too) -> global `SlidesCore`.
 *
 * Keep in sync with src/usb/proto.h.
 */
(function (root, factory) {
  const m = factory();
  if (typeof module === "object" && module.exports) module.exports = m;
  else root.SlidesCore = m;
})(typeof self !== "undefined" ? self : this, function () {
  "use strict";

  const VID = 0x1209;
  const PID = 0x0001;
  const INTERFACE = 0;
  const EP_BULK_OUT = 1;

  const REQ = {
    GET_INFO: 0x01,
    GET_STATUS: 0x02,
    GET_SLOT: 0x03,
    GET_MAP: 0x04,
    WRITE_BEGIN: 0x10,
    ABORT: 0x11,
    DELETE: 0x12,
    SHOW: 0x13,
    SET_INTERVAL: 0x14,
    BOOTLOADER: 0x16, // restart into the CAT Bootloader (firmware update: host/catboot.py)
    LIVE_FRAME: 0x17, // OUT sld_live_frame_t (packLiveFrame), then `length` bytes on Bulk OUT
    LIVE_END: 0x18,   // leave the live display, the slideshow resumes
    GET_INPUT: 0x19,  // IN sld_input_t (parseInput): switches
  };
  const FEAT_LIVE = 0x01;  // GET_INFO features: LIVE_FRAME / LIVE_END
  const FEAT_INPUT = 0x02; // GET_INPUT
  const SHOWN_LIVE = 0xfe; // GET_STATUS shown while live frames are on screen

  const INFO_MAGIC = 0x53444c53; // "SLDS"
  const ITEM_MAGIC = 0x34494c53; // "SLI4": item header
  const PROTO_VERSION = 5;      // 4 + a loop count per video
  const LOOPS_FOREVER = 0;      // video loops: play it until switched on the device
  const TOTAL_SLOTS = 128;
  const MAX_ITEMS = 20;         // stills + videos (also in GET_INFO max_items)
  const SLOT_SIZE = 0x8000;
  const DATA_OFFSET = 0x100;    // data starts after the header page
  const NO_SLOT = 0xff;
  const FMT_RGB565_BE = 0;
  const FMT_BC1 = 1;
  const FMT_VIDEO_BC1 = 2;
  const FMT_VIDEO_RGB565 = 3;   // uncompressed frames (written by host/slides.py only, for measuring)
  const FMT_BC1_8X4 = 4;        // BC1 with 8x4-pixel blocks (12 bytes; GET_INFO formats bit 4)
  const FMT_VIDEO_BC1_8X4 = 5;
  const FMT_BC1_8X8 = 6;        // BC1 with 8x8-pixel blocks (20 bytes)
  const FMT_VIDEO_BC1_8X8 = 7;
  const FORMAT_NAMES = ["RGB565", "BC1", "動画", "動画（RGB565）", "BC1 8x4", "動画（8x4）",
                        "BC1 8x8", "動画（8x8）"];
  const isVideo = (format) => format === FMT_VIDEO_BC1 || format === FMT_VIDEO_RGB565 ||
    format === FMT_VIDEO_BC1_8X4 || format === FMT_VIDEO_BC1_8X8;
  const MIN_FRAME_US = 20000, MAX_FRAME_US = 1000000;

  /* BC1 family: [block width, block height] in pixels; null = not BC1 */
  function blockShape(format) {
    switch (format) {
      case FMT_BC1: case FMT_VIDEO_BC1: return [4, 4];
      case FMT_BC1_8X4: case FMT_VIDEO_BC1_8X4: return [8, 4];
      case FMT_BC1_8X8: case FMT_VIDEO_BC1_8X8: return [8, 8];
      default: return null;
    }
  }

  /* bytes of one picture (still image or video frame); 0 = unsupported size */
  function imageLength(format, w, h) {
    if (format === FMT_RGB565_BE || format === FMT_VIDEO_RGB565) return w * h * 2;
    const b = blockShape(format);
    if (!b || !(w > 0 && h > 0) || w % b[0] || h % b[1]) return 0;
    return (w / b[0]) * (h / b[1]) * (4 + (b[0] * b[1]) / 4);
  }
  /* slots an item with `length` data bytes occupies (header page + data) */
  const itemSpan = (length) => Math.ceil((DATA_OFFSET + length) / SLOT_SIZE);
  /* pictures of `frameBytes` that fit in `slots` slots (after the header page) */
  const itemFit = (slots, frameBytes) => Math.max(0, Math.floor((slots * SLOT_SIZE - DATA_OFFSET) / frameBytes));

  /*
   * Where an item of `frames` x `frameBytes` goes (a still: frames = 1; same rule as
   * host/slides.py pick_slots):
   *   first given  -> from that slot up to the last slot (items it overlaps are deleted)
   *   first = null -> the first free run that fits, else the largest free run (a video is cut
   *                   to fit; a still does not fit when fit is 0)
   * -> { first, avail (slots usable from first), fit (pictures that fit) } or null (no free slot)
   */
  function planItem(map, { first = null, frames = 1, frameBytes }) {
    let avail;
    if (first !== null) {
      avail = map.length - first;
    } else {
      const runs = freeRuns(map);
      if (!runs.length) return null;
      const need = itemSpan(frames * frameBytes);
      const r = runs.find((x) => x.count >= need) || runs.reduce((a, b) => (b.count > a.count ? b : a));
      first = r.first;
      avail = r.count;
    }
    return { first, avail, fit: itemFit(avail, frameBytes) };
  }

  /* Items [{ first, header }] that an item at [first, first + span) deletes; `items` maps
   * first slot -> header */
  function overlappedItems(map, items, first, span) {
    const seen = new Set();
    for (let i = first; i < first + span && i < map.length; i++) if (map[i] !== null) seen.add(map[i]);
    return [...seen].map((f) => ({ first: f, header: items.get(f) })).filter((g) => g.header);
  }

  /* Items that stay when an item at [first, first + span) is written */
  function keptItems(items, first, span) {
    return [...items.values()].filter((h) => h && (h.slot + h.span <= first || h.slot >= first + span));
  }

  /* free runs [{ first, count }] of a slot map (null = free) within [lo, hi) */
  function freeRuns(map, lo = 0, hi = map.length) {
    const runs = [];
    for (let i = lo; i < hi; i++) {
      if (map[i] !== null) continue;
      let j = i;
      while (j < hi && map[j] === null) j++;
      runs.push({ first: i, count: j - i });
      i = j;
    }
    return runs;
  }

  const ST = { IDLE: 0, ERASING: 1, RECEIVING: 2, VERIFYING: 3, DONE: 4, ERROR: 5 };
  const STATE_NAMES = ["待機", "消去中", "受信中", "照合中", "完了", "エラー"];
  const ERROR_NAMES = [
    "なし", "Flashなし", "不正なパラメータ", "消去失敗", "書き込み失敗",
    "データ超過", "CRC不一致", "中止", "USBリセット",
  ];

  /* ---------------- CRC-32 (zlib / IEEE) ---------------- */
  const CRC_TABLE = (() => {
    const t = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
      t[n] = c >>> 0;
    }
    return t;
  })();

  function crc32(bytes, crc = 0) {
    let c = ~crc >>> 0;
    for (let i = 0; i < bytes.length; i++) c = CRC_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    return ~c >>> 0;
  }

  /* ---------------- RGB565 ---------------- */
  /*
   * rgba: RGBA bytes (alpha ignored; composite before calling).
   * dither=false: truncation, bit-identical to tools/gen_image.py (to_rgb565_be).
   * dither=true : nearest level + Floyd-Steinberg error diffusion.
   * Returns big-endian RGB565 bytes (w*h*2), the order the ST7789 expects.
   */
  function rgbaToRgb565BE(rgba, w, h, dither = false) {
    const out = new Uint8Array(w * h * 2);
    if (!dither) {
      for (let i = 0, o = 0; i < w * h; i++, o += 2) {
        const r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
        const v = ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3);
        out[o] = v >> 8;
        out[o + 1] = v & 0xff;
      }
      return out;
    }
    const buf = new Float32Array(w * h * 3);
    for (let i = 0; i < w * h; i++) {
      buf[i * 3] = rgba[i * 4];
      buf[i * 3 + 1] = rgba[i * 4 + 1];
      buf[i * 3 + 2] = rgba[i * 4 + 2];
    }
    const levels = [31, 63, 31];
    const spread = (x, y, ch, e, f) => {
      if (x < 0 || x >= w || y >= h) return;
      buf[(y * w + x) * 3 + ch] += e * f;
    };
    for (let y = 0; y < h; y++) {
      for (let x = 0; x < w; x++) {
        const i = y * w + x;
        const q = [0, 0, 0];
        for (let ch = 0; ch < 3; ch++) {
          const L = levels[ch];
          const v = Math.min(255, Math.max(0, buf[i * 3 + ch]));
          const qi = Math.round((v * L) / 255);
          q[ch] = qi;
          const e = v - (qi * 255) / L;
          spread(x + 1, y, ch, e, 7 / 16);
          spread(x - 1, y + 1, ch, e, 3 / 16);
          spread(x, y + 1, ch, e, 5 / 16);
          spread(x + 1, y + 1, ch, e, 1 / 16);
        }
        const v = (q[0] << 11) | (q[1] << 5) | q[2];
        out[i * 2] = v >> 8;
        out[i * 2 + 1] = v & 0xff;
      }
    }
    return out;
  }

  /* RGB565 BE -> RGBA (for previewing what the panel will show) */
  function rgb565BEToRgba(data, w, h) {
    const out = new Uint8ClampedArray(w * h * 4);
    for (let i = 0; i < w * h; i++) {
      const v = (data[i * 2] << 8) | data[i * 2 + 1];
      const r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
      out[i * 4] = (r << 3) | (r >> 2);
      out[i * 4 + 1] = (g << 2) | (g >> 4);
      out[i * 4 + 2] = (b << 3) | (b >> 2);
      out[i * 4 + 3] = 255;
    }
    return out;
  }

  /* ---------------- BC1 (DXT1) ----------------
   * Bit-exact port of tools/bc1.py (encoder) and src/codec/bc1.c (decoder); the algorithm is
   * described in tools/bc1.py. Integer arithmetic only. Blocks of 4x4 (BC1), 8x4 or 8x8 pixels:
   * two colors, then one 2-bit index per pixel, a 32-bit word per 16 pixels (src/codec/bc1.h). */
  const L565 = [31, 63, 31];
  const ALPHA = [3, 0, 2, 1]; // weight of color0 (x3) for index 0..3
  const div3 = (n) => (n * 171) >> 9;

  /* decoder palette: 4 entries x (r5, g6, b5) */
  function bc1Palette565(c0, c1, p) {
    const r0 = c0 >> 11, g0 = (c0 >> 5) & 63, b0 = c0 & 31;
    const r1 = c1 >> 11, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    p[0] = r0; p[1] = g0; p[2] = b0; p[3] = r1; p[4] = g1; p[5] = b1;
    if (c0 > c1) {
      p[6] = div3(2 * r0 + r1 + 1); p[7] = div3(2 * g0 + g1 + 1); p[8] = div3(2 * b0 + b1 + 1);
      p[9] = div3(r0 + 2 * r1 + 1); p[10] = div3(g0 + 2 * g1 + 1); p[11] = div3(b0 + 2 * b1 + 1);
    } else {
      p[6] = (r0 + r1 + 1) >> 1; p[7] = (g0 + g1 + 1) >> 1; p[8] = (b0 + b1 + 1) >> 1;
      p[9] = 0; p[10] = 0; p[11] = 0;
    }
  }

  const pack565 = (q) => (q[0] << 11) | (q[1] << 5) | q[2];

  /* nearest palette entry per pixel (8-bit squared error, ties -> lower index); returns the error */
  function bc1Assign(px, n, c0, c1, idx, p, e) {
    bc1Palette565(c0, c1, p);
    for (let j = 0; j < 4; j++) {
      const r = p[j * 3], g = p[j * 3 + 1], b = p[j * 3 + 2];
      e[j * 3] = (r << 3) | (r >> 2); e[j * 3 + 1] = (g << 2) | (g >> 4); e[j * 3 + 2] = (b << 3) | (b >> 2);
    }
    let err = 0;
    for (let i = 0; i < n; i++) {
      const r = px[i * 3], g = px[i * 3 + 1], b = px[i * 3 + 2];
      let best = 0, bd = Infinity;
      for (let j = 0; j < 4; j++) {
        const dr = r - e[j * 3], dg = g - e[j * 3 + 1], db = b - e[j * 3 + 2];
        const d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = j; }
      }
      idx[i] = best;
      err += bd;
    }
    return err;
  }

  function checkBlock(bw, bh) {
    if (!((bw === 4 && bh === 4) || (bw === 8 && (bh === 4 || bh === 8))))
      throw new Error(`BC1: block ${bw}x${bh} not supported`);
  }

  /* rgba (alpha ignored), w and h multiples of the block size (bw x bh: 4x4, 8x4 or 8x8)
   * -> BC1 blocks (w*h/2 bytes for 4x4, w*h*3/8 for 8x4, w*h*5/16 for 8x8) */
  function bc1Encode(rgba, w, h, bw = 4, bh = 4) {
    checkBlock(bw, bh);
    if (w % bw || h % bh) throw new Error(`BC1: size must be a multiple of ${bw}x${bh}`);
    const n = bw * bh, bytes = 4 + n / 4;
    const out = new Uint8Array((w / bw) * (h / bh) * bytes);
    const dv = new DataView(out.buffer);
    const px = new Int32Array(n * 3), p = new Int32Array(12), e = new Int32Array(12);
    const idx = new Uint8Array(n), idx2 = new Uint8Array(n);
    const qa = [0, 0, 0], qb = [0, 0, 0];
    let o = 0;
    for (let by = 0; by < h; by += bh) {
      for (let bx = 0; bx < w; bx += bw, o += bytes) {
        const mn = [255, 255, 255], mx = [0, 0, 0], s = [0, 0, 0];
        const ss = [0, 0, 0, 0, 0, 0, 0, 0, 0];
        for (let y = 0; y < bh; y++) {
          for (let x = 0; x < bw; x++) {
            const si = ((by + y) * w + bx + x) * 4, di = (y * bw + x) * 3;
            for (let c = 0; c < 3; c++) {
              const v = rgba[si + c];
              px[di + c] = v;
              if (v < mn[c]) mn[c] = v;
              if (v > mx[c]) mx[c] = v;
              s[c] += v;
            }
            for (let c = 0; c < 3; c++) for (let d = 0; d < 3; d++) ss[c * 3 + d] += px[di + c] * px[di + d];
          }
        }
        const cov = (c, d) => n * ss[c * 3 + d] - s[c] * s[d];
        let k = 0;
        if (cov(1, 1) > cov(k, k)) k = 1;
        if (cov(2, 2) > cov(k, k)) k = 2;
        for (let c = 0; c < 3; c++) {
          const inset = (mx[c] - mn[c]) >> 4, lo = mn[c] + inset, hi = mx[c] - inset;
          const pos = cov(k, c) >= 0;
          qa[c] = Math.floor(((pos ? hi : lo) * L565[c] + 127) / 255);
          qb[c] = Math.floor(((pos ? lo : hi) * L565[c] + 127) / 255);
        }
        let c0 = pack565(qa), c1 = pack565(qb);
        if (c0 < c1) { const t = c0; c0 = c1; c1 = t; }
        let err = bc1Assign(px, n, c0, c1, idx, p, e);

        /* one least-squares refinement of the endpoints for these indices */
        let A = 0, B = 0, Cc = 0;
        const X = [0, 0, 0], Y = [0, 0, 0];
        for (let i = 0; i < n; i++) {
          const al = ALPHA[idx[i]], be = 3 - al;
          A += al * al; B += al * be; Cc += be * be;
          for (let c = 0; c < 3; c++) { X[c] += al * px[i * 3 + c]; Y[c] += be * px[i * 3 + c]; }
        }
        const det = A * Cc - B * B;
        if (det > 0 && c0 > c1) {
          for (let c = 0; c < 3; c++) {
            const n0 = 3 * (X[c] * Cc - Y[c] * B), n1 = 3 * (Y[c] * A - X[c] * B), L = L565[c];
            qa[c] = Math.min(L, Math.max(0, Math.floor((2 * n0 * L + 255 * det) / (2 * 255 * det))));
            qb[c] = Math.min(L, Math.max(0, Math.floor((2 * n1 * L + 255 * det) / (2 * 255 * det))));
          }
          let r0 = pack565(qa), r1 = pack565(qb);
          if (r0 < r1) { const t = r0; r0 = r1; r1 = t; }
          const err2 = bc1Assign(px, n, r0, r1, idx2, p, e);
          if (err2 < err) { c0 = r0; c1 = r1; err = err2; idx.set(idx2); }
        }
        dv.setUint32(o, (c0 | (c1 << 16)) >>> 0, true);
        for (let wd = 0; wd < n / 16; wd++) {
          let bits = 0;
          for (let i = 0; i < 16; i++) bits |= idx[wd * 16 + i] << (2 * i);
          dv.setUint32(o + 4 + wd * 4, bits >>> 0, true);
        }
      }
    }
    return out;
  }

  /* BC1 blocks (bw x bh: 4x4, 8x4 or 8x8) -> RGB565 BE bytes, exactly what src/codec/bc1.c
   * sends to the panel */
  function bc1Decode(data, w, h, bw = 4, bh = 4) {
    checkBlock(bw, bh);
    const out = new Uint8Array(w * h * 2);
    const dv = new DataView(data.buffer, data.byteOffset, data.byteLength);
    const p = new Int32Array(12), pal = [0, 0, 0, 0];
    const bytes = 4 + (bw * bh) / 4;
    let o = 0;
    for (let by = 0; by < h; by += bh) {
      for (let bx = 0; bx < w; bx += bw, o += bytes) {
        const c = dv.getUint32(o, true), c0 = c & 0xffff, c1 = c >>> 16;
        bc1Palette565(c0, c1, p);
        for (let j = 0; j < 4; j++) pal[j] = (p[j * 3] << 11) | (p[j * 3 + 1] << 5) | p[j * 3 + 2];
        let bits = 0;
        for (let y = 0; y < bh; y++) {
          for (let x = 0; x < bw; x++, bits >>>= 2) {
            const i = y * bw + x;
            if (i % 16 === 0) bits = dv.getUint32(o + 4 + i / 4, true);
            const v = pal[bits & 3], q = ((by + y) * w + bx + x) * 2;
            out[q] = v >> 8;
            out[q + 1] = v & 0xff;
          }
        }
      }
    }
    return out;
  }

  /* ---------------- structs (little-endian, packed) ---------------- */
  function truncateUtf8(str, maxBytes) {
    const enc = new TextEncoder();
    let bytes = enc.encode(str);
    if (bytes.length <= maxBytes) return bytes;
    bytes = bytes.slice(0, maxBytes);
    // drop a trailing partial multi-byte sequence
    let cut = bytes.length;
    let i = cut - 1;
    while (i >= 0 && (bytes[i] & 0xc0) === 0x80) i--;
    if (i >= 0) {
      const lead = bytes[i];
      const need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
      if (cut - i < need) cut = i;
    }
    return bytes.slice(0, cut);
  }

  function decodeName(u8) {
    let n = u8.indexOf(0);
    if (n < 0) n = u8.length;
    return new TextDecoder("utf-8", { fatal: false }).decode(u8.slice(0, n));
  }

  /* sld_write_begin_t (56 bytes). loops: video, times played (0 = forever); ignored for stills */
  function packWriteBegin({ slot, format = FMT_RGB565_BE, width, height, length, crc, name,
                            frames = 0, frameUs = 0, loops = 1 }) {
    const b = new Uint8Array(56);
    const dv = new DataView(b.buffer);
    dv.setUint8(0, slot);
    dv.setUint8(1, format);
    dv.setUint16(2, width, true);
    dv.setUint16(4, height, true);
    dv.setUint16(6, frames, true);
    dv.setUint32(8, length, true);
    dv.setUint32(12, crc >>> 0, true);
    b.set(truncateUtf8(name || "", 31), 16);
    dv.setUint32(48, frameUs, true);
    dv.setUint8(52, loops);
    return b;
  }

  /* sld_live_frame_t (20 bytes): one live frame for the LCD window (x, y, width, height).
   * format: FMT_RGB565_BE, FMT_BC1, FMT_BC1_8X4 or FMT_BC1_8X8 (width and height multiples of
   * the block size; the 8x4 / 8x8 formats need GET_INFO formats bits 4 / 6). timeoutMs: the device
   * goes back to the slideshow when no frame follows within this time (0 = stay).
   * lcdW / lcdH (GET_INFO) given: the window must fit. Throws on an invalid frame. */
  function packLiveFrame({ format = FMT_RGB565_BE, x = 0, y = 0, width, height, timeoutMs = 0,
                           lcdW = 0xffff, lcdH = 0xffff }) {
    if (format !== FMT_RGB565_BE && format !== FMT_BC1 && format !== FMT_BC1_8X4 && format !== FMT_BC1_8X8)
      throw new Error("live frame: RGB565 or BC1 (a still format) only");
    if (!(width > 0 && height > 0) || x < 0 || y < 0 || x + width > lcdW || y + height > lcdH)
      throw new Error(`live frame: window ${x},${y} ${width}x${height} outside the LCD`);
    const length = imageLength(format, width, height);
    if (!length) {
      const b = blockShape(format);
      throw new Error(`live frame: ${FORMAT_NAMES[format]} needs a width and height in multiples of ${b[0]}x${b[1]}`);
    }
    const b = new Uint8Array(20);
    const dv = new DataView(b.buffer);
    dv.setUint8(0, format);
    dv.setUint16(2, x, true);
    dv.setUint16(4, y, true);
    dv.setUint16(6, width, true);
    dv.setUint16(8, height, true);
    dv.setUint32(12, length, true);
    dv.setUint32(16, timeoutMs, true);
    return b;
  }

  /* sld_input_t (12 bytes): held = debounced switches (bit 0 SW1 .. bit 2 SW3), presses =
   * presses per switch since power-up (wrap at 256: compare with the previous reply). */
  function parseInput(dv) {
    return {
      held: dv.getUint8(0),
      live: dv.getUint8(1) !== 0,
      presses: [dv.getUint8(2), dv.getUint8(3), dv.getUint8(4)],
      liveErrors: dv.getUint8(5),
      uptimeMs: dv.getUint32(8, true),
    };
  }

  /* sld_info_t (40 bytes, protocol 4). An older firmware sends fewer bytes: only magic and
   * proto are meaningful then. */
  function parseInfo(dv) {
    const magic = dv.getUint32(0, true), proto = dv.getUint8(4);
    if (dv.byteLength < 40) return { magic, proto };
    return {
      magic,
      proto,
      maxItems: dv.getUint8(5),
      flashOk: dv.getUint8(6) !== 0,
      formats: dv.getUint8(7),
      jedec: dv.getUint32(8, true),
      slotSize: dv.getUint32(12, true),
      totalSlots: dv.getUint8(16),
      features: dv.getUint8(17), // FEAT_xxx (0: older firmware)
      mapGen: dv.getUint16(18, true),
      lcdW: dv.getUint16(20, true),
      lcdH: dv.getUint16(22, true),
      intervalMs: dv.getUint32(24, true),
      uptimeMs: dv.getUint32(28, true),
      flashSize: dv.getUint32(32, true),
    };
  }

  /* sld_status_t (32 bytes) */
  function parseStatus(dv) {
    return {
      state: dv.getUint8(0),
      error: dv.getUint8(1),
      slot: dv.getUint8(2),
      shown: dv.getUint8(3),
      expected: dv.getUint32(4, true),
      received: dv.getUint32(8, true),
      programmed: dv.getUint32(12, true),
      drawUs: dv.getUint32(16, true),
      drawMaxUs: dv.getUint32(20, true),
      frame: dv.getUint16(24, true),
      late: dv.getUint16(26, true),
      drawn: dv.byteLength >= 32 ? dv.getUint32(28, true) : 0,
    };
  }

  /* GET_MAP (128 bytes) -> first slot of the item covering each slot, null = free */
  function parseMap(dv) {
    const m = [];
    for (let i = 0; i < dv.byteLength; i++) {
      const v = dv.getUint8(i);
      m.push(v === NO_SLOT ? null : v);
    }
    return m;
  }

  /* sld_header_t (64 bytes) -> null when the slot is empty.
   * GET_SLOT returns the header of the item covering the slot; slot = its first slot. */
  function parseHeader(dv) {
    if (dv.byteLength < 64) return null;
    const magic = dv.getUint32(0, true);
    if (magic !== ITEM_MAGIC) return null;
    const format = dv.getUint16(6, true);
    const version = dv.getUint8(4);
    return {
      slot: dv.getUint8(52),
      span: dv.getUint8(53),
      version,
      // video: times played before the next item, LOOPS_FOREVER = 0 (header version 1: once)
      loops: version >= 2 ? dv.getUint8(5) : 1,
      format,
      video: isVideo(format),
      width: dv.getUint16(8, true),
      height: dv.getUint16(10, true),
      length: dv.getUint32(12, true),
      crc: dv.getUint32(16, true),
      name: decodeName(new Uint8Array(dv.buffer, dv.byteOffset + 20, 32)),
      frames: dv.getUint16(54, true),
      frameUs: dv.getUint32(56, true),
    };
  }

  function hex32(v) {
    return (v >>> 0).toString(16).toUpperCase().padStart(8, "0");
  }

  return {
    VID, PID, INTERFACE, EP_BULK_OUT, REQ, INFO_MAGIC, ITEM_MAGIC, PROTO_VERSION, LOOPS_FOREVER,
    TOTAL_SLOTS, MAX_ITEMS, SLOT_SIZE, DATA_OFFSET, NO_SLOT, FEAT_LIVE, FEAT_INPUT, SHOWN_LIVE,
    FMT_RGB565_BE, FMT_BC1, FMT_VIDEO_BC1, FMT_VIDEO_RGB565, FMT_BC1_8X4, FMT_VIDEO_BC1_8X4,
    FMT_BC1_8X8, FMT_VIDEO_BC1_8X8, FORMAT_NAMES, MIN_FRAME_US, MAX_FRAME_US,
    isVideo, blockShape, imageLength, itemSpan, itemFit, planItem, freeRuns, overlappedItems, keptItems,
    ST, STATE_NAMES, ERROR_NAMES,
    crc32, rgbaToRgb565BE, rgb565BEToRgba, bc1Encode, bc1Decode, truncateUtf8,
    packWriteBegin, packLiveFrame, parseInput, parseInfo, parseStatus, parseMap, parseHeader, hex32,
  };
});
