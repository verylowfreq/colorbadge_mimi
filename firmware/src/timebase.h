/*
 * timebase.h - single time base on the free-running SysTick (HCLK/8, up-count, no IRQ).
 * SDK-independent header (also used by the USB code).
 *
 * Do not call the SDK's Delay_Ms/Delay_Us: they reprogram and stop SysTick.
 */
#ifndef TIMEBASE_H
#define TIMEBASE_H

#include <stdint.h>

void     timebase_init(uint32_t hclk_hz);
uint64_t tb_ticks64(void);
uint32_t tb_ticks_per_us(void);
uint32_t tb_elapsed_us(uint32_t start_ticks);

/* Low 32 bits of the SysTick counter (wraps every ~357s at 12MHz) */
static inline uint32_t tb_ticks(void) { return *(volatile uint32_t *)0xE000F008u; }

void     delay_us(uint32_t us);
void     delay_ms(uint32_t ms);
uint32_t millis(void);   /* ms since timebase_init (wraps after ~49 days) */

#endif
