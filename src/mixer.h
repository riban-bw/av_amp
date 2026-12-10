// Mixer model (core 0): user-facing parameters -> engine targets.
//
// A stereo mixer: N_IN stereo inputs (In 1-4 from the ADCs, USB, S/PDIF) summed
// into one stereo output with a master level, mute and output limit. Every
// channel is a stereo pair; there is no pan, balance, bus or routing.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "board_config.h"

#define NAME_LEN        12      // including terminator
#define GAIN_MIN_DB     (-80.0f) // at or below this = silence
#define IN_GAIN_MAX_DB  24.0f
#define OUT_GAIN_MAX_DB 12.0f
#define LIMIT_MIN_DB    (-40.0f)

typedef struct {
    char name[NAME_LEN];
    float gain_db;
    bool mute;
} mix_input_t;

typedef struct {
    float gain_db;              // master level
    bool mute;
    float limit_db;             // DAC ceiling in dBFS (LIMIT_MIN_DB..0); 0 = no limit
} mix_output_t;

typedef struct {
    mix_input_t in[N_IN];       // In 1-4, USB (input 5), S/PDIF (input 6)
    mix_output_t out;
} mixer_state_t;

extern mixer_state_t mixer;

// Clock switch in progress (spdif.c): the output is held silent.
extern bool mixer_clock_mute;

// Presence, filled in by hw.c: detected ADC boards; USB while playback is enabled;
// S/PDIF while the DIR9001 is locked and is the clock master.
extern bool mixer_in_present[N_IN];

void mixer_defaults(mixer_state_t *m);

// Recompute all engine targets from the mixer state.
void mixer_apply(void);

float mixer_db_to_lin(float db);
float mixer_clamp(float v, float lo, float hi);

// Input number as used by commands: 1-4 for the ADCs, 5 (or "usb"), 6 (or "spdif"). -1 if invalid.
int mixer_input_parse(const char *s);
