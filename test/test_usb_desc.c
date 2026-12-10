// Host test: build the configuration descriptor for every valid USB layout and
// walk it: lengths add up, interface numbering is consistent, endpoint sizes
// match the channel counts, and the audio-function length TinyUSB uses is right.
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#define hard_assert assert
#include "../src/usb_descriptors.c"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool valid(int r, int p, int b) {   // same rule as usb_config_valid()
    if ((r != 0 && r != 2) || (p != 0 && p != 2) || (r == 0 && p == 0)) return false;   // stereo or off
    int in = 49 * b * r, out = 49 * b * p;
    return in <= USB_EP_MAX_BYTES && out <= USB_EP_MAX_BYTES && in + out <= USB_BUDGET_BYTES;
}

int main(void) {
    int layouts = 0;
    for (int b = 2; b <= 3; b++)
    for (int r = 0; r <= (int)USB_REC_MAX; r++)
    for (int p = 0; p <= (int)USB_PLAY_MAX; p++) {
        if (!valid(r, p, b)) continue;
        layouts++;
        usb_descriptors_build((uint8_t)r, (uint8_t)p, (uint8_t)b);
        const uint8_t *d = desc_configuration;
        uint16_t total = (uint16_t)(d[2] | d[3] << 8);
        CHECK(total == desc_len, "%d/%d/%d total %u vs %u", r, p, b, total, desc_len);
        int n_itf_cfg = d[4], itf_seen = 0, max_itf = -1;
        int ep_out = -1, ep_in = -1, fb = 0, audio_end = -1, as_alt1 = 0;
        uint16_t ac_total = 0; int ac_start = -1, ac_end = 0;
        for (int i = 0; i < total;) {
            int len = d[i], type = d[i + 1];
            CHECK(len >= 2 && i + len <= total, "%d/%d/%d bad descriptor at %d", r, p, b, i);
            if (len < 2) break;
            if (type == TUSB_DESC_INTERFACE) {
                int num = d[i + 2], alt = d[i + 3], cls = d[i + 5];
                if (alt == 0) itf_seen++;
                if (num > max_itf) max_itf = num;
                if (cls == TUSB_CLASS_AUDIO && alt == 1) as_alt1++;
                if (cls == TUSB_CLASS_AUDIO && d[i + 6] == AUDIO_SUBCLASS_CONTROL) ac_start = i + len;
            }
            if (type == TUSB_DESC_CS_INTERFACE && i == ac_start) ac_total = (uint16_t)(d[i + 6] | d[i + 7] << 8);
            if (type == TUSB_DESC_CS_INTERFACE && ac_start >= 0 && i >= ac_start && !ac_end &&
                d[i + 2] >= AUDIO_CS_AC_INTERFACE_INPUT_TERMINAL && d[i + 2] <= AUDIO_CS_AC_INTERFACE_CLOCK_SOURCE)
                ;
            if (type == TUSB_DESC_INTERFACE && ac_start >= 0 && !ac_end && i > ac_start) ac_end = i;
            if (type == TUSB_DESC_ENDPOINT) {
                int addr = d[i + 2], size = d[i + 4] | d[i + 5] << 8;
                if (addr == EP_AUDIO_PLAY_OUT) ep_out = size;
                if (addr == EP_AUDIO_REC_IN) ep_in = size;
                if (addr == EP_AUDIO_FB_IN) fb = 1;
            }
            if (type == TUSB_DESC_INTERFACE_ASSOCIATION && d[i + 4] == TUSB_CLASS_CDC) audio_end = i;
            i += len;
        }
        CHECK(itf_seen == n_itf_cfg && max_itf + 1 == n_itf_cfg, "%d/%d/%d interfaces %d/%d/%d", r, p, b, itf_seen, max_itf, n_itf_cfg);
        CHECK(as_alt1 == (r > 0) + (p > 0), "%d/%d/%d AS interfaces %d", r, p, b, as_alt1);
        CHECK(ep_out == (p ? 49 * b * p : -1), "%d/%d/%d OUT size %d", r, p, b, ep_out);
        CHECK(ep_in == (r ? 49 * b * r : -1), "%d/%d/%d IN size %d", r, p, b, ep_in);
        CHECK(fb == (p > 0), "%d/%d/%d feedback EP %d", r, p, b, fb);
        CHECK(audio_end - TUD_CONFIG_DESC_LEN == usb_uac2_desc_len, "%d/%d/%d audio len %u vs %d", r, p, b,
              usb_uac2_desc_len, audio_end - TUD_CONFIG_DESC_LEN);
        CHECK(ac_end - ac_start == ac_total, "%d/%d/%d AC total %u vs %d", r, p, b, ac_total, ac_end - ac_start);
        CHECK((usb_itf_play != ITF_NONE) == (p > 0) && (usb_itf_rec != ITF_NONE) == (r > 0), "%d/%d/%d itf ids", r, p, b);
    }
    printf("USB descriptors: %d valid layouts built and walked\n", layouts);
    printf(failures ? "%d FAILURE(S)\n" : "ALL USB DESCRIPTOR TESTS PASSED\n", failures);
    return failures != 0;
}
