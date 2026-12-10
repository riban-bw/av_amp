// NEC infrared remote decoder with a learnable key map.
#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    IR_ACT_NONE = 0,
    IR_ACT_MASTER_UP,
    IR_ACT_MASTER_DOWN,
    IR_ACT_MASTER_MUTE,
    IR_ACT_SEL_PREV,
    IR_ACT_SEL_NEXT,
    IR_ACT_SEL_UP,
    IR_ACT_SEL_DOWN,
    IR_ACT_SEL_MUTE,
    IR_ACT_SEL_MASTER,
    IR_ACT_SEL_1, IR_ACT_SEL_2, IR_ACT_SEL_3, IR_ACT_SEL_4, IR_ACT_SEL_5,
    IR_ACT_SEL_6, IR_ACT_SEL_7, IR_ACT_SEL_8, IR_ACT_SEL_9,
    IR_ACT_COUNT
} ir_action_t;

#define IR_MAP_MAX 32

typedef struct {
    uint32_t code;      // raw 32-bit NEC frame (LSB first as received)
    uint8_t action;     // ir_action_t
} ir_map_entry_t;

typedef struct {
    uint8_t count;
    ir_map_entry_t e[IR_MAP_MAX];
} ir_map_t;

void ir_init(void);
void ir_task(void);                      // dispatches decoded keys to control
void ir_map_defaults(ir_map_t *m);

const char *ir_action_name(ir_action_t a);
ir_action_t ir_action_parse(const char *s);

// Next received key is bound to `a`. Returns immediately.
void ir_learn(ir_action_t a);
bool ir_learning(void);
uint32_t ir_last_code(void);
