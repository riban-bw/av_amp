// Fixed-ratio stereo resampler between 44.1 and 48 kHz (147:160), for USB
// audio when the computer and the mixer's clocks run at different rates.
//
// Polyphase FIR: both directions use one Kaiser-windowed sinc designed at
// 7.056 MHz (= 160 x 44.1 kHz = 147 x 48 kHz), passband to 19 kHz, stopband
// from 24.1 kHz (about 74 dB). The USB link is asynchronous and its feedback
// keeps the computer locked to the mixer's clock, so the ratio is exact and no
// drift tracking is needed. Portable C (core 0; host-tested).
#pragma once

#include <stdint.h>

#define RS_TAPS_160   40                     // taps per phase when upsampling 44.1 -> 48
#define RS_PROTO_LEN  (160 * RS_TAPS_160)    // prototype length at 7.056 MHz
#define RS_TAPS_MAX   44                     // ceil(RS_PROTO_LEN / 147): downsampling 48 -> 44.1

typedef struct {
    uint16_t L, M, K;           // up by L, down by M, taps per phase
    uint16_t ph;                // phase of the next output, 0..L-1 (+ M steps)
    uint16_t p;                 // history position
    float hist[2][2 * RS_TAPS_MAX];
} rs_t;

void rs_tables_init(void);      // design the prototype (once, uses libm)

// Set up for fin -> fout (each 44100 or 48000; equal rates are not resampled
// by the caller). Clears the history.
void rs_setup(rs_t *r, uint32_t fin, uint32_t fout);

// Resample interleaved stereo int32 frames. Returns output frames written
// (at most max_out; frames that do not fit are lost, so size max_out for
// frames * 160 / 147 + 2).
uint32_t rs_process(rs_t *r, const int32_t *in, uint32_t frames, int32_t *out, uint32_t max_out);
