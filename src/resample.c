#include "resample.h"

#include <string.h>

// Prototype filter, generated (in flash: the resampler runs on core 0).
#include "resample_table.inc"

void rs_setup(rs_t *r, uint32_t fin, uint32_t fout) {
    memset(r, 0, sizeof *r);
    if (fin == 44100 && fout == 48000) { r->L = 160; r->M = 147; r->K = RS_TAPS_160; }
    else { r->L = 147; r->M = 160; r->K = RS_TAPS_MAX; }
    r->p = r->K;
}

static inline int32_t sat(float v) {
    if (v >= 2147483520.0f) return 2147483520;          // largest float below 2^31
    if (v <= -2147483648.0f) return INT32_MIN;
    return (int32_t)v;
}

uint32_t rs_process(rs_t *r, const int32_t *in, uint32_t frames, int32_t *out, uint32_t max_out) {
    uint32_t n_out = 0;
    // The 147-phase filter has gain 147/160 of the prototype's 160.
    const float g = r->L == 160 ? 1.0f : 147.0f / 160.0f;
    for (uint32_t i = 0; i < frames; i++) {
        // Newest sample at hist[p], older ones after it; each stored twice so the
        // K taps are always contiguous.
        r->p = r->p == 0 ? (uint16_t)(r->K - 1) : (uint16_t)(r->p - 1);
        for (int s = 0; s < 2; s++) {
            float v = (float)in[2 * i + s];
            r->hist[s][r->p] = v;
            r->hist[s][r->p + r->K] = v;
        }
        while (r->ph < r->L) {
            const float *hp = &h[r->ph];
            const float *xl = &r->hist[0][r->p], *xr = &r->hist[1][r->p];
            float al = 0.0f, ar = 0.0f;
            for (int k = 0; k < r->K; k++) {
                float c = hp[k * r->L];
                al += c * xl[k];
                ar += c * xr[k];
            }
            if (n_out < max_out) {
                out[2 * n_out] = sat(al * g);
                out[2 * n_out + 1] = sat(ar * g);
                n_out++;
            }
            r->ph = (uint16_t)(r->ph + r->M);
        }
        r->ph = (uint16_t)(r->ph - r->L);
    }
    return n_out;
}
