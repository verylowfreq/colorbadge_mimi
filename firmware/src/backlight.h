/*
 * backlight.h - LCD backlight (BLK, PA3) dimmed by PWM on TIM2_CH4.
 * The brightness levels are BL_LEVELS_PERMILLE in config.h (level n = entry n);
 * BL_START_LEVEL is the one used at start-up.
 */
#ifndef BACKLIGHT_H
#define BACKLIGHT_H

#include <stdint.h>

void     backlight_init(void);           /* PWM running, backlight off (duty 0)         */
void     backlight_set(unsigned level);  /* 0 .. backlight_levels() - 1                 */
void     backlight_next(void);           /* next level, wraps around to level 0         */
unsigned backlight_level(void);
unsigned backlight_levels(void);

#endif
