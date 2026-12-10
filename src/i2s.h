// I2S capture/playback for 8 ADC and 8 DAC data lines: one PIO state machine
// per direction (slave to BCK/LRCK) and one endless DMA ring each.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"

// Raw rings: per frame RAW_WORDS_PER_FRAME words, each holding 4 bit-times x
// 8 lines (first bit-time in the top byte; line n = bit n of each byte).
// Aligned to their size for DMA address wrapping.
extern uint32_t i2s_rx_ring[RING_WORDS];
extern uint32_t i2s_tx_ring[RING_WORDS];

void i2s_init(void);       // configure PIO + DMA (state machines not started)
void i2s_start(void);      // start both machines; each waits for the next frame

// Current DMA positions in frames (0 .. RING_FRAMES-1). RAM-resident.
uint32_t i2s_rx_frame_pos(void);
uint32_t i2s_tx_frame_pos(void);

// True if LRCK is toggling (clock master present).
bool i2s_clock_present(void);
