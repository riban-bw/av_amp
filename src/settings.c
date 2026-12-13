#include "settings.h"
#include "mixer.h"
#include "audio_engine.h"
#include "board_config.h"
#include "usb_audio.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/flash.h"
#include "hardware/flash.h"

#define SETTINGS_MAGIC    0x584D4950u   // "PIMX"
#define SETTINGS_VERSION  14u   // 11: S/PDIF is input 1, delays; 12: blanking, meters, 16-byte names; 13: Pro Logic;
                                // 14: TV input sources (ADC 1 is the TV's analogue input)
#define SAVE_DELAY_MS     3000u
// Erasing flash blocks interrupts on core 0 for ~50 ms, which would drop USB
// audio packets (I2S audio on core 1 is unaffected). While USB audio streams,
// saving is postponed until streaming stops, for at most this long.
#define SAVE_MAX_DEFER_MS (5u * 60u * 1000u)

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t length;
    mixer_state_t mixer;
    settings_t settings;
    uint32_t crc;
} blob_t;

_Static_assert(sizeof(blob_t) <= FLASH_SECTOR_SIZE, "settings must fit one flash sector");

settings_t settings;

static bool dirty;
static absolute_time_t dirty_since;
static uint8_t page_buf[FLASH_SECTOR_SIZE] __attribute__((aligned(4)));

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

void settings_defaults(void) {
    mixer_defaults(&mixer);
    memset(&settings, 0, sizeof settings);
    snprintf(settings.wifi_ssid, sizeof settings.wifi_ssid, "%s", WIFI_SSID_DEFAULT);
    snprintf(settings.wifi_pass, sizeof settings.wifi_pass, "%s", WIFI_PASSWORD_DEFAULT);
    settings.wifi_enabled = settings.wifi_ssid[0] != 0;
    ir_map_defaults(&settings.ir);
    settings.usb_rec_ch = USB_DEFAULT_REC;
    settings.usb_play_ch = USB_DEFAULT_PLAY;
    settings.usb_bytes = USB_DEFAULT_BYTES;
    settings.lcd_brightness = 80;
    settings.lcd_dim_min = 5;
    settings.lcd_blank_min = 0;          // off
    settings.lcd_silent_min = 10;
    settings.lcd_meters = true;
    settings.cec_enabled = true;
    settings.cec_arc = true;
    settings.cec_pa = 0;
}

bool settings_load(void) {
    const blob_t *b = (const blob_t *)(XIP_BASE + SETTINGS_FLASH_OFFSET);
    if (b->magic == SETTINGS_MAGIC && b->version == SETTINGS_VERSION && b->length == sizeof(blob_t) &&
        b->crc == crc32((const uint8_t *)b, offsetof(blob_t, crc))) {
        memcpy(&mixer, &b->mixer, sizeof mixer);
        memcpy(&settings, &b->settings, sizeof settings);
        // Guard against unterminated strings.
        settings.wifi_ssid[sizeof settings.wifi_ssid - 1] = 0;
        settings.wifi_pass[sizeof settings.wifi_pass - 1] = 0;
        if (settings.ir.count > IR_MAP_MAX) settings.ir.count = 0;
        if (!usb_config_valid(settings.usb_rec_ch, settings.usb_play_ch, settings.usb_bytes)) {
            settings.usb_rec_ch = USB_DEFAULT_REC;
            settings.usb_play_ch = USB_DEFAULT_PLAY;
            settings.usb_bytes = USB_DEFAULT_BYTES;
        }
        if (settings.lcd_brightness < 5 || settings.lcd_brightness > 100) settings.lcd_brightness = 80;
        if (settings.lcd_dim_min > 240) settings.lcd_dim_min = 5;
        if (settings.lcd_blank_min > 240) settings.lcd_blank_min = 0;
        if (settings.lcd_silent_min > 240) settings.lcd_silent_min = 10;
        if (settings.cec_pa == 0xFFFFu) settings.cec_pa = 0;
        for (int i = 0; i < (int)N_IN; i++) {
            mix_input_t *in = &mixer.in[i];
            in->name[NAME_LEN - 1] = 0;
        }
        for (int c = 0; c < (int)N_OUT; c++) {
            float t = mixer.out.trim_db[c];
            if (!(t >= TRIM_MIN_DB && t <= TRIM_MAX_DB)) mixer.out.trim_db[c] = 0.0f;   // also NaN
            float d = mixer.out.delay_ms[c];
            if (!(d >= 0.0f && d <= (float)OUT_DELAY_MAX_MS)) mixer.out.delay_ms[c] = 0.0f;
        }
        if (mixer.prologic > PL_MODE_ON) mixer.prologic = PL_MODE_AUTO;
        if (mixer.tv_src >= TV_SRC_N || (mixer.tv_src == TV_SRC_ANALOGUE && !HAVE_TV_ANALOGUE)) mixer.tv_src = TV_SRC_AUTO;
        if (!(mixer.lipsync_ms >= 0.0f && mixer.lipsync_ms <= (float)LIPSYNC_MAX_MS)) mixer.lipsync_ms = 0.0f;
        return true;
    }
    settings_defaults();
    return false;
}

void settings_mark_dirty(void) {
    dirty = true;
    dirty_since = get_absolute_time();
}

static void do_flash_write(void *param) {
    (void)param;
    flash_range_erase(SETTINGS_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(SETTINGS_FLASH_OFFSET, page_buf, FLASH_SECTOR_SIZE);
}

bool settings_save_now(void) {
    memset(page_buf, 0xFF, sizeof page_buf);
    blob_t *b = (blob_t *)page_buf;
    b->magic = SETTINGS_MAGIC;
    b->version = SETTINGS_VERSION;
    b->length = sizeof(blob_t);
    memcpy(&b->mixer, &mixer, sizeof mixer);
    memcpy(&b->settings, &settings, sizeof settings);
    b->crc = crc32(page_buf, offsetof(blob_t, crc));

    int rc = flash_safe_execute(do_flash_write, NULL, 100);
    dirty = false;
    if (rc != PICO_OK) {
        printf("settings: flash write failed (%d)\n", rc);
        return false;
    }
    return true;
}

void settings_task(void) {
    if (!dirty) return;
    int64_t age_ms = absolute_time_diff_us(dirty_since, get_absolute_time()) / 1000;
    if (age_ms < SAVE_DELAY_MS) return;
    const usb_audio_status_t *u = usb_audio_status();
    bool streaming = u->play_streaming || u->rec_streaming;
    if (streaming && age_ms < SAVE_MAX_DEFER_MS) return;
    settings_save_now();
}
