// WebAssembly host for the front-panel emulator.
//
// Compiles the firmware's real ui.c, gfx.c, fonts.c, mixer.c and control.c,
// with stand-ins for flash settings, USB, WiFi, BLE and the I2S hardware, and
// a simulated audio engine that turns test signals into meter levels using the
// same engine_params the real core-1 engine consumes.
// Build: python3 tools/make_emulator.py

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "math.h"

#include "board_config.h"
#include "audio_engine.h"
#include "mixer.h"
#include "settings.h"
#include "control.h"
#include "hw.h"
#include "usb_audio.h"
#include "net.h"
#include "ble.h"
#include "i2s.h"
#include "ir_nec.h"
#include "ui/ui.h"
#include "ui/gfx.h"
#include "pico/stdlib.h"
#include "hardware/watchdog.h"

#define EXPORT(name) __attribute__((export_name(name)))
#define IMPORT(name) __attribute__((import_module("env"), import_name(name)))

IMPORT("js_log") void js_log(const char *s, int len);
IMPORT("js_random") float js_random(void);

// ===========================================================================
// libc
// ===========================================================================
void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--) *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *a = d;
    const uint8_t *b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, size_t n) {
    uint8_t *a = d;
    while (n--) *a++ = (uint8_t)c;
    return d;
}
int memcmp(const void *x, const void *y, size_t n) {
    const uint8_t *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    }
    return 0;
}
char *strchr(const char *s, int c) {
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return NULL;
    }
}
int abs(int v) { return v < 0 ? -v : v; }

long strtol(const char *s, char **end, int base) {
    (void)base;   // base 10 only
    const char *p = s;
    while (*p == ' ') p++;
    bool neg = false;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    const char *digits = p;
    long v = 0;
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    if (p == digits) p = s;
    if (end) *end = (char *)p;
    return neg ? -v : v;
}
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }

float strtof(const char *s, char **end) {
    const char *p = s;
    while (*p == ' ') p++;
    bool neg = false;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    const char *start = p;
    double v = 0, scale = 1;
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); scale *= 10; }
    }
    if (p == start || (p == start + 1 && *start == '.')) p = s;
    if (end) *end = (char *)p;
    return (float)((neg ? -v : v) / scale);
}

typedef struct { char *b; size_t cap, n; } out_t;
static void putc_(out_t *o, char c) { if (o->n + 1 < o->cap) o->b[o->n] = c; o->n++; }
static void pad(out_t *o, int count, char c) { while (count-- > 0) putc_(o, c); }

static void emit(out_t *o, const char *s, int len, int width, bool left, char padc, bool neg_num) {
    int total = len + (neg_num ? 1 : 0);
    if (neg_num && padc == '0') { putc_(o, '-'); neg_num = false; }
    if (!left) pad(o, width - total, padc);
    if (neg_num) putc_(o, '-');
    for (int i = 0; i < len; i++) putc_(o, s[i]);
    if (left) pad(o, width - total, ' ');
}

int vsnprintf(char *buf, size_t cap, const char *f, va_list ap) {
    out_t o = { buf, cap, 0 };
    for (; *f; f++) {
        if (*f != '%') { putc_(&o, *f); continue; }
        f++;
        bool left = false;
        char padc = ' ';
        for (;; f++) {
            if (*f == '-') left = true;
            else if (*f == '0') padc = '0';
            else if (*f == '+' || *f == ' ' || *f == '#') {}
            else break;
        }
        int width = 0, prec = -1;
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == '.') { f++; prec = 0; while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0'); }
        int lng = 0;
        while (*f == 'l' || *f == 'z' || *f == 'h') { if (*f != 'h') lng++; f++; }
        char tmp[48];
        int n = 0;
        switch (*f) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : (lng ? va_arg(ap, long) : va_arg(ap, int));
            bool neg = v < 0;
            unsigned long long u = neg ? -(unsigned long long)v : (unsigned long long)v;
            do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
            char r[48];
            for (int i = 0; i < n; i++) r[i] = tmp[n - 1 - i];
            emit(&o, r, n, width, left, padc, neg);
            break;
        }
        case 'u': case 'x': case 'X': {
            unsigned long long u = lng >= 2 ? va_arg(ap, unsigned long long)
                                            : (lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned));
            unsigned base = *f == 'u' ? 10 : 16;
            const char *dig = *f == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            do { tmp[n++] = dig[u % base]; u /= base; } while (u);
            char r[48];
            for (int i = 0; i < n; i++) r[i] = tmp[n - 1 - i];
            emit(&o, r, n, width, left, padc, false);
            break;
        }
        case 'f': {
            double v = va_arg(ap, double);
            if (prec < 0) prec = 6;
            bool neg = v < 0;
            if (neg) v = -v;
            double scale = 1;
            for (int i = 0; i < prec; i++) scale *= 10;
            unsigned long long whole = (unsigned long long)(v * scale + 0.5);
            unsigned long long ip = whole / (unsigned long long)scale, fp = whole % (unsigned long long)scale;
            if (neg && whole == 0) neg = false;
            char r[48];
            int k = 0;
            do { tmp[n++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
            for (int i = 0; i < n; i++) r[k++] = tmp[n - 1 - i];
            if (prec) {
                r[k++] = '.';
                for (int i = prec - 1; i >= 0; i--) { r[k + i] = (char)('0' + fp % 10); fp /= 10; }
                k += prec;
            }
            emit(&o, r, k, width, left, padc, neg);
            break;
        }
        case 'c': tmp[0] = (char)va_arg(ap, int); emit(&o, tmp, 1, width, left, ' ', false); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = (int)strlen(s);
            if (prec >= 0 && len > prec) len = prec;
            emit(&o, s, len, width, left, ' ', false);
            break;
        }
        case '%': putc_(&o, '%'); break;
        default: putc_(&o, '%'); if (*f) putc_(&o, *f); else f--; break;
        }
    }
    if (cap) buf[o.n < cap ? o.n : cap - 1] = 0;
    return (int)o.n;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    js_log(buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
    return n;
}

// ===========================================================================
// Firmware stand-ins
// ===========================================================================
static uint64_t now_us;
absolute_time_t get_absolute_time(void) { return now_us; }

volatile engine_params_t engine_params;
volatile engine_meters_t engine_meters;
volatile engine_stats_t engine_stats;

settings_t settings;
static uint8_t adc_mask = 0x0F;     // emulated: four ADC boards fitted
static bool wireless = true;
static bool clock_ok = true, usb_mounted = true, usb_streaming = true, wifi_on = true, ble_on = false;
static usb_audio_status_t usb_st;

void settings_defaults(void) {
    mixer_defaults(&mixer);
    memset(&settings, 0, sizeof settings);
    snprintf(settings.wifi_ssid, sizeof settings.wifi_ssid, "%s", "studio");
    settings.wifi_enabled = true;
    settings.usb_rec_ch = USB_DEFAULT_REC;
    settings.usb_play_ch = USB_DEFAULT_PLAY;
    settings.usb_bytes = USB_DEFAULT_BYTES;
    settings.dac_boards = 4;
    settings.lcd_brightness = 80;
    settings.lcd_dim_min = 5;
}
void settings_mark_dirty(void) {}
bool settings_save_now(void) { return true; }

void hw_refresh_presence(void) {
    for (uint32_t i = 0; i < N_HW_IN; i++) mixer_in_present[i] = (adc_mask >> (i / 2)) & 1u;
    for (uint32_t c = 0; c < USB_PLAY_MAX; c++) mixer_in_present[N_HW_IN + c] = c < settings.usb_play_ch;
    uint32_t dacs = settings.dac_boards > I2S_LANES ? I2S_LANES : settings.dac_boards;
    for (uint32_t o = 0; o < N_HW_OUT; o++) mixer_out_present[o] = (o / 2) < dacs;
    for (uint32_t c = 0; c < USB_REC_MAX; c++) mixer_out_present[N_HW_OUT + c] = c < settings.usb_rec_ch;
}
void hw_detect_adcs(void) { hw_refresh_presence(); }
uint8_t hw_adc_mask(void) { return adc_mask; }
bool hw_adc_scan_valid(void) { return clock_ok; }
bool i2s_clock_present(void) { return clock_ok; }

const usb_audio_status_t *usb_audio_status(void) {
    usb_st.mounted = usb_mounted;
    usb_st.play_streaming = usb_st.rec_streaming = usb_mounted && usb_streaming;
    return &usb_st;
}
// Same formula as TUD_AUDIO_EP_SIZE at Full Speed: (fs/1000 + 1) samples per packet.
uint32_t usb_config_bytes(uint8_t ch, uint8_t bytes) {
    return (uint32_t)((AUDIO_FS + 999u) / 1000u + 1u) * bytes * ch;
}
bool usb_config_valid(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes) {
    if (bytes != 2 && bytes != 3) return false;
    if (rec_ch > USB_REC_MAX || play_ch > USB_PLAY_MAX || (rec_ch == 0 && play_ch == 0)) return false;
    uint32_t in = usb_config_bytes(rec_ch, bytes), out = usb_config_bytes(play_ch, bytes);
    return in <= USB_EP_MAX_BYTES && out <= USB_EP_MAX_BYTES && in + out <= USB_BUDGET_BYTES;
}
bool usb_audio_reconfigure(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes, char *err, size_t cap) {
    if (!usb_config_valid(rec_ch, play_ch, bytes)) {
        snprintf(err, cap, "too much bandwidth for USB Full Speed");
        return false;
    }
    settings.usb_rec_ch = rec_ch;
    settings.usb_play_ch = play_ch;
    settings.usb_bytes = bytes;
    hw_refresh_presence();
    mixer_apply();
    return true;
}

void net_apply_settings(void) {}
const char *net_state_str(void) {
    if (!wireless) return "absent";
    return !settings.wifi_enabled ? "off" : (wifi_on ? "connected" : "connecting");
}
void net_ip_str(char *buf, size_t cap) {
    snprintf(buf, cap, "%s", wireless && settings.wifi_enabled && wifi_on ? "192.168.1.40" : "-");
}
bool ble_connected(void) { return wireless && ble_on; }
bool net_present(void) { return wireless; }

const char *ir_action_name(ir_action_t a) { (void)a; return "action"; }
ir_action_t ir_action_parse(const char *s) { (void)s; return IR_ACT_NONE; }
void ir_learn(ir_action_t a) { (void)a; }
void ir_map_defaults(ir_map_t *m) { m->count = 0; }
uint32_t ir_last_code(void) { return 0; }
void watchdog_reboot(uint32_t pc, uint32_t sp, uint32_t ms) { (void)pc; (void)sp; (void)ms; }

void ui_host_exec(const char *cmd, char *reply, size_t cap) {
    control_exec(cmd, reply, cap);
    printf("> %s\n%s", cmd, reply);
}

void ui_host_status(ui_status_t *st) {
    const usb_audio_status_t *u = usb_audio_status();
    st->clock_ok = clock_ok;
    st->usb_mounted = u->mounted;
    st->usb_streaming = u->play_streaming;
    st->wireless = wireless;
    st->ble = wireless && ble_on;
    st->wifi = net_state_str();
    net_ip_str(st->ip, sizeof st->ip);
}

// ===========================================================================
// Simulated audio: each input carries a programme-like level; the meters see
// the result of the current engine_params exactly as core 1 would apply them.
// ===========================================================================
static float sig_level[N_SRC];      // current raw peak, linear
static float sig_target[N_SRC];
static bool signals_on = true;

static void simulate_audio(void) {
    float src[N_SRC], bus[N_BUS_CH] = { 0 };
    for (int i = 0; i < (int)N_SRC; i++) {
        if (js_random() < 0.08f) {   // new phrase level, -30 .. -4 dBFS
            float db = -30.0f + 26.0f * js_random() - (float)(i % 5) * 2.0f;
            sig_target[i] = powf(10.0f, db / 20.0f);
        }
        float wob = 0.7f + 0.3f * js_random();
        sig_level[i] += (sig_target[i] - sig_level[i]) * 0.3f;
        float raw = (signals_on && mixer_in_present[i]) ? sig_level[i] * wob : 0.0f;
        if (!clock_ok && i < (int)N_HW_IN) raw = 0.0f;
        src[i] = raw * engine_params.in_gain[i];
    }
    for (int k = 0; k < (int)N_BUS_CH; k++) {
        float e = 0.0f;    // uncorrelated sources: powers add
        for (int i = 0; i < (int)N_SRC; i++) {
            float v = src[i] * engine_params.send[i][k];
            e += v * v;
        }
        bus[k] = e > 0 ? powf(e, 0.5f) : 0.0f;
    }
    for (int i = 0; i < (int)N_SRC; i++) engine_meters.src[i] = src[i];
    for (int k = 0; k < (int)N_BUS_CH; k++) engine_meters.bus[k] = bus[k];
    float ctr[N_PAIRS];
    for (int p = 0; p < (int)N_PAIRS; p++) {
        // Roughly: a sum is the pair's average; extraction keeps about half of typical music.
        int m = engine_params.ctr_mode[p];
        float avg = 0.5f * (src[2 * p] + src[2 * p + 1]);
        ctr[p] = m == CTR_OFF ? 0.0f : (m == CTR_SUM ? avg : 0.5f * avg);
        engine_meters.ctr[p] = ctr[p];
    }
    for (int o = 0; o < (int)N_DST; o++) {
        int16_t s = engine_params.out_src[o];
        float v = s < 0 ? 0.0f : (s < (int)N_SRC ? src[s] : (s >= SIG_CTR(0) ? ctr[s - SIG_CTR(0)] : bus[s - N_SRC]));
        if (!mixer_out_present[o]) v = 0.0f;
        v *= engine_params.out_gain[o];
        float c = engine_params.out_ceil[o];
        if (c > 0.0f && v > c) v = c;
        engine_meters.dst[o] = v;
    }
}

// ===========================================================================
// Exports
// ===========================================================================
static char io_buf[512];
static char reply_buf[12288];

EXPORT("emu_fb") uint16_t *emu_fb(void) { return gfx_fb; }
EXPORT("emu_io") char *emu_io(void) { return io_buf; }
EXPORT("emu_reply") char *emu_reply(void) { return reply_buf; }

EXPORT("emu_init") void emu_init(void) {
    settings_defaults();
    hw_refresh_presence();
    control_init();
    for (int i = 0; i < (int)N_SRC; i++) sig_target[i] = 0.1f;
    ui_init();
}

// Advance time and redraw. Call once per animation frame.
EXPORT("emu_frame") void emu_frame(uint32_t ms) {
    uint64_t t = (uint64_t)ms * 1000u;
    while (now_us + 50000u <= t) {   // engine meters update every 50 ms
        now_us += 50000u;
        simulate_audio();
        control_task();
    }
    if (t > now_us) now_us = t;
    ui_render(ms);
}

EXPORT("emu_event") void emu_event(int ev, int value, uint32_t ms) {
    ui_event((ui_ev_t)ev, value, ms);
}

// Run the command line in io_buf; the reply is left in reply_buf.
EXPORT("emu_backlight") int emu_backlight(uint32_t ms) { return ui_backlight(ms); }

EXPORT("emu_exec") int emu_exec(void) {
    control_exec(io_buf, reply_buf, sizeof reply_buf);
    return (int)strlen(reply_buf);
}

// Simulated hardware: 0 adc mask, 1 clock, 2 usb mounted, 3 usb streaming,
// 4 wifi link, 5 bluetooth, 6 test signals, 7 board is a Pico 2 W.
EXPORT("emu_set") void emu_set(int what, int v) {
    switch (what) {
    case 0: adc_mask = (uint8_t)v; hw_refresh_presence(); mixer_apply(); break;
    case 1: clock_ok = v; break;
    case 2: usb_mounted = v; break;
    case 3: usb_streaming = v; break;
    case 4: wifi_on = v; break;
    case 5: ble_on = v; break;
    case 6: signals_on = v; break;
    case 7: wireless = v; break;
    }
}

EXPORT("emu_get") int emu_get(int what) {
    switch (what) {
    case 0: return adc_mask;
    case 1: return clock_ok;
    case 2: return usb_mounted;
    case 3: return usb_streaming;
    case 4: return wifi_on;
    case 5: return ble_on;
    case 6: return signals_on;
    case 7: return wireless;
    }
    return 0;
}
