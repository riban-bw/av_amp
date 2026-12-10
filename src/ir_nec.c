// NEC IR decoder: GPIO edge interrupts timestamp each mark/space, a small state
// machine assembles 32-bit frames, and the main loop maps them to actions.
// Receiver output (TSOP38238-style) idles high; a carrier burst ("mark") is low.

#include "ir_nec.h"
#include "control.h"
#include "settings.h"
#include "board_config.h"

#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"

#define REPEAT_WINDOW_US 150000u

static const char *const action_names[IR_ACT_COUNT] = {
    [IR_ACT_NONE] = "none",
    [IR_ACT_MASTER_UP] = "master_up",
    [IR_ACT_MASTER_DOWN] = "master_down",
    [IR_ACT_MASTER_MUTE] = "master_mute",
    [IR_ACT_SEL_PREV] = "sel_prev",
    [IR_ACT_SEL_NEXT] = "sel_next",
    [IR_ACT_SEL_UP] = "sel_up",
    [IR_ACT_SEL_DOWN] = "sel_down",
    [IR_ACT_SEL_MUTE] = "sel_mute",
    [IR_ACT_SEL_MASTER] = "sel_master",
    [IR_ACT_SEL_1] = "sel_1", [IR_ACT_SEL_2] = "sel_2", [IR_ACT_SEL_3] = "sel_3",
    [IR_ACT_SEL_4] = "sel_4", [IR_ACT_SEL_5] = "sel_5", [IR_ACT_SEL_6] = "sel_6",
    [IR_ACT_SEL_7] = "sel_7", [IR_ACT_SEL_8] = "sel_8", [IR_ACT_SEL_9] = "sel_9",
};

const char *ir_action_name(ir_action_t a) {
    return (a < IR_ACT_COUNT && action_names[a]) ? action_names[a] : "?";
}

ir_action_t ir_action_parse(const char *s) {
    for (int a = 0; a < IR_ACT_COUNT; a++)
        if (action_names[a] && strcmp(s, action_names[a]) == 0) return (ir_action_t)a;
    return IR_ACT_NONE;
}

// Standard NEC frame: address, ~address, command, ~command (LSB first).
#define NEC(addr, cmd) ((uint32_t)(addr) | ((uint32_t)(uint8_t)~(addr) << 8) | \
                        ((uint32_t)(cmd) << 16) | ((uint32_t)(uint8_t)~(cmd) << 24))

void ir_map_defaults(ir_map_t *m) {
    // Common 21-key "Car MP3" NEC remote (address 0x00).
    static const ir_map_entry_t def[] = {
        { NEC(0x00, 0x15), IR_ACT_MASTER_UP },   // VOL+
        { NEC(0x00, 0x07), IR_ACT_MASTER_DOWN }, // VOL-
        { NEC(0x00, 0x43), IR_ACT_MASTER_MUTE }, // PLAY/PAUSE
        { NEC(0x00, 0x44), IR_ACT_SEL_PREV },    // PREV
        { NEC(0x00, 0x40), IR_ACT_SEL_NEXT },    // NEXT
        { NEC(0x00, 0x47), IR_ACT_SEL_UP },      // CH+
        { NEC(0x00, 0x45), IR_ACT_SEL_DOWN },    // CH-
        { NEC(0x00, 0x46), IR_ACT_SEL_MUTE },    // CH
        { NEC(0x00, 0x09), IR_ACT_SEL_MASTER },  // EQ
        { NEC(0x00, 0x0C), IR_ACT_SEL_1 }, { NEC(0x00, 0x18), IR_ACT_SEL_2 },
        { NEC(0x00, 0x5E), IR_ACT_SEL_3 }, { NEC(0x00, 0x08), IR_ACT_SEL_4 },
        { NEC(0x00, 0x1C), IR_ACT_SEL_5 }, { NEC(0x00, 0x5A), IR_ACT_SEL_6 },
        { NEC(0x00, 0x42), IR_ACT_SEL_7 }, { NEC(0x00, 0x52), IR_ACT_SEL_8 },
        { NEC(0x00, 0x4A), IR_ACT_SEL_9 },
    };
    memset(m, 0, sizeof *m);
    m->count = sizeof def / sizeof def[0];
    memcpy(m->e, def, sizeof def);
}

// ---------------------------------------------------------------------------
// Decoder (interrupt context)
// ---------------------------------------------------------------------------
typedef struct { uint32_t code; bool repeat; } ir_event_t;

static volatile ir_event_t evq[8];
static volatile uint8_t evq_head, evq_tail;

static uint32_t t_fall, t_rise, mark_us;
static int nbits = -1;            // -1 = idle
static uint32_t data, last_code;
static uint32_t last_code_time;
static volatile uint32_t last_rx_code;

static inline bool near(uint32_t v, uint32_t nominal) {
    return v > nominal - nominal / 4 && v < nominal + nominal / 4;
}

static void push_event(uint32_t code, bool repeat) {
    uint8_t h = evq_head;
    uint8_t n = (uint8_t)((h + 1u) & 7u);
    if (n == evq_tail) return;    // full: drop
    evq[h].code = code;
    evq[h].repeat = repeat;
    evq_head = n;
}

static void ir_gpio_cb(uint gpio, uint32_t events) {
    if (gpio != PIN_IR) return;
    uint32_t now = time_us_32();
    if (events & GPIO_IRQ_EDGE_RISE) {          // end of mark
        mark_us = now - t_fall;
        t_rise = now;
    }
    if (events & GPIO_IRQ_EDGE_FALL) {          // end of space, start of next mark
        uint32_t space_us = now - t_rise;
        t_fall = now;
        if (near(mark_us, 9000)) {
            if (near(space_us, 4500)) {          // start of frame
                nbits = 0;
                data = 0;
            } else if (near(space_us, 2250)) {   // repeat code
                if (last_code && now - last_code_time < REPEAT_WINDOW_US) {
                    last_code_time = now;
                    push_event(last_code, true);
                }
                nbits = -1;
            }
            return;
        }
        if (nbits < 0) return;
        if (!near(mark_us, 560)) { nbits = -1; return; }
        if (near(space_us, 1690)) data |= 1u << nbits;
        else if (!near(space_us, 560)) { nbits = -1; return; }
        if (++nbits == 32) {
            nbits = -1;
            uint8_t cmd = (uint8_t)(data >> 16), ncmd = (uint8_t)(data >> 24);
            if ((uint8_t)(cmd ^ ncmd) == 0xFF) {  // address may be 16-bit (extended NEC)
                last_code = data;
                last_code_time = now;
                last_rx_code = data;
                push_event(data, false);
            }
        }
    }
}

void ir_init(void) {
    gpio_init(PIN_IR);
    gpio_set_dir(PIN_IR, GPIO_IN);
    gpio_pull_up(PIN_IR);
    gpio_set_irq_enabled_with_callback(PIN_IR, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, true, ir_gpio_cb);
}

// ---------------------------------------------------------------------------
// Main-loop side
// ---------------------------------------------------------------------------
static ir_action_t learn_action = IR_ACT_NONE;

void ir_learn(ir_action_t a) { learn_action = a; }
bool ir_learning(void) { return learn_action != IR_ACT_NONE; }
uint32_t ir_last_code(void) { return last_rx_code; }

static void bind(uint32_t code, ir_action_t a) {
    ir_map_t *m = &settings.ir;
    for (int i = 0; i < m->count; i++) {
        if (m->e[i].code == code) { m->e[i].action = (uint8_t)a; return; }
    }
    if (m->count < IR_MAP_MAX) {
        m->e[m->count].code = code;
        m->e[m->count].action = (uint8_t)a;
        m->count++;
    }
}

void ir_task(void) {
    while (evq_tail != evq_head) {
        ir_event_t ev = { evq[evq_tail].code, evq[evq_tail].repeat };
        evq_tail = (uint8_t)((evq_tail + 1u) & 7u);

        if (learn_action != IR_ACT_NONE) {
            if (ev.repeat) continue;
            bind(ev.code, learn_action);
            printf("ir: learned %08lx -> %s\n", (unsigned long)ev.code, ir_action_name(learn_action));
            learn_action = IR_ACT_NONE;
            settings_mark_dirty();
            continue;
        }
        for (int i = 0; i < settings.ir.count; i++) {
            if (settings.ir.e[i].code == ev.code) {
                control_action((ir_action_t)settings.ir.e[i].action, ev.repeat);
                break;
            }
        }
    }
}
