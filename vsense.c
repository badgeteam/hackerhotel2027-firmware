#include "vsense.h"
#include <stdio.h>
#include "ch32fun.h"

// VREFINT: 1200 mV typical at 25 degC (CH643 datasheet; the reference
// manual's electrical characteristics defer to it and aren't in this repo)
#define VREFINT_MV 1200
#define ADC_FULL_SCALE 4096  // 12-bit

#define VSENSE_INTERVAL_MS 1000

void Vsense_Init(void) {
    RCC->APB2PCENR |= RCC_APB2Periph_ADC1;
    RCC->APB2PRSTR |= RCC_APB2Periph_ADC1;
    RCC->APB2PRSTR &= ~RCC_APB2Periph_ADC1;

    // Same divider ch32fun's own CH32X035 example uses: the CH643's ADC is
    // the same IP (CH643RM, 10.2 Overview)
    ADC1->CTLR3 &= ~ADC_CTLR3_CLK_DIV;
    ADC1->CTLR3 |= ADC_CTLR3_CLK_DIV_3;

    // Single conversion, rule group of one: channel 15, Vrefint
    ADC1->RSQR1 = 0;
    ADC1->RSQR2 = 0;
    ADC1->RSQR3 = ADC_Channel_Vrefint;

    // Longest sample time on every channel: Vrefint needs it to settle
    ADC1->SAMPTR1 = 0x00FFFFFF;
    ADC1->SAMPTR2 = 0x3FFFFFFF;

    // Power up the ADC and the Vrefint buffer (ADC_TSVREFE), then let it settle
    ADC1->CTLR2 = ADC_ADON | ADC_EXTSEL | ADC_TSVREFE;
    Delay_Us(5);

    ADC1->CTLR2 |= ADC_RSTCAL;
    while (ADC1->CTLR2 & ADC_RSTCAL) {}
    ADC1->CTLR2 |= ADC_CAL;
    while (ADC1->CTLR2 & ADC_CAL) {}
}

static uint16_t vsense_read_raw(void) {
    ADC1->CTLR2 |= ADC_SWSTART;
    while (!(ADC1->STATR & ADC_EOC)) {}
    return ADC1->RDATAR;
}

void Vsense_Tick(uint32_t elapsed_ms) {
    static uint32_t since_ms;
    since_ms += elapsed_ms;
    if (since_ms < VSENSE_INTERVAL_MS) return;
    since_ms = 0;

    unsigned int mv = (VREFINT_MV * ADC_FULL_SCALE) / vsense_read_raw();
    printf("Supply voltage: %u mV (%u.%03u V)\n", mv, mv / 1000, mv % 1000);
}
