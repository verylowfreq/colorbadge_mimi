/*
 * battery.c - NiMH cell voltage (see battery.h)
 *
 * The cell is connected to PA4 through 10k ohm, without a divider (a NiMH cell stays below
 * the 3.3V supply). ADC1 converts against VDDA = the 3.3V from the boost converter, so the
 * result is scaled with BATT_VDD_MV (config.h); the accuracy is that of the 3.3V rail.
 * The ADC is switched on only for a reading and off again afterwards (power), and each
 * reading starts with the calibration of WCH's EVT examples: Get_CalibrationValue() with the
 * input buffer off, the offset added to every conversion, then the buffer on (it drives the
 * sampling capacitor, which helps with the 10k source). ADCCLK = PCLK2 / 8 = 12MHz (max.
 * 14MHz); 239.5 cycles of sampling = 20us. RCC ADCPRE is outside clockguard's mask.
 *
 * USB power: PA10 sees VBUS halved by two resistors, 2.5V with USB (above the input high
 * threshold of about 0.7 x VDD = 2.3V), 0V without (the lower resistor pulls it down).
 * PA10 has no ADC channel, so it is read as a digital input, without pull-up / pull-down.
 */
#include "battery.h"
#include "config.h"
#include "timebase.h"

void battery_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    gpio.GPIO_Pin  = BATT_PIN;
    gpio.GPIO_Mode = GPIO_Mode_AIN;
    GPIO_Init(BATT_GPIO, &gpio);
    gpio.GPIO_Pin  = VBUS_PIN;
    gpio.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(VBUS_GPIO, &gpio);
}

bool battery_on_usb(void)
{
    return (VBUS_GPIO->INDR & VBUS_PIN) != 0;
}

uint32_t battery_read_mv(void)
{
    ADC_InitTypeDef adc = {0};

    RCC_ADCCLKConfig(RCC_PCLK2_Div8);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_ADC1, ENABLE);
    ADC_DeInit(ADC1);
    adc.ADC_Mode               = ADC_Mode_Independent;
    adc.ADC_ScanConvMode       = DISABLE;
    adc.ADC_ContinuousConvMode = DISABLE;
    adc.ADC_ExternalTrigConv   = ADC_ExternalTrigConv_None;
    adc.ADC_DataAlign          = ADC_DataAlign_Right;
    adc.ADC_NbrOfChannel       = 1;
    ADC_Init(ADC1, &adc);
    ADC_RegularChannelConfig(ADC1, BATT_ADC_CHANNEL, 1, ADC_SampleTime_239Cycles5);
    ADC_Cmd(ADC1, ENABLE);
    delay_us(2); /* ADC power-up before the calibration */

    ADC_BufferCmd(ADC1, DISABLE);
    int32_t cal = Get_CalibrationValue(ADC1);
    ADC_BufferCmd(ADC1, ENABLE);

    int32_t sum = 0;
    for (unsigned i = 0; i < BATT_SAMPLES; i++) {
        ADC_SoftwareStartConvCmd(ADC1, ENABLE);
        while (!ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC))
            ;
        int32_t v = (int32_t)ADC_GetConversionValue(ADC1) + cal; /* reading clears EOC */
        sum += v < 0 ? 0 : v > 4095 ? 4095 : v;
    }

    ADC_Cmd(ADC1, DISABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_ADC1, DISABLE);

    /* mV at the pin = average / 4095 * VDD, then the divider (none on V2: 1 / 1) */
    uint32_t mv = ((uint32_t)sum * BATT_VDD_MV + (BATT_SAMPLES * 4095u) / 2u) /
                  (BATT_SAMPLES * 4095u);
    return mv * BATT_DIV_NUM / BATT_DIV_DEN;
}
