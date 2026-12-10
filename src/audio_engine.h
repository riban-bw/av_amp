// Core-1 audio engine: I2S ring + USB ring -> stereo mix -> I2S ring + USB ring.
//
// Every channel is a stereo pair. Inputs 0..N_ADC-1 are the PCM1808s, IN_USB is
// USB playback and IN_SPDIF the DIR9001. Each input has a gain (incl. mute); the
// inputs are summed, the master gain applied, and the mix goes to USB record
// and, through the output limit, to the DAC.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"
#include "spsc.h"

// Linear targets, written by core 0 and smoothed by core 1.
typedef struct {
    float in_gain[N_IN];              // input gain incl. mute
    float master;                     // master gain incl. mute
    float out_ceil;                   // DAC ceiling, linear; 0 = none (full scale)
    uint8_t usb_mute;                 // the clocks are not at 48 kHz: USB play is silent, record zeros
} engine_params_t;

// Peak meters (linear, 0..1+), written by core 1, read and cleared by core 0.
typedef struct {
    float in[N_IN][2];                // post gain
    float out[2];                     // to the DAC, post limit
} engine_meters_t;

typedef struct {
    uint32_t blocks;              // blocks processed
    uint32_t late_blocks;         // engine fell behind the DMA
    uint32_t tx_realigns;         // TX ring offset recomputed
    uint32_t usb_play_underruns;
    uint32_t usb_rec_overruns;
    uint32_t clipped;             // output samples clipped
    uint32_t max_cycles;          // worst-case processing time per block (cycles)
} engine_stats_t;

extern volatile engine_params_t engine_params;
extern volatile engine_meters_t engine_meters;
extern volatile engine_stats_t engine_stats;

// Set by core 0 when the computer is streaming to us (enables underrun counting).
extern volatile bool engine_usb_play_active;

// Active USB channel counts (0 or 2: frame sizes in the USB rings). Core 0 sets
// both to 0, waits for the engine to drain, then sets new values when reconfiguring USB.
extern volatile uint8_t engine_usb_play_ch;
extern volatile uint8_t engine_usb_rec_ch;

// Rings between cores (allocated in audio_engine.c).
extern spsc_t usb_play_ring;   // core 0 -> core 1, interleaved engine_usb_play_ch
extern spsc_t usb_rec_ring;    // core 1 -> core 0, interleaved engine_usb_rec_ch

void engine_init(void);
void engine_launch_core1(void);

// True once the start-up fade-in has completed.
bool engine_faded_in(void);
