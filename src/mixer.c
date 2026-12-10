#include "mixer.h"
#include "audio_engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

mixer_state_t mixer;
bool mixer_in_present[N_SRC];
bool mixer_out_present[N_DST];

static const char *const bus_ids[N_BUSES] = { "main", "aux1", "aux2", "aux3" };
static const char *const bus_names[N_BUSES] = { "Main", "Aux 1", "Aux 2", "Aux 3" };

float mixer_clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float mixer_db_to_lin(float db) {
    if (db <= GAIN_MIN_DB) return 0.0f;
    return powf(10.0f, db / 20.0f);
}

int mixer_bus_parse(const char *s) {
    for (int b = 0; b < (int)N_BUSES; b++)
        if (strcmp(s, bus_ids[b]) == 0) return b;
    return -1;
}

const char *mixer_bus_id(int b) {
    return (b >= 0 && b < (int)N_BUSES) ? bus_ids[b] : "?";
}

static const char *const ctr_modes[3] = { "off", "sum", "extract" };

const char *mixer_ctr_mode_name(int mode) {
    return (mode >= 0 && mode < 3) ? ctr_modes[mode] : "?";
}

int mixer_ctr_mode_parse(const char *s) {
    for (int m = 0; m < 3; m++) if (strcmp(s, ctr_modes[m]) == 0) return m;
    return -1;
}

bool mixer_signal_parse(const char *s, int16_t *sig) {
    if (strcmp(s, "none") == 0) { *sig = SIG_NONE; return true; }
    if (strncmp(s, "ctr", 3) == 0 && s[3]) {
        char *end;
        long n = strtol(s + 3, &end, 10);
        if (n < 1 || n > (long)N_SRC) return false;
        if (*end == '/') {
            long m = strtol(end + 1, &end, 10);
            if (m < 1 || m > (long)N_SRC || (m - 1) / 2 != (n - 1) / 2) return false;
        }
        if (*end) return false;
        *sig = SIG_CTR((n - 1) / 2);
        return true;
    }
    if (strncmp(s, "in", 2) == 0 && s[2]) {
        char *end;
        long n = strtol(s + 2, &end, 10);
        if (*end || n < 1 || n > (long)N_SRC) return false;
        *sig = (int16_t)(n - 1);
        return true;
    }
    const char *dot = strchr(s, '.');
    if (!dot || (dot[1] != 'l' && dot[1] != 'r') || dot[2]) return false;
    char id[8];
    size_t len = (size_t)(dot - s);
    if (len >= sizeof id) return false;
    memcpy(id, s, len);
    id[len] = 0;
    int b = mixer_bus_parse(id);
    if (b < 0) return false;
    *sig = SIG_BUS(b * 2 + (dot[1] == 'r' ? 1 : 0));
    return true;
}

void mixer_signal_name(int16_t sig, char *buf, size_t cap) {
    if (sig < 0) snprintf(buf, cap, "none");
    else if (sig < (int16_t)N_SRC) snprintf(buf, cap, "in%d", sig + 1);
    else if (sig >= SIG_CTR(0)) {
        int p = sig - SIG_CTR(0);
        snprintf(buf, cap, "ctr%d/%d", 2 * p + 1, 2 * p + 2);
    } else {
        int ch = sig - (int)N_SRC;
        snprintf(buf, cap, "%s.%c", bus_ids[ch / 2], (ch & 1) ? 'r' : 'l');
    }
}

int mixer_link_partner(int i) {
    if (i < 0 || i >= (int)N_SRC) return -1;
    int p = i ^ 1;
    if (p >= (int)N_SRC) return -1;
    // Don't link across the ADC / USB boundary.
    if ((i < (int)N_HW_IN) != (p < (int)N_HW_IN)) return -1;
    return p;
}

void mixer_defaults(mixer_state_t *m) {
    memset(m, 0, sizeof *m);
    for (int i = 0; i < (int)N_SRC; i++) {
        mix_input_t *in = &m->in[i];
        if (i < (int)N_HW_IN) snprintf(in->name, NAME_LEN, "In %d", i + 1);
        else snprintf(in->name, NAME_LEN, "USB %d", i - (int)N_HW_IN + 1);
        in->gain_db = 0.0f;
        in->pan = (i & 1) ? 100 : -100;    // pairs default to stereo L/R
        in->link = true;
        for (int b = 0; b < (int)N_BUSES; b++) {
            in->send_on[b] = (b == 0);
            in->send_db[b] = 0.0f;
        }
    }
    for (int p = 0; p < (int)N_PAIRS; p++) {
        m->ctr[p].mode = CTR_OFF;
        m->ctr[p].focus = 2;
        m->ctr[p].remove = 0;
        m->ctr[p].bass = true;
    }
    for (int b = 0; b < (int)N_BUSES; b++) {
        snprintf(m->bus[b].name, NAME_LEN, "%s", bus_names[b]);
        m->bus[b].gain_db = (b == 0) ? -10.0f : 0.0f;   // conservative main level
    }
    for (int o = 0; o < (int)N_HW_OUT; o++) {
        if (o < 2) snprintf(m->out[o].name, NAME_LEN, "Amp %c", o ? 'R' : 'L');   // DAC 1 feeds the amplifier
        else snprintf(m->out[o].name, NAME_LEN, "Out %d", o + 1);
        m->out[o].src = SIG_BUS(o % N_BUS_CH);
        m->out[o].limit_db = o < 2 ? -3.0f : 0.0f;   // amplifier: keep below its clipping point
        m->out[o].gain_db = 0.0f;
    }
    for (int u = 0; u < (int)USB_REC_MAX; u++) {
        mix_output_t *out = &m->out[N_HW_OUT + u];
        snprintf(out->name, NAME_LEN, "USB Rec %d", u + 1);
        out->src = (u < 2) ? SIG_BUS(u) : (int16_t)(u - 2);   // main L/R, then in1..
        out->gain_db = 0.0f;
    }
}

void mixer_apply(void) {
    float bus_lin[N_BUSES];
    for (int b = 0; b < (int)N_BUSES; b++)
        bus_lin[b] = mixer.bus[b].mute ? 0.0f : mixer_db_to_lin(mixer.bus[b].gain_db);

    for (int i = 0; i < (int)N_SRC; i++) {
        const mix_input_t *in = &mixer.in[i];
        engine_params.in_gain[i] = in->mute ? 0.0f : mixer_db_to_lin(in->gain_db);

        // Constant-power pan (-3 dB at centre).
        float p = mixer_clamp((float)in->pan / 100.0f, -1.0f, 1.0f);
        float theta = (p + 1.0f) * 0.78539816f;   // 0 .. pi/2
        float pl = cosf(theta), pr = sinf(theta);
        if (pl < 1e-6f) pl = 0.0f;
        if (pr < 1e-6f) pr = 0.0f;

        for (int b = 0; b < (int)N_BUSES; b++) {
            float s = in->send_on[b] ? mixer_db_to_lin(in->send_db[b]) * bus_lin[b] : 0.0f;
            engine_params.send[i][b * 2] = s * pl;
            engine_params.send[i][b * 2 + 1] = s * pr;
        }
    }
    for (int p = 0; p < (int)N_PAIRS; p++) {
        const mix_centre_t *c = &mixer.ctr[p];
        engine_params.ctr_focus[p] = c->focus;
        engine_params.ctr_bass[p] = c->bass;
        engine_params.ctr_remove[p] = (float)c->remove / 100.0f;
        engine_params.ctr_mode[p] = c->mode;
    }
    for (int o = 0; o < (int)N_DST; o++) {
        const mix_output_t *out = &mixer.out[o];
        engine_params.out_gain[o] = out->mute ? 0.0f : mixer_db_to_lin(out->gain_db);
        engine_params.out_src[o] = out->src;
        engine_params.out_ceil[o] = out->limit_db < 0.0f ? mixer_db_to_lin(out->limit_db) : 0.0f;
    }
}
