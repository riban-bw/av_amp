// USB audio bridging between TinyUSB (core 0) and the audio engine (core 1),
// plus run-time selection of the USB channel counts and sample size.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool mounted;
    bool play_streaming;
    bool rec_streaming;
    bool reconfiguring;
    uint32_t play_fill_frames;   // computer -> mixer ring level
    uint32_t feedback_16_16;     // last feedback value sent
    uint32_t rec_dropped;        // record samples dropped (TinyUSB FIFO full)
    uint32_t play_dropped;       // playback samples dropped (ring full)
    uint32_t usb_fs;             // rate the computer chose (44100 or 48000)
    uint32_t clock_fs;           // the mixer's clock rate
    bool resampling;             // the two differ: resampled 147:160
    bool ok;                     // USB audio runs (false: the clocks are at another rate)
} usb_audio_status_t;

void usb_audio_init(void);       // uses settings.usb_*
void usb_audio_task(void);       // call often from the core-0 loop
const usb_audio_status_t *usb_audio_status(void);

// Bytes per 1 ms USB frame for a configuration (payload, worst-case packet).
uint32_t usb_config_bytes(uint8_t ch, uint8_t bytes);

// True if the configuration fits the endpoint and Full Speed bandwidth limits.
bool usb_config_valid(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes);

// Validate, store in settings and re-enumerate with the new format.
// On failure returns false with a reason in `err`.
bool usb_audio_reconfigure(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes, char *err, size_t cap);
