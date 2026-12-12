// 3DSPad UI: drawing, packet parsing, touch logic. Pure C, no libctru.
// See ui.h for the buffer format and PROTOCOL.md for the packets.

#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RGB(r, g, b) (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define WHITE RGB(255, 255, 255)
#define BLACK RGB(0, 0, 0)

// Floor shift that does not rely on arithmetic >> of negative values.
#define FLOOR_SHR(a, n) ((a) >= 0 ? (a) >> (n) : ~((~(a)) >> (n)))

#define PI_F 3.14159265f

#define UI_STEREO_MAX_PX        6.0f    // per-eye disparity clamp at full slider
#define UI_STEREO_PX_PER_BLOCK 0.25f   // per-eye disparity per block of height at full slider

typedef struct {
	uint8_t *px;
	int w, h;
	int stride;               // pixels per row of px (a view into a wider image has stride > w)
	int cx0, cy0, cx1, cy1;   // clip rectangle (x1, y1 exclusive), always inside the surface
} Surf;

static Surf surf_make(uint8_t *px, int w, int h)
{
	Surf sf = {px, w, h, w, 0, 0, w, h};
	return sf;
}

// Narrows the clip rectangle (never widens it).
static void set_clip(Surf *sf, int x0, int y0, int x1, int y1)
{
	if (x0 > sf->cx0) sf->cx0 = x0;
	if (y0 > sf->cy0) sf->cy0 = y0;
	if (x1 < sf->cx1) sf->cx1 = x1;
	if (y1 < sf->cy1) sf->cy1 = y1;
}

// =============================================================================
// Little-endian readers
// =============================================================================
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static int32_t rd32(const uint8_t *p)
{
	return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

// =============================================================================
// Primitives (all clipped)
// =============================================================================
static void px_set(Surf *sf, int x, int y, uint32_t c)
{
	if (x >= sf->cx0 && x < sf->cx1 && y >= sf->cy0 && y < sf->cy1) {
		uint8_t *p = sf->px + (y * sf->stride + x) * 3;
		p[0] = (uint8_t)(c >> 16);
		p[1] = (uint8_t)(c >> 8);
		p[2] = (uint8_t)c;
	}
}

static int clip_rect(const Surf *sf, int *x, int *y, int *w, int *h)
{
	if (*x < sf->cx0) { *w -= sf->cx0 - *x; *x = sf->cx0; }
	if (*y < sf->cy0) { *h -= sf->cy0 - *y; *y = sf->cy0; }
	if (*w > sf->cx1 - *x) *w = sf->cx1 - *x;
	if (*h > sf->cy1 - *y) *h = sf->cy1 - *y;
	return *w > 0 && *h > 0;
}

static void fill_rect(Surf *sf, int x, int y, int w, int h, uint32_t c)
{
	if (!clip_rect(sf, &x, &y, &w, &h)) return;
	uint8_t r = (uint8_t)(c >> 16), g = (uint8_t)(c >> 8), b = (uint8_t)c;
	for (int j = 0; j < h; j++) {
		uint8_t *p = sf->px + ((y + j) * sf->stride + x) * 3;
		for (int i = 0; i < w; i++) { p[0] = r; p[1] = g; p[2] = b; p += 3; }
	}
}

// alpha 0..255 = weight of c
static void blend_rect(Surf *sf, int x, int y, int w, int h, uint32_t c, int alpha)
{
	if (!clip_rect(sf, &x, &y, &w, &h)) return;
	int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255, ia = 255 - alpha;
	for (int j = 0; j < h; j++) {
		uint8_t *p = sf->px + ((y + j) * sf->stride + x) * 3;
		for (int i = 0; i < w; i++) {
			p[0] = (uint8_t)((p[0] * ia + r * alpha) / 255);
			p[1] = (uint8_t)((p[1] * ia + g * alpha) / 255);
			p[2] = (uint8_t)((p[2] * ia + b * alpha) / 255);
			p += 3;
		}
	}
}

// Rectangular outline of thickness t, drawn inside (x, y, w, h).
static void frame_rect(Surf *sf, int x, int y, int w, int h, int t, uint32_t c)
{
	fill_rect(sf, x, y, w, t, c);
	fill_rect(sf, x, y + h - t, w, t, c);
	fill_rect(sf, x, y + t, t, h - 2 * t, c);
	fill_rect(sf, x + w - t, y + t, t, h - 2 * t, c);
}

static uint32_t scale_rgb(uint32_t c, int num, int den)
{
	int r = (int)((c >> 16) & 255) * num / den, g = (int)((c >> 8) & 255) * num / den, b = (int)(c & 255) * num / den;
	return RGB(r, g, b);
}

// hue 0..359, s and v 0..255
static uint32_t hsv(int h, int s, int v)
{
	h %= 360;
	if (h < 0) h += 360;
	int region = h / 60, f = (h % 60) * 255 / 60;
	int p = v * (255 - s) / 255;
	int q = v * (255 - s * f / 255) / 255;
	int t = v * (255 - s * (255 - f) / 255) / 255;
	switch (region) {
	case 0: return RGB(v, t, p);
	case 1: return RGB(q, v, p);
	case 2: return RGB(p, v, t);
	case 3: return RGB(p, q, v);
	case 4: return RGB(t, p, v);
	default: return RGB(v, p, q);
	}
}

typedef struct { uint8_t x, y, w, h, bl, bt, br, bb; } SkinCell;   // atlas rect + nine-slice borders
static const SkinCell skinCells[UI_SK_COUNT] = {
	[UI_SK_BUTTON]     = {0, 0, 40, 20, 3, 3, 3, 3},
	[UI_SK_BUTTON_HI]  = {40, 0, 40, 20, 3, 3, 3, 3},
	[UI_SK_BUTTON_OFF] = {80, 0, 40, 20, 3, 3, 3, 3},
	[UI_SK_TRACK]      = {0, 20, 40, 20, 1, 1, 1, 1},
	[UI_SK_HANDLE]     = {40, 20, 8, 20, 2, 2, 2, 3},
	[UI_SK_HANDLE_HI]  = {48, 20, 8, 20, 2, 2, 2, 3},
	[UI_SK_TEXTBOX]    = {56, 20, 24, 20, 1, 1, 1, 1},
	[UI_SK_TEXTBOX_HI] = {80, 20, 24, 20, 1, 1, 1, 1},
	[UI_SK_TOOLTIP]    = {0, 40, 32, 32, 10, 10, 10, 10},
	[UI_SK_SLOT]       = {32, 40, 18, 18, 0, 0, 0, 0},
	[UI_SK_HOTBAR_SEL] = {50, 40, 24, 24, 4, 4, 4, 4},   // frame only: the middle is see-through
	[UI_SK_MENU_BG]    = {74, 40, 16, 16, 0, 0, 0, 0},
	[UI_SK_LIST_BG]    = {74, 56, 16, 16, 0, 0, 0, 0},
	[UI_SK_HEART_BG]   = {90, 40, 9, 9, 0, 0, 0, 0},
	[UI_SK_HEART_FULL] = {99, 40, 9, 9, 0, 0, 0, 0},
	[UI_SK_HEART_HALF] = {108, 40, 9, 9, 0, 0, 0, 0},
	[UI_SK_FOOD_BG]    = {90, 49, 9, 9, 0, 0, 0, 0},
	[UI_SK_FOOD_FULL]  = {99, 49, 9, 9, 0, 0, 0, 0},
	[UI_SK_FOOD_HALF]  = {108, 49, 9, 9, 0, 0, 0, 0},
	[UI_SK_PANEL]      = {0, 72, 24, 24, 4, 4, 4, 4},
};

// =============================================================================
// Skin atlas blits
// =============================================================================
static int skin_has(const UiState *s, int cell)
{
	return s->skinReady && s->skinCell[cell];
}

// Source coordinate (within the cell) for position u of a dest run of n units:
// the first lo and last hi units map 1:1 to the cell's borders, the rest
// tiles the cell's middle.
static int slice_map(int u, int n, int lo, int hi, int cellLo, int cellSize, int mid)
{
	if (u < lo) return u;
	if (u >= n - hi) return cellSize - (n - u);
	return cellLo + (u - lo) % mid;
}

enum { SKIN_TEST = 0, SKIN_OPAQUE = 1, SKIN_BLEND = 2 };

// The one skin blit. Draws atlas cell `cell` into (x, y, w, h) as a nine-slice:
// borders (per side, from the cell table) keep their size, the middle is
// tiled. scale = 1 or 2 (integer upscale of the texture). With zero borders
// this is a plain tiled / as-is blit. mode: alpha test at 128, opaque, or
// alpha blend. Clipped to the surface's clip rectangle.
static void nine_slice(Surf *sf, const UiState *s, int cell, int x, int y, int w, int h, int scale, int mode)
{
	const SkinCell *c = &skinCells[cell];
	int sh = scale == 2 ? 1 : 0;
	int vx0 = x > sf->cx0 ? x : sf->cx0, vx1 = x + w < sf->cx1 ? x + w : sf->cx1;
	int vy0 = y > sf->cy0 ? y : sf->cy0, vy1 = y + h < sf->cy1 ? y + h : sf->cy1;
	if (vx0 >= vx1 || vy0 >= vy1 || w <= 0 || h <= 0) return;

	int wU = (w + sh) >> sh, hU = (h + sh) >> sh;       // dest size in texture pixels
	int bl = c->bl, br = c->br, bt = c->bt, bb = c->bb;
	if (bl + br > wU) { bl = wU / 2; br = wU - bl; }
	if (bt + bb > hU) { bt = hU / 2; bb = hU - bt; }
	int midW = c->w - c->bl - c->br, midH = c->h - c->bt - c->bb;
	if (midW < 1) midW = 1;
	if (midH < 1) midH = 1;

	uint8_t xmap[UI_TOP_W];                              // visible columns only
	for (int dx = vx0; dx < vx1; dx++)
		xmap[dx - vx0] = (uint8_t)(c->x + slice_map((dx - x) >> sh, wU, bl, br, c->bl, c->w, midW));

	for (int dy = vy0; dy < vy1; dy++) {
		const uint8_t *row = s->skin + (c->y + slice_map((dy - y) >> sh, hU, bt, bb, c->bt, c->h, midH)) * UI_SKIN_W * 4;
		uint8_t *p = sf->px + (dy * sf->stride + vx0) * 3;
		int n = vx1 - vx0;
		for (int i = 0; i < n; i++, p += 3) {
			const uint8_t *q = row + xmap[i] * 4;
			if (mode == SKIN_BLEND) {
				int a = q[3], ia = 255 - a;
				p[0] = (uint8_t)((p[0] * ia + q[0] * a) / 255);
				p[1] = (uint8_t)((p[1] * ia + q[1] * a) / 255);
				p[2] = (uint8_t)((p[2] * ia + q[2] * a) / 255);
			} else if (mode == SKIN_OPAQUE || q[3] >= 128) {
				p[0] = q[0]; p[1] = q[1]; p[2] = q[2];
			}
		}
	}
}

// =============================================================================
// Fonts
// =============================================================================
// Built-in 5x7 font for ASCII 32..126, used until Minecraft's font arrives.
// 5 column bytes per glyph, bit 0 = top row (bit 7 = descender row).
static const uint8_t builtinFont[95][5] = {
	{0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
	{0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
	{0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
	{0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
	{0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
	{0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
	{0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
	{0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
	{0x32,0x49,0x79,0x41,0x3E}, {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
	{0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
	{0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
	{0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
	{0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
	{0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
	{0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
	{0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40},
	{0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78}, {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20},
	{0x38,0x44,0x44,0x48,0x7F}, {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7E,0x09,0x01,0x02}, {0x18,0xA4,0xA4,0xA4,0x7C},
	{0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00}, {0x40,0x80,0x84,0x7D,0x00}, {0x7F,0x10,0x28,0x44,0x00},
	{0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78}, {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38},
	{0xFC,0x24,0x24,0x24,0x18}, {0x18,0x24,0x24,0x28,0xFC}, {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
	{0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C}, {0x1C,0x20,0x40,0x20,0x1C}, {0x3C,0x40,0x30,0x40,0x3C},
	{0x44,0x28,0x10,0x28,0x44}, {0x1C,0xA0,0xA0,0xA0,0x7C}, {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00},
	{0x00,0x00,0x7F,0x00,0x00}, {0x00,0x41,0x36,0x08,0x00}, {0x08,0x04,0x08,0x10,0x08},
};

// Advance = rightmost set column + 2; empty glyphs (incl. space) = 4.
static void font_calc_adv(UiState *s)
{
	for (int c = 0; c < 256; c++) {
		int right = -1;
		for (int r = 0; r < 8; r++) {
			uint8_t bits = s->font[((c >> 4) * 8 + r) * 16 + (c & 15)];
			for (int col = 7; col > right; col--)
				if (bits & (0x80 >> col)) { right = col; break; }
		}
		s->adv[c] = (uint8_t)(right < 0 ? 4 : right + 2);
	}
	s->adv[32] = 4;
}

// Converts the built-in font into the same 128x128 layout the Minecraft font
// uses, so there is one text renderer. Glyphs are left-aligned in their cell.
static void font_load_builtin(UiState *s)
{
	memset(s->font, 0, sizeof(s->font));
	for (int c = 32; c < 127; c++) {
		const uint8_t *g = builtinFont[c - 32];
		int lead = 0;
		while (lead < 4 && g[lead] == 0) lead++;
		if (g[lead] == 0) lead = 0;
		for (int col = lead; col < 5; col++)
			for (int r = 0; r < 8; r++)
				if (g[col] & (1 << r))
					s->font[((c >> 4) * 8 + r) * 16 + (c & 15)] |= (uint8_t)(0x80 >> (col - lead));
	}
	font_calc_adv(s);
}

static int glyph_of(char ch)
{
	unsigned char c = (unsigned char)ch;
	return (c < 32 || c > 126) ? '?' : c;
}

int ui_text_width(const UiState *s, const char *t, int scale)
{
	int w = 0;
	for (; *t; t++) w += s->adv[glyph_of(*t)];
	return w > 0 ? (w - 1) * scale : 0;
}

static void text_raw(Surf *sf, const UiState *s, int x, int y, const char *t, uint32_t col, int scale)
{
	for (; *t; t++) {
		int c = glyph_of(*t);
		if (x >= sf->cx1) break;
		if (x + 8 * scale > 0) {
			const uint8_t *g = &s->font[((c >> 4) * 8) * 16 + (c & 15)];
			for (int r = 0; r < 8; r++) {
				uint8_t bits = g[r * 16];
				if (!bits) continue;
				for (int cx = 0; cx < 8; cx++) {
					if (!(bits & (0x80 >> cx))) continue;
					if (scale == 1) px_set(sf, x + cx, y + r, col);
					else fill_rect(sf, x + cx * scale, y + r * scale, scale, scale, col);
				}
			}
		}
		x += s->adv[c] * scale;
	}
}

// shadow: classic Minecraft drop shadow (quarter-brightness copy, offset 1px).
static void text(Surf *sf, const UiState *s, int x, int y, const char *t, uint32_t col, int shadow, int scale)
{
	if (shadow) text_raw(sf, s, x + scale, y + scale, t, scale_rgb(col, 1, 4), scale);
	text_raw(sf, s, x, y, t, col, scale);
}

static void text_center(Surf *sf, const UiState *s, int cx, int y, const char *t, uint32_t col, int shadow, int scale)
{
	text(sf, s, cx - ui_text_width(s, t, scale) / 2, y, t, col, shadow, scale);
}

// =============================================================================
// Dirt background
// =============================================================================
static void dirt_generate(UiState *s)
{
	// Brownish noise in the spirit of Minecraft's dirt, pre-darkened like the
	// menu background.
	static const uint32_t pal[8] = {
		RGB(0x86, 0x60, 0x43), RGB(0x86, 0x60, 0x43), RGB(0x79, 0x55, 0x3A), RGB(0x79, 0x55, 0x3A),
		RGB(0x96, 0x6C, 0x4A), RGB(0x59, 0x3D, 0x29), RGB(0xB9, 0x85, 0x5C), RGB(0x6C, 0x6C, 0x6C),
	};
	uint32_t seed = 0x3D5BAD01u;
	for (int i = 0; i < 256; i++) {
		seed = seed * 1664525u + 1013904223u;
		int k = (seed >> 24) & 15;
		// index 6 (light) and 7 (stone) are rarer
		uint32_t c = pal[k < 8 ? (k & 3) : (k < 12 ? 4 : (k < 14 ? 5 : (k == 14 ? 6 : 7)))];
		s->dirt[i] = scale_rgb(c, 84, 255);
	}
}

static void draw_dirt(Surf *sf, const UiState *s, int x0, int y0, int w, int h, int xoff)
{
	if (skin_has(s, UI_SK_MENU_BG)) {
		// the pack's menu background, 2x like the built-in tile
		Surf saved = *sf;
		set_clip(sf, x0, y0, x0 + w, y0 + h);
		nine_slice(sf, s, UI_SK_MENU_BG, xoff - 64, 0, sf->w + 128, sf->h, 2, SKIN_OPAQUE);
		*sf = saved;
		return;
	}
	if (!clip_rect(sf, &x0, &y0, &w, &h)) return;
	for (int y = y0; y < y0 + h; y++) {
		uint8_t *p = sf->px + (y * sf->stride + x0) * 3;
		const uint32_t *row = &s->dirt[((y >> 1) & 15) * 16];
		for (int x = x0; x < x0 + w; x++) {
			uint32_t c = row[((x - xoff + 64) >> 1) & 15];
			p[0] = (uint8_t)(c >> 16); p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)c;
			p += 3;
		}
	}
}

// =============================================================================
// Lifecycle
// =============================================================================
static void clear_connection_state(UiState *s)
{
	s->haveState = 0;
	s->haveEpoch = 0;                 // a new connection may reuse an old epoch number
	s->lastStateLen = 0;
	s->flags = 0;
	s->nPlayers = 0;
	s->haveInv = 0;
	memset(s->inv, 0, sizeof(s->inv));
	s->selSlot = -1;
	s->soft = 0;
	s->saver = 0;
	s->touchOwner = -1;
	s->pressSlot = -1;
	s->dragging = 0;
	s->softLatch = 0;
	s->dropArmed = 0;
	s->chatWanted = 0;
	memset(s->out, 0, sizeof(s->out));
	s->menuOpen = 0;
	s->menuRxActive = 0;
	s->menuScroll = 0;
	s->menuFocus = -1;
	s->mtActive = 0;
	s->sliderIdx = -1;
	s->touchDead = 0;
	s->kbWanted = 0;

	s->pcVersion = 3;
	ui_default_settings(&s->set);     // the game sends its own right after connecting
	s->ctOpen = 0;
	s->ctRxActive = 0;
	s->ctPress = -1;
	s->ctDragging = 0;
	s->ctBtn = -1;
	s->ctScroll = 0;
	s->rcHave = 0;
	s->rcQuery[0] = 0;
	s->rcSearchPress = 0;
	s->rcSearchWanted = 0;
	s->nWaypoints = 0;
	s->mapPress = 0;
	s->wpWanted = 0;
	s->mapFlags = 0;                  // the 3DS map's own look until the game says otherwise
	s->mapZoom8 = UI_MAP_ZOOM_DEF;
	s->nDots = 0;
	s->haveHurtSeq = 0;
	s->nEffects = 0;
	s->ledFlash = 0;
	s->ledChanged = 1;                // whatever the LED shows belongs to the old connection
	s->cmdOpen = 0;
	s->cmdPress = -1;
	s->cmdWanted = -1;
	s->wake = 0;
	s->helpPress = 0;
	s->helpWanted = 0;
	s->waitSinceMs = s->nowMs;
}

void ui_default_settings(UiSettings *set)
{
	memset(set, 0, sizeof(*set));
	set->flags = UI_SET_COORDS | UI_SET_WAYPOINTS;
	set->top = UI_SCR_MAP;
	set->bottom = UI_SCR_INV;
	set->led = UI_LED_ALL;
	set->dimSec = 30;
	set->offSec = 60;
}

static void disc_reset(UiState *s);
static int in_world(const UiState *s);

void ui_init(UiState *s)
{
	memset(s, 0, sizeof(*s));
	s->mode = UI_MODE_WAITING;
	strcpy(s->ipText, "?");
	s->pcAddr[0] = 0;
	s->battery = 0xFF;
	clear_connection_state(s);
	disc_reset(s);
	s->pairCode = UI_PAIR_NONE;
	font_load_builtin(s);
	dirt_generate(s);
	s->dirtyTop = s->dirtyBot = 1;
}

void ui_free(UiState *s)
{
	for (int i = 0; i < UI_MAX_ICONS; i++) {
		free(s->icons[i]);
		s->icons[i] = NULL;
	}
}

static void copy_text(char *dst, size_t cap, const char *src)
{
	size_t n = src ? strlen(src) : 0;
	if (n >= cap) n = cap - 1;
	if (n) memcpy(dst, src, n);
	dst[n] = 0;
}

void ui_set_ip(UiState *s, const char *t)
{
	copy_text(s->ipText, sizeof(s->ipText), t);
	s->dirtyTop = s->dirtyBot = 1;
}

void ui_set_error(UiState *s, const char *l1, const char *l2)
{
	copy_text(s->errLine1, sizeof(s->errLine1), l1);
	copy_text(s->errLine2, sizeof(s->errLine2), l2);
	ui_set_mode(s, UI_MODE_ERROR);
	s->dirtyTop = s->dirtyBot = 1;
}

void ui_set_model(UiState *s, int isNew3ds)
{
	uint8_t old = isNew3ds ? 0 : 1;
	if (s->oldModel != old) {
		s->oldModel = old;
		s->dirtyTop = 1;
	}
}

void ui_set_battery(UiState *s, uint8_t battery)
{
	if (s->battery != battery) {
		s->battery = battery;
		s->dirtyTop = 1;
	}
}

int ui_diff_rect(const uint8_t *a, const uint8_t *b, int w, int h, int *x0, int *y0, int *x1, int *y1)
{
	int top = 0, bottom = h - 1;
	size_t rowBytes = (size_t)w * 3;
	while (top < h && memcmp(a + (size_t)top * rowBytes, b + (size_t)top * rowBytes, rowBytes) == 0) top++;
	if (top == h) return 0;
	while (memcmp(a + (size_t)bottom * rowBytes, b + (size_t)bottom * rowBytes, rowBytes) == 0) bottom--;
	int left = w - 1, right = 0;
	for (int y = top; y <= bottom; y++) {
		const uint8_t *pa = a + (size_t)y * rowBytes, *pb = b + (size_t)y * rowBytes;
		if (memcmp(pa, pb, rowBytes) == 0) continue;
		int l = 0, r = w - 1;
		while (l < left && memcmp(pa + l * 3, pb + l * 3, 3) == 0) l++;
		while (r > right && memcmp(pa + r * 3, pb + r * 3, 3) == 0) r--;
		if (l < left) left = l;
		if (r > right) right = r;
	}
	*x0 = left; *y0 = top; *x1 = right; *y1 = bottom;
	return 1;
}

// ---- pairing / discovery ----
int ui_pair_valid(uint16_t code)
{
	return (code >> 12) == 0 && (code & 15) < 12 && ((code >> 4) & 15) < 12 && ((code >> 8) & 15) < 12;
}

void ui_set_pair(UiState *s, uint16_t code)
{
	s->pairCode = ui_pair_valid(code) ? code : UI_PAIR_NONE;
}

static void disc_reset(UiState *s)
{
	memset(s->cands, 0, sizeof(s->cands));
	s->discStart = 0;
	s->chooserFocus = 0;
	s->chooserPress = -1;
	s->chooserDown = 0;
}

static int cand_count(const UiState *s)
{
	int n = 0;
	for (int i = 0; i < UI_MAX_CAND; i++) n += s->cands[i].used;
	return n;
}

void ui_disc_hello(UiState *s, uint32_t ip, uint16_t port, int legacy, uint32_t assets, uint16_t code, uint8_t version, uint32_t nowMs)
{
	if (s->mode != UI_MODE_WAITING && s->mode != UI_MODE_CHOOSER) return;
	if (ui_help_showing(s)) s->dirtyTop = s->dirtyBot = 1;   // a game was found: the help goes away
	s->waitSinceMs = nowMs;
	UiCand *c = NULL;
	for (int i = 0; i < UI_MAX_CAND; i++)
		if (s->cands[i].used && s->cands[i].ip == ip) { c = &s->cands[i]; break; }
	if (!c) {
		for (int i = 0; i < UI_MAX_CAND; i++)
			if (!s->cands[i].used) { c = &s->cands[i]; break; }
		if (!c) return;                               // table full: that PC has to wait
		if (cand_count(s) == 0) s->discStart = nowMs; // first of a round: the window opens
		memset(c, 0, sizeof(*c));
		c->used = 1;
		c->ip = ip;
		c->code = UI_PAIR_NONE;
		if (s->mode == UI_MODE_CHOOSER) s->dirtyBot = 1;
	}
	if (!ui_pair_valid(code)) code = UI_PAIR_NONE;
	if (s->mode == UI_MODE_CHOOSER && (c->code != code || c->legacy != (legacy != 0))) s->dirtyBot = 1;
	c->port = port;
	c->legacy = legacy != 0;
	c->version = version;
	c->assets = assets;
	c->code = code;
	c->seen = nowMs;
}

int ui_disc_tick(UiState *s, uint32_t nowMs, int forceChooser, UiCand *out)
{
	if (s->mode != UI_MODE_WAITING && s->mode != UI_MODE_CHOOSER) return 0;
	for (int i = 0; i < UI_MAX_CAND; i++) {
		UiCand *c = &s->cands[i];
		if (!c->used || (uint32_t)(nowMs - c->seen) <= UI_CAND_EXPIRE_MS) continue;
		c->used = 0;
		if (s->chooserPress == i) s->chooserPress = -1;
		if (s->mode == UI_MODE_CHOOSER) s->dirtyBot = 1;
	}
	int n = cand_count(s), firstUsed = -1;
	for (int i = UI_MAX_CAND - 1; i >= 0; i--)
		if (s->cands[i].used) firstUsed = i;

	if (n == 0) {
		if (s->mode == UI_MODE_CHOOSER) {             // everyone left: back to waiting
			s->mode = UI_MODE_WAITING;
			s->chooserPress = -1;
			s->chooserDown = 0;
			s->dirtyTop = s->dirtyBot = 1;
		}
		return 0;
	}
	if (s->mode == UI_MODE_CHOOSER) {
		// stays open until a row is tapped, even with a single PC left
		if (s->chooserFocus < 0 || s->chooserFocus >= UI_MAX_CAND || !s->cands[s->chooserFocus].used) {
			s->chooserFocus = (int8_t)firstUsed;
			s->dirtyBot = 1;
		}
		return 0;
	}

	// waiting: each PC says hello once a second at its own phase, so give all
	// of them the chance to be heard before deciding
	if ((uint32_t)(nowMs - s->discStart) < UI_DISC_WINDOW_MS) return 0;
	if (n == 1) {
		*out = s->cands[firstUsed];
		return 1;
	}
	if (!forceChooser && s->pairCode != UI_PAIR_NONE) {
		int match = -1, matches = 0;
		for (int i = 0; i < UI_MAX_CAND; i++)
			if (s->cands[i].used && s->cands[i].code == s->pairCode) { match = i; matches++; }
		if (matches == 1) {
			*out = s->cands[match];
			return 1;
		}
	}
	s->mode = UI_MODE_CHOOSER;
	s->chooserFocus = (int8_t)firstUsed;
	s->chooserPress = -1;
	s->chooserDown = 0;
	s->dirtyTop = s->dirtyBot = 1;
	return 0;
}

// Rows share the screen: big when there are few PCs, 35 px with six.
int ui_chooser_row(const UiState *s, int row, int *x, int *y, int *w, int *h)
{
	const int gap = 4;
	int n = cand_count(s), slot = -1;
	if (n == 0 || row < 0 || row >= n) return -1;
	int rowH = (UI_BOT_H - 8 - (n - 1) * gap) / n;
	if (rowH > 64) rowH = 64;
	int y0 = (UI_BOT_H - (n * rowH + (n - 1) * gap)) / 2;
	for (int i = 0, k = 0; i < UI_MAX_CAND; i++) {
		if (!s->cands[i].used) continue;
		if (k++ == row) { slot = i; break; }
	}
	*x = 8;
	*y = y0 + row * (rowH + gap);
	*w = UI_BOT_W - 16;
	*h = rowH;
	return slot;
}

static int chooser_slot_at(const UiState *s, int px, int py)
{
	for (int row = 0; row < UI_MAX_CAND; row++) {
		int x, y, w, h, slot = ui_chooser_row(s, row, &x, &y, &w, &h);
		if (slot < 0) break;
		if (px >= x && px < x + w && py >= y && py < y + h) return slot;
	}
	return -1;
}

// A row is picked by pressing and lifting the stylus on the same PC (the
// rows can move while a PC appears or disappears under the stylus).
int ui_chooser_touch(UiState *s, int down, int x, int y, UiCand *out)
{
	if (s->mode != UI_MODE_CHOOSER) return 0;
	if (down) {
		if (!s->chooserDown) {
			int slot = chooser_slot_at(s, x, y);
			s->chooserPress = (int8_t)slot;
			if (slot >= 0) {
				s->chooserPressIp = s->cands[slot].ip;
				s->chooserFocus = (int8_t)slot;
			}
			s->dirtyBot = 1;
		}
		s->chooserDown = 1;
		s->chooserX = (int16_t)x;
		s->chooserY = (int16_t)y;
		return 0;
	}
	if (!s->chooserDown) return 0;
	s->chooserDown = 0;
	int pressed = s->chooserPress, slot = chooser_slot_at(s, s->chooserX, s->chooserY);
	s->chooserPress = -1;
	s->dirtyBot = 1;
	if (pressed >= 0 && slot == pressed && s->cands[slot].used && s->cands[slot].ip == s->chooserPressIp) {
		*out = s->cands[slot];
		return 1;
	}
	return 0;
}

int ui_chooser_key(UiState *s, int dir, int confirm, UiCand *out)
{
	if (s->mode != UI_MODE_CHOOSER) return 0;
	int f = s->chooserFocus;
	if (f < 0 || f >= UI_MAX_CAND || !s->cands[f].used) return 0;   // ui_disc_tick repairs the focus
	if (dir) {
		for (int i = f + (dir > 0 ? 1 : -1); i >= 0 && i < UI_MAX_CAND; i += dir > 0 ? 1 : -1)
			if (s->cands[i].used) { s->chooserFocus = (int8_t)i; s->dirtyBot = 1; break; }
		return 0;
	}
	if (confirm) {
		*out = s->cands[f];
		return 1;
	}
	return 0;
}

void ui_set_mode(UiState *s, int mode)
{
	if (s->mode == mode) return;
	s->mode = (uint8_t)mode;
	clear_connection_state(s);
	disc_reset(s);                     // connected, or starting over: a new round of discovery
	s->dirtyTop = s->dirtyBot = 1;
}

// =============================================================================
// Packet parsing
// =============================================================================
static int inv_usable(const UiState *s)
{
	return s->mode == UI_MODE_CONNECTED && s->haveState && s->haveInv
		&& (s->flags & (UI_FLAG_IN_WORLD | UI_FLAG_INV_OK)) == (UI_FLAG_IN_WORLD | UI_FLAG_INV_OK);
}

static void set_epoch(UiState *s, uint16_t e)
{
	if (s->haveEpoch && s->epoch == e) return;
	for (int i = 0; i < UI_CHUNK_DIM * UI_CHUNK_DIM; i++) s->chunks[i].valid = 0;
	s->epoch = e;
	s->haveEpoch = 1;
	s->dirtyTop = 1;
}

void ui_install_font(UiState *s, const uint8_t *bits)
{
	if (!s->fontReady || memcmp(s->font, bits, sizeof(s->font)) != 0) {
		memmove(s->font, bits, sizeof(s->font));
		font_calc_adv(s);
		s->titleGen++;
		s->dirtyTop = s->dirtyBot = 1;
	}
	s->fontParts = 3;
	s->fontReady = 1;
}

int ui_parse_font(UiState *s, const uint8_t *p, int len)
{
	if (len < 1 + 1024) return 0;
	int part = p[0];
	if (part > 1) return 0;
	memcpy(s->fontRx + part * 1024, p + 1, 1024);
	s->fontParts |= (uint8_t)(1 << part);
	if (s->fontParts == 3) ui_install_font(s, s->fontRx);
	return 1;
}

void ui_install_palette(UiState *s, const uint8_t *rgb)
{
	if (!s->havePalette || memcmp(s->palette, rgb, 768) != 0) {
		memmove(s->palette, rgb, 768);
		s->dirtyTop = 1;
	}
	s->havePalette = 1;
}

int ui_parse_palette(UiState *s, const uint8_t *p, int len)
{
	if (len < 768) return 0;
	ui_install_palette(s, p);
	return 1;
}

// All parts are held: note which cells the pack really provides.
static void skin_finish(UiState *s)
{
	for (int c = 0; c < UI_SK_COUNT; c++) {
		const SkinCell *k = &skinCells[c];
		uint8_t any = 0;
		for (int y = k->y; y < k->y + k->h && !any; y++)
			for (int x = k->x; x < k->x + k->w; x++)
				if (s->skin[(y * UI_SKIN_W + x) * 4 + 3]) { any = 1; break; }
		s->skinCell[c] = any;
	}
	s->skinReady = 1;
	s->titleGen++;
	s->dirtyTop = s->dirtyBot = 1;
}

void ui_install_skin(UiState *s, const uint8_t *rgba)
{
	memmove(s->skin, rgba, UI_SKIN_BYTES);
	memset(s->skinParts, 1, sizeof(s->skinParts));
	skin_finish(s);
}

int ui_parse_skin(UiState *s, const uint8_t *p, int len)
{
	if (len < 1 + 1024) return 0;
	int part = p[0];
	if (part >= UI_SKIN_PARTS) return 0;
	uint8_t *dst = s->skin + part * 1024;
	if (s->skinParts[part] && memcmp(dst, p + 1, 1024) == 0) return 1;
	memcpy(dst, p + 1, 1024);
	s->skinParts[part] = 1;
	for (int i = 0; i < UI_SKIN_PARTS; i++)
		if (!s->skinParts[i]) return 1;
	skin_finish(s);
	return 1;
}

// All parts are held: is there anything to show?
static void logo_finish(UiState *s)
{
	uint8_t any = 0;
	for (int i = 1; i < UI_LOGO_BYTES; i += 2)
		if (s->logo[i] & 0x80) { any = 1; break; }
	s->logoAny = any;
	s->logoReady = 1;
	s->titleGen++;
	s->dirtyTop = 1;
}

void ui_install_logo(UiState *s, const uint8_t *le16)
{
	memmove(s->logo, le16, UI_LOGO_BYTES);
	memset(s->logoParts, 1, sizeof(s->logoParts));
	logo_finish(s);
}

int ui_parse_logo(UiState *s, const uint8_t *p, int len)
{
	if (len < 1 + 1024) return 0;
	int part = p[0];
	if (part >= UI_LOGO_PARTS) return 0;
	uint8_t *dst = s->logo + part * 1024;
	if (s->logoParts[part] && memcmp(dst, p + 1, 1024) == 0) return 1;
	memcpy(dst, p + 1, 1024);
	s->logoParts[part] = 1;
	for (int i = 0; i < UI_LOGO_PARTS; i++)
		if (!s->logoParts[i]) return 1;
	logo_finish(s);
	return 1;
}

// "3DSH" hello: 0 = not a hello, 1 = legacy script (exactly the 4 magic bytes),
// 2 = the mod. The mod's hello is magic + version, optionally followed by the
// assets id (9 bytes in all); a shorter one means assets id 0.
int ui_parse_hello(const uint8_t *p, int len, uint32_t *assetsId, uint16_t *pairCode, uint8_t *version)
{
	*assetsId = 0;
	*pairCode = UI_PAIR_NONE;
	*version = 0;
	if (len < 4 || memcmp(p, "3DSH", 4) != 0) return 0;
	if (len < 5) return 1;
	*version = p[4];
	if (len >= 9) *assetsId = (uint32_t)p[5] | ((uint32_t)p[6] << 8) | ((uint32_t)p[7] << 16) | ((uint32_t)p[8] << 24);
	if (len >= 11) {
		uint16_t code = (uint16_t)(p[9] | (p[10] << 8));
		if (ui_pair_valid(code)) *pairCode = code;
	}
	return 2;
}

int ui_set_assets(UiState *s, uint32_t id)
{
	if (s->assetsId == id) return 0;
	s->assetsId = id;
	// the resource packs changed: font, skin and icons are no longer right
	font_load_builtin(s);
	s->fontParts = 0;
	s->fontReady = 0;
	memset(s->skinParts, 0, sizeof(s->skinParts));
	s->skinReady = 0;
	memset(s->skinCell, 0, sizeof(s->skinCell));
	memset(s->logoParts, 0, sizeof(s->logoParts));
	s->logoReady = 0;
	s->logoAny = 0;
	s->titleGen++;
	for (int i = 0; i < UI_MAX_ICONS; i++) {
		if (!s->icons[i]) continue;
		s->icons[i]->have = 0;
		s->icons[i]->tries = 0;
		s->icons[i]->retryAt = 0;
	}
	memset(s->out, 0, sizeof(s->out));
	s->dirtyTop = s->dirtyBot = 1;
	return 1;
}

void ui_set_pc_version(UiState *s, int version)
{
	uint8_t v = (uint8_t)(version < 3 ? 3 : version > UI_PROTO ? UI_PROTO : version);   // the lower of the two
	if (s->pcVersion == v) return;
	s->pcVersion = v;
	// a menu in the other header format is not complete any more
	s->menuRxActive = 0;
}


static void copy_ascii(char *dst, const uint8_t *src, int n)
{
	int i = 0;
	for (; i < n && src[i]; i++) dst[i] = (src[i] < 32 || src[i] > 126) ? '?' : (char)src[i];
	dst[i] = 0;
}

// Protocol 4 tail of STATE: hurt counter, hurt colour, effect colours.
static void parse_status(UiState *s, const uint8_t *e)
{
	uint8_t seq = e[0];
	if (s->haveHurtSeq && seq != s->hurtSeq) {
		memcpy(s->hurtRgb, e + 1, 3);
		s->ledFlash = 1;
		s->wake = 1;
	}
	s->hurtSeq = seq;
	s->haveHurtSeq = 1;
	int ne = e[4];
	if (ne != s->nEffects || memcmp(s->effects, e + 5, (size_t)ne * 3) != 0) {
		s->nEffects = (uint8_t)ne;
		memcpy(s->effects, e + 5, (size_t)ne * 3);
		s->ledChanged = 1;
	}
}

// Payload layout: 0 flags, 1-2 epoch, 3-6 X*16, 7-10 Z*16, 11-12 Y, 13 yaw,
// 14 health, 15 food, 16 hotbar slot, 17 N, then N x 24; protocol 4 adds
// hurt counter, hurt R G B, effect count E, then E x R G B.
int ui_parse_state(UiState *s, const uint8_t *p, int len)
{
	if (len < 18) return 0;
	int n = p[17];
	if (n > UI_MAX_PLAYERS) return 0;
	int need = 18 + n * 24;
	if (len < need) return 0;
	int ext = 0;
	if (s->pcVersion >= 4 && len >= need + 5) {
		int ne = p[need + 4];
		if (ne <= UI_MAX_EFFECTS && len >= need + 5 + ne * 3) ext = 5 + ne * 3;
	}

	set_epoch(s, rd16(p + 1));
	if (ext) parse_status(s, p + need);
	need += ext;

	if (s->haveState && s->lastStateLen == need && memcmp(s->lastState, p, (size_t)need) == 0)
		return 1; // nothing changed, nothing to redraw

	uint8_t oldFlags = s->flags, oldSel = s->hotbarSel, had = s->haveState;
	// What the top screen shows of the old state, at the resolution it is drawn
	// with (map: 2 px per block, finer when zoomed in; coordinates: whole blocks).
	const int res = s->mapZoom8 > UI_MAP_ZOOM_DEF ? 0 : 3;
	int32_t oldPx = FLOOR_SHR(s->px16, res), oldPz = FLOOR_SHR(s->pz16, res);
	int16_t oldPy = s->py;
	uint8_t oldYaw = s->yaw, oldHealth = s->health, oldFood = s->food, oldN = s->nPlayers;
	static UiPlayer oldPlayers[UI_MAX_PLAYERS];
	memcpy(oldPlayers, s->players, sizeof(oldPlayers));

	memcpy(s->lastState, p, (size_t)need);
	s->lastStateLen = (uint16_t)need;
	s->haveState = 1;
	s->flags = p[0];
	s->px16 = rd32(p + 3);
	s->pz16 = rd32(p + 7);
	s->py = (int16_t)rd16(p + 11);
	s->yaw = (uint8_t)((p[13] + 2) & 0xFC);   // the arrow is drawn in 64 directions
	s->health = p[14];
	s->food = p[15] > 20 ? 20 : p[15];
	s->hotbarSel = p[16] <= 8 ? p[16] : 255;
	s->nPlayers = (uint8_t)n;
	for (int i = 0; i < n; i++) {
		const uint8_t *q = p + 18 + i * 24;
		s->players[i].x16 = rd32(q);
		s->players[i].z16 = rd32(q + 4);
		copy_ascii(s->players[i].name, q + 8, 16);
	}

	// Redraw the top screen only if something on it moved by a pixel or more
	// (a STATE can differ in sub-pixel position or sub-step yaw only).
	int topChanged = !had || oldFlags != s->flags || oldPy != s->py || oldYaw != s->yaw
		|| oldHealth != s->health || oldFood != s->food || oldN != s->nPlayers
		|| oldPx != FLOOR_SHR(s->px16, res) || oldPz != FLOOR_SHR(s->pz16, res);
	for (int i = 0; i < n && !topChanged; i++)
		topChanged = FLOOR_SHR(oldPlayers[i].x16, res) != FLOOR_SHR(s->players[i].x16, res)
			|| FLOOR_SHR(oldPlayers[i].z16, res) != FLOOR_SHR(s->players[i].z16, res)
			|| strcmp(oldPlayers[i].name, s->players[i].name) != 0;
	if (topChanged) s->dirtyTop = 1;
	if (!had || oldFlags != s->flags || oldSel != s->hotbarSel) s->dirtyBot = 1;
	if (s->selSlot >= 0 && !inv_usable(s)) {
		s->selSlot = -1;
		s->dirtyBot = 1;
	}
	return 1;
}

static UiChunk *chunk_slot(UiState *s, int32_t cx, int32_t cz)
{
	return &s->chunks[((cz & (UI_CHUNK_DIM - 1)) * UI_CHUNK_DIM) + (cx & (UI_CHUNK_DIM - 1))];
}

static const UiChunk *chunk_find(const UiState *s, int32_t cx, int32_t cz)
{
	const UiChunk *c = &s->chunks[((cz & (UI_CHUNK_DIM - 1)) * UI_CHUNK_DIM) + (cx & (UI_CHUNK_DIM - 1))];
	return (c->valid && c->cx == cx && c->cz == cz) ? c : NULL;
}

int ui_parse_chunks(UiState *s, const uint8_t *p, int len)
{
	if (len < 3) return 0;
	int count = p[2];
	if (count < 1 || count > 2 || len < 3 + count * 520) return 0;

	set_epoch(s, rd16(p));
	for (int i = 0; i < count; i++) {
		const uint8_t *q = p + 3 + i * 520;
		int32_t cx = rd32(q), cz = rd32(q + 4);
		UiChunk *c = chunk_slot(s, cx, cz);
		if (c->valid && c->cx == cx && c->cz == cz && !c->rgb && memcmp(c->col, q + 8, 256) == 0
			&& memcmp(c->hgt, q + 264, 256) == 0) continue;
		c->cx = cx;
		c->cz = cz;
		c->valid = 1;
		c->rgb = 0;
		memcpy(c->col, q + 8, 256);
		memcpy(c->hgt, q + 264, 256);
		s->dirtyTop = 1;
	}
	return 1;
}

int ui_parse_inventory(UiState *s, const uint8_t *p, int len)
{
	if (len < UI_SLOTS * 5) return 0;
	int changed = !s->haveInv;
	for (int i = 0; i < UI_SLOTS; i++) {
		const uint8_t *q = p + i * 5;
		UiSlot n;
		n.id = rd16(q);
		n.count = q[2];
		n.damage = q[3];
		n.flags = q[4];
		UiSlot *o = &s->inv[i];
		if (o->id != n.id || o->count != n.count || o->damage != n.damage || o->flags != n.flags) {
			*o = n;
			changed = 1;
		}
	}
	s->haveInv = 1;
	if (changed) {
		if (s->selSlot >= 0 && s->inv[s->selSlot].id == 0) s->selSlot = -1;
		s->dirtyBot = 1;
	}
	return 1;
}

static int icon_wanted(const UiState *s, int id)
{
	if (s->haveInv)
		for (int i = 0; i < UI_SLOTS; i++)
			if (s->inv[i].id == id) return 1;
	if (s->ctOpen)
		for (int i = 0; i < s->ct.total; i++)
			if (s->ct.slots[i].id == id) return 1;
	return 0;
}

static int recipe_icon_wanted(const UiState *s, int id)
{
	if (s->rcHave && ui_recipes_active(s))
		for (int i = 0; i < s->rc.count; i++)
			if (s->rc.items[i].id == id) return 1;
	return 0;
}

int ui_install_icon(UiState *s, int id, const uint8_t *rgba, const uint8_t *name32)
{
	if (id <= 0 || id >= UI_MAX_ICONS) return 0;
	UiIcon *ic = s->icons[id];
	if (!ic) {
		ic = (UiIcon *)calloc(1, sizeof(UiIcon));
		if (!ic) return 0;
		s->icons[id] = ic;
	}
	memmove(ic->rgba, rgba, 1024);
	copy_ascii(ic->name, name32, 32);
	ic->have = 1;
	ic->tries = 0;
	if (icon_wanted(s, id)) s->dirtyBot = 1;
	if (recipe_icon_wanted(s, id)) s->dirtyTop = 1;
	return 1;
}

int ui_parse_icon(UiState *s, const uint8_t *p, int len)
{
	if (len < 2 + 1024 + 32) return 0;
	return ui_install_icon(s, rd16(p), p + 2, p + 2 + 1024);
}

int ui_packet(UiState *s, const uint8_t *buf, int len)
{
	if (!buf || len < 5 || memcmp(buf, "3DSM", 4) != 0) return 0;
	const uint8_t *p = buf + 5;
	int n = len - 5, ok = 0;
	switch (buf[4]) {
	case 1: ok = ui_parse_font(s, p, n); break;
	case 2: ok = ui_parse_palette(s, p, n); break;
	case 3: ok = ui_parse_state(s, p, n); break;
	case 4: ok = ui_parse_chunks(s, p, n); break;
	case 5: ok = ui_parse_inventory(s, p, n); break;
	case 6: ok = ui_parse_icon(s, p, n); break;
	case 7: ok = ui_parse_menu(s, p, n); break;
	case 8: ok = ui_parse_skin(s, p, n); break;
	case 9: ok = ui_parse_logo(s, p, n); break;
	case 10: ok = ui_parse_settings(s, p, n); break;
	case 11: ok = ui_parse_container(s, p, n); break;
	case 12: ok = ui_parse_waypoints(s, p, n); break;
	case 13: ok = ui_parse_chunks_rgb(s, p, n); break;
	case 14: ok = ui_parse_map_style(s, p, n); break;
	case 15: ok = ui_parse_radar(s, p, n); break;
	case 16: ok = ui_parse_recipes(s, p, n); break;
	default: break;
	}
	return ok ? buf[4] : 0;
}

// =============================================================================
// Menu mode (3DSM type 7)
// =============================================================================
int ui_menu_active(const UiState *s)
{
	return s->mode == UI_MODE_CONNECTED && s->menuOpen;
}

static int menu_max_scroll(const UiState *s)
{
	int m = (int)s->menu.canvasH - UI_BOT_H;
	return m > 0 ? m : 0;
}

static void menu_clamp_scroll(UiState *s)
{
	int m = menu_max_scroll(s);
	if (s->menuScroll > m) s->menuScroll = m;
	if (s->menuScroll < 0) s->menuScroll = 0;
}

// Scrolls the bottom canvas so that item idx is on screen.
static void menu_show_item(UiState *s, int idx)
{
	const UiMenuItem *it = &s->menu.items[idx];
	int top = it->by, bottom = (int)it->by + it->bh;
	if (bottom > s->menuScroll + UI_BOT_H - 4) s->menuScroll = bottom - UI_BOT_H + 4;
	if (top < s->menuScroll + 4) s->menuScroll = top - 4;
	menu_clamp_scroll(s);
}

static void menu_close(UiState *s)
{
	if (s->menuOpen) {
		s->dirtyTop = s->dirtyBot = 1;
		if (s->touchWas) s->touchDead = 1;   // the stylus must not land on the inventory
	}
	s->menuOpen = 0;
	s->menuRxActive = 0;
	s->mtActive = 0;
	s->sliderIdx = -1;
	s->kbWanted = 0;
	s->menuScroll = 0;
	s->menuFocus = -1;
}

// The assembled rev is complete: show it.
static void menu_swap(UiState *s)
{
	int wasOpen = s->menuOpen, oldFocus = s->menuFocus;
	uint16_t oldLayout = s->menu.layout;
	int wasWorld = in_world(s);

	memcpy(&s->menu, &s->menuRx, sizeof(s->menu));
	s->menuRxActive = 0;
	s->menuOpen = 1;

	int focus = -1;
	for (int i = 0; i < s->menu.total; i++)
		if (s->menu.items[i].flags & UI_MIF_FOCUSED) { focus = i; break; }
	s->menuFocus = (int16_t)focus;

	if (!wasOpen) {
		s->wake = 1;                 // light the screens: there is something to tap
		s->cmdOpen = 0;
	}
	if (!wasOpen || oldLayout != s->menu.layout) {
		// new screen: start at the top, forget any touch in progress
		s->menuScroll = 0;
		s->mtActive = 0;
		s->sliderIdx = -1;
		s->kbWanted = 0;
		if (s->touchWas) s->touchDead = 1;
		s->selSlot = -1;
		s->touchOwner = -1;
		s->soft &= UI_SOFT_SAVER;
		if (focus >= 0) menu_show_item(s, focus);
	} else {
		if (!(s->mtActive && s->mtMode == 2)) s->sliderIdx = -1;
		if (focus >= 0 && focus != oldFocus && !(s->mtActive && s->mtMode == 1)) menu_show_item(s, focus);
	}
	menu_clamp_scroll(s);
	s->dirtyBot = 1;
	if (!wasWorld) s->dirtyTop = 1;   // in a world the top screen shows the map / inventory, not the menu
}

static void copy_label(char *dst, const uint8_t *src, int n)
{
	for (int i = 0; i < n; i++) dst[i] = src[i] == '\n' ? '\n' : (src[i] < 32 || src[i] > 126) ? '?' : (char)src[i];
	dst[n] = 0;
}

// Payload (protocol 3): 0-1 rev, 2-3 layout, 4 flags, 5 total, 6 first,
// 7 count, 8-9 gui w, 10-11 gui h, 12-13 canvas h, 14 title length, title, items.
// Protocol 4: total, first and count are u16 (5-6, 7-8, 9-10), then gui w
// 11-12, gui h 13-14, canvas h 15-16, title length 17.
// Item: kind, flags, top x y w h (8), bottom x y w h (8), value, label length, label.
int ui_parse_menu(UiState *s, const uint8_t *p, int len)
{
	const int v4 = s->pcVersion >= 4, hdr = v4 ? 18 : 15;
	if (len < hdr) return 0;
	uint16_t rev = rd16(p), layout = rd16(p + 2);
	int flags = p[4], total, first, count, tlen;
	if (v4) { total = rd16(p + 5); first = rd16(p + 7); count = rd16(p + 9); }
	else    { total = p[5]; first = p[6]; count = p[7]; }
	const uint8_t *dims = p + (v4 ? 11 : 8);
	tlen = p[hdr - 1];
	if (tlen > UI_MENU_TITLE || len < hdr + tlen) return 0;
	if (!(flags & 1)) {
		s->menuLastMs = s->nowMs;
		menu_close(s);
		return 1;
	}
	if (total > (v4 ? UI_MENU_MAX_ITEMS : 96) || first + count > total) return 0;   // protocol 3: at most 96

	// pass 1: validate the whole packet before touching anything
	int off = hdr + tlen;
	for (int i = 0; i < count; i++) {
		if (len < off + 20) return 0;
		if (p[off] < UI_MI_BUTTON || p[off] > UI_MI_SPLASH) return 0;
		int llen = p[off + 19];
		if (llen > UI_MENU_LABEL || len < off + 20 + llen) return 0;
		off += 20 + llen;
	}

	s->menuLastMs = s->nowMs;
	if (s->menuOpen && rev == s->menu.rev) return 1;   // periodic resend of what is shown

	UiMenu *rx = &s->menuRx;
	if (!s->menuRxActive || rx->rev != rev || rx->layout != layout || rx->total != total) {
		memset(s->menuRxHave, 0, sizeof(s->menuRxHave));
		s->menuRxActive = 1;
		rx->rev = rev;
		rx->layout = layout;
		rx->total = (uint16_t)total;
	}
	rx->guiW = rd16(dims);
	rx->guiH = rd16(dims + 2);
	rx->canvasH = rd16(dims + 4);
	rx->isTitle = (flags >> 1) & 1;
	copy_ascii(rx->title, p + hdr, tlen);

	// pass 2: store
	off = hdr + tlen;
	for (int i = 0; i < count; i++) {
		UiMenuItem *it = &rx->items[first + i];
		const uint8_t *q = p + off;
		int llen = q[19];
		it->kind = q[0];
		it->flags = q[1];
		it->tx = (int16_t)rd16(q + 2);
		it->ty = (int16_t)rd16(q + 4);
		it->tw = rd16(q + 6);
		it->th = rd16(q + 8);
		it->bx = rd16(q + 10);
		it->by = rd16(q + 12);
		it->bw = rd16(q + 14);
		it->bh = rd16(q + 16);
		it->value = q[18];
		copy_label(it->label, q + 20, llen);
		if (it->kind == UI_MI_SPLASH) {
			// top screen only: no rectangle, cannot be hit, drawn or scrolled to
			it->flags = 0;
			it->tx = it->ty = 0;
			it->tw = it->th = it->bx = it->by = it->bw = it->bh = 0;
		}
		s->menuRxHave[first + i] = 1;
		off += 20 + llen;
	}

	for (int i = 0; i < total; i++)
		if (!s->menuRxHave[i]) return 1;   // still waiting for other parts
	menu_swap(s);
	return 1;
}

// =============================================================================
// Protocol 4: settings (type 10), containers (type 11), waypoints (type 12)
// =============================================================================
// Payload: flags, top, bottom, led, dim seconds (u16), off seconds (u16),
// command count, then per command: label length, label (ASCII), text
// length, text (UTF-8).
static void ct_relayout(UiState *s);

int ui_parse_settings(UiState *s, const uint8_t *p, int len)
{
	if (len < 9) return 0;
	UiSettings n;
	memset(&n, 0, sizeof(n));
	n.flags = p[0] & (UI_SET_LEFT | UI_SET_COORDS | UI_SET_WAYPOINTS);
	n.top = p[1] <= UI_SCR_OFF ? p[1] : UI_SCR_MAP;
	n.bottom = p[2] <= UI_SCR_OFF ? p[2] : UI_SCR_INV;
	n.led = p[3] <= UI_LED_ALL ? p[3] : UI_LED_ALL;
	n.dimSec = rd16(p + 4);
	n.offSec = rd16(p + 6);
	int count = p[8], off = 9;
	if (count > UI_MAX_CMDS) return 0;
	for (int i = 0; i < count; i++) {
		if (len < off + 1) return 0;
		int ll = p[off];
		if (ll > UI_CMD_LABEL || len < off + 2 + ll) return 0;
		copy_ascii(n.cmds[i].label, p + off + 1, ll);
		off += 1 + ll;
		int tl = p[off];
		if (tl == 0 || tl > UI_CMD_TEXT || len < off + 1 + tl) return 0;
		memcpy(n.cmds[i].text, p + off + 1, (size_t)tl);
		n.cmds[i].textLen = (uint8_t)tl;
		off += 1 + tl;
	}
	n.nCmds = (uint8_t)count;
	if (memcmp(&n, &s->set, sizeof(n)) != 0) {
		s->set = n;
		if (s->touchWas) s->touchDead = 1;   // the controls may have moved under the stylus
		if (n.nCmds == 0) s->cmdOpen = 0;
		s->mapPress = 0;
		if (s->ctOpen) ct_relayout(s);   // left-handed: the column swaps sides
		s->dirtyTop = s->dirtyBot = 1;
	}
	return 1;
}

static void drag_cancel(UiState *s);
static int ct_max_scroll(const UiState *s);
static void rc_close(UiState *s);

static void ct_close(UiState *s)
{
	if (s->ctOpen) {
		s->dirtyBot = 1;
		if (s->touchWas) s->touchDead = 1;   // the stylus must not land on the inventory
	}
	s->ctOpen = 0;
	s->ctRxActive = 0;
	s->ctPress = -1;
	s->ctDragging = 0;
	s->ctBtn = -1;
	s->ctScroll = 0;
	rc_close(s);
}

// The assembled rev is complete: show it.
static void ct_swap(UiState *s)
{
	int wasOpen = s->ctOpen, wasCrafting = wasOpen && (s->ct.flags & UI_CT_CRAFTING);
	uint16_t oldLayout = s->ct.layout;
	memcpy(&s->ct, &s->ctRx, sizeof(s->ct));
	s->ctRxActive = 0;
	s->ctOpen = 1;
	if (!wasOpen || oldLayout != s->ct.layout) ct_relayout(s);
	if ((s->ct.flags & UI_CT_CRAFTING) && !wasCrafting) {
		// controller crafting starts: buttons already held must be let go first
		s->rcKeysWas = 0xFFFFFFFFu;
		s->rcDir = -1;
		s->rcSel = 0;
		s->rcTop = 0;
		s->dirtyTop = 1;
	} else if (!(s->ct.flags & UI_CT_CRAFTING) && wasCrafting) {
		rc_close(s);
	}
	if (!wasOpen || oldLayout != s->ct.layout) {
		// another container: forget any touch in progress
		if (!wasOpen) s->wake = 1;
		s->ctPress = -1;
		s->ctDragging = 0;
		s->ctBtn = -1;
		s->ctScroll = 0;
		s->rcSearchPress = 0;
		if (s->touchWas) s->touchDead = 1;
		s->selSlot = -1;
		s->touchOwner = -1;
		s->soft &= UI_SOFT_SAVER;
		s->cmdOpen = 0;
		s->mapPress = 0;
		drag_cancel(s);
	}
	if (s->ctScroll > ct_max_scroll(s)) s->ctScroll = (int16_t)ct_max_scroll(s);
	s->dirtyBot = 1;
}

// Payload: 0-1 rev, 2-3 layout, 4 flags (bit0 open, bit1 chest-like), 5-6
// panel width, 7-8 panel height, 9 total slots, 10 first, 11 count, 12 title
// length, title, then count x 9: x, y (i16), item id (u16), count, damage, flags.
int ui_parse_container(UiState *s, const uint8_t *p, int len)
{
	if (len < 13) return 0;
	uint16_t rev = rd16(p), layout = rd16(p + 2), w = rd16(p + 5), h = rd16(p + 7);
	int flags = p[4], total = p[9], first = p[10], count = p[11], tlen = p[12];
	if (tlen > UI_CT_TITLE || len < 13 + tlen) return 0;
	if (!(flags & 1)) {
		s->ctLastMs = s->nowMs;
		ct_close(s);
		return 1;
	}
	if (total > UI_CT_MAX_SLOTS || first + count > total || len < 13 + tlen + count * 9) return 0;
	if (w == 0 || h == 0 || w > 1024 || h > 1024) return 0;

	s->ctLastMs = s->nowMs;
	if (s->ctOpen && rev == s->ct.rev) return 1;   // periodic resend of what is shown

	UiContainer *rx = &s->ctRx;
	if (!s->ctRxActive || rx->rev != rev || rx->layout != layout || rx->total != total) {
		memset(s->ctRxHave, 0, sizeof(s->ctRxHave));
		s->ctRxActive = 1;
		rx->rev = rev;
		rx->layout = layout;
		rx->total = (uint8_t)total;
	}
	rx->w = w;
	rx->h = h;
	rx->flags = (uint8_t)flags;
	copy_ascii(rx->title, p + 13, tlen);
	const uint8_t *q = p + 13 + tlen;
	for (int i = 0; i < count; i++, q += 9) {
		UiCtSlot *sl = &rx->slots[first + i];
		sl->x = (int16_t)rd16(q);
		sl->y = (int16_t)rd16(q + 2);
		sl->id = rd16(q + 4);
		sl->count = q[6];
		sl->damage = q[7];
		sl->flags = q[8];
		s->ctRxHave[first + i] = 1;
	}
	for (int i = 0; i < total; i++)
		if (!s->ctRxHave[i]) return 1;   // still waiting for other parts
	ct_swap(s);
	return 1;
}

int ui_container_active(const UiState *s)
{
	return s->mode == UI_MODE_CONNECTED && s->ctOpen && !s->menuOpen;
}

// ---- controller crafting: recipes (type 16) ----
static void rc_close(UiState *s)
{
	if (s->rcHave || s->rcQuery[0]) s->dirtyTop = s->dirtyBot = 1;
	s->rcHave = 0;
	s->rcQuery[0] = 0;
	s->rcSearchPress = 0;
	s->rcSearchWanted = 0;
	s->rcSel = 0;
	s->rcTop = 0;
}

int ui_recipes_active(const UiState *s)
{
	return s->mode == UI_MODE_CONNECTED && s->ctOpen && (s->ct.flags & UI_CT_CRAFTING) && !s->menuOpen && !s->saver;
}

// Scrolls the top-screen grid so that the selection is on it.
static void rc_show(UiState *s)
{
	int n = s->rcHave ? s->rc.count : 0;
	if (s->rcSel >= n) s->rcSel = (int16_t)(n - 1);
	if (s->rcSel < 0) s->rcSel = 0;
	int row = s->rcSel / UI_RC_COLS, rows = (n + UI_RC_COLS - 1) / UI_RC_COLS;
	if (row < s->rcTop) s->rcTop = (int16_t)row;
	if (row >= s->rcTop + UI_RC_ROWS) s->rcTop = (int16_t)(row - UI_RC_ROWS + 1);
	if (s->rcTop > rows - UI_RC_ROWS) s->rcTop = (int16_t)(rows - UI_RC_ROWS);
	if (s->rcTop < 0) s->rcTop = 0;
}

// Payload: 0-1 rev, 2 flags (bit0 a crafting table is open), 3 count (0-200),
// 4 search length (0-32), the search (ASCII), then count x 4: result item id
// (u16), result count, flags (bit0 enchanted).
int ui_parse_recipes(UiState *s, const uint8_t *p, int len)
{
	if (len < 5) return 0;
	int flags = p[2], count = p[3], qlen = p[4];
	if (count > UI_RC_MAX || qlen > UI_RC_QUERY || len < 5 + qlen + count * 4) return 0;
	s->rcLastMs = s->nowMs;
	if (!(flags & 1)) {
		if (s->rcHave) {
			s->rcHave = 0;
			s->dirtyTop = 1;
		}
		return 1;
	}
	uint16_t rev = rd16(p);
	if (s->rcHave && rev == s->rc.rev) return 1;    // periodic resend of what is shown
	char query[UI_RC_QUERY + 1];
	copy_ascii(query, p + 5, qlen);
	int newSearch = !s->rcHave || strcmp(query, s->rc.query) != 0;
	uint16_t selId = s->rcHave && s->rcSel < s->rc.count ? s->rc.items[s->rcSel].id : 0;
	s->rc.rev = rev;
	s->rc.count = (uint8_t)count;
	memcpy(s->rc.query, query, sizeof(query));
	const uint8_t *q = p + 5 + qlen;
	for (int i = 0; i < count; i++, q += 4) {
		s->rc.items[i].id = rd16(q);
		s->rc.items[i].count = q[2];
		s->rc.items[i].flags = q[3];
	}
	s->rcHave = 1;
	if (newSearch) {
		s->rcSel = 0;                               // a new search starts at its best match
		s->rcTop = 0;
	} else {
		// the same search with other results (crafted, picked something up): stay on the same item
		for (int i = 0; selId && i < count; i++)
			if (s->rc.items[i].id == selId) { s->rcSel = (int16_t)i; break; }
	}
	rc_show(s);
	s->dirtyTop = 1;
	return 1;
}

static void rc_move(UiState *s, int dir)
{
	int n = s->rcHave ? s->rc.count : 0, sel = s->rcSel;
	if (n == 0) return;
	if (dir == 1 && sel + 1 < n) sel++;
	else if (dir == 2 && sel > 0) sel--;
	else if (dir == 3 && sel >= UI_RC_COLS) sel -= UI_RC_COLS;
	else if (dir == 4 && sel / UI_RC_COLS < (n - 1) / UI_RC_COLS) sel = sel + UI_RC_COLS < n ? sel + UI_RC_COLS : n - 1;
	if (sel == s->rcSel) return;
	s->rcSel = (int16_t)sel;
	rc_show(s);
	s->dirtyTop = 1;
}

#define RC_STICK      90      // circle pad travel that counts as a push
#define RC_REPEAT1_MS 350     // a held direction repeats after this...
#define RC_REPEAT_MS  90      // ... then this often

int ui_recipe_keys(UiState *s, uint32_t keys, int cx, int cy, UiAction *act)
{
	memset(act, 0, sizeof(*act));
	act->type = UI_ACT_NONE;
	uint32_t down = keys & ~s->rcKeysWas;
	s->rcKeysWas = keys;
	if (!ui_recipes_active(s)) return 0;

	int dir = 0;
	if ((keys & UI_KEY_DRIGHT) || cx > RC_STICK) dir = 1;
	else if ((keys & UI_KEY_DLEFT) || cx < -RC_STICK) dir = 2;
	else if ((keys & UI_KEY_DUP) || cy > RC_STICK) dir = 3;
	else if ((keys & UI_KEY_DDOWN) || cy < -RC_STICK) dir = 4;
	if (s->rcDir < 0) {
		if (dir == 0) s->rcDir = 0;                 // held since before: wait for a release
	} else if (dir != s->rcDir) {
		s->rcDir = (int8_t)dir;
		if (dir) {
			rc_move(s, dir);
			s->rcRepeatAt = s->nowMs + RC_REPEAT1_MS;
		}
	} else if (dir && (int32_t)(s->nowMs - s->rcRepeatAt) >= 0) {
		rc_move(s, dir);
		s->rcRepeatAt = s->nowMs + RC_REPEAT_MS;
	}

	if ((down & (UI_KEY_A | UI_KEY_X)) && s->rcHave && s->rcSel >= 0 && s->rcSel < s->rc.count) {
		act->type = UI_ACT_RECIPE_CRAFT;
		act->a = (down & UI_KEY_A) ? 0 : 1;         // A: one, X: as many as possible
		act->layout = s->rc.rev;
		act->s1 = (uint16_t)s->rcSel;
		act->item = s->rc.items[s->rcSel].id;
	} else if (down & UI_KEY_B) {
		if (s->rcQuery[0] || (s->rcHave && s->rc.query[0])) {
			ui_set_recipe_query(s, "");
			return 1;
		}
		act->type = UI_ACT_CONTAINER;               // nothing to clear: B closes the crafting table
		act->a = UI_CT_OP_CLOSE;
		act->layout = s->ct.layout;
	}
	return 0;
}

int ui_take_search_request(UiState *s, const char **query)
{
	if (!s->rcSearchWanted) return 0;
	s->rcSearchWanted = 0;
	if (!ui_recipes_active(s)) return 0;
	*query = s->rcQuery;
	return 1;
}

void ui_set_recipe_query(UiState *s, const char *query)
{
	// printable ASCII only: the PC echoes the search back, and item names are matched in ASCII anyway
	int n = 0;
	for (; query && *query && n < UI_RC_QUERY; query++)
		if ((uint8_t)*query >= 32 && (uint8_t)*query < 127) s->rcQuery[n++] = *query;
	s->rcQuery[n] = 0;
	s->rcSel = 0;
	s->rcTop = 0;
	s->dirtyTop = s->dirtyBot = 1;
}

// Payload: count (0-32), then count x 32: x, z (i32), y (i16), R, G, B,
// initials (3 ASCII), name (16 ASCII): 32 bytes each.
int ui_parse_waypoints(UiState *s, const uint8_t *p, int len)
{
	if (len < 1) return 0;
	int n = p[0];
	if (n > UI_MAX_WAYPOINTS || len < 1 + n * 32) return 0;
	static UiWaypoint w[UI_MAX_WAYPOINTS];
	memset(w, 0, sizeof(w));
	for (int i = 0; i < n; i++) {
		const uint8_t *q = p + 1 + i * 32;
		w[i].x = rd32(q);
		w[i].z = rd32(q + 4);
		w[i].y = (int16_t)rd16(q + 8);
		w[i].r = q[10];
		w[i].g = q[11];
		w[i].b = q[12];
		copy_ascii(w[i].initials, q + 13, 3);
		copy_ascii(w[i].name, q + 16, 16);
	}
	if (n != s->nWaypoints || memcmp(w, s->waypoints, (size_t)n * sizeof(UiWaypoint)) != 0) {
		memcpy(s->waypoints, w, sizeof(w));
		s->nWaypoints = (uint8_t)n;
		// only the screens that draw the map
		if (ui_top_is_map(s)) s->dirtyTop = 1;
		if (ui_bottom_shows_map(s)) s->dirtyBot = 1;
	}
	return 1;
}

// =============================================================================
// Protocol 5: the map as Xaero's Minimap draws it (3DSM types 13, 14, 15)
// =============================================================================
static void map_dirty(UiState *s)
{
	if (ui_top_is_map(s)) s->dirtyTop = 1;
	if (ui_bottom_shows_map(s)) s->dirtyBot = 1;
}

// Payload: epoch (u16), count (1), then per chunk: X, Z (i32), 256 x RGB565
// (u16, 0 = nothing), 256 height bytes: 776 bytes each.
int ui_parse_chunks_rgb(UiState *s, const uint8_t *p, int len)
{
	if (len < 3) return 0;
	int count = p[2];
	if (count != 1 || len < 3 + count * 776) return 0;

	set_epoch(s, rd16(p));
	for (int i = 0; i < count; i++) {
		const uint8_t *q = p + 3 + i * 776;
		int32_t cx = rd32(q), cz = rd32(q + 4);
		uint16_t c565[256];
		for (int k = 0; k < 256; k++) c565[k] = rd16(q + 8 + k * 2);
		UiChunk *c = chunk_slot(s, cx, cz);
		if (c->valid && c->cx == cx && c->cz == cz && c->rgb && memcmp(c->c565, c565, sizeof(c565)) == 0
			&& memcmp(c->hgt, q + 520, 256) == 0) continue;
		c->cx = cx;
		c->cz = cz;
		c->valid = 1;
		c->rgb = 1;
		memcpy(c->c565, c565, sizeof(c565));
		memcpy(c->hgt, q + 520, 256);
		s->dirtyTop = 1;
	}
	return 1;
}

// Payload: flags (UI_MAP_*), zoom (map pixels per block x 8).
int ui_parse_map_style(UiState *s, const uint8_t *p, int len)
{
	if (len < 2) return 0;
	uint8_t flags = p[0] & (UI_MAP_XAERO | UI_MAP_ROTATE | UI_MAP_RADAR);
	uint8_t zoom = p[1] < UI_MAP_ZOOM_DEF ? UI_MAP_ZOOM_DEF : p[1] > UI_MAP_ZOOM_MAX ? UI_MAP_ZOOM_MAX : p[1];
	if (flags == s->mapFlags && zoom == s->mapZoom8) return 1;
	if (!(flags & UI_MAP_RADAR)) s->nDots = 0;
	s->mapFlags = flags;
	s->mapZoom8 = zoom;
	map_dirty(s);
	return 1;
}

// Payload: count (0-64), then per dot: X*16, Z*16 (i32), R, G, B, flags
// (bit0 = player), name length (0-16), name (ASCII).
int ui_parse_radar(UiState *s, const uint8_t *p, int len)
{
	if (len < 1) return 0;
	int n = p[0];
	if (n > UI_MAX_DOTS) return 0;
	static UiDot d[UI_MAX_DOTS];
	memset(d, 0, sizeof(d));
	int at = 1;
	for (int i = 0; i < n; i++) {
		if (len < at + 13) return 0;
		const uint8_t *q = p + at;
		int nl = q[12];
		if (nl > 16 || len < at + 13 + nl) return 0;
		d[i].x16 = rd32(q);
		d[i].z16 = rd32(q + 4);
		d[i].r = q[8];
		d[i].g = q[9];
		d[i].b = q[10];
		d[i].player = q[11] & 1;
		copy_ascii(d[i].name, q + 13, nl);
		at += 13 + nl;
	}
	if (n != s->nDots || memcmp(d, s->dots, (size_t)n * sizeof(UiDot)) != 0) {
		memcpy(s->dots, d, sizeof(d));
		s->nDots = (uint8_t)n;
		if (s->mapFlags & UI_MAP_RADAR) map_dirty(s);
	}
	return 1;
}

int ui_take_waypoint_request(UiState *s, int32_t *x, int32_t *z)
{
	if (!s->wpWanted) return 0;
	s->wpWanted = 0;
	if (s->mode != UI_MODE_CONNECTED || s->saver || s->pcVersion < 4) return 0;
	*x = s->wpX;
	*z = s->wpZ;
	return 1;
}

int ui_take_command(UiState *s, const char **text, int *len)
{
	int i = s->cmdWanted;
	s->cmdWanted = -1;
	if (i < 0 || i >= s->set.nCmds || s->mode != UI_MODE_CONNECTED || s->saver) return 0;
	*text = s->set.cmds[i].text;
	*len = s->set.cmds[i].textLen;
	return 1;
}

void ui_ignore_touch(UiState *s)
{
	s->touchDead = 1;
	s->mtActive = 0;
	s->mapPress = 0;
	s->helpPress = 0;
}

int ui_take_wake(UiState *s)
{
	int w = s->wake;
	s->wake = 0;
	return w;
}

int ui_help_showing(const UiState *s)
{
	return s->mode == UI_MODE_WAITING && (uint32_t)(s->nowMs - s->waitSinceMs) >= UI_HELP_AFTER_MS;
}

void ui_set_pc_addr(UiState *s, const char *addr)
{
	copy_text(s->pcAddr, sizeof(s->pcAddr), addr);
	s->dirtyBot = 1;
}

int ui_waiting_touch(UiState *s, int down, int x, int y)
{
	int bx, by, bw, bh, hit;
	if (!ui_help_showing(s)) {
		s->helpPress = 0;
		s->touchWas = down != 0;   // a stylus already down when the help appears is not a press
		return 0;
	}
	ui_help_button_rect(&bx, &by, &bw, &bh);
	hit = x >= bx && x < bx + bw && y >= by && y < by + bh;
	if (down) {
		if (!s->helpPress && hit && !s->touchWas) { s->helpPress = 1; s->dirtyBot = 1; }
		else if (s->helpPress && !hit) { s->helpPress = 0; s->dirtyBot = 1; }
		s->touchWas = 1;
		return 0;
	}
	s->touchWas = 0;
	if (!s->helpPress) return 0;
	s->helpPress = 0;
	s->dirtyBot = 1;
	return 1;
}

void ui_tick(UiState *s, uint32_t nowMs)
{
	s->nowMs = nowMs;
	if (s->saver || s->mode != UI_MODE_CONNECTED) {
		s->menuLastMs = nowMs;   // the PC sends no MENU packets in battery saver
		s->ctLastMs = nowMs;
		s->rcLastMs = nowMs;
	} else {
		if ((s->menuOpen || s->menuRxActive) && (uint32_t)(nowMs - s->menuLastMs) > UI_MENU_TIMEOUT_MS) menu_close(s);
		if ((s->ctOpen || s->ctRxActive) && (uint32_t)(nowMs - s->ctLastMs) > UI_CT_TIMEOUT_MS) ct_close(s);
		if (s->rcHave && (uint32_t)(nowMs - s->rcLastMs) > UI_CT_TIMEOUT_MS) {
			s->rcHave = 0;
			s->dirtyTop = 1;
		}
	}
	uint8_t help = (uint8_t)ui_help_showing(s);
	if (help != s->helpShown) {
		s->helpShown = help;
		s->dirtyTop = s->dirtyBot = 1;
	}
	// a Perspective / Swap hands tap has been reported long and often enough
	if (s->softLatch && s->softLatchSends >= 2 && (uint32_t)(nowMs - s->softLatchAt) >= UI_SOFT_HOLD_MS) {
		s->softLatch = 0;
		s->dirtyBot = 1;
	}
	// title screen: the splash pulses in 8 steps a second; nothing else on
	// the top screen moves, so that is the whole redraw rate
	if (ui_title_showing(s)) {
		uint8_t phase = (uint8_t)((nowMs / 125) & 7);
		if (phase != s->titlePhase) {
			s->titlePhase = phase;
			s->dirtyTop = 1;
		}
	}
}

uint8_t ui_soft_bits(const UiState *s)
{
	return (uint8_t)(s->soft | s->softLatch);
}

void ui_soft_sent(UiState *s)
{
	if (s->softLatch && s->softLatchSends < 255) s->softLatchSends++;
	// Drop: two packets are enough, no minimum time (a quick tap = one item;
	// the PC only starts repeating after 0.4 s of the bit)
	if (s->softLatchSends >= 2) s->softLatch &= (uint8_t)~UI_SOFT_DROP;
}

int ui_soft_pending(const UiState *s)
{
	return s->softLatch != 0;
}

int ui_take_chat_request(UiState *s)
{
	if (!s->chatWanted) return 0;
	s->chatWanted = 0;
	return s->mode == UI_MODE_CONNECTED && !s->saver;
}

int ui_take_keyboard_request
(UiState *s, int *item, uint16_t *layout, const char **text, const char **title)
{
	if (!s->kbWanted) return 0;
	s->kbWanted = 0;
	if (!ui_menu_active(s) || s->kbItem >= s->menu.total || s->kbLayout != s->menu.layout) return 0;
	*item = s->kbItem;
	*layout = s->kbLayout;
	*text = s->menu.items[s->kbItem].label;
	*title = s->menu.title;
	return 1;
}

void ui_keyboard_done(UiState *s, uint32_t nowMs)
{
	s->nowMs = nowMs;
	s->menuLastMs = nowMs;
	s->mtActive = 0;
	s->touchDead = 1;            // the stylus may still be on the keyboard's OK button
	s->dirtyTop = s->dirtyBot = 1;
}

// =============================================================================
// Asset requests
// =============================================================================
static int req_satisfied(const UiState *s, int kind, int arg)
{
	switch (kind) {
	case UI_REQ_FONT: return s->fontReady || (arg <= 1 && (s->fontParts & (1 << arg)));
	case UI_REQ_PALETTE: return s->havePalette;
	case UI_REQ_SKIN: return s->skinReady || (arg < UI_SKIN_PARTS && s->skinParts[arg]);
	case UI_REQ_LOGO: return s->logoReady || (arg < UI_LOGO_PARTS && s->logoParts[arg]);
	case UI_REQ_ICON: return arg > 0 && arg < UI_MAX_ICONS && s->icons[arg] && s->icons[arg]->have;
	default: return 1;
	}
}

static int req_outstanding(const UiState *s, int kind, int arg)
{
	for (int i = 0; i < UI_MAX_REQ; i++)
		if (s->out[i].used && s->out[i].kind == kind && s->out[i].arg == arg) return 1;
	return 0;
}

// Starts a new request if there is a free outstanding slot. Returns 0 when full.
static int req_start(UiState *s, int kind, int arg, uint32_t now, UiRequest *out, int *n)
{
	if (req_satisfied(s, kind, arg) || req_outstanding(s, kind, arg)) return 1;
	if (*n >= UI_MAX_REQ) return 0;
	for (int i = 0; i < UI_MAX_REQ; i++) {
		if (s->out[i].used) continue;
		s->out[i].used = 1;
		s->out[i].kind = (uint8_t)kind;
		s->out[i].arg = (uint16_t)arg;
		s->out[i].sentAt = now;
		out[*n].kind = (uint8_t)kind;
		out[*n].arg = (uint16_t)arg;
		(*n)++;
		return 1;
	}
	return 0;
}

// Makes sure the icon of item `id` is held or on its way. Returns 0 when no
// more requests or SD-card loads fit into this poll.
static int want_icon(UiState *s, int id, uint32_t now, UiRequest *out, int *n, int *loads)
{
	if (id == 0 || id >= UI_MAX_ICONS) return 1;
	UiIcon *ic = s->icons[id];
	if (ic && ic->have) return 1;
	if (!ic) {
		ic = (UiIcon *)calloc(1, sizeof(UiIcon));
		if (!ic) return 1;
		s->icons[id] = ic;
	}
	// Stored locally (SD cache)? Then no request; a few per poll at most.
	if (s->iconLoader) {
		uint8_t name[32];
		if (*loads >= 4) return 0;
		if (s->iconLoader(s->iconLoaderCtx, id, ic->rgba, (char *)name)) {
			copy_ascii(ic->name, name, 32);
			ic->have = 1;
			ic->tries = 0;
			ic->retryAt = 0;
			s->dirtyBot = 1;
			(*loads)++;
			return 1;
		}
	}
	if (ic->retryAt != 0) {
		if ((int32_t)(now - ic->retryAt) < 0) return 1;
		ic->retryAt = 0;
	}
	return req_start(s, UI_REQ_ICON, id, now, out, n);
}

int ui_requests(UiState *s, uint32_t now, UiRequest out[UI_MAX_REQ])
{
	int n = 0;
	if (s->mode != UI_MODE_CONNECTED || s->saver) {
		memset(s->out, 0, sizeof(s->out));
		return 0;
	}

	// Retire answered / no longer needed requests, resend the stale ones.
	for (int i = 0; i < UI_MAX_REQ; i++) {
		UiOutReq *o = &s->out[i];
		if (!o->used) continue;
		if (req_satisfied(s, o->kind, o->arg) || (o->kind == UI_REQ_ICON && !icon_wanted(s, o->arg))) {
			o->used = 0;
			continue;
		}
		if ((uint32_t)(now - o->sentAt) >= UI_REQ_RETRY_MS) {
			out[n].kind = o->kind;
			out[n].arg = o->arg;
			n++;
			o->sentAt = now;
			if (o->kind == UI_REQ_ICON) {
				// An icon the PC never answers must not block the others forever.
				UiIcon *ic = s->icons[o->arg];
				if (ic && ++ic->tries >= 10) {
					ic->tries = 0;
					ic->retryAt = now + 5000;
					o->used = 0;
				}
			}
		}
	}

	// Start new ones: font, palette, skin, then icons for what is in the inventory.
	if (!s->fontReady) {
		if (!req_start(s, UI_REQ_FONT, 0, now, out, &n)) return n;
		if (!req_start(s, UI_REQ_FONT, 1, now, out, &n)) return n;
	}
	if (!req_start(s, UI_REQ_PALETTE, 0, now, out, &n)) return n;
	// Only a PC that sent an assets id knows about skins; asking an older one
	// would keep four requests outstanding forever and starve the icons.
	if (s->assetsId != 0 && !s->skinReady) {
		for (int part = 0; part < UI_SKIN_PARTS; part++)
			if (!req_start(s, UI_REQ_SKIN, part, now, out, &n)) return n;
	}
	// The logo is only needed by the title screen: ask when that is showing.
	if (s->menuOpen && s->menu.isTitle && !s->logoReady) {
		for (int part = 0; part < UI_LOGO_PARTS; part++)
			if (!req_start(s, UI_REQ_LOGO, part, now, out, &n)) return n;
	}
	// Icons: what an open container shows first (it is on screen), then the inventory.
	int loads = 0;
	if (s->ctOpen)
		for (int i = 0; i < s->ct.total; i++)
			if (!want_icon(s, s->ct.slots[i].id, now, out, &n, &loads)) return n;
	// ... the recipes on the top screen (the rows shown first)
	if (s->rcHave && ui_recipes_active(s)) {
		int first = s->rcTop * UI_RC_COLS;
		for (int k = 0; k < s->rc.count; k++) {
			int i = (first + k) % s->rc.count;
			if (!want_icon(s, s->rc.items[i].id, now, out, &n, &loads)) return n;
		}
	}
	if (s->haveInv)
		for (int i = 0; i < UI_SLOTS; i++)
			if (!want_icon(s, s->inv[i].id, now, out, &n, &loads)) return n;
	return n;
}

// =============================================================================
// Geometry + touch
// =============================================================================
static int left_handed(const UiState *s)
{
	return (s->set.flags & UI_SET_LEFT) != 0;
}

// Left-handed: the armour / off-hand block and the button row are mirrored
// (the item grids keep their order: hotbar slot 1 stays on the left).
void ui_slot_rect(const UiState *s, int slot, int *x, int *y)
{
	if (slot >= 0 && slot <= 8) {
		*x = UI_GRID_X + slot * UI_SLOT;
		*y = UI_HOTBAR_Y;
	} else if (slot >= 9 && slot <= 35) {
		*x = UI_GRID_X + ((slot - 9) % 9) * UI_SLOT;
		*y = UI_MAIN_Y + ((slot - 9) / 9) * UI_SLOT;
	} else {
		*x = slot >= 36 && slot <= 39 ? UI_GRID_X + (39 - slot) * UI_SLOT  // helmet, chestplate, leggings, boots
			: UI_OFFHAND_X;
		*y = UI_ARMOR_Y;
		if (left_handed(s)) *x = UI_BOT_W - *x - UI_SLOT;
	}
}

void ui_button_rect(const UiState *s, int btn, int *x, int *y, int *w, int *h)
{
	static const short bx[UI_BTN_COUNT] = {2, 73, 142, 189, 236}, bw[UI_BTN_COUNT] = {68, 66, 44, 44, 82};
	if (btn < 0 || btn >= UI_BTN_COUNT) btn = 0;
	*x = left_handed(s) ? UI_BOT_W - bx[btn] - bw[btn] : bx[btn];
	*y = UI_BTN_Y;
	*w = bw[btn];
	*h = UI_BTN_H;
}

int ui_slot_at(const UiState *s, int x, int y)
{
	for (int i = 0; i < UI_SLOTS; i++) {
		int sx, sy;
		ui_slot_rect(s, i, &sx, &sy);
		if (x >= sx && x < sx + UI_SLOT && y >= sy && y < sy + UI_SLOT) return i;
	}
	return -1;
}

static int in_button(const UiState *s, int btn, int x, int y, int grow)
{
	int bx, by, bw, bh;
	ui_button_rect(s, btn, &bx, &by, &bw, &bh);
	return x >= bx - grow && x < bx + bw + grow && y >= by - grow && y < by + bh + grow;
}

int ui_button_at(const UiState *s, int x, int y)
{
	for (int i = 0; i < UI_BTN_COUNT; i++)
		if (in_button(s, i, x, y, 0)) return i;
	return -1;
}

// ---- container mode geometry ----
// The container fills the bottom screen. Its slots keep the PC's arrangement,
// but the empty bands between groups of rows (where the PC prints
// "Inventory") are squeezed to CT_ROW_GAP GUI pixels, and the grid is scaled
// to the largest size that fits, so the slot size follows from the
// container's dimensions (a crafting table gets 28-pixel slots, a chest 26,
// a large chest 20; 18 is the PC's 1x). Beside the panel (on the left when
// left-handed) a column takes whatever width the panel leaves: the bulk
// buttons for chest-like containers, the recipe search for a crafting table,
// and always a "Throw" drop target. The panel stretches over the rest of the
// screen with the slots centred in it. A container too tall even at
// CT_MIN_SCALE scrolls.
#define CT_EDGE         2      // screen edge to panel / column
#define CT_GAP          4      // panel to column
#define CT_PAD          5      // panel border to the slots
#define CT_TITLE_H      14     // title strip at the top of the panel
#define CT_ROW_GAP      3      // GUI pixels kept between groups of rows
#define CT_MIN_SCALE    230    // /256: below this (slots under 16 px) the panel scrolls instead
#define CT_MAX_SCALE    768
#define CT_BTN_MIN_W    64     // column with the bulk buttons
#define CT_SIDE_MIN_W   46     // column with the search or just Throw
#define CT_BTN_GAP      6
#define CT_SEARCH_H     66
#define CT_THROW_H      44

static int ct_has_buttons(const UiState *s)
{
	return (s->ct.flags & UI_CT_STORAGE) != 0;
}

static int ct_has_search(const UiState *s)
{
	return (s->ct.flags & UI_CT_CRAFTING) != 0 && !ct_has_buttons(s);
}

// Works out the scale, the panel, the side column and every slot's place.
// Called when a container arrives and when the settings change.
static void ct_relayout(UiState *s)
{
	const UiContainer *c = &s->ct;
	static int16_t gy[UI_CT_MAX_SLOTS];
	static uint8_t order[UI_CT_MAX_SLOTS];
	int n = c->total;
	int gx0 = 0, gx1 = 18, gy0 = 0, gy1 = 18;
	for (int i = 0; i < n; i++) {
		int j = i;                                   // insertion sort by y
		while (j > 0 && c->slots[order[j - 1]].y > c->slots[i].y) {
			order[j] = order[j - 1];
			j--;
		}
		order[j] = (uint8_t)i;
		int x = c->slots[i].x - 1;
		if (i == 0 || x < gx0) gx0 = x;
		if (i == 0 || x + 18 > gx1) gx1 = x + 18;
	}
	if (n > 0) {
		// squeeze the empty bands between groups of rows (cells are 18 x 18 from x - 1, y - 1)
		int shift = 0, bottom = c->slots[order[0]].y - 1;
		for (int k = 0; k < n; k++) {
			int i = order[k], top = c->slots[i].y - 1;
			if (top > bottom + CT_ROW_GAP) shift += top - (bottom + CT_ROW_GAP);
			gy[i] = (int16_t)(top - shift);
			if (top + 18 > bottom) bottom = top + 18;
		}
		gy0 = gy[order[0]];
		gy1 = bottom - shift;
	}
	int bw = gx1 - gx0, bh = gy1 - gy0;
	if (bw < 18) bw = 18;
	if (bh < 18) bh = 18;

	int side = ct_has_buttons(s) ? CT_BTN_MIN_W : CT_SIDE_MIN_W;
	int areaW = UI_BOT_W - 2 * CT_EDGE - CT_GAP - side;    // the panel's share
	int availW = areaW - 2 * CT_PAD, availH = UI_BOT_H - 2 * CT_EDGE - CT_TITLE_H - CT_PAD;
	int scW = availW * 256 / bw, scH = availH * 256 / bh;
	if (scH < CT_MIN_SCALE) scH = CT_MIN_SCALE;               // too tall: scroll rather than shrink
	int sc = scW < scH ? scW : scH;
	if (sc > CT_MAX_SCALE) sc = CT_MAX_SCALE;
	if (sc < 128) sc = 128;
	int S = 18 * sc >> 8;
	int contentW = (((bw - 18) * sc + 128) >> 8) + S;
	int contentH = (((bh - 18) * sc + 128) >> 8) + S;

	// the panel is as wide as its slots; the column gets the rest
	int panelW = contentW + 2 * CT_PAD;
	int sideW = UI_BOT_W - 2 * CT_EDGE - CT_GAP - panelW;
	if (sideW < side) {
		sideW = side;
		panelW = UI_BOT_W - 2 * CT_EDGE - CT_GAP - sideW;
	}
	int panelH = CT_TITLE_H + contentH + CT_PAD;
	int fullH = UI_BOT_H - 2 * CT_EDGE;
	if (panelH < fullH) panelH = fullH;                          // no dirt above or below
	int px, sx;
	if (left_handed(s)) {
		sx = CT_EDGE;
		px = CT_EDGE + sideW + CT_GAP;
	} else {
		px = CT_EDGE;
		sx = CT_EDGE + panelW + CT_GAP;
	}
	int py = CT_EDGE;
	int ox = px + (panelW - contentW) / 2;
	int oy = py + CT_TITLE_H + (panelH - CT_TITLE_H - CT_PAD - contentH) / 2;

	s->ctSlotPx = (uint8_t)S;
	s->ctPanelX = (int16_t)px;
	s->ctPanelY = (int16_t)py;
	s->ctPanelW = (int16_t)panelW;
	s->ctPanelH = (int16_t)panelH;
	s->ctSideX = (int16_t)sx;
	s->ctSideW = (int16_t)sideW;
	for (int i = 0; i < n; i++) {
		s->ctPos[i][0] = (int16_t)(ox + (((c->slots[i].x - 1 - gx0) * sc + 128) >> 8));
		s->ctPos[i][1] = (int16_t)(oy + (((gy[i] - gy0) * sc + 128) >> 8));
	}
}

static int ct_max_scroll(const UiState *s)
{
	int h = s->ctPanelH + 2 * CT_EDGE;
	return h > UI_BOT_H ? h - UI_BOT_H : 0;
}

int ui_ct_slot_rect(const UiState *s, int slot, int *x, int *y)
{
	if (!s->ctOpen || slot < 0 || slot >= s->ct.total) return 0;
	*x = s->ctPos[slot][0];
	*y = s->ctPos[slot][1] - s->ctScroll;
	return 1;
}

int ui_ct_button_rect(const UiState *s, int btn, int *x, int *y, int *w, int *h)
{
	if (!s->ctOpen || !ct_has_buttons(s) || btn < 0 || btn >= UI_CT_BTN_COUNT) return 0;
	// four rows: the three bulk buttons, then Throw
	int bh = (UI_BOT_H - 2 * CT_EDGE - 3 * CT_BTN_GAP) / 4;
	*w = s->ctSideW;
	*h = bh;
	*x = s->ctSideX;
	*y = CT_EDGE + btn * (bh + CT_BTN_GAP);
	return 1;
}

int ui_ct_search_rect(const UiState *s, int *x, int *y, int *w, int *h)
{
	if (!s->ctOpen || !ct_has_search(s)) return 0;
	*x = s->ctSideX;
	*y = CT_EDGE;
	*w = s->ctSideW;
	*h = CT_SEARCH_H;
	return 1;
}

// The "Throw" drop target: below the bulk buttons, at the foot of the search
// column, or the whole column for other containers.
int ui_ct_throw_rect(const UiState *s, int *x, int *y, int *w, int *h)
{
	if (!s->ctOpen) return 0;
	*x = s->ctSideX;
	*w = s->ctSideW;
	if (ct_has_buttons(s)) {
		int bx, by, bw, bh;
		ui_ct_button_rect(s, UI_CT_BTN_COUNT - 1, &bx, &by, &bw, &bh);
		*y = by + bh + CT_BTN_GAP;
		*h = UI_BOT_H - CT_EDGE - *y;
	} else if (ct_has_search(s)) {
		*h = CT_THROW_H;
		*y = UI_BOT_H - CT_EDGE - CT_THROW_H;
	} else {
		*y = CT_EDGE;
		*h = UI_BOT_H - 2 * CT_EDGE;
	}
	return 1;
}

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
	return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static int ct_slot_at(const UiState *s, int x, int y)
{
	int S = s->ctSlotPx;
	for (int i = 0; i < s->ct.total; i++) {
		int sx, sy;
		if (ui_ct_slot_rect(s, i, &sx, &sy) && in_rect(x, y, sx, sy, S, S)) return i;
	}
	return -1;
}

static int ct_button_at(const UiState *s, int x, int y)
{
	for (int i = 0; i < UI_CT_BTN_COUNT; i++) {
		int bx, by, bw, bh;
		if (ui_ct_button_rect(s, i, &bx, &by, &bw, &bh) && in_rect(x, y, bx, by, bw, bh)) return i;
	}
	return -1;
}

static int ct_on_search(const UiState *s, int x, int y)
{
	int bx, by, bw, bh;
	return ui_ct_search_rect(s, &bx, &by, &bw, &bh) && in_rect(x, y, bx, by, bw, bh);
}

static int ct_on_throw(const UiState *s, int x, int y)
{
	int bx, by, bw, bh;
	return ui_ct_throw_rect(s, &bx, &by, &bw, &bh) && in_rect(x, y, bx, by, bw, bh);
}

// ---- quick-command list (over the bottom screen) ----
#define CMD_ROW_H   26
#define CMD_ROW_GAP 3

int ui_cmd_row_rect(const UiState *s, int row, int *x, int *y, int *w, int *h)
{
	int rows = 1 + s->set.nCmds;
	if (row < 0 || row >= rows) return 0;
	int total = rows * CMD_ROW_H + (rows - 1) * CMD_ROW_GAP;
	int y0 = UI_BTN_Y - 6 - total;
	if (y0 < 4) y0 = 4;
	*w = 200;
	*h = CMD_ROW_H;
	*x = left_handed(s) ? UI_BOT_W - 8 - *w : 8;
	*y = y0 + row * (CMD_ROW_H + CMD_ROW_GAP);
	return 1;
}

static int cmd_row_at(const UiState *s, int x, int y)
{
	for (int r = 0; r <= s->set.nCmds; r++) {
		int rx, ry, rw, rh;
		if (ui_cmd_row_rect(s, r, &rx, &ry, &rw, &rh) && x >= rx && x < rx + rw && y >= ry && y < ry + rh) return r;
	}
	return -1;
}

void ui_help_button_rect(int *x, int *y, int *w, int *h)
{
	*w = 180;
	*h = 32;
	*x = (UI_BOT_W - *w) / 2;
	*y = 176;
}

void ui_set_saver(UiState *s, int on)
{
	if (s->mode != UI_MODE_CONNECTED) on = 0;
	if ((s->saver != 0) == (on != 0)) return;
	s->saver = on ? 1 : 0;
	s->selSlot = -1;
	s->touchOwner = -1;
	s->soft = on ? UI_SOFT_SAVER : 0;
	s->softLatch = 0;
	s->dropArmed = 0;
	s->pressSlot = -1;
	s->dragging = 0;
	memset(s->out, 0, sizeof(s->out));
	s->dirtyTop = s->dirtyBot = 1;
}

static int menu_hit(const UiState *s, int x, int cy)
{
	int hit = -1;
	for (int i = 0; i < s->menu.total; i++) {
		const UiMenuItem *it = &s->menu.items[i];
		if (it->kind == UI_MI_LABEL || it->kind == UI_MI_SPLASH) continue;
		if (x >= it->bx && x < (int)it->bx + it->bw && cy >= it->by && cy < (int)it->by + it->bh) hit = i;
	}
	return hit;
}

// Where across the item x is, 0..255. Sliders account for their 8px handle.
static int menu_fraction(const UiMenuItem *it, int x)
{
	int lo = it->bx, span = (int)it->bw - 1;
	if (it->kind == UI_MI_SLIDER) { lo += 4; span = (int)it->bw - 8; }
	if (span <= 0) return 0;
	int v = (x - lo) * 255 / span;
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

static void menu_touch(UiState *s, int down, int edge, int x, int y, UiAction *act)
{
	if (edge) {
		s->mtActive = 1;
		s->mtMode = 0;
		s->mtStartX = s->mtLastX = (int16_t)x;
		s->mtStartY = s->mtLastY = (int16_t)y;
		s->mtScrollStart = s->menuScroll;
		s->mtItem = (int16_t)menu_hit(s, x, y + s->menuScroll);
		s->mtSendMs = s->nowMs - UI_MENU_SLIDER_MS;
		s->mtSentVal = -1;
		if (s->mtItem >= 0) s->dirtyBot = 1;   // pressed look
		return;
	}
	if (!s->mtActive) return;
	const UiMenuItem *it = s->mtItem >= 0 ? &s->menu.items[s->mtItem] : NULL;
	int active = it && (it->flags & UI_MIF_ACTIVE);

	if (down) {
		s->mtLastX = (int16_t)x;
		s->mtLastY = (int16_t)y;
		int dx = x - s->mtStartX, dy = y - s->mtStartY;
		int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
		if (s->mtMode == 0) {
			if (active && it->kind == UI_MI_SLIDER && adx > UI_MENU_DRAG_PX && adx >= ady) {
				s->mtMode = 2;
			} else if (ady > UI_MENU_DRAG_PX) {
				s->mtMode = 1;
				s->dirtyBot = 1;   // pressed look off
			}
		}
		if (s->mtMode == 1) {
			int old = s->menuScroll;
			s->menuScroll = s->mtScrollStart - dy;
			menu_clamp_scroll(s);
			if (s->menuScroll != old) s->dirtyBot = 1;
		} else if (s->mtMode == 2) {
			int v = menu_fraction(it, x);
			if (s->sliderIdx != s->mtItem || s->sliderVal != v) {
				s->sliderIdx = s->mtItem;
				s->sliderVal = (uint8_t)v;
				s->dirtyBot = 1;
			}
			if (v != s->mtSentVal && (uint32_t)(s->nowMs - s->mtSendMs) >= UI_MENU_SLIDER_MS) {
				act->type = UI_ACT_MENU_TAP;
				act->a = (uint8_t)s->mtItem;
				act->item = (uint16_t)s->mtItem;
				act->b = (uint8_t)v;
				act->layout = s->menu.layout;
				s->mtSendMs = s->nowMs;
				s->mtSentVal = (int16_t)v;
			}
		}
		return;
	}

	// released
	s->mtActive = 0;
	s->dirtyBot = 1;
	if (!active || s->mtMode == 1) return;
	if (it->kind == UI_MI_TEXTBOX) {
		if (s->mtMode == 0) {
			s->kbWanted = 1;
			s->kbItem = (uint16_t)s->mtItem;
			s->kbLayout = s->menu.layout;
		}
		return;
	}
	int v = s->mtMode == 2 ? s->sliderVal : menu_fraction(it, s->mtLastX);
	if (it->kind == UI_MI_SLIDER) {
		s->sliderIdx = s->mtItem;      // keep showing it until the PC confirms
		s->sliderVal = (uint8_t)v;
	}
	act->type = UI_ACT_MENU_TAP;
	act->a = (uint8_t)s->mtItem;
	act->item = (uint16_t)s->mtItem;
	act->b = (uint8_t)v;
	act->layout = s->menu.layout;
}

// The slot the Drop button acts on: the selected one, else the hotbar slot in
// the player's hand; -1 if there is nothing to drop.
static int drop_slot(const UiState *s)
{
	if (!inv_usable(s)) return -1;
	int slot = s->selSlot >= 0 ? s->selSlot : s->hotbarSel <= 8 ? s->hotbarSel : -1;
	if (slot < 0 || slot >= UI_SLOTS || s->inv[slot].id == 0) return -1;
	return slot;
}

// A tap on an inventory slot (stylus lifted where it went down).
static void slot_tap(UiState *s, int slot, UiAction *act)
{
	if (s->selSlot < 0) {
		if (s->inv[slot].id != 0) {
			s->selSlot = (int8_t)slot;
		} else if (slot <= 8) {
			act->type = UI_ACT_SELECT;
			act->a = (uint8_t)slot;
		}
	} else if (s->selSlot == slot) {
		s->selSlot = -1;
		if (slot <= 8) {
			act->type = UI_ACT_SELECT;
			act->a = (uint8_t)slot;
		}
	} else {
		act->type = UI_ACT_SWAP;
		act->a = (uint8_t)s->selSlot;
		act->b = (uint8_t)slot;
		s->selSlot = -1;
	}
	s->dirtyBot = 1;
}

static void drag_cancel(UiState *s)
{
	if (s->dragging) s->dirtyBot = 1;
	s->pressSlot = -1;
	s->dragging = 0;
}

static int in_world(const UiState *s)
{
	return s->mode == UI_MODE_CONNECTED && s->haveState && (s->flags & UI_FLAG_IN_WORLD);
}

int ui_top_shows_inventory(const UiState *s)
{
	return in_world(s) && s->set.top == UI_SCR_INV && !ui_recipes_active(s);
}

int ui_bottom_shows_map(const UiState *s)
{
	return in_world(s) && s->set.bottom == UI_SCR_MAP && !s->menuOpen && !s->ctOpen;
}

int ui_screen_dark(const UiState *s, int top)
{
	if (!in_world(s)) return 0;
	if (top) return s->set.top == UI_SCR_OFF && !ui_recipes_active(s);   // the recipe browser lights it
	return s->set.bottom == UI_SCR_OFF && !s->menuOpen && !s->ctOpen && !s->cmdOpen;
}

// The bottom-screen map: UI_PANEL_H tall above the button bar, the player in
// the middle (2 px per block north up, or turned and zoomed like Xaero's Minimap).
#define BMAP_H UI_PANEL_H

static void bmap_to_block(const UiState *s, int sx, int sy, int32_t *bx, int32_t *bz)
{
	if (!(s->mapFlags & UI_MAP_ROTATE) && s->mapZoom8 == UI_MAP_ZOOM_DEF) {
		int32_t ppx = FLOOR_SHR(s->px16, 3), ppz = FLOOR_SHR(s->pz16, 3);
		int32_t wx = ppx - UI_BOT_W / 2 + sx, wz = ppz - BMAP_H / 2 + sy;
		*bx = FLOOR_SHR(wx, 1);
		*bz = FLOOR_SHR(wz, 1);
		return;
	}
	// The inverse of draw_map's view: screen offset -> blocks.
	float a = (s->mapFlags & UI_MAP_ROTATE) ? (float)s->yaw * (2.f * PI_F / 256.f) : 0.f;
	float ca = cosf(a), sa = sinf(a), bpp = 8.f / (float)s->mapZoom8;
	float dx = (float)sx + 0.5f - (float)(UI_BOT_W / 2), dy = (float)sy + 0.5f - (float)(BMAP_H / 2);
	*bx = (int32_t)floorf((float)s->px16 / 16.f + (dx * ca - dy * sa) * bpp);
	*bz = (int32_t)floorf((float)s->pz16 / 16.f + (dx * sa + dy * ca) * bpp);
}

static int can_make_waypoint(const UiState *s)
{
	return s->pcVersion >= 4 && (s->set.flags & UI_SET_WAYPOINTS);
}

// Container mode gestures (all act on the container's own slots):
//   tap a slot                 = quick move (shift-click)
//   drag a slot onto another   = move the stack there
//   drag a slot onto "Throw"   = throw it
//   bulk buttons, search       = act on touch-down
// A touch outside every slot on a panel taller than the screen scrolls it.
static void ct_touch(UiState *s, int down, int edge, int x, int y, UiAction *act)
{
	if (edge) {
		s->ctPress = -1;
		s->ctDragging = 0;
		int b = ct_button_at(s, x, y);
		if (b >= 0) {
			s->ctBtn = (int8_t)b;
			act->type = UI_ACT_CONTAINER;
			act->a = (uint8_t)(UI_CT_OP_TAKE_ALL + b);
			act->layout = s->ct.layout;
			s->dirtyBot = 1;
			return;
		}
		if (ct_on_search(s, x, y)) {
			s->rcSearchPress = 1;
			s->rcSearchWanted = 1;          // main.c opens the keyboard
			s->dirtyBot = 1;
			return;
		}
		int slot = ct_slot_at(s, x, y);
		s->pressX = s->dragX = (int16_t)x;
		s->pressY = s->dragY = (int16_t)y;
		if (slot >= 0) {
			s->ctPress = (int16_t)slot;
			s->dirtyBot = 1;
		} else if (ct_max_scroll(s) > 0) {
			s->ctDragging = 2;
			s->mtStartY = (int16_t)y;
			s->mtScrollStart = s->ctScroll;
		}
		return;
	}
	if (down) {
		if (s->ctPress >= 0) {
			if (!s->ctDragging && s->ct.slots[s->ctPress].id != 0
				&& (abs(x - s->pressX) > UI_INV_DRAG_PX || abs(y - s->pressY) > UI_INV_DRAG_PX)) {
				s->ctDragging = 1;
				s->dirtyBot = 1;
			}
			if (x != s->dragX || y != s->dragY) {
				s->dragX = (int16_t)x;
				s->dragY = (int16_t)y;
				if (s->ctDragging) s->dirtyBot = 1;
			}
		} else if (s->ctDragging == 2) {
			int v = (int)s->mtScrollStart - (y - s->mtStartY), max = ct_max_scroll(s);
			if (v < 0) v = 0;
			if (v > max) v = max;
			if (v != s->ctScroll) {
				s->ctScroll = (int16_t)v;
				s->dirtyBot = 1;
			}
		}
		return;
	}

	// released (x, y are not meaningful: use the last position)
	if (s->ctBtn >= 0 || s->rcSearchPress) {
		s->ctBtn = -1;
		s->rcSearchPress = 0;
		s->dirtyBot = 1;
	}
	int src = s->ctPress, drag = s->ctDragging == 1;
	s->ctPress = -1;
	s->ctDragging = 0;
	if (src < 0 || src >= s->ct.total) return;
	s->dirtyBot = 1;
	if (s->ct.slots[src].id == 0) return;   // empty, or the item left while it was carried
	act->layout = s->ct.layout;
	act->s1 = (uint16_t)src;
	int target = drag ? ct_slot_at(s, s->dragX, s->dragY) : src;
	if (target == src) {
		act->type = UI_ACT_CONTAINER;
		act->a = UI_CT_OP_QUICK;
	} else if (target >= 0) {
		act->type = UI_ACT_CONTAINER;
		act->a = UI_CT_OP_MOVE;
		act->s2 = (uint16_t)target;
	} else if (ct_on_throw(s, s->dragX, s->dragY)) {
		act->type = UI_ACT_CONTAINER;
		act->a = UI_CT_OP_THROW;
	}
}

// The quick-command list: a row acts when the stylus lifts; a touch outside
// the rows closes the list.
static void cmd_touch(UiState *s, int down, int edge, int x, int y)
{
	if (edge) {
		int r = cmd_row_at(s, x, y);
		if (r >= 0) {
			s->cmdPress = (int8_t)r;
		} else {
			s->cmdOpen = 0;
			s->touchDead = 1;
		}
		s->dirtyBot = 1;
		return;
	}
	if (down || s->cmdPress < 0) return;
	int r = s->cmdPress;
	s->cmdPress = -1;
	s->cmdOpen = 0;
	s->dirtyBot = 1;
	if (r == 0) s->chatWanted = 1;
	else s->cmdWanted = (int8_t)(r - 1);
}

static void touch_reset_modes(UiState *s)
{
	if (s->ctPress >= 0 || s->ctDragging || s->ctBtn >= 0 || s->rcSearchPress || s->mapPress || s->cmdPress >= 0) s->dirtyBot = 1;
	s->ctPress = -1;
	s->ctDragging = 0;
	s->ctBtn = -1;
	s->rcSearchPress = 0;
	s->mapPress = 0;
	s->cmdPress = -1;
}

void ui_touch(UiState *s, int down, int x, int y, UiAction *act)
{
	memset(act, 0, sizeof(*act));
	act->type = UI_ACT_NONE;

	int edge = down && !s->touchWas;
	s->touchWas = (uint8_t)(down ? 1 : 0);

	if (s->mode != UI_MODE_CONNECTED) {
		s->touchOwner = -1;
		s->touchDead = 0;
		s->mtActive = 0;
		s->soft = 0;
		s->softLatch = 0;
		drag_cancel(s);
		touch_reset_modes(s);
		return;
	}

	// A touch that was consumed (left battery saver, a menu opened or closed
	// under it, the keyboard just closed) is ignored until the stylus lifts.
	if (edge && s->saver) {
		ui_set_saver(s, 0);
		s->touchDead = 1;
	}
	if (s->touchDead || s->saver) {
		if (!down) s->touchDead = 0;
		s->touchOwner = -1;
		s->mtActive = 0;
		s->dropArmed = 0;
		s->softLatch &= (uint8_t)~UI_SOFT_DROP;
		drag_cancel(s);
		touch_reset_modes(s);
		uint8_t soft = s->saver ? UI_SOFT_SAVER : 0;
		if (soft != s->soft) { s->soft = soft; s->dirtyBot = 1; }
		return;
	}

	if (s->menuOpen || s->ctOpen) {
		s->touchOwner = -1;
		s->dropArmed = 0;
		s->softLatch &= (uint8_t)~UI_SOFT_DROP;
		drag_cancel(s);
		s->mapPress = 0;
		s->cmdPress = -1;
		if (s->soft) { s->soft = 0; s->dirtyBot = 1; }
		if (s->menuOpen) menu_touch(s, down, edge, x, y, act);
		else ct_touch(s, down, edge, x, y, act);
		return;
	}

	if (s->cmdOpen) {
		s->touchOwner = -1;
		s->dropArmed = 0;
		drag_cancel(s);
		s->mapPress = 0;
		if (s->soft & ~UI_SOFT_SAVER) { s->soft = 0; s->dirtyBot = 1; }
		cmd_touch(s, down, edge, x, y);
		return;
	}

	int showMap = ui_bottom_shows_map(s);

	// Inventory gestures act when the stylus lifts, never before:
	//   lifted where it went down          = tap (select / swap with the selected / hotbar)
	//   dragged onto another slot          = swap the two
	//   dragged onto the Drop button       = drop the stack
	//   dragged anywhere else              = just select the item
	// With the map on the bottom screen, holding still on it makes a waypoint.
	if (!inv_usable(s) || showMap) drag_cancel(s);
	if (!showMap && s->mapPress) { s->mapPress = 0; s->dirtyBot = 1; }
	if (down && edge) {
		s->touchOwner = -1;
		drag_cancel(s);
		int b = ui_button_at(s, x, y);
		if (b >= 0) {
			s->touchOwner = (int8_t)b;
			if (b == UI_BTN_DROP) {
				// one item now; the PC keeps dropping while the button stays held
				// (soft bit4 below). The slot stays selected for the next tap.
				int slot = drop_slot(s);
				if (slot >= 0) {
					act->type = UI_ACT_DROP;
					act->a = (uint8_t)slot;
					act->b = 1;
					s->dropArmed = 1;
				}
			} else if (b == UI_BTN_CHAT) {
				if (s->set.nCmds > 0) s->cmdOpen = 1;   // the list offers "Type a message" too
				else s->chatWanted = 1;                 // main.c opens the system keyboard
			} else if (b == UI_BTN_SAVER) {
				ui_set_saver(s, 1);
			}
			s->dirtyBot = 1;
		} else if (showMap) {
			if (y < BMAP_H && can_make_waypoint(s)) {
				s->mapPress = 1;
				s->mapPressX = (int16_t)x;
				s->mapPressY = (int16_t)y;
				s->mapPressAt = s->nowMs;
				s->dirtyBot = 1;
			}
		} else if (inv_usable(s)) {
			int slot = ui_slot_at(s, x, y);
			if (slot >= 0) {
				s->pressSlot = (int8_t)slot;
				s->pressX = s->dragX = (int16_t)x;
				s->pressY = s->dragY = (int16_t)y;
			}
		}
	} else if (down) {
		if (s->mapPress) {
			if (abs(x - s->mapPressX) > UI_INV_DRAG_PX || abs(y - s->mapPressY) > UI_INV_DRAG_PX) {
				s->mapPress = 0;
			} else if ((uint32_t)(s->nowMs - s->mapPressAt) >= UI_WP_HOLD_MS) {
				bmap_to_block(s, s->mapPressX, s->mapPressY, &s->wpX, &s->wpZ);
				s->wpWanted = 1;               // main.c asks for a name
				s->mapPress = 0;
				s->touchDead = 1;
			}
			s->dirtyBot = 1;                   // the hold ring grows
		}
		if (s->pressSlot >= 0) {
			if (!s->dragging && s->inv[s->pressSlot].id != 0
				&& (abs(x - s->pressX) > UI_INV_DRAG_PX || abs(y - s->pressY) > UI_INV_DRAG_PX)) {
				s->dragging = 1;
				s->dirtyBot = 1;
			}
			if (x != s->dragX || y != s->dragY) {
				s->dragX = (int16_t)x;
				s->dragY = (int16_t)y;
				if (s->dragging) s->dirtyBot = 1;   // the carried icon moved by a pixel or more
			}
		}
	} else {
		s->touchOwner = -1;
		if (s->mapPress) { s->mapPress = 0; s->dirtyBot = 1; }
		if (s->pressSlot >= 0) {
			int src = s->pressSlot, wasDrag = s->dragging;
			s->pressSlot = -1;
			s->dragging = 0;
			if (!wasDrag) {
				slot_tap(s, src, act);
			} else {
				int target = ui_slot_at(s, s->dragX, s->dragY);
				s->dirtyBot = 1;
				if (s->inv[src].id == 0) {
					// the item left the slot while it was being carried: nothing to do
				} else if (target == src) {
					slot_tap(s, src, act);          // wobbled and came back: a tap after all
				} else if (target >= 0) {
					act->type = UI_ACT_SWAP;
					act->a = (uint8_t)src;
					act->b = (uint8_t)target;
					s->selSlot = -1;
				} else if (ui_button_at(s, s->dragX, s->dragY) == UI_BTN_DROP) {
					act->type = UI_ACT_DROP;        // the whole stack
					act->a = (uint8_t)src;
					act->b = 0;
					s->selSlot = -1;
				} else {
					s->selSlot = (int8_t)src;
				}
			}
		}
	}

	// Momentary soft buttons: held while the stylus that went down on the
	// button stays on (or very near) it.
	uint8_t soft = s->saver ? UI_SOFT_SAVER : 0;
	if (down && !s->saver) {
		if (s->touchOwner == UI_BTN_PICK && in_button(s, UI_BTN_PICK, x, y, 6)) soft |= UI_SOFT_PICK;
		if (s->touchOwner == UI_BTN_SWAP && in_button(s, UI_BTN_SWAP, x, y, 6)) soft |= UI_SOFT_SWAP;
		// Drop: only for the press that sent its action, and over once it slides off
		if (s->dropArmed && s->touchOwner == UI_BTN_DROP && in_button(s, UI_BTN_DROP, x, y, 6)) soft |= UI_SOFT_DROP;
		else s->dropArmed = 0;
	} else {
		s->dropArmed = 0;
	}
	if (soft != s->soft) {
		// a new press of Perspective / Swap hands: keep reporting it for a while
		uint8_t rising = (uint8_t)(soft & ~s->soft & (UI_SOFT_PICK | UI_SOFT_SWAP | UI_SOFT_DROP));
		if (rising) {
			s->softLatch |= rising;
			s->softLatchAt = s->nowMs;
			s->softLatchSends = 0;
		}
		s->soft = soft;
		s->dirtyBot = 1;
	}
}

// =============================================================================
// Shared drawing helpers
// =============================================================================
// Arrow marker (tip, right barb, notch, left barb), rotated clockwise by ang
// radians from "up", centred on (cx, cy). size = distance centre -> tip.
static void draw_arrow(Surf *sf, int cx, int cy, float ang, int size, uint32_t fill, uint32_t outline)
{
	enum { M = 32, C = 16 };
	static const float shape[4][2] = {{0.f, -1.f}, {0.72f, 0.86f}, {0.f, 0.43f}, {-0.72f, 0.86f}};
	uint8_t mask[M][M];
	float pt[4][2];
	float sn = sinf(ang), cs = cosf(ang);
	if (size > 12) size = 12;
	for (int i = 0; i < 4; i++) {
		float x = shape[i][0] * (float)size, y = shape[i][1] * (float)size;
		pt[i][0] = x * cs - y * sn;
		pt[i][1] = x * sn + y * cs;
	}
	memset(mask, 0, sizeof(mask));
	// only the box the arrow can reach (+1 for the outline) is scanned
	int lo = C - size - 2, hi = C + size + 2;
	// two triangles: (tip, right, notch) and (tip, notch, left)
	static const int tri[2][3] = {{0, 1, 2}, {0, 2, 3}};
	for (int t = 0; t < 2; t++) {
		const float *a = pt[tri[t][0]], *b = pt[tri[t][1]], *c = pt[tri[t][2]];
		for (int my = lo + 1; my < hi; my++) {
			for (int mx = lo + 1; mx < hi; mx++) {
				float px = (float)(mx - C), py = (float)(my - C);
				float d0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
				float d1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
				float d2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
				const float e = 0.35f; // slightly fat so thin tips survive
				if ((d0 >= -e && d1 >= -e && d2 >= -e) || (d0 <= e && d1 <= e && d2 <= e)) mask[my][mx] = 1;
			}
		}
	}
	for (int my = lo; my <= hi; my++) {
		for (int mx = lo; mx <= hi; mx++) {
			if (mask[my][mx]) {
				px_set(sf, cx + mx - C, cy + my - C, fill);
			} else if (mask[my - 1][mx] || mask[my + 1][mx] || mask[my][mx - 1] || mask[my][mx + 1]
				|| mask[my - 1][mx - 1] || mask[my - 1][mx + 1] || mask[my + 1][mx - 1] || mask[my + 1][mx + 1]) {
				px_set(sf, cx + mx - C, cy + my - C, outline);
			}
		}
	}
}

static uint32_t name_colour(const char *name)
{
	uint32_t h = 2166136261u;
	for (; *name; name++) h = (h ^ (uint8_t)*name) * 16777619u;
	return hsv((int)(h % 360u), 200, 255);
}

// 9x9 HUD icons. K = outline; other letters are fill colours.
static const char *const heartBmp[9] = {
	".KKK.KKK.",
	"KrrrKrrrK",
	"KrwrrrrrK",
	"KrrrrrrdK",
	".KrrrrdK.",
	"..KrrdK..",
	"...KdK...",
	"....K....",
	".........",
};
static const char *const foodBmp[9] = {
	"....KKK..",
	"..KKlbbK.",
	".KblbbbbK",
	".KlbbbbbK",
	".KbbbbbdK",
	"KKKbbddK.",
	"KwwKKKK..",
	"KwwK.....",
	".KK......",
};

static uint32_t hud_colour(char ch)
{
	switch (ch) {
	case 'r': return RGB(0xFF, 0x13, 0x13);
	case 'd': return RGB(0xBB, 0x0A, 0x0A);
	case 'w': return RGB(0xFF, 0xD0, 0xD0);
	case 'b': return RGB(0xB4, 0x68, 0x33);
	case 'l': return RGB(0xDD, 0x96, 0x58);
	default:  return BLACK;
	}
}

// level: 2 = full, 1 = half, 0 = empty. For hearts the left half is the
// filled one, for food the right half (as in vanilla).
static void draw_hud_icon(Surf *sf, const char *const *bmp, int x, int y, int level, int isFood)
{
	for (int r = 0; r < 9; r++) {
		for (int c = 0; c < 9; c++) {
			char ch = bmp[r][c];
			if (ch == '.') continue;
			uint32_t col;
			if (ch == 'K') {
				col = BLACK;
			} else {
				int lit = level == 2 || (level == 1 && (isFood ? c >= 5 : c <= 4));
				if (isFood && (ch == 'w')) col = lit ? RGB(0xF0, 0xE8, 0xD8) : RGB(0x30, 0x30, 0x30);
				else if (isFood && ch == 'd') col = lit ? RGB(0x8A, 0x4A, 0x20) : RGB(0x30, 0x30, 0x30);
				else col = lit ? hud_colour(ch) : RGB(0x30, 0x30, 0x30);
			}
			px_set(sf, x + c, y + r, col);
		}
	}
}

// One heart or drumstick: the pack's sprites (container, then full or half
// on top) when it has them, else the built-in bitmaps.
static void draw_hud(Surf *sf, const UiState *s, int isFood, int x, int y, int level)
{
	int bg = isFood ? UI_SK_FOOD_BG : UI_SK_HEART_BG;
	int full = isFood ? UI_SK_FOOD_FULL : UI_SK_HEART_FULL, half = isFood ? UI_SK_FOOD_HALF : UI_SK_HEART_HALF;
	if (skin_has(s, bg) && skin_has(s, full) && skin_has(s, half)) {
		nine_slice(sf, s, bg, x, y, 9, 9, 1, SKIN_TEST);
		if (level) nine_slice(sf, s, level == 2 ? full : half, x, y, 9, 9, 1, SKIN_TEST);
	} else {
		draw_hud_icon(sf, isFood ? foodBmp : heartBmp, x, y, level, isFood);
	}
}

// Minecraft-style button. state: 0 normal, 1 pressed/active, 2 disabled.
static void draw_button(Surf *sf, const UiState *s, int x, int y, int w, int h, const char *label, int state)
{
	uint32_t face = RGB(0x6F, 0x6F, 0x6F), light = RGB(0xAA, 0xAA, 0xAA), dark = RGB(0x56, 0x56, 0x56), txt = WHITE;
	if (state == 1) {
		face = RGB(0x7E, 0x88, 0xBF); light = RGB(0xBE, 0xC7, 0xFF); dark = RGB(0x5C, 0x66, 0x9D); txt = RGB(0xFF, 0xFF, 0xA0);
	} else if (state == 2) {
		face = RGB(0x2C, 0x2C, 0x2C); light = RGB(0x3C, 0x3C, 0x3C); dark = RGB(0x20, 0x20, 0x20); txt = RGB(0xA0, 0xA0, 0xA0);
	}
	int cell = state == 2 ? UI_SK_BUTTON_OFF : state == 1 ? UI_SK_BUTTON_HI : UI_SK_BUTTON;
	if (skin_has(s, cell)) {
		nine_slice(sf, s, cell, x, y, w, h, 1, SKIN_TEST);
	} else {
	fill_rect(sf, x, y, w, h, BLACK);
	fill_rect(sf, x + 1, y + 1, w - 2, h - 2, face);
	fill_rect(sf, x + 1, y + 1, w - 2, 1, light);
	fill_rect(sf, x + 1, y + 1, 1, h - 3, light);
	fill_rect(sf, x + 1, y + h - 3, w - 2, 2, dark);
	fill_rect(sf, x + w - 2, y + 2, 1, h - 3, dark);
	}
	text_center(sf, s, x + w / 2, y + (h - 8) / 2, label, txt, 1, 1);
}

// =============================================================================
// Menu drawing (shared by the bottom canvas and the top overview)
// =============================================================================
// Minecraft button body. state: 0 normal, 1 pressed, 2 inactive / slider track.
static void menu_box(Surf *sf, int x, int y, int w, int h, int state, uint32_t outline)
{
	static const uint8_t faces[3][2] = {{0x80, 0x60}, {0, 0}, {0x30, 0x24}};
	uint32_t light = RGB(0xAA, 0xAA, 0xAA), dark = RGB(0x50, 0x50, 0x50);
	if (state == 1) { light = RGB(0xBE, 0xC7, 0xFF); dark = RGB(0x5C, 0x66, 0x9D); }
	if (state == 2) { light = RGB(0x3C, 0x3C, 0x3C); dark = RGB(0x1C, 0x1C, 0x1C); }
	fill_rect(sf, x, y, w, h, outline);
	// vertical gradient face, only the rows that can be visible
	int r0 = y + 1, r1 = y + h - 1;
	if (r0 < sf->cy0) r0 = sf->cy0;
	if (r1 > sf->cy1) r1 = sf->cy1;
	for (int r = r0; r < r1; r++) {
		int t = (r - y) * 255 / (h > 1 ? h - 1 : 1);
		uint32_t c;
		if (state == 1) c = RGB(0x8C - 0x22 * t / 255, 0x96 - 0x22 * t / 255, 0xCC - 0x22 * t / 255);
		else { int g = faces[state][0] + (faces[state][1] - faces[state][0]) * t / 255; c = RGB(g, g, g); }
		fill_rect(sf, x + 1, r, w - 2, 1, c);
	}
	if (w >= 5 && h >= 5) {
		int db = h >= 12 ? 2 : 1;
		fill_rect(sf, x + 1, y + 1, w - 2, 1, light);
		fill_rect(sf, x + 1, y + 1, 1, h - 2 - db, light);
		fill_rect(sf, x + 1, y + h - 1 - db, w - 2, db, dark);
		fill_rect(sf, x + w - 2, y + 2, 1, h - 3, dark);
	}
}

// Button body from the skin when the pack has one, else the built-in look.
// state: 0 normal, 1 pressed, 2 inactive.
static void button_body(Surf *sf, const UiState *s, int x, int y, int w, int h, int state, int focused)
{
	int cell = state == 2 ? UI_SK_BUTTON_OFF : (state == 1 || focused) ? UI_SK_BUTTON_HI : UI_SK_BUTTON;
	if (skin_has(s, cell)) nine_slice(sf, s, cell, x, y, w, h, h >= 32 ? 2 : 1, SKIN_TEST);
	else menu_box(sf, x, y, w, h, state, focused ? WHITE : BLACK);
}

// One or two lines of text inside (x, y, w, h), clipped to it. align: 0 = centred
// (left-aligned instead when too wide), 1 = left.
static void menu_text(Surf *sf, const UiState *s, int x, int y, int w, int h, const char *l1, const char *l2,
	uint32_t c1, uint32_t c2, int align)
{
	Surf saved = *sf;
	set_clip(sf, x, y, x + w, y + h);
	int two = l2 && h >= 19;
	int y1 = two ? y + h / 2 - 9 : y + (h - 8) / 2;
	for (int line = 0; line < (two ? 2 : 1); line++) {
		const char *t = line ? l2 : l1;
		int tw = ui_text_width(s, t, 1);
		int tx = (align == 0 && tw <= w) ? x + (w - tw) / 2 : x;
		text(sf, s, tx, line ? y1 + 10 : y1, t, line ? c2 : c1, 1, 1);
	}
	*sf = saved;
}

static void draw_menu_item(Surf *sf, const UiState *s, const UiMenuItem *it, int x, int y, int w, int h,
	int value, int pressed, int withText)
{
	if (w <= 0 || h <= 0 || x >= sf->cx1 || y >= sf->cy1 || x + w <= sf->cx0 || y + h <= sf->cy0) return;
	int active = it->flags & UI_MIF_ACTIVE, focused = it->flags & UI_MIF_FOCUSED, selected = it->flags & UI_MIF_SELECTED;
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0);

	char l1[UI_MENU_LABEL + 1];
	const char *l2 = NULL;
	strcpy(l1, it->label);
	char *nl = strchr(l1, '\n');
	if (nl) { *nl = 0; l2 = nl + 1; }

	switch (it->kind) {
	case UI_MI_BUTTON:
		button_body(sf, s, x, y, w, h, active ? (pressed ? 1 : 0) : 2, focused);
		if (withText)
			menu_text(sf, s, x + 3, y + 1, w - 6, h - 2, l1, NULL, !active ? grey : pressed ? RGB(0xFF, 0xFF, 0xA0) : WHITE, grey, 0);
		break;
	case UI_MI_SLIDER: {
		int sc = h >= 32 ? 2 : 1;
		int hw = w >= 16 * sc ? 8 * sc : w / 2;
		int hcell = (pressed || focused) ? UI_SK_HANDLE_HI : UI_SK_HANDLE;
		if (skin_has(s, UI_SK_TRACK)) nine_slice(sf, s, UI_SK_TRACK, x, y, w, h, sc, SKIN_TEST);
		else menu_box(sf, x, y, w, h, 2, focused ? WHITE : BLACK);
		if (hw > 0) {
			int hx = x + value * (w - hw) / 255;
			if (active && skin_has(s, hcell)) nine_slice(sf, s, hcell, hx, y, hw, h, sc, SKIN_TEST);
			else menu_box(sf, hx, y, hw, h, active ? (pressed ? 1 : 0) : 2, BLACK);
		}
		if (withText) menu_text(sf, s, x + 3, y + 1, w - 6, h - 2, l1, NULL, active ? WHITE : grey, grey, 0);
		break;
	}
	case UI_MI_TEXTBOX: {
		int dots = w >= 48 ? 14 : 0;
		int tcell = (focused || pressed) ? UI_SK_TEXTBOX_HI : UI_SK_TEXTBOX;
		if (skin_has(s, tcell)) {
			nine_slice(sf, s, tcell, x, y, w, h, 1, SKIN_TEST);
		} else {
			fill_rect(sf, x, y, w, h, BLACK);
			frame_rect(sf, x, y, w, h, 1, focused || pressed ? WHITE : grey);
		}
		if (withText) {
			menu_text(sf, s, x + 4, y + 1, w - 8 - dots, h - 2, l1, NULL, active ? RGB(0xE0, 0xE0, 0xE0) : RGB(0x70, 0x70, 0x70), grey, 1);
			if (dots) menu_text(sf, s, x + w - 4 - 10, y + 1, 10, h - 2, "...", NULL, RGB(0x80, 0x80, 0x80), grey, 1);
		}
		break;
	}
	case UI_MI_LISTROW:
		if (selected) fill_rect(sf, x, y, w, h, BLACK);
		else if (skin_has(s, UI_SK_LIST_BG)) nine_slice(sf, s, UI_SK_LIST_BG, x, y, w, h, 2, SKIN_BLEND);
		else blend_rect(sf, x, y, w, h, BLACK, 128);
		if (pressed) blend_rect(sf, x, y, w, h, WHITE, 40);
		if (selected || focused) frame_rect(sf, x, y, w, h, 1, selected && !focused ? RGB(0xC0, 0xC0, 0xC0) : WHITE);
		if (withText) menu_text(sf, s, x + 5, y + 1, w - 10, h - 2, l1, l2, active ? WHITE : grey, RGB(0x80, 0x80, 0x80), 1);
		break;
	default: // label
		if (withText) menu_text(sf, s, x, y, w, h, l1, l2, WHITE, grey, 0);
		break;
	}
}

static void draw_menu_bottom(Surf *sf, const UiState *s)
{
	const UiMenu *m = &s->menu;
	for (int i = 0; i < m->total; i++) {
		const UiMenuItem *it = &m->items[i];
		int y = (int)it->by - s->menuScroll;
		if (it->kind == UI_MI_SPLASH) continue;
		if (y >= UI_BOT_H || y + (int)it->bh <= 0) continue;
		int value = i == s->sliderIdx ? s->sliderVal : it->value;
		int pressed = s->mtActive && s->mtMode != 1 && s->mtItem == i && (it->flags & UI_MIF_ACTIVE);
		draw_menu_item(sf, s, it, it->bx, y, it->bw, it->bh, value, pressed, it->bh >= 9);
	}
	if (m->canvasH > UI_BOT_H) {
		int th = UI_BOT_H * UI_BOT_H / m->canvasH;
		if (th < 16) th = 16;
		int ty = s->menuScroll * (UI_BOT_H - th) / (m->canvasH - UI_BOT_H);
		fill_rect(sf, UI_BOT_W - 4, 0, 4, UI_BOT_H, BLACK);
		fill_rect(sf, UI_BOT_W - 4, ty, 4, th, RGB(0x80, 0x80, 0x80));
		fill_rect(sf, UI_BOT_W - 4, ty, 3, th - 1, RGB(0xC0, 0xC0, 0xC0));
	}
}

// Overview of the real menu for the top screen: every item at its PC position,
// scaled to fit. In stereo each layer is simply shifted sideways: n pixels in
// front of the screen = +n in the left eye, -n in the right eye.
static void draw_menu_top(Surf *sf, const UiState *s, int eye, float strength)
{
	const UiMenu *m = &s->menu;
	const int dir = eye < 0 ? 1 : eye > 0 ? -1 : 0;
	static const float depth[3] = {-1.f, 2.f, 4.f};   // rows+labels, widgets, focused
	#define LAYER_SHIFT(n) (dir * (int)((n) * strength + ((n) >= 0.f ? 0.5f : -0.5f)))

	draw_dirt(sf, s, 0, 0, sf->w, sf->h, LAYER_SHIFT(-4.f));

	if (m->guiW > 0 && m->guiH > 0) {
		// uniform scale (16.16): fit, but only 1x or 2x when it would enlarge
		int64_t sc = (int64_t)UI_TOP_W * 65536 / m->guiW, scy = (int64_t)UI_TOP_H * 65536 / m->guiH;
		if (scy < sc) sc = scy;
		if (sc >= 2 * 65536) sc = 2 * 65536;
		else if (sc >= 65536) sc = 65536;
		int ox = (UI_TOP_W - (int)((m->guiW * sc) >> 16)) / 2, oy = (UI_TOP_H - (int)((m->guiH * sc) >> 16)) / 2;

		for (int pass = 0; pass < 3; pass++) {
			for (int i = 0; i < m->total; i++) {
				const UiMenuItem *it = &m->items[i];
				if ((it->flags & UI_MIF_HIDDEN) || it->kind == UI_MI_SPLASH) continue;
				int cls = (it->flags & UI_MIF_FOCUSED) ? 2 : (it->kind == UI_MI_LABEL || it->kind == UI_MI_LISTROW) ? 0 : 1;
				if (cls != pass) continue;
				// floor() of the scaled edges (>> on int64 of a possibly negative value)
				int64_t ax = (int64_t)it->tx * sc, ay = (int64_t)it->ty * sc;
				int64_t bx = ((int64_t)it->tx + it->tw) * sc, by = ((int64_t)it->ty + it->th) * sc;
				int x0 = ox + (int)(ax >= 0 ? ax >> 16 : -((-ax + 65535) >> 16));
				int y0 = oy + (int)(ay >= 0 ? ay >> 16 : -((-ay + 65535) >> 16));
				int x1 = ox + (int)(bx >= 0 ? bx >> 16 : -((-bx + 65535) >> 16));
				int y1 = oy + (int)(by >= 0 ? by >> 16 : -((-by + 65535) >> 16));
				int w = x1 - x0, h = y1 - y0;
				if (w < 1 || h < 1) continue;
				x0 += LAYER_SHIFT(depth[cls]);
				if (it->kind != UI_MI_LABEL) blend_rect(sf, x0 + 2, y0 + 2, w, h, BLACK, 120);   // drop shadow
				draw_menu_item(sf, s, it, x0, y0, w, h, it->value, 0, h >= 9);
			}
		}
	}

	if (m->title[0]) {
		int scale = ui_text_width(s, m->title, 2) <= 380 ? 2 : 1;
		text_center(sf, s, UI_TOP_W / 2 + LAYER_SHIFT(5.f), 8, m->title, WHITE, 1, scale);
	}
	#undef LAYER_SHIFT
}

// =============================================================================
// Pairing symbols and the chooser
// =============================================================================
// Saturated, far apart in hue and in brightness; every shape gets a dark
// outline so it reads on light and dark backgrounds alike.
static const uint32_t pairColours[4] = {
	RGB(224, 48, 48),    // 0 red
	RGB(48, 192, 64),    // 1 green
	RGB(48, 112, 240),   // 2 blue
	RGB(248, 216, 32),   // 3 yellow
};
#define PAIR_OUTLINE RGB(24, 24, 24)
#define PAIR_UNKNOWN RGB(128, 128, 128)

// Is (fx, fy) (in -1..1 across the symbol) inside `shape` shrunk by `inset`?
static int shape_inside(int shape, float fx, float fy, float inset)
{
	if (shape == 0) {                                 // circle
		float k = 1.f - inset;
		return fx * fx + fy * fy <= k * k;
	}
	if (shape == 1) {                                 // square, a little smaller than the circle's box
		float k = 0.88f - inset;
		return fx >= -k && fx <= k && fy >= -k && fy <= k;
	}
	// triangle: apex (0, -1), base y = 0.75 from x = -1 to 1; shrunk about its
	// centre (0, 1/6), which is 0.58 away from all three sides
	float k = 1.f - inset / 0.58f, c = 1.f / 6.f;
	if (k <= 0.f) return 0;
	float ux = fx / k, uy = (fy - c) / k + c;
	float half = (uy + 1.f) / 1.75f;
	return uy >= -1.f && uy <= 0.75f && ux >= -half && ux <= half;
}

static void draw_symbol(Surf *sf, const UiState *s, int cx, int cy, int size, int sym)
{
	if (size < 6) size = 6;
	int shape = sym >= 0 && sym < 12 ? sym / 4 : 1;
	uint32_t fill = sym >= 0 && sym < 12 ? pairColours[sym & 3] : PAIR_UNKNOWN;
	float half = (float)size * 0.5f;
	float line = (float)size / 10.f;                  // outline thickness in pixels
	if (line < 1.5f) line = 1.5f;
	float inset = line / half;
	int x0 = cx - size / 2, y0 = cy - size / 2;
	for (int py = 0; py < size; py++) {
		float fy = ((float)py + 0.5f - half) / half;
		for (int px = 0; px < size; px++) {
			float fx = ((float)px + 0.5f - half) / half;
			if (!shape_inside(shape, fx, fy, 0.f)) continue;
			px_set(sf, x0 + px, y0 + py, shape_inside(shape, fx, fy, inset) ? fill : PAIR_OUTLINE);
		}
	}
	if (sym < 0 || sym >= 12) {
		int scale = size >= 44 ? 3 : size >= 22 ? 2 : 1;
		text_center(sf, s, cx + 1, cy - 4 * scale, "?", WHITE, 1, scale);
	}
}

void ui_draw_symbol(const UiState *s, uint8_t *rgb, int w, int h, int cx, int cy, int size, int sym)
{
	Surf surf = surf_make(rgb, w, h);
	draw_symbol(&surf, s, cx, cy, size, sym);
}

static void draw_chooser_bottom(Surf *sf, const UiState *s)
{
	for (int row = 0; row < UI_MAX_CAND; row++) {
		int x, y, w, h, slot = ui_chooser_row(s, row, &x, &y, &w, &h);
		if (slot < 0) break;
		const UiCand *c = &s->cands[slot];
		button_body(sf, s, x, y, w, h, s->chooserPress == slot ? 1 : 0, s->chooserFocus == slot);

		int size = h - 12, step = size + size / 4;
		if (size > 48) size = 48;
		for (int k = 0; k < 3; k++)
			draw_symbol(sf, s, x + 14 + size / 2 + k * step, y + h / 2, size, c->code == UI_PAIR_NONE ? -1 : (c->code >> (4 * k)) & 15);

		char ip[20];
		const uint8_t *b = (const uint8_t *)&c->ip;
		snprintf(ip, sizeof(ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
		int tx = x + w - 10 - ui_text_width(s, ip, 1);
		if (c->legacy && h >= 30) {
			text(sf, s, x + w - 10 - ui_text_width(s, "PC script", 1), y + h / 2 - 10, "PC script", RGB(0xE0, 0xE0, 0xE0), 1, 1);
			text(sf, s, tx, y + h / 2 + 2, ip, WHITE, 1, 1);
		} else {
			text(sf, s, tx, y + h / 2 - 4, ip, WHITE, 1, 1);
		}
	}
}

static void draw_chooser_top(Surf *sf, const UiState *s, int eye, float strength)
{
	const int dir = eye < 0 ? 1 : eye > 0 ? -1 : 0;
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0);
	int cx = UI_TOP_W / 2;
	#define LAYER_SHIFT(n) (dir * (int)((n) * strength + ((n) >= 0.f ? 0.5f : -0.5f)))
	draw_dirt(sf, s, 0, 0, sf->w, sf->h, LAYER_SHIFT(-4.f));
	text_center(sf, s, cx + LAYER_SHIFT(5.f), 56, "More than one Minecraft found", WHITE, 1, 2);
	text_center(sf, s, cx + LAYER_SHIFT(2.f), 104, "Tap the symbols your game is showing", WHITE, 1, 1);
	text_center(sf, s, cx + LAYER_SHIFT(2.f), 122, "(each game shows its three symbols while this screen is open)", grey, 1, 1);
	text_center(sf, s, cx + LAYER_SHIFT(-1.f), 198, "D-pad + A works too", grey, 1, 1);
	text_center(sf, s, cx + LAYER_SHIFT(-1.f), 212, "Hold START + SELECT to exit", grey, 1, 1);
	#undef LAYER_SHIFT
}

// =============================================================================
// Top screen
// =============================================================================
static void draw_title_screen(Surf *sf, const UiState *s)
{
	draw_dirt(sf, s, 0, 0, sf->w, sf->h, 0);
	const char *name = "Controlcraft 3DS";
	int scale = 4;
	while (scale > 1 && ui_text_width(s, name, scale) > sf->w - 40) scale--;
	text_center(sf, s, sf->w / 2, 40 + (4 - scale) * 4, name, WHITE, 1, scale);
}

// Marker for something off the map: an arrow on the screen edge pointing at
// it, labelled with its name and distance. dx, dy = its offset in screen
// pixels, blocks = its distance.
static void draw_offmap(Surf *sf, const UiState *s, int64_t dx, int64_t dy, float blocks, uint32_t col, const char *name)
{
	const int W = sf->w, H = sf->h, CX = W / 2, CY = H / 2;
	const float L = 12.f, R = 12.f, T = 24.f, B = 26.f;
	float fx = (float)dx, fy = (float)dy;
	float t = 1e30f, k;
	if (fx > 0.f) { k = ((float)(W - CX) - R) / fx; if (k < t) t = k; }
	if (fx < 0.f) { k = ((float)CX - L) / -fx; if (k < t) t = k; }
	if (fy > 0.f) { k = ((float)(H - CY) - B) / fy; if (k < t) t = k; }
	if (fy < 0.f) { k = ((float)CY - T) / -fy; if (k < t) t = k; }
	if (t > 1.f) t = 1.f;
	int sx = CX + (int)(fx * t), sy = CY + (int)(fy * t);
	draw_arrow(sf, sx, sy, atan2f(fx, -fy), 6, col, RGB(0x10, 0x10, 0x10));

	char label[48];
	if (blocks > 9999999.f) blocks = 9999999.f;
	snprintf(label, sizeof(label), "%s %dm", name, (int)(blocks + 0.5f));
	int tw = ui_text_width(s, label, 1);
	int tx = sx - tw / 2, ty = sy - 18;
	if (tx < 2) tx = 2;
	if (tx > W - 3 - tw) tx = W - 3 - tw;
	if (ty < 16) ty = sy + 10;
	text(sf, s, tx, ty, label, WHITE, 1, 1);
}

// How the map lies on a surface: its centre (the player), the turn (Xaero's
// Minimap not north-locked: the player's heading is up) and the zoom.
typedef struct {
	int   cx, cy;
	int   plain;                    // north up at 2 px per block: whole-pixel maths and the fast terrain path
	float ca, sa;                   // cos, sin of the turn
	float k;                        // screen pixels per 1/16 block
} MapView;

static void map_view(const UiState *s, int w, int h, MapView *v)
{
	int turn = (s->mapFlags & UI_MAP_ROTATE) != 0;
	float a = turn ? (float)s->yaw * (2.f * PI_F / 256.f) : 0.f;
	v->cx = w / 2;
	v->cy = h / 2;
	v->plain = !turn && s->mapZoom8 == UI_MAP_ZOOM_DEF;
	v->ca = turn ? cosf(a) : 1.f;
	v->sa = turn ? sinf(a) : 0.f;
	v->k = (float)s->mapZoom8 / 128.f;
}

// Where a point (1/16 blocks) is, in screen pixels from the map centre.
static void map_project(const MapView *v, const UiState *s, int64_t x16, int64_t z16, int64_t *dx, int64_t *dy)
{
	if (v->plain) {                 // the fast path's own whole-pixel maths (1/16 blocks >> 3 = pixels) 
		*dx = (int64_t)FLOOR_SHR(x16, 3) - FLOOR_SHR(s->px16, 3);
		*dy = (int64_t)FLOOR_SHR(z16, 3) - FLOOR_SHR(s->pz16, 3);
		return;
	}
	float ox = (float)(x16 - s->px16), oz = (float)(z16 - s->pz16);
	*dx = (int64_t)floorf((ox * v->ca + oz * v->sa) * v->k);
	*dy = (int64_t)floorf((oz * v->ca - ox * v->sa) * v->k);
}

static float map_blocks(const UiState *s, int64_t x16, int64_t z16)
{
	float ox = (float)(x16 - s->px16), oz = (float)(z16 - s->pz16);
	return sqrtf(ox * ox + oz * oz) / 16.f;
}

static inline void put565(uint8_t *d, uint16_t c)
{
	unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
	d[0] = (uint8_t)((r << 3) | (r >> 2));
	d[1] = (uint8_t)((g << 2) | (g >> 4));
	d[2] = (uint8_t)((b << 3) | (b >> 2));
}

// Terrain for a turned or zoomed map: every screen pixel samples the block
// under its centre, stepping through the world in 1/65536 blocks (one chunk
// lookup whenever the chunk changes). No stereo depth on this path.
static void draw_terrain_turned(Surf *sf, const UiState *s, const MapView *v)
{
	const int W = sf->w, H = sf->h, ST = sf->stride;
	const float step = 8.f * 65536.f / (float)s->mapZoom8;      // 1/65536 blocks per screen pixel
	const int32_t ux = (int32_t)(v->ca * step), uz = (int32_t)(v->sa * step);    // one pixel right
	const int32_t wx = (int32_t)(-v->sa * step), wz = (int32_t)(v->ca * step);   // one pixel down
	const int32_t pbx = FLOOR_SHR(s->px16, 4), pbz = FLOOR_SHR(s->pz16, 4);
	const float ox = 0.5f - (float)v->cx, oy = 0.5f - (float)v->cy;            // pixel (0, 0) from the centre
	const int32_t rx0 = ((s->px16 & 15) << 12) + (int32_t)((ox * v->ca - oy * v->sa) * step);
	const int32_t rz0 = ((s->pz16 & 15) << 12) + (int32_t)((ox * v->sa + oy * v->ca) * step);
	const uint8_t *pal = s->palette;
	const int usePal = s->havePalette;
	for (int sy = 0; sy < H; sy++) {
		int32_t rx = rx0 + sy * wx, rz = rz0 + sy * wz;
		uint8_t *p = sf->px + sy * ST * 3;
		int32_t lcx = INT32_MIN, lcz = INT32_MIN;
		const UiChunk *ch = NULL;
		for (int sx = 0; sx < W; sx++, rx += ux, rz += uz, p += 3) {
			int32_t bx = pbx + FLOOR_SHR(rx, 16), bz = pbz + FLOOR_SHR(rz, 16);
			int32_t cx = FLOOR_SHR(bx, 4), cz = FLOOR_SHR(bz, 4);
			if (cx != lcx || cz != lcz) {
				lcx = cx;
				lcz = cz;
				ch = chunk_find(s, cx, cz);
				if (ch && !ch->rgb && !usePal) ch = NULL;
			}
			int i = (int)(bz & 15) * 16 + (int)(bx & 15);
			if (ch && ch->rgb) {
				if (ch->c565[i]) { put565(p, ch->c565[i]); continue; }
			} else if (ch && ch->col[i] >= 4) {
				const uint8_t *q = pal + ch->col[i] * 3;
				p[0] = q[0]; p[1] = q[1]; p[2] = q[2];
				continue;
			}
			p[0] = p[1] = p[2] = (((bx ^ bz) >> 3) & 1) ? 0x10 : 0x18;   // 8-block checker for unknown terrain
		}
	}
}

// The map fills the surface (the top screen, or the bottom screen above the
// button bar), the player in the middle: north up at 2 px per block, or as
// Xaero's Minimap shows it (turned with the player, zoomed).
static void draw_map(Surf *sf, const UiState *s, int eye, float strength)
{
	const int W = sf->w, H = sf->h, ST = sf->stride, CX = W / 2, CY = H / 2;
	MapView view;
	map_view(s, W, H, &view);
	// World position in screen pixels (2 px per block, 1/16 block = 1/8 px).
	int32_t ppx = FLOOR_SHR(s->px16, 3), ppz = FLOOR_SHR(s->pz16, 3);
	int32_t x0 = ppx - CX, z0 = ppz - CY;

	// Terrain. Kept cheap for the 3DS (it must be fine at 268 MHz): each block
	// row is resolved once into an RGB strip (one chunk lookup per 16 blocks,
	// no per-pixel maths or calls), expanded 2x horizontally, and the second
	// screen row of every block is a memcpy of the first.
	//
	// Stereo: sh[] holds, per block, its "nearness" n in pixels (+ = above the
	// player = in front of the screen). The block's image is shifted by +n in
	// the left eye and -n in the right eye.
	enum { MARG = 4, NB = UI_TOP_W / 2 + 1 + 2 * MARG };
	uint8_t strip[NB * 3];
	int8_t sh[NB];
	int8_t lut[256];                        // height byte -> nearness
	int maxd = (int)(UI_STEREO_MAX_PX * strength + 0.5f);
	const int stereo = eye != 0 && maxd > 0;
	if (stereo) {
		float k = UI_STEREO_PX_PER_BLOCK * strength;
		for (int hb = 0; hb < 256; hb++) {
			float rel = (float)(hb * 2 - 64 - (int)s->py) * k;   // + = above the player
			int d = (int)(rel + (rel >= 0.f ? 0.5f : -0.5f));
			if (d > maxd) d = maxd;
			if (d < -maxd) d = -maxd;
			lut[hb] = (int8_t)d;
		}
	}
	const int32_t bx0 = FLOOR_SHR(x0, 1);
	const int odd = (int)(x0 & 1);          // screen starts on the right half of block bx0
	const uint8_t *pal = s->palette;
	const int usePal = s->havePalette;
	int32_t prevBz = 0;
	if (!view.plain) draw_terrain_turned(sf, s, &view);
	for (int sy = 0; view.plain && sy < H; sy++) {
		int32_t bz = FLOOR_SHR(z0 + sy, 1);
		uint8_t *p = sf->px + sy * ST * 3;
		if (sy > 0 && bz == prevBz) {
			memcpy(p, p - ST * 3, (size_t)W * 3);
			continue;
		}
		prevBz = bz;
		int32_t cz = FLOOR_SHR(bz, 4);
		int lz = (int)(bz & 15);
		int zpar = lz >> 3;                 // 8-block checker for unknown terrain

		int32_t bx = bx0 - MARG;
		uint8_t *o = strip;
		for (int i = 0; i < NB;) {
			int lx = (int)(bx & 15);
			int run = 16 - lx;
			if (run > NB - i) run = NB - i;
			const UiChunk *ch = chunk_find(s, FLOOR_SHR(bx, 4), cz);
			if (ch && !ch->rgb && !usePal) ch = NULL;
			const uint8_t *src = ch ? &ch->col[lz * 16 + lx] : NULL;
			const uint8_t *hsrc = ch ? &ch->hgt[lz * 16 + lx] : NULL;
			if (ch && ch->rgb) {            // Xaero's colours
				const uint16_t *c5 = &ch->c565[lz * 16 + lx];
				for (int k = 0; k < run; k++, o += 3) {
					if (c5[k]) {
						put565(o, c5[k]);
						if (stereo) sh[i + k] = lut[hsrc[k]];
					} else {
						o[0] = o[1] = o[2] = ((((lx + k) >> 3) ^ zpar) & 1) ? 0x10 : 0x18;
						if (stereo) sh[i + k] = 0;
					}
				}
				i += run;
				bx += run;
				continue;
			}
			for (int k = 0; k < run; k++, o += 3) {
				int col = src ? src[k] : 0;
				if (col >= 4) {
					const uint8_t *q = pal + col * 3;
					o[0] = q[0]; o[1] = q[1]; o[2] = q[2];
					if (stereo) sh[i + k] = lut[hsrc[k]];
				} else {
					o[0] = o[1] = o[2] = ((((lx + k) >> 3) ^ zpar) & 1) ? 0x10 : 0x18;
					if (stereo) sh[i + k] = 0;   // unknown: screen depth
				}
			}
			i += run;
			bx += run;
		}

		if (stereo) {
			// Forward warp with a per-row depth test: source pixel u lands on
			// u + shift; where two land on the same pixel the nearer (higher)
			// one wins. Block index of source pixel u is (u + base) >> 1.
			const int base = odd + 2 * MARG;
			int8_t depth[UI_TOP_W];
			memset(depth, -128, sizeof(depth));
			for (int t = base - maxd; t < W + base + maxd; t++) {
				int bi = t >> 1;
				int n = sh[bi];
				int x = t - base + (eye < 0 ? n : -n);
				if ((unsigned)x < (unsigned)W && n > depth[x]) {
					const uint8_t *r = strip + bi * 3;
					uint8_t *d = p + x * 3;
					depth[x] = (int8_t)n;
					d[0] = r[0]; d[1] = r[1]; d[2] = r[2];
				}
			}
			// Disocclusion holes: extend the farther of the two neighbours.
			for (int x = 0; x < W;) {
				if (depth[x] != -128) { x++; continue; }
				int h0 = x;
				while (x < W && depth[x] == -128) x++;
				int from = h0 == 0 ? x : (x >= W ? h0 - 1 : (depth[h0 - 1] <= depth[x] ? h0 - 1 : x));
				if (from >= W) from = -1;
				for (int i = h0; i < x; i++) {
					uint8_t *d = p + i * 3;
					if (from < 0) { d[0] = d[1] = d[2] = 0x10; }
					else { d[0] = p[from * 3]; d[1] = p[from * 3 + 1]; d[2] = p[from * 3 + 2]; }
				}
			}
			continue;
		}

		const uint8_t *r = strip + MARG * 3;
		int sx = 0;
		if (odd) {
			p[0] = r[0]; p[1] = r[1]; p[2] = r[2];
			p += 3; r += 3; sx = 1;
		}
		for (; sx + 1 < W; sx += 2, p += 6, r += 3) {
			p[0] = p[3] = r[0];
			p[1] = p[4] = r[1];
			p[2] = p[5] = r[2];
		}
		if (sx < W) { p[0] = r[0]; p[1] = r[1]; p[2] = r[2]; }
	}

	// Waypoints (Xaero's Minimap), under the players.
	if (s->set.flags & UI_SET_WAYPOINTS) {
		for (int i = 0; i < s->nWaypoints; i++) {
			const UiWaypoint *wp = &s->waypoints[i];
			int64_t wx16 = (int64_t)wp->x * 16 + 8, wz16 = (int64_t)wp->z * 16 + 8, dx, dy;
			map_project(&view, s, wx16, wz16, &dx, &dy);
			uint32_t col = RGB(wp->r, wp->g, wp->b);
			if (dx >= -(CX - 6) && dx <= CX - 6 && dy >= -(CY - 6) && dy <= CY - 6) {
				int sx = CX + (int)dx, sy = CY + (int)dy;
				for (int r = 0; r <= 5; r++) {             // diamond
					fill_rect(sf, sx - (5 - r), sy - r, 2 * (5 - r) + 1, 1, RGB(0x10, 0x10, 0x10));
					fill_rect(sf, sx - (5 - r), sy + r, 2 * (5 - r) + 1, 1, RGB(0x10, 0x10, 0x10));
					if (r < 5) {
						fill_rect(sf, sx - (4 - r), sy - r, 2 * (4 - r) + 1, 1, col);
						fill_rect(sf, sx - (4 - r), sy + r, 2 * (4 - r) + 1, 1, col);
					}
				}
				const char *label = wp->initials[0] ? wp->initials : wp->name;
				int tw = ui_text_width(s, label, 1);
				int tx = sx - tw / 2, ty = sy - 16;
				if (tx < 2) tx = 2;
				if (tx > W - 3 - tw) tx = W - 3 - tw;
				if (ty < 2) ty = sy + 8;
				text(sf, s, tx, ty, label, WHITE, 1, 1);
			} else {
				draw_offmap(sf, s, dx, dy, map_blocks(s, wx16, wz16), col, wp->name[0] ? wp->name : wp->initials);
			}
		}
	}

	// Xaero's radar: its dots in its colours (mobs, items...; players below).
	const int radar = (s->mapFlags & UI_MAP_RADAR) != 0;
	if (radar) {
		for (int i = 0; i < s->nDots; i++) {
			const UiDot *d = &s->dots[i];
			if (d->player) continue;
			int64_t dx, dy;
			map_project(&view, s, d->x16, d->z16, &dx, &dy);
			if (dx < -(CX - 4) || dx > CX - 4 || dy < -(CY - 4) || dy > CY - 4) continue;
			int sx = CX + (int)dx, sy = CY + (int)dy;
			fill_rect(sf, sx - 3, sy - 2, 6, 4, RGB(0x10, 0x10, 0x10));
			fill_rect(sf, sx - 2, sy - 3, 4, 6, RGB(0x10, 0x10, 0x10));
			fill_rect(sf, sx - 2, sy - 2, 4, 4, RGB(d->r, d->g, d->b));
		}
	}

	// Other players: from STATE, or with the radar on, the players it shows in its colours.
	int nOthers = radar ? s->nDots : s->nPlayers;
	for (int i = 0; i < nOthers; i++) {
		int32_t x16, z16;
		const char *name;
		uint32_t col;
		if (radar) {
			const UiDot *d = &s->dots[i];
			if (!d->player) continue;
			x16 = d->x16; z16 = d->z16; name = d->name; col = RGB(d->r, d->g, d->b);
		} else {
			const UiPlayer *pl = &s->players[i];
			x16 = pl->x16; z16 = pl->z16; name = pl->name; col = name_colour(pl->name);
		}
		// 64-bit: two i32 world positions can be further apart than an int holds
		int64_t dx, dy;
		map_project(&view, s, x16, z16, &dx, &dy);
		if (dx >= -(CX - 6) && dx <= CX - 6 && dy >= -(CY - 6) && dy <= CY - 6) {
			int sx = CX + (int)dx, sy = CY + (int)dy;
			fill_rect(sf, sx - 4, sy - 4, 8, 8, RGB(0x10, 0x10, 0x10));
			fill_rect(sf, sx - 3, sy - 3, 6, 6, col);
			int tw = ui_text_width(s, name, 1);
			int tx = sx - tw / 2, ty = sy - 15;
			if (tx < 2) tx = 2;
			if (tx > W - 3 - tw) tx = W - 3 - tw;
			if (ty < 2) ty = sy + 7;
			text(sf, s, tx, ty, name, WHITE, 1, 1);
		} else {
			draw_offmap(sf, s, dx, dy, map_blocks(s, x16, z16), col, name);
		}
	}

	// The player: pointing where it faces, or always up on a turned map.
	draw_arrow(sf, CX, CY, (s->mapFlags & UI_MAP_ROTATE) ? 0.f : (float)s->yaw * (2.f * PI_F / 256.f),
		8, WHITE, RGB(0x18, 0x18, 0x18));

	// HUD: coordinates and compass letters (optional), hearts and food.
	if (s->set.flags & UI_SET_COORDS) {
		char buf[64];
		snprintf(buf, sizeof(buf), "X: %d  Y: %d  Z: %d", (int)FLOOR_SHR(s->px16, 4), (int)s->py, (int)FLOOR_SHR(s->pz16, 4));
		text(sf, s, 4, 4, buf, WHITE, 1, 1);
		const uint32_t cc = RGB(0xE0, 0xE0, 0xE0);
		if (!(s->mapFlags & UI_MAP_ROTATE)) {
			text_center(sf, s, CX, 16, "N", cc, 1, 1);   // below the coordinates
			text_center(sf, s, CX, H - 26, "S", cc, 1, 1);
			text(sf, s, 4, CY - 4, "W", cc, 1, 1);
			text(sf, s, W - 4 - ui_text_width(s, "E", 1), CY - 4, "E", cc, 1, 1);
		} else {
			// Turned map: each letter on the ellipse inside that margin, towards its direction.
			static const char *const names[4] = {"N", "E", "S", "W"};
			static const int8_t dir[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
			float rx = (float)(CX - 8), ry = (float)(CY - 16);
			for (int i = 0; i < 4; i++) {
				float ex = (float)dir[i][0], ez = (float)dir[i][1];
				float fx = ex * view.ca + ez * view.sa, fy = ez * view.ca - ex * view.sa;
				int x = CX + (int)(fx * rx), y = CY - 4 + (int)(fy * ry);
				if (y < 16) y = 16;
				if (y > H - 26) y = H - 26;
				text_center(sf, s, x, y, names[i], cc, 1, 1);
			}
		}
	}

	int hp = s->health > 20 ? 20 : s->health;
	for (int i = 0; i < 10; i++) {
		int lvl = hp >= i * 2 + 2 ? 2 : (hp == i * 2 + 1 ? 1 : 0);
		draw_hud(sf, s, 0, 4 + i * 8, H - 13, lvl);
	}
	for (int i = 0; i < 10; i++) {
		int lvl = s->food >= i * 2 + 2 ? 2 : (s->food == i * 2 + 1 ? 1 : 0);
		draw_hud(sf, s, 1, W - 13 - i * 8, H - 13, lvl);
	}
}

// Battery indicator, top-right of the top screen: 5 segments, bolt = charging.
static void draw_battery(Surf *sf, const UiState *s)
{
	if (s->battery == 0xFF) return;
	int level = s->battery & 7, charging = s->battery & 0x80;
	if (level > 5) level = 5;
	int bx = sf->w - 29, by = 4;
	fill_rect(sf, bx, by, 23, 9, BLACK);
	fill_rect(sf, bx + 23, by + 2, 2, 5, BLACK);
	fill_rect(sf, bx + 1, by + 1, 21, 7, WHITE);
	fill_rect(sf, bx + 23, by + 3, 1, 3, WHITE);
	fill_rect(sf, bx + 2, by + 2, 19, 5, RGB(0x20, 0x20, 0x20));
	uint32_t col = level >= 3 ? RGB(0x55, 0xFF, 0x55) : level == 2 ? RGB(0xFF, 0xFF, 0x55) : RGB(0xFF, 0x55, 0x55);
	for (int i = 0; i < level; i++) fill_rect(sf, bx + 2 + i * 4, by + 2, 3, 5, col);
	if (charging) {
		static const char *const bolt[7] = {"...X.", "..XX.", ".XXX.", "XXXXX", ".XXX.", ".XX..", ".X..."};
		for (int pass = 0; pass < 2; pass++)
			for (int r = 0; r < 7; r++)
				for (int c = 0; c < 5; c++)
					if (bolt[r][c] == 'X')
						px_set(sf, bx - 8 + c + (pass ? 0 : 1), by + 1 + r + (pass ? 0 : 1), pass ? RGB(0xFF, 0xFF, 0x55) : RGB(0x3F, 0x3F, 0x15));
	}
}

// -----------------------------------------------------------------------------
// Minecraft's title screen: only the logo and the splash, in depth.
//   background  darkened menu tile, deep behind the screen
//   logo        256x64 from the resource pack at 1.5x, floating in front of the
//               background, with three darker copies stepping back behind it so
//               it looks like a slab with some thickness
//   splash      yellow, tilted, pulsing, nearest to the viewer
// Everything but the splash is still, so it is rendered once per eye into a
// cache and only copied on the 8 redraws a second that the pulse needs.
// -----------------------------------------------------------------------------
#define TITLE_LOGO_W  (UI_LOGO_W * 3 / 2)
#define TITLE_LOGO_H  (UI_LOGO_H * 3 / 2)
#define TITLE_LOGO_X  ((UI_TOP_W - TITLE_LOGO_W) / 2)
#define TITLE_LOGO_Y  26
#define TITLE_DEPTH_BG     (-5.f)
#define TITLE_DEPTH_LOGO   3.f      // front face; the copies behind it are 1 px deeper each
#define TITLE_DEPTH_SPLASH 6.f

static int title_shift(int eye, float strength, float depth)
{
	const int dir = eye < 0 ? 1 : eye > 0 ? -1 : 0;
	return dir * (int)(depth * strength + (depth >= 0.f ? 0.5f : -0.5f));
}

// Logo pixel at (u, v) in logo coordinates: 0 if outside or transparent, else 0x01RRGGBB.
static uint32_t logo_px(const UiState *s, int u, int v)
{
	if (u < 0 || v < 0 || u >= UI_LOGO_W || v >= UI_LOGO_H) return 0;
	const uint8_t *q = &s->logo[(v * UI_LOGO_W + u) * 2];
	unsigned p = q[0] | ((unsigned)q[1] << 8);
	if (!(p & 0x8000)) return 0;
	unsigned r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
	return 0x01000000u | RGB((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2));
}

static void draw_title_still(Surf *sf, const UiState *s, int eye, float strength)
{
	draw_dirt(sf, s, 0, 0, sf->w, sf->h, title_shift(eye, strength, TITLE_DEPTH_BG));
	// darker, and darker still towards the bottom
	for (int band = 0; band < 8; band++)
		blend_rect(sf, 0, band * 30, sf->w, 30, BLACK, 90 + band * 10);

	int shift[4];
	for (int k = 0; k < 4; k++) shift[k] = title_shift(eye, strength, TITLE_DEPTH_LOGO - (float)k);

	if (s->logoReady && s->logoAny) {
		static const uint8_t shade[4] = {255, 120, 95, 70};   // brightness of the face and the 3 copies behind
		for (int dy = 0; dy < TITLE_LOGO_H + 3; dy++) {
			for (int dx = -8; dx < TITLE_LOGO_W + 11; dx++) {
				// front face first; behind it the copies, each 1 px further down-right
				for (int k = 0; k < 4; k++) {
					int sx = dx - k - shift[k], sy = dy - k;
					if (sx < 0 || sy < 0) continue;
					uint32_t c = logo_px(s, sx * 2 / 3, sy * 2 / 3);
					if (!c) continue;
					if (k) {
						unsigned r = ((c >> 16) & 255) * shade[k] / 255, g = ((c >> 8) & 255) * shade[k] / 255, b = (c & 255) * shade[k] / 255;
						c = RGB(r, g, b);
					}
					px_set(sf, TITLE_LOGO_X + dx, TITLE_LOGO_Y + dy, c & 0xFFFFFF);
					break;
				}
			}
		}
	} else {
		// no logo (yet, or the pack has none): the word in the game's font
		const char *name = "Minecraft";
		int scale = 6;
		while (scale > 1 && ui_text_width(s, name, scale) > sf->w - 40) scale--;
		int y = TITLE_LOGO_Y + (TITLE_LOGO_H - 8 * scale) / 2;
		static const uint32_t shade[4] = {RGB(0xE8, 0xE8, 0xE8), RGB(0x60, 0x60, 0x60), RGB(0x48, 0x48, 0x48), RGB(0x30, 0x30, 0x30)};
		for (int k = 3; k >= 0; k--)
			text_center(sf, s, sf->w / 2 + k + shift[k], y + k, name, shade[k], 0, scale);
	}
}

static void draw_splash(Surf *sf, const UiState *s, int eye, float strength)
{
	const UiMenuItem *sp = NULL;
	for (int i = 0; i < s->menu.total; i++)
		if (s->menu.items[i].kind == UI_MI_SPLASH && s->menu.items[i].label[0]) { sp = &s->menu.items[i]; break; }
	if (!sp) return;

	// the text at 1x as a bitmap, then rotated and scaled with nearest sampling
	enum { MW = UI_MENU_LABEL * 9 + 2, MH = 8 };
	static uint8_t mask[MH][MW];
	memset(mask, 0, sizeof(mask));
	int tw = 0;
	for (const char *t = sp->label; *t; t++) {
		int c = glyph_of(*t);
		if (tw + 8 > MW) break;
		const uint8_t *g = &s->font[((c >> 4) * 8) * 16 + (c & 15)];
		for (int r = 0; r < 8; r++)
			for (int cx = 0; cx < 8; cx++)
				if (g[r * 16] & (0x80 >> cx)) mask[r][tw + cx] = 1;
		tw += s->adv[c];
	}
	if (tw < 1) return;

	static const uint8_t pulse[8] = {0, 38, 71, 92, 100, 92, 71, 38};
	float sc = 170.f / (float)tw;                    // short splashes are drawn big
	if (sc > 2.f) sc = 2.f;
	if (sc < 1.f) sc = 1.f;                          // never below the font's own size
	sc *= 1.f + 0.08f * (float)pulse[s->titlePhase & 7] / 100.f;

	const float cs = 0.9397f, sn = 0.3420f;          // 20 degrees, rising to the right
	float half = (float)tw * sc * cs * 0.5f;
	float cx = (float)(TITLE_LOGO_X + TITLE_LOGO_W - 40), cy = (float)(TITLE_LOGO_Y + TITLE_LOGO_H - 8);
	if (cx + half > (float)(sf->w - 4)) cx = (float)(sf->w - 4) - half;   // keep long ones on the screen
	if (cx - half < 4.f) cx = 4.f + half;
	cx += (float)title_shift(eye, strength, TITLE_DEPTH_SPLASH);

	int hw = (int)(((float)tw * cs + 10.f * sn) * sc * 0.5f) + 3, hh = (int)(((float)tw * sn + 10.f * cs) * sc * 0.5f) + 3;
	float inv = 1.f / sc;
	for (int py = (int)cy - hh; py <= (int)cy + hh; py++) {
		for (int px = (int)cx - hw; px <= (int)cx + hw; px++) {
			float rx = (float)px + 0.5f - cx, ry = (float)py + 0.5f - cy;
			float u = (rx * cs - ry * sn) * inv + (float)tw * 0.5f, v = (rx * sn + ry * cs) * inv + 4.f;
			if (u < -1.f || v < -1.f) continue;
			int iu = (int)(u + 1.f) - 1, iv = (int)(v + 1.f) - 1;   // floor for values >= -1
			if (iu >= 0 && iu < MW && iv >= 0 && iv < MH && mask[iv][iu]) px_set(sf, px, py, RGB(255, 255, 0));
			else if (iu >= 1 && iu <= MW && iv >= 1 && iv <= MH && mask[iv - 1][iu - 1]) px_set(sf, px, py, RGB(63, 63, 0));
		}
	}
}

static void draw_title_top(Surf *sf, const UiState *s, int eye, float strength)
{
	static uint8_t cache[2][UI_TOP_W * UI_TOP_H * 3];
	static struct { const UiState *s; uint32_t gen; int eye, q; uint8_t valid; } key[2];
	int slot = eye > 0 ? 1 : 0, q = (int)(strength * 64.f + 0.5f);
	if (sf->w != UI_TOP_W || sf->h != UI_TOP_H) return;
	if (!key[slot].valid || key[slot].s != s || key[slot].gen != s->titleGen || key[slot].eye != eye || key[slot].q != q) {
		Surf c = surf_make(cache[slot], UI_TOP_W, UI_TOP_H);
		draw_title_still(&c, s, eye, strength);
		key[slot].valid = 1;
		key[slot].s = s;
		key[slot].gen = s->titleGen;
		key[slot].eye = eye;
		key[slot].q = q;
	}
	memcpy(sf->px, cache[slot], sizeof(cache[slot]));
	draw_splash(sf, s, eye, strength);
}

int ui_title_showing(const UiState *s)
{
	return ui_menu_active(s) && s->menu.isTitle && !ui_top_is_map(s);
}

int ui_top_is_map(const UiState *s)
{
	return in_world(s) && s->set.top == UI_SCR_MAP && !ui_recipes_active(s);
}

int ui_top_wants_stereo(const UiState *s)
{
	if (in_world(s)) return ui_top_is_map(s);
	return ui_menu_active(s) || s->mode == UI_MODE_CHOOSER;
}

static void draw_inventory(Surf *sf, const UiState *s);
static void draw_recipes_top(Surf *sf, const UiState *s);

// The inventory on the top screen (settings: top = Inventory): look only,
// centred, the same 320 x 202 panel as on the bottom screen.
static void draw_top_inventory(Surf *sf, const UiState *s)
{
	draw_dirt(sf, s, 0, 0, sf->w, sf->h, 0);
	if (!s->haveInv) {
		text_center(sf, s, sf->w / 2, 110, "Loading inventory...", WHITE, 1, 1);
		return;
	}
	Surf v = *sf;
	int ox = (UI_TOP_W - UI_BOT_W) / 2, oy = (UI_TOP_H - UI_PANEL_H) / 2;
	v.px = sf->px + (oy * sf->stride + ox) * 3;
	v.w = UI_BOT_W;
	v.h = UI_PANEL_H;
	v.cx0 = v.cy0 = 0;
	v.cx1 = v.w;
	v.cy1 = v.h;
	draw_inventory(&v, s);
}

void ui_draw_top(const UiState *s, uint8_t *rgb)
{
	ui_draw_top_eye(s, rgb, 0, 0.f);
}

void ui_draw_top_eye(const UiState *s, uint8_t *rgb, int eye, float strength)
{
	if (strength < 0.f) strength = 0.f;
	if (strength > 1.f) strength = 1.f;
	Surf surf = surf_make(rgb, UI_TOP_W, UI_TOP_H);
	Surf *sf = &surf;
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0);
	int cx = UI_TOP_W / 2;

	switch (s->mode) {
	case UI_MODE_ERROR:
		draw_title_screen(sf, s);
		text_center(sf, s, cx, 110, s->errLine1, RGB(0xFF, 0x55, 0x55), 1, 1);
		text_center(sf, s, cx, 124, s->errLine2, WHITE, 1, 1);
		text_center(sf, s, cx, 212, "Press START to exit", grey, 1, 1);
		break;
	case UI_MODE_WAITING:
		draw_title_screen(sf, s);
		text_center(sf, s, cx, 100, "Waiting for Minecraft...", WHITE, 1, 1);
		text_center(sf, s, cx, 134, "This 3DS's IP address:", grey, 1, 1);
		text_center(sf, s, cx, 150, s->ipText, WHITE, 1, 2);
		if (s->oldModel) text_center(sf, s, cx, 184, "Note: C-stick and ZL/ZR need a New 3DS", RGB(0xFF, 0xFF, 0x55), 1, 1);
		text_center(sf, s, cx, 198, "Hold L + R while connecting: battery saver", grey, 1, 1);
		text_center(sf, s, cx, 212, "Hold START + SELECT to exit", grey, 1, 1);
		text_center(sf, s, cx, 226, "v" UI_APP_VERSION, grey, 1, 1);
		break;
	case UI_MODE_CHOOSER:
		draw_chooser_top(sf, s, eye, strength);
		break;
	case UI_MODE_LEGACY:
		draw_title_screen(sf, s);
		text_center(sf, s, cx, 100, "Keyboard / mouse mode", WHITE, 1, 1);
		text_center(sf, s, cx, 118, "Connected to the PC script.", grey, 1, 1);
		text_center(sf, s, cx, 150, "The screens switch off in a few", grey, 1, 1);
		text_center(sf, s, cx, 162, "seconds to save battery.", grey, 1, 1);
		text_center(sf, s, cx, 212, "Hold START + SELECT to exit", grey, 1, 1);
		break;
	default:
		if (in_world(s) && ui_recipes_active(s)) {
			draw_recipes_top(sf, s);        // a crafting table: the recipe browser, whatever the setting
		} else if (in_world(s)) {
			if (s->set.top == UI_SCR_MAP) draw_map(sf, s, eye, strength);
			else if (s->set.top == UI_SCR_INV) draw_top_inventory(sf, s);
			else fill_rect(sf, 0, 0, sf->w, sf->h, BLACK);   // Off: the backlight is off too
		} else if (s->menuOpen && s->menu.isTitle) {
			draw_title_top(sf, s, eye, strength);
		} else if (s->menuOpen) {
			draw_menu_top(sf, s, eye, strength);
		} else {
			draw_title_screen(sf, s);
			text_center(sf, s, cx, 110, s->haveState ? "Not in a world" : "Connected to Minecraft...", WHITE, 1, 1);
			text_center(sf, s, cx, 212, "Hold START + SELECT to exit", grey, 1, 1);
		}
		break;
	}
	draw_battery(sf, s);
}

// =============================================================================
// Bottom screen
// =============================================================================
static void draw_panel(Surf *sf, int x, int y, int w, int h)
{
	const uint32_t face = RGB(0xC6, 0xC6, 0xC6), dark = RGB(0x55, 0x55, 0x55);
	fill_rect(sf, x + 2, y + 1, w - 4, h - 2, face);
	fill_rect(sf, x + 1, y + 2, w - 2, h - 4, face);
	fill_rect(sf, x + 2, y + 1, w - 5, 2, WHITE);          // top
	fill_rect(sf, x + 1, y + 2, 2, h - 5, WHITE);          // left
	fill_rect(sf, x + 3, y + h - 3, w - 5, 2, dark);       // bottom
	fill_rect(sf, x + w - 3, y + 3, 2, h - 5, dark);       // right
	fill_rect(sf, x + 2, y, w - 4, 1, BLACK);
	fill_rect(sf, x + 2, y + h - 1, w - 4, 1, BLACK);
	fill_rect(sf, x, y + 2, 1, h - 4, BLACK);
	fill_rect(sf, x + w - 1, y + 2, 1, h - 4, BLACK);
	px_set(sf, x + 1, y + 1, BLACK);
	px_set(sf, x + w - 2, y + 1, BLACK);
	px_set(sf, x + 1, y + h - 2, BLACK);
	px_set(sf, x + w - 2, y + h - 2, BLACK);
}

static void draw_slot_bg(Surf *sf, const UiState *s, int x, int y)
{
	if (skin_has(s, UI_SK_SLOT)) {
		// 18x18 cell at 2x = 36x36, minus its outer 1px ring = our 34x34 slot
		Surf saved = *sf;
		set_clip(sf, x, y, x + UI_SLOT, y + UI_SLOT);
		nine_slice(sf, s, UI_SK_SLOT, x - 1, y - 1, 36, 36, 2, SKIN_TEST);
		*sf = saved;
		return;
	}
	fill_rect(sf, x, y, UI_SLOT, UI_SLOT, RGB(0x8B, 0x8B, 0x8B));
	fill_rect(sf, x, y, UI_SLOT - 1, 1, RGB(0x37, 0x37, 0x37));
	fill_rect(sf, x, y, 1, UI_SLOT - 1, RGB(0x37, 0x37, 0x37));
	fill_rect(sf, x + 1, y + UI_SLOT - 1, UI_SLOT - 1, 1, WHITE);
	fill_rect(sf, x + UI_SLOT - 1, y + 1, 1, UI_SLOT - 1, WHITE);
}

// 16x16 RGBA icon scaled 2x, alpha-tested. (x, y) = top-left of the 32x32 area.
static void draw_icon(Surf *sf, const UiIcon *ic, int x, int y, int enchanted)
{
	for (int iy = 0; iy < 16; iy++) {
		for (int ix = 0; ix < 16; ix++) {
			const uint8_t *q = &ic->rgba[(iy * 16 + ix) * 4];
			if (q[3] < 128) continue;
			int r = q[0], g = q[1], b = q[2];
			if (enchanted) {
				// glint-like diagonal purple sheen
				int a = ((ix + iy) % 6) < 2 ? 120 : 40;
				r = (r * (255 - a) + 0xB0 * a) / 255;
				g = (g * (255 - a) + 0x50 * a) / 255;
				b = (b * (255 - a) + 0xFF * a) / 255;
			}
			fill_rect(sf, x + ix * 2, y + iy * 2, 2, 2, RGB(r, g, b));
		}
	}
}

static void draw_tooltip(Surf *sf, const UiState *s, int slotX, int slotY, const char *label)
{
	int tw = ui_text_width(s, label, 1);
	int tx = slotX + UI_SLOT / 2 - tw / 2;
	int ty = slotY - 15;
	if (tx < 6) tx = 6;
	if (tx > sf->w - 6 - tw) tx = sf->w - 6 - tw;
	if (ty < 6) ty = slotY + UI_SLOT + 7;
	if (skin_has(s, UI_SK_TOOLTIP)) {
		// the pack's tooltip frame: nine-slice with 10px borders around the text
		if (tx < 8) tx = 8;
		if (tx > sf->w - 8 - tw) tx = sf->w - 8 - tw;
		if (ty < 8) ty = slotY + UI_SLOT + 9;
		nine_slice(sf, s, UI_SK_TOOLTIP, tx - 6, ty - 6, tw + 12, 20, 1, SKIN_TEST);
		text(sf, s, tx, ty, label, WHITE, 1, 1);
		return;
	}
	const uint32_t bg = RGB(0x10, 0x00, 0x10);
	fill_rect(sf, tx - 3, ty - 4, tw + 6, 16, bg);
	fill_rect(sf, tx - 4, ty - 3, tw + 8, 14, bg);
	// border: #5000FF at the top fading to #28007F at the bottom
	int bx = tx - 3, by = ty - 3, bw = tw + 6, bh = 14;
	for (int j = 0; j < bh; j++) {
		int k = j * 255 / (bh - 1);
		uint32_t c = RGB(0x50 + (0x28 - 0x50) * k / 255, 0, 0xFF + (0x7F - 0xFF) * k / 255);
		if (j == 0 || j == bh - 1) fill_rect(sf, bx, by + j, bw, 1, c);
		else { px_set(sf, bx, by + j, c); px_set(sf, bx + bw - 1, by + j, c); }
	}
	text(sf, s, tx, ty, label, WHITE, 1, 1);
}

// One stack: icon (or placeholder), durability bar, count. (ix, iy) = top-left of its 32x32 area.
static void draw_item(Surf *sf, const UiState *s, const UiSlot *sl, int ix, int iy)
{
	const UiIcon *ic = sl->id < UI_MAX_ICONS ? s->icons[sl->id] : NULL;
	if (ic && ic->have) {
		draw_icon(sf, ic, ix, iy, sl->flags & 1);
	} else {
		// placeholder until the icon arrives
		fill_rect(sf, ix + 7, iy + 7, 18, 18, RGB(0x55, 0x55, 0x55));
		fill_rect(sf, ix + 8, iy + 8, 16, 16, RGB(0x7A, 0x7A, 0x7A));
		text_center(sf, s, ix + 16, iy + 12, "?", WHITE, 1, 1);
		if (sl->flags & 1) frame_rect(sf, ix + 6, iy + 6, 20, 20, 1, RGB(0xA0, 0x50, 0xFF));
	}
	if (sl->damage) {
		int bw = (sl->damage * 26 + 127) / 255;
		if (bw < 1) bw = 1;
		fill_rect(sf, ix + 4, iy + 26, 26, 4, BLACK);
		fill_rect(sf, ix + 4, iy + 26, bw, 2, hsv(sl->damage * 120 / 255, 255, 255));
	}
	if (sl->count != 1) {
		char num[8];
		snprintf(num, sizeof(num), "%d", (int)sl->count);
		int tw = ui_text_width(s, num, 2);
		text(sf, s, ix + 30 - tw, iy + 16, num, WHITE, 1, 2);
	}
}

static int drag_active(const UiState *s)
{
	return s->dragging && s->pressSlot >= 0 && s->pressSlot < UI_SLOTS && s->inv[s->pressSlot].id != 0;
}

// The stack being dragged follows the stylus, above everything else.
static void draw_drag(Surf *sf, const UiState *s)
{
	if (!drag_active(s)) return;
	int ix = s->dragX - 16, iy = s->dragY - 16;
	blend_rect(sf, ix + 3, iy + 4, 32, 32, BLACK, 70);      // a little shadow: it is lifted
	draw_item(sf, s, &s->inv[s->pressSlot], ix, iy);
}

static void draw_inventory(Surf *sf, const UiState *s)
{
	int drag = drag_active(s);

	int usable = inv_usable(s);
	if (skin_has(s, UI_SK_PANEL)) nine_slice(sf, s, UI_SK_PANEL, UI_PANEL_X, UI_PANEL_Y, UI_PANEL_W, UI_PANEL_H, 1, SKIN_TEST);
	else draw_panel(sf, UI_PANEL_X, UI_PANEL_Y, UI_PANEL_W, UI_PANEL_H);
	text(sf, s, UI_TITLE_X, UI_TITLE_Y, "Inventory", RGB(0x40, 0x40, 0x40), 0, 1);

	for (int i = 0; i < UI_SLOTS; i++) {
		int x, y;
		ui_slot_rect(s, i, &x, &y);
		draw_slot_bg(sf, s, x, y);
		const UiSlot *sl = &s->inv[i];
		int ix = x + 1, iy = y + 1;
		if (drag && i == s->pressSlot) {
			blend_rect(sf, ix, iy, 32, 32, BLACK, 70);      // its item is in the air
			continue;
		}
		if (i == s->selSlot && !drag) blend_rect(sf, ix, iy, 32, 32, WHITE, 128);
		if (sl->id == 0) continue;
		draw_item(sf, s, sl, ix, iy);
	}

	// Selected hotbar slot: white selector frame with a dark rim.
	if (s->hotbarSel <= 8) {
		int x, y;
		ui_slot_rect(s, s->hotbarSel, &x, &y);
		if (skin_has(s, UI_SK_HOTBAR_SEL)) {
			// The 24x24 frame at 2x would be 48 px and cover the neighbours' item
			// counts (slots are 34 px, not 40): keep its corners and edges at 2x but
			// shorten the sides, so it overhangs each side by 3 px like vanilla's 2.
			nine_slice(sf, s, UI_SK_HOTBAR_SEL, x - 3, y - 3, UI_SLOT + 6, UI_SLOT + 6, 2, SKIN_TEST);
		} else {
			frame_rect(sf, x - 2, y - 2, UI_SLOT + 4, UI_SLOT + 4, 1, BLACK);
			frame_rect(sf, x - 1, y - 1, UI_SLOT + 2, UI_SLOT + 2, 2, WHITE);
		}
	}

	if (!usable) {
		blend_rect(sf, UI_PANEL_X + 3, UI_PANEL_Y + 3, UI_PANEL_W - 6, UI_PANEL_H - 6, BLACK, 110);
		const char *msg = "Inventory unavailable";
		int tw = ui_text_width(s, msg, 1);
		int tx = (UI_BOT_W - tw) / 2, ty = UI_MAIN_Y + 47;
		fill_rect(sf, tx - 6, ty - 5, tw + 12, 18, RGB(0x10, 0x10, 0x10));
		text(sf, s, tx, ty, msg, WHITE, 1, 1);
		return;
	}

	if (drag) {
		// where it would land
		int target = ui_slot_at(s, s->dragX, s->dragY);
		if (target >= 0 && target != s->pressSlot) {
			int x, y;
			ui_slot_rect(s, target, &x, &y);
			blend_rect(sf, x + 1, y + 1, 32, 32, WHITE, 96);
			frame_rect(sf, x, y, UI_SLOT, UI_SLOT, 2, WHITE);
		}
		return;
	}

	if (s->selSlot >= 0 && s->selSlot < UI_SLOTS) {
		int x, y;
		ui_slot_rect(s, s->selSlot, &x, &y);
		frame_rect(sf, x, y, UI_SLOT, UI_SLOT, 1, WHITE);
		const UiSlot *sl = &s->inv[s->selSlot];
		const UiIcon *ic = sl->id < UI_MAX_ICONS ? s->icons[sl->id] : NULL;
		char fallback[24];
		const char *label;
		if (ic && ic->have && ic->name[0]) {
			label = ic->name;
		} else {
			snprintf(fallback, sizeof(fallback), "Item #%d", (int)sl->id);
			label = fallback;
		}
		draw_tooltip(sf, s, x, y, label);
	}
}

// ---- container mode (scaled to fill the screen, see ct_relayout) ----
// One stack, its 16x16 icon scaled to `size` pixels (nearest neighbour).
// (x, y) = top-left of the item area.
static void draw_item_sized(Surf *sf, const UiState *s, uint16_t id, int count, int damage, int flags, int x, int y, int size)
{
	const UiIcon *ic = id < UI_MAX_ICONS ? s->icons[id] : NULL;
	if (size < 8) size = 8;
	if (ic && ic->have) {
		for (int dy = 0; dy < size; dy++) {
			int iy = dy * 16 / size;
			for (int dx = 0; dx < size; dx++) {
				int ix = dx * 16 / size;
				const uint8_t *q = &ic->rgba[(iy * 16 + ix) * 4];
				if (q[3] < 128) continue;
				int r = q[0], g = q[1], b = q[2];
				if (flags & 1) {
					int a = ((ix + iy) % 6) < 2 ? 120 : 40;
					r = (r * (255 - a) + 0xB0 * a) / 255;
					g = (g * (255 - a) + 0x50 * a) / 255;
					b = (b * (255 - a) + 0xFF * a) / 255;
				}
				px_set(sf, x + dx, y + dy, RGB(r, g, b));
			}
		}
	} else {
		int m = size * 3 / 16, in = size - 2 * m;
		fill_rect(sf, x + m, y + m, in, in, RGB(0x55, 0x55, 0x55));
		fill_rect(sf, x + m + 1, y + m + 1, in - 2, in - 2, RGB(0x7A, 0x7A, 0x7A));
	}
	if (damage) {
		int full = size * 13 / 16, bw = (damage * full + 127) / 255;
		if (bw < 1) bw = 1;
		int bh = size >= 24 ? 3 : 2;
		fill_rect(sf, x + size / 8, y + size - bh - 1, full, bh, BLACK);
		fill_rect(sf, x + size / 8, y + size - bh - 1, bw, bh - 1, hsv(damage * 120 / 255, 255, 255));
	}
	if (count != 1) {
		char num[8];
		snprintf(num, sizeof(num), "%d", count);
		int sc = size >= 30 ? 2 : 1, tw = ui_text_width(s, num, sc);
		text(sf, s, x + size + 1 - tw, y + size - 8 * sc + 1, num, WHITE, 1, sc);
	}
}

static void draw_ct_item(Surf *sf, const UiState *s, const UiCtSlot *sl, int x, int y, int size)
{
	draw_item_sized(sf, s, sl->id, sl->count, sl->damage, sl->flags, x, y, size);
}

// A slot cell of n x n pixels.
static void draw_ct_slot_bg(Surf *sf, const UiState *s, int x, int y, int n)
{
	if (skin_has(s, UI_SK_SLOT)) {
		nine_slice(sf, s, UI_SK_SLOT, x, y, n, n, 1, SKIN_TEST);
		return;
	}
	fill_rect(sf, x, y, n, n, RGB(0x8B, 0x8B, 0x8B));
	fill_rect(sf, x, y, n - 1, 1, RGB(0x37, 0x37, 0x37));
	fill_rect(sf, x, y, 1, n - 1, RGB(0x37, 0x37, 0x37));
	fill_rect(sf, x + 1, y + n - 1, n - 1, 1, WHITE);
	fill_rect(sf, x + n - 1, y + 1, 1, n - 1, WHITE);
}

static const char *item_name(const UiState *s, uint16_t id, char *fallback, size_t cap)
{
	const UiIcon *ic = id < UI_MAX_ICONS ? s->icons[id] : NULL;
	if (ic && ic->have && ic->name[0]) return ic->name;
	snprintf(fallback, cap, "Item #%d", (int)id);
	return fallback;
}

// Filled disc / ring helper for the magnifying glass.
static void draw_ring(Surf *sf, int cx, int cy, int r0, int r1, uint32_t c)
{
	for (int y = -r1; y <= r1; y++)
		for (int x = -r1; x <= r1; x++) {
			int d = x * x + y * y;
			if (d <= r1 * r1 && d >= r0 * r0) px_set(sf, cx + x, cy + y, c);
		}
}

// A magnifying glass about `size` pixels across, centred on (cx, cy).
static void draw_magnifier(Surf *sf, int cx, int cy, int size, uint32_t c, uint32_t glass)
{
	int r = size * 5 / 16, t = size / 8 > 2 ? size / 8 : 2;
	int gx = cx - size / 8, gy = cy - size / 8;   // the lens sits up and left, the handle runs down-right
	draw_ring(sf, gx, gy, 0, r - t, glass);
	draw_ring(sf, gx, gy, r - t, r, c);
	int len = size / 2 - 1;
	for (int i = r - 1; i < r + len; i++) {
		int p = i * 181 / 256;                     // along the 45-degree diagonal
		fill_rect(sf, gx + p - t / 2, gy + p - t / 2, t + 1, t + 1, c);
	}
}

// The crafting arrow between the 3x3 grid and the result (slot 0).
static void draw_craft_arrow(Surf *sf, const UiState *s)
{
	const UiContainer *c = &s->ct;
	if (c->total < 10) return;
	int S = s->ctSlotPx, gridRight = -10000, rx = 0, ry = 0, x = 0, y = 0;
	for (int i = 1; i <= 9; i++)
		if (ui_ct_slot_rect(s, i, &x, &y) && x + S > gridRight) gridRight = x + S;
	ui_ct_slot_rect(s, 0, &rx, &ry);
	int w = rx - gridRight, cy = ry + S / 2;
	if (w < 12) return;
	int x0 = gridRight + w / 5, x1 = rx - w / 5, head = (x1 - x0) / 3, t = S / 9 > 1 ? S / 9 : 1;
	const uint32_t col = RGB(0x8B, 0x8B, 0x8B);
	fill_rect(sf, x0, cy - t, x1 - head - x0, 2 * t + 1, col);
	for (int i = 0; i <= head; i++) {
		int hh = head - i;
		fill_rect(sf, x1 - head + i, cy - hh, 1, 2 * hh + 1, col);
	}
}

static void draw_container(Surf *sf, const UiState *s)
{
	const UiContainer *c = &s->ct;
	int S = s->ctSlotPx, px = s->ctPanelX, py = s->ctPanelY - s->ctScroll;
	if (skin_has(s, UI_SK_PANEL)) nine_slice(sf, s, UI_SK_PANEL, px, py, s->ctPanelW, s->ctPanelH, 1, SKIN_TEST);
	else draw_panel(sf, px, py, s->ctPanelW, s->ctPanelH);
	text(sf, s, px + 7, py + 4, c->title, RGB(0x40, 0x40, 0x40), 0, 1);
	if (c->flags & UI_CT_CRAFTING) draw_craft_arrow(sf, s);

	int drag = s->ctDragging == 1 && s->ctPress >= 0 && s->ctPress < c->total && c->slots[s->ctPress].id != 0;
	int target = drag ? ct_slot_at(s, s->dragX, s->dragY) : -1;
	for (int i = 0; i < c->total; i++) {
		int x = 0, y = 0;
		ui_ct_slot_rect(s, i, &x, &y);
		draw_ct_slot_bg(sf, s, x, y, S);
		const UiCtSlot *sl = &c->slots[i];
		if (drag && i == s->ctPress) {
			blend_rect(sf, x + 1, y + 1, S - 2, S - 2, BLACK, 70);   // its item is in the air
			continue;
		}
		if (sl->id) draw_ct_item(sf, s, sl, x + 1, y + 1, S - 2);
		if (i == s->ctPress && !drag) blend_rect(sf, x + 1, y + 1, S - 2, S - 2, WHITE, 110);
		if (i == target && target != s->ctPress) frame_rect(sf, x, y, S, S, 1, WHITE);
	}

	// the column beside the panel
	static const char *const labels[UI_CT_BTN_COUNT] = {"Take all", "Store all", "Store same"};
	for (int i = 0; i < UI_CT_BTN_COUNT; i++) {
		int x, y, w, h;
		if (ui_ct_button_rect(s, i, &x, &y, &w, &h)) draw_button(sf, s, x, y, w, h, labels[i], s->ctBtn == i);
	}
	int x = 0, y = 0, w = 0, h = 0;
	if (ui_ct_search_rect(s, &x, &y, &w, &h)) {
		draw_button(sf, s, x, y, w, h, "", s->rcSearchPress ? 1 : 0);
		int size = (w < h - 14 ? w : h - 14) - 10;
		draw_magnifier(sf, x + w / 2, y + 4 + size / 2 + 2, size, s->rcSearchPress ? RGB(0xFF, 0xFF, 0xA0) : WHITE, RGB(0x9F, 0xC8, 0xE8));
		text_center(sf, s, x + w / 2, y + h - 13, "Search", s->rcSearchPress ? RGB(0xFF, 0xFF, 0xA0) : WHITE, 1, 1);
		// what is searched for, and the controls, between the button and Throw
		int ty = y + h + 6;
		Surf col = *sf;
		set_clip(&col, x, 0, x + w, UI_BOT_H);
		int limit = UI_BOT_H - CT_EDGE - CT_THROW_H - 10;
		if (s->rcQuery[0]) {
			int qw = ui_text_width(s, s->rcQuery, 1);
			text(&col, s, qw <= w - 4 ? x + (w - qw) / 2 : x + 2, ty, s->rcQuery, RGB(0xFF, 0xFF, 0x55), 1, 1);
			ty += 16;
		}
		const char *const hints[] = {"D-pad", "picks", "A craft", "X all", s->rcQuery[0] ? "B clear" : "B close"};
		for (int i = 0; i < (int)(sizeof(hints) / sizeof(hints[0])) && ty + 8 <= limit; i++, ty += 11)
			text_center(&col, s, x + w / 2, ty, hints[i], RGB(0xD0, 0xD0, 0xD0), 1, 1);
	}
	if (ui_ct_throw_rect(s, &x, &y, &w, &h)) {
		int over = drag && target < 0 && ct_on_throw(s, s->dragX, s->dragY);
		draw_button(sf, s, x, y, w, h, "Throw", over ? 1 : drag ? 0 : 2);
	}

	if (s->ctScroll > 0 || ct_max_scroll(s) > s->ctScroll) {
		// scroll position, on the panel's outer edge
		int max = ct_max_scroll(s), total = s->ctPanelH + 2 * CT_EDGE, barH = UI_BOT_H * UI_BOT_H / total;
		int bx = left_handed(s) ? UI_BOT_W - 3 : 0, by = max ? (UI_BOT_H - barH) * s->ctScroll / max : 0;
		fill_rect(sf, bx, 0, 3, UI_BOT_H, RGB(0x20, 0x20, 0x20));
		fill_rect(sf, bx, by, 3, barH, RGB(0xC0, 0xC0, 0xC0));
	}

	if (drag) {
		int n = S - 2, ix = s->dragX - n / 2, iy = s->dragY - n / 2;
		blend_rect(sf, ix + 2, iy + 2, n, n, BLACK, 70);
		draw_ct_item(sf, s, &c->slots[s->ctPress], ix, iy, n);
	} else if (s->ctPress >= 0 && s->ctPress < c->total && c->slots[s->ctPress].id) {
		char fb[24];
		ui_ct_slot_rect(s, s->ctPress, &x, &y);
		draw_tooltip(sf, s, x - (UI_SLOT - S) / 2, y, item_name(s, c->slots[s->ctPress].id, fb, sizeof(fb)));
	}
}

// ---- controller crafting: the recipe browser on the top screen ----
#define RC_CELL 38
#define RC_GRID_X ((UI_TOP_W - UI_RC_COLS * RC_CELL) / 2)
#define RC_GRID_Y 28

static void draw_recipes_top(Surf *sf, const UiState *s)
{
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0), yellow = RGB(0xFF, 0xFF, 0x55);
	draw_dirt(sf, s, 0, 0, sf->w, sf->h, 0);
	blend_rect(sf, 0, 0, sf->w, sf->h, BLACK, 90);

	// header: title, then the search box
	text(sf, s, RC_GRID_X, 9, "Crafting", WHITE, 1, 1);
	int bx = RC_GRID_X + 70, bw = UI_TOP_W - 34 - bx, by = 4, bh = 18;   // (the battery sits top right)
	fill_rect(sf, bx, by, bw, bh, RGB(0xA0, 0xA0, 0xA0));
	fill_rect(sf, bx + 1, by + 1, bw - 2, bh - 2, BLACK);
	draw_magnifier(sf, bx + 10, by + 9, 14, grey, BLACK);
	char line[64];
	const char *q = s->rcQuery;
	if (q[0]) {
		Surf box = *sf;
		set_clip(&box, bx + 20, by, bx + bw - 4, by + bh);
		text(&box, s, bx + 22, by + 5, q, WHITE, 0, 1);
	} else {
		text(sf, s, bx + 22, by + 5, "Tap the magnifier below to search", RGB(0x70, 0x70, 0x70), 0, 1);
	}
	int pending = s->rcHave && strcmp(s->rc.query, s->rcQuery) != 0;   // the PC has not filtered yet

	int n = s->rcHave && !pending ? s->rc.count : 0;
	for (int r = 0; r < UI_RC_ROWS; r++) {
		for (int c = 0; c < UI_RC_COLS; c++) {
			int i = (s->rcTop + r) * UI_RC_COLS + c;
			int x = RC_GRID_X + c * RC_CELL, y = RC_GRID_Y + r * RC_CELL;
			draw_slot_bg(sf, s, x + 2, y + 2);
			if (i >= n) continue;
			const UiRecipe *e = &s->rc.items[i];
			UiSlot sl = {e->id, e->count, 0, e->flags};
			draw_item(sf, s, &sl, x + 3, y + 3);
		}
	}
	if (n > 0) {
		int sel = s->rcSel - s->rcTop * UI_RC_COLS;
		if (sel >= 0 && sel < UI_RC_ROWS * UI_RC_COLS) {
			int x = RC_GRID_X + (sel % UI_RC_COLS) * RC_CELL, y = RC_GRID_Y + (sel / UI_RC_COLS) * RC_CELL;
			frame_rect(sf, x, y, RC_CELL, RC_CELL, 2, yellow);
			frame_rect(sf, x + 2, y + 2, RC_CELL - 4, RC_CELL - 4, 1, BLACK);
		}
		int rows = (n + UI_RC_COLS - 1) / UI_RC_COLS;
		if (rows > UI_RC_ROWS) {
			// scroll position at the right edge
			int h = UI_RC_ROWS * RC_CELL, barH = h * UI_RC_ROWS / rows, top = h * s->rcTop / rows;
			fill_rect(sf, UI_TOP_W - 6, RC_GRID_Y, 3, h, RGB(0x20, 0x20, 0x20));
			fill_rect(sf, UI_TOP_W - 6, RC_GRID_Y + top, 3, barH, RGB(0xC0, 0xC0, 0xC0));
		}
	} else {
		const char *msg = !s->rcHave || pending ? "Looking for recipes..."
			: q[0] ? "No craftable recipe matches the search" : "Nothing you can craft with what you carry";
		int cy = RC_GRID_Y + UI_RC_ROWS * RC_CELL / 2 - 4;
		blend_rect(sf, RC_GRID_X, cy - 8, UI_RC_COLS * RC_CELL, 24, BLACK, 160);
		text_center(sf, s, UI_TOP_W / 2, cy, msg, WHITE, 1, 1);
	}

	// footer: the selected recipe, the controls
	int fy = RC_GRID_Y + UI_RC_ROWS * RC_CELL + 8;
	if (n > 0 && s->rcSel >= 0 && s->rcSel < n) {
		char fb[24];
		const UiRecipe *e = &s->rc.items[s->rcSel];
		const char *name = item_name(s, e->id, fb, sizeof(fb));
		if (e->count > 1) snprintf(line, sizeof(line), "%s x%d", name, (int)e->count);
		else snprintf(line, sizeof(line), "%s", name);
		text(sf, s, RC_GRID_X, fy, line, yellow, 1, 1);
	} else if (n == 0 && s->rcHave && !pending) {
		snprintf(line, sizeof(line), "0 recipes");
		text(sf, s, RC_GRID_X, fy, line, grey, 1, 1);
	}
	const char *hint = q[0] ? "A craft  X craft all  B clear" : "A craft  X craft all  B close";
	text(sf, s, UI_TOP_W - RC_GRID_X - ui_text_width(s, hint, 1), fy, hint, grey, 1, 1);
}

// ---- quick-command list ----
static void draw_cmd_list(Surf *sf, const UiState *s)
{
	int x, y, w, h;
	blend_rect(sf, 0, 0, UI_BOT_W, UI_BTN_Y - 2, BLACK, 120);
	for (int r = 0; ui_cmd_row_rect(s, r, &x, &y, &w, &h); r++) {
		const char *label = r == 0 ? "Type a message..." : s->set.cmds[r - 1].label;
		char fb[UI_CMD_LABEL + 1];
		if (r > 0 && !label[0]) {
			// no label: the start of the command itself
			copy_text(fb, sizeof(fb), s->set.cmds[r - 1].text);
			label = fb;
		}
		draw_button(sf, s, x, y, w, h, label, s->cmdPress == r);
	}
}

// ---- waiting screen help ----
static void draw_waiting_help(Surf *sf, const UiState *s)
{
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0), yellow = RGB(0xFF, 0xFF, 0x55);
	int cx = UI_BOT_W / 2;
	text_center(sf, s, cx, 16, "No game found yet. Check that:", yellow, 1, 1);
	text_center(sf, s, cx, 36, "- Minecraft runs with the mod installed", WHITE, 1, 1);
	text_center(sf, s, cx, 50, "- the PC and the 3DS use the same Wi-Fi", WHITE, 1, 1);
	text_center(sf, s, cx, 64, "- the PC's firewall lets Java use UDP", WHITE, 1, 1);
	text_center(sf, s, cx, 78, "  ports 8889 and 8890", WHITE, 1, 1);
	text_center(sf, s, cx, 100, "Guest networks and some routers block", grey, 1, 1);
	text_center(sf, s, cx, 114, "discovery: then enter the PC's address", grey, 1, 1);
	text_center(sf, s, cx, 128, "(mod settings > Connection on the PC).", grey, 1, 1);
	if (s->pcAddr[0]) {
		char line[48];
		snprintf(line, sizeof(line), "Calling %s...", s->pcAddr);
		text_center(sf, s, cx, 152, line, WHITE, 1, 1);
	}
	int x, y, w, h;
	ui_help_button_rect(&x, &y, &w, &h);
	draw_button(sf, s, x, y, w, h, "Enter PC address", s->helpPress ? 1 : 0);
	char line[64];
	snprintf(line, sizeof(line), "This 3DS: %s", s->ipText);
	text_center(sf, s, cx, 222, line, grey, 1, 1);
}

// ---- the map on the bottom screen (above the button bar) ----
static void draw_bottom_map(Surf *sf, const UiState *s)
{
	Surf m = *sf;
	m.h = BMAP_H;
	if (m.cy1 > m.h) m.cy1 = m.h;
	draw_map(&m, s, 0, 0.f);
	if (s->mapPress) {
		// hold ring: fills up while the stylus stays down
		uint32_t held = s->nowMs - s->mapPressAt;
		if (held > UI_WP_HOLD_MS) held = UI_WP_HOLD_MS;
		int segs = (int)(held * 16 / UI_WP_HOLD_MS);
		for (int i = 0; i < 16; i++) {
			float a = (float)i * (2.f * PI_F / 16.f);
			int x = s->mapPressX + (int)(sinf(a) * 12.f), y = s->mapPressY - (int)(cosf(a) * 12.f);
			fill_rect(&m, x - 1, y - 1, 3, 3, i < segs ? WHITE : RGB(0x30, 0x30, 0x30));
		}
	}
}

void ui_draw_bottom(const UiState *s, uint8_t *rgb)
{
	Surf surf = surf_make(rgb, UI_BOT_W, UI_BOT_H);
	Surf *sf = &surf;
	const uint32_t grey = RGB(0xA0, 0xA0, 0xA0);
	int cx = UI_BOT_W / 2;
	char line[64];

	draw_dirt(sf, s, 0, 0, sf->w, sf->h, 0);

	switch (s->mode) {
	case UI_MODE_ERROR:
		text_center(sf, s, cx, 110, "Press START to exit", WHITE, 1, 1);
		return;
	case UI_MODE_WAITING:
		if (ui_help_showing(s)) {
			draw_waiting_help(sf, s);
			return;
		}
		text_center(sf, s, cx, 84, "Start Minecraft with the Controlcraft3DS mod", WHITE, 1, 1);
		text_center(sf, s, cx, 98, "on a PC on the same Wi-Fi network.", WHITE, 1, 1);
		snprintf(line, sizeof(line), "This 3DS: %s  UDP port 8889", s->ipText);
		text_center(sf, s, cx, 130, line, grey, 1, 1);
		return;
	case UI_MODE_LEGACY:
		text_center(sf, s, cx, 110, "Keyboard / mouse mode", WHITE, 1, 1);
		return;
	case UI_MODE_CHOOSER:
		draw_chooser_bottom(sf, s);
		return;
	default:
		break;
	}

	if (s->menuOpen) {
		// a Minecraft menu replaces the inventory and the button bar
		draw_menu_bottom(sf, s);
		return;
	}
	if (s->ctOpen) {
		draw_container(sf, s);    // the container replaces the inventory and the button bar
		return;
	}

	if (ui_bottom_shows_map(s)) {
		draw_bottom_map(sf, s);
	} else if (s->haveState && (s->flags & UI_FLAG_IN_WORLD) && s->haveInv) {
		draw_inventory(sf, s);
	} else {
		const char *msg = !s->haveState ? "Connected to Minecraft..."
			: !(s->flags & UI_FLAG_IN_WORLD) ? "Not in a world" : "Loading inventory...";
		text_center(sf, s, cx, 96, msg, WHITE, 1, 1);
	}

	static const char *const labels[UI_BTN_COUNT] = {"Perspective", "Swap hands", "Drop", "Chat", "Battery saver"};
	for (int i = 0; i < UI_BTN_COUNT; i++) {
		int x, y, w, h, state = 0;
		ui_button_rect(s, i, &x, &y, &w, &h);
		uint8_t soft = ui_soft_bits(s);
		if (i == UI_BTN_PICK && (soft & UI_SOFT_PICK)) state = 1;
		if (i == UI_BTN_SWAP && (soft & UI_SOFT_SWAP)) state = 1;
		if (i == UI_BTN_DROP) {
			// while an item is carried the button is a drop target
			if (drag_active(s)) state = ui_button_at(s, s->dragX, s->dragY) == UI_BTN_DROP ? 1 : 0;
			else if (soft & UI_SOFT_DROP) state = 1;
			else if (drop_slot(s) < 0) state = 2;
		}
		if (i == UI_BTN_CHAT && s->cmdOpen) state = 1;
		draw_button(sf, s, x, y, w, h, labels[i], state);
	}
	if (s->cmdOpen) draw_cmd_list(sf, s);
	draw_drag(sf, s);
}

// =============================================================================
// Outgoing packets
// =============================================================================
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, int32_t v)
{
	uint32_t u = (uint32_t)v;
	p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}

int ui_build_action(uint8_t *out, uint8_t seq, const UiAction *act, const char *text, int textLen, int proto)
{
	int len = 8;
	memcpy(out, "3DSA", 4);
	out[4] = seq;
	out[5] = act->type;
	out[6] = act->a;
	out[7] = act->b;
	if (textLen < 0 || !text) textLen = 0;
	switch (act->type) {
	case UI_ACT_MENU_TAP:
	case UI_ACT_MENU_TEXT: {
		// protocol 4: the item index's high byte follows the layout
		int head = proto >= 4 ? 11 : 10;
		out[6] = (uint8_t)act->item;
		wr16(out + 8, act->layout);
		if (proto >= 4) out[10] = (uint8_t)(act->item >> 8);
		len = head;
		if (act->type == UI_ACT_MENU_TEXT) {
			if (textLen > UI_KB_MAX_TEXT) textLen = UI_KB_MAX_TEXT;
			out[7] = (uint8_t)textLen;
			if (textLen) memcpy(out + head, text, (size_t)textLen);
			len = head + textLen;
		}
		break;
	}
	case UI_ACT_CHAT:
		if (textLen > UI_CHAT_MAX_TEXT) textLen = UI_CHAT_MAX_TEXT;
		wr16(out + 8, act->layout);
		out[7] = (uint8_t)textLen;
		if (textLen) memcpy(out + 10, text, (size_t)textLen);
		len = 10 + textLen;
		break;
	case UI_ACT_CONTAINER:
		out[7] = 0;
		wr16(out + 8, act->layout);
		wr16(out + 10, act->s1);
		wr16(out + 12, act->s2);
		len = 14;
		break;
	case UI_ACT_RECIPE_SEARCH:
		if (textLen > UI_RC_QUERY) textLen = UI_RC_QUERY;
		out[6] = 0;
		out[7] = (uint8_t)textLen;
		wr16(out + 8, 0);
		if (textLen) memcpy(out + 10, text, (size_t)textLen);
		len = 10 + textLen;
		break;
	case UI_ACT_RECIPE_CRAFT:
		out[7] = 0;
		wr16(out + 8, act->layout);
		wr16(out + 10, act->s1);
		wr16(out + 12, act->item);
		len = 14;
		break;
	case UI_ACT_WAYPOINT:
		if (textLen > UI_WP_MAX_NAME) textLen = UI_WP_MAX_NAME;
		out[6] = 0;
		out[7] = (uint8_t)textLen;
		wr16(out + 8, 0);
		wr32(out + 10, act->x);
		wr32(out + 14, act->z);
		if (textLen) memcpy(out + 18, text, (size_t)textLen);
		len = 18 + textLen;
		break;
	default:
		break;
	}
	return len;
}
