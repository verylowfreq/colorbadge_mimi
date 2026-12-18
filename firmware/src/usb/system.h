/*
 * system.h - shim replacing the usb_stack tutorial's common/system.h.
 * The clock is set up by the WCH SDK (SystemInit, 96MHz); the time base lives in src/timebase.c.
 */
#ifndef SYSTEM_H
#define SYSTEM_H

#include <stdint.h>
#include <stdbool.h>
#include "../timebase.h"

static inline uint32_t ticks_now(void) { return tb_ticks(); }

#endif
