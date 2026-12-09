// 3DSPad UI: all drawing, packet parsing and touch logic.
//
// Pure C, no libctru. Draws into caller-provided RGB888 buffers in normal
// row-major orientation (3 bytes per pixel: R, G, B; row 0 = top):
//   top screen    400 x 240
//   bottom screen 320 x 240
// so the very same code runs on the 3DS (main.c) and in the host render test
// (tools/render_test.c).
#ifndef UI_H
#define UI_H

#include <stdint.h>

#define UI_TOP_W 400
#define UI_TOP_H 240
#define UI_BOT_W 320
#define UI_BOT_H 240

// ---- bottom screen layout (pixels) -----------------------------------------
#define UI_SLOT        34   // slot pitch and size (1px edge + 32px icon + 1px edge)
#define UI_GRID_X      7    // left edge of slot column 0
#define UI_PANEL_X     0
#define UI_PANEL_Y     0
#define UI_PANEL_W     320
#define UI_PANEL_H     202
#define UI_TITLE_X     8
#define UI_TITLE_Y     6
#define UI_ARMOR_Y     17   // helmet, chestplate, leggings, boots, (gap), off hand
#define UI_OFFHAND_X   (UI_GRID_X + 4 * UI_SLOT + 8)
#define UI_MAIN_Y      55   // three rows: 55, 89, 123
#define UI_HOTBAR_Y    161
#define UI_BTN_Y       206
#define UI_BTN_H       30
// button x / width: Perspective 2/68, Swap hands 73/66, Drop 142/44, Chat 189/44, Battery saver 236/82
#define UI_BTN_COUNT   5

// UI_BTN_PICK is the "Perspective" button (soft bit0, the left stick click)
enum { UI_BTN_PICK = 0, UI_BTN_SWAP = 1, UI_BTN_DROP = 2, UI_BTN_CHAT = 3, UI_BTN_SAVER = 4 };

#define UI_SOFT_PICK 0x01   // protocol soft-button bit0 ("Perspective", left stick click)
#define UI_SOFT_SWAP 0x02   // protocol soft-button bit1 ("Swap hands", right stick click)
#define UI_APP_VERSION "1.3.3"   // shown on the waiting screen; tools/make_cia.sh derives the CIA title version from it
#define UI_SOFT_SAVER 0x04  // protocol soft-button bit2: battery saver on, PC must stop sending UI data
#define UI_SOFT_KEYBOARD 0x08 // protocol soft-button bit3: system keyboard open (set by main.c)
#define UI_SOFT_DROP 0x10   // protocol soft-button bit4: the Drop button is held (the PC repeats the drop)

// ---- limits ----------------------------------------------------------------
#define UI_SLOTS        41
#define UI_MAX_PLAYERS  12
#define UI_MAX_ICONS    4096
#define UI_CHUNK_DIM    16          // direct-mapped cache, UI_CHUNK_DIM^2 chunks
#define UI_MAX_REQ      4           // outstanding requests
#define UI_REQ_RETRY_MS 300
#define UI_MAX_PACKET   1100

enum { UI_MODE_ERROR = 0, UI_MODE_WAITING, UI_MODE_LEGACY, UI_MODE_CONNECTED, UI_MODE_CHOOSER };

// STATE flags
#define UI_FLAG_IN_WORLD 0x01
#define UI_FLAG_INV_OK   0x02

// Action types (3DSA). UI_ACT_DROP: a = slot, b = 1 one item (a press on the
// Drop button; exactly one action per press, the PC repeats while soft bit4
// stays set), b = 0 the whole stack (a stack dragged onto the button).
enum { UI_ACT_NONE = 0, UI_ACT_SWAP = 1, UI_ACT_SELECT = 2, UI_ACT_DROP = 3, UI_ACT_MENU_TAP = 4, UI_ACT_MENU_TEXT = 5, UI_ACT_CHAT = 6 };

// Request kinds (3DSR)
enum { UI_REQ_FONT = 1, UI_REQ_PALETTE = 2, UI_REQ_ICON = 6, UI_REQ_SKIN = 8, UI_REQ_LOGO = 9 };

// ---- title logo (3DSM type 9): 256x64, u16 LE per pixel: bits 0-4 R, 5-9 G,
// 10-14 B, bit 15 opaque. 32 parts of 2 rows (1024 bytes) each. ----
#define UI_LOGO_W 256
#define UI_LOGO_H 64
#define UI_LOGO_PARTS 32
#define UI_LOGO_BYTES (UI_LOGO_W * UI_LOGO_H * 2)
#define UI_SOFT_HOLD_MS 250         // a tap on Perspective / Swap hands is reported at least this long

// ---- skin (3DSM type 8): 128x96 RGBA atlas of the resource pack GUI textures ----
#define UI_SKIN_W     128
#define UI_SKIN_H     96
#define UI_SKIN_PARTS 48          // 2 atlas rows per part
#define UI_SKIN_BYTES (UI_SKIN_W * UI_SKIN_H * 4)
enum {
	UI_SK_BUTTON = 0, UI_SK_BUTTON_HI, UI_SK_BUTTON_OFF, UI_SK_TRACK, UI_SK_HANDLE, UI_SK_HANDLE_HI,
	UI_SK_TEXTBOX, UI_SK_TEXTBOX_HI, UI_SK_TOOLTIP, UI_SK_SLOT, UI_SK_HOTBAR_SEL, UI_SK_MENU_BG, UI_SK_LIST_BG,
	UI_SK_HEART_BG, UI_SK_HEART_FULL, UI_SK_HEART_HALF, UI_SK_FOOD_BG, UI_SK_FOOD_FULL, UI_SK_FOOD_HALF,
	UI_SK_PANEL, UI_SK_COUNT
};

// Optional source of icons that are stored locally (the SD-card cache). Must
// fill 1024 bytes of RGBA and 32 bytes of name and return 1, or return 0 at
// once if it does not have the icon (it is asked again on later polls).
typedef int (*UiIconLoader)(void *ctx, int id, uint8_t *rgba, char *name32);

// layout is only meaningful for the menu actions (4, 5).
typedef struct { uint8_t type, a, b; uint16_t layout; } UiAction;
typedef struct { uint8_t kind; uint16_t arg; } UiRequest;

// ---- pairing: which Minecraft, when several PCs on the network run the mod ----
// A pair code is three symbols, symbol i (0 = left) in bits 4i..4i+3, each
// 0-11 = shape * 4 + colour (shape 0 circle, 1 square, 2 triangle; colour
// 0 red, 1 green, 2 blue, 3 yellow). Anything else is "no code".
#define UI_PAIR_NONE       0xFFFF
#define UI_MAX_CAND        6
#define UI_DISC_WINDOW_MS  1200     // collect hellos this long before deciding
#define UI_CAND_EXPIRE_MS  2500     // a PC not heard for this long is forgotten
typedef struct {
	uint8_t  used, legacy;          // legacy = 4-byte hello (keyboard/mouse script)
	uint16_t port;                  // as received (network byte order); opaque here
	uint32_t ip;                    // as received: its bytes in memory are a, b, c, d
	uint16_t code;                  // pair code, UI_PAIR_NONE if the PC sent none
	uint32_t assets;
	uint32_t seen;                  // ms
} UiCand;

// ---- menu mode (3DSM type 7) ----
#define UI_MENU_MAX_ITEMS 96
#define UI_MENU_LABEL     80
#define UI_MENU_TITLE     40
#define UI_MENU_TIMEOUT_MS 2000     // no MENU packet for this long = menu closed
#define UI_MENU_DRAG_PX   6         // stylus travel that turns a press into a drag
#define UI_MENU_SLIDER_MS 100       // min interval between slider drag actions
#define UI_KB_MAX_TEXT    64        // bytes of text in action 5
#define UI_CHAT_MAX_TEXT  120       // bytes of text in action 6 (chat line or /command)

// UI_MI_SPLASH: the title screen's splash text; no rectangles, shown on the top screen only
enum { UI_MI_BUTTON = 1, UI_MI_SLIDER = 2, UI_MI_TEXTBOX = 3, UI_MI_LABEL = 4, UI_MI_LISTROW = 5, UI_MI_SPLASH = 6 };
#define UI_INV_DRAG_PX  6           // stylus travel that turns a slot press into a drag
#define UI_MIF_ACTIVE   0x01
#define UI_MIF_FOCUSED  0x02
#define UI_MIF_SELECTED 0x04
#define UI_MIF_HIDDEN   0x08        // not visible on the PC: left off the top-screen overview

typedef struct {
	uint8_t  kind, flags, value;
	int16_t  tx, ty;                // top rect, Minecraft GUI units
	uint16_t tw, th;
	uint16_t bx, by, bw, bh;        // bottom rect, pixels on the 320-wide canvas
	char     label[UI_MENU_LABEL + 1];
} UiMenuItem;

typedef struct {
	uint16_t rev, layout, guiW, guiH, canvasH;
	uint8_t  total;
	uint8_t  isTitle;               // MENU flags bit1: this is Minecraft's title screen
	char     title[UI_MENU_TITLE + 1];
	UiMenuItem items[UI_MENU_MAX_ITEMS];
} UiMenu;

typedef struct {
	int32_t cx, cz;
	uint8_t valid;
	uint8_t col[256];               // index = z * 16 + x
	uint8_t hgt[256];               // height byte = clamp((blockY + 64) / 2, 0, 255)
} UiChunk;

typedef struct {
	int32_t x16, z16;
	char    name[17];
} UiPlayer;

typedef struct {
	uint16_t id;                    // 0 = empty
	uint8_t  count, damage, flags;  // flags bit0 = enchanted
} UiSlot;

typedef struct {
	uint8_t  have;                  // pixels + name are valid
	uint8_t  tries;                 // consecutive unanswered requests
	uint32_t retryAt;               // do not request again before this time (ms)
	uint8_t  rgba[16 * 16 * 4];
	char     name[33];
} UiIcon;

typedef struct {
	uint8_t  used, kind;
	uint16_t arg;
	uint32_t sentAt;
} UiOutReq;

typedef struct {
	// ---- mode / status text ----
	uint8_t mode;                   // UI_MODE_*
	char    ipText[20];
	char    errLine1[48], errLine2[48];
	uint8_t oldModel;               // 1 = old 3DS/2DS: no C-stick, ZL, ZR (note on the waiting screen)
	uint8_t battery;                // as in the 3DSP packet: bits 0-2 level 0-5, bit 7 charging, 0xFF unknown

	// ---- font: 128x128 1bpp, 16 bytes per row, MSB = leftmost ----
	uint8_t font[2048];             // the font in use (built-in until both parts arrive)
	uint8_t adv[256];               // glyph advance in pixels
	uint8_t fontRx[2048];           // staging area for received parts
	uint8_t fontParts;              // bit p set = part p received
	uint8_t fontReady;              // Minecraft font active

	// ---- assets id + skin ----
	uint32_t assetsId;              // from the hello; 0 = unknown (no skin requests, no SD cache)
	uint8_t  skin[UI_SKIN_BYTES];   // only used once all parts are held
	uint8_t  skinParts[UI_SKIN_PARTS];
	uint8_t  skinReady;
	uint8_t  skinCell[UI_SK_COUNT]; // 1 = the pack has this cell (some alpha != 0)
	UiIconLoader iconLoader;
	void    *iconLoaderCtx;

	// title logo
	uint8_t  logo[UI_LOGO_BYTES];   // as received (little-endian u16 pixels)
	uint8_t  logoParts[UI_LOGO_PARTS];
	uint8_t  logoReady;             // all parts held
	uint8_t  logoAny;               // ... and at least one opaque pixel
	uint32_t titleGen;              // changes whenever the title screen's still part would look different
	uint8_t  titlePhase;            // splash pulse step, 0-7

	// inventory drag and drop
	int8_t   pressSlot;             // slot the stylus went down on, -1 = none
	uint8_t  dragging;              // ... and it has moved far enough to be a drag
	int16_t  pressX, pressY, dragX, dragY;

	// Perspective / Swap hands: a tap is held for UI_SOFT_HOLD_MS and two packets
	// (Drop: two packets only, so a quick tap is exactly one item)
	uint8_t  softLatch, softLatchSends;
	uint8_t  dropArmed;             // this press of Drop sent its action: bit4 while it stays on the button
	uint8_t  chatWanted;            // the Chat button was tapped
	uint32_t softLatchAt;

	// pairing (only used while not connected)
	UiCand   cands[UI_MAX_CAND];
	uint32_t discStart;             // when the first candidate of this round appeared
	uint16_t pairCode;              // remembered code, UI_PAIR_NONE if none
	int8_t   chooserFocus;          // candidate slot the D-pad is on
	int8_t   chooserPress;          // slot under the stylus, -1 if none
	uint32_t chooserPressIp;
	uint8_t  chooserDown;
	int16_t  chooserX, chooserY;    // last stylus position while down

	// ---- palette ----
	uint8_t palette[768];
	uint8_t havePalette;

	// ---- STATE ----
	uint8_t  haveState;
	uint8_t  flags;
	uint16_t epoch;
	uint8_t  haveEpoch;
	int32_t  px16, pz16;
	int16_t  py;
	uint8_t  yaw, health, food, hotbarSel;
	uint8_t  nPlayers;
	UiPlayer players[UI_MAX_PLAYERS];
	uint8_t  lastState[18 + UI_MAX_PLAYERS * 24];
	uint16_t lastStateLen;

	// ---- chunk cache: direct mapped by (cz & 15, cx & 15), tag = full coords ----
	UiChunk chunks[UI_CHUNK_DIM * UI_CHUNK_DIM];

	// ---- inventory ----
	uint8_t haveInv;
	UiSlot  inv[UI_SLOTS];
	UiIcon *icons[UI_MAX_ICONS];    // lazily allocated

	// ---- touch UI ----
	int8_t  selSlot;                // picked-up slot, -1 = none
	uint8_t soft;                   // complete soft byte for the input packet (UI_SOFT_*)
	uint8_t saver;                  // battery saver: backlights off, no drawing, soft bit2 set
	uint8_t touchWas;               // stylus was down on the previous call
	int8_t  touchOwner;             // button index captured at touch-down, -1 = none

	// ---- asset requests ----
	UiOutReq out[UI_MAX_REQ];

	// ---- menu mode ----
	uint8_t  menuOpen;              // a complete menu is held and shown
	UiMenu   menu;                  // the menu on screen
	UiMenu   menuRx;                // the rev being assembled
	uint8_t  menuRxActive;
	uint8_t  menuRxHave[UI_MENU_MAX_ITEMS];
	uint32_t menuLastMs;            // time of the last valid MENU packet
	uint32_t nowMs;                 // set by ui_tick()
	int32_t  menuScroll;            // bottom canvas scroll, pixels
	int16_t  menuFocus;             // index of the focused item in the shown menu, -1 none
	uint8_t  mtActive;              // menu touch in progress
	uint8_t  mtMode;                // 0 = undecided (tap), 1 = scroll drag, 2 = slider drag
	int16_t  mtItem;                // item under the stylus at touch-down, -1 none
	int16_t  mtStartX, mtStartY, mtLastX, mtLastY;
	int32_t  mtScrollStart;
	uint32_t mtSendMs;              // last slider action
	int16_t  mtSentVal;
	int16_t  sliderIdx;             // slider shown with a local value, -1 none
	uint8_t  sliderVal;
	uint8_t  touchDead;             // ignore the stylus until it is lifted
	uint8_t  kbWanted;              // a text box was tapped: main.c must open the keyboard
	uint8_t  kbItem;
	uint16_t kbLayout;

	// ---- redraw flags (set by the UI, cleared by the caller after drawing) ----
	uint8_t dirtyTop, dirtyBot;

	// ---- background ----
	uint32_t dirt[256];             // 16x16 dirt-like tile, 0xRRGGBB
} UiState;

void ui_init(UiState *s);
void ui_free(UiState *s);

void ui_set_ip(UiState *s, const char *text);
void ui_set_error(UiState *s, const char *line1, const char *line2);
void ui_set_model(UiState *s, int isNew3ds);
void ui_set_battery(UiState *s, uint8_t battery);     // marks the top screen dirty on change

// Bounding box of the pixels that differ between two w x h RGB888 images.
// Returns 0 if they are identical, else 1 and the inclusive box.
int ui_diff_rect(const uint8_t *a, const uint8_t *b, int w, int h, int *x0, int *y0, int *x1, int *y1);
// Switches mode. Clears per-connection state (STATE, inventory, selection,
// soft buttons, screen-off, outstanding requests) whenever the mode changes;
// font, palette, icons and the chunk cache are kept.
void ui_set_mode(UiState *s, int mode);

// Feed one received datagram. Handles "3DSM" data packets of every type and
// validates lengths. Returns the data type handled (1-9) or 0 if the packet
// was ignored (wrong magic, unknown type, too short, malformed).
int ui_packet(UiState *s, const uint8_t *buf, int len);
// Per-type parsers; p/len = the bytes after the 5-byte "3DSM"+type header.
// Each returns 1 if accepted, 0 if rejected.
int ui_parse_font(UiState *s, const uint8_t *p, int len);
int ui_parse_palette(UiState *s, const uint8_t *p, int len);
int ui_parse_state(UiState *s, const uint8_t *p, int len);
int ui_parse_chunks(UiState *s, const uint8_t *p, int len);
int ui_parse_inventory(UiState *s, const uint8_t *p, int len);
int ui_parse_icon(UiState *s, const uint8_t *p, int len);
int ui_parse_skin(UiState *s, const uint8_t *p, int len);
int ui_parse_logo(UiState *s, const uint8_t *p, int len);

// The hello carried this assets id. If it differs from the one held, font,
// skin and icons are dropped from memory (the palette is kept) and will be
// requested again. Returns 1 if it changed.
int  ui_set_assets(UiState *s, uint32_t id);
// Classifies a received datagram: 0 = not a hello, 1 = legacy 4-byte hello,
// 2 = hello from the mod (*assetsId = its assets id, 0 if it carried none).
// *pairCode = its pair code, UI_PAIR_NONE if it carried none or an invalid one.
int  ui_parse_hello(const uint8_t *p, int len, uint32_t *assetsId, uint16_t *pairCode);

// ---- pairing ----
int  ui_pair_valid(uint16_t code);
void ui_set_pair(UiState *s, uint16_t code);       // the remembered code (from the SD card)
// A hello arrived while not connected (ignored in every other mode).
void ui_disc_hello(UiState *s, uint32_t ip, uint16_t port, int legacy, uint32_t assets, uint16_t code, uint32_t nowMs);
// Call every poll while not connected: forgets silent PCs, ends the discovery
// window, opens / closes the chooser (mode UI_MODE_CHOOSER). Returns 1 and
// fills *out when that PC should be connected to without asking.
int  ui_disc_tick(UiState *s, uint32_t nowMs, int forceChooser, UiCand *out);
// Chooser input. Each returns 1 and fills *out when the user picked a PC.
int  ui_chooser_touch(UiState *s, int down, int x, int y, UiCand *out);
int  ui_chooser_key(UiState *s, int dir, int confirm, UiCand *out);   // dir: -1 up, +1 down
// Rectangle of chooser row `row` (0 = top); returns its candidate slot, -1 if none.
int  ui_chooser_row(const UiState *s, int row, int *x, int *y, int *w, int *h);
// Draws one pairing symbol (0-11, anything else = grey "?" tile) centred on
// (cx, cy), `size` pixels across, into a row-major RGB888 image.
void ui_draw_symbol(const UiState *s, uint8_t *rgb, int w, int h, int cx, int cy, int size, int sym);
// Install complete assets (from the network parsers or from the SD cache).
void ui_install_font(UiState *s, const uint8_t *bits2048);
void ui_install_palette(UiState *s, const uint8_t *rgb768);
void ui_install_skin(UiState *s, const uint8_t *rgba);   // UI_SKIN_BYTES
void ui_install_logo(UiState *s, const uint8_t *le16);   // UI_LOGO_BYTES
int  ui_install_icon(UiState *s, int id, const uint8_t *rgba1024, const uint8_t *name32);

// Call once per input poll with the stylus state. Acts on touch-down edges;
// updates s->soft / s->selSlot / s->saver; *act receives an action to
// send to the PC (type UI_ACT_NONE if none).
void ui_touch(UiState *s, int down, int x, int y, UiAction *act);

// Asset request scheduler. Returns how many requests (0..UI_MAX_REQ) should
// be sent right now and writes them to out[].
int ui_requests(UiState *s, uint32_t nowMs, UiRequest out[UI_MAX_REQ]);

// Geometry helpers (also used by the render test).
void ui_slot_rect(int slot, int *x, int *y);          // top-left of the 34x34 cell
void ui_button_rect(int btn, int *x, int *y, int *w, int *h);
int  ui_slot_at(int x, int y);                        // -1 if none
int  ui_button_at(int x, int y);                      // -1 if none

int  ui_text_width(const UiState *s, const char *text, int scale);

void ui_draw_top(const UiState *s, uint8_t *rgb);     // 400x240x3, mono (same as eye 0)
// Stereoscopic variant. eye: -1 = left, 0 = mono, +1 = right. strength 0..1
// (the 3D slider). Only the map terrain differs between the eyes: each pixel
// is shifted horizontally (forward warp, nearer wins) by a disparity from (column height - player Y),
// 0.25 px per block at full strength, clamped to +-6 px per eye. Terrain
// ABOVE the player pops out of the screen (left-eye image shifted right,
// right-eye image shifted left), terrain below sinks in. Markers, text and
// HUD have zero disparity (screen depth).
void ui_draw_top_eye(const UiState *s, uint8_t *rgb, int eye, float strength);
// 1 if the top screen currently shows the map (the only stereo content).
int  ui_top_is_map(const UiState *s);
// 1 if the top screen has stereo content: the map, or the menu overview shown
// when a menu is open outside a world (flat layers at different depths).
int  ui_top_wants_stereo(const UiState *s);

// Call once per poll before ui_touch(): gives the UI the time (slider rate
// limit) and closes a menu that stopped being refreshed.
void ui_tick(UiState *s, uint32_t nowMs);
int  ui_parse_menu(UiState *s, const uint8_t *p, int len);
// 1 while a mirrored Minecraft menu replaces the inventory on the bottom screen.
int  ui_menu_active(const UiState *s);
// Returns 1 once after an active text box was tapped. *text = its current
// text, *title = the menu title (both stay valid until the next ui_packet).
int  ui_take_keyboard_request(UiState *s, int *item, uint16_t *layout, const char **text, const char **title);
// Call when the (blocking) keyboard has closed: keeps the menu alive and
// ignores the stylus until it is lifted.
void ui_keyboard_done(UiState *s, uint32_t nowMs);
// 1 (once) after the Chat button was tapped: open the keyboard, send what was
// typed as UI_ACT_CHAT, then call ui_keyboard_done().
int  ui_take_chat_request(UiState *s);

// Builds a "3DSA" packet into out (at least UI_ACTION_MAX bytes); returns its
// length. text/textLen are used by UI_ACT_MENU_TEXT and UI_ACT_CHAT only
// (b = text length, then the layout u16 - 0 for chat - and the text).
#define UI_ACTION_MAX (10 + UI_CHAT_MAX_TEXT)
int  ui_build_action(uint8_t *out, uint8_t seq, const UiAction *act, const char *text, int textLen);
// Enters / leaves battery saver mode (also reachable via the touch button).
void ui_set_saver(UiState *s, int on);
// The soft byte to put into the input packet: what is held now, plus Pick
// block / Swap hands taps that are still being reported (a short tap must
// reach the PC even if a packet is lost or the PC samples slowly).
uint8_t ui_soft_bits(const UiState *s);
// Tell the UI that an input packet carrying ui_soft_bits() was sent.
void ui_soft_sent(UiState *s);
// 1 while such a tap is still being reported (send packets more often).
int  ui_soft_pending(const UiState *s);
// 1 if the top screen shows Minecraft's title screen (logo + splash).
int  ui_title_showing(const UiState *s);
void ui_draw_bottom(const UiState *s, uint8_t *rgb);  // 320x240x3

#endif
