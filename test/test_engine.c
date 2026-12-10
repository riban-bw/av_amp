// Host tests for the core-1 stereo mixer engine (process_block).
// Build and run: make -C test
#define __not_in_flash_func(f) f
#define tight_loop_contents() do {} while (0)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/i2s.h"
uint32_t i2s_rx_ring[RX_RING_WORDS];
uint32_t i2s_tx_ring[TX_RING_WORDS];
uint32_t i2s_spdif_ring[RX_RING_WORDS];
uint32_t i2s_rx_frame_pos(void) { return 0; }
uint32_t i2s_tx_frame_pos(void) { return 0; }

#include "../src/audio_engine.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

// ADC samples per frame, [line * 2 + side]; packed into the raw ring the way
// the PIO would deliver them before every block.
static int32_t rx_s[RING_FRAMES][N_ADC * 2];
// S/PDIF samples per frame [side], packed onto line 0 of the S/PDIF ring; lines
// 1-3 (GP11-13 in the real machine) carry junk that must be ignored.
static int32_t sp_s[RING_FRAMES][2];

static void reset_params(void) {
    engine_usb_play_ch = 2;
    engine_usb_rec_ch = 2;
    engine_usb_play_active = false;
    memset((void *)&engine_params, 0, sizeof engine_params);
    engine_params.master = 1.0f;
    memset((void *)&engine_stats, 0, sizeof engine_stats);
    memset(rx_s, 0, sizeof rx_s);
    memset(sp_s, 0, sizeof sp_s);
    engine_init();
}

static int32_t s24(int32_t v) { return (int32_t)((uint32_t)v << 8); }   // 24-bit -> left-justified

// ADC input i (0..3), side 0 = left, 1 = right.
static int32_t *rx_ch(uint32_t frame, uint32_t in, uint32_t side) { return &rx_s[frame % RING_FRAMES][in * 2 + side]; }
// DAC output, side 0 = left, 1 = right.
static int32_t tx_ch(uint32_t frame, uint32_t side) {
    return (int32_t)i2s_tx_ring[(frame % RING_FRAMES) * TX_WORDS_PER_FRAME + side];
}

// Run n blocks; rx block b is written to tx block b (same frames) for easy comparison.
static uint32_t blk_counter;
static void run_blocks(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t b = blk_counter++ % RING_BLOCKS;
        for (uint32_t f = 0; f < RING_FRAMES; f++) {
            i2s_pack_frame(rx_s[f], &i2s_rx_ring[f * RX_WORDS_PER_FRAME]);
            int32_t lanes[N_ADC * 2];
            for (uint32_t k = 0; k < N_ADC * 2; k++) lanes[k] = (int32_t)(0x5A5A5A00u ^ (k * 0x01010100u));
            lanes[0] = sp_s[f][0];
            lanes[1] = sp_s[f][1];
            i2s_pack_frame(lanes, &i2s_spdif_ring[f * RX_WORDS_PER_FRAME]);
        }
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
    printf("unity passthrough (In 1 L/R -> DAC L/R) is bit-exact and keeps the sides apart\n");
    reset_params();
    fill_rx_random(0, 0, 0x7FFFFF);
    fill_rx_random(0, 1, 0x7FFFFF);
    engine_params.in_gain[0] = 1.0f;
    engine_init();
    run_blocks_drain(700);   // past the 600-block fade-in
    CHECK(engine_faded_in(), "fade-in not complete");
    int bad = 0;
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        for (uint32_t s = 0; s < 2; s++)
            if (tx_ch(f, s) != *rx_ch(f, 0, s)) bad++;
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
    engine_params.in_gain[1] = 1.0f;
    engine_params.in_gain[3] = 1.0f;
    engine_params.in_gain[2] = 0.0f;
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
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 0, 0) = s24(0x700000); *rx_ch(f, 1, 0) = s24(0x700000); }
    engine_params.in_gain[0] = engine_params.in_gain[1] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    CHECK(tx_ch(5, 0) == (int32_t)0x7FFFFF00, "got %08x", (unsigned)tx_ch(5, 0));
    CHECK(tx_ch(5, 1) == 0, "right should be silent (%08x)", (unsigned)tx_ch(5, 1));
    CHECK(engine_stats.clipped > 0, "no clips counted");
    for (uint32_t f = 0; f < RING_FRAMES; f++) { *rx_ch(f, 0, 0) = s24(-0x700000); *rx_ch(f, 1, 0) = s24(-0x700000); }
    run_blocks_drain(8);
    CHECK(tx_ch(5, 0) == (int32_t)0x80000000, "neg got %08x", (unsigned)tx_ch(5, 0));
}

static void test_output_ceiling(void) {
    printf("output limit holds DAC peaks at the set level; USB record gets the mix unlimited\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++)
        for (uint32_t s = 0; s < 2; s++) *rx_ch(f, 0, s) = s24((f & 1) ? 0x600000 : -0x600000);   // 0.75 FS
    engine_params.in_gain[0] = 1.0f;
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
    CHECK(tx_ch(5, 0) == *rx_ch(5, 0, 0), "off: %08x vs %08x", (unsigned)tx_ch(5, 0), (unsigned)*rx_ch(5, 0, 0));
}

static double sine(uint32_t n) { return sin(2.0 * M_PI * 1000.0 * n / AUDIO_FS); }

// Feed a 1 kHz sine on In 1 left continuously for `blocks` blocks, recording DAC left.
static uint32_t sample_n;
static void run_sine(int blocks, float *out, size_t *n_out, size_t cap) {
    for (int i = 0; i < blocks; i++) {
        uint32_t b = blk_counter % RING_BLOCKS;
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++)
            *rx_ch(b * BLOCK_FRAMES + f, 0, 0) = s24((int32_t)(sine(sample_n++) * 0x3FFFFF));
        run_blocks_drain(1);
        for (uint32_t f = 0; f < BLOCK_FRAMES && *n_out < cap; f++)
            out[(*n_out)++] = (float)tx_ch(b * BLOCK_FRAMES + f, 0) / 2147483648.0f;
    }
}

static void test_smooth_gain_change(void) {
    printf("gain change is smooth (~5 ms time constant) and lands exactly on target\n");
    reset_params();
    engine_params.in_gain[0] = 0.0f;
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
    printf("USB playback is input 5; USB record carries the stereo mix\n");
    reset_params();
    engine_params.in_gain[IN_USB] = 1.0f;
    engine_params.in_gain[0] = 1.0f;
    for (uint32_t f = 0; f < RING_FRAMES; f++) *rx_ch(f, 0, 1) = s24(0x010000);   // In 1 right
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
    engine_params.in_gain[3] = 1.0f;
    engine_params.master = 0.5f;
    engine_init();
    run_blocks_drain(700);
    memset((void *)&engine_meters, 0, sizeof engine_meters);
    run_blocks_drain(RING_BLOCKS);
    CHECK(fabsf(engine_meters.in[3][1] - 0.5f) < 1e-6f, "in peak %.6f", engine_meters.in[3][1]);
    CHECK(engine_meters.in[3][0] == 0.0f, "in left %.6f", engine_meters.in[3][0]);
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
    engine_params.in_gain[2] = 1.0f;
    int32_t rec[BLOCK_FRAMES * 2];
    for (int b = 0; b < 700; b++) {
        run_blocks(1);
        spsc_read(&usb_rec_ring, rec, BLOCK_FRAMES * 2);
    }
    CHECK(rec[0] == s24(0x222222) && rec[1] == 0, "rec %08x %08x", (unsigned)rec[0], (unsigned)rec[1]);
}

// ---------------------------------------------------------------------------
// S/PDIF (input 6) and the USB mute used while the clocks are not at 48 kHz
// ---------------------------------------------------------------------------
static void test_spdif(void) {
    printf("S/PDIF is input 6: line 0 of its ring only; gain applies\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { sp_s[f][0] = s24(0x100000); sp_s[f][1] = s24(-0x080000); }
    engine_params.in_gain[IN_SPDIF] = 1.0f;
    engine_init();
    run_blocks_drain(700);
    CHECK(tx_ch(5, 0) == s24(0x100000), "DAC L %08x", (unsigned)tx_ch(5, 0));
    CHECK(tx_ch(5, 1) == s24(-0x080000), "DAC R %08x", (unsigned)tx_ch(5, 1));
    CHECK(fabsf(engine_meters.in[IN_SPDIF][0] - 0.125f) < 1e-6f, "meter %.6f", engine_meters.in[IN_SPDIF][0]);

    engine_params.in_gain[IN_SPDIF] = 0.5f;
    run_blocks_drain(400);
    CHECK(tx_ch(5, 0) == s24(0x080000), "half gain DAC L %08x", (unsigned)tx_ch(5, 0));

    engine_params.in_gain[IN_SPDIF] = 0.0f;          // not the clock master: muted by mixer.c
    run_blocks_drain(400);
    CHECK(tx_ch(5, 0) == 0 && tx_ch(5, 1) == 0, "off: DAC %08x %08x", (unsigned)tx_ch(5, 0), (unsigned)tx_ch(5, 1));

    printf("USB mute (clocks not at 48 kHz): USB play silent and flushed, record zeros, S/PDIF plays\n");
    reset_params();
    for (uint32_t f = 0; f < RING_FRAMES; f++) { sp_s[f][0] = s24(0x100000); sp_s[f][1] = s24(0x100000); }
    engine_params.in_gain[IN_SPDIF] = 1.0f;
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
    CHECK(tx_ch(5, 0) == s24(0x100000), "DAC L %08x (S/PDIF only)", (unsigned)tx_ch(5, 0));
    CHECK(engine_stats.usb_play_underruns == 0, "underruns %u", engine_stats.usb_play_underruns);
}

int main(void) {
    srand(1);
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
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL ENGINE TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
