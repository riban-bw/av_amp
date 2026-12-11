// Prints the I2S PIO programs exactly as the firmware builds them.
#include <stdio.h>
#include "i2s_programs.h"
int main(void) {
    uint16_t rx[I2S_PROG_LEN], tx[I2S_PROG_LEN], scki[CLK_SCKI_PROG_LEN], bck[CLK_BCK_PROG_LEN], sp[SPDIF_RX_PROG_LEN];
    i2s_build_programs(rx, tx, PIN_BCK);
    i2s_build_clock_programs(scki, bck);
    i2s_build_spdif_program(sp);
    printf("{\"bclk\":%u,\"fs\":%u,\"loop\":%u,\"rx_lanes\":%u,\"tx_lanes\":%u,\"rx\":[", PIN_BCK, PIN_LRCK,
           I2S_FRAME_LOOP_COUNT, I2S_RX_LANES, I2S_TX_LANES);
    for (int i = 0; i < I2S_PROG_LEN; i++) printf("%s%u", i ? "," : "", rx[i]);
    printf("],\"tx\":[");
    for (int i = 0; i < I2S_PROG_LEN; i++) printf("%s%u", i ? "," : "", tx[i]);
    printf("],\"scki\":[");
    for (int i = 0; i < CLK_SCKI_PROG_LEN; i++) printf("%s%u", i ? "," : "", scki[i]);
    printf("],\"bck\":[");
    for (int i = 0; i < CLK_BCK_PROG_LEN; i++) printf("%s%u", i ? "," : "", bck[i]);
    printf("],\"spdif\":[");
    for (int i = 0; i < SPDIF_RX_PROG_LEN; i++) printf("%s%u", i ? "," : "", sp[i]);
    printf("],\"sys_hz\":%u,\"rate\":%u}\n", AUDIO_SYS_CLK_HZ, AUDIO_FS);
    return 0;
}
