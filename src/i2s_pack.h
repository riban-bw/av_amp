// Bit transposition between raw 4-line PIO receive words and per-channel samples.
// Force-inlined so the core-1 engine stays in RAM; also used by host tests.
//
// Receive layout per frame: 8 words. Word w holds bit-times 8w..8w+7, one per
// nibble, the first in the top nibble; within each nibble, bit n is data line n.
// Bit-times 0..31 are the left slot (MSB first), 32..63 the right slot.
// Sample layout: samples[line * 2 + slot], slot 0 = left, 1 = right.
//
// Transmit (one line) needs no transposition: each frame is the left sample
// then the right sample, shifted out MSB first.
#pragma once

#include <stdint.h>
#include "board_config.h"

// Gather bit n of each nibble of w into one byte, first nibble (top) as the MSB.
static inline __attribute__((always_inline)) uint32_t i2s_lane_byte(uint32_t w, uint32_t n) {
    uint32_t x = (w >> n) & 0x11111111u;    // bit 4j = nibble j
    x = (x | (x >> 3)) & 0x03030303u;       // byte k: bits 0,1 = nibbles 2k, 2k+1
    x = (x | (x >> 6)) & 0x000F000Fu;       // half k: bits 0..3 = nibbles 4k..4k+3
    x = (x | (x >> 12)) & 0x000000FFu;      // bit j = nibble j
    return x;
}

static inline __attribute__((always_inline))
void i2s_unpack_frame(const uint32_t *raw, int32_t *samples) {
    for (uint32_t s = 0; s < I2S_SLOTS; s++) {
        uint32_t acc[I2S_RX_LANES] = {0};
        for (uint32_t g = 0; g < 4; g++) {
            uint32_t w = raw[s * 4 + g];
            for (uint32_t l = 0; l < I2S_RX_LANES; l++) acc[l] = (acc[l] << 8) | i2s_lane_byte(w, l);
        }
        for (uint32_t l = 0; l < I2S_RX_LANES; l++) samples[l * 2 + s] = (int32_t)acc[l];
    }
}

// Line 0 only (the S/PDIF ring): samples[0] = left, samples[1] = right.
static inline __attribute__((always_inline))
void i2s_unpack_lane0(const uint32_t *raw, int32_t *samples) {
    for (uint32_t s = 0; s < I2S_SLOTS; s++) {
        uint32_t acc = 0;
        for (uint32_t g = 0; g < 4; g++) acc = (acc << 8) | i2s_lane_byte(raw[s * 4 + g], 0);
        samples[s] = (int32_t)acc;
    }
}

// The inverse (what the receive PIO produces from given samples). Host tests only.
static inline void i2s_pack_frame(const int32_t *samples, uint32_t *raw) {
    for (uint32_t s = 0; s < I2S_SLOTS; s++) {
        for (uint32_t g = 0; g < 4; g++) {
            uint32_t w = 0;
            for (uint32_t t = 0; t < 8; t++) {          // bit-time within the word
                uint32_t bit = 31 - (g * 8 + t), nib = 0;
                for (uint32_t l = 0; l < I2S_RX_LANES; l++)
                    nib |= (((uint32_t)samples[l * 2 + s] >> bit) & 1u) << l;
                w |= nib << (28 - 4 * t);
            }
            raw[s * 4 + g] = w;
        }
    }
}
