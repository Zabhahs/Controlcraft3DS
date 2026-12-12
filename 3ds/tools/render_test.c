// Host-side render test for the 3DSPad UI (not built by the 3DS Makefile).
//
// Feeds ui.c synthetic packets built exactly per PROTOCOL.md, simulates
// stylus taps and writes the two screens as 24-bit BMP files.
//
//   gcc -O1 -Wall -Wextra -o render_test tools/render_test.c source/ui.c -lm
//   ./render_test <path to font.bin> <output directory>
//
// font.bin = Minecraft's ascii.png as 2048 bytes of 1bpp (see README of the
// task / the conversion script); it is a local test input only.

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../source/ui.h"
#include "../source/cache.h"
#include "../source/led.h"

static UiState ui;
static uint8_t helloVer;
static uint8_t top[UI_TOP_W * UI_TOP_H * 3], bot[UI_BOT_W * UI_BOT_H * 3];
static const char *outDir = ".";
static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("CHECK FAILED line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

// ---------------------------------------------------------------- BMP output
static void write_bmp(const char *name, const uint8_t *rgb, int w, int h)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.bmp", outDir, name);
	FILE *f = fopen(path, "wb");
	if (!f) { printf("cannot write %s\n", path); failures++; return; }
	int rowBytes = (w * 3 + 3) & ~3, size = 54 + rowBytes * h;
	uint8_t hdr[54] = {'B', 'M'};
	hdr[2] = (uint8_t)size; hdr[3] = (uint8_t)(size >> 8); hdr[4] = (uint8_t)(size >> 16); hdr[5] = (uint8_t)(size >> 24);
	hdr[10] = 54; hdr[14] = 40;
	hdr[18] = (uint8_t)w; hdr[19] = (uint8_t)(w >> 8);
	hdr[22] = (uint8_t)h; hdr[23] = (uint8_t)(h >> 8);
	hdr[26] = 1; hdr[28] = 24;
	fwrite(hdr, 1, 54, f);
	uint8_t *row = (uint8_t *)calloc(1, (size_t)rowBytes);
	for (int y = h - 1; y >= 0; y--) {
		for (int x = 0; x < w; x++) {
			const uint8_t *p = rgb + (y * w + x) * 3;
			row[x * 3] = p[2]; row[x * 3 + 1] = p[1]; row[x * 3 + 2] = p[0];
		}
		fwrite(row, 1, (size_t)rowBytes, f);
	}
	free(row);
	fclose(f);
	printf("wrote %s\n", path);
}

static void shot(const char *name)
{
	char n[128];
	ui_draw_top(&ui, top);
	ui_draw_bottom(&ui, bot);
	snprintf(n, sizeof(n), "%s_top", name);
	write_bmp(n, top, UI_TOP_W, UI_TOP_H);
	snprintf(n, sizeof(n), "%s_bottom", name);
	write_bmp(n, bot, UI_BOT_W, UI_BOT_H);
	ui.dirtyTop = ui.dirtyBot = 0;
}

// ------------------------------------------------------------ packet builder
static uint8_t pkt[2048];
static int pktLen;

static void pk_begin(int type) { memcpy(pkt, "3DSM", 4); pkt[4] = (uint8_t)type; pktLen = 5; }
static void pk_u8(int v) { pkt[pktLen++] = (uint8_t)v; }
static void pk_u16(int v) { pk_u8(v); pk_u8(v >> 8); }
static void pk_i32(int32_t v) { uint32_t u = (uint32_t)v; pk_u8((int)u); pk_u8((int)(u >> 8)); pk_u8((int)(u >> 16)); pk_u8((int)(u >> 24)); }
static void pk_bytes(const void *p, int n) { memcpy(pkt + pktLen, p, (size_t)n); pktLen += n; }
static void pk_str(const char *s, int n)
{
	char tmp[64];
	memset(tmp, 0, sizeof(tmp));
	strncpy(tmp, s, (size_t)n);
	pk_bytes(tmp, n);
}
static int pk_send(void)
{
	if (pktLen > UI_MAX_PACKET) { printf("packet too large: %d\n", pktLen); failures++; }
	return ui_packet(&ui, pkt, pktLen);
}

// -------------------------------------------------------------- test content
// Map colour byte = base * 4 + shade, like Minecraft's map colours.
enum { B_NONE = 0, B_GRASS = 1, B_SAND = 2, B_RED = 4, B_SNOW = 8, B_STONE = 11, B_WATER = 12, B_WOOD = 13 };
static const uint8_t baseRgb[16][3] = {
	{0, 0, 0}, {127, 178, 56}, {247, 233, 163}, {199, 199, 199}, {255, 0, 0}, {160, 160, 255}, {167, 167, 167}, {0, 124, 0},
	{255, 255, 255}, {164, 168, 184}, {151, 109, 77}, {112, 112, 112}, {64, 64, 255}, {143, 119, 72}, {255, 252, 245}, {216, 127, 51},
};

#define PLAYER_X 100   // blocks
#define PLAYER_Z (-200)

static uint32_t hash2(int x, int z)
{
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)z * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

// Returns the map colour byte and the block height (Y) of a column.
static int terrain_y(int x, int z, int *yOut)
{
	int dx = x - PLAYER_X, dz = z - PLAYER_Z, y = 64;
	int col;
	// a river south of the player, sand banks, a stone hill in the north-west
	double river = (double)PLAYER_Z + 34.0 + 10.0 * sin(x / 17.0);
	double d = fabs(z - river);
	int hx = dx + 55, hz = dz + 30;
	double hill = 18.0 - sqrt((double)(hx * hx + hz * hz));
	if (dx >= 0 && dx <= 1 && dz <= -6 && dz >= -40) col = B_SNOW * 4 + 2;        // stripe going NORTH (-Z)
	else if (dz >= 0 && dz <= 1 && dx >= 6 && dx <= 40) col = B_RED * 4 + 2;      // stripe going EAST (+X)
	else if (dx >= -30 && dx < -24 && dz >= 8 && dz < 14) { col = 15 * 4 + 2; y = 64 + 30; }  // orange tower
	else if (dx >= 24 && dx < 30 && dz >= 8 && dz < 14) { col = 9 * 4 + 2; y = 64 - 30; }     // grey-blue pit
	else if (d < 6.0) { col = B_WATER * 4 + (d < 3.0 ? 0 : 1) + (int)(hash2(x, z) % 2); y = 56; }
	else if (d < 9.0) { col = B_SAND * 4 + 1 + (int)(hash2(x, z) % 2); y = 61; }
	else if (hill > 0.0) { y = 64 + (int)(hill * 2.0); col = B_STONE * 4 + (int)(hash2(x, z) % 3); }
	else if (dx >= 30 && dx < 38 && dz >= -24 && dz < -17) { col = B_WOOD * 4 + 1; y = 70; } // a house
	else col = B_GRASS * 4 + (int)(hash2(x, z) % 3);
	if (yOut) *yOut = y;
	return col;
}

static void send_palette(void)
{
	static const int shade[4] = {180, 220, 255, 135};
	pk_begin(2);
	for (int i = 0; i < 256; i++) {
		int b = i >> 2;
		for (int k = 0; k < 3; k++) pk_u8(b < 16 ? baseRgb[b][k] * shade[i & 3] / 255 : (i * 7 + k * 60) & 255);
	}
	CHECK(pk_send() == 2);
}

static int floordiv(int a, int b) { return (a >= 0) ? a / b : -((-a + b - 1) / b); }

static void send_chunks(int epoch)
{
	int pcx = floordiv(PLAYER_X, 16), pcz = floordiv(PLAYER_Z, 16);
	int inPkt = 0, total = 0;
	for (int cz = pcz - 7; cz <= pcz + 7; cz++) {
		for (int cx = pcx - 7; cx <= pcx + 7; cx++) {
			// leave a hole (never-received chunks) in the north-east corner
			if (cx - pcx >= 4 && cz - pcz <= -3) continue;
			if (inPkt == 0) { pk_begin(4); pk_u16(epoch); pk_u8(0); }
			uint8_t hgt[256];
			pk_i32(cx); pk_i32(cz);
			for (int z = 0; z < 16; z++)
				for (int x = 0; x < 16; x++) {
					int y, hb;
					pk_u8(terrain_y(cx * 16 + x, cz * 16 + z, &y));
					hb = (y + 64) / 2;
					hgt[z * 16 + x] = (uint8_t)(hb < 0 ? 0 : hb > 255 ? 255 : hb);
				}
			pk_bytes(hgt, 256);
			inPkt++; total++;
			if (inPkt == 2) { pkt[7] = 2; CHECK(pk_send() == 4); inPkt = 0; }
		}
	}
	if (inPkt) { pkt[7] = (uint8_t)inPkt; CHECK(pk_send() == 4); }
	printf("sent %d chunks\n", total);
}

typedef struct { double x, z; const char *name; } Other;

static void send_state(int flags, int epoch, double x, double z, int y, int yaw, int health, int food, int sel,
	const Other *others, int n)
{
	pk_begin(3);
	pk_u8(flags); pk_u16(epoch);
	pk_i32((int32_t)floor(x * 16.0)); pk_i32((int32_t)floor(z * 16.0));
	pk_u16(y & 0xFFFF);
	pk_u8(yaw); pk_u8(health); pk_u8(food); pk_u8(sel); pk_u8(n);
	for (int i = 0; i < n; i++) {
		pk_i32((int32_t)floor(others[i].x * 16.0)); pk_i32((int32_t)floor(others[i].z * 16.0));
		pk_str(others[i].name, 16);
	}
	CHECK(pk_send() == 3);
}

typedef struct { int id, count, damage, flags; } TestSlot;
static TestSlot inv[UI_SLOTS];

static void send_inventory(void)
{
	pk_begin(5);
	for (int i = 0; i < UI_SLOTS; i++) { pk_u16(inv[i].id); pk_u8(inv[i].count); pk_u8(inv[i].damage); pk_u8(inv[i].flags); }
	CHECK(pk_send() == 5);
}

// Simple recognisable 16x16 icons.
static void send_icon(int id, const char *name, int kind, int r, int g, int b)
{
	pk_begin(6);
	pk_u16(id);
	for (int y = 0; y < 16; y++) {
		for (int x = 0; x < 16; x++) {
			int a = 0, k = 255;
			switch (kind) {
			case 0: a = 1; k = (x == 0 || y == 0) ? 255 : (x == 15 || y == 15) ? 150 : 200 + (int)(hash2(x + id, y) % 40) - 20; break; // block
			case 1: // sword: diagonal blade, hilt bottom-left
				if (abs((15 - x) - y) <= 1 && x >= 4) { a = 1; k = (15 - x) == y ? 255 : 190; }
				if (x + y >= 17 && x + y <= 19 && abs(x - (y - 7)) <= 3) { a = 1; k = 110; }
				if (x <= 3 && y >= 12 && abs((15 - x) - y) <= 1) { a = 1; k = 90; }
				break;
			case 2: { int dx = 2 * x - 15, dy = 2 * y - 15, d = dx * dx + dy * dy; if (d < 190) { a = 1; k = d < 60 ? 255 : d < 130 ? 215 : 160; } } break; // ball
			case 3: // pickaxe-ish
				if (abs(x - (15 - y)) <= 0 && x <= 11) { a = 1; k = 120; }
				if ((y == 2 || y == 3) && x >= 5 && x <= 13) { a = 1; k = 255; }
				if ((x == 12 || x == 13) && y >= 2 && y <= 10) { a = 1; k = 210; }
				break;
			default: // helmet
				if (y >= 3 && y <= 11 && x >= 2 && x <= 13 && !(y >= 8 && x >= 5 && x <= 10)) { a = 1; k = y == 3 ? 255 : 200; }
				break;
			}
			pk_u8(r * k / 255); pk_u8(g * k / 255); pk_u8(b * k / 255); pk_u8(a ? 255 : 0);
		}
	}
	pk_str(name, 32);
	CHECK(pk_send() == 6);
}

static UiAction tap(int x, int y)
{
	// buttons and menus act on touch-down or release, inventory slots on release;
	// never both, and never while the stylus just rests
	UiAction a, b, c;
	ui_touch(&ui, 1, x, y, &a);
	ui_touch(&ui, 1, x, y, &b);
	CHECK(b.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &c);
	CHECK(a.type == UI_ACT_NONE || c.type == UI_ACT_NONE);
	return a.type != UI_ACT_NONE ? a : c;
}

// Lets a Perspective / Swap hands tap run out (two packets, 250 ms).
static void finish_soft_tap(void)
{
	ui_soft_sent(&ui);
	ui_soft_sent(&ui);
	ui_tick(&ui, ui.nowMs + UI_SOFT_HOLD_MS);
	CHECK(!ui_soft_pending(&ui) && ui_soft_bits(&ui) == ui.soft);
}

static UiAction tap_slot(int slot)
{
	int x, y;
	ui_slot_rect(&ui, slot, &x, &y);
	CHECK(ui_slot_at(&ui, x + 17, y + 17) == slot);
	return tap(x + 17, y + 17);
}

// ------------------------------------------------------------------- menus
typedef struct {
	int kind, flags;
	int tx, ty, tw, th;     // top rect (GUI units)
	int bx, by, bw, bh;     // bottom rect (canvas pixels)
	int value;
	const char *label;
} MI;

// Sends items [first, first+count) of a menu as one MENU packet.
static int send_menu(int rev, int layout, int flags, int guiW, int guiH, int canvasH, const char *title,
	const MI *items, int total, int first, int count)
{
	pk_begin(7);
	pk_u16(rev); pk_u16(layout); pk_u8(flags); pk_u8(total); pk_u8(first); pk_u8(count);
	pk_u16(guiW); pk_u16(guiH); pk_u16(canvasH);
	pk_u8((int)strlen(title)); pk_bytes(title, (int)strlen(title));
	for (int i = first; i < first + count; i++) {
		const MI *m = &items[i];
		pk_u8(m->kind); pk_u8(m->flags);
		pk_u16(m->tx & 0xFFFF); pk_u16(m->ty & 0xFFFF); pk_u16(m->tw); pk_u16(m->th);
		pk_u16(m->bx); pk_u16(m->by); pk_u16(m->bw); pk_u16(m->bh);
		pk_u8(m->value);
		pk_u8((int)strlen(m->label)); pk_bytes(m->label, (int)strlen(m->label));
	}
	return pk_send();
}

static const MI titleMenu[] = {
	{1, 3, 140, 115, 200, 20, 10, 20, 300, 36, 0, "Singleplayer"},          // focused
	{1, 1, 140, 139, 200, 20, 10, 62, 300, 36, 0, "Multiplayer"},
	{1, 1, 140, 163, 200, 20, 10, 104, 300, 36, 0, "Minecraft Realms"},
	{1, 1, 140, 199, 98, 20, 10, 150, 146, 36, 0, "Options..."},
	{1, 1, 242, 199, 98, 20, 164, 150, 146, 36, 0, "Quit Game"},
	{1, 1, 116, 199, 20, 20, 10, 196, 36, 36, 0, ""},                       // language icon button
	{1, 1, 344, 199, 20, 20, 274, 196, 36, 36, 0, ""},                      // accessibility icon button
	{4, 0, 2, 260, 100, 9, 56, 210, 208, 10, 0, "Minecraft 26.3"},
};
static const MI worldMenu[] = {
	{3, 1, 140, 22, 200, 20, 10, 8, 296, 28, 0, "New W"},
	{5, 1, 105, 48, 270, 32, 10, 44, 296, 40, 0, "New World\nSurvival Mode, 26.3"},
	{5, 5, 105, 84, 270, 32, 10, 88, 296, 40, 0, "Creative Test\nCreative Mode, Cheats, 26.3"},   // selected
	{5, 1, 105, 120, 270, 32, 10, 132, 296, 40, 0, "Hardcore Run 7\nHardcore Mode!, 26.3"},
	{5, 1, 105, 156, 270, 32, 10, 176, 296, 40, 0, "Skyblock\nSurvival Mode, 26.2"},
	{5, 9, 105, 192, 270, 32, 10, 220, 296, 40, 0, "Old Base\nSurvival Mode, 1.21.4"},            // hidden on the PC
	{5, 9, 105, 228, 270, 32, 10, 264, 296, 40, 0, "A world with a really long name that will not fit here\nAdventure Mode"},
	{1, 1, 86, 218, 150, 20, 10, 312, 146, 32, 0, "Play Selected World"},
	{1, 1, 244, 218, 150, 20, 160, 312, 146, 32, 0, "Create New World"},
	{1, 0, 86, 242, 72, 20, 10, 350, 96, 32, 0, "Edit"},                                           // inactive
	{1, 0, 162, 242, 72, 20, 110, 350, 96, 32, 0, "Delete"},
	{1, 1, 322, 242, 72, 20, 210, 350, 96, 32, 0, "Cancel"},
};
static const MI optionsMenu[] = {
	{2, 1, 85, 50, 150, 20, 10, 16, 300, 36, 100, "FOV: 70"},
	{2, 1, 245, 50, 150, 20, 10, 58, 300, 36, 128, "Music: 50%"},
	{2, 0, 85, 74, 150, 20, 10, 100, 300, 36, 255, "Realms Notifications: ON"},                    // inactive slider
	{1, 1, 245, 74, 150, 20, 10, 142, 146, 36, 0, "Skin Customization..."},
	{1, 3, 85, 98, 150, 20, 164, 142, 146, 36, 0, "Controls..."},                                  // focused
	{1, 1, 140, 240, 200, 20, 60, 190, 200, 36, 0, "Done"},
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

// --------------------------------------------------- drag and drop, soft taps
static void test_drag(void)
{
	UiAction a;
	int x0, y0, x1, y1, bx, by, bw, bh;
	uint32_t t = 50000;
	ui_tick(&ui, t);
	CHECK(ui.selSlot == -1 && ui.pressSlot == -1 && !ui.dragging);
	CHECK(inv[2].id == 1 && inv[22].id == 0 && inv[3].id == 2 && inv[9].id != 0 && inv[10].id != 0 && inv[23].id == 0);

	// ---- drag slot 2 (stone x64) onto the empty slot 22: swap on release, nothing before ----
	ui_slot_rect(&ui, 2, &x0, &y0);
	ui_slot_rect(&ui, 22, &x1, &y1);
	ui.dirtyBot = 0;
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	CHECK(a.type == UI_ACT_NONE && ui.pressSlot == 2 && !ui.dragging && !ui.dirtyBot);
	ui_touch(&ui, 1, x0 + 21, y0 + 12, &a);             // 5 px: still a tap
	CHECK(a.type == UI_ACT_NONE && !ui.dragging && !ui.dirtyBot);
	ui_touch(&ui, 1, x0 + 17, y0 + 10, &a);             // 7 px: a drag
	CHECK(a.type == UI_ACT_NONE && ui.dragging && ui.dirtyBot && ui.selSlot == -1);
	ui.dirtyBot = 0;
	ui_touch(&ui, 1, x0 + 17, y0 + 10, &a);             // stylus at rest: no redraw
	CHECK(!ui.dirtyBot);
	ui_touch(&ui, 1, x0 + 18, y0 + 10, &a);             // one pixel: redraw
	CHECK(ui.dirtyBot && a.type == UI_ACT_NONE);
	ui_touch(&ui, 1, 150, 112, &a);                     // on the way, between slots
	CHECK(a.type == UI_ACT_NONE);
	ui_draw_bottom(&ui, bot);
	write_bmp("60_drag_in_progress_bottom", bot, UI_BOT_W, UI_BOT_H);
	{
		// the source slot is drawn empty, the stack is under the stylus
		static uint8_t idle[UI_BOT_W * UI_BOT_H * 3];
		int rx0, ry0, rx1, ry1;
		UiState *u = &ui;
		uint8_t d = u->dragging;
		u->dragging = 0;
		ui_draw_bottom(&ui, idle);
		u->dragging = d;
		CHECK(ui_diff_rect(bot, idle, UI_BOT_W, UI_BOT_H, &rx0, &ry0, &rx1, &ry1));
		CHECK(rx0 <= x0 + 8 && ry0 <= 112 - 16 && rx1 >= 150 + 12 && ry1 >= y0 + 20);
	}
	ui_touch(&ui, 1, x1 + 17, y1 + 17, &a);
	CHECK(a.type == UI_ACT_NONE);
	ui_draw_bottom(&ui, bot);
	write_bmp("60b_drag_over_slot_bottom", bot, UI_BOT_W, UI_BOT_H);
	CHECK(bot[(y1 * UI_BOT_W + x1 + 10) * 3] == 255);   // target slot framed white
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_SWAP && a.a == 2 && a.b == 22 && ui.selSlot == -1 && !ui.dragging && ui.pressSlot == -1);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE);

	// ---- drag slot 3 onto the Drop button: action 3 for the source slot ----
	ui_slot_rect(&ui, 3, &x0, &y0);
	ui_button_rect(&ui, UI_BTN_DROP, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	ui_touch(&ui, 1, x0 + 30, y0 + 30, &a);
	ui_touch(&ui, 1, bx + bw / 2, by + bh / 2, &a);
	CHECK(a.type == UI_ACT_NONE && ui.dragging);
	ui_draw_bottom(&ui, bot);
	write_bmp("60c_drag_over_drop_bottom", bot, UI_BOT_W, UI_BOT_H);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_DROP && a.a == 3 && a.b == 0 && ui.selSlot == -1);   // dragged there: the whole stack
	CHECK(!(ui_soft_bits(&ui) & UI_SOFT_DROP));

	// ---- dragged off to nowhere: the item is just selected (as a tap would) ----
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	ui_touch(&ui, 1, 200, 6, &a);                       // the panel's title strip: no slot, no button
	CHECK(ui.dragging && ui_slot_at(&ui, 200, 6) < 0 && ui_button_at(&ui, 200, 6) < 0);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == 3);
	a = tap_slot(3);                                    // tap it again: hotbar select, deselect
	CHECK(a.type == UI_ACT_SELECT && a.a == 3 && ui.selSlot == -1);

	// ---- tap, then a wobbly second "tap" that leaves the slot and comes back: still a swap ----
	a = tap_slot(9);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == 9);
	ui_slot_rect(&ui, 10, &x0, &y0);
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	ui_touch(&ui, 1, x0 + 17, y0 + 27, &a);             // 10 px inside the slot: counts as a drag
	CHECK(ui.dragging && ui.selSlot == 9);
	ui_touch(&ui, 1, x0 + 16, y0 + 18, &a);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_SWAP && a.a == 9 && a.b == 10 && ui.selSlot == -1);

	// ---- an empty slot cannot be picked up ----
	ui_slot_rect(&ui, 22, &x0, &y0);
	ui_slot_rect(&ui, 23, &x1, &y1);
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	ui_touch(&ui, 1, x1 + 17, y1 + 17, &a);
	CHECK(!ui.dragging);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == -1);

	// ---- the inventory becomes unavailable while an item is carried: nothing is sent ----
	ui_slot_rect(&ui, 2, &x0, &y0);
	ui_touch(&ui, 1, x0 + 17, y0 + 17, &a);
	ui_touch(&ui, 1, x0 + 60, y0 - 40, &a);
	CHECK(ui.dragging);
	send_state(1, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, NULL, 0);
	ui_touch(&ui, 1, x0 + 61, y0 - 40, &a);
	CHECK(!ui.dragging && ui.pressSlot == -1);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == -1);
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, NULL, 0);

	// ---- a short tap on Perspective / Swap hands is reported for 250 ms and two packets ----
	for (int which = 0; which < 2; which++) {
		int btn = which ? UI_BTN_SWAP : UI_BTN_PICK;
		uint8_t bit = which ? UI_SOFT_SWAP : UI_SOFT_PICK;
		t += 10000;
		ui_tick(&ui, t);
		ui_button_rect(&ui, btn, &bx, &by, &bw, &bh);
		CHECK(ui_button_at(&ui, bx, by) == btn && ui_button_at(&ui, bx + bw - 1, by + bh - 1) == btn && ui_button_at(&ui, bx + bw / 2, by + bh / 2) == btn);
		ui_touch(&ui, 1, bx + bw / 2, by + bh / 2, &a);
		CHECK(a.type == UI_ACT_NONE && ui.soft == bit && ui_soft_bits(&ui) == bit && ui_soft_pending(&ui));
		ui_touch(&ui, 0, 0, 0, &a);                     // lifted within the same poll
		CHECK(ui.soft == 0 && ui_soft_bits(&ui) == bit);
		ui_soft_sent(&ui);
		ui_tick(&ui, t + 1000);                         // long ago, but only one packet went out
		CHECK(ui_soft_bits(&ui) == bit);
		ui_tick(&ui, t);
		ui_soft_sent(&ui);
		ui_tick(&ui, t + UI_SOFT_HOLD_MS - 1);          // two packets, but not 250 ms yet
		CHECK(ui_soft_bits(&ui) == bit && ui_soft_pending(&ui));
		ui.dirtyBot = 0;
		ui_tick(&ui, t + UI_SOFT_HOLD_MS);
		CHECK(ui_soft_bits(&ui) == 0 && !ui_soft_pending(&ui) && ui.dirtyBot);
	}
	// held longer than that: reported for as long as it is held
	t += 10000;
	ui_tick(&ui, t);
	ui_button_rect(&ui, UI_BTN_PICK, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, bx + 5, by + 5, &a);
	ui_soft_sent(&ui); ui_soft_sent(&ui);
	ui_tick(&ui, t + 2000);
	ui_touch(&ui, 1, bx + 5, by + 5, &a);
	CHECK(ui_soft_bits(&ui) == UI_SOFT_PICK && !ui_soft_pending(&ui));
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(ui_soft_bits(&ui) == 0);
	// the labels fit their buttons
	{
		static const char *const names[UI_BTN_COUNT] = {"Perspective", "Swap hands", "Drop", "Chat", "Battery saver"};
		int prevEnd = 0;
		for (int i = 0; i < UI_BTN_COUNT; i++) {
			ui_button_rect(&ui, i, &bx, &by, &bw, &bh);
			printf("button %-13s text %d px in %d px\n", names[i], ui_text_width(&ui, names[i], 1), bw);
			CHECK(ui_text_width(&ui, names[i], 1) <= bw - 8);
			CHECK(bx >= prevEnd && bx + bw <= UI_BOT_W && bw >= 44 && bh >= 30);   // no overlap, on screen, tappable
			prevEnd = bx + bw;
		}
	}
	ui_draw_bottom(&ui, bot);
	write_bmp("61_button_row_bottom", bot, UI_BOT_W, UI_BOT_H);

	// ---- Drop button: one action (b = 1) per press, soft bit4 while it is held ----
	{
		uint8_t out[UI_ACTION_MAX];
		t += 10000;
		ui_tick(&ui, t);
		ui_button_rect(&ui, UI_BTN_DROP, &bx, &by, &bw, &bh);
		a = tap_slot(9);                                // select a stack in the main inventory
		CHECK(a.type == UI_ACT_NONE && ui.selSlot == 9);
		ui_touch(&ui, 1, bx + bw / 2, by + bh / 2, &a); // stylus down: acts at once
		CHECK(a.type == UI_ACT_DROP && a.a == 9 && a.b == 1 && ui.selSlot == 9);
		CHECK(ui.soft == UI_SOFT_DROP && ui_soft_bits(&ui) == UI_SOFT_DROP);
		CHECK(ui_build_action(out, 7, &a, NULL, 0, 3) == 8 && memcmp(out, "3DSA\x07\x03\x09\x01", 8) == 0);
		ui_draw_bottom(&ui, bot);
		write_bmp("62_drop_held_bottom", bot, UI_BOT_W, UI_BOT_H);
		for (int k = 0; k < 30; k++) {                  // held for a long time: nothing more from the 3DS
			ui_soft_sent(&ui);
			ui_tick(&ui, t + 100 * (uint32_t)k);
			ui_touch(&ui, 1, bx + bw / 2 + (k & 1), by + bh / 2, &a);
			CHECK(a.type == UI_ACT_NONE && ui_soft_bits(&ui) == UI_SOFT_DROP);
		}
		ui_touch(&ui, 0, 0, 0, &a);                     // lift: the bit goes at once
		CHECK(a.type == UI_ACT_NONE && ui_soft_bits(&ui) == 0 && ui.selSlot == 9);

		// a quick tap: the bit is kept for two packets and no longer (no 250 ms stretch)
		t += 10000;
		ui_tick(&ui, t);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_DROP && a.a == 9 && a.b == 1);
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(a.type == UI_ACT_NONE && ui.soft == 0 && ui_soft_bits(&ui) == UI_SOFT_DROP && ui_soft_pending(&ui));
		ui_soft_sent(&ui);
		CHECK(ui_soft_bits(&ui) == UI_SOFT_DROP);
		ui_soft_sent(&ui);
		CHECK(ui_soft_bits(&ui) == 0 && !ui_soft_pending(&ui));

		// slide off: the bit clears and does not come back when sliding on again
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_DROP && ui.soft == UI_SOFT_DROP);
		ui_touch(&ui, 1, bx + 5, by - 60, &a);
		CHECK(a.type == UI_ACT_NONE && ui.soft == 0);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_NONE && ui.soft == 0);
		ui_touch(&ui, 0, 0, 0, &a);
		ui_soft_sent(&ui); ui_soft_sent(&ui);
		CHECK(ui_soft_bits(&ui) == 0);

		// nothing selected: the hotbar slot in the hand (slot 2 per STATE)
		a = tap_slot(9);
		CHECK(ui.selSlot == -1 && ui.hotbarSel == 2 && inv[2].id != 0);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_DROP && a.a == 2 && a.b == 1 && ui.soft == UI_SOFT_DROP && ui.selSlot == -1);
		// a menu opening takes the bit away
		CHECK(send_menu(60, 70, 1, 480, 270, 240, "Game Menu", titleMenu, 1, 0, 1) == 7);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(ui_menu_active(&ui) && ui_soft_bits(&ui) == 0 && a.type == UI_ACT_NONE);
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(send_menu(61, 70, 0, 480, 270, 0, "", titleMenu, 0, 0, 0) == 7);
		ui_touch(&ui, 0, 0, 0, &a);
		// battery saver too
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_DROP && ui.soft == UI_SOFT_DROP);
		ui_set_saver(&ui, 1);
		CHECK(ui_soft_bits(&ui) == UI_SOFT_SAVER);
		ui_set_saver(&ui, 0);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);            // same press continues: no bit, no action
		CHECK(a.type == UI_ACT_NONE && ui_soft_bits(&ui) == 0);
		ui_touch(&ui, 0, 0, 0, &a);

		// empty hand and nothing selected: the button does nothing (and is drawn disabled)
		send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 4, NULL, 0);   // hotbar slot 4 is empty
		CHECK(ui.hotbarSel == 4 && inv[4].id == 0);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_NONE && ui_soft_bits(&ui) == 0);
		ui_touch(&ui, 0, 0, 0, &a);
		// inventory unavailable: nothing either
		send_state(1, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, NULL, 0);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(a.type == UI_ACT_NONE && ui_soft_bits(&ui) == 0);
		ui_touch(&ui, 0, 0, 0, &a);
		send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, NULL, 0);
	}

	// ---- Chat button: asks main.c for the keyboard once; the typed line goes out as action 6 ----
	CHECK(!ui_take_chat_request(&ui));
	ui_button_rect(&ui, UI_BTN_CHAT, &bx, &by, &bw, &bh);
	a = tap(bx + bw / 2, by + bh / 2);
	CHECK(a.type == UI_ACT_NONE && ui.soft == 0 && !ui.saver);
	CHECK(ui_take_chat_request(&ui) == 1 && ui_take_chat_request(&ui) == 0);
	{
		uint8_t out[UI_ACTION_MAX + 8];
		static const char line[] = "/time set day";
		char big[200];
		UiAction chat = {.type = UI_ACT_CHAT};
		memset(out, 0xEE, sizeof(out));
		int n = ui_build_action(out, 0x5A, &chat, line, 13, 3);
		CHECK(n == 23 && memcmp(out, "3DSA", 4) == 0 && out[4] == 0x5A && out[5] == 6 && out[6] == 0 && out[7] == 13
			&& out[8] == 0 && out[9] == 0 && memcmp(out + 10, line, 13) == 0 && out[23] == 0xEE);
		memset(big, 'x', sizeof(big));
		memset(out, 0xEE, sizeof(out));
		n = ui_build_action(out, 1, &chat, big, 200, 3);            // never more than 120 bytes of text
		CHECK(UI_ACTION_MAX == 131 && n == 130 && out[7] == 120 && out[129] == 'x' && out[130] == 0xEE);
		UiAction text = {.type = UI_ACT_MENU_TEXT, .a = 3, .item = 3, .layout = 7};
		n = ui_build_action(out, 2, &text, big, 200, 3);            // menu text boxes keep their 64
		CHECK(n == 74 && out[5] == 5 && out[6] == 3 && out[7] == 64 && out[8] == 7);
	}
	ui_set_saver(&ui, 1);                                       // no chat from battery saver
	ui.chatWanted = 1;
	CHECK(ui_take_chat_request(&ui) == 0);
	ui_set_saver(&ui, 0);
	ui_tick(&ui, 0);
}

static void stereo_pair(const char *name)
{
	static uint8_t eyeL[UI_TOP_W * UI_TOP_H * 3], eyeR[UI_TOP_W * UI_TOP_H * 3], pair[2 * UI_TOP_W * UI_TOP_H * 3];
	ui_draw_top_eye(&ui, eyeL, -1, 1.0f);
	ui_draw_top_eye(&ui, eyeR, +1, 1.0f);
	for (int y = 0; y < UI_TOP_H; y++) {
		memcpy(pair + y * 2 * UI_TOP_W * 3, eyeL + y * UI_TOP_W * 3, UI_TOP_W * 3);
		memcpy(pair + (y * 2 * UI_TOP_W + UI_TOP_W) * 3, eyeR + y * UI_TOP_W * 3, UI_TOP_W * 3);
	}
	write_bmp(name, pair, 2 * UI_TOP_W, UI_TOP_H);
}

// leftmost column in row y whose pixel is pure white, -1 if none
static int first_white(const uint8_t *img, int y)
{
	for (int x = 0; x < UI_TOP_W; x++) {
		const uint8_t *p = img + (y * UI_TOP_W + x) * 3;
		if (p[0] == 255 && p[1] == 255 && p[2] == 255) return x;
	}
	return -1;
}

static void test_menus(void)
{
	UiAction a;
	uint8_t out[UI_ACTION_MAX];
	int item, n;
	uint16_t layout;
	const char *text, *title;
	uint32_t t = 100000;

	// Out of a world, connected.
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	ui_tick(&ui, t);
	send_state(0, 8, 0, 0, 0, 0, 0, 0, 0, NULL, 0);
	CHECK(!ui_menu_active(&ui) && !ui_top_wants_stereo(&ui));

	// ---- (a) title screen ----
	CHECK(send_menu(1, 10, 1, 480, 270, 240, "Minecraft", titleMenu, COUNT(titleMenu), 0, COUNT(titleMenu)) == 7);
	CHECK(ui_menu_active(&ui) && ui_top_wants_stereo(&ui) && ui.dirtyTop && ui.dirtyBot);
	shot("20_menu_title");
	stereo_pair("20b_menu_title_stereo_left_right_top");
	{
		// focused button (white outline) is 4 px in front, i.e. left eye +4, right eye -4
		static uint8_t eyeL[UI_TOP_W * UI_TOP_H * 3], eyeR[UI_TOP_W * UI_TOP_H * 3];
		ui_draw_top(&ui, top);
		ui_draw_top_eye(&ui, eyeL, -1, 1.0f);
		ui_draw_top_eye(&ui, eyeR, +1, 1.0f);
		int row = 240 * 115 / 270 + 7 + 5;   // inside the Singleplayer button, below its top edge
		int m = first_white(top, row), l = first_white(eyeL, row), r = first_white(eyeR, row);
		printf("focused button left edge: mono %d, left eye %d, right eye %d (row %d)\n", m, l, r, row);
		CHECK(m >= 0 && l == m + 4 && r == m - 4);
	}

	// tap "Multiplayer" (item 1): action 4, a = 1, b = fraction, layout 10
	ui_touch(&ui, 1, 10 + 150, 62 + 18, &a);
	CHECK(a.type == UI_ACT_NONE && ui.mtActive);
	ui_draw_bottom(&ui, bot);
	write_bmp("20c_menu_title_pressed_bottom", bot, UI_BOT_W, UI_BOT_H);
	ui_touch(&ui, 1, 10 + 152, 62 + 20, &a);          // 2 px wobble is still a tap
	CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 1 && a.b == 152 * 255 / 299 && a.layout == 10);
	n = ui_build_action(out, 7, &a, NULL, 0, 3);
	{
		const uint8_t want[10] = {'3', 'D', 'S', 'A', 7, 4, 1, (uint8_t)(152 * 255 / 299), 10, 0};
		CHECK(n == 10 && memcmp(out, want, 10) == 0);
	}
	// the label and the background are not tappable
	ui_touch(&ui, 1, 100, 214, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 1, 318, 5, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE);
	// old-style actions still build as 8 bytes
	{
		UiAction sw = {.type = UI_ACT_SWAP, .a = 3, .b = 9};
		const uint8_t want[8] = {'3', 'D', 'S', 'A', 200, 1, 3, 9};
		CHECK(ui_build_action(out, 200, &sw, NULL, 0, 3) == 8 && memcmp(out, want, 8) == 0);
	}

	// ---- (c) options, sent in 2 parts: nothing changes until it is complete ----
	ui.dirtyTop = ui.dirtyBot = 0;
	CHECK(send_menu(2, 11, 1, 480, 270, 240, "Options", optionsMenu, COUNT(optionsMenu), 0, 3) == 7);
	CHECK(ui.menu.rev == 1 && ui.menu.layout == 10 && !ui.dirtyTop && !ui.dirtyBot);
	CHECK(strcmp(ui.menu.title, "Minecraft") == 0);
	CHECK(send_menu(2, 11, 1, 480, 270, 240, "Options", optionsMenu, COUNT(optionsMenu), 3, 3) == 7);
	CHECK(ui.menu.rev == 2 && ui.menu.layout == 11 && ui.menu.total == 6 && ui.dirtyTop && ui.dirtyBot);
	CHECK(strcmp(ui.menu.items[4].label, "Controls...") == 0 && ui.menuFocus == 4);
	shot("22_menu_options");
	stereo_pair("22b_menu_options_stereo_left_right_top");

	// slider: horizontal drag, at most one action per 100 ms, one more on release
	ui_tick(&ui, t += 1000);
	ui_touch(&ui, 1, 60, 30, &a);
	CHECK(a.type == UI_ACT_NONE);
	ui_tick(&ui, t += 16);
	ui_touch(&ui, 1, 100, 31, &a);                    // > 6 px sideways: slider drag, first action
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 0 && a.b == (100 - 14) * 255 / 292 && a.layout == 11);
	CHECK(ui.sliderIdx == 0 && ui.sliderVal == a.b);
	int sent = 0;
	for (int i = 1; i <= 12; i++) {                   // 12 polls of 16 ms = 192 ms, moving all the time
		ui_tick(&ui, t += 16);
		ui_touch(&ui, 1, 100 + i * 10, 31, &a);
		if (a.type != UI_ACT_NONE) sent++;
	}
	printf("slider drag: %d actions in 192 ms\n", sent);
	CHECK(sent == 1 && ui.sliderVal == (220 - 14) * 255 / 292);
	ui_draw_bottom(&ui, bot);
	write_bmp("22c_menu_options_slider_drag_bottom", bot, UI_BOT_W, UI_BOT_H);
	ui_tick(&ui, t += 16);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 0 && a.b == (220 - 14) * 255 / 292);
	CHECK(ui.sliderIdx == 0);                         // local value stays until the PC confirms
	// a tap on a slider jumps there; an inactive slider does nothing
	ui_touch(&ui, 1, 160, 70, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 1 && a.b == (160 - 14) * 255 / 292);
	ui_touch(&ui, 1, 160, 110, &a); ui_touch(&ui, 1, 220, 110, &a); CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &a); CHECK(a.type == UI_ACT_NONE);

	// ---- (b) select world: taller than the screen ----
	CHECK(send_menu(3, 12, 1, 480, 270, 390, "Select World", worldMenu, COUNT(worldMenu), 0, 6) == 7);
	CHECK(send_menu(3, 12, 1, 480, 270, 390, "Select World", worldMenu, COUNT(worldMenu), 6, 6) == 7);
	CHECK(ui.menu.rev == 3 && ui.menuScroll == 0 && ui.sliderIdx == -1);
	shot("21_menu_worlds");
	// drag up by 100 px: scrolls, no tap
	ui_touch(&ui, 1, 150, 200, &a);
	for (int y = 190; y >= 100; y -= 10) { ui_touch(&ui, 1, 150, y, &a); CHECK(a.type == UI_ACT_NONE); }
	CHECK(ui.menuScroll == 100 && ui.mtMode == 1);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE && ui.menuScroll == 100);
	ui_draw_bottom(&ui, bot);
	write_bmp("21b_menu_worlds_scrolled_bottom", bot, UI_BOT_W, UI_BOT_H);
	// tap a list row while scrolled: row 3 is at canvas y 132..171 = screen 32..71
	ui_touch(&ui, 1, 40, 50, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 3 && a.layout == 12);
	// inactive button: nothing
	ui_touch(&ui, 1, 40, 350 - 100 + 10, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE);
	// scroll is clamped
	ui_touch(&ui, 1, 150, 230, &a);
	for (int y = 220; y >= 0; y -= 20) ui_touch(&ui, 1, 150, y, &a);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(ui.menuScroll == 150);
	// same layout, focus moves to the text box (item 0, top of the canvas): scroll follows
	{
		MI moved[COUNT(worldMenu)];
		memcpy(moved, worldMenu, sizeof(moved));
		moved[0].flags |= 2;
		CHECK(send_menu(4, 12, 1, 480, 270, 390, "Select World", moved, COUNT(moved), 0, 6) == 7);
		CHECK(send_menu(4, 12, 1, 480, 270, 390, "Select World", moved, COUNT(moved), 6, 6) == 7);
		CHECK(ui.menu.rev == 4 && ui.menuFocus == 0 && ui.menuScroll == 4);
	}
	// text box: tap raises the keyboard request (no action yet)
	CHECK(!ui_take_keyboard_request(&ui, &item, &layout, &text, &title));
	ui_touch(&ui, 1, 100, 8 - 4 + 10, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE);
	CHECK(ui_take_keyboard_request(&ui, &item, &layout, &text, &title));
	CHECK(item == 0 && layout == 12 && strcmp(text, "New W") == 0 && strcmp(title, "Select World") == 0);
	CHECK(!ui_take_keyboard_request(&ui, &item, &layout, &text, &title));   // only once
	{
		UiAction ta = {.type = UI_ACT_MENU_TEXT, .a = (uint8_t)item, .item = (uint16_t)item, .layout = layout};
		const uint8_t want[19] = {'3', 'D', 'S', 'A', 9, 5, 0, 9, 12, 0, 'N', 'e', 'w', ' ', 'W', 'o', 'r', 'l', 'd'};
		n = ui_build_action(out, 9, &ta, "New World", 9, 3);
		CHECK(n == 19 && memcmp(out, want, 19) == 0);
		char longText[100];
		memset(longText, 'x', sizeof(longText));
		n = ui_build_action(out, 9, &ta, longText, 100, 3);
		CHECK(n == 10 + 64 && out[7] == 64);
	}
	// keyboard closed while the stylus is still down: that touch is ignored
	ui_keyboard_done(&ui, t += 30000);
	ui_touch(&ui, 1, 150, 100, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(a.type == UI_ACT_NONE && ui_menu_active(&ui));
	ui_tick(&ui, t += 100);
	CHECK(ui_menu_active(&ui));                        // the long block did not time the menu out

	// battery saver from a menu: any touch wakes, nothing is tapped
	ui_set_saver(&ui, 1);
	ui_tick(&ui, t += 5000);                           // no MENU packets arrive in saver
	CHECK(ui_menu_active(&ui) && ui.soft == UI_SOFT_SAVER);
	ui_touch(&ui, 1, 40, 60, &a); ui_touch(&ui, 0, 0, 0, &a);
	CHECK(!ui.saver && a.type == UI_ACT_NONE && ui_menu_active(&ui));

	// malformed MENU packets are dropped whole
	send_menu(5, 13, 1, 480, 270, 240, "Bad", titleMenu, COUNT(titleMenu), 0, COUNT(titleMenu));
	{
		int goodLen = pktLen;
		uint8_t good[2048];
		memcpy(good, pkt, (size_t)goodLen);
		CHECK(ui.menu.rev == 5);
		for (int cut = 5; cut < goodLen; cut++) {           // every truncation
			good[5] = 6; good[6] = 0;                       // rev 6 so it is not a "resend"
			CHECK(ui_packet(&ui, good, cut) == 0);
		}
		good[5 + 15 + 3] = 9;                               // first item: kind 9
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 15 + 3] = 1;
		good[5 + 5] = 97;                                   // total 97
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 5] = (uint8_t)COUNT(titleMenu);
		good[5 + 6] = 3;                                    // first + count > total
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 6] = 0;
		good[5 + 14] = 41;                                  // title too long
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		CHECK(ui.menu.rev == 5 && !ui.menuRxActive);
	}

	// 2 s without MENU packets: menu mode ends
	ui_tick(&ui, t += 1900);
	CHECK(ui_menu_active(&ui));
	ui_tick(&ui, t += 200);
	CHECK(!ui_menu_active(&ui));
	// flags bit0 clear: leave menu mode at once
	CHECK(send_menu(7, 14, 1, 480, 270, 240, "Options", optionsMenu, COUNT(optionsMenu), 0, COUNT(optionsMenu)) == 7);
	CHECK(ui_menu_active(&ui));
	CHECK(send_menu(8, 14, 0, 480, 270, 0, "", optionsMenu, 0, 0, 0) == 7);
	CHECK(!ui_menu_active(&ui));

	// in a world a menu takes the bottom screen only; the map stays on top
	send_chunks(9);
	{
		static const Other nobody[1] = {{0, 0, ""}};
		send_state(3, 9, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 200, 20, 20, 0, nobody, 0);
	}
	static const MI pauseMenu[] = {
		{1, 3, 138, 60, 204, 20, 10, 30, 300, 36, 0, "Back to Game"},
		{1, 1, 138, 84, 98, 20, 10, 72, 146, 36, 0, "Advancements"},
		{1, 1, 244, 84, 98, 20, 164, 72, 146, 36, 0, "Statistics"},
		{1, 1, 138, 132, 98, 20, 10, 114, 146, 36, 0, "Options..."},
		{1, 1, 244, 132, 98, 20, 164, 114, 146, 36, 0, "Open to LAN"},
		{1, 1, 138, 156, 204, 20, 10, 156, 300, 36, 0, "Save and Quit to Title"},
	};
	ui.dirtyTop = 0;
	CHECK(send_menu(9, 15, 1, 480, 270, 240, "Game Menu", pauseMenu, COUNT(pauseMenu), 0, COUNT(pauseMenu)) == 7);
	CHECK(ui_menu_active(&ui) && ui_top_is_map(&ui) && !ui.dirtyTop);   // map not redrawn for a menu change
	shot("23_menu_pause_in_world");
	CHECK(send_menu(10, 15, 0, 480, 270, 0, "", pauseMenu, 0, 0, 0) == 7);
	CHECK(!ui_menu_active(&ui));
}

static int rnd_next(uint32_t *seed);

// ------------------------------------------------------------- protocol 4
typedef struct { const char *label, *text; } TCmd;

static int send_settings(int flags, int topScr, int botScr, int led, int dim, int off, const TCmd *cmds, int n)
{
	pk_begin(10);
	pk_u8(flags); pk_u8(topScr); pk_u8(botScr); pk_u8(led); pk_u16(dim); pk_u16(off); pk_u8(n);
	for (int i = 0; i < n; i++) {
		pk_u8((int)strlen(cmds[i].label)); pk_bytes(cmds[i].label, (int)strlen(cmds[i].label));
		pk_u8((int)strlen(cmds[i].text)); pk_bytes(cmds[i].text, (int)strlen(cmds[i].text));
	}
	return pk_send();
}

typedef struct { int x, y, id, count, damage, flags; } TCt;

static int send_container(int rev, int layout, int flags, int w, int h, const char *title, const TCt *sl, int total, int first, int count)
{
	pk_begin(11);
	pk_u16(rev); pk_u16(layout); pk_u8(flags); pk_u16(w); pk_u16(h);
	pk_u8(total); pk_u8(first); pk_u8(count);
	pk_u8((int)strlen(title)); pk_bytes(title, (int)strlen(title));
	for (int i = first; i < first + count; i++) {
		pk_u16(sl[i].x); pk_u16(sl[i].y); pk_u16(sl[i].id); pk_u8(sl[i].count); pk_u8(sl[i].damage); pk_u8(sl[i].flags);
	}
	return pk_send();
}

typedef struct { int id, count, flags; } TRc;

static int send_recipes(int rev, int open, const char *query, const TRc *r, int n)
{
	pk_begin(13);
	pk_u16(rev); pk_u8(open); pk_u8(n);
	pk_u8((int)strlen(query)); pk_bytes(query, (int)strlen(query));
	for (int i = 0; i < n; i++) { pk_u16(r[i].id); pk_u8(r[i].count); pk_u8(r[i].flags); }
	return pk_send();
}

typedef struct { int x, z, y, r, g, b; const char *ini, *name; } TWp;

static int send_waypoints(const TWp *w, int n)
{
	pk_begin(12);
	pk_u8(n);
	for (int i = 0; i < n; i++) {
		pk_i32(w[i].x); pk_i32(w[i].z); pk_u16(w[i].y & 0xFFFF); pk_u8(w[i].r); pk_u8(w[i].g); pk_u8(w[i].b);
		pk_str(w[i].ini, 3); pk_str(w[i].name, 16);
	}
	return pk_send();
}

// STATE with the protocol 4 extension (hurt seq + colour, effect colours).
static void send_state4(int hurtSeq, int hr, int hg, int hb, const uint8_t (*eff)[3], int ne)
{
	pk_begin(3);
	pk_u8(3); pk_u16(8);
	pk_i32((int32_t)floor((PLAYER_X + 0.5) * 16.0)); pk_i32((int32_t)floor((PLAYER_Z - 0.25) * 16.0));
	pk_u16(64); pk_u8(40); pk_u8(15); pk_u8(13); pk_u8(2); pk_u8(0);
	pk_u8(hurtSeq); pk_u8(hr); pk_u8(hg); pk_u8(hb); pk_u8(ne);
	for (int i = 0; i < ne; i++) { pk_u8(eff[i][0]); pk_u8(eff[i][1]); pk_u8(eff[i][2]); }
	CHECK(pk_send() == 3);
}

static UiAction ct_drag(int x0, int y0, int x1, int y1)
{
	UiAction a, b;
	ui_touch(&ui, 1, x0, y0, &a);
	CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 1, (x0 + x1) / 2, (y0 + y1) / 2, &a);
	ui_touch(&ui, 1, x1, y1, &a);
	CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &b);
	return b;
}

static void test_proto4(void)
{
	UiAction a;
	uint8_t out[UI_ACTION_MAX + 8];
	uint32_t t = 100000;
	ui_tick(&ui, t);
	ui_set_pc_version(&ui, 4);
	CHECK(ui.pcVersion == 4);

	// ---- defaults before the game sends its settings ----
	CHECK(ui.set.top == UI_SCR_MAP && ui.set.bottom == UI_SCR_INV && ui.set.dimSec == 30 && ui.set.offSec == 60
		&& (ui.set.flags & UI_SET_COORDS) && !(ui.set.flags & UI_SET_LEFT) && ui.set.nCmds == 0);

	// ---- settings: left-handed, two quick commands ----
	static const TCmd cmds[] = {{"Day", "/time set day"}, {"", "/home"}, {"Hi all", "Hello everyone!"}};
	ui.dirtyTop = ui.dirtyBot = 0;
	CHECK(send_settings(UI_SET_LEFT | UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 20, 45, cmds, 3) == 10);
	CHECK(ui.set.flags == (UI_SET_LEFT | UI_SET_COORDS | UI_SET_WAYPOINTS) && ui.set.dimSec == 20 && ui.set.offSec == 45);
	CHECK(ui.set.nCmds == 3 && strcmp(ui.set.cmds[0].label, "Day") == 0 && ui.set.cmds[1].textLen == 5
		&& memcmp(ui.set.cmds[2].text, "Hello everyone!", 15) == 0);
	CHECK(ui.dirtyTop && ui.dirtyBot);
	ui.dirtyTop = ui.dirtyBot = 0;
	CHECK(send_settings(UI_SET_LEFT | UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 20, 45, cmds, 3) == 10);
	CHECK(!ui.dirtyTop && !ui.dirtyBot);              // the same again: nothing to redraw
	{
		int bx, by, bw, bh, sx, sy;
		ui_button_rect(&ui, UI_BTN_PICK, &bx, &by, &bw, &bh);
		CHECK(bx == UI_BOT_W - 2 - 68 && bw == 68);       // mirrored button row
		ui_slot_rect(&ui, 40, &sx, &sy);                  // off hand: mirrored
		CHECK(sx == UI_BOT_W - UI_OFFHAND_X - UI_SLOT);
		ui_slot_rect(&ui, 0, &sx, &sy);                   // hotbar: not mirrored
		CHECK(sx == UI_GRID_X);
		CHECK(ui_slot_at(&ui, UI_BOT_W - UI_OFFHAND_X - 10, UI_ARMOR_Y + 10) == 40);
	}
	shot("50_left_handed");
	// malformed settings are rejected whole
	{
		uint8_t good[600];
		send_settings(UI_SET_LEFT | UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 20, 45, cmds, 3);
		int goodLen = pktLen;
		memcpy(good, pkt, (size_t)goodLen);
		for (int cut = 0; cut < goodLen; cut++) CHECK(ui_packet(&ui, good, cut) == 0);
		good[5 + 8] = 9;                                   // 9 commands
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 8] = 3;
		good[5 + 9 + 1 + 3] = 0;                           // empty command text
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		CHECK(ui.set.flags & UI_SET_LEFT);                 // still the left-handed settings
	}

	// ---- quick commands: Chat opens the list ----
	{
		int bx, by, bw, bh, rx, ry, rw, rh;
		ui_button_rect(&ui, UI_BTN_CHAT, &bx, &by, &bw, &bh);
		a = tap(bx + 5, by + 5);
		CHECK(a.type == UI_ACT_NONE && ui.cmdOpen && !ui_take_chat_request(&ui));
		shot("51_quick_commands");
		CHECK(ui_cmd_row_rect(&ui, 1, &rx, &ry, &rw, &rh) && !ui_cmd_row_rect(&ui, 4, &rx, &ry, &rw, &rh));
		a = tap(rx + 10, ry + 5);
		const char *txt = NULL;
		int tl = 0;
		CHECK(!ui.cmdOpen && ui_take_command(&ui, &txt, &tl) && tl == 13 && memcmp(txt, "/time set day", 13) == 0);
		CHECK(!ui_take_command(&ui, &txt, &tl));          // once
		tap(bx + 5, by + 5);
		ui_cmd_row_rect(&ui, 0, &rx, &ry, &rw, &rh);
		tap(rx + 10, ry + 5);                             // "Type a message..."
		CHECK(!ui.cmdOpen && ui_take_chat_request(&ui));
		tap(bx + 5, by + 5);
		CHECK(ui.cmdOpen);
		a = tap(5, 5);                                    // outside the rows: closes, nothing else
		CHECK(!ui.cmdOpen && a.type == UI_ACT_NONE && !ui_take_chat_request(&ui) && !ui_take_command(&ui, &txt, &tl));
	}

	// ---- waypoints ----
	static const TWp wps[] = {
		{PLAYER_X + 20, PLAYER_Z - 15, 70, 0xFF, 0x55, 0x55, "B", "Base"},
		{PLAYER_X - 40, PLAYER_Z + 30, 60, 0x55, 0x55, 0xFF, "M", "Mine"},
		{PLAYER_X + 900, PLAYER_Z - 200, 64, 0xFF, 0xFF, 0x55, "V", "Village"},
	};
	ui.dirtyTop = 0;
	CHECK(send_waypoints(wps, 3) == 12 && ui.nWaypoints == 3 && ui.dirtyTop);
	CHECK(strcmp(ui.waypoints[2].name, "Village") == 0 && ui.waypoints[0].x == PLAYER_X + 20);
	pk_begin(12); pk_u8(33); for (int i = 0; i < 33 * 32; i++) pk_u8(0);   // too many
	CHECK(ui_packet(&ui, pkt, pktLen) == 0 && ui.nWaypoints == 3);
	pk_begin(12); pk_u8(2); pk_i32(1);                            // short
	CHECK(pk_send() == 0);
	shot("52_waypoints");

	// ---- top = inventory, bottom = map, right-handed, no coordinates ----
	CHECK(send_settings(UI_SET_WAYPOINTS, UI_SCR_INV, UI_SCR_MAP, UI_LED_DAMAGE, 30, 60, NULL, 0) == 10);
	CHECK(ui_top_shows_inventory(&ui) && ui_bottom_shows_map(&ui) && !ui_top_is_map(&ui) && !ui_top_wants_stereo(&ui));
	CHECK(!ui_screen_dark(&ui, 1) && !ui_screen_dark(&ui, 0));
	shot("53_inventory_top_map_bottom");
	{
		// press and hold on the bottom map: a waypoint where the stylus is
		ui_tick(&ui, t += 10);
		ui_touch(&ui, 1, 200, 50, &a);
		CHECK(ui.mapPress && a.type == UI_ACT_NONE);
		ui_tick(&ui, t += 300);
		ui_touch(&ui, 1, 201, 51, &a);                    // a little wobble is fine
		CHECK(ui.mapPress && !ui.wpWanted);
		shot("53b_map_hold");
		ui_tick(&ui, t += 310);
		ui_touch(&ui, 1, 200, 50, &a);
		int32_t wx = 0, wz = 0;
		CHECK(!ui.mapPress && ui_take_waypoint_request(&ui, &wx, &wz) && !ui_take_waypoint_request(&ui, &wx, &wz));
		// player at x 100.5 (map pixel 201), z -200.25 (pixel -401); the map is 320 x 202
		printf("waypoint request at %d, %d\n", (int)wx, (int)wz);
		CHECK(wx == 120 && wz == -226);
		ui_touch(&ui, 0, 0, 0, &a);
		UiAction w = {.type = UI_ACT_WAYPOINT, .x = wx, .z = wz};
		int n = ui_build_action(out, 3, &w, "Tower", 5, 4);
		static const uint8_t want[23] = {'3', 'D', 'S', 'A', 3, 8, 0, 5, 0, 0, 120, 0, 0, 0, 0x1E, 0xFF, 0xFF, 0xFF, 'T', 'o', 'w', 'e', 'r'};
		CHECK(n == 23 && memcmp(out, want, 23) == 0);
		// a drag on the map is not a hold
		ui_tick(&ui, t += 10);
		ui_touch(&ui, 1, 100, 100, &a);
		ui_touch(&ui, 1, 130, 100, &a);
		ui_tick(&ui, t += 1000);
		ui_touch(&ui, 1, 130, 100, &a);
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(!ui_take_waypoint_request(&ui, &wx, &wz));
		// the button bar still works under the map
		int bx, by, bw, bh;
		ui_button_rect(&ui, UI_BTN_PICK, &bx, &by, &bw, &bh);
		ui_touch(&ui, 1, bx + 5, by + 5, &a);
		CHECK(ui.soft == UI_SOFT_PICK && !ui.mapPress);
		ui_touch(&ui, 0, 0, 0, &a);
		finish_soft_tap();
	}
	// screens set to Off
	CHECK(send_settings(UI_SET_COORDS, UI_SCR_OFF, UI_SCR_OFF, UI_LED_OFF, 0, 0, NULL, 0) == 10);
	CHECK(ui_screen_dark(&ui, 1) && ui_screen_dark(&ui, 0) && !ui_top_is_map(&ui) && !ui_bottom_shows_map(&ui));
	CHECK(send_settings(UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0) == 10);
	CHECK(ui_top_is_map(&ui) && !ui_screen_dark(&ui, 1) && !ui_screen_dark(&ui, 0));

	// ---- containers: a large chest (54 + 36 slots) in two parts ----
	static TCt chest[90];
	for (int i = 0; i < 54; i++) chest[i] = (TCt){8 + (i % 9) * 18, 18 + (i / 9) * 18, 0, 0, 0, 0};
	for (int i = 0; i < 27; i++) chest[54 + i] = (TCt){8 + (i % 9) * 18, 140 + (i / 9) * 18, 0, 0, 0, 2};
	for (int i = 0; i < 9; i++) chest[81 + i] = (TCt){8 + i * 18, 198, 0, 0, 0, 2};
	chest[0].id = 1; chest[0].count = 64;
	chest[1].id = 801; chest[1].count = 1; chest[1].damage = 90; chest[1].flags = 1;
	chest[10].id = 300; chest[10].count = 16;
	chest[53].id = 3; chest[53].count = 7;
	chest[54].id = 2; chest[54].count = 37; chest[54].flags = 2;
	chest[81].id = 802; chest[81].count = 1; chest[81].damage = 200; chest[81].flags = 2;
	chest[85].id = 1777; chest[85].count = 3; chest[85].flags = 2;   // no icon yet
	ui.wake = 0;
	CHECK(send_container(1, 40, 3, 176, 222, "Large Chest", chest, 90, 0, 50) == 11);
	CHECK(!ui.ctOpen && !ui_container_active(&ui));   // half of it
	CHECK(send_container(1, 40, 3, 176, 222, "Large Chest", chest, 90, 50, 40) == 11);
	CHECK(ui.ctOpen && ui_container_active(&ui) && ui_take_wake(&ui) && !ui_take_wake(&ui));
	CHECK(!ui_bottom_shows_map(&ui) && !ui_screen_dark(&ui, 0));
	{
		UiRequest rq[UI_MAX_REQ];
		int asked = 0;
		for (int k = 0; k < 40 && !asked; k++) {          // once a request slot is free
			int n = ui_requests(&ui, t + (uint32_t)k * 600, rq);
			for (int i = 0; i < n; i++) if (rq[i].kind == UI_REQ_ICON && rq[i].arg == 1777) asked = 1;
		}
		CHECK(asked);                                     // container icons are fetched too
	}
	shot("54_chest");
	{
		int sx, sy, s2x, s2y;
		CHECK(ui_ct_slot_rect(&ui, 0, &sx, &sy));
		printf("chest slot 0 at %d,%d\n", sx, sy);
		// scaled to fill the screen: bigger than the PC's 18 px, the panel at the left edge, the empty
		// band above the player's inventory squeezed
		int S = ui.ctSlotPx, s9x, s9y, s54x, s54y, s81x, s81y;
		ui_ct_slot_rect(&ui, 9, &s9x, &s9y);
		ui_ct_slot_rect(&ui, 54, &s54x, &s54y);
		ui_ct_slot_rect(&ui, 81, &s81x, &s81y);
		printf("large chest: %d px slots, slot 54 at %d,%d, slot 81 at %d,%d\n", S, s54x, s54y, s81x, s81y);
		CHECK(S >= 20 && sx < 12 && sy < 22 && s9y - sy >= S && s9y - sy <= S + 1);
		CHECK(s54y - (sy + 5 * (s9y - sy)) < 2 * S);        // the gap is no bigger than a slot now
		CHECK(s81y + S <= UI_BOT_H && s81y + S >= UI_BOT_H - 12);   // reaches down to the bottom edge
		a = tap(sx + 9, sy + 9);                          // tap = quick move
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_QUICK && a.s1 == 0 && a.layout == 40);
		int n = ui_build_action(out, 11, &a, NULL, 0, 4);
		static const uint8_t want[14] = {'3', 'D', 'S', 'A', 11, 7, 1, 0, 40, 0, 0, 0, 0, 0};
		CHECK(n == 14 && memcmp(out, want, 14) == 0);
		ui_ct_slot_rect(&ui, 5, &s2x, &s2y);              // drag 0 -> 5: move
		a = ct_drag(sx + 9, sy + 9, s2x + 9, s2y + 9);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_MOVE && a.s1 == 0 && a.s2 == 5);
		ui_ct_slot_rect(&ui, 1, &sx, &sy);                // drag 1 onto Throw: throw
		int tx, ty, tw, th;
		CHECK(ui_ct_throw_rect(&ui, &tx, &ty, &tw, &th) && tx > 200 && ty + th <= UI_BOT_H);
		ui_touch(&ui, 1, sx + 9, sy + 9, &a);
		ui_touch(&ui, 1, tx + tw / 2, ty + th / 2, &a);
		CHECK(ui.ctDragging == 1);
		shot("54b_chest_throw");
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_THROW && a.s1 == 1);
		a = ct_drag(sx + 9, sy + 9, 1, 1);                // dropped on the screen edge: nothing
		CHECK(a.type == UI_ACT_NONE);
		ui_ct_slot_rect(&ui, 2, &sx, &sy);
		a = tap(sx + 9, sy + 9);                          // an empty slot does nothing
		CHECK(a.type == UI_ACT_NONE);
		a = ct_drag(sx + 9, sy + 9, 5, 5);                // nor can it be dragged
		CHECK(a.type == UI_ACT_NONE);
		int bx, by, bw, bh;
		CHECK(ui_ct_button_rect(&ui, 2, &bx, &by, &bw, &bh) && bx > 200);
		a = tap(bx + 5, by + 5);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_STORE_MATCHING && a.layout == 40);
		ui_ct_slot_rect(&ui, 81, &sx, &sy);
		ui_touch(&ui, 1, sx + 9, sy + 9, &a);
		shot("54c_chest_pressed");
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_QUICK && a.s1 == 81);
	}
	// left-handed: buttons on the left
	send_settings(UI_SET_LEFT | UI_SET_COORDS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
	{
		int bx, by, bw, bh;
		int sx, sy;
		CHECK(ui_ct_button_rect(&ui, 0, &bx, &by, &bw, &bh) && bx == 2);
		CHECK(ui_ct_slot_rect(&ui, 0, &sx, &sy) && sx > bx + bw);
	}
	shot("54d_chest_left_handed");
	send_settings(UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
	// a resend of the same rev keeps it alive; then the game closes it
	ui_tick(&ui, t += 1500);
	CHECK(send_container(1, 40, 3, 176, 222, "Large Chest", chest, 90, 0, 50) == 11);
	ui_tick(&ui, t += 1500);
	CHECK(ui.ctOpen);
	CHECK(send_container(2, 40, 0, 176, 222, "", chest, 0, 0, 0) == 11);
	CHECK(!ui.ctOpen && !ui_container_active(&ui));
	// furnace-like: no bulk buttons, centred
	{
		static const TCt furnace[3] = {{56, 17, 4, 3, 0, 0}, {56, 53, 3, 12, 0, 0}, {116, 35, 0, 0, 0, 0}};
		CHECK(send_container(3, 41, 1, 176, 80, "Furnace", furnace, 3, 0, 3) == 11 && ui.ctOpen);
		int bx, by, bw, bh, sx, sy;
		CHECK(!ui_ct_button_rect(&ui, 0, &bx, &by, &bw, &bh));
		int tx, ty, tw, th;
		CHECK(ui_ct_slot_rect(&ui, 0, &sx, &sy) && ui_ct_throw_rect(&ui, &tx, &ty, &tw, &th) && sx < tx);
		CHECK(ui.ctSlotPx > 18 && th > 200);              // few slots: big ones; Throw takes the column
		shot("55_furnace");
		ui_tick(&ui, t += UI_CT_TIMEOUT_MS + 100);        // the game stopped sending: closed
		CHECK(!ui.ctOpen);
	}
	// ---- a crafting table: filled by touch, crafted with the controller ----
	{
		static TCt craft[46];
		craft[0] = (TCt){124, 35, 0, 0, 0, 0};                            // result
		for (int i = 0; i < 9; i++) craft[1 + i] = (TCt){30 + (i % 3) * 18, 17 + (i / 3) * 18, 0, 0, 0, 0};
		for (int i = 0; i < 27; i++) craft[10 + i] = (TCt){8 + (i % 9) * 18, 84 + (i / 9) * 18, 0, 0, 0, 2};
		for (int i = 0; i < 9; i++) craft[37 + i] = (TCt){8 + i * 18, 142, 0, 0, 0, 2};
		craft[1].id = 3; craft[1].count = 1;
		craft[2].id = 3; craft[2].count = 1;
		craft[0].id = 4; craft[0].count = 4;
		craft[12].id = 3; craft[12].count = 61;
		craft[38].id = 801; craft[38].count = 1; craft[38].damage = 120;
		ui.dirtyTop = 0;
		CHECK(send_container(7, 43, 1 | UI_CT_CRAFTING, 176, 166, "Crafting", craft, 46, 0, 46) == 11 && ui.ctOpen);
		CHECK(ui_recipes_active(&ui) && !ui_top_is_map(&ui) && !ui_top_wants_stereo(&ui) && ui.dirtyTop);
		int S = ui.ctSlotPx, sx, sy, rx, ry, hx, hy, bx, by, bw, bh, tx, ty, tw, th;
		CHECK(ui_ct_search_rect(&ui, &bx, &by, &bw, &bh) && ui_ct_throw_rect(&ui, &tx, &ty, &tw, &th));
		CHECK(!ui_ct_button_rect(&ui, 0, &sx, &sy, &tw, &th));     // no bulk buttons
		ui_ct_throw_rect(&ui, &tx, &ty, &tw, &th);
		ui_ct_slot_rect(&ui, 1, &sx, &sy);
		ui_ct_slot_rect(&ui, 0, &rx, &ry);
		ui_ct_slot_rect(&ui, 45, &hx, &hy);
		printf("crafting table: %d px slots, grid at %d,%d, result at %d,%d, last hotbar slot ends at %d,%d, search column x %d w %d\n",
			S, sx, sy, rx, ry, hx + S, hy + S, bx, bw);
		CHECK(S >= 26 && hx + S <= bx && bx + bw <= UI_BOT_W && hy + S <= UI_BOT_H && hy + S >= UI_BOT_H - 16);
		CHECK(rx > sx + 3 * S && ry > sy);
		shot("55g_crafting");
		// the recipe list arrives: icons for it are asked for
		static TRc rcs[23];
		static const int rcIds[] = {3, 4, 1, 2, 300, 301, 801, 802, 900, 1777};
		for (int i = 0; i < 23; i++) rcs[i] = (TRc){rcIds[i % 10], 1 + (i % 4), i == 5 ? 1 : 0};
		CHECK(send_recipes(1, 1, "", rcs, 23) == 13 && ui.rcHave && ui.rc.count == 23 && ui.rcSel == 0);
		{
			UiRequest rq[UI_MAX_REQ];
			int asked = 0;
			for (int k = 0; k < 40 && !asked; k++) {
				int n = ui_requests(&ui, t + 5000 + (uint32_t)k * 600, rq);
				for (int i = 0; i < n; i++) if (rq[i].kind == UI_REQ_ICON && rq[i].arg == 1777) asked = 1;
			}
			CHECK(asked);
		}
		// the controller: buttons held when the table opened do nothing until let go
		UiAction ra;
		CHECK(ui_recipe_keys(&ui, UI_KEY_A | UI_KEY_DRIGHT, 0, 0, &ra) == 0 && ra.type == UI_ACT_NONE && ui.rcSel == 0);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		ui_recipe_keys(&ui, UI_KEY_DRIGHT, 0, 0, &ra);
		CHECK(ui.rcSel == 1);
		ui_tick(&ui, t += 100);
		ui_recipe_keys(&ui, UI_KEY_DRIGHT, 0, 0, &ra);    // held: no repeat yet
		CHECK(ui.rcSel == 1);
		ui_tick(&ui, t += 300);
		ui_recipe_keys(&ui, UI_KEY_DRIGHT, 0, 0, &ra);    // ... now it repeats
		ui_tick(&ui, t += 100);
		ui_recipe_keys(&ui, UI_KEY_DRIGHT, 0, 0, &ra);
		CHECK(ui.rcSel == 3);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		ui_recipe_keys(&ui, UI_KEY_DDOWN, 0, 0, &ra);
		CHECK(ui.rcSel == 3 + UI_RC_COLS);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		ui_recipe_keys(&ui, 0, 0, -150, &ra);              // circle pad down: last row (only 3 there)
		CHECK(ui.rcSel == 22);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		ui_recipe_keys(&ui, 0, -150, 0, &ra);              // circle pad left
		CHECK(ui.rcSel == 21);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		ui_recipe_keys(&ui, 0, 0, 150, &ra);               // up
		CHECK(ui.rcSel == 11);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		shot("55b_crafting_recipes");
		ui_recipe_keys(&ui, UI_KEY_A, 0, 0, &ra);          // A: craft one
		CHECK(ra.type == UI_ACT_RECIPE_CRAFT && ra.a == 0 && ra.layout == 1 && ra.s1 == 11 && ra.item == rcs[11].id);
		{
			int n = ui_build_action(out, 21, &ra, NULL, 0, 4);
			const uint8_t want[14] = {'3', 'D', 'S', 'A', 21, 10, 0, 0, 1, 0, 11, 0, (uint8_t)rcs[11].id, (uint8_t)(rcs[11].id >> 8)};
			CHECK(n == 14 && memcmp(out, want, 14) == 0);
		}
		ui_recipe_keys(&ui, UI_KEY_A, 0, 0, &ra);          // still held: once only
		CHECK(ra.type == UI_ACT_NONE);
		ui_recipe_keys(&ui, UI_KEY_X, 0, 0, &ra);          // X: as many as possible
		CHECK(ra.type == UI_ACT_RECIPE_CRAFT && ra.a == 1);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		// the same search with other results keeps the selected item
		rcs[0] = rcs[11];
		rcs[11] = (TRc){2, 1, 0};
		CHECK(send_recipes(2, 1, "", rcs, 23) == 13 && ui.rcSel == 0);
		// the magnifier opens the keyboard; the search goes to the PC
		const char *q = NULL;
		ui_tick(&ui, t += 100);
		a = tap(bx + bw / 2, by + bh / 2);
		CHECK(a.type == UI_ACT_NONE && ui_take_search_request(&ui, &q) && q && q[0] == 0 && !ui_take_search_request(&ui, &q));
		ui_keyboard_done(&ui, t);
		ui_touch(&ui, 0, 0, 0, &a);
		ui_set_recipe_query(&ui, "oak");
		{
			UiAction sa = {.type = UI_ACT_RECIPE_SEARCH};
			int n = ui_build_action(out, 22, &sa, "oak", 3, 4);
			static const uint8_t want[13] = {'3', 'D', 'S', 'A', 22, 9, 0, 3, 0, 0, 'o', 'a', 'k'};
			CHECK(n == 13 && memcmp(out, want, 13) == 0);
		}
		shot("55c_crafting_searching");
		static const TRc oak[2] = {{3, 4, 0}, {4, 1, 0}};
		CHECK(send_recipes(3, 1, "oak", oak, 2) == 13 && ui.rc.count == 2 && ui.rcSel == 0);
		shot("55d_crafting_search_results");
		// B clears the search, then closes the table
		CHECK(ui_recipe_keys(&ui, UI_KEY_B, 0, 0, &ra) == 1 && ra.type == UI_ACT_NONE && ui.rcQuery[0] == 0);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		CHECK(send_recipes(4, 1, "", rcs, 23) == 13);
		CHECK(ui_recipe_keys(&ui, UI_KEY_B, 0, 0, &ra) == 0 && ra.type == UI_ACT_CONTAINER && ra.a == UI_CT_OP_CLOSE && ra.layout == 43);
		ui_recipe_keys(&ui, 0, 0, 0, &ra);
		// touch: the grid, the result and the inventory work like any container
		ui_ct_slot_rect(&ui, 1, &sx, &sy);
		a = tap(sx + S / 2, sy + S / 2);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_QUICK && a.s1 == 1);
		ui_ct_slot_rect(&ui, 0, &sx, &sy);
		a = tap(sx + S / 2, sy + S / 2);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_QUICK && a.s1 == 0);
		ui_ct_slot_rect(&ui, 12, &sx, &sy);
		ui_ct_slot_rect(&ui, 5, &rx, &ry);
		a = ct_drag(sx + S / 2, sy + S / 2, rx + S / 2, ry + S / 2);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_MOVE && a.s1 == 12 && a.s2 == 5);
		ui_touch(&ui, 1, sx + S / 2, sy + S / 2, &a);
		ui_touch(&ui, 1, tx + tw / 2, ty + th / 2, &a);
		shot("55e_crafting_drag_to_throw");
		ui_touch(&ui, 0, 0, 0, &a);
		CHECK(a.type == UI_ACT_CONTAINER && a.a == UI_CT_OP_THROW && a.s1 == 12);
		// left-handed: the search column moves to the left
		send_settings(UI_SET_LEFT | UI_SET_COORDS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
		CHECK(ui_ct_search_rect(&ui, &bx, &by, &bw, &bh) && bx == 2 && ui_ct_slot_rect(&ui, 1, &sx, &sy) && sx > bw);
		shot("55f_crafting_left_handed");
		send_settings(UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
		// malformed recipe lists are refused
		{
			uint8_t good[1200];
			send_recipes(9, 1, "ab", rcs, 23);
			int goodLen = pktLen;
			memcpy(good, pkt, (size_t)goodLen);
			for (int cut = 5; cut < goodLen; cut++) CHECK(ui_packet(&ui, good, cut) == 0);
			good[5 + 3] = 201;                             // too many
			CHECK(ui_packet(&ui, good, goodLen) == 0);
			good[5 + 3] = 23; good[5 + 4] = 33;            // search too long
			CHECK(ui_packet(&ui, good, goodLen) == 0);
		}
		// the top screen set to Off still lights for the recipes
		send_settings(UI_SET_COORDS, UI_SCR_OFF, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
		CHECK(!ui_screen_dark(&ui, 1));
		send_settings(UI_SET_COORDS | UI_SET_WAYPOINTS, UI_SCR_MAP, UI_SCR_INV, UI_LED_ALL, 30, 60, NULL, 0);
		// closed: back to the map
		CHECK(send_recipes(10, 0, "", rcs, 0) == 13 && !ui.rcHave);
		CHECK(send_container(8, 43, 0, 176, 166, "", craft, 0, 0, 0) == 11 && !ui.ctOpen && !ui_recipes_active(&ui) && ui_top_is_map(&ui));
		ui_recipe_keys(&ui, UI_KEY_A, 0, 0, &ra);
		CHECK(ra.type == UI_ACT_NONE);
	}
	// malformed containers
	{
		uint8_t good[1200];
		send_container(4, 42, 3, 176, 222, "Large Chest", chest, 90, 0, 90);
		CHECK(ui.ctOpen);
		int goodLen = pktLen;
		memcpy(good, pkt, (size_t)goodLen);
		good[5] = 5;                                       // rev 5 so it is not a resend
		for (int cut = 5 + 13; cut < goodLen; cut++) CHECK(ui_packet(&ui, good, cut) == 0);
		good[5 + 9] = 129;                                 // too many slots
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 9] = 90; good[5 + 10] = 1;                // first + count > total
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		good[5 + 10] = 0; good[5 + 5] = 0; good[5 + 6] = 0; // width 0
		CHECK(ui_packet(&ui, good, goodLen) == 0);
		CHECK(ui.ct.rev == 4);
		CHECK(send_container(6, 42, 0, 1, 1, "", chest, 0, 0, 0) == 11 && !ui.ctOpen);
	}

	// ---- status LED: hurt colour and effect colours ----
	{
		static const uint8_t eff[2][3] = {{0x1F, 0x1F, 0xA1}, {0xF8, 0x24, 0x23}};
		ui.ledFlash = 0; ui.ledChanged = 0; ui.wake = 0;
		send_state4(5, 0xFF, 0, 0, eff, 0);               // first: just learns the sequence
		CHECK(!ui.ledFlash && ui.hurtSeq == 5);
		send_state4(6, 0xFF, 0x80, 0, eff, 2);
		CHECK(ui.ledFlash && ui.hurtRgb[1] == 0x80 && ui.wake && ui.ledChanged && ui.nEffects == 2 && ui.effects[1][0] == 0xF8);
		ui.ledFlash = 0; ui.ledChanged = 0;
		send_state4(6, 0xFF, 0x80, 0, eff, 2);
		CHECK(!ui.ledFlash && !ui.ledChanged);
		send_state4(6, 0xFF, 0x80, 0, eff, 0);
		CHECK(ui.ledChanged && ui.nEffects == 0);
		// an old game's STATE (no extension) is still fine
		send_state(3, 8, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, NULL, 0);
		CHECK(ui.haveState && ui.nEffects == 0);
	}

	// ---- long menus: protocol 4 header with 16-bit counts ----
	{
		static MI big[150];
		static char labels[150][24];
		for (int i = 0; i < 150; i++) {
			snprintf(labels[i], sizeof(labels[i]), "Entry %d", i);
			big[i] = (MI){UI_MI_BUTTON, UI_MIF_ACTIVE, 10, 10 + i * 22, 200, 20, 20, 4 + i * 26, 280, 24, 0, labels[i]};
		}
		for (int part = 0; part < 5; part++) {
			int first = part * 30;
			pk_begin(7);
			pk_u16(1); pk_u16(77); pk_u8(1); pk_u16(150); pk_u16(first); pk_u16(30);
			pk_u16(480); pk_u16(270); pk_u16(4 + 150 * 26);
			pk_u8(5); pk_bytes("Packs", 5);
			for (int i = first; i < first + 30; i++) {
				const MI *m = &big[i];
				pk_u8(m->kind); pk_u8(m->flags);
				pk_u16(m->tx); pk_u16(m->ty); pk_u16(m->tw); pk_u16(m->th);
				pk_u16(m->bx); pk_u16(m->by); pk_u16(m->bw); pk_u16(m->bh);
				pk_u8(0); pk_u8((int)strlen(m->label)); pk_bytes(m->label, (int)strlen(m->label));
			}
			CHECK(pk_send() == 7);
			CHECK(ui.menuOpen == (part == 4));
		}
		CHECK(ui.menu.total == 150 && strcmp(ui.menu.items[149].label, "Entry 149") == 0);
		UiAction m = {.type = UI_ACT_MENU_TAP, .a = (uint8_t)300, .item = 300, .b = 0, .layout = 77};
		int n = ui_build_action(out, 1, &m, NULL, 0, 4);
		CHECK(n == 11 && out[6] == (300 & 0xFF) && out[8] == 77 && out[9] == 0 && out[10] == 1);
		UiAction mt = {.type = UI_ACT_MENU_TEXT, .item = 258, .layout = 77};
		n = ui_build_action(out, 1, &mt, "abc", 3, 4);
		CHECK(n == 14 && out[6] == 2 && out[7] == 3 && out[10] == 1 && memcmp(out + 11, "abc", 3) == 0);
		shot("56_long_menu");
		ui_set_pc_version(&ui, 3);                        // an old game: a 15-byte header, 96 items at most
		CHECK(ui.pcVersion == 3);
		ui_set_pc_version(&ui, 4);
	}

	// ---- waiting: the connection help only after 20 s without a game ----
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_tick(&ui, t += 1000);
	CHECK(!ui_help_showing(&ui));
	ui_tick(&ui, t += UI_HELP_AFTER_MS);
	CHECK(ui_help_showing(&ui) && ui.dirtyBot);
	{
		int hx, hy, hw, hh;
		ui_help_button_rect(&hx, &hy, &hw, &hh);
		CHECK(!ui_waiting_touch(&ui, 1, hx + 5, hy + 5) && ui.helpPress);
		CHECK(ui_waiting_touch(&ui, 0, 0, 0));
		CHECK(!ui_waiting_touch(&ui, 1, 5, 5) && !ui_waiting_touch(&ui, 0, 0, 0));
		ui_waiting_touch(&ui, 1, hx + 5, hy + 5);
		ui_waiting_touch(&ui, 1, 5, 5);                   // slid off: cancelled
		CHECK(!ui_waiting_touch(&ui, 0, 0, 0));
	}
	ui_set_pc_addr(&ui, "192.168.1.20");
	shot("57_connection_help");
	ui_disc_hello(&ui, 0x0A00000A, 0xB922, 0, 0, UI_PAIR_NONE, 4, t);   // a game is heard: help goes away
	CHECK(!ui_help_showing(&ui));
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	ui_set_pc_version(&ui, 4);
	CHECK(ui.set.top == UI_SCR_MAP && !(ui.set.flags & UI_SET_LEFT));   // settings reset per connection

	// ---- notification LED patterns ----
	{
		LedPattern lp;
		static const uint8_t red[3] = {0xFF, 0x20, 0x00};
		static const uint8_t cols[3][3] = {{0xFF, 0, 0}, {0, 0xFF, 0}, {0, 0, 0xFF}};
		CHECK(sizeof(LedPattern) == 100);
		led_flash(&lp, red);
		CHECK(lp.loopDelay == 0xFF && lp.r[0] == 0xFF && lp.g[0] == 0x20 && lp.r[LED_STEPS - 1] == 0 && lp.r[10] < lp.r[5]);
		for (int n = 0; n <= 8; n++) {
			uint8_t many[8][3];
			memset(many, 0xFF, sizeof(many));
			led_cycle(&lp, (const uint8_t (*)[3])many, n);
			int maxv = 0, lit = 0;
			for (int i = 0; i < LED_STEPS; i++) { if (lp.r[i] > maxv) maxv = lp.r[i]; if (lp.r[i]) lit++; }
			CHECK(n == 0 ? lit == 0 && lp.loopDelay == 0xFF : maxv <= 0x80 && maxv > 0 && lp.loopDelay == 0);
		}
		led_cycle(&lp, cols, 3);
		CHECK(lp.r[3] > 0 && lp.g[3] == 0 && lp.g[13] > 0 && lp.b[23] > 0 && lp.r[30] == 0 && lp.b[31] == 0);
		led_off(&lp);
		CHECK(lp.r[0] == 0 && lp.loopDelay == 0xFF);
	}

	// ---- random protocol 4 packets: nothing may crash ----
	{
		uint32_t seed = 777;
		for (int i = 0; i < 40000; i++) {
			int type = 10 + (int)(rnd_next(&seed) % 3), len = 5 + (int)(rnd_next(&seed) % 900);
			memcpy(pkt, "3DSM", 4);
			pkt[4] = (uint8_t)type;
			for (int k = 5; k < len; k++) pkt[k] = (uint8_t)rnd_next(&seed);
			if (type == 10 && len > 13) { pkt[5 + 1] %= 3; pkt[5 + 2] %= 3; pkt[5 + 8] %= 4; }
			if (type == 11 && len > 17) { pkt[5 + 4] |= 1; pkt[5 + 9] %= 40; pkt[5 + 10] %= 8; pkt[5 + 11] %= 20; pkt[5 + 12] %= 30;
				pkt[5 + 5] = (uint8_t)(rnd_next(&seed) % 255); pkt[5 + 6] = (uint8_t)(rnd_next(&seed) % 2); pkt[5 + 7] = (uint8_t)rnd_next(&seed); pkt[5 + 8] = (uint8_t)(rnd_next(&seed) % 2); }
			if (type == 12 && len > 5) pkt[5] %= 34;
			ui_packet(&ui, pkt, len);
			if ((i % 2000) == 0) {
				ui_tick(&ui, t += 50);
				ui_touch(&ui, (i / 2000) & 1, (int)(rnd_next(&seed) % 320), (int)(rnd_next(&seed) % 240), &a);
				ui_draw_top(&ui, top);
				ui_draw_bottom(&ui, bot);
			}
		}
		ui_set_mode(&ui, UI_MODE_WAITING);
		ui_set_mode(&ui, UI_MODE_CONNECTED);
	}
}

// ------------------------------------------------------------------ pairing
// An IPv4 address the way recvfrom() delivers it (bytes a, b, c, d in memory).
static uint32_t ip4(int a, int b, int c, int d)
{
	uint8_t bytes[4] = {(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d};
	uint32_t v;
	memcpy(&v, bytes, 4);
	return v;
}

#define PAIR(a, b, c) ((uint16_t)((a) | ((b) << 4) | ((c) << 8)))
#define PORT_N 0xB922   /* some port in network byte order; opaque to ui.c */

static void test_pairing(void)
{
	UiCand c;
	UiAction a;
	uint32_t assets, t = 700000;
	uint16_t code;
	int x, y, w, h;
	const uint32_t A = ip4(192, 168, 1, 20), B = ip4(192, 168, 1, 31), C = ip4(192, 168, 1, 104);
	const uint16_t codeA = PAIR(4, 11, 2), codeB = PAIR(1, 0, 10), codeC = PAIR(7, 9, 3);

	// ---- hello with a pair code ----
	{
		uint8_t h11[12] = {'3', 'D', 'S', 'H', 3, 0x01, 0x00, 0xED, 0x5E, 0xB4, 0x02, 0x77};
		CHECK(ui_parse_hello(h11, 11, &assets, &code, &helloVer) == 2 && assets == 0x5EED0001u && code == codeA && code == 0x02B4);
		CHECK(ui_parse_hello(h11, 12, &assets, &code, &helloVer) == 2 && code == codeA);          // longer: still fine
		CHECK(ui_parse_hello(h11, 10, &assets, &code, &helloVer) == 2 && assets == 0x5EED0001u && code == UI_PAIR_NONE);
		CHECK(ui_parse_hello(h11, 9, &assets, &code, &helloVer) == 2 && code == UI_PAIR_NONE);    // older mod
		CHECK(ui_parse_hello(h11, 4, &assets, &code, &helloVer) == 1 && code == UI_PAIR_NONE && assets == 0);
		h11[9] = 0xC4;                                                                  // a symbol > 11
		CHECK(ui_parse_hello(h11, 11, &assets, &code, &helloVer) == 2 && code == UI_PAIR_NONE && assets == 0x5EED0001u);
		h11[9] = 0xB4; h11[10] = 0x12;                                                  // top bits set
		CHECK(ui_parse_hello(h11, 11, &assets, &code, &helloVer) == 2 && code == UI_PAIR_NONE);
		CHECK(ui_pair_valid(0) && ui_pair_valid(0x0BBB) && !ui_pair_valid(0x0C00) && !ui_pair_valid(0x00C0)
			&& !ui_pair_valid(0x000C) && !ui_pair_valid(0x1000) && !ui_pair_valid(UI_PAIR_NONE));
	}

	// ---- one PC: connect without asking, after the discovery window ----
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	ui_disc_hello(&ui, A, PORT_N, 0, 1, codeA, 4, t);                  // ignored while connected
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_set_pair(&ui, UI_PAIR_NONE);
	CHECK(!ui_disc_tick(&ui, t, 0, &c) && ui.mode == UI_MODE_WAITING);
	ui_disc_hello(&ui, A, PORT_N, 0, 0xAAAA0001u, codeA, 4, t);
	CHECK(!ui_disc_tick(&ui, t, 0, &c));
	ui_disc_hello(&ui, A, PORT_N, 0, 0xAAAA0001u, codeA, 4, t + 1000); // the same PC again: no second entry
	CHECK(!ui_disc_tick(&ui, t + UI_DISC_WINDOW_MS - 1, 0, &c) && ui.mode == UI_MODE_WAITING);
	CHECK(ui_disc_tick(&ui, t + UI_DISC_WINDOW_MS, 1, &c));        // L + R does not matter with one PC
	CHECK(c.ip == A && c.port == PORT_N && c.code == codeA && c.assets == 0xAAAA0001u && !c.legacy && ui.mode == UI_MODE_WAITING);
	ui_set_mode(&ui, UI_MODE_CONNECTED);                            // what main.c does next
	ui_set_mode(&ui, UI_MODE_WAITING);                              // ... and after a disconnect
	CHECK(!ui_disc_tick(&ui, t + 5000, 0, &c));                     // table was cleared: discovery starts over

	// legacy script alone: as before
	t += 10000;
	ui_disc_hello(&ui, B, PORT_N, 1, 0, UI_PAIR_NONE, 4, t);
	CHECK(ui_disc_tick(&ui, t + UI_DISC_WINDOW_MS, 0, &c) && c.ip == B && c.legacy && c.code == UI_PAIR_NONE);
	ui_set_mode(&ui, UI_MODE_LEGACY);
	ui_set_mode(&ui, UI_MODE_WAITING);

	// ---- three PCs, nothing remembered: the chooser ----
	t += 10000;
	ui.dirtyTop = ui.dirtyBot = 0;
	ui_disc_hello(&ui, A, PORT_N, 0, 0xAAAA0001u, codeA, 4, t);
	ui_disc_hello(&ui, B, PORT_N, 0, 0xBBBB0002u, codeB, 4, t + 400);
	ui_disc_hello(&ui, C, PORT_N, 0, 0, codeC, 4, t + 900);
	CHECK(!ui_disc_tick(&ui, t + 1100, 0, &c) && ui.mode == UI_MODE_WAITING && !ui_top_wants_stereo(&ui));
	CHECK(!ui_disc_tick(&ui, t + 1200, 0, &c) && ui.mode == UI_MODE_CHOOSER && ui.dirtyTop && ui.dirtyBot && ui_top_wants_stereo(&ui));
	shot("40_chooser");
	stereo_pair("40b_chooser_stereo_left_right_top");
	CHECK(ui_chooser_row(&ui, 0, &x, &y, &w, &h) == 0 && ui_chooser_row(&ui, 2, &x, &y, &w, &h) == 2 && y + h <= UI_BOT_H);
	CHECK(ui_chooser_row(&ui, 3, &x, &y, &w, &h) == -1);
	CHECK(ui_requests(&ui, t, (UiRequest[UI_MAX_REQ]){{0, 0}}) == 0);
	ui_touch(&ui, 1, 100, 100, &a);                                 // the normal touch UI is off
	CHECK(a.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &a);

	// press row 0, slide to row 2, lift: nothing
	ui_chooser_row(&ui, 0, &x, &y, &w, &h);
	CHECK(!ui_chooser_touch(&ui, 1, x + 20, y + 10, &c) && ui.chooserPress == 0);
	{
		int x2, y2, w2, h2;
		ui_chooser_row(&ui, 2, &x2, &y2, &w2, &h2);
		CHECK(!ui_chooser_touch(&ui, 1, x2 + 20, y2 + 10, &c));
	}
	CHECK(!ui_chooser_touch(&ui, 0, 0, 0, &c) && ui.chooserPress == -1);
	// tap outside every row: nothing
	CHECK(!ui_chooser_touch(&ui, 1, 2, 2, &c) && !ui_chooser_touch(&ui, 0, 0, 0, &c));
	// D-pad: down, down, (down: stays), up; A picks the focused row
	CHECK(!ui_chooser_key(&ui, 1, 0, &c) && ui.chooserFocus == 1);
	CHECK(!ui_chooser_key(&ui, 1, 0, &c) && ui.chooserFocus == 2);
	CHECK(!ui_chooser_key(&ui, 1, 0, &c) && ui.chooserFocus == 2);
	CHECK(!ui_chooser_key(&ui, -1, 0, &c) && ui.chooserFocus == 1);
	CHECK(ui_chooser_key(&ui, 0, 1, &c) && c.ip == B && c.code == codeB && c.assets == 0xBBBB0002u);
	// tap row 2 (held: shown pressed)
	ui_chooser_row(&ui, 2, &x, &y, &w, &h);
	CHECK(!ui_chooser_touch(&ui, 1, x + w - 5, y + h - 2, &c) && ui.chooserPress == 2);
	ui_draw_bottom(&ui, bot);
	write_bmp("40c_chooser_row_pressed_bottom", bot, UI_BOT_W, UI_BOT_H);
	CHECK(ui_chooser_touch(&ui, 0, 0, 0, &c) && c.ip == C && c.code == codeC);
	CHECK(ui.mode == UI_MODE_CHOOSER);                              // main.c connects; ui.c only reports

	// B and C fall silent: one PC left, but the chooser stays until it is tapped
	ui_disc_hello(&ui, A, PORT_N, 0, 0xAAAA0001u, codeA, 4, t + 2900);
	CHECK(!ui_disc_tick(&ui, t + 400 + UI_CAND_EXPIRE_MS, 0, &c) && ui_chooser_row(&ui, 2, &x, &y, &w, &h) == 2);   // exactly 2.5 s: still listed
	CHECK(!ui_disc_tick(&ui, t + 901 + UI_CAND_EXPIRE_MS, 0, &c) && ui.mode == UI_MODE_CHOOSER);
	CHECK(ui_chooser_row(&ui, 0, &x, &y, &w, &h) == 0 && ui_chooser_row(&ui, 1, &x, &y, &w, &h) == -1 && ui.chooserFocus == 0);
	shot("40d_chooser_one_left");
	// A too: back to the waiting screen
	CHECK(!ui_disc_tick(&ui, t + 2901 + UI_CAND_EXPIRE_MS, 0, &c) && ui.mode == UI_MODE_WAITING && ui.dirtyTop);

	// ---- remembered code ----
	t += 20000;
	ui_set_pair(&ui, codeB);
	ui_disc_hello(&ui, A, PORT_N, 0, 1, codeA, 4, t);
	ui_disc_hello(&ui, B, PORT_N, 0, 2, codeB, 4, t + 100);
	CHECK(ui_disc_tick(&ui, t + 1200, 0, &c) && c.ip == B && ui.mode == UI_MODE_WAITING);   // straight to the known PC
	CHECK(!ui_disc_tick(&ui, t + 1200, 1, &c) && ui.mode == UI_MODE_CHOOSER);              // L + R: ask anyway
	ui_set_mode(&ui, UI_MODE_WAITING);
	t += 20000;
	ui_disc_hello(&ui, A, PORT_N, 0, 1, codeB, 4, t);                                          // two PCs with the remembered code
	ui_disc_hello(&ui, B, PORT_N, 0, 2, codeB, 4, t + 100);
	CHECK(!ui_disc_tick(&ui, t + 1200, 0, &c) && ui.mode == UI_MODE_CHOOSER);
	ui_set_mode(&ui, UI_MODE_WAITING);
	t += 20000;
	ui_set_pair(&ui, codeC);                                                                // remembered PC is not there
	ui_disc_hello(&ui, A, PORT_N, 0, 1, codeA, 4, t);
	ui_disc_hello(&ui, B, PORT_N, 0, 2, codeB, 4, t + 100);
	CHECK(!ui_disc_tick(&ui, t + 1200, 0, &c) && ui.mode == UI_MODE_CHOOSER);
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_set_pair(&ui, 0x0C00);                                                               // invalid: same as none
	CHECK(ui.pairCode == UI_PAIR_NONE);

	// ---- a full table: six rows; the seventh PC is not listed ----
	t += 20000;
	ui_disc_hello(&ui, A, PORT_N, 0, 1, codeA, 4, t);
	ui_disc_hello(&ui, B, PORT_N, 0, 2, codeB, 4, t);
	ui_disc_hello(&ui, C, PORT_N, 0, 3, UI_PAIR_NONE, 4, t);                                   // older mod: no code
	ui_disc_hello(&ui, ip4(10, 0, 0, 7), PORT_N, 1, 0, UI_PAIR_NONE, 4, t);                    // legacy script
	ui_disc_hello(&ui, ip4(192, 168, 100, 200), PORT_N, 0, 4, PAIR(0, 5, 6), 4, t);
	ui_disc_hello(&ui, ip4(192, 168, 1, 77), PORT_N, 0, 5, PAIR(8, 3, 3), 4, t);
	ui_disc_hello(&ui, ip4(192, 168, 1, 78), PORT_N, 0, 6, PAIR(1, 1, 1), 4, t);
	CHECK(!ui_disc_tick(&ui, t + 1200, 0, &c) && ui.mode == UI_MODE_CHOOSER);
	CHECK(ui_chooser_row(&ui, 5, &x, &y, &w, &h) == 5 && y + h <= UI_BOT_H && ui_chooser_row(&ui, 6, &x, &y, &w, &h) == -1);
	shot("41_chooser_six");

	// ---- random hellos, ticks and input: nothing may crash or overflow ----
	{
		uint32_t seed = 4711;
		#define RND() rnd_next(&seed)
		for (int i = 0; i < 40000; i++) {
			t += (uint32_t)(RND() % 400);
			if (RND() % 3) ui_disc_hello(&ui, ip4(10, 0, 0, RND() % 10), (uint16_t)RND(), RND() % 5 == 0, (uint32_t)RND(), (uint16_t)(RND() % 8 ? RND() & 0x0FFF : RND()), 4, t);
			if (RND() % 50 == 0) ui_set_pair(&ui, (uint16_t)RND());
			int n = 0, picked = ui_disc_tick(&ui, t, RND() % 4 == 0, &c);
			for (int k = 0; k < UI_MAX_CAND; k++) n += ui.cands[k].used;
			CHECK(n <= UI_MAX_CAND && (ui.mode == UI_MODE_WAITING || ui.mode == UI_MODE_CHOOSER) && (ui.mode != UI_MODE_CHOOSER || n >= 1));
			if (!picked) picked = ui_chooser_touch(&ui, RND() % 3 != 0, RND() % 320, RND() % 240, &c);
			if (!picked) picked = ui_chooser_key(&ui, RND() % 3 - 1, RND() % 9 == 0, &c);
			if (picked) {
				CHECK(c.used && (c.code == UI_PAIR_NONE || ui_pair_valid(c.code)));
				ui_set_mode(&ui, c.legacy ? UI_MODE_LEGACY : UI_MODE_CONNECTED);
				ui_set_mode(&ui, UI_MODE_WAITING);
			}
			if (i % 400 == 0) {
				ui_draw_top_eye(&ui, top, i & 1 ? 1 : -1, 1.0f);
				ui_draw_bottom(&ui, bot);
			}
		}
		#undef RND
	}
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_set_pair(&ui, UI_PAIR_NONE);

	// ---- all twelve symbols (and "no code") on a light and a dark background ----
	for (int i = 0; i < UI_TOP_W * UI_TOP_H; i++) {
		uint8_t v = (i % UI_TOP_W) < UI_TOP_W / 2 ? 255 : 40;
		top[i * 3] = top[i * 3 + 1] = top[i * 3 + 2] = v;
	}
	for (int half = 0; half < 2; half++) {
		for (int sym = 0; sym < 12; sym++)
			ui_draw_symbol(&ui, top, UI_TOP_W, UI_TOP_H, half * 200 + 28 + (sym & 3) * 48, 34 + (sym / 4) * 56, 44, sym);
		ui_draw_symbol(&ui, top, UI_TOP_W, UI_TOP_H, half * 200 + 28, 204, 44, 12);
		ui_draw_symbol(&ui, top, UI_TOP_W, UI_TOP_H, half * 200 + 76, 204, 30, 15);
		for (int sym = 0; sym < 12; sym++)   // small sizes
			ui_draw_symbol(&ui, top, UI_TOP_W, UI_TOP_H, half * 200 + 106 + (sym % 6) * 15, 196 + (sym / 6) * 16, sym < 6 ? 12 : 9, sym);
	}
	write_bmp("42_pair_symbols_top", top, UI_TOP_W, UI_TOP_H);
	{
		static const int rgb[4][3] = {{224, 48, 48}, {48, 192, 64}, {48, 112, 240}, {248, 216, 32}};
		for (int sym = 0; sym < 12; sym++) {
			// centre of each symbol is its colour; its top edge is the dark outline
			const uint8_t *p = top + ((34 + (sym / 4) * 56 + 4) * UI_TOP_W + 28 + (sym & 3) * 48) * 3;
			CHECK(p[0] == rgb[sym & 3][0] && p[1] == rgb[sym & 3][1] && p[2] == rgb[sym & 3][2]);
		}
		const uint8_t *q = top + ((34 - 21) * UI_TOP_W + 28) * 3;   // 1 px inside the circle's top
		CHECK(q[0] == 24 && q[1] == 24 && q[2] == 24);
	}

	// ---- the remembered code on the "SD card" ----
	{
		char path[400];
		snprintf(path, sizeof(path), "%.200s/cache_test/pairdir/pair.bin", outDir);
		remove(path);
		CHECK(pair_load(path) == UI_PAIR_NONE);                 // no file
		CHECK(pair_save(path, codeA) == 1 && pair_load(path) == codeA);   // directories are created
		CHECK(pair_save(path, codeB) == 1 && pair_load(path) == codeB);
		FILE *f = fopen(path, "wb");
		CHECK(f != NULL);
		if (f) { fwrite("junk12", 1, 6, f); fclose(f); }
		CHECK(pair_load(path) == UI_PAIR_NONE);                 // wrong magic
		f = fopen(path, "wb");
		if (f) { fwrite("CCPR\x00\x0C", 1, 6, f); fclose(f); }
		CHECK(pair_load(path) == UI_PAIR_NONE);                 // invalid code
		f = fopen(path, "wb");
		if (f) { fwrite("CCP", 1, 3, f); fclose(f); }
		CHECK(pair_load(path) == UI_PAIR_NONE);                 // cut short
		snprintf(path, sizeof(path), "%.200s/font.bin/x/pair.bin", outDir);
		CHECK(pair_save(path, codeA) == 0 && pair_load(path) == UI_PAIR_NONE);   // no usable card
	}
}

// ------------------------------------------------------------ skin + SD cache
static uint8_t fontBits[2048];             // the test font, for answering requests
static uint8_t atlas[UI_SKIN_BYTES];       // synthetic skin, one colour per cell

// style: 0 framed box, 1 ring only, 2 opaque tile, 3 translucent tile,
//        4 full icon, 5 half icon, 6 icon container
typedef struct { int cell, x, y, w, h, r, g, b, style; } TCell;
static const TCell tcells[] = {
	{UI_SK_BUTTON,      0,  0, 40, 20,  60, 160,  60, 0},
	{UI_SK_BUTTON_HI,  40,  0, 40, 20,  60, 120, 220, 0},
	{UI_SK_BUTTON_OFF, 80,  0, 40, 20,  90,  90,  90, 0},
	{UI_SK_TRACK,       0, 20, 40, 20,  40,  40,  90, 0},
	{UI_SK_HANDLE,     40, 20,  8, 20, 230, 200,  60, 0},
	{UI_SK_HANDLE_HI,  48, 20,  8, 20, 255, 255, 160, 0},
	{UI_SK_TEXTBOX,    56, 20, 24, 20,  20,  20,  20, 0},
	{UI_SK_TEXTBOX_HI, 80, 20, 24, 20,  50,  20,  60, 0},
	{UI_SK_TOOLTIP,     0, 40, 32, 32,  60,  10,  90, 0},
	{UI_SK_SLOT,       32, 40, 18, 18, 170, 130,  90, 0},
	{UI_SK_HOTBAR_SEL, 50, 40, 24, 24, 255, 255, 255, 1},
	{UI_SK_MENU_BG,    74, 40, 16, 16,  70,  50, 110, 2},
	{UI_SK_LIST_BG,    74, 56, 16, 16,   0,  60,  60, 3},
	{UI_SK_HEART_BG,   90, 40,  9,  9, 120,   0,   0, 6},
	{UI_SK_HEART_FULL, 99, 40,  9,  9, 255,  40,  40, 4},
	{UI_SK_HEART_HALF,108, 40,  9,  9, 255,  40,  40, 5},
	{UI_SK_FOOD_BG,    90, 49,  9,  9, 120,  80,   0, 6},
	{UI_SK_FOOD_FULL,  99, 49,  9,  9, 240, 160,  40, 4},
	{UI_SK_FOOD_HALF, 108, 49,  9,  9, 240, 160,  40, 5},
	{UI_SK_PANEL,       0, 72, 24, 24, 200, 180, 220, 0},
};

static void build_atlas(void)
{
	memset(atlas, 0, sizeof(atlas));
	for (int c = 0; c < COUNT(tcells); c++) {
		const TCell *k = &tcells[c];
		for (int yy = 0; yy < k->h; yy++) {
			for (int xx = 0; xx < k->w; xx++) {
				int ring = xx, r = k->r, g = k->g, b = k->b, al = 255;
				if (yy < ring) ring = yy;
				if (k->w - 1 - xx < ring) ring = k->w - 1 - xx;
				if (k->h - 1 - yy < ring) ring = k->h - 1 - yy;
				int d = abs(xx - 4) + abs(yy - 4);
				switch (k->style) {
				case 0:
					if (ring == 0) { r /= 3; g /= 3; b /= 3; }
					else if (ring == 1) { r = r + 70 > 255 ? 255 : r + 70; g = g + 70 > 255 ? 255 : g + 70; b = b + 70 > 255 ? 255 : b + 70; }
					break;
				case 1: if (ring >= 2) al = 0; break;
				case 2: case 3:
					if ((xx / 4 + yy / 4) & 1) { r = r * 3 / 4; g = g * 3 / 4; b = b * 3 / 4; }
					if (k->style == 3) al = 150;
					break;
				case 4: if (d > 4) al = 0; else if (d == 4) { r /= 2; g /= 2; b /= 2; } break;
				case 5: if (d > 4 || xx > 4) al = 0; else if (d == 4) { r /= 2; g /= 2; b /= 2; } break;
				default: if (d > 4) al = 0; else if (d < 4) { r = g = b = 20; } break;
				}
				uint8_t *p = atlas + ((k->y + yy) * UI_SKIN_W + k->x + xx) * 4;
				p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b; p[3] = (uint8_t)al;
			}
		}
	}
}

static void send_skin_part(int part)
{
	pk_begin(8);
	pk_u8(part);
	pk_bytes(atlas + part * 1024, 1024);
	CHECK(pk_send() == 8);
}

static const struct { int id; const char *name; int kind, r, g, b; } testIcons[] = {
	{801, "Diamond Sword", 1, 90, 230, 220}, {802, "Iron Pickaxe", 3, 220, 220, 220},
	{1, "Stone", 0, 125, 125, 125}, {2, "Dirt", 0, 134, 96, 67}, {3, "Oak Planks", 0, 162, 130, 78},
	{4, "Block of Gold", 0, 246, 208, 61}, {300, "Ender Pearl", 2, 30, 120, 105},
	{301, "Enchanted Golden Apple", 2, 235, 190, 50}, {900, "Iron Helmet", 4, 215, 215, 215},
};

static void send_logo_part(int part);

// Plays the PC: answers every request it can. Returns how many it answered.
static int answer(const UiRequest *rq, int n)
{
	int done = 0;
	for (int i = 0; i < n; i++) {
		switch (rq[i].kind) {
		case UI_REQ_FONT:
			pk_begin(1); pk_u8(rq[i].arg); pk_bytes(fontBits + (rq[i].arg & 1) * 1024, 1024); CHECK(pk_send() == 1); done++;
			break;
		case UI_REQ_PALETTE: send_palette(); done++; break;
		case UI_REQ_SKIN: send_skin_part(rq[i].arg); done++; break;
		case UI_REQ_LOGO: send_logo_part(rq[i].arg); done++; break;
		case UI_REQ_ICON:
			for (int k = 0; k < COUNT(testIcons); k++)
				if (testIcons[k].id == rq[i].arg) {
					send_icon(testIcons[k].id, testIcons[k].name, testIcons[k].kind, testIcons[k].r, testIcons[k].g, testIcons[k].b);
					done++;
				}
			break;
		default: CHECK(0); break;
		}
	}
	return done;
}

static const uint8_t *bpx(int x, int y) { return bot + (y * UI_BOT_W + x) * 3; }
static int is_rgb(const uint8_t *p, int r, int g, int b) { return p[0] == r && p[1] == g && p[2] == b; }

static int count_paks(const char *dir)
{
	int n = 0;
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d) return 0;
	while ((e = readdir(d)) != NULL)
		if (strlen(e->d_name) > 4 && strcmp(e->d_name + strlen(e->d_name) - 4, ".pak") == 0) n++;
	closedir(d);
	return n;
}

static void clean_dir(const char *dir)
{
	char path[1024];
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d) return;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.') continue;
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		remove(path);
	}
	closedir(d);
}

static int pak_exists(const PackCache *c, uint32_t id)
{
	char path[400];
	cache_path(c, id, path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (f) fclose(f);
	return f != NULL;
}

static long read_file(const char *path, uint8_t *buf, long max)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	long n = (long)fread(buf, 1, (size_t)max, f);
	fclose(f);
	return n;
}

static void write_file(const char *path, const uint8_t *buf, long n)
{
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (!f) return;
	CHECK((long)fwrite(buf, 1, (size_t)n, f) == n);
	fclose(f);
}

// ------------------------------------------------------- title screen + logo
static uint8_t logoImg[UI_LOGO_BYTES];     // synthetic 256x64 logo, u16 LE pixels

static void logo_put(int x, int y, int r, int g, int b)
{
	if (x < 0 || y < 0 || x >= UI_LOGO_W || y >= UI_LOGO_H) return;
	unsigned p = 0x8000u | (unsigned)(r >> 3) | ((unsigned)(g >> 3) << 5) | ((unsigned)(b >> 3) << 10);
	logoImg[(y * UI_LOGO_W + x) * 2] = (uint8_t)p;
	logoImg[(y * UI_LOGO_W + x) * 2 + 1] = (uint8_t)(p >> 8);
}

// Text in the test font at an integer scale (a stand-in for the real artwork).
static void logo_text(const char *t, int x, int y, int scale, int light, int r, int g, int b)
{
	for (; *t; t++, x += 6 * scale) {
		int c = (unsigned char)*t;
		const uint8_t *gl = &fontBits[((c >> 4) * 8) * 16 + (c & 15)];
		for (int row = 0; row < 8; row++)
			for (int col = 0; col < 8; col++)
				if (gl[row * 16] & (0x80 >> col))
					for (int sy = 0; sy < scale; sy++)
						for (int sx = 0; sx < scale; sx++) {
							int k = light ? 255 - (row * scale + sy) * 110 / (8 * scale) : 255;
							logo_put(x + col * scale + sx, y + row * scale + sy, r * k / 255, g * k / 255, b * k / 255);
						}
	}
}

static void build_logo(void)
{
	memset(logoImg, 0, sizeof(logoImg));
	logo_text("MINECRAFT", 20, 6, 4, 1, 200, 200, 200);      // 216 x 32, grey, lighter at the top
	for (int y = 44; y < 58; y++)
		for (int x = 84; x < 172; x++) logo_put(x, y, 60, 20, 20);
	logo_text("JAVA EDITION", 92, 47, 1, 0, 255, 200, 60);
}

static void send_logo_part(int part)
{
	pk_begin(9);
	pk_u8(part);
	pk_bytes(logoImg + part * 1024, 1024);
	CHECK(pk_send() == 9);
}

static void test_title(void)
{
	UiRequest rq[UI_MAX_REQ];
	UiAction a;
	uint32_t t = 300000;
	static uint8_t ref[UI_BOT_W * UI_BOT_H * 3], eyeL[UI_TOP_W * UI_TOP_H * 3], eyeR[UI_TOP_W * UI_TOP_H * 3];
	MI items[COUNT(titleMenu) + 1];
	memcpy(items, titleMenu, sizeof(titleMenu));
	// the splash arrives with rectangles the 3DS must ignore
	items[COUNT(titleMenu)] = (MI){6, 3, 10, 10, 100, 20, 5, 5, 300, 30, 0, "Also try Terraria!"};
	const int N = COUNT(titleMenu) + 1;

	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	ui_tick(&ui, t);
	send_state(0, 9, 0, 0, 0, 0, 0, 0, 0, NULL, 0);
	CHECK(!ui_title_showing(&ui) && !ui.logoReady && ui.assetsId == 0);
	CHECK(ui_requests(&ui, t, rq) == 0);                // no title screen: the logo is not asked for

	// the same menu without the title flag and without a splash: the reference bottom screen
	CHECK(send_menu(40, 50, 1, 480, 270, 240, "Minecraft", titleMenu, COUNT(titleMenu), 0, COUNT(titleMenu)) == 7);
	CHECK(ui_menu_active(&ui) && !ui.menu.isTitle && !ui_title_showing(&ui));
	ui_draw_bottom(&ui, ref);
	CHECK(ui_requests(&ui, t += 20, rq) == 0);

	// title flag (bit1) + splash item (kind 6)
	CHECK(send_menu(41, 50, 3, 480, 270, 240, "Minecraft", items, N, 0, N) == 7);
	CHECK(ui_menu_active(&ui) && ui.menu.isTitle && ui_title_showing(&ui) && ui_top_wants_stereo(&ui) && ui.menu.total == N);
	{
		const UiMenuItem *sp = &ui.menu.items[N - 1];
		CHECK(sp->kind == UI_MI_SPLASH && strcmp(sp->label, "Also try Terraria!") == 0);
		CHECK(sp->bw == 0 && sp->bh == 0 && sp->tw == 0 && sp->th == 0 && sp->flags == 0);
	}
	ui_draw_bottom(&ui, bot);
	CHECK(memcmp(bot, ref, sizeof(ref)) == 0);          // the splash is not on the bottom screen
	a = tap(8, 8);                                      // where its (ignored) rectangle would be
	CHECK(a.type == UI_ACT_NONE);
	a = tap(160, 62 + 18);                              // "Multiplayer" still works, item numbers unchanged
	CHECK(a.type == UI_ACT_MENU_TAP && a.a == 1 && a.layout == 50);

	// no logo yet: the word in the font; and the logo is requested now
	shot("50_title_no_logo");
	int n = ui_requests(&ui, t += 20, rq);
	CHECK(n == 4 && rq[0].kind == UI_REQ_LOGO && rq[0].arg == 0 && rq[3].kind == UI_REQ_LOGO && rq[3].arg == 3);
	build_logo();
	int asked = 0, maxPart = -1;
	answer(rq, n);
	for (int polls = 0; polls < 200 && !ui.logoReady; polls++) {
		n = ui_requests(&ui, t += 20, rq);
		for (int i = 0; i < n; i++) {
			CHECK(rq[i].kind == UI_REQ_LOGO && rq[i].arg < UI_LOGO_PARTS);
			if (rq[i].arg > maxPart) maxPart = rq[i].arg;
			asked++;
		}
		answer(rq, n);
	}
	printf("logo: %d more part requests, highest part %d\n", asked, maxPart);
	CHECK(ui.logoReady && ui.logoAny && maxPart == UI_LOGO_PARTS - 1 && asked == UI_LOGO_PARTS - 4);
	CHECK(memcmp(ui.logo, logoImg, sizeof(logoImg)) == 0);
	CHECK(ui_requests(&ui, t += 400, rq) == 0);
	pk_begin(9); pk_u8(32); pk_bytes(logoImg, 1024); CHECK(pk_send() == 0);   // bad part number

	ui_tick(&ui, 300000 + 4 * 125);                     // pulse step 4 = largest
	shot("51_title");
	stereo_pair("51b_title_stereo_left_right_top");

	// flat = the mono picture; in 3D the splash is nearest (+6 px), the logo in front (+3), the background behind
	ui_draw_top(&ui, top);
	ui_draw_top_eye(&ui, eyeL, -1, 0.0f);
	CHECK(memcmp(eyeL, top, sizeof(eyeL)) == 0);
	ui_draw_top_eye(&ui, eyeL, -1, 1.0f);
	ui_draw_top_eye(&ui, eyeR, +1, 1.0f);
	{
		int m0 = 999, l0 = 999, r0 = 999, yellow = 0;
		for (int y = 0; y < UI_TOP_H; y++)
			for (int x = 0; x < UI_TOP_W; x++) {
				const uint8_t *pm = top + (y * UI_TOP_W + x) * 3, *pl = eyeL + (y * UI_TOP_W + x) * 3, *pr = eyeR + (y * UI_TOP_W + x) * 3;
				if (pm[0] == 255 && pm[1] == 255 && pm[2] == 0) { yellow++; if (x < m0) m0 = x; }
				if (pl[0] == 255 && pl[1] == 255 && pl[2] == 0 && x < l0) l0 = x;
				if (pr[0] == 255 && pr[1] == 255 && pr[2] == 0 && x < r0) r0 = x;
			}
		printf("splash: %d yellow pixels, left edge mono %d, left eye %d, right eye %d\n", yellow, m0, l0, r0);
		CHECK(yellow > 200 && l0 == m0 + 6 && r0 == m0 - 6);
		// the logo's top-left letter pixel: logo (20, 6) -> screen (8 + 30, 26 + 9)
		int row = 26 + 9 + 1, lm = -1, ll = -1, lr = -1;
		for (int x = 0; x < UI_TOP_W && (lm < 0 || ll < 0 || lr < 0); x++) {
			if (lm < 0 && top[(row * UI_TOP_W + x) * 3] > 150) lm = x;
			if (ll < 0 && eyeL[(row * UI_TOP_W + x) * 3] > 150) ll = x;
			if (lr < 0 && eyeR[(row * UI_TOP_W + x) * 3] > 150) lr = x;
		}
		printf("logo left edge: mono %d, left eye %d, right eye %d\n", lm, ll, lr);
		CHECK(lm == 38 && ll == lm + 3 && lr == lm - 3);
	}

	// the pulse is the only thing that moves: one redraw per step, 8 steps a second
	ui.dirtyTop = 0;
	ui_tick(&ui, 300000 + 4 * 125 + 60);
	CHECK(!ui.dirtyTop);
	ui_tick(&ui, 300000 + 5 * 125);
	CHECK(ui.dirtyTop);
	{
		// and a redraw from the cache gives the same picture as a fresh one
		ui_tick(&ui, 300000 + 4 * 125);
		ui_draw_top(&ui, eyeL);
		CHECK(memcmp(eyeL, top, sizeof(eyeL)) == 0);
	}

	// a long splash stays on the screen; at the smallest pulse step
	items[N - 1].label = "This splash text is deliberately much too long to fit, really it is!";
	CHECK(send_menu(42, 50, 3, 480, 270, 240, "Minecraft", items, N, 0, N) == 7);
	ui_tick(&ui, 300000 + 8 * 125);
	shot("52_title_long_splash");
	// no splash at all
	CHECK(send_menu(43, 50, 3, 480, 270, 240, "Minecraft", titleMenu, COUNT(titleMenu), 0, COUNT(titleMenu)) == 7);
	CHECK(ui_title_showing(&ui));
	ui_draw_top(&ui, top);
	{
		int yellow = 0;
		for (int i = 0; i < UI_TOP_W * UI_TOP_H; i++) yellow += top[i * 3] == 255 && top[i * 3 + 1] == 255 && top[i * 3 + 2] == 0;
		CHECK(yellow == 0);
	}

	// a logo with nothing in it: the font fallback again
	{
		static uint8_t keep[UI_LOGO_BYTES];
		memcpy(keep, logoImg, sizeof(keep));
		memset(logoImg, 0, sizeof(logoImg));
		for (int part = 0; part < UI_LOGO_PARTS; part++) send_logo_part(part);
		CHECK(ui.logoReady && !ui.logoAny && ui.dirtyTop);
		ui_draw_top(&ui, eyeL);
		memcpy(logoImg, keep, sizeof(keep));
		for (int part = 0; part < UI_LOGO_PARTS; part++) send_logo_part(part);
		CHECK(ui.logoAny);
		ui_draw_top(&ui, eyeR);
		CHECK(memcmp(eyeL, eyeR, sizeof(eyeL)) != 0 && memcmp(eyeR, top, sizeof(eyeR)) == 0);
	}

	// other menus keep the overview
	CHECK(send_menu(44, 51, 1, 480, 270, 240, "Options", optionsMenu, COUNT(optionsMenu), 0, COUNT(optionsMenu)) == 7);
	CHECK(ui_menu_active(&ui) && !ui_title_showing(&ui));
	ui.dirtyTop = 0;
	ui_tick(&ui, 300000 + 20 * 125);
	CHECK(!ui.dirtyTop);                                // no pulse redraws outside the title screen
	CHECK(send_menu(45, 51, 0, 480, 270, 0, "", optionsMenu, 0, 0, 0) == 7);
	CHECK(!ui_menu_active(&ui));

	// a new assets id drops the logo
	CHECK(ui_set_assets(&ui, 0x10601060u) == 1 && !ui.logoReady && !ui.logoAny);
	CHECK(ui_set_assets(&ui, 0) == 1);
}

// In a world with the test inventory, nothing picked up.
static void enter_world(void)
{
	send_state(3, 9, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 200, 15, 13, 2, NULL, 0);
	send_inventory();
}

// Polls until nothing more can be answered; returns the ids of unanswerable
// icon requests seen via *unknown (count), and all requests seen via *total.
static void run_requests(uint32_t *t, int *total, int *knownIconRequests)
{
	UiRequest rq[UI_MAX_REQ];
	*total = 0;
	*knownIconRequests = 0;
	for (int polls = 0; polls < 60; polls++) {
		int n = ui_requests(&ui, *t += 20, rq);
		*total += n;
		for (int i = 0; i < n; i++)
			if (rq[i].kind == UI_REQ_ICON)
				for (int k = 0; k < COUNT(testIcons); k++)
					if (testIcons[k].id == rq[i].arg) (*knownIconRequests)++;
		answer(rq, n);
	}
}

static void test_skin_cache(void)
{
	UiRequest rq[UI_MAX_REQ];
	uint32_t t = 500000;
	int n, sx, sy, total, known;
	uint8_t plain[3];
	const uint32_t ID1 = 0x5EED0001u;

	// ================= skin =================
	enter_world();
	CHECK(ui.assetsId == 0 && !ui_menu_active(&ui) && !ui.skinReady);
	// assets id 0 (5-byte hello): the skin is never asked for
	for (int k = 0; k < 4; k++) {
		n = ui_requests(&ui, t += 400, rq);
		for (int i = 0; i < n; i++) CHECK(rq[i].kind != UI_REQ_SKIN);
	}
	ui_slot_rect(&ui, 22, &sx, &sy);
	ui_draw_bottom(&ui, bot);
	memcpy(plain, bpx(sx + 17, sy + 17), 3);           // built-in slot colour

	// hello parsing
	{
		static const uint8_t h9[9] = {'3', 'D', 'S', 'H', 3, 0x01, 0x00, 0xED, 0x5E};
		uint32_t id = 77;
		uint16_t pcode;
		CHECK(ui_parse_hello(h9, 9, &id, &pcode, &helloVer) == 2 && id == ID1);
		CHECK(ui_parse_hello(h9, 5, &id, &pcode, &helloVer) == 2 && id == 0);
		CHECK(ui_parse_hello(h9, 8, &id, &pcode, &helloVer) == 2 && id == 0);     // cut short: no id
		CHECK(ui_parse_hello(h9, 4, &id, &pcode, &helloVer) == 1 && id == 0);     // legacy script
		CHECK(ui_parse_hello(h9, 3, &id, &pcode, &helloVer) == 0);
		CHECK(ui_parse_hello((const uint8_t *)"3DSM\3\1\2\3\4", 9, &id, &pcode, &helloVer) == 0);
	}

	// a 9-byte hello with an assets id: font, skin and icons are dropped
	CHECK(ui_set_assets(&ui, ID1) == 1 && ui_set_assets(&ui, ID1) == 0);
	CHECK(!ui.fontReady && !ui.skinReady && ui.havePalette && ui.icons[801] && !ui.icons[801]->have);
	build_atlas();
	n = ui_requests(&ui, t += 20, rq);
	CHECK(n == 4 && rq[0].kind == UI_REQ_FONT && rq[1].kind == UI_REQ_FONT
		&& rq[2].kind == UI_REQ_SKIN && rq[2].arg == 0 && rq[3].kind == UI_REQ_SKIN && rq[3].arg == 1);
	CHECK(ui_requests(&ui, t += 20, rq) == 0);         // 4 outstanding
	t += 300;                                          // all four are stale now and come again
	int maxSkin = -1, skinRequests = 0, midChecked = 0;
	for (int polls = 0; polls < 400; polls++) {
		n = ui_requests(&ui, t += 20, rq);
		CHECK(n <= UI_MAX_REQ);
		for (int i = 0; i < n; i++) {
			if (rq[i].kind == UI_REQ_SKIN) {
				CHECK(rq[i].arg < UI_SKIN_PARTS);
				if (rq[i].arg > maxSkin) maxSkin = rq[i].arg;
				skinRequests++;
			}
			// icons only once every skin part has been asked for
			if (rq[i].kind == UI_REQ_ICON) CHECK(maxSkin == UI_SKIN_PARTS - 1);
		}
		answer(rq, n);
		if (maxSkin >= 30 && !ui.skinReady && !midChecked) {
			// half a skin is no skin: still the built-in look
			midChecked = 1;
			ui_draw_bottom(&ui, bot);
			CHECK(memcmp(plain, bpx(sx + 17, sy + 17), 3) == 0);
		}
	}
	printf("skin: %d part requests, highest part %d\n", skinRequests, maxSkin);
	CHECK(ui.fontReady && ui.skinReady && maxSkin == UI_SKIN_PARTS - 1 && midChecked && skinRequests == UI_SKIN_PARTS);
	CHECK(memcmp(ui.skin, atlas, sizeof(atlas)) == 0);
	for (int c = 0; c < UI_SK_COUNT; c++) CHECK(ui.skinCell[c]);
	for (int k = 0; k < COUNT(testIcons); k++) CHECK(ui.icons[testIcons[k].id] && ui.icons[testIcons[k].id]->have);

	shot("30_skin_world");
	CHECK(is_rgb(bpx(sx + 17, sy + 17), 170, 130, 90));   // slot cell fill
	tap_slot(13);
	shot("31_skin_tooltip");
	tap_slot(13);
	tap_slot(39);
	shot("31b_skin_tooltip_armor");
	tap_slot(39);
	CHECK(ui.selSlot == -1);

	// a cell that is entirely transparent falls back to the built-in drawing
	for (int y = 40; y < 58; y++) memset(atlas + (y * UI_SKIN_W + 32) * 4, 0, 18 * 4);
	for (int part = 20; part <= 28; part++) send_skin_part(part);
	CHECK(ui.skinReady && !ui.skinCell[UI_SK_SLOT] && ui.skinCell[UI_SK_BUTTON] && ui.skinCell[UI_SK_HOTBAR_SEL] && ui.dirtyBot);
	ui_draw_bottom(&ui, bot);
	CHECK(memcmp(plain, bpx(sx + 17, sy + 17), 3) == 0);
	write_bmp("30b_skin_slot_cell_missing_bottom", bot, UI_BOT_W, UI_BOT_H);
	build_atlas();
	for (int part = 20; part <= 28; part++) send_skin_part(part);
	CHECK(ui.skinCell[UI_SK_SLOT]);

	// menus with the skin
	send_state(0, 9, 0, 0, 0, 0, 0, 0, 0, NULL, 0);
	shot("34_skin_not_in_world");
	CHECK(send_menu(30, 40, 1, 480, 270, 240, "Minecraft", titleMenu, COUNT(titleMenu), 0, COUNT(titleMenu)) == 7);
	shot("32_skin_menu_title");
	printf("skinned button pixels: focused %d,%d,%d  normal %d,%d,%d\n", bpx(30, 38)[0], bpx(30, 38)[1], bpx(30, 38)[2],
		bpx(30, 80)[0], bpx(30, 80)[1], bpx(30, 80)[2]);
	CHECK(is_rgb(bpx(30, 38), 60, 120, 220));          // focused button: highlighted cell
	CHECK(is_rgb(bpx(30, 80), 60, 160, 60));           // normal button
	CHECK(send_menu(31, 41, 1, 480, 270, 390, "Select World", worldMenu, COUNT(worldMenu), 0, 6) == 7);
	CHECK(send_menu(31, 41, 1, 480, 270, 390, "Select World", worldMenu, COUNT(worldMenu), 6, 6) == 7);
	shot("33_skin_menu_worlds");
	{
		// scroll to the bottom to see the inactive buttons
		UiAction a;
		ui_touch(&ui, 1, 150, 230, &a);
		for (int y = 220; y >= 10; y -= 10) ui_touch(&ui, 1, 150, y, &a);
		ui_touch(&ui, 0, 0, 0, &a);
		ui_draw_bottom(&ui, bot);
		write_bmp("33b_skin_menu_worlds_scrolled_bottom", bot, UI_BOT_W, UI_BOT_H);
	}
	CHECK(send_menu(32, 42, 1, 480, 270, 240, "Options", optionsMenu, COUNT(optionsMenu), 0, COUNT(optionsMenu)) == 7);
	shot("35_skin_menu_options");
	CHECK(send_menu(33, 42, 0, 480, 270, 0, "", optionsMenu, 0, 0, 0) == 7);
	CHECK(!ui_menu_active(&ui));

	// the chooser with the skin's buttons
	ui_set_mode(&ui, UI_MODE_WAITING);
	ui_disc_hello(&ui, ip4(192, 168, 1, 20), PORT_N, 0, 1, PAIR(4, 11, 2), 4, t);
	ui_disc_hello(&ui, ip4(192, 168, 1, 31), PORT_N, 0, 2, PAIR(1, 0, 10), 4, t);
	{
		UiCand c;
		CHECK(!ui_disc_tick(&ui, t + UI_DISC_WINDOW_MS, 0, &c) && ui.mode == UI_MODE_CHOOSER);
	}
	shot("37_skin_chooser");
	ui_set_mode(&ui, UI_MODE_CONNECTED);

	// ================= SD cache (a temp directory stands in for the card) =================
	static uint8_t ref[UI_BOT_W * UI_BOT_H * 3], refTop[UI_TOP_W * UI_TOP_H * 3];
	static uint8_t full[CACHE_REC_OFF + 32 * CACHE_REC_SIZE], bad[sizeof(full)];
	static PackCache pc, pc2;
	char dir[300], path[400], sub[200];
	long size;

	snprintf(sub, sizeof(sub), "%s/cache_test", outDir);
	snprintf(dir, sizeof(dir), "%s/packs", sub);          // parent does not exist either: created on demand
	clean_dir(dir);
	CHECK(count_paks(dir) == 0);

	enter_world();
	ui_draw_bottom(&ui, ref);
	ui_draw_top(&ui, refTop);

	// attach the cache to what is in memory (same id: nothing is dropped)
	cache_init(&pc, dir);
	cache_switch(&pc, &ui, ID1, 1000);
	CHECK(ui.fontReady && ui.skinReady && ui.iconLoader != NULL);
	CHECK(cache_dirty(&pc, &ui) && count_paks(dir) == 0);
	cache_tick(&pc, &ui, 1000 + CACHE_FLUSH_MS - 1);     // not yet
	CHECK(count_paks(dir) == 0);
	cache_tick(&pc, &ui, 1000 + CACHE_FLUSH_MS);         // store
	CHECK(count_paks(dir) == 1 && pak_exists(&pc, ID1) && !cache_dirty(&pc, &ui) && !pc.broken);
	CHECK(pc.flags == 7 && pc.count == COUNT(testIcons));
	CHECK(cache_flush(&pc, &ui) == 0);                    // nothing unsaved: no write
	cache_path(&pc, ID1, path, sizeof(path));
	size = read_file(path, full, sizeof(full));
	printf("cache file %s: %ld bytes\n", path, size);
	CHECK(size == CACHE_REC_OFF + COUNT(testIcons) * CACHE_REC_SIZE);

	// assets id 0: memory is dropped, nothing is read or written
	cache_switch(&pc, &ui, 0, 30000);
	CHECK(!ui.fontReady && !ui.skinReady && ui.iconLoader == NULL && !ui.icons[801]->have);
	enter_world();
	run_requests(&t, &total, &known);
	CHECK(ui.fontReady && !ui.skinReady && known == COUNT(testIcons));
	cache_tick(&pc, &ui, 30000 + 5 * CACHE_FLUSH_MS);
	CHECK(cache_flush(&pc, &ui) == 0 && !cache_dirty(&pc, &ui));
	CHECK(count_paks(dir) == 1 && !pak_exists(&pc, 0));

	// "next start": a fresh cache object finds the file; font, palette and skin
	// come from it and the icons are read from it instead of being requested
	cache_init(&pc2, dir);
	cache_switch(&pc2, &ui, ID1, 90000);
	CHECK(ui.fontReady && ui.skinReady && ui.havePalette && pc2.exists && pc2.count == COUNT(testIcons));
	CHECK(memcmp(ui.skin, atlas, sizeof(atlas)) == 0 && memcmp(ui.font, fontBits, 2048) == 0);
	CHECK(!ui.icons[801]->have);
	enter_world();
	n = ui_requests(&ui, t += 400, rq);
	CHECK(n == 0);                                        // not even a font request
	run_requests(&t, &total, &known);
	printf("after reopening the cache: %d requests, %d of them for cached icons\n", total, known);
	CHECK(known == 0);
	for (int k = 0; k < COUNT(testIcons); k++) {
		const UiIcon *ic = ui.icons[testIcons[k].id];
		CHECK(ic && ic->have && strcmp(ic->name, testIcons[k].name) == 0);
	}
	shot("36_skin_from_cache");
	ui_draw_bottom(&ui, bot);
	ui_draw_top(&ui, top);
	CHECK(memcmp(bot, ref, sizeof(ref)) == 0 && memcmp(top, refTop, sizeof(refTop)) == 0);
	CHECK(!cache_dirty(&pc2, &ui) && cache_flush(&pc2, &ui) == 0);

	// a new icon is appended to the same file, the others stay
	send_icon(999, "Mystery", 2, 200, 50, 200);
	CHECK(cache_dirty(&pc2, &ui) && cache_flush(&pc2, &ui) == 1 && pc2.count == COUNT(testIcons) + 1);
	size = read_file(path, full, sizeof(full));
	CHECK(size == CACHE_REC_OFF + (COUNT(testIcons) + 1) * CACHE_REC_SIZE);

	// the title logo is stored in the same file
	build_logo();
	for (int part = 0; part < UI_LOGO_PARTS; part++) send_logo_part(part);
	CHECK(ui.logoReady && cache_dirty(&pc2, &ui) && cache_flush(&pc2, &ui) == 1 && pc2.flags == 15 && !cache_dirty(&pc2, &ui));
	CHECK(read_file(path, full, sizeof(full)) == size);

	// damaged files are rejected and deleted
	for (int v = 0; v < 8; v++) {
		long len = size;
		cache_switch(&pc2, &ui, 0, 0);
		memcpy(bad, full, (size_t)size);
		switch (v) {
		case 0: len = size - 1; break;                      // last record cut short
		case 1: len = CACHE_REC_OFF - 1; break;             // fixed part cut short
		case 2: len = 10; break;
		case 3: bad[0] = 'X'; break;                        // magic
		case 4: bad[4] = 1; break;                          // the older format (no logo)
		case 5: bad[8] ^= 1; break;                         // some other id
		case 6: bad[12] |= 16; break;                        // unknown flag
		default: bad[20] = 0xFF; bad[21] = 0x7F; break;     // absurd record count
		}
		write_file(path, bad, len);
		cache_switch(&pc2, &ui, ID1, 0);
		CHECK(!ui.fontReady && !ui.skinReady && !ui.logoReady && !pc2.exists && !pak_exists(&pc2, ID1));
		enter_world();
		n = ui_requests(&ui, t += 400, rq);
		CHECK(n == 4 && rq[0].kind == UI_REQ_FONT);          // back to asking the PC
	}
	// an index entry that points past the stored records is ignored
	cache_switch(&pc2, &ui, 0, 0);
	memcpy(bad, full, (size_t)size);
	bad[CACHE_INDEX_OFF + 801 * 2] = 0xFF; bad[CACHE_INDEX_OFF + 801 * 2 + 1] = 0x0F;
	write_file(path, bad, size);
	cache_switch(&pc2, &ui, ID1, 0);
	CHECK(pc2.exists && ui.skinReady && pc2.index[801] == 0 && pc2.index[802] != 0);
	// the good file again
	cache_switch(&pc2, &ui, 0, 0);
	write_file(path, full, size);
	cache_switch(&pc2, &ui, ID1, 0);
	CHECK(pc2.exists && ui.fontReady && ui.skinReady && pc2.index[801] != 0);
	CHECK(ui.logoReady && ui.logoAny && memcmp(ui.logo, logoImg, sizeof(logoImg)) == 0);   // logo back from the card

	// LRU: eight files at most
	for (uint32_t k = 1; k <= 7; k++) {
		cache_switch(&pc2, &ui, 0xA0000000u + k, 0);
		CHECK(!ui.fontReady);
		pk_begin(1); pk_u8(0); pk_bytes(fontBits, 1024); CHECK(pk_send() == 1);
		pk_begin(1); pk_u8(1); pk_bytes(fontBits + 1024, 1024); CHECK(pk_send() == 1);
		CHECK(cache_flush(&pc2, &ui) >= 1);
	}
	CHECK(count_paks(dir) == 8 && pak_exists(&pc2, ID1));
	cache_switch(&pc2, &ui, 0xA0000008u, 0);              // the 9th id
	CHECK(count_paks(dir) == 8);                          // nothing happens until there is something to store
	pk_begin(1); pk_u8(0); pk_bytes(fontBits, 1024); CHECK(pk_send() == 1);
	pk_begin(1); pk_u8(1); pk_bytes(fontBits + 1024, 1024); CHECK(pk_send() == 1);
	CHECK(cache_flush(&pc2, &ui) >= 1);
	CHECK(count_paks(dir) == 8 && !pak_exists(&pc2, ID1) && pak_exists(&pc2, 0xA0000001u) && pak_exists(&pc2, 0xA0000008u));
	cache_switch(&pc2, &ui, 0xA0000001u, 0);              // use the oldest one: now the newest
	CHECK(ui.fontReady && pc2.exists);
	cache_switch(&pc2, &ui, 0xA0000009u, 0);
	pk_begin(1); pk_u8(0); pk_bytes(fontBits, 1024); CHECK(pk_send() == 1);
	pk_begin(1); pk_u8(1); pk_bytes(fontBits + 1024, 1024); CHECK(pk_send() == 1);
	CHECK(cache_flush(&pc2, &ui) >= 1);
	CHECK(count_paks(dir) == 8 && pak_exists(&pc2, 0xA0000001u) && !pak_exists(&pc2, 0xA0000002u) && pak_exists(&pc2, 0xA0000009u));
	// a stray invalid .pak in the directory is cleaned up by the next scan
	cache_path(&pc2, 0xBAD0BAD0u, path, sizeof(path));
	write_file(path, (const uint8_t *)"junk", 4);
	cache_switch(&pc2, &ui, 0xA0000001u, 0);
	CHECK(!pak_exists(&pc2, 0xBAD0BAD0u) && count_paks(dir) == 8);

	// no usable directory (here: a file where the directory should be): no cache, no crash
	cache_switch(&pc2, &ui, 0, 0);
	snprintf(dir, sizeof(dir), "%s/font.bin/packs", outDir);
	cache_init(&pc, dir);
	cache_switch(&pc, &ui, 0xB0000001u, 0);
	pk_begin(1); pk_u8(0); pk_bytes(fontBits, 1024); CHECK(pk_send() == 1);
	pk_begin(1); pk_u8(1); pk_bytes(fontBits + 1024, 1024); CHECK(pk_send() == 1);
	CHECK(cache_dirty(&pc, &ui));
	CHECK(cache_flush(&pc, &ui) == 0 && pc.broken && !cache_dirty(&pc, &ui));
	cache_tick(&pc, &ui, 5 * CACHE_FLUSH_MS);
	enter_world();
	run_requests(&t, &total, &known);                     // icons simply come from the PC
	CHECK(known == COUNT(testIcons) && ui.icons[801]->have);
	cache_switch(&pc, &ui, 0, 0);
	CHECK(ui.iconLoader == NULL && ui.assetsId == 0);
}

static int rnd_next(uint32_t *seed)
{
	*seed = *seed * 1664525u + 1013904223u;
	return (int)(*seed >> 16);
}

static void fuzz(void)
{
	// Malformed input must never crash or be accepted with a short length.
	uint32_t seed = 12345;
	static const int minLen[13] = {0, 5 + 1025, 5 + 768, 5 + 18, 5 + 3 + 520, 5 + 205, 5 + 1058, 5 + 15, 5 + 1025, 5 + 1025, 5 + 9, 5 + 13, 5 + 1};
	int accepted = 0;
	static PackCache fz;
	char fzDir[300];
	int hellos = 0;
	snprintf(fzDir, sizeof(fzDir), "%.200s/cache_fuzz/packs", outDir);
	clean_dir(fzDir);
	cache_init(&fz, fzDir);
	for (int i = 0; i < 300000; i++) {
		seed = seed * 1664525u + 1013904223u;
		int len = (int)((seed >> 8) % 1200);
		for (int k = 0; k < len; k++) { seed = seed * 1664525u + 1013904223u; pkt[k] = (uint8_t)(seed >> 24); }
		if (len >= 5 && (i & 3)) { memcpy(pkt, "3DSM", 4); pkt[4] = (uint8_t)((seed >> 10) % 13); }
		if (len >= 23 && pkt[4] == 3 && (i & 4)) pkt[22] = (uint8_t)(pkt[22] % 14);
		if (len >= 8 && pkt[4] == 4 && (i & 4)) pkt[7] = (uint8_t)(pkt[7] % 4);
		if (len >= 4 && (i & 7) == 5) memcpy(pkt, "3DSH", 4);
		{
			// hellos of every length, with and without an assets id
			uint32_t id = 123;
			uint16_t pcode = 5;
			int h = ui_parse_hello(pkt, len, &id, &pcode, &helloVer);
			CHECK(pcode == UI_PAIR_NONE || (h == 2 && len >= 11 && ui_pair_valid(pcode) && pcode == (pkt[9] | (pkt[10] << 8))));
			CHECK(h >= 0 && h <= 2 && (h == 2 || id == 0) && (h != 0) == (len >= 4 && memcmp(pkt, "3DSH", 4) == 0));
			if (h == 2) {
				CHECK(id == (len >= 9 ? (uint32_t)pkt[5] | ((uint32_t)pkt[6] << 8) | ((uint32_t)pkt[7] << 16) | ((uint32_t)pkt[8] << 24) : 0u));
				// what main.c does with it; a dozen different ids, some of them 0
				if ((++hellos % 50) == 0) cache_switch(&fz, &ui, id % 12 ? 0xF0000000u + id % 12 : 0, (uint32_t)i);
			}
		}
		cache_tick(&fz, &ui, (uint32_t)i);
		int t = ui_packet(&ui, pkt, len);
		if (t) { accepted++; CHECK(t >= 1 && t <= 12 && len >= minLen[t]); }
		if ((i % 5000) == 0) {
			UiRequest rq[UI_MAX_REQ];
			UiAction a;
			CHECK(ui_requests(&ui, (uint32_t)i, rq) <= UI_MAX_REQ);
			ui_touch(&ui, (i / 5000) & 1, (int)(seed % 320), (int)((seed >> 12) % 240), &a);
			ui_draw_top(&ui, top);
			ui_draw_bottom(&ui, bot);
		}
	}
	// truncated versions of every valid type
	for (int t = 1; t <= 12; t++) {
		memset(pkt, 0, sizeof(pkt));
		memcpy(pkt, "3DSM", 4);
		pkt[4] = (uint8_t)t;
		if (t == 4) pkt[7] = 1;
		if (t == 6) pkt[5] = 1;
		for (int len = 0; len < minLen[t]; len++) CHECK(ui_packet(&ui, pkt, len) == 0);
		CHECK(ui_packet(&ui, pkt, minLen[t]) == t);
	}
	// structured MENU fuzz: plausible headers and items with random damage
	for (int i = 0; i < 60000; i++) {
		#define RND() rnd_next(&seed)
		int total = RND() % 100, first = RND() % 20, count = RND() % 12, tl = RND() % 44;
		pk_begin(7);
		pk_u16(RND() % 5); pk_u16(RND() % 3); pk_u8(RND() % 4 ? 1 : RND() % 256); pk_u8(total); pk_u8(first); pk_u8(count);
		pk_u16(RND() % 3 ? 480 : RND()); pk_u16(RND() % 3 ? 270 : RND()); pk_u16(RND());
		pk_u8(tl);
		for (int k = 0; k < tl; k++) pk_u8(RND());
		for (int k = 0; k < count && pktLen < 900; k++) {
			int ll = RND() % 84;
			pk_u8(RND() % 7); pk_u8(RND());
			for (int b = 0; b < 16; b++) pk_u8(RND() % 4 ? RND() % 2 : RND());
			pk_u8(RND()); pk_u8(ll);
			for (int b = 0; b < ll; b++) pk_u8(RND());
		}
		int len = RND() % 8 ? pktLen : RND() % (pktLen + 1);
		int t = ui_packet(&ui, pkt, len);
		CHECK(t == 0 || t == 7);
		if ((i % 500) == 0) {
			UiAction a;
			int it; uint16_t lay; const char *tx, *ti;
			ui_tick(&ui, (uint32_t)i * 7u);
			ui_touch(&ui, (i / 500) % 3 != 0, RND() % 320, RND() % 240, &a);
			ui_take_keyboard_request(&ui, &it, &lay, &tx, &ti);
			ui_draw_top(&ui, top);
			ui_draw_top_eye(&ui, top, (i / 500) & 1 ? 1 : -1, 1.0f);
			ui_draw_bottom(&ui, bot);
		}
		#undef RND
	}
	cache_flush(&fz, &ui);
	printf("fuzz: %d hellos, %d cache files\n", hellos, count_paks(fzDir));
	CHECK(hellos > 1000 && !fz.broken && count_paks(fzDir) >= 1 && count_paks(fzDir) <= CACHE_MAX_FILES && !pak_exists(&fz, 0));
	cache_switch(&fz, &ui, 0, 0);
	printf("fuzz done, %d random packets accepted\n", accepted);
}

int main(int argc, char **argv)
{
	const char *fontPath = argc > 1 ? argv[1] : "tools/out/font.bin";
	if (argc > 2) outDir = argv[2];

	uint8_t font[2048];
	FILE *f = fopen(fontPath, "rb");
	if (!f || fread(font, 1, 2048, f) != 2048) { printf("cannot read %s\n", fontPath); return 1; }
	fclose(f);

	UiRequest rq[UI_MAX_REQ];
	UiAction a;
	int n;

	// ---- 1. waiting screen (built-in font) ----
	ui_init(&ui);
	ui_set_ip(&ui, "192.168.1.57");
	ui_set_model(&ui, 0);                             // pretend old 3DS: shows the note
	ui_set_battery(&ui, 0x84);                       // level 4, charging
	CHECK(ui.dirtyTop && ui.dirtyBot);
	shot("01_waiting");

	// built-in font sheet (via the error screen) and the legacy screen
	ui_set_error(&ui, " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNO", "PQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~");
	shot("00_builtin_font");
	ui_set_mode(&ui, UI_MODE_LEGACY);
	shot("06_legacy");

	// ---- 2. connect: asset requests ----
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	n = ui_requests(&ui, 1000, rq);
	CHECK(n == 3 && rq[0].kind == UI_REQ_FONT && rq[0].arg == 0 && rq[1].kind == UI_REQ_FONT && rq[1].arg == 1 && rq[2].kind == UI_REQ_PALETTE);
	CHECK(ui_requests(&ui, 1100, rq) == 0);           // nothing new, not yet stale
	CHECK(ui_requests(&ui, 1300, rq) == 3);           // resent after 300 ms
	shot("07_connected_no_state");

	pk_begin(1); pk_u8(0); pk_bytes(font, 1024); CHECK(pk_send() == 1);
	CHECK(!ui.fontReady);
	pk_begin(1); pk_u8(1); pk_bytes(font + 1024, 1024); CHECK(pk_send() == 1);
	CHECK(ui.fontReady);
	pk_begin(1); pk_u8(2); pk_bytes(font, 1024); CHECK(pk_send() == 0);   // bad part number
	send_palette();
	CHECK(ui_requests(&ui, 1700, rq) == 0);           // all assets held

	ui_set_battery(&ui, 2);
	// ---- 3. not in a world ----
	send_state(0, 7, 0, 0, 0, 0, 0, 0, 0, NULL, 0);
	shot("05_not_in_world");

	// ---- 4. world: chunks, players, inventory ----
	send_chunks(7);
	static const Other others[3] = {
		{PLAYER_X + 0.5 + 34, PLAYER_Z - 0.25 - 12, "Alex"},              // on the map, north-east
		{PLAYER_X + 0.5 - 300, PLAYER_Z - 0.25 - 150, "Steve"},           // off the map, north-west
		{PLAYER_X + 0.5 + 143, PLAYER_Z - 0.25 + 10, "Notch_the_Great1"}, // off the map, east (16-char name)
	};
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);
	CHECK(ui.dirtyTop);
	ui.dirtyTop = 0;
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);
	CHECK(!ui.dirtyTop);                              // identical STATE: no redraw
	// a move of less than a map pixel / a yaw change below the drawn step: no redraw either
	send_state(3, 7, PLAYER_X + 0.5 + 1.0 / 16, PLAYER_Z - 0.25, 64, 41, 15, 13, 2, others, 3);
	CHECK(!ui.dirtyTop);
	send_state(3, 7, PLAYER_X + 0.5 + 0.5, PLAYER_Z - 0.25, 64, 41, 15, 13, 2, others, 3);
	CHECK(ui.dirtyTop);                               // one map pixel
	ui.dirtyTop = 0;
	send_state(3, 7, PLAYER_X + 0.5 + 0.5, PLAYER_Z - 0.25, 64, 41, 14, 13, 2, others, 3);
	CHECK(ui.dirtyTop);                               // health
	ui.dirtyTop = 0;
	send_state(3, 7, PLAYER_X + 0.5 + 0.5, PLAYER_Z - 0.25, 64, 48, 14, 13, 2, others, 3);
	CHECK(ui.dirtyTop);                               // yaw by more than a step
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);

	// id, count, damage, flags
	inv[0] = (TestSlot){801, 1, 200, 1};   // enchanted sword, lightly used
	inv[1] = (TestSlot){802, 1, 60, 0};    // pickaxe, mostly worn
	inv[2] = (TestSlot){1, 64, 0, 0};      // stone x64
	inv[3] = (TestSlot){2, 37, 0, 0};      // dirt x37
	inv[5] = (TestSlot){300, 16, 0, 0};    // ender pearl x16
	inv[8] = (TestSlot){999, 5, 0, 0};     // icon never sent -> placeholder
	inv[9] = (TestSlot){3, 64, 0, 0};
	inv[10] = (TestSlot){4, 12, 0, 0};
	inv[13] = (TestSlot){301, 3, 0, 1};    // enchanted ball
	inv[17] = (TestSlot){1, 2, 0, 0};
	inv[20] = (TestSlot){1500, 1, 10, 0};  // no icon, nearly broken
	inv[27] = (TestSlot){2, 64, 0, 0};
	inv[35] = (TestSlot){300, 1, 0, 0};
	inv[39] = (TestSlot){900, 1, 128, 0};  // helmet, half durability
	inv[38] = (TestSlot){5000, 1, 0, 1};   // id beyond the icon table
	inv[40] = (TestSlot){4, 1, 0, 0};      // off hand
	send_inventory();

	n = ui_requests(&ui, 2000, rq);
	CHECK(n == 4);
	for (int i = 0; i < n; i++) CHECK(rq[i].kind == UI_REQ_ICON);
	printf("first icon requests: %d %d %d %d\n", rq[0].arg, rq[1].arg, rq[2].arg, rq[3].arg);
	CHECK(ui_requests(&ui, 2010, rq) == 0);           // 4 outstanding: nothing more

	send_icon(801, "Diamond Sword", 1, 90, 230, 220);
	send_icon(802, "Iron Pickaxe", 3, 220, 220, 220);
	send_icon(1, "Stone", 0, 125, 125, 125);
	send_icon(2, "Dirt", 0, 134, 96, 67);
	send_icon(3, "Oak Planks", 0, 162, 130, 78);
	send_icon(4, "Block of Gold", 0, 246, 208, 61);
	send_icon(300, "Ender Pearl", 2, 30, 120, 105);
	send_icon(301, "Enchanted Golden Apple", 2, 235, 190, 50);
	send_icon(900, "Iron Helmet", 4, 215, 215, 215);
	n = ui_requests(&ui, 2020, rq);                   // answered ones retire, the rest start
	CHECK(n == 2);                                    // 999 and 1500 remain unanswered
	CHECK(ui_requests(&ui, 2400, rq) == 2);

	shot("02_world");

	// ---- stereo pair (3D slider at full): left | right, side by side ----
	{
		static uint8_t eyeL[UI_TOP_W * UI_TOP_H * 3], eyeR[UI_TOP_W * UI_TOP_H * 3], pair[2 * UI_TOP_W * UI_TOP_H * 3];
		CHECK(ui_top_is_map(&ui));
		ui_draw_top(&ui, top);
		ui_draw_top_eye(&ui, eyeL, -1, 1.0f);
		ui_draw_top_eye(&ui, eyeR, +1, 1.0f);
		for (int y = 0; y < UI_TOP_H; y++) {
			memcpy(pair + y * 2 * UI_TOP_W * 3, eyeL + y * UI_TOP_W * 3, UI_TOP_W * 3);
			memcpy(pair + (y * 2 * UI_TOP_W + UI_TOP_W) * 3, eyeR + y * UI_TOP_W * 3, UI_TOP_W * 3);
		}
		write_bmp("10_stereo_left_right_top", pair, 2 * UI_TOP_W, UI_TOP_H);
		// Red/cyan anaglyph of the same pair (red = left eye) for a quick look.
		for (int i = 0; i < UI_TOP_W * UI_TOP_H; i++) {
			pair[i * 3] = (uint8_t)((eyeL[i * 3] * 77 + eyeL[i * 3 + 1] * 150 + eyeL[i * 3 + 2] * 29) >> 8);
			pair[i * 3 + 1] = eyeR[i * 3 + 1];
			pair[i * 3 + 2] = eyeR[i * 3 + 2];
		}
		write_bmp("10b_stereo_anaglyph_top", pair, UI_TOP_W, UI_TOP_H);

		// The orange tower is 30 blocks above the player: it must pop OUT, i.e.
		// sit 6 px to the RIGHT in the left eye and 6 px to the LEFT in the right eye.
		int row = 144, m0 = -1, m1 = -1, l0 = -1, l1 = -1, r0 = -1, r1 = -1;
		for (int x = 0; x < UI_TOP_W; x++) {
			const uint8_t *pm = top + (row * UI_TOP_W + x) * 3, *pl = eyeL + (row * UI_TOP_W + x) * 3, *pr = eyeR + (row * UI_TOP_W + x) * 3;
			if (pm[0] == 216 && pm[1] == 127 && pm[2] == 51) { if (m0 < 0) m0 = x; m1 = x; }
			if (pl[0] == 216 && pl[1] == 127 && pl[2] == 51) { if (l0 < 0) l0 = x; l1 = x; }
			if (pr[0] == 216 && pr[1] == 127 && pr[2] == 51) { if (r0 < 0) r0 = x; r1 = x; }
		}
		printf("tower columns: mono %d..%d  left eye %d..%d  right eye %d..%d\n", m0, m1, l0, l1, r0, r1);
		CHECK(m0 >= 0 && l0 == m0 + 6 && l1 == m1 + 6 && r0 == m0 - 6 && r1 == m1 - 6);
		// HUD and the player arrow are at screen depth: identical in both eyes.
		CHECK(memcmp(eyeL + 228 * UI_TOP_W * 3, eyeR + 228 * UI_TOP_W * 3, 90 * 3) == 0);
		CHECK(memcmp(eyeL + (120 * UI_TOP_W + 196) * 3, eyeR + (120 * UI_TOP_W + 196) * 3, 8 * 3) == 0);
		// strength 0 = mono
		ui_draw_top_eye(&ui, eyeL, -1, 0.0f);
		CHECK(memcmp(eyeL, top, sizeof(eyeL)) == 0);

		// rough cost of one map redraw on this PC (not a 3DS measurement)
		clock_t c0 = clock();
		for (int i = 0; i < 500; i++) ui_draw_top(&ui, top);
		clock_t c1 = clock();
		for (int i = 0; i < 500; i++) ui_draw_top_eye(&ui, eyeL, -1, 1.0f);
		clock_t c2 = clock();
		printf("host timing: mono map %.3f ms, one stereo eye %.3f ms per redraw\n",
			(double)(c1 - c0) * 1000.0 / CLOCKS_PER_SEC / 500.0, (double)(c2 - c1) * 1000.0 / CLOCKS_PER_SEC / 500.0);
	}

	// arrow orientation: yaw 0 = up (north), 64 = right (east), 128 = down
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 0, 20, 20, 2, others, 3);
	ui_draw_top(&ui, top); write_bmp("02b_yaw0_north_top", top, UI_TOP_W, UI_TOP_H);
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 64, 1, 0, 2, others, 3);
	ui_draw_top(&ui, top); write_bmp("02c_yaw64_east_top", top, UI_TOP_W, UI_TOP_H);
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);

	// ---- 5. touch logic ----
	a = tap_slot(4);                                   // empty hotbar slot, nothing picked
	CHECK(a.type == UI_ACT_SELECT && a.a == 4 && ui.selSlot == -1);
	a = tap_slot(22);                                  // empty main slot: nothing
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == -1);
	a = tap_slot(13);                                  // pick up
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == 13 && ui.dirtyBot);
	shot("04_selected_tooltip");
	a = tap_slot(22);                                  // swap 13 <-> 22
	CHECK(a.type == UI_ACT_SWAP && a.a == 13 && a.b == 22 && ui.selSlot == -1);
	a = tap_slot(0);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == 0);
	a = tap_slot(0);                                   // same hotbar slot again
	CHECK(a.type == UI_ACT_SELECT && a.a == 0 && ui.selSlot == -1);
	a = tap_slot(39);                                  // helmet: tooltip must go below
	CHECK(ui.selSlot == 39);
	shot("04b_selected_armor");
	a = tap_slot(39);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == -1);
	int bx, by, bw, bh;
	ui_button_rect(&ui, UI_BTN_DROP, &bx, &by, &bw, &bh);
	a = tap(bx + 5, by + 5);                           // Drop with nothing picked: one item from the hand (hotbar slot 2)
	CHECK(a.type == UI_ACT_DROP && a.a == 2 && a.b == 1 && ui.selSlot == -1);
	finish_soft_tap();
	tap_slot(8);                                       // placeholder item, hotbar right edge
	shot("04c_selected_placeholder");
	a = tap(bx + 5, by + 5);
	CHECK(a.type == UI_ACT_DROP && a.a == 8 && a.b == 1 && ui.selSlot == 8);   // stays selected for the next tap
	finish_soft_tap();
	a = tap_slot(8);
	CHECK(a.type == UI_ACT_SELECT && a.a == 8 && ui.selSlot == -1);

	// momentary soft buttons
	ui_button_rect(&ui, UI_BTN_PICK, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, bx + 10, by + 10, &a);
	CHECK(ui.soft == UI_SOFT_PICK && a.type == UI_ACT_NONE);
	shot("04d_perspective_held");
	CHECK(ui_soft_pending(&ui));
	ui_touch(&ui, 1, bx + 10, by - 60, &a);            // slid off
	CHECK(ui.soft == 0);
	ui_touch(&ui, 0, 0, 0, &a);
	ui_button_rect(&ui, UI_BTN_SWAP, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, bx + 10, by + 10, &a);
	CHECK(ui.soft == UI_SOFT_SWAP);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(ui.soft == 0);
	finish_soft_tap();

	// battery saver: soft bit2, no requests, the wake tap is swallowed
	ui_button_rect(&ui, UI_BTN_SAVER, &bx, &by, &bw, &bh);
	{
		// pressing the button changes only the button area -> small dirty rect
		static uint8_t before[UI_BOT_W * UI_BOT_H * 3];
		int x0, y0, x1, y1, px, py, pw, ph;
		ui_button_rect(&ui, UI_BTN_PICK, &px, &py, &pw, &ph);
		ui_draw_bottom(&ui, before);
		ui_touch(&ui, 1, px + 10, py + 10, &a);
		ui_draw_bottom(&ui, bot);
		CHECK(ui_diff_rect(bot, before, UI_BOT_W, UI_BOT_H, &x0, &y0, &x1, &y1));
		printf("dirty rect for a button press: %d,%d .. %d,%d\n", x0, y0, x1, y1);
		CHECK(x0 >= px && y0 >= py && x1 < px + pw && y1 < py + ph);
		CHECK(!ui_diff_rect(bot, bot, UI_BOT_W, UI_BOT_H, &x0, &y0, &x1, &y1));
		ui_touch(&ui, 0, 0, 0, &a);
		finish_soft_tap();
		ui_tick(&ui, 0);
	}
	tap(bx + 5, by + 5);
	CHECK(ui.saver && ui.soft == UI_SOFT_SAVER);
	CHECK(ui_requests(&ui, 5000, rq) == 0);
	a = tap_slot(13);
	CHECK(!ui.saver && ui.soft == 0 && ui.selSlot == -1 && a.type == UI_ACT_NONE && ui.dirtyTop && ui.dirtyBot);
	ui_set_saver(&ui, 1);                              // L + R at connect
	CHECK(ui.saver && ui.soft == UI_SOFT_SAVER);
	ui_set_saver(&ui, 0);

	// inventory actions not accepted (flags bit1 clear)
	tap_slot(2);
	CHECK(ui.selSlot == 2);
	send_state(1, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);
	CHECK(ui.selSlot == -1);
	a = tap_slot(2);
	CHECK(a.type == UI_ACT_NONE && ui.selSlot == -1);
	shot("03_inventory_unavailable");
	send_state(3, 7, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);

	// epoch change throws the map away
	send_state(3, 8, PLAYER_X + 0.5, PLAYER_Z - 0.25, 64, 40, 15, 13, 2, others, 3);
	ui_draw_top(&ui, top); write_bmp("08_after_epoch_change_top", top, UI_TOP_W, UI_TOP_H);

	test_drag();
	test_proto4();

	// PC gone -> waiting, per-connection state cleared, assets kept
	ui_set_mode(&ui, UI_MODE_WAITING);
	CHECK(ui.soft == 0 && !ui.saver && ui.selSlot == -1 && !ui.haveState && ui.fontReady && ui.havePalette);
	shot("09_waiting_minecraft_font");
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	CHECK(ui_requests(&ui, 9000, rq) == 0);            // nothing re-requested

	memcpy(fontBits, font, 2048);
	test_pairing();
	test_menus();
	test_title();
	test_skin_cache();
	fuzz();
	ui_free(&ui);

	printf(failures ? "%d CHECK(S) FAILED\n" : "all checks passed\n", failures);
	return failures ? 1 : 0;
}
