/*
 * buttons.c - push switches SW1..SW3 as GPIO inputs with the internal pull-up
 * (BTN_ACTIVE_LOW = 1, switch to GND) or pull-down (BTN_ACTIVE_LOW = 0, switch to 3.3V).
 */
#include "buttons.h"
#include "config.h"
#include "timebase.h"
#include <stdbool.h>

#define BTN_PINS (BTN1_PIN | BTN2_PIN | BTN3_PIN)

static uint8_t stable; /* debounced state */

void buttons_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    gpio.GPIO_Pin  = BTN_PINS;
    gpio.GPIO_Mode = BTN_ACTIVE_LOW ? GPIO_Mode_IPU : GPIO_Mode_IPD;
    GPIO_Init(BTN_GPIO, &gpio);
}

uint8_t buttons_read(void)
{
    uint16_t in = (uint16_t)BTN_GPIO->INDR;
    uint8_t  b  = 0;

    if (BTN_ACTIVE_LOW)
        in = (uint16_t)~in;
    if (in & BTN1_PIN) b |= BTN_SW1;
    if (in & BTN2_PIN) b |= BTN_SW2;
    if (in & BTN3_PIN) b |= BTN_SW3;
    return b;
}

uint8_t buttons_poll(void)
{
    static uint8_t  last;
    static uint32_t t_change;
    uint8_t         raw = buttons_read();
    uint32_t        now = millis();

    if (raw != last) {          /* still bouncing: restart the timer */
        last     = raw;
        t_change = now;
        return 0;
    }
    if (raw == stable || (uint32_t)(now - t_change) < BTN_DEBOUNCE_MS)
        return 0;
    uint8_t pressed = (uint8_t)(raw & ~stable);
    stable = raw;
    return pressed;
}

uint8_t buttons_held(void)
{
    return stable;
}

static uint8_t chord_seen;   /* switches of the chord mask held since the press began */
static bool    chord_cancel; /* ignore the press in progress (buttons_chord_cancel) */

uint8_t buttons_chord(uint8_t mask)
{
    uint8_t held = stable & mask;

    if (held) {
        chord_seen |= held;
        return 0;
    }
    uint8_t chord = chord_cancel ? 0 : chord_seen;
    chord_seen    = 0;
    chord_cancel  = false;
    return chord;
}

void buttons_chord_cancel(void)
{
    chord_cancel = chord_seen != 0; /* only a press in progress (else the next one is lost) */
}

uint8_t buttons_hold(uint8_t btn, uint32_t long_ms)
{
    static uint32_t t_down[3]; /* millis() when the switch went down          */
    static uint8_t  down;      /* switches seen held                          */
    static uint8_t  done;      /* switches whose long press was already given */
    uint32_t        now = millis();

    if (stable & btn) {
        if (!(down & btn)) {
            down |= btn;
            done &= (uint8_t)~btn;
            t_down[__builtin_ctz(btn)] = now;
        } else if (!(done & btn) && (uint32_t)(now - t_down[__builtin_ctz(btn)]) >= long_ms) {
            done |= btn;
            return BTN_EV_LONG;
        }
        return BTN_EV_NONE;
    }
    if (!(down & btn))
        return BTN_EV_NONE;
    down &= (uint8_t)~btn;
    return (done & btn) ? BTN_EV_NONE : BTN_EV_SHORT;
}
