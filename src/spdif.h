// S/PDIF input (DIR9001 receiver module) and the clock master.
//
// The DIR9001 locks to an optical or coax S/PDIF signal and outputs I2S data with
// its own SCKO (256 fs), BCKO and LRCKO. While it is locked, the clock mux U5
// gives those clocks to every converter and to the Pico's I2S machines, so the
// S/PDIF data arrives in step with the ADCs and the DAC: no sample-rate
// conversion. Otherwise the Pico's own 48 kHz clocks are used and the S/PDIF
// input is silent.
//
// A switch fades the output out, flips U5, restarts the I2S machines (a clock
// change can tear a frame), waits for the converters to settle, measures the
// new sample rate and fades back in. USB audio follows (usb_audio.c): it runs
// at 44.1 or 48 kHz, resampled when the clocks run at the other one, and is
// silenced while an S/PDIF source runs at any other rate.
#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    SPDIF_NONE,         // no signal: the Pico is the clock master
    SPDIF_LOCKING,      // the DIR9001 reports lock; waiting for it to hold
    SPDIF_SWITCHING,    // fading out / settling after a clock change
    SPDIF_ACTIVE,       // the DIR9001 is the clock master
} spdif_state_t;

typedef struct {
    spdif_state_t state;
    bool locked;            // the DIR9001's ERROR pin is low
    bool master;            // the DIR9001's clocks are in use
    uint32_t fs;            // measured sample rate in Hz (0 = unknown)
    uint32_t switches;      // clock changes since boot
} spdif_status_t;

void spdif_init(void);              // after i2s_init (claims the LRCK pin's PWM slice)
void spdif_task(void);
void spdif_status(spdif_status_t *s);
const char *spdif_state_name(spdif_state_t s);
