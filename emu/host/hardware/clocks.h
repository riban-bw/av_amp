#pragma once
#include <stdint.h>
enum { clk_sys = 5 };
static inline uint32_t clock_get_hz(int clk) { (void)clk; return 150000000u; }
