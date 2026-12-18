/*
 * test-core.js - Node tests for slides-core.js
 *   node web/test-core.js [rgb.bin expected565.bin]
 *   node web/test-core.js --bc1 W H rgb.bin expected.bc1 [BW BH]
 * The optional pair compares the non-dithered conversion with tools/gen_image.py output;
 * --bc1 compares the BC1 encoder with tools/bc1.py (rgb.bin: W*H*3 bytes, row-major;
 * BW BH: block size 4 4 (default), 8 4 or 8 8).
 */
"use strict";
const assert = require("assert");
const fs = require("fs");
const C = require("./slides-core.js");

/* Vendor request codes = src/usb/proto.h SLD_VREQ_xxx */
assert.deepStrictEqual(C.REQ, {
  GET_INFO: 0x01, GET_STATUS: 0x02, GET_SLOT: 0x03, GET_MAP: 0x04, WRITE_BEGIN: 0x10,
  ABORT: 0x11, DELETE: 0x12, SHOW: 0x13, SET_INTERVAL: 0x14, BOOTLOADER: 0x16,
  LIVE_FRAME: 0x17, LIVE_END: 0x18, GET_INPUT: 0x19,
});

/* CRC-32 check value (zlib.crc32(b"123456789") == 0xCBF43926) */
assert.strictEqual(C.crc32(new TextEncoder().encode("123456789")), 0xcbf43926);
/* chaining */
const a = new TextEncoder().encode("12345"), b = new TextEncoder().encode("6789");
assert.strictEqual(C.crc32(b, C.crc32(a)), 0xcbf43926);

/* RGB565 BE: known pixels */
const px = new Uint8Array([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255, 0x12, 0x34, 0x56, 255]);
const out = C.rgbaToRgb565BE(px, 5, 1, false);
assert.deepStrictEqual(Array.from(out), [0xf8, 0x00, 0x07, 0xe0, 0x00, 0x1f, 0xff, 0xff, 0x11, 0xaa]);
/* round trip of pure levels */
const back = C.rgb565BEToRgba(out, 5, 1);
assert.deepStrictEqual(Array.from(back.slice(0, 16)), [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255]);
/* dithering keeps flat primary colors exact and stays in range */
const flat = new Uint8Array(8 * 8 * 4).map((_, i) => (i % 4 === 0 || i % 4 === 3 ? 255 : 0));
assert.ok(C.rgbaToRgb565BE(flat, 8, 8, true).every((v, i) => v === (i % 2 === 0 ? 0xf8 : 0x00)));

/* BC1: a known block (c0 > c1: 4-color mode) decodes like src/codec/bc1.c */
{
  const blk = new Uint8Array([0x00, 0xf8, 0x1f, 0x00, 0xe4, 0xe4, 0xe4, 0xe4]); // c0 red, c1 blue, indices 0,1,2,3 per row
  const d = C.bc1Decode(blk, 4, 4);
  const px = (x, y) => (d[(y * 4 + x) * 2] << 8) | d[(y * 4 + x) * 2 + 1];
  // index 2 = (2*c0 + c1)/3: r = (62+0+1)/3 = 21, b = (0+31+1)/3 = 10; index 3 = (c0 + 2*c1)/3
  assert.deepStrictEqual([px(0, 3), px(1, 3), px(2, 3), px(3, 3)], [0xf800, 0x001f, (21 << 11) | 10, (10 << 11) | 21]);
  // c0 <= c1: 3-color mode, index 3 = black
  const blk3 = new Uint8Array([0x1f, 0x00, 0x00, 0xf8, 0xff, 0xff, 0xff, 0xff]);
  assert.ok(Array.from(C.bc1Decode(blk3, 4, 4)).every((v) => v === 0));
}
/* BC1 encoder: flat colors give c0 == c1 with all indices 0 (no black dots) */
for (const [r, g, b] of [[0, 0, 0], [255, 255, 255], [10, 200, 30], [128, 128, 128]]) {
  const rgba = new Uint8Array(8 * 4 * 4);
  for (let i = 0; i < 32; i++) rgba.set([r, g, b, 255], i * 4);
  const enc = C.bc1Encode(rgba, 8, 4);
  assert.strictEqual(enc.length, 16);
  const dec = C.bc1Decode(enc, 8, 4);
  const v = (dec[0] << 8) | dec[1];
  assert.ok(dec.every((x, i) => x === dec[i % 2]), `flat ${r},${g},${b} stays flat`);
  const back = C.rgb565BEToRgba(dec.subarray(0, 2), 1, 1);
  assert.ok(Math.abs(back[0] - r) <= 4 && Math.abs(back[1] - g) <= 2 && Math.abs(back[2] - b) <= 4, `flat ${r},${g},${b} -> ${back.slice(0, 3)} (${v.toString(16)})`);
}
/* BC1 encoder on a gradient along one color line (4 colors per block): close to lossless */
{
  const w = 16, h = 8, rgba = new Uint8Array(w * h * 4);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) rgba.set([x * 16, x * 8, 255 - x * 16, 255], (y * w + x) * 4);
  const back = C.rgb565BEToRgba(C.bc1Decode(C.bc1Encode(rgba, w, h), w, h), w, h);
  let se = 0;
  for (let i = 0; i < w * h; i++) for (let c = 0; c < 3; c++) se += (back[i * 4 + c] - rgba[i * 4 + c]) ** 2;
  assert.ok(se / (w * h * 3) < 10, `gradient MSE ${se / (w * h * 3)}`);
}
assert.strictEqual(C.imageLength(C.FMT_BC1, 240, 240), 28800);
assert.strictEqual(C.imageLength(C.FMT_RGB565_BE, 240, 240), 115200);
assert.strictEqual(C.imageLength(C.FMT_BC1, 242, 240), 0);
assert.strictEqual(C.imageLength(C.FMT_BC1, 320, 240), 38400);
assert.strictEqual(C.imageLength(C.FMT_RGB565_BE, 320, 240), 153600);

assert.strictEqual(C.imageLength(C.FMT_VIDEO_BC1, 240, 240), 28800);
/* BC1 with 8x4 / 8x8 blocks: 12 / 20 bytes per block (src/usb/proto.h sld_image_length) */
assert.deepStrictEqual([240, 320].map((w) => [C.FMT_BC1_8X4, C.FMT_VIDEO_BC1_8X4, C.FMT_BC1_8X8,
  C.FMT_VIDEO_BC1_8X8].map((f) => C.imageLength(f, w, 240))),
[[21600, 21600, 18000, 18000], [28800, 28800, 24000, 24000]]);
assert.deepStrictEqual([C.imageLength(C.FMT_BC1_8X4, 236, 240), C.imageLength(C.FMT_BC1_8X8, 240, 236),
  C.imageLength(C.FMT_BC1_8X4, 240, 236)], [0, 0, 21600 * 236 / 240]);
assert.deepStrictEqual([C.FMT_BC1_8X4, C.FMT_VIDEO_BC1_8X4, C.FMT_BC1_8X8, C.FMT_VIDEO_BC1_8X8].map(C.isVideo),
  [false, true, false, true]);
assert.deepStrictEqual([C.blockShape(C.FMT_BC1), C.blockShape(C.FMT_VIDEO_BC1_8X4), C.blockShape(C.FMT_BC1_8X8),
  C.blockShape(C.FMT_RGB565_BE)], [[4, 4], [8, 4], [8, 8], null]);
/* 8x4 / 8x8 blocks: index layout (pixel (x,y) at bit 2*(8y+x), a 32-bit word per 16 pixels)
 * and the palette of BC1 */
{
  const blk = new Uint8Array(20);
  const dv = new DataView(blk.buffer);
  dv.setUint32(0, 0xf800 | (0x001f << 16), true);                     // c0 red > c1 blue
  for (let w = 0; w < 4; w++) dv.setUint32(4 + w * 4, [0x0000e4e4, 0x55550000, 0xaaaaaaaa, 0xffff5555][w], true);
  const d = C.bc1Decode(blk, 8, 8, 8, 8);
  const px = (x, y) => (d[(y * 8 + x) * 2] << 8) | d[(y * 8 + x) * 2 + 1];
  const pal = [0xf800, 0x001f, (21 << 11) | 10, (10 << 11) | 21];
  assert.deepStrictEqual([0, 1, 2, 3, 4, 5, 6, 7].map((x) => px(x, 0)), [0, 1, 2, 3, 0, 1, 2, 3].map((i) => pal[i]));
  assert.deepStrictEqual([px(0, 1), px(0, 2), px(0, 3), px(7, 4), px(7, 5), px(0, 6), px(7, 7)],
    [pal[0], pal[0], pal[1], pal[2], pal[2], pal[1], pal[3]]);
  const d4 = C.bc1Decode(blk.subarray(0, 12), 8, 4, 8, 4);
  assert.ok(Buffer.from(d4).equals(Buffer.from(d.subarray(0, 8 * 4 * 2))), "8x4 = top half of 8x8");
  assert.throws(() => C.bc1Encode(new Uint8Array(16 * 8 * 4), 16, 8, 4, 8), /not supported/);
  assert.throws(() => C.bc1Encode(new Uint8Array(12 * 8 * 4), 12, 8, 8, 8), /multiple of 8x8/);
}
/* 8x4 / 8x8 encoder: sizes, flat colors stay flat, a gradient stays close */
for (const [bw, bh] of [[8, 4], [8, 8]]) {
  const w = 16, h = 8, rgba = new Uint8Array(w * h * 4);
  for (let i = 0; i < w * h; i++) rgba.set([10, 200, 30, 255], i * 4);
  const enc = C.bc1Encode(rgba, w, h, bw, bh);
  assert.strictEqual(enc.length, (w / bw) * (h / bh) * (4 + (bw * bh) / 4));
  const dec = C.bc1Decode(enc, w, h, bw, bh);
  assert.ok(dec.every((x, i) => x === dec[i % 2]), `${bw}x${bh}: flat stays flat`);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) rgba.set([x * 16, x * 8, 255 - x * 16, 255], (y * w + x) * 4);
  const back = C.rgb565BEToRgba(C.bc1Decode(C.bc1Encode(rgba, w, h, bw, bh), w, h, bw, bh), w, h);
  let se = 0;
  for (let i = 0; i < w * h; i++) for (let c = 0; c < 3; c++) se += (back[i * 4 + c] - rgba[i * 4 + c]) ** 2;
  assert.ok(se / (w * h * 3) < 60, `${bw}x${bh}: gradient MSE ${se / (w * h * 3)}`);
}
/* item span: header page + data, in 32KB slots (src/usb/proto.h sld_span) */
assert.deepStrictEqual([C.itemSpan(28800), C.itemSpan(115200), C.itemSpan(38400), C.itemSpan(153600)], [1, 4, 2, 5]);
assert.deepStrictEqual([C.itemSpan(90 * 28800), C.itemSpan(2 * 28800), C.itemSpan(145 * 28800)], [80, 2, 128]);
assert.deepStrictEqual(C.freeRuns([0, 0, null, null, 4, null], 0),
  [{ first: 2, count: 2 }, { first: 5, count: 1 }]);
assert.deepStrictEqual(C.freeRuns([null, null, null, 4], 1), [{ first: 1, count: 2 }]);
/* placement (same rule as host/slides.py pick_slots) */
{
  const F = 28800;
  assert.deepStrictEqual([C.itemFit(128, F), C.itemFit(112, F), C.itemFit(1, F)], [145, 127, 1]);
  assert.deepStrictEqual([C.itemFit(1, 38400), C.itemFit(2, 38400), C.itemFit(128, 38400)], [0, 1, 109]);
  const map = new Array(128).fill(null);
  for (let i = 0; i < 16; i++) map[i] = i;          // 1-slot stills
  for (let i = 16; i < 46; i++) map[i] = 16;        // video at 16..45
  for (let i = 60; i < 70; i++) map[i] = 60;        // video at 60..69
  // fits in the first run (46..59 = 14 slots: 15 frames need 14 slots)
  assert.deepStrictEqual(C.planItem(map, { frames: 15, frameBytes: F }), { first: 46, avail: 14, fit: 15 });
  // too big for 46..59: next run 70..127 (58 slots)
  assert.deepStrictEqual(C.planItem(map, { frames: 40, frameBytes: F }), { first: 70, avail: 58, fit: 65 });
  // too big for any run: the largest one, cut to fit
  assert.deepStrictEqual(C.planItem(map, { frames: 90, frameBytes: F }), { first: 70, avail: 58, fit: 65 });
  // explicit first slot: up to the end
  assert.deepStrictEqual(C.planItem(map, { first: 0, frames: 145, frameBytes: F }), { first: 0, avail: 128, fit: 145 });
  // a 320x240 RGB565 still (5 slots) fits the first run (fit counts pictures: 2)
  assert.deepStrictEqual(C.planItem(map, { frameBytes: 153600 }), { first: 46, avail: 14, fit: 2 });
  // a still that fits no run: fit 0
  const holes = map.map((x, i) => (x === null && i % 4 ? i : x));
  assert.strictEqual(C.planItem(holes, { frameBytes: 153600 }).fit, 0);
  // nothing free
  const full = map.map((x, i) => (x === null ? i : x));
  assert.strictEqual(C.planItem(full, { frames: 1, frameBytes: F }), null);
  // overlapped / kept items
  const items = new Map([[0, { slot: 0, span: 1 }], [16, { slot: 16, span: 30 }], [60, { slot: 60, span: 10 }]]);
  assert.deepStrictEqual(C.overlappedItems(map, items, 15, 2).map((g) => g.first), [15, 16].filter((f) => items.has(f)));
  assert.deepStrictEqual(C.keptItems(items, 15, 2).map((h) => h.slot), [0, 60]);
}

/* WRITE_BEGIN layout (sld_write_begin_t, 56 bytes) */
const begin = C.packWriteBegin({ slot: 2, width: 240, height: 240, length: 115200, crc: 0xa7bfd12e, name: "pattern" });
assert.strictEqual(begin.length, 56);
assert.deepStrictEqual(Array.from(begin.slice(0, 16)),
  [2, 0, 240, 0, 240, 0, 0, 0, 0x00, 0xc2, 0x01, 0x00, 0x2e, 0xd1, 0xbf, 0xa7]);
assert.strictEqual(new TextDecoder().decode(begin.slice(16, 23)), "pattern");
assert.strictEqual(begin[23], 0);
const beginBc1 = C.packWriteBegin({ slot: 13, format: C.FMT_BC1, width: 240, height: 240, length: 28800, crc: 1, name: "" });
assert.deepStrictEqual(Array.from(beginBc1.slice(0, 12)), [13, 1, 240, 0, 240, 0, 0, 0, 0x80, 0x70, 0, 0]);
/* video: frames at 6, frame_us at 48, loops at 52. Same bytes as host/slides.py pack_begin(16,
 * 2, 240, 240, bytes(range(256)) * 10, "テスト動画", 7, 66667, 3) */
{
  const data = new Uint8Array(2560).map((_, i) => i & 255);
  const v = C.packWriteBegin({ slot: 16, format: C.FMT_VIDEO_BC1, width: 240, height: 240, length: data.length,
    crc: C.crc32(data), name: "テスト動画", frames: 7, frameUs: 66667, loops: 3 });
  assert.strictEqual(Buffer.from(v).toString("hex"),
    "1002f000f0000700000a00006c2bb8c3e38386e382b9e38388e58b95e794bb00000000000000000000000000000000006b04010003000000");
  // default: played once
  assert.strictEqual(C.packWriteBegin({ slot: 0, width: 240, height: 240, length: 1, crc: 0, name: "" })[52], 1);
}

/* GET_INFO layout (sld_info_t, protocol 4) */
{
  const b = new Uint8Array(40), v = new DataView(b.buffer);
  v.setUint32(0, C.INFO_MAGIC, true); b[4] = 4; b[5] = 20; b[6] = 1; b[7] = 15;
  v.setUint32(8, 0x1f8701, true); v.setUint32(12, 0x8000, true);
  b[16] = 128; v.setUint16(18, 42, true); v.setUint16(20, 320, true); v.setUint16(22, 240, true);
  v.setUint32(24, 5000, true); v.setUint32(28, 1234, true); v.setUint32(32, 0x400000, true);
  const i = C.parseInfo(v);
  assert.deepStrictEqual([i.proto, i.maxItems, i.flashOk, i.formats, i.slotSize, i.totalSlots, i.mapGen,
    i.lcdW, i.lcdH, i.intervalMs, i.flashSize], [4, 20, true, 15, 0x8000, 128, 42, 320, 240, 5000, 0x400000]);
  assert.strictEqual(i.features, 0); // older firmware: reserved byte 0
  b[17] = C.FEAT_LIVE | C.FEAT_INPUT;
  assert.strictEqual(C.parseInfo(v).features, 3);
  /* a protocol-2 firmware answers 32 bytes: magic and proto still readable */
  const old = C.parseInfo(new DataView(b.buffer, 0, 32));
  assert.deepStrictEqual([old.magic, old.proto, old.lcdW], [C.INFO_MAGIC, 4, undefined]);
}

/* GET_STATUS layout (sld_status_t, 32 bytes) and GET_MAP */
{
  const b = new Uint8Array(32), v = new DataView(b.buffer);
  b[0] = 2; b[3] = 16; v.setUint32(16, 31000, true); v.setUint32(20, 32500, true); v.setUint16(24, 9, true); v.setUint16(26, 1, true);
  v.setUint32(28, 1234, true);
  const st = C.parseStatus(v);
  assert.deepStrictEqual([st.state, st.shown, st.drawUs, st.drawMaxUs, st.frame, st.late, st.drawn],
    [2, 16, 31000, 32500, 9, 1, 1234]);
  const m = C.parseMap(new DataView(new Uint8Array([0, 0xff, 16, 16]).buffer));
  assert.deepStrictEqual(m, [0, null, 16, 16]);
}

/* LIVE_FRAME (sld_live_frame_t, 20 bytes): same bytes as host/slides.py
 * struct.pack(LIVE_FMT, fmt, 0, x, y, w, h, 0, length, timeout_ms) */
{
  const a = C.packLiveFrame({ format: C.FMT_BC1, x: 8, y: 4, width: 64, height: 32, timeoutMs: 3000 });
  assert.strictEqual(Buffer.from(a).toString("hex"), "01000800040040002000000000040000b80b0000");
  const b = C.packLiveFrame({ width: 320, height: 240, lcdW: 320, lcdH: 240 });
  assert.strictEqual(Buffer.from(b).toString("hex"), "0000000000004001f00000000058020000000000");
  assert.throws(() => C.packLiveFrame({ x: 1, width: 320, height: 240, lcdW: 320, lcdH: 240 }), /outside/);
  assert.throws(() => C.packLiveFrame({ width: 0, height: 10 }), /outside/);
  assert.throws(() => C.packLiveFrame({ format: C.FMT_BC1, width: 30, height: 32 }), /multiples of 4/);
  assert.throws(() => C.packLiveFrame({ format: C.FMT_VIDEO_BC1, width: 32, height: 32 }), /RGB565 or BC1/);
  const c = C.packLiveFrame({ format: C.FMT_BC1_8X8, x: 8, y: 8, width: 64, height: 32 });
  assert.strictEqual(Buffer.from(c).toString("hex"), "0600080008004000200000008002000000000000");
  assert.strictEqual(C.packLiveFrame({ format: C.FMT_BC1_8X4, width: 8, height: 4 })[0], 4);
  assert.throws(() => C.packLiveFrame({ format: C.FMT_BC1_8X4, width: 12, height: 4 }), /multiples of 8x4/);
  assert.throws(() => C.packLiveFrame({ format: C.FMT_BC1_8X8, width: 8, height: 4 }), /multiples of 8x8/);
  assert.throws(() => C.packLiveFrame({ format: C.FMT_VIDEO_BC1_8X8, width: 8, height: 8 }), /RGB565 or BC1/);
}

/* GET_INPUT (sld_input_t, 12 bytes) */
{
  const b = new Uint8Array([0x05, 1, 3, 255, 0, 2, 0, 0, 0x39, 0x30, 0, 0]);
  const inp = C.parseInput(new DataView(b.buffer));
  assert.deepStrictEqual(inp, { held: 5, live: true, presses: [3, 255, 0], liveErrors: 2, uptimeMs: 12345 });
}

/* UTF-8 truncation never splits a character and leaves room for NUL */
const jp = C.truncateUtf8("テスト画像スロット2番_長い名前の確認", 31);
assert.ok(jp.length <= 31);
assert.doesNotThrow(() => new TextDecoder("utf-8", { fatal: true }).decode(jp));
assert.strictEqual(new TextDecoder().decode(jp), "テスト画像スロット2番");

/* Header parse */
const hdr = new Uint8Array(64);
const dv = new DataView(hdr.buffer);
dv.setUint32(0, C.ITEM_MAGIC, true); dv.setUint16(4, 1, true); dv.setUint16(8, 240, true);
dv.setUint16(10, 240, true); dv.setUint32(12, 115200, true); dv.setUint32(16, 0x5efff2bb, true);
hdr.set(new TextEncoder().encode("builtin"), 20);
hdr[52] = 4; hdr[53] = 4;
const h = C.parseHeader(dv);
assert.deepStrictEqual([h.width, h.height, h.length, h.crc, h.name, h.slot, h.span, h.video], [240, 240, 115200, 0x5efff2bb, "builtin", 4, 4, false]);
assert.strictEqual(C.parseHeader(new DataView(new ArrayBuffer(64))), null);
/* protocol 3 headers ("SLD1" / "SLV1") read as empty */
for (const old of [0x31444c53, 0x31564c53]) {
  const o = new Uint8Array(hdr); new DataView(o.buffer).setUint32(0, old, true);
  assert.strictEqual(C.parseHeader(new DataView(o.buffer)), null);
}
/* video header */
dv.setUint16(6, C.FMT_VIDEO_BC1, true); hdr[52] = 16; hdr[53] = 80;
dv.setUint16(54, 90, true); dv.setUint32(56, 66667, true);
const hv = C.parseHeader(dv);
assert.deepStrictEqual([hv.video, hv.slot, hv.span, hv.frames, hv.frameUs], [true, 16, 80, 90, 66667]);
/* loops: header version 1 (protocol 4) plays once; version 2 carries it, 0 = forever */
assert.deepStrictEqual([hv.version, hv.loops], [1, 1]);
hdr[4] = 2; hdr[5] = 3;
assert.deepStrictEqual([C.parseHeader(dv).version, C.parseHeader(dv).loops], [2, 3]);
hdr[5] = C.LOOPS_FOREVER;
assert.strictEqual(C.parseHeader(dv).loops, 0);
hdr[4] = 1; hdr[5] = 0;
/* uncompressed video (format 3, written by host/slides.py) is a video too */
dv.setUint16(6, C.FMT_VIDEO_RGB565, true);
assert.strictEqual(C.parseHeader(dv).video, true);
assert.deepStrictEqual([C.imageLength(C.FMT_VIDEO_RGB565, 320, 240), C.imageLength(C.FMT_VIDEO_BC1, 320, 240)],
  [153600, 38400]);

/* Optional cross-check against Python (tools/bc1.py encode) */
if (process.argv[2] === "--bc1") {
  const w = +process.argv[3], h = +process.argv[4];
  const rgb = fs.readFileSync(process.argv[5]), expect = fs.readFileSync(process.argv[6]);
  const bw = +(process.argv[7] || 4), bh = +(process.argv[8] || 4);
  const rgba = new Uint8Array(w * h * 4);
  for (let i = 0; i < w * h; i++) { rgba.set(rgb.subarray(i * 3, i * 3 + 3), i * 4); rgba[i * 4 + 3] = 255; }
  assert.ok(Buffer.from(C.bc1Encode(rgba, w, h, bw, bh)).equals(expect),
    `BC1 ${bw}x${bh} encoding differs from tools/bc1.py`);
  console.log(`cross-check with tools/bc1.py: ${w}x${h} BC1 ${bw}x${bh} identical`);
} else
/* Optional cross-check against Python (tools/gen_image.py to_rgb565_be) */
if (process.argv.length >= 4) {
  const rgb = fs.readFileSync(process.argv[2]);
  const expect = fs.readFileSync(process.argv[3]);
  const n = rgb.length / 3;
  const rgba = new Uint8Array(n * 4);
  for (let i = 0; i < n; i++) { rgba[i * 4] = rgb[i * 3]; rgba[i * 4 + 1] = rgb[i * 3 + 1]; rgba[i * 4 + 2] = rgb[i * 3 + 2]; rgba[i * 4 + 3] = 255; }
  const got = C.rgbaToRgb565BE(rgba, n, 1, false);
  assert.ok(Buffer.from(got).equals(expect), "RGB565 conversion differs from gen_image.py");
  assert.strictEqual(C.crc32(got), C.crc32(new Uint8Array(expect)));
  console.log(`cross-check with gen_image.py: ${n} pixels identical`);
}

console.log("slides-core tests: OK");
