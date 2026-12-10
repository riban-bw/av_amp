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
    UI_BACK,     // separate key (K0)
    UI_LONG,     // encoder push held 0.6 s: same as UI_BACK
} ui_ev_t;

typedef struct {
    bool clock_ok;
    bool usb_mounted, usb_streaming;
    bool wireless;           // board has WiFi/BLE (Pico 2 W)
    bool ble;
    const char *wifi;        // "connected", "connecting", "off", ...
    char ip[20];
} ui_status_t;

void ui_init(void);
void ui_event(ui_ev_t ev, int value, uint32_t now_ms);
void ui_render(uint32_t now_ms);   // draw the current screen into gfx_fb
uint8_t ui_backlight(uint32_t now_ms);   // 100 = screen on, 0 = off (idle timeout)

// Supplied by the platform.
void ui_host_status(ui_status_t *st);
void ui_host_exec(const char *cmd, char *reply, size_t cap);
