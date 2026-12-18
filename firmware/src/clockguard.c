/*
 * clockguard.c - see clockguard.h. Same idea as system_clock_guard() in the usb_stack
 * tutorial, but compares against a snapshot taken after SystemInit (96MHz HSI, USB /2)
 * instead of hard-coded values.
 */
#include "clockguard.h"
#include "ch32v20x.h"

#define RCC_USBPRE_2BIT 0x00C00000u /* USBPRE[1:0] (the SDK's RCC_USBPRE covers bit 22 only) */
#define GUARD_MASK      (RCC_SW | RCC_PLLSRC | RCC_PLLXTPRE | RCC_PLLMULL | RCC_USBPRE_2BIT)

static uint32_t cfgr0_ref;
static uint32_t exten_ref;
static uint32_t repairs;

/* main() runs in user mode (SDK startup): use GINTENR (0x800), not mstatus. */
static inline uint32_t irq_off(void)
{
    uint32_t m;
    __asm volatile("csrrci %0, 0x800, 8" : "=r"(m)::"memory");
    return m;
}

static inline void irq_restore(uint32_t m)
{
    if (m & 8u)
        __asm volatile("csrsi 0x800, 8" ::: "memory");
}

void clockguard_init(void)
{
    cfgr0_ref = RCC->CFGR0 & GUARD_MASK;
    exten_ref = EXTEN->EXTEN_CTR & EXTEN_PLL_HSI_PRE;
}

bool clockguard_poll(void)
{
    if ((RCC->CFGR0 & GUARD_MASK) == cfgr0_ref &&
        (EXTEN->EXTEN_CTR & EXTEN_PLL_HSI_PRE) == exten_ref)
        return false;

    uint32_t m = irq_off();
    /* SYSCLK -> HSI, PLL off, restore the settings, PLL on, SYSCLK -> PLL */
    RCC->CFGR0 &= ~RCC_SW;
    while ((RCC->CFGR0 & RCC_SWS) != RCC_SWS_HSI)
        ;
    RCC->CTLR &= ~RCC_PLLON;
    while (RCC->CTLR & RCC_PLLRDY)
        ;
    EXTEN->EXTEN_CTR = (EXTEN->EXTEN_CTR & ~EXTEN_PLL_HSI_PRE) | exten_ref;
    RCC->CFGR0 = (RCC->CFGR0 & ~(GUARD_MASK & ~RCC_SW)) | (cfgr0_ref & ~RCC_SW);
    RCC->CTLR |= RCC_PLLON;
    while (!(RCC->CTLR & RCC_PLLRDY))
        ;
    RCC->CFGR0 = (RCC->CFGR0 & ~RCC_SW) | (cfgr0_ref & RCC_SW);
    while ((RCC->CFGR0 & RCC_SWS) != ((cfgr0_ref & RCC_SW) << 2))
        ;
    repairs++;
    irq_restore(m);
    return true;
}

uint32_t clockguard_repairs(void)
{
    return repairs;
}
