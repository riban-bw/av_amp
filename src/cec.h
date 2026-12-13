// HDMI CEC protocol for the mixer as an Audio System (logical address 5).
//
// Portable: no hardware access. Received frames go in through cec_rx(); frames
// to send queue up and the platform takes them with cec_tx_peek()/cec_tx_done().
// The device (volume, mute) is reached through cec_dev_t callbacks. The mixer
// has no standby: it is always on, and says so when asked.
//
// What it does:
//   - claims logical address 5 once a TV is connected and the physical address is known
//   - System Audio Mode: the TV mutes its speakers and sends its remote's volume
//     and mute keys here; the mixer reports its master level back for the TV's OSD
//   - ARC: starts and stops the TV's Audio Return Channel, and tells the TV it
//     accepts 2-channel PCM and Dolby Digital (Short Audio Descriptors)
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "cec_bus.h"

#define CEC_LA_TV       0
#define CEC_LA_AUDIO    5
#define CEC_PA_NONE     0xFFFFu
#define CEC_TXQ         8

typedef struct {
    void (*volume)(void *ctx, int dir);     // +1 / -1 step of the master level
    void (*mute)(void *ctx, int how);       // 0 = unmute, 1 = mute, 2 = toggle
    uint8_t (*audio_status)(void *ctx);     // bit 7 = muted, bits 0-6 = volume 0-100
} cec_dev_t;

typedef struct {
    const cec_dev_t *dev;
    void *ctx;

    // Configuration
    bool arc_enabled;               // start ARC with the TV
    char osd_name[15];

    // State
    uint16_t pa;                    // our physical address, CEC_PA_NONE if unknown
    uint8_t la;                     // CEC_LA_AUDIO once claimed; CEC_LA_UNREG otherwise
    bool claiming;
    bool sam;                       // System Audio Mode on (the TV's speakers are muted)
    bool arc;                       // ARC running (the TV reported it initiated)
    bool arc_unsupported;           // the TV refused <Initiate ARC>
    uint8_t arc_tries;
    uint32_t arc_retry_ms;
    bool arc_retry_pending;
    uint8_t tv_power;               // 0 on, 1 standby, 2/3 transitions, 0xFF unknown
    bool vol_report;                // send <Report Audio Status> to the TV
    uint32_t vol_report_ms;

    // Transmit queue
    cec_msg_t q[CEC_TXQ];
    uint8_t qh, qn;
    uint8_t gen;                    // changes when the queue is flushed (a result for an
                                    // older message must not be passed to cec_tx_done)
    uint8_t retries[CEC_TXQ];
} cec_t;

void cec_init(cec_t *c, const cec_dev_t *dev, void *ctx);

// The TV's hot-plug and our physical address: CEC_PA_NONE when unplugged.
// A new valid address claims a logical address and announces it.
void cec_set_pa(cec_t *c, uint16_t pa, uint32_t now_ms);

// A received frame (addressed to us or broadcast).
void cec_rx(cec_t *c, const uint8_t *m, int n, uint32_t now_ms);

// Run every few milliseconds: retries and rate-limited reports.
void cec_tick(cec_t *c, uint32_t now_ms);

// Transmit queue: the head message and its retry count, then its outcome.
const cec_msg_t *cec_tx_peek(const cec_t *c, uint8_t *retries);
void cec_tx_done(cec_t *c, bool acked, uint32_t now_ms);

// The master level or mute changed: tell the TV if it shows our volume.
void cec_volume_changed(cec_t *c, uint32_t now_ms);
// ARC configuration changed: start or stop it.
void cec_arc_config(cec_t *c, bool enabled, uint32_t now_ms);

// Our physical address from the TV's EDID (CEA-861 HDMI vendor block), or CEC_PA_NONE.
uint16_t cec_edid_pa(const uint8_t *edid, int len);

// "1.0.0.0"
void cec_pa_str(uint16_t pa, char *buf, int cap);
bool cec_pa_parse(const char *s, uint16_t *pa);
