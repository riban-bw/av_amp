// HDMI CEC bit layer: a portable, event-driven state machine.
//
// The platform calls cec_bus_edge() on every edge of the CEC line and
// cec_bus_timer() when cec_bus_deadline() is reached. The engine drives the
// line through the drive() hook (open drain: true = pull low) and samples it
// through read(). It never blocks and does no I/O itself, so host tests can
// run several instances on a simulated wire.
//
// Timing (CEC 1.4, all in microseconds): start bit low 3700 / period 4500;
// data bit period 2400, logical 0 low 1500, logical 1 low 600, sampled at 1050.
// A follower acknowledges a directed block by holding the ACK bit low to 1500.
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define CEC_MAX_LEN     16      // header + opcode + 14 operands
#define CEC_LA_UNREG    15      // logical address 15: unregistered / broadcast

typedef struct {
    uint8_t len;
    uint8_t d[CEC_MAX_LEN];
} cec_msg_t;

#define CEC_RXQ 4

typedef enum { CEC_TX_IDLE, CEC_TX_WAIT, CEC_TX_SEND } cec_tx_state_t;
typedef enum { CEC_RES_NONE, CEC_RES_ACK, CEC_RES_NACK } cec_tx_result_t;

typedef struct {
    // Platform hooks.
    void (*drive)(void *ctx, bool low);
    bool (*read)(void *ctx);            // true = line high
    void *ctx;

    uint8_t la;                         // acknowledge frames to this address (15 = none)

    // Receiver
    bool rx_active;
    uint32_t fall_t;                    // time of the last falling edge
    uint32_t last_edge_t;               // for the signal-free time
    uint8_t bitn, cur, nbytes, buf[CEC_MAX_LEN];
    bool eom, to_us, bcast, rx_nack;
    bool ack_hold;                      // we are holding an ACK bit low
    uint32_t ack_release_t;
    cec_msg_t rxq[CEC_RXQ];
    volatile uint8_t rxq_head, rxq_tail;

    // Transmitter
    cec_tx_state_t tx_state;
    cec_msg_t tx;
    uint8_t tries, max_tries, sft;      // attempts so far, limit, signal-free bit periods
    uint16_t tx_bit;                    // 0 = start bit, then 10 bits per byte
    bool sent_last;                     // the last frame on the bus was ours
    uint8_t phase;                      // 0 = released (low ended), 1 = sampled, 2 = holding low
    uint32_t bit_t0, tx_deadline;
    volatile cec_tx_result_t result;    // set when a send finishes, cleared by cec_bus_result()

    // Statistics
    uint32_t rx_frames, rx_errors, tx_frames, tx_fails, arb_lost;
} cec_bus_t;

void cec_bus_init(cec_bus_t *b, void (*drive)(void *, bool), bool (*read)(void *), void *ctx);

// Line events, in time order. `high` is the level after the edge.
void cec_bus_edge(cec_bus_t *b, bool high, uint32_t now_us);
void cec_bus_timer(cec_bus_t *b, uint32_t now_us);

// Next time cec_bus_timer() must run; false if nothing is pending.
bool cec_bus_deadline(const cec_bus_t *b, uint32_t *at_us);

// Start sending a message (header byte first). Returns false if a send is in progress.
// A one-byte message is a poll. `retries` extra attempts follow a NACK or a bus error;
// lost arbitration retries without counting.
bool cec_bus_send(cec_bus_t *b, const cec_msg_t *m, uint8_t retries, uint32_t now_us);
bool cec_bus_busy(const cec_bus_t *b);
// Outcome of the last send once it has finished (ACK also for an unrejected broadcast);
// CEC_RES_NONE while it is still going. Reading the result clears it.
cec_tx_result_t cec_bus_result(cec_bus_t *b);

// Received frames addressed to `la` or broadcast. Returns false if none.
bool cec_bus_receive(cec_bus_t *b, cec_msg_t *m);
