#!/usr/bin/env python3
"""BC1 (DXT1) encoder / decoder for the slideshow, also with 8x4 and 8x8 blocks.

  encode(rgb, bw=4, bh=4)        uint8 (H, W, 3), H and W multiples of the block size
                                 -> bytes (H*W/2 for 4x4, H*W*3/8 for 8x4, H*W*5/16 for 8x8)
  decode(data, w, h, bw=4, bh=4) -> uint16 (h, w) RGB565 values, bit-exact with src/codec/bc1.c
  to_rgb565_be(v)                uint16 RGB565 array -> big-endian bytes (what the LCD receives)
  BLOCKS                         (bw, bh) of the block shapes the firmware decodes

Block format and decoder rounding: src/codec/bc1.h. A larger block has the same two colors
and palette and one 2-bit index per pixel. The encoder uses integer arithmetic only, so
web/slides-core.js (bc1Encode) produces exactly the same bytes:

  1. Endpoints: per channel min/max, inset by (max-min)>>4. The channel with the largest
     variance is the reference; another channel's endpoints are swapped when its
     covariance with the reference is negative (picks the box diagonal).
  2. Quantize to 5/6/5 bits with rounding, order so that color0 > color1 (4-color mode).
  3. Indices: nearest palette entry (squared error on the 8-bit expansion of the colors the
     decoder produces; ties -> lower index).
  4. One least-squares refinement of the endpoints for those indices; kept if the block's
     error gets smaller.
Dithering is not applied (the source is the 8-bit image).
"""
import numpy as np

BLOCKS = ((4, 4), (8, 4), (8, 8))
L565 = np.array([31, 63, 31], dtype=np.int64)
ALPHA = np.array([3, 0, 2, 1], dtype=np.int64)  # weight of color0 (x3) for index 0..3


def _split(c):
    return c >> 11, (c >> 5) & 63, c & 31


def _div3(n):
    return (n * 171) >> 9  # floor(n/3) for 0 <= n <= 191


def _palette565(c0, c1):
    """Decoder palette as RGB565 channel triples: (N, 4, 3) int64"""
    r0, g0, b0 = _split(c0)
    r1, g1, b1 = _split(c1)
    four = c0 > c1
    ch0 = np.stack([r0, g0, b0], -1)
    ch1 = np.stack([r1, g1, b1], -1)
    p2 = np.where(four[:, None], _div3(2 * ch0 + ch1 + 1), (ch0 + ch1 + 1) >> 1)
    p3 = np.where(four[:, None], _div3(ch0 + 2 * ch1 + 1), 0)
    return np.stack([ch0, ch1, p2, p3], 1)


def _expand(p):
    """5/6/5-bit channels (..., 3) -> 8-bit"""
    out = p.copy()
    out[..., 0] = (p[..., 0] << 3) | (p[..., 0] >> 2)
    out[..., 1] = (p[..., 1] << 2) | (p[..., 1] >> 4)
    out[..., 2] = (p[..., 2] << 3) | (p[..., 2] >> 2)
    return out


def _pack(q):
    return (q[:, 0] << 11) | (q[:, 1] << 5) | q[:, 2]


def _order(c0, c1):
    return np.maximum(c0, c1), np.minimum(c0, c1)


def _assign(px, c0, c1):
    pal = _expand(_palette565(c0, c1))                          # (N, 4, 3)
    d = ((px[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)  # (N, pixels, 4)
    idx = d.argmin(-1)                                          # first minimum
    err = np.take_along_axis(d, idx[..., None], -1)[..., 0].sum(-1)
    return idx, err


def _check_shape(bw, bh):
    assert (bw, bh) in BLOCKS, "block %dx%d not supported" % (bw, bh)


def encode(rgb, bw=4, bh=4):
    _check_shape(bw, bh)
    rgb = np.asarray(rgb, dtype=np.uint8)
    h, w = rgb.shape[:2]
    assert h % bh == 0 and w % bw == 0, "size must be a multiple of %dx%d" % (bw, bh)
    npx = bw * bh
    px = (rgb[..., :3].reshape(h // bh, bh, w // bw, bw, 3).transpose(0, 2, 1, 3, 4)
          .reshape(-1, npx, 3).astype(np.int64))  # pixel (x, y) of a block at bw*y + x
    n = px.shape[0]

    # 1. endpoints from the (inset) bounding box diagonal
    mn, mx = px.min(1), px.max(1)
    inset = (mx - mn) >> 4
    lo, hi = mn + inset, mx - inset
    s = px.sum(1)
    cov = npx * np.einsum("nia,nib->nab", px, px) - s[:, :, None] * s[:, None, :]
    k = np.argmax(np.stack([cov[:, 0, 0], cov[:, 1, 1], cov[:, 2, 2]], -1), -1)
    ck = cov[np.arange(n), k, :]
    a = np.where(ck >= 0, hi, lo)
    b = np.where(ck >= 0, lo, hi)

    # 2. quantize with rounding, color0 > color1
    c0, c1 = _order(_pack((a * L565 + 127) // 255), _pack((b * L565 + 127) // 255))

    # 3. indices
    idx, err = _assign(px, c0, c1)

    # 4. least-squares refinement (8-bit domain, weights x3)
    al = ALPHA[idx]
    be = 3 - al
    A = (al * al).sum(-1)
    B = (al * be).sum(-1)
    Cc = (be * be).sum(-1)
    det = A * Cc - B * B
    X = (al[..., None] * px).sum(1)
    Y = (be[..., None] * px).sum(1)
    num0 = 3 * (X * Cc[:, None] - Y * B[:, None])
    num1 = 3 * (Y * A[:, None] - X * B[:, None])
    dd = np.where(det > 0, det, 1)[:, None]

    def quant(num):
        q = (2 * num * L565 + 255 * dd) // (2 * 255 * dd)
        return np.clip(q, 0, L565)

    r0, r1 = _order(_pack(quant(num0)), _pack(quant(num1)))
    idx2, err2 = _assign(px, r0, r1)
    take = (det > 0) & (c0 > c1) & (err2 < err)
    c0 = np.where(take, r0, c0)
    c1 = np.where(take, r1, c1)
    idx = np.where(take[:, None], idx2, idx)

    # one 32-bit word per 16 pixels: pixel i at bit 2*(i % 16) of word i // 16
    words = (idx.reshape(n, npx // 16, 16) << (2 * np.arange(16))).sum(-1)
    out = np.zeros((n, 1 + npx // 16), dtype="<u4")
    out[:, 0] = (c0 | (c1 << 16)).astype(np.uint32)
    out[:, 1:] = words.astype(np.uint32)
    return out.tobytes()


def decode(data, w, h, bw=4, bh=4):
    """Bit-exact model of src/codec/bc1.c. Returns uint16 RGB565 (h, w)."""
    _check_shape(bw, bh)
    nw = 1 + bw * bh // 16
    blk = np.frombuffer(data, dtype="<u4").reshape(-1, nw).astype(np.int64)
    c0 = blk[:, 0] & 0xFFFF
    c1 = blk[:, 0] >> 16
    p = _palette565(c0, c1)
    pal = (p[..., 0] << 11) | (p[..., 1] << 5) | p[..., 2]  # (N, 4)
    out = np.zeros((h // bh, bh, w // bw, bw), dtype=np.uint16)
    for y in range(bh):
        for x in range(bw):
            i = bw * y + x
            sel = (blk[:, 1 + i // 16] >> (2 * (i % 16))) & 3
            out[:, y, :, x] = np.take_along_axis(pal, sel[:, None], -1)[:, 0].reshape(h // bh, w // bw)
    return out.reshape(h, w)


def to_rgb565_be(v):
    return np.asarray(v, dtype=np.uint16).astype(">u2").tobytes()


def to_rgb888(v):
    """uint16 RGB565 (h, w) -> uint8 (h, w, 3) as the panel shows it"""
    v = np.asarray(v, dtype=np.int64)
    p = np.stack([v >> 11, (v >> 5) & 63, v & 31], -1)
    return _expand(p).astype(np.uint8)
