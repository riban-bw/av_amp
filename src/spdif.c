#include "spdif.h"
#include "board_config.h"
#include "i2s.h"
#include "mixer.h"
#include "audio_engine.h"
#include "spdif_rx.h"

#include <stdio.h>
#include "pico/stdlib.h"

#define CHECK_WORDS 160u            // receiver words decoded per check (40 frames)
#define HUNT_POLLS  2u              // bad checks on one setting before trying the next

// Settings to try when there is no signal. Each also decodes its neighbour
// above (44.1 decodes 48 kHz, 88.2 decodes 96): the measured rate then picks
// the exact one.
static const sp_rate_t hunt[] = { SP_RATE_44K1, SP_RATE_88K2, SP_RATE_32K };
#define N_HUNT (sizeof hunt / sizeof hunt[0])

typedef struct {
    sp_rate_t rate;                 // receiver setting
    uint8_t hunt_i;
    uint8_t good, bad;              // checks in a row
    bool present;
    uint32_t words, blocks;         // engine counters at the last check (rate measurement)
    uint32_t fs;                    // measured, 0 = not yet
} input_t;

static input_t in[N_SPDIF];
static spdif_status_t st;
static absolute_time_t poll_at;
static uint8_t gen;
static sprx_t chk;
static uint32_t snap[CHECK_WORDS];

// Decode the newest CHECK_WORDS words: true if they hold verified frames
// without a break.
static bool check_signal(uint32_t n) {
    uint32_t end = i2s_sp_word_pos(n);
    for (uint32_t i = 0; i < CHECK_WORDS; i++)
        snap[i] = i2s_sp_ring[n][(end - CHECK_WORDS + i) & (SP_RING_WORDS - 1u)];
    // The oldest words may have been overwritten while copying (the ring is
    // 128 frames; this takes microseconds): a bad check just counts as bad.
    int32_t out[2 * CHECK_WORDS / SPRX_WORDS_PER_FRAME];
    uint32_t got = 0;
    sprx_init(&chk);
    for (uint32_t i = 0; i < CHECK_WORDS; i++) sprx_word(&chk, snap[i], out, &got, CHECK_WORDS / SPRX_WORDS_PER_FRAME);
    return got >= 8u && chk.sync_losses == 0 && chk.parity_errors <= 1u;
}

static sp_rate_t rate_for(uint32_t fs) {
    if (fs < 38000u) return SP_RATE_32K;
    if (fs < 46000u) return SP_RATE_44K1;
    if (fs < 70000u) return SP_RATE_48K;
    if (fs < 92000u) return SP_RATE_88K2;
    return SP_RATE_96K;
}

static void set_rate(uint32_t n, sp_rate_t r) {
    if (in[n].rate == r) return;
    in[n].rate = r;
    i2s_sp_set_rate(n, r);
    if (engine_params.sp_src == n + 1u) engine_params.sp_gen = ++gen;   // the engine starts over
}

static void poll_input(uint32_t n) {
    input_t *p = &in[n];
    uint32_t words = engine_sp.words[n], blocks = engine_sp.blocks;
    uint32_t dw = words - p->words, db = blocks - p->blocks;
    p->words = words;
    p->blocks = blocks;
    if (check_signal(n)) {
        p->bad = 0;
        if (p->good < 255u) p->good++;
        if (p->good >= 2u && db >= 30u) {          // a whole poll decoded: the word rate is the source's
            p->fs = (uint32_t)((uint64_t)dw * AUDIO_FS / (4ull * BLOCK_FRAMES * db));
            set_rate(n, rate_for(p->fs));
        }
        if (p->good >= SP_PRESENT_POLLS) p->present = true;
        return;
    }
    p->good = 0;
    p->fs = 0;
    if (p->bad < 255u) p->bad++;
    if (p->bad >= SP_ABSENT_POLLS) p->present = false;
    if (!p->present && p->bad % HUNT_POLLS == 0u) {
        p->hunt_i = (uint8_t)((p->hunt_i + 1u) % N_HUNT);
        set_rate(n, hunt[p->hunt_i]);
    }
}

void spdif_init(void) {
    for (uint32_t n = 0; n < N_SPDIF; n++) {
        in[n].rate = SP_RATE_44K1;          // i2s_init's setting
        in[n].hunt_i = 0;
    }
    st.state = SPDIF_NONE;
    st.src = -1;
    st.play = TV_PLAY_NONE;
    engine_params.sp_src = 0;
    engine_params.tv_analog = 0;
    mixer_in_present[IN_TV] = false;
    poll_at = get_absolute_time();
}

void spdif_task(void) {
    if (!time_reached(poll_at)) return;
    poll_at = make_timeout_time_ms(SP_POLL_MS);
    for (uint32_t n = 0; n < N_SPDIF; n++) {
        poll_input(n);
        st.signal[n] = in[n].present;
    }
    tv_play_t want = tv_choose((tv_src_t)mixer.tv_src, in[SP_OPT].present, in[SP_ARC].present, HAVE_TV_ANALOGUE);
    int src = want == TV_PLAY_SPDIF ? (int)SP_OPT : want == TV_PLAY_HDMI ? (int)SP_ARC : -1;
    if (src != st.src) {
        st.src = src;
        st.switches++;
        engine_params.sp_src = (uint8_t)(src + 1);
        printf("spdif: input %s\n", spdif_src_name(src));
    }
    bool run = src >= 0 && engine_sp.src == (uint8_t)(src + 1) && engine_sp.state == SPE_RUN;
    st.state = src < 0 ? SPDIF_NONE : (run ? SPDIF_ACTIVE : SPDIF_ACQUIRING);
    st.fs = run ? engine_sp.fs : 0;
    st.ppm = run ? engine_sp.ppm : 0.0f;
    st.errors = engine_sp.parity_errors + engine_sp.sync_losses;
    // Analogue plays when chosen, and in auto until the digital input runs.
    bool analogue = want == TV_PLAY_ANALOGUE ||
                    (HAVE_TV_ANALOGUE && mixer.tv_src == TV_SRC_AUTO && src >= 0 && !run);
    engine_params.tv_analog = analogue;
    tv_play_t play = run ? want : (analogue ? TV_PLAY_ANALOGUE : TV_PLAY_NONE);
    if (play != st.play) {
        st.play = play;
        printf("tv: plays %s\n", mixer_tv_play_name(play));
    }
    bool present = play != TV_PLAY_NONE;
    if (mixer_in_present[IN_TV] != present) {
        mixer_in_present[IN_TV] = present;
        mixer_apply();
        if (run) printf("spdif: %s at %lu Hz (%+.0f ppm)\n", spdif_src_name(src), (unsigned long)st.fs, (double)st.ppm);
    }
}

void spdif_status(spdif_status_t *s) {
    *s = st;
}

const char *spdif_state_name(spdif_state_t s) {
    switch (s) {
    case SPDIF_ACQUIRING: return "acquiring";
    case SPDIF_ACTIVE: return "active";
    default: return "none";
    }
}

const char *spdif_src_name(int src) {
    return src == (int)SP_ARC ? "ARC" : (src == (int)SP_OPT ? "optical" : "none");
}
