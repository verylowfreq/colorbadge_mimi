/*
 * bc1.c - BC1 (DXT1) block decoder, see bc1.h
 */
#include "bc1.h"

/* floor(n / 3) for 0 <= n <= 191 (171/512 = 0.33398; the error stays below 1/3 there) */
#define DIV3(n) (((n) * 171u) >> 9)

static inline uint32_t swap16(uint32_t v) /* v: 16-bit value */
{
    return ((v & 0xFFu) << 8) | (v >> 8);
}

static inline uint32_t pack565_be(uint32_t r, uint32_t g, uint32_t b)
{
    return swap16((r << 11) | (g << 5) | b);
}

/* The 4-entry palette of a block from its color word (color0 | color1 << 16) */
static inline __attribute__((always_inline)) void palette(uint32_t c, uint16_t pal[4])
{
    uint32_t c0 = c & 0xFFFFu;
    uint32_t c1 = c >> 16;
    uint32_t r0 = c0 >> 11, g0 = (c0 >> 5) & 63u, b0 = c0 & 31u;
    uint32_t r1 = c1 >> 11, g1 = (c1 >> 5) & 63u, b1 = c1 & 31u;

    pal[0] = (uint16_t)swap16(c0);
    pal[1] = (uint16_t)swap16(c1);
    if (c0 > c1) {
        pal[2] = (uint16_t)pack565_be(DIV3(2u * r0 + r1 + 1u), DIV3(2u * g0 + g1 + 1u),
                                      DIV3(2u * b0 + b1 + 1u));
        pal[3] = (uint16_t)pack565_be(DIV3(r0 + 2u * r1 + 1u), DIV3(g0 + 2u * g1 + 1u),
                                      DIV3(b0 + 2u * b1 + 1u));
    } else {
        pal[2] = (uint16_t)pack565_be((r0 + r1 + 1u) >> 1, (g0 + g1 + 1u) >> 1,
                                      (b0 + b1 + 1u) >> 1);
        pal[3] = 0;
    }
}

void BC1_DECODE_ROW(const uint8_t *blocks, uint32_t nblk, uint16_t *dst, uint32_t stride)
{
    const uint32_t *p = (const uint32_t *)blocks;
    uint16_t        pal[4];

    for (; nblk; nblk--, p += 2, dst += 4) {
        uint32_t idx = p[1];

        palette(p[0], pal);

        uint16_t *d = dst;
        for (unsigned y = 0; y < 4; y++, d += stride, idx >>= 8) {
            d[0] = pal[idx & 3u];
            d[1] = pal[(idx >> 2) & 3u];
            d[2] = pal[(idx >> 4) & 3u];
            d[3] = pal[(idx >> 6) & 3u];
        }
    }
}

#ifdef BC1_DECODE_WIDE
/* One row of 8 pixels from 16 index bits */
static inline __attribute__((always_inline)) void row8(uint16_t *d, const uint16_t *pal,
                                                       uint32_t idx)
{
    d[0] = pal[idx & 3u];
    d[1] = pal[(idx >> 2) & 3u];
    d[2] = pal[(idx >> 4) & 3u];
    d[3] = pal[(idx >> 6) & 3u];
    d[4] = pal[(idx >> 8) & 3u];
    d[5] = pal[(idx >> 10) & 3u];
    d[6] = pal[(idx >> 12) & 3u];
    d[7] = pal[(idx >> 14) & 3u];
}

void bc1w_decode_rows(const uint8_t *blocks, uint32_t nblk, uint32_t block_bytes, uint32_t half,
                      uint16_t *dst, uint32_t stride)
{
    const uint32_t *p    = (const uint32_t *)blocks;
    const uint32_t  step = block_bytes / 4u;
    uint16_t        pal[4];

    for (; nblk; nblk--, p += step, dst += 8) {
        uint32_t i01 = p[1u + 2u * half]; /* rows 0-1 of this half */
        uint32_t i23 = p[2u + 2u * half]; /* rows 2-3 */

        palette(p[0], pal);
        row8(dst, pal, i01);
        row8(dst + stride, pal, i01 >> 16);
        row8(dst + 2u * stride, pal, i23);
        row8(dst + 3u * stride, pal, i23 >> 16);
    }
}
#endif
