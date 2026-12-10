// Bit transposition between raw 8-line PIO words and per-channel samples.
// Force-inlined so the core-1 engine stays in RAM; also used by host tests.
//
// Raw layout per frame: 16 words. Word w holds bit-times 4w..4w+3, first one in
// the top byte; within each byte, bit n is data line n. Bit-times 0..31 are the
// left slot (MSB first), 32..63 the right slot.
// Sample layout: samples[line * 2 + slot], slot 0 = left, 1 = right.
#pragma once

#include <stdint.h>
#include "board_config.h"

// 8x8 bit-matrix transpose of rows packed big-endian into x (rows 0-3) and
// y (rows 4-7); row bit 7 is column 0. (Hacker's Delight, transpose8rS32.)
static inline __attribute__((always_inline)) void i2s_transpose8(uint32_t *px, uint32_t *py) {
    uint32_t x = *px, y = *py, t;
    t = (x ^ (x >> 7)) & 0x00AA00AAu;  x = x ^ t ^ (t << 7);
    t = (y ^ (y >> 7)) & 0x00AA00AAu;  y = y ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCCu; x = x ^ t ^ (t << 14);
    t = (y ^ (y >> 14)) & 0x0000CCCCu; y = y ^ t ^ (t << 14);
    t = (x & 0xF0F0F0F0u) | ((y >> 4) & 0x0F0F0F0Fu);
    y = ((x << 4) & 0xF0F0F0F0u) | (y & 0x0F0F0F0Fu);
    *px = t;
    *py = y;
}

static inline __attribute__((always_inline))
void i2s_unpack_frame(const uint32_t *raw, int32_t *samples) {
    for (uint32_t s = 0; s < I2S_SLOTS; s++) {
        uint32_t acc[8] = {0};
        for (uint32_t g = 0; g < 4; g++) {
            uint32_t x = raw[s * 8 + 2 * g], y = raw[s * 8 + 2 * g + 1];
            i2s_transpose8(&x, &y);
            // After transposing, row c holds line (7 - c), bit-times MSB first.
            acc[7] = (acc[7] << 8) | (x >> 24);
            acc[6] = (acc[6] << 8) | ((x >> 16) & 0xFF);
            acc[5] = (acc[5] << 8) | ((x >> 8) & 0xFF);
            acc[4] = (acc[4] << 8) | (x & 0xFF);
            acc[3] = (acc[3] << 8) | (y >> 24);
            acc[2] = (acc[2] << 8) | ((y >> 16) & 0xFF);
            acc[1] = (acc[1] << 8) | ((y >> 8) & 0xFF);
            acc[0] = (acc[0] << 8) | (y & 0xFF);
        }
        for (uint32_t l = 0; l < I2S_LANES; l++) samples[l * 2 + s] = (int32_t)acc[l];
    }
}

static inline __attribute__((always_inline))
void i2s_pack_frame(const int32_t *samples, uint32_t *raw) {
    for (uint32_t s = 0; s < I2S_SLOTS; s++) {
        for (uint32_t g = 0; g < 4; g++) {
            uint32_t sh = 24 - 8 * g;
#define B(l) (((uint32_t)samples[(l) * 2 + s] >> sh) & 0xFFu)
            uint32_t x = (B(7) << 24) | (B(6) << 16) | (B(5) << 8) | B(4);
            uint32_t y = (B(3) << 24) | (B(2) << 16) | (B(1) << 8) | B(0);
#undef B
            i2s_transpose8(&x, &y);
            raw[s * 8 + 2 * g] = x;
            raw[s * 8 + 2 * g + 1] = y;
        }
    }
}
