// Host tests for the core-1 mixer engine (process_block, the digital input's
// decoder and resampler, IEC 61937 + AC-3 path, Pro Logic).
// Build and run: make -C test
#define __not_in_flash_func(f) f
#define tight_loop_contents() do {} while (0)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/i2s.h"
uint32_t i2s_rx_ring[RX_RING_WORDS];
uint32_t i2s_tx_ring[N_DAC][TX_RING_WORDS];
uint32_t i2s_sp_ring[N_SPDIF][SP_RING_WORDS];
static uint32_t sp_words[N_SPDIF];             // receiver words written (DMA position)
uint32_t i2s_rx_frame_pos(void) { return 0; }
uint32_t i2s_tx_frame_pos(void) { return 0; }
uint32_t i2s_sp_word_pos(uint32_t n) { return sp_words[n] & (SP_RING_WORDS - 1u); }

#include "../src/audio_engine.c"
#include "../src/ac3.c"
#include "../src/asrc.c"
#include "../src/prologic.c"
#include "../src/mixer.h"
#include "spdif_enc.h"

static const char *const mixer_names[N_OUT] = { "FL", "FR", "C", "LFE", "SL", "SR" };
static const char *const mixer_pl_name_test[3] = { "off", "auto", "on" };

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

// ADC samples per frame, [line * 2 + side]; packed into the raw ring the way
// the PIO would deliver them before every block.
static int32_t rx_s[RING_FRAMES][N_ADC * 2];
// Digital input samples per frame [side]: each block's frames are encoded
// (biphase mark, as the optical receiver delivers them) into its ring. At 48 kHz
// one block's frames are sp_s[block frames]; at another rate (sp_fn set) the
// source makes sp_ratio frames per output frame from sp_fn.
static int32_t sp_s[RING_FRAMES][2];
static spenc_t sp_enc;
static double sp_ratio = 1.0, sp_due;
static void (*sp_fn)(uint32_t n, int32_t *lr);
static uint32_t sp_n;                          // source frames sent

static void sp_send(int32_t l, int32_t r) {
    uint32_t w[8], n = 0;
    spenc_frame(&sp_enc, l, r, w, &n);
    for (uint32_t i = 0; i < n; i++) i2s_sp_ring[SP_OPT][sp_words[SP_OPT]++ & (SP_RING_WORDS - 1u)] = w[i];
    sp_n++;
}

// One block of the digital input, before process_block.
static void sp_block_in(uint32_t b) {
    if (!sp_fn) {
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) sp_send(sp_s[b * BLOCK_FRAMES + f][0], sp_s[b * BLOCK_FRAMES + f][1]);
        return;
    }
    sp_due += BLOCK_FRAMES * sp_ratio;
    while (sp_n < (uint32_t)sp_due) {
        int32_t lr[2];
        sp_fn(sp_n, lr);
        sp_send(lr[0], lr[1]);
    }
}

static void reset_params(void) {
    engine_usb_play_ch = 2;
    engine_usb_rec_ch = 2;
    engine_usb_play_active = false;
    memset((void *)&engine_params, 0, sizeof engine_params);
    engine_params.master = 1.0f;
    for (uint32_t c = 0; c < N_OUT; c++) engine_params.out_trim[c] = 1.0f;
    memset((void *)&engine_stats, 0, sizeof engine_stats);
    memset((void *)&engine_ac3, 0, sizeof engine_ac3);
    memset(rx_s, 0, sizeof rx_s);
    memset(sp_s, 0, sizeof sp_s);
    spenc_init(&sp_enc, 0);
    sp_fn = NULL;
    sp_ratio = 1.0;
    sp_due = 0;
    sp_n = 0;
    engine_params.sp_src = 1u + SP_OPT;            // the optical input plays
    engine_init();
}

static int32_t s24(int32_t v) { return (int32_t)((uint32_t)v << 8); }   // 24-bit -> left-justified

// ADC input i (0..3), side 0 = left, 1 = right.
static int32_t *rx_ch(uint32_t frame, uint32_t in, uint32_t side) { return &rx_s[frame % RING_FRAMES][in * 2 + side]; }
// Output c (OUT_FL..OUT_SR): DAC c/2, side c&1.
static int32_t tx_out(uint32_t frame, uint32_t c) {
    return (int32_t)i2s_tx_ring[c >> 1][(frame % RING_FRAMES) * TX_WORDS_PER_FRAME + (c & 1u)];
}
// Front DAC, side 0 = left, 1 = right.
static int32_t tx_ch(uint32_t frame, uint32_t side) { return tx_out(frame, side); }

// Run n blocks; rx block b is written to tx block b (same frames) for easy comparison.
static uint32_t blk_counter;
static void run_blocks(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t b = blk_counter++ % RING_BLOCKS;
        for (uint32_t f = 0; f < RING_FRAMES; f++) i2s_pack_frame(rx_s[f], &i2s_rx_ring[f * RX_WORDS_PER_FRAME]);
        sp_block_in(b);
        process_block(b, b);
    }
}

// Run n blocks, draining the USB record ring each block.
static void run_blocks_drain(int n) {
    int32_t rec[BLOCK_FRAMES * USB_REC_MAX];
    for (int i = 0; i < n; i++) {
        run_blocks(1);
        uint32_t c = spsc_count(&usb_rec_ring);
        if (c) spsc_read(&usb_rec_ring, rec, c > BLOCK_FRAMES * USB_REC_MAX ? BLOCK_FRAMES * USB_REC_MAX : c);
    }
}

static void fill_rx_random(uint32_t in, uint32_t side, int32_t amp) {
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        *rx_ch(f, in, side) = s24((rand() % (2 * amp + 1)) - amp);
}

// Reference: build the raw words bit by bit straight from the I2S definition.
static void ref_pack(const int32_t *smp, uint32_t *raw) {
    memset(raw, 0, RX_WORDS_PER_FRAME * 4);
    for (uint32_t t = 0; t < I2S_FRAME_BITS; t++) {          // bit-time
        uint32_t slot = t / 32, bit = 31 - (t % 32);          // MSB first
        uint32_t nib = 0;
        for (uint32_t l = 0; l < I2S_RX_LANES; l++)
            nib |= (((uint32_t)smp[l * 2 + slot] >> bit) & 1u) << l;
        raw[t / 8] |= nib << (28 - 4 * (t % 8));              // first bit-time in the top nibble
    }
}

static void test_bit_transpose(void) {
    printf("4-line receive transpose matches the I2S bit order, both directions\n");
    int bad = 0;
    for (int it = 0; it < 2000; it++) {
        int32_t smp[N_ADC * 2], back[N_ADC * 2];
        uint32_t ref[RX_WORDS_PER_FRAME], raw[RX_WORDS_PER_FRAME];
        for (uint32_t c = 0; c < N_ADC * 2; c++)
            smp[c] = (int32_t)(((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ ((uint32_t)rand() << 31));
        ref_pack(smp, ref);
        i2s_pack_frame(smp, raw);
        if (memcmp(ref, raw, sizeof raw)) bad++;
        i2s_unpack_frame(ref, back);
        if (memcmp(smp, back, sizeof back)) bad++;
    }
    CHECK(bad == 0, "%d mismatches", bad);
}

static void test_unity_passthrough(void) {
    printf("unity passthrough (Line 1 L/R -> DAC L/R) is bit-exact and keeps the sides apart\n");
    reset_params();
    fill_rx_random(1, 0, 0x7FFFFF);
    fill_rx_random(1, 1, 0x7FFFFF);
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_init();
    run_blocks_drain(700);   // past the 600-block fade-in
    CHECK(engine_faded_in(), "fade-in not complete");
    int bad = 0;
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        for (uint32_t s = 0; s < 2; s++)
            if (tx_ch(f, s) != *rx_ch(f, 1, s)) bad++;
    CHECK(bad == 0, "%d of %u samples differ", bad, RING_FRAMES * 2);
    CHECK(engine_stats.clipped == 0, "clipped %u", engine_stats.clipped);
}

static void test_sum_and_gain(void) {
    printf("inputs sum per side; master 0.5 halves; a muted input contributes nothing\n");
    reset_params();
    for (uint32_t s = 0; s < 2; s++) {
        fill_rx_random(1, s, 0x3FFFFF);     // In 2
        fill_rx_random(3, s, 0x3FFFFF);     // In 4
        fill_rx_random(2, s, 0x3FFFFF);     // In 3, muted
    }
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.in_gain[IN_LINE0 + 2] = 1.0f;
    engine_params.in_gain[IN_LINE0 + 1] = 0.0f;
    engine_params.master = 0.5f;
    engine_init();
    run_blocks_drain(700);
    int bad = 0;
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        for (uint32_t s = 0; s < 2; s++) {
            int64_t want = ((int64_t)*rx_ch(f, 1, s) + *rx_ch(f, 3, s)) / 2;
            if (llabs(tx_ch(f, s) - want) > 256) bad++;
        }
    CHECK(bad == 0, "%d samples differ", bad);
}

static void test_clip(void) {
    printf("overload clips to full scale and is counted\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 2, 0) = s24(0x700000); *rx_ch(f, 1, 0) = s24(0x700000); }
    engine_params.in_gain[IN_LINE0 + 1] = engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    CHECK(tx_ch(5, 0) == (int32_t)0x7FFFFF00, "got %08x", (unsigned)tx_ch(5, 0));
    CHECK(tx_ch(5, 1) == 0, "right should be silent (%08x)", (unsigned)tx_ch(5, 1));
    CHECK(engine_stats.clipped > 0, "no clips counted");
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 2, 0) = s24(-0x700000); *rx_ch(f, 1, 0) = s24(-0x700000); }
    run_blocks_drain(8);
    CHECK(tx_ch(5, 0) == (int32_t)0x80000000, "neg got %08x", (unsigned)tx_ch(5, 0));
}

static void test_output_ceiling(void) {
    printf("output limit holds DAC peaks at the set level; USB record gets the mix unlimited\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        for (uint32_t s = 0; s < 2; s++) *rx_ch(f, 1, s) = s24((f & 1) ? 0x600000 : -0x600000);   // 0.75 FS
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.out_ceil = 0.5f;            // -6 dBFS
    engine_init();
    int32_t rec[BLOCK_FRAMES * 2];
    for (int b = 0; b < 700; b++) {
        run_blocks(1);
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    }
    int32_t lim = (int32_t)(0.5 * 2147483648.0) & (int32_t)0xFFFFFF00;
    for (uint32_t s = 0; s < 2; s++)
        CHECK(tx_ch(5, s) == lim || tx_ch(5, s) == -lim, "limited side %u got %08x", s, (unsigned)tx_ch(5, s));
    CHECK(tx_ch(6, 0) == -tx_ch(5, 0), "symmetry %08x %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(6, 0));
    CHECK(rec[0] == s24(0x600000) || rec[0] == s24(-0x600000), "USB rec limited: %08x", (unsigned)rec[0]);
    engine_params.out_ceil = 0.0f;            // off
    run_blocks_drain(2);
    CHECK(tx_ch(5, 0) == *rx_ch(5, 1, 0), "off: %08x vs %08x", (unsigned)tx_ch(5, 0), (unsigned)*rx_ch(5, 1, 0));
}

static double sine(uint32_t n) { return sin(2.0 * M_PI * 1000.0 * n / AUDIO_FS); }

// Feed a 1 kHz sine on In 1 left continuously for `blocks` blocks, recording DAC left.
static uint32_t sample_n;
static void run_sine(int blocks, float *out, size_t *n_out, size_t cap) {
    for (int i = 0; i < blocks; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++)
            *rx_ch(b * BLOCK_FRAMES + f, 1, 0) = s24((int32_t)(sine(sample_n++) * 0x3FFFFF));
        run_blocks_drain(1);
        for (uint32_t f = 0; f < BLOCK_FRAMES && *n_out < cap; f++)
            out[(*n_out)++] = (float)tx_ch(b * BLOCK_FRAMES + f, 0) / 2147483648.0f;
    }
}

static void test_smooth_gain_change(void) {
    printf("gain change is smooth (~5 ms time constant) and lands exactly on target\n");
    reset_params();
    engine_params.in_gain[IN_LINE0] = 0.0f;
    engine_init();
    static float out[20000];
    size_t n = 0;
    run_sine(700, out, &n, 0);           // fade-in done, input silent
    engine_params.in_gain[IN_LINE0] = 1.0f;     // 0 -> unity jump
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
    CHECK(cur_in[IN_LINE0] == 1.0f, "gain did not land exactly on 1.0 (%.9f)", cur_in[IN_LINE0]);

    // Master mute fades too.
    n = 0;
    engine_params.master = 0.0f;
    run_sine(250, out, &n, sizeof out / sizeof out[0]);
    float max_step = 0.0f;
    for (size_t i = 1; i < n; i++) max_step = fmaxf(max_step, fabsf(out[i] - out[i - 1]));
    CHECK(max_step < 0.1f, "master mute stepped %.3f", max_step);
    CHECK(out[n - 1] == 0.0f, "master mute not silent (%.6f)", out[n - 1]);
}

static void test_usb_paths(void) {
    printf("USB playback is the last input; USB record carries the stereo mix\n");
    reset_params();
    engine_params.in_gain[IN_USB] = 1.0f;
    engine_params.in_gain[IN_LINE0] = 1.0f;
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 1, 1) = s24(0x010000);   // In 1 right
    engine_init();
    int32_t blk[BLOCK_FRAMES * 2], rec[BLOCK_FRAMES * 2];
    for (int b = 0; b < 700; b++) {
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) { blk[f * 2] = s24(0x123456); blk[f * 2 + 1] = s24(-0x654321); }
        spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 2);
        run_blocks(1);
        CHECK(spsc_count(&usb_rec_ring) == BLOCK_FRAMES * 2, "rec ring %u", spsc_count(&usb_rec_ring));
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    }
    CHECK(rec[0] == s24(0x123456), "rec L %08x", (unsigned)rec[0]);
    CHECK(rec[1] == s24(-0x654321 + 0x010000), "rec R %08x", (unsigned)rec[1]);
    CHECK(tx_ch(3, 0) == s24(0x123456), "DAC L %08x", (unsigned)tx_ch(3, 0));
    CHECK(tx_ch(3, 1) == s24(-0x654321 + 0x010000), "DAC R %08x", (unsigned)tx_ch(3, 1));
    CHECK(engine_stats.usb_rec_overruns == 0, "rec overruns %u", engine_stats.usb_rec_overruns);

    engine_usb_play_active = true;                     // starved: underruns counted, USB input silent
    run_blocks_drain(4);
    CHECK(engine_stats.usb_play_underruns == 4, "underruns %u", engine_stats.usb_play_underruns);
    CHECK(tx_ch(3, 0) == 0, "starved DAC L %08x", (unsigned)tx_ch(3, 0));
    engine_usb_play_active = false;

    run_blocks(USB_REC_RING_SAMPLES / (BLOCK_FRAMES * 2) + 2);   // nobody reads: overruns counted
    CHECK(engine_stats.usb_rec_overruns > 0, "no rec overruns counted");
}

static void test_meters(void) {
    printf("meters hold the block peak per input side and for the output\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 3, 1) = s24(f == 10 ? 0x400000 : 0);
    engine_params.in_gain[IN_LINE0 + 2] = 1.0f;
    engine_params.master = 0.5f;
    engine_init();
    run_blocks_drain(700);
    memset((void *)&engine_meters, 0, sizeof engine_meters);
    run_blocks_drain(RING_BLOCKS);
    CHECK(fabsf(engine_meters.in[IN_LINE0 + 2][1] - 0.5f) < 1e-6f, "in peak %.6f", engine_meters.in[IN_LINE0 + 2][1]);
    CHECK(engine_meters.in[IN_LINE0 + 2][0] == 0.0f, "in left %.6f", engine_meters.in[IN_LINE0 + 2][0]);
    CHECK(fabsf(engine_meters.out[1] - 0.25f) < 1e-6f, "out peak %.6f", engine_meters.out[1]);
}

static void test_usb_channel_counts(void) {
    printf("USB off or reconfiguring (0 channels): no record data, playback flushed\n");
    reset_params();
    engine_params.in_gain[IN_USB] = 1.0f;
    engine_init();
    int32_t blk[BLOCK_FRAMES * 2];
    for (uint32_t i = 0; i < BLOCK_FRAMES * 2; i++) blk[i] = s24(0x111111);
    spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 2);
    engine_usb_play_ch = 0;
    engine_usb_rec_ch = 0;
    run_blocks(2);
    CHECK(spsc_count(&usb_rec_ring) == 0, "rec ring not idle");
    CHECK(spsc_count(&usb_play_ring) == 0, "play ring not flushed");

    // Record only: the mix still goes to the computer.
    engine_usb_rec_ch = 2;
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 2, 0) = s24(0x222222);
    engine_params.in_gain[IN_LINE0 + 1] = 1.0f;
    int32_t rec[BLOCK_FRAMES * 2];
    for (int b = 0; b < 700; b++) {
        run_blocks(1);
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    }
    CHECK(rec[0] == s24(0x222222) && rec[1] == 0, "rec %08x %08x", (unsigned)rec[0], (unsigned)rec[1]);
}

// ---------------------------------------------------------------------------
// Digital input (input 1): decoded, resampled to 48 kHz; the USB mute
// ---------------------------------------------------------------------------
// Frames from the digital input's newest sample `v` back: the output lags the
// input by the resampler's fill plus up to a block of decoding.
static int32_t sp_lag_check(int32_t want_l, int32_t want_r) {
    return tx_ch(5, 0) == want_l && tx_ch(5, 1) == want_r;
}

static void sine_44k1(uint32_t n, int32_t *lr) {
    double v = 0.25 * sin(2 * M_PI * 1000.0 * n / 44100.0);
    lr[0] = s24((int32_t)(v * 8388607.0));
    lr[1] = s24((int32_t)(-v * 8388607.0));
}

static void test_spdif(void) {
    printf("digital input is input 1: at 48 kHz it passes bit-exact through the resampler; gain applies\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { sp_s[f][0] = s24(0x100000); sp_s[f][1] = s24(-0x080000); }
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    CHECK(engine_sp.state == SPE_RUN && engine_sp.fs == 48000, "state %u fs %u", engine_sp.state, engine_sp.fs);
    CHECK(sp_lag_check(s24(0x100000), s24(-0x080000)), "DAC %08x %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(5, 1));
    CHECK(fabsf(engine_meters.in[IN_TV][0] - 0.125f) < 1e-6f, "meter %.6f", engine_meters.in[IN_TV][0]);
    CHECK(engine_sp.restarts == 0 && engine_sp.parity_errors == 0, "restarts %u parity %u", engine_sp.restarts,
          engine_sp.parity_errors);

    engine_params.in_gain[IN_TV] = 0.5f;
    run_blocks_drain(400);
    CHECK(tx_ch(5, 0) == s24(0x080000), "half gain DAC L %08x", (unsigned)tx_ch(5, 0));

    engine_params.in_gain[IN_TV] = 0.0f;          // no signal: muted by mixer.c
    run_blocks_drain(400);
    CHECK(tx_ch(5, 0) == 0 && tx_ch(5, 1) == 0, "off: DAC %08x %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(5, 1));

    printf("digital input: no input selected is silent; switching input starts it over\n");
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.sp_src = 0;
    run_blocks_drain(50);
    CHECK(engine_sp.state == SPE_OFF && tx_ch(5, 0) == 0, "state %u DAC %08x", engine_sp.state, (unsigned)tx_ch(5, 0));
    engine_params.sp_src = 1u + SP_OPT;
    run_blocks_drain(100);
    CHECK(engine_sp.state == SPE_ACQUIRE && tx_ch(5, 0) == 0, "measuring: state %u DAC %08x", engine_sp.state,
          (unsigned)tx_ch(5, 0));
    run_blocks_drain(100);
    CHECK(engine_sp.state == SPE_RUN && tx_ch(5, 0) == s24(0x100000), "state %u DAC %08x", engine_sp.state,
          (unsigned)tx_ch(5, 0));

    printf("digital input at 44.1 kHz (+120 ppm): rate measured, 1 kHz tone resampled at its level\n");
    reset_params();
    sp_fn = sine_44k1;
    sp_ratio = 44100.0 * (1 + 120e-6) / 48000.0;
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_init();
    run_blocks_drain(9000);                           // 3 s: past the resampler's fast phase
    CHECK(engine_sp.state == SPE_RUN && engine_sp.fs == 44100, "state %u fs %u", engine_sp.state, engine_sp.fs);
    CHECK(fabsf(engine_sp.ppm - 120.0f) < 20.0f, "ppm %.1f", engine_sp.ppm);
    static float y[2][4800];
    for (uint32_t i = 0; i < 300; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        run_blocks_drain(1);
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            y[0][i * BLOCK_FRAMES + f] = (float)tx_out(b * BLOCK_FRAMES + f, OUT_FL) / 2147483648.0f;
            y[1][i * BLOCK_FRAMES + f] = (float)tx_out(b * BLOCK_FRAMES + f, OUT_FR) / 2147483648.0f;
        }
    }
    // The source's clock is 120 ppm fast, so its tone is too.
    const double ft = 1000.0 * (1 + 120e-6);
    double sc = 0, ss = 0, e = 0;
    for (uint32_t i = 0; i < 4800; i++) {
        sc += y[0][i] * cos(2 * M_PI * ft * i / 48000.0);
        ss += y[0][i] * sin(2 * M_PI * ft * i / 48000.0);
    }
    double amp = 2 * sqrt(sc * sc + ss * ss) / 4800, ph = atan2(ss, sc);
    for (uint32_t i = 0; i < 4800; i++) {
        double d = y[0][i] - amp * cos(2 * M_PI * ft * i / 48000.0 - ph);
        e += d * d;
    }
    double snr = 10 * log10(amp * amp / 2 / (e / 4800));
    int side = 0;
    for (uint32_t i = 0; i < 4800; i++) if (fabsf(y[0][i] + y[1][i]) > 1e-6f) side++;
    printf("  level %.4f (want 0.25), SNR %.1f dB, %+.1f ppm\n", amp, snr, (double)engine_sp.ppm);
    // Over 100 ms: includes the slow wander of the control loop (the converter
    // alone, in test_asrc, measures in 10 ms windows).
    CHECK(fabs(amp - 0.25) < 0.001 && snr > 75, "level %.4f SNR %.1f", amp, snr);
    CHECK(side == 0, "%d frames where R is not -L", side);
    CHECK(engine_sp.restarts == 0, "restarts %u", engine_sp.restarts);

    printf("digital input: the signal stops, then returns at 48 kHz: measured again and plays\n");
    sp_fn = NULL;
    for (uint32_t f = 0; f < RING_FRAMES; f++) sp_s[f][0] = sp_s[f][1] = s24(0x100000);
    uint32_t r0 = engine_sp.restarts;
    for (int i = 0; i < 100; i++) {                   // 33 ms of a stuck line
        uint32_t b = blk_counter++ % RING_BLOCKS;
        for (uint32_t w = 0; w < BLOCK_FRAMES * 4; w++) i2s_sp_ring[SP_OPT][sp_words[SP_OPT]++ & (SP_RING_WORDS - 1u)] = 0;
        process_block(b, b);
    }
    CHECK(engine_sp.restarts > r0 && engine_sp.state == SPE_ACQUIRE, "restarts %u state %u", engine_sp.restarts,
          engine_sp.state);
    run_blocks_drain(400);
    CHECK(engine_sp.state == SPE_RUN && engine_sp.fs == 48000 && tx_ch(5, 0) == s24(0x100000), "state %u fs %u DAC %08x",
          engine_sp.state, engine_sp.fs, (unsigned)tx_ch(5, 0));

    printf("USB mute: USB play silent and flushed, record zeros, the digital input plays\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { sp_s[f][0] = s24(0x100000); sp_s[f][1] = s24(0x100000); }
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.in_gain[IN_USB] = 1.0f;
    engine_params.usb_mute = 1;
    engine_init();
    int32_t blk[BLOCK_FRAMES * 2], rec[BLOCK_FRAMES * 2];
    for (uint32_t i = 0; i < BLOCK_FRAMES * 2; i++) blk[i] = s24(0x200000);
    for (int b = 0; b < 700; b++) {
        spsc_write(&usb_play_ring, blk, BLOCK_FRAMES * 2);
        run_blocks(1);
        CHECK(spsc_count(&usb_play_ring) == 0, "play ring not flushed");
        CHECK(spsc_count(&usb_rec_ring) == BLOCK_FRAMES * 2, "rec ring %u", spsc_count(&usb_rec_ring));
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    }
    CHECK(rec[0] == 0 && rec[1] == 0, "rec %08x %08x", (unsigned)rec[0], (unsigned)rec[1]);
    CHECK(tx_ch(5, 0) == s24(0x100000), "DAC L %08x (digital input only)", (unsigned)tx_ch(5, 0));
    CHECK(engine_stats.usb_play_underruns == 0, "underruns %u", engine_stats.usb_play_underruns);
}

// ---------------------------------------------------------------------------
// Outputs: trims, centre/surround silent without Dolby Digital
// ---------------------------------------------------------------------------
static void test_outputs(void) {
    printf("stereo inputs feed only the front pair; each output's trim applies to it alone\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 1, 0) = s24(0x200000); *rx_ch(f, 1, 1) = s24(0x200000); }
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.out_trim[OUT_FR] = 0.5f;
    engine_init();
    run_blocks_drain(700);
    CHECK(tx_out(5, OUT_FL) == s24(0x200000), "FL %08x", (unsigned)tx_out(5, OUT_FL));
    CHECK(tx_out(5, OUT_FR) == s24(0x100000), "FR %08x", (unsigned)tx_out(5, OUT_FR));
    for (uint32_t c = OUT_C; c < N_OUT; c++) CHECK(tx_out(5, c) == 0, "out %u %08x", c, (unsigned)tx_out(5, c));
}

// ---------------------------------------------------------------------------
// Dolby Digital over S/PDIF: an IEC 61937 stream made by ffmpeg (see Makefile):
// 5.1 at 448 kbit/s, a tone per channel: FL 500, FR 700, C 1000, LFE 60,
// SL 1500, SR 2100 Hz, amplitude 1/8.
// ---------------------------------------------------------------------------
static const double ac3_tone[N_OUT] = { 500, 700, 1000, 60, 1500, 2100 };
static int16_t *bs;
static uint32_t bs_frames, bs_pos;

static bool load_bitstream_file(const char *name) {
    FILE *fp = fopen(name, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    bs = malloc((size_t)n);
    bs_frames = (uint32_t)(fread(bs, 1, (size_t)n, fp) / 4);
    fclose(fp);
    return bs_frames > 0;
}

static bool load_bitstream(void) { return load_bitstream_file("ac3_51.spdif"); }

// Captured output per channel, and the USB record downmix.
#define CAP_MAX 96000
static float cap[N_OUT][CAP_MAX], cap_rec[2][CAP_MAX];
static uint32_t cap_n;

// One block: digital input frames from the bitstream (or `pcm` once it has run out,
// or always if pcm_only), then the decoder thread runs until it has nothing to do.
static uint32_t q_max;          // largest compressed queue seen (bytes)

static void ac3_block_step(int32_t pcm, bool corrupt_next) {
    uint32_t b = blk_counter % RING_BLOCKS;
    for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
        int32_t *d = sp_s[b * BLOCK_FRAMES + f];
        if (bs_pos < bs_frames) {
            d[0] = (int32_t)((uint32_t)(uint16_t)bs[2 * bs_pos] << 16);
            d[1] = (int32_t)((uint32_t)(uint16_t)bs[2 * bs_pos + 1] << 16);
            bs_pos++;
        } else {
            d[0] = d[1] = pcm;
        }
    }
    run_blocks(1);
    if (iec.rd != iec.wr) {          // compressed queue span, tail to head (includes any gap at the wrap)
        uint32_t tail = iec.off[iec.rd & (IEC_SLOTS - 1u)];
        uint32_t used = iec.wpos > tail ? iec.wpos - tail : iec.qsize - tail + iec.wpos;
        if (used > q_max) q_max = used;
    }
    static bool corrupt_pending;
    if (corrupt_next) corrupt_pending = true;
    if (corrupt_pending && iec.rd != iec.wr) { iec.q[iec.off[iec.rd & (IEC_SLOTS - 1u)] + 100] ^= 0x5A; corrupt_pending = false; }
    while (engine_ac3_poll()) {}
    int32_t rec[BLOCK_FRAMES * 2];
    uint32_t c = spsc_count(&usb_rec_ring);
    if (c >= BLOCK_FRAMES * 2) spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    else memset(rec, 0, sizeof rec);
    for (uint32_t f = 0; f < BLOCK_FRAMES && cap_n < CAP_MAX; f++, cap_n++) {
        for (uint32_t ch = 0; ch < N_OUT; ch++) cap[ch][cap_n] = (float)tx_out(b * BLOCK_FRAMES + f, ch) / 2147483648.0f;
        cap_rec[0][cap_n] = (float)rec[2 * f] / 2147483648.0f;
        cap_rec[1][cap_n] = (float)rec[2 * f + 1] / 2147483648.0f;
    }
}

// Amplitude of a tone in x[a..b) (least squares, like a Goertzel at exactly f).
static double tone_amp(const float *x, uint32_t a, uint32_t b, double f) {
    double sc = 0, ss = 0;
    for (uint32_t i = a; i < b; i++) {
        double w = 2 * M_PI * f * i / AUDIO_FS;
        sc += x[i] * cos(w);
        ss += x[i] * sin(w);
    }
    return 2.0 * sqrt(sc * sc + ss * ss) / (double)(b - a);
}

static void test_ac3(void) {
    printf("Dolby Digital: IEC 61937 bursts found, PCM path muted, 5.1 decoded to six outputs\n");
    if (!load_bitstream()) {
        printf("  SKIPPED: ac3_51.spdif missing (needs ffmpeg; make -C test ac3_51.spdif)\n");
        return;
    }
    reset_params();
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.ac3_drc = 0;
    engine_init();
    run_blocks_drain(700);                                 // fade-in on silence
    bs_pos = 0;
    cap_n = 0;
    bool started = false;
    uint32_t first_play = 0;
    int leaked = 0;
    uint32_t blocks = bs_frames / BLOCK_FRAMES;
    for (uint32_t i = 0; i < blocks; i++) {
        ac3_block_step(0, i == blocks / 2);                // one corrupted syncframe half way
        if (engine_ac3.play == AC3_PLAYING && !started) { started = true; first_play = cap_n; }
        if (!started)                                      // nothing at all before decoded audio
            for (uint32_t k = cap_n - BLOCK_FRAMES; k < cap_n; k++)
                for (uint32_t c = 0; c < N_OUT; c++) leaked += cap[c][k] != 0.0f;
    }
    CHECK(leaked == 0, "%d non-zero samples before decoded audio (bitstream played as PCM?)", leaked);
    CHECK(started, "never started playing");
    double latency_ms = first_play * 1000.0 / AUDIO_FS;
    printf("  decoded audio starts %.1f ms after the first burst; frames %u, errors %u, dropped %u, underruns %u\n",
           latency_ms, engine_ac3.frames, engine_ac3.errors, engine_ac3.dropped, engine_ac3.underruns);
    CHECK(latency_ms < 80.0, "latency %.1f ms", latency_ms);
    CHECK(engine_ac3.acmod == 7 && engine_ac3.lfeon == 1 && engine_ac3.bitrate == 448, "mode %u lfe %u %u kbit/s",
          engine_ac3.acmod, engine_ac3.lfeon, engine_ac3.bitrate);
    CHECK(engine_ac3.errors == 1, "errors %u (one corrupted frame)", engine_ac3.errors);
    CHECK(engine_ac3.dropped == 0 && engine_ac3.underruns == 0, "dropped %u underruns %u", engine_ac3.dropped,
          engine_ac3.underruns);
    CHECK(engine_ac3.frames + engine_ac3.errors >= bs_frames / 1536 - 1, "frames %u of %u", engine_ac3.frames,
          bs_frames / 1536);

    // Each channel carries its own tone at -18 dBFS, the others >40 dB down.
    uint32_t a = first_play + 4800, b = first_play + 4800 + 19200;   // 400 ms, clear of the corrupted frame
    if (b > cap_n) b = cap_n;
    for (uint32_t c = 0; c < N_OUT; c++) {
        double own = tone_amp(cap[c], a, b, ac3_tone[c]), worst = 0;
        for (uint32_t k = 0; k < N_OUT; k++)
            if (k != c) worst = fmax(worst, tone_amp(cap[c], a, b, ac3_tone[k]));
        printf("  %-3s %6.0f Hz: %.4f (want 0.125), others %.1f dB down\n", mixer_names[c], ac3_tone[c], own,
               20 * log10(own / fmax(worst, 1e-12)));
        CHECK(fabs(own - 0.125) < 0.125 * 0.06, "%s level %.4f", mixer_names[c], own);
        CHECK(own / fmax(worst, 1e-12) > 100.0, "%s crosstalk", mixer_names[c]);
    }
    // USB record: L = FL + 0.707 (C + SL), R = FR + 0.707 (C + SR).
    double rl_fl = tone_amp(cap_rec[0], a, b, 500), rl_c = tone_amp(cap_rec[0], a, b, 1000),
           rl_sl = tone_amp(cap_rec[0], a, b, 1500), rl_lfe = tone_amp(cap_rec[0], a, b, 60),
           rr_sr = tone_amp(cap_rec[1], a, b, 2100), rr_fl = tone_amp(cap_rec[1], a, b, 500);
    CHECK(fabs(rl_fl - 0.125) < 0.008 && fabs(rl_c - 0.0884) < 0.006 && fabs(rl_sl - 0.0884) < 0.006,
          "record L: FL %.4f C %.4f SL %.4f", rl_fl, rl_c, rl_sl);
    CHECK(fabs(rr_sr - 0.0884) < 0.006 && rr_fl < 0.002 && rl_lfe < 0.002, "record R: SR %.4f FL %.4f LFE %.4f",
          rr_sr, rr_fl, rl_lfe);

    // Stream ends, PCM returns: decoded audio stops, then PCM plays on the front pair.
    printf("Dolby Digital stops: back to PCM once the bursts have gone\n");
    for (int i = 0; i < 600; i++) ac3_block_step(s24(0x100000), false);
    CHECK(engine_ac3.play == AC3_IDLE, "play state %u", engine_ac3.play);
    CHECK(!engine_ac3.bitstream, "still a bitstream");
    CHECK(tx_ch(5, 0) == s24(0x100000), "PCM after AC-3: FL %08x", (unsigned)tx_ch(5, 0));
    CHECK(tx_out(5, OUT_C) == 0 && tx_out(5, OUT_SL) == 0, "C/SL not silent");
    CHECK(engine_ac3.underruns == 0, "underruns %u (end of stream is not an underrun)", engine_ac3.underruns);

    // Decoder too slow to keep up (frames dropped): the stream restarts cleanly.
    printf("Dolby Digital: a stalled decoder drops frames and restarts without playing garbage\n");
    reset_params();
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    bs_pos = 0;
    for (uint32_t i = 0; i < blocks; i++) {
        if (i > 1000 && i < 1600) {                         // the thread doesn't run for 200 ms
            uint32_t bb = blk_counter % RING_BLOCKS;
            for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
                int32_t *d = sp_s[bb * BLOCK_FRAMES + f];
                d[0] = (int32_t)((uint32_t)(uint16_t)bs[2 * bs_pos] << 16);
                d[1] = (int32_t)((uint32_t)(uint16_t)bs[2 * bs_pos + 1] << 16);
                bs_pos++;
            }
            run_blocks_drain(1);
        } else {
            ac3_block_step(0, false);
        }
    }
    CHECK(engine_ac3.dropped > 0 && engine_ac3.underruns == 1, "dropped %u underruns %u", engine_ac3.dropped,
          engine_ac3.underruns);
    CHECK(engine_ac3.play == AC3_PLAYING, "did not restart (%u)", engine_ac3.play);
}

// First frame index at which channel c of the capture is non-zero, from `from`.
static uint32_t first_sound(uint32_t c, uint32_t from) {
    for (uint32_t i = from; i < cap_n; i++) if (fabsf(cap[c][i]) > 1e-4f) return i;
    return UINT32_MAX;
}

static void test_lipsync(void) {
    printf("lip-sync: Dolby Digital delayed by exactly the setting, still compressed\n");
    uint32_t base = 0;
    for (int pass = 0; pass < 2; pass++) {
        reset_params();
        engine_params.in_gain[IN_TV] = 1.0f;
        engine_params.sp_delay = pass ? LIPSYNC_MAX_FRAMES : 0u;   // 250 ms
        engine_init();
        run_blocks_drain(700);
        while (engine_ac3_poll()) {}                         // the thread takes the setting
        bs_pos = 0;
        cap_n = 0;
        q_max = 0;
        uint32_t blocks = bs_frames / BLOCK_FRAMES;
        for (uint32_t i = 0; i < blocks; i++) ac3_block_step(0, false);
        uint32_t t = first_sound(OUT_C, 0);
        if (!pass) base = t;
        else {
            printf("  first sound at %.1f ms without delay, %.1f ms with 250 ms\n", base * 1000.0 / AUDIO_FS,
                   t * 1000.0 / AUDIO_FS);
            CHECK(t != UINT32_MAX && t + 2 * BLOCK_FRAMES >= base + LIPSYNC_MAX_FRAMES &&
                  t <= base + LIPSYNC_MAX_FRAMES + 2 * BLOCK_FRAMES, "delayed start %u, want %u", t,
                  base + LIPSYNC_MAX_FRAMES);
            printf("  compressed queue peak %u of %u bytes\n", q_max, AC3_QUEUE_BYTES);
            CHECK(engine_ac3.dropped == 0 && engine_ac3.underruns == 0 && engine_ac3.errors == 0,
                  "dropped %u underruns %u errors %u", engine_ac3.dropped, engine_ac3.underruns, engine_ac3.errors);
            uint32_t a = t + 4800, b = a + 9600;
            CHECK(b < cap_n && fabs(tone_amp(cap[OUT_C], a, b, 1000) - 0.125) < 0.008, "delayed C level");
        }
    }

    printf("lip-sync: changing it while playing restarts cleanly at the new delay\n");
    reset_params();
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    bs_pos = 0;
    cap_n = 0;
    uint32_t blocks = bs_frames / BLOCK_FRAMES;
    for (uint32_t i = 0; i < blocks; i++) {
        if (i == 1500) engine_params.sp_delay = 2400u;      // 50 ms, while playing
        ac3_block_step(0, false);
    }
    CHECK(engine_ac3.underruns == 0 && engine_ac3.errors == 0, "underruns %u errors %u", engine_ac3.underruns,
          engine_ac3.errors);
    // After the change: a gap, then the stream again from where it had got to plus the delay.
    uint32_t chg = 1500u * BLOCK_FRAMES, gap = UINT32_MAX;
    for (uint32_t i = chg; i < cap_n; i++) if (cap[OUT_C][i] == 0.0f) { gap = i; break; }
    uint32_t back = first_sound(OUT_C, gap);
    printf("  silent for %.1f ms after the change\n", (back - gap) * 1000.0 / AUDIO_FS);
    CHECK(gap < chg + 2 * BLOCK_FRAMES && back != UINT32_MAX && back - gap >= 2400u && back - gap < 2400u + 4000u,
          "gap %u back %u", gap, back);
    free(bs);

    printf("lip-sync: worst case, 640 kbit/s at 32 kHz (3840-byte frames), 250 ms\n");
    if (load_bitstream_file("ac3_32k.spdif")) {
        reset_params();
        engine_params.in_gain[IN_TV] = 1.0f;
        engine_params.sp_delay = 8000u;                      // 250 ms at 32 kHz
        engine_init();
        run_blocks_drain(700);
        while (engine_ac3_poll()) {}
        bs_pos = 0;
        cap_n = 0;
        q_max = 0;
        uint32_t nb = bs_frames / BLOCK_FRAMES;
        for (uint32_t i = 0; i < nb; i++) ac3_block_step(0, false);
        printf("  compressed queue peak %u of %u bytes, %u frames decoded\n", q_max, AC3_QUEUE_BYTES,
               engine_ac3.frames);
        CHECK(engine_ac3.dropped == 0 && engine_ac3.underruns == 0 && engine_ac3.errors == 0 && engine_ac3.frames > 20,
              "dropped %u underruns %u errors %u frames %u", engine_ac3.dropped, engine_ac3.underruns,
              engine_ac3.errors, engine_ac3.frames);
        free(bs);
    } else {
        printf("  SKIPPED: ac3_32k.spdif missing (needs ffmpeg)\n");
    }

    printf("lip-sync: digital input PCM is never delayed (only the resampler's fixed latency)\n");
    int32_t lag[2] = { -1, -1 };
    for (int pass = 0; pass < 2; pass++) {
        reset_params();
        engine_params.in_gain[IN_TV] = 1.0f;
        engine_params.sp_delay = pass ? 4800u : 0u;
        engine_init();
        run_blocks_drain(700);
        static int32_t sent[1600], got[1600];
        for (uint32_t i = 0; i < 100; i++) {
            uint32_t b = blk_counter % RING_BLOCKS;
            for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
                uint32_t n = i * BLOCK_FRAMES + f;
                sent[n] = sp_s[b * BLOCK_FRAMES + f][0] = s24((int32_t)((n * 2654435761u) >> 12) - 0x80000);
            }
            run_blocks_drain(1);
            for (uint32_t f = 0; f < BLOCK_FRAMES; f++) got[i * BLOCK_FRAMES + f] = tx_out(b * BLOCK_FRAMES + f, OUT_FL);
        }
        for (uint32_t L = 0; L < 200 && lag[pass] < 0; L++) {
            int ok = 1;
            for (uint32_t n = 400; n < 1600 && ok; n++) ok = got[n] == sent[n - L];
            if (ok) lag[pass] = (int32_t)L;
        }
    }
    printf("  latency %d frames without lip-sync delay, %d with 100 ms\n", lag[0], lag[1]);
    CHECK(lag[0] >= 0 && lag[0] == lag[1] && lag[0] <= (int32_t)SP_TARGET_FRAMES + 2 * (int32_t)BLOCK_FRAMES,
          "latency %d / %d frames", lag[0], lag[1]);
}

static void test_out_delay(void) {
    printf("per-output delay: each output delayed by its own setting\n");
    reset_params();
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.out_delay[OUT_FR] = 100u;
    engine_params.out_delay[OUT_FL] = 0u;
    engine_init();
    run_blocks_drain(700);
    static int32_t sent[4000];
    int bad = 0;
    for (uint32_t i = 0; i < 100; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            uint32_t n = i * BLOCK_FRAMES + f;
            sent[n] = s24((int32_t)((n * 2246822519u) >> 12) - 0x80000);
            *rx_ch(b * BLOCK_FRAMES + f, 1, 0) = sent[n];
            *rx_ch(b * BLOCK_FRAMES + f, 1, 1) = sent[n];
        }
        run_blocks_drain(1);
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            uint32_t n = i * BLOCK_FRAMES + f;
            if (tx_out(b * BLOCK_FRAMES + f, OUT_FL) != sent[n]) bad++;
            if (n >= 100 && tx_out(b * BLOCK_FRAMES + f, OUT_FR) != sent[n - 100]) bad++;
        }
    }
    CHECK(bad == 0, "%d samples wrong", bad);
}

// ---------------------------------------------------------------------------
// Pro Logic in the engine
// ---------------------------------------------------------------------------
// TV analogue (ADC 1) and Line 1 (ADC 2): 1 kHz and 700 Hz, both centred, at
// amplitude 2^20 / 2^23 (-18 dBFS). 48 kHz / 1 kHz = 48 frames: the 64-frame
// ring holds no whole period, so refill it each block from the running count.
static uint32_t pl_n0;
static void pl_fill_block(uint32_t b) {
    for (uint32_t f = 0; f < BLOCK_FRAMES; f++, pl_n0++) {
        int32_t tv = s24((int32_t)lrint(0x100000 * sin(2 * M_PI * 1000.0 * pl_n0 / AUDIO_FS)));
        int32_t ln = s24((int32_t)lrint(0x100000 * sin(2 * M_PI * 700.0 * pl_n0 / AUDIO_FS)));
        *rx_ch(b * BLOCK_FRAMES + f, ADC_TV, 0) = *rx_ch(b * BLOCK_FRAMES + f, ADC_TV, 1) = tv;
        *rx_ch(b * BLOCK_FRAMES + f, ADC_LINE0, 0) = *rx_ch(b * BLOCK_FRAMES + f, ADC_LINE0, 1) = ln;
    }
}

static void test_prologic_pcm(void) {
    printf("Pro Logic on: the TV's analogue centre plays from the centre; Line 1 stays in L/R; record stays stereo\n");
    reset_params();
    engine_params.sp_src = 0;                  // no digital input: the TV plays its analogue input
    engine_params.tv_analog = 1;
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.pl_mode = PL_MODE_ON;
    engine_init();
    pl_n0 = 0;
    for (int i = 0; i < 700 + 300; i++) {
        pl_fill_block(blk_counter % RING_BLOCKS);
        run_blocks_drain(1);
    }
    CHECK(engine_pl_active, "Pro Logic not active");
    // Measure over 100 ms: capture each output.
    uint32_t n = 4800;
    static float rec[2][4800];
    for (uint32_t i = 0; i < n / BLOCK_FRAMES; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        pl_fill_block(b);
        run_blocks(1);
        int32_t r[BLOCK_FRAMES * 2];
        spsc_read(&usb_rec_ring, r, BLOCK_FRAMES * 2);
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            for (uint32_t c = 0; c < N_OUT; c++) cap[c][i * BLOCK_FRAMES + f] = (float)tx_out(b * BLOCK_FRAMES + f, c) / 2147483648.0f;
            rec[0][i * BLOCK_FRAMES + f] = (float)r[2 * f] / 2147483648.0f;
            rec[1][i * BLOCK_FRAMES + f] = (float)r[2 * f + 1] / 2147483648.0f;
        }
    }
    double in = 0x100000 / 8388608.0;          // 0.125 per side
    double c = tone_amp(cap[OUT_C], 0, n, 1000), l = tone_amp(cap[OUT_FL], 0, n, 1000),
           r = tone_amp(cap[OUT_FR], 0, n, 1000), sl = tone_amp(cap[OUT_SL], 0, n, 1000),
           lfe = tone_amp(cap[OUT_LFE], 0, n, 1000);
    printf("  TV: C %.4f (want %.4f), L %.6f R %.6f SL %.6f LFE %.6f\n", c, in * 2 * PL_K, l, r, sl, lfe);
    CHECK(fabs(c - in * 2 * PL_K) < 0.003, "C %.4f", c);
    CHECK(l < c * 0.01 && r < c * 0.01 && sl < c * 0.01 && lfe == 0.0, "leak L %.6f R %.6f SL %.6f LFE %.6f", l, r, sl, lfe);
    double ll = tone_amp(cap[OUT_FL], 0, n, 700), lr = tone_amp(cap[OUT_FR], 0, n, 700),
           lc = tone_amp(cap[OUT_C], 0, n, 700), ls = tone_amp(cap[OUT_SL], 0, n, 700);
    printf("  Line 1: L %.4f R %.4f (want %.4f), C %.6f SL %.6f\n", ll, lr, in, lc, ls);
    CHECK(fabs(ll - in) < 0.002 && fabs(lr - in) < 0.002, "Line 1 L %.4f R %.4f", ll, lr);
    CHECK(lc < in * 0.001 && ls < in * 0.001, "Line 1 decoded: C %.6f SL %.6f", lc, ls);
    double rl = tone_amp(rec[0], 0, n, 1000), rr = tone_amp(rec[1], 0, n, 1000);
    CHECK(fabs(rl - in) < 0.002 && fabs(rr - in) < 0.002, "record %.4f %.4f (want %.4f: undecoded)", rl, rr, in);

    printf("Pro Logic auto: PCM and analogue are never decoded\n");
    engine_params.pl_mode = PL_MODE_AUTO;
    for (int i = 0; i < 300; i++) {
        pl_fill_block(blk_counter % RING_BLOCKS);
        run_blocks_drain(1);
    }
    CHECK(!engine_pl_active, "active on analogue in auto");
    CHECK(tx_out(5, OUT_C) == 0 && tx_out(5, OUT_SL) == 0, "C/SL not silent after fading out");
    CHECK(pl.idle, "decoder still running");

    printf("Pro Logic on, the TV input playing nothing: Line 1 alone is not decoded\n");
    engine_params.pl_mode = PL_MODE_ON;
    engine_params.tv_analog = 0;
    for (int i = 0; i < 300; i++) {
        pl_fill_block(blk_counter % RING_BLOCKS);
        run_blocks_drain(1);
    }
    CHECK(!engine_pl_active, "active with no TV source");
    CHECK(tx_out(5, OUT_C) == 0 && tx_out(5, OUT_SL) == 0, "C/SL not silent");
    CHECK(pl.idle, "decoder running with no TV source");
}

static void prologic_ac3_case(const char *file, uint8_t mode, bool want_active) {
    bs = NULL;                       // test_lipsync freed it; each case leaks its own (a test)
    if (!load_bitstream_file(file)) {
        printf("  SKIPPED: %s missing (needs ffmpeg; make -C test %s)\n", file, file);
        return;
    }
    reset_params();
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.ac3_drc = 0;
    engine_params.pl_mode = mode;
    engine_init();
    run_blocks_drain(700);
    bs_pos = 0;
    cap_n = 0;
    uint32_t blocks = bs_frames / BLOCK_FRAMES, first = 0;
    bool active = false;
    for (uint32_t i = 0; i < blocks; i++) {
        ac3_block_step(0, false);
        if (engine_ac3.play == AC3_PLAYING && !first) first = cap_n;
        active |= engine_pl_active;
    }
    uint32_t a = first + 9600, b = first + 9600 + 19200;
    if (b > cap_n) b = cap_n;
    double c = tone_amp(cap[OUT_C], a, b, 1000), l = tone_amp(cap[OUT_FL], a, b, 1000);
    printf("  %s, %s: acmod %u dsurmod %u, Pro Logic %s; C %.4f L %.4f\n", file, mixer_pl_name_test[mode],
           engine_ac3.acmod, engine_ac3.dsurmod, active ? "active" : "off", c, l);
    CHECK(engine_ac3.acmod == 2, "acmod %u", engine_ac3.acmod);
    CHECK(active == want_active, "Pro Logic %s", active ? "active" : "off");
    if (want_active) CHECK(fabs(c - 0.125) < 0.01 && l < 0.002, "C %.4f L %.4f", c, l);
    else CHECK(c == 0.0 && fabs(l - 0.0884) < 0.006, "C %.4f L %.4f", c, l);
}

static void test_prologic_ac3(void) {
    printf("Pro Logic and Dolby Digital 2.0 (centre tone, -18 dBFS)\n");
    prologic_ac3_case("ac3_20s.spdif", PL_MODE_AUTO, true);    // marked Dolby Surround
    prologic_ac3_case("ac3_20s.spdif", PL_MODE_OFF, false);
    prologic_ac3_case("ac3_20.spdif", PL_MODE_AUTO, false);    // not marked
    prologic_ac3_case("ac3_20.spdif", PL_MODE_ON, true);
}

// ---------------------------------------------------------------------------
// The TV input: S/PDIF, HDMI or analogue (ADC 1)
// ---------------------------------------------------------------------------
static void test_tv_choose(void) {
    printf("TV source: the one chosen if it has a signal; auto: S/PDIF, then HDMI, then analogue\n");
    static const struct { tv_src_t m; bool sp, hd, an; tv_play_t want; } t[] = {
        { TV_SRC_AUTO, true, true, true, TV_PLAY_SPDIF },     { TV_SRC_AUTO, false, true, true, TV_PLAY_HDMI },
        { TV_SRC_AUTO, false, false, true, TV_PLAY_ANALOGUE }, { TV_SRC_AUTO, false, false, false, TV_PLAY_NONE },
        { TV_SRC_AUTO, true, false, false, TV_PLAY_SPDIF },   { TV_SRC_SPDIF, false, true, true, TV_PLAY_NONE },
        { TV_SRC_SPDIF, true, true, true, TV_PLAY_SPDIF },    { TV_SRC_HDMI, true, false, true, TV_PLAY_NONE },
        { TV_SRC_HDMI, true, true, true, TV_PLAY_HDMI },      { TV_SRC_ANALOGUE, true, true, true, TV_PLAY_ANALOGUE },
        { TV_SRC_ANALOGUE, true, true, false, TV_PLAY_NONE },
    };
    for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++)
        CHECK(tv_choose(t[k].m, t[k].sp, t[k].hd, t[k].an) == t[k].want, "case %u: got %d", k,
              tv_choose(t[k].m, t[k].sp, t[k].hd, t[k].an));
}

static void test_tv_analogue(void) {
    printf("TV analogue: ADC 1 plays on the TV input (not a line); to digital and back cross-fades\n");
    reset_params();
    engine_params.in_gain[IN_TV] = 1.0f;
    engine_params.in_gain[IN_LINE0] = 1.0f;
    engine_params.tv_analog = 1;
    for (uint32_t f = 0; f < RING_FRAMES; f++) {
        *rx_ch(f, ADC_TV, 0) = s24(0x100000);
        *rx_ch(f, ADC_TV, 1) = s24(-0x100000);
    }
    engine_init();
    run_blocks_drain(700);
    memset((void *)&engine_meters, 0, sizeof engine_meters);   // peaks are held until read
    run_blocks_drain(RING_BLOCKS);
    CHECK(tx_ch(5, 0) == s24(0x100000) && tx_ch(5, 1) == s24(-0x100000), "analogue: DAC %08x %08x",
          (unsigned)tx_ch(5, 0), (unsigned)tx_ch(5, 1));
    CHECK(fabsf(engine_meters.in[IN_TV][0] - 0.125f) < 1e-6f && engine_meters.in[IN_LINE0][0] == 0.0f,
          "meters TV %.4f Line 1 %.4f", engine_meters.in[IN_TV][0], engine_meters.in[IN_LINE0][0]);

    // The digital input (S/PDIF) carries 0x080000: switch to it.
    for (uint32_t f = 0; f < RING_FRAMES; f++) sp_s[f][0] = sp_s[f][1] = s24(0x080000);
    run_blocks_drain(400);                       // the digital input has been measured and runs
    CHECK(engine_sp.state == SPE_RUN, "S/PDIF state %u", engine_sp.state);
    engine_params.tv_analog = 0;
    float prev = (float)tx_ch(RING_FRAMES - 1, 0), step = 0.0f;
    int blocks = 0;
    while (tx_ch(5, 0) != s24(0x080000) && blocks < 200) {
        run_blocks_drain(1);
        uint32_t b = (blk_counter - 1u) % RING_BLOCKS;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            float v = (float)tx_ch(b * BLOCK_FRAMES + f, 0);
            step = fmaxf(step, fabsf(v - prev));
            prev = v;
        }
        blocks++;
    }
    printf("  analogue -> digital in %.1f ms, largest step %.4f of full scale\n", blocks * 1000.0 * BLOCK_FRAMES / AUDIO_FS,
           step / 2147483648.0);
    CHECK(tx_ch(5, 0) == s24(0x080000), "digital: DAC %08x", (unsigned)tx_ch(5, 0));
    CHECK(blocks >= 55 && blocks <= 65, "%d blocks (want 60: 20 ms)", blocks);
    CHECK(step / 2147483648.0 < 0.002, "step %.4f", step / 2147483648.0);
    engine_params.tv_analog = 1;
    run_blocks_drain(70);
    CHECK(tx_ch(5, 0) == s24(0x100000), "back to analogue: DAC %08x", (unsigned)tx_ch(5, 0));
}

int main(void) {
    srand(1);
    ac3_tables_init();
    asrc_init();
    test_bit_transpose();
    test_unity_passthrough();
    test_sum_and_gain();
    test_clip();
    test_output_ceiling();
    test_smooth_gain_change();
    test_usb_paths();
    test_meters();
    test_usb_channel_counts();
    test_spdif();
    test_outputs();
    test_ac3();
    if (bs) test_lipsync();
    test_out_delay();
    test_tv_choose();
    test_tv_analogue();
    test_prologic_pcm();
    test_prologic_ac3();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL ENGINE TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
