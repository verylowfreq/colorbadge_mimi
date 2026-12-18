/*
 * font.h - bitmap fonts made on the PC (tools/gen_font.py) and a small renderer for the
 *          settings menu (menu.c)
 *
 * Fonts: 2 bits per pixel (anti-aliased), only the characters the menu strings use plus
 * printable ASCII, in the code area (.rodata), generated at build time into build/gen/.
 *
 * Drawing: a region of the screen is described as a short list of filled rectangles and
 * text runs (gfx_begin, gfx_rect, gfx_text), then gfx_end() rasterizes it band by band into
 * an SRAM buffer (app_scratch(): the BC1 strip buffer, free while the menu is open) and
 * sends each band to the LCD. Later items are drawn over earlier ones; text is blended
 * into what is already in the band. Main loop only.
 */
#ifndef FONT_H
#define FONT_H

#include <stdint.h>

typedef struct {
    uint16_t offset;  /* first byte of the glyph in font_t.bits                      */
    uint8_t  w, h;    /* ink box (0 x 0 for blanks)                                  */
    int8_t   x, y;    /* ink box position: from the pen, from the top of the line    */
    uint8_t  advance; /* pen step                                                    */
} font_glyph_t;

typedef struct {
    const uint16_t     *cmap;   /* code points, ascending                            */
    const font_glyph_t *glyphs; /* same order                                        */
    const uint8_t      *bits;   /* 2 bpp, row-major, 4 pixels per byte, first = low   */
    uint16_t            count;
    uint8_t             line_h; /* ascent + descent                                  */
    uint8_t             ascent;
} font_t;

extern const font_t font_menu; /* build/gen/menu_font.c */

/* Width in pixels of a UTF-8 string */
int font_text_width(const font_t *f, const char *utf8);

/* ---- region drawing ---- */
#define GFX_MAX_OPS 16 /* drawing steps per region (16 bytes of RAM each) */

/* Starts a region (screen coordinates, clipped to the LCD). */
void gfx_begin(int x, int y, int w, int h);
void gfx_rect(int x, int y, int w, int h, uint16_t color);
/* Text with the top of its line box at y. The string must stay valid until gfx_end(). */
void gfx_text(const font_t *f, int x, int y, const char *utf8, uint16_t color);
/* Rasterizes and sends the region. */
void gfx_end(void);

#endif /* FONT_H */
