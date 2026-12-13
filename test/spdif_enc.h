// Test helper: encode S/PDIF frames into the line receiver's output (one bit
// per unit interval, MSB first, 32 per word), as the PIO program delivers them.
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t frame;          // frames encoded (B preamble every 192)
    uint32_t level;          // level of the last UI
    uint64_t acc;            // UIs waiting to fill a word
    uint32_t n;
    uint32_t bad_parity_at;  // frame whose left subframe gets bad parity (0 = never)
} spenc_t;

static void spenc_init(spenc_t *e, uint32_t level) { memset(e, 0, sizeof *e); e->level = level & 1u; }

static void spenc_ui(spenc_t *e, uint32_t v, uint32_t *out, uint32_t *n_out) {
    e->acc = (e->acc << 1) | (v & 1u);
    if (++e->n == 32) { out[(*n_out)++] = (uint32_t)e->acc; e->n = 0; e->acc = 0; }
}

// One subframe: preamble ('B', 'M', 'W'), 24-bit sample (left-justified int32), V/U/C bits.
static void spenc_subframe(spenc_t *e, char pre, int32_t s, uint32_t c, int bad, uint32_t *out, uint32_t *n_out) {
    const char *pat = pre == 'B' ? "11101000" : pre == 'M' ? "11100010" : "11100100";
    uint32_t first = e->level ^ 1u;           // the preamble starts with a transition
    for (int i = 0; i < 8; i++) { e->level = (uint32_t)(pat[i] - '0') ^ (first ^ 1u); spenc_ui(e, e->level, out, n_out); }
    uint32_t a = ((uint32_t)s >> 8) & 0xFFFFFFu, bits[28], par = 0;
    for (int i = 0; i < 24; i++) bits[i] = (a >> i) & 1u;
    bits[24] = 0; bits[25] = 0; bits[26] = c & 1u;
    for (int i = 0; i < 27; i++) par ^= bits[i];
    bits[27] = par ^ (bad ? 1u : 0u);
    for (int i = 0; i < 28; i++) {
        e->level ^= 1u; spenc_ui(e, e->level, out, n_out);
        if (bits[i]) e->level ^= 1u;
        spenc_ui(e, e->level, out, n_out);
    }
}

static void spenc_frame(spenc_t *e, int32_t l, int32_t r, uint32_t *out, uint32_t *n_out) {
    int bad = e->bad_parity_at && e->frame == e->bad_parity_at;
    spenc_subframe(e, e->frame % 192 == 0 ? 'B' : 'M', l, 0, bad, out, n_out);
    spenc_subframe(e, 'W', r, 0, 0, out, n_out);
    e->frame++;
}
