#include "asrc.h"

#include <math.h>

// In RAM (not const): core 1 reads them while core 0 may be writing flash.
float asrc_tab[ASRC_ROWS][ASRC_TAPS];
float asrc_hb[ASRC_HB_PAIRS];

// Zeroth-order modified Bessel function (series), for the Kaiser window.
static double bessel_i0(double x) {
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 40; k++) {
        t *= (x / (2.0 * k)) * (x / (2.0 * k));
        s += t;
    }
    return s;
}

static double kaiser(double u, double beta) {    // u in [-1, 1]
    if (u <= -1.0 || u >= 1.0) return 0.0;
    return bessel_i0(beta * sqrt(1.0 - u * u)) / bessel_i0(beta);
}

static double sinc(double x) {
    if (fabs(x) < 1e-12) return 1.0;
    return sin(M_PI * x) / (M_PI * x);
}

void asrc_init(void) {
    const double beta = 7.86;                   // about 80 dB
    for (uint32_t p = 0; p < ASRC_ROWS; p++) {
        double sum = 0.0, v[ASRC_TAPS];
        for (uint32_t j = 0; j < ASRC_TAPS; j++) {
            double tau = (double)p / ASRC_PHASES + (double)(ASRC_HALF - 1u) - (double)j;
            v[j] = sinc(tau) * kaiser(tau / ASRC_HALF, beta);
            sum += v[j];
        }
        for (uint32_t j = 0; j < ASRC_TAPS; j++) asrc_tab[p][j] = (float)(v[j] / sum);
    }
    // Halfband: h[n] = 0.5 sinc(n / 2) w(n), n odd; DC gain 1.
    double sum = 0.5;
    double hb[ASRC_HB_PAIRS];
    for (uint32_t k = 0; k < ASRC_HB_PAIRS; k++) {
        double n = 2.0 * k + 1.0;
        hb[k] = 0.5 * sinc(n / 2.0) * kaiser(n / (2.0 * ASRC_HB_PAIRS), beta);
        sum += 2.0 * hb[k];
    }
    for (uint32_t k = 0; k < ASRC_HB_PAIRS; k++) asrc_hb[k] = (float)(hb[k] / sum);
}
