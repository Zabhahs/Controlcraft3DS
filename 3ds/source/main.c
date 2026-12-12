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
//   - while playing, the screens dim and then go dark when the touch screen is
//     not used for a while (the times are set in the mod's settings); data
//     keeps flowing, so a menu, a chest or a hit lights them again
//   - a screen set to "Off" in the mod's settings keeps its backlight off
//   - "Battery saver" turns both backlights off, stops all drawing and tells
//     the PC (soft byte bit 2) to stop sending UI data altogether
//   - the parallax barrier is only on while the 3D slider is up AND the map
//     is showing

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "ui.h"
#include "cache.h"
#include "led.h"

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
#define INPUT_LEN        23         // byte 22 = this app's protocol version
#define BATTERY_POLL_MS  5000
#define MAX_RX_PER_POLL  64
#define BLIT_TILE        16         // columns per blit pass (16 x 240 px x 3 B = 11.5 KB, fits L1)
#define STEREO_STEPS     12         // 3D slider is quantised to this many strength steps
#define CACHE_DIR        "sdmc:/3ds/controlcraft3ds/packs"
#define PAIR_FILE        "sdmc:/3ds/controlcraft3ds/pair.bin"
#define IDENT_MS         500        // chooser: ask the PCs to show their symbols this often
#define PCADDR_FILE      "sdmc:/3ds/controlcraft3ds/pc.txt"
#define FIND_PORT        8890       // the mod listens here for "3DSF" (an address typed on the 3DS)
#define FIND_MS          1000
#define FIND_SLOW_MS     10000   // after FIND_FAST_MS untouched on the waiting screen
#define FIND_FAST_MS     30000
#define PEEK_MS          10000      // bottom screen set to Off: a touch shows it this long
#define DIM_PERCENT      30         // dimmed backlight, % of the user's brightness
#define LED_FLASH_MS     1200       // a hit's flash, before the effect colours come back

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
static bool topLit = true, botLit = true;
static u32 brightTop = 0, brightBot = 0;       // the user's brightness (raw), 0 = unknown
static bool dimmed = false;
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

// ---- gsp::Lcd (backlights, brightness) and ptm:sysm (notification LED) ----
//
// Neither session is ever held open. gsp::Lcd has very few session slots and
// the HOME Menu needs one when it takes over: holding ours for the whole run
// left the HOME Menu blocked waiting for a slot while we were suspended
// waiting for the HOME Menu - a deadlock only a forced power-off got out of.
// So every switch opens the service, does its work and closes it again.
//
// The open never waits: with no free slot srv would otherwise block until one
// is released, which (inside the APT hook, or on exit while the HOME Menu is
// in front) is the same deadlock again. It fails instead and is retried.
static bool openNoWait(Handle *h, const char *name)
{
	srvSetBlockingPolicy(true);         // true = fail at once instead of waiting
	Result rc = srvGetServiceHandle(h, name);
	srvSetBlockingPolicy(false);
	return R_SUCCEEDED(rc);
}

static bool lcdOpen(void)
{
	srvSetBlockingPolicy(true);
	Result rc = gspLcdInit();
	srvSetBlockingPolicy(false);
	return R_SUCCEEDED(rc);
}

// Is the service there at all? Asked at launch and again every few seconds
// while the answer is no (the slot may just have been busy). Also learns the
// user's brightness, which dimming goes back to.
static void lcdProbe(void)
{
	u32 v;
	if (!lcdOpen()) return;
	if (R_SUCCEEDED(GSPLCD_GetBrightness(GSPLCD_SCREEN_TOP, &v)) && v) brightTop = v;
	if (R_SUCCEEDED(GSPLCD_GetBrightness(GSPLCD_SCREEN_BOTTOM, &v)) && v) brightBot = v;
	gspLcdExit();
	lcdAvailable = true;
}

static u64 lcdRetryAt = 0;              // a failed switch is tried again from then on

// Each screen's backlight on or off (only the ones that change are touched).
// The state is only recorded for what actually switched.
static void setBacklights(bool top, bool bot)
{
	if (!lcdAvailable) {
		backlightResync = false;        // nothing to re-sync: we never switch them
		return;
	}
	bool doTop = backlightResync || top != topLit;
	bool doBot = backlightResync || bot != botLit;
	if (!doTop && !doBot) return;
	u64 t = osGetTime();
	if (t < lcdRetryAt) return;
	if (!lcdOpen()) {
		lcdRetryAt = t + 250;
		return;
	}
	bool ok = true;
	if (doTop) {
		Result rc = top ? GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_TOP) : GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_TOP);
		if (R_SUCCEEDED(rc)) topLit = top; else ok = false;
	}
	if (doBot) {
		Result rc = bot ? GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTTOM) : GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTTOM);
		if (R_SUCCEEDED(rc)) botLit = bot; else ok = false;
	}
	gspLcdExit();
	if (ok) backlightResync = false;
	else lcdRetryAt = t + 250;
}

static u32 dimOf(u32 v)
{
	u32 d = v * DIM_PERCENT / 100;
	return d > 0x10 ? d : 0x10;
}

// Dimmed: both screens at DIM_PERCENT of the user's brightness, read just
// before dimming (it may have been changed in the HOME menu meanwhile) and
// put back when the screens are used again.
static void setDim(bool dim)
{
	if (!lcdAvailable || dim == dimmed) return;
	u64 t = osGetTime();
	if (t < lcdRetryAt || !lcdOpen()) {
		if (t >= lcdRetryAt) lcdRetryAt = t + 250;
		return;
	}
	if (dim) {
		u32 v;
		if (R_SUCCEEDED(GSPLCD_GetBrightness(GSPLCD_SCREEN_TOP, &v)) && v) brightTop = v;
		if (R_SUCCEEDED(GSPLCD_GetBrightness(GSPLCD_SCREEN_BOTTOM, &v)) && v) brightBot = v;
	}
	if (brightTop) GSPLCD_SetBrightnessRaw(GSPLCD_SCREEN_TOP, dim ? dimOf(brightTop) : brightTop);
	if (brightBot) GSPLCD_SetBrightnessRaw(GSPLCD_SCREEN_BOTTOM, dim ? dimOf(brightBot) : brightBot);
	gspLcdExit();
	dimmed = dim;
}

// Full brightness and both backlights on, for the moments where nobody
// retries later (about to be suspended, exiting, handing the screens to the
// keyboard applet): up to `tries` attempts 10 ms apart. The HOME Menu must
// not come up on dark or dimmed screens.
static bool lcdRestore(int tries)
{
	if (!lcdAvailable || (topLit && botLit && !dimmed && !backlightResync)) return true;
	for (int i = 0; i < tries; i++) {
		if (lcdOpen()) {
			if (dimmed) {
				if (brightTop) GSPLCD_SetBrightnessRaw(GSPLCD_SCREEN_TOP, brightTop);
				if (brightBot) GSPLCD_SetBrightnessRaw(GSPLCD_SCREEN_BOTTOM, brightBot);
			}
			Result rc = GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
			gspLcdExit();
			dimmed = false;
			if (R_SUCCEEDED(rc)) {
				topLit = botLit = true;
				backlightResync = false;
				return true;
			}
		}
		if (i < tries - 1) svcSleepThread(10000000LL);
	}
	return false;
}

// aptMainLoop(), but HOME or POWER never finds dark or dimmed screens: if we
// switched them (waiting screen left alone, battery saver, idle timers, a
// screen set to Off) they are restored here, while we are still the app in
// front and the gsp::Lcd slot is ours to take - not from the suspend hook,
// when the HOME Menu is already on its way in. Up to half a second.
static bool appMainLoop(void)
{
	if ((!topLit || !botLit || dimmed) && aptShouldJumpToHome()) lcdRestore(50);
	return aptMainLoop();
}

// ptm:sysm SetInfoLEDPattern (0x0801): 100 bytes of pattern as 25 words.
// Opened per pattern like gsp::Lcd above; busy or not allowed: skipped.
static void ledSend(const LedPattern *p)
{
	Handle h;
	if (!openNoWait(&h, "ptm:sysm")) return;
	u32 *cmd = getThreadCommandBuffer();
	cmd[0] = IPC_MakeHeader(0x801, 25, 0);   // 0x08010640
	memcpy(&cmd[1], p, sizeof(*p));
	svcSendSyncRequest(h);
	svcCloseHandle(h);
}

static void ledOff(void)
{
	LedPattern p;
	led_off(&p);
	ledSend(&p);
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
	p[22] = UI_PROTO;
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
	if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP || hook == APTHOOK_ONEXIT) {
		ledOff();                       // the LED is the system's again
		ui.ledChanged = 1;              // shown again when we are back
	}
	if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP || hook == APTHOOK_ONEXIT || hook == APTHOOK_ONWAKEUP) {
		// The HOME Menu gets lit screens at the user's brightness. Normally
		// done already before we get here (see appMainLoop); this is the
		// fallback, 40 ms at worst and never a held session (see lcdOpen).
		// If it still cannot be had, the main loop does it once we are back
		// (cameBack makes it want light).
		lcdRestore(5);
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
static bool redraw(u64 now, bool force, bool topOn, bool botOn)
{
	static u64 lastTop = 0, lastBot = 0;
	static bool needTop = true, needBot = true;
	// ui.c's dirty flags say what changed: dirtyTop = map / overview content
	// (STATE, chunks), dirtyBot = inventory and touch UI. Each change is taken
	// once and sent to the screens that show it: the inventory on the top
	// screen follows the inventory changes, the map on the bottom one follows
	// the map changes. A screen that is not drawn (off) keeps its own flag
	// without passing it on, so nothing bounces between the two.
	bool topInv = ui_top_shows_inventory(&ui), botMap = ui_bottom_shows_map(&ui);
	if (ui.dirtyTop) needTop = true;
	if (ui.dirtyBot) needBot = true;
	if (ui.dirtyBot && topInv) needTop = true;
	if (ui.dirtyTop && botMap) needBot = true;
	ui.dirtyTop = ui.dirtyBot = 0;
	u64 botFrame = botMap ? TOP_FRAME_MS : BOT_FRAME_MS;
	bool top = topOn && needTop && (force || now - lastTop >= TOP_FRAME_MS);
	bool bot = botOn && needBot && (force || now - lastBot >= botFrame);
	if (top) {
		bool stereo = stereoQ > 0;
		needTop = false;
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
		needBot = false;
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
	redraw(osGetTime(), true, true, true);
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

// Queues an action. text/textLen: UI_ACT_MENU_TEXT, UI_ACT_CHAT, UI_ACT_WAYPOINT.
// If the queue is full the newest waiting action is replaced (during a drag
// the latest value is the one that matters).
static void queueAction(const UiAction *act, const char *text, int textLen)
{
	int pos = actionCount < MAX_PENDING ? actionCount++ : MAX_PENDING - 1;
	PendingAction *slot = &actionQ[(actionHead + pos) % MAX_PENDING];
	if (++actionSeq == 0) actionSeq = 1;
	slot->len = (u8)ui_build_action(slot->pkt, actionSeq, act, text, textLen, ui.pcVersion);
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
// needChange = false: OK with the prefilled text unchanged counts too (a new
// waypoint's suggested name). numpad: digits and '.' only (an IP address).
static bool runKeyboard(const InputState *in, const char *initial, const char *hint, int maxBytes, char *out, size_t outSize,
	bool needChange, bool numpad)
{
	InputState held = *in;
	u8 pkt[INPUT_LEN];
	held.keys = 0;                      // nothing may stay "pressed" on the PC
	held.cpadX = held.cpadY = held.cstickX = held.cstickY = 0;
	held.touchX = held.touchY = 0;
	held.soft = UI_SOFT_KEYBOARD;
	buildInput(pkt, &held);
	for (int i = 0; connected && sock >= 0 && i < 3; i++) {
		sendto(sock, pkt, sizeof(pkt), 0, (const struct sockaddr *)&pc, sizeof(pc));
		svcSleepThread(15000000LL);
	}
	// The applet takes over both screens: hand them over lit, at the user's
	// brightness and in 2D.
	lcdRestore(50);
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
	swkbdInit(&kb, numpad ? SWKBD_TYPE_NUMPAD : SWKBD_TYPE_NORMAL, 2, maxBytes);   // (counts characters; the bytes are cut to fit afterwards)
	if (numpad) swkbdSetNumpadKeys(&kb, '.', 0);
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
	return button == SWKBD_BUTTON_CONFIRM && (!needChange || strcmp(out, init) != 0);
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
	ui_set_pc_version(&ui, c->version);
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
		u8 version = 0;
		int hello = ui_parse_hello(rx, n, &assets, &code, &version);
		if (hello && !connected) {
			// 4 bytes = legacy keyboard/mouse script, 5+ = the mod (byte 4 = its
			// protocol version); 9+ bytes carry the assets id, 11+ the pair code
			ui_disc_hello(&ui, from.sin_addr.s_addr, from.sin_port, hello == 1, assets, code, version, (u32)now);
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
			if (mode == UI_MODE_CONNECTED) ui_set_pc_version(&ui, version);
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

// ---- the PC's address typed on the 3DS (for networks that block discovery) ----
static struct sockaddr_in findAddr;            // sin_addr 0 = none

static void setFindAddr(const char *text)
{
	struct in_addr a;
	memset(&findAddr, 0, sizeof(findAddr));
	if (!text[0] || !inet_aton(text, &a)) {
		ui_set_pc_addr(&ui, "");
		return;
	}
	findAddr.sin_family = AF_INET;
	findAddr.sin_port = htons(FIND_PORT);
	findAddr.sin_addr = a;
	ui_set_pc_addr(&ui, inet_ntoa(a));
}

static void loadPcAddr(void)
{
	char line[32] = "";
	FILE *f = fopen(PCADDR_FILE, "r");
	if (!f) return;
	if (fgets(line, sizeof(line), f)) line[strcspn(line, "\r\n ")] = 0;
	fclose(f);
	setFindAddr(line);
}

// "Enter PC address" on the waiting screen's help. An empty entry forgets it.
static void askPcAddress(const InputState *in)
{
	char typed[64];
	if (!runKeyboard(in, ui.pcAddr, "The PC's IP address, e.g. 192.168.1.20", 15, typed, sizeof(typed), false, true)) return;
	setFindAddr(typed);
	if (ui.pcAddr[0]) {
		mkdir("sdmc:/3ds", 0777);
		mkdir("sdmc:/3ds/controlcraft3ds", 0777);
		FILE *f = fopen(PCADDR_FILE, "w");
		if (f) {
			fprintf(f, "%s\n", ui.pcAddr);
			fclose(f);
		}
	} else {
		remove(PCADDR_FILE);
	}
}

// ---- the notification LED: a flash per hit, the effects' colours meanwhile ----
static void serviceLed(u64 now)
{
	static u64 flashUntil = 0;
	static bool flashing = false;
	int mode = ui.mode == UI_MODE_CONNECTED && !ui.saver ? ui.set.led : UI_LED_OFF;
	LedPattern p;
	if (ui.ledFlash) {
		ui.ledFlash = 0;
		if (mode != UI_LED_OFF) {
			led_flash(&p, ui.hurtRgb);
			ledSend(&p);
			flashing = true;
			flashUntil = now + LED_FLASH_MS;
			return;
		}
	}
	static int lastMode = -1;
	if (mode != lastMode) {
		lastMode = mode;
		ui.ledChanged = 1;
	}
	if (flashing && now < flashUntil) return;
	if (flashing) {
		flashing = false;
		ui.ledChanged = 1;
	}
	if (!ui.ledChanged) return;
	ui.ledChanged = 0;
	if (mode == UI_LED_ALL) led_cycle(&p, (const uint8_t (*)[3])ui.effects, ui.nEffects);
	else led_off(&p);
	ledSend(&p);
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

	redraw(osGetTime(), true, true, true);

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

	// Probe only: the session must not stay open (see lcdOpen).
	lcdProbe();
	loadPcAddr();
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

	bool wasSaver = false;
	bool touchWasDown = false;
	u64 lastTouch = lastActivity, peekUntil = 0, lastFind = 0;
	int idleLevel = 0;                          // 0 normal, 1 dimmed, 2 screens off

	while (appMainLoop()) {
		hidScanInput();
		u32 keys = hidKeysHeld();
		if ((keys & KEY_START) && (keys & KEY_SELECT)) break;

		u64 now = osGetTime();

		// Back from the HOME Menu or from sleep: someone is there.
		// (also restarts the idle timers: the screens do not go dim or dark
		// again straight away)
		if (cameBack) {
			cameBack = false;
			lastActivity = now;
			lastTouch = now;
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
		if (!connected && ui.mode == UI_MODE_WAITING) {
			// No game heard for a while: the help screen offers to type the PC's address.
			touchPosition tp;
			hidTouchRead(&tp);
			// the touch that lights a dark waiting screen only lights it
			if ((keys & KEY_TOUCH) && now - lastActivity >= WAIT_DARK_MS) ui.touchWas = 1;
			if (ui_waiting_touch(&ui, (keys & KEY_TOUCH) != 0, tp.px, tp.py)) {
				askPcAddress(&in);
				now = osGetTime();
				lastActivity = now;
				lastFind = 0;
				hidScanInput();
				keys = hidKeysHeld();
				ui.touchWas = 1;                // the stylus must lift first
			}
			// ... and asks that PC to say hello to us directly (port 8890)
			// (once a second at first, then every 10 s so a PC that is off does not keep the radio busy)
			u64 findEvery = now - lastActivity < FIND_FAST_MS ? FIND_MS : FIND_SLOW_MS;
			if (findAddr.sin_addr.s_addr && sock >= 0 && now - lastFind >= findEvery) {
				lastFind = now;
				sendto(sock, "3DSF", 4, 0, (const struct sockaddr *)&findAddr, sizeof(findAddr));
			}
		}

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
				// A touch while the screens are off (idle) or on a bottom screen set
				// to Off only lights them: it does nothing else.
				bool botDark = ui_screen_dark(&ui, 0);
				if (touching && !touchWasDown && (idleLevel == 2 || (botDark && now >= peekUntil))) ui_ignore_touch(&ui);
				if (touching) {
					lastTouch = now;
					if (botDark) peekUntil = now + PEEK_MS;
				}
				touchWasDown = touching;
				ui_touch(&ui, touching, touch.px, touch.py, &act);
				if (act.type != UI_ACT_NONE) queueAction(&act, NULL, 0);

				static char typed[UI_CHAT_MAX_TEXT * 4 + 4];

				// The Chat button: type a line (or a /command) with the system keyboard.
				if (ui_take_chat_request(&ui)) {
					bool ok = runKeyboard(&in, "", "Chat or /command", UI_CHAT_MAX_TEXT, typed, sizeof(typed), true, false);
					now = osGetTime();
					lastHello = now;            // we were blocked; the PC was told (bit3)
					lastSend = 0;
					lastTouch = now;            // typing was use: no dim / dark on return
					ui_keyboard_done(&ui, now);
					int len = utf8Fit(typed, UI_CHAT_MAX_TEXT);
					if (ok && len > 0) {        // cancelled or empty: nothing is sent
						UiAction chat = {.type = UI_ACT_CHAT};
						queueAction(&chat, typed, len);
					}
					hidScanInput();
					keys = hidKeysHeld() & ~(u32)KEY_TOUCH;
					touching = false;
				}

				// A quick command from the list: sent like a typed chat line.
				const char *cmdText;
				int cmdLen;
				if (ui_take_command(&ui, &cmdText, &cmdLen)) {
					UiAction chat = {.type = UI_ACT_CHAT};
					queueAction(&chat, cmdText, cmdLen);
				}

				// Held on the bottom-screen map: a new waypoint there, named on the keyboard.
				int32_t wpX, wpZ;
				if (ui_take_waypoint_request(&ui, &wpX, &wpZ)) {
					bool ok = runKeyboard(&in, "Waypoint", "Waypoint name", UI_WP_MAX_NAME, typed, sizeof(typed), false, false);
					now = osGetTime();
					lastHello = now;
					lastSend = 0;
					lastTouch = now;
					ui_keyboard_done(&ui, now);
					int len = utf8Fit(typed, UI_WP_MAX_NAME);
					if (ok && len > 0) {
						UiAction wp = {.type = UI_ACT_WAYPOINT, .x = wpX, .z = wpZ};
						queueAction(&wp, typed, len);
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
					bool ok = runKeyboard(&in, kbText, kbTitle, UI_KB_MAX_TEXT, typed, sizeof(typed), true, false);
					now = osGetTime();
					lastHello = now;            // we were blocked; the PC was told (bit3)
					lastSend = 0;               // report "keyboard closed" right away
					lastTouch = now;
					ui_keyboard_done(&ui, now);
					if (ok) {
						UiAction textAct = {.type = UI_ACT_MENU_TEXT, .a = (u8)kbItem, .item = (u16)kbItem, .layout = kbLayout};
						queueAction(&textAct, typed, utf8Fit(typed, UI_KB_MAX_TEXT));
					}
					hidScanInput();             // forget buttons pressed inside the applet
					keys = hidKeysHeld() & ~(u32)KEY_TOUCH;
					touching = false;
				}

				// Crafting table: the magnifier was tapped, search the recipes.
				const char *rcQuery;
				if (ui_take_search_request(&ui, &rcQuery)) {
					bool ok = runKeyboard(&in, rcQuery, "Search recipes", UI_RC_QUERY, typed, sizeof(typed), false, false);
					now = osGetTime();
					lastHello = now;
					lastSend = 0;
					lastTouch = now;
					ui_keyboard_done(&ui, now);
					if (ok) {
						typed[utf8Fit(typed, UI_RC_QUERY)] = 0;
						ui_set_recipe_query(&ui, typed);
						UiAction search = {.type = UI_ACT_RECIPE_SEARCH};
						queueAction(&search, ui.rcQuery, (int)strlen(ui.rcQuery));
					}
					hidScanInput();
					keys = hidKeysHeld() & ~(u32)KEY_TOUCH;
					touching = false;
				}
			}

			// ---- controller crafting: while a crafting table is open the D-pad,
			// circle pad, A, B and X drive the recipe browser on the top screen
			// and do not reach the PC (released keys come back on their next press) ----
			const u32 craftKeys = KEY_A | KEY_B | KEY_X | KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT
				| KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT;
			static bool crafting = false;
			if (mod && ui_recipes_active(&ui)) {
				UiAction ra;
				if (ui_recipe_keys(&ui, keys, cpad.dx, cpad.dy, &ra)) {
					UiAction clear = {.type = UI_ACT_RECIPE_SEARCH};
					queueAction(&clear, "", 0);
				}
				if (ra.type != UI_ACT_NONE) queueAction(&ra, NULL, 0);
				keys &= ~craftKeys;
				cpad.dx = cpad.dy = 0;
				crafting = true;
			} else if (crafting) {
				crafting = false;
				suppressKeys |= keys & craftKeys;   // B that closed the table must not jump
				keys &= ~suppressKeys;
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
			// both screens dark (as last set): the PC can stop the map and inventory streams
			if (mod && lcdAvailable && !topLit && !botLit && !ui.saver) in.soft |= UI_SOFT_DARK;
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

		// ---- idle: dim, then dark, when the touch screen is not used ----
		// (a menu or container opening, or a hit, counts as use: ui.c says so)
		if (ui_take_wake(&ui)) lastTouch = now;
		if (ui.mode != UI_MODE_CONNECTED || ui.saver) lastTouch = now;
		{
			u64 idle = now - lastTouch;
			int lvl = 0;
			if (ui.set.offSec && idle >= (u64)ui.set.offSec * 1000) lvl = 2;
			else if (ui.set.dimSec && idle >= (u64)ui.set.dimSec * 1000) lvl = 1;
			if (lvl == 2 && idleLevel != 2) touchWasDown = false;   // the next touch is a fresh one
			idleLevel = lvl;
		}
		setDim(idleLevel == 1);
		serviceLed(now);

		// ---- backlight + drawing ----
		bool wantLight = true;
		if (ui.mode == UI_MODE_CONNECTED) wantLight = !ui.saver && idleLevel < 2;
		else if (ui.mode == UI_MODE_LEGACY) wantLight = now - connectedAt < LEGACY_SCREEN_MS;
		else if (ui.mode == UI_MODE_WAITING) wantLight = now - lastActivity < WAIT_DARK_MS;
		if (!lcdAvailable) wantLight = true;   // cannot switch them: keep drawing
		// a screen set to Off stays dark (the bottom one lights for a while when touched)
		bool wantTop = wantLight && (!lcdAvailable || !ui_screen_dark(&ui, 1));
		bool wantBot = wantLight && (!lcdAvailable || !ui_screen_dark(&ui, 0) || now < peekUntil);

		if (wantTop || wantBot) {
			if (wantTop && !topLit) ui.dirtyTop = 1;   // drawing was skipped
			if (wantBot && !botLit) ui.dirtyBot = 1;
			updateStereo();
			// A redraw can take tens of ms: empty the socket again right after
			// it so a burst of chunk packets does not overflow the receive buffer.
			if (redraw(now, false, wantTop, wantBot)) receivePackets(osGetTime());
		}
		if (!wantTop && gfxIs3D()) {
			// screens dark: draw nothing, and do not leave the 3D barrier powered
			gfxSet3D(false);
			gfxScreenSwapBuffers(GFX_TOP, false);
			stereoQ = 0;
			ui.dirtyTop = 1;
		}
		setBacklights(wantTop, wantBot);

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
	ledOff();
	// Never leave with dark or dimmed screens. Only if we switched them
	// ourselves (when the app is closed from the HOME Menu they are lit and
	// gsp::Lcd is none of our business); tried before and after the SD
	// write, up to a second.
	lcdRestore(50);
	cache_flush(&cache, &ui);
	lcdRestore(50);
	gfxSet3D(false);
	if (sock >= 0) close(sock);
	socExit();
	free(socBuf);
	if (ptmuOk) ptmuExit();
	ui_free(&ui);
	gfxExit();
	return 0;
}
