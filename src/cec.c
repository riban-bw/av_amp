#include "cec.h"

#include <stdio.h>
#include <string.h>

// Opcodes used here (CEC 1.4).
enum {
    OP_FEATURE_ABORT = 0x00,
    OP_STANDBY = 0x36,
    OP_UCP = 0x44,                  // User Control Pressed
    OP_UCR = 0x45,                  // User Control Released
    OP_GIVE_OSD_NAME = 0x46,
    OP_SET_OSD_NAME = 0x47,
    OP_SAM_REQUEST = 0x70,          // System Audio Mode Request
    OP_GIVE_AUDIO_STATUS = 0x71,
    OP_SET_SAM = 0x72,              // Set System Audio Mode
    OP_REPORT_AUDIO_STATUS = 0x7A,
    OP_GIVE_SAM_STATUS = 0x7D,
    OP_SAM_STATUS = 0x7E,
    OP_GIVE_PA = 0x83,
    OP_REPORT_PA = 0x84,
    OP_GIVE_VENDOR_ID = 0x8C,
    OP_GIVE_POWER_STATUS = 0x8F,
    OP_REPORT_POWER_STATUS = 0x90,
    OP_CEC_VERSION = 0x9E,
    OP_GET_CEC_VERSION = 0x9F,
    OP_REPORT_SAD = 0xA3,
    OP_REQUEST_SAD = 0xA4,
    OP_INITIATE_ARC = 0xC0,
    OP_ARC_INITIATED = 0xC1,
    OP_ARC_TERMINATED = 0xC2,
    OP_REQUEST_ARC_INIT = 0xC3,
    OP_REQUEST_ARC_TERM = 0xC4,
    OP_TERMINATE_ARC = 0xC5,
    OP_ABORT = 0xFF,
};

// <User Control Pressed> operands
enum {
    UC_POWER = 0x40, UC_VOL_UP = 0x41, UC_VOL_DOWN = 0x42, UC_MUTE = 0x43,
    UC_MUTE_FN = 0x65, UC_RESTORE_VOL = 0x66,
    UC_POWER_TOGGLE = 0x6B, UC_POWER_OFF = 0x6C, UC_POWER_ON = 0x6D,
};

// <Feature Abort> reasons
enum { ABORT_UNRECOGNIZED = 0, ABORT_NOT_IN_MODE = 1, ABORT_INVALID_OPERAND = 3, ABORT_REFUSED = 4 };

#define DEVICE_TYPE_AUDIO   5
#define CEC_VERSION_1_4     5
#define ARC_RETRY_MS        3000u
#define ARC_MAX_TRIES       3u
#define VOL_REPORT_MS       150u     // at most one volume report per this long

// ---------------------------------------------------------------------------
// Queue
// ---------------------------------------------------------------------------
static void send(cec_t *c, uint8_t dst, const uint8_t *body, int n, uint8_t retries) {
    if (c->qn >= CEC_TXQ || n + 1 > CEC_MAX_LEN) return;
    uint8_t i = (uint8_t)((c->qh + c->qn) % CEC_TXQ);
    cec_msg_t *m = &c->q[i];
    uint8_t src = c->la;
    m->d[0] = (uint8_t)((src << 4) | (dst & 0x0F));
    memcpy(&m->d[1], body, (size_t)n);
    m->len = (uint8_t)(n + 1);
    c->retries[i] = retries;
    c->qn++;
}

static void send1(cec_t *c, uint8_t dst, uint8_t op) { send(c, dst, &op, 1, 4); }
static void send2(cec_t *c, uint8_t dst, uint8_t op, uint8_t a) {
    uint8_t b[2] = { op, a };
    send(c, dst, b, 2, 4);
}

const cec_msg_t *cec_tx_peek(const cec_t *c, uint8_t *retries) {
    if (!c->qn) return NULL;
    if (retries) *retries = c->retries[c->qh];
    return &c->q[c->qh];
}

static void report_pa(cec_t *c) {
    uint8_t b[4] = { OP_REPORT_PA, (uint8_t)(c->pa >> 8), (uint8_t)c->pa, DEVICE_TYPE_AUDIO };
    send(c, CEC_LA_UNREG, b, 4, 4);
}

static void start_arc(cec_t *c, uint32_t now) {
    if (!c->arc_enabled || c->arc_unsupported || c->la != CEC_LA_AUDIO || c->arc) return;
    send1(c, CEC_LA_TV, OP_INITIATE_ARC);
    c->arc_tries++;
    c->arc_retry_pending = true;
    c->arc_retry_ms = now + ARC_RETRY_MS;
}

static void stop_arc(cec_t *c) {
    c->arc_retry_pending = false;
    if (c->la == CEC_LA_AUDIO && c->arc) send1(c, CEC_LA_TV, OP_TERMINATE_ARC);
}

static void set_sam(cec_t *c, bool on) {
    c->sam = on;
    send2(c, CEC_LA_UNREG, OP_SET_SAM, on ? 1 : 0);
}

void cec_tx_done(cec_t *c, bool acked, uint32_t now) {
    if (!c->qn) return;
    cec_msg_t *m = &c->q[c->qh];
    c->qh = (uint8_t)((c->qh + 1u) % CEC_TXQ);
    c->qn--;
    if (m->len == 1 && c->claiming) {
        // Polling our own address: an ACK means another Audio System already has it.
        c->claiming = false;
        c->la = acked ? CEC_LA_UNREG : CEC_LA_AUDIO;
        if (c->la == CEC_LA_AUDIO) {
            report_pa(c);
            send1(c, CEC_LA_TV, OP_GIVE_POWER_STATUS);
            start_arc(c, now);
        }
    }
}

// ---------------------------------------------------------------------------
// Configuration and device events
// ---------------------------------------------------------------------------
void cec_init(cec_t *c, const cec_dev_t *dev, void *ctx) {
    memset(c, 0, sizeof *c);
    c->dev = dev;
    c->ctx = ctx;
    c->pa = CEC_PA_NONE;
    c->la = CEC_LA_UNREG;
    c->tv_power = 0xFF;
    c->arc_enabled = true;
    snprintf(c->osd_name, sizeof c->osd_name, "riban AV Amp");   // DEVICE_NAME; at most 14 characters
}

void cec_set_pa(cec_t *c, uint16_t pa, uint32_t now) {
    (void)now;
    if (pa == c->pa) return;
    c->pa = pa;
    c->la = CEC_LA_UNREG;
    c->sam = c->arc = c->arc_unsupported = false;
    c->arc_tries = 0;
    c->arc_retry_pending = false;
    c->tv_power = 0xFF;
    c->qn = 0;                     // anything queued was for the old connection
    c->gen++;
    c->claiming = false;
    if (pa == CEC_PA_NONE) return;
    // Poll logical address 5 (initiator = destination = 5), once retried.
    c->claiming = true;
    cec_msg_t *m = &c->q[c->qh];
    m->d[0] = (uint8_t)((CEC_LA_AUDIO << 4) | CEC_LA_AUDIO);
    m->len = 1;
    c->retries[c->qh] = 1;
    c->qn = 1;
}

void cec_volume_changed(cec_t *c, uint32_t now) {
    (void)now;
    if (c->sam && c->la == CEC_LA_AUDIO) c->vol_report = true;
}

void cec_arc_config(cec_t *c, bool enabled, uint32_t now) {
    if (enabled == c->arc_enabled) return;
    c->arc_enabled = enabled;
    if (enabled) {
        c->arc_unsupported = false;
        c->arc_tries = 0;
        start_arc(c, now);
    } else {
        stop_arc(c);
    }
}

void cec_tick(cec_t *c, uint32_t now) {
    if (c->la != CEC_LA_AUDIO) return;
    if (c->arc_retry_pending && (int32_t)(now - c->arc_retry_ms) >= 0) {
        c->arc_retry_pending = false;
        if (!c->arc && c->arc_tries < ARC_MAX_TRIES) start_arc(c, now);
    }
    if (c->vol_report && (int32_t)(now - c->vol_report_ms) >= 0) {
        c->vol_report = false;
        c->vol_report_ms = now + VOL_REPORT_MS;
        send2(c, CEC_LA_TV, OP_REPORT_AUDIO_STATUS, c->dev->audio_status(c->ctx));
    }
}

// ---------------------------------------------------------------------------
// Received messages
// ---------------------------------------------------------------------------
static void feature_abort(cec_t *c, uint8_t to, uint8_t op, uint8_t reason) {
    uint8_t b[3] = { OP_FEATURE_ABORT, op, reason };
    send(c, to, b, 3, 2);
}

static void user_control(cec_t *c, uint8_t from, uint8_t key) {
    switch (key) {
    case UC_VOL_UP:
    case UC_VOL_DOWN:
        c->dev->volume(c->ctx, key == UC_VOL_UP ? 1 : -1);
        break;
    case UC_MUTE: c->dev->mute(c->ctx, 2); break;
    case UC_MUTE_FN: c->dev->mute(c->ctx, 1); break;
    case UC_RESTORE_VOL: c->dev->mute(c->ctx, 0); break;
    default: return;                    // power keys: the mixer is always on
    }
    // Answer the volume keys at once so the TV's OSD follows.
    c->vol_report = false;
    c->vol_report_ms = 0;
    send2(c, from, OP_REPORT_AUDIO_STATUS, c->dev->audio_status(c->ctx));
}

void cec_rx(cec_t *c, const uint8_t *m, int n, uint32_t now) {
    if (n < 2) return;                          // a poll: the bus layer already acknowledged it
    uint8_t from = m[0] >> 4, to = m[0] & 0x0F, op = m[1];
    bool bcast = to == CEC_LA_UNREG;
    if (c->la != CEC_LA_AUDIO) return;          // not claimed: answer nothing
    if (!bcast && to != c->la) return;
    if (from == c->la) return;

    switch (op) {
    case OP_FEATURE_ABORT:
        if (n >= 3 && from == CEC_LA_TV && m[2] == OP_INITIATE_ARC) {
            c->arc_unsupported = true;
            c->arc_retry_pending = false;
        }
        return;
    case OP_STANDBY:
        // The mixer stays on; the TV's speakers take over when it wakes.
        if (from == CEC_LA_TV) c->tv_power = 1;
        c->sam = false;
        c->arc = false;                         // a TV in standby stops ARC
        return;
    case OP_UCP:
        if (n >= 3 && !bcast) user_control(c, from, m[2]);
        return;
    case OP_UCR:
        return;
    case OP_SAM_REQUEST:
        if (bcast) return;
        if (n >= 4) {                           // with a physical address: turn system audio on
            set_sam(c, true);
            c->vol_report = true;
        } else {                                // no operand: off, the TV takes the sound back
            set_sam(c, false);
        }
        return;
    case OP_GIVE_AUDIO_STATUS:
        if (!bcast) send2(c, from, OP_REPORT_AUDIO_STATUS, c->dev->audio_status(c->ctx));
        return;
    case OP_GIVE_SAM_STATUS:
        if (!bcast) send2(c, from, OP_SAM_STATUS, c->sam ? 1 : 0);
        return;
    case OP_GIVE_POWER_STATUS:
        if (!bcast) send2(c, from, OP_REPORT_POWER_STATUS, 0);   // always on
        return;
    case OP_REPORT_POWER_STATUS:
        if (n >= 3 && from == CEC_LA_TV) c->tv_power = m[2];
        return;
    case OP_GIVE_PA:
        if (!bcast) report_pa(c);
        return;
    case OP_GIVE_OSD_NAME:
        if (!bcast) {
            uint8_t b[1 + sizeof c->osd_name];
            size_t k = strlen(c->osd_name);
            if (k > 14) k = 14;
            b[0] = OP_SET_OSD_NAME;
            memcpy(&b[1], c->osd_name, k);
            send(c, from, b, (int)k + 1, 2);
        }
        return;
    case OP_GET_CEC_VERSION:
        if (!bcast) send2(c, from, OP_CEC_VERSION, CEC_VERSION_1_4);
        return;
    case OP_REQUEST_SAD: {
        if (bcast) return;
        // 2-channel LPCM and Dolby Digital (AC-3, decoded to 5.1 in firmware).
        // Not DTS or anything else, so the TV never sends a format we can't play.
        // One 3-byte descriptor per supported format asked for, in the order asked.
        uint8_t b[1 + 3 * 4];
        int k = 1;
        b[0] = OP_REPORT_SAD;
        for (int i = 2; i < n && k + 3 <= (int)sizeof b; i++) {
            int fmt = m[i] & 0x3F;
            if (fmt == 1) {          // LPCM, 2 channels; 32, 44.1, 48 kHz; 16, 20, 24 bit
                b[k++] = (1 << 3) | 1; b[k++] = 0x07; b[k++] = 0x07;
            } else if (fmt == 2) {   // AC-3, up to 6 channels; 32, 44.1, 48 kHz; up to 640 kbit/s
                b[k++] = (2 << 3) | 5; b[k++] = 0x07; b[k++] = 640 / 8;
            }
        }
        if (k > 1) send(c, from, b, k, 2);
        else feature_abort(c, from, op, ABORT_INVALID_OPERAND);
        return;
    }
    case OP_REQUEST_ARC_INIT:
        if (bcast) return;
        if (!c->arc_enabled) { feature_abort(c, from, op, ABORT_REFUSED); return; }
        c->arc_unsupported = false;
        c->arc_tries = 0;
        if (!c->arc_retry_pending) start_arc(c, now);
        return;
    case OP_ARC_INITIATED:
        c->arc = true;
        c->arc_retry_pending = false;
        return;
    case OP_ARC_TERMINATED:
        c->arc = false;
        return;
    case OP_REQUEST_ARC_TERM:
        if (bcast) return;
        send1(c, CEC_LA_TV, OP_TERMINATE_ARC);
        return;
    case OP_ABORT:
        if (!bcast) feature_abort(c, from, op, ABORT_REFUSED);
        return;
    case OP_GIVE_VENDOR_ID:
        // No IEEE OUI of our own: decline (allowed, and harmless to TVs).
        if (!bcast) feature_abort(c, from, op, ABORT_REFUSED);
        return;
    case OP_SET_SAM:
    case OP_SAM_STATUS:
    case OP_REPORT_PA:
    case OP_SET_OSD_NAME:
    case OP_CEC_VERSION:
    case OP_REPORT_AUDIO_STATUS:
    case OP_REPORT_SAD:
    case OP_INITIATE_ARC:
    case OP_TERMINATE_ARC:
    case 0x04: case 0x0D:           // Image/Text View On (for the TV)
    case 0x80: case 0x81: case 0x82: case 0x85: case 0x86: case 0x87:   // routing, active source, vendor ID
    case 0x9D:                      // Inactive Source
        return;
    default:
        if (!bcast) feature_abort(c, from, op, ABORT_UNRECOGNIZED);
        return;
    }
}

// ---------------------------------------------------------------------------
// EDID: find the HDMI Vendor-Specific Data Block (OUI 00-0C-03) in a CEA-861
// extension; its bytes 4-5 hold the physical address the TV gave this port.
// ---------------------------------------------------------------------------
static bool block_ok(const uint8_t *b) {
    uint8_t s = 0;
    for (int i = 0; i < 128; i++) s = (uint8_t)(s + b[i]);
    return s == 0;
}

uint16_t cec_edid_pa(const uint8_t *e, int len) {
    static const uint8_t hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    if (len < 128 || memcmp(e, hdr, 8) != 0 || !block_ok(e)) return CEC_PA_NONE;
    int ext = e[126];
    for (int x = 1; x <= ext && (x + 1) * 128 <= len; x++) {
        const uint8_t *b = e + x * 128;
        if (b[0] != 0x02 || !block_ok(b)) continue;      // CEA-861 extension
        int dtd = b[2];
        if (dtd < 4 || dtd > 127) dtd = 127;
        for (int i = 4; i < dtd;) {
            int tag = b[i] >> 5, l = b[i] & 0x1F;
            if (i + 1 + l > dtd) break;
            if (tag == 3 && l >= 5 && b[i + 1] == 0x03 && b[i + 2] == 0x0C && b[i + 3] == 0x00)
                return (uint16_t)((b[i + 4] << 8) | b[i + 5]);
            i += 1 + l;
        }
    }
    return CEC_PA_NONE;
}

void cec_pa_str(uint16_t pa, char *buf, int cap) {
    if (pa == CEC_PA_NONE) snprintf(buf, (size_t)cap, "none");
    else snprintf(buf, (size_t)cap, "%u.%u.%u.%u", pa >> 12, (pa >> 8) & 15u, (pa >> 4) & 15u, pa & 15u);
}

bool cec_pa_parse(const char *s, uint16_t *pa) {
    unsigned v = 0;
    int digits = 0;
    for (const char *p = s; *p; p++) {
        if (*p >= '0' && *p <= '9' && (p[1] == '.' || p[1] == 0) && digits < 4) {
            unsigned d = (unsigned)(*p - '0');
            if (d > 15) return false;
            v = (v << 4) | d;
            digits++;
        } else if (*p == '.' && p != s && p[1] != 0) {
            continue;
        } else {
            return false;
        }
    }
    if (digits != 4 || v == 0xFFFFu) return false;
    *pa = (uint16_t)v;
    return true;
}
