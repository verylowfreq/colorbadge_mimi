/*
 * menu.c - settings menu (see menu.h)
 *
 * Layout: a 240 x 240 frame, centered on wider screens (the sides are black):
 *   y   0..35   title bar, with the battery voltage on the right (read every BATT_REFRESH_MS;
 *                not shown when powered from USB)
 *   y  36..215  MENU_ROWS item rows of 36 px; the list scrolls when there are more items
 *   y 216..239  switch hints
 * The strings below are UTF-8. tools/gen_font.py takes the characters of every string
 * literal in this file into the menu font at build time: new labels need no other change.
 * To add an item, add a row to items[] (and its get / activate functions).
 */
#include <string.h>
#include "menu.h"
#include "config.h"
#include "font.h"
#include "st7789.h"
#include "backlight.h"
#include "buttons.h"
#include "timebase.h"
#include "power.h"
#include "app.h"
#include "version.h"
#include "battery.h"

/* ---- layout ---- */
#define FRAME_W   240
#define FRAME_X   (((int)LCD_W - FRAME_W) / 2)
#define TITLE_H   36
#define ROW_H     36
#define MENU_ROWS 5
#define LIST_Y    TITLE_H
#define HINT_Y    (LIST_Y + MENU_ROWS * ROW_H)
#define HINT_H    ((int)LCD_H - HINT_Y)
#define INFO_H    30 /* product information lines */
#define PAD       12
_Static_assert(LCD_W >= FRAME_W && LCD_H >= HINT_Y + 20, "menu needs at least 240 x 240");

/* ---- colors ---- */
#define C565(r, g, b) ((uint16_t)((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | ((b) >> 3)))
#define COL_BG       C565(0x00, 0x00, 0x00)
#define COL_TITLE_BG C565(0x1E, 0x3C, 0x8C)
#define COL_TITLE_FG C565(0xFF, 0xFF, 0xFF)
#define COL_TEXT     C565(0xE8, 0xE8, 0xE8)
#define COL_DIM      C565(0x98, 0x98, 0x98)
#define COL_SEP      C565(0x30, 0x30, 0x30)
#define COL_SEL_BG   C565(0x2F, 0x80, 0xED)
#define COL_SEL_FG   C565(0xFF, 0xFF, 0xFF)
#define COL_ON       C565(0x60, 0xD8, 0x90)
#define COL_BAR_OFF  C565(0x50, 0x50, 0x50)
#define COL_SEL_OFF  C565(0x90, 0xB8, 0xF0)
#define COL_BATT     C565(0xC8, 0xD4, 0xF0)
#define COL_WARN     C565(0xFF, 0xB0, 0x40)

/* ---- items ---- */
enum { K_PLAIN, K_LEVEL, K_ONOFF, K_PAGE };

typedef struct {
    const char *label;
    uint8_t     kind;
    unsigned  (*get)(void);     /* K_LEVEL: level, K_ONOFF: 0 / 1 */
    void      (*activate)(void);
} menu_item_t;

static void draw_all(void);
static void draw_info(void);

enum { M_CLOSED, M_LIST, M_INFO };
static uint8_t  state = M_CLOSED;
static uint8_t  cur;    /* selected item           */
static uint8_t  top;    /* first item on screen    */
static uint32_t t_last; /* millis() of the last switch */
static const char *bar_title; /* title of the page on screen */
static uint32_t batt_mv;      /* battery voltage shown in the title bar */
static uint32_t t_batt;       /* millis() of its reading */
static bool     batt_usb;     /* powered from USB: no voltage shown */

static unsigned get_brightness(void) { return backlight_level(); }
static void     act_brightness(void) { backlight_next(); }
static unsigned get_slideshow(void)  { return !app_paused(); }
static void     act_slideshow(void)  { app_set_paused(!app_paused()); }
static unsigned get_flip(void)       { return st7789_flipped(); }
static void     act_flip(void)       { st7789_set_flip(!st7789_flipped()); draw_all(); }
static void     act_info(void)       { state = M_INFO; draw_info(); }
static void     act_close(void)      { menu_close(); }

static const menu_item_t items[] = {
    { "明るさ",         K_LEVEL, get_brightness, act_brightness },
    { "スライドショー", K_ONOFF, get_slideshow,  act_slideshow  },
    { "上下反転",       K_ONOFF, get_flip,       act_flip       },
    { "製品情報",       K_PAGE,  0,              act_info       },
    { "閉じる",         K_PLAIN, 0,              act_close      },
};
#define NITEMS (sizeof(items) / sizeof(items[0]))

/* ------------------------------------------------------------------------ */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------ */
static int text_y(int y, int h) /* top of a text line centered in [y, y + h) */
{
    return y + (h - (int)font_menu.line_h) / 2;
}

static char *put_str(char *p, const char *s);
static char *put_uint(char *p, unsigned v);

/* "1.25V" (rounded to 10 mV) */
static void put_volts(char *p, uint32_t mv)
{
    unsigned cv = (unsigned)((mv + 5u) / 10u);
    p    = put_uint(p, cv / 100u);
    *p++ = '.';
    *p++ = (char)('0' + cv / 10u % 10u);
    *p++ = (char)('0' + cv % 10u);
    put_str(p, "V");
}

/* Title bar: the page title in the middle, the battery voltage on the right */
static void draw_bar(const char *title)
{
    char v[12];

    bar_title = title;
    put_volts(v, batt_mv);
    gfx_begin(FRAME_X, 0, FRAME_W, TITLE_H);
    gfx_rect(FRAME_X, 0, FRAME_W, TITLE_H, COL_TITLE_BG);
    gfx_text(&font_menu, FRAME_X + (FRAME_W - font_text_width(&font_menu, title)) / 2,
             text_y(0, TITLE_H), title, COL_TITLE_FG);
    if (!batt_usb)
        gfx_text(&font_menu, FRAME_X + FRAME_W - PAD - font_text_width(&font_menu, v),
                 text_y(0, TITLE_H), v, batt_mv < BATT_LOW_MV ? COL_WARN : COL_BATT);
    gfx_end();
}

static void draw_hint(const char *hint)
{
    gfx_begin(FRAME_X, HINT_Y, FRAME_W, HINT_H);
    gfx_rect(FRAME_X, HINT_Y, FRAME_W, HINT_H, COL_BG);
    gfx_text(&font_menu, FRAME_X + (FRAME_W - font_text_width(&font_menu, hint)) / 2,
             text_y(HINT_Y, HINT_H), hint, COL_DIM);
    gfx_end();
}

/* Row `vis` of the list (0 = top), with the item top + vis or empty */
static void draw_row(unsigned vis)
{
    unsigned i   = top + vis;
    int      y   = LIST_Y + (int)vis * ROW_H;
    int      ty  = text_y(y, ROW_H);
    int      xr  = FRAME_X + FRAME_W - PAD; /* right edge of the value */
    bool     sel = i == cur;
    uint16_t bg  = sel ? COL_SEL_BG : COL_BG;
    uint16_t fg  = sel ? COL_SEL_FG : COL_TEXT;

    gfx_begin(FRAME_X, y, FRAME_W, ROW_H);
    gfx_rect(FRAME_X, y, FRAME_W, ROW_H, bg);
    if (!sel)
        gfx_rect(FRAME_X + PAD, y + ROW_H - 1, FRAME_W - 2 * PAD, 1, COL_SEP);
    if (i < NITEMS) {
        const menu_item_t *it = &items[i];
        gfx_text(&font_menu, FRAME_X + PAD, ty, it->label, fg);

        switch (it->kind) {
        case K_LEVEL: { /* one box per backlight level, filled up to the current one */
            const int box = 14, gap = 4;
            unsigned  n   = backlight_levels(), lv = it->get();
            int       x   = xr - (int)n * box - ((int)n - 1) * gap;
            int       by  = y + (ROW_H - box) / 2;
            for (unsigned k = 0; k < n; k++, x += box + gap) {
                if (k <= lv) {
                    gfx_rect(x, by, box, box, sel ? COL_SEL_FG : COL_ON);
                } else {
                    gfx_rect(x, by, box, box, sel ? COL_SEL_OFF : COL_BAR_OFF);
                    gfx_rect(x + 2, by + 2, box - 4, box - 4, bg);
                }
            }
            break;
        }
        case K_ONOFF: {
            const char *v = it->get() ? "オン" : "オフ";
            uint16_t    c = sel ? COL_SEL_FG : (it->get() ? COL_ON : COL_DIM);
            gfx_text(&font_menu, xr - font_text_width(&font_menu, v), ty, v, c);
            break;
        }
        case K_PAGE: {
            const char *v = "▶";
            gfx_text(&font_menu, xr - font_text_width(&font_menu, v), ty, v,
                     sel ? COL_SEL_FG : COL_DIM);
            break;
        }
        default:
            break;
        }
    }
    gfx_end();
}

static void draw_sides(void) /* black outside the 240 px frame on wider screens */
{
    if (FRAME_X > 0) {
        st7789_fill_rect(0, 0, (uint16_t)FRAME_X, LCD_H, COL_BG);
        st7789_fill_rect((uint16_t)(FRAME_X + FRAME_W), 0,
                         (uint16_t)(LCD_W - FRAME_X - FRAME_W), LCD_H, COL_BG);
    }
}

static void draw_all(void)
{
    draw_sides();
    draw_bar("設定");
    for (unsigned v = 0; v < MENU_ROWS; v++)
        draw_row(v);
    draw_hint("SW1 決定 SW2 ▲ SW3 ▼");
}

/* ---- product information ---- */
static char *put_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    *p = '\0';
    return p;
}

static char *put_uint(char *p, unsigned v)
{
    char     tmp[10];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        *p++ = tmp[--n];
    *p = '\0';
    return p;
}

static void draw_info_line(unsigned n, const char *label, const char *value)
{
    int y  = LIST_Y + (int)n * INFO_H;
    int ty = text_y(y, INFO_H);

    gfx_begin(FRAME_X, y, FRAME_W, INFO_H);
    gfx_rect(FRAME_X, y, FRAME_W, INFO_H, COL_BG);
    gfx_rect(FRAME_X + PAD, y + INFO_H - 1, FRAME_W - 2 * PAD, 1, COL_SEP);
    gfx_text(&font_menu, FRAME_X + PAD, ty, label, COL_DIM);
    gfx_text(&font_menu, FRAME_X + FRAME_W - PAD - font_text_width(&font_menu, value), ty,
             value, COL_TEXT);
    gfx_end();
}

static void draw_info(void)
{
    char buf[32], *p;

    draw_sides();
    draw_bar("製品情報");
    draw_info_line(0, "製品", PRODUCT_NAME);
    draw_info_line(1, "ファーム", FW_VERSION);
    version_build_date(buf);
    draw_info_line(2, "ビルド", buf);
    draw_info_line(3, "基板", HW_VERSION);
    p = put_str(buf, LCD_CONTROLLER == LCD_ILI9341 ? "ILI9341 " : "ST7789 ");
    p = put_uint(p, LCD_W);
    p = put_str(p, "x");
    put_uint(p, LCD_H);
    draw_info_line(4, "画面", buf);
    if (app_flash_ok()) {
        p = put_str(buf, FLASH_NAME " ");
        p = put_uint(p, app_item_count());
        put_str(p, "個");
    } else {
        put_str(buf, "なし");
    }
    draw_info_line(5, "Flash", buf);
    /* the rest of the list area */
    int y = LIST_Y + 6 * INFO_H;
    if (y < HINT_Y) {
        gfx_begin(FRAME_X, y, FRAME_W, HINT_Y - y);
        gfx_rect(FRAME_X, y, FRAME_W, HINT_Y - y, COL_BG);
        gfx_end();
    }
    draw_hint("どのスイッチでも戻る");
}

/* ------------------------------------------------------------------------ */
/* Control                                                                   */
/* ------------------------------------------------------------------------ */
void menu_open(void)
{
    state   = M_LIST;
    cur     = 0;
    top     = 0;
    t_last  = millis();
    batt_usb = battery_on_usb();
    batt_mv  = batt_usb ? 0 : battery_read_mv();
    t_batt   = millis();
    draw_all();
}

void menu_close(void)
{
    if (state == M_CLOSED)
        return;
    state = M_CLOSED;
    buttons_chord_cancel(); /* SW2 / SW3 still down: no previous / next on release */
    app_menu_closed();
}

bool menu_active(void)
{
    return state != M_CLOSED;
}

/* Moves the selection by dir (+1 / -1, wrapping), scrolling the list when needed */
static void move(int dir)
{
    unsigned old = cur, old_top = top;

    cur = (uint8_t)((cur + NITEMS + (unsigned)dir) % NITEMS);
    if (cur < top)
        top = cur;
    else if (cur >= top + MENU_ROWS)
        top = (uint8_t)(cur - MENU_ROWS + 1u);

    if (top != old_top) {
        for (unsigned v = 0; v < MENU_ROWS; v++)
            draw_row(v);
    } else {
        draw_row(old - top);
        draw_row(cur - top);
    }
}

void menu_input(uint8_t sw1, uint8_t pressed)
{
    pressed &= BTN_SW2 | BTN_SW3;
    if (state == M_CLOSED || (sw1 == BTN_EV_NONE && !pressed))
        return;
    t_last = millis();

    if (sw1 == BTN_EV_LONG) {
        menu_close();
        return;
    }
    if (state == M_INFO) { /* any switch: back to the list */
        state = M_LIST;
        draw_all();
        return;
    }
    if (pressed & BTN_SW2)
        move(-1);
    else if (pressed & BTN_SW3)
        move(1);
    if (sw1 == BTN_EV_SHORT) {
        items[cur].activate();
        if (state == M_LIST)
            draw_row(cur - top); /* the new value */
    }
}

uint32_t menu_poll(void)
{
    if (state == M_CLOSED)
        return IDLE_FOREVER;
    uint32_t now  = millis();
    uint32_t idle = (uint32_t)(now - t_last);
    if (idle >= MENU_TIMEOUT_MS) {
        menu_close();
        return 0;
    }
    if ((uint32_t)(now - t_batt) >= BATT_REFRESH_MS) {
        bool     usb    = battery_on_usb();
        uint32_t mv     = usb ? 0 : battery_read_mv();
        bool     redraw = usb != batt_usb ||
                          (!usb && ((mv + 5u) / 10u != (batt_mv + 5u) / 10u ||
                                    (mv < BATT_LOW_MV) != (batt_mv < BATT_LOW_MV)));
        batt_usb = usb;
        batt_mv  = mv;
        t_batt   = now;
        if (redraw)
            draw_bar(bar_title); /* only when the shown text or its color changes */
    }
    uint32_t to_timeout = MENU_TIMEOUT_MS - idle;
    uint32_t to_batt    = BATT_REFRESH_MS - (uint32_t)(now - t_batt);
    return to_batt < to_timeout ? to_batt : to_timeout;
}
