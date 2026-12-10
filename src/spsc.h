// Lock-free single-producer / single-consumer ring of int32 samples,
// shared between core 0 and core 1. Capacity must be a power of two.
// All functions are force-inlined so that callers in RAM stay in RAM.
#pragma once

#include <stdint.h>
#include "hardware/sync.h"

typedef struct {
    int32_t *buf;
    uint32_t mask;            // capacity - 1
    volatile uint32_t head;   // written by producer only
    volatile uint32_t tail;   // written by consumer only
} spsc_t;

static inline __attribute__((always_inline))
void spsc_init(spsc_t *q, int32_t *storage, uint32_t capacity) {
    q->buf = storage;
    q->mask = capacity - 1u;
    q->head = 0;
    q->tail = 0;
}

static inline __attribute__((always_inline))
uint32_t spsc_count(const spsc_t *q) {
    return q->head - q->tail;
}

static inline __attribute__((always_inline))
uint32_t spsc_space(const spsc_t *q) {
    return (q->mask + 1u) - (q->head - q->tail);
}

// Producer: write n samples. Caller checks spsc_space() first.
static inline __attribute__((always_inline))
void spsc_write(spsc_t *q, const int32_t *src, uint32_t n) {
    uint32_t h = q->head;
    for (uint32_t i = 0; i < n; i++) q->buf[(h + i) & q->mask] = src[i];
    __dmb();
    q->head = h + n;
}

// Consumer: read n samples. Caller checks spsc_count() first.
static inline __attribute__((always_inline))
void spsc_read(spsc_t *q, int32_t *dst, uint32_t n) {
    uint32_t t = q->tail;
    __dmb();
    for (uint32_t i = 0; i < n; i++) dst[i] = q->buf[(t + i) & q->mask];
    __dmb();
    q->tail = t + n;
}

// Consumer: discard n samples.
static inline __attribute__((always_inline))
void spsc_skip(spsc_t *q, uint32_t n) {
    __dmb();
    q->tail = q->tail + n;
}
