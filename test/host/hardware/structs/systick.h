// Host stub
#pragma once
#include <stdint.h>
typedef struct { volatile uint32_t csr, rvr, cvr, calib; } systick_hw_t;
static systick_hw_t systick_stub;
#define systick_hw (&systick_stub)
