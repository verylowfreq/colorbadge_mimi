/*
 * bc1.h - BC1 (DXT1) block decoder to RGB565 big-endian (ST7789 byte order)
 *
 * A BC1 image is a raster of 4x4-pixel blocks, 8 bytes each (4 bpp, 1/4 of RGB565):
 *   bytes 0-1: color0 (RGB565, little-endian)
 *   bytes 2-3: color1 (RGB565, little-endian)
 *   bytes 4-7: 16 x 2-bit indices, little-endian, pixel (x,y) at bit 2*(4*y+x)
 *   color0 >  color1: palette {c0, c1, (2*c0+c1)/3, (c0+2*c1)/3}
 *   color0 <= color1: palette {c0, c1, (c0+c1)/2, black}
 * Interpolation is done per channel in the 5/6/5-bit domain with rounding;
 * tools/bc1.py has a bit-exact reference.
 *
 * Variants with larger blocks (SLD_FMT_BC1_8X4 / SLD_FMT_BC1_8X8): the same two colors and
 * palette for a block of 8x4 or 8x8 pixels, then one 2-bit index per pixel:
 *   bytes 0-3: color0, color1 as above
 *   bytes 4-  : bw*bh 2-bit indices, little-endian, pixel (x,y) at bit 2*(8*y+x), i.e. one
 *               32-bit word per two pixel rows (8x4: 12 bytes, 3 bpp; 8x8: 20 bytes, 2.5 bpp)
 * Blocks are stored row-major like BC1; every block is a multiple of 4 bytes.
 */
#ifndef BC1_H
#define BC1_H

#include <stdint.h>

#ifndef BC1_DECODE_ROW
#define BC1_DECODE_ROW bc1_decode_row
#define BC1_DECODE_WIDE 1 /* the default build also has bc1w_decode_rows (not the bench copy) */
#endif

/* Decode nblk horizontally adjacent blocks (one block row = 4 pixel rows).
 * blocks: nblk * 8 bytes, 4-byte aligned.
 * dst   : top-left pixel of the block row; 4 rows of nblk*4 pixels, stride in pixels.
 *         Pixels are written as RGB565 big-endian (byte 0 = RRRRRGGG). */
void BC1_DECODE_ROW(const uint8_t *blocks, uint32_t nblk, uint16_t *dst, uint32_t stride);

#ifdef BC1_DECODE_WIDE
/* 8-pixel-wide blocks: decode 4 pixel rows of nblk horizontally adjacent blocks.
 * blocks     : nblk * block_bytes bytes, 4-byte aligned
 * block_bytes: 12 (8x4) or 20 (8x8)
 * half       : 0 = block rows 0-3, 1 = rows 4-7 (8x8 only)
 * dst        : 4 rows of nblk*8 pixels, stride in pixels, RGB565 big-endian */
void bc1w_decode_rows(const uint8_t *blocks, uint32_t nblk, uint32_t block_bytes, uint32_t half,
                      uint16_t *dst, uint32_t stride);
#endif

#endif /* BC1_H */
