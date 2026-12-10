// I2S PIO programs (4 ADC lines in, 1 DAC line out, and the clock generator), assembled at run time.
// Kept free of other SDK dependencies so host tests run the same code.
#pragma once

#include <stdint.h>
#include "board_config.h"
#include "hardware/pio_instructions.h"

#define I2S_PROG_LEN 17
// Loop count preloaded into Y: bit-times per frame, minus the separately
// handled last bit, minus one for jmp x--.
#define I2S_FRAME_LOOP_COUNT (I2S_FRAME_BITS - 2u)   // 62

void i2s_build_programs(uint16_t *rx_prog, uint16_t *tx_prog, uint bck_pin);

// Clock master: the Pico makes SCKI (256 fs), BCK (64 fs) and LRCK (fs) from
// clk_sys = 153.6 MHz = 3200 fs. Two state machines in one PIO, started together:
//   SCKI: periods of 12 and 13 cycles alternately (12.288 MHz average); every
//         4 SCKI periods (one BCK, and one modulator clock in the PCM1808) are
//         exactly 50 cycles.
//   BCK/LRCK: side-set pins BCK (bit 0) and LRCK (bit 1); BCK 25 cycles low,
//         25 high; LRCK changes with BCK falling, low for the left 32 bits.
#define CLK_SCKI_PROG_LEN 4
#define CLK_BCK_PROG_LEN  20
#define CLK_SYS_PER_BCK   50u      // clk_sys cycles per bit
void i2s_build_clock_programs(uint16_t *scki_prog, uint16_t *bck_prog);
