// UAC2 class callbacks, explicit feedback and sample bridging.
//
// Sample rate: the computer chooses 44.1 or 48 kHz (one clock for both
// directions). The mixer's clocks run at 48 kHz, or at an S/PDIF source's rate.
// When the two differ (44.1 vs 48), a fixed 147:160 resampler (resample.c)
// bridges them in both directions; at any other clock rate USB audio is muted.
//
// Playback (computer -> mixer): packets are unpacked from 2- or 3-byte
// little-endian samples (and resampled if needed) into usb_play_ring. Feedback
// tells the computer how many samples per millisecond to send. It is regulated
// from the ring fill level, so the computer follows the I2S clock exactly.
//
// The channel counts and sample size come from settings and can be changed at
// run time: the device disconnects, rebuilds its descriptors and reconnects.
//
// Record (mixer -> computer): core 1 pushes frames into usb_rec_ring; we
// resample if needed, pack them into TinyUSB's IN FIFO and TinyUSB's flow
// control sends n-1/n/n+1 frames per packet to keep it half full.

#include "usb_audio.h"
#include "audio_engine.h"
#include "board_config.h"
#include "usb_descriptors.h"
#include "settings.h"
#include "hw.h"
#include "mixer.h"
#include "spdif.h"
#include "resample.h"

#include <stdio.h>

#include "tusb.h"

#define PLAY_TARGET_FRAMES  128u    // ~2.7 ms of buffering in usb_play_ring
#define FB_NOMINAL(fs)      ((uint32_t)(((uint64_t)(fs) << 16) / 1000u))   // samples/ms in 16.16
#define FB_GAIN             131     // 16.16 units per frame of fill error (~0.002 sample/ms)
#define FB_LIMIT            (1u << 13)                  // clamp to +-0.125 sample/ms

static usb_audio_status_t st;
static int32_t fill_avg_q4;          // filtered fill level, frames * 16
static uint8_t pkt_buf[1024];
static int32_t tmp_samples[512];
static int32_t rs_buf[2 * 600];      // resampler output, stereo frames

// Rates: the computer's (usb_fs) and the mixer clocks' (clock_fs).
typedef enum { BRIDGE_DIRECT, BRIDGE_RESAMPLE, BRIDGE_MUTE } bridge_t;
static uint32_t usb_fs = AUDIO_FS, clock_fs = AUDIO_FS;
static bridge_t bridge = BRIDGE_DIRECT;
static rs_t rs_play, rs_rec;          // computer -> clocks, clocks -> computer

// Active format (only changed while disconnected).
static uint8_t cfg_rec, cfg_play, cfg_bytes;
static bool started;
static absolute_time_t reconnect_at;

const usb_audio_status_t *usb_audio_status(void) { return &st; }

uint32_t usb_config_bytes(uint8_t ch, uint8_t bytes) {
    return (uint32_t)TUD_AUDIO_EP_SIZE(AUDIO_FS, bytes, ch);
}

bool usb_config_valid(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes) {
    if (bytes != 2 && bytes != 3) return false;
    // Stereo or nothing each way, not both off.
    if ((rec_ch != 0 && rec_ch != 2) || (play_ch != 0 && play_ch != 2) || (rec_ch == 0 && play_ch == 0)) return false;
    uint32_t in = usb_config_bytes(rec_ch, bytes), out = usb_config_bytes(play_ch, bytes);
    return in <= USB_EP_MAX_BYTES && out <= USB_EP_MAX_BYTES && in + out <= USB_BUDGET_BYTES;
}

static void apply_format(void) {
    cfg_rec = settings.usb_rec_ch;
    cfg_play = settings.usb_play_ch;
    cfg_bytes = settings.usb_bytes;
    usb_descriptors_build(cfg_rec, cfg_play, cfg_bytes);
}

static bool rate_ok(uint32_t fs) { return fs == AUDIO_FS || fs == USB_FS_44K; }

// Choose how USB meets the clocks; called when either rate changes.
static void update_bridge(void) {
    bridge_t b = usb_fs == clock_fs ? BRIDGE_DIRECT : (rate_ok(clock_fs) ? BRIDGE_RESAMPLE : BRIDGE_MUTE);
    if (b == BRIDGE_RESAMPLE) {
        rs_setup(&rs_play, usb_fs, clock_fs);
        rs_setup(&rs_rec, clock_fs, usb_fs);
    }
    bridge = b;
    engine_params.usb_mute = b == BRIDGE_MUTE;
    st.usb_fs = usb_fs;
    st.clock_fs = clock_fs;
    st.resampling = b == BRIDGE_RESAMPLE;
    st.ok = b != BRIDGE_MUTE;
}

void usb_audio_init(void) {
    rs_tables_init();
    update_bridge();
    apply_format();
    engine_usb_rec_ch = cfg_rec;
    engine_usb_play_ch = cfg_play;
    tusb_rhport_init_t dev_init = { .role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO };
    tusb_init(0, &dev_init);
    started = true;
}

bool usb_audio_reconfigure(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes, char *err, size_t cap) {
    if (bytes != 2 && bytes != 3) { snprintf(err, cap, "bits must be 16 or 24"); return false; }
    if ((rec_ch != 0 && rec_ch != 2) || (play_ch != 0 && play_ch != 2) || (rec_ch == 0 && play_ch == 0)) {
        snprintf(err, cap, "channels: rec 0 or 2, play 0 or 2 (stereo), not both 0");
        return false;
    }
    if (!usb_config_valid(rec_ch, play_ch, bytes)) {
        snprintf(err, cap, "too much bandwidth: rec %lu + play %lu bytes/ms (max %u each, %u total)",
                 (unsigned long)usb_config_bytes(rec_ch, bytes), (unsigned long)usb_config_bytes(play_ch, bytes),
                 USB_EP_MAX_BYTES, USB_BUDGET_BYTES);
        return false;
    }
    settings.usb_rec_ch = rec_ch;
    settings.usb_play_ch = play_ch;
    settings.usb_bytes = bytes;
    settings_mark_dirty();
    hw_refresh_presence();
    mixer_apply();
    if (!started) return true;

    // Stop the engine using the rings, drop off the bus, reconnect later.
    engine_usb_play_active = false;
    engine_usb_rec_ch = 0;
    engine_usb_play_ch = 0;
    tud_disconnect();
    st.reconfiguring = true;
    st.play_streaming = st.rec_streaming = false;
    reconnect_at = make_timeout_time_ms(500);
    return true;
}

// ---------------------------------------------------------------------------
// Device state callbacks
// ---------------------------------------------------------------------------
void tud_mount_cb(void) { st.mounted = true; }
void tud_umount_cb(void) {
    st.mounted = false;
    st.play_streaming = st.rec_streaming = false;
    engine_usb_play_active = false;
}
void tud_suspend_cb(bool remote_wakeup_en) { (void)remote_wakeup_en; }
void tud_resume_cb(void) {}

// ---------------------------------------------------------------------------
// Clock source requests: 44.1 or 48 kHz, chosen by the computer
// ---------------------------------------------------------------------------
bool tud_audio_get_req_entity_cb(uint8_t rhport, const tusb_control_request_t *p_request) {
    const audio_control_request_t *req = (const audio_control_request_t *)p_request;
    if (req->bEntityID != UAC2_ENTITY_CLOCK) return false;

    if (req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ) {
        if (req->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_4_t cur = { .bCur = (int32_t)tu_htole32(usb_fs) };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &cur, sizeof cur);
        }
        if (req->bRequest == AUDIO_CS_REQ_RANGE) {
            audio_control_range_4_n_t(2) range = {
                .wNumSubRanges = tu_htole16(2),
                .subrange[0] = { (int32_t)USB_FS_44K, (int32_t)USB_FS_44K, 0 },
                .subrange[1] = { (int32_t)AUDIO_FS, (int32_t)AUDIO_FS, 0 },
            };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &range, sizeof range);
        }
    } else if (req->bControlSelector == AUDIO_CS_CTRL_CLK_VALID && req->bRequest == AUDIO_CS_REQ_CUR) {
        audio_control_cur_1_t valid = { .bCur = 1 };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &valid, sizeof valid);
    }
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, const tusb_control_request_t *p_request, uint8_t *buf) {
    (void)rhport;
    const audio_control_request_t *req = (const audio_control_request_t *)p_request;
    if (req->bEntityID == UAC2_ENTITY_CLOCK && req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ &&
        req->bRequest == AUDIO_CS_REQ_CUR && req->wLength == sizeof(audio_control_cur_4_t)) {
        uint32_t fs = (uint32_t)tu_le32toh(((const audio_control_cur_4_t *)buf)->bCur);
        if (!rate_ok(fs)) return false;
        if (fs != usb_fs) {
            usb_fs = fs;
            update_bridge();
            fill_avg_q4 = 0;
            st.feedback_16_16 = FB_NOMINAL(usb_fs);
            printf("usb: computer chose %lu Hz\n", (unsigned long)usb_fs);
        }
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Streaming interface changes
// ---------------------------------------------------------------------------
static void set_stream(uint8_t itf, uint8_t alt) {
    if (itf == usb_itf_play) {
        st.play_streaming = alt != 0;
        if (!st.play_streaming) engine_usb_play_active = false;   // until prefilled again
        fill_avg_q4 = 0;
    } else if (itf == usb_itf_rec) {
        st.rec_streaming = alt != 0;
        // Drop stale record data so the computer starts with fresh audio.
        spsc_skip(&usb_rec_ring, spsc_count(&usb_rec_ring));
    }
}

bool tud_audio_set_itf_cb(uint8_t rhport, const tusb_control_request_t *p_request) {
    (void)rhport;
    set_stream(tu_u16_low(tu_le16toh(p_request->wIndex)), tu_u16_low(tu_le16toh(p_request->wValue)));
    if (tu_u16_low(tu_le16toh(p_request->wIndex)) == usb_itf_play) {
        st.feedback_16_16 = FB_NOMINAL(usb_fs);
        tud_audio_n_fb_set(0, st.feedback_16_16);
        if (bridge == BRIDGE_RESAMPLE) rs_setup(&rs_play, usb_fs, clock_fs);
    }
    return true;
}

bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, const tusb_control_request_t *p_request) {
    (void)rhport;
    set_stream(tu_u16_low(tu_le16toh(p_request->wIndex)), 0);
    return true;
}

// ---------------------------------------------------------------------------
// Feedback
// ---------------------------------------------------------------------------
void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf, audio_feedback_params_t *p) {
    (void)func_id; (void)alt_itf;
    p->method = AUDIO_FEEDBACK_METHOD_DISABLED;   // we set the value ourselves
    p->sample_freq = usb_fs;
}

bool tud_audio_feedback_format_correction_cb(uint8_t func_id) {
    (void)func_id;
    // macOS needs 10.14 at Full Speed; Windows and Linux take 16.16.
    return usb_host_os_guess() == HOST_OS_MACOS;
}

static void update_feedback(void) {
    if (!cfg_play) return;
    uint32_t fill = spsc_count(&usb_play_ring) / cfg_play;
    st.play_fill_frames = fill;
    if (engine_params.usb_mute) {
        // USB can't follow the clocks (S/PDIF master at another rate): the
        // engine discards playback, so the fill level means nothing. Ask for
        // the nominal rate.
        fill_avg_q4 = (int32_t)PLAY_TARGET_FRAMES * 256;
        st.feedback_16_16 = FB_NOMINAL(usb_fs);
        tud_audio_n_fb_set(0, st.feedback_16_16);
        return;
    }
    // First-order low-pass on the fill level (time constant ~16 updates).
    fill_avg_q4 += (int32_t)(fill * 16u) - fill_avg_q4 / 16;
    int32_t avg = fill_avg_q4 / 256;   // frames
    int32_t err = (int32_t)PLAY_TARGET_FRAMES - avg;
    int32_t adj = err * FB_GAIN;
    if (adj > (int32_t)FB_LIMIT) adj = FB_LIMIT;
    if (adj < -(int32_t)FB_LIMIT) adj = -(int32_t)FB_LIMIT;
    st.feedback_16_16 = (uint32_t)((int32_t)FB_NOMINAL(usb_fs) + adj);
    tud_audio_n_fb_set(0, st.feedback_16_16);
}

void tud_audio_fb_done_cb(uint8_t func_id) {
    (void)func_id;
    update_feedback();
}

// ---------------------------------------------------------------------------
// Playback data
// ---------------------------------------------------------------------------
bool tud_audio_rx_done_pre_read_cb(uint8_t rhport, uint16_t n_bytes, uint8_t func_id,
                                   uint8_t ep_out, uint8_t alt) {
    (void)rhport; (void)func_id; (void)ep_out; (void)alt;
    uint8_t buf[MIXER_EP_OUT_SZ];
    uint16_t n = tud_audio_read(buf, n_bytes < sizeof buf ? n_bytes : sizeof buf);
    if (st.reconfiguring || cfg_play == 0 || engine_usb_play_ch != cfg_play) return true;   // ring not ours right now
    uint32_t samples = n / cfg_bytes;
    samples -= samples % cfg_play;
    if (samples > sizeof tmp_samples / sizeof tmp_samples[0]) samples = sizeof tmp_samples / sizeof tmp_samples[0];

    for (uint32_t i = 0; i < samples; i++) {
        const uint8_t *p = &buf[i * cfg_bytes];
        tmp_samples[i] = cfg_bytes == 3
            ? (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24))
            : (int32_t)(((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 24));
    }
    const int32_t *src = tmp_samples;
    if (bridge == BRIDGE_RESAMPLE && cfg_play == 2) {
        samples = 2u * rs_process(&rs_play, tmp_samples, samples / 2u, rs_buf, sizeof rs_buf / sizeof rs_buf[0] / 2u);
        src = rs_buf;
    }
    if (spsc_space(&usb_play_ring) >= samples) {
        spsc_write(&usb_play_ring, src, samples);
    } else {
        st.play_dropped += samples;
    }
    // Start the engine consuming only once the ring has been prefilled.
    if (!engine_usb_play_active && spsc_count(&usb_play_ring) >= PLAY_TARGET_FRAMES * cfg_play)
        engine_usb_play_active = true;
    return true;
}

// ---------------------------------------------------------------------------
// Record data (called from the main loop)
// ---------------------------------------------------------------------------
void usb_audio_task(void) {
    // Follow the mixer's clock rate (S/PDIF master or not).
    spdif_status_t sp;
    spdif_status(&sp);
    uint32_t cfs = sp.master ? sp.fs : AUDIO_FS;
    if (cfs != clock_fs) {
        clock_fs = cfs;
        update_bridge();
    }
    if (st.reconfiguring) {
        // Engine stopped using the rings (counts are 0): flush ours, then come back.
        spsc_skip(&usb_rec_ring, spsc_count(&usb_rec_ring));
        if (time_reached(reconnect_at)) {
            apply_format();
            engine_usb_rec_ch = cfg_rec;
            engine_usb_play_ch = cfg_play;
            st.reconfiguring = false;
            tud_connect();
            printf("usb: reconnected as %u in / %u out, %u-bit\n", cfg_rec, cfg_play, cfg_bytes * 8u);
        }
        return;
    }
    uint32_t avail = spsc_count(&usb_rec_ring);
    if (!st.rec_streaming || !st.mounted || cfg_rec == 0) {
        if (avail) spsc_skip(&usb_rec_ring, avail);
        return;
    }
    const uint32_t frame_samples = cfg_rec;
    const uint32_t sb = cfg_bytes;
    // Room for the resampler's extra output (160/147) in the packet buffer.
    const uint32_t max_frames = (sizeof pkt_buf / (frame_samples * sb)) * 147u / 160u - 2u;
    while (avail >= frame_samples) {
        uint32_t frames = avail / frame_samples;
        if (frames > max_frames) frames = max_frames;
        uint32_t n = frames * frame_samples;
        spsc_read(&usb_rec_ring, tmp_samples, n);
        const int32_t *src = tmp_samples;
        uint32_t m = n;
        if (bridge == BRIDGE_RESAMPLE && frame_samples == 2) {
            m = 2u * rs_process(&rs_rec, tmp_samples, frames, rs_buf, sizeof rs_buf / sizeof rs_buf[0] / 2u);
            src = rs_buf;
        }
        uint8_t *q = pkt_buf;
        for (uint32_t i = 0; i < m; i++) {
            uint32_t v = (uint32_t)src[i];
            if (sb == 3) *q++ = (uint8_t)(v >> 8);
            *q++ = (uint8_t)(v >> 16);
            *q++ = (uint8_t)(v >> 24);
        }
        uint16_t bytes = (uint16_t)(m * sb);
        uint16_t written = tud_audio_write(pkt_buf, bytes);
        if (written < bytes) st.rec_dropped += (bytes - written) / sb;
        avail -= n;
    }
}
