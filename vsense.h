#pragma once
// The chip's own supply voltage (VDD): the internal ADC's Vrefint channel
// (ADC_IN15) reads a fixed internal voltage regardless of VDD, so VDD
// follows from how big that reading is relative to full scale. Printed to
// the debug log (printf, docs: `make debug`) to watch it on USB power (near
// 5 V) and later on battery.
#include <stdint.h>

void Vsense_Init(void);
// Call every main loop pass; prints the supply voltage every VSENSE_INTERVAL_MS
void Vsense_Tick(uint32_t elapsed_ms);
// The last reading (millivolts): from Vsense_Init(), then refreshed every
// VSENSE_INTERVAL_MS by Vsense_Tick()
unsigned int Vsense_MilliVolts(void);
