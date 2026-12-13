// Adaptive sample-rate converter: S/PDIF and ARC audio, at the source's clock,
// into the mixer's 48 kHz.
//
// The source's rate is never exactly the amplifier's (two crystals), so the
// ratio is not fixed: a control loop sets it from how full the input buffer
// is. Input frames arrive (the parser counts them); each output frame is
// interpolated at a fractional input position that advances by the ratio.
//
// * Interpolator: a 32-tap Kaiser-windowed sinc (cut-off at the input's
//   Nyquist, transition 0.42-0.58 fs_in, about 80 dB), tabulated at 64
//   phases per input sample and interpolated linearly between phases. Each
//   phase is normalised to unity gain at DC. One coefficient set serves every
//   channel of a frame.
// * 88.2 and 96 kHz sources are first halved by a 63-tap halfband filter
//   (passband to 0.21 fs_in, about 80 dB).
// * Control loop: proportional-integral on the buffer fill (input frames
//   waiting beyond the current position), averaged over about 17 ms, then
//   170 ms. It starts fast (about 1 Hz, to absorb the source's crystal error
//   in the first 1.5 s) and then slows to about 0.1 Hz, so the ratio moves by
//   no more than a ppm or so.
//
// Positions are 32.32 fixed point in "input frames counted since start", so
// they wrap with the frame counters and never lose precision. Single-precision
// float only, no library calls: the converter runs on core 1 (force-inlined
// into the engine). asrc_init() builds the tables on core 0 (libm) first.
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define ASRC_TAPS      32u
#define ASRC_HALF      (ASRC_TAPS / 2u)
#define ASRC_PHASES    64u
#define ASRC_HB_PAIRS  16u      // halfband: 0.5 at the centre plus 16 symmetric odd-tap pairs (63 taps)
#define ASRC_HB_SPAN   (4u * ASRC_HB_PAIRS - 1u)   // 63

// Phases 0..ASRC_PHASES/2 only: the filter is symmetric, so phase p's taps are
// phase (ASRC_PHASES - p)'s reversed.
#define ASRC_ROWS      (ASRC_PHASES / 2u + 1u)
extern float asrc_tab[ASRC_ROWS][ASRC_TAPS];
extern float asrc_hb[ASRC_HB_PAIRS];

void asrc_init(void);           // core 0, before core 1 starts

typedef struct {
    uint64_t pos;               // next output's input position (32.32)
    uint32_t step;              // ratio fs_in / fs_out, 2.30
    float r_nom;                // nominal ratio
    float integ;                // integral term (fractional correction)
    float ef;                   // filtered fill error (frames)
    float target;               // fill to hold (frames beyond pos)
    float ppm;                  // current correction, ppm (for status)
    uint32_t blocks;            // updates since start
} asrc_t;

#define ASRC_FAST_BLOCKS 4500u  // fast loop for the first 1.5 s (blocks of 16 frames)

static inline __attribute__((always_inline)) uint32_t asrc_step_of(float ratio) {
    return (uint32_t)(ratio * 1073741824.0f + 0.5f);
}

// Start with `arrived` input frames counted, holding `target` frames of fill.
static inline __attribute__((always_inline)) void asrc_start(asrc_t *a, uint32_t arrived, float ratio, float target) {
    a->r_nom = ratio;
    a->integ = 0.0f;
    a->ef = 0.0f;
    a->target = target;
    a->ppm = 0.0f;
    a->blocks = 0;
    a->step = asrc_step_of(ratio);
    a->pos = (uint64_t)(uint32_t)(arrived - (uint32_t)target) << 32;
}

// Frames waiting beyond the current position.
static inline __attribute__((always_inline)) float asrc_fill(const asrc_t *a, uint32_t arrived) {
    int32_t whole = (int32_t)(arrived - (uint32_t)(a->pos >> 32));
    return (float)whole - (float)(uint32_t)a->pos * (1.0f / 4294967296.0f);
}

// Once per block, after the block's frames have arrived.
static inline __attribute__((always_inline)) void asrc_update(asrc_t *a, uint32_t arrived) {
    float e = asrc_fill(a, arrived) - a->target;
    bool fast = a->blocks < ASRC_FAST_BLOCKS;
    if (fast) a->blocks++;
    // The fill jumps by a frame or two as frames arrive in bursts: average it
    // well below the loop's bandwidth, or that noise would move the ratio.
    a->ef += (e - a->ef) * (fast ? 0.02f : 0.002f);
    float kp = fast ? 1.8e-4f : 1.8e-5f, ki = fast ? 2.7e-7f : 2.7e-9f;
    a->integ += ki * a->ef;
    if (a->integ > 0.01f) a->integ = 0.01f;
    if (a->integ < -0.01f) a->integ = -0.01f;
    float c = a->integ + kp * a->ef;
    a->ppm = c * 1e6f;
    a->step = asrc_step_of(a->r_nom * (1.0f + c));
}

// Coefficients for the fractional part of a position.
static inline __attribute__((always_inline)) void asrc_coefs(uint32_t frac, float *c) {
    uint32_t pi = frac >> 26;                                  // 64 phases
    float pf = (float)(frac & 0x03FFFFFFu) * (1.0f / 67108864.0f);
    if (pi < ASRC_PHASES / 2u) {
        const float *a = asrc_tab[pi], *b = asrc_tab[pi + 1u];
        for (uint32_t j = 0; j < ASRC_TAPS; j++) c[j] = a[j] + (b[j] - a[j]) * pf;
    } else {                                                   // mirrored rows, taps reversed
        const float *a = asrc_tab[ASRC_PHASES - pi], *b = asrc_tab[ASRC_PHASES - 1u - pi];
        for (uint32_t j = 0; j < ASRC_TAPS; j++) {
            uint32_t m = ASRC_TAPS - 1u - j;
            c[j] = a[m] + (b[m] - a[m]) * pf;
        }
    }
}

// First input frame an output at position `pos` reads (it reads ASRC_TAPS from there).
static inline __attribute__((always_inline)) uint32_t asrc_first(uint64_t pos) {
    return (uint32_t)(pos >> 32) - (ASRC_HALF - 1u);
}

// One output frame of `nch` channels from a ring of frames (stride floats
// apart, mask = frames - 1) at position a->pos; advances the position.
static inline __attribute__((always_inline)) void asrc_frame(asrc_t *a, const float *ring, uint32_t stride,
                                                            uint32_t mask, uint32_t nch, float *out) {
    float c[ASRC_TAPS];
    asrc_coefs((uint32_t)a->pos, c);
    uint32_t k = asrc_first(a->pos);
    for (uint32_t ch = 0; ch < nch; ch++) out[ch] = 0.0f;
    for (uint32_t j = 0; j < ASRC_TAPS; j++) {
        const float *x = ring + ((k + j) & mask) * stride;
        for (uint32_t ch = 0; ch < nch; ch++) out[ch] += c[j] * x[ch];
    }
    a->pos += (uint64_t)a->step << 2;
}

// Halfband decimator by 2 (stereo). Feed every input frame; every second one
// returns true with an output frame.
typedef struct {
    float h[64][2];             // input history (power of two >= 63)
    uint32_t n;                 // frames fed
} asrc_hb_t;

static inline __attribute__((always_inline)) bool asrc_hb_feed(asrc_hb_t *d, float l, float r, float *out) {
    uint32_t w = d->n & 63u;
    d->h[w][0] = l;
    d->h[w][1] = r;
    d->n++;
    if (d->n & 1u) return false;
    // Output centred 31 frames back: 0.5 x[c] + sum hb[k] (x[c - 2k - 1] + x[c + 2k + 1]).
    uint32_t c = w - (2u * ASRC_HB_PAIRS - 1u);
    float yl = 0.5f * d->h[c & 63u][0], yr = 0.5f * d->h[c & 63u][1];
    for (uint32_t k = 0; k < ASRC_HB_PAIRS; k++) {
        uint32_t i0 = (c - 2u * k - 1u) & 63u, i1 = (c + 2u * k + 1u) & 63u;
        yl += asrc_hb[k] * (d->h[i0][0] + d->h[i1][0]);
        yr += asrc_hb[k] * (d->h[i0][1] + d->h[i1][1]);
    }
    out[0] = yl;
    out[1] = yr;
    return true;
}
