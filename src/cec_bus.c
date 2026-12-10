#include "cec_bus.h"

#include <string.h>

#define START_LOW     3700u
#define START_PERIOD  4500u
#define BIT_PERIOD    2400u
#define BIT0_LOW      1500u
#define BIT1_LOW       600u
#define SAMPLE_T      1050u
// Receive tolerances (CEC 1.4 table 3 and 4, slightly widened for interrupt latency).
#define START_LOW_MIN 3500u
#define START_LOW_MAX 3900u
#define BIT1_LOW_MIN   400u
#define BIT1_LOW_MAX   800u
#define BIT0_LOW_MIN  1300u
#define BIT0_LOW_MAX  1700u

#define SFT_RETRY     3u
#define SFT_NEW       5u
#define SFT_NEXT      7u

static inline bool after_or_at(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

void cec_bus_init(cec_bus_t *b, void (*drive)(void *, bool), bool (*read)(void *), void *ctx) {
    memset(b, 0, sizeof *b);
    b->drive = drive;
    b->read = read;
    b->ctx = ctx;
    b->la = CEC_LA_UNREG;
}

// ---------------------------------------------------------------------------
// Transmit bit stream: bit 0 is the start bit; then for byte k, bits 1+10k ..
// 10+10k are 8 data bits (MSB first), EOM and ACK. The initiator sends ACK as 1.
// ---------------------------------------------------------------------------
static uint16_t tx_bits(const cec_bus_t *b) { return (uint16_t)(1u + 10u * b->tx.len); }

static int tx_bit_value(const cec_bus_t *b, uint16_t k) {
    uint16_t i = (uint16_t)(k - 1u), byte = (uint16_t)(i / 10u), pos = (uint16_t)(i % 10u);
    if (pos < 8) return (b->tx.d[byte] >> (7 - pos)) & 1;
    if (pos == 8) return byte + 1u == b->tx.len;   // EOM
    return 1;                                       // ACK slot: released
}

static bool tx_is_ack(uint16_t k) { return k > 0 && (k - 1u) % 10u == 9u; }
static bool tx_is_initiator_bit(uint16_t k) { return k >= 1 && k <= 4; }

static void tx_finish(cec_bus_t *b, cec_tx_result_t r) {
    b->drive(b->ctx, false);
    b->sent_last = true;
    b->tx_state = CEC_TX_IDLE;
    b->result = r;
    if (r == CEC_RES_ACK) b->tx_frames++;
    else b->tx_fails++;
}

// The attempt failed (NACK or error): try again after the retry signal-free time.
static void tx_retry(cec_bus_t *b, uint32_t now) {
    b->drive(b->ctx, false);
    if (++b->tries >= b->max_tries) {
        tx_finish(b, CEC_RES_NACK);
        return;
    }
    b->tx_state = CEC_TX_WAIT;
    b->sft = SFT_RETRY;
    b->tx_deadline = now + SFT_RETRY * BIT_PERIOD;
}

static void tx_start_bit(cec_bus_t *b, uint32_t t0) {
    b->bit_t0 = t0;
    b->drive(b->ctx, true);
    b->phase = 2;
    uint32_t low = b->tx_bit == 0 ? START_LOW : (tx_bit_value(b, b->tx_bit) ? BIT1_LOW : BIT0_LOW);
    b->tx_deadline = t0 + low;
}

static void tx_step(cec_bus_t *b, uint32_t now) {
    uint16_t k = b->tx_bit;
    uint32_t period = k == 0 ? START_PERIOD : BIT_PERIOD;
    if (b->phase == 2) {                       // end of the low part
        b->drive(b->ctx, false);
        bool one = k > 0 && tx_bit_value(b, k);
        if (one) {
            b->phase = 0;
            b->tx_deadline = b->bit_t0 + SAMPLE_T;
        } else {
            b->phase = 1;
            b->tx_deadline = b->bit_t0 + period;
        }
        return;
    }
    if (b->phase == 0) {                       // sample a released (logical 1) bit
        bool high = b->read(b->ctx);
        if (tx_is_ack(k)) {
            bool directed = (b->tx.d[0] & 0x0F) != CEC_LA_UNREG;
            bool acked = directed ? !high : high;    // broadcast: low = rejected
            if (!acked) { tx_retry(b, now); return; }
        } else if (!high) {
            // Someone else holds the line low during our 1: lost arbitration in the
            // initiator bits, otherwise a bus error.
            b->drive(b->ctx, false);
            if (tx_is_initiator_bit(k)) {
                b->arb_lost++;
                b->tx_state = CEC_TX_WAIT;
                b->sft = SFT_NEW;
                b->tx_deadline = now + SFT_NEW * BIT_PERIOD;
            } else {
                tx_retry(b, now);
            }
            return;
        }
        b->phase = 1;
        b->tx_deadline = b->bit_t0 + period;
        return;
    }
    // phase 1: end of the bit period
    if (++b->tx_bit >= tx_bits(b)) {
        tx_finish(b, CEC_RES_ACK);
        return;
    }
    tx_start_bit(b, b->bit_t0 + period);
}

static void tx_try_start(cec_bus_t *b, uint32_t now) {
    uint32_t free_at = b->last_edge_t + (uint32_t)b->sft * BIT_PERIOD;
    if (!after_or_at(now, free_at) || !b->read(b->ctx)) {
        b->tx_deadline = after_or_at(now, free_at) ? now + BIT_PERIOD : free_at;
        return;
    }
    b->rx_active = false;     // a stuck partial frame is long over
    b->tx_state = CEC_TX_SEND;
    b->tx_bit = 0;
    tx_start_bit(b, now);
}

bool cec_bus_send(cec_bus_t *b, const cec_msg_t *m, uint8_t retries, uint32_t now) {
    if (b->tx_state != CEC_TX_IDLE || m->len == 0 || m->len > CEC_MAX_LEN) return false;
    b->tx = *m;
    b->tries = 0;
    b->max_tries = (uint8_t)(retries + 1u);
    b->result = CEC_RES_NONE;
    // A new frame straight after our own waits longer, so other initiators get a turn.
    b->sft = b->sent_last ? SFT_NEXT : SFT_NEW;
    b->tx_state = CEC_TX_WAIT;
    b->tx_deadline = now;
    tx_try_start(b, now);
    return true;
}

bool cec_bus_busy(const cec_bus_t *b) { return b->tx_state != CEC_TX_IDLE; }

cec_tx_result_t cec_bus_result(cec_bus_t *b) {
    cec_tx_result_t r = b->result;
    if (r != CEC_RES_NONE && b->tx_state == CEC_TX_IDLE) b->result = CEC_RES_NONE;
    else r = CEC_RES_NONE;
    return r;
}

// ---------------------------------------------------------------------------
// Receiver
// ---------------------------------------------------------------------------
static bool rxq_full(const cec_bus_t *b) {
    return (uint8_t)((b->rxq_head + 1u) % CEC_RXQ) == b->rxq_tail;
}

static void rx_deliver(cec_bus_t *b) {
    if (rxq_full(b)) return;
    cec_msg_t *m = &b->rxq[b->rxq_head];
    m->len = b->nbytes;
    memcpy(m->d, b->buf, b->nbytes);
    b->rxq_head = (uint8_t)((b->rxq_head + 1u) % CEC_RXQ);
    b->rx_frames++;
}

bool cec_bus_receive(cec_bus_t *b, cec_msg_t *m) {
    if (b->rxq_tail == b->rxq_head) return false;
    *m = b->rxq[b->rxq_tail];
    b->rxq_tail = (uint8_t)((b->rxq_tail + 1u) % CEC_RXQ);
    return true;
}

static bool sending(const cec_bus_t *b) { return b->tx_state == CEC_TX_SEND; }

static void rx_bit(cec_bus_t *b, int bit) {
    if (b->bitn < 8) {
        b->cur = (uint8_t)((b->cur << 1) | (unsigned)bit);
        if (++b->bitn == 8) {
            if (b->nbytes < CEC_MAX_LEN) b->buf[b->nbytes++] = b->cur;
            if (b->nbytes == 1) {
                uint8_t dst = b->cur & 0x0F;
                b->bcast = dst == CEC_LA_UNREG;
                b->to_us = !b->bcast && dst == b->la && b->la != CEC_LA_UNREG;
                b->rx_nack = false;
            }
        }
        return;
    }
    if (b->bitn == 8) {
        b->eom = bit;
        b->bitn = 9;
        return;
    }
    // ACK bit: 0 means a follower acknowledged a directed block.
    if (!b->bcast && bit) b->rx_nack = true;
    if (b->eom) {
        b->rx_active = false;
        if (!sending(b) && !b->rx_nack && (b->to_us || b->bcast)) rx_deliver(b);
    } else {
        b->bitn = 0;
        b->cur = 0;
    }
}

void cec_bus_edge(cec_bus_t *b, bool high, uint32_t now) {
    b->last_edge_t = now;
    if (!high) {
        b->fall_t = now;
        // Acknowledge each block of a frame addressed to us, if we can take it.
        if (b->rx_active && b->bitn == 9 && b->to_us && !sending(b) && !b->ack_hold && !rxq_full(b)) {
            b->drive(b->ctx, true);
            b->ack_hold = true;
            b->ack_release_t = now + BIT0_LOW;
        }
        return;
    }
    uint32_t low = now - b->fall_t;
    if (low >= START_LOW_MIN && low <= START_LOW_MAX) {
        if (!sending(b)) b->sent_last = false;
        b->rx_active = true;
        b->bitn = 0;
        b->cur = 0;
        b->nbytes = 0;
        b->eom = false;
        b->to_us = b->bcast = false;
        return;
    }
    if (!b->rx_active) return;
    if (low >= BIT1_LOW_MIN && low <= BIT1_LOW_MAX) rx_bit(b, 1);
    else if (low >= BIT0_LOW_MIN && low <= BIT0_LOW_MAX) rx_bit(b, 0);
    else {
        b->rx_active = false;
        b->rx_errors++;
    }
}

// ---------------------------------------------------------------------------
// Timer
// ---------------------------------------------------------------------------
bool cec_bus_deadline(const cec_bus_t *b, uint32_t *at) {
    bool any = false;
    if (b->ack_hold) { *at = b->ack_release_t; any = true; }
    if (b->tx_state != CEC_TX_IDLE) {
        if (!any || (int32_t)(b->tx_deadline - *at) < 0) *at = b->tx_deadline;
        any = true;
    }
    return any;
}

void cec_bus_timer(cec_bus_t *b, uint32_t now) {
    if (b->ack_hold && after_or_at(now, b->ack_release_t)) {
        b->ack_hold = false;
        b->drive(b->ctx, false);
    }
    // Several transmit steps can be due at once if the timer ran late.
    for (int guard = 0; guard < 4 && b->tx_state != CEC_TX_IDLE && after_or_at(now, b->tx_deadline); guard++) {
        if (b->tx_state == CEC_TX_WAIT) {
            // tx_try_start waits for the signal-free time after the last edge, which
            // never passes in the middle of someone else's frame.
            if (b->ack_hold) b->tx_deadline = now + BIT_PERIOD;
            else tx_try_start(b, now);
            return;
        }
        tx_step(b, now);
    }
}
