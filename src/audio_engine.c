// Core-1 audio engine. EVERYTHING called from core 1 must live in RAM:
// functions are __not_in_flash_func, data is non-const, and no library calls
// are made (only inline FPU arithmetic). Core 0 can then write flash at any
// time without stalling audio.

#include "audio_engine.h"
#include "i2s.h"
#include "i2s_pack.h"

#include "pico/multicore.h"
#include "hardware/structs/systick.h"
#include "hardware/sync.h"
#include <math.h>

volatile engine_params_t engine_params;
volatile engine_meters_t engine_meters;
volatile engine_stats_t engine_stats;
volatile bool engine_usb_play_active;
volatile uint8_t engine_usb_play_ch;
volatile uint8_t engine_usb_rec_ch;

#define USB_PLAY_RING_SAMPLES 4096u   // power of two: >= 400 frames at 10 channels
#define USB_REC_RING_SAMPLES  4096u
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

// Engine-side current values.
static float cur_in[N_SRC];
static float cur_send[N_SRC][N_BUS_CH];
static float cur_out[N_DST];
static int16_t cur_src[N_DST];
static float fade;
static volatile bool faded_in;

// Per-block scratch.
static float in_d[N_SRC], in_end[N_SRC];
static float send_d[N_SRC][N_BUS_CH], send_end[N_SRC][N_BUS_CH];
static float out_d[N_DST], out_end[N_DST], out_ceil[N_DST];
static uint8_t src_active[N_SRC];
static float sig[N_SIGNALS];
static float pk_src[N_SRC], pk_bus[N_BUS_CH], pk_dst[N_DST], pk_ctr[N_PAIRS];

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

// ---------------------------------------------------------------------------
// Centre extraction. Each pair is split into three bands with two one-pole
// low-passes (low = lp_lo, mid = lp_hi - lp_lo, high = x - lp_hi: the bands
// add back to the input exactly). Per band, the short-term powers of L and R
// and their cross-product give a similarity: 2 <LR> / (<LL> + <RR>), 1 for
// identical signals, 0 for hard-panned, uncorrelated or out-of-phase ones.
// The centre is (L + R) / 2 per band, weighted by similarity^focus; it can be
// subtracted from L and R for an L/C/R split. Gains are worked out once per
// block from the powers and ramped across the next block.
// ---------------------------------------------------------------------------
#define CTR_BANDS     3
#define CTR_F_LO      200.0f            // band edges, Hz
#define CTR_F_HI      2000.0f
#define CTR_TAU_S     0.03f             // power averaging time constant

typedef struct {
    float l_lo, l_hi, r_lo, r_hi;       // one-pole filter states
    float sll[CTR_BANDS], srr[CTR_BANDS], slr[CTR_BANDS];   // this block's sums
    float pll[CTR_BANDS], prr[CTR_BANDS], plr[CTR_BANDS];   // smoothed powers
    float g[CTR_BANDS], gd[CTR_BANDS], ge[CTR_BANDS];       // band gains: current, step, block end
    float on, ond, one;                 // centre output level (fades on mode changes)
    float rem, remd, reme;              // amount removed from L/R
    uint8_t live;                       // state is valid (cleared when the pair goes idle)
} ctr_state_t;

static ctr_state_t ctr[N_PAIRS];
static uint8_t ctr_list[N_PAIRS];
static uint32_t n_ctr;
static float ctr_a_lo, ctr_a_hi, ctr_a_pow;

// Per block: which pairs run, and their gain ramps for this block.
static void __not_in_flash_func(ctr_begin_block)(float inv_n) {
    n_ctr = 0;
    for (uint32_t p = 0; p < N_PAIRS; p++) {
        ctr_state_t *c = &ctr[p];
        uint32_t mode = engine_params.ctr_mode[p];
        float on_t = mode != CTR_OFF ? 1.0f : 0.0f;
        float rem_t = mode != CTR_OFF ? engine_params.ctr_remove[p] : 0.0f;
        if (mode == CTR_OFF && c->on == 0.0f && c->rem == 0.0f) {
            if (c->live) {
                // Byte loop, not memset: core 1 must not call into flash.
                uint8_t *z = (uint8_t *)c;
                for (uint32_t i = 0; i < sizeof *c; i++) z[i] = 0;
                sig[SIG_CTR(p)] = 0.0f;
            }
            pk_ctr[p] = 0.0f;
            continue;
        }
        c->live = 1;
        uint32_t focus = engine_params.ctr_focus[p];
        bool bass = engine_params.ctr_bass[p] != 0;
        for (uint32_t b = 0; b < CTR_BANDS; b++) {
            float t;
            if (b == 0 && !bass) {
                t = 0.0f;
            } else if (mode == CTR_EXTRACT) {
                float den = c->pll[b] + c->prr[b];
                float s = den > 1e-12f ? 2.0f * c->plr[b] / den : 0.0f;
                s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
                t = s;
                if (focus >= 2) t *= s;
                if (focus >= 3) t *= t;
            } else {
                t = 1.0f;
            }
            c->ge[b] = smooth_to(c->g[b], t);
            c->gd[b] = (c->ge[b] - c->g[b]) * inv_n;
            c->sll[b] = c->srr[b] = c->slr[b] = 0.0f;
        }
        c->one = smooth_to(c->on, on_t);
        c->ond = (c->one - c->on) * inv_n;
        c->reme = smooth_to(c->rem, rem_t);
        c->remd = (c->reme - c->rem) * inv_n;
        pk_ctr[p] = 0.0f;
        ctr_list[n_ctr++] = (uint8_t)p;
    }
}

// Per frame: centre from sig[2p], sig[2p+1] into sig[SIG_CTR(p)]; optionally
// removes it from the pair.
static inline __attribute__((always_inline)) void ctr_frame(void) {
    const float alo = ctr_a_lo, ahi = ctr_a_hi;
    for (uint32_t q = 0; q < n_ctr; q++) {
        uint32_t p = ctr_list[q];
        ctr_state_t *c = &ctr[p];
        float l = sig[2 * p], r = sig[2 * p + 1];
        c->l_lo += alo * (l - c->l_lo);
        c->r_lo += alo * (r - c->r_lo);
        c->l_hi += ahi * (l - c->l_hi);
        c->r_hi += ahi * (r - c->r_hi);
        float bl[CTR_BANDS] = { c->l_lo, c->l_hi - c->l_lo, l - c->l_hi };
        float br[CTR_BANDS] = { c->r_lo, c->r_hi - c->r_lo, r - c->r_hi };
        float m = 0.0f;
        for (uint32_t b = 0; b < CTR_BANDS; b++) {
            c->sll[b] += bl[b] * bl[b];
            c->srr[b] += br[b] * br[b];
            c->slr[b] += bl[b] * br[b];
            c->g[b] += c->gd[b];
            m += c->g[b] * (bl[b] + br[b]);
        }
        m *= 0.5f;
        c->on += c->ond;
        c->rem += c->remd;
        float y = m * c->on;
        sig[SIG_CTR(p)] = y;
        pk_ctr[p] = maxf(pk_ctr[p], absf(y));
        float k = m * c->rem;
        sig[2 * p] = l - k;
        sig[2 * p + 1] = r - k;
    }
}

// Per block end: land on the ramp ends and fold this block into the powers.
static void __not_in_flash_func(ctr_end_block)(float inv_n) {
    const float a = ctr_a_pow;
    for (uint32_t q = 0; q < n_ctr; q++) {
        ctr_state_t *c = &ctr[ctr_list[q]];
        for (uint32_t b = 0; b < CTR_BANDS; b++) {
            c->g[b] = c->ge[b];
            c->pll[b] += a * (c->sll[b] * inv_n - c->pll[b]);
            c->prr[b] += a * (c->srr[b] * inv_n - c->prr[b]);
            c->plr[b] += a * (c->slr[b] * inv_n - c->plr[b]);
        }
        c->on = c->one;
        c->rem = c->reme;
    }
}
static int32_t usb_play_blk[BLOCK_FRAMES * USB_PLAY_MAX];
static int32_t usb_rec_blk[BLOCK_FRAMES * USB_REC_MAX];
static int32_t hw_in[N_HW_IN];
static int32_t hw_out[N_HW_OUT];

static void __not_in_flash_func(process_block)(uint32_t rx_blk, uint32_t tx_blk) {
    const float inv_n = 1.0f / (float)BLOCK_FRAMES;
    uint32_t clips = 0;

    // --- USB playback block (or silence). 0 channels = USB being reconfigured. ---
    uint32_t play_ch = engine_usb_play_ch;
    uint32_t rec_ch = engine_usb_rec_ch;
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

    // --- Per-block gain targets and interpolation steps ---
    for (uint32_t i = 0; i < N_SRC; i++) {
        float tgt = smooth_to(cur_in[i], engine_params.in_gain[i]);
        in_end[i] = tgt;
        in_d[i] = (tgt - cur_in[i]) * inv_n;
        uint8_t act = 0;
        for (uint32_t k = 0; k < N_BUS_CH; k++) {
            float c = cur_send[i][k];
            float b = smooth_to(c, engine_params.send[i][k]);
            send_end[i][k] = b;
            send_d[i][k] = (b - c) * inv_n;
            if (c != 0.0f || b != 0.0f) act = 1;
        }
        src_active[i] = act;
        pk_src[i] = 0.0f;
    }
    for (uint32_t k = 0; k < N_BUS_CH; k++) pk_bus[k] = 0.0f;
    ctr_begin_block(inv_n);
    for (uint32_t o = 0; o < N_DST; o++) {
        int16_t want = engine_params.out_src[o];
        float tgt;
        if (want != cur_src[o]) {
            tgt = 0.0f;                       // fade out this block, switch after
        } else {
            tgt = smooth_to(cur_out[o], engine_params.out_gain[o]);
        }
        out_end[o] = tgt;
        out_d[o] = (tgt - cur_out[o]) * inv_n;
        float c = engine_params.out_ceil[o];
        out_ceil[o] = (c > 0.0f && c < 1.0f) ? c : 2.0f;   // 2.0: no ceiling below full scale
        pk_dst[o] = 0.0f;
    }

    // --- Sample loop ---
    for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
        uint32_t fr = rx_blk * BLOCK_FRAMES + f;

        // Inputs: ADC lines (bit-transposed from the raw ring), then USB playback.
        i2s_unpack_frame(&i2s_rx_ring[fr * RAW_WORDS_PER_FRAME], hw_in);
        for (uint32_t i = 0; i < N_HW_IN; i++) {
            cur_in[i] += in_d[i];
            float x = (float)hw_in[i] * IN_SCALE * cur_in[i];
            sig[i] = x;
            pk_src[i] = maxf(pk_src[i], absf(x));
        }
        for (uint32_t c = 0; c < USB_PLAY_MAX; c++) {
            uint32_t i = N_HW_IN + c;
            cur_in[i] += in_d[i];
            float x = (c < play_ch) ? (float)usb_play_blk[f * play_ch + c] * IN_SCALE * cur_in[i] : 0.0f;
            sig[i] = x;
            pk_src[i] = maxf(pk_src[i], absf(x));
        }

        // Centre extraction (may also take the centre out of L/R).
        ctr_frame();

        // Buses.
        float *bus = &sig[N_SRC];
        for (uint32_t k = 0; k < N_BUS_CH; k++) bus[k] = 0.0f;
        for (uint32_t i = 0; i < N_SRC; i++) {
            if (!src_active[i]) continue;
            float x = sig[i];
            float *cs = cur_send[i];
            const float *ds = send_d[i];
            for (uint32_t k = 0; k < N_BUS_CH; k++) {
                cs[k] += ds[k];
                bus[k] += x * cs[k];
            }
        }
        for (uint32_t k = 0; k < N_BUS_CH; k++) pk_bus[k] = maxf(pk_bus[k], absf(bus[k]));

        // Destinations.
        uint32_t tf = tx_blk * BLOCK_FRAMES + f;
        for (uint32_t o = 0; o < N_DST; o++) {
            cur_out[o] += out_d[o];
            int16_t s = cur_src[o];
            float y = (s >= 0) ? sig[s] * cur_out[o] * fade : 0.0f;
            float c = out_ceil[o];
            if (y > c) { y = c; clips++; }
            else if (y < -c) { y = -c; clips++; }
            pk_dst[o] = maxf(pk_dst[o], absf(y));
            int32_t v = to_s32(y, &clips);
            if (o < N_HW_OUT) {
                hw_out[o] = v;
            } else if (o - N_HW_OUT < rec_ch) {
                usb_rec_blk[f * rec_ch + (o - N_HW_OUT)] = v;
            }
        }
        i2s_pack_frame(hw_out, &i2s_tx_ring[tf * RAW_WORDS_PER_FRAME]);
    }

    // --- Land exactly on the block-end values (no accumulated rounding) ---
    for (uint32_t i = 0; i < N_SRC; i++) {
        cur_in[i] = in_end[i];
        for (uint32_t k = 0; k < N_BUS_CH; k++) cur_send[i][k] = send_end[i][k];
    }
    for (uint32_t o = 0; o < N_DST; o++) cur_out[o] = out_end[o];
    ctr_end_block(inv_n);

    // --- Complete pending source switches ---
    for (uint32_t o = 0; o < N_DST; o++) {
        if (engine_params.out_src[o] != cur_src[o]) {
            cur_out[o] = 0.0f;
            cur_src[o] = engine_params.out_src[o];
        }
    }

    // --- USB record block ---
    if (rec_ch) {
        if (spsc_space(&usb_rec_ring) >= BLOCK_FRAMES * rec_ch) {
            spsc_write(&usb_rec_ring, usb_rec_blk, BLOCK_FRAMES * rec_ch);
        } else {
            engine_stats.usb_rec_overruns++;
        }
    }

    // --- Meters (peak hold until read by core 0) ---
    for (uint32_t i = 0; i < N_SRC; i++)
        engine_meters.src[i] = maxf(engine_meters.src[i], pk_src[i]);
    for (uint32_t k = 0; k < N_BUS_CH; k++)
        engine_meters.bus[k] = maxf(engine_meters.bus[k], pk_bus[k]);
    for (uint32_t o = 0; o < N_DST; o++)
        engine_meters.dst[o] = maxf(engine_meters.dst[o], pk_dst[o]);
    for (uint32_t p = 0; p < N_PAIRS; p++)
        engine_meters.ctr[p] = maxf(engine_meters.ctr[p], pk_ctr[p]);

    if (fade < 1.0f) {
        fade += FADE_STEP;
        if (fade >= 1.0f) { fade = 1.0f; faded_in = true; }
    }
    engine_stats.clipped += clips;
    engine_stats.blocks++;
}

static inline __attribute__((always_inline)) uint32_t blk_of(uint32_t frame_pos) {
    return frame_pos / BLOCK_FRAMES;
}

// Choose the TX block to write so it is two blocks ahead of the TX DMA.
static inline __attribute__((always_inline)) uint32_t tx_offset_for(uint32_t rx_blk) {
    uint32_t tb = blk_of(i2s_tx_frame_pos());
    return (tb + 2u + RING_BLOCKS - rx_blk) % RING_BLOCKS;
}

static void __not_in_flash_func(core1_main)(void) {
    // SysTick as a free-running cycle counter for load measurement.
    systick_hw->rvr = 0x00FFFFFFu;
    systick_hw->cvr = 0;
    systick_hw->csr = 0x5;   // enable, processor clock, no interrupt

    uint32_t next = 0;
    // Wait for the first block to complete.
    while (blk_of(i2s_rx_frame_pos()) == next) tight_loop_contents();
    uint32_t tx_off = tx_offset_for(next);

    for (;;) {
        uint32_t cur;
        while ((cur = blk_of(i2s_rx_frame_pos())) == next) tight_loop_contents();

        // If we are more than one block behind, skip ahead (counts as late).
        uint32_t behind = (cur + RING_BLOCKS - next) % RING_BLOCKS;
        if (behind >= 2u) {
            engine_stats.late_blocks++;
            next = (cur + RING_BLOCKS - 1u) % RING_BLOCKS;
        }

        uint32_t tx_blk = (next + tx_off) % RING_BLOCKS;
        // Keep at least one block between the TX DMA and the block being written.
        uint32_t tb = blk_of(i2s_tx_frame_pos());
        if (tx_blk == tb || tx_blk == (tb + 1u) % RING_BLOCKS) {
            tx_off = tx_offset_for(next);
            tx_blk = (next + tx_off) % RING_BLOCKS;
            engine_stats.tx_realigns++;
        }

        uint32_t t0 = systick_hw->cvr;
        process_block(next, tx_blk);
        uint32_t dt = (t0 - systick_hw->cvr) & 0x00FFFFFFu;
        if (dt > engine_stats.max_cycles) engine_stats.max_cycles = dt;

        next = (next + 1u) % RING_BLOCKS;
    }
}

void engine_init(void) {
    spsc_init(&usb_play_ring, usb_play_storage, USB_PLAY_RING_SAMPLES);
    spsc_init(&usb_rec_ring, usb_rec_storage, USB_REC_RING_SAMPLES);
    for (uint32_t o = 0; o < N_DST; o++) {
        cur_src[o] = engine_params.out_src[o];
        cur_out[o] = 0.0f;
    }
    for (uint32_t i = 0; i < N_SRC; i++) cur_in[i] = engine_params.in_gain[i];
    // Centre extraction coefficients (core 0: library maths is fine here).
    ctr_a_lo = 1.0f - expf(-6.2831853f * CTR_F_LO / (float)AUDIO_FS);
    ctr_a_hi = 1.0f - expf(-6.2831853f * CTR_F_HI / (float)AUDIO_FS);
    ctr_a_pow = 1.0f - expf(-(float)BLOCK_FRAMES / ((float)AUDIO_FS * CTR_TAU_S));
    for (uint32_t p = 0; p < N_PAIRS; p++) { ctr_state_t z = { 0 }; ctr[p] = z; }
    fade = 0.0f;
    faded_in = false;
}

void engine_launch_core1(void) {
    multicore_launch_core1(core1_main);
}

bool engine_faded_in(void) {
    return faded_in;
}
