/*
 * app.h - main-loop application: USB write sessions, slideshow, fallback display
 */
#ifndef APP_H
#define APP_H

#include <stdint.h>
#include <stdbool.h>

void app_init(bool flash_ok, uint32_t jedec);
/* Call continuously from the main loop. Returns the time in ms until the display next needs
 * attention (0 = call again right away, IDLE_FOREVER = nothing scheduled): the idle hint
 * for power_idle(). */
uint32_t app_poll(void);
/* SW2 / SW3: show the previous (dir < 0) or next item. It stays SLIDESHOW_MANUAL_MS (a video
 * repeats until then and ends its pass), then the slideshow goes on at the usual interval. */
void app_step(int dir);
/* SW2 + SW3: stop the slideshow (the item stays, a video repeats) or start it again */
void app_toggle_pause(void);
/* Slideshow stopped (SW2 + SW3, or the settings menu): the item on screen stays */
bool app_paused(void);
void app_set_paused(bool on);

/* Settings menu (menu.c). SW1 held: opens the menu unless a write session runs. */
bool app_open_menu(void);
/* Called by menu_close(): the item on screen is drawn again */
void app_menu_closed(void);
/* SRAM buffer the menu may draw in while it is open (the BC1 strips; 4-byte aligned) */
uint16_t *app_scratch(uint32_t *bytes);
bool      app_flash_ok(void);
/* Live display (LIVE_FRAME over USB): the switches act only through GET_INPUT meanwhile */
bool      app_live(void);
unsigned  app_item_count(void); /* items stored in the external flash */

#endif
