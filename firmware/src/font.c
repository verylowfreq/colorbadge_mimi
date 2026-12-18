/*
 * font.c - bitmap font lookup and band-wise region drawing (see font.h)
 */
#include <stdbool.h>
#include <string.h>
#include "font.h"
#include "config.h"
#include "st7789.h"
#include "app.h"

/* ------------------------------------------------------------------------ */
/* Glyphs                                                                    */
/* ------------------------------------------------------------------------ */

/* Next code point of a UTF-8 string (BMP only; malformed bytes give '?'). */
static uint32_t utf8_next(const char **ps)
{
    const uint8_t *s = (const uint8_t *)*ps;
    uint32_t       c = *s++;
    unsigned       more;

    if (c < 0x80u)
        more = 0;
    else if (c >= 0xC0u && c < 0xE0u)
        c &= 0x1Fu, more = 1;
    else if (c >= 0xE0u && c < 0xF0u)
        c &= 0x0Fu, more = 2;
    else
        c = '?', more = 0; /* stray continuation byte or a 4-byte sequence lead */
    while (more--) {
        if ((*s & 0xC0u) != 0x80u) { /* truncated (also stops at the terminating NUL) */
            c = '?';
            break;
        }
        c = (c << 6) | (*s++ & 0x3Fu);
    }
    *ps = (const char *)s;
    return c;
}

static const font_glyph_t *glyph_of(const font_t *f, uint32_t cp)
{
    unsigned lo = 0, hi = f->count;

    while (lo < hi) {
        unsigned mid = (lo + hi) / 2u;
        if (f->cmap[mid] < cp)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (lo < f->count && f->cmap[lo] == cp)
        return &f->glyphs[lo];
    return cp == '?' ? &f->glyphs[0] : glyph_of(f, '?');
}

int font_text_width(const font_t *f, const char *s)
{
    int w = 0;
    while (*s)
        w += glyph_of(f, utf8_next(&s))->advance;
    return w;
}

/* ------------------------------------------------------------------------ */
/* Region drawing                                                            */
/* ------------------------------------------------------------------------ */
enum { OP_RECT, OP_TEXT };

typedef struct {
    uint8_t  kind;
    uint16_t color;
    int16_t  x, y;
    union {
        struct { int16_t w, h; } r;
        struct { const font_t *f; const char *s; } t;
    } u;
} op_t;

static op_t     ops[GFX_MAX_OPS];
static unsigned nops;
static int      rx, ry, rw, rh; /* region, clipped to the screen */

static inline uint16_t swap16(uint16_t v)
{
    return (uint16_t)((v << 8) | (v >> 8));
}

void gfx_begin(int x, int y, int w, int h)
{
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > (int)LCD_W) w = (int)LCD_W - x;
    if (y + h > (int)LCD_H) h = (int)LCD_H - y;
    rx = x, ry = y, rw = w > 0 ? w : 0, rh = h > 0 ? h : 0;
    nops = 0;
}

static op_t *new_op(uint8_t kind, int x, int y, uint16_t color)
{
    if (nops >= GFX_MAX_OPS)
        return 0; /* dropped: raise GFX_MAX_OPS */
    op_t *o  = &ops[nops++];
    o->kind  = kind;
    o->x     = (int16_t)x;
    o->y     = (int16_t)y;
    o->color = color;
    return o;
}

void gfx_rect(int x, int y, int w, int h, uint16_t color)
{
    op_t *o = new_op(OP_RECT, x, y, color);
    if (o) {
        o->u.r.w = (int16_t)w;
        o->u.r.h = (int16_t)h;
    }
}

void gfx_text(const font_t *f, int x, int y, const char *s, uint16_t color)
{
    op_t *o = new_op(OP_TEXT, x, y, color);
    if (o) {
        o->u.t.f = f;
        o->u.t.s = s;
    }
}

/* fg over bg with coverage a/3 (RGB565, native order) */
static uint16_t mix(uint16_t bg, uint16_t fg, unsigned a)
{
    int r  = (int)(bg >> 11),         fr = (int)(fg >> 11);
    int g  = (int)((bg >> 5) & 0x3Fu), fgc = (int)((fg >> 5) & 0x3Fu);
    int b  = (int)(bg & 0x1Fu),        fb = (int)(fg & 0x1Fu);
    r += (fr - r) * (int)a / 3;
    g += (fgc - g) * (int)a / 3;
    b += (fb - b) * (int)a / 3;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* The band: rows [by, by + bh) of the region, pixels in LCD (big-endian) byte order */
typedef struct {
    uint16_t *px;
    int       by, bh;
} band_t;

static void band_rect(const band_t *b, const op_t *o)
{
    int x0 = o->x > rx ? o->x : rx;
    int x1 = o->x + o->u.r.w < rx + rw ? o->x + o->u.r.w : rx + rw;
    int y0 = o->y > b->by ? o->y : b->by;
    int y1 = o->y + o->u.r.h < b->by + b->bh ? o->y + o->u.r.h : b->by + b->bh;
    uint16_t c = swap16(o->color);

    for (int y = y0; y < y1; y++) {
        uint16_t *p = b->px + (y - b->by) * rw + (x0 - rx);
        for (int x = x0; x < x1; x++)
            *p++ = c;
    }
}

static void band_text(const band_t *b, const op_t *o)
{
    const font_t *f   = o->u.t.f;
    const char   *s   = o->u.t.s;
    int           pen = o->x;
    uint16_t      pal_bg = 0, pal[4] = { 0 };
    bool          pal_ok = false;

    while (*s) {
        const font_glyph_t *g = glyph_of(f, utf8_next(&s));
        int gx = pen + g->x, gy = o->y + g->y;
        pen += g->advance;

        int r0 = b->by - gy > 0 ? b->by - gy : 0;
        int r1 = b->by + b->bh - gy < g->h ? b->by + b->bh - gy : g->h;
        int c0 = rx - gx > 0 ? rx - gx : 0;
        int c1 = rx + rw - gx < g->w ? rx + rw - gx : g->w;
        if (r0 >= r1 || c0 >= c1)
            continue;

        const uint8_t *bits = f->bits + g->offset;
        for (int r = r0; r < r1; r++) {
            uint16_t *p   = b->px + (gy + r - b->by) * rw + (gx + c0 - rx);
            unsigned  idx = (unsigned)(r * g->w + c0);
            for (int c = c0; c < c1; c++, idx++, p++) {
                unsigned a = (bits[idx >> 2] >> ((idx & 3u) * 2u)) & 3u;
                if (!a)
                    continue;
                uint16_t bg = swap16(*p);
                if (!pal_ok || bg != pal_bg) { /* the background rarely changes */
                    pal_bg = bg;
                    pal[1] = mix(bg, o->color, 1);
                    pal[2] = mix(bg, o->color, 2);
                    pal[3] = o->color;
                    pal_ok = true;
                }
                *p = swap16(pal[a]);
            }
        }
    }
}

void gfx_end(void)
{
    if (!rw || !rh)
        return;

    uint32_t cap;
    band_t   b;
    b.px     = app_scratch(&cap);
    int rows = (int)(cap / ((uint32_t)rw * 2u));
    if (rows > rh)
        rows = rh;

    st7789_begin_write((uint16_t)rx, (uint16_t)ry, (uint16_t)rw, (uint16_t)rh);
    for (b.by = ry; b.by < ry + rh; b.by += rows) {
        b.bh = ry + rh - b.by < rows ? ry + rh - b.by : rows;
        memset(b.px, 0, (size_t)rw * (size_t)b.bh * 2u);
        for (unsigned i = 0; i < nops; i++) {
            if (ops[i].kind == OP_RECT)
                band_rect(&b, &ops[i]);
            else
                band_text(&b, &ops[i]);
        }
        st7789_write_pixels((const uint8_t *)b.px, (uint32_t)rw * (uint32_t)b.bh * 2u);
    }
    st7789_end_write();
    nops = 0;
}
