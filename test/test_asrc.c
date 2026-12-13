// Host tests for the adaptive sample-rate converter (asrc.h). make -C test
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/asrc.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RING 256u
static float ring[RING][2];
#define OUT_MAX (48000 * 8)
static float out[OUT_MAX];

// Fit a sine at f (Hz, at 48 kHz) with free amplitude, phase and offset in
// each 480-sample window of x[a..b) (so wow of a few ppm is not counted);
// returns the residual relative to the tone in dB, and the mean amplitude.
static double snr_db(const float *x, int a, int b, double f, double *amp) {
    double sig = 0, res = 0, am = 0;
    int nw = 0;
    for (int w0 = a; w0 + 480 <= b; w0 += 480, nw++) {
        double sc = 0, ss = 0, s0 = 0;
        for (int i = w0; i < w0 + 480; i++) {
            double w = 2 * M_PI * f * i / 48000.0;
            sc += x[i] * cos(w); ss += x[i] * sin(w); s0 += x[i];
        }
        sc *= 2.0 / 480; ss *= 2.0 / 480; s0 /= 480;
        for (int i = w0; i < w0 + 480; i++) {
            double w = 2 * M_PI * f * i / 48000.0;
            double e = x[i] - (sc * cos(w) + ss * sin(w) + s0);
            res += e * e;
        }
        double A = sqrt(sc * sc + ss * ss);
        sig += A * A / 2 * 480;
        am += A;
    }
    *amp = am / nw;
    return 10 * log10(sig / res);
}

// Run `secs` of a source at fs_in (true rate), tone f, arriving in random
// chunks; nominal ratio from the standard rate. Returns worst |fill error|
// over the last second and the SNR there.
static void run(double fs_true, double fs_nom, double f, double secs, int decimate, double *fill_err,
                double *snr, double *amp, double *ppm_err) {
    static asrc_t a;
    static asrc_hb_t hb = { 0 };
    hb.n = 0;
    double t_src = 0;                 // source frames generated (in source samples)
    uint32_t arrived = 0, src_n = 0;
    int started = 0, n_out = 0;
    double ratio = (decimate ? fs_nom / 2 : fs_nom) / 48000.0;
    int blocks = (int)(secs * 3000);
    *fill_err = 0;
    for (int b = 0; b < blocks; b++) {
        // Frames that have arrived by the end of this block, in chunks of 2..6 frames (DMA/parse timing).
        t_src += 16.0 * fs_true / 48000.0;
        uint32_t due = (uint32_t)t_src + (getenv("NOJIT") ? 2u : (uint32_t)(rand() % 3));   // up to 2 frames early or late
        while (src_n + 2 < due) {
            uint32_t chunk = 1;
            for (uint32_t k = 0; k < chunk; k++, src_n++) {
                float v = (float)(0.5 * sin(2 * M_PI * f * src_n / fs_true));
                float o[2];
                if (decimate) {
                    if (!asrc_hb_feed(&hb, v, -v, o)) continue;
                } else { o[0] = v; o[1] = -v; }
                ring[arrived & (RING - 1)][0] = o[0];
                ring[arrived & (RING - 1)][1] = o[1];
                arrived++;
            }
        }
        if (!started) {
            if (arrived < 64) continue;
            asrc_start(&a, arrived, (float)ratio, 40.0f);
            started = 1;
        }
        if (!getenv("FROZEN") || b < 6000) asrc_update(&a, arrived);
        if (b > blocks - 3000) {
            double e = fabs(asrc_fill(&a, arrived) - 40.0);
            if (e > *fill_err) *fill_err = e;
        }
        if (getenv("TRACE") && b % 300 == 0) printf("    b %d fill %.2f ppm %.1f integ %.2e\n", b, asrc_fill(&a, arrived), a.ppm, a.integ);
        for (int i = 0; i < 16; i++) {
            float y[2];
            asrc_frame(&a, &ring[0][0], 2, RING - 1, 2, y);
            if (n_out < OUT_MAX) out[n_out++] = y[0];
        }
    }
    double fs_eff = decimate ? fs_true / 2 : fs_true;
    *ppm_err = fabs((a.r_nom * (1 + a.integ) - fs_eff / 48000.0) / (fs_eff / 48000.0) * 1e6);
    double f_out = f;    // the tone keeps its frequency in Hz
    *snr = snr_db(out, n_out - 48000, n_out, f_out, amp);
}

int main(void) {
    srand(5);
    asrc_init();
    printf("DC gain of every phase is 1; halfband DC gain 1; rows mirror\n");
    {
        double worst = 0, hb = 0.5;
        for (uint32_t p = 0; p < ASRC_ROWS; p++) {
            double s = 0;
            for (uint32_t j = 0; j < ASRC_TAPS; j++) s += asrc_tab[p][j];
            if (fabs(s - 1) > worst) worst = fabs(s - 1);
        }
        // The middle row is its own mirror; coefficients are continuous across it.
        double sym = 0;
        for (uint32_t j = 0; j < ASRC_TAPS; j++)
            if (fabs(asrc_tab[ASRC_PHASES / 2][j] - asrc_tab[ASRC_PHASES / 2][ASRC_TAPS - 1 - j]) > sym)
                sym = fabs(asrc_tab[ASRC_PHASES / 2][j] - asrc_tab[ASRC_PHASES / 2][ASRC_TAPS - 1 - j]);
        float c0[ASRC_TAPS], c1[ASRC_TAPS];
        asrc_coefs(0x7FFFFFFFu, c0);
        asrc_coefs(0x80000000u, c1);
        for (uint32_t j = 0; j < ASRC_TAPS; j++)
            if (fabs(c0[j] - c1[j]) > sym) sym = fabs(c0[j] - c1[j]);
        CHECK(sym < 1e-6, "mirror mismatch %g", sym);
        for (uint32_t k = 0; k < ASRC_HB_PAIRS; k++) hb += 2 * asrc_hb[k];
        CHECK(worst < 1e-6 && fabs(hb - 1) < 1e-4, "phase DC error %g, halfband %g", worst, hb);
    }
    struct { double fs, nom; int dec; } cases[] = {
        { 48000 * (1 + 150e-6), 48000, 0 }, { 48000 * (1 - 400e-6), 48000, 0 },
        { 44100 * (1 + 100e-6), 44100, 0 }, { 32000 * (1 - 50e-6), 32000, 0 },
        { 96000 * (1 + 80e-6), 96000, 1 }, { 88200 * (1 - 200e-6), 88200, 1 },
    };
    const double tones[] = { 1000, 10000, 15000 };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        for (unsigned t = 0; t < 3; t++) {
            double f = tones[t];
            if (f > cases[c].nom * (cases[c].dec ? 0.21 : 0.42)) continue;
            double fe, snr, amp, ppm;
            run(cases[c].fs, cases[c].nom, f, 6.0, cases[c].dec, &fe, &snr, &amp, &ppm);
            printf("  %6.0f Hz %+5.0f ppm, %5.0f Hz tone: SNR %5.1f dB, gain %+.3f dB, fill within %.2f, ratio error %.1f ppm\n",
                   cases[c].nom, (cases[c].fs / cases[c].nom - 1) * 1e6, f, snr, 20 * log10(amp / 0.5), fe, ppm);
            CHECK(snr > (f < 5000 ? 85 : 70), "SNR %.1f", snr);
            CHECK(fabs(20 * log10(amp / 0.5)) < 0.05, "gain");
            CHECK(fe < 3.0, "fill error %.2f", fe);
            CHECK(ppm < 5.0, "ratio error %.1f ppm", ppm);
        }
    }
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL ASRC TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
