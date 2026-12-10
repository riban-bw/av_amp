#include "resample.h"

#include <math.h>
#include <string.h>

#define RS_F       7056000.0    // common rate
#define RS_PASS    19000.0
#define RS_STOP    24100.0
#define RS_ATTEN   74.0         // dB, Kaiser design

// Prototype at RS_F, scaled so each phase sums to ~1, zero-padded for 147 x 44.
static float h[147 * RS_TAPS_MAX];

static double bessel_i0(double x) {
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 40; k++) {
        t *= (x / (2.0 * k)) * (x / (2.0 * k));
        s += t;
    }
    return s;
}

void rs_tables_init(void) {
    const int n = RS_PROTO_LEN;
    double fc = (RS_PASS + RS_STOP) / 2.0 / RS_F;        // cycles per sample at RS_F
    double beta = 0.1102 * (RS_ATTEN - 8.7);
    double i0b = bessel_i0(beta);
    double mid = (n - 1) / 2.0;
    for (int i = 0; i < n; i++) {
        double t = i - mid;
        double sinc = t == 0 ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
        double r = t / mid;
        double w = bessel_i0(beta * sqrt(fmax(0.0, 1.0 - r * r))) / i0b;
        h[i] = (float)(sinc * w * 160.0);                // gain L for the 160-phase case
    }
    for (int i = n; i < (int)(sizeof h / sizeof h[0]); i++) h[i] = 0.0f;
}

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
