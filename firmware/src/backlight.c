/*
 * backlight.c - LCD backlight PWM: PA3 = TIM2_CH4 (default mapping, no remap).
 *
 * PWM mode 1, active high (BLK high = backlight on, as the module expects). TIM2 sits on
 * APB1; with APB1 divided (96MHz HSI: PCLK1 = 48MHz) the timer runs at 2 x PCLK1.
 * Registers are written directly (the SDK timer driver is not linked).
 */
#include "backlight.h"
#include "config.h"

static const uint16_t levels[] = BL_LEVELS_PERMILLE;
#define NLEVELS (sizeof(levels) / sizeof(levels[0]))
_Static_assert(NLEVELS >= 1, "BL_LEVELS_PERMILLE needs at least one level");
_Static_assert(LCD_BLK_PIN == GPIO_Pin_3, "TIM2_CH4 is on PA3 (default mapping)");

static unsigned cur;
static uint32_t period; /* timer counts per PWM period (ATRLR + 1) */

static uint32_t tim2_clock(void)
{
    RCC_ClocksTypeDef c;
    RCC_GetClocksFreq(&c);
    return c.PCLK1_Frequency == c.HCLK_Frequency ? c.PCLK1_Frequency : c.PCLK1_Frequency * 2u;
}

static void set_duty(uint32_t permille)
{
    if (permille > 1000u)
        permille = 1000u;
    TIM2->CH4CVR = (uint16_t)((period * permille) / 1000u); /* = period: always high */
}

void backlight_init(void)
{
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM2, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    uint32_t counts = tim2_clock() / BL_PWM_HZ;  /* timer clocks per PWM period */
    uint32_t psc    = (counts + 0xFFFFu) / 0x10000u; /* keep the period within 16 bits */
    if (psc == 0)
        psc = 1;
    period = counts / psc;

    TIM2->CTLR1   = 0;
    TIM2->PSC     = (uint16_t)(psc - 1u);
    TIM2->ATRLR   = (uint16_t)(period - 1u);
    TIM2->CH4CVR  = 0;                                   /* off */
    TIM2->CHCTLR2 = (uint16_t)((TIM2->CHCTLR2 & ~(TIM_OC4M | TIM_CC4S)) |
                               TIM_OC4M_2 | TIM_OC4M_1 | TIM_OC4PE); /* PWM mode 1 */
    TIM2->CCER    = (uint16_t)((TIM2->CCER & ~TIM_CC4P) | TIM_CC4E);
    TIM2->SWEVGR  = TIM_UG;                              /* load PSC/ATRLR/CH4CVR */
    TIM2->CTLR1   = TIM_ARPE | TIM_CEN;

    /* PA3: alternate push-pull, 2MHz (plenty for a few-kHz PWM, gentler edges) */
    unsigned sh = (unsigned)__builtin_ctz(LCD_BLK_PIN) * 4u;
    LCD_GPIO->CFGLR = (LCD_GPIO->CFGLR & ~(0xFu << sh)) | (0xAu << sh);
    cur = 0;
}

void backlight_set(unsigned level)
{
    cur = level < NLEVELS ? level : NLEVELS - 1u;
    set_duty(levels[cur]);
}

void backlight_next(void)
{
    backlight_set((cur + 1u) % NLEVELS);
}

unsigned backlight_level(void)
{
    return cur;
}

unsigned backlight_levels(void)
{
    return NLEVELS;
}
