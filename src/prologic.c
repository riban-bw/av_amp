#include "prologic.h"

#include <math.h>
#ifdef PICO_ON_DEVICE
#include "pico.h"
#endif
#ifndef __not_in_flash_func
#define __not_in_flash_func(f) f      // host tests
#endif

void pl_init(pl_t *p, float fs) {
    p->af = 1.0f - expf(-1000.0f / (PL_FAST_MS * fs));
    p->as = 1.0f - expf(-1000.0f / (PL_SLOW_MS * fs));
    // Bilinear transforms.
    float k = tanf((float)M_PI * PL_SURR_HP_HZ / fs);
    p->hp_b0 = 1.0f / (1.0f + k);
    p->hp_a1 = (k - 1.0f) / (k + 1.0f);
    k = tanf((float)M_PI * PL_SURR_LP_HZ / fs);
    float n = 1.0f / (1.0f + (float)M_SQRT2 * k + k * k);
    p->lp_b0 = k * k * n;
    p->lp_b1 = 2.0f * p->lp_b0;
    p->lp_b2 = p->lp_b0;
    p->lp_a1 = 2.0f * (k * k - 1.0f) * n;
    p->lp_a2 = (1.0f - (float)M_SQRT2 * k + k * k) * n;
    pl_clear(p);
}

void __not_in_flash_func(pl_frame)(pl_t *p, float *o, uint32_t fl, uint32_t fr, uint32_t c, uint32_t sl, uint32_t sr) {
    float l = o[fl], r = o[fr], s = l + r, d = l - r;
    for (uint32_t k = 0; k < PL_N; k++) p->g[k] += p->dg[k];
    p->wet += p->dwet;

    float a[PL_N] = { pl_abs(l), pl_abs(r), pl_abs(s), pl_abs(d) };
    for (uint32_t k = 0; k < PL_N; k++) {
        p->ef[k] += (a[k] - p->ef[k]) * p->af;
        p->es[k] += (a[k] - p->es[k]) * p->as;
    }

    float gl = p->g[PL_L], gr = p->g[PL_R], gc = p->g[PL_C], gs = p->g[PL_S];
    float lo = l - 0.5f * (gc * s + gs * d);
    float ro = r - 0.5f * (gc * s - gs * d);
    float co = PL_K * (s - gl * l - gr * r);
    float so = PL_K * (d - gl * l + gr * r);

    // Surround: 100 Hz high-pass, 7 kHz low-pass, 20 ms delay.
    float h = p->hp_b0 * (so - p->hp_x1) - p->hp_a1 * p->hp_y1;
    p->hp_x1 = so;
    p->hp_y1 = h;
    float y = p->lp_b0 * h + p->lp_z1;
    p->lp_z1 = p->lp_b1 * h - p->lp_a1 * y + p->lp_z2;
    p->lp_z2 = p->lp_b2 * h - p->lp_a2 * y;
    uint32_t w = p->dw;
    p->dl[w] = y;
    float sd = PL_K * p->dl[(w - PL_SURR_DELAY) & (PL_DELAY_LINE - 1u)];
    p->dw = (w + 1u) & (PL_DELAY_LINE - 1u);

    float wet = p->wet;
    o[fl] = l + (lo - l) * wet;
    o[fr] = r + (ro - r) * wet;
    o[c] += co * wet;
    o[sl] += sd * wet;
    o[sr] += sd * wet;
}
