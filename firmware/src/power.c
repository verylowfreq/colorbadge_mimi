/*
 * power.c - power saving (switches in config.h)
 *
 * IDLE_SLEEP: the main loop executes WFI (Sleep mode: CPU clock stopped, peripherals, DMA,
 *   USB and SysTick keep running) while nothing is due and the USB bus is suspended, i.e.
 *   when running standalone. With a host on the bus the CPU stays awake: with WFI on, the
 *   device was not recognized on the bus (hardware test, 2026-11-29). TIM3 interrupts every IDLE_TICK_MS
 *   as the wake-up tick, so a sleep never lasts longer than one tick: a wake-up can't be
 *   "missed" (if an interrupt lands between the decision and WFI, the next tick ends the
 *   sleep) and the buttons keep being polled. The USB interrupt also wakes the CPU.
 *   WCH's EVT PWR/Sleep_Mode example calls __WFI() from main() with the same startup
 *   (main in user mode), which this relies on.
 * FLASH_DPD: the external flash goes into Deep Power-Down (B9h) when the pause is at least
 *   FLASH_DPD_MIN_MS (still images, built-in image), not between video frames. The next
 *   flash command wakes it (extflash.c).
 * UNUSED_PINS_ANALOG: unconnected pins become analog inputs (no floating digital inputs).
 * POWER_PROBE: PD0/PD1 (OSC_IN/OSC_OUT remapped to GPIO; the HSE is not used) as probes.
 */
#include "power.h"
#include "extflash.h"
#include "usb/usbapp.h"

void TIM3_IRQHandler(void) __attribute__((interrupt));
void TIM3_IRQHandler(void)
{
    TIM3->INTFR = (uint16_t)~TIM_UIF; /* the wake-up is all it is for */
}

#if UNUSED_PINS_ANALOG
static void pins_analog(GPIO_TypeDef *g, uint16_t mask)
{
    for (unsigned n = 0; n < 16; n++) {
        if (!(mask & (1u << n)))
            continue;
        volatile uint32_t *r  = n < 8 ? &g->CFGLR : &g->CFGHR;
        unsigned           sh = (n & 7u) * 4u;
        *r &= ~(0xFu << sh); /* CNF=00 MODE=00: analog input */
    }
}
#endif

void power_init(void)
{
#if UNUSED_PINS_ANALOG
    /* Hardware V2: PA15, PB2..PB15 and port C are not connected (PA13/PA14 = SWD).
     * PA4 (battery voltage) and PA10 (VBUS sense) are set by battery_init(). */
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_GPIOC,
                           ENABLE);
    pins_analog(GPIOA, GPIO_Pin_15);
    pins_analog(GPIOB, (uint16_t)~(GPIO_Pin_0 | GPIO_Pin_1));
    pins_analog(GPIOC, 0xFFFFu);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOC, DISABLE);
#endif

#if POWER_PROBE
    GPIO_InitTypeDef gpio = {0};
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO | RCC_APB2Periph_GPIOD, ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_PD01, ENABLE); /* OSC_IN/OSC_OUT -> PD0/PD1 */
    PROBE_GPIO->BCR = PROBE_AWAKE_PIN | PROBE_DRAW_PIN;
    gpio.GPIO_Pin   = PROBE_AWAKE_PIN | PROBE_DRAW_PIN;
    gpio.GPIO_Mode  = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(PROBE_GPIO, &gpio);
    probe_awake(1);
#endif

#if IDLE_SLEEP
    RCC_ClocksTypeDef c;
    RCC_GetClocksFreq(&c);
    uint32_t tim_clk = c.PCLK1_Frequency == c.HCLK_Frequency ? c.PCLK1_Frequency
                                                             : c.PCLK1_Frequency * 2u;
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM3, ENABLE);
    TIM3->CTLR1     = 0;
    TIM3->PSC       = (uint16_t)(tim_clk / 10000u - 1u);      /* 10kHz count */
    TIM3->ATRLR     = (uint16_t)(IDLE_TICK_MS * 10u - 1u);
    TIM3->SWEVGR    = TIM_UG;
    TIM3->INTFR     = 0;
    TIM3->DMAINTENR = TIM_UIE;
    NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->CTLR1     = TIM_CEN;
#endif
}

void power_idle(uint32_t idle_ms)
{
#if FLASH_DPD
    if (idle_ms >= FLASH_DPD_MIN_MS)
        extflash_sleep();
#endif
#if IDLE_SLEEP
    /* The next tick comes within IDLE_TICK_MS, so sleeping never passes the deadline */
    if (idle_ms < IDLE_TICK_MS || usbapp_has_cmd() || !usbapp_bus_suspended())
        return;
    probe_awake(0);
    __WFI();
    probe_awake(1);
#else
    (void)idle_ms;
#endif
}
