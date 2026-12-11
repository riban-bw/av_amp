// PIO programs (4 ADC lines in, 1 DAC line out, the clock generator and the
// S/PDIF line receiver), assembled at run time.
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

// S/PDIF line receiver: one state machine per input (the optical receiver, HDMI
// ARC), sharing one program. It follows the biphase-mark signal edge by edge
// and pushes the level of every unit interval (UI, half a bit cell: 128 per
// frame), MSB first, 32 to a word: 4 words per S/PDIF frame. It never decodes
// bits or looks for preambles (spdif_rx.h does that).
//
// Per rate (spdif_rx.h), preloaded: OSR = P (odd: `in osr, 1` pushes a 1),
// X = P - 1, and a clock divider giving K = 2P + 5 cycles per UI.
//
//  0 hi:     in osr, 1            ; a high UI
//  1         mov y, osr
//  2 hpoll:  jmp pin hstill       ; P + 1 polls, every 2 cycles, from 2 after the push
//  3 fell:   mov y, x             ; low: falling edge
//  4 fwait:  jmp y-- fwait        ; P cycles, then the low UI
//  5 lo:     in null, 1           ; a low UI
//  6         mov y, osr
//  7 lpoll:  jmp pin rose
//  8         jmp y-- lpoll
//  9         jmp lo               ; no edge: another low UI, K cycles after the last
// 10 rose:   mov y, x             ; rising edge
// 11 rwait:  jmp y-- rwait        ; (wrap to hi)
// 12 hstill: jmp y-- hpoll
// 13         jmp hi               ; no edge: another high UI
//
// A push either follows the last one by K cycles (no edge) or comes P + 2
// cycles after the poll that saw an edge. So the next edge is due in the
// middle of the polls, and edges up to about P cycles (0.27 UI at 96 kHz, 0.4
// at 48 kHz) early or late are still followed; each one re-times the next UI.
// The longest run without an edge is 3 UI (a preamble).
#define SPDIF_RX_PROG_LEN    14
void i2s_build_spdif_program(uint16_t *prog);
