/*
 * menu.h - settings menu: SW1 held (MENU_HOLD_MS) opens it (main.c, app.c)
 *
 * Items: brightness, slideshow on/off, flip (180 degrees), product information, close.
 * The title bar shows the battery voltage (battery.c), read again every BATT_REFRESH_MS.
 * SW2 / SW3 move the selection, SW1 (short) changes or opens the item, SW1 held closes the
 * menu from anywhere; MENU_TIMEOUT_MS without a switch closes it too. Settings are not
 * stored: a reset brings back the defaults. Main loop only.
 */
#ifndef MENU_H
#define MENU_H

#include <stdint.h>
#include <stdbool.h>

void menu_open(void);   /* draws the menu over the screen (call through app_open_menu) */
void menu_close(void);  /* the slideshow draws its item again (app_menu_closed)        */
bool menu_active(void);
/* sw1: BTN_EV_* of SW1 (buttons_hold), pressed: BTN_SW2 / BTN_SW3 bits just pressed */
void menu_input(uint8_t sw1, uint8_t pressed);
/* Closes the menu when it timed out, reads the battery voltage again when due. Returns the
 * idle hint (ms until the next of the two). */
uint32_t menu_poll(void);

#endif /* MENU_H */
