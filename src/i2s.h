// I2S capture/playback for 4 ADC lines and 3 DAC lines (5.1), and the two
// digital input receivers (optical, ARC): one PIO state machine and one endless
// DMA ring each (the four ADC lines share one machine). The Pico makes every
// clock (PIO2: SCKI 256 fs, BCK 64 fs, LRCK at 48 kHz).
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
// Digital input receivers (SP_OPT, SP_ARC): one bit per unit interval, 4 words
// per S/PDIF frame (i2s_programs.h), at the source's own rate.
extern uint32_t i2s_sp_ring[N_SPDIF][SP_RING_WORDS];

void i2s_init(void);       // configure PIO + DMA (state machines not started; clock pins held low)
void i2s_start(void);      // start the clocks, then the data machines (each waits for a frame)

// Receiver rate settings (each covers its neighbours: spdif.c hunts between them).
typedef enum { SP_RATE_32K, SP_RATE_44K1, SP_RATE_48K, SP_RATE_88K2, SP_RATE_96K, SP_RATES } sp_rate_t;
extern const uint32_t sp_rate_hz[SP_RATES];
// Set a receiver's rate (restarts its machine; its ring carries on).
void i2s_sp_set_rate(uint32_t n, sp_rate_t r);
// A receiver's DMA write position in words (0 .. SP_RING_WORDS-1). RAM-resident.
uint32_t i2s_sp_word_pos(uint32_t n);

// Current DMA positions in frames (0 .. RING_FRAMES-1). RAM-resident.
uint32_t i2s_rx_frame_pos(void);
uint32_t i2s_tx_frame_pos(void);

// True if LRCK is toggling (a clock master is running).
bool i2s_clock_present(void);
