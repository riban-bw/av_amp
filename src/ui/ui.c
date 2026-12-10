#include "ui.h"
#include "gfx.h"
#include "fonts.h"
#include "mixer.h"
#include "settings.h"
#include "control.h"
#include "usb_audio.h"
#include "hw.h"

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
typedef enum { S_HOME, S_MENU, S_INPUTS, S_STRIP, S_OUT, S_TV, S_USB, S_HW, S_NET, S_DISP } scr_t;

typedef struct {
    scr_t s;
    int idx;     // input index for the input strip
    int sel;     // selected row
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

static void push(scr_t s, int idx) {
    if (sp + 1 >= (int)(sizeof stack / sizeof stack[0])) return;
    sp++;
    *F = (frame_t){ s, idx, 0, 0 };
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

// Short input label: "1".."4", "USB", "S/P".
static const char *in_tag(int i) {
    static const char *const tags[] = { "1", "2", "3", "4", "5", "6", "7", "8" };
    return i == (int)IN_USB ? "USB" : (i == (int)IN_SPDIF ? "S/P" : tags[i]);
}

// "44.1 kHz", "48 kHz"
static void fmt_khz(char *b, size_t n, uint32_t fs) {
    if (fs % 1000u) snprintf(b, n, "%lu.%lu kHz", (unsigned long)(fs / 1000u), (unsigned long)(fs % 1000u / 100u));
    else snprintf(b, n, "%lu kHz", (unsigned long)(fs / 1000u));
}

// Inputs shown in the list: present ADC inputs, USB while playback is enabled,
// and S/PDIF (always listed, so its gain can be set before a source is playing).
static int input_items(int *out) {
    int n = 0;
    for (int i = 0; i < (int)N_IN; i++) if (mixer_in_present[i] || i == (int)IN_SPDIF) out[n++] = i;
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
    char value[40];
    uint16_t vcol;
} row_t;

enum {   // row ids
    P_GAIN, P_MUTE, P_SIG,
    O_GAIN, O_MUTE, O_LIMIT, O_TRIM0, O_TRIM_LAST = O_TRIM0 + N_OUT - 1, O_DRC,
    M_INPUTS, M_OUTPUT, M_TV, M_USB, M_HW, M_NET, M_DISP, M_SAVE,
    T_SPDIF, T_FMT, T_CLOCK, T_USBFS, T_TV, T_ARC, T_SAM, T_CEC, T_ARCEN,
    D_BRIGHT, D_DIM,
    U_REC, U_PLAY, U_BITS, U_APPLY,
    H_CLOCK, H_ADCS, H_SCAN,
    N_STATE, N_SSID, N_IP, N_BLE, N_WIFI,
};

static row_t rows[12];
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

static void level_value(row_t *r, float db) {
    char b[16];
    fmt_db(b, sizeof b, db);
    snprintf(r->value, sizeof r->value, "%s dB", b);
}

static void build_strip_rows(void) {
    const mix_input_t *in = &mixer.in[F->idx];
    level_value(add(R_VALUE, P_GAIN, "Gain"), in->gain_db);
    onoff(add(R_TOGGLE, P_MUTE, "Mute"), in->mute, C_MUTE);
    if (F->idx == (int)IN_SPDIF) {
        ui_status_t st;
        ui_host_status(&st);
        row_t *r = add(R_INFO, P_SIG, "Signal");
        if (st.spdif_master) fmt_khz(r->value, sizeof r->value, st.fs);
        else snprintf(r->value, sizeof r->value, "%s", st.spdif_locked ? "locking" : "none");
        r->vcol = st.spdif_master ? C_OK : C_DIM;
    }
}

static void build_out_rows(void) {
    const mix_output_t *o = &mixer.out;
    level_value(add(R_VALUE, O_GAIN, "Level"), o->gain_db);
    onoff(add(R_TOGGLE, O_MUTE, "Mute"), o->mute, C_MUTE);
    row_t *r = add(R_VALUE, O_LIMIT, "Limit");
    if (o->limit_db >= 0.0f) {
        snprintf(r->value, sizeof r->value, "off");
        r->vcol = C_DIM;
    } else {
        snprintf(r->value, sizeof r->value, "%.0f dBFS", (double)o->limit_db);
        r->vcol = C_WARN;
    }
    for (int c = 0; c < (int)N_OUT; c++) {
        char lbl[24];
        snprintf(lbl, sizeof lbl, "Trim %s", mixer_out_labels[c]);
        r = add(R_VALUE, O_TRIM0 + c, lbl);
        snprintf(r->value, sizeof r->value, "%+.1f dB", (double)o->trim_db[c]);
        if (o->trim_db[c] == 0.0f) r->vcol = C_DIM;
    }
    onoff(add(R_TOGGLE, O_DRC, "Dolby compression"), mixer.ac3_drc, C_OK);
}

static int count_present_adc(void) {
    int n = 0;
    for (int i = 0; i < (int)N_ADC; i++) n += mixer_in_present[i];
    return n;
}

static void build_rows(void) {
    nrows = 0;
    ui_status_t st;
    switch (F->s) {
    case S_MENU: {
        ui_host_status(&st);
        row_t *r = add(R_LINK, M_INPUTS, "Inputs");
        snprintf(r->value, sizeof r->value, "%d + %s", count_present_adc(),
                 mixer_in_present[IN_USB] ? "USB, S/PDIF" : "S/PDIF");
        r = add(R_LINK, M_OUTPUT, "Output");
        char db[16];
        fmt_db(db, sizeof db, mixer.out.gain_db);
        snprintf(r->value, sizeof r->value, "%s dB%s", db, mixer.out.mute ? ", muted" : "");
        if (mixer.out.mute) r->vcol = C_MUTE;
        r = add(R_LINK, M_TV, "S/PDIF & TV");
        if (st.spdif_master && st.spdif_fmt[0] && strcmp(st.spdif_fmt, "PCM") != 0)
            snprintf(r->value, sizeof r->value, "%s", st.spdif_fmt);
        else if (st.spdif_master) fmt_khz(r->value, sizeof r->value, st.fs);
        else if (st.tv) snprintf(r->value, sizeof r->value, "TV connected");
        else snprintf(r->value, sizeof r->value, "no signal");
        if (st.spdif_master) r->vcol = C_OK;
        r = add(R_LINK, M_USB, "USB audio");
        snprintf(r->value, sizeof r->value, "%s%s%s, %d-bit", settings.usb_play_ch ? "play" : "",
                 settings.usb_play_ch && settings.usb_rec_ch ? " + " : "", settings.usb_rec_ch ? "rec" : "",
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
    case S_TV: {
        ui_host_status(&st);
        row_t *r = add(R_INFO, T_SPDIF, "S/PDIF in");
        if (st.spdif_master) fmt_khz(r->value, sizeof r->value, st.fs);
        else snprintf(r->value, sizeof r->value, "%s", st.spdif_locked ? "locking" : "no signal");
        r->vcol = st.spdif_master ? C_OK : C_DIM;
        if (st.spdif_master) {
            r = add(R_INFO, T_FMT, "Format");
            snprintf(r->value, sizeof r->value, "%s", st.spdif_fmt);
            r->vcol = strcmp(st.spdif_fmt, "unsupported") == 0 ? C_WARN : C_TEXT;
        }
        r = add(R_INFO, T_CLOCK, "Clock master");
        snprintf(r->value, sizeof r->value, "%s", st.spdif_master ? "S/PDIF" : "internal 48 kHz");
        r = add(R_INFO, T_USBFS, "USB audio");
        snprintf(r->value, sizeof r->value, "%s",
                 st.usb_ok ? (st.usb_resampling ? "ok, resampled" : "ok") : "off (not 44.1/48 kHz)");
        r->vcol = st.usb_ok ? C_TEXT : C_WARN;
        r = add(R_INFO, T_TV, "TV (HDMI)");
        if (!settings.cec_enabled) snprintf(r->value, sizeof r->value, "%s", st.tv ? "connected" : "none");
        else if (st.tv) snprintf(r->value, sizeof r->value, "%s%s", st.tv_pa, st.cec_claimed ? "" : ", no CEC");
        else snprintf(r->value, sizeof r->value, "none");
        r->vcol = st.tv ? C_TEXT : C_DIM;
        r = add(R_INFO, T_ARC, "Audio return (ARC)");
        snprintf(r->value, sizeof r->value, "%s", st.arc ? "on" : (st.arc_refused ? "refused by TV" : "off"));
        r->vcol = st.arc ? C_OK : (st.arc_refused ? C_WARN : C_DIM);
        r = add(R_INFO, T_SAM, "TV speakers");
        snprintf(r->value, sizeof r->value, "%s", st.sam ? "off, TV remote here" : "on");
        r->vcol = st.sam ? C_OK : C_DIM;
        onoff(add(R_TOGGLE, T_CEC, "HDMI control (CEC)"), settings.cec_enabled, C_OK);
        if (settings.cec_enabled) onoff(add(R_TOGGLE, T_ARCEN, "Start ARC"), settings.cec_arc, C_OK);
        break;
    }
    case S_STRIP:
        build_strip_rows();
        break;
    case S_OUT:
        build_out_rows();
        break;
    case S_DISP: {
        row_t *r = add(R_VALUE, D_BRIGHT, "Brightness");
        snprintf(r->value, sizeof r->value, "%u %%", settings.lcd_brightness);
        r = add(R_VALUE, D_DIM, "Dim when idle");
        if (settings.lcd_dim_min == 0) snprintf(r->value, sizeof r->value, "never");
        else if (settings.lcd_dim_min < 60) snprintf(r->value, sizeof r->value, "after %u min", settings.lcd_dim_min);
        else snprintf(r->value, sizeof r->value, "after %u h", settings.lcd_dim_min / 60u);
        break;
    }
    case S_USB: {
        onoff(add(R_VALUE, U_PLAY, "Playback (input USB)"), usb_play != 0, C_OK);
        onoff(add(R_VALUE, U_REC, "Record (the mix)"), usb_rec != 0, C_OK);
        row_t *r = add(R_VALUE, U_BITS, "Sample size");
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
        row_t *r = add(R_INFO, H_CLOCK, "Clock (Pico)");
        snprintf(r->value, sizeof r->value, "%s", st.clock_ok ? "running" : "missing");
        r->vcol = st.clock_ok ? C_OK : C_MUTE;
        add(R_INFO, H_ADCS, "ADC boards");
        add(R_ACTION, H_SCAN, "Rescan ADC boards");
        break;
    }
    case S_NET: {
        ui_host_status(&st);
        row_t *r = add(R_INFO, N_STATE, "WiFi");
        snprintf(r->value, sizeof r->value, "%s", st.wifi);
        r->vcol = strcmp(st.wifi, "connected") == 0 ? C_OK : C_DIM;
        r = add(R_INFO, N_SSID, "Network");
        snprintf(r->value, sizeof r->value, "%s", settings.wifi_ssid[0] ? settings.wifi_ssid : "not set");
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
    switch (F->s) {
    case S_STRIP: {
        const mix_input_t *in = &mixer.in[F->idx];
        int n = F->idx + 1;
        if (id == P_GAIN) {
            float g = in->gain_db <= GAIN_MIN_DB && st > 0 ? -60.0f : in->gain_db + st;
            cmd("in %d gain %.1f", n, (double)clampf(g, GAIN_MIN_DB, IN_GAIN_MAX_DB));
        }
        break;
    }
    case S_OUT: {
        const mix_output_t *o = &mixer.out;
        if (id == O_GAIN) {
            float g = o->gain_db <= GAIN_MIN_DB && st > 0 ? -60.0f : o->gain_db + st;
            cmd("out gain %.1f", (double)clampf(g, GAIN_MIN_DB, OUT_GAIN_MAX_DB));
        } else if (id == O_LIMIT) {
            float l = (o->limit_db >= 0.0f ? 0.0f : o->limit_db) + (float)v;
            if (l >= 0.0f) cmd("out limit off");
            else cmd("out limit %.0f", (double)clampf(l, LIMIT_MIN_DB, -1.0f));
        } else if (id >= O_TRIM0 && id <= O_TRIM_LAST) {
            int c = id - O_TRIM0;
            cmd("out trim %s %.1f", mixer_out_names[c],
                (double)clampf(o->trim_db[c] + 0.5f * (float)v, TRIM_MIN_DB, TRIM_MAX_DB));
        }
        break;
    }
    case S_USB:
        if (id == U_REC) usb_rec = usb_rec ? 0 : 2;
        if (id == U_PLAY) usb_play = usb_play ? 0 : 2;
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
    default:
        break;
    }
}

static void action(int id) {
    switch (id) {
    case P_MUTE: cmd("in %d mute toggle", F->idx + 1); break;
    case O_MUTE: cmd("out mute toggle"); break;
    case O_DRC: cmd("ac3 drc %s", mixer.ac3_drc ? "off" : "on"); break;
    case M_INPUTS: push(S_INPUTS, 0); break;
    case M_TV: push(S_TV, 0); break;
    case T_CEC: cmd("hdmi cec %s", settings.cec_enabled ? "off" : "on"); break;
    case T_ARCEN: cmd("hdmi arc %s", settings.cec_arc ? "off" : "on"); break;
    case M_OUTPUT: push(S_OUT, 0); break;
    case M_USB:
        usb_rec = settings.usb_rec_ch;
        usb_play = settings.usb_play_ch;
        usb_bits = settings.usb_bytes * 8;
        push(S_USB, 0);
        break;
    case M_HW: push(S_HW, 0); break;
    case M_NET: push(S_NET, 0); break;
    case M_DISP: push(S_DISP, 0); break;
    case M_SAVE: {
        char reply[64];
        ui_host_exec("save", reply, sizeof reply);
        toast(strncmp(reply, "ok", 2) == 0 ? "Settings saved" : "Save failed");
        break;
    }
    case U_APPLY:
        if (!usb_config_valid((uint8_t)usb_rec, (uint8_t)usb_play, (uint8_t)(usb_bits / 8))) {
            toast("Turn on playback or record");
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
    stack[0] = (frame_t){ S_HOME, 0, 0, 0 };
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
    int items[N_IN];

    switch (F->s) {
    case S_HOME:
        if (ev == UI_ROTATE) {
            float g = mixer.out.gain_db <= GAIN_MIN_DB && v > 0 ? -60.0f
                                                                : mixer.out.gain_db + (float)v * step_mult();
            cmd("master %.1f", (double)clampf(g, GAIN_MIN_DB, OUT_GAIN_MAX_DB));
        } else if (ev == UI_PRESS) {
            push(S_MENU, 0);
        } else if (ev == UI_BACK) {
            cmd("master %s", mixer.out.mute ? "unmute" : "mute");
        }
        break;

    case S_INPUTS: {
        int n = input_items(items);
        if (ev == UI_ROTATE && n) {
            F->sel += v;
            if (F->sel < 0) F->sel = 0;
            if (F->sel >= n) F->sel = n - 1;
        } else if (ev == UI_PRESS && n) {
            push(S_STRIP, items[F->sel]);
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

static void meter_h(int x, int y, int w, int h, float db, bool dim) {
    gfx_fill(x, y, w, h, C_MBG);
    int lit = (int)(meter_frac(db) * (float)w + 0.5f);
    for (int k = 0; k < lit; k += 3) {
        int seg = lit - k < 2 ? lit - k : 2;
        gfx_fill(x + k, y, seg, h, dim ? C_LINE : meter_col((float)k / (float)w));
    }
}

// A stereo pair of vertical meters. kind 0 = input idx, 1 = output pair idx.
static void meter_pair_v(int x, int y, int w, int h, int gap, int kind, int idx, bool dim) {
    meter_v(x, y, w, h, control_meter_db(kind, idx, 0), dim);
    meter_v(x + w + gap, y, w, h, control_meter_db(kind, idx, 1), dim);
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
    if (st.spdif_master) {
        x = gfx_text_r(&font_sm, x, 16, "S/P", C_OK) - gfx_text_w(&font_sm, "S/P") - 10;
    }
    if (st.tv) {
        uint16_t tc = st.sam ? C_OK : C_TEXT;
        x = gfx_text_r(&font_sm, x, 16, "TV", tc) - gfx_text_w(&font_sm, "TV") - 10;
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
        gfx_text_fit(&font_md, x + 8, y + 17, r->label, w / 2 + 20, lc);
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
            for (int n = 0; n < (int)N_ADC; n++) {
                int bx = x + w - 8 - ((int)N_ADC - n) * 17;
                if (m & (1u << n)) gfx_fill(bx, y + 6, 13, 11, C_OK);
                else gfx_rect(bx, y + 6, 13, 11, 1, C_DIM);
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
    const mix_output_t *m = &mixer.out;
    char db[16];
    gfx_text(&font_sm, 12, 44, "Master level", C_DIM);
    fmt_db(db, sizeof db, m->gain_db);
    int x = gfx_text(&font_lg, 10, 92, db, m->mute ? C_DIM : C_TEXT);
    gfx_text(&font_md, x + 6, 92, "dB", C_DIM);
    // Fader: -60..+12 dB
    float f = (m->gain_db + 60.0f) / 72.0f;
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    int zero_x = 12 + (int)(190 * 60.0f / 72.0f);
    gfx_fill(12, 108, 190, 8, C_MBG);
    gfx_fill(12, 108, (int)(190 * f), 8, m->mute ? C_DIM : C_ACC);
    gfx_vline(zero_x, 104, 16, C_TEXT);   // 0 dB mark
    gfx_text(&font_sm, 12, 134, "-60", C_DIM);
    gfx_text_c(&font_sm, zero_x, 134, "0", C_DIM);
    gfx_text_r(&font_sm, 202, 134, "+12", C_DIM);
    if (m->mute) {
        gfx_fill(12, 142, 74, 22, C_MUTE);
        gfx_text_c(&font_md, 49, 159, "MUTED", C_INK);
    }
    // Output meters with scale: front, centre/LFE, surround pairs
    int my = 32, mh = 132;
    for (int p = 0; p < (int)N_DAC; p++) meter_pair_v(262 + p * 18, my, 7, mh, 2, 1, p, m->mute);
    static const int marks[] = { 0, -6, -12, -24, -48 };
    for (unsigned k = 0; k < sizeof marks / sizeof marks[0]; k++) {
        int yy = my + mh - (int)(meter_frac((float)marks[k]) * mh);
        char t[8];
        snprintf(t, sizeof t, "%d", marks[k]);
        gfx_text_r(&font_sm, 256, yy + 5, t, C_DIM);
        gfx_hline(258, yy, 3, C_DIM);
    }
    gfx_text_c(&font_sm, 270, 180, "F", C_DIM);
    gfx_text_c(&font_sm, 288, 180, "C", C_DIM);
    gfx_text_c(&font_sm, 306, 180, "S", C_DIM);
    // Input activity strip: a stereo pair per input
    gfx_hline(8, 188, GFX_W - 16, C_LINE);
    for (int i = 0; i < (int)N_IN; i++) {
        // Six pairs across the screen, each labelled underneath (red when muted).
        int bx = 18 + i * 52;
        bool present = mixer_in_present[i];
        bool muted = mixer.in[i].mute;
        if (present) {
            meter_pair_v(bx, 193, 9, 28, 3, 0, i, muted);
        } else {
            meter_v(bx, 193, 9, 28, -90.0f, true);
            meter_v(bx + 12, 193, 9, 28, -90.0f, true);
        }
        uint16_t lc = present ? (muted ? C_MUTE : C_TEXT) : C_LINE;
        gfx_text_c(&font_sm, bx + 10, 236, in_tag(i), lc);
    }
}

static void draw_inputs(void) {
    title_bar("Inputs");
    int items[N_IN];
    int n = input_items(items);
    if (!n) {
        gfx_text(&font_md, 12, 60, "No inputs fitted", C_DIM);
        footer("Back: K0 or hold the knob");
        return;
    }
    char db[16];
    int pitch = n > 5 ? 33 : 36;
    for (int k = 0; k < n; k++) {
        int ch = items[k];
        const mix_input_t *in = &mixer.in[ch];
        int y = TOP + 2 + k * pitch;
        bool sel = k == F->sel;
        bool live = mixer_in_present[ch];
        if (sel) gfx_fill(0, y, GFX_W, pitch - 2, C_SEL);
        gfx_text_r(&font_sm, 30, y + 22, in_tag(ch), C_DIM);
        gfx_text_fit(&font_md, 38, y + 23, in->name, 90, live ? C_TEXT : C_DIM);
        meter_h(134, y + 10, 104, 5, control_meter_db(0, ch, 0), in->mute);
        meter_h(134, y + 18, 104, 5, control_meter_db(0, ch, 1), in->mute);
        fmt_db(db, sizeof db, in->gain_db);
        gfx_text_r(&font_md, 290, y + 23, db, in->mute ? C_DIM : C_TEXT);
        if (in->mute) {
            gfx_fill(296, y + 9, 18, 16, C_MUTE);
            gfx_text_c(&font_sm, 305, y + 22, "M", C_INK);
        }
    }
    footer("Turn: choose   Press: open   K0: back");
}

static void draw_strip(void) {
    char title[48];
    const mix_input_t *in = &mixer.in[F->idx];
    snprintf(title, sizeof title, "%.16s  (input %d)", in->name, F->idx + 1);
    title_bar(title);
    meter_pair_v(8, TOP + 4, 10, 184, 3, 0, F->idx, in->mute);
    build_rows();
    draw_rows(38, GFX_W - 40, "Press: change   K0: back");
}

static void draw_out(void) {
    title_bar("Output (5.1)");
    for (int c = 0; c < (int)N_OUT; c++)   // FL FR C LFE SL SR
        meter_v(2 + c * 6, TOP + 4, 4, 184, control_meter_db(1, c / 2, c & 1), mixer.out.mute);
    build_rows();
    draw_rows(38, GFX_W - 40, "Press: change   K0: back");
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

static void row_screen(const char *title, const char *hint) {
    title_bar(title);
    build_rows();
    draw_rows(0, GFX_W, hint);
}

void ui_render(uint32_t t) {
    now = t;
    if (sp > 0 && !editing && (now - last_input) > IDLE_MS) sp = 0;
    gfx_noclip();
    gfx_fill(0, 0, GFX_W, GFX_H, C_BG);
    switch (F->s) {
    case S_HOME: draw_home(); break;
    case S_MENU: row_screen("Menu", "Turn: choose   Press: open   K0: back"); break;
    case S_INPUTS: draw_inputs(); break;
    case S_STRIP: draw_strip(); break;
    case S_OUT: draw_out(); break;
    case S_TV: row_screen("S/PDIF & TV", "Press: change   K0: back"); break;
    case S_USB: row_screen("USB audio (stereo)", "Press: change   K0: back"); break;
    case S_HW: row_screen("Hardware", "Press: change   K0: back"); break;
    case S_DISP: row_screen("Display", "Press: change   K0: back"); break;
    case S_NET: row_screen("Network", "Set name and password on the web page"); break;
    }
    draw_toast();
}
