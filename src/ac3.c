// AC-3 decoder: see ac3.h. Clause and table numbers refer to ETSI TS 102 366
// V1.4.1 (the AC-3 part is identical to ATSC A/52).
//
// Everything reachable from ac3_frame_begin/ac3_block is AC3_RAM code, uses
// only tables in RAM (non-const), single-precision arithmetic and no library
// calls, so it can run on core 1 while core 0 writes flash.

#include "ac3.h"

#include <math.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Tables
// ---------------------------------------------------------------------------
// latab (Table 6.14), hth (Table 6.15) and the transform window (Table 6.33),
// extracted from the specification by a script.
#include "ac3_tables.inc"

static AC3_RAM_DATA int16_t slowdec[4] = { 0x0f, 0x11, 0x13, 0x15 };                     // Table 6.6
static AC3_RAM_DATA int16_t fastdec[4] = { 0x3f, 0x53, 0x67, 0x7b };                     // Table 6.7
static AC3_RAM_DATA int16_t slowgain[4] = { 0x540, 0x4d8, 0x478, 0x410 };                // Table 6.8
static AC3_RAM_DATA int16_t dbpbtab[4] = { 0x000, 0x700, 0x900, 0xb00 };                 // Table 6.9
static AC3_RAM_DATA int16_t floortab[8] = { 0x2f0, 0x2b0, 0x270, 0x230, 0x1f0, 0x170, 0x0f0, -2048 };  // Table 6.10
static AC3_RAM_DATA int16_t fastgain[8] = { 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380, 0x400 };  // Table 6.11
static AC3_RAM_DATA uint8_t bndtab[50], bndsz[50];                                        // Table 6.12 (built)
static AC3_RAM_DATA uint8_t masktab[256];                                                 // Table 6.13 (built)
static AC3_RAM_DATA uint8_t baptab[64] = {                                                // Table 6.16
    0, 1, 1, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10,
    10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
};
static AC3_RAM_DATA uint8_t qntztab[16] = { 0, 5, 7, 3, 7, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };   // Table 6.18 (bits)

// Symmetric quantiser levels (Tables 6.19-6.23).
static float q1[3], q2[5], q3[8], q4[11], q5[16];
static AC3_RAM_DATA float pow2neg[32];          // 2^-n
static float asym_scale[17];       // 2^-(bits-1)

// Words per syncframe at 48 kHz = 2 x kbit/s; 32 kHz = 3 x; 44.1 kHz from the formula (Table 4.13).
static AC3_RAM_DATA int16_t bitrates[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };

// Transform: pre/post twiddles for N = 512 (xcos1, xsin1) and 256 (xcos2, xsin2),
// IFFT twiddles e^{+j 2 pi k / 128} and the 7-bit bit-reversal order.
static float xcos1[128], xsin1[128], xcos2[64], xsin2[64];
static float fft_c[64], fft_s[64];
static uint8_t bitrev[128];
static AC3_RAM_DATA uint16_t crc_tab[256];

static int ac3_words(int fscod, int frmsizecod) {
    int kbps = bitrates[frmsizecod >> 1];
    if (fscod == 0) return kbps * 2;
    if (fscod == 2) return kbps * 3;
    return (int)((uint32_t)kbps * 1000u * 1536u / (44100u * 16u)) + (frmsizecod & 1);
}

void ac3_tables_init(void) {
    // Banding (Table 6.12): 28 bands of 1 bin, then widths 3, 6, 12, 24.
    int b = 0, bin = 0;
    for (; b < 28; b++) { bndtab[b] = (uint8_t)bin; bndsz[b] = 1; bin++; }
    static const int w[4] = { 3, 6, 12, 24 }, cnt[4] = { 7, 6, 4, 5 };
    for (int g = 0; g < 4; g++)
        for (int i = 0; i < cnt[g]; i++, b++) { bndtab[b] = (uint8_t)bin; bndsz[b] = (uint8_t)w[g]; bin += w[g]; }
    for (int i = 0; i < 256; i++) masktab[i] = 0;
    for (b = 0; b < 50; b++)
        for (int k = bndtab[b]; k < bndtab[b] + bndsz[b] && k < 253; k++) masktab[k] = (uint8_t)b;

    for (int i = 0; i < 3; i++) q1[i] = (float)(2 * i - 2) / 3.0f;
    for (int i = 0; i < 5; i++) q2[i] = (float)(2 * i - 4) / 5.0f;
    for (int i = 0; i < 8; i++) q3[i] = i < 7 ? (float)(2 * i - 6) / 7.0f : 0.0f;
    for (int i = 0; i < 11; i++) q4[i] = (float)(2 * i - 10) / 11.0f;
    for (int i = 0; i < 16; i++) q5[i] = i < 15 ? (float)(2 * i - 14) / 15.0f : 0.0f;
    for (int i = 0; i < 32; i++) pow2neg[i] = ldexpf(1.0f, -i);
    for (int i = 1; i <= 16; i++) asym_scale[i] = ldexpf(1.0f, -(i - 1));

    for (int k = 0; k < 128; k++) {
        xcos1[k] = (float)-cos(2.0 * M_PI * (8 * k + 1) / (8.0 * 512));
        xsin1[k] = (float)-sin(2.0 * M_PI * (8 * k + 1) / (8.0 * 512));
    }
    for (int k = 0; k < 64; k++) {
        xcos2[k] = (float)-cos(2.0 * M_PI * (8 * k + 1) / (4.0 * 512));
        xsin2[k] = (float)-sin(2.0 * M_PI * (8 * k + 1) / (4.0 * 512));
        fft_c[k] = (float)cos(2.0 * M_PI * k / 128.0);
        fft_s[k] = (float)sin(2.0 * M_PI * k / 128.0);
    }
    for (int i = 0; i < 128; i++) {
        int r = 0;
        for (int j = 0; j < 7; j++) if (i & (1 << j)) r |= 1 << (6 - j);
        bitrev[i] = (uint8_t)r;
    }
    // CRC-16, x^16 + x^15 + x^2 + 1, MSB first.
    for (int i = 0; i < 256; i++) {
        uint16_t c = (uint16_t)(i << 8);
        for (int j = 0; j < 8; j++) c = (uint16_t)((c & 0x8000u) ? ((unsigned)c << 1) ^ 0x8005u : (unsigned)c << 1);
        crc_tab[i] = c;
    }
}

void ac3_reset(ac3_dec_t *d) {
    for (int c = 0; c < AC3_OUT_N; c++)
        for (int i = 0; i < 256; i++) d->delay[c][i] = 0.0f;
    if (!d->rnd) d->rnd = 1;
    d->dither_gain = 0.707f / 2147483648.0f;   // uniform +-0.707 (clause 6.3.4)
}

// ---------------------------------------------------------------------------
// Bit reader (MSB first)
// ---------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint32_t getb(ac3_dec_t *d, int n) {
    uint32_t v = 0;
    if (d->pos + (uint32_t)n > d->end) { d->overrun = true; d->pos = d->end; return 0; }
    for (int i = 0; i < n; i++) {
        uint32_t p = d->pos++;
        v = (v << 1) | ((d->buf[p >> 3] >> (7 - (p & 7))) & 1u);
    }
    return v;
}

static inline __attribute__((always_inline)) void skipb(ac3_dec_t *d, uint32_t n) {
    if (d->pos + n > d->end) { d->overrun = true; d->pos = d->end; } else d->pos += n;
}

// ---------------------------------------------------------------------------
// Frame header
// ---------------------------------------------------------------------------
int AC3_RAM(ac3_frame_size)(const uint8_t *b, int n, int *fs) {
    if (n < 6 || b[0] != 0x0B || b[1] != 0x77) return 0;
    int fscod = b[4] >> 6, frmsizecod = b[4] & 0x3F, bsid = b[5] >> 3;
    if (fscod == 3 || frmsizecod > 37 || bsid > 10) return 0;
    if (fs) *fs = fscod == 0 ? 48000 : (fscod == 1 ? 44100 : 32000);
    return ac3_words(fscod, frmsizecod) * 2;
}

static uint16_t AC3_RAM(crc16)(uint16_t crc, const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) crc = (uint16_t)((crc << 8) ^ crc_tab[(crc >> 8) ^ p[i]]);
    return crc;
}

ac3_err_t AC3_RAM(ac3_frame_begin)(ac3_dec_t *d, const uint8_t *f, int nbytes) {
    if (nbytes < 6 || f[0] != 0x0B || f[1] != 0x77) return AC3_ERR_SYNC;
    int fscod = f[4] >> 6, frmsizecod = f[4] & 0x3F;
    if (fscod == 3 || frmsizecod > 37) return AC3_ERR_HEADER;
    int bytes = ac3_words(fscod, frmsizecod) * 2;
    if (nbytes < bytes) return AC3_ERR_LENGTH;
    int words = bytes / 2, w58 = (words >> 1) + (words >> 3);
    uint16_t c = crc16(0, f + 2, w58 * 2 - 2);
    if (c != 0) return AC3_ERR_CRC;
    if (crc16(c, f + w58 * 2, bytes - w58 * 2) != 0) return AC3_ERR_CRC;

    d->buf = f;
    d->pos = 40;
    d->end = (uint32_t)bytes * 8u;
    d->overrun = false;
    d->fs = fscod == 0 ? 48000 : (fscod == 1 ? 44100 : 32000);
    d->bitrate = bitrates[frmsizecod >> 1];
    d->frame_bytes = bytes;

    // BSI (clause 4.3.2)
    d->bsid = (int)getb(d, 5);
    if (d->bsid > 8 && d->bsid != 9 && d->bsid != 10) return AC3_ERR_HEADER;
    if (d->bsid > 8) return AC3_ERR_HEADER;     // 9, 10: half/quarter rate AC-3 (not decoded)
    d->bsmod = (int)getb(d, 3);
    d->acmod = (int)getb(d, 3);
    static AC3_RAM_DATA int8_t nf[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };   // not const: tables stay in RAM
    d->nfchans = nf[d->acmod];
    if ((d->acmod & 1) && d->acmod != 1) getb(d, 2);    // cmixlev
    if (d->acmod & 4) getb(d, 2);                       // surmixlev
    if (d->acmod == 2) getb(d, 2);                      // dsurmod
    d->lfeon = (int)getb(d, 1);
    d->dialnorm = (int)getb(d, 5);
    if (getb(d, 1)) getb(d, 8);                         // compre, compr
    if (getb(d, 1)) getb(d, 8);                         // langcode
    if (getb(d, 1)) getb(d, 7);                         // audprodie: mixlevel, roomtyp
    if (d->acmod == 0) {
        getb(d, 5);
        if (getb(d, 1)) getb(d, 8);
        if (getb(d, 1)) getb(d, 8);
        if (getb(d, 1)) getb(d, 7);
    }
    getb(d, 2);                                         // copyrightb, origbs
    if (getb(d, 1)) getb(d, 14);                        // timecod1 (xbsi1 when bsid = 6)
    if (getb(d, 1)) getb(d, 14);                        // timecod2 (xbsi2)
    if (getb(d, 1)) skipb(d, (getb(d, 6) + 1u) * 8u);   // addbsi
    if (d->overrun) return AC3_ERR_DATA;

    // Per-frame state reset.
    d->dynrng[0] = d->dynrng[1] = 1.0f;
    d->cplinu = 0;
    for (int c = 0; c < 7; c++) { d->deltbae[c] = 2; d->deltnseg[c] = 0; }
    return AC3_OK;
}

// ---------------------------------------------------------------------------
// Exponents (clause 6.1.3)
// ---------------------------------------------------------------------------
static bool AC3_RAM(decode_exps)(ac3_dec_t *d, int expstr, int ngrps, int absexp, uint8_t *dst) {
    int grpsize = expstr == 3 ? 4 : expstr;   // 1 d15, 2 d25, 4 d45
    int prev = absexp, k = 0;
    dst[k++] = (uint8_t)absexp;
    for (int g = 0; g < ngrps; g++) {
        int gexp = (int)getb(d, 7);
        if (gexp > 124) return false;
        int m[3] = { gexp / 25, (gexp % 25) / 5, gexp % 5 };
        for (int j = 0; j < 3; j++) {
            prev += m[j] - 2;
            if (prev < 0 || prev > 24) return false;
            for (int r = 0; r < grpsize; r++) if (k < 256) dst[k++] = (uint8_t)prev;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Bit allocation (clause 6.2.2). c: 0..4 fbw, 5 lfe, 6 coupling.
// ---------------------------------------------------------------------------
static inline __attribute__((always_inline)) int logadd(int a, int b) {
    int c = a - b;
    int addr = (c < 0 ? -c : c) >> 1;
    if (addr > 255) addr = 255;
    return c >= 0 ? a + latab[addr] : b + latab[addr];
}

static inline __attribute__((always_inline)) int calc_lowcomp(int a, int b0, int b1, int bin) {
    if (bin < 7) {
        if (b0 + 256 == b1) a = 384;
        else if (b0 > b1) { a -= 64; if (a < 0) a = 0; }
    } else if (bin < 20) {
        if (b0 + 256 == b1) a = 320;
        else if (b0 > b1) { a -= 64; if (a < 0) a = 0; }
    } else {
        a -= 128;
        if (a < 0) a = 0;
    }
    return a;
}

static inline __attribute__((always_inline)) int imax(int a, int b) { return a > b ? a : b; }
static inline __attribute__((always_inline)) int imin(int a, int b) { return a < b ? a : b; }

static void AC3_RAM(bit_alloc)(ac3_dec_t *d, int c, int fscod_idx) {
    int start = d->strtmant[c], end = d->endmant[c];
    uint8_t *bap = d->bap[c];
    const uint8_t *exp = d->exps[c];
    if (end <= start) return;

    int sdecay = slowdec[d->sdcycod], fdecay = fastdec[d->fdcycod];
    int sgain = slowgain[d->sgaincod], dbknee = dbpbtab[d->dbpbcod], floor = floortab[d->floorcod];
    int fgain = fastgain[d->fgaincod[c]];
    int snroffset = (((d->csnroffst - 15) * 16) + d->fsnroffst[c]) * 4;
    int fastleak = 0, slowleak = 0, lowcomp = 0;
    if (c == 6) {
        fastleak = (d->cplfleak << 8) + 768;
        slowleak = (d->cplsleak << 8) + 768;
    }

    static int16_t psd[256], bndpsd[50], excite[50], mask[50];   // static: core 1's stack is small
    for (int bin = start; bin < end; bin++) psd[bin] = (int16_t)(3072 - (exp[bin] << 7));

    // psd integration
    int j = start, k = masktab[start], lastbin;
    do {
        lastbin = imin(bndtab[k] + bndsz[k], end);
        int v = psd[j++];
        for (int i = j; i < lastbin; i++) v = logadd(v, psd[j++]);
        bndpsd[k] = (int16_t)v;
        k++;
    } while (end > lastbin);

    // excitation
    int bndstrt = masktab[start], bndend = masktab[end - 1] + 1, begin;
    if (bndstrt == 0) {
        lowcomp = calc_lowcomp(lowcomp, bndpsd[0], bndpsd[1], 0);
        excite[0] = (int16_t)(bndpsd[0] - fgain - lowcomp);
        lowcomp = calc_lowcomp(lowcomp, bndpsd[1], bndpsd[2], 1);
        excite[1] = (int16_t)(bndpsd[1] - fgain - lowcomp);
        begin = 7;
        for (int bin = 2; bin < 7; bin++) {
            if (bndend != 7 || bin != 6) lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], bin);
            fastleak = bndpsd[bin] - fgain;
            slowleak = bndpsd[bin] - sgain;
            excite[bin] = (int16_t)(fastleak - lowcomp);
            if (bndend != 7 || bin != 6) {
                if (bndpsd[bin] <= bndpsd[bin + 1]) { begin = bin + 1; break; }
            }
        }
        for (int bin = begin; bin < imin(bndend, 22); bin++) {
            if (bndend != 7 || bin != 6) lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], bin);
            fastleak -= fdecay;
            fastleak = imax(fastleak, bndpsd[bin] - fgain);
            slowleak -= sdecay;
            slowleak = imax(slowleak, bndpsd[bin] - sgain);
            excite[bin] = (int16_t)imax(fastleak - lowcomp, slowleak);
        }
        begin = 22;
    } else {
        begin = bndstrt;
    }
    for (int bin = begin; bin < bndend; bin++) {
        fastleak -= fdecay;
        fastleak = imax(fastleak, bndpsd[bin] - fgain);
        slowleak -= sdecay;
        slowleak = imax(slowleak, bndpsd[bin] - sgain);
        excite[bin] = (int16_t)imax(fastleak, slowleak);
    }

    // masking curve
    for (int bin = bndstrt; bin < bndend; bin++) {
        int e = excite[bin];
        if (bndpsd[bin] < dbknee) e += (dbknee - bndpsd[bin]) >> 2;
        mask[bin] = (int16_t)imax(e, hth[fscod_idx][bin]);
    }

    // delta bit allocation
    if (c != 5 && (d->deltbae[c] == 0 || d->deltbae[c] == 1)) {
        int band = 0;
        for (int seg = 0; seg <= d->deltnseg[c]; seg++) {
            band += d->deltoffst[c][seg];
            int delta = d->deltba[c][seg] >= 4 ? (d->deltba[c][seg] - 3) * 128 : (d->deltba[c][seg] - 4) * 128;
            for (int n = 0; n < d->deltlen[c][seg] && band < 50; n++) mask[band++] += (int16_t)delta;
        }
    }

    // bit allocation pointers
    int i = start;
    j = masktab[start];
    do {
        lastbin = imin(bndtab[j] + bndsz[j], end);
        int m = mask[j] - snroffset - floor;
        if (m < 0) m = 0;
        m &= 0x1fe0;
        m += floor;
        for (int n = i; n < lastbin; n++) {
            int addr = (psd[i] - m) >> 5;
            addr = addr < 0 ? 0 : (addr > 63 ? 63 : addr);
            bap[i] = baptab[addr];
            i++;
        }
        j++;
    } while (end > lastbin);
}

// ---------------------------------------------------------------------------
// Mantissas (clause 6.3)
// ---------------------------------------------------------------------------
typedef struct {
    float g1[3], g2[3], g4[2];
    int n1, n2, n4;
} groups_t;

#define BAP0_MARK 1e30f     // coupling channel: "no bits", dithered per channel later

static inline __attribute__((always_inline)) float dither(ac3_dec_t *d) {
    d->rnd = d->rnd * 1664525u + 1013904223u;
    return (float)(int32_t)d->rnd * d->dither_gain;
}

// Mantissas of channel c for bins [start, end): coef = mantissa x 2^-exp.
static bool AC3_RAM(get_mants)(ac3_dec_t *d, int c, groups_t *g, bool dith) {
    const uint8_t *bap = d->bap[c], *exp = d->exps[c];
    float *coef = d->coef[c];
    for (int bin = d->strtmant[c]; bin < d->endmant[c]; bin++) {
        float m;
        int code;
        switch (bap[bin]) {
        case 0:
            if (c == 6) { coef[bin] = BAP0_MARK; continue; }
            m = dith ? dither(d) : 0.0f;
            break;
        case 1:
            if (g->n1 == 0) {
                code = (int)getb(d, 5);
                if (code > 26) return false;
                g->g1[0] = q1[code / 9]; g->g1[1] = q1[(code % 9) / 3]; g->g1[2] = q1[code % 3];
                g->n1 = 3;
            }
            m = g->g1[3 - g->n1--];
            break;
        case 2:
            if (g->n2 == 0) {
                code = (int)getb(d, 7);
                if (code > 124) return false;
                g->g2[0] = q2[code / 25]; g->g2[1] = q2[(code % 25) / 5]; g->g2[2] = q2[code % 5];
                g->n2 = 3;
            }
            m = g->g2[3 - g->n2--];
            break;
        case 3:
            m = q3[getb(d, 3)];
            break;
        case 4:
            if (g->n4 == 0) {
                code = (int)getb(d, 7);
                if (code > 120) return false;
                g->g4[0] = q4[code / 11]; g->g4[1] = q4[code % 11];
                g->n4 = 2;
            }
            m = g->g4[2 - g->n4--];
            break;
        case 5:
            m = q5[getb(d, 4)];
            break;
        default: {
            int bits = qntztab[bap[bin]];
            int32_t v = (int32_t)(getb(d, bits) << (32 - bits)) >> (32 - bits);
            m = (float)v * asym_scale[bits];
            break;
        }
        }
        coef[bin] = m * pow2neg[exp[bin]];
    }
    return !d->overrun;
}

// ---------------------------------------------------------------------------
// Inverse transform (clause 6.9.4)
// ---------------------------------------------------------------------------
// In-place complex IFFT (no scaling), n = 128 or 64.
static void AC3_RAM(ifft)(float *re, float *im, int n) {
    int shift = n == 128 ? 0 : 1;
    for (int i = 0; i < n; i++) {
        int r = bitrev[i] >> shift;
        if (r > i) {
            float t = re[i]; re[i] = re[r]; re[r] = t;
            t = im[i]; im[i] = im[r]; im[r] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1, step = 128 / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = fft_c[k * step], wi = fft_s[k * step];
                int a = i + k, b = a + half;
                float tr = re[b] * wr - im[b] * wi;
                float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
            }
        }
    }
}

// Unwindowed IMDCT of n/2 coefficients into s[n] (n = 512 or 256): the
// specification's steps 2-5 with the window left out.
static void AC3_RAM(imdct_core)(const float *X, float *s, int n) {
    static float zr[128], zi[128];
    const float *xc = n == 512 ? xcos1 : xcos2, *xs = n == 512 ? xsin1 : xsin2;
    int q = n / 4, e = n / 8;
    for (int k = 0; k < q; k++) {
        float a = X[n / 2 - 2 * k - 1], b = X[2 * k];
        zr[k] = a * xc[k] - b * xs[k];
        zi[k] = b * xc[k] + a * xs[k];
    }
    ifft(zr, zi, q);
    for (int k = 0; k < q; k++) {
        float r = zr[k] * xc[k] - zi[k] * xs[k];
        float i = zi[k] * xc[k] + zr[k] * xs[k];
        zr[k] = r; zi[k] = i;
    }
    for (int k = 0; k < e; k++) {
        s[2 * k] = -zi[e + k];
        s[2 * k + 1] = zr[e - k - 1];
        s[q + 2 * k] = -zr[k];
        s[q + 2 * k + 1] = zi[q - k - 1];
        s[n / 2 + 2 * k] = -zr[e + k];
        s[n / 2 + 2 * k + 1] = zi[e - k - 1];
        s[3 * q + 2 * k] = zi[k];
        s[3 * q + 2 * k + 1] = -zr[q - k - 1];
    }
}

// One channel: coefficients -> 256 PCM samples, with overlap-add.
static void AC3_RAM(imdct)(const float *coef, bool blksw, float *delay, float *out) {
    static float x[512];
    if (!blksw) {
        imdct_core(coef, x, 512);
    } else {
        // Two 256-sample transforms (alpha = -1 and +1) of the interleaved
        // coefficients. Each is a standard 256-point IMDCT shifted by a quarter
        // of its length (the extension is anti-periodic in 256).
        static float X1[128], X2[128], s1[256], s2[256];
        for (int k = 0; k < 128; k++) { X1[k] = coef[2 * k]; X2[k] = coef[2 * k + 1]; }
        imdct_core(X1, s1, 256);
        imdct_core(X2, s2, 256);
        for (int i = 0; i < 64; i++) x[i] = -s1[i + 192];
        for (int i = 64; i < 256; i++) x[i] = s1[i - 64];
        for (int i = 0; i < 192; i++) x[256 + i] = s2[i + 64];
        for (int i = 192; i < 256; i++) x[256 + i] = -s2[i - 192];
    }
    for (int i = 0; i < 256; i++) {
        out[i] = 2.0f * (x[i] * window[i] + delay[i]);
        delay[i] = x[256 + i] * window[255 - i];
    }
}

// ---------------------------------------------------------------------------
// Audio block (clause 4.3.3)
// ---------------------------------------------------------------------------
static float AC3_RAM(dynrng_gain)(uint32_t v) {
    int x = (int)(v >> 5);
    if (x & 4) x -= 8;                    // signed 3-bit
    float g = (float)(32 + (int)(v & 31)) / 64.0f;
    int sh = x + 1;
    return sh >= 0 ? g * (float)(1 << sh) : g * pow2neg[-sh];
}

ac3_err_t AC3_RAM(ac3_block)(ac3_dec_t *d, int blk, float out[AC3_OUT_N][AC3_BLOCK_SAMPLES]) {
    const int nfch = d->nfchans;
    int fscod_idx = d->fs == 48000 ? 0 : (d->fs == 44100 ? 1 : 2);
    bool newbap_all = false;

    for (int ch = 0; ch < nfch; ch++) d->blksw[ch] = (int)getb(d, 1);
    for (int ch = 0; ch < nfch; ch++) d->dithflag[ch] = (int)getb(d, 1);
    for (int i = 0; i < (d->acmod == 0 ? 2 : 1); i++) {
        if (getb(d, 1)) d->dynrng[i] = d->drc ? dynrng_gain(getb(d, 8)) : (getb(d, 8), 1.0f);
        else if (blk == 0) d->dynrng[i] = 1.0f;
    }

    // Coupling strategy
    if (getb(d, 1)) {
        d->cplinu = (int)getb(d, 1);
        if (d->cplinu) {
            for (int ch = 0; ch < nfch; ch++) d->chincpl[ch] = (int)getb(d, 1);
            d->phsflginu = d->acmod == 2 ? (int)getb(d, 1) : 0;
            d->cplbegf = (int)getb(d, 4);
            d->cplendf = (int)getb(d, 4);
            d->ncplsubnd = 3 + d->cplendf - d->cplbegf;
            if (d->ncplsubnd < 1) return AC3_ERR_DATA;
            d->ncplbnd = d->ncplsubnd;
            d->cplbndstrc[0] = 0;
            for (int b = 1; b < d->ncplsubnd; b++) {
                d->cplbndstrc[b] = (uint8_t)getb(d, 1);
                d->ncplbnd -= d->cplbndstrc[b];
            }
            d->strtmant[6] = d->cplbegf * 12 + 37;
            d->endmant[6] = (d->cplendf + 3) * 12 + 37;
        } else {
            for (int ch = 0; ch < nfch; ch++) d->chincpl[ch] = 0;
        }
    } else if (blk == 0) {
        return AC3_ERR_DATA;
    }

    // Coupling coordinates and phase flags
    if (d->cplinu) {
        bool any = false;
        for (int ch = 0; ch < nfch; ch++) {
            if (!d->chincpl[ch]) continue;
            if (getb(d, 1)) {
                any = true;
                int mstr = (int)getb(d, 2) * 3;
                float bandco[18];
                for (int b = 0; b < d->ncplbnd; b++) {
                    int e = (int)getb(d, 4), m = (int)getb(d, 4);
                    float t = e == 15 ? (float)m / 16.0f : (float)(m + 16) / 32.0f;
                    bandco[b] = t * pow2neg[e + mstr] * 8.0f;
                }
                for (int sb = 0, b = -1; sb < d->ncplsubnd; sb++) {
                    if (!d->cplbndstrc[sb]) b++;
                    d->cplco[ch][sb] = bandco[b];
                }
            }
        }
        if (d->acmod == 2 && d->phsflginu && any) {
            for (int sb = 0, b = -1; sb < d->ncplsubnd; sb++) {
                if (!d->cplbndstrc[sb]) { b++; d->phsflg[sb] = (uint8_t)getb(d, 1); }
                else d->phsflg[sb] = d->phsflg[sb - 1];
            }
        }
    }

    // Rematrixing
    if (d->acmod == 2) {
        if (getb(d, 1)) {
            int n = (!d->cplinu || d->cplbegf > 2) ? 4 : (d->cplbegf > 0 ? 3 : 2);
            for (int b = 0; b < 4; b++) d->rematflg[b] = b < n ? (int)getb(d, 1) : 0;
        } else if (blk == 0) {
            for (int b = 0; b < 4; b++) d->rematflg[b] = 0;
        }
    }

    // Exponent strategies and bandwidth
    int cplexpstr = d->cplinu ? (int)getb(d, 2) : 0;
    int chexpstr[5], lfeexpstr = 0;
    for (int ch = 0; ch < nfch; ch++) chexpstr[ch] = (int)getb(d, 2);
    if (d->lfeon) lfeexpstr = (int)getb(d, 1);
    for (int ch = 0; ch < nfch; ch++) {
        d->strtmant[ch] = 0;
        if (chexpstr[ch] != 0) {
            if (!d->chincpl[ch]) {
                int bw = (int)getb(d, 6);
                if (bw > 60) return AC3_ERR_DATA;
                d->endmant[ch] = (bw + 12) * 3 + 37;
            }
        } else if (blk == 0) {
            return AC3_ERR_DATA;
        }
        if (d->chincpl[ch]) d->endmant[ch] = d->strtmant[6];
    }
    d->strtmant[5] = 0;
    d->endmant[5] = 7;

    // Exponents
    for (int c = 0; c < 7; c++) d->new_bap[c] = false;
    if (d->cplinu && cplexpstr) {
        int absexp = (int)getb(d, 4) << 1;
        int gs = cplexpstr == 3 ? 12 : cplexpstr * 3;
        int ngrps = (d->endmant[6] - d->strtmant[6]) / gs;
        uint8_t tmp[257];
        if (!decode_exps(d, cplexpstr, ngrps, absexp, tmp)) return AC3_ERR_DATA;
        for (int n = 0; n < d->endmant[6] - d->strtmant[6]; n++) d->exps[6][d->strtmant[6] + n] = tmp[n + 1];
        d->new_bap[6] = true;
    }
    for (int ch = 0; ch < nfch; ch++) {
        if (chexpstr[ch] == 0) continue;
        int absexp = (int)getb(d, 4), em = d->endmant[ch];
        int ngrps = chexpstr[ch] == 1 ? (em - 1) / 3 : (chexpstr[ch] == 2 ? (em - 1 + 3) / 6 : (em - 1 + 9) / 12);
        if (!decode_exps(d, chexpstr[ch], ngrps, absexp, d->exps[ch])) return AC3_ERR_DATA;
        getb(d, 2);   // gainrng
        d->new_bap[ch] = true;
    }
    if (d->lfeon && lfeexpstr) {
        if (!decode_exps(d, 1, 2, (int)getb(d, 4), d->exps[5])) return AC3_ERR_DATA;
        d->new_bap[5] = true;
    }
    if (blk == 0 && d->lfeon && !lfeexpstr) return AC3_ERR_DATA;

    // Bit allocation parameters
    if (getb(d, 1)) {
        d->sdcycod = (int)getb(d, 2);
        d->fdcycod = (int)getb(d, 2);
        d->sgaincod = (int)getb(d, 2);
        d->dbpbcod = (int)getb(d, 2);
        d->floorcod = (int)getb(d, 3);
        newbap_all = true;
    } else if (blk == 0) {
        return AC3_ERR_DATA;
    }
    if (getb(d, 1)) {
        d->csnroffst = (int)getb(d, 6);
        if (d->cplinu) { d->fsnroffst[6] = (int)getb(d, 4); d->fgaincod[6] = (int)getb(d, 3); }
        for (int ch = 0; ch < nfch; ch++) { d->fsnroffst[ch] = (int)getb(d, 4); d->fgaincod[ch] = (int)getb(d, 3); }
        if (d->lfeon) { d->fsnroffst[5] = (int)getb(d, 4); d->fgaincod[5] = (int)getb(d, 3); }
        newbap_all = true;
    } else if (blk == 0) {
        return AC3_ERR_DATA;
    }
    if (d->cplinu) {
        if (getb(d, 1)) {
            d->cplfleak = (int)getb(d, 3);
            d->cplsleak = (int)getb(d, 3);
            d->new_bap[6] = true;
        }
    }
    if (getb(d, 1)) {   // deltbaie
        int order[6], n = 0;
        if (d->cplinu) order[n++] = 6;
        for (int ch = 0; ch < nfch; ch++) order[n++] = ch;
        for (int i = 0; i < n; i++) d->deltbae[order[i]] = (int)getb(d, 2);
        for (int i = 0; i < n; i++) {
            int c = order[i];
            if (d->deltbae[c] != 1) continue;
            d->deltnseg[c] = (int)getb(d, 3);
            for (int s = 0; s <= d->deltnseg[c]; s++) {
                d->deltoffst[c][s] = (uint8_t)getb(d, 5);
                d->deltlen[c][s] = (uint8_t)getb(d, 4);
                d->deltba[c][s] = (uint8_t)getb(d, 3);
            }
        }
        newbap_all = true;
    }
    if (getb(d, 1)) skipb(d, getb(d, 9) * 8u);   // skip field
    if (d->overrun) return AC3_ERR_DATA;

    // Bit allocation
    bool zero = d->csnroffst == 0;
    for (int ch = 0; ch < nfch && zero; ch++) zero = d->fsnroffst[ch] == 0;
    if (d->cplinu && d->fsnroffst[6]) zero = false;
    if (d->lfeon && d->fsnroffst[5]) zero = false;
    for (int c = 0; c < 7; c++) {
        bool active = c < nfch || (c == 5 && d->lfeon) || (c == 6 && d->cplinu);
        if (!active || !(newbap_all || d->new_bap[c])) continue;
        if (zero) {
            for (int i = 0; i < 256; i++) d->bap[c][i] = 0;
        } else {
            bit_alloc(d, c, fscod_idx);
        }
    }

    // Mantissas
    groups_t g;
    g.n1 = g.n2 = g.n4 = 0;
    bool got_cpl = false;
    for (int ch = 0; ch < nfch; ch++) {
        if (!get_mants(d, ch, &g, d->dithflag[ch] != 0)) return AC3_ERR_DATA;
        if (d->cplinu && d->chincpl[ch] && !got_cpl) {
            if (!get_mants(d, 6, &g, false)) return AC3_ERR_DATA;
            got_cpl = true;
        }
    }
    if (d->lfeon && !get_mants(d, 5, &g, false)) return AC3_ERR_DATA;

    // Decoupling, then zero above each channel's bandwidth.
    for (int ch = 0; ch < nfch; ch++) {
        float *cf = d->coef[ch];
        int top = d->endmant[ch];
        if (d->cplinu && d->chincpl[ch]) {
            for (int sb = 0; sb < d->ncplsubnd; sb++) {
                float co = d->cplco[ch][sb];
                if (d->acmod == 2 && ch == 1 && d->phsflginu && d->phsflg[sb]) co = -co;
                int b0 = d->strtmant[6] + sb * 12;
                for (int i = b0; i < b0 + 12; i++) {
                    float v = d->coef[6][i];
                    if (v == BAP0_MARK) v = d->dithflag[ch] ? dither(d) * pow2neg[d->exps[6][i]] : 0.0f;
                    cf[i] = v * co;
                }
            }
            top = d->endmant[6];
        }
        for (int i = top; i < 256; i++) cf[i] = 0.0f;
    }
    if (d->lfeon) for (int i = 7; i < 256; i++) d->coef[5][i] = 0.0f;

    // Rematrixing (2/0)
    if (d->acmod == 2) {
        static AC3_RAM_DATA int rbnd[5] = { 13, 25, 37, 61, 253 };
        int top = imin(d->endmant[0], d->endmant[1]);
        if (d->cplinu) top = d->strtmant[6];
        for (int b = 0; b < 4; b++) {
            if (!d->rematflg[b]) continue;
            int hi = imin(rbnd[b + 1], top);
            for (int i = rbnd[b]; i < hi; i++) {
                float l = d->coef[0][i], r = d->coef[1][i];
                d->coef[0][i] = l + r;
                d->coef[1][i] = l - r;
            }
        }
    }

    // Channel map: coded order -> output channel.
    static AC3_RAM_DATA int8_t map[8][5] = {
        { AC3_OUT_FL, AC3_OUT_FR, -1, -1, -1 },                               // 1+1
        { AC3_OUT_C, -1, -1, -1, -1 },                                        // 1/0
        { AC3_OUT_FL, AC3_OUT_FR, -1, -1, -1 },                               // 2/0
        { AC3_OUT_FL, AC3_OUT_C, AC3_OUT_FR, -1, -1 },                        // 3/0
        { AC3_OUT_FL, AC3_OUT_FR, AC3_OUT_SL, -1, -1 },                       // 2/1 (S)
        { AC3_OUT_FL, AC3_OUT_C, AC3_OUT_FR, AC3_OUT_SL, -1 },                // 3/1 (S)
        { AC3_OUT_FL, AC3_OUT_FR, AC3_OUT_SL, AC3_OUT_SR, -1 },               // 2/2
        { AC3_OUT_FL, AC3_OUT_C, AC3_OUT_FR, AC3_OUT_SL, AC3_OUT_SR },        // 3/2
    };
    bool used[AC3_OUT_N];
    for (int o = 0; o < AC3_OUT_N; o++) used[o] = false;
    for (int ch = 0; ch < nfch; ch++) {
        int o = map[d->acmod][ch];
        float gdr = d->dynrng[(d->acmod == 0 && ch == 1) ? 1 : 0];
        if (gdr != 1.0f) for (int i = 0; i < 256; i++) d->coef[ch][i] *= gdr;
        imdct(d->coef[ch], d->blksw[ch] != 0, d->delay[o], out[o]);
        used[o] = true;
    }
    if (d->lfeon) {
        if (d->dynrng[0] != 1.0f) for (int i = 0; i < 7; i++) d->coef[5][i] *= d->dynrng[0];
        imdct(d->coef[5], false, d->delay[AC3_OUT_LFE], out[AC3_OUT_LFE]);
        used[AC3_OUT_LFE] = true;
    }
    // A single surround channel feeds both surround outputs at -3 dB.
    if (d->acmod == 4 || d->acmod == 5) {
        for (int i = 0; i < 256; i++) {
            float v = out[AC3_OUT_SL][i] * 0.70710678f;
            out[AC3_OUT_SL][i] = v;
            out[AC3_OUT_SR][i] = v;
        }
        used[AC3_OUT_SR] = true;
    }
    for (int o = 0; o < AC3_OUT_N; o++)
        if (!used[o]) for (int i = 0; i < 256; i++) { out[o][i] = 0.0f; d->delay[o][i] = 0.0f; }
    return d->overrun ? AC3_ERR_DATA : AC3_OK;
}
