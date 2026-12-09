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

static UiState ui;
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
	UiAction a, b;
	ui_touch(&ui, 1, x, y, &a);
	ui_touch(&ui, 1, x, y, &b);   // still held: no second action
	CHECK(b.type == UI_ACT_NONE);
	ui_touch(&ui, 0, 0, 0, &b);
	CHECK(b.type == UI_ACT_NONE);
	return a;
}

static UiAction tap_slot(int slot)
{
	int x, y;
	ui_slot_rect(slot, &x, &y);
	CHECK(ui_slot_at(x + 17, y + 17) == slot);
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
	n = ui_build_action(out, 7, &a, NULL, 0);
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
		UiAction sw = {UI_ACT_SWAP, 3, 9, 0};
		const uint8_t want[8] = {'3', 'D', 'S', 'A', 200, 1, 3, 9};
		CHECK(ui_build_action(out, 200, &sw, NULL, 0) == 8 && memcmp(out, want, 8) == 0);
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
		UiAction ta = {UI_ACT_MENU_TEXT, (uint8_t)item, 0, layout};
		const uint8_t want[19] = {'3', 'D', 'S', 'A', 9, 5, 0, 9, 12, 0, 'N', 'e', 'w', ' ', 'W', 'o', 'r', 'l', 'd'};
		n = ui_build_action(out, 9, &ta, "New World", 9);
		CHECK(n == 19 && memcmp(out, want, 19) == 0);
		char longText[100];
		memset(longText, 'x', sizeof(longText));
		n = ui_build_action(out, 9, &ta, longText, 100);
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
	ui_slot_rect(22, &sx, &sy);
	ui_draw_bottom(&ui, bot);
	memcpy(plain, bpx(sx + 17, sy + 17), 3);           // built-in slot colour

	// hello parsing
	{
		static const uint8_t h9[9] = {'3', 'D', 'S', 'H', 3, 0x01, 0x00, 0xED, 0x5E};
		uint32_t id = 77;
		CHECK(ui_parse_hello(h9, 9, &id) == 2 && id == ID1);
		CHECK(ui_parse_hello(h9, 5, &id) == 2 && id == 0);
		CHECK(ui_parse_hello(h9, 8, &id) == 2 && id == 0);     // cut short: no id
		CHECK(ui_parse_hello(h9, 4, &id) == 1 && id == 0);     // legacy script
		CHECK(ui_parse_hello(h9, 3, &id) == 0);
		CHECK(ui_parse_hello((const uint8_t *)"3DSM\3\1\2\3\4", 9, &id) == 0);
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
		case 4: bad[4] = 2; break;                          // format version
		case 5: bad[8] ^= 1; break;                         // some other id
		case 6: bad[12] |= 8; break;                        // unknown flag
		default: bad[20] = 0xFF; bad[21] = 0x7F; break;     // absurd record count
		}
		write_file(path, bad, len);
		cache_switch(&pc2, &ui, ID1, 0);
		CHECK(!ui.fontReady && !ui.skinReady && !pc2.exists && !pak_exists(&pc2, ID1));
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
	static const int minLen[9] = {0, 5 + 1025, 5 + 768, 5 + 18, 5 + 3 + 520, 5 + 205, 5 + 1058, 5 + 15, 5 + 1025};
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
		if (len >= 5 && (i & 3)) { memcpy(pkt, "3DSM", 4); pkt[4] = (uint8_t)((seed >> 10) % 10); }
		if (len >= 23 && pkt[4] == 3 && (i & 4)) pkt[22] = (uint8_t)(pkt[22] % 14);
		if (len >= 8 && pkt[4] == 4 && (i & 4)) pkt[7] = (uint8_t)(pkt[7] % 4);
		if (len >= 4 && (i & 7) == 5) memcpy(pkt, "3DSH", 4);
		{
			// hellos of every length, with and without an assets id
			uint32_t id = 123;
			int h = ui_parse_hello(pkt, len, &id);
			CHECK(h >= 0 && h <= 2 && (h == 2 || id == 0) && (h != 0) == (len >= 4 && memcmp(pkt, "3DSH", 4) == 0));
			if (h == 2) {
				CHECK(id == (len >= 9 ? (uint32_t)pkt[5] | ((uint32_t)pkt[6] << 8) | ((uint32_t)pkt[7] << 16) | ((uint32_t)pkt[8] << 24) : 0u));
				// what main.c does with it; a dozen different ids, some of them 0
				if ((++hellos % 50) == 0) cache_switch(&fz, &ui, id % 12 ? 0xF0000000u + id % 12 : 0, (uint32_t)i);
			}
		}
		cache_tick(&fz, &ui, (uint32_t)i);
		int t = ui_packet(&ui, pkt, len);
		if (t) { accepted++; CHECK(t >= 1 && t <= 8 && len >= minLen[t]); }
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
	for (int t = 1; t <= 8; t++) {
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
	ui_button_rect(UI_BTN_DROP, &bx, &by, &bw, &bh);
	a = tap(bx + 5, by + 5);                           // Drop with nothing picked
	CHECK(a.type == UI_ACT_NONE);
	tap_slot(8);                                       // placeholder item, hotbar right edge
	shot("04c_selected_placeholder");
	a = tap(bx + 5, by + 5);
	CHECK(a.type == UI_ACT_DROP && a.a == 8 && ui.selSlot == -1);

	// momentary soft buttons
	ui_button_rect(UI_BTN_PICK, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, bx + 10, by + 10, &a);
	CHECK(ui.soft == UI_SOFT_PICK && a.type == UI_ACT_NONE);
	shot("04d_pick_block_held");
	ui_touch(&ui, 1, bx + 10, by - 60, &a);            // slid off
	CHECK(ui.soft == 0);
	ui_touch(&ui, 0, 0, 0, &a);
	ui_button_rect(UI_BTN_SWAP, &bx, &by, &bw, &bh);
	ui_touch(&ui, 1, bx + 10, by + 10, &a);
	CHECK(ui.soft == UI_SOFT_SWAP);
	ui_touch(&ui, 0, 0, 0, &a);
	CHECK(ui.soft == 0);

	// battery saver: soft bit2, no requests, the wake tap is swallowed
	ui_button_rect(UI_BTN_SAVER, &bx, &by, &bw, &bh);
	{
		// pressing the button changes only the button area -> small dirty rect
		static uint8_t before[UI_BOT_W * UI_BOT_H * 3];
		int x0, y0, x1, y1, px, py, pw, ph;
		ui_button_rect(UI_BTN_PICK, &px, &py, &pw, &ph);
		ui_draw_bottom(&ui, before);
		ui_touch(&ui, 1, px + 10, py + 10, &a);
		ui_draw_bottom(&ui, bot);
		CHECK(ui_diff_rect(bot, before, UI_BOT_W, UI_BOT_H, &x0, &y0, &x1, &y1));
		printf("dirty rect for a button press: %d,%d .. %d,%d\n", x0, y0, x1, y1);
		CHECK(x0 >= px && y0 >= py && x1 < px + pw && y1 < py + ph);
		CHECK(!ui_diff_rect(bot, bot, UI_BOT_W, UI_BOT_H, &x0, &y0, &x1, &y1));
		ui_touch(&ui, 0, 0, 0, &a);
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

	// PC gone -> waiting, per-connection state cleared, assets kept
	ui_set_mode(&ui, UI_MODE_WAITING);
	CHECK(ui.soft == 0 && !ui.saver && ui.selSlot == -1 && !ui.haveState && ui.fontReady && ui.havePalette);
	shot("09_waiting_minecraft_font");
	ui_set_mode(&ui, UI_MODE_CONNECTED);
	CHECK(ui_requests(&ui, 9000, rq) == 0);            // nothing re-requested

	memcpy(fontBits, font, 2048);
	test_menus();
	test_skin_cache();
	fuzz();
	ui_free(&ui);

	printf(failures ? "%d CHECK(S) FAILED\n" : "all checks passed\n", failures);
	return failures ? 1 : 0;
}
