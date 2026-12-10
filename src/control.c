#include "control.h"
#include "mixer.h"
#include "audio_engine.h"
#include "settings.h"
#include "hw.h"
#include "usb_audio.h"
#include "net.h"
#include "ble.h"
#include "i2s.h"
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

// IR selection: -1 = master (main bus), 0..N_SRC-1 = input.
static int selected = -1;

// Displayed meters in dBFS (with decay), updated every 50 ms from engine peaks.
static float m_src[N_SRC], m_bus[N_BUS_CH], m_dst[N_DST], m_ctr[N_PAIRS];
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
}

void control_init(void) {
    mixer_apply();
    for (int i = 0; i < (int)N_SRC; i++) m_src[i] = METER_FLOOR_DB;
    for (int i = 0; i < (int)N_BUS_CH; i++) m_bus[i] = METER_FLOOR_DB;
    for (int i = 0; i < (int)N_DST; i++) m_dst[i] = METER_FLOOR_DB;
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

float control_meter_db(int kind, int idx) {
    if (kind == 0 && idx >= 0 && idx < (int)N_SRC) return m_src[idx];
    if (kind == 1 && idx >= 0 && idx < (int)N_BUS_CH) return m_bus[idx];
    if (kind == 2 && idx >= 0 && idx < (int)N_DST) return m_dst[idx];
    if (kind == 3 && idx >= 0 && idx < (int)N_PAIRS) return m_ctr[idx];
    return METER_FLOOR_DB;
}

void control_task(void) {
    if (absolute_time_diff_us(next_meter, get_absolute_time()) < 0) return;
    next_meter = delayed_by_ms(next_meter, 50);
    meter_update(engine_meters.src, m_src, N_SRC);
    meter_update(engine_meters.bus, m_bus, N_BUS_CH);
    meter_update(engine_meters.dst, m_dst, N_DST);
    meter_update(engine_meters.ctr, m_ctr, N_PAIRS);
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

static bool parse_index(const char *s, int max, int *out) {
    char *end;
    long v = strtol(s, &end, 10);
    if (*end || v < 1 || v > max) return false;
    *out = (int)v - 1;
    return true;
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
    sb_printf(s, ",\"present\":%s,\"usb\":%s,\"gain\":%.1f,\"mute\":%s,\"pan\":%d,\"link\":%s,\"sends\":[",
              b2s(mixer_in_present[i]), b2s(i >= (int)N_HW_IN), (double)in->gain_db, b2s(in->mute),
              in->pan, b2s(in->link));
    for (int b = 0; b < (int)N_BUSES; b++)
        sb_printf(s, "%s{\"on\":%s,\"db\":%.1f}", b ? "," : "", b2s(in->send_on[b]), (double)in->send_db[b]);
    const mix_centre_t *c = &mixer.ctr[i / 2];
    sb_printf(s, "],\"ctr\":{\"mode\":\"%s\",\"focus\":%u,\"remove\":%u,\"bass\":%s}}",
              mixer_ctr_mode_name(c->mode), c->focus, c->remove, b2s(c->bass));
}

static void json_output(sb_t *s, int o) {
    const mix_output_t *out = &mixer.out[o];
    char src[12];
    mixer_signal_name(out->src, src, sizeof src);
    bool usb = o >= (int)N_HW_OUT;
    sb_printf(s, "{\"n\":%d,\"name\":", usb ? o - (int)N_HW_OUT + 1 : o + 1);
    sb_json_str(s, out->name);
    sb_printf(s, ",\"present\":%s,\"src\":\"%s\",\"gain\":%.1f,\"mute\":%s,\"limit\":%.1f}",
              b2s(mixer_out_present[o]), src, (double)out->gain_db, b2s(out->mute), (double)out->limit_db);
}

static void json_bus(sb_t *s, int b) {
    sb_printf(s, "{\"id\":\"%s\",\"name\":", mixer_bus_id(b));
    sb_json_str(s, mixer.bus[b].name);
    sb_printf(s, ",\"gain\":%.1f,\"mute\":%s}", (double)mixer.bus[b].gain_db, b2s(mixer.bus[b].mute));
}

static unsigned cpu_percent(void) {
    uint32_t cycles_per_block = (uint32_t)((uint64_t)clock_get_hz(clk_sys) * BLOCK_FRAMES / AUDIO_FS);
    return (unsigned)((uint64_t)engine_stats.max_cycles * 100u / cycles_per_block);
}

size_t control_state_json(char *buf, size_t cap) {
    sb_t s = { buf, cap, 0 };
    buf[0] = 0;
    sb_printf(&s, "{\"device\":\"%s\",\"fs\":%u,\"sel\":%d,\"in\":[", DEVICE_NAME, AUDIO_FS, selected + 1);
    for (int i = 0; i < (int)N_SRC; i++) { if (i) sb_printf(&s, ","); json_input(&s, i); }
    sb_printf(&s, "],\"bus\":[");
    for (int b = 0; b < (int)N_BUSES; b++) { if (b) sb_printf(&s, ","); json_bus(&s, b); }
    sb_printf(&s, "],\"out\":[");
    for (int o = 0; o < (int)N_HW_OUT; o++) { if (o) sb_printf(&s, ","); json_output(&s, o); }
    sb_printf(&s, "],\"usb\":[");
    for (int o = 0; o < (int)settings.usb_rec_ch; o++) { if (o) sb_printf(&s, ","); json_output(&s, (int)N_HW_OUT + o); }
    const usb_audio_status_t *u = usb_audio_status();
    char ip[20];
    net_ip_str(ip, sizeof ip);
    sb_printf(&s, "],\"status\":{\"blocks\":%lu,\"late\":%lu,\"cpu\":%u,\"clipped\":%lu,"
                  "\"usb\":{\"mounted\":%s,\"play\":%s,\"rec\":%s},"
                  "\"wifi\":{\"state\":\"%s\",\"ip\":\"%s\"},\"ble\":%s}}",
              (unsigned long)engine_stats.blocks, (unsigned long)engine_stats.late_blocks, cpu_percent(),
              (unsigned long)engine_stats.clipped, b2s(u->mounted), b2s(u->play_streaming),
              b2s(u->rec_streaming), net_state_str(), ip, b2s(ble_connected()));
    // Insert the USB/hardware configuration before the closing brace.
    if (s.len > 0 && s.len < cap) {
        s.len--;
        sb_printf(&s, ",\"usbcfg\":{\"rec\":%u,\"play\":%u,\"bits\":%u,\"rec_max\":%u,\"play_max\":%u},"
                      "\"hw\":{\"adcs\":%u,\"adc_scan\":%s,\"dacs\":%u},"
                      "\"display\":{\"brightness\":%u,\"dim\":%u},\"wireless\":%s}",
                  settings.usb_rec_ch, settings.usb_play_ch, settings.usb_bytes * 8u, USB_REC_MAX, USB_PLAY_MAX,
                  hw_adc_mask(), b2s(hw_adc_scan_valid()), settings.dac_boards,
                  settings.lcd_brightness, settings.lcd_dim_min, b2s(net_present()));
    }
    return s.len;
}

size_t control_meters_json(char *buf, size_t cap) {
    sb_t s = { buf, cap, 0 };
    buf[0] = 0;
    sb_printf(&s, "{\"in\":[");
    for (int i = 0; i < (int)N_SRC; i++) sb_printf(&s, "%s%d", i ? "," : "", (int)m_src[i]);
    sb_printf(&s, "],\"bus\":[");
    for (int i = 0; i < (int)N_BUS_CH; i++) sb_printf(&s, "%s%d", i ? "," : "", (int)m_bus[i]);
    sb_printf(&s, "],\"out\":[");
    for (int i = 0; i < (int)N_HW_OUT; i++) sb_printf(&s, "%s%d", i ? "," : "", (int)m_dst[i]);
    sb_printf(&s, "],\"usb\":[");
    for (int i = 0; i < (int)settings.usb_rec_ch; i++) sb_printf(&s, "%s%d", i ? "," : "", (int)m_dst[N_HW_OUT + i]);
    sb_printf(&s, "],\"ctr\":[");
    for (int p = 0; p < (int)N_PAIRS; p++) sb_printf(&s, "%s%d", p ? "," : "", (int)m_ctr[p]);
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

static bool cmd_in(args_t *a, sb_t *s) {
    int i;
    if (a->n < 2 || !parse_index(a->tok[1], N_SRC, &i)) return err(s, "usage: in <n> ...");
    if (a->n == 2) { json_input(s, i); return true; }
    mix_input_t *in = &mixer.in[i];
    int p = mixer_link_partner(i);
    mix_input_t *pin = (p >= 0 && in->link && mixer.in[p].link) ? &mixer.in[p] : NULL;
    const char *what = a->tok[2];
    if (a->n < 4) return err(s, "missing value");
    const char *v = a->tok[3];

    if (strcmp(what, "gain") == 0) {
        if (!parse_gain(v, in->gain_db, IN_GAIN_MAX_DB, &in->gain_db)) return err(s, "bad gain");
        if (pin) pin->gain_db = in->gain_db;
        sb_printf(s, "ok %.1f", (double)in->gain_db);
    } else if (strcmp(what, "mute") == 0) {
        if (!parse_onoff(v, in->mute, &in->mute)) return err(s, "on|off|toggle");
        if (pin) pin->mute = in->mute;
        sb_printf(s, "ok %s", in->mute ? "on" : "off");
    } else if (strcmp(what, "pan") == 0) {
        char *end;
        long pan = strtol(v, &end, 10);
        if (*end || pan < -100 || pan > 100) return err(s, "pan -100..100");
        in->pan = (int8_t)pan;
        sb_printf(s, "ok %ld", pan);
    } else if (strcmp(what, "link") == 0) {
        if (p < 0) return err(s, "no partner");
        if (!parse_onoff(v, in->link, &in->link)) return err(s, "on|off|toggle");
        mixer.in[p].link = in->link;
        sb_printf(s, "ok %s", in->link ? "on" : "off");
    } else if (strcmp(what, "send") == 0) {
        int b = mixer_bus_parse(v);
        if (b < 0 || a->n < 5) return err(s, "usage: in <n> send <bus> <dB>|on|off");
        const char *g = a->tok[4];
        if (strcmp(g, "off") == 0) in->send_on[b] = false;
        else if (strcmp(g, "on") == 0) in->send_on[b] = true;
        else {
            if (!parse_gain(g, in->send_db[b], SEND_MAX_DB, &in->send_db[b])) return err(s, "bad gain");
            in->send_on[b] = true;
        }
        if (pin) { pin->send_on[b] = in->send_on[b]; pin->send_db[b] = in->send_db[b]; }
        sb_printf(s, "ok %s %.1f", in->send_on[b] ? "on" : "off", (double)in->send_db[b]);
    } else if (strcmp(what, "name") == 0) {
        set_name(in->name, a->rest[3]);
        sb_printf(s, "ok");
    } else {
        return err(s, "gain|mute|pan|link|send|name");
    }
    changed();
    return true;
}

static bool cmd_bus_common(int b, const char *what, const char *v, const char *rest, sb_t *s) {
    mix_bus_t *bus = &mixer.bus[b];
    if (strcmp(what, "gain") == 0) {
        if (!parse_gain(v, bus->gain_db, BUS_GAIN_MAX_DB, &bus->gain_db)) return err(s, "bad gain");
        sb_printf(s, "ok %.1f", (double)bus->gain_db);
    } else if (strcmp(what, "mute") == 0) {
        if (!parse_onoff(v, bus->mute, &bus->mute)) return err(s, "on|off|toggle");
        sb_printf(s, "ok %s", bus->mute ? "on" : "off");
    } else if (strcmp(what, "name") == 0) {
        set_name(bus->name, rest);
        sb_printf(s, "ok");
    } else {
        return err(s, "gain|mute|name");
    }
    changed();
    return true;
}

static bool cmd_bus(args_t *a, sb_t *s) {
    int b = a->n >= 2 ? mixer_bus_parse(a->tok[1]) : -1;
    if (b < 0) return err(s, "usage: bus main|aux1|aux2|aux3 ...");
    if (a->n == 2) { json_bus(s, b); return true; }
    if (a->n < 4) return err(s, "missing value");
    return cmd_bus_common(b, a->tok[2], a->tok[3], a->rest[3], s);
}

static bool cmd_master(args_t *a, sb_t *s) {
    if (a->n < 2) { json_bus(s, 0); return true; }
    const char *v = a->tok[1];
    if (strcmp(v, "mute") == 0) return cmd_bus_common(0, "mute", "on", "", s);
    if (strcmp(v, "unmute") == 0) return cmd_bus_common(0, "mute", "off", "", s);
    return cmd_bus_common(0, "gain", v, "", s);
}

static bool cmd_out_common(int o, args_t *a, sb_t *s) {
    mix_output_t *out = &mixer.out[o];
    if (a->n == 2) { json_output(s, o); return true; }
    if (a->n < 4) return err(s, "missing value");
    const char *what = a->tok[2], *v = a->tok[3];
    if (strcmp(what, "gain") == 0) {
        if (!parse_gain(v, out->gain_db, OUT_GAIN_MAX_DB, &out->gain_db)) return err(s, "bad gain");
        sb_printf(s, "ok %.1f", (double)out->gain_db);
    } else if (strcmp(what, "mute") == 0) {
        if (!parse_onoff(v, out->mute, &out->mute)) return err(s, "on|off|toggle");
        sb_printf(s, "ok %s", out->mute ? "on" : "off");
    } else if (strcmp(what, "limit") == 0) {
        float v2;
        if (strcmp(v, "off") == 0) v2 = 0.0f;
        else {
            char *end;
            v2 = strtof(v, &end);
            if (*end || isnan(v2) || v2 > 0.0f || v2 < LIMIT_MIN_DB) return err(s, "limit <-40..0 dBFS>|off");
        }
        out->limit_db = v2;
        sb_printf(s, "ok %.1f", (double)out->limit_db);
    } else if (strcmp(what, "src") == 0) {
        int16_t sig;
        if (!mixer_signal_parse(v, &sig)) return err(s, "src none|in<n>|<bus>.l|<bus>.r|ctr<n>/<n+1>");
        out->src = sig;
        sb_printf(s, "ok %s", v);
    } else if (strcmp(what, "name") == 0) {
        set_name(out->name, a->rest[3]);
        sb_printf(s, "ok");
    } else {
        return err(s, "gain|mute|src|limit|name");
    }
    changed();
    return true;
}

static bool cmd_out(args_t *a, sb_t *s) {
    int o;
    if (a->n < 2 || !parse_index(a->tok[1], N_HW_OUT, &o)) return err(s, "usage: out <n> ...");
    return cmd_out_common(o, a, s);
}

static bool cmd_usb(args_t *a, sb_t *s) {
    int o;
    if (a->n < 2 || !parse_index(a->tok[1], settings.usb_rec_ch, &o)) return err(s, "usage: usb <rec channel> ...");
    return cmd_out_common((int)N_HW_OUT + o, a, s);
}

static bool cmd_select(args_t *a, sb_t *s) {
    if (a->n >= 2) {
        const char *v = a->tok[1];
        if (strcmp(v, "next") == 0) control_action(IR_ACT_SEL_NEXT, false);
        else if (strcmp(v, "prev") == 0) control_action(IR_ACT_SEL_PREV, false);
        else if (strcmp(v, "master") == 0) selected = -1;
        else {
            int i;
            if (!parse_index(v, N_SRC, &i)) return err(s, "select <n>|next|prev|master");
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
    int nin = 0, nout = 0;
    for (int i = 0; i < (int)N_HW_IN; i++) nin += mixer_in_present[i];
    for (int i = 0; i < (int)N_HW_OUT; i++) nout += mixer_out_present[i];
    sb_printf(s, "ok fs=%u in=%d/%u out=%d/%u clock=%s blocks=%lu late=%lu realign=%lu cpu=%u%% clip=%lu "
                 "usb=%s%s%s fb=%lu fill=%lu urun=%lu orun=%lu wifi=%s ip=%s ble=%s",
              AUDIO_FS, nin, N_HW_IN, nout, N_HW_OUT, i2s_clock_present() ? "ok" : "MISSING",
              (unsigned long)engine_stats.blocks, (unsigned long)engine_stats.late_blocks,
              (unsigned long)engine_stats.tx_realigns, cpu_percent(), (unsigned long)engine_stats.clipped,
              u->mounted ? "mounted" : "off", u->play_streaming ? ",play" : "", u->rec_streaming ? ",rec" : "",
              (unsigned long)u->feedback_16_16, (unsigned long)u->play_fill_frames,
              (unsigned long)engine_stats.usb_play_underruns, (unsigned long)engine_stats.usb_rec_overruns,
              net_state_str(), ip, ble_connected() ? "connected" : "idle");
}

static bool cmd_hw(args_t *a, sb_t *s) {
    if (a->n >= 3 && strcmp(a->tok[1], "dacs") == 0) {
        int n = atoi(a->tok[2]);
        if (n < 0 || n > (int)I2S_LANES) return err(s, "hw dacs <0-8>");
        settings.dac_boards = (uint8_t)n;
        hw_refresh_presence();
        changed();
    } else if (a->n >= 2 && strcmp(a->tok[1], "scan") == 0) {
        hw_detect_adcs();
    } else if (a->n >= 2) {
        return err(s, "hw [scan|dacs <0-8>]");
    }
    sb_printf(s, "ok clock=%s adcs=", i2s_clock_present() ? "ok" : "MISSING");
    uint8_t m = hw_adc_mask();
    bool any = false;
    for (unsigned n = 0; n < I2S_LANES; n++)
        if (m & (1u << n)) { sb_printf(s, "%s%u", any ? "," : "", n + 1); any = true; }
    if (!any) sb_printf(s, "none");
    sb_printf(s, "%s dacs=%u (lines 1-%u)", hw_adc_scan_valid() ? "" : " (not scanned)",
              settings.dac_boards, settings.dac_boards);
    return true;
}

static bool cmd_usbcfg(args_t *a, sb_t *s) {
    if (a->n >= 3) {
        int rec = atoi(a->tok[1]), play = atoi(a->tok[2]);
        int bits = a->n >= 4 ? atoi(a->tok[3]) : (int)settings.usb_bytes * 8;
        if (bits != 16 && bits != 24) return err(s, "bits must be 16 or 24");
        if (rec < 0 || rec > 255 || play < 0 || play > 255) return err(s, "usbcfg <rec> <play> [16|24]");
        char e[120];
        if (!usb_audio_reconfigure((uint8_t)rec, (uint8_t)play, (uint8_t)(bits / 8), e, sizeof e))
            return err(s, e);
        sb_printf(s, "ok reconnecting: ");
    } else if (a->n == 2) {
        return err(s, "usbcfg <rec> <play> [16|24]");
    } else {
        sb_printf(s, "ok ");
    }
    uint8_t by = settings.usb_bytes;
    sb_printf(s, "rec=%u play=%u bits=%u (%lu+%lu of %u bytes/ms); largest rec+play at %u-bit:",
              settings.usb_rec_ch, settings.usb_play_ch, by * 8u,
              (unsigned long)usb_config_bytes(settings.usb_rec_ch, by),
              (unsigned long)usb_config_bytes(settings.usb_play_ch, by), USB_BUDGET_BYTES, by * 8u);
    for (int p = 0; p <= (int)USB_PLAY_MAX; p++) {
        int best = -1;
        for (int r = 0; r <= (int)USB_REC_MAX; r++) if (usb_config_valid((uint8_t)r, (uint8_t)p, by)) best = r;
        if (best >= 0) sb_printf(s, " %d+%d", best, p);
    }
    return true;
}

// Front-panel display: backlight level and idle dimming.
static bool cmd_display(args_t *a, sb_t *s) {
    for (int i = 1; i + 1 < a->n; i += 2) {
        int v = atoi(a->tok[i + 1]);
        if (strcmp(a->tok[i], "brightness") == 0) {
            if (v < 5 || v > 100) return err(s, "brightness 5-100");
            settings.lcd_brightness = (uint8_t)v;
        } else if (strcmp(a->tok[i], "dim") == 0) {
            if (v < 0 || v > 240) return err(s, "dim <minutes, 0 = never>");
            settings.lcd_dim_min = (uint8_t)v;
        } else {
            return err(s, "display [brightness <5-100>] [dim <minutes>]");
        }
        settings_mark_dirty();
    }
    if (a->n == 2) return err(s, "display [brightness <5-100>] [dim <minutes>]");
    sb_printf(s, "ok brightness=%u dim=%u", settings.lcd_brightness, settings.lcd_dim_min);
    return true;
}

// centre <n> [off|sum|extract] [focus 1-3] [remove <0-100>] [bass on|off]
// n is either input of the pair (1/2, 3/4 ...).
static bool cmd_centre(args_t *a, sb_t *s) {
    int i;
    if (a->n < 2 || !parse_index(a->tok[1], N_SRC, &i))
        return err(s, "usage: centre <in> [off|sum|extract] [focus 1-3] [remove <0-100>] [bass on|off]");
    mix_centre_t *c = &mixer.ctr[i / 2];
    bool any = false;
    for (int k = 2; k < a->n; k++) {
        const char *t = a->tok[k];
        int m = mixer_ctr_mode_parse(t);
        if (m >= 0) {
            if (m != CTR_OFF && c->mode == CTR_OFF) {
                unsigned on = 0;
                for (int p = 0; p < (int)N_PAIRS; p++) on += mixer.ctr[p].mode != CTR_OFF;
                if (on >= CTR_MAX_ACTIVE) return err(s, "centre already on for 4 pairs (CPU limit)");
            }
            c->mode = (uint8_t)m;
            any = true;
            continue;
        }
        if (k + 1 >= a->n) return err(s, "missing value");
        const char *v = a->tok[++k];
        char *end;
        if (strcmp(t, "focus") == 0) {
            long f = strtol(v, &end, 10);
            if (*end || f < 1 || f > 3) return err(s, "focus 1-3");
            c->focus = (uint8_t)f;
        } else if (strcmp(t, "remove") == 0) {
            long r = strtol(v, &end, 10);
            if (*end || r < 0 || r > 100) return err(s, "remove 0-100");
            c->remove = (uint8_t)r;
        } else if (strcmp(t, "bass") == 0) {
            if (!parse_onoff(v, c->bass, &c->bass)) return err(s, "bass on|off");
        } else {
            return err(s, "off|sum|extract|focus|remove|bass");
        }
        any = true;
    }
    if (any) changed();
    int p = i / 2;
    sb_printf(s, "ok ctr%d/%d %s focus=%u remove=%u bass=%s", 2 * p + 1, 2 * p + 2,
              mixer_ctr_mode_name(c->mode), c->focus, c->remove, c->bass ? "on" : "off");
    return true;
}

static const char help_text[] =
    "commands:\n"
    "  status | state | meters | help\n"
    "  hw [scan|dacs <0-8>]                          (converter boards)\n"
    "  usbcfg [<rec ch> <play ch> [16|24]]           (USB format; re-enumerates)\n"
    "  display [brightness <5-100>] [dim <minutes>]  (front panel; dim 0 = never)\n"
    "  in <n> [gain <dB>|up|down] [mute on|off|toggle] [pan <-100..100>]\n"
    "         [send <bus> <dB>|on|off] [link on|off] [name <text>]   (n 1-26; 17+ = USB play)\n"
    "  bus <main|aux1|aux2|aux3> [gain|mute|name ...]\n"
    "  out <n> [gain|mute|name ...] [src none|in<n>|<bus>.l|<bus>.r|ctr<n>/<n+1>]   (n 1-16)\n"
    "  centre <in> [off|sum|extract] [focus 1-3] [remove <0-100>] [bass on|off]\n"
    "         (centre of an input pair; route it with src ctr1/2 ...)\n"
    "  out <n> limit <-40..0>|off                    (output ceiling, dBFS)\n"
    "  usb <n> [gain|mute|name|src ...]                                 (n 1-rec ch, record)\n"
    "  master <dB>|up|down|mute|unmute\n"
    "  select <n>|next|prev|master\n"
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
    else if (strcmp(c, "usbcfg") == 0) cmd_usbcfg(&a, &s);
    else if (strcmp(c, "display") == 0) cmd_display(&a, &s);
    else if (strcmp(c, "in") == 0) cmd_in(&a, &s);
    else if (strcmp(c, "centre") == 0 || strcmp(c, "center") == 0) cmd_centre(&a, &s);
    else if (strcmp(c, "bus") == 0) cmd_bus(&a, &s);
    else if (strcmp(c, "master") == 0) cmd_master(&a, &s);
    else if (strcmp(c, "out") == 0) cmd_out(&a, &s);
    else if (strcmp(c, "usb") == 0) cmd_usb(&a, &s);
    else if (strcmp(c, "select") == 0) cmd_select(&a, &s);
    else if (strcmp(c, "wifi") == 0) cmd_wifi(&a, &s);
    else if (strcmp(c, "ir") == 0) cmd_ir(&a, &s);
    else if (strcmp(c, "save") == 0) sb_printf(&s, settings_save_now() ? "ok" : "err flash write failed");
    else if (strcmp(c, "defaults") == 0) {
        settings_defaults();
        net_apply_settings();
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
        mix_bus_t *m = &mixer.bus[0];
        m->gain_db = mixer_clamp(m->gain_db + step, GAIN_MIN_DB, BUS_GAIN_MAX_DB);
    } else {
        mix_input_t *in = &mixer.in[selected];
        in->gain_db = mixer_clamp(in->gain_db + step, GAIN_MIN_DB, IN_GAIN_MAX_DB);
        int p = mixer_link_partner(selected);
        if (p >= 0 && in->link && mixer.in[p].link) mixer.in[p].gain_db = in->gain_db;
    }
    changed();
}

static void select_step(int dir) {
    // Cycle master -> present inputs -> master, skipping link partners.
    int i = selected;
    for (int tries = 0; tries <= (int)N_SRC + 1; tries++) {
        i += dir;
        if (i < -1) i = (int)N_SRC - 1;
        if (i >= (int)N_SRC) i = -1;
        if (i == -1) break;
        if (!mixer_in_present[i]) continue;
        int p = mixer_link_partner(i);
        if (p >= 0 && p < i && mixer.in[i].link && mixer.in[p].link) continue;
        break;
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
        mix_bus_t *m = &mixer.bus[0];
        float step = act == IR_ACT_MASTER_UP ? STEP_DB : -STEP_DB;
        m->gain_db = mixer_clamp(m->gain_db + step, GAIN_MIN_DB, BUS_GAIN_MAX_DB);
        changed();
        break;
    }
    case IR_ACT_MASTER_MUTE:
        mixer.bus[0].mute = !mixer.bus[0].mute;
        changed();
        break;
    case IR_ACT_SEL_PREV: select_step(-1); break;
    case IR_ACT_SEL_NEXT: select_step(+1); break;
    case IR_ACT_SEL_UP: step_selected(STEP_DB); break;
    case IR_ACT_SEL_DOWN: step_selected(-STEP_DB); break;
    case IR_ACT_SEL_MUTE:
        if (selected < 0) mixer.bus[0].mute = !mixer.bus[0].mute;
        else {
            mix_input_t *in = &mixer.in[selected];
            in->mute = !in->mute;
            int p = mixer_link_partner(selected);
            if (p >= 0 && in->link && mixer.in[p].link) mixer.in[p].mute = in->mute;
        }
        changed();
        break;
    case IR_ACT_SEL_MASTER: selected = -1; break;
    default:
        if (act >= IR_ACT_SEL_1 && act <= IR_ACT_SEL_9) selected = (int)(act - IR_ACT_SEL_1);
        break;
    }
}
