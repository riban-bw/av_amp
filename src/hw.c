#include "hw.h"
#include "board_config.h"
#include "i2s.h"
#include "i2s_pack.h"
#include "mixer.h"
#include "settings.h"

#include <stdio.h>
#include "hardware/gpio.h"

static uint8_t adc_mask = (1u << N_ADC) - 1u;    // assume fitted until scanned
static bool scan_valid;

uint8_t hw_adc_mask(void) { return adc_mask; }
bool hw_adc_scan_valid(void) { return scan_valid; }

void hw_detect_adcs(void) {
    if (!i2s_clock_present()) {
        printf("hw: no LRCK (clock generator or mux not running); cannot detect ADC boards\n");
        scan_valid = false;
        adc_mask = (uint8_t)((1u << N_ADC) - 1u);
        hw_refresh_presence();
        return;
    }
    // A line is "empty" if every slot of every frame in the ring reads all ones
    // in its 24 data bits (pulled-up line, no driver).
    uint8_t empty = (uint8_t)((1u << N_ADC) - 1u);
    int32_t s[N_ADC * 2];
    for (uint32_t f = 0; f < RING_FRAMES; f++) {
        i2s_unpack_frame(&i2s_rx_ring[f * RX_WORDS_PER_FRAME], s);
        for (uint32_t n = 0; n < N_ADC; n++) {
            bool ones = ((uint32_t)s[n * 2] & 0xFFFFFF00u) == 0xFFFFFF00u &&
                        ((uint32_t)s[n * 2 + 1] & 0xFFFFFF00u) == 0xFFFFFF00u;
            if (!ones) empty &= (uint8_t)~(1u << n);
        }
    }
    adc_mask = (uint8_t)(~empty & ((1u << N_ADC) - 1u));
    scan_valid = true;
    printf("hw: ADC boards on data lines:");
    for (uint32_t n = 0; n < N_ADC; n++) if (adc_mask & (1u << n)) printf(" %lu", (unsigned long)n + 1);
    printf("%s\n", adc_mask ? "" : " none");
    hw_refresh_presence();
}

void hw_refresh_presence(void) {
    for (uint32_t i = 0; i < N_ADC; i++) mixer_in_present[i] = (adc_mask >> i) & 1u;
    mixer_in_present[IN_USB] = settings.usb_play_ch != 0;
}
