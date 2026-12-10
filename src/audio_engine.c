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

volatile engine_params_t engine_params;
volatile engine_meters_t engine_meters;
volatile engine_stats_t engine_stats;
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

// Engine-side current values.
static float cur_in[N_IN], cur_master;
static float fade;
static volatile bool faded_in;

// Per-block scratch.
static float in_d[N_IN], in_end[N_IN], master_d, master_end, out_ceil;
static float pk_in[N_IN][2], pk_out[2];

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

static int32_t usb_play_blk[BLOCK_FRAMES * USB_PLAY_MAX];
static int32_t usb_rec_blk[BLOCK_FRAMES * USB_REC_MAX];
static int32_t hw_in[N_ADC * 2];
static int32_t sp_in[2];

static void __not_in_flash_func(process_block)(uint32_t rx_blk, uint32_t tx_blk) {
    const float inv_n = 1.0f / (float)BLOCK_FRAMES;
    uint32_t clips = 0;

    // --- USB playback block (or silence). 0 channels = off or being reconfigured. ---
    uint32_t play_ch = engine_usb_play_ch;
    uint32_t rec_ch = engine_usb_rec_ch;
    if (engine_params.usb_mute) {          // external clock not at 48 kHz: USB can't follow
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

    // --- Per-block gain targets and interpolation steps ---
    for (uint32_t i = 0; i < N_IN; i++) {
        float tgt = smooth_to(cur_in[i], engine_params.in_gain[i]);
        in_end[i] = tgt;
        in_d[i] = (tgt - cur_in[i]) * inv_n;
        pk_in[i][0] = pk_in[i][1] = 0.0f;
    }
    master_end = smooth_to(cur_master, engine_params.master);
    master_d = (master_end - cur_master) * inv_n;
    float c = engine_params.out_ceil;
    out_ceil = (c > 0.0f && c < 1.0f) ? c : 2.0f;   // 2.0: no ceiling below full scale
    pk_out[0] = pk_out[1] = 0.0f;

    // --- Sample loop ---
    for (uint32_t f = 0; f < BLOCK_FRAMES; f++) {
        uint32_t fr = rx_blk * BLOCK_FRAMES + f;
        i2s_unpack_frame(&i2s_rx_ring[fr * RX_WORDS_PER_FRAME], hw_in);
        i2s_unpack_lane0(&i2s_spdif_ring[fr * RX_WORDS_PER_FRAME], sp_in);
        float ml = 0.0f, mr = 0.0f;
        for (uint32_t i = 0; i < N_IN; i++) {
            cur_in[i] += in_d[i];
            float g = cur_in[i] * IN_SCALE, l, r;
            if (i < N_ADC) {
                l = (float)hw_in[2 * i] * g;
                r = (float)hw_in[2 * i + 1] * g;
            } else if (i == IN_SPDIF) {
                l = (float)sp_in[0] * g;
                r = (float)sp_in[1] * g;
            } else if (play_ch) {
                l = (float)usb_play_blk[f * 2] * g;
                r = (float)usb_play_blk[f * 2 + 1] * g;
            } else {
                l = r = 0.0f;
            }
            pk_in[i][0] = maxf(pk_in[i][0], absf(l));
            pk_in[i][1] = maxf(pk_in[i][1], absf(r));
            ml += l;
            mr += r;
        }
        cur_master += master_d;
        float gm = cur_master * fade;
        ml *= gm;
        mr *= gm;
        if (rec_ch) {
            bool z = engine_params.usb_mute;
            usb_rec_blk[f * 2] = z ? 0 : to_s32(ml, &clips);
            usb_rec_blk[f * 2 + 1] = z ? 0 : to_s32(mr, &clips);
        }
        // DAC: through the output ceiling (speaker protection).
        float ol = ml, or_ = mr;
        if (ol > out_ceil) { ol = out_ceil; clips++; } else if (ol < -out_ceil) { ol = -out_ceil; clips++; }
        if (or_ > out_ceil) { or_ = out_ceil; clips++; } else if (or_ < -out_ceil) { or_ = -out_ceil; clips++; }
        pk_out[0] = maxf(pk_out[0], absf(ol));
        pk_out[1] = maxf(pk_out[1], absf(or_));
        uint32_t tf = tx_blk * BLOCK_FRAMES + f;
        i2s_tx_ring[tf * TX_WORDS_PER_FRAME] = (uint32_t)to_s32(ol, &clips);
        i2s_tx_ring[tf * TX_WORDS_PER_FRAME + 1] = (uint32_t)to_s32(or_, &clips);
    }

    // --- Land exactly on the block-end values (no accumulated rounding) ---
    for (uint32_t i = 0; i < N_IN; i++) cur_in[i] = in_end[i];
    cur_master = master_end;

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
    for (uint32_t s = 0; s < 2; s++) engine_meters.out[s] = maxf(engine_meters.out[s], pk_out[s]);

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
    for (uint32_t i = 0; i < N_IN; i++) cur_in[i] = engine_params.in_gain[i];
    cur_master = engine_params.master;
    fade = 0.0f;
    faded_in = false;
}

void engine_launch_core1(void) {
    multicore_launch_core1(core1_main);
}

bool engine_faded_in(void) {
    return faded_in;
}
