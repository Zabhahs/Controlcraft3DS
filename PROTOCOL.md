# Controlcraft3DS wire protocol (version 3)

All traffic is UDP. The 3DS listens on port **8889**. The PC side (the Minecraft
mod, or the fallback PowerShell script) sends from any port; the 3DS replies
to the source address of the hello it accepted, always from port 8889 (the mod
ignores a new 3DS that sends from any other port). While it has a PC, the 3DS
ignores hellos from other addresses. All integers are
little-endian. Every packet starts with a 4-byte ASCII magic. No packet is
larger than 1100 bytes. Every packet is self-contained, so loss is harmless:
state is resent periodically and missing assets are re-requested.

## PC -> 3DS

### Hello `3DSH`
| bytes | field |
| --- | --- |
| 4 | `3DSH` |
| 1 | protocol version (3). Absent (4-byte packet) = legacy keyboard/mouse script: input only, no UI data will follow |
| 4 | assets id (u32, never 0): fingerprint of everything the 3DS caches: the resource packs in use and their load order, the font and GUI textures, the language, the game version and the item list. Absent = 0 = unknown |
| 2 | pair code (u16): the three coloured shapes that identify this game. Symbol i (0-2, left to right) is bits 4i..4i+3, value 0-11 = shape * 4 + colour; colour 0 red, 1 green, 2 blue, 3 yellow; shape 0 circle, 1 square, 2 triangle; the top 4 bits are 0. Absent (9-byte hello) or any symbol above 11 = no code |

Sent once a second, first as a LAN broadcast (so the 3DS IP never has to be
typed), then unicast once a 3DS has answered. The 3DS treats the sender as
"the PC" and considers it gone after 3.5 s without a hello or any other valid
packet from it. When the assets id changes, the mod sends a hello at once,
before any asset built from the new packs.

### Data `3DSM` + `u8 type`

**type 1 - FONT** (Minecraft's own 8x8 ASCII font, sent from the game's assets)
| bytes | field |
| --- | --- |
| 1 | part, 0 or 1 |
| 1024 | 64 rows x 16 bytes, 1 bit per pixel, MSB = leftmost. Part p holds bitmap rows p*64 .. p*64+63 |

The full bitmap is 128x128: a 16x16 grid of 8x8 glyph cells, glyph index = the
character code (0-255), cell column = code % 16, cell row = code / 16. Glyph
advance = (rightmost set column + 2), space = 4 (as vanilla).

**type 2 - PALETTE**
| bytes | field |
| --- | --- |
| 768 | 256 x (R, G, B): colour for each map colour byte. Bytes 0-3 mean "nothing here" |

**type 3 - STATE** (on change, checked 10 times a second, and at least every 500 ms)
| bytes | field |
| --- | --- |
| 1 | flags: bit0 = player is in a world; bit1 = inventory actions currently accepted |
| 2 | map epoch (u16). Changes whenever cached map chunks must be thrown away (new world / dimension) |
| 4 | player X * 16 (i32) |
| 4 | player Z * 16 (i32) |
| 2 | player Y (i16, blocks) |
| 1 | yaw: 0 = north (-Z), 64 = east (+X), 128 = south (+Z), 192 = west |
| 1 | health in half hearts (0-255) |
| 1 | food in half drumsticks (0-20) |
| 1 | selected hotbar slot (0-8) |
| 1 | N = number of other players that follow (0-12) |
| N x 24 | each: X * 16 (i32), Z * 16 (i32), name (16 bytes ASCII, zero padded) |

**type 4 - CHUNKS**
| bytes | field |
| --- | --- |
| 2 | map epoch (u16). Whenever a STATE or CHUNKS packet carries an epoch different from the one the 3DS holds, the 3DS clears its chunk cache and adopts the new epoch |
| 1 | count (1-2) |
| count x 520 | each: chunk X (i32), chunk Z (i32), 256 colour bytes, then 256 height bytes. Index = z * 16 + x (z = south-going row, x = east-going column). Height byte = clamp((block Y + 64) / 2, 0, 255); used for the stereoscopic 3D map |

**type 5 - INVENTORY** (on change, once more 500 ms later, then every 5 s)
| bytes | field |
| --- | --- |
| 41 x 5 | per slot: item id (u16, 0 = empty), count (u8), damage bar (u8: 0 = no bar, else 1-255 = fraction remaining), flags (u8: bit0 = enchanted) |

Slot order: 0-8 hotbar (left to right), 9-35 main inventory (three rows, top
row first), 36 boots, 37 leggings, 38 chestplate, 39 helmet, 40 off hand.

**type 6 - ICON** (reply to an icon request)
| bytes | field |
| --- | --- |
| 2 | item id (u16) |
| 1024 | 16x16 pixels, row-major, 4 bytes each: R, G, B, A |
| 32 | item display name, ASCII, zero padded |

**type 7 - MENU** (mirror of the Minecraft menu that is open; on change, repeated once; then a header-only packet with 0 items every 500 ms as a keepalive and the full menu every 3 s. The 3DS leaves menu mode after 2 s without any)
| bytes | field |
| --- | --- |
| 2 | rev (u16): changes whenever anything in the menu changes |
| 2 | layout (u16): changes only when the set of items changes (new screen, items added, removed or moved). Echoed in menu actions |
| 1 | flags: bit0 = a menu is open. If clear, total is 0 and the 3DS leaves menu mode; bit1 = this is the title screen: the top screen shows the logo (type 9) and the splash instead of the overview |
| 1 | total number of items in the menu (0-96) |
| 1 | index of the first item in this packet |
| 1 | number of items in this packet |
| 2+2 | Minecraft GUI width, height (u16) that the "top rect" coordinates live in |
| 2 | canvas height (u16): height of the 320-pixel-wide bottom-screen canvas the "bottom rect" coordinates live in. Taller than 240 = the 3DS scrolls it |
| 1 + n | title length (0-40) and title, ASCII |
| ... | items |

A menu larger than one packet is split over several packets with the same rev;
the 3DS switches to a new rev once it holds all `total` items of it.

Each item:
| bytes | field |
| --- | --- |
| 1 | kind: 1 = button, 2 = slider, 3 = text box, 4 = label (plain text, not tappable), 5 = list row (a world, a server...), 6 = splash text of the title screen (label only, all rects 0, top screen only, never tappable) |
| 1 | flags: bit0 = active (tappable), bit1 = focused (controller cursor), bit2 = selected (list row), bit3 = not visible on the PC right now (scrolled out of its list): leave it off the top-screen overview |
| 2+2+2+2 | top rect: x, y (i16), w, h (u16) in Minecraft GUI units: where the widget really is on the PC screen. Used for the top-screen overview |
| 2+2+2+2 | bottom rect: x, y, w, h (u16) in pixels on the bottom canvas: a touch-sized re-layout made by the mod |
| 1 | value: slider position 0-255 (kind 2), else 0 |
| 1 + n | label length (0-80) and label, ASCII. May contain one `\n` (two-line list rows). For a text box the label is its current text |

No MENU packets are sent while the battery-saver bit is set.

**type 8 - SKIN** (reply to a skin request: the GUI textures of the resource packs in use)
| bytes | field |
| --- | --- |
| 1 | part, 0-47 |
| 1024 | 2 rows x 128 pixels x (R, G, B, A): atlas rows part*2 and part*2+1 |

The skin is one 128x96 RGBA atlas that the mod composes from the current
resource packs, already scaled to vanilla pixel size, with fixed cells:

| cell | x, y, w, h | drawn as |
| --- | --- | --- |
| button / highlighted (focused) / disabled | 0,0 / 40,0 / 80,0, each 40x20 | nine-slice, border 3 |
| slider track | 0,20,40,20 | nine-slice, border 1 |
| slider handle / highlighted | 40,20 / 48,20, each 8x20 | nine-slice, border left 2, top 2, right 2, bottom 3 |
| text box / focused | 56,20 / 80,20, each 24x20 | nine-slice, border 1 |
| tooltip (background + frame) | 0,40,32,32 | nine-slice, border 10 |
| inventory slot | 32,40,18,18 | as is |
| hotbar selection | 50,40,24,24 | as is |
| menu background tile | 74,40,16,16 | tiled |
| list background tile | 74,56,16,16 | tiled |
| heart container / full / half | 90,40 / 99,40 / 108,40, each 9x9 | as is |
| food empty / full / half | 90,49 / 99,49 / 108,49, each 9x9 | as is |
| inventory panel | 0,72,24,24 | nine-slice, border 4 |

A cell whose pixels are all alpha 0 means "the pack has no such texture": the
3DS draws its built-in version of that element.

**type 9 - LOGO** (reply to a logo request: the title-screen logo of the resource packs in use)
| bytes | field |
| --- | --- |
| 1 | part, 0-31 |
| 1024 | 2 rows x 256 pixels x u16: rows part*2 and part*2+1; bits 0-4 red, 5-9 green, 10-14 blue, bit 15 = opaque |

One 256x64 image: the "MINECRAFT" logo with the edition strip under it, laid
out as on the PC title screen. Cached on SD with the font, skin and icons.

## 3DS -> PC

### Input `3DSP` (on change, plus a heartbeat: every 150 ms while anything is held or moving, every 250 ms when idle)
| bytes | field |
| --- | --- |
| 4 | `3DSP` |
| 4 | libctru `hidKeysHeld()` mask (u32) |
| 2+2 | circle pad x, y (s16, about +-156, up = positive y) |
| 2+2 | C-stick x, y (s16, about +-146, up = positive y) |
| 2+2 | touch x, y (u16, 320x240; only meaningful while KEY_TOUCH is set) |
| 1 | soft buttons held on the touch UI: bit0 = left stick click ("Perspective" by default), bit1 = right stick click ("Swap hands" by default); bit2 = battery saver: the 3DS screens are off, so the PC sends no STATE / CHUNKS / INVENTORY until the bit clears (then it resends everything); bit3 = the system keyboard is open: the 3DS cannot send or receive until it closes, so the PC keeps the link alive without input for up to 120 s; bit4 = the "Drop" touch button is held: after a drop-one action the PC keeps dropping single items from that slot, at 2.5 + 4 ln(1 + t) items a second once it has been held 0.4 s (t = seconds held, at most 20 a second) |
| 1 | battery: bits 0-2 = level 0-5, bit 7 = charging; 0xFF = unknown. A battery change alone does not trigger a send; it rides on the heartbeat |

22 bytes. Receivers must accept >= 20 (older forms lack the soft and/or battery bytes).

The mod treats the input as released (no buttons, sticks centred) when no
input packet has arrived for 600 ms, and the 3DS as gone after 3 s (120 s while
bit3 is set). Before it exits or is suspended (HOME, lid closed) the 3DS sends
an all-zero input packet three times, so nothing stays held.

### Request `3DSR` (resent every 300 ms until answered, at most 4 outstanding)
| bytes | field |
| --- | --- |
| 4 | `3DSR` |
| 1 | kind: 1 = font part, 2 = palette, 6 = icon, 8 = skin part, 9 = logo part |
| 2 | argument (u16): font part number / unused / item id / skin part number / logo part number |

The mod does not answer asset requests while resource packs are loading, nor a
font request when the pack's font sheet is unreadable (the 3DS keeps its
built-in font).

### Identify `3DSI` (4 bytes, just the magic)

Sent every 500 ms to every game listed in the 3DS's chooser while that chooser
is on screen. A game that receives it (from port 8889) draws its three pairing
symbols on the Minecraft screen for the next 2 s.

### Action `3DSA` (each action is sent 3 times, at 0, 30 and 150 ms, one action at a time; the PC ignores a seq it has seen among the last 4 within one second)
| bytes | field |
| --- | --- |
| 4 | `3DSA` |
| 1 | seq (u8, incremented per new action, starts at 1) |
| 1 | action: 1 = swap slots a and b; 2 = select hotbar slot a; 3 = drop from slot a: the whole stack if b = 0, one item if b = 1 (then more while soft bit4 stays set) |
| 1 | a |
| 1 | b |

Actions 4 and 5 (menu) carry more:

| action | a | b | then |
| --- | --- | --- | --- |
| 4 = tap menu item | item index | where across the item, 0-255 (a slider moves there) | layout (u16) |
| 5 = set the text of a text box | item index | text length (0-64) | layout (u16), then the text (UTF-8) |
| 6 = say this in chat | 0 | text length (1-120) | u16 0, then the text (UTF-8). Sent from the "Chat" button on the game screen after the 3DS keyboard closes with OK. A line starting with `/` is run as a command |

The PC ignores a menu action whose layout is not the current one. Tapping a
list row selects it; tapping the selected row opens it (joins the world or
server). While a slider is dragged the 3DS sends action 4 at most every 100 ms.
Text boxes are edited with the 3DS system keyboard: the 3DS sends an input
packet with soft bit3 set (3 times), opens the keyboard prefilled with the
box's text, and on OK sends action 5.

## Assets and the SD-card cache

Font, skin and item icons depend on the resource packs in use; the hello's
assets id names that combination. The 3DS keeps what it has received for an
assets id in one file per id under `sdmc:/3ds/controlcraft3ds/packs/` and loads
from there instead of asking again, so a pack is transferred once. At most 8
such files are kept; when a ninth is needed the least recently used one is
replaced, without asking. When the assets id in the hello changes (the player
switched packs), the 3DS drops the font, skin and icons it holds in memory,
switches to the file for the new id, and requests whatever that file lacks.
With assets id 0 nothing is stored.

## Pairing when several games are on the network

A game that has no 3DS broadcasts its hello once a second; a game that has one
sends its hellos to that 3DS only, so it is invisible to other consoles. A 3DS
without a PC collects hellos for 1.2 s after the first one:

- one game seen: it connects, without asking;
- several seen, and exactly one carries the pair code this 3DS chose last time
  (kept in `sdmc:/3ds/controlcraft3ds/pair.bin`): it connects to that one,
  unless L + R are held;
- otherwise it shows a chooser with each game's symbols and sends `3DSI` to
  all of them until the player taps one.

Until a game is chosen the 3DS sends it nothing but `3DSI`: the first input
packet is what makes a game take a 3DS as its own. The mod makes its code up
once and stores it as `pair` in `config/threedspad.properties`.
