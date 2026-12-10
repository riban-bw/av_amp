// Front-panel input decoding: encoder transitions and the key resistor ladder.
#include <stdio.h>
#include <stdlib.h>
#include "panel_input.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int run(const uint8_t *seq, int n) {
    int q = 0;
    for (int i = 1; i < n; i++) q += enc_delta(seq[i - 1], seq[i]);
    return q;
}

// ADC code for the ladder: 10k pull-up, PUSH via rp to GND, BACK via rk, with tolerance factors.
static int ladder(int push, int k0, double pu, double rp, double rk) {
    double g = 0;
    if (push) g += 1.0 / rp;
    if (k0) g += 1.0 / rk;
    double v = g == 0 ? 1.0 : (1.0 / g) / (pu + 1.0 / g);
    return (int)(v * 4095.0 + 0.5);
}

int main(void) {
    // Gray sequence 11 -> 10 -> 00 -> 01 -> 11 is one direction, reversed is the other.
    const uint8_t cw[] = { 3, 2, 0, 1, 3 }, ccw[] = { 3, 1, 0, 2, 3 };
    CHECK(run(cw, 5) == 4 || run(cw, 5) == -4);
    CHECK(run(cw, 5) == -run(ccw, 5));
    // Bounce on one contact: 3 2 3 2 3 2 0 ... nets to the same as a clean step.
    const uint8_t bounce[] = { 3, 2, 3, 2, 3, 2, 0, 2, 0, 1, 0, 1, 3 };
    CHECK(run(bounce, 13) == run(cw, 5));
    // Invalid double transitions count nothing.
    CHECK(enc_delta(3, 0) == 0 && enc_delta(1, 2) == 0);

    // Ladder with 1% and 5% resistors, every combination.
    const double tol[] = { 0.95, 1.0, 1.05 };
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) for (int c = 0; c < 3; c++) {
        double pu = 10e3 * tol[a], rp = 10e3 * tol[b], rk = 33e3 * tol[c];
        CHECK(keys_decode((uint16_t)ladder(0, 0, pu, rp, rk)) == 0);
        CHECK(keys_decode((uint16_t)ladder(0, 1, pu, rp, rk)) == KEY_K0);
        CHECK(keys_decode((uint16_t)ladder(1, 0, pu, rp, rk)) == KEY_PUSH);
        CHECK(keys_decode((uint16_t)ladder(1, 1, pu, rp, rk)) == (KEY_PUSH | KEY_K0));
    }
    printf("test_panel: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
