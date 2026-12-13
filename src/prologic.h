// Dolby Pro Logic (Dolby Surround) matrix decoder: a stereo Lt/Rt pair to
// left, centre, right and a mono surround, on core 1 in the mixer interrupt.
//
// The encoder adds the centre to both channels at -3 dB and the surround
// band-limited to both at -3 dB in opposite phase. A passive decoder takes
// C = (Lt + Rt) / sqrt 2 and S = (Lt - Rt) / sqrt 2, which leaves only 3 dB of
// separation between neighbouring channels. Pro Logic steers: it follows the
// envelopes of Lt, Rt, Lt + Rt and Lt - Rt, and whichever direction dominates
// it cancels out of the outputs that should not carry it:
//
//   lr = (|Lt| - |Rt|) / (|Lt| + |Rt|)          left (+1) .. right (-1)
//   cs = (|Lt+Rt| - |Lt-Rt|) / (|Lt+Rt| + |Lt-Rt|)  centre (+1) .. surround (-1)
//
//   L' = Lt - (gc (Lt + Rt) + gs (Lt - Rt)) / 2     gl, gr, gc, gs: the positive
//   R' = Rt - (gc (Lt + Rt) - gs (Lt - Rt)) / 2     parts of lr, -lr, cs, -cs
//   C' = (Lt + Rt - gl Lt - gr Rt) / sqrt 2
//   S' = (Lt - Rt - gl Lt + gr Rt) / sqrt 2
//
// A source panned to one of the four directions then plays from that output
// alone; uncorrelated stereo (no dominance) gets the passive matrix. The
// envelopes run at two speeds: a strong, sudden dominance (dialogue, an
// effect) steers with the fast one (10 ms), otherwise the slow one (200 ms)
// keeps ambience and music steady. Gains change once per block and are
// interpolated across it.
//
// The surround is band-limited to 100 Hz - 7 kHz as the format requires and
// delayed 20 ms, so that front leakage into it arrives after the front
// sound (precedence effect), then fed at -3 dB to both surround speakers.
// The Dolby B-type noise reduction of the original surround channel is not
// decoded: sources today rarely encode it, and without it the surround is a
// little brighter.
//
// Everything here runs on core 1: static inline, no library calls, and the
// state (coefficients included) lives in RAM. pl_init() uses libm on core 0;
// pl_frame is a RAM function (prologic.c).
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define PL_DELAY_LINE   1024u       // surround delay line, frames (power of two)
#define PL_SURR_DELAY   960u        // 20 ms at 48 kHz
#define PL_RAMP_BLOCKS  150u        // in or out over 150 blocks (50 ms)
#define PL_FAST_MS      10.0f       // envelope time constants
#define PL_SLOW_MS      200.0f
#define PL_SURR_HP_HZ   100.0f      // surround band
#define PL_SURR_LP_HZ   7000.0f
#define PL_K            0.70710678f // -3 dB

_Static_assert((PL_DELAY_LINE & (PL_DELAY_LINE - 1u)) == 0, "Pro Logic delay line must be a power of two");
_Static_assert(PL_SURR_DELAY < PL_DELAY_LINE, "Pro Logic delay line too short");

enum { PL_L, PL_R, PL_C, PL_S, PL_N };   // envelope and steering index

typedef struct {
    // Coefficients (pl_init).
    float af, as;                       // envelope one-poles: fast, slow
    float hp_b0, hp_a1;                 // surround high-pass (1st order)
    float lp_b0, lp_b1, lp_b2, lp_a1, lp_a2;   // surround low-pass (2nd order Butterworth)
    // Envelopes of |L|, |R|, |L+R|, |L-R|: fast and slow.
    float ef[PL_N], es[PL_N];
    // Steering gains gl, gr, gc, gs: now, per-frame step, end of this block.
    float g[PL_N], dg[PL_N], gt[PL_N];
    float wet, dwet, wt;                // decoded (1) vs plain stereo (0)
    // Surround filters and delay.
    float hp_x1, hp_y1, lp_z1, lp_z2;
    float dl[PL_DELAY_LINE];
    uint32_t dw;
    bool idle;                          // cleared and silent: nothing to run
} pl_t;

// Coefficients for sample rate fs, and a cleared state (core 0).
void pl_init(pl_t *p, float fs);

static inline __attribute__((always_inline)) float pl_abs(float x) { return x < 0.0f ? -x : x; }

static inline __attribute__((always_inline)) float pl_ratio(float a, float b) {
    return (a - b) / (a + b + 1e-9f);   // silence: 0, no dominance
}

static inline __attribute__((always_inline)) void pl_clear(pl_t *p) {
    for (uint32_t k = 0; k < PL_N; k++) p->ef[k] = p->es[k] = p->g[k] = p->dg[k] = p->gt[k] = 0.0f;
    p->wet = p->dwet = p->wt = 0.0f;
    p->hp_x1 = p->hp_y1 = p->lp_z1 = p->lp_z2 = 0.0f;
    for (uint32_t i = 0; i < PL_DELAY_LINE; i++) p->dl[i] = 0.0f;
    p->dw = 0;
    p->idle = true;
}

// Start a block of n frames. `active`: the decoder should be playing. Returns
// false if it is (and stays) out of the signal path: then pl_frame need not run.
static inline __attribute__((always_inline)) bool pl_block_begin(pl_t *p, bool active, uint32_t n) {
    if (!active && p->wet <= 0.0f) {
        if (!p->idle) pl_clear(p);      // faded out: forget the old programme
        return false;
    }
    p->idle = false;
    const float inv_n = 1.0f / (float)n, ramp = 1.0f / (float)PL_RAMP_BLOCKS;
    float w = p->wet + (active ? ramp : -ramp);
    p->wt = w > 1.0f ? 1.0f : (w < 0.0f ? 0.0f : w);
    p->dwet = (p->wt - p->wet) * inv_n;

    // Steering from the envelopes so far: fast where a direction clearly
    // dominates, slow otherwise.
    float lrf = pl_ratio(p->ef[PL_L], p->ef[PL_R]), csf = pl_ratio(p->ef[PL_C], p->ef[PL_S]);
    float lrs = pl_ratio(p->es[PL_L], p->es[PL_R]), css = pl_ratio(p->es[PL_C], p->es[PL_S]);
    float m = pl_abs(lrf) + pl_abs(csf);
    if (m > 1.0f) m = 1.0f;
    float lr = lrs + (lrf - lrs) * m, cs = css + (csf - css) * m;
    p->gt[PL_L] = lr > 0.0f ? lr : 0.0f;
    p->gt[PL_R] = lr < 0.0f ? -lr : 0.0f;
    p->gt[PL_C] = cs > 0.0f ? cs : 0.0f;
    p->gt[PL_S] = cs < 0.0f ? -cs : 0.0f;
    for (uint32_t k = 0; k < PL_N; k++) p->dg[k] = (p->gt[k] - p->g[k]) * inv_n;
    return true;
}

// Decode one frame in place: o[fl], o[fr] in; o[fl], o[fr], o[c], o[sl], o[sr]
// out (added to the centre and surrounds, which carry nothing from a stereo
// source). Not inlined: one copy in RAM is smaller than one per call site.
void pl_frame(pl_t *p, float *o, uint32_t fl, uint32_t fr, uint32_t c, uint32_t sl, uint32_t sr);

// End of the block: land exactly on its end values.
static inline __attribute__((always_inline)) void pl_block_end(pl_t *p) {
    for (uint32_t k = 0; k < PL_N; k++) p->g[k] = p->gt[k];
    p->wet = p->wt;
}
