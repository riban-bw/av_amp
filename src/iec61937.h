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
// Hand-over to the decoder: a queue of whole frames in one byte area (a
// "bip buffer": each frame is contiguous, wrapping to the start when it would
// not fit at the end). The parser publishes a frame by filling in its slot and
// then advancing wr; the decoder takes the frame at rd and advances rd once it
// has finished with it. Both run on core 1 (interrupt and thread), so no
// cross-core ordering is involved. A frame that doesn't fit is dropped. The
// queue holds a lip-sync backlog: frames wait in it, still compressed, while
// the decoded output is delayed.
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

#define IEC_SLOTS           16u         // frames the queue can hold (power of two)

typedef struct {
    uint8_t *q;                    // queue storage (set by the owner)
    uint32_t qsize;
    volatile uint16_t off[IEC_SLOTS], len[IEC_SLOTS];
    volatile uint8_t wr, rd;       // free-running slot counts: wr - rd frames queued
    uint32_t wpos;                 // end of the last published frame
    uint8_t *cur;                  // frame being written
    uint8_t state;                 // 0 search, 1 Pc next, 2 Pd next, 3 payload, 4 skip payload
    uint16_t prev, pc;
    uint32_t pos, need, start;
    volatile uint32_t hold;        // frames left before the input counts as PCM again
    volatile uint8_t type;         // data type of the last burst
    volatile uint32_t bursts, ac3_frames, dropped, other;
} iec_t;

static inline __attribute__((always_inline)) void iec_init(iec_t *p, uint8_t *q, uint32_t qsize) {
    p->q = q;
    p->qsize = qsize;
    p->wr = p->rd = 0;
    p->wpos = 0;
    p->state = 0;
    p->prev = 0;
    p->hold = 0;
    p->type = IEC_TYPE_NULL;
    p->bursts = p->ac3_frames = p->dropped = p->other = 0;
}

static inline __attribute__((always_inline)) uint32_t iec_queued(const iec_t *p) {
    return (uint8_t)(p->wr - p->rd);
}

// Where a frame of `need` bytes can go, or -1 if the queue is full.
static inline __attribute__((always_inline)) int32_t iec_place(const iec_t *p, uint32_t need) {
    uint32_t used = (uint8_t)(p->wr - p->rd);
    if (used >= IEC_SLOTS) return -1;
    if (used == 0) return 0;
    uint32_t tail = p->off[p->rd & (IEC_SLOTS - 1u)], w = p->wpos;
    if (w > tail) {                               // data is tail..w: room after w, or from 0 to tail
        if (w + need <= p->qsize) return (int32_t)w;
        return need <= tail ? 0 : -1;
    }
    return w + need <= tail ? (int32_t)w : -1;    // already wrapped: room between w and tail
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
        int32_t at = iec_place(p, bytes);
        if (at < 0) {                 // decoder (or lip-sync backlog) too far behind: drop the frame
            p->dropped++;
            p->state = 4;
        } else {
            p->start = (uint32_t)at;
            p->cur = p->q + at;
            p->state = 3;
        }
        break;
    }
    case 3: {
        uint8_t *b = p->cur;
        b[p->pos++] = (uint8_t)(w >> 8);
        if (p->pos < p->need) b[p->pos++] = (uint8_t)w;
        if (p->pos >= p->need) {
            uint32_t k = p->wr & (IEC_SLOTS - 1u);
            p->off[k] = (uint16_t)p->start;
            p->len[k] = (uint16_t)p->need;
            p->wpos = p->start + p->need;
            __atomic_signal_fence(__ATOMIC_RELEASE);
            p->wr++;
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
