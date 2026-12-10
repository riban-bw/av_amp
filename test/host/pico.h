// Host stub of pico.h: just enough for hardware/pio_instructions.h.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
typedef unsigned int uint;
#define _u(x) x ## u
#define valid_params_if(x, test) assert(test)
#define invalid_params_if(x, test) assert(!(test))
#define PICO_PIO_VERSION 1
#define PARAM_ASSERTIONS_ENABLED(x) 1
#ifndef __unused
#define __unused __attribute__((unused))
#endif
