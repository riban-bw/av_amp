// Core-1 audio engine: I2S rings + USB ring -> mixer -> I2S ring + USB ring.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"
#include "spsc.h"

// Signal index space used for output sources:
//   0 .. N_SRC-1                  inputs (post input gain): ADC channels then USB playback
//   N_SRC .. N_SRC+N_BUS_CH-1     bus channels (bus b: L = 2b, R = 2b+1)
//   .. + N_PAIRS                  centre extracted from input pair p (inputs 2p, 2p+1)
//   -1                            no source (silence)
#define SIG_NONE   (-1)
#define SIG_BUS(ch) ((int16_t)(N_SRC + (ch)))
#define SIG_CTR(p)  ((int16_t)(N_SRC + N_BUS_CH + (p)))

// Centre extraction modes for an input pair.
enum { CTR_OFF = 0, CTR_SUM = 1, CTR_EXTRACT = 2 };

// Linear target gains, written by core 0 and smoothed by core 1.
typedef struct {
    float in_gain[N_SRC];             // input gain incl. mute
    float send[N_SRC][N_BUS_CH];      // input -> bus channel (incl. pan, bus gain, mutes)
    float out_gain[N_DST];            // destination gain incl. mute
    int16_t out_src[N_DST];           // signal index or SIG_NONE
    float out_ceil[N_DST];            // hard output ceiling, linear; 0 = none (full scale)
    // Centre extraction per input pair (post input gain, before the buses).
    uint8_t ctr_mode[N_PAIRS];        // CTR_OFF / CTR_SUM / CTR_EXTRACT
    uint8_t ctr_focus[N_PAIRS];       // 1..3: how strictly "centre" is judged (similarity^1, ^2, ^4)
    uint8_t ctr_bass[N_PAIRS];        // 0: keep the low band (< ~200 Hz) out of the centre
    float ctr_remove[N_PAIRS];        // 0..1: how much of the centre to take out of L and R
} engine_params_t;

// Peak meters (linear, 0..1+), written by core 1, read and cleared by core 0.
typedef struct {
    float src[N_SRC];
    float bus[N_BUS_CH];
    float dst[N_DST];
    float ctr[N_PAIRS];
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

// Active USB channel counts (frame sizes in the USB rings). Core 0 sets both to
// 0, waits for the engine to drain, then sets new values when reconfiguring USB.
extern volatile uint8_t engine_usb_play_ch;
extern volatile uint8_t engine_usb_rec_ch;

// Rings between cores (allocated in audio_engine.c).
extern spsc_t usb_play_ring;   // core 0 -> core 1, interleaved engine_usb_play_ch
extern spsc_t usb_rec_ring;    // core 1 -> core 0, interleaved engine_usb_rec_ch

void engine_init(void);
void engine_launch_core1(void);

// True once the start-up fade-in has completed.
bool engine_faded_in(void);
