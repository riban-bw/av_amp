// Host stub
#pragma once
#include <stdint.h>
typedef struct { volatile uint32_t demcr, dwt_ctrl, dwt_cyccnt; } m33_hw_t;
static m33_hw_t m33_stub;
#define m33_hw (&m33_stub)
#define M33_DEMCR_TRCENA_BITS 0x01000000u
#define M33_DWT_CTRL_CYCCNTENA_BITS 0x1u
