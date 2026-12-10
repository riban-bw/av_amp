// Prints the I2S PIO programs exactly as the firmware builds them.
#include <stdio.h>
#include "i2s_programs.h"
int main(void) {
    uint16_t rx[I2S_PROG_LEN], tx[I2S_PROG_LEN];
    i2s_build_programs(rx, tx, PIN_BCK);
    printf("{\"bclk\":%u,\"fs\":%u,\"loop\":%u,\"lanes\":%u,\"rx\":[", PIN_BCK, PIN_LRCK, I2S_FRAME_LOOP_COUNT, I2S_LANES);
    for (int i = 0; i < I2S_PROG_LEN; i++) printf("%s%u", i ? "," : "", rx[i]);
    printf("],\"tx\":[");
    for (int i = 0; i < I2S_PROG_LEN; i++) printf("%s%u", i ? "," : "", tx[i]);
    printf("]}\n");
    return 0;
}
