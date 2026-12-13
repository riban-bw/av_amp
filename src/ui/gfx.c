#include "gfx.h"

uint16_t gfx_fb[GFX_W * GFX_H];

static int cx0 = 0, cy0 = 0, cx1 = GFX_W, cy1 = GFX_H;   // clip, exclusive max

void gfx_clip(int x, int y, int w, int h) {
    cx0 = x < 0 ? 0 : x;
    cy0 = y < 0 ? 0 : y;
    cx1 = x + w > GFX_W ? GFX_W : x + w;
    cy1 = y + h > GFX_H ? GFX_H : y + h;
}

void gfx_noclip(void) {
    cx0 = cy0 = 0;
    cx1 = GFX_W;
    cy1 = GFX_H;
}

void gfx_fill(int x, int y, int w, int h, uint16_t c) {
    int x0 = x < cx0 ? cx0 : x, y0 = y < cy0 ? cy0 : y;
    int x1 = x + w > cx1 ? cx1 : x + w, y1 = y + h > cy1 ? cy1 : y + h;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *p = &gfx_fb[yy * GFX_W + x0];
        for (int xx = x0; xx < x1; xx++) *p++ = c;
    }
}

void gfx_hline(int x, int y, int w, uint16_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, uint16_t c) { gfx_fill(x, y, 1, h, c); }

void gfx_rect(int x, int y, int w, int h, int t, uint16_t c) {
    gfx_fill(x, y, w, t, c);
    gfx_fill(x, y + h - t, w, t, c);
    gfx_fill(x, y + t, t, h - 2 * t, c);
    gfx_fill(x + w - t, y + t, t, h - 2 * t, c);
}

// Blend colour c over the pixel at p with alpha a (0..15).
static inline void blend(uint16_t *p, uint16_t c, unsigned a) {
    if (a == 0) return;
    if (a >= 15) { *p = c; return; }
    uint16_t d = *p;
    unsigned r = ((c >> 11) * a + (d >> 11) * (15 - a)) / 15;
    unsigned g = (((c >> 5) & 63) * a + ((d >> 5) & 63) * (15 - a)) / 15;
    unsigned b = ((c & 31) * a + (d & 31) * (15 - a)) / 15;
    *p = (uint16_t)((r << 11) | (g << 5) | b);
}

void gfx_icon(const gfx_icon_t *ic, int x, int y, uint16_t c) {
    for (int j = 0; j < ic->h; j++) {
        int yy = y + j;
        if (yy < cy0 || yy >= cy1) continue;
        for (int i = 0; i < ic->w; i++) {
            int xx = x + i;
            if (xx < cx0 || xx >= cx1) continue;
            blend(&gfx_fb[yy * GFX_W + xx], c, ic->a[j * ic->w + i]);
        }
    }
}

static const glyph_t *glyph(const font_t *f, char ch) {
    unsigned char u = (unsigned char)ch;
    if (u < f->first || u > f->last) u = '?';
    return &f->glyphs[u - f->first];
}

int gfx_text(const font_t *f, int x, int y, const char *s, uint16_t c) {
    for (; *s; s++) {
        const glyph_t *g = glyph(f, *s);
        const uint8_t *bits = f->bits + g->off;
        int stride = (g->w + 1) / 2;
        int gx = x + g->xo, gy = y + g->yo;
        for (int r = 0; r < g->h; r++) {
            int py = gy + r;
            if (py < cy0 || py >= cy1) continue;
            for (int col = 0; col < g->w; col++) {
                int px = gx + col;
                if (px < cx0 || px >= cx1) continue;
                uint8_t b = bits[r * stride + col / 2];
                unsigned a = (col & 1) ? (b & 15u) : (b >> 4);
                blend(&gfx_fb[py * GFX_W + px], c, a);
            }
        }
        x += g->adv;
    }
    return x;
}

int gfx_text_w(const font_t *f, const char *s) {
    int w = 0;
    for (; *s; s++) w += glyph(f, *s)->adv;
    return w;
}

int gfx_text_r(const font_t *f, int xr, int y, const char *s, uint16_t c) {
    return gfx_text(f, xr - gfx_text_w(f, s), y, s, c);
}

int gfx_text_c(const font_t *f, int xc, int y, const char *s, uint16_t c) {
    return gfx_text(f, xc - gfx_text_w(f, s) / 2, y, s, c);
}

int gfx_text_fit(const font_t *f, int x, int y, const char *s, int maxw, uint16_t c) {
    if (gfx_text_w(f, s) <= maxw) return gfx_text(f, x, y, s, c);
    char buf[48];
    int dots = gfx_text_w(f, ".."), n = 0, w = 0;
    while (s[n] && n < (int)sizeof buf - 3) {
        int a = glyph(f, s[n])->adv;
        if (w + a + dots > maxw) break;
        buf[n] = s[n];
        w += a;
        n++;
    }
    buf[n] = '.';
    buf[n + 1] = '.';
    buf[n + 2] = 0;
    return gfx_text(f, x, y, buf, c);
}
