// Hardware presence: which converters are fitted.
//
// PCM1808 ADCs have no control bus, so they are detected from their data
// lines: each line has a pull-up, and an empty socket reads all ones in every
// slot, which a running ADC never produces. PCM5102A DACs cannot be detected,
// so the number of fitted DAC boards is a setting (`hw dacs <n>`).
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Scan the receive ring for fitted ADCs (call once audio has been running a few ms).
void hw_detect_adcs(void);

// Recompute mixer_in_present / mixer_out_present from the ADC scan, the DAC
// setting and the USB channel configuration.
void hw_refresh_presence(void);

uint8_t hw_adc_mask(void);       // bit n = ADC board on data line n detected
bool hw_adc_scan_valid(void);    // false if no clock was running during the scan
