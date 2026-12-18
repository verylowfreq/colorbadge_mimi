/*
 * buttons.h - push switches SW1..SW3 (PA0..PA2). Polarity is BTN_ACTIVE_LOW in config.h.
 * SW1 switches the backlight brightness, held it opens the settings menu; SW2 / SW3 step
 * back / forward through the items, both together pause / resume the slideshow (main.c,
 * app.c, menu.c). Their state is also reported over USB (GET_INPUT); during the live
 * display they act only through that.
 */
#ifndef BUTTONS_H
#define BUTTONS_H

#include <stdint.h>

#define BTN_SW1 0x01u
#define BTN_SW2 0x02u
#define BTN_SW3 0x04u

void    buttons_init(void);
uint8_t buttons_read(void); /* raw state, BTN_SWn bits set while pressed */
/* Debounced (BTN_DEBOUNCE_MS): BTN_SWn bits of switches pressed since the last call.
 * Call it often from the main loop. */
uint8_t buttons_poll(void);
/* Debounced state as of the last buttons_poll(): BTN_SWn bits set while pressed */
uint8_t buttons_held(void);
/* Press-and-release of switches in `mask`, told apart by what was held: returns the
 * BTN_SWn bits of `mask` held at any time during a press that has just ended (all of
 * `mask` released again), else 0. SW2+SW3 together then differ from SW2 or SW3 alone,
 * however unevenly they go down. One caller (one mask). Call after buttons_poll(). */
uint8_t buttons_chord(uint8_t mask);
/* The press of the buttons_chord() switches in progress gives nothing when it ends */
void    buttons_chord_cancel(void);

/* Short / long press of one switch (one BTN_SWn bit), for one caller per switch.
 * BTN_EV_LONG: held for long_ms (once, while still held; its release gives nothing).
 * BTN_EV_SHORT: released before long_ms. Call after buttons_poll(). */
#define BTN_EV_NONE  0u
#define BTN_EV_SHORT 1u
#define BTN_EV_LONG  2u
uint8_t buttons_hold(uint8_t btn, uint32_t long_ms);

#endif
