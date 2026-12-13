// S/PDIF frame parser: turns the line receiver's unit-interval levels (PIO,
// i2s_programs.h) into samples.
//
// The receiver pushes one bit per UI (half a biphase-mark bit cell), MSB
// first, 32 per word: a subframe is 64 UI, a frame 128 (4 words). A subframe
// starts with an 8-UI preamble that breaks the biphase rules (it holds a level
// for 3 UI, which data never does):
//   B 11101000 (left, block start)  M 11100010 (left)  W 11100100 (right)
// or their complements, then 28 bit cells (slots 4-31): audio LSB first in
// slots 4-27, then validity, user, channel status and even parity. A bit cell
// is 1 if its two UIs differ.
//
// The parser searches the UI stream for a preamble, then takes 64 UI at a time
// from there. Frames are delivered once SPRX_VERIFY subframes in a row have
// had a preamble and good parity (noise can look like a preamble now and
// then, never like a run of subframes). A subframe without a preamble loses
// sync (search again); once verified, one with bad parity is replaced by the
// previous sample.
// The receiver keeps its count of UIs exact (it follows every edge), so once
// found the alignment holds until the signal itself breaks.
//
// Portable C, force-inlined with no library calls: core 1 runs it on the
// selected input's ring in the mix interrupt, and core 0 on a snapshot of
// each input to tell whether a signal is there (spdif.c).
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define SPRX_WORDS_PER_FRAME 4u
#define SPRX_VERIFY          8u     // good subframes in a row before frames are delivered

typedef struct {
    uint64_t buf;              // UIs not yet used, right-aligned (oldest highest)
    uint32_t nb;               // how many (0..63)
    uint64_t win;              // the last 64 UIs, while searching
    bool locked;               // aligned to subframes
    bool have_left;            // a left subframe is waiting for its right
    uint32_t good;             // good subframes in a row since locking (verified at SPRX_VERIFY)
    int32_t left, last[2];     // the waiting left sample; the last good samples
    uint32_t frames;           // frames delivered
    uint32_t parity_errors;    // subframes with bad parity (sample held), once verified
    uint32_t sync_losses;      // lost alignment once verified (no preamble)
    uint32_t blocks;           // B preambles seen (one per 192 frames)
} sprx_t;

static inline __attribute__((always_inline)) void sprx_reset(sprx_t *p) {
    p->buf = 0;
    p->nb = 0;
    p->win = 0;
    p->locked = false;
    p->have_left = false;
    p->good = 0;
    p->left = p->last[0] = p->last[1] = 0;
}

static inline __attribute__((always_inline)) void sprx_init(sprx_t *p) {
    sprx_reset(p);
    p->frames = p->parity_errors = p->sync_losses = p->blocks = 0;
}

// Preamble kind from a subframe's first 8 UIs: 1 = B, 2 = M, 3 = W, 0 = none.
static inline __attribute__((always_inline)) uint32_t sprx_preamble(uint32_t top8) {
    // Comparisons, not a switch: the compiler would make a switch a lookup
    // table in flash, which core 1 must not read.
    if (top8 & 0x80u) top8 ^= 0xFFu;       // both polarities
    if (top8 == 0x17u) return 1;           // ~11101000
    if (top8 == 0x1Du) return 2;           // ~11100010
    if (top8 == 0x1Bu) return 3;           // ~11100100
    return 0;
}

static inline __attribute__((always_inline)) uint32_t sprx_rbit(uint32_t v) {
#if defined(__arm__)
    uint32_t r;
    __asm__("rbit %0, %1" : "=r"(r) : "r"(v));
    return r;
#else
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
    return (v >> 16) | (v << 16);
#endif
}

// The 28 bit cells of a subframe (64 UIs, MSB = first): slot 4 in bit 27 ...
// slot 31 (parity) in bit 0.
static inline __attribute__((always_inline)) uint32_t sprx_cells(uint64_t sub) {
    uint64_t x = (sub ^ (sub >> 1)) & 0x0055555555555555ull;   // cell k at bit 54 - 2k
    x = (x | (x >> 1)) & 0x3333333333333333ull;
    x = (x | (x >> 2)) & 0x0F0F0F0F0F0F0F0Full;
    x = (x | (x >> 4)) & 0x00FF00FF00FF00FFull;
    x = (x | (x >> 8)) & 0x0000FFFF0000FFFFull;
    return (uint32_t)(x | (x >> 16));                         // bit j = bit 2j: cell k at 27 - k
}

// One subframe. Returns false if it lost sync.
static inline __attribute__((always_inline)) bool sprx_subframe(sprx_t *p, uint64_t sub, int32_t *out,
                                                               uint32_t *n_out, uint32_t max_out) {
    uint32_t pre = sprx_preamble((uint32_t)(sub >> 56));
    bool verified = p->good >= SPRX_VERIFY;
    if (pre == 0) {
        if (verified) p->sync_losses++;
        p->locked = false;
        p->have_left = false;
        p->good = 0;
        return false;
    }
    uint32_t side = pre == 3 ? 1u : 0u;
    if (side && !p->have_left) return true;            // a right half without its left: skip it
    uint32_t c = sprx_cells(sub) & 0x0FFFFFFFu;
    uint32_t par = c ^ (c >> 16);
    par ^= par >> 8;
    par ^= par >> 4;
    par ^= par >> 2;
    par ^= par >> 1;
    int32_t s;
    if (par & 1u) {
        if (!verified) {                               // probably a false lock: search again
            p->locked = false;
            p->have_left = false;
            p->good = 0;
            return false;
        }
        p->parity_errors++;
        s = p->last[side];
    } else {
        s = (int32_t)((sprx_rbit(c) << 4) & 0xFFFFFF00u);   // 24-bit audio, left-justified
        p->last[side] = s;
        if (!verified) p->good++;
    }
    if (!side) {                                       // (a second left in a row replaces the first)
        if (pre == 1) p->blocks++;
        p->left = s;
        p->have_left = true;
        return true;
    }
    p->have_left = false;
    if (!verified) return true;
    if (*n_out < max_out) {
        out[2 * *n_out] = p->left;
        out[2 * *n_out + 1] = s;
        (*n_out)++;
    }
    p->frames++;
    return true;
}

// Feed one receiver word. Complete frames go to out (interleaved left, right;
// up to max_out frames, counting from *n_out).
static inline __attribute__((always_inline)) void sprx_word(sprx_t *p, uint32_t w, int32_t *out,
                                                           uint32_t *n_out, uint32_t max_out) {
    if (!p->locked) {
        // Search the UIs just received (with the 7 before them) for a preamble.
        p->win = (p->win << 32) | w;
        for (uint32_t s = 25; s <= 56; s++) {             // preamble's first UI, from the top of win
            if (sprx_preamble((uint32_t)(p->win >> (56 - s)) & 0xFFu)) {
                p->nb = 64 - s;                           // the subframe so far: 8..39 UIs
                p->buf = p->win & ((1ull << p->nb) - 1u);
                p->locked = true;
                p->have_left = false;
                p->good = 0;
                break;
            }
        }
        return;
    }
    if (p->nb < 32) {
        p->buf = (p->buf << 32) | w;
        p->nb += 32;
        return;
    }
    uint32_t k = 64 - p->nb;                              // 1..32 UIs of w finish a subframe
    uint64_t sub = (p->buf << k) | (uint64_t)(k == 32 ? w : w >> (32 - k));
    uint32_t rem = 32 - k;
    p->buf = rem ? (uint64_t)(w & ((1u << rem) - 1u)) : 0;
    p->nb = rem;
    if (!sprx_subframe(p, sub, out, n_out, max_out)) p->win = w;   // search again from here
}
