// Host tests for the AC-3 decoder (src/ac3.c).
//
//   ./test_ac3                      internal checks: the fast inverse transform
//                                   against the definition, and perfect
//                                   reconstruction through long and short blocks
//   ./test_ac3 in.ac3 out.f32       decode a raw AC-3 stream to 6-channel float
//                                   (FL FR C LFE SL SR), for ac3_ref.py to compare
//                                   with ffmpeg
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ac3.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

// Forward transform from clause 7.2.3: X[k] = -2/N sum x[n] cos(2pi/4N (2n+1)(2k+1) + pi/4 (2k+1)(1+a)).
static void fwd(const double *x, int N, int alpha, double *X) {
    for (int k = 0; k < N / 2; k++) {
        double s = 0;
        for (int n = 0; n < N; n++)
            s += x[n] * cos(2 * M_PI / (4.0 * N) * (2 * n + 1) * (2 * k + 1) + M_PI / 4 * (2 * k + 1) * (1 + alpha));
        X[k] = -2.0 / N * s;
    }
}

static double win512(int n) { return n < 256 ? window[n] : window[511 - n]; }

// The unwindowed fast IMDCT must equal minus the definition
// sum X[k] cos(2pi/N (k + 1/2)(n + N/4 + 1/2)).
static void test_core(void) {
    printf("fast IMDCT (512 and 256) matches the transform definition\n");
    for (int N = 512; N >= 256; N /= 2) {
        float X[256], s[512];
        for (int k = 0; k < N / 2; k++) X[k] = (float)(rand() % 2001 - 1000) / 1000.0f;
        imdct_core(X, s, N);
        double err = 0;
        for (int n = 0; n < N; n++) {
            double r = 0;
            for (int k = 0; k < N / 2; k++) r += X[k] * cos(2 * M_PI / N * (k + 0.5) * (n + N / 4.0 + 0.5));
            err = fmax(err, fabs(s[n] + r));     // the specification's algorithm gives -1 x the sum
        }
        printf("  N=%d: max error %.2e\n", N, err);
        CHECK(err < 1e-3, "N=%d error %g", N, err);
    }
}

// Encode a signal with the forward transform (random block switching), decode
// with imdct(): the output must equal the input one block later.
static void test_tdac(void) {
    printf("long and short blocks reconstruct the signal (TDAC), random block switching\n");
    enum { NB = 40 };
    static double sig[(NB + 2) * 256];
    for (int i = 0; i < (NB + 2) * 256; i++)
        sig[i] = 0.4 * sin(i * 0.031) + 0.3 * sin(i * 0.47 + 1) + 0.2 * ((rand() % 2001) / 1000.0 - 1);
    float delay[256] = { 0 }, out[256];
    double maxerr = 0;
    int shorts = 0;
    for (int b = 0; b < NB; b++) {
        double x[512], X[256];
        for (int n = 0; n < 512; n++) x[n] = sig[b * 256 + n] * win512(n);
        int sw = b > 2 && (rand() & 1);
        shorts += sw;
        if (!sw) {
            fwd(x, 512, 0, X);
        } else {
            double X1[128], X2[128];
            fwd(x, 256, -1, X1);
            fwd(x + 256, 256, 1, X2);
            for (int k = 0; k < 128; k++) { X[2 * k] = X1[k]; X[2 * k + 1] = X2[k]; }
        }
        float Xf[256];
        for (int k = 0; k < 256; k++) Xf[k] = (float)X[k];
        imdct(Xf, sw, delay, out);
        if (b > 0)
            for (int n = 0; n < 256; n++) maxerr = fmax(maxerr, fabs(out[n] - sig[b * 256 + n]));
    }
    printf("  %d of %d blocks short, max reconstruction error %.2e\n", shorts, NB, maxerr);
    CHECK(maxerr < 1e-4, "reconstruction error %g", maxerr);
}

static void test_tables(void) {
    printf("tables: banding, frame sizes\n");
    CHECK(bndtab[49] == 229 && bndsz[49] == 24 && masktab[252] == 49 && masktab[253] == 0 && masktab[28] == 28 &&
          masktab[31] == 29 && masktab[127] == 44 && masktab[160] == 46, "banding");
    CHECK(ac3_words(1, 37) == 1394 && ac3_words(1, 0) == 69 && ac3_words(0, 30) == 896 && ac3_words(2, 36) == 1920,
          "frame sizes");
}

static int decode_file(const char *in, const char *outp) {
    FILE *f = fopen(in, "rb");
    if (!f) { perror(in); return 1; }
    static uint8_t data[1 << 24];
    size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    FILE *o = fopen(outp, "wb");
    static ac3_dec_t d;
    d.drc = getenv("AC3_DRC") != NULL;
    ac3_reset(&d);
    if (getenv("AC3_NODITHER")) d.dither_gain = 0.0f;
    size_t p = 0;
    int frames = 0, errors = 0;
    static float pcm[AC3_OUT_N][256];
    while (p + 6 <= n) {
        int fs, sz = ac3_frame_size(data + p, (int)(n - p), &fs);
        if (!sz) { p++; continue; }
        ac3_err_t e = ac3_frame_begin(&d, data + p, (int)(n - p));
        for (int b = 0; b < 6; b++) {
            if (e == AC3_OK) e = ac3_block(&d, b, pcm);
            if (e != AC3_OK) memset(pcm, 0, sizeof pcm);
            for (int i = 0; i < 256; i++) {
                float fr[AC3_OUT_N];
                for (int c = 0; c < AC3_OUT_N; c++) fr[c] = pcm[c][i];
                fwrite(fr, sizeof fr, 1, o);
            }
        }
        if (e != AC3_OK) {
            errors++;
            fprintf(stderr, "frame %d: error %d\n", frames, e);
            float g = d.dither_gain;
            ac3_reset(&d);
            d.dither_gain = g;
        }
        frames++;
        p += (size_t)sz;
    }
    fclose(o);
    fprintf(stderr, "%d frames, %d errors, acmod %d lfe %d %d Hz %d kbit/s\n", frames, errors, d.acmod, d.lfeon,
            d.fs, d.bitrate);
    return errors ? 2 : 0;
}

int main(int argc, char **argv) {
    ac3_tables_init();
    if (argc == 3) return decode_file(argv[1], argv[2]);
    test_tables();
    test_core();
    test_tdac();
    if (failures) { printf("AC-3 TESTS FAILED: %d\n", failures); return 1; }
    printf("ALL AC-3 TESTS PASSED\n");
    return 0;
}
