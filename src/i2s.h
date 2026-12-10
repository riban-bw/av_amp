// I2S capture/playback for 4 ADC lines, the DIR9001's S/PDIF data line and 3 DAC
// lines (5.1): one PIO state machine and one endless DMA ring each (the four ADC
// lines share one machine). The clocks come from
// the mux U5: the Pico's own (PIO2: SCKI 256 fs, BCK 64 fs, LRCK) or the DIR9001's.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"

// Raw rings, aligned to their size for DMA address wrapping.
// Receive: RX_WORDS_PER_FRAME words per frame, each 8 bit-times x 4 lines
// (first bit-time in the top nibble; line n = bit n of each nibble).
// Transmit: one ring per DAC, TX_WORDS_PER_FRAME words per frame: left sample,
// right sample. All three machines start in the same cycle, so the rings are read
// in step and i2s_tx_frame_pos() (DAC 1's) applies to all.
extern uint32_t i2s_rx_ring[RX_RING_WORDS];
extern uint32_t i2s_tx_ring[N_DAC][TX_RING_WORDS];
// S/PDIF: same layout as i2s_rx_ring; only line 0 (bit 0 of each nibble) is data.
// Written in step with i2s_rx_ring (both machines start together).
extern uint32_t i2s_spdif_ring[RX_RING_WORDS];

void i2s_init(void);       // configure PIO + DMA (state machines not started; clock pins held low)
void i2s_start(void);      // start the clocks, then the data machines (each waits for a frame)
// After a clock-master change: stop the data machines and DMA, rewind the rings
// and start them together again (the clock change may have torn a frame).
// The output should be muted: core 1 sees the positions jump.
void i2s_restart(void);

// Current DMA positions in frames (0 .. RING_FRAMES-1). RAM-resident.
uint32_t i2s_rx_frame_pos(void);
uint32_t i2s_tx_frame_pos(void);

// True if LRCK is toggling (a clock master is running).
bool i2s_clock_present(void);
