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
#include "hdmi.h"
#include "spdif.h"
#include "cec.h"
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
volatile engine_ac3_t engine_ac3;
volatile bool engine_pl_active;

settings_t settings;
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
    settings.lcd_brightness = 80;
    settings.lcd_dim_min = 5;
    settings.lcd_blank_min = 0;
    settings.lcd_silent_min = 10;
    settings.lcd_meters = true;
    settings.cec_enabled = true;
    settings.cec_arc = true;
}
void settings_mark_dirty(void) {}
bool settings_save_now(void) { return true; }

void hw_refresh_presence(void) {
    for (uint32_t i = 0; i < N_LINE; i++) mixer_in_present[IN_LINE0 + i] = true;
    mixer_in_present[IN_USB] = settings.usb_play_ch != 0;
}

// Simulated TV input: a signal on ARC and/or optical at a rate, resampled to
// the mixer's 48 kHz, or the analogue input (ADC 1), chosen as spdif.c does
// (tv_choose; a digital input plays at once here, without measuring it first).
static bool spdif_arc = true, spdif_opt, spdif_ac3;
static bool tv_analog_ds;   // the TV's analogue sound is Dolby Surround encoded (a matrix, so no mark to detect)
static uint32_t spdif_fs = 48000, usb_fs = 48000;
static uint32_t spdif_switches;
static int spdif_src = -1;
static tv_play_t tv_play;
static void spdif_sim(void) {
    tv_play = !clock_ok ? TV_PLAY_NONE
            : tv_choose((tv_src_t)mixer.tv_src, spdif_opt, spdif_arc, HAVE_TV_ANALOGUE);
    int src = tv_play == TV_PLAY_SPDIF ? (int)SP_OPT : tv_play == TV_PLAY_HDMI ? (int)SP_ARC : -1;
    if (src != spdif_src) spdif_switches++;
    spdif_src = src;
    engine_params.sp_src = (uint8_t)(src + 1);
    engine_params.tv_analog = tv_play == TV_PLAY_ANALOGUE;
    mixer_in_present[IN_TV] = tv_play != TV_PLAY_NONE;
    const uint32_t clock_fs = AUDIO_FS;     // the Pico is always the clock master
    engine_params.usb_mute = 0;
    usb_st.usb_fs = usb_fs;
    usb_st.clock_fs = clock_fs;
    usb_st.ok = true;
    usb_st.resampling = clock_fs != usb_fs;
    bool dd = spdif_ac3 && src >= 0 && spdif_fs <= 48000;
    engine_ac3.bitstream = dd;
    engine_ac3.data_type = dd ? 1 : 0;
    engine_ac3.play = dd ? AC3_PLAYING : AC3_IDLE;
    engine_ac3.acmod = 7;
    engine_ac3.lfeon = 1;
    engine_ac3.bitrate = 448;
    engine_ac3.fs = dd ? spdif_fs : 0;
    // Plausible loads for the Info screen: about 30 % mix and resampler, 38 % Dolby decoder.
    engine_stats.max_cycles = (uint32_t)(153600000ull * BLOCK_FRAMES / clock_fs * 30 / 100);
    if (dd) engine_ac3.max_cycles = (uint32_t)(153600000ull * 1536u / spdif_fs * 38 / 100);
    mixer_apply();
}
void spdif_status(spdif_status_t *s) {
    memset(s, 0, sizeof *s);
    s->src = spdif_src;
    s->signal[SP_ARC] = spdif_arc;
    s->signal[SP_OPT] = spdif_opt;
    s->state = spdif_src >= 0 ? SPDIF_ACTIVE : SPDIF_NONE;
    s->fs = spdif_src >= 0 ? spdif_fs : 0;
    s->ppm = spdif_src >= 0 ? 37.5f : 0.0f;
    s->switches = spdif_switches;
    s->play = tv_play;
}
const char *spdif_state_name(spdif_state_t s) {
    return s == SPDIF_ACTIVE ? "active" : (s == SPDIF_ACQUIRING ? "acquiring" : "none");
}
const char *spdif_src_name(int src) {
    return src == (int)SP_ARC ? "ARC" : (src == (int)SP_OPT ? "optical" : "none");
}

// Simulated HDMI: a TV that hands over its sound (system audio + ARC) when CEC is on.
static bool tv_on = true, tv_sam = true;
void hdmi_status(hdmi_status_t *h) {
    memset(h, 0, sizeof *h);
    bool cec = tv_on && settings.cec_enabled;
    h->cec_on = settings.cec_enabled;
    h->tv = tv_on;
    h->hpd = tv_on;
    h->pa = cec ? (settings.cec_pa ? settings.cec_pa : 0x1000) : CEC_PA_NONE;
    h->pa_from_edid = cec && !settings.cec_pa;
    h->la = cec ? CEC_LA_AUDIO : CEC_LA_UNREG;
    h->arc = cec && settings.cec_arc;
    h->sam = cec && tv_sam;
    h->tv_power = tv_on ? 0 : 0xFF;
}
void hdmi_apply_settings(void) {}
void hdmi_volume_changed(void) {}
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
    if ((rec_ch != 0 && rec_ch != 2) || (play_ch != 0 && play_ch != 2) || (rec_ch == 0 && play_ch == 0)) return false;
    uint32_t in = usb_config_bytes(rec_ch, bytes), out = usb_config_bytes(play_ch, bytes);
    return in <= USB_EP_MAX_BYTES && out <= USB_EP_MAX_BYTES && in + out <= USB_BUDGET_BYTES;
}
bool usb_audio_reconfigure(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes, char *err, size_t cap) {
    if (!usb_config_valid(rec_ch, play_ch, bytes)) {
        snprintf(err, cap, "channels: rec 0 or 2, play 0 or 2 (stereo), not both 0");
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
    spdif_status_t sp;
    spdif_status(&sp);
    st->spdif_signal = sp.src >= 0;
    st->spdif_on = sp.state == SPDIF_ACTIVE;
    st->spdif_src = spdif_src_name(sp.src);
    st->spdif_fs = sp.fs;
    st->fs = AUDIO_FS;
    st->usb_ok = u->ok;
    st->usb_resampling = u->resampling;
    control_spdif_desc(st->spdif_fmt, sizeof st->spdif_fmt);
    st->ac3 = strncmp(st->spdif_fmt, "Dolby", 5) != 0 ? 0 : (engine_ac3.play == AC3_PLAYING ? 2 : 1);
    st->prologic = engine_pl_active;
    st->tv_play = (uint8_t)sp.play;
    hdmi_status_t h;
    hdmi_status(&h);
    st->tv = h.tv;
    cec_pa_str(h.pa, st->tv_pa, sizeof st->tv_pa);
    st->cec_claimed = h.la == CEC_LA_AUDIO;
    st->arc = h.arc;
    st->arc_refused = h.arc_refused;
    st->sam = h.sam;
}

// ===========================================================================
// Simulated audio: each input carries a programme-like level; the meters see
// the result of the current engine_params exactly as core 1 would apply them.
// ===========================================================================
static float sig_level[N_IN][2];    // current raw peak per side, linear
static float sig_target[N_IN];
static bool signals_on = true;

static void simulate_audio(void) {
    spdif_sim();   // follows the TV source setting, as spdif.c polls it
    // No audio clock: the converters and the engine (paced by the ADC DMA) stop,
    // so nothing is processed and every meter falls to silence.
    if (!clock_ok) {
        for (int i = 0; i < (int)N_IN; i++) engine_meters.in[i][0] = engine_meters.in[i][1] = 0.0f;
        for (int c = 0; c < (int)N_OUT; c++) engine_meters.out[c] = 0.0f;
        return;
    }
    float e[2] = { 0.0f, 0.0f };   // uncorrelated inputs: powers add
    float tv[2] = { 0.0f, 0.0f };  // the TV input's share of e (Pro Logic decodes only it)
    for (int i = 0; i < (int)N_IN; i++) {
        if (js_random() < 0.08f) {   // new phrase level, -30 .. -4 dBFS
            float db = -30.0f + 26.0f * js_random() - (float)(i % 5) * 2.0f;
            sig_target[i] = powf(10.0f, db / 20.0f);
        }
        for (int s = 0; s < 2; s++) {
            float wob = 0.7f + 0.3f * js_random();
            sig_level[i][s] += (sig_target[i] - sig_level[i][s]) * 0.3f;
            float raw = (signals_on && mixer_in_present[i]) ? sig_level[i][s] * wob : 0.0f;
            if (i == (int)IN_USB && engine_params.usb_mute) raw = 0.0f;   // clocks not at 44.1/48 kHz
            if (i == (int)IN_TV && engine_ac3.play == AC3_PLAYING) raw = 0.0f;   // goes to all six below
            float v = raw * engine_params.in_gain[i];
            engine_meters.in[i][s] = v;
            e[s] += v * v;
            if (i == (int)IN_TV) tv[s] = v * v;
        }
    }
    // Dolby Digital: a 5.1 programme on all six outputs, at the S/PDIF input gain.
    float dd[N_OUT] = { 0 };
    if (engine_ac3.play == AC3_PLAYING && signals_on) {
        static const float lvl[N_OUT] = { 0.25f, 0.25f, 0.35f, 0.3f, 0.12f, 0.12f };
        for (int c = 0; c < (int)N_OUT; c++)
            dd[c] = lvl[c] * (0.7f + 0.3f * js_random()) * engine_params.in_gain[IN_TV];
    }
    // Pro Logic (on, with the TV input playing; the simulated Dolby Digital is
    // 3/2.1, never decoded) decodes the TV input alone: the line inputs and USB
    // stay in the front pair. Uncorrelated stereo gets the passive matrix, C and
    // S at half the L+R power, the surround at -3 dB to each side. A Dolby
    // Surround encoded analogue programme is steered: mostly dialogue in the
    // centre, some ambience in the surrounds, the rest left and right.
    engine_pl_active = engine_params.pl_mode == PL_MODE_ON && tv_play != TV_PLAY_NONE
                    && engine_ac3.play != AC3_PLAYING;
    float pl[N_OUT] = { 0 };
    if (engine_pl_active) {
        float t = tv[0] + tv[1];
        if (tv_play == TV_PLAY_ANALOGUE && tv_analog_ds) {
            float ctr = 0.45f + 0.35f * js_random();   // dialogue comes and goes
            pl[OUT_FL] = -tv[0] * (ctr + 0.1f);
            pl[OUT_FR] = -tv[1] * (ctr + 0.1f);
            pl[OUT_C] = ctr * t;
            pl[OUT_SL] = pl[OUT_SR] = 0.05f * t;
        } else {
            pl[OUT_C] = 0.5f * t;
            pl[OUT_SL] = pl[OUT_SR] = 0.25f * t;
        }
    }
    for (int c = 0; c < (int)N_OUT; c++) {
        float p = dd[c] * dd[c] + (c < 2 ? e[c] : 0.0f) + pl[c];
        float v = (p > 0 ? powf(p, 0.5f) : 0.0f) * engine_params.master * engine_params.out_trim[c];
        float ce = engine_params.out_ceil;
        if (ce > 0.0f && v > ce) v = ce;
        engine_meters.out[c] = v;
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
    spdif_sim();
    for (int i = 0; i < (int)N_IN; i++) sig_target[i] = 0.1f;
    ui_init();
}

// Advance time and redraw. Call once per animation frame.
EXPORT("emu_frame") void emu_frame(uint32_t ms) {
    // The simulated engine steps every 50 ms on its own clock: animation frames
    // come every ~16 ms, so stepping from the frame time would never reach 50 ms.
    static uint64_t sim_us;
    uint64_t t = (uint64_t)ms * 1000u;
    if (t > sim_us + 2000000u) sim_us = t - 2000000u;   // after a long pause (hidden tab): catch up 2 s at most
    while (sim_us + 50000u <= t) {   // engine meters update every 50 ms
        sim_us += 50000u;
        if (sim_us > now_us) now_us = sim_us;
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
// 4 wifi link, 5 bluetooth, 6 test signals, 7 board is a Pico 2 W, 8 TV on HDMI,
// 9 signal on HDMI ARC, 10 digital input sample rate in Hz, 11 it carries Dolby
// Digital 5.1, 12 USB sample rate chosen by the computer, 13 signal on optical,
// 14 the TV's analogue sound is Dolby Surround encoded.
EXPORT("emu_set") void emu_set(int what, int v) {
    switch (what) {
    case 1: clock_ok = v; spdif_sim(); break;
    case 2: usb_mounted = v; break;
    case 3: usb_streaming = v; break;
    case 4: wifi_on = v; break;
    case 5: ble_on = v; break;
    case 6: signals_on = v; break;
    case 7: wireless = v; break;
    case 8: tv_on = v; break;
    case 9: spdif_arc = v; spdif_sim(); break;
    case 10: spdif_fs = (uint32_t)v; spdif_sim(); break;
    case 11: spdif_ac3 = v; spdif_sim(); break;
    case 12: usb_fs = (uint32_t)v; spdif_sim(); break;
    case 13: spdif_opt = v; spdif_sim(); break;
    case 14: tv_analog_ds = v; break;
    }
}

EXPORT("emu_get") int emu_get(int what) {
    switch (what) {
    case 0: return (int)N_ADC;
    case 1: return clock_ok;
    case 2: return usb_mounted;
    case 3: return usb_streaming;
    case 4: return wifi_on;
    case 5: return ble_on;
    case 6: return signals_on;
    case 7: return wireless;
    case 8: return tv_on;
    case 9: return spdif_arc;
    case 10: return (int)spdif_fs;
    case 11: return spdif_ac3;
    case 12: return (int)usb_fs;
    case 13: return spdif_opt;
    case 14: return tv_analog_ds;
    }
    return 0;
}
