#include "hw.h"
#include "board_config.h"
#include "mixer.h"
#include "settings.h"

void hw_refresh_presence(void) {
    for (int i = 0; i < (int)N_LINE; i++) mixer_in_present[IN_LINE0 + (uint32_t)i] = true;   // the TV: spdif.c
    mixer_in_present[IN_USB] = settings.usb_play_ch != 0;
}
