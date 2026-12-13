// HDMI port: CEC, hot plug and EDID (the TV is detected by hot plug, or over DDC
// for a TV that holds hot plug low). ARC
// (HDMI pin 14) goes through a line receiver to GP13: the digital input decodes it
// (spdif.c), ahead of the optical input.
//
// CEC makes the mixer the TV's Audio System: the TV remote's volume and mute
// keys set the master level, and ARC is started with the TV so it sends its
// sound back down the HDMI cable. The mixer has no standby; it is always on.
#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool cec_on;            // CEC enabled in the settings
    bool tv;                // TV connected (hot plug high, or it answers on DDC)
    bool hpd;               // hot plug high (debounced)
    bool pa_from_edid;      // physical address read from the TV (else set by hand or guessed)
    uint16_t pa;            // physical address in use, 0xFFFF if none
    uint8_t la;             // CEC logical address (5 = Audio System, 15 = none)
    bool arc;               // ARC running
    bool arc_refused;       // the TV declined ARC
    bool sam;               // System Audio Mode: TV speakers muted, TV remote sets the volume
    uint8_t tv_power;       // 0 on, 1 standby, 0xFF unknown
    uint32_t rx, tx, tx_fail, errors;
} hdmi_status_t;

void hdmi_init(void);
void hdmi_task(void);
void hdmi_status(hdmi_status_t *s);
void hdmi_apply_settings(void);             // after the CEC settings change
void hdmi_volume_changed(void);             // master level or mute changed
