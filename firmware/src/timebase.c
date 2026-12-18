/*
 * timebase.c - free-running SysTick time base (see timebase.h)
 */
#include "timebase.h"

#define STK_CTLR (*(volatile uint32_t *)0xE000F000u)
#define STK_CNTL (*(volatile uint32_t *)0xE000F008u)
#define STK_CNTH (*(volatile uint32_t *)0xE000F00Cu)

static uint32_t ticks_per_us;
static uint32_t ticks_per_ms;

void timebase_init(uint32_t hclk_hz)
{
    ticks_per_us = hclk_hz / 8000000u; /* STCLK=0: SysTick = HCLK/8 */
    ticks_per_ms = hclk_hz / 8000u;
    STK_CTLR = 0;
    STK_CNTL = 0;
    STK_CNTH = 0;
    STK_CTLR = 1u; /* STE=1, up-count, no reload, no interrupt */
}

uint64_t tb_ticks64(void)
{
    uint32_t hi, lo;
    do {
        hi = STK_CNTH;
        lo = STK_CNTL;
    } while (hi != STK_CNTH);
    return ((uint64_t)hi << 32) | lo;
}

uint32_t tb_ticks_per_us(void)
{
    return ticks_per_us;
}

uint32_t tb_elapsed_us(uint32_t start_ticks)
{
    return (uint32_t)(tb_ticks() - start_ticks) / ticks_per_us;
}

void delay_us(uint32_t us)
{
    uint32_t start = tb_ticks();
    uint32_t wait  = us * ticks_per_us;
    while ((uint32_t)(tb_ticks() - start) < wait)
        ;
}

void delay_ms(uint32_t ms)
{
    while (ms--)
        delay_us(1000);
}

uint32_t millis(void)
{
    return (uint32_t)(tb_ticks64() / ticks_per_ms);
}
