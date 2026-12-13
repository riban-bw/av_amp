#include "control.h"
#include "mixer.h"
#include "audio_engine.h"
#include "settings.h"
#include "hw.h"
#include "usb_audio.h"
#include "net.h"
#include "ble.h"
#include "i2s.h"
#include "hdmi.h"
#include "spdif.h"
#include "cec.h"
#include "board_config.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"

#define STEP_DB        1.0f
#define METER_FLOOR_DB (-90.0f)
#define METER_DECAY_DB 1.5f       // per 50 ms update

// IR selection: -1 = master (the output), 0..N_IN-1 = input.
static int selected = -1;

// Displayed meters in dBFS (with decay), updated every 50 ms from engine peaks.
static float m_in[N_IN][2], m_out[N_OUT];
static absolute_time_t next_meter;

// ---------------------------------------------------------------------------
// Small string builder
// ---------------------------------------------------------------------------
typedef struct {
    char *buf;
    size_t cap, len;
} sb_t;

static void sb_printf(sb_t *s, const char *fmt, ...) {
    if (s->len + 1 >= s->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    s->len += (size_t)n;
    if (s->len >= s->cap) s->len = s->cap - 1;
}

static void sb_json_str(sb_t *s, const char *str) {
    sb_printf(s, "\"");
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        if (*p == '"' || *p == '\\') sb_printf(s, "\\%c", *p);
        else if (*p < 0x20) sb_printf(s, "\\u%04x", *p);
        else sb_printf(s, "%c", *p);
    }
    sb_printf(s, "\"");
}

static const char *b2s(bool b) { return b ? "true" : "false"; }

// ---------------------------------------------------------------------------
// Engine updates
// ---------------------------------------------------------------------------
static void changed(void) {
    mixer_apply();
    settings_mark_dirty();
    hdmi_volume_changed();
}

void control_init(void) {
    mixer_apply();
    for (int i = 0; i < (int)N_IN; i++) m_in[i][0] = m_in[i][1] = METER_FLOOR_DB;
    for (int c = 0; c < (int)N_OUT; c++) m_out[c] = METER_FLOOR_DB;
    next_meter = get_absolute_time();
}

static float lin_to_db(float v) {
    if (v <= 1e-5f) return METER_FLOOR_DB;
    float db = 20.0f * log10f(v);
    return db < METER_FLOOR_DB ? METER_FLOOR_DB : db;
}

static void meter_update(volatile float *peaks, float *disp, int n) {
    for (int i = 0; i < n; i++) {
        float p = peaks[i];
        peaks[i] = 0.0f;
        float db = lin_to_db(p);
        float decayed = disp[i] - METER_DECAY_DB;
        disp[i] = db > decayed ? db : (decayed < METER_FLOOR_DB ? METER_FLOOR_DB : decayed);
    }
}

float control_meter_db(int kind, int idx, int side) {
    if (side < 0 || side > 1) return METER_FLOOR_DB;
    if (kind == 0 && idx >= 0 && idx < (int)N_IN) return m_in[idx][side];
    if (kind == 1 && idx >= 0 && idx < (int)N_DAC) return m_out[idx * 2 + side];
    return METER_FLOOR_DB;
}

void control_task(void) {
    if (absolute_time_diff_us(next_meter, get_absolute_time()) < 0) return;
    next_meter = delayed_by_ms(next_meter, 50);
    meter_update(&engine_meters.in[0][0], &m_in[0][0], (int)N_IN * 2);
    meter_update(engine_meters.out, m_out, (int)N_OUT);
}

// ---------------------------------------------------------------------------
// Parsing helpers
// ---------------------------------------------------------------------------
#define MAX_TOK 8

typedef struct {
    int n;
    char *tok[MAX_TOK];
    const char *rest[MAX_TOK];   // original text from the start of each token
} args_t;

static void tokenize(char *line, const char *orig, args_t *a) {
    a->n = 0;
    char *p = line;
    while (*p && a->n < MAX_TOK) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        a->tok[a->n] = p;
        a->rest[a->n] = orig + (p - line);
        a->n++;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
}

// gain: "<dB>", "up", "down", "off" (-> minimum). Relative to `cur`.
static bool parse_gain(const char *s, float cur, float max, float *out) {
    float v;
    if (strcmp(s, "up") == 0) v = cur + STEP_DB;
    else if (strcmp(s, "down") == 0) v = cur - STEP_DB;
    else if (strcmp(s, "off") == 0 || strcmp(s, "-inf") == 0) v = GAIN_MIN_DB;
    else {
        char *end;
        v = strtof(s, &end);
        if (*end || isnan(v)) return false;
    }
    if (v < GAIN_MIN_DB) v = GAIN_MIN_DB;
    *out = mixer_clamp(v, GAIN_MIN_DB, max);
    return true;
}

// "on", "off", "toggle"
static bool parse_onoff(const char *s, bool cur, bool *out) {
    if (strcmp(s, "on") == 0 || strcmp(s, "1") == 0) *out = true;
    else if (strcmp(s, "off") == 0 || strcmp(s, "0") == 0) *out = false;
    else if (strcmp(s, "toggle") == 0) *out = !cur;
    else return false;
    return true;
}

static void set_name(char *dst, const char *src) {
    size_t n = strlen(src);
    while (n && (src[n - 1] == ' ' || src[n - 1] == '\r' || src[n - 1] == '\n')) n--;
    if (n >= NAME_LEN) n = NAME_LEN - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

// ---------------------------------------------------------------------------
// JSON fragments
// ---------------------------------------------------------------------------
static void json_input(sb_t *s, int i) {
    const mix_input_t *in = &mixer.in[i];
    sb_printf(s, "{\"n\":%d,\"name\":", i + 1);
    sb_json_str(s, in->name);
    sb_printf(s, ",\"present\":%s,\"usb\":%s,\"spdif\":%s,\"gain\":%.1f,\"mute\":%s",
              b2s(mixer_in_present[i]), b2s(i == (int)IN_USB), b2s(i == (int)IN_TV), (double)in->gain_db,
              b2s(in->mute));
    if (i == (int)IN_TV) {   // the TV: its source setting and what plays
        spdif_status_t sp;
        spdif_status(&sp);
        sb_printf(s, ",\"source\":\"%s\",\"plays\":\"%s\",\"analogue\":%s", mixer_tv_src_names[mixer.tv_src % TV_SRC_N],
                  mixer_tv_play_name(sp.play), b2s(HAVE_TV_ANALOGUE));
    }
    sb_printf(s, "}");
}

static void json_output(sb_t *s) {
    const mix_output_t *o = &mixer.out;
    sb_printf(s, "{\"gain\":%.1f,\"mute\":%s,\"limit\":%.1f,\"trim\":[", (double)o->gain_db, b2s(o->mute),
              (double)o->limit_db);
    for (int c = 0; c < (int)N_OUT; c++) sb_printf(s, "%s%.1f", c ? "," : "", (double)o->trim_db[c]);
    sb_printf(s, "],\"delay\":[");
    for (int c = 0; c < (int)N_OUT; c++) sb_printf(s, "%s%.1f", c ? "," : "", (double)o->delay_ms[c]);
    sb_printf(s, "],\"lipsync\":%.0f,\"prologic\":\"%s\",\"pl_active\":%s}", (double)mixer.lipsync_ms,
              mixer_pl_names[mixer.prologic % 3], b2s(engine_pl_active));
}

// Dolby Digital channel mode, e.g. "3/2.1".
static const char *ac3_mode(void) {
    static const char *const m[8] = { "1+1", "1/0", "2/0", "3/0", "2/1", "3/1", "2/2", "3/2" };
    static char buf[8];
    snprintf(buf, sizeof buf, "%s%s", m[engine_ac3.acmod & 7], engine_ac3.lfeon ? ".1" : "");
    return buf;
}

// What the digital input carries: "pcm", "ac3", "other" (a format we can't play) or "none".
static const char *spdif_format(void) {
    spdif_status_t sp;
    spdif_status(&sp);
    if (sp.state != SPDIF_ACTIVE) return "none";
    if (!engine_ac3.bitstream) return "pcm";
    // AC-3 bursts, or null/pause bursts between them (IEC 61937 types 1, 0, 3).
    uint8_t t = engine_ac3.data_type;
    return t == 1 || t == 0 || t == 3 ? "ac3" : "other";
}

void control_spdif_desc(char *buf, size_t cap) {
    const char *f = spdif_format();
    if (strcmp(f, "pcm") == 0) snprintf(buf, cap, "PCM");
    else if (strcmp(f, "ac3") == 0) snprintf(buf, cap, "Dolby %s", engine_ac3.play == AC3_IDLE ? "Digital" : ac3_mode());
    else if (strcmp(f, "other") == 0) snprintf(buf, cap, "unsupported");
    else if (cap) buf[0] = 0;
}

static void json_ac3(sb_t *s) {
    static const char *const play[] = { "idle", "buffering", "playing" };
    sb_printf(s, "{\"format\":\"%s\",\"play\":\"%s\",\"mode\":\"%s\",\"kbps\":%u,\"fs\":%lu,"
                 "\"frames\":%lu,\"errors\":%lu,\"dropped\":%lu,\"underruns\":%lu,\"drc\":%s}",
              spdif_format(), play[engine_ac3.play % 3], ac3_mode(), engine_ac3.bitrate,
              (unsigned long)engine_ac3.fs, (unsigned long)engine_ac3.frames, (unsigned long)engine_ac3.errors,
              (unsigned long)engine_ac3.dropped, (unsigned long)engine_ac3.underruns, b2s(mixer.ac3_drc));
}

static unsigned cpu_percent(void) {
    uint32_t cycles_per_block = (uint32_t)((uint64_t)clock_get_hz(clk_sys) * BLOCK_FRAMES / AUDIO_FS);
    return (unsigned)((uint64_t)engine_stats.max_cycles * 100u / cycles_per_block);
}

// Worst AC-3 syncframe decode time against its 1536-sample period (includes
// the mixer interrupts that pre-empt it), at the stream's own rate.
static unsigned ac3_cpu_percent(void) {
    uint32_t fs = engine_ac3.fs ? engine_ac3.fs : AUDIO_FS;
    uint32_t cycles_per_frame = (uint32_t)((uint64_t)clock_get_hz(clk_sys) * 1536u / fs);
    return (unsigned)((uint64_t)engine_ac3.max_cycles * 100u / cycles_per_frame);
}

void control_health(control_health_t *h) {
    h->cpu = cpu_percent();
    h->ac3_cpu = ac3_cpu_percent();
    h->ac3_errors = engine_ac3.errors;
    h->dropouts = engine_stats.late_blocks + engine_stats.usb_play_underruns + engine_stats.usb_rec_overruns +
                  engine_ac3.underruns;
    h->clipped = engine_stats.clipped;
}

size_t control_state_json(char *buf, size_t cap) {
    sb_t s = { buf, cap, 0 };
    buf[0] = 0;
    sb_printf(&s, "{\"device\":\"%s\",\"fs\":%lu,\"sel\":%d,\"in\":[", DEVICE_NAME,
              (unsigned long)AUDIO_FS, selected + 1);
    for (int i = 0; i < (int)N_IN; i++) { if (i) sb_printf(&s, ","); json_input(&s, i); }
    sb_printf(&s, "],\"out\":");
    json_output(&s);
    const usb_audio_status_t *u = usb_audio_status();
    char ip[20];
    net_ip_str(ip, sizeof ip);
    sb_printf(&s, ",\"ac3\":");
    json_ac3(&s);
    sb_printf(&s, ",\"status\":{\"blocks\":%lu,\"late\":%lu,\"cpu\":%u,\"ac3_cpu\":%u,\"clipped\":%lu,"
                  "\"usb\":{\"mounted\":%s,\"play\":%s,\"rec\":%s,\"fs\":%lu,\"resampling\":%s,\"ok\":%s},"
                  "\"wifi\":{\"state\":\"%s\",\"ip\":\"%s\"},\"ble\":%s},",
              (unsigned long)engine_stats.blocks, (unsigned long)engine_stats.late_blocks, cpu_percent(),
              ac3_cpu_percent(), (unsigned long)engine_stats.clipped, b2s(u->mounted), b2s(u->play_streaming),
              b2s(u->rec_streaming), (unsigned long)u->usb_fs, b2s(u->resampling), b2s(u->ok), net_state_str(), ip,
              b2s(ble_connected()));
    hdmi_status_t h;
    hdmi_status(&h);
    char pa[16];
    cec_pa_str(h.pa, pa, sizeof pa);
    spdif_status_t sp;
    spdif_status(&sp);
    sb_printf(&s, "\"spdif\":{\"state\":\"%s\",\"src\":\"%s\",\"arc\":%s,\"optical\":%s,\"fs\":%lu,"
                  "\"ppm\":%.1f,\"errors\":%lu,\"usb_ok\":%s},"
                  "\"hdmi\":{\"cec\":%s,\"arc_en\":%s,\"tv\":%s,\"hpd\":%s,\"pa\":\"%s\",\"pa_auto\":%s,"
                  "\"edid\":%s,\"la\":%u,\"arc\":%s,\"arc_refused\":%s,\"sam\":%s},",
              spdif_state_name(sp.state), spdif_src_name(sp.src), b2s(sp.signal[SP_ARC]), b2s(sp.signal[SP_OPT]),
              (unsigned long)sp.fs, (double)sp.ppm, (unsigned long)sp.errors, b2s(u->ok),
              b2s(settings.cec_enabled), b2s(settings.cec_arc), b2s(h.tv), b2s(h.hpd), pa, b2s(settings.cec_pa == 0),
              b2s(h.pa_from_edid), h.la, b2s(h.arc), b2s(h.arc_refused), b2s(h.sam));
    sb_printf(&s, "\"usbcfg\":{\"rec\":%u,\"play\":%u,\"bits\":%u},"
                  "\"hw\":{\"adcs\":%u,\"clock\":%s},"
                  "\"display\":{\"brightness\":%u,\"dim\":%u,\"blank\":%u,\"silent\":%u,\"meters\":%s},\"wireless\":%s}",
              settings.usb_rec_ch, settings.usb_play_ch, settings.usb_bytes * 8u,
              (unsigned)N_ADC, b2s(i2s_clock_present()),
              settings.lcd_brightness, settings.lcd_dim_min, settings.lcd_blank_min,
              settings.lcd_silent_min, b2s(settings.lcd_meters), b2s(net_present()));
    return s.len;
}

size_t control_meters_json(char *buf, size_t cap) {
    sb_t s = { buf, cap, 0 };
    buf[0] = 0;
    sb_printf(&s, "{\"in\":[");
    for (int i = 0; i < (int)N_IN; i++) sb_printf(&s, "%s[%d,%d]", i ? "," : "", (int)m_in[i][0], (int)m_in[i][1]);
    sb_printf(&s, "],\"out\":[");
    for (int c = 0; c < (int)N_OUT; c++) sb_printf(&s, "%s%d", c ? "," : "", (int)m_out[c]);
    sb_printf(&s, "]}");
    return s.len;
}

// ---------------------------------------------------------------------------
// Command handlers. Each returns false with an error message in `s` on failure.
// ---------------------------------------------------------------------------
static bool err(sb_t *s, const char *msg) {
    sb_printf(s, "err %s", msg);
    return false;
}

// in <n|tv|spdif|usb> [gain <dB>|up|down|off] [mute on|off|toggle] [name <text>]
static bool cmd_in(args_t *a, sb_t *s) {
    int i = a->n >= 2 ? mixer_input_parse(a->tok[1]) : -1;
    if (i < 0) return err(s, "usage: in <n|tv|usb> ...  (1 = TV (S/PDIF, HDMI or analogue), then the lines, USB last)");
    if (a->n == 2) { json_input(s, i); return true; }
    mix_input_t *in = &mixer.in[i];
    const char *what = a->tok[2];
    if (a->n == 3 && strcmp(what, "name") == 0) {   // no text: back to the factory name
        mixer_default_name(i, in->name, NAME_LEN);
        changed();
        sb_printf(s, "ok");
        return true;
    }
    if (a->n < 4) return err(s, "missing value");
    const char *v = a->tok[3];

    if (strcmp(what, "gain") == 0) {
        if (!parse_gain(v, in->gain_db, IN_GAIN_MAX_DB, &in->gain_db)) return err(s, "bad gain");
        sb_printf(s, "ok %.1f", (double)in->gain_db);
    } else if (strcmp(what, "mute") == 0) {
        if (!parse_onoff(v, in->mute, &in->mute)) return err(s, "on|off|toggle");
        sb_printf(s, "ok %s", in->mute ? "on" : "off");
    } else if (strcmp(what, "source") == 0 && i == (int)IN_TV) {
        int m = mixer_tv_src_parse(v);
        if (m < 0) return err(s, HAVE_TV_ANALOGUE ? "auto|spdif|hdmi|analogue" : "auto|spdif|hdmi (no ADC 1: no analogue)");
        mixer.tv_src = (uint8_t)m;
        sb_printf(s, "ok %s", mixer_tv_src_names[m]);
    } else if (strcmp(what, "name") == 0) {
        set_name(in->name, a->rest[3]);
        if (!in->name[0]) mixer_default_name(i, in->name, NAME_LEN);   // empty: back to the factory name
        sb_printf(s, "ok");
    } else {
        return err(s, i == (int)IN_TV ? "gain|mute|name|source" : "gain|mute|name");
    }
    changed();
    return true;
}

// out [gain <dB>|up|down|off] [mute on|off|toggle] [limit <-40..0>|off] [trim <ch> <dB>]
static bool out_set(const char *what, const char *v, sb_t *s) {
    mix_output_t *o = &mixer.out;
    if (strcmp(what, "gain") == 0) {
        if (!parse_gain(v, o->gain_db, OUT_GAIN_MAX_DB, &o->gain_db)) return err(s, "bad gain");
        sb_printf(s, "ok %.1f", (double)o->gain_db);
    } else if (strcmp(what, "mute") == 0) {
        if (!parse_onoff(v, o->mute, &o->mute)) return err(s, "on|off|toggle");
        sb_printf(s, "ok %s", o->mute ? "on" : "off");
    } else if (strcmp(what, "limit") == 0) {
        float v2;
        if (strcmp(v, "off") == 0) v2 = 0.0f;
        else {
            char *end;
            v2 = strtof(v, &end);
            if (*end || isnan(v2) || v2 > 0.0f || v2 < LIMIT_MIN_DB) return err(s, "limit <-40..0 dBFS>|off");
        }
        o->limit_db = v2;
        sb_printf(s, "ok %.1f", (double)o->limit_db);
    } else {
        return err(s, "gain|mute|limit");
    }
    changed();
    return true;
}

static bool cmd_out(args_t *a, sb_t *s) {
    if (a->n == 1) { json_output(s); return true; }
    if (strcmp(a->tok[1], "trim") == 0) {
        static const char usage[] = "out trim <fl|fr|c|lfe|sl|sr|all> <-20..10 dB>|up|down";
        if (a->n < 4) return err(s, usage);
        bool all = strcmp(a->tok[2], "all") == 0;
        int c = all ? 0 : mixer_output_parse(a->tok[2]);
        if (c < 0) return err(s, usage);
        float v;
        const char *t = a->tok[3];
        if (strcmp(t, "up") == 0) v = mixer.out.trim_db[c] + 0.5f;
        else if (strcmp(t, "down") == 0) v = mixer.out.trim_db[c] - 0.5f;
        else {
            char *end;
            v = strtof(t, &end);
            if (*end || isnan(v)) return err(s, usage);
        }
        v = mixer_clamp(v, TRIM_MIN_DB, TRIM_MAX_DB);
        for (int k = all ? 0 : c; k <= (all ? (int)N_OUT - 1 : c); k++) mixer.out.trim_db[k] = v;
        sb_printf(s, "ok %s %.1f", all ? "all" : mixer_out_names[c], (double)v);
        changed();
        return true;
    }
    if (a->n < 3) return err(s, "missing value");
    return out_set(a->tok[1], a->tok[2], s);
}

// Value for a delay: a number, or up/down by `step` from `cur`; clamped to 0..max.
static bool delay_value(const char *t, float cur, float step, float max, float *v) {
    if (strcmp(t, "up") == 0) *v = cur + step;
    else if (strcmp(t, "down") == 0) *v = cur - step;
    else {
        char *end;
        *v = strtof(t, &end);
        if (*end || isnan(*v)) return false;
    }
    *v = mixer_clamp(*v, 0.0f, max);
    *v = (float)(int)(*v / step + 0.5f) * step;   // to the step
    return true;
}

// delay | delay lipsync <0..250>|up|down | delay <fl|fr|c|lfe|sl|sr|all> <0..20>|up|down
static bool cmd_delay(args_t *a, sb_t *s) {
    static const char usage[] = "delay [lipsync <0..250 ms>|up|down] [<fl|fr|c|lfe|sl|sr|all> <0..20 ms>|up|down]";
    if (a->n == 2 || a->n > 3) return err(s, usage);
    if (a->n == 3) {
        float v;
        if (strcmp(a->tok[1], "lipsync") == 0) {
            if (!delay_value(a->tok[2], mixer.lipsync_ms, 10.0f, (float)LIPSYNC_MAX_MS, &v)) return err(s, usage);
            mixer.lipsync_ms = v;
        } else {
            bool all = strcmp(a->tok[1], "all") == 0;
            int c = all ? 0 : mixer_output_parse(a->tok[1]);
            if (c < 0 || !delay_value(a->tok[2], mixer.out.delay_ms[c], 0.1f, (float)OUT_DELAY_MAX_MS, &v))
                return err(s, usage);
            for (int k = all ? 0 : c; k <= (all ? (int)N_OUT - 1 : c); k++) mixer.out.delay_ms[k] = v;
        }
        changed();
    }
    sb_printf(s, "ok lipsync=%.0f", (double)mixer.lipsync_ms);
    for (int c = 0; c < (int)N_OUT; c++) sb_printf(s, " %s=%.1f", mixer_out_names[c], (double)mixer.out.delay_ms[c]);
    return true;
}

// ac3 [drc on|off]: the Dolby Digital decoder.
static bool cmd_ac3(args_t *a, sb_t *s) {
    if (a->n >= 2) {
        if (a->n < 3 || strcmp(a->tok[1], "drc") != 0 || !parse_onoff(a->tok[2], mixer.ac3_drc, &mixer.ac3_drc))
            return err(s, "ac3 [drc on|off]");
        changed();
    }
    static const char *const play[] = { "idle", "buffering", "playing" };
    sb_printf(s, "ok format=%s play=%s mode=%s %ukbit/s fs=%lu frames=%lu errors=%lu dropped=%lu underruns=%lu "
                 "other=%lu drc=%s cpu=%u%%",
              spdif_format(), play[engine_ac3.play % 3], ac3_mode(), engine_ac3.bitrate,
              (unsigned long)engine_ac3.fs, (unsigned long)engine_ac3.frames, (unsigned long)engine_ac3.errors,
              (unsigned long)engine_ac3.dropped, (unsigned long)engine_ac3.underruns,
              (unsigned long)engine_ac3.other, mixer.ac3_drc ? "on" : "off", ac3_cpu_percent());
    return true;
}

// prologic [off|auto|on]: Pro Logic decoding of stereo to L/C/R and surround.
static bool cmd_prologic(args_t *a, sb_t *s) {
    if (a->n >= 2) {
        int m = mixer_pl_parse(a->tok[1]);
        if (a->n > 2 || m < 0) return err(s, "prologic [off|auto|on]");
        mixer.prologic = (uint8_t)m;
        changed();
    }
    sb_printf(s, "ok prologic=%s active=%s", mixer_pl_names[mixer.prologic % 3], engine_pl_active ? "yes" : "no");
    return true;
}

// master <dB>|up|down|mute|unmute|toggle: shorthand for out gain / out mute.
static bool cmd_master(args_t *a, sb_t *s) {
    if (a->n < 2) { json_output(s); return true; }
    const char *v = a->tok[1];
    if (strcmp(v, "mute") == 0) return out_set("mute", "on", s);
    if (strcmp(v, "unmute") == 0) return out_set("mute", "off", s);
    if (strcmp(v, "toggle") == 0) return out_set("mute", "toggle", s);
    return out_set("gain", v, s);
}

static bool cmd_select(args_t *a, sb_t *s) {
    if (a->n >= 2) {
        const char *v = a->tok[1];
        if (strcmp(v, "next") == 0) control_action(IR_ACT_SEL_NEXT, false);
        else if (strcmp(v, "prev") == 0) control_action(IR_ACT_SEL_PREV, false);
        else if (strcmp(v, "master") == 0) selected = -1;
        else {
            int i = mixer_input_parse(v);
            if (i < 0) return err(s, "select <n|spdif|usb>|next|prev|master");
            selected = i;
        }
    }
    if (selected < 0) sb_printf(s, "ok master");
    else sb_printf(s, "ok in%d %s", selected + 1, mixer.in[selected].name);
    return true;
}

static bool cmd_wifi(args_t *a, sb_t *s) {
    if (!net_present()) return err(s, "no WiFi on this board (plain Pico 2)");
    if (a->n < 2 || strcmp(a->tok[1], "status") == 0) {
        char ip[20];
        net_ip_str(ip, sizeof ip);
        sb_printf(s, "ok %s ssid=\"%s\" ip=%s", net_state_str(), settings.wifi_ssid, ip);
        return true;
    }
    if (strcmp(a->tok[1], "off") == 0) {
        settings.wifi_enabled = false;
        net_apply_settings();
    } else if (strcmp(a->tok[1], "on") == 0) {
        if (!settings.wifi_ssid[0]) return err(s, "no ssid set");
        settings.wifi_enabled = true;
        net_apply_settings();
    } else {
        if (strlen(a->tok[1]) >= sizeof settings.wifi_ssid) return err(s, "ssid too long");
        const char *pw = a->n >= 3 ? a->rest[2] : "";
        size_t pl = strlen(pw);
        while (pl && (pw[pl - 1] == '\r' || pw[pl - 1] == '\n')) pl--;
        if (pl >= sizeof settings.wifi_pass) return err(s, "password too long");
        snprintf(settings.wifi_ssid, sizeof settings.wifi_ssid, "%s", a->tok[1]);
        memcpy(settings.wifi_pass, pw, pl);
        settings.wifi_pass[pl] = 0;
        settings.wifi_enabled = true;
        net_apply_settings();
    }
    settings_mark_dirty();
    sb_printf(s, "ok");
    return true;
}

static bool cmd_ir(args_t *a, sb_t *s) {
    const char *sub = a->n >= 2 ? a->tok[1] : "list";
    if (strcmp(sub, "list") == 0) {
        sb_printf(s, "ok last=%08lx", (unsigned long)ir_last_code());
        for (int i = 0; i < settings.ir.count; i++)
            sb_printf(s, " %08lx=%s", (unsigned long)settings.ir.e[i].code,
                      ir_action_name((ir_action_t)settings.ir.e[i].action));
        return true;
    }
    if (strcmp(sub, "learn") == 0) {
        ir_action_t act = a->n >= 3 ? ir_action_parse(a->tok[2]) : IR_ACT_NONE;
        if (act == IR_ACT_NONE) {
            sb_printf(s, "err actions:");
            for (int i = 1; i < IR_ACT_COUNT; i++) sb_printf(s, " %s", ir_action_name((ir_action_t)i));
            return false;
        }
        ir_learn(act);
        sb_printf(s, "ok press the key for %s", ir_action_name(act));
        return true;
    }
    if (strcmp(sub, "clear") == 0) {
        settings.ir.count = 0;
        settings_mark_dirty();
        sb_printf(s, "ok");
        return true;
    }
    if (strcmp(sub, "defaults") == 0) {
        ir_map_defaults(&settings.ir);
        settings_mark_dirty();
        sb_printf(s, "ok");
        return true;
    }
    return err(s, "ir list|learn <action>|clear|defaults");
}

static void cmd_status(sb_t *s) {
    const usb_audio_status_t *u = usb_audio_status();
    char ip[20];
    net_ip_str(ip, sizeof ip);
    sb_printf(s, "ok fs=%lu adcs=%u clock=%s blocks=%lu late=%lu realign=%lu cpu=%u%% ac3cpu=%u%% clip=%lu "
                 "usb=%s%s%s@%lu%s fb=%lu fill=%lu urun=%lu orun=%lu wifi=%s ip=%s ble=%s",
              (unsigned long)AUDIO_FS, (unsigned)N_ADC, i2s_clock_present() ? "ok" : "MISSING",
              (unsigned long)engine_stats.blocks, (unsigned long)engine_stats.late_blocks,
              (unsigned long)engine_stats.tx_realigns, cpu_percent(), ac3_cpu_percent(),
              (unsigned long)engine_stats.clipped,
              u->mounted ? "mounted" : "off", u->play_streaming ? ",play" : "", u->rec_streaming ? ",rec" : "",
              (unsigned long)u->usb_fs, u->ok ? (u->resampling ? "(resampled)" : "") : "(muted)",
              (unsigned long)u->feedback_16_16, (unsigned long)u->play_fill_frames,
              (unsigned long)engine_stats.usb_play_underruns, (unsigned long)engine_stats.usb_rec_overruns,
              net_state_str(), ip, ble_connected() ? "connected" : "idle");
    hdmi_status_t h;
    hdmi_status(&h);
    spdif_status_t sp;
    spdif_status(&sp);
    sb_printf(s, " spdif=%s/%s/%s tv=%s", spdif_state_name(sp.state), spdif_src_name(sp.src), spdif_format(),
              h.tv ? (h.sam ? "system-audio" : "connected") : "none");
}

static bool cmd_hw(args_t *a, sb_t *s) {
    if (a->n >= 2) return err(s, "hw (the ADC count is a build setting: cmake -DAMP_ADCS=n)");
    sb_printf(s, "ok clock=%s adcs=%u", i2s_clock_present() ? "ok" : "MISSING", (unsigned)N_ADC);
    return true;
}

static bool cmd_usbcfg(args_t *a, sb_t *s) {
    if (a->n >= 3) {
        int rec = atoi(a->tok[1]), play = atoi(a->tok[2]);
        int bits = a->n >= 4 ? atoi(a->tok[3]) : (int)settings.usb_bytes * 8;
        if (bits != 16 && bits != 24) return err(s, "bits must be 16 or 24");
        if (rec < 0 || rec > 255 || play < 0 || play > 255) return err(s, "usbcfg <rec 0|2> <play 0|2> [16|24]");
        char e[120];
        if (!usb_audio_reconfigure((uint8_t)rec, (uint8_t)play, (uint8_t)(bits / 8), e, sizeof e))
            return err(s, e);
        sb_printf(s, "ok reconnecting: ");
    } else if (a->n == 2) {
        return err(s, "usbcfg <rec 0|2> <play 0|2> [16|24]");
    } else {
        sb_printf(s, "ok ");
    }
    sb_printf(s, "rec=%u play=%u bits=%u", settings.usb_rec_ch, settings.usb_play_ch, settings.usb_bytes * 8u);
    return true;
}

// Front-panel display: backlight level, idle dimming, blanking and meters.
static bool cmd_display(args_t *a, sb_t *s) {
    static const char usage[] =
        "display [brightness <5-100>] [dim <min>|off] [blank <min>|off] [silent <min>|off] [meters on|off]";
    if (a->n == 2) return err(s, usage);
    for (int i = 1; i + 1 < a->n; i += 2) {
        const char *k = a->tok[i], *t = a->tok[i + 1];
        int v = strcmp(t, "off") == 0 || strcmp(t, "never") == 0 ? 0 : atoi(t);
        if (strcmp(k, "brightness") == 0) {
            if (v < 5 || v > 100) return err(s, "brightness 5-100");
            settings.lcd_brightness = (uint8_t)v;
        } else if (strcmp(k, "dim") == 0 || strcmp(k, "blank") == 0 || strcmp(k, "silent") == 0) {
            if (v < 0 || v > 240) return err(s, "minutes 1-240, or off");
            uint8_t *dst = k[0] == 'd' ? &settings.lcd_dim_min
                                       : (k[0] == 'b' ? &settings.lcd_blank_min : &settings.lcd_silent_min);
            *dst = (uint8_t)v;
        } else if (strcmp(k, "meters") == 0) {
            if (!parse_onoff(t, settings.lcd_meters, &settings.lcd_meters)) return err(s, "meters on|off");
        } else {
            return err(s, usage);
        }
        settings_mark_dirty();
    }
    sb_printf(s, "ok brightness=%u dim=%u blank=%u silent=%u meters=%s", settings.lcd_brightness,
              settings.lcd_dim_min, settings.lcd_blank_min, settings.lcd_silent_min, settings.lcd_meters ? "on" : "off");
    return true;
}

// spdif: the digital inputs (ARC, optical).
static bool cmd_spdif(args_t *a, sb_t *s) {
    if (a->n >= 2) return err(s, "spdif (status only)");
    spdif_status_t sp;
    spdif_status(&sp);
    const usb_audio_status_t *u = usb_audio_status();
    sb_printf(s, "ok tv_source=%s plays=%s state=%s input=%s arc=%s optical=%s fs=%lu ppm=%+.1f format=%s errors=%lu restarts=%lu "
                 "usb=%s switches=%lu",
              mixer_tv_src_names[mixer.tv_src % TV_SRC_N], mixer_tv_play_name(sp.play), spdif_state_name(sp.state), spdif_src_name(sp.src), sp.signal[SP_ARC] ? "signal" : "none",
              sp.signal[SP_OPT] ? "signal" : "none", (unsigned long)sp.fs, (double)sp.ppm, spdif_format(),
              (unsigned long)sp.errors, (unsigned long)engine_sp.restarts,
              u->ok ? (u->resampling ? "ok (resampled)" : "ok") : "muted (not 44.1/48 kHz)", (unsigned long)sp.switches);
    return true;
}

// hdmi [cec on|off] [arc on|off] [pa auto|a.b.c.d]
static bool cmd_hdmi(args_t *a, sb_t *s) {
    static const char usage[] = "hdmi [cec on|off] [arc on|off] [pa auto|a.b.c.d]";
    if (a->n == 2) return err(s, usage);
    for (int i = 1; i + 1 < a->n; i += 2) {
        const char *k = a->tok[i], *v = a->tok[i + 1];
        bool *flag = strcmp(k, "cec") == 0 ? &settings.cec_enabled
                   : strcmp(k, "arc") == 0 ? &settings.cec_arc : NULL;
        if (flag) {
            if (!parse_onoff(v, *flag, flag)) return err(s, usage);
        } else if (strcmp(k, "pa") == 0) {
            uint16_t pa;
            if (strcmp(v, "auto") == 0) settings.cec_pa = 0;
            else if (cec_pa_parse(v, &pa) && pa != 0) settings.cec_pa = pa;
            else return err(s, "pa auto|a.b.c.d (e.g. 2.0.0.0)");
        } else {
            return err(s, usage);
        }
        settings_mark_dirty();
    }
    if (a->n > 1) hdmi_apply_settings();
    hdmi_status_t h;
    hdmi_status(&h);
    char pa[16];
    cec_pa_str(h.pa, pa, sizeof pa);
    static const char *const pw[] = { "on", "standby", "waking", "going to standby" };
    sb_printf(s, "ok cec=%s arc=%s tv=%s hotplug=%s pa=%s%s la=%u arc_link=%s system_audio=%s tv_power=%s "
                 "rx=%lu tx=%lu fail=%lu err=%lu",
              settings.cec_enabled ? "on" : "off", settings.cec_arc ? "on" : "off",
              h.tv ? "connected" : "none", h.hpd ? "high" : "low", pa,
              h.pa == 0xFFFFu ? "" : (settings.cec_pa ? "(set)" : (h.pa_from_edid ? "(edid)" : "(guess)")),
              h.la, h.arc ? "on" : (h.arc_refused ? "refused" : "off"), h.sam ? "on" : "off",
              h.tv_power < 4 ? pw[h.tv_power] : "unknown",
              (unsigned long)h.rx, (unsigned long)h.tx, (unsigned long)h.tx_fail, (unsigned long)h.errors);
    return true;
}

static const char help_text[] =
    "commands (inputs are stereo; the output is 5.1):\n"
    "  status | state | meters | help\n"
    "  in <n|tv|usb> [gain <dB>|up|down|off] [mute on|off|toggle] [name <text>]   (1 = TV, then lines, USB last; empty name = default)\n"
    "  in tv source auto|spdif|hdmi|analogue   (TV sound from; auto: the first with a signal of S/PDIF, HDMI, analogue)\n"
    "  master <dB>|up|down|mute|unmute|toggle\n"
    "  out [gain <dB>] [mute on|off|toggle] [limit <-40..0>|off]   (all six outputs)\n"
    "  out trim <fl|fr|c|lfe|sl|sr|all> <-20..10>|up|down          (speaker levels)\n"
    "  delay [lipsync <0..250>|up|down]                            (Dolby Digital delay, ms, for the picture)\n"
    "  delay <fl|fr|c|lfe|sl|sr|all> <0..20>|up|down               (speaker distance, ms)\n"
    "  select <n|spdif|usb>|next|prev|master                       (IR selection)\n"
    "  spdif                                                       (TV input: source, ARC, optical)\n"
    "  ac3 [drc on|off]                                            (Dolby Digital decoder)\n"
    "  prologic [off|auto|on]               (TV input to L/C/R + surround; auto: Dolby Surround marked Dolby Digital 2.0)\n"
    "  hdmi [cec on|off] [arc on|off] [pa auto|a.b.c.d]            (TV control)\n"
    "  hw                                                           (clock, ADC count)\n"
    "  usbcfg [<rec 0|2> <play 0|2> [16|24]]                       (USB audio; re-enumerates)\n"
    "  display [brightness <5-100>] [dim <min>|off] [blank <min>|off] [silent <min>|off] [meters on|off]\n"
    "                                    (front panel: dim/blank after no touch; silent: no touch and no audio)\n"
    "  wifi <ssid> [password] | wifi on|off|status\n"
    "  ir list | ir learn <action> | ir clear | ir defaults\n"
    "  save | defaults | reboot";

void control_exec(const char *line, char *reply, size_t cap) {
    sb_t s = { reply, cap, 0 };
    reply[0] = 0;
    if (cap == 0) return;

    char work[192], orig[192];
    snprintf(orig, sizeof orig, "%s", line);
    size_t n = strlen(orig);
    while (n && (orig[n - 1] == '\r' || orig[n - 1] == '\n' || orig[n - 1] == ' ')) orig[--n] = 0;
    memcpy(work, orig, n + 1);

    args_t a;
    tokenize(work, orig, &a);
    if (a.n == 0) return;
    const char *c = a.tok[0];

    if (strcmp(c, "help") == 0 || strcmp(c, "?") == 0) sb_printf(&s, "%s", help_text);
    else if (strcmp(c, "status") == 0) cmd_status(&s);
    else if (strcmp(c, "state") == 0) s.len = control_state_json(reply, cap);
    else if (strcmp(c, "meters") == 0) s.len = control_meters_json(reply, cap);
    else if (strcmp(c, "hw") == 0) cmd_hw(&a, &s);
    else if (strcmp(c, "spdif") == 0) cmd_spdif(&a, &s);
    else if (strcmp(c, "ac3") == 0) cmd_ac3(&a, &s);
    else if (strcmp(c, "prologic") == 0 || strcmp(c, "pl") == 0) cmd_prologic(&a, &s);
    else if (strcmp(c, "hdmi") == 0) cmd_hdmi(&a, &s);
    else if (strcmp(c, "usbcfg") == 0) cmd_usbcfg(&a, &s);
    else if (strcmp(c, "display") == 0) cmd_display(&a, &s);
    else if (strcmp(c, "in") == 0) cmd_in(&a, &s);
    else if (strcmp(c, "master") == 0) cmd_master(&a, &s);
    else if (strcmp(c, "out") == 0) cmd_out(&a, &s);
    else if (strcmp(c, "delay") == 0) cmd_delay(&a, &s);
    else if (strcmp(c, "select") == 0) cmd_select(&a, &s);
    else if (strcmp(c, "wifi") == 0) cmd_wifi(&a, &s);
    else if (strcmp(c, "ir") == 0) cmd_ir(&a, &s);
    else if (strcmp(c, "save") == 0) sb_printf(&s, settings_save_now() ? "ok" : "err flash write failed");
    else if (strcmp(c, "defaults") == 0) {
        settings_defaults();
        net_apply_settings();
        hdmi_apply_settings();
        changed();
        sb_printf(&s, "ok");
    } else if (strcmp(c, "reboot") == 0) {
        watchdog_reboot(0, 0, 100);
        sb_printf(&s, "ok rebooting");
    } else {
        err(&s, "unknown command (try 'help')");
    }
}

// ---------------------------------------------------------------------------
// IR actions
// ---------------------------------------------------------------------------
static void step_selected(float step) {
    if (selected < 0) {
        mix_output_t *o = &mixer.out;
        o->gain_db = mixer_clamp(o->gain_db + step, GAIN_MIN_DB, OUT_GAIN_MAX_DB);
    } else {
        mix_input_t *in = &mixer.in[selected];
        in->gain_db = mixer_clamp(in->gain_db + step, GAIN_MIN_DB, IN_GAIN_MAX_DB);
    }
    changed();
}

static void select_step(int dir) {
    // Cycle master -> present inputs -> master.
    int i = selected;
    for (int tries = 0; tries <= (int)N_IN + 1; tries++) {
        i += dir;
        if (i < -1) i = (int)N_IN - 1;
        if (i >= (int)N_IN) i = -1;
        if (i == -1 || mixer_in_present[i]) break;
    }
    selected = i;
}

void control_action(ir_action_t act, bool repeat) {
    bool repeatable = act == IR_ACT_MASTER_UP || act == IR_ACT_MASTER_DOWN ||
                      act == IR_ACT_SEL_UP || act == IR_ACT_SEL_DOWN;
    if (repeat && !repeatable) return;

    switch (act) {
    case IR_ACT_MASTER_UP:
    case IR_ACT_MASTER_DOWN: {
        mix_output_t *o = &mixer.out;
        float step = act == IR_ACT_MASTER_UP ? STEP_DB : -STEP_DB;
        o->gain_db = mixer_clamp(o->gain_db + step, GAIN_MIN_DB, OUT_GAIN_MAX_DB);
        changed();
        break;
    }
    case IR_ACT_MASTER_MUTE:
        mixer.out.mute = !mixer.out.mute;
        changed();
        break;
    case IR_ACT_SEL_PREV: select_step(-1); break;
    case IR_ACT_SEL_NEXT: select_step(+1); break;
    case IR_ACT_SEL_UP: step_selected(STEP_DB); break;
    case IR_ACT_SEL_DOWN: step_selected(-STEP_DB); break;
    case IR_ACT_SEL_MUTE:
        if (selected < 0) mixer.out.mute = !mixer.out.mute;
        else mixer.in[selected].mute = !mixer.in[selected].mute;
        changed();
        break;
    case IR_ACT_SEL_MASTER: selected = -1; break;
    default:
        // Number keys select inputs in order: 1 = TV (digital input), then the lines, USB; higher numbers are ignored.
        if (act >= IR_ACT_SEL_1 && act <= IR_ACT_SEL_9 && (int)(act - IR_ACT_SEL_1) < (int)N_IN)
            selected = (int)(act - IR_ACT_SEL_1);
        break;
    }
}
