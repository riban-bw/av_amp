// One text command language shared by the USB console, HTTP, BLE and the front panel, plus IR actions.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "ir_nec.h"

void control_init(void);                         // push mixer state to the engine
void control_task(void);                         // meter ballistics etc.

// Execute one command line. The reply is always NUL-terminated (truncated if needed).
void control_exec(const char *line, char *reply, size_t cap);

// Infrared actions. `repeat` is true for NEC repeat frames (key held).
void control_action(ir_action_t a, bool repeat);

// Displayed meter level in dBFS (-90 = silence). kind 0 = input idx; kind 1 =
// output pair idx (0 front, 1 centre/LFE, 2 surround); side 0 = left, 1 = right.
float control_meter_db(int kind, int idx, int side);

// What the S/PDIF input carries, for displays: "PCM", "Dolby 3/2.1",
// "unsupported" (a bitstream we can't decode) or "" (no signal).
void control_spdif_desc(char *buf, size_t cap);

// JSON documents used by the web UI.
size_t control_state_json(char *buf, size_t cap);

// Health summary for the Info screen.
typedef struct {
    unsigned cpu;             // worst mixer block, % of its time
    unsigned ac3_cpu;         // worst Dolby Digital frame, % (0 = never decoded)
    uint32_t ac3_errors;      // syncframes that failed
    uint32_t dropouts;        // late blocks + USB under/overruns + Dolby underruns
    uint32_t clipped;         // output samples clipped
} control_health_t;
void control_health(control_health_t *h);
size_t control_meters_json(char *buf, size_t cap);
