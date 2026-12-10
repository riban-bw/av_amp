// USB descriptors: UAC2 audio interface (configurable record/playback channel
// counts, 16/24-bit, 48 kHz, asynchronous) + CDC serial console. The
// configuration descriptor is assembled at run time from the saved layout.

#include <string.h>
#include "tusb.h"
#include "pico/unique_id.h"
#include "board_config.h"
#include "usb_descriptors.h"

#define TERM_TYPE_LINE_CONNECTOR 0x0603   // external terminal: line connector

// ---------------------------------------------------------------------------
// Host OS guessing (after the TinyUSB uac2_speaker_fb example, MIT licence).
// Windows asks Device, Config, BOS; Linux Device, BOS, Config;
// macOS Device, String, then Config/BOS.
// ---------------------------------------------------------------------------
static uint8_t req_seq[2];
static int req_idx;

static void note_request(uint8_t type) {
    if (req_idx == 0 || (req_idx == 1 && req_seq[0] != type)) req_seq[req_idx++] = type;
}

host_os_t usb_host_os_guess(void) {
    if (req_idx < 2) return HOST_OS_UNKNOWN;
    if (req_seq[0] == TUSB_DESC_BOS && req_seq[1] == TUSB_DESC_CONFIGURATION) return HOST_OS_LINUX;
    if (req_seq[0] == TUSB_DESC_CONFIGURATION && req_seq[1] == TUSB_DESC_BOS) return HOST_OS_WINDOWS;
    if (req_seq[0] == TUSB_DESC_STRING) return HOST_OS_MACOS;
    return HOST_OS_UNKNOWN;
}

// ---------------------------------------------------------------------------
// Device descriptor
// ---------------------------------------------------------------------------
static tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0201,                       // 2.01 so hosts ask for BOS
    .bDeviceClass = TUSB_CLASS_MISC,        // IAD composite
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0100,          // low byte encodes the audio format (see build)
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_cb(void) {
    req_idx = 0;
    return (const uint8_t *)&desc_device;
}

// ---------------------------------------------------------------------------
// BOS descriptor (empty; present so the OS-guessing heuristic works)
// ---------------------------------------------------------------------------
static const uint8_t desc_bos[] = { TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN, 0) };

const uint8_t *tud_descriptor_bos_cb(void) {
    note_request(TUSB_DESC_BOS);
    return desc_bos;
}

// ---------------------------------------------------------------------------
// Configuration descriptor
// ---------------------------------------------------------------------------
enum { STR_LANG, STR_MANUF, STR_PRODUCT, STR_SERIAL, STR_AUDIO, STR_PLAY, STR_REC, STR_CDC };

#define ISO_ASYNC_DATA ((uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS | TUSB_ISO_EP_ATT_DATA))

// Worst case: both directions present.
#define AUDIO_FN_MAX_LEN (TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN \
    + TUD_AUDIO_DESC_CLK_SRC_LEN + 2 * TUD_AUDIO_DESC_INPUT_TERM_LEN + 2 * TUD_AUDIO_DESC_OUTPUT_TERM_LEN \
    + 2 * (2 * TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN + TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN \
           + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN) \
    + TUD_AUDIO_DESC_STD_AS_ISO_FB_EP_LEN)
#define CONFIG_MAX_LEN (TUD_CONFIG_DESC_LEN + AUDIO_FN_MAX_LEN + TUD_CDC_DESC_LEN)

static uint8_t desc_configuration[CONFIG_MAX_LEN];
static uint16_t desc_len;
uint16_t usb_uac2_desc_len;
uint8_t usb_itf_play = ITF_NONE;
uint8_t usb_itf_rec = ITF_NONE;

// Append one descriptor (a brace list of bytes) to desc_configuration.
#define PUT(...) do { const uint8_t seg_[] = { __VA_ARGS__ }; \
    memcpy(&desc_configuration[desc_len], seg_, sizeof seg_); desc_len += sizeof seg_; } while (0)

void usb_descriptors_build(uint8_t rec_ch, uint8_t play_ch, uint8_t bytes) {
    const uint16_t ep_out = (uint16_t)TUD_AUDIO_EP_SIZE(AUDIO_FS, bytes, play_ch);
    const uint16_t ep_in = (uint16_t)TUD_AUDIO_EP_SIZE(AUDIO_FS, bytes, rec_ch);
    const uint8_t bits = (uint8_t)(bytes * 8u);
    const uint32_t play_cfg = play_ch == 2 ? (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT)
                                           : AUDIO_CHANNEL_CONFIG_NON_PREDEFINED;
    const uint8_t n_as = (uint8_t)((play_ch ? 1 : 0) + (rec_ch ? 1 : 0));
    uint8_t itf = ITF_NUM_AUDIO_CONTROL + 1;
    usb_itf_play = play_ch ? itf++ : ITF_NONE;
    usb_itf_rec = rec_ch ? itf++ : ITF_NONE;
    const uint8_t itf_cdc = itf;
    const uint8_t itf_total = (uint8_t)(itf_cdc + 2);

    const uint16_t ac_len = (uint16_t)(TUD_AUDIO_DESC_CLK_SRC_LEN +
        n_as * (TUD_AUDIO_DESC_INPUT_TERM_LEN + TUD_AUDIO_DESC_OUTPUT_TERM_LEN));
    const uint16_t as_len = (uint16_t)(2 * TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN +
        TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN);
    usb_uac2_desc_len = (uint16_t)(TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN +
        ac_len + n_as * as_len + (play_ch ? TUD_AUDIO_DESC_STD_AS_ISO_FB_EP_LEN : 0));
    const uint16_t total = (uint16_t)(TUD_CONFIG_DESC_LEN + usb_uac2_desc_len + TUD_CDC_DESC_LEN);

    desc_len = 0;
    PUT(TUD_CONFIG_DESCRIPTOR(1, itf_total, 0, total, 0x00, 100));

    // ---- Audio function ----
    PUT(TUD_AUDIO_DESC_IAD(ITF_NUM_AUDIO_CONTROL, (uint8_t)(1 + n_as), STR_AUDIO));
    PUT(TUD_AUDIO_DESC_STD_AC(ITF_NUM_AUDIO_CONTROL, 0, STR_AUDIO));
    PUT(TUD_AUDIO_DESC_CS_AC(0x0200, AUDIO_FUNC_IO_BOX, ac_len, 0x00));
    PUT(TUD_AUDIO_DESC_CLK_SRC(UAC2_ENTITY_CLOCK, AUDIO_CLOCK_SOURCE_ATT_INT_PRO_CLK,
                               (AUDIO_CTRL_RW << AUDIO_CLOCK_SOURCE_CTRL_CLK_FRQ_POS) |
                               (AUDIO_CTRL_R << AUDIO_CLOCK_SOURCE_CTRL_CLK_VAL_POS),
                               0, 0));
    if (play_ch) {   // USB streaming -> line connector (mixer USB inputs)
        PUT(TUD_AUDIO_DESC_INPUT_TERM(UAC2_ENTITY_PLAY_IT, AUDIO_TERM_TYPE_USB_STREAMING, 0, UAC2_ENTITY_CLOCK,
                                      play_ch, play_cfg, 0, 0, 0));
        PUT(TUD_AUDIO_DESC_OUTPUT_TERM(UAC2_ENTITY_PLAY_OT, TERM_TYPE_LINE_CONNECTOR, 0, UAC2_ENTITY_PLAY_IT,
                                       UAC2_ENTITY_CLOCK, 0, 0));
    }
    if (rec_ch) {    // line connector (mixer USB outputs) -> USB streaming
        PUT(TUD_AUDIO_DESC_INPUT_TERM(UAC2_ENTITY_REC_IT, TERM_TYPE_LINE_CONNECTOR, 0, UAC2_ENTITY_CLOCK,
                                      rec_ch, AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0, 0, 0));
        PUT(TUD_AUDIO_DESC_OUTPUT_TERM(UAC2_ENTITY_REC_OT, AUDIO_TERM_TYPE_USB_STREAMING, 0, UAC2_ENTITY_REC_IT,
                                       UAC2_ENTITY_CLOCK, 0, 0));
    }
    if (play_ch) {
        PUT(TUD_AUDIO_DESC_STD_AS_INT(usb_itf_play, 0, 0, STR_PLAY));
        PUT(TUD_AUDIO_DESC_STD_AS_INT(usb_itf_play, 1, 2, STR_PLAY));
        PUT(TUD_AUDIO_DESC_CS_AS_INT(UAC2_ENTITY_PLAY_IT, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I,
                                     AUDIO_DATA_FORMAT_TYPE_I_PCM, play_ch, play_cfg, 0));
        PUT(TUD_AUDIO_DESC_TYPE_I_FORMAT(bytes, bits));
        PUT(TUD_AUDIO_DESC_STD_AS_ISO_EP(EP_AUDIO_PLAY_OUT, ISO_ASYNC_DATA, ep_out, 1));
        PUT(TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE,
                                        AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 1));
        PUT(TUD_AUDIO_DESC_STD_AS_ISO_FB_EP(EP_AUDIO_FB_IN, 4, 1));
    }
    if (rec_ch) {
        PUT(TUD_AUDIO_DESC_STD_AS_INT(usb_itf_rec, 0, 0, STR_REC));
        PUT(TUD_AUDIO_DESC_STD_AS_INT(usb_itf_rec, 1, 1, STR_REC));
        PUT(TUD_AUDIO_DESC_CS_AS_INT(UAC2_ENTITY_REC_OT, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I,
                                     AUDIO_DATA_FORMAT_TYPE_I_PCM, rec_ch, AUDIO_CHANNEL_CONFIG_NON_PREDEFINED, 0));
        PUT(TUD_AUDIO_DESC_TYPE_I_FORMAT(bytes, bits));
        PUT(TUD_AUDIO_DESC_STD_AS_ISO_EP(EP_AUDIO_REC_IN, ISO_ASYNC_DATA, ep_in, 1));
        PUT(TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE,
                                        AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 1));
    }

    // ---- CDC console ----
    PUT(TUD_CDC_DESCRIPTOR(itf_cdc, STR_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64));
    hard_assert(desc_len == total);

    // Hosts (Windows especially) cache descriptors per VID/PID/bcdDevice, so the
    // layout is encoded in bcdDevice: 0x01RP with R/P = rec/play channels (hex
    // digit, 0 = direction absent); 16-bit mode uses PID + 0x100.
    desc_device.bcdDevice = (uint16_t)(0x0100u | ((rec_ch & 0x0Fu) << 4) | (play_ch & 0x0Fu));
    desc_device.idProduct = bytes == 2 ? (uint16_t)(USB_PID | 0x0100u) : USB_PID;
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    note_request(TUSB_DESC_CONFIGURATION);
    return desc_configuration;
}

// ---------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------
static const char *const strings[] = {
    [STR_MANUF] = "Pico Mixer Project",
    [STR_PRODUCT] = DEVICE_NAME,
    [STR_AUDIO] = DEVICE_NAME,
    [STR_PLAY] = DEVICE_NAME " Playback",
    [STR_REC] = DEVICE_NAME " Record",
    [STR_CDC] = DEVICE_NAME " Console",
};

static uint16_t desc_str[33];

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    note_request(TUSB_DESC_STRING);
    size_t n;
    if (index == STR_LANG) {
        desc_str[1] = 0x0409;
        n = 1;
    } else if (index == STR_SERIAL) {
        char id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
        pico_get_unique_board_id_string(id, sizeof id);
        n = strlen(id);
        for (size_t i = 0; i < n; i++) desc_str[1 + i] = (uint8_t)id[i];
    } else {
        if (index >= sizeof(strings) / sizeof(strings[0]) || !strings[index]) return NULL;
        const char *s = strings[index];
        n = strlen(s);
        if (n > 32) n = 32;
        for (size_t i = 0; i < n; i++) desc_str[1 + i] = (uint8_t)s[i];
    }
    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return desc_str;
}
