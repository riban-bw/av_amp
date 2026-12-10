// Pico Mixer: boot sequence and core-0 super-loop.
//
// Boot order puts audio first: GPIO safe states -> settings -> converters ->
// I2S + core-1 engine (audio running, on the Pico's clocks) -> ADC scan -> wireless
// -> USB -> IR/HDMI/console -> front panel. The S/PDIF receiver may take over the
// clocks only after the ADC scan.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#if MIXER_WIRELESS
#include "pico/cyw43_arch.h"
#endif
#include "tusb.h"

#include "board_config.h"
#include "audio_engine.h"
#include "i2s.h"
#include "hw.h"
#include "mixer.h"
#include "control.h"
#include "settings.h"
#include "usb_audio.h"
#include "console.h"
#include "ir_nec.h"
#include "net.h"
#include "ble.h"
#include "panel.h"
#include "hdmi.h"
#include "spdif.h"

static void gpio_safe_states(void) {
    // The Pico's clock outputs low until PIO2 takes them (the mux inputs must not
    // float), and the mux on the Pico's side. GP2/GP3 are the mux outputs: inputs.
    const uint pins[4] = { PIN_SCKI, PIN_BCK_OUT, PIN_LRCK_OUT, PIN_CLK_SEL };
    for (int i = 0; i < 4; i++) {
        gpio_init(pins[i]);
        gpio_set_dir(pins[i], GPIO_OUT);
        gpio_put(pins[i], 0);
    }
    gpio_init(PIN_LCD_BL);
    gpio_set_dir(PIN_LCD_BL, GPIO_OUT);
    gpio_put(PIN_LCD_BL, LCD_BL_ACTIVE_LOW ? 1 : 0);   // backlight off until the first frame
}

int main(void) {
    gpio_safe_states();
    stdio_init_all();

    bool loaded = settings_load();
    hw_refresh_presence();   // provisional: all ADCs assumed fitted until scanned

    control_init();          // mixer state -> engine targets
    engine_init();
    i2s_init();
    i2s_start();
    engine_launch_core1();
    uint32_t audio_up_us = time_us_32();

    printf("\n%s: audio engine started %lu us after boot, settings %s\n", DEVICE_NAME,
           (unsigned long)audio_up_us, loaded ? "loaded" : "defaults");
    // The PCM1808s start when SCKI starts and need 1024 SCKI + 8960/fs (~190 ms)
    // before their data is valid, so the ADC board scan runs from the main loop
    // once that has passed. Until then every ADC input is assumed fitted.
    absolute_time_t adc_scan_at = make_timeout_time_ms(ADC_STARTUP_MS);
    bool adc_scanned = false;

#if MIXER_WIRELESS
    // Wireless chip start-up takes ~1 s; audio is already running.
    bool wireless = cyw43_arch_init() == 0;
    if (wireless) {
        net_init();
        ble_init();
    } else {
        printf("wireless: init failed\n");
    }
#else
    // Plain Pico 2: no wireless chip; the LED is on GP25.
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif

    usb_audio_init();
    ir_init();
    hdmi_init();
    spdif_init();
    console_init();
    panel_init();            // display reset takes ~300 ms; audio is already running

    absolute_time_t next_led = get_absolute_time();
    bool led = false;

    for (;;) {
        tud_task();
        usb_audio_task();
#if MIXER_WIRELESS
        if (wireless) {
            cyw43_arch_poll();
            net_task();
        }
#endif
        if (!adc_scanned && time_reached(adc_scan_at)) {
            adc_scanned = true;
            hw_detect_adcs();
            mixer_apply();
        }
        ir_task();
        hdmi_task();
        if (adc_scanned) spdif_task();
        console_task();
        control_task();
        settings_task();
        panel_task();

#if MIXER_WIRELESS
        // Status LED: solid when WiFi is connected, slow blink otherwise.
        if (wireless && time_reached(next_led)) {
            next_led = make_timeout_time_ms(500);
            const char *st = net_state_str();
            led = strcmp(st, "connected") == 0 ? true : !led;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led);
        }
#else
        // Status LED: solid when the audio clock is running, fast blink if it is missing.
        if (time_reached(next_led)) {
            next_led = make_timeout_time_ms(250);
            led = i2s_clock_present() ? true : !led;
            gpio_put(PICO_DEFAULT_LED_PIN, led);
        }
#endif
    }
}
