#include "mixer.h"
#include "audio_engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

mixer_state_t mixer;
const char *const mixer_out_names[N_OUT] = { "fl", "fr", "c", "lfe", "sl", "sr" };
const char *const mixer_out_labels[N_OUT] = { "Front L", "Front R", "Centre", "LFE", "Surround L", "Surround R" };
bool mixer_in_present[N_IN];
static const uint32_t mixer_fs = AUDIO_FS;

static uint32_t ms_to_frames(float ms, uint32_t max_frames) {
    if (!(ms > 0.0f)) return 0;
    float f = ms * (float)mixer_fs / 1000.0f + 0.5f;
    return f >= (float)(max_frames - 1u) ? max_frames - 1u : (uint32_t)f;
}

float mixer_clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float mixer_db_to_lin(float db) {
    if (db <= GAIN_MIN_DB) return 0.0f;
    return powf(10.0f, db / 20.0f);
}

int mixer_input_parse(const char *s) {
    if (strcmp(s, "usb") == 0) return (int)IN_USB;
    if (strcmp(s, "spdif") == 0 || strcmp(s, "tv") == 0) return (int)IN_TV;   // "spdif": its old name
    char *end;
    long n = strtol(s, &end, 10);
    if (*end || n < 1 || n > (long)N_IN) return -1;
    return (int)n - 1;
}

int mixer_output_parse(const char *s) {
    for (int c = 0; c < (int)N_OUT; c++) if (strcmp(s, mixer_out_names[c]) == 0) return c;
    char *end;
    long n = strtol(s, &end, 10);
    if (*end || n < 1 || n > (long)N_OUT) return -1;
    return (int)n - 1;
}

const char *const mixer_tv_src_names[TV_SRC_N] = { "auto", "spdif", "hdmi", "analogue" };
const char *const mixer_tv_src_labels[TV_SRC_N] = { "Auto", "S/PDIF", "HDMI", "Analogue" };

const char *mixer_tv_play_name(tv_play_t p) {
    switch (p) {
    case TV_PLAY_SPDIF: return "S/PDIF";
    case TV_PLAY_HDMI: return "HDMI";
    case TV_PLAY_ANALOGUE: return "analogue";
    default: return "none";
    }
}

int mixer_tv_src_parse(const char *s) {
    int m = -1;
    for (int k = 0; k < (int)TV_SRC_N; k++) if (strcmp(s, mixer_tv_src_names[k]) == 0) m = k;
    if (strcmp(s, "optical") == 0) m = TV_SRC_SPDIF;
    if (strcmp(s, "arc") == 0) m = TV_SRC_HDMI;
    if (strcmp(s, "analog") == 0) m = TV_SRC_ANALOGUE;
    if (m == TV_SRC_ANALOGUE && !HAVE_TV_ANALOGUE) return -1;
    return m;
}

const char *const mixer_pl_names[3] = { "off", "auto", "on" };

int mixer_pl_parse(const char *s) {
    for (int m = 0; m < 3; m++) if (strcmp(s, mixer_pl_names[m]) == 0) return m;
    return -1;
}

const char *const mixer_name_presets[] = {
    "TV", "Blu-ray", "DVD", "CD", "Streamer", "Turntable", "Tuner", "Radio", "Tape", "Games console",
    "PC", "Laptop", "Phone", "Tablet", "Satellite", "Cable box", "Media player", "Projector", "DAC",
    "Microphone", "Aux",
};
const int mixer_name_preset_count = (int)(sizeof mixer_name_presets / sizeof mixer_name_presets[0]);

void mixer_default_name(int i, char *buf, size_t cap) {
    if (i == (int)IN_TV) snprintf(buf, cap, "TV");
    else if (i == (int)IN_USB) snprintf(buf, cap, "USB");
    else snprintf(buf, cap, "Line %d", i - (int)IN_LINE0 + 1);
}

void mixer_defaults(mixer_state_t *m) {
    memset(m, 0, sizeof *m);
    for (int i = 0; i < (int)N_IN; i++) {
        mix_input_t *in = &m->in[i];
        mixer_default_name(i, in->name, NAME_LEN);
        in->gain_db = 0.0f;
    }
    m->out.gain_db = -10.0f;     // conservative master level
    m->out.limit_db = -3.0f;     // the DAC feeds the speaker amplifier: keep below its clipping point
    for (int c = 0; c < (int)N_OUT; c++) m->out.trim_db[c] = 0.0f;
    m->ac3_drc = true;           // A/52: decoders apply the stream's compression by default
    m->lipsync_ms = 0.0f;
    m->tv_src = TV_SRC_AUTO;
    m->prologic = PL_MODE_AUTO;  // decode Dolby Surround marked Dolby Digital stereo, like a receiver
    for (int c = 0; c < (int)N_OUT; c++) m->out.delay_ms[c] = 0.0f;
}

void mixer_apply(void) {
    for (int i = 0; i < (int)N_IN; i++) {
        const mix_input_t *in = &mixer.in[i];
        // The digital input only while it plays (spdif.c): otherwise it is silent
        // anyway, and its meter should not show stray samples.
        bool off = in->mute || (i == (int)IN_TV && !mixer_in_present[i]);
        engine_params.in_gain[i] = off ? 0.0f : mixer_db_to_lin(in->gain_db);
    }
    engine_params.master = mixer.out.mute ? 0.0f : mixer_db_to_lin(mixer.out.gain_db);
    engine_params.out_ceil = mixer.out.limit_db < 0.0f ? mixer_db_to_lin(mixer.out.limit_db) : 0.0f;
    for (int c = 0; c < (int)N_OUT; c++)
        engine_params.out_trim[c] = mixer_db_to_lin(mixer_clamp(mixer.out.trim_db[c], TRIM_MIN_DB, TRIM_MAX_DB));
    engine_params.ac3_drc = mixer.ac3_drc ? 1 : 0;
    engine_params.pl_mode = mixer.prologic <= PL_MODE_ON ? mixer.prologic : PL_MODE_AUTO;
    for (int c = 0; c < (int)N_OUT; c++)
        engine_params.out_delay[c] = (uint16_t)ms_to_frames(mixer.out.delay_ms[c], OUT_DELAY_FRAMES);
    engine_params.sp_delay = ms_to_frames(mixer.lipsync_ms, LIPSYNC_MAX_FRAMES + 1u);
}
