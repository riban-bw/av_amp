// Front-panel menu system for the 320 x 240 ST7789 display and EC11 encoder.
//
// Portable C: it reads the mixer model and changes it only by issuing the same
// text commands as the web page, BLE and USB console (control_exec), so every
// interface behaves identically. The firmware and the WebAssembly emulator
// both compile this file unchanged; each supplies the two ui_host_* functions.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    UI_ROTATE,   // value = detents, positive = clockwise
    UI_PRESS,    // encoder push (short)
    UI_BACK,     // separate key (BACK)
    UI_LONG,     // encoder push held 0.6 s: same as UI_BACK
} ui_ev_t;

typedef struct {
    bool clock_ok;
    bool usb_mounted, usb_streaming;
    bool wireless;           // board has WiFi/BLE (Pico 2 W)
    bool ble;
    const char *wifi;        // "connected", "connecting", "off", ...
    char ip[20];
    // Digital input (ARC / optical)
    bool spdif_signal;       // an input has a signal (playing, or measuring its rate)
    bool spdif_on;           // it plays (through the resampler)
    const char *spdif_src;   // "ARC", "optical" or "none"
    uint32_t spdif_fs;       // its sample rate, Hz (0 = not yet known)
    uint32_t fs;             // the mixer's sample rate, Hz (48 kHz)
    char spdif_fmt[24];      // "PCM", "Dolby 3/2.1", "unsupported", "" (control_spdif_desc)
    uint8_t ac3;             // Dolby Digital: 0 none, 1 detected (starting), 2 decoding
    bool prologic;           // Pro Logic is decoding stereo to surround
    uint8_t tv_play;         // what the TV input plays: tv_play_t (mixer.h)
    bool usb_ok;             // USB audio runs (clocks at 44.1 or 48 kHz)
    bool usb_resampling;     // ... resampled: the computer chose the other rate
    // HDMI
    bool tv;                 // TV connected (hot plug, or answers on DDC)
    char tv_pa[16];          // "1.0.0.0", or "none"
    bool cec_claimed;        // CEC logical address 5 (Audio System)
    bool arc, arc_refused;   // Audio Return Channel running / declined by the TV
    bool sam;                // System Audio Mode: TV speakers off, TV remote sets the volume
} ui_status_t;

void ui_init(void);
void ui_event(ui_ev_t ev, int value, uint32_t now_ms);
void ui_render(uint32_t now_ms);   // draw the current screen into gfx_fb
uint8_t ui_backlight(uint32_t now_ms);   // backlight %: the brightness setting, or dimmed when idle

// Supplied by the platform.
void ui_host_status(ui_status_t *st);
void ui_host_exec(const char *cmd, char *reply, size_t cap);
