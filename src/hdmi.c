#include "hdmi.h"
#include "cec.h"
#include "cec_bus.h"
#include "board_config.h"
#include "control.h"
#include "mixer.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#define DDC_I2C         i2c1
#define EDID_ADDR       0x50
#define EDID_CHUNK      8           // bytes per main-loop pass (~0.9 ms at 100 kHz)
#define EDID_DELAY_MS   300u        // after the TV first answers, before reading the EDID
#define EDID_RETRY_MS   1000u
#define EDID_TRIES      5
#define DDC_MISSES      2           // unanswered probes in a row before the TV counts as gone
#define VOL_FLOOR_DB    (-60.0f)    // CEC volume 0 % ... 100 % = this ... 0 dB

static cec_bus_t bus;
static cec_t cec;
static int alarm_num = -1;
static bool inflight;
static uint8_t inflight_gen;

// ---------------------------------------------------------------------------
// CEC line: open drain on PIN_CEC (output value 0, direction switches)
// ---------------------------------------------------------------------------
static void line_drive(void *ctx, bool low) { (void)ctx; gpio_set_dir(PIN_CEC, low ? GPIO_OUT : GPIO_IN); }
static bool line_read(void *ctx) { (void)ctx; return gpio_get(PIN_CEC); }

// Program the alarm for the bus's next deadline. Called with interrupts that
// touch `bus` excluded (from its IRQs, or with interrupts disabled).
static void arm(void) {
    for (int guard = 0; guard < 8; guard++) {
        uint32_t at;
        if (!cec_bus_deadline(&bus, &at)) {
            hardware_alarm_cancel((uint)alarm_num);
            return;
        }
        int32_t d = (int32_t)(at - time_us_32());
        if (d > 0 && !hardware_alarm_set_target((uint)alarm_num, delayed_by_us(get_absolute_time(), (uint64_t)d)))
            return;
        cec_bus_timer(&bus, time_us_32());    // already due
    }
}

static void alarm_cb(uint num) {
    (void)num;
    cec_bus_timer(&bus, time_us_32());
    arm();
}

static void cec_gpio_irq(void) {
    const uint32_t mask = GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL;
    uint32_t ev = gpio_get_irq_event_mask(PIN_CEC) & mask;
    if (!ev) return;
    gpio_acknowledge_irq(PIN_CEC, ev);
    uint32_t now = time_us_32();
    if (ev == mask) {                 // both edges since the last interrupt: a glitch, or we were late
        bool high = gpio_get(PIN_CEC);
        cec_bus_edge(&bus, !high, now);
        cec_bus_edge(&bus, high, now);
    } else {
        cec_bus_edge(&bus, ev == GPIO_IRQ_EDGE_RISE, now);
    }
    arm();
}

// ---------------------------------------------------------------------------
// Device callbacks for the CEC protocol: everything goes through the command
// language, like the front panel and the web page.
// ---------------------------------------------------------------------------
static void run(const char *line) {
    char reply[64];
    control_exec(line, reply, sizeof reply);
}
static void dev_volume(void *ctx, int dir) { (void)ctx; run(dir > 0 ? "master up" : "master down"); }
static void dev_mute(void *ctx, int how) {
    (void)ctx;
    run(how == 2 ? "master toggle" : (how ? "master mute" : "master unmute"));
}
static uint8_t dev_audio_status(void *ctx) {
    (void)ctx;
    float g = mixer.out.gain_db;
    int v = g <= VOL_FLOOR_DB ? 0 : (g >= 0.0f ? 100 : (int)((g - VOL_FLOOR_DB) * 100.0f / -VOL_FLOOR_DB + 0.5f));
    return (uint8_t)((mixer.out.mute ? 0x80 : 0) | v);
}
static const cec_dev_t dev = { dev_volume, dev_mute, dev_audio_status };

// ---------------------------------------------------------------------------
// TV detection and EDID. The TV raises hot plug (pin 19, R31/R32 to GP16) once
// it sees our +5V on pin 18 and its EDID is ready. Some TVs hold hot plug low in
// standby, and a damaged cable may lose it, so while it is low the EDID address
// is also probed over DDC: the TV counts as connected if either says so.
// A rising hot plug means the EDID may have changed, so it is read again.
// ---------------------------------------------------------------------------
static bool hpd;                    // TV present (hot plug or DDC)
static bool hpd_pin, hpd_raw;       // debounced and last raw hot plug
static int hpd_count;
static bool ddc_ok;                 // EDID address answered (probed while hot plug is low)
static int ddc_misses;
static absolute_time_t next_probe, next_hpd;

typedef enum { EDID_IDLE, EDID_WAIT, EDID_READ, EDID_DONE } edid_state_t;
static edid_state_t edid_state;
static uint8_t edid[256];
static int edid_len, edid_tries;
static absolute_time_t edid_at;
static uint16_t edid_pa = CEC_PA_NONE;

static uint16_t wanted_pa(void) {
    if (!settings.cec_enabled) return CEC_PA_NONE;
    if (hpd) {
        if (edid_state != EDID_DONE) return CEC_PA_NONE;
        if (settings.cec_pa) return settings.cec_pa;
        // No usable EDID: most TVs put ARC on HDMI 1.
        return edid_pa != CEC_PA_NONE ? edid_pa : 0x1000;
    }
    // Nothing on DDC (some cables don't pass it), but a TV talking on CEC is
    // there all the same: join with the set address, or 1.0.0.0.
    if (bus.rx_frames > 0) return settings.cec_pa ? settings.cec_pa : 0x1000;
    return CEC_PA_NONE;
}

static void edid_step(void) {
    if (edid_state == EDID_WAIT && time_reached(edid_at)) {
        edid_state = EDID_READ;
        edid_len = 0;
    }
    if (edid_state != EDID_READ) return;
    uint8_t off = (uint8_t)edid_len;
    int w = i2c_write_timeout_us(DDC_I2C, EDID_ADDR, &off, 1, true, 2000);
    int r = w == 1 ? i2c_read_timeout_us(DDC_I2C, EDID_ADDR, &edid[edid_len], EDID_CHUNK, false, 4000) : -1;
    if (r != EDID_CHUNK) {
        if (++edid_tries >= EDID_TRIES) {
            printf("hdmi: no EDID from the TV (DDC); using %s\n", settings.cec_pa ? "the set address" : "1.0.0.0");
            edid_pa = CEC_PA_NONE;
            edid_state = EDID_DONE;
        } else {
            edid_state = EDID_WAIT;
            edid_at = make_timeout_time_ms(EDID_RETRY_MS);
        }
        return;
    }
    edid_len += EDID_CHUNK;
    if (edid_len == 128 && edid[126] == 0) edid_len = 256;   // no extension: done
    if (edid_len < 256) return;
    edid_pa = cec_edid_pa(edid, edid[126] ? 256 : 128);
    edid_state = EDID_DONE;
    char b[16];
    cec_pa_str(edid_pa, b, sizeof b);
    printf("hdmi: EDID read, physical address %s\n", b);
}

static void tv_changed(bool present) {
    if (present != hpd) printf("hdmi: TV %s\n", present ? "connected" : "disconnected");
    hpd = present;
    edid_tries = 0;
    edid_pa = CEC_PA_NONE;
    edid_state = hpd ? EDID_WAIT : EDID_IDLE;
    edid_at = make_timeout_time_ms(EDID_DELAY_MS);
}

// Sample hot plug every HPD_POLL_MS; a level counts after HPD_DEBOUNCE equal
// samples. While it is low, probe the EDID address (a one-byte offset write,
// ~0.2 ms) every DDC_POLL_MS.
static void tv_poll(void) {
    if (time_reached(next_hpd)) {
        next_hpd = make_timeout_time_ms(HPD_POLL_MS);
        bool raw = gpio_get(PIN_HDMI_HPD);
        if (raw != hpd_raw) {
            hpd_raw = raw;
            hpd_count = 0;
        } else if (hpd_count < HPD_DEBOUNCE && ++hpd_count == HPD_DEBOUNCE && raw != hpd_pin) {
            hpd_pin = raw;
            printf("hdmi: hot plug %s\n", raw ? "high" : "low");
            if (raw) {
                tv_changed(true);                   // (re)read the EDID
            } else {
                // Present until DDC_MISSES probes go unanswered: a TV in standby
                // may drop hot plug yet keep its EDID on our +5V.
                ddc_ok = hpd;
                ddc_misses = 0;
                next_probe = get_absolute_time();
            }
        }
    }
    if (hpd_pin || edid_state == EDID_READ || edid_state == EDID_WAIT || !time_reached(next_probe)) return;
    next_probe = make_timeout_time_ms(DDC_POLL_MS);
    uint8_t off = 0;
    bool ack = i2c_write_timeout_us(DDC_I2C, EDID_ADDR, &off, 1, false, 2000) == 1;
    if (ack) {
        ddc_misses = 0;
        ddc_ok = true;
        if (!hpd) tv_changed(true);
    } else if (ddc_ok && ++ddc_misses >= DDC_MISSES) {
        ddc_ok = false;
        if (hpd) tv_changed(false);
    }
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------
void hdmi_init(void) {
    next_probe = get_absolute_time();
    next_hpd = get_absolute_time();
    gpio_init(PIN_HDMI_HPD);
    gpio_set_dir(PIN_HDMI_HPD, GPIO_IN);
    gpio_pull_down(PIN_HDMI_HPD);                   // low with no cable (R32 also pulls down)

    i2c_init(DDC_I2C, DDC_I2C_HZ);
    gpio_set_function(PIN_DDC_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_DDC_SCL, GPIO_FUNC_I2C);   // pull-ups are on the level shifter

    gpio_init(PIN_CEC);
    gpio_put(PIN_CEC, 0);
    gpio_set_dir(PIN_CEC, GPIO_IN);                 // released; R26 pulls the line up
    gpio_disable_pulls(PIN_CEC);
    cec_bus_init(&bus, line_drive, line_read, NULL);
    bus.last_edge_t = time_us_32();
    cec_init(&cec, &dev, NULL);
    cec.arc_enabled = settings.cec_arc;
    snprintf(cec.osd_name, sizeof cec.osd_name, "%s", DEVICE_NAME);

    alarm_num = hardware_alarm_claim_unused(true);
    hardware_alarm_set_callback((uint)alarm_num, alarm_cb);
    gpio_add_raw_irq_handler(PIN_CEC, cec_gpio_irq);
    gpio_set_irq_enabled(PIN_CEC, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    irq_set_enabled(IO_IRQ_BANK0, true);
}

void hdmi_task(void) {
    tv_poll();
    edid_step();

    uint32_t now_ms = to_ms_since_boot(get_absolute_time());
    uint16_t pa = wanted_pa();
    if (pa != cec.pa) cec_set_pa(&cec, pa, now_ms);

    cec_msg_t m;
    for (;;) {
        uint32_t s = save_and_disable_interrupts();
        bool got = cec_bus_receive(&bus, &m);
        restore_interrupts(s);
        if (!got) break;
        cec_rx(&cec, m.d, m.len, now_ms);
    }
    cec_tick(&cec, now_ms);

    uint32_t s = save_and_disable_interrupts();
    if (inflight) {
        cec_tx_result_t r = cec_bus_result(&bus);
        if (r != CEC_RES_NONE) {
            inflight = false;
            restore_interrupts(s);
            if (inflight_gen == cec.gen) cec_tx_done(&cec, r == CEC_RES_ACK, now_ms);
            s = save_and_disable_interrupts();
        }
    }
    bus.la = cec.la;
    if (!inflight && settings.cec_enabled) {
        uint8_t retries;
        const cec_msg_t *h = cec_tx_peek(&cec, &retries);
        if (h && cec_bus_send(&bus, h, retries, time_us_32())) {
            inflight = true;
            inflight_gen = cec.gen;
            arm();
        }
    }
    restore_interrupts(s);
}

void hdmi_status(hdmi_status_t *st) {
    memset(st, 0, sizeof *st);
    st->cec_on = settings.cec_enabled;
    st->tv = hpd;
    st->hpd = hpd_pin;
    st->pa_from_edid = edid_pa != CEC_PA_NONE && !settings.cec_pa;
    st->pa = cec.pa;
    st->la = cec.la;
    st->arc = cec.arc;
    st->arc_refused = cec.arc_unsupported;
    st->sam = cec.sam;
    st->tv_power = cec.tv_power;
    st->rx = bus.rx_frames;
    st->tx = bus.tx_frames;
    st->tx_fail = bus.tx_fails;
    st->errors = bus.rx_errors;
}

void hdmi_apply_settings(void) {
    uint32_t now_ms = to_ms_since_boot(get_absolute_time());
    cec_arc_config(&cec, settings.cec_arc, now_ms);
    // A new physical address or CEC on/off takes effect in hdmi_task.
    if (wanted_pa() != cec.pa) cec_set_pa(&cec, wanted_pa(), now_ms);
}

void hdmi_volume_changed(void) {
    cec_volume_changed(&cec, to_ms_since_boot(get_absolute_time()));
}
