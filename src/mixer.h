// Mixer model (core 0): user-facing parameters -> engine targets.
//
// N_IN stereo inputs (TV, Line 1-n from the ADCs, USB) summed into the front
// pair of a 5.1 output with a master level, mute and output limit; a Dolby
// Digital stream on S/PDIF feeds all six outputs. Each output has a trim
// (speaker level). There is no pan, balance, bus or routing.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "board_config.h"

#define NAME_LEN        16      // including terminator
#define GAIN_MIN_DB     (-80.0f) // at or below this = silence
#define IN_GAIN_MAX_DB  24.0f
#define OUT_GAIN_MAX_DB 12.0f
#define LIMIT_MIN_DB    (-40.0f)
#define TRIM_MIN_DB     (-20.0f)  // per-output speaker trim
#define TRIM_MAX_DB     10.0f

// The TV input's source: a setting, and what plays.
typedef enum { TV_SRC_AUTO, TV_SRC_SPDIF, TV_SRC_HDMI, TV_SRC_ANALOGUE, TV_SRC_N } tv_src_t;
typedef enum { TV_PLAY_NONE, TV_PLAY_SPDIF, TV_PLAY_HDMI, TV_PLAY_ANALOGUE } tv_play_t;

// The source the TV input should take: the one chosen, if it has a signal
// (analogue always counts, if fitted: it has no signal detection); auto takes
// the first with a signal of S/PDIF (optical), HDMI (ARC), analogue.
static inline tv_play_t tv_choose(tv_src_t mode, bool spdif, bool hdmi, bool analogue) {
    switch (mode) {
    case TV_SRC_SPDIF: return spdif ? TV_PLAY_SPDIF : TV_PLAY_NONE;
    case TV_SRC_HDMI: return hdmi ? TV_PLAY_HDMI : TV_PLAY_NONE;
    case TV_SRC_ANALOGUE: return analogue ? TV_PLAY_ANALOGUE : TV_PLAY_NONE;
    default:
        return spdif ? TV_PLAY_SPDIF : hdmi ? TV_PLAY_HDMI : analogue ? TV_PLAY_ANALOGUE : TV_PLAY_NONE;
    }
}

typedef struct {
    char name[NAME_LEN];
    float gain_db;
    bool mute;
} mix_input_t;

typedef struct {
    float gain_db;              // master level
    bool mute;
    float limit_db;             // DAC ceiling in dBFS (LIMIT_MIN_DB..0); 0 = no limit
    float trim_db[N_OUT];       // per output (OUT_FL..OUT_SR), TRIM_MIN_DB..TRIM_MAX_DB
    float delay_ms[N_OUT];      // per output (speaker distance), 0..OUT_DELAY_MAX_MS
} mix_output_t;

typedef struct {
    mix_input_t in[N_IN];       // TV (input 1), Line 1..N_LINE, USB (last)
    uint8_t tv_src;             // TV input source: tv_src_t
    mix_output_t out;
    bool ac3_drc;               // Dolby Digital: apply the stream's dynamic range control
    float lipsync_ms;           // S/PDIF input delay (picture catch-up), 0..LIPSYNC_MAX_MS
    uint8_t prologic;           // Pro Logic decoding of stereo: engine_pl_mode_t (off, auto, on)
} mixer_state_t;

extern const char *const mixer_out_names[N_OUT];   // "fl", "fr", "c", "lfe", "sl", "sr"
extern const char *const mixer_out_labels[N_OUT];  // "Front L", ... for displays

extern mixer_state_t mixer;


// Presence, filled in by hw.c: the ADCs (a build setting); USB while playback is enabled;
// the digital input while it plays (spdif.c).
extern bool mixer_in_present[N_IN];

void mixer_defaults(mixer_state_t *m);

// Recompute all engine targets from the mixer state.
void mixer_apply(void);

float mixer_db_to_lin(float db);
float mixer_clamp(float v, float lo, float hi);

// Input number as used by commands: 1 (or "spdif"), 2.. the lines, last (or "usb"). -1 if invalid.
int mixer_input_parse(const char *s);

// Output channel by name (fl, fr, c, lfe, sl, sr) or number 1-6; -1 if invalid.
int mixer_output_parse(const char *s);

// TV source setting names: command words ("auto", "spdif", "hdmi", "analogue")
// and labels ("Auto", "S/PDIF", "HDMI", "Analogue"); what plays ("S/PDIF",
// "HDMI", "analogue", "none"). Parse accepts optical, arc, analog too; -1 if
// invalid (analogue without an ADC 1 included).
extern const char *const mixer_tv_src_names[TV_SRC_N];
extern const char *const mixer_tv_src_labels[TV_SRC_N];
const char *mixer_tv_play_name(tv_play_t p);
int mixer_tv_src_parse(const char *s);

// Pro Logic mode names ("off", "auto", "on") and parse (-1 if invalid).
extern const char *const mixer_pl_names[3];
int mixer_pl_parse(const char *s);

// Factory name of input i ("TV", "Line 1", "USB").
void mixer_default_name(int i, char *buf, size_t cap);

// Common hi-fi and AV source names offered when naming an input.
extern const char *const mixer_name_presets[];
extern const int mixer_name_preset_count;

