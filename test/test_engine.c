// Host tests for the core-1 mixer engine (process_block).
// Build and run: make -C test
#define __not_in_flash_func(f) f
#define tight_loop_contents() do {} while (0)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/i2s.h"
uint32_t i2s_rx_ring[RING_WORDS];
uint32_t i2s_tx_ring[RING_WORDS];
uint32_t i2s_rx_frame_pos(void) { return 0; }
uint32_t i2s_tx_frame_pos(void) { return 0; }

#include "../src/audio_engine.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

// Input samples per frame/channel; packed into the raw ring the way the PIO
// would deliver them before every block.
static int32_t rx_s[RING_FRAMES][N_HW_IN];

static void reset_params(void) {
    engine_usb_play_ch = 2;
    engine_usb_rec_ch = 6;
    memset((void *)&engine_params, 0, sizeof engine_params);
    for (uint32_t o = 0; o < N_DST; o++) engine_params.out_src[o] = SIG_NONE;
    memset((void *)&engine_stats, 0, sizeof engine_stats);
    memset(cur_send, 0, sizeof cur_send);
    engine_init();
}

static int32_t s24(int32_t v) { return (int32_t)((uint32_t)v << 8); }   // 24-bit -> left-justified

// Channel ch = data line * 2 + (0 left, 1 right).
static int32_t *rx_ch(uint32_t frame, uint32_t ch) { return &rx_s[frame % RING_FRAMES][ch]; }
static int32_t tx_ch(uint32_t frame, uint32_t ch) {
    int32_t s[N_HW_OUT];
    i2s_unpack_frame(&i2s_tx_ring[(frame % RING_FRAMES) * RAW_WORDS_PER_FRAME], s);
    return s[ch];
}

// Run n blocks; rx block b is written to tx block b (same frames) for easy comparison.
static uint32_t blk_counter;
static void run_blocks(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t b = blk_counter++ % RING_BLOCKS;
        for (uint32_t f = 0; f < RING_FRAMES; f++)
            i2s_pack_frame(rx_s[f], &i2s_rx_ring[f * RAW_WORDS_PER_FRAME]);
        process_block(b, b);
    }
}

static void fill_rx_random(uint32_t ch, int32_t amp) {
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        *rx_ch(f, ch) = s24((rand() % (2 * amp + 1)) - amp);
}

static void test_unity_passthrough(void) {
    printf("unity passthrough (in1 -> main L -> out1) is bit-exact\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    fill_rx_random(0, 0x7FFFFF);
    engine_params.in_gain[0] = 1.0f;
    engine_params.send[0][0] = 1.0f;
    engine_params.out_src[0] = SIG_BUS(0);
    engine_params.out_gain[0] = 1.0f;
    engine_init();
    run_blocks(700);   // past the 600-block fade-in
    CHECK(engine_faded_in(), "fade-in not complete");
    int bad = 0;
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        if (tx_ch(f, 0) != *rx_ch(f, 0)) bad++;
    CHECK(bad == 0, "%d of %u samples differ", bad, RING_FRAMES);
    CHECK(engine_stats.clipped == 0, "clipped %u", engine_stats.clipped);
}

static void test_sum_and_gain(void) {
    printf("two inputs sum; 0.5 gain halves exactly; muted input contributes nothing\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    fill_rx_random(1, 0x3FFFFF);            // in2
    fill_rx_random(8, 0x3FFFFF);            // in9 (data line 5, left)
    fill_rx_random(15, 0x3FFFFF);           // in16, muted
    engine_params.in_gain[1] = 1.0f;
    engine_params.in_gain[8] = 1.0f;
    engine_params.in_gain[15] = 0.0f;
    engine_params.send[1][1] = 1.0f;        // main R
    engine_params.send[8][1] = 1.0f;
    engine_params.send[15][1] = 1.0f;
    engine_params.out_src[9] = SIG_BUS(1);  // out10 (DAC line 5, right) = main R
    engine_params.out_gain[9] = 0.5f;
    engine_init();
    run_blocks(700);
    int bad = 0;
    for (uint32_t f = 0; f < RING_FRAMES; f++) {
        int64_t want = ((int64_t)*rx_ch(f, 1) + *rx_ch(f, 8)) / 2;
        want &= ~(int64_t)0xFF;
        int64_t got = tx_ch(f, 9);
        if (llabs(got - want) > 256) bad++;
    }
    CHECK(bad == 0, "%d samples differ", bad);
}

static void test_clip(void) {
    printf("overload clips to full scale and is counted\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 0) = s24(0x700000); *rx_ch(f, 1) = s24(0x700000); }
    engine_params.in_gain[0] = engine_params.in_gain[1] = 1.0f;
    engine_params.send[0][0] = engine_params.send[1][0] = 1.0f;
    engine_params.out_src[0] = SIG_BUS(0);
    engine_params.out_gain[0] = 1.0f;
    engine_init();
    run_blocks(700);
    CHECK(tx_ch(5, 0) == (int32_t)0x7FFFFF00, "got %08x", (unsigned)tx_ch(5, 0));
    CHECK(engine_stats.clipped > 0, "no clips counted");
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 0) = s24(-0x700000); *rx_ch(f, 1) = s24(-0x700000); }
    run_blocks(8);
    CHECK(tx_ch(5, 0) == (int32_t)0x80000000, "neg got %08x", (unsigned)tx_ch(5, 0));
}

static void test_output_ceiling(void) {
    printf("output ceiling (speaker limit) holds peaks at the set level; other outputs unaffected\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 0) = s24((f & 1) ? 0x600000 : -0x600000);   // 0.75 FS
    engine_params.in_gain[0] = 1.0f;
    engine_params.out_src[0] = engine_params.out_src[1] = 0;
    engine_params.out_gain[0] = engine_params.out_gain[1] = 1.0f;
    engine_params.out_ceil[0] = 0.5f;            // -6 dBFS
    engine_init();
    run_blocks(700);
    int32_t lim = (int32_t)(0.5 * 2147483648.0) & (int32_t)0xFFFFFF00;
    CHECK(tx_ch(5, 0) == lim || tx_ch(5, 0) == -lim, "limited got %08x", (unsigned)tx_ch(5, 0));
    CHECK(tx_ch(6, 0) == -tx_ch(5, 0), "symmetry %08x %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(6, 0));
    CHECK(tx_ch(5, 1) == s24(-0x600000) || tx_ch(5, 1) == s24(0x600000), "unlimited got %08x", (unsigned)tx_ch(5, 1));
    engine_params.out_ceil[0] = 0.0f;            // off
    run_blocks(2);
    CHECK(tx_ch(5, 0) == tx_ch(5, 1), "off: %08x vs %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(5, 1));
}

static double sine(uint32_t n) { return sin(2.0 * M_PI * 1000.0 * n / AUDIO_FS); }

// Feed a 1 kHz sine on in1 continuously for `blocks` blocks, recording out1.
static uint32_t sample_n;
static void run_sine(int blocks, float *out, size_t *n_out, size_t cap) {
    for (int i = 0; i < blocks; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++)
            *rx_ch(b * BLOCK_FRAMES + f, 0) = s24((int32_t)(sine(sample_n++) * 0x3FFFFF));
        run_blocks(1);
        for (uint32_t f = 0; f < BLOCK_FRAMES && *n_out < cap; f++)
            out[(*n_out)++] = (float)tx_ch(b * BLOCK_FRAMES + f, 0) / 2147483648.0f;
    }
}

static void test_smooth_gain_change(void) {
    printf("gain change is smooth (~5 ms time constant) and lands exactly on target\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    engine_params.in_gain[0] = 0.0f;
    engine_params.send[0][0] = 1.0f;
    engine_params.out_src[0] = SIG_BUS(0);
    engine_params.out_gain[0] = 1.0f;
    engine_init();
    static float out[20000];
    size_t n = 0;
    run_sine(700, out, &n, 0);           // fade-in done, input silent
    engine_params.in_gain[0] = 1.0f;     // 0 -> unity jump
    n = 0;
    run_sine(250, out, &n, sizeof out / sizeof out[0]);
    // Envelope: peak per 1 ms window must not jump by more than ~25% of full swing.
    float prev = 0.0f, max_jump = 0.0f;
    for (size_t w = 0; w + 48 <= n; w += 48) {
        float pk = 0.0f;
        for (size_t i = w; i < w + 48; i++) pk = fmaxf(pk, fabsf(out[i]));
        max_jump = fmaxf(max_jump, pk - prev);
        prev = pk;
    }
    CHECK(max_jump < 0.25f * 0.5f, "envelope jumped %.3f per ms", max_jump);
    float pk_end = 0.0f;
    for (size_t i = n - 96; i < n; i++) pk_end = fmaxf(pk_end, fabsf(out[i]));
    CHECK(fabsf(pk_end - 0.5f) < 0.01f, "settled peak %.4f (want 0.5)", pk_end);
    CHECK(cur_in[0] == 1.0f, "gain did not land exactly on 1.0 (%.9f)", cur_in[0]);
}

static void test_source_switch(void) {
    printf("output source switch fades through silence (no click)\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 1) = s24(-0x3FFFFF);   // in2: DC negative
    engine_params.in_gain[0] = engine_params.in_gain[1] = 1.0f;
    engine_params.out_src[0] = 0;          // direct in1 (sine)
    engine_params.out_gain[0] = 1.0f;
    engine_init();
    static float out[20000];
    size_t n = 0;
    run_sine(700, out, &n, 0);
    n = 0;
    run_sine(2, out, &n, sizeof out / sizeof out[0]);
    engine_params.out_src[0] = 1;          // switch to in2 (DC)
    run_sine(60, out, &n, sizeof out / sizeof out[0]);
    float max_step = 0.0f;
    for (size_t i = 1; i < n; i++) max_step = fmaxf(max_step, fabsf(out[i] - out[i - 1]));
    // Sine at 0.5 amplitude moves at most ~0.065 per sample; a hard switch to -0.5 DC would step ~1.0.
    CHECK(max_step < 0.1f, "max sample step %.3f", max_step);
    CHECK(fabsf(out[n - 1] + 0.5f) < 0.01f, "final %.4f (want -0.5)", out[n - 1]);
}

static void test_usb_paths(void) {
    printf("USB playback reaches the mix; USB record ring carries the routed signal\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    engine_params.in_gain[N_HW_IN] = 1.0f;            // USB L
    engine_params.send[N_HW_IN][0] = 1.0f;            // -> main L
    engine_params.out_src[0] = SIG_BUS(0);
    engine_params.out_gain[0] = 1.0f;
    engine_params.out_src[N_HW_OUT + 0] = SIG_BUS(0); // USB rec 1 = main L
    engine_params.out_gain[N_HW_OUT + 0] = 1.0f;
    engine_init();
    int32_t blk[BLOCK_FRAMES * 2];
    for (int b = 0; b < 700; b++) {
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) { blk[f * 2] = s24(0x123456); blk[f * 2 + 1] = s24(-0x654321); }
        spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 2);
        run_blocks(1);
        int32_t rec[BLOCK_FRAMES * 6];
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 6);
        if (b == 699) {
            CHECK(rec[0] == s24(0x123456), "rec ch1 %08x", (unsigned)rec[0]);
            CHECK(rec[1] == 0, "rec ch2 should be silent (%08x)", (unsigned)rec[1]);
        }
    }
    CHECK(tx_ch(3, 0) == s24(0x123456), "out1 %08x", (unsigned)tx_ch(3, 0));
    CHECK(engine_stats.usb_rec_overruns == 0, "rec overruns %u", engine_stats.usb_rec_overruns);

    engine_usb_play_active = true;                     // starved: underruns counted, output silent
    run_blocks(4);
    CHECK(engine_stats.usb_play_underruns == 4, "underruns %u", engine_stats.usb_play_underruns);
    engine_usb_play_active = false;
}

static void test_meters(void) {
    printf("meters hold the block peak\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 13) = s24(f == 10 ? 0x400000 : 0);
    engine_params.in_gain[13] = 1.0f;
    engine_init();
    memset((void *)&engine_meters, 0, sizeof engine_meters);
    run_blocks(RING_BLOCKS);
    CHECK(fabsf(engine_meters.src[13] - 0.5f) < 1e-6f, "peak %.6f", engine_meters.src[13]);
}

// Reference: build the raw words bit by bit straight from the I2S definition.
static void ref_pack(const int32_t *smp, uint32_t *raw) {
    memset(raw, 0, RAW_WORDS_PER_FRAME * 4);
    for (uint32_t t = 0; t < I2S_FRAME_BITS; t++) {          // bit-time
        uint32_t slot = t / 32, bit = 31 - (t % 32);          // MSB first
        uint32_t byte = 0;
        for (uint32_t l = 0; l < I2S_LANES; l++)
            byte |= (((uint32_t)smp[l * 2 + slot] >> bit) & 1u) << l;
        raw[t / 4] |= byte << (24 - 8 * (t % 4));             // first bit-time in top byte
    }
}

static void test_bit_transpose(void) {
    printf("8-line bit transpose matches the I2S bit order, both directions\n");
    int bad = 0;
    for (int it = 0; it < 2000; it++) {
        int32_t smp[N_HW_IN], back[N_HW_IN];
        uint32_t ref[RAW_WORDS_PER_FRAME], raw[RAW_WORDS_PER_FRAME];
        for (uint32_t c = 0; c < N_HW_IN; c++) smp[c] = (int32_t)(((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ ((uint32_t)rand() << 31));
        ref_pack(smp, ref);
        i2s_pack_frame(smp, raw);
        if (memcmp(ref, raw, sizeof raw)) bad++;
        i2s_unpack_frame(ref, back);
        if (memcmp(smp, back, sizeof back)) bad++;
    }
    CHECK(bad == 0, "%d mismatches", bad);
}

static void test_usb_channel_counts(void) {
    printf("USB channel counts follow the run-time configuration; 0 = reconfiguring\n");
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    engine_usb_play_ch = 4;
    engine_usb_rec_ch = 10;
    engine_params.in_gain[N_HW_IN + 3] = 1.0f;          // USB play ch4
    engine_params.out_src[N_HW_OUT + 9] = (int16_t)(N_HW_IN + 3);   // rec ch10 = play ch4 direct
    engine_params.out_gain[N_HW_OUT + 9] = 1.0f;
    engine_params.out_src[N_HW_OUT + 0] = (int16_t)(N_HW_IN + 3);
    engine_params.out_gain[N_HW_OUT + 0] = 1.0f;
    engine_init();
    int32_t blk[BLOCK_FRAMES * 4], rec[BLOCK_FRAMES * 10];
    for (int b = 0; b < 700; b++) {
        for (uint32_t i = 0; i < BLOCK_FRAMES * 4; i++) blk[i] = (i % 4 == 3) ? s24(0x0ABCDE) : s24(0x111111);
        spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 4);
        run_blocks(1);
        CHECK(spsc_count(&usb_rec_ring) == BLOCK_FRAMES * 10, "rec ring %u", spsc_count(&usb_rec_ring));
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 10);
    }
    CHECK(rec[9] == s24(0x0ABCDE) && rec[0] == s24(0x0ABCDE), "rec %08x %08x", (unsigned)rec[0], (unsigned)rec[9]);
    CHECK(rec[1] == 0, "rec ch2 %08x", (unsigned)rec[1]);

    // Reconfiguring: engine produces no record data and flushes playback.
    spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 4);
    engine_usb_play_ch = 0;
    engine_usb_rec_ch = 0;
    run_blocks(2);
    CHECK(spsc_count(&usb_rec_ring) == 0, "rec ring not idle");
    CHECK(spsc_count(&usb_play_ring) == 0, "play ring not flushed");
}


// ---------------------------------------------------------------------------
// Centre extraction (input pair 1/2)
// ---------------------------------------------------------------------------
typedef float (*gen_fn)(uint32_t n, int ch);
static uint32_t ctr_n;
static uint32_t lcg = 12345;
static float noise(void) { lcg = lcg * 1664525u + 1013904223u; return ((int32_t)lcg >> 8) * (1.0f / 8388608.0f); }
static float g_centre(uint32_t n, int ch) { return 0.25f * (float)sin(2 * M_PI * 1000.0 * n / AUDIO_FS); }
static float g_left(uint32_t n, int ch) { return ch == 0 ? 0.25f * (float)sin(2 * M_PI * 1000.0 * n / AUDIO_FS) : 0.0f; }
static float g_uncorr(uint32_t n, int ch) { return 0.25f * noise(); }
static float g_bass(uint32_t n, int ch) { return 0.25f * (float)sin(2 * M_PI * 50.0 * n / AUDIO_FS); }
static float g_2k(uint32_t n, int ch) { return 0.25f * (float)sin(2 * M_PI * 2000.0 * n / AUDIO_FS); }

// Runs `blocks` blocks of the generator on inputs 1/2 with out1 = centre,
// out2 = in1, out3 = in2. Returns RMS (linear) of in1, centre, out in1 over
// the last `meas` blocks; also the worst |centre - (L+R)/2| if wanted.
typedef struct { double in, ctr, l, r, sum_err; } ctr_res_t;
static ctr_res_t ctr_run(gen_fn g, int blocks, int meas) {
    ctr_res_t res = { 0 };
    double ein = 0, ec = 0, el = 0, er = 0; long cnt = 0;
    for (int k = 0; k < blocks; k++) {
        uint32_t b = blk_counter++ % RING_BLOCKS;
        float xl[BLOCK_FRAMES], xr[BLOCK_FRAMES];
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            uint32_t fr = b * BLOCK_FRAMES + f;
            xl[f] = g(ctr_n, 0);
            xr[f] = g(ctr_n, 1);
            if (g == g_centre || g == g_bass || g == g_2k) xr[f] = xl[f];
            ctr_n++;
            *rx_ch(fr, 0) = (int32_t)(xl[f] * 2147483648.0f) & (int32_t)0xFFFFFF00;
            *rx_ch(fr, 1) = (int32_t)(xr[f] * 2147483648.0f) & (int32_t)0xFFFFFF00;
        }
        for (uint32_t f = 0; f < RING_FRAMES; f++)
            i2s_pack_frame(rx_s[f], &i2s_rx_ring[f * RAW_WORDS_PER_FRAME]);
        process_block(b, b);
        if (k < blocks - meas) continue;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            uint32_t fr = b * BLOCK_FRAMES + f;
            double c = tx_ch(fr, 0) / 2147483648.0, l = tx_ch(fr, 1) / 2147483648.0, r = tx_ch(fr, 2) / 2147483648.0;
            double li = *rx_ch(fr, 0) / 2147483648.0, ri = *rx_ch(fr, 1) / 2147483648.0;
            ein += li * li; ec += c * c; el += l * l; er += r * r; cnt++;
            double e = fabs(c - 0.5 * (li + ri));
            if (e > res.sum_err) res.sum_err = e;
        }
    }
    res.in = sqrt(ein / cnt); res.ctr = sqrt(ec / cnt); res.l = sqrt(el / cnt); res.r = sqrt(er / cnt);
    return res;
}

static void ctr_setup(int mode, int focus, int bass, float remove) {
    reset_params();
    memset(rx_s, 0, sizeof rx_s);
    engine_params.in_gain[0] = engine_params.in_gain[1] = 1.0f;
    engine_params.out_src[0] = SIG_CTR(0);
    engine_params.out_src[1] = 0;
    engine_params.out_src[2] = 1;
    for (int o = 0; o < 3; o++) engine_params.out_gain[o] = 1.0f;
    engine_params.ctr_mode[0] = (uint8_t)mode;
    engine_params.ctr_focus[0] = (uint8_t)focus;
    engine_params.ctr_bass[0] = (uint8_t)bass;
    engine_params.ctr_remove[0] = remove;
    engine_init();
    run_blocks(620);   // fade-in
}

static double db(double a, double ref) { return 20.0 * log10((a + 1e-12) / ref); }

static void test_centre(void) {
    printf("centre extraction: centred / panned / uncorrelated / sum / bass / remove / off\n");
    ctr_res_t r;

    ctr_setup(CTR_EXTRACT, 2, 1, 0.0f);
    r = ctr_run(g_centre, 400, 100);
    CHECK(fabs(db(r.ctr, r.in)) < 0.5, "centred tone: centre %.2f dB re input", db(r.ctr, r.in));
    CHECK(fabs(db(r.l, r.in)) < 0.1, "centred tone, no removal: L changed %.2f dB", db(r.l, r.in));

    ctr_setup(CTR_EXTRACT, 2, 1, 1.0f);
    r = ctr_run(g_centre, 400, 100);
    CHECK(db(r.l, r.in) < -40 && db(r.r, r.in) < -40, "centred tone removed: L %.1f R %.1f dB",
          db(r.l, r.in), db(r.r, r.in));

    ctr_setup(CTR_EXTRACT, 2, 1, 1.0f);
    r = ctr_run(g_left, 400, 100);
    CHECK(db(r.ctr, r.in) < -40, "hard-left tone: centre %.1f dB", db(r.ctr, r.in));
    CHECK(fabs(db(r.l, r.in)) < 0.1, "hard-left tone: L changed %.2f dB", db(r.l, r.in));

    ctr_setup(CTR_EXTRACT, 2, 1, 0.0f);
    r = ctr_run(g_uncorr, 400, 200);
    printf("    uncorrelated noise: centre %.1f dB re one input\n", db(r.ctr, r.in));
    CHECK(db(r.ctr, r.in) < -12, "uncorrelated noise: centre %.1f dB", db(r.ctr, r.in));

    ctr_setup(CTR_SUM, 2, 1, 0.0f);
    r = ctr_run(g_uncorr, 200, 100);
    CHECK(r.sum_err < 2e-6, "sum mode: centre differs from (L+R)/2 by %.2g", r.sum_err);

    ctr_setup(CTR_EXTRACT, 2, 0, 0.0f);
    r = ctr_run(g_bass, 800, 300);
    CHECK(db(r.ctr, r.in) < -10, "bass off, 50 Hz: centre %.1f dB", db(r.ctr, r.in));
    ctr_setup(CTR_EXTRACT, 2, 0, 0.0f);
    r = ctr_run(g_2k, 400, 100);
    CHECK(db(r.ctr, r.in) > -1.5, "bass off, 2 kHz: centre %.1f dB", db(r.ctr, r.in));

    // Switching off fades the centre out and gives L back unchanged.
    ctr_setup(CTR_EXTRACT, 2, 1, 1.0f);
    ctr_run(g_centre, 200, 1);
    engine_params.ctr_mode[0] = CTR_OFF;
    r = ctr_run(g_centre, 400, 100);
    CHECK(r.ctr == 0.0, "off: centre still %.3g", r.ctr);
    CHECK(fabs(db(r.l, r.in)) < 0.01, "off: L %.3f dB re input", db(r.l, r.in));
    CHECK(engine_stats.clipped == 0, "clipped %u", engine_stats.clipped);
}

int main(void) {
    srand(1);
    test_bit_transpose();
    test_unity_passthrough();
    test_sum_and_gain();
    test_clip();
    test_output_ceiling();
    test_smooth_gain_change();
    test_source_switch();
    test_usb_paths();
    test_meters();
    test_usb_channel_counts();
    test_centre();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL ENGINE TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
