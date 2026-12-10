// TinyUSB configuration: composite UAC2 (async, Full Speed) + CDC console.
#pragma once

#include "board_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_TUSB_RHPORT0_MODE       OPT_MODE_DEVICE
#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS                 OPT_OS_PICO
#endif
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN          __attribute__((aligned(4)))
#define CFG_TUD_ENDPOINT0_SIZE      64

#define CFG_TUD_AUDIO               1
#define CFG_TUD_CDC                 1
#define CFG_TUD_MSC                 0
#define CFG_TUD_HID                 0
#define CFG_TUD_MIDI                0
#define CFG_TUD_VENDOR              0

// ---- CDC console ----
#define CFG_TUD_CDC_RX_BUFSIZE      256
#define CFG_TUD_CDC_TX_BUFSIZE      2048
#define CFG_TUD_CDC_EP_BUFSIZE      64

// ---- Audio ----
// Descriptor length is defined in usb_descriptors.h
#include "usb_descriptors.h"
#define CFG_TUD_AUDIO_FUNC_1_DESC_LEN           usb_uac2_desc_len   // run-time: layout dependent
#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT           2
#define CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ        64

#define CFG_TUD_AUDIO_ENABLE_EP_IN              1
#define CFG_TUD_AUDIO_ENABLE_EP_OUT             1
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP        1
#define CFG_TUD_AUDIO_EP_IN_FLOW_CONTROL        1

// Endpoint sizes are chosen at run time (usbcfg); buffers are sized for the
// largest packet any valid configuration can use.
#define MIXER_EP_IN_SZ   USB_EP_MAX_BYTES
#define MIXER_EP_OUT_SZ  USB_EP_MAX_BYTES

#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX       MIXER_EP_IN_SZ
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ    (MIXER_EP_IN_SZ * 4)   // flow control holds it half full
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX      MIXER_EP_OUT_SZ
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ   (MIXER_EP_OUT_SZ * 4)

#ifdef __cplusplus
}
#endif
