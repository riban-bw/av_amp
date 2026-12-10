// Core-1 audio engine. EVERYTHING called from core 1 must live in RAM:
// functions are __not_in_flash_func (AC3_RAM in the decoder), data is
// non-const, and no library calls are made (only inline FPU arithmetic). Core 0
// can then write flash at any time without stalling audio.
//
// Two contexts on core 1:
//   * engine_tick (SysTick interrupt, ENGINE_TICKS_PER_BLOCK per 48 kHz block):
//     processes every block the receive DMA has completed. It also parses the
//     S/PDIF data for IEC 61937 bursts and collects AC-3 frames.
//   * thread mode: the AC-3 decoder (engine_ac3_poll), which fills ac3_ring with
//     decoded 5.1 audio; the interrupt plays it. A syncframe takes a few ms to
//     decode, so the mixer must be able to pre-empt it.

#include "audio_engine.h"
#include "i2s.h"
#include "i2s_pack.h"
#include "iec61937.h"
#include "ac3.h"

#include "pico/multicore.h"
#include "hardware/structs/systick.h"
#include "hardware/structs/m33.h"
#include "hardware/sync.h"
#if PICO_ON_DEVICE
#include "hardware/exception.h"
#endif

volatile engine_params_t engine_params;
volatile engine_meters_t engine_meters;
volatile engine_stats_t engine_stats;
volatile engine_ac3_t engine_ac3;
volatile bool engine_usb_play_active;
volatile uint8_t engine_usb_play_ch;
volatile uint8_t engine_usb_rec_ch;

#define USB_PLAY_RING_SAMPLES 1024u   // power of two: 512 stereo frames
#define USB_REC_RING_SAMPLES  1024u
static int32_t usb_play_storage[USB_PLAY_RING_SAMPLES];
static int32_t usb_rec_storage[USB_REC_RING_SAMPLES];
spsc_t usb_play_ring;
spsc_t usb_rec_ring;

// Smoothing: once per block, current += (target - current) * SMOOTH.
#define SMOOTH        0.065f            // time constant ~5 ms at 3000 blocks/s
#define FADE_STEP     (1.0f / 600.0f)   // start-up fade-in: 600 blocks = 200 ms
#define IN_SCALE      (1.0f / 2147483648.0f)
#define OUT_SCALE     2147483648.0f
#define OUT_MAX       0.99999988f       // 1 - 2^-23: largest value that fits int32 after scaling
#define SNAP          1e-5f             // gains this close to their target snap to it
#define DMX           0.70710678f       // USB record downmix: centre and surrounds at -3 dB

// Engine-side current values: inputs, record (master) and each output (master x trim).
static float cur_in[N_IN], cur_rec, cur_out[N_OUT];
static float fade;
static volatile bool faded_in;

// Per-block scratch.
static float in_d[N_IN], in_end[N_IN], rec_d, rec_end, out_d[N_OUT], out_end[N_OUT], out_ceil;
static float pk_in[N_IN][2], pk_out[N_OUT];

// ---------------------------------------------------------------------------
// S/PDIF bitstream and decoded AC-3 audio
// ---------------------------------------------------------------------------
static iec_t iec;                                     // filled by the interrupt
static ac3_dec_t ac3;                                 // used by the thread
static float ac3_pcm[AC3_OUT_N][AC3_BLOCK_SAMPLES];   // one decoded block
// Dolby Digital buffers: the decoded 5.1 ring (written by the thread, read by
// the interrupt) and the compressed frame queue (written by the interrupt's
// parser, read by the thread), which also holds the lip-sync backlog.
static float ac3_ring[AC3_RING_FRAMES][AC3_OUT_N];
static uint8_t ac3_queue[AC3_QUEUE_BYTES];
static volatile uint32_t ac3_wr, ac3_rd;              // free-running frame counts
static uint32_t ac3_pad;                              // silent frames still to play before the ring
static volatile uint32_t ac3_dly;                     // lip-sync delay in force for AC-3 (frames)
static volatile bool ac3_resync;                      // thread -> interrupt: drop decoded audio, restart
// Per-output delay lines (speaker distance), after the limit.
static float out_dl[N_OUT][OUT_DELAY_FRAMES];
static uint32_t out_dw;
static float ac3_blk[BLOCK_FRAMES][AC3_OUT_N];        // this block's decoded frames
_Static_assert((AC3_RING_FRAMES & (AC3_RING_FRAMES - 1)) == 0, "AC-3 ring must be a power of two");
// Steady state: a decoded frame is written when about AC3_PAD_FRAMES (plus
// decode-time jitter) are left, so it must fit on top of that.
_Static_assert(AC3_RING_FRAMES >= AC3_FRAME_SAMPLES + AC3_PAD_FRAMES, "AC-3 ring too small");
_Static_assert((OUT_DELAY_FRAMES & (OUT_DELAY_FRAMES - 1)) == 0, "output delay line must be a power of two");

static inline __attribute__((always_inline)) uint32_t cycles(void) {
    return m33_hw->dwt_cyccnt;
}

static inline __attribute__((always_inline)) float absf(float x) {
    return x < 0.0f ? -x : x;
}

static inline __attribute__((always_inline)) float maxf(float a, float b) {
    return a > b ? a : b;
}

static inline __attribute__((always_inline)) int32_t to_s32(float y, uint32_t *clips) {
    if (y > OUT_MAX) { if (y > 1.0f) (*clips)++; y = OUT_MAX; }
    else if (y < -1.0f) { (*clips)++; y = -1.0f; }
    return (int32_t)(y * OUT_SCALE) & (int32_t)0xFFFFFF00;
}

// Value a smoothed gain reaches at the end of this block (one-pole, snapping
// exactly onto the target when close so unity gain is bit-exact).
static inline __attribute__((always_inline)) float smooth_to(float cur, float tgt) {
    float b = cur + (tgt - cur) * SMOOTH;
    float d = tgt - b;
    if (absf(d) < SNAP * (absf(tgt) > 1.0f ? absf(tgt) : 1.0f)) b = tgt;
    return b;
}

// Take this block's decoded AC-3 frames from the ring (or silence). Returns
// true if any decoded audio plays in this block.
static bool __not_in_flash_func(ac3_take_block)(void) {
    if (ac3_resync) {                        // the lip-sync delay changed: start over
        ac3_rd = ac3_wr;
        engine_ac3.play = AC3_IDLE;
        __dmb();
        ac3_resync = false;
        return false;
    }
    uint32_t avail = ac3_wr - ac3_rd;
    switch (engine_ac3.play) {
    case AC3_IDLE:
        if (avail >= AC3_START_FRAMES) {
            engine_ac3.play = AC3_BUFFERING;
            ac3_pad = AC3_PAD_FRAMES + ac3_dly;  // the lip-sync delay is this silence: then constant
        } else if (!iec.hold && avail) {
            ac3_rd = ac3_wr;                 // the bitstream stopped: drop the remainder
        }
        return false;
    case AC3_BUFFERING:
        if (ac3_pad > BLOCK_FRAMES) { ac3_pad -= BLOCK_FRAMES; return false; }
        engine_ac3.play = AC3_PLAYING;
        /* fall through */
    default:
        if (avail < BLOCK_FRAMES) {
            // An underrun only if frames are still waiting or bursts still
            // arriving (the last one less than a period ago); otherwise the
            // stream simply ended.
            if (iec_queued(&iec) || iec.hold > IEC_HOLD_FRAMES - IEC_PERIOD_AC3 - BLOCK_FRAMES)
                engine_ac3.underruns++;
            engine_ac3.play = AC3_IDLE;
            return false;
        }
        __dmb();
        for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
            const float *src = ac3_ring[(ac3_rd + f) & (AC3_RING_FRAMES - 1u)];
            for (uint32_t c = 0; c < AC3_OUT_N; c++) ac3_blk[f][c] = src[c];
        }
        __dmb();
        ac3_rd += BLOCK_FRAMES;
        return true;
    }
}

static int32_t usb_play_blk[BLOCK_FRAMES * USB_PLAY_MAX];
static int32_t usb_rec_blk[BLOCK_FRAMES * USB_REC_MAX];
static int32_t hw_in[I2S_RX_LANES * 2];
static int32_t sp_in[2];

static void __not_in_flash_func(process_block)(uint32_t rx_blk, uint32_t tx_blk) {
    const float inv_n = 1.0f / (float)BLOCK_FRAMES;
    uint32_t clips = 0;

    // --- USB playback block (or silence). 0 channels = off or being reconfigured. ---
    uint32_t play_ch = engine_usb_play_ch;
    uint32_t rec_ch = engine_usb_rec_ch;
    if (engine_params.usb_mute) {          // USB can't follow the clocks
        spsc_skip(&usb_play_ring, spsc_count(&usb_play_ring));
        play_ch = 0;
    }
    if (play_ch == 0) {
        spsc_skip(&usb_play_ring, spsc_count(&usb_play_ring));   // flush
    }
    if (play_ch && spsc_count(&usb_play_ring) >= BLOCK_FRAMES * play_ch) {
        spsc_read(&usb_play_ring, usb_play_blk, BLOCK_FRAMES * play_ch);
    } else {
        for (uint32_t i = 0; i < BLOCK_FRAMES * USB_PLAY_MAX; i++) usb_play_blk[i] = 0;
        if (play_ch && engine_usb_play_active) engine_stats.usb_play_underruns++;
        play_ch = 0;
    }

    // --- Decoded Dolby Digital for this block ---
    bool ac3_on = ac3_take_block();
    // Any AC-3 audio still in the buffers: the S/PDIF input is not PCM yet.
    bool ac3_busy = engine_ac3.play != AC3_IDLE || ac3_wr != ac3_rd || iec_queued(&iec);
    uint32_t od[N_OUT];
    for (uint32_t c = 0; c < N_OUT; c++) {
        od[c] = engine_params.out_delay[c];
        if (od[c] >= OUT_DELAY_FRAMES) od[c] = OUT_DELAY_FRAMES - 1u;
    }

    // --- Per-block gain targets and interpolation steps ---
    for (uint32_t i = 0; i < N_IN; i++) {
        float tgt = smooth_to(cur_in[i], engine_params.in_gain[i]);
        in_end[i] = tgt;
        in_d[i] = (tgt - cur_in[i]) * inv_n;
        pk_in[i][0] = pk_in[i][1] = 0.0f;
    }
    float master = engine_params.master;
    rec_end = smooth_to(cur_rec, master);
    rec_d = (rec_end - cur_rec) * inv_n;
    for (uint32_t c = 0; c < N_OUT; c++) {
        out_end[c] = smooth_to(cur_out[c], master * engine_params.out_trim[c]);
        out_d[c] = (out_end[c] - cur_out[c]) * inv_n;
        pk_out[c] = 0.0f;
    }
    float ce = engine_params.out_ceil;
    out_ceil = (ce > 0.0f && ce < 1.0f) ? ce : 2.0f;   // 2.0: no ceiling below full scale

    // --- Sample loop ---
    for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
        uint32_t fr = rx_blk * BLOCK_FRAMES + f;
        i2s_unpack_frame(&i2s_rx_ring[fr * RX_WORDS_PER_FRAME], hw_in);
        i2s_unpack_lane0(&i2s_spdif_ring[fr * RX_WORDS_PER_FRAME], sp_in);
        iec_frame(&iec, sp_in[0], sp_in[1]);
        bool sp_pcm = iec.hold == 0 && !ac3_busy;   // a bitstream must never be played as PCM

        float mix[N_OUT];
        mix[OUT_FL] = mix[OUT_FR] = 0.0f;
        for (uint32_t i = 0; i < N_IN; i++) {
            cur_in[i] += in_d[i];
            float g = cur_in[i] * IN_SCALE, l, r;
            if (i >= IN_ADC0 && i < IN_ADC0 + N_ADC) {
                l = (float)hw_in[2 * (i - IN_ADC0)] * g;
                r = (float)hw_in[2 * (i - IN_ADC0) + 1] * g;
            } else if (i == IN_SPDIF) {
                if (sp_pcm) {
                    l = (float)sp_in[0] * g;
                    r = (float)sp_in[1] * g;
                } else {
                    l = r = 0.0f;
                }
            } else if (play_ch) {
                l = (float)usb_play_blk[f * 2] * g;
                r = (float)usb_play_blk[f * 2 + 1] * g;
            } else {
                l = r = 0.0f;
            }
            pk_in[i][0] = maxf(pk_in[i][0], absf(l));
            pk_in[i][1] = maxf(pk_in[i][1], absf(r));
            mix[OUT_FL] += l;
            mix[OUT_FR] += r;
        }
        if (ac3_on) {
            float g = cur_in[IN_SPDIF];
            const float *a = ac3_blk[f];
            for (uint32_t c = 0; c < N_OUT; c++) {
                float v = a[c] * g;
                if (c >= OUT_C) mix[c] = v; else mix[c] += v;
            }
            float lfe = absf(a[OUT_LFE] * g), cc = absf(a[OUT_C] * g);
            pk_in[IN_SPDIF][0] = maxf(pk_in[IN_SPDIF][0],
                                     maxf(maxf(absf(a[OUT_FL] * g), absf(a[OUT_SL] * g)), maxf(cc, lfe)));
            pk_in[IN_SPDIF][1] = maxf(pk_in[IN_SPDIF][1],
                                     maxf(maxf(absf(a[OUT_FR] * g), absf(a[OUT_SR] * g)), maxf(cc, lfe)));
        } else {
            mix[OUT_C] = mix[OUT_LFE] = mix[OUT_SL] = mix[OUT_SR] = 0.0f;
        }

        // USB record: stereo downmix after the master level (before trims and limit).
        cur_rec += rec_d;
        if (rec_ch) {
            bool z = engine_params.usb_mute;
            float gr = cur_rec * fade;
            float rl = (mix[OUT_FL] + DMX * (mix[OUT_C] + mix[OUT_SL])) * gr;
            float rr = (mix[OUT_FR] + DMX * (mix[OUT_C] + mix[OUT_SR])) * gr;
            usb_rec_blk[f * 2] = z ? 0 : to_s32(rl, &clips);
            usb_rec_blk[f * 2 + 1] = z ? 0 : to_s32(rr, &clips);
        }

        // DACs: master x trim, through the output ceiling (speaker protection),
        // then each output's delay line.
        uint32_t tf = (tx_blk * BLOCK_FRAMES + f) * TX_WORDS_PER_FRAME;
        uint32_t dw = out_dw;
        for (uint32_t c = 0; c < N_OUT; c++) {
            cur_out[c] += out_d[c];
            float o = mix[c] * cur_out[c] * fade;
            if (o > out_ceil) { o = out_ceil; clips++; } else if (o < -out_ceil) { o = -out_ceil; clips++; }
            pk_out[c] = maxf(pk_out[c], absf(o));
            out_dl[c][dw] = o;
            o = out_dl[c][(dw - od[c]) & (OUT_DELAY_FRAMES - 1u)];
            i2s_tx_ring[c >> 1][tf + (c & 1u)] = (uint32_t)to_s32(o, &clips);
        }
        out_dw = (dw + 1u) & (OUT_DELAY_FRAMES - 1u);
    }

    // --- Land exactly on the block-end values (no accumulated rounding) ---
    for (uint32_t i = 0; i < N_IN; i++) cur_in[i] = in_end[i];
    cur_rec = rec_end;
    for (uint32_t c = 0; c < N_OUT; c++) cur_out[c] = out_end[c];

    // --- USB record block ---
    if (rec_ch) {
        if (spsc_space(&usb_rec_ring) >= BLOCK_FRAMES * rec_ch) {
            spsc_write(&usb_rec_ring, usb_rec_blk, BLOCK_FRAMES * rec_ch);
        } else {
            engine_stats.usb_rec_overruns++;
        }
    }

    // --- Meters (peak hold until read by core 0) ---
    for (uint32_t i = 0; i < N_IN; i++)
        for (uint32_t s = 0; s < 2; s++) engine_meters.in[i][s] = maxf(engine_meters.in[i][s], pk_in[i][s]);
    for (uint32_t c = 0; c < N_OUT; c++) engine_meters.out[c] = maxf(engine_meters.out[c], pk_out[c]);

    engine_ac3.bitstream = iec.hold != 0;
    engine_ac3.data_type = iec.type;
    engine_ac3.dropped = iec.dropped;
    engine_ac3.other = iec.other;

    if (fade < 1.0f) {
        fade += FADE_STEP;
        if (fade >= 1.0f) { fade = 1.0f; faded_in = true; }
    }
    engine_stats.clipped += clips;
    engine_stats.blocks++;
}

// ---------------------------------------------------------------------------
// AC-3 decoder (core 1 thread mode)
// ---------------------------------------------------------------------------
bool __not_in_flash_func(engine_ac3_poll)(void) {
    if (ac3_resync) return false;           // the interrupt hasn't restarted yet
    uint32_t want = engine_params.sp_delay;
    if (want > LIPSYNC_MAX_FRAMES) want = LIPSYNC_MAX_FRAMES;
    if (want != ac3_dly) {
        // Lip-sync delay changed: the queued backlog and the decoded audio were
        // sized for the old one. Drop both and start over (a short gap).
        iec.rd = iec.wr;
        ac3_dly = want;
        if (engine_ac3.play != AC3_IDLE || ac3_wr != ac3_rd) {
            __dmb();
            ac3_resync = true;
        }
        return true;
    }
    if (iec.rd == iec.wr) return false;
    // Starting (or restarting after an underrun): only the newest frame is
    // wanted. Older ones would add their wait to the lip-sync delay for good.
    if (engine_ac3.play == AC3_IDLE && ac3_wr == ac3_rd && iec_queued(&iec) > 1u) {
        iec.dropped += iec_queued(&iec) - 1u;
        iec.rd = (uint8_t)(iec.wr - 1u);
    }
    // Room for a whole syncframe, so the decoder never waits half way.
    if (AC3_RING_FRAMES - (ac3_wr - ac3_rd) < AC3_FRAME_SAMPLES) return false;
    __dmb();
    uint32_t k = iec.rd & (IEC_SLOTS - 1u);
    uint32_t len = iec.len[k];
    uint32_t t0 = cycles();
    const uint8_t *frame = iec.q + iec.off[k];
    ac3.drc = engine_params.ac3_drc != 0;
    ac3_err_t e = ac3_frame_begin(&ac3, frame, (int)len);
    for (int b = 0; b < AC3_BLOCKS; b++) {
        if (e == AC3_OK) e = ac3_block(&ac3, b, ac3_pcm);
        if (e != AC3_OK)
            for (uint32_t c = 0; c < AC3_OUT_N; c++)
                for (uint32_t i = 0; i < AC3_BLOCK_SAMPLES; i++) ac3_pcm[c][i] = 0.0f;
        uint32_t w = ac3_wr;
        for (uint32_t i = 0; i < AC3_BLOCK_SAMPLES; i++) {
            float *dst = ac3_ring[(w + i) & (AC3_RING_FRAMES - 1u)];
            for (uint32_t c = 0; c < AC3_OUT_N; c++) dst[c] = ac3_pcm[c][i];
        }
        __dmb();
        ac3_wr = w + AC3_BLOCK_SAMPLES;
    }
    __dmb();
    iec.rd++;                           // frame back to the parser
    if (e == AC3_OK) {
        engine_ac3.frames++;
        engine_ac3.acmod = (uint8_t)ac3.acmod;
        engine_ac3.lfeon = (uint8_t)ac3.lfeon;
        engine_ac3.bitrate = (uint16_t)ac3.bitrate;
        engine_ac3.fs = (uint32_t)ac3.fs;
    } else {
        engine_ac3.errors++;
        float g = ac3.dither_gain;
        for (uint32_t c = 0; c < AC3_OUT_N; c++)
            for (uint32_t i = 0; i < AC3_BLOCK_SAMPLES; i++) ac3.delay[c][i] = 0.0f;
        ac3.dither_gain = g;
    }
    uint32_t dt = cycles() - t0;
    if (dt > engine_ac3.max_cycles) engine_ac3.max_cycles = dt;
    return true;
}

// ---------------------------------------------------------------------------
// Block scheduling (SysTick interrupt)
// ---------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t blk_of(uint32_t frame_pos) {
    return frame_pos / BLOCK_FRAMES;
}

// Choose the TX block to write so it is two blocks ahead of the TX DMA.
static inline __attribute__((always_inline)) uint32_t tx_offset_for(uint32_t rx_blk) {
    uint32_t tb = blk_of(i2s_tx_frame_pos());
    return (tb + 2u + RING_BLOCKS - rx_blk) % RING_BLOCKS;
}

static bool tick_started;
static uint32_t next_blk, tx_off;

// Process every block the RX DMA has completed since the last call.
void __not_in_flash_func(engine_tick)(void) {
    uint32_t cur = blk_of(i2s_rx_frame_pos());
    if (!tick_started) {
        if (cur == 0) return;             // wait for the first block to complete
        tick_started = true;
        next_blk = 0;
        tx_off = tx_offset_for(0);
    }
    while (cur != next_blk) {
        // If we are more than one block behind, skip ahead (counts as late).
        uint32_t behind = (cur + RING_BLOCKS - next_blk) % RING_BLOCKS;
        if (behind >= 2u) {
            engine_stats.late_blocks++;
            next_blk = (cur + RING_BLOCKS - 1u) % RING_BLOCKS;
        }

        uint32_t tx_blk = (next_blk + tx_off) % RING_BLOCKS;
        // Keep at least one block between the TX DMA and the block being written.
        uint32_t tb = blk_of(i2s_tx_frame_pos());
        if (tx_blk == tb || tx_blk == (tb + 1u) % RING_BLOCKS) {
            tx_off = tx_offset_for(next_blk);
            tx_blk = (next_blk + tx_off) % RING_BLOCKS;
            engine_stats.tx_realigns++;
        }

        uint32_t t0 = cycles();
        process_block(next_blk, tx_blk);
        uint32_t dt = cycles() - t0;
        if (dt > engine_stats.max_cycles) engine_stats.max_cycles = dt;

        next_blk = (next_blk + 1u) % RING_BLOCKS;
        cur = blk_of(i2s_rx_frame_pos());
    }
}

static void __not_in_flash_func(core1_main)(void) {
    // DWT cycle counter for load measurement.
    m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
    // SysTick: ENGINE_TICKS_PER_BLOCK interrupts per 48 kHz block (engine_tick).
    systick_hw->rvr = AUDIO_SYS_CLK_HZ / (AUDIO_FS / BLOCK_FRAMES) / ENGINE_TICKS_PER_BLOCK - 1u;
    systick_hw->cvr = 0;
    systick_hw->csr = 0x7;   // enable, interrupt, processor clock
    // Thread mode: decode Dolby Digital whenever a frame is waiting.
    for (;;) {
        if (!engine_ac3_poll()) __wfi();
    }
}

void engine_init(void) {
    spsc_init(&usb_play_ring, usb_play_storage, USB_PLAY_RING_SAMPLES);
    spsc_init(&usb_rec_ring, usb_rec_storage, USB_REC_RING_SAMPLES);
    for (uint32_t i = 0; i < N_IN; i++) cur_in[i] = engine_params.in_gain[i];
    cur_rec = engine_params.master;
    for (uint32_t c = 0; c < N_OUT; c++) cur_out[c] = engine_params.master * engine_params.out_trim[c];
    fade = 0.0f;
    faded_in = false;
    iec_init(&iec, ac3_queue, AC3_QUEUE_BYTES);
    ac3_reset(&ac3);
    ac3_wr = ac3_rd = 0;
    ac3_dly = 0;
    ac3_resync = false;
    out_dw = 0;
    engine_ac3.play = AC3_IDLE;
    tick_started = false;
}

void engine_launch_core1(void) {
    ac3_tables_init();       // uses libm: core 0, before core 1 starts
#if PICO_ON_DEVICE
    // The vector table is shared by both cores; only core 1 enables SysTick.
    exception_set_exclusive_handler(SYSTICK_EXCEPTION, engine_tick);
#endif
    multicore_launch_core1(core1_main);
}

bool engine_faded_in(void) {
    return faded_in;
}
