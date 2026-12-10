#include "hw.h"
#include "board_config.h"
#include "mixer.h"
#include "settings.h"

void hw_refresh_presence(void) {
    for (uint32_t i = 0; i < N_ADC; i++) mixer_in_present[IN_ADC0 + i] = true;
    mixer_in_present[IN_USB] = settings.usb_play_ch != 0;
}
