// The TV input: optical S/PDIF and HDMI ARC, decoded by the Pico, or the TV's
// analogue output on ADC 1.
//
// Each digital line feeds its own PIO receiver (i2s.c). This manager (core 0)
// checks both every SP_POLL_MS by decoding a snapshot of each receiver's
// newest data. A receiver with no signal hunts through its rate settings; one
// with a signal is tuned to its measured rate. The TV source setting
// (mixer.tv_src, tv_choose) picks what plays: one source, or auto, the first
// with a signal of S/PDIF, HDMI, analogue. Core 1 decodes the chosen digital
// input and resamples it to the mixer's 48 kHz (audio_engine.c): the Pico
// stays the clock master throughout, so the other inputs and USB are never
// interrupted. In auto, analogue keeps playing while a digital input that has
// just appeared is measured, then the engine cross-fades to it.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "mixer.h"

typedef enum {
    SPDIF_NONE,         // no input has a signal
    SPDIF_ACQUIRING,    // decoding; measuring the rate before playing
    SPDIF_ACTIVE,       // playing through the resampler
} spdif_state_t;

typedef struct {
    spdif_state_t state;
    int src;                // input playing or acquiring: SP_OPT, SP_ARC, or -1
    bool signal[2];         // each input (SP_OPT, SP_ARC) has a valid signal
    uint32_t fs;            // source's sample rate in Hz (0 = unknown)
    float ppm;              // its clock against ours, as the resampler sees it
    uint32_t errors;        // parity errors + sync losses while playing
    uint32_t switches;      // input changes since boot
    tv_play_t play;         // what the TV input plays now (TV_PLAY_*)
} spdif_status_t;

void spdif_init(void);              // after i2s_init
void spdif_task(void);
void spdif_status(spdif_status_t *s);
const char *spdif_state_name(spdif_state_t s);
const char *spdif_src_name(int src);    // "ARC", "optical" or "none"
