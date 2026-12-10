// Persistent settings in one flash sector, written a few seconds after the last change.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ir_nec.h"

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    bool wifi_enabled;
    ir_map_t ir;
    uint8_t usb_rec_ch;         // device -> computer channels (0..USB_REC_MAX)
    uint8_t usb_play_ch;        // computer -> device channels (0..USB_PLAY_MAX; not both 0)
    uint8_t usb_bytes;          // bytes per USB sample: 2 (16-bit) or 3 (24-bit)
    uint8_t dac_boards;         // PCM5102A boards fitted (0..8), on DAC data lines 1..n
    uint8_t lcd_brightness;     // front-panel backlight, 5..100 %
    uint8_t lcd_dim_min;        // dim after this many idle minutes (0 = never)
} settings_t;

extern settings_t settings;

// Load mixer state + settings from flash (defaults if invalid). Returns true if loaded.
bool settings_load(void);
void settings_defaults(void);       // mixer + settings to factory state (does not save)
void settings_mark_dirty(void);
bool settings_save_now(void);
void settings_task(void);           // performs deferred saves
