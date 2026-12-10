#include "spdif.h"
#include "board_config.h"
#include "i2s.h"
#include "mixer.h"
#include "audio_engine.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"

#define RATE_WINDOW_MS  100u        // LRCK edges counted over this long
#define USB_FS_TOL      200u        // Hz: "48 kHz" for USB within this
#define POLL_MS         10u

static spdif_status_t st;
static absolute_time_t state_at, poll_at, rate_t0;
static uint rate_slice;
static bool want_master;            // where the current switch is heading
static int phase;                   // SPDIF_SWITCHING: 0 fading out, 1 settling

static void set_mute(bool on) {
    mixer_clock_mute = on;
    mixer_apply();
}

static void rate_start(void) {
    pwm_set_counter(rate_slice, 0);
    rate_t0 = get_absolute_time();
}

// Sample rate from the LRCK edges counted since rate_start(); 0 if too early.
static uint32_t rate_read(void) {
    int64_t us = absolute_time_diff_us(rate_t0, get_absolute_time());
    if (us < (int64_t)RATE_WINDOW_MS * 1000) return 0;
    uint32_t n = pwm_get_counter(rate_slice);
    rate_start();
    return (uint32_t)(((uint64_t)n * 1000000u + (uint64_t)us / 2) / (uint64_t)us);
}

// Round to the nearest standard rate when within 0.5 %.
static uint32_t snap_rate(uint32_t fs) {
    static const uint32_t std[] = { 32000, 44100, 48000, 88200, 96000 };
    for (unsigned i = 0; i < sizeof std / sizeof std[0]; i++) {
        uint32_t d = fs > std[i] ? fs - std[i] : std[i] - fs;
        if (d * 200u < std[i]) return std[i];
    }
    return fs;
}

static void begin_switch(bool to_dir) {
    want_master = to_dir;
    st.state = SPDIF_SWITCHING;
    phase = 0;
    set_mute(true);
    // The S/PDIF input goes silent at once: its data is only valid while the
    // DIR9001 is the master.
    mixer_in_present[IN_SPDIF] = false;
    mixer_apply();
    state_at = make_timeout_time_ms(CLK_SWITCH_MUTE_MS);
}

static void switch_step(void) {
    if (!time_reached(state_at)) return;
    if (phase == 0) {
        gpio_put(PIN_CLK_SEL, want_master);
        st.master = want_master;
        st.switches++;
        i2s_restart();
        phase = 1;
        state_at = make_timeout_time_ms(CLK_SETTLE_MS);
        rate_start();
        return;
    }
    // Settled: check the rate (a full window has passed during the settle time).
    uint32_t fs = rate_read();
    st.fs = fs ? snap_rate(fs) : 0;
    uint32_t d = st.fs > AUDIO_FS ? st.fs - AUDIO_FS : AUDIO_FS - st.fs;
    st.usb_ok = d <= USB_FS_TOL;
    engine_params.usb_mute = !st.usb_ok;
    if (st.master && !st.locked) {          // lost the signal while switching: go back
        begin_switch(false);
        return;
    }
    st.state = st.master ? SPDIF_ACTIVE : SPDIF_NONE;
    mixer_in_present[IN_SPDIF] = st.master;
    set_mute(false);
    printf("spdif: %s clocks, %lu Hz%s\n", st.master ? "DIR9001" : "Pico", (unsigned long)st.fs,
           st.usb_ok ? "" : " (USB audio off)");
}

void spdif_init(void) {
    gpio_init(PIN_CLK_SEL);
    gpio_set_dir(PIN_CLK_SEL, GPIO_OUT);
    gpio_put(PIN_CLK_SEL, 0);                   // the Pico's clocks
    gpio_init(PIN_DIR_ERROR);
    gpio_set_dir(PIN_DIR_ERROR, GPIO_IN);
    gpio_pull_up(PIN_DIR_ERROR);                // no module: "not locked"

    // Count LRCK edges on GP3 (PWM slice 1, channel B input). The pin stays an
    // input: the I2S machines read it too.
    rate_slice = pwm_gpio_to_slice_num(PIN_LRCK);
    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&c, PWM_DIV_B_RISING);
    pwm_config_set_clkdiv_int(&c, 1);
    pwm_init(rate_slice, &c, true);
    gpio_set_function(PIN_LRCK, GPIO_FUNC_PWM);
    gpio_set_oeover(PIN_LRCK, GPIO_OVERRIDE_LOW);

    st.state = SPDIF_NONE;
    st.fs = AUDIO_FS;
    st.usb_ok = true;
    engine_params.usb_mute = 0;
    mixer_in_present[IN_SPDIF] = false;
    poll_at = get_absolute_time();
    rate_start();
}

void spdif_task(void) {
    if (!time_reached(poll_at)) return;
    poll_at = make_timeout_time_ms(POLL_MS);
    st.locked = !gpio_get(PIN_DIR_ERROR);

    switch (st.state) {
    case SPDIF_NONE:
        if (st.locked) {
            st.state = SPDIF_LOCKING;
            state_at = make_timeout_time_ms(SPDIF_LOCK_MS);
        }
        break;
    case SPDIF_LOCKING:
        if (!st.locked) st.state = SPDIF_NONE;
        else if (time_reached(state_at)) begin_switch(true);
        break;
    case SPDIF_SWITCHING:
        switch_step();
        break;
    case SPDIF_ACTIVE:
        if (!st.locked) {
            begin_switch(false);
            break;
        }
        // Follow rate changes (e.g. the source switched from 44.1 to 48 kHz:
        // the DIR9001 relocks, usually raising ERROR in between).
        uint32_t fs = rate_read();
        if (fs) {
            fs = snap_rate(fs);
            if (fs != st.fs) {
                st.fs = fs;
                uint32_t d = fs > AUDIO_FS ? fs - AUDIO_FS : AUDIO_FS - fs;
                st.usb_ok = d <= USB_FS_TOL;
                engine_params.usb_mute = !st.usb_ok;
            }
        }
        break;
    }
}

void spdif_status(spdif_status_t *s) {
    *s = st;
}

const char *spdif_state_name(spdif_state_t s) {
    switch (s) {
    case SPDIF_LOCKING: return "locking";
    case SPDIF_SWITCHING: return "switching";
    case SPDIF_ACTIVE: return "active";
    default: return "none";
    }
}
