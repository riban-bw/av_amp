// IEC 61937 burst parser: finds compressed audio (Dolby Digital, DTS, ...) in
// the S/PDIF data stream and collects AC-3 syncframes for the decoder.
//
// A non-PCM S/PDIF stream carries 16-bit words in the top 16 bits of each
// subframe. A data burst starts with the preamble Pa = 0xF872, Pb = 0x4E1F,
// then Pc (burst info: bits 0-4 the data type, 1 = AC-3) and Pd (payload
// length in bits); the payload follows MSB first, and zeros fill the rest of
// the repetition period (1536 frames for AC-3).
//
// Called by the core-1 engine for every S/PDIF frame (force-inlined, no
// library calls). While bursts are seen, `hold` stays non-zero: the S/PDIF
// input must not be played as PCM. Pa and Pb share the first frame of a burst
// (IEC 61937 aligns bursts to frames), and hold is set on that frame, so the
// raw data is never played even for one frame.
//
// Hand-over to the decoder: two frame buffers, filled alternately. The parser
// publishes a frame by writing its length to len[b]; the decoder reads the
// buffers in the same alternating order and frees one by setting len[b] = 0.
// If the next buffer is still busy the frame is dropped.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ac3.h"

#define IEC_PA              0xF872u
#define IEC_PB              0x4E1Fu
#define IEC_TYPE_NULL       0u
#define IEC_TYPE_AC3        1u
#define IEC_TYPE_PAUSE      3u
#define IEC_HOLD_FRAMES     4096u       // non-PCM for this long after the last preamble
#define IEC_PERIOD_AC3      1536u       // AC-3 burst repetition period, frames

typedef struct {
    uint8_t buf[2][AC3_MAX_FRAME_BYTES];
    volatile uint16_t len[2];      // bytes of a complete frame; 0 = free (decoder clears)
    uint8_t wr;                    // buffer the next frame goes into
    uint8_t state;                 // 0 search, 1 Pc next, 2 Pd next, 3 payload, 4 skip payload
    uint16_t prev, pc;
    uint32_t pos, need;
    volatile uint32_t hold;        // frames left before the input counts as PCM again
    volatile uint8_t type;         // data type of the last burst
    volatile uint32_t bursts, ac3_frames, dropped, other;
} iec_t;

static inline __attribute__((always_inline)) void iec_init(iec_t *p) {
    p->len[0] = p->len[1] = 0;
    p->wr = 0;
    p->state = 0;
    p->prev = 0;
    p->hold = 0;
    p->type = IEC_TYPE_NULL;
}

static inline __attribute__((always_inline)) void iec_word(iec_t *p, uint16_t w) {
    switch (p->state) {
    case 0:
        if (p->prev == IEC_PA && w == IEC_PB) {
            p->state = 1;
            p->hold = IEC_HOLD_FRAMES;    // already for this frame: Pa/Pb are never played
        }
        break;
    case 1:
        p->pc = w;
        p->state = 2;
        break;
    case 2: {
        uint32_t type = p->pc & 0x1Fu;
        p->hold = IEC_HOLD_FRAMES;
        p->type = (uint8_t)type;
        p->bursts++;
        p->state = 0;
        if (type != IEC_TYPE_AC3) {
            if (type != IEC_TYPE_NULL && type != IEC_TYPE_PAUSE) p->other++;
            break;
        }
        uint32_t bytes = ((uint32_t)w + 7u) / 8u;
        if (bytes < 6 || bytes > AC3_MAX_FRAME_BYTES) break;
        p->need = bytes;
        p->pos = 0;
        if (p->len[p->wr]) {          // decoder still has this buffer: drop the frame
            p->dropped++;
            p->state = 4;
        } else {
            p->state = 3;
        }
        break;
    }
    case 3: {
        uint8_t *b = p->buf[p->wr];
        b[p->pos++] = (uint8_t)(w >> 8);
        if (p->pos < p->need) b[p->pos++] = (uint8_t)w;
        if (p->pos >= p->need) {
            __atomic_thread_fence(__ATOMIC_RELEASE);
            p->len[p->wr] = (uint16_t)p->need;
            p->wr ^= 1u;
            p->ac3_frames++;
            p->state = 0;
            w = 0;                    // a payload word is never half of a preamble
        }
        break;
    }
    default:                          // 4: skip a dropped payload
        p->pos += 2;
        if (p->pos >= p->need) { p->state = 0; w = 0; }
        break;
    }
    p->prev = w;
}

// One S/PDIF frame: the left and right subframes as left-justified samples.
static inline __attribute__((always_inline)) void iec_frame(iec_t *p, int32_t l, int32_t r) {
    if (p->hold) p->hold--;
    iec_word(p, (uint16_t)((uint32_t)l >> 16));
    iec_word(p, (uint16_t)((uint32_t)r >> 16));
}
