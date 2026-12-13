// Host tests for the S/PDIF frame parser (spdif_rx.h). Build and run: make -C test
#include <stdio.h>
#include <stdlib.h>
#include "../src/spdif_rx.h"
#include "spdif_enc.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

#define NF 2000
static int32_t src[NF][2];
static uint32_t words[NF * 4 + 8];
static int32_t got[NF][2];

static int32_t rnd24(void) { return (int32_t)(((uint32_t)rand() << 12 ^ (uint32_t)rand()) << 8); }

static uint32_t encode(uint32_t level, uint32_t skip_ui, uint32_t bad_at) {
    spenc_t e;
    spenc_init(&e, level);
    e.bad_parity_at = bad_at;
    uint32_t n = 0;
    for (uint32_t i = 0; i < skip_ui; i++) spenc_ui(&e, (i / 3) & 1u, words, &n);   // junk before the stream
    for (uint32_t f = 0; f < NF; f++) spenc_frame(&e, src[f][0], src[f][1], words, &n);
    return n;
}

// Index in src of got[0], or -1.
static int align(uint32_t n_got) {
    for (int k = 0; k < 8; k++)
        if (n_got && got[0][0] == src[k][0] && got[0][1] == src[k][1]) return k;
    return -1;
}

int main(void) {
    srand(3);
    for (uint32_t f = 0; f < NF; f++) { src[f][0] = rnd24(); src[f][1] = rnd24(); }

    printf("frames decoded exactly at every alignment and both polarities\n");
    int bad = 0;
    for (uint32_t skip = 0; skip < 64; skip += 5)
        for (uint32_t pol = 0; pol < 2; pol++) {
            uint32_t n = encode(pol, skip, 0), n_got = 0;
            sprx_t p;
            sprx_init(&p);
            for (uint32_t i = 0; i < n; i++) sprx_word(&p, words[i], &got[0][0], &n_got, NF);
            int k = align(n_got);
            if (k < 0 || n_got < NF - 7) { bad++; continue; }
            for (uint32_t i = 0; i < n_got; i++)
                if (got[i][0] != src[i + k][0] || got[i][1] != src[i + k][1]) { bad++; break; }
            if (p.parity_errors || p.sync_losses || p.blocks < NF / 192) bad++;
        }
    CHECK(bad == 0, "%d of 26 runs wrong", bad);

    printf("a parity error holds the previous sample and is counted\n");
    {
        uint32_t n = encode(0, 0, 100), n_got = 0;
        sprx_t p;
        sprx_init(&p);
        for (uint32_t i = 0; i < n; i++) sprx_word(&p, words[i], &got[0][0], &n_got, NF);
        int k = align(n_got);
        CHECK(k >= 0 && p.parity_errors == 1, "align %d parity %u", k, p.parity_errors);
        if (k >= 0) {
            uint32_t i = 100 - (uint32_t)k;
            CHECK(got[i][0] == src[99][0] && got[i][1] == src[100][1], "held sample wrong");
            CHECK(got[i + 1][0] == src[101][0], "next sample wrong");
        }
    }

    printf("a damaged stream loses sync and recovers within a few frames\n");
    {
        uint32_t n = encode(1, 0, 0), n_got = 0;
        for (uint32_t i = 400; i < 404; i++) words[i] ^= 0x0F0F0F0Fu;          // corrupt 1 frame
        words[900] = 0xFFFFFFFFu;                                              // a stuck line
        sprx_t p;
        sprx_init(&p);
        for (uint32_t i = 0; i < n; i++) sprx_word(&p, words[i], &got[0][0], &n_got, NF);
        CHECK(p.sync_losses >= 2, "sync losses %u", p.sync_losses);
        CHECK(n_got >= NF - 20, "only %u frames", n_got);
        // The tail must be exact.
        int ok = 1;
        for (uint32_t i = 0; i < 50; i++)
            if (got[n_got - 1 - i][0] != src[NF - 1 - i][0] || got[n_got - 1 - i][1] != src[NF - 1 - i][1]) ok = 0;
        CHECK(ok, "tail differs after recovery");
    }

    printf("noise and silence never produce frames\n");
    {
        sprx_t p;
        sprx_init(&p);
        uint32_t n_got = 0;
        for (uint32_t i = 0; i < 4000; i++) sprx_word(&p, (uint32_t)rand() ^ ((uint32_t)rand() << 16), &got[0][0], &n_got, NF);
        for (uint32_t i = 0; i < 4000; i++) sprx_word(&p, 0, &got[0][0], &n_got, NF);
        CHECK(n_got == 0, "%u frames from noise", n_got);
    }
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL S/PDIF PARSER TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
