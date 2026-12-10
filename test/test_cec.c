// Host tests for HDMI CEC: the bit layer on a simulated wire (several nodes,
// interrupt latency, arbitration), the Audio System protocol, and EDID parsing.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "cec_bus.h"
#include "cec.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------------------
// Simulated wire: open drain, high unless some node pulls it low. Each node sees
// edges and runs its timer after its own interrupt latency.
// ---------------------------------------------------------------------------
#define MAXN 3
typedef struct { cec_bus_t bus; bool low; bool seen_high; uint32_t lat; bool used; } node_t;
static node_t nodes[MAXN];
static uint32_t now;
static bool line_high = true;

typedef struct { uint32_t t; int node; bool high; } ev_t;
static ev_t evq[256];
static int nev;

static void push_ev(uint32_t t, int n, bool high) {
    if (nev < 256) evq[nev++] = (ev_t){ t, n, high };
}

static void update_line(void) {
    bool h = true;
    for (int i = 0; i < MAXN; i++) if (nodes[i].used && nodes[i].low) h = false;
    if (h == line_high) return;
    line_high = h;
    for (int i = 0; i < MAXN; i++) if (nodes[i].used) push_ev(now + nodes[i].lat, i, h);
}

static void drive(void *ctx, bool low) {
    node_t *n = ctx;
    n->low = low;
    update_line();
}
// A node reads the line as its input sees it: edges arrive after its latency.
static bool readl(void *ctx) { return ((node_t *)ctx)->seen_high; }

static void sim_reset(void) {
    memset(nodes, 0, sizeof nodes);
    nev = 0;
    now = 1000000;
    line_high = true;
}

static cec_bus_t *add_node(int i, uint8_t la, uint32_t lat) {
    nodes[i].used = true;
    nodes[i].lat = lat;
    nodes[i].seen_high = true;
    cec_bus_init(&nodes[i].bus, drive, readl, &nodes[i]);
    nodes[i].bus.la = la;
    nodes[i].bus.last_edge_t = now - 100000;
    return &nodes[i].bus;
}

// Run the simulation until `until` (absolute us) or nothing is pending.
static void sim_run(uint32_t until) {
    for (;;) {
        // earliest event
        int best_ev = -1, best_node = -1;
        uint32_t t = until;
        for (int k = 0; k < nev; k++)
            if ((int32_t)(evq[k].t - t) <= 0) { t = evq[k].t; best_ev = k; }
        for (int i = 0; i < MAXN; i++) {
            uint32_t at;
            if (nodes[i].used && cec_bus_deadline(&nodes[i].bus, &at)) {
                at += nodes[i].lat;
                if ((int32_t)(at - t) < 0) { t = at; best_node = i; best_ev = -1; }
            }
        }
        if (best_ev < 0 && best_node < 0) { now = until; return; }
        if ((int32_t)(t - now) > 0) now = t;
        if (best_ev >= 0) {
            ev_t e = evq[best_ev];
            evq[best_ev] = evq[--nev];
            nodes[e.node].seen_high = e.high;
            cec_bus_edge(&nodes[e.node].bus, e.high, now);
        } else {
            cec_bus_timer(&nodes[best_node].bus, now - nodes[best_node].lat);
        }
    }
}

static cec_msg_t msg(int n, ...) {
    cec_msg_t m = { 0 };
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) m.d[i] = (uint8_t)va_arg(ap, int);
    va_end(ap);
    m.len = (uint8_t)n;
    return m;
}

static void test_bus(void) {
    cec_msg_t r;

    // Directed frame, acknowledged.
    sim_reset();
    cec_bus_t *tv = add_node(0, 0, 8), *mx = add_node(1, 5, 25);
    cec_msg_t m = msg(2, 0x05, 0x8F);
    cec_bus_send(tv, &m, 4, now);
    sim_run(now + 200000);
    CHECK(cec_bus_result(tv) == CEC_RES_ACK, "directed frame acknowledged");
    CHECK(cec_bus_receive(mx, &r) && r.len == 2 && r.d[0] == 0x05 && r.d[1] == 0x8F, "directed frame received");
    CHECK(!cec_bus_receive(tv, &r), "sender does not receive its own frame");
    CHECK(!mx->ack_hold && !nodes[1].low && line_high, "line released");

    // Nobody at the destination: NACK after 1 + retries attempts.
    m = msg(2, 0x04, 0x8F);
    cec_bus_send(tv, &m, 2, now);
    sim_run(now + 400000);
    CHECK(cec_bus_result(tv) == CEC_RES_NACK, "unanswered frame NACKed");
    CHECK(tv->tx_fails == 1 && tv->tries == 3, "three attempts (%u)", tv->tries);
    CHECK(!cec_bus_receive(mx, &r), "frame for another address not delivered");

    // Broadcast.
    m = msg(2, 0x0F, 0x36);
    cec_bus_send(tv, &m, 4, now);
    sim_run(now + 200000);
    CHECK(cec_bus_result(tv) == CEC_RES_ACK, "broadcast sent");
    CHECK(cec_bus_receive(mx, &r) && r.d[0] == 0x0F && r.d[1] == 0x36, "broadcast received");

    // Polls: our own address is free (NACK) ...
    m = msg(1, 0x55);
    cec_bus_send(mx, &m, 1, now);
    sim_run(now + 200000);
    CHECK(cec_bus_result(mx) == CEC_RES_NACK, "poll of a free address NACKed (we must not ACK ourselves)");
    // ... unless another node already has it.
    cec_bus_t *other = add_node(2, 5, 3);
    cec_bus_send(mx, &m, 1, now);
    sim_run(now + 200000);
    CHECK(cec_bus_result(mx) == CEC_RES_ACK, "poll of a taken address ACKed");
    nodes[2].used = false;
    (void)other;

    // Longest frame: 16 bytes.
    m.len = 16;
    m.d[0] = 0x50;
    for (int i = 1; i < 16; i++) m.d[i] = (uint8_t)(i * 37);
    cec_bus_send(mx, &m, 4, now);
    sim_run(now + 600000);
    CHECK(cec_bus_result(mx) == CEC_RES_ACK, "16-byte frame acknowledged");
    CHECK(cec_bus_receive(tv, &r) && r.len == 16 && memcmp(r.d, m.d, 16) == 0, "16-byte frame intact");

    // Arbitration: both start together. The TV (initiator 0) wins on the first
    // initiator bit; the mixer backs off, then receives the TV's frame and sends its own.
    sim_reset();
    tv = add_node(0, 0, 8);
    mx = add_node(1, 5, 25);
    cec_msg_t a = msg(2, 0x05, 0x71), b = msg(3, 0x50, 0x7A, 0x32);
    cec_bus_send(tv, &a, 4, now);
    cec_bus_send(mx, &b, 4, now);
    sim_run(now + 600000);
    CHECK(mx->arb_lost == 1, "mixer lost arbitration (%u)", mx->arb_lost);
    CHECK(cec_bus_result(tv) == CEC_RES_ACK && cec_bus_result(mx) == CEC_RES_ACK, "both frames sent");
    CHECK(cec_bus_receive(mx, &r) && r.d[1] == 0x71, "loser received the winner's frame");
    CHECK(cec_bus_receive(tv, &r) && r.len == 3 && r.d[2] == 0x32, "winner received the loser's frame");
    CHECK(mx->rx_errors == 0 && tv->rx_errors == 0, "no bit errors");
}

// ---------------------------------------------------------------------------
// Protocol, with a fake device
// ---------------------------------------------------------------------------
static struct { bool on; float vol; bool mute; } dev;

static void d_volume(void *c, int dir) { (void)c; dev.vol += (float)dir; }
static void d_mute(void *c, int how) { (void)c; dev.mute = how == 2 ? !dev.mute : how == 1; }
static uint8_t d_status(void *c) { (void)c; return (uint8_t)((dev.mute ? 0x80 : 0) | (int)dev.vol); }
static const cec_dev_t devops = { d_volume, d_mute, d_status };

static cec_t cec;

// Pop the next queued frame, acknowledging it; returns false if none.
static bool pop(cec_msg_t *m, bool ack) {
    const cec_msg_t *h = cec_tx_peek(&cec, NULL);
    if (!h) return false;
    *m = *h;
    cec_tx_done(&cec, ack, 0);
    return true;
}

// Polls are left unanswered (address free); everything else is acknowledged.
static bool expect(const char *what, int n, ...) {
    cec_msg_t m;
    const cec_msg_t *h = cec_tx_peek(&cec, NULL);
    if (!pop(&m, !(h && h->len == 1))) { CHECK(0, "%s: nothing sent", what); return false; }
    va_list ap;
    va_start(ap, n);
    bool ok = m.len == n;
    for (int i = 0; i < n && ok; i++) ok = m.d[i] == (uint8_t)va_arg(ap, int);
    va_end(ap);
    if (!ok) {
        printf("  got:");
        for (int i = 0; i < m.len; i++) printf(" %02x", m.d[i]);
        printf("\n");
    }
    CHECK(ok, "%s", what);
    return ok;
}

static void rx(int n, ...) {
    uint8_t b[16];
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) b[i] = (uint8_t)va_arg(ap, int);
    va_end(ap);
    cec_rx(&cec, b, n, 0);
}

static void drain(void) { cec_msg_t m; while (pop(&m, true)) {} }

static void test_protocol(void) {
    dev.on = true;
    dev.vol = 40;
    dev.mute = false;
    cec_init(&cec, &devops, NULL);
    CHECK(!cec_tx_peek(&cec, NULL), "nothing sent before a TV is connected");

    // Claim: poll 5 (no answer), then report the physical address, ask the TV's
    // power state and start ARC.
    cec_set_pa(&cec, 0x2000, 0);
    expect("poll address 5", 1, 0x55);
    CHECK(cec.la == CEC_LA_AUDIO, "claimed logical address 5");
    expect("report physical address", 5, 0x5F, 0x84, 0x20, 0x00, 0x05);
    expect("give power status to TV", 2, 0x50, 0x8F);
    expect("initiate ARC", 2, 0x50, 0xC0);
    rx(2, 0x05, 0xC1);
    CHECK(cec.arc, "ARC on after <Report ARC Initiated>");

    // Mandatory answers.
    rx(2, 0x05, 0x83);
    expect("physical address on request", 5, 0x5F, 0x84, 0x20, 0x00, 0x05);
    rx(2, 0x05, 0x9F);
    expect("CEC version 1.4", 3, 0x50, 0x9E, 0x05);
    rx(2, 0x05, 0x46);
    expect("OSD name", 14, 0x50, 0x47, 'r', 'i', 'b', 'a', 'n', ' ', 'A', 'V', ' ', 'A', 'm', 'p');
    rx(2, 0x05, 0x8F);
    expect("power status on", 3, 0x50, 0x90, 0x00);
    rx(2, 0x05, 0x8C);
    expect("vendor ID declined", 4, 0x50, 0x00, 0x8C, 0x04);
    rx(2, 0x05, 0x3A);
    expect("unknown opcode aborted", 4, 0x50, 0x00, 0x3A, 0x00);
    rx(2, 0x0F, 0x3A);
    CHECK(!cec_tx_peek(&cec, NULL), "broadcasts never get <Feature Abort>");
    rx(2, 0x04, 0x8F);
    CHECK(!cec_tx_peek(&cec, NULL), "frames for other devices ignored");

    // Short audio descriptors: LPCM stereo and AC-3 5.1, in the order asked.
    rx(4, 0x05, 0xA4, 0x02, 0x01);      // asks for AC-3 and LPCM
    expect("AC-3 and LPCM descriptors", 8, 0x50, 0xA3, 0x15, 0x07, 0x50, 0x09, 0x07, 0x07);
    rx(3, 0x05, 0xA4, 0x02);            // AC-3 only
    expect("AC-3 descriptor", 5, 0x50, 0xA3, 0x15, 0x07, 0x50);
    rx(3, 0x05, 0xA4, 0x07);            // DTS only
    expect("DTS refused", 4, 0x50, 0x00, 0xA4, 0x03);

    // System Audio Mode and the TV remote's volume keys.
    rx(4, 0x05, 0x70, 0x00, 0x00);
    expect("system audio on", 3, 0x5F, 0x72, 0x01);
    CHECK(cec.sam, "SAM on");
    cec_tick(&cec, 1000);
    expect("volume shown after SAM on", 3, 0x50, 0x7A, 40);
    rx(3, 0x05, 0x44, 0x41);
    expect("volume up reported", 3, 0x50, 0x7A, 41);
    rx(2, 0x05, 0x45);
    rx(3, 0x05, 0x44, 0x42);
    rx(3, 0x05, 0x44, 0x42);
    expect("volume down", 3, 0x50, 0x7A, 40);
    expect("volume down", 3, 0x50, 0x7A, 39);
    rx(3, 0x05, 0x44, 0x43);
    expect("mute reported", 3, 0x50, 0x7A, 0x80 | 39);
    rx(3, 0x05, 0x44, 0x66);
    expect("restore volume", 3, 0x50, 0x7A, 39);
    rx(2, 0x05, 0x71);
    expect("give audio status", 3, 0x50, 0x7A, 39);
    rx(2, 0x05, 0x7D);
    expect("SAM status", 3, 0x50, 0x7E, 0x01);
    // Local changes are reported, rate-limited.
    cec_volume_changed(&cec, 2000);
    cec_volume_changed(&cec, 2001);
    cec_tick(&cec, 2002);
    expect("local volume change reported", 3, 0x50, 0x7A, 39);
    cec_volume_changed(&cec, 2010);
    cec_tick(&cec, 2020);
    CHECK(!cec_tx_peek(&cec, NULL), "rate limited");
    cec_tick(&cec, 2200);
    expect("then reported", 3, 0x50, 0x7A, 39);

    // TV standby: the mixer stays on (it has no standby); system audio and ARC end.
    rx(2, 0x0F, 0x36);
    CHECK(!cec.sam && !cec.arc && cec.tv_power == 1, "TV standby noted");
    CHECK(!cec_tx_peek(&cec, NULL), "nothing sent on TV standby");
    rx(2, 0x05, 0x8F);
    expect("power status still on", 3, 0x50, 0x90, 0x00);
    // The TV remote's power keys are not ours to act on.
    rx(3, 0x05, 0x44, 0x6C);
    rx(3, 0x05, 0x44, 0x40);
    CHECK(!cec_tx_peek(&cec, NULL), "power keys ignored");

    // TV on: it asks for system audio and ARC again.
    rx(4, 0x05, 0x70, 0x00, 0x00);
    expect("system audio on", 3, 0x5F, 0x72, 0x01);
    rx(2, 0x05, 0xC3);
    expect("initiate ARC on request", 2, 0x50, 0xC0);
    rx(2, 0x05, 0xC1);
    CHECK(cec.arc && cec.sam, "ARC and system audio back");

    // The TV asks to end ARC, and later to start it again.
    rx(2, 0x05, 0xC4);
    expect("terminate on request", 2, 0x50, 0xC5);
    rx(2, 0x05, 0xC2);
    rx(2, 0x05, 0xC3);
    expect("initiate on request", 2, 0x50, 0xC0);
    rx(2, 0x05, 0xC1);
    CHECK(cec.arc, "ARC on again");

    cec_tick(&cec, 6500);   // the volume report owed since system audio came on
    expect("volume after SAM on", 3, 0x50, 0x7A, 39);

    // ARC switched off in the settings; and a TV that refuses ARC.
    cec_arc_config(&cec, false, 7000);
    expect("terminate when disabled", 2, 0x50, 0xC5);
    rx(2, 0x05, 0xC2);
    rx(2, 0x05, 0xC3);
    expect("ARC request refused while disabled", 4, 0x50, 0x00, 0xC3, 0x04);
    cec_arc_config(&cec, true, 8000);
    expect("initiate when enabled", 2, 0x50, 0xC0);
    rx(4, 0x05, 0x00, 0xC0, 0x04);
    CHECK(cec.arc_unsupported, "refusal noted");
    cec_tick(&cec, 20000);
    CHECK(!cec_tx_peek(&cec, NULL), "no retries after a refusal");

    // ARC retries when the TV does not answer.
    cec_set_pa(&cec, 0x1000, 30000);
    expect("poll again for the new address", 1, 0x55);
    expect("report new PA", 5, 0x5F, 0x84, 0x10, 0x00, 0x05);
    drain();
    cec_tick(&cec, 30000 + 3000);
    expect("ARC retry 2", 2, 0x50, 0xC0);
    cec_tick(&cec, 30000 + 6000);
    expect("ARC retry 3", 2, 0x50, 0xC0);
    cec_tick(&cec, 30000 + 9000);
    CHECK(!cec_tx_peek(&cec, NULL), "gives up after 3 tries");

    // Address taken by another audio system: stay unregistered and silent.
    cec_set_pa(&cec, 0x3000, 40000);
    cec_msg_t m;
    pop(&m, true);   // the poll is ACKed
    CHECK(cec.la == CEC_LA_UNREG, "unregistered when 5 is taken");
    rx(2, 0x05, 0x8F);
    CHECK(!cec_tx_peek(&cec, NULL), "an unregistered device answers nothing");

    // Unplug.
    cec_set_pa(&cec, CEC_PA_NONE, 50000);
    CHECK(cec.la == CEC_LA_UNREG && !cec_tx_peek(&cec, NULL), "unplugged");
}

// ---------------------------------------------------------------------------
// Full stack: mixer protocol and bus against a scripted TV on the simulated wire.
// ---------------------------------------------------------------------------
static void test_stack(void) {
    sim_reset();
    cec_bus_t *tv = add_node(0, 0, 10), *mx = add_node(1, CEC_LA_UNREG, 30);
    dev.on = true;
    dev.vol = 50;
    cec_init(&cec, &devops, NULL);
    cec_set_pa(&cec, 0x1000, 0);
    uint8_t gen = cec.gen;
    bool inflight = false;
    int tv_got_arc = 0, tv_got_pa = 0, tv_got_vol = 0;
    cec_msg_t r;
    for (int step = 0; step < 4000; step++) {
        // mixer glue: send the queue head, report its result
        if (!inflight) {
            uint8_t retries;
            const cec_msg_t *h = cec_tx_peek(&cec, &retries);
            if (h && cec_bus_send(mx, h, retries, now)) { inflight = true; gen = cec.gen; }
        } else {
            cec_tx_result_t res = cec_bus_result(mx);
            if (res != CEC_RES_NONE) {
                inflight = false;
                if (gen == cec.gen) cec_tx_done(&cec, res == CEC_RES_ACK, now / 1000);
                mx->la = cec.la;
            }
        }
        while (cec_bus_receive(mx, &r)) cec_rx(&cec, r.d, r.len, now / 1000);
        cec_tick(&cec, now / 1000);
        // TV script
        while (cec_bus_receive(tv, &r)) {
            if (r.len >= 2 && r.d[1] == 0x84) tv_got_pa++;
            if (r.len >= 2 && r.d[1] == 0xC0) {
                tv_got_arc++;
                cec_msg_t a = msg(2, 0x05, 0xC1);
                cec_bus_send(tv, &a, 4, now);
            }
            if (r.len >= 3 && r.d[1] == 0x7A) tv_got_vol = r.d[2];
        }
        if (step == 2000) {          // TV turns on system audio, then presses volume up
            cec_msg_t a = msg(4, 0x05, 0x70, 0x10, 0x00);
            cec_bus_send(tv, &a, 4, now);
        }
        if (step == 3000) {
            cec_msg_t a = msg(3, 0x05, 0x44, 0x41);
            cec_bus_send(tv, &a, 4, now);
        }
        sim_run(now + 500);
    }
    CHECK(cec.la == CEC_LA_AUDIO, "claimed over the wire");
    CHECK(tv_got_pa == 1, "TV got the physical address (%d)", tv_got_pa);
    CHECK(tv_got_arc == 1 && cec.arc, "ARC started over the wire");
    CHECK(cec.sam, "system audio on over the wire");
    CHECK(dev.vol == 51 && tv_got_vol == 51, "volume key over the wire (vol %d, reported %d)", (int)dev.vol, tv_got_vol);
    CHECK(mx->rx_errors == 0 && tv->rx_errors == 0, "no bit errors");
}

// ---------------------------------------------------------------------------
// EDID
// ---------------------------------------------------------------------------
static void fix_sum(uint8_t *b) {
    uint8_t s = 0;
    for (int i = 0; i < 127; i++) s = (uint8_t)(s + b[i]);
    b[127] = (uint8_t)(0x100 - s);
}

static void test_edid(void) {
    uint8_t e[256];
    memset(e, 0, sizeof e);
    static const uint8_t hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    memcpy(e, hdr, 8);
    e[126] = 1;
    fix_sum(e);
    uint8_t *x = e + 128;
    x[0] = 0x02; x[1] = 0x03; x[2] = 4 + 4 + 8;   // data blocks: audio (3 bytes + hdr), HDMI VSDB (7 + hdr)
    x[4] = (1 << 5) | 3; x[5] = 0x09; x[6] = 0x07; x[7] = 0x07;
    x[8] = (3 << 5) | 7; x[9] = 0x03; x[10] = 0x0C; x[11] = 0x00; x[12] = 0x30; x[13] = 0x00; x[14] = 0x80; x[15] = 0;
    fix_sum(x);
    CHECK(cec_edid_pa(e, 256) == 0x3000, "PA from VSDB (%04x)", cec_edid_pa(e, 256));
    x[127]++;
    CHECK(cec_edid_pa(e, 256) == CEC_PA_NONE, "bad checksum rejected");
    x[127]--;
    CHECK(cec_edid_pa(e, 128) == CEC_PA_NONE, "no extension read: no PA");
    e[0] = 1;
    CHECK(cec_edid_pa(e, 256) == CEC_PA_NONE, "bad header rejected");

    char b[16];
    uint16_t pa;
    cec_pa_str(0x1200, b, sizeof b);
    CHECK(strcmp(b, "1.2.0.0") == 0, "pa string");
    CHECK(cec_pa_parse("2.1.0.0", &pa) && pa == 0x2100, "pa parse");
    CHECK(!cec_pa_parse("2.1.0", &pa) && !cec_pa_parse("21.0.0.0", &pa) && !cec_pa_parse("a.0.0.0", &pa),
          "bad pa rejected");
}

int main(void) {
    test_bus();
    test_protocol();
    test_stack();
    test_edid();
    if (failures) {
        printf("test_cec: %d FAILED\n", failures);
        return 1;
    }
    printf("test_cec: bus, arbitration, protocol, full stack and EDID ok\n");
    return 0;
}
