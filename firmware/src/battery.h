/*
 * battery.h - NiMH cell voltage on PA4 (ADC1 channel 4, the cell through 10k ohm) and
 *             USB power on PA10 (VBUS through a 1:1 divider)
 */
#ifndef BATTERY_H
#define BATTERY_H

#include <stdint.h>
#include <stdbool.h>

/* PA4 as analog input (the ADC stays off until a reading), PA10 as floating input */
void     battery_init(void);
/* One reading in mV (BATT_SAMPLES conversions averaged). Switches the ADC on, calibrates it,
 * measures and switches it off again (about 0.1ms). Main loop only. */
uint32_t battery_read_mv(void);
/* VBUS is present: the board runs from USB (the cell voltage means little then) */
bool     battery_on_usb(void);

#endif /* BATTERY_H */
