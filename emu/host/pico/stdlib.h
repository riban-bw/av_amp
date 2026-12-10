// Emulator stand-ins for the few Pico SDK calls used by control.c.
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef uint64_t absolute_time_t;
absolute_time_t get_absolute_time(void);
static inline absolute_time_t delayed_by_ms(absolute_time_t t, uint32_t ms) { return t + (uint64_t)ms * 1000u; }
static inline int64_t absolute_time_diff_us(absolute_time_t from, absolute_time_t to) { return (int64_t)(to - from); }
static inline absolute_time_t make_timeout_time_ms(uint32_t ms) { return get_absolute_time() + (uint64_t)ms * 1000u; }
static inline bool time_reached(absolute_time_t t) { return get_absolute_time() >= t; }
