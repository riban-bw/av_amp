#include "ui.h"
#include "gfx.h"
#include "fonts.h"
#include "mixer.h"
#include "settings.h"
#include "control.h"
#include "usb_audio.h"
#include "hw.h"
#include "audio_engine.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Look
// ---------------------------------------------------------------------------
#define C_BG     RGB(14, 16, 19)
#define C_BAR    RGB(28, 31, 36)
#define C_LINE   RGB(46, 50, 57)
#define C_TEXT   RGB(236, 236, 232)
#define C_DIM    RGB(136, 143, 152)
#define C_SEL    RGB(30, 66, 108)
#define C_ACC    RGB(70, 165, 255)
#define C_INK    RGB(10, 14, 20)
#define C_MUTE   RGB(232, 72, 77)
#define C_OK     RGB(52, 190, 120)
#define C_WARN   RGB(245, 170, 40)
#define C_MBG    RGB(38, 41, 47)
#define C_MG     RGB(60, 200, 110)
#define C_MY     RGB(240, 200, 60)
#define C_MR     RGB(235, 70, 60)

#define TOP      24          // content starts below the title bar
#define ROW_H    24
#define FOOT_Y   236         // footer baseline
#define IDLE_MS  30000u      // return to the home screen after this long untouched

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------
typedef enum { S_HOME, S_MENU, S_LIST, S_STRIP, S_ROUTE, S_USB, S_HW, S_NET, S_DISP } scr_t;
typedef enum { K_IN, K_BUS, K_OUT, K_REC } kind_t;   // list / strip kinds

typedef struct {
    scr_t s;
    int kind;    // kind_t for lists and strips
    int idx;     // channel index for strips
    int sel;     // selected row / cell
    int top;     // first visible row
} frame_t;

static frame_t stack[6];
static int sp;
#define F (&stack[sp])

static bool editing;
static uint32_t now, last_input, last_rotate;
static char toast_msg[48];
static uint32_t toast_until;
static int usb_rec, usb_play, usb_bits;   // pending values on the USB screen

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static void toast(const char *msg) {
    snprintf(toast_msg, sizeof toast_msg, "%.47s", msg);
    toast_until = now + 1600;
}

static void cmd(const char *fmt, ...) {
    char line[96], reply[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    ui_host_exec(line, reply, sizeof reply);
    if (strncmp(reply, "err", 3) == 0) toast(reply[3] ? reply + 4 : "error");
}

static void push(scr_t s, int kind, int idx) {
    if (sp + 1 >= (int)(sizeof stack / sizeof stack[0])) return;
    sp++;
    *F = (frame_t){ s, kind, idx, 0, 0 };
    editing = false;
}

static void pop(void) {
    if (sp > 0) sp--;
    editing = false;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void fmt_db(char *b, size_t n, float db) {
    if (db <= GAIN_MIN_DB) snprintf(b, n, "-inf");
    else snprintf(b, n, "%.1f", (double)db);
}

static int in_num(int i) { return i + 1; }   // 1-based command index

// Output command prefix: "out <n>" for DACs, "usb <n>" for USB record channels.
static void out_ref(int o, char *b, size_t n) {
    if (o < (int)N_HW_OUT) snprintf(b, n, "out %d", o + 1);
    else snprintf(b, n, "usb %d", o - (int)N_HW_OUT + 1);
}

static void signal_label(int16_t sig, char *b, size_t n) {
    if (sig < 0) snprintf(b, n, "None");
    else if (sig < (int)N_SRC) snprintf(b, n, "%s", mixer.in[sig].name);
    else if (sig >= SIG_CTR(0)) snprintf(b, n, "%.11s centre", mixer.in[2 * (sig - SIG_CTR(0))].name);
    else {
        int ch = sig - (int)N_SRC;
        snprintf(b, n, "%s %c", mixer.bus[ch / 2].name, (ch & 1) ? 'R' : 'L');
    }
}

// Channels shown in a list.
static int list_items(int kind, int *out) {
    int n = 0;
    switch (kind) {
    case K_IN:
        for (int i = 0; i < (int)N_SRC; i++) if (mixer_in_present[i]) out[n++] = i;
        break;
    case K_BUS:
        for (int b = 0; b < (int)N_BUSES; b++) out[n++] = b;
        break;
    case K_OUT:
        for (int o = 0; o < (int)N_HW_OUT; o++) if (mixer_out_present[o]) out[n++] = o;
        break;
    case K_REC:
        for (int c = 0; c < (int)settings.usb_rec_ch; c++) out[n++] = (int)N_HW_OUT + c;
        break;
    }
    return n;
}

// Signals an output can be routed from: none, bus channels, then present inputs.
static int signal_list(int16_t *out) {
    int n = 0;
    out[n++] = SIG_NONE;
    for (int k = 0; k < (int)N_BUS_CH; k++) out[n++] = SIG_BUS(k);
    for (int i = 0; i < (int)N_SRC; i++) if (mixer_in_present[i]) out[n++] = (int16_t)i;
    for (int p = 0; p < (int)N_PAIRS; p++)
        if (mixer.ctr[p].mode != CTR_OFF && mixer_in_present[2 * p]) out[n++] = SIG_CTR(p);
    return n;
}

// ---------------------------------------------------------------------------
// Row model shared by the menu, strip and settings screens
// ---------------------------------------------------------------------------
typedef enum { R_INFO, R_VALUE, R_TOGGLE, R_ACTION, R_LINK } rtype_t;
typedef struct {
    rtype_t t;
    int id;
    char label[24];
    char value[32];
    uint16_t vcol;
} row_t;

enum {   // row ids
    P_GAIN, P_MUTE, P_PAN, P_LINK, P_SEND0, P_SEND1, P_SEND2, P_SEND3, P_SRC, P_LIMIT,
    P_CTR, P_CTR_FOCUS, P_CTR_REMOVE, P_CTR_BASS,
    M_INPUTS, M_BUSES, M_OUTPUTS, M_REC, M_ROUTE, M_USB, M_HW, M_NET, M_DISP, M_SAVE,
    D_BRIGHT, D_DIM,
    U_REC, U_PLAY, U_BITS, U_APPLY,
    H_CLOCK, H_ADCS, H_DACS, H_SCAN,
    N_STATE, N_SSID, N_IP, N_BLE, N_WIFI,
};

static row_t rows[16];
static int nrows;

static row_t *add(rtype_t t, int id, const char *label) {
    row_t *r = &rows[nrows++];
    r->t = t;
    r->id = id;
    snprintf(r->label, sizeof r->label, "%s", label);
    r->value[0] = 0;
    r->vcol = C_TEXT;
    return r;
}

static void onoff(row_t *r, bool on, uint16_t on_col) {
    snprintf(r->value, sizeof r->value, "%s", on ? "on" : "off");
    r->vcol = on ? on_col : C_DIM;
}

static void build_strip_rows(void) {
    char db[16];
    if (F->kind == K_IN) {
        const mix_input_t *in = &mixer.in[F->idx];
        row_t *r = add(R_VALUE, P_GAIN, "Gain");
        fmt_db(db, sizeof db, in->gain_db);
        snprintf(r->value, sizeof r->value, "%s dB", db);
        onoff(add(R_TOGGLE, P_MUTE, "Mute"), in->mute, C_MUTE);
        r = add(R_VALUE, P_PAN, in->link ? "Balance" : "Pan");
        if (in->pan == 0) snprintf(r->value, sizeof r->value, "centre");
        else snprintf(r->value, sizeof r->value, "%c %d", in->pan < 0 ? 'L' : 'R', in->pan < 0 ? -in->pan : in->pan);
        int p = mixer_link_partner(F->idx);
        if (p >= 0) {
            char lbl[24];
            snprintf(lbl, sizeof lbl, "Link with %d", in_num(p));
            onoff(add(R_TOGGLE, P_LINK, lbl), in->link, C_ACC);
            // Centre extraction belongs to the pair; both inputs show it.
            const mix_centre_t *c = &mixer.ctr[F->idx / 2];
            r = add(R_VALUE, P_CTR, "Centre");
            snprintf(r->value, sizeof r->value, "%s", c->mode == CTR_EXTRACT ? "extract" :
                     c->mode == CTR_SUM ? "L+R sum" : "off");
            if (c->mode == CTR_OFF) r->vcol = C_DIM;
            if (c->mode != CTR_OFF) {
                if (c->mode == CTR_EXTRACT) {
                    static const char *const fn[] = { "", "wide", "medium", "strict" };
                    r = add(R_VALUE, P_CTR_FOCUS, "Centre focus");
                    snprintf(r->value, sizeof r->value, "%s", fn[c->focus]);
                }
                r = add(R_VALUE, P_CTR_REMOVE, "Take out of L/R");
                snprintf(r->value, sizeof r->value, "%u %%", c->remove);
                if (!c->remove) r->vcol = C_DIM;
                onoff(add(R_TOGGLE, P_CTR_BASS, "Centre bass"), c->bass, C_ACC);
            }
        }
        for (int b = 0; b < (int)N_BUSES; b++) {
            char lbl[24];
            snprintf(lbl, sizeof lbl, "To %s", mixer.bus[b].name);
            r = add(R_VALUE, P_SEND0 + b, lbl);
            if (!in->send_on[b]) {
                snprintf(r->value, sizeof r->value, "off");
                r->vcol = C_DIM;
            } else {
                fmt_db(db, sizeof db, in->send_db[b]);
                snprintf(r->value, sizeof r->value, "%s dB", db);
            }
        }
    } else if (F->kind == K_BUS) {
        const mix_bus_t *bus = &mixer.bus[F->idx];
        row_t *r = add(R_VALUE, P_GAIN, "Level");
        fmt_db(db, sizeof db, bus->gain_db);
        snprintf(r->value, sizeof r->value, "%s dB", db);
        onoff(add(R_TOGGLE, P_MUTE, "Mute"), bus->mute, C_MUTE);
    } else {
        const mix_output_t *out = &mixer.out[F->idx];
        row_t *r = add(R_VALUE, P_SRC, "Source");
        signal_label(out->src, r->value, sizeof r->value);
        if (out->src < 0) r->vcol = C_DIM;
        r = add(R_VALUE, P_GAIN, "Level");
        fmt_db(db, sizeof db, out->gain_db);
        snprintf(r->value, sizeof r->value, "%s dB", db);
        onoff(add(R_TOGGLE, P_MUTE, "Mute"), out->mute, C_MUTE);
        r = add(R_VALUE, P_LIMIT, "Limit");
        if (out->limit_db >= 0.0f) {
            snprintf(r->value, sizeof r->value, "off");
            r->vcol = C_DIM;
        } else {
            snprintf(r->value, sizeof r->value, "%.0f dBFS", (double)out->limit_db);
            r->vcol = C_WARN;
        }
    }
}

static int count_present_in(void) {
    int n = 0;
    for (int i = 0; i < (int)N_HW_IN; i++) n += mixer_in_present[i];
    return n;
}

static int count_present_out(void) {
    int n = 0;
    for (int o = 0; o < (int)N_HW_OUT; o++) n += mixer_out_present[o];
    return n;
}

static void build_rows(void) {
    nrows = 0;
    ui_status_t st;
    char db[16];
    switch (F->s) {
    case S_MENU: {
        ui_host_status(&st);
        row_t *r = add(R_LINK, M_INPUTS, "Inputs");
        snprintf(r->value, sizeof r->value, "%d analogue", count_present_in());
        r = add(R_LINK, M_BUSES, "Mix buses");
        fmt_db(db, sizeof db, mixer.bus[0].gain_db);
        snprintf(r->value, sizeof r->value, "Main %s dB", db);
        r = add(R_LINK, M_OUTPUTS, "Outputs");
        snprintf(r->value, sizeof r->value, "%d analogue", count_present_out());
        r = add(R_LINK, M_REC, "USB record");
        snprintf(r->value, sizeof r->value, "%d channels", settings.usb_rec_ch);
        r = add(R_LINK, M_ROUTE, "Routing");
        snprintf(r->value, sizeof r->value, "inputs to buses");
        r = add(R_LINK, M_USB, "USB audio");
        snprintf(r->value, sizeof r->value, "%d+%d, %d-bit", settings.usb_rec_ch, settings.usb_play_ch,
                 settings.usb_bytes * 8);
        r = add(R_LINK, M_HW, "Hardware");
        snprintf(r->value, sizeof r->value, "%s", st.clock_ok ? "clock ok" : "no clock");
        r->vcol = st.clock_ok ? C_TEXT : C_MUTE;
        if (st.wireless) {
            r = add(R_LINK, M_NET, "Network");
            snprintf(r->value, sizeof r->value, "%s", st.wifi);
        }
        r = add(R_LINK, M_DISP, "Display");
        snprintf(r->value, sizeof r->value, "%u %%", settings.lcd_brightness);
        add(R_ACTION, M_SAVE, "Save settings now");
        break;
    }
    case S_DISP: {
        row_t *r = add(R_VALUE, D_BRIGHT, "Brightness");
        snprintf(r->value, sizeof r->value, "%u %%", settings.lcd_brightness);
        r = add(R_VALUE, D_DIM, "Dim when idle");
        if (settings.lcd_dim_min == 0) snprintf(r->value, sizeof r->value, "never");
        else if (settings.lcd_dim_min < 60) snprintf(r->value, sizeof r->value, "after %u min", settings.lcd_dim_min);
        else snprintf(r->value, sizeof r->value, "after %u h", settings.lcd_dim_min / 60u);
        break;
    }
    case S_STRIP:
        build_strip_rows();
        break;
    case S_USB: {
        row_t *r = add(R_VALUE, U_REC, "Record channels");
        snprintf(r->value, sizeof r->value, "%d", usb_rec);
        r = add(R_VALUE, U_PLAY, "Playback channels");
        snprintf(r->value, sizeof r->value, "%d", usb_play);
        r = add(R_VALUE, U_BITS, "Sample size");
        snprintf(r->value, sizeof r->value, "%d-bit", usb_bits);
        r = add(R_ACTION, U_APPLY, "Apply");
        bool same = usb_rec == settings.usb_rec_ch && usb_play == settings.usb_play_ch &&
                    usb_bits == settings.usb_bytes * 8;
        snprintf(r->value, sizeof r->value, "%s", same ? "current" : "USB reconnects");
        r->vcol = same ? C_DIM : C_WARN;
        break;
    }
    case S_HW: {
        ui_host_status(&st);
        row_t *r = add(R_INFO, H_CLOCK, "Clock (ADC 1)");
        snprintf(r->value, sizeof r->value, "%s", st.clock_ok ? "running" : "missing");
        r->vcol = st.clock_ok ? C_OK : C_MUTE;
        r = add(R_INFO, H_ADCS, "ADC boards");
        r = add(R_VALUE, H_DACS, "DAC boards");
        snprintf(r->value, sizeof r->value, "%d", settings.dac_boards);
        add(R_ACTION, H_SCAN, "Rescan ADC boards");
        break;
    }
    case S_NET: {
        ui_host_status(&st);
        row_t *r = add(R_INFO, N_STATE, "WiFi");
        snprintf(r->value, sizeof r->value, "%s", st.wifi);
        r->vcol = strcmp(st.wifi, "connected") == 0 ? C_OK : C_TEXT;
        r = add(R_INFO, N_SSID, "Network");
        snprintf(r->value, sizeof r->value, "%.31s", settings.wifi_ssid[0] ? settings.wifi_ssid : "not set");
        r = add(R_INFO, N_IP, "Address");
        snprintf(r->value, sizeof r->value, "%s", st.ip);
        r = add(R_INFO, N_BLE, "Bluetooth");
        snprintf(r->value, sizeof r->value, "%s", st.ble ? "connected" : "advertising");
        onoff(add(R_TOGGLE, N_WIFI, "WiFi enabled"), settings.wifi_enabled, C_OK);
        break;
    }
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// Value changes
// ---------------------------------------------------------------------------
static float step_mult(void) {
    uint32_t dt = now - last_rotate;
    return dt < 40 ? 4.0f : (dt < 90 ? 2.0f : 1.0f);
}

static void adjust(int id, int v) {
    float st = (float)v * step_mult();
    char ref[16];
    switch (F->s) {
    case S_STRIP:
        if (F->kind == K_IN) {
            const mix_input_t *in = &mixer.in[F->idx];
            int n = in_num(F->idx);
            if (id == P_GAIN) {
                float g = in->gain_db <= GAIN_MIN_DB && st > 0 ? -60.0f : in->gain_db + st;
                cmd("in %d gain %.1f", n, (double)clampf(g, GAIN_MIN_DB, IN_GAIN_MAX_DB));
            } else if (id == P_PAN) {
                int p = in->pan + v * 5 * (int)step_mult();
                cmd("in %d pan %d", n, p < -100 ? -100 : (p > 100 ? 100 : p));
            } else if (id == P_CTR) {
                int m = (mixer.ctr[F->idx / 2].mode + (v > 0 ? 1 : 2)) % 3;
                cmd("centre %d %s", n, mixer_ctr_mode_name(m));
            } else if (id == P_CTR_FOCUS) {
                int f = mixer.ctr[F->idx / 2].focus + (v > 0 ? 1 : -1);
                cmd("centre %d focus %d", n, f < 1 ? 1 : (f > 3 ? 3 : f));
            } else if (id == P_CTR_REMOVE) {
                int r = mixer.ctr[F->idx / 2].remove + v * 10;
                cmd("centre %d remove %d", n, r < 0 ? 0 : (r > 100 ? 100 : r));
            } else if (id >= P_SEND0 && id <= P_SEND3) {
                int b = id - P_SEND0;
                const char *bus = mixer_bus_id(b);
                if (!in->send_on[b]) {
                    if (v > 0) cmd("in %d send %s on", n, bus);
                } else if (v < 0 && in->send_db[b] <= GAIN_MIN_DB) {
                    cmd("in %d send %s off", n, bus);
                } else {
                    float g = in->send_db[b] + st;
                    cmd("in %d send %s %.1f", n, bus, (double)clampf(g, GAIN_MIN_DB, SEND_MAX_DB));
                }
            }
        } else if (F->kind == K_BUS) {
            float g = mixer.bus[F->idx].gain_db + st;
            cmd("bus %s gain %.1f", mixer_bus_id(F->idx), (double)clampf(g, GAIN_MIN_DB, BUS_GAIN_MAX_DB));
        } else {
            const mix_output_t *out = &mixer.out[F->idx];
            out_ref(F->idx, ref, sizeof ref);
            if (id == P_GAIN) {
                float g = out->gain_db + st;
                cmd("%s gain %.1f", ref, (double)clampf(g, GAIN_MIN_DB, OUT_GAIN_MAX_DB));
            } else if (id == P_LIMIT) {
                float l = out->limit_db + (float)v;
                if (l >= 0.0f) cmd("%s limit off", ref);
                else cmd("%s limit %.0f", ref, (double)clampf(l, LIMIT_MIN_DB, -1.0f));
            } else if (id == P_SRC) {
                int16_t sigs[1 + N_BUS_CH + N_SRC + N_PAIRS];
                int n = signal_list(sigs), k = 0;
                for (int i = 0; i < n; i++) if (sigs[i] == out->src) k = i;
                k = (k + v) % n;
                if (k < 0) k += n;
                char name[16];
                mixer_signal_name(sigs[k], name, sizeof name);
                cmd("%s src %s", ref, name);
            }
        }
        break;
    case S_USB:
        if (id == U_REC) usb_rec = usb_rec + v < 0 ? 0 : (usb_rec + v > (int)USB_REC_MAX ? (int)USB_REC_MAX : usb_rec + v);
        if (id == U_PLAY) usb_play = usb_play + v < 0 ? 0 : (usb_play + v > (int)USB_PLAY_MAX ? (int)USB_PLAY_MAX : usb_play + v);
        if (id == U_BITS) usb_bits = usb_bits == 24 ? 16 : 24;
        break;
    case S_DISP:
        if (id == D_BRIGHT) {
            int b = settings.lcd_brightness + v * 5;
            cmd("display brightness %d", b < 5 ? 5 : (b > 100 ? 100 : b));
        } else if (id == D_DIM) {
            static const uint8_t steps[] = { 0, 1, 2, 5, 10, 30, 60 };
            int k = 0, n = (int)(sizeof steps / sizeof steps[0]);
            for (int i = 0; i < n; i++) if (steps[i] <= settings.lcd_dim_min) k = i;
            k += v;
            cmd("display dim %d", steps[k < 0 ? 0 : (k >= n ? n - 1 : k)]);
        }
        break;
    case S_HW:
        if (id == H_DACS) {
            int d = settings.dac_boards + v;
            cmd("hw dacs %d", d < 0 ? 0 : (d > (int)I2S_LANES ? (int)I2S_LANES : d));
        }
        break;
    default:
        break;
    }
}

static void action(int id) {
    char ref[16];
    switch (id) {
    case P_MUTE:
        if (F->kind == K_IN) cmd("in %d mute toggle", in_num(F->idx));
        else if (F->kind == K_BUS) cmd("bus %s mute toggle", mixer_bus_id(F->idx));
        else { out_ref(F->idx, ref, sizeof ref); cmd("%s mute toggle", ref); }
        break;
    case P_LINK: cmd("in %d link toggle", in_num(F->idx)); break;
    case P_CTR_BASS: cmd("centre %d bass toggle", in_num(F->idx)); break;
    case M_INPUTS: push(S_LIST, K_IN, 0); break;
    case M_BUSES: push(S_LIST, K_BUS, 0); break;
    case M_OUTPUTS: push(S_LIST, K_OUT, 0); break;
    case M_REC: push(S_LIST, K_REC, 0); break;
    case M_ROUTE: push(S_ROUTE, 0, 0); break;
    case M_USB:
        usb_rec = settings.usb_rec_ch;
        usb_play = settings.usb_play_ch;
        usb_bits = settings.usb_bytes * 8;
        push(S_USB, 0, 0);
        break;
    case M_HW: push(S_HW, 0, 0); break;
    case M_NET: push(S_NET, 0, 0); break;
    case M_DISP: push(S_DISP, 0, 0); break;
    case M_SAVE: {
        char reply[64];
        ui_host_exec("save", reply, sizeof reply);
        toast(strncmp(reply, "ok", 2) == 0 ? "Settings saved" : "Save failed");
        break;
    }
    case U_APPLY:
        if (!usb_config_valid((uint8_t)usb_rec, (uint8_t)usb_play, (uint8_t)(usb_bits / 8))) {
            toast("Too much for USB Full Speed");
        } else {
            cmd("usbcfg %d %d %d", usb_rec, usb_play, usb_bits);
            toast("USB reconnecting");
        }
        break;
    case H_SCAN: cmd("hw scan"); toast("ADC boards rescanned"); break;
    case N_WIFI: cmd("wifi %s", settings.wifi_enabled ? "off" : "on"); break;
    default: break;
    }
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
static int route_rows(int *items) { return list_items(K_IN, items); }

static void keep_visible(int visible) {
    if (F->sel < F->top) F->top = F->sel;
    if (F->sel >= F->top + visible) F->top = F->sel - visible + 1;
    if (F->top < 0) F->top = 0;
}

static int next_selectable(int from, int dir) {
    for (int i = from + dir; i >= 0 && i < nrows; i += dir)
        if (rows[i].t != R_INFO) return i;
    return from;
}

void ui_init(void) {
    sp = 0;
    stack[0] = (frame_t){ S_HOME, 0, 0, 0, 0 };
    editing = false;
}

static bool dimmed(uint32_t t) {
    return settings.lcd_dim_min && (t - last_input) > (uint32_t)settings.lcd_dim_min * 60000u;
}

uint8_t ui_backlight(uint32_t t) {
    uint8_t b = settings.lcd_brightness;
    if (dimmed(t) && b > LCD_BL_DIM_PCT) b = LCD_BL_DIM_PCT;
    return b;
}

void ui_event(ui_ev_t ev, int v, uint32_t t) {
    now = t;
    bool was_dim = dimmed(t);
    last_input = t;
    if (was_dim) return;     // the first touch only wakes the display
    if (ev == UI_LONG) ev = UI_BACK;
    int items[N_SRC + N_DST];

    switch (F->s) {
    case S_HOME:
        if (ev == UI_ROTATE) {
            float g = mixer.bus[0].gain_db <= GAIN_MIN_DB && v > 0 ? -60.0f
                                                                  : mixer.bus[0].gain_db + (float)v * step_mult();
            cmd("master %.1f", (double)clampf(g, GAIN_MIN_DB, BUS_GAIN_MAX_DB));
        } else if (ev == UI_PRESS) {
            push(S_MENU, 0, 0);
        } else if (ev == UI_BACK) {
            cmd("master %s", mixer.bus[0].mute ? "unmute" : "mute");
        }
        break;

    case S_LIST: {
        int n = list_items(F->kind, items);
        if (ev == UI_ROTATE && n) {
            F->sel += v;
            if (F->sel < 0) F->sel = 0;
            if (F->sel >= n) F->sel = n - 1;
            keep_visible(7);
        } else if (ev == UI_PRESS && n) {
            push(S_STRIP, F->kind, items[F->sel]);
        } else if (ev == UI_BACK) {
            pop();
        }
        break;
    }

    case S_ROUTE: {
        int n = route_rows(items);
        int cells = n * (int)N_BUSES;
        if (ev == UI_ROTATE && cells) {
            F->sel += v;
            if (F->sel < 0) F->sel = 0;
            if (F->sel >= cells) F->sel = cells - 1;
            keep_visible(7);
            int r = F->sel / (int)N_BUSES;
            if (r < F->top) F->top = r;
            if (r >= F->top + 7) F->top = r - 6;
        } else if (ev == UI_PRESS && cells) {
            int i = items[F->sel / (int)N_BUSES], b = F->sel % (int)N_BUSES;
            cmd("in %d send %s %s", in_num(i), mixer_bus_id(b), mixer.in[i].send_on[b] ? "off" : "on");
        } else if (ev == UI_BACK) {
            pop();
        }
        break;
    }

    default: {   // row screens
        build_rows();
        if (F->sel >= nrows) F->sel = nrows ? nrows - 1 : 0;
        if (nrows && rows[F->sel].t == R_INFO) F->sel = next_selectable(F->sel, 1);
        if (editing) {
            if (ev == UI_ROTATE) adjust(rows[F->sel].id, v);
            else editing = false;    // press or back ends editing
        } else if (ev == UI_ROTATE) {
            int dir = v > 0 ? 1 : -1;
            for (int k = 0; k < (v > 0 ? v : -v); k++) F->sel = next_selectable(F->sel, dir);
        } else if (ev == UI_PRESS && nrows) {
            row_t *r = &rows[F->sel];
            if (r->t == R_VALUE) editing = true;
            else if (r->t != R_INFO) action(r->id);
        } else if (ev == UI_BACK) {
            pop();
        }
        break;
    }
    }
    if (ev == UI_ROTATE) last_rotate = t;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
static float meter_frac(float db) {
    float f = (db + 60.0f) / 60.0f;
    return f < 0 ? 0 : (f > 1 ? 1 : f);
}

static uint16_t meter_col(float frac) {
    return frac > 54.0f / 60.0f ? C_MR : (frac > 42.0f / 60.0f ? C_MY : C_MG);
}

// Vertical meter: segments coloured by level band.
static void meter_v(int x, int y, int w, int h, float db, bool dim) {
    gfx_fill(x, y, w, h, C_MBG);
    int lit = (int)(meter_frac(db) * (float)h + 0.5f);
    for (int k = 0; k < lit; k += 3) {
        int seg = lit - k < 2 ? lit - k : 2;
        float f = (float)k / (float)h;
        gfx_fill(x, y + h - k - seg, w, seg, dim ? C_LINE : meter_col(f));
    }
}

static void meter_h(int x, int y, int w, int h, float db) {
    gfx_fill(x, y, w, h, C_MBG);
    int lit = (int)(meter_frac(db) * (float)w + 0.5f);
    for (int k = 0; k < lit; k += 3) {
        int seg = lit - k < 2 ? lit - k : 2;
        gfx_fill(x + k, y, seg, h, meter_col((float)k / (float)w));
    }
}

static void title_bar(const char *title) {
    ui_status_t st;
    ui_host_status(&st);
    gfx_fill(0, 0, GFX_W, 22, C_BAR);
    int x = GFX_W - 6;
    if (st.wireless) {
        const char *wifi_lbl = "WiFi";
        uint16_t wc = strcmp(st.wifi, "connected") == 0 ? C_OK : C_DIM;
        x = gfx_text_r(&font_sm, x, 16, wifi_lbl, wc) - gfx_text_w(&font_sm, wifi_lbl) - 10;
    }
    uint16_t uc = st.usb_streaming ? C_OK : (st.usb_mounted ? C_TEXT : C_DIM);
    x = gfx_text_r(&font_sm, x, 16, "USB", uc) - gfx_text_w(&font_sm, "USB") - 10;
    x = gfx_text_r(&font_sm, x, 16, "CLK", st.clock_ok ? C_OK : C_MUTE) - gfx_text_w(&font_sm, "CLK") - 10;
    gfx_text_fit(&font_md, 8, 17, title, x - 14, C_TEXT);
}

static void footer(const char *hint) {
    gfx_text(&font_sm, 8, FOOT_Y, hint, C_DIM);
}

static void draw_rows(int x, int w, const char *hint) {
    if (F->sel >= nrows) F->sel = nrows ? nrows - 1 : 0;
    if (nrows && rows[F->sel].t == R_INFO) F->sel = next_selectable(F->sel, 1);
    if (nrows && rows[F->sel].t == R_INFO) F->sel = next_selectable(F->sel, -1);
    int visible = (FOOT_Y - 14 - TOP) / ROW_H;
    keep_visible(visible);
    for (int k = 0; k < visible && F->top + k < nrows; k++) {
        int i = F->top + k;
        row_t *r = &rows[i];
        int y = TOP + k * ROW_H;
        bool sel = i == F->sel;
        if (sel && editing) gfx_fill(x, y, w, ROW_H - 2, C_ACC);
        else if (sel) gfx_fill(x, y, w, ROW_H - 2, C_SEL);
        uint16_t lc = sel && editing ? C_INK : (r->t == R_INFO ? C_DIM : C_TEXT);
        gfx_text_fit(&font_md, x + 8, y + 17, r->label, w / 2, lc);
        int xr = x + w - 8;
        if (r->t == R_LINK) xr = gfx_text_r(&font_md, xr, y + 17, ">", sel ? C_TEXT : C_DIM) - 18;
        uint16_t vc = sel && editing ? C_INK : r->vcol;
        if (sel && editing) {
            gfx_text_r(&font_md, xr, y + 17, ">", C_INK);
            xr -= 14;
        }
        int vw = gfx_text_w(&font_md, r->value);
        gfx_text_r(&font_md, xr, y + 17, r->value, vc);
        if (sel && editing) gfx_text(&font_md, xr - vw - 14, y + 17, "<", C_INK);
        if (F->s == S_HW && r->id == H_ADCS) {   // ADC presence boxes
            uint8_t m = hw_adc_mask();
            for (int n = 0; n < (int)I2S_LANES; n++) {
                int bx = x + w - 8 - (8 - n) * 15;
                if (m & (1u << n)) gfx_fill(bx, y + 6, 11, 11, C_OK);
                else gfx_rect(bx, y + 6, 11, 11, 1, C_DIM);
            }
        }
    }
    if (nrows > visible) {   // scroll indicator
        int th = (visible * (FOOT_Y - 14 - TOP)) / nrows;
        int ty = TOP + (F->top * (FOOT_Y - 14 - TOP)) / nrows;
        gfx_fill(GFX_W - 3, ty, 2, th, C_DIM);
    }
    footer(editing ? "Turn to change, press when done" : hint);
}

static void draw_home(void) {
    title_bar("Pico Mixer");
    const mix_bus_t *m = &mixer.bus[0];
    char db[16];
    gfx_text(&font_sm, 12, 44, "Main level", C_DIM);
    fmt_db(db, sizeof db, m->gain_db);
    int x = gfx_text(&font_lg, 10, 92, db, m->mute ? C_DIM : C_TEXT);
    gfx_text(&font_md, x + 6, 92, "dB", C_DIM);
    // Fader: -60..+12 dB
    float f = (m->gain_db + 60.0f) / 72.0f;
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    gfx_fill(12, 108, 190, 8, C_MBG);
    gfx_fill(12, 108, (int)(190 * f), 8, m->mute ? C_DIM : C_ACC);
    gfx_vline(12 + (int)(190 * 60.0f / 72.0f), 104, 16, C_TEXT);   // 0 dB mark
    gfx_text(&font_sm, 12, 134, "-60", C_DIM);
    gfx_text_c(&font_sm, 12 + (int)(190 * 60.0f / 72.0f), 134, "0", C_DIM);
    gfx_text_r(&font_sm, 202, 134, "+12", C_DIM);
    if (m->mute) {
        gfx_fill(12, 142, 74, 22, C_MUTE);
        gfx_text_c(&font_md, 49, 159, "MUTED", C_INK);
    }
    // Main L/R meters with scale
    int my = 32, mh = 132;
    meter_v(262, my, 16, mh, control_meter_db(1, 0), m->mute);
    meter_v(284, my, 16, mh, control_meter_db(1, 1), m->mute);
    static const int marks[] = { 0, -6, -12, -24, -48 };
    for (unsigned k = 0; k < sizeof marks / sizeof marks[0]; k++) {
        int yy = my + mh - (int)(meter_frac((float)marks[k]) * mh);
        char t[8];
        snprintf(t, sizeof t, "%d", marks[k]);
        gfx_text_r(&font_sm, 256, yy + 5, t, C_DIM);
        gfx_hline(258, yy, 3, C_DIM);
    }
    gfx_text_c(&font_sm, 270, 180, "L", C_DIM);
    gfx_text_c(&font_sm, 292, 180, "R", C_DIM);
    // Input activity strip
    gfx_hline(8, 188, GFX_W - 16, C_LINE);
    for (int i = 0; i < (int)N_HW_IN; i++) {
        int bx = 10 + i * 19;
        bool present = mixer_in_present[i];
        bool muted = mixer.in[i].mute;
        meter_v(bx, 194, 14, 26, present ? control_meter_db(0, i) : -90.0f, muted);
        char n[4];
        snprintf(n, sizeof n, "%d", i + 1);
        gfx_text_c(&font_sm, bx + 7, 236, n, present ? (muted ? C_MUTE : C_DIM) : C_LINE);
    }
}

static void draw_list(void) {
    static const char *titles[] = { "Inputs", "Mix buses", "Outputs", "USB record" };
    title_bar(titles[F->kind]);
    int items[N_SRC + N_DST];
    int n = list_items(F->kind, items);
    if (!n) {
        gfx_text(&font_md, 12, 60, F->kind == K_IN ? "No inputs fitted" : "No channels", C_DIM);
        footer("Back: K0 or hold the knob");
        return;
    }
    keep_visible(7);
    char db[16], buf[24];
    for (int k = 0; k < 7 && F->top + k < n; k++) {
        int i = F->top + k, ch = items[i];
        int y = TOP + k * 28;
        bool sel = i == F->sel;
        if (sel) gfx_fill(0, y, GFX_W, 26, C_SEL);
        const char *name;
        float gain, level;
        bool mute;
        if (F->kind == K_IN) {
            name = mixer.in[ch].name; gain = mixer.in[ch].gain_db; mute = mixer.in[ch].mute;
            level = control_meter_db(0, ch);
            snprintf(buf, sizeof buf, "%d", ch + 1);
        } else if (F->kind == K_BUS) {
            name = mixer.bus[ch].name; gain = mixer.bus[ch].gain_db; mute = mixer.bus[ch].mute;
            float l = control_meter_db(1, ch * 2), r = control_meter_db(1, ch * 2 + 1);
            level = l > r ? l : r;
            snprintf(buf, sizeof buf, "%s", ch == 0 ? "M" : (ch == 1 ? "A1" : (ch == 2 ? "A2" : "A3")));
        } else {
            name = mixer.out[ch].name; gain = mixer.out[ch].gain_db; mute = mixer.out[ch].mute;
            level = control_meter_db(2, ch);
            snprintf(buf, sizeof buf, "%d", ch < (int)N_HW_OUT ? ch + 1 : ch - (int)N_HW_OUT + 1);
        }
        gfx_text_r(&font_sm, 26, y + 18, buf, C_DIM);
        gfx_text_fit(&font_md, 34, y + 19, name, 100, C_TEXT);
        if (F->kind == K_OUT || F->kind == K_REC) {
            char src[24];
            signal_label(mixer.out[ch].src, src, sizeof src);
            gfx_text_fit(&font_sm, 34, y + 19 - 0, "", 0, C_DIM);
            gfx_text_fit(&font_sm, 140, y + 18, src, 60, C_DIM);
            meter_h(204, y + 10, 40, 6, level);
        } else {
            meter_h(140, y + 10, 104, 6, mute ? -90.0f : level);
        }
        fmt_db(db, sizeof db, gain);
        gfx_text_r(&font_md, 290, y + 19, db, mute ? C_DIM : C_TEXT);
        if (mute) {
            gfx_fill(296, y + 5, 18, 16, C_MUTE);
            gfx_text_c(&font_sm, 305, y + 18, "M", C_INK);
        }
    }
    if (n > 7) {
        int h = (7 * 196) / n, ty = TOP + (F->top * 196) / n;
        gfx_fill(GFX_W - 3, ty, 2, h, C_DIM);
    }
    footer("Turn: choose   Press: open   K0: back");
}

static void draw_strip(void) {
    char title[40];
    if (F->kind == K_IN) {
        const mix_input_t *in = &mixer.in[F->idx];
        int p = mixer_link_partner(F->idx);
        if (p >= 0 && in->link && mixer.in[p].link)
            snprintf(title, sizeof title, "%s  (%d+%d)", in->name, in_num(F->idx < p ? F->idx : p), in_num(F->idx < p ? p : F->idx));
        else
            snprintf(title, sizeof title, "%s  (input %d)", in->name, in_num(F->idx));
    } else if (F->kind == K_BUS) {
        snprintf(title, sizeof title, "%s bus", mixer.bus[F->idx].name);
    } else {
        snprintf(title, sizeof title, "%s", mixer.out[F->idx].name);
    }
    title_bar(title);
    // meters on the left
    if (F->kind == K_BUS) {
        meter_v(8, TOP + 4, 10, 196, control_meter_db(1, F->idx * 2), mixer.bus[F->idx].mute);
        meter_v(21, TOP + 4, 10, 196, control_meter_db(1, F->idx * 2 + 1), mixer.bus[F->idx].mute);
    } else {
        float db = F->kind == K_IN ? control_meter_db(0, F->idx) : control_meter_db(2, F->idx);
        meter_v(10, TOP + 4, 18, 196, db, false);
    }
    build_rows();
    draw_rows(38, GFX_W - 40, "Press: change   K0: back");
}

static void draw_route(void) {
    title_bar("Routing: inputs to buses");
    int items[N_SRC];
    int n = route_rows(items);
    const int x0 = 112, cw = 50;
    for (int b = 0; b < (int)N_BUSES; b++)
        gfx_text_c(&font_sm, x0 + b * cw + cw / 2, TOP + 14, mixer.bus[b].name, C_DIM);
    int sel_r = F->sel / (int)N_BUSES, sel_c = F->sel % (int)N_BUSES;
    if (sel_r < F->top) F->top = sel_r;
    if (sel_r >= F->top + 7) F->top = sel_r - 6;
    char db[16];
    for (int k = 0; k < 7 && F->top + k < n; k++) {
        int r = F->top + k, i = items[r];
        int y = TOP + 20 + k * 26;
        gfx_text_fit(&font_md, 8, y + 17, mixer.in[i].name, x0 - 14, r == sel_r ? C_TEXT : C_DIM);
        for (int b = 0; b < (int)N_BUSES; b++) {
            int cx = x0 + b * cw + 3;
            bool on = mixer.in[i].send_on[b];
            if (on) {
                gfx_fill(cx, y + 2, cw - 6, 20, C_SEL);
                fmt_db(db, sizeof db, mixer.in[i].send_db[b]);
                gfx_text_c(&font_sm, cx + (cw - 6) / 2, y + 17, db, C_TEXT);
            } else {
                gfx_text_c(&font_sm, cx + (cw - 6) / 2, y + 17, "-", C_LINE);
            }
            if (r == sel_r && b == sel_c) gfx_rect(cx - 2, y, cw - 2, 24, 2, C_ACC);
        }
    }
    footer("Turn: move   Press: on/off   K0: back");
}

static void draw_usb(void) {
    title_bar("USB audio");
    build_rows();
    draw_rows(0, GFX_W, "Press: change   K0: back");
    // Bandwidth bar
    int bytes = (int)(usb_config_bytes((uint8_t)usb_rec, (uint8_t)(usb_bits / 8)) +
                      usb_config_bytes((uint8_t)usb_play, (uint8_t)(usb_bits / 8)));
    bool ok = usb_config_valid((uint8_t)usb_rec, (uint8_t)usb_play, (uint8_t)(usb_bits / 8));
    int y = TOP + 4 * ROW_H + 14;
    char t[48];
    snprintf(t, sizeof t, "%d of %d bytes per ms", bytes, (int)USB_BUDGET_BYTES);
    gfx_text(&font_sm, 8, y + 12, t, C_DIM);
    gfx_text_r(&font_sm, GFX_W - 8, y + 12, ok ? "fits" : (usb_rec + usb_play == 0 ? "no channels" : "too much"),
               ok ? C_OK : C_MUTE);
    int w = GFX_W - 16;
    int fill = bytes * w / 1500;
    gfx_fill(8, y + 20, w, 10, C_MBG);
    gfx_fill(8, y + 20, fill > w ? w : fill, 10, ok ? C_ACC : C_MUTE);
    gfx_vline(8 + (int)USB_BUDGET_BYTES * w / 1500, y + 16, 18, C_TEXT);
}

static void draw_toast(void) {
    if (!toast_msg[0] || (int32_t)(now - toast_until) > 0) return;
    int w = gfx_text_w(&font_md, toast_msg) + 32;
    if (w > GFX_W - 20) w = GFX_W - 20;
    int x = (GFX_W - w) / 2;
    gfx_fill(x, 96, w, 40, C_BAR);
    gfx_rect(x, 96, w, 40, 1, C_ACC);
    gfx_text_fit(&font_md, x + 16, 122, toast_msg, w - 32, C_TEXT);
}

void ui_render(uint32_t t) {
    now = t;
    if (sp > 0 && !editing && (now - last_input) > IDLE_MS) sp = 0;
    gfx_noclip();
    gfx_fill(0, 0, GFX_W, GFX_H, C_BG);
    switch (F->s) {
    case S_HOME: draw_home(); break;
    case S_MENU:
        title_bar("Menu");
        build_rows();
        draw_rows(0, GFX_W, "Turn: choose   Press: open   K0: back");
        break;
    case S_LIST: draw_list(); break;
    case S_STRIP: draw_strip(); break;
    case S_ROUTE: draw_route(); break;
    case S_USB: draw_usb(); break;
    case S_HW:
        title_bar("Hardware");
        build_rows();
        draw_rows(0, GFX_W, "Press: change   K0: back");
        break;
    case S_DISP:
        title_bar("Display");
        build_rows();
        draw_rows(0, GFX_W, "Press: change   K0: back");
        break;
    case S_NET:
        title_bar("Network");
        build_rows();
        draw_rows(0, GFX_W, "Set name and password on the web page");
        break;
    }
    draw_toast();
}
