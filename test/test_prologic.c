// Host tests for the Pro Logic decoder (prologic.h): steering of each encoded
// direction, the passive matrix for uncorrelated stereo, the surround's band
// and delay, the cross-fade in and out, and silence.
// Build and run: make -C test
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/board_config.h"
#include "../src/prologic.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { FL, FR, C, LFE, SL, SR, NO };
static const char *const names[NO] = { "L", "R", "C", "LFE", "SL", "SR" };

static pl_t pl;
#define MAXF 96000
static float out[NO][MAXF];

// Lt/Rt source: frame n -> lt, rt.
typedef void (*src_fn)(uint32_t n, float *lt, float *rt);

// Run n frames through the decoder (`active` throughout), from frame `n0` of
// the source, into out[][0..n).
static void run(src_fn src, uint32_t n0, uint32_t n, bool active) {
    for (uint32_t b = 0; b < n / BLOCK_FRAMES; b++) {
        bool on = pl_block_begin(&pl, active, BLOCK_FRAMES);
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            uint32_t i = b * BLOCK_FRAMES + f;
            float o[NO] = { 0 };
            src(n0 + i, &o[FL], &o[FR]);
            if (on) pl_frame(&pl, o, FL, FR, C, SL, SR);
            for (int c = 0; c < NO; c++) out[c][i] = o[c];
        }
        if (on) pl_block_end(&pl);
    }
}

static double rms(const float *x, uint32_t a, uint32_t b) {
    double s = 0;
    for (uint32_t i = a; i < b; i++) s += (double)x[i] * x[i];
    return sqrt(s / (double)(b - a));
}

static double db(double x) { return 20.0 * log10(x > 1e-12 ? x : 1e-12); }

static double tone(uint32_t n, double f) { return sin(2.0 * M_PI * f * n / AUDIO_FS); }

// The encoder: a sine at -12 dBFS from one direction (A/52 / Dolby Surround
// matrix; the surround's +/-90 degree shifts are left out: in phase opposition
// it decodes the same).
static double enc_f = 1000.0;
static const float A = 0.25f;
static void src_left(uint32_t n, float *l, float *r) { *l = A * (float)tone(n, enc_f); *r = 0.0f; }
static void src_right(uint32_t n, float *l, float *r) { *l = 0.0f; *r = A * (float)tone(n, enc_f); }
static void src_centre(uint32_t n, float *l, float *r) { *l = *r = PL_K * A * (float)tone(n, enc_f); }
static void src_surround(uint32_t n, float *l, float *r) { *l = PL_K * A * (float)tone(n, enc_f); *r = -*l; }
static void src_silence(uint32_t n, float *l, float *r) { (void)n; *l = *r = 0.0f; }

// Uncorrelated noise, -15 dBFS rms per side.
static float noise(void) { return ((float)rand() / (float)RAND_MAX - 0.5f) * 0.6f; }
static void src_noise(uint32_t n, float *l, float *r) { (void)n; *l = noise(); *r = noise(); }

// Steady 1 kHz from one direction: after 300 ms, that output carries it at
// full level and every other output is at least `sep` dB down.
static void steer_case(const char *what, src_fn src, int want, double want_rms, double sep) {
    pl_init(&pl, (float)AUDIO_FS);
    enc_f = 1000.0;
    uint32_t n = 24000;                      // 500 ms
    run(src, 0, n, true);
    uint32_t a = 14400, b = n;               // the last 200 ms
    double own = rms(out[want], a, b), worst = 0;
    int wc = -1;
    for (int c = 0; c < NO; c++) {
        if (c == want || (want == SL && c == SR) || (want == SR && c == SL)) continue;
        double v = rms(out[c], a, b);
        if (v > worst) { worst = v; wc = c; }
    }
    printf("  %-8s -> %-2s %.4f rms (want %.4f), next loudest %s %.1f dB down\n", what, names[want], own, want_rms,
           wc >= 0 ? names[wc] : "-", db(own) - db(worst));
    CHECK(fabs(own - want_rms) < 0.05 * want_rms, "%s level %.4f", what, own);
    CHECK(db(own) - db(worst) > sep, "%s separation %.1f dB", what, db(own) - db(worst));
}

static void test_steering(void) {
    printf("Steering: each encoded direction plays from its own speaker\n");
    const double r = A / sqrt(2.0);          // rms of a sine of amplitude A
    steer_case("left", src_left, FL, r, 40.0);
    steer_case("right", src_right, FR, r, 40.0);
    steer_case("centre", src_centre, C, r, 40.0);
    // The surround: both sides at -3 dB, band-limited (1 kHz: a little under 0 dB).
    steer_case("surround", src_surround, SL, r * PL_K, 30.0);
    CHECK(rms(out[SL], 14400, 24000) == rms(out[SR], 14400, 24000), "SL and SR differ");
}

static void test_passive(void) {
    printf("Uncorrelated stereo: passive matrix (L, R full; C and S each -3 dB of the pair)\n");
    pl_init(&pl, (float)AUDIO_FS);
    srand(7);
    uint32_t n = 48000;
    run(src_noise, 0, n, true);
    uint32_t a = 24000;
    double l = rms(out[FL], a, n), r = rms(out[FR], a, n), c = rms(out[C], a, n), s = rms(out[SL], a, n);
    double in = 0.6 / sqrt(12.0);            // rms of the uniform noise
    printf("  L %.1f R %.1f C %.1f SL %.1f dB relative to the input\n", db(l / in), db(r / in), db(c / in),
           db(s / in));
    // A little steering is fine (noise wanders); the passive matrix is within 1.5 dB.
    CHECK(fabs(db(l / in)) < 1.5 && fabs(db(r / in)) < 1.5, "L/R %.1f %.1f dB", db(l / in), db(r / in));
    CHECK(fabs(db(c / in)) < 1.5, "C %.1f dB (passive: 0 dB)", db(c / in));
    // S = (L - R) / sqrt 2 (0 dB) band-limited to 100 Hz - 7 kHz (~ -1.7 dB of white
    // noise to 24 kHz... measured below) then -3 dB to each side.
    CHECK(db(s / in) < -4.0 && db(s / in) > -10.0, "SL %.1f dB", db(s / in));
    for (int k = 0; k < NO; k++) CHECK(!isnan(rms(out[k], 0, n)), "%s NaN", names[k]);
}

static void test_surround_band_delay(void) {
    printf("Surround: 100 Hz - 7 kHz and delayed 20 ms\n");
    static const double f[] = { 40, 100, 1000, 7000, 14000 };
    double lv[5];
    for (int k = 0; k < 5; k++) {
        pl_init(&pl, (float)AUDIO_FS);
        enc_f = f[k];
        run(src_surround, 0, 24000, true);
        lv[k] = db(rms(out[SL], 14400, 24000) / (A / sqrt(2.0) * PL_K));
        printf("  %5.0f Hz: %+.1f dB\n", f[k], lv[k]);
    }
    CHECK(lv[0] < -6.0, "40 Hz %.1f dB", lv[0]);
    CHECK(lv[1] < -2.0 && lv[1] > -4.5, "100 Hz %.1f dB (corner: -3)", lv[1]);
    CHECK(fabs(lv[2]) < 0.5, "1 kHz %.1f dB", lv[2]);
    CHECK(lv[3] < -2.0 && lv[3] > -4.5, "7 kHz %.1f dB (corner: -3)", lv[3]);
    CHECK(lv[4] < -10.0, "14 kHz %.1f dB", lv[4]);

    // A surround burst starting at frame 0: SL stays silent for 20 ms.
    pl_init(&pl, (float)AUDIO_FS);
    enc_f = 1000.0;
    run(src_surround, 0, 4800, true);
    uint32_t first = 0;
    while (first < 4800 && fabsf(out[SL][first]) < 1e-4f) first++;
    printf("  first surround sound at %.2f ms\n", first * 1000.0 / AUDIO_FS);
    CHECK(first >= PL_SURR_DELAY && first < PL_SURR_DELAY + 48, "first at frame %u", first);
}

static void test_switch_speed(void) {
    printf("Steering follows a change of direction within tens of milliseconds\n");
    pl_init(&pl, (float)AUDIO_FS);
    enc_f = 1000.0;
    run(src_centre, 0, 24000, true);         // dialogue...
    run(src_left, 24000, 4800, true);        // ...then an effect, hard left
    // 30-100 ms after the change, the centre has let go of it.
    double l = rms(out[FL], 1440, 4800), c = rms(out[C], 1440, 4800);
    printf("  30-100 ms after: L %.4f, C %.1f dB below\n", l, db(l) - db(c));
    CHECK(db(l) - db(c) > 20.0, "centre leak %.1f dB", db(l) - db(c));
}

static void test_fade(void) {
    printf("Cross-fade: in and out over 50 ms; out is bit-exact stereo, nothing runs\n");
    pl_init(&pl, (float)AUDIO_FS);
    enc_f = 1000.0;
    run(src_centre, 0, 9600, true);          // 200 ms on: fully in
    double c_on = rms(out[C], 4800, 9600);
    run(src_centre, 9600, 1600, false);      // 33 ms into the fade out
    double c_mid = rms(out[C], 1440, 1600);
    run(src_centre, 11200, 1600, false);     // past the end of the fade (2400 frames)
    run(src_centre, 12800, 4800, false);
    int exact = 0;
    for (uint32_t i = 0; i < 4800; i++) {
        float l, r;
        src_centre(12800 + i, &l, &r);
        exact += out[FL][i] == l && out[FR][i] == r && out[C][i] == 0.0f && out[SL][i] == 0.0f;
    }
    printf("  C on %.4f, mid fade %.4f; %u of 4800 frames exact after\n", c_on, c_mid, exact);
    CHECK(c_mid < c_on * 0.6 && c_mid > c_on * 0.05, "mid fade %.4f of %.4f", c_mid, c_on);
    CHECK(exact == 4800, "only %d frames passed through", exact);
    CHECK(pl.idle, "decoder still running");
    // Back in: no pop (no sample step bigger than the signal's own).
    run(src_centre, 17600, 4800, true);
    float worst = 0;
    for (uint32_t i = 1; i < 4800; i++) worst = fmaxf(worst, fabsf(out[C][i] - out[C][i - 1]));
    CHECK(worst < 2.0f * A * (float)(2 * M_PI * 1000.0 / AUDIO_FS), "C step %.4f", worst);
}

static void test_silence(void) {
    printf("Silence: no steering, no NaN, outputs exactly zero\n");
    pl_init(&pl, (float)AUDIO_FS);
    run(src_silence, 0, 48000, true);
    int nz = 0;
    for (int c = 0; c < NO; c++)
        for (uint32_t i = 0; i < 48000; i++) nz += out[c][i] != 0.0f;
    CHECK(nz == 0, "%d non-zero samples", nz);
    // A tone that stops: the decay is clean (no NaN, envelopes reach zero without trouble).
    pl_init(&pl, (float)AUDIO_FS);
    run(src_left, 0, 4800, true);
    run(src_silence, 0, 96000, true);
    for (int k = 0; k < PL_N; k++) CHECK(isfinite(pl.ef[k]) && isfinite(pl.es[k]), "envelope %d", k);
    for (int c = 0; c < NO; c++) CHECK(isfinite(rms(out[c], 0, 96000)), "%s", names[c]);
}

int main(void) {
    test_steering();
    test_passive();
    test_surround_band_delay();
    test_switch_speed();
    test_fade();
    test_silence();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PRO LOGIC TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
