// AC-3 (Dolby Digital) decoder, after ETSI TS 102 366 (A/52) clauses 4-6.
//
// Portable C with no library calls on the decode path, so it can run on core 1
// from RAM (AC3_RAM puts the code there on the RP2350). Decodes 32, 44.1 and
// 48 kHz streams of every channel mode (1+1 to 3/2, with or without LFE),
// including block switching, coupling, rematrixing, delta bit allocation and
// dynamic range control. E-AC-3 (bsid > 10) is rejected.
//
// Use: ac3_tables_init() once (it uses libm, so not from core 1), then per
// syncframe ac3_frame_begin() and ac3_block() for blocks 0..5, each giving 256
// samples of the six output channels in AC3_OUT_* order (absent channels are
// silent). Samples are floats with full scale at +-1.0.
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifndef AC3_RAM
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "pico.h"
#define AC3_RAM(f) __not_in_flash_func(f)    // core 1 runs it while core 0 may write flash
// Tables: GCC moves never-written static arrays to .rodata (flash); keep them in RAM.
#define AC3_RAM_DATA __attribute__((section(".data.ac3")))
#else
#define AC3_RAM(f) f
#define AC3_RAM_DATA
#endif
#endif

#define AC3_MAX_FRAME_BYTES  3840      // 640 kbit/s at 32 kHz
#define AC3_BLOCK_SAMPLES    256
#define AC3_BLOCKS           6
#define AC3_FRAME_SAMPLES    (AC3_BLOCK_SAMPLES * AC3_BLOCKS)

// Output channel order: the mixer's 5.1 outputs.
enum { AC3_OUT_FL, AC3_OUT_FR, AC3_OUT_C, AC3_OUT_LFE, AC3_OUT_SL, AC3_OUT_SR, AC3_OUT_N };

typedef enum {
    AC3_OK = 0,
    AC3_ERR_SYNC = -1,      // no syncword
    AC3_ERR_HEADER = -2,    // reserved fscod/frmsizecod, or not AC-3 (bsid)
    AC3_ERR_LENGTH = -3,    // fewer bytes than the frame needs
    AC3_ERR_CRC = -4,
    AC3_ERR_DATA = -5,      // inconsistent block data (ran past the frame, bad values)
} ac3_err_t;

typedef struct {
    // From the frame header (valid after ac3_frame_begin).
    int fs;                 // Hz
    int bitrate;            // kbit/s
    int frame_bytes;
    int bsid, bsmod, acmod, lfeon, nfchans;
    int dsurmod;            // 2/0: 2 = Dolby Surround encoded, 1 = not, 0 = not indicated
    int dialnorm;           // -dB
    // Options.
    bool drc;               // apply dynrng (default true, as A/52 requires)

    // ---- internal ----
    const uint8_t *buf;
    uint32_t pos, end;      // bit positions
    bool overrun;

    int blksw[5], dithflag[5];
    float dynrng[2];
    int cplinu, chincpl[5], phsflginu, cplbegf, cplendf, ncplsubnd, ncplbnd;
    uint8_t cplbndstrc[18];
    float cplco[5][18];     // per coupling sub-band
    uint8_t phsflg[18];
    int rematstr, rematflg[4];
    int cplexpstr, chexpstr[5], lfeexpstr;
    int strtmant[7], endmant[7];      // fbw 0..4, lfe 5, coupling 6
    int sdcycod, fdcycod, sgaincod, dbpbcod, floorcod;
    int csnroffst, fsnroffst[7], fgaincod[7];
    int cplfleak, cplsleak;
    int deltbae[7], deltnseg[7];
    uint8_t deltoffst[7][8], deltlen[7][8], deltba[7][8];
    bool new_bap[7];
    uint8_t exps[7][256];
    uint8_t bap[7][256];
    float coef[7][256];
    float delay[AC3_OUT_N][256];      // overlap-add state per output channel
    uint32_t rnd;                     // dither generator
    float dither_gain;                // set by ac3_reset (0.707 full scale); 0 = no dither (tests)
} ac3_dec_t;

void ac3_tables_init(void);
void ac3_reset(ac3_dec_t *d);         // clear the overlap state (after a gap or an error)

// Size of the syncframe starting at `b` (n >= 5 bytes available); 0 if it is
// not a valid AC-3 header. Optionally its sample rate.
int ac3_frame_size(const uint8_t *b, int n, int *fs);

// Check the frame (syncword, header, both CRCs) and read its BSI.
ac3_err_t ac3_frame_begin(ac3_dec_t *d, const uint8_t *frame, int nbytes);

// Decode audio block `blk` (0..5, in order) into out[AC3_OUT_N][256].
ac3_err_t ac3_block(ac3_dec_t *d, int blk, float out[AC3_OUT_N][AC3_BLOCK_SAMPLES]);
