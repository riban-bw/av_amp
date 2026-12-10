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
bool mixer_clock_mute;

float mixer_clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float mixer_db_to_lin(float db) {
    if (db <= GAIN_MIN_DB) return 0.0f;
    return powf(10.0f, db / 20.0f);
}

int mixer_input_parse(const char *s) {
    if (strcmp(s, "usb") == 0) return (int)IN_USB;
    if (strcmp(s, "spdif") == 0) return (int)IN_SPDIF;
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

void mixer_defaults(mixer_state_t *m) {
    memset(m, 0, sizeof *m);
    for (int i = 0; i < (int)N_IN; i++) {
        mix_input_t *in = &m->in[i];
        if (i < (int)N_ADC) snprintf(in->name, NAME_LEN, "In %d", i + 1);
        else if (i == (int)IN_USB) snprintf(in->name, NAME_LEN, "USB");
        else snprintf(in->name, NAME_LEN, "S/PDIF");
        in->gain_db = 0.0f;
    }
    m->out.gain_db = -10.0f;     // conservative master level
    m->out.limit_db = -3.0f;     // the DAC feeds the speaker amplifier: keep below its clipping point
    for (int c = 0; c < (int)N_OUT; c++) m->out.trim_db[c] = 0.0f;
    m->ac3_drc = true;           // A/52: decoders apply the stream's compression by default
}

void mixer_apply(void) {
    for (int i = 0; i < (int)N_IN; i++) {
        const mix_input_t *in = &mixer.in[i];
        // S/PDIF only while its receiver is the clock master: otherwise its data
        // line is not in step with the clocks.
        bool off = in->mute || (i == (int)IN_SPDIF && !mixer_in_present[i]);
        engine_params.in_gain[i] = off ? 0.0f : mixer_db_to_lin(in->gain_db);
    }
    engine_params.master = mixer.out.mute || mixer_clock_mute ? 0.0f : mixer_db_to_lin(mixer.out.gain_db);
    engine_params.out_ceil = mixer.out.limit_db < 0.0f ? mixer_db_to_lin(mixer.out.limit_db) : 0.0f;
    for (int c = 0; c < (int)N_OUT; c++)
        engine_params.out_trim[c] = mixer_db_to_lin(mixer_clamp(mixer.out.trim_db[c], TRIM_MIN_DB, TRIM_MAX_DB));
    engine_params.ac3_drc = mixer.ac3_drc ? 1 : 0;
}
