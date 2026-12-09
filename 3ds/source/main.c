// 3DSPad - turns the 3DS into a wireless controller + second screen for
// Minecraft Java (see PROTOCOL.md).
//
// This file is the libctru glue only: init, sockets, input, backlight, timing
// and the blit to the real framebuffers. Everything that is drawn or parsed
// lives in ui.c, which has no libctru dependency so it can be render-tested
// on a PC (tools/render_test.c).
//
// The 3DS listens on UDP port 8889. Every PC running the mod says "3DSH" once
// a second. One PC: the 3DS connects to it. Several: it connects to the one
// whose pair code it remembers, or asks (three symbols per PC, see ui.c).
//
// Built to sip power:
//   - the CPU stays at the stock 268 MHz (no New 3DS speedup is requested)
//   - a screen is redrawn only when something visible changed (map <= 12 fps)
//   - the bottom screen copies only the rectangle that changed to the LCD
//   - input is sent only when it changes, plus a heartbeat (150 ms while
//     something is held, 250 ms when idle), so the Wi-Fi radio can idle
//   - the waiting screen turns its backlights off after a minute untouched
//   - "Battery saver" turns both backlights off, stops all drawing and tells
//     the PC (soft byte bit 2) to stop sending UI data altogether
//   - the parallax barrier is only on while the 3D slider is up AND the map
//     is showing

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "ui.h"
#include "cache.h"

#define PORT             8889
#define SOC_BUFSIZE      0x100000
#define HELLO_TIMEOUT_MS 3500
#define HEARTBEAT_MS     150        // resend interval while something is held / just changed
#define HEARTBEAT_IDLE_MS 250       // ... and when idle; the PC calls input stale after 600 ms,
                                    // so one lost packet (500 ms gap) is still fine
#define SOFT_TAP_MS      60         // ... while a Perspective / Swap hands tap is being reported
#define ACTIVE_HOLD_MS   1000       // "just changed" lasts this long
#define STICK_IDLE       20         // a stick within this of the centre counts as released
#define WAIT_DARK_MS     60000      // waiting screen: backlights off after this long untouched
#define RCVBUF_BYTES     (64 * 1024)
#define AXIS_STEP        3          // ignore stick jitter smaller than this
#define POLL_NS          16666667LL // input poll interval while connected (60 Hz)
#define IDLE_POLL_NS     100000000LL
#define TOP_FRAME_MS     83         // map redraw cap (~12 fps)
#define BOT_FRAME_MS     50         // inventory redraw cap (~20 fps)
#define ACTION_REPEATS   3          // copies of every action, see actionAt[]
#define LEGACY_SCREEN_MS 5000       // legacy mode: status screen stays lit this long
#define INPUT_LEN        22
#define BATTERY_POLL_MS  5000
#define MAX_RX_PER_POLL  64
#define BLIT_TILE        16         // columns per blit pass (16 x 240 px x 3 B = 11.5 KB, fits L1)
#define STEREO_STEPS     12         // 3D slider is quantised to this many strength steps
#define CACHE_DIR        "sdmc:/3ds/controlcraft3ds/packs"
#define PAIR_FILE        "sdmc:/3ds/controlcraft3ds/pair.bin"
#define IDENT_MS         500        // chooser: ask the PCs to show their symbols this often

typedef struct {
	u32 keys;
	s16 cpadX, cpadY;
	s16 cstickX, cstickY;
	u16 touchX, touchY;
	u8  soft;    // bit0 perspective, bit1 swap hands, bit2 battery saver, bit3 keyboard, bit4 Drop held
	u8  battery; // bits 0-2 level 0-5, bit 7 charging, 0xFF unknown
} InputState;

// Actions wait in a FIFO; all copies of one are sent before the next starts.
#define MAX_PENDING 8
typedef struct {
	u8 pkt[UI_ACTION_MAX];
	u8 len;
} PendingAction;

static UiState ui;
static PackCache cache;                        // SD-card copy of font, skin, icons per assets id
static u8 topBuf[UI_TOP_W * UI_TOP_H * 3];
static u8 botBuf[UI_BOT_W * UI_BOT_H * 3];
static u8 botShown[UI_BOT_W * UI_BOT_H * 3];   // what the bottom LCD currently shows
static volatile bool botShownValid = false;

static bool lcdAvailable = false;
static bool backlightOn = true;
static volatile bool backlightResync = false;  // APT took the screens over meanwhile
static int stereoQ = 0;                        // current stereo strength, 0..STEREO_STEPS
static PendingAction actionQ[MAX_PENDING];
static int actionHead = 0, actionCount = 0, actionCopies = 0;   // copies of the head already sent
static u64 actionStart = 0;                                     // when the head's first copy went out
static const u16 actionAt[ACTION_REPEATS] = {0, 30, 150};       // ms after the first copy
static u8 actionSeq = 0;

// The one UDP socket, bound to port 8889: everything (3DSP, 3DSR, 3DSA) is
// sent from it, so the PC always sees source port 8889.
static int sock = -1;
static struct sockaddr_in pc;                  // who we talk to (valid while connected)
static bool connected = false;
static u8 battery = 0xFF;
static volatile bool netReset = false;         // woke from sleep: reopen the socket
static volatile bool cameBack = false;         // back from HOME / sleep: counts as activity
static u32 suppressKeys = 0;                   // held when a PC was picked: not reported until released
static bool inKeyboard = false;                // the software keyboard applet is open
static u64 lastHello = 0, lastSend = 0, connectedAt = 0;
static u64 lastActivity = 0;                   // last key / stick / touch / input change

// Switches both backlights. The gsp::Lcd session is opened for this one call
// and closed again: the service has very few session slots and the HOME Menu
// needs one when it takes over. Holding ours open for the whole run left the
// HOME Menu blocked waiting for a slot while we were suspended waiting for
// the HOME Menu - a deadlock only a forced power-off got out of.
//
// The open never waits: with no free slot srv would otherwise block until one
// is released, which (inside the APT hook, or on exit while the HOME Menu is
// in front) is the same deadlock again. It fails instead and is retried.
static bool lcdOpen(void)
{
	srvSetBlockingPolicy(true);         // true = fail at once instead of waiting
	Result rc = gspLcdInit();
	srvSetBlockingPolicy(false);
	return R_SUCCEEDED(rc);
}

// Is the service there at all? Asked at launch and again every few seconds
// while the answer is no (the slot may just have been busy).
static void lcdProbe(void)
{
	if (!lcdOpen()) return;
	gspLcdExit();
	lcdAvailable = true;
}

// Returns false if the backlights were NOT switched (no session right now).
static bool lcdPower(bool on)
{
	if (!lcdOpen()) return false;
	Result rc = on ? GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH)
	               : GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH);
	gspLcdExit();
	if (R_FAILED(rc)) return false;
	lcdAvailable = true;
	return true;
}

// Backlights on, for the moments where nobody retries later (about to be
// suspended, exiting): up to `tries` attempts 10 ms apart instead of one.
// The HOME Menu must not come up on unlit screens.
static bool lcdPowerOnNow(int tries)
{
	for (int i = 0; i < tries; i++) {
		if (lcdPower(true)) return true;
		if (i < tries - 1) svcSleepThread(10000000LL);
	}
	return false;
}

static void setBacklight(bool on)
{
	static u64 retryAt = 0;
	if (!lcdAvailable) {
		backlightResync = false;        // nothing to re-sync: we never switch them
		return;
	}
	if (backlightOn == on && !backlightResync) return;
	u64 t = osGetTime();
	if (t < retryAt) return;
	if (!lcdPower(on)) {                // state unchanged: tried again in a moment
		retryAt = t + 250;
		return;
	}
	backlightOn = on;
	backlightResync = false;
}

// aptMainLoop(), but HOME or POWER never finds dark screens: if we switched
// the backlights off (waiting screen left alone, battery saver, legacy mode)
// they are lit again here, while we are still the app in front and the
// gsp::Lcd slot is ours to take - not from the suspend hook, when the HOME
// Menu is already on its way in. Up to half a second is spent on it.
static bool appMainLoop(void)
{
	if (!backlightOn && aptShouldJumpToHome() && lcdPowerOnNow(50)) backlightOn = true;
	return aptMainLoop();
}

static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

static void buildInput(u8 *p, const InputState *in)
{
	memcpy(p, "3DSP", 4);
	p[4] = (u8)in->keys;
	p[5] = (u8)(in->keys >> 8);
	p[6] = (u8)(in->keys >> 16);
	p[7] = (u8)(in->keys >> 24);
	put16(p + 8, (u16)in->cpadX);
	put16(p + 10, (u16)in->cpadY);
	put16(p + 12, (u16)in->cstickX);
	put16(p + 14, (u16)in->cstickY);
	put16(p + 16, in->touchX);
	put16(p + 18, in->touchY);
	p[20] = in->soft;
	p[21] = in->battery;
}

// "Everything released", three times: the PC must not keep walking when the
// app exits, is suspended to the HOME menu or the lid is closed.
// (Opening the software keyboard also counts as a suspend for the APT hook:
// then the "keyboard open" bit must stay set, or the PC would drop us.)
static void sendNeutral(s64 gapNs)
{
	InputState z;
	u8 pkt[INPUT_LEN];
	if (!connected || sock < 0) return;
	memset(&z, 0, sizeof(z));
	z.battery = battery;
	z.soft = inKeyboard ? UI_SOFT_KEYBOARD : 0;
	buildInput(pkt, &z);
	for (int i = 0; i < 3; i++) {
		sendto(sock, pkt, sizeof(pkt), 0, (const struct sockaddr *)&pc, sizeof(pc));
		if (i < 2 && gapNs > 0) svcSleepThread(gapNs);
	}
}

// Runs on the main thread, from inside aptMainLoop().
// Never leave the HOME menu / another applet / a woken console with dark screens.
static void aptCallback(APT_HookType hook, void *param)
{
	(void)param;
	if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP || hook == APTHOOK_ONEXIT) {
		// Nothing slow in here: the system is waiting for us to let go (HOME
		// Menu, sleep, close). No SD card writes; unsaved cache data is
		// written by the main loop's regular write-back instead.
		sendNeutral(0);
	}
	if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONEXIT || hook == APTHOOK_ONWAKEUP) {
		// Only touch gsp::Lcd if we actually switched the backlights off, and
		// never keep the session (see lcdPower).
		// (HOME / POWER with dark screens is normally handled before we get
		// here, see appMainLoop; this is the fallback, 40 ms at worst.)
		// If it still cannot be had, backlightOn stays false and the main loop
		// switches them on once we are back (cameBack makes it want light).
		if (lcdAvailable && (!backlightOn || backlightResync) && lcdPowerOnNow(5)) backlightOn = true;
	}
	if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP) {
		cameBack = true;                // the waiting screen stays lit for a while again
		backlightResync = true;
		botShownValid = false;          // repaint everything
		ui.dirtyTop = ui.dirtyBot = 1;
	}
	// Wi-Fi went away during sleep: the main loop reopens the socket and
	// starts over from "Waiting for Minecraft".
	if (hook == APTHOOK_ONWAKEUP) netReset = true;
}

// Copies the rectangle (x0..x1, y0..y1, inclusive) of a row-major RGB888
// image (w x 240) to a 3DS framebuffer and flushes just those bytes.
//
// The LCDs are mounted rotated: pixel (x, y) lives at
// fb[(x * 240 + (239 - y)) * 3] in B, G, R order (GSP_BGR8_OES, the
// gfxInitDefault format), i.e. the framebuffer is stored column by column.
// The copy goes in tiles of BLIT_TILE columns so that the strided writes stay
// inside an 11.5 KB window (L1-sized) while the source is read in short
// sequential runs.
static void blitRect(gfxScreen_t screen, gfx3dSide_t side, const u8 *src, int w, int x0, int y0, int x1, int y1)
{
	u16 fbW = 0, fbH = 0;
	u8 *fb = gfxGetFramebuffer(screen, side, &fbW, &fbH);
	if (!fb || fbW != 240 || fbH != w) return;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > w - 1) x1 = w - 1;
	if (y1 > 239) y1 = 239;
	if (x0 > x1 || y0 > y1) return;
	for (int tx = x0; tx <= x1; tx += BLIT_TILE) {
		int n = x1 - tx + 1;
		if (n > BLIT_TILE) n = BLIT_TILE;
		const u8 *srow = src + (y0 * w + tx) * 3;
		u8 *dcol = fb + (tx * 240 + (239 - y0)) * 3;
		for (int y = y0; y <= y1; y++) {
			const u8 *s = srow;
			u8 *d = dcol;
			for (int i = 0; i < n; i++) {
				d[0] = s[2];
				d[1] = s[1];
				d[2] = s[0];
				s += 3;
				d += 240 * 3;
			}
			srow += w * 3;
			dcol -= 3;
		}
	}
	// columns x0..x1 are one contiguous byte range of the framebuffer
	GSPGPU_FlushDataCache(fb + x0 * 240 * 3, (u32)(x1 - x0 + 1) * 240 * 3);
}

// Redraws whatever is dirty (ignoring the frame caps when force is set).
// Top: whole screen (a map scroll changes every pixel anyway); with the 3D
// slider up and the map showing, once per eye.
// Bottom: redrawn off-screen, then only the bounding box of what actually
// changed is copied to the LCD (a slot tap or a button press is a few
// thousand pixels instead of 76800).
// Returns true if anything was drawn.
static bool redraw(u64 now, bool force)
{
	static u64 lastTop = 0, lastBot = 0;
	bool top = ui.dirtyTop && (force || now - lastTop >= TOP_FRAME_MS);
	bool bot = ui.dirtyBot && (force || now - lastBot >= BOT_FRAME_MS);
	if (top) {
		bool stereo = stereoQ > 0;
		ui.dirtyTop = 0;
		lastTop = now;
		if (gfxIs3D() != stereo) gfxSet3D(stereo);   // slider at 0: barrier off
		if (stereo) {
			float strength = (float)stereoQ / (float)STEREO_STEPS;
			ui_draw_top_eye(&ui, topBuf, -1, strength);
			blitRect(GFX_TOP, GFX_LEFT, topBuf, UI_TOP_W, 0, 0, UI_TOP_W - 1, UI_TOP_H - 1);
			ui_draw_top_eye(&ui, topBuf, +1, strength);
			blitRect(GFX_TOP, GFX_RIGHT, topBuf, UI_TOP_W, 0, 0, UI_TOP_W - 1, UI_TOP_H - 1);
		} else {
			ui_draw_top(&ui, topBuf);
			blitRect(GFX_TOP, GFX_LEFT, topBuf, UI_TOP_W, 0, 0, UI_TOP_W - 1, UI_TOP_H - 1);
		}
		// Double buffering is off, so this just (re)presents the one buffer
		// (pair) and commits the 2D/3D mode.
		gfxScreenSwapBuffers(GFX_TOP, stereo);
	}
	if (bot) {
		int x0 = 0, y0 = 0, x1 = UI_BOT_W - 1, y1 = UI_BOT_H - 1;
		bool full = !botShownValid;
		botShownValid = true;
		ui.dirtyBot = 0;
		lastBot = now;
		ui_draw_bottom(&ui, botBuf);
		if (full || ui_diff_rect(botBuf, botShown, UI_BOT_W, UI_BOT_H, &x0, &y0, &x1, &y1)) {
			blitRect(GFX_BOTTOM, GFX_LEFT, botBuf, UI_BOT_W, x0, y0, x1, y1);
			for (int y = y0; y <= y1; y++)
				memcpy(botShown + (y * UI_BOT_W + x0) * 3, botBuf + (y * UI_BOT_W + x0) * 3, (size_t)(x1 - x0 + 1) * 3);
			gfxScreenSwapBuffers(GFX_BOTTOM, false);
		}
	}
	return top || bot;
}

// 3D slider -> stereo strength step, with hysteresis so slider noise at a
// step boundary cannot cause redraws. Stereo is only used for the map and the menu overview.
static void updateStereo(void)
{
	float v = ui_top_wants_stereo(&ui) ? osGet3DSliderState() * (float)STEREO_STEPS : 0.f;
	int q = stereoQ;
	if (v <= 0.01f) q = 0;
	else if (v > (float)stereoQ + 0.75f || v < (float)stereoQ - 0.75f) q = (int)(v + 0.5f);
	if (q < 0) q = 0;
	if (q > STEREO_STEPS) q = STEREO_STEPS;
	if (v > 0.01f && q == 0) q = 1;
	if (q != stereoQ) {
		stereoQ = q;
		ui.dirtyTop = 1;
	}
}

static u8 readBattery(bool ptmuOk)
{
	u8 level = 0, charging = 0;
	if (!ptmuOk || R_FAILED(PTMU_GetBatteryLevel(&level))) return 0xFF;
	if (R_FAILED(PTMU_GetBatteryChargeState(&charging))) charging = 0;
	if (level > 5) level = 5;
	return (u8)(level | (charging ? 0x80 : 0));
}

static void fatal(const char *line1, const char *line2)
{
	ui_set_error(&ui, line1, line2);
	redraw(osGetTime(), true);
	while (aptMainLoop()) {
		hidScanInput();
		if (hidKeysDown() & KEY_START) break;
		gspWaitForVBlank();
	}
}

// A battery change alone is not a reason to send; it rides on the heartbeat.
static bool differs(const InputState *a, const InputState *b)
{
	return a->keys != b->keys
		|| a->soft != b->soft
		|| abs(a->cpadX - b->cpadX) >= AXIS_STEP
		|| abs(a->cpadY - b->cpadY) >= AXIS_STEP
		|| abs(a->cstickX - b->cstickX) >= AXIS_STEP
		|| abs(a->cstickY - b->cstickY) >= AXIS_STEP
		|| a->touchX != b->touchX
		|| a->touchY != b->touchY;
}

static void clearActions(void)
{
	actionHead = actionCount = actionCopies = 0;
}

// Queues an action. text/textLen are only used for UI_ACT_MENU_TEXT.
// If the queue is full the newest waiting action is replaced (during a drag
// the latest value is the one that matters).
static void queueAction(const UiAction *act, const char *text, int textLen)
{
	int pos = actionCount < MAX_PENDING ? actionCount++ : MAX_PENDING - 1;
	PendingAction *slot = &actionQ[(actionHead + pos) % MAX_PENDING];
	if (++actionSeq == 0) actionSeq = 1;
	slot->len = (u8)ui_build_action(slot->pkt, actionSeq, act, text, textLen);
}

// Sends the copies of the oldest action (same seq, at 0 / 30 / 150 ms so that
// a short burst of packet loss does not eat all three), then moves on to the
// next one: two actions' copies are never interleaved.
static void serviceActions(u64 now)
{
	if (actionCount == 0) return;
	if (actionCopies == 0) actionStart = now;
	if (now - actionStart < actionAt[actionCopies]) return;
	const PendingAction *a = &actionQ[actionHead];
	sendto(sock, a->pkt, a->len, 0, (const struct sockaddr *)&pc, sizeof(pc));
	if (++actionCopies >= ACTION_REPEATS) {
		actionCopies = 0;
		actionHead = (actionHead + 1) % MAX_PENDING;
		actionCount--;
	}
}

// Cuts a UTF-8 string to at most maxBytes without splitting a character.
static int utf8Fit(const char *t, int maxBytes)
{
	int n = (int)strlen(t);
	if (n <= maxBytes) return n;
	n = maxBytes;
	while (n > 0 && ((u8)t[n] & 0xC0) == 0x80) n--;
	return n;
}

// Opens the system software keyboard for a menu text box. Blocks until the
// user closes it; nothing is sent or received meanwhile, which the PC is told
// beforehand through soft bit3. Returns true (and the text) if OK was pressed
// AND the text was changed: the prefilled text can be a lossy copy of the real
// value (cut to fit, unknown characters replaced), and sending it back
// untouched would overwrite the real one.
static bool runKeyboard(const InputState *in, const char *initial, const char *hint, int maxBytes, char *out, size_t outSize)
{
	InputState held = *in;
	u8 pkt[INPUT_LEN];
	held.keys = 0;                      // nothing may stay "pressed" on the PC
	held.cpadX = held.cpadY = held.cstickX = held.cstickY = 0;
	held.touchX = held.touchY = 0;
	held.soft = UI_SOFT_KEYBOARD;
	buildInput(pkt, &held);
	for (int i = 0; i < 3; i++) {
		sendto(sock, pkt, sizeof(pkt), 0, (const struct sockaddr *)&pc, sizeof(pc));
		svcSleepThread(15000000LL);
	}

	// The applet takes over both screens: hand them over lit and in 2D.
	setBacklight(true);
	if (gfxIs3D()) {
		gfxSet3D(false);
		gfxScreenSwapBuffers(GFX_TOP, false);
		gspWaitForVBlank();
	}
	stereoQ = 0;

	char init[UI_CHAT_MAX_TEXT + 1];
	if (maxBytes > UI_CHAT_MAX_TEXT) maxBytes = UI_CHAT_MAX_TEXT;
	int n = utf8Fit(initial, maxBytes);
	memcpy(init, initial, (size_t)n);
	init[n] = 0;

	SwkbdState kb;
	swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, maxBytes);   // (counts characters; the bytes are cut to fit afterwards)
	swkbdSetInitialText(&kb, init);
	if (hint && hint[0]) swkbdSetHintText(&kb, hint);
	out[0] = 0;
	inKeyboard = true;
	SwkbdButton button = swkbdInputText(&kb, out, outSize);
	inKeyboard = false;

	// The applet trashed the framebuffers: repaint everything, re-sync the
	// backlight state; updateStereo() turns 3D back on if the slider asks for it.
	botShownValid = false;
	backlightResync = true;
	ui.dirtyTop = ui.dirtyBot = 1;
	return button == SWKBD_BUTTON_CONFIRM && strcmp(out, init) != 0;
}

// (Re)creates the UDP socket on port 8889, non-blocking.
static bool openSocket(void)
{
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = htons(PORT);
	local.sin_addr.s_addr = INADDR_ANY;

	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0) return false;
	if (bind(s, (struct sockaddr *)&local, sizeof(local)) < 0) {
		close(s);
		return false;
	}
	fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
	// Room for a burst of chunk packets during a long frame; fine if refused.
	int rcv = RCVBUF_BYTES;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
	sock = s;
	return true;
}

static void disconnect(u64 now)
{
	connected = false;
	clearActions();
	ui_set_mode(&ui, UI_MODE_WAITING);  // clears soft buttons + battery saver
	lastActivity = now;                 // the waiting screen stays lit for a while
}

// Starts talking to the PC `c` (found by discovery or picked in the chooser).
static void connectTo(const UiCand *c, u64 now, u32 keys, bool fromChooser)
{
	int mode = c->legacy ? UI_MODE_LEGACY : UI_MODE_CONNECTED;
	memset(&pc, 0, sizeof(pc));
	pc.sin_family = AF_INET;
	pc.sin_addr.s_addr = c->ip;
	pc.sin_port = c->port;
	connected = true;
	connectedAt = now;
	lastHello = now;
	lastSend = 0;
	lastActivity = now;
	clearActions();
	ui_set_mode(&ui, mode);
	// drop font/skin/icons of another pack, load what the SD card has for this one
	if (mode == UI_MODE_CONNECTED) cache_switch(&cache, &ui, c->assets, (u32)now);
	if (fromChooser) {
		// The A press (or tap) that picked the PC is not meant for the game.
		suppressKeys = keys;
		// Only a tap in the chooser is remembered (written only when it changes).
		if (c->code != UI_PAIR_NONE && c->code != ui.pairCode) {
			pair_save(PAIR_FILE, c->code);
			ui_set_pair(&ui, c->code);
		}
	} else if (mode == UI_MODE_CONNECTED && (keys & KEY_L) && (keys & KEY_R)) {
		ui_set_saver(&ui, 1);           // L + R held while connecting: start in battery saver
	}
}

// Receive. Not connected: every hello goes to the discovery table (ui.c decides
// whom to connect to). Connected: hellos and data only from our PC (another PC
// on the network cannot steal the 3DS; if ours goes away the lock ends with
// the hello timeout).
static void receivePackets(u64 now)
{
	static u8 rx[UI_MAX_PACKET + 100];
	if (sock < 0) return;
	for (int i = 0; i < MAX_RX_PER_POLL; i++) {
		struct sockaddr_in from;
		socklen_t fromLen = sizeof(from);
		memset(&from, 0, sizeof(from));
		int n = recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &fromLen);
		if (n <= 0) break;
		bool fromPc = connected && from.sin_addr.s_addr == pc.sin_addr.s_addr;
		u32 assets = 0;
		u16 code = UI_PAIR_NONE;
		int hello = ui_parse_hello(rx, n, &assets, &code);
		if (hello && !connected) {
			// 4 bytes = legacy keyboard/mouse script, 5+ = the mod; 9+ bytes carry
			// the assets id, 11+ the pair code
			ui_disc_hello(&ui, from.sin_addr.s_addr, from.sin_port, hello == 1, assets, code, (u32)now);
		} else if (hello) {
			if (!fromPc) continue;
			int mode = hello == 2 ? UI_MODE_CONNECTED : UI_MODE_LEGACY;
			pc = from;
			lastHello = now;
			if (ui.mode != mode) {          // the PC switched between script and mod
				connectedAt = now;
				lastSend = 0;
				lastActivity = now;
				clearActions();
				ui_set_mode(&ui, mode);
			}
			// new assets id: drop font/skin/icons, load what the SD card has (no-op if unchanged)
			if (mode == UI_MODE_CONNECTED) cache_switch(&cache, &ui, assets, (u32)now);
		} else if (fromPc && ui.mode == UI_MODE_CONNECTED) {
			// Any valid data packet shows the PC is alive, not only hellos.
			// (In battery saver everything but hellos is dropped unparsed.)
			if (ui.saver) {
				if (n >= 5 && memcmp(rx, "3DSM", 4) == 0) lastHello = now;
			} else if (ui_packet(&ui, rx, n) > 0) {
				lastHello = now;
			}
		}
	}
}

// Not connected: let ui.c run discovery; while the chooser is open, handle
// its input and keep asking every listed PC ("3DSI") to show its symbols.
// Nothing else is sent to a PC before it is picked (a 3DSP would make that PC
// latch onto this 3DS).
static void runDiscovery(u64 now, u32 keys)
{
	static u64 lastIdent = 0;
	UiCand pick;
	bool lr = (keys & KEY_L) && (keys & KEY_R);
	if (ui_disc_tick(&ui, (u32)now, lr, &pick)) {
		connectTo(&pick, now, keys, false);
		return;
	}
	if (ui.mode != UI_MODE_CHOOSER) return;

	touchPosition touch;
	u32 down = hidKeysDown();
	hidTouchRead(&touch);
	if (ui_chooser_touch(&ui, (keys & KEY_TOUCH) != 0, touch.px, touch.py, &pick)
		|| ui_chooser_key(&ui, (down & KEY_DDOWN) ? 1 : (down & KEY_DUP) ? -1 : 0, (down & KEY_A) != 0, &pick)) {
		connectTo(&pick, now, keys, true);
		return;
	}
	if (sock >= 0 && now - lastIdent >= IDENT_MS) {
		lastIdent = now;
		for (int i = 0; i < UI_MAX_CAND; i++) {
			const UiCand *c = &ui.cands[i];
			struct sockaddr_in to;
			if (!c->used || c->legacy) continue;    // the script has no symbols to show
			memset(&to, 0, sizeof(to));
			to.sin_family = AF_INET;
			to.sin_addr.s_addr = c->ip;
			to.sin_port = c->port;
			sendto(sock, "3DSI", 4, 0, (const struct sockaddr *)&to, sizeof(to));
		}
	}
}

int main(void)
{
	gfxInitDefault();               // both screens GSP_BGR8_OES
	gfxSet3D(false);                // parallax barrier off until the slider + map ask for it
	gfxSetDoubleBuffering(GFX_TOP, false);
	gfxSetDoubleBuffering(GFX_BOTTOM, false);
	gfxSwapBuffers();               // commit the configuration

	ui_init(&ui);
	cache_init(&cache, CACHE_DIR);
	ui_set_pair(&ui, pair_load(PAIR_FILE));   // UI_PAIR_NONE without a card / file

	// New 3DS? Only used for the on-screen note: on a New 3DS libctru's
	// hidInit() already started ir:rst and hidScanInput() merges ZL/ZR and the
	// C-stick, on an old 3DS/2DS those simply read as not pressed / centred.
	// No CPU speedup is requested on either model (battery).
	bool isNew = false;
	if (R_FAILED(APT_CheckNew3DS(&isNew))) isNew = true;   // unknown: no warning
	ui_set_model(&ui, isNew);

	bool ptmuOk = R_SUCCEEDED(ptmuInit());
	battery = readBattery(ptmuOk);
	ui_set_battery(&ui, battery);

	redraw(osGetTime(), true);

	u32 *socBuf = (u32 *)memalign(0x1000, SOC_BUFSIZE);
	if (!socBuf || R_FAILED(socInit(socBuf, SOC_BUFSIZE))) {
		fatal("Could not start networking.", "Is Wi-Fi switched on?");
		free(socBuf);
		if (ptmuOk) ptmuExit();
		ui_free(&ui);
		gfxExit();
		return 0;
	}

	if (!openSocket()) {
		fatal("Could not open UDP port 8889.", "");
		socExit();
		free(socBuf);
		if (ptmuOk) ptmuExit();
		ui_free(&ui);
		gfxExit();
		return 0;
	}

	// Probe only: the session must not stay open (see lcdPower).
	lcdProbe();
	aptHookCookie aptCookie;
	aptHook(&aptCookie, aptCallback, NULL);

	struct in_addr me;
	me.s_addr = (in_addr_t)gethostid();
	ui_set_ip(&ui, inet_ntoa(me));

	memset(&pc, 0, sizeof(pc));
	u64 lastIpCheck = osGetTime(), lastBattery = lastIpCheck, nextSockTry = 0;
	lastActivity = lastIpCheck;

	InputState in, sent;
	memset(&in, 0, sizeof(in));
	memset(&sent, 0, sizeof(sent));

	bool wasSaver = false, wasLight = true;

	while (appMainLoop()) {
		hidScanInput();
		u32 keys = hidKeysHeld();
		if ((keys & KEY_START) && (keys & KEY_SELECT)) break;

		u64 now = osGetTime();

		// Back from the HOME Menu or from sleep: someone is there.
		if (cameBack) {
			cameBack = false;
			lastActivity = now;
		}

		// Back from sleep: the old socket is useless and whatever we showed is
		// stale. Start over; the PC's next hello reconnects.
		if (netReset) {
			netReset = false;
			if (sock >= 0) close(sock);
			sock = -1;
			if (connected) disconnect(now);
			lastActivity = now;
			nextSockTry = now;
		}
		if (sock < 0 && now >= nextSockTry && !openSocket()) nextSockTry = now + 1000;   // Wi-Fi not back yet

		ui_tick(&ui, (u32)now);
		receivePackets(now);

		// Wi-Fi may come up (or change) after launch: keep the shown IP current.
		if (!connected && now - lastIpCheck >= 2000) {
			lastIpCheck = now;
			me.s_addr = (in_addr_t)gethostid();
			const char *ipNow = inet_ntoa(me);
			if (strcmp(ipNow, ui.ipText) != 0) ui_set_ip(&ui, ipNow);
		}

		if (now - lastBattery >= BATTERY_POLL_MS) {
			lastBattery = now;
			battery = readBattery(ptmuOk);
			ui_set_battery(&ui, battery);
			if (!lcdAvailable) lcdProbe();  // busy at launch: backlight control comes back
		}

		if (connected && now - lastHello > HELLO_TIMEOUT_MS) disconnect(now);
		if (!connected) runDiscovery(now, keys);

		suppressKeys &= keys;               // released once = reported again from the next press
		keys &= ~suppressKeys;
		bool active = keys != 0;            // something is held (buttons or stylus)
		if (connected) {
			circlePosition cpad, cstick;
			touchPosition touch;
			hidCircleRead(&cpad);
			irrstCstickRead(&cstick);   // stays 0,0 on an old 3DS (ir:rst not started)
			hidTouchRead(&touch);
			bool touching = (keys & KEY_TOUCH) != 0;
			bool mod = ui.mode == UI_MODE_CONNECTED;
			if (abs(cpad.dx) > STICK_IDLE || abs(cpad.dy) > STICK_IDLE
				|| abs(cstick.dx) > STICK_IDLE || abs(cstick.dy) > STICK_IDLE) active = true;

			// ---- touch UI (mod only) ----
			if (mod) {
				UiAction act;
				ui_touch(&ui, touching, touch.px, touch.py, &act);
				if (act.type != UI_ACT_NONE) queueAction(&act, NULL, 0);

				static char typed[UI_CHAT_MAX_TEXT * 4 + 4];

				// The Chat button: type a line (or a /command) with the system keyboard.
				if (ui_take_chat_request(&ui)) {
					bool ok = runKeyboard(&in, "", "Chat or /command", UI_CHAT_MAX_TEXT, typed, sizeof(typed));
					now = osGetTime();
					lastHello = now;            // we were blocked; the PC was told (bit3)
					lastSend = 0;
					ui_keyboard_done(&ui, now);
					int len = utf8Fit(typed, UI_CHAT_MAX_TEXT);
					if (ok && len > 0) {        // cancelled or empty: nothing is sent
						UiAction chat = {UI_ACT_CHAT, 0, 0, 0};
						queueAction(&chat, typed, len);
					}
					hidScanInput();
					keys = hidKeysHeld() & ~(u32)KEY_TOUCH;
					touching = false;
				}

				// A menu text box was tapped: edit it with the system keyboard.
				int kbItem;
				u16 kbLayout;
				const char *kbText, *kbTitle;
				if (ui_take_keyboard_request(&ui, &kbItem, &kbLayout, &kbText, &kbTitle)) {
					bool ok = runKeyboard(&in, kbText, kbTitle, UI_KB_MAX_TEXT, typed, sizeof(typed));
					now = osGetTime();
					lastHello = now;            // we were blocked; the PC was told (bit3)
					lastSend = 0;               // report "keyboard closed" right away
					ui_keyboard_done(&ui, now);
					if (ok) {
						UiAction textAct = {UI_ACT_MENU_TEXT, (u8)kbItem, 0, kbLayout};
						queueAction(&textAct, typed, utf8Fit(typed, UI_KB_MAX_TEXT));
					}
					hidScanInput();             // forget buttons pressed inside the applet
					keys = hidKeysHeld() & ~(u32)KEY_TOUCH;
					touching = false;
				}
			}

			// ---- input: on change + heartbeat ----
			// The mod ignores the raw touch position (the touch UI above turns
			// taps into actions), so it is not sent there: a stylus drag must not
			// cause a packet per poll. The legacy script still gets it.
			in.keys    = keys;
			in.cpadX   = cpad.dx;
			in.cpadY   = cpad.dy;
			in.cstickX = cstick.dx;
			in.cstickY = cstick.dy;
			in.touchX  = touching && !mod ? touch.px : 0;
			in.touchY  = touching && !mod ? touch.py : 0;
			in.soft    = mod ? ui_soft_bits(&ui) : 0;   // incl. bit2 = battery saver
			in.battery = battery;

			bool changed = differs(&in, &sent);
			if (changed || active) lastActivity = now;
			u64 beat = now - lastActivity < ACTIVE_HOLD_MS ? HEARTBEAT_MS : HEARTBEAT_IDLE_MS;
			// A tap on Perspective / Swap hands / Drop: sent at once (the soft byte changed),
			// repeated every 60 ms (250 ms; Drop: just twice), then the cleared state follows.
			if (mod && ui_soft_pending(&ui)) beat = SOFT_TAP_MS;
			if (changed || now - lastSend >= beat) {
				u8 pkt[INPUT_LEN];
				buildInput(pkt, &in);
				sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&pc, sizeof(pc));
				sent = in;
				lastSend = now;
				if (mod) ui_soft_sent(&ui);
			}

			serviceActions(now);

			// ---- asset requests (font, palette, skin, logo, icons); none in battery saver ----
			UiRequest req[UI_MAX_REQ];
			int nreq = ui_requests(&ui, (u32)now, req);
			for (int i = 0; i < nreq; i++) {
				u8 pkt[7];
				memcpy(pkt, "3DSR", 4);
				pkt[4] = req[i].kind;
				put16(pkt + 5, req[i].arg);
				sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&pc, sizeof(pc));
			}
		} else if (active) {
			lastActivity = now;         // keeps / turns the waiting screen lit
		}

		// SD write-back, at most every 10 s and only while nothing is held, so
		// a slow card write never delays input. (Exit, suspend, sleep and
		// entering battery saver flush regardless.)
		if (!active) cache_tick(&cache, &ui, (u32)now);

		// ---- backlight + drawing ----
		bool wantLight = true;
		if (ui.mode == UI_MODE_CONNECTED) wantLight = !ui.saver;
		else if (ui.mode == UI_MODE_LEGACY) wantLight = now - connectedAt < LEGACY_SCREEN_MS;
		else if (ui.mode == UI_MODE_WAITING) wantLight = now - lastActivity < WAIT_DARK_MS;
		if (!lcdAvailable) wantLight = true;   // cannot switch them: keep drawing

		if (wantLight) {
			if (!wasLight) ui.dirtyTop = ui.dirtyBot = 1;      // drawing was skipped
			updateStereo();
			// A redraw can take tens of ms: empty the socket again right after
			// it so a burst of chunk packets does not overflow the receive buffer.
			if (redraw(now, false)) receivePackets(osGetTime());
		} else if (gfxIs3D()) {
			// screens dark: draw nothing, and do not leave the 3D barrier powered
			gfxSet3D(false);
			gfxScreenSwapBuffers(GFX_TOP, false);
			stereoQ = 0;
			ui.dirtyTop = 1;
		}
		setBacklight(wantLight);
		wasLight = wantLight;

		// entering battery saver: a good moment to save, the screens are off anyway
		if (ui.saver && !wasSaver) cache_flush(&cache, &ui);
		wasSaver = ui.saver != 0;

		// Sleep for what is left of the poll period, not a fixed time on top of the work.
		s64 left = (connected || ui.mode == UI_MODE_CHOOSER ? POLL_NS : IDLE_POLL_NS) - (s64)(osGetTime() - now) * 1000000LL;
		if (left < 1000000LL) left = 1000000LL;
		svcSleepThread(left);
	}

	sendNeutral(8000000LL);             // nothing stays pressed on the PC
	aptUnhook(&aptCookie);
	// Never leave with dark screens. Only if we left them off ourselves (when
	// the app is closed from the HOME Menu they are lit and gsp::Lcd is none
	// of our business); tried before and after the SD write, up to a second.
	if (!backlightOn && lcdPowerOnNow(50)) backlightOn = true;
	cache_flush(&cache, &ui);
	if (!backlightOn && lcdPowerOnNow(50)) backlightOn = true;
	gfxSet3D(false);
	if (sock >= 0) close(sock);
	socExit();
	free(socBuf);
	if (ptmuOk) ptmuExit();
	ui_free(&ui);
	gfxExit();
	return 0;
}
