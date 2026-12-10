// I2S slave PIO programs for 8 parallel data lines, assembled at run time.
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
