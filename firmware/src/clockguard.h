/*
 * clockguard.h - repair the PLL/USB clock configuration if a debugger rewrote it.
 * Background (usb_stack tutorial, chapter 09): when wlink attaches, WCH-LinkE rewrites
 * RCC_CFGR0 (PLLMUL), SYSCLK/USBCLK drift off and USB stops.
 */
#ifndef CLOCKGUARD_H
#define CLOCKGUARD_H

#include <stdint.h>
#include <stdbool.h>

void clockguard_init(void);   /* snapshot the current (correct) configuration */
bool clockguard_poll(void);   /* true if it repaired something                */
uint32_t clockguard_repairs(void);

#endif
