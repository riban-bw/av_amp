// Mixer model (core 0): user-facing parameters -> engine target gains.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "board_config.h"

#define NAME_LEN        12      // including terminator
#define GAIN_MIN_DB     (-80.0f) // at or below this = silence
#define IN_GAIN_MAX_DB  24.0f
#define SEND_MAX_DB     12.0f
#define BUS_GAIN_MAX_DB 12.0f
#define OUT_GAIN_MAX_DB 12.0f
#define LIMIT_MIN_DB    (-40.0f)

typedef struct {
    char name[NAME_LEN];
    float gain_db;
    int8_t pan;                 // -100 (L) .. +100 (R)
    bool mute;
    bool link;                  // stereo-linked with its pair partner
    bool send_on[N_BUSES];
    float send_db[N_BUSES];
} mix_input_t;

typedef struct {
    char name[NAME_LEN];
    float gain_db;
    bool mute;
} mix_bus_t;

typedef struct {
    char name[NAME_LEN];
    int16_t src;                // signal index (see audio_engine.h) or SIG_NONE
    float gain_db;
    bool mute;
    float limit_db;             // output ceiling in dBFS (LIMIT_MIN_DB..0); 0 = no limit
} mix_output_t;

// Centre extraction for an input pair (inputs 2p+1 and 2p+2, 1-based).
typedef struct {
    uint8_t mode;               // CTR_OFF, CTR_SUM, CTR_EXTRACT (audio_engine.h)
    uint8_t focus;              // 1 wide .. 3 strict
    uint8_t remove;             // % of the centre taken out of the pair's L and R
    bool bass;                  // include the low band (< ~200 Hz)
} mix_centre_t;

typedef struct {
    mix_input_t in[N_SRC];      // ADC inputs, then USB playback
    mix_bus_t bus[N_BUSES];     // main, aux1..
    mix_output_t out[N_DST];    // DAC outputs, then USB record
    mix_centre_t ctr[N_PAIRS];  // per input pair
} mixer_state_t;

extern mixer_state_t mixer;

// Presence, filled in by hw.c: detected ADCs, configured DAC boards and USB channel counts.
extern bool mixer_in_present[N_SRC];
extern bool mixer_out_present[N_DST];

void mixer_defaults(mixer_state_t *m);

// Recompute all engine targets from the mixer state.
void mixer_apply(void);

float mixer_db_to_lin(float db);
float mixer_clamp(float v, float lo, float hi);

// Bus identifiers: "main", "aux1", "aux2", "aux3". Returns -1 if unknown.
int mixer_bus_parse(const char *s);
const char *mixer_bus_id(int b);

// Signal names: "none", "in<n>" (1-based), "<bus>.l", "<bus>.r", "ctr<n>/<n+1>"
// (centre of an input pair; "ctr<n>" with either input number also parses).
// Returns false if the name is not recognised.
bool mixer_signal_parse(const char *s, int16_t *sig);
void mixer_signal_name(int16_t sig, char *buf, size_t cap);

// Index of a linked partner (pairs 1/2, 3/4 ... in 1-based terms), or -1.
int mixer_link_partner(int in_idx);

const char *mixer_ctr_mode_name(int mode);      // "off", "sum", "extract"
int mixer_ctr_mode_parse(const char *s);        // -1 if unknown
