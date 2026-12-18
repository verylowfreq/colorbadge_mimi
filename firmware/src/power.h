/*
 * power.h - power saving: idle sleep (WFI with a TIM3 wake-up tick), external flash deep
 * power-down while idle, unused pins as analog inputs, and the measurement probes
 * (PD0 = CPU awake, PD1 = drawing) for a power analyzer's logic inputs.
 * Each part has its own switch in config.h.
 */
#ifndef POWER_H
#define POWER_H

#include <stdint.h>
#include "config.h"

#define IDLE_FOREVER 0xFFFFFFFFu /* idle hint: nothing scheduled */

void power_init(void);             /* pins, probes, wake-up tick. Early in main().    */
/* Main loop: `idle_ms` = time until something is due (0 = busy). Sleeps at most one
 * wake-up tick (IDLE_TICK_MS) and only when that cannot overshoot the deadline; puts the
 * external flash into deep power-down first when the pause is long. */
void power_idle(uint32_t idle_ms);

#if POWER_PROBE
static inline void probe_awake(int on)
{
    if (on) PROBE_GPIO->BSHR = PROBE_AWAKE_PIN; else PROBE_GPIO->BCR = PROBE_AWAKE_PIN;
}
static inline void probe_draw(int on)
{
    if (on) PROBE_GPIO->BSHR = PROBE_DRAW_PIN; else PROBE_GPIO->BCR = PROBE_DRAW_PIN;
}
#else
static inline void probe_awake(int on) { (void)on; }
static inline void probe_draw(int on) { (void)on; }
#endif

#endif
