#include "hw.h"
#include "board_config.h"
#include "i2s.h"
#include "i2s_pack.h"
#include "mixer.h"
#include "settings.h"

#include <stdio.h>

static uint8_t adc_mask = 0xFF;    // assume fitted until scanned
static bool scan_valid;

uint8_t hw_adc_mask(void) { return adc_mask; }
bool hw_adc_scan_valid(void) { return scan_valid; }

void hw_detect_adcs(void) {
    if (!i2s_clock_present()) {
        printf("hw: no LRCK (clock generator not running); cannot detect ADC boards\n");
        scan_valid = false;
        adc_mask = 0xFF;
        hw_refresh_presence();
        return;
    }
    // A line is "empty" if every slot of every frame in the ring reads all ones
    // in its 24 data bits (pulled-up line, no driver).
    uint8_t empty = 0xFF;
    int32_t s[N_HW_IN];
    for (uint32_t f = 0; f < RING_FRAMES; f++) {
        i2s_unpack_frame(&i2s_rx_ring[f * RAW_WORDS_PER_FRAME], s);
        for (uint32_t n = 0; n < I2S_LANES; n++) {
            bool ones = ((uint32_t)s[n * 2] & 0xFFFFFF00u) == 0xFFFFFF00u &&
                        ((uint32_t)s[n * 2 + 1] & 0xFFFFFF00u) == 0xFFFFFF00u;
            if (!ones) empty &= (uint8_t)~(1u << n);
        }
    }
    adc_mask = (uint8_t)~empty;
    scan_valid = true;
    printf("hw: ADC boards on data lines:");
    for (uint32_t n = 0; n < I2S_LANES; n++) if (adc_mask & (1u << n)) printf(" %lu", (unsigned long)n + 1);
    printf("%s\n", adc_mask ? "" : " none");
    hw_refresh_presence();
}

void hw_refresh_presence(void) {
    for (uint32_t i = 0; i < N_HW_IN; i++) mixer_in_present[i] = (adc_mask >> (i / 2)) & 1u;
    for (uint32_t c = 0; c < USB_PLAY_MAX; c++) mixer_in_present[N_HW_IN + c] = c < settings.usb_play_ch;
    uint32_t dacs = settings.dac_boards > I2S_LANES ? I2S_LANES : settings.dac_boards;
    for (uint32_t o = 0; o < N_HW_OUT; o++) mixer_out_present[o] = (o / 2) < dacs;
    for (uint32_t c = 0; c < USB_REC_MAX; c++) mixer_out_present[N_HW_OUT + c] = c < settings.usb_rec_ch;
}
