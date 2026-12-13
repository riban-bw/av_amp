// Minimal RGB565 framebuffer graphics for the 320 x 240 front-panel display.
// Pure C with no SDK dependencies: the same code runs on the Pico and in the
// WebAssembly emulator.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "fonts.h"

#define GFX_W 320
#define GFX_H 240

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

extern uint16_t gfx_fb[GFX_W * GFX_H];

void gfx_clip(int x, int y, int w, int h);   // limit drawing to a rectangle
void gfx_noclip(void);

void gfx_fill(int x, int y, int w, int h, uint16_t c);
void gfx_rect(int x, int y, int w, int h, int t, uint16_t c);   // outline of thickness t
void gfx_hline(int x, int y, int w, uint16_t c);
void gfx_vline(int x, int y, int h, uint16_t c);

// Text: y is the baseline. Returns the x after the last glyph.
int gfx_text(const font_t *f, int x, int y, const char *s, uint16_t c);
int gfx_text_w(const font_t *f, const char *s);
int gfx_text_r(const font_t *f, int xr, int y, const char *s, uint16_t c);   // right-aligned at xr
int gfx_text_c(const font_t *f, int xc, int y, const char *s, uint16_t c);   // centred on xc
// Draw text truncated with ".." to fit `maxw` pixels.
int gfx_text_fit(const font_t *f, int x, int y, const char *s, int maxw, uint16_t c);

// Anti-aliased icon: one alpha value (0..15) per pixel, rows top to bottom.
typedef struct {
    uint8_t w, h;
    const uint8_t *a;
} gfx_icon_t;

void gfx_icon(const gfx_icon_t *ic, int x, int y, uint16_t c);   // x, y: top left
