// USB descriptor layout shared between tusb_config.h and the descriptor code.
#pragma once

#include <stdint.h>

// Interfaces. The audio control interface is always 0; the streaming
// interfaces exist only for directions with channels, so their numbers are
// assigned when the descriptor is built (0xFF = direction absent).
#define ITF_NUM_AUDIO_CONTROL     0
#define ITF_NONE                  0xFFu
extern uint8_t usb_itf_play;   // computer -> mixer
extern uint8_t usb_itf_rec;    // mixer -> computer

// Audio entities
#define UAC2_ENTITY_CLOCK         0x10
#define UAC2_ENTITY_PLAY_IT       0x11   // USB streaming in
#define UAC2_ENTITY_PLAY_OT       0x12   // line out (into the mixer)
#define UAC2_ENTITY_REC_IT        0x21   // line in (from the mixer)
#define UAC2_ENTITY_REC_OT        0x22   // USB streaming out

// Endpoints
#define EP_AUDIO_PLAY_OUT         0x01
#define EP_AUDIO_FB_IN            0x81
#define EP_AUDIO_REC_IN           0x82
#define EP_CDC_NOTIF              0x83
#define EP_CDC_OUT                0x04
#define EP_CDC_IN                 0x84

// Length of the audio function (IAD .. last AS descriptor) of the current
// layout; TinyUSB reads it through CFG_TUD_AUDIO_FUNC_1_DESC_LEN.
extern uint16_t usb_uac2_desc_len;

// Build the configuration descriptor for the given USB audio format. Either
// channel count may be 0 (that direction is left out), but not both.
// Called before tusb_init() and before reconnecting after a change.
void usb_descriptors_build(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes);

// Host OS guess (from descriptor request order), used for feedback format.
typedef enum { HOST_OS_UNKNOWN, HOST_OS_WINDOWS, HOST_OS_LINUX, HOST_OS_MACOS } host_os_t;
host_os_t usb_host_os_guess(void);
