// Host tests for the 44.1 <-> 48 kHz USB resampler (src/resample.c).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/resample.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { N_IN = 48000 };
static int32_t in[N_IN * 2], out[N_IN * 2 + 64];

// Resample a sine (fed in uneven chunks, like USB packets), fit the ideal sine at
// the output rate, and return the residual in dB below the signal; also the gain.
static double run(uint32_t fin, uint32_t fout, double f, double *gain_db, uint32_t *n_out) {
    for (int i = 0; i < N_IN; i++) {
        double v = 0.5 * sin(2 * M_PI * f * i / fin);
        in[2 * i] = (int32_t)(v * 2147483647.0);
        in[2 * i + 1] = (int32_t)(-v * 2147483647.0);
    }
    rs_t r;
    rs_setup(&r, fin, fout);
    uint32_t n = 0;
    for (int i = 0; i < N_IN;) {
        int chunk = 40 + rand() % 12;
        if (i + chunk > N_IN) chunk = N_IN - i;
        n += rs_process(&r, &in[2 * i], (uint32_t)chunk, &out[2 * n], (uint32_t)(N_IN * 2 + 32 - n));
        i += chunk;
    }
    *n_out = n;
    // Least-squares fit of a sin + b cos (+ dc) over the settled part, left channel.
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0, yy = 0;
    uint32_t a = 500, b = n - 500;
    for (uint32_t i = a; i < b; i++) {
        double y = out[2 * i] / 2147483648.0, w = 2 * M_PI * f * i / fout;
        double s = sin(w), c = cos(w);
        ss += s * s; cc += c * c; sc += s * c; ys += y * s; yc += y * c; yy += y * y;
    }
    double det = ss * cc - sc * sc;
    double A = (ys * cc - yc * sc) / det, B = (yc * ss - ys * sc) / det;
    double fit = A * A * ss + B * B * cc + 2 * A * B * sc;
    double res = yy - fit;
    *gain_db = 20 * log10(sqrt(A * A + B * B) / 0.5);
    return 10 * log10(fit / fmax(res, 1e-30));
}

int main(void) {
    rs_tables_init();
    printf("resampler 44.1 <-> 48 kHz: tone SNR (residual after fitting the ideal sine), gain, length\n");
    static const double tones[] = { 100, 1000, 5000, 12000, 17000, 18500 };
    for (int dir = 0; dir < 2; dir++) {
        uint32_t fin = dir ? 48000 : 44100, fout = dir ? 44100 : 48000;
        for (unsigned t = 0; t < sizeof tones / sizeof tones[0]; t++) {
            double g;
            uint32_t n;
            double snr = run(fin, fout, tones[t], &g, &n);
            uint32_t expect = (uint32_t)((uint64_t)N_IN * fout / fin);
            printf("  %5u -> %5u Hz  %6.0f Hz: SNR %5.1f dB, gain %+.3f dB, %u frames (expect %u)\n", fin, fout,
                   tones[t], snr, g, n, expect);
            CHECK(snr > 70.0, "SNR %.1f", snr);
            CHECK(fabs(g) < 0.1, "gain %.3f dB", g);
            CHECK(n + 2 >= expect && n <= expect + 2, "length %u vs %u", n, expect);
        }
    }
    if (failures) { printf("RESAMPLER TESTS FAILED: %d\n", failures); return 1; }
    printf("ALL RESAMPLER TESTS PASSED\n");
    return 0;
}
