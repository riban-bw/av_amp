// Front-panel input decoding (pure functions, host-testable).
//
// Encoder: full-step quadrature decoder driven by a transition table, so
// contact bounce on one line only moves the count back and forth.
//
// Keys: one ADC pin on a resistor ladder. 10k pull-up to 3.3 V on the node;
// PUSH shorts the node to GND through 10k, BACK through 33k:
//   none 3.30 V (4095)   BACK 2.53 V (3143)   PUSH 1.65 V (2048)   both 1.43 V (1777)
#pragma once

#include <stdint.h>

// state = (previous AB << 2) | current AB  ->  -1, 0 or +1 quarter step
static inline int enc_delta(uint8_t prev_ab, uint8_t ab) {
    static const int8_t t[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };
    return t[((prev_ab & 3u) << 2) | (ab & 3u)];
}

#define KEY_PUSH 1u
#define KEY_K0   2u

// 12-bit ADC reading -> key bits. Thresholds sit midway between ladder levels.
static inline uint8_t keys_decode(uint16_t adc) {
    if (adc > 3620) return 0;                    // 4095 nominal
    if (adc > 2600) return KEY_K0;               // 3143
    if (adc > 1912) return KEY_PUSH;             // 2048
    return KEY_PUSH | KEY_K0;                    // 1777 (and anything lower)
}
