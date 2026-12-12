# Controlcraft3DS wire protocol (version 5)

Version 5 adds the map as Xaero's Minimap draws it: chunks in RGB (type 13),
the map style (type 14) and radar dots (type 15). A version 4 peer gets none
of them and sees the map exactly as before.

Version 4 adds settings (type 10), containers (type 11), waypoints (type 12),
the LED fields at the end of STATE, menus of up to 400 items, actions 7 and 8,
and the find packet `3DSF`. Both sides speak the lower of their two versions:
the PC learns the 3DS's version from byte 22 of its input packet (absent = 3),
the 3DS learns the PC's from the hello. A side talking to a version 3 peer
uses the version 3 formats described here and sends none of the additions.

Controller crafting (container flag bit2, recipes type 16, container op 7,
actions 9 and 10) was added later without a version change: a 3DS app that
predates it ignores the flag and the unknown packet type, and a 3DS only
sends the new actions after the flag and the recipes came from a mod that
knows them.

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
| 1 | protocol version (5). Absent (4-byte packet) = legacy keyboard/mouse script: input only, no UI data will follow |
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
| 1 | version 4: hurt counter (u8): changes each time the player is hurt |
| 3 | version 4: R, G, B of the last damage type: fire orange, drowning blue, fall yellow, freezing light blue, lightning pale violet, explosion white, magic purple, wither grey, starving brown, cactus / berry bush green, dragon's breath pink, anything else red |
| 1 | version 4: E = number of status-effect colours that follow (0-8) |
| E x 3 | R, G, B of each visible status effect, in a stable order |

With the LED setting on (type 10), the 3DS flashes its notification LED in
the hurt colour for 1.2 s whenever the counter changes, and otherwise (setting
"all") cycles through the effect colours at half brightness. The LED is
switched off when the 3DS sleeps, is suspended or exits.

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
| 1 (v4: 2) | total number of items in the menu (0-96; version 4: u16, 0-400) |
| 1 (v4: 2) | index of the first item in this packet |
| 1 (v4: 2) | number of items in this packet |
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

**type 10 - SETTINGS** (version 4; on connect, at once when they are saved in the mod's settings screen, and every 5 s)
| bytes | field |
| --- | --- |
| 1 | flags: bit0 = left-handed layout (the touch buttons and the inventory swap sides); bit1 = show coordinates and compass letters on the map; bit2 = waypoints on (shown on the map; press and hold on a bottom-screen map makes one) |
| 1 | top screen: 0 = map, 1 = inventory, 2 = off |
| 1 | bottom screen: 0 = map, 1 = inventory (touch controls), 2 = off (a touch lights it for 10 s) |
| 1 | LED: 0 = off, 1 = flash when hurt, 2 = that plus status-effect colours |
| 2 | dim the screens after this many seconds without a touch (u16, 0 = never) |
| 2 | turn the screens off after this many seconds without a touch (u16, 0 = never). The first touch after that only wakes them |
| 1 | N = number of quick commands (0-8) |
| N x ... | each: label length (0-16), label (UTF-8), text length (1-100), text (UTF-8). With N > 0 the "Chat" button opens a list: "Chat..." (the keyboard) and one row per command; a tap sends the text as action 6 |

Until the first SETTINGS arrives (or with a version 3 PC) the 3DS uses the
defaults: right-handed, map on top, inventory below, coordinates and
waypoints on, LED "all", dim after 30 s, off after 60 s, no commands.

**type 11 - CONTAINER** (version 4; mirror of an open container screen other than the player's inventory: chest, furnace, crafting table, ...; sent like MENU: on change, repeated once, a header-only keepalive every 500 ms and everything every 3 s. The 3DS leaves container mode after 2 s without any)
| bytes | field |
| --- | --- |
| 2 | rev (u16): changes whenever anything changes |
| 2 | layout (u16): changes when the set of slots or their places change. Echoed in action 7 |
| 1 | flags: bit0 = a container is open (if clear, total is 0); bit1 = storage (chest, shulker box, hopper, dispenser): the 3DS shows "Take all", "Store all" and "Store same"; bit2 = a crafting table: RECIPES (type 13) follow and the 3DS offers controller crafting |
| 2+2 | width, height (u16) of the container's GUI image, in GUI pixels |
| 1 | total number of slots (0-128) |
| 1 | index of the first slot in this packet |
| 1 | number of slots in this packet (at most 100) |
| 1 + n | title length (0-40) and title, ASCII |
| count x 9 | each slot: x, y (i16, GUI pixels inside the image, top-left of the 16x16 item), item id (u16, 0 = empty), count, damage bar (0 = none, else 1-255 = fraction left), flags: bit0 = enchanted, bit1 = a player-inventory slot |

The 3DS lays the slots out to fill its bottom screen: it keeps their
arrangement, squeezes empty bands between groups of rows and scales the
grid, so the GUI image size and slot positions only describe the shape.

**type 12 - WAYPOINTS** (version 4, only with Xaero's Minimap installed and waypoints on; the 32 nearest of those Xaero's minimap shows, chosen by its own settings: the current set or all sets, deathpoints, its maximum distance, none at all with "waypoints on minimap" off; every second on change and every 10 s)
| bytes | field |
| --- | --- |
| 1 | N (0-32) |
| N x 32 | each: X (i32, blocks), Z (i32), Y (i16), R, G, B, initials (3 bytes ASCII, zero padded), name (16 bytes ASCII, zero padded) |

**type 13 - CHUNKS RGB** (version 5, only with Xaero's Minimap installed: a chunk Xaero's own map writer has a tile for, in the colours Xaero draws it: its block colours, biome blending, terrain depth and slopes, lighting at the current time of day, cave mode... Sent instead of that chunk's type 4 entry, under the same rules)
| bytes | field |
| --- | --- |
| 2 | map epoch (u16), as in type 4 |
| 1 | count (1) |
| count x 776 | each: chunk X (i32), chunk Z (i32), 256 x RGB565 (u16; bits 11-15 red, 5-10 green, 0-4 blue; 0 = nothing here), then 256 height bytes as in type 4. Index = z * 16 + x |

A chunk slot holds whichever kind arrived last for it.

**type 14 - MAP STYLE** (version 5; on change and every 5 s)
| bytes | field |
| --- | --- |
| 1 | flags: bit0 = the map follows Xaero's Minimap; bit1 = not north-locked: the map turns so the player's heading (STATE yaw) points up, the player arrow points up and the compass letters move round; bit2 = radar: draw the type 15 dots, and the players among them, instead of the STATE player list |
| 1 | zoom: map pixels per block x 8 (16-96; 16 = 2 px per block, the default) |

Xaero's zoom z (its effective zoom, with the cave-mode zoom and the enlarged
map) is sent as 16 z, never below 16: the 3DS chunk cache cannot hold more
than the default view. Until the first MAP STYLE (and with a version 4 PC)
the 3DS uses flags 0 and zoom 16: north up, 2 px per block, STATE players.
A turned or zoomed map has no stereoscopic depth. A press and hold on a
turned or zoomed bottom-screen map makes the waypoint under the stylus.

**type 15 - RADAR** (version 5, while MAP STYLE bit2 is set; on change and every 500 ms, checked 10 times a second)
| bytes | field |
| --- | --- |
| 1 | N (0-64) |
| N x ... | each: X * 16 (i32), Z * 16 (i32), R, G, B (Xaero's colour for it), flags (bit0 = player), name length (0-16), name (ASCII; players only) |

The entities Xaero's radar shows (its categories, height limits, entity
counts, invisibility and server rules already applied), players first, then
the nearest others. Players are drawn like STATE players (name, and an arrow
at the edge when off the map); the others as small dots, only when on the map.

**type 16 - RECIPES** (version 4, crafting table only: container flag bit2; at once on change and every 500 ms while the table is open, then "closed" three times. The 3DS drops the list after 2 s without one)
| bytes | field |
| --- | --- |
| 2 | rev (u16): changes whenever the list or the search changes. Echoed in action 10 |
| 1 | flags: bit0 = a crafting table is open (if clear, count and search are 0) |
| 1 | count (0-200) |
| 1 + n | search length (0-32) and the search the list is filtered with, ASCII: the last action 9 text as received, so the 3DS can tell when its search has been applied. Empty when the table opens |
| count x 4 | each: result item id (u16), result count, flags (bit0 = enchanted) |

The list holds the recipes of the player's recipe book that fit the 3x3 grid
and can be crafted right now from the inventory and the grid, in recipe-book
order, whose result's name (or item id, `_` for spaces) contains the search,
case ignored. While a list is shown the 3DS draws it as a grid on the top
screen and takes the circle pad, D-pad, A, B and X for itself: they move the
selection, A and X send action 10, B sends action 9 with an empty search, or
(no search) action 7 op 7. Those buttons are left out of its input packets
while the list is shown, and a button still held when it closes is reported
again only from its next press. The bottom screen's magnifier opens the
system keyboard; OK sends action 9.

## 3DS -> PC

### Input `3DSP` (on change, plus a heartbeat: every 150 ms while anything is held or moving, every 250 ms when idle)
| bytes | field |
| --- | --- |
| 4 | `3DSP` |
| 4 | libctru `hidKeysHeld()` mask (u32) |
| 2+2 | circle pad x, y (s16, about +-156, up = positive y) |
| 2+2 | C-stick x, y (s16, about +-146, up = positive y) |
| 2+2 | touch x, y (u16, 320x240; only meaningful while KEY_TOUCH is set) |
| 1 | soft buttons held on the touch UI: bit0 = left stick click ("Perspective" by default), bit1 = right stick click ("Swap hands" by default); bit2 = battery saver: the 3DS screens are off, so the PC sends no STATE / CHUNKS / INVENTORY until the bit clears (then it resends everything); bit3 = the system keyboard is open: the 3DS cannot send or receive until it closes, so the PC keeps the link alive without input for up to 120 s; bit4 = the "Drop" touch button is held: after a drop-one action the PC keeps dropping single items from that slot, at 2.5 + 4 ln(1 + t) items a second once it has been held 0.4 s (t = seconds held, at most 20 a second); bit5 (version 4) = both 3DS screens are dark (idle timer, or both set to Off): the PC keeps sending STATE (for the LED), SETTINGS, MENU and CONTAINER (so a menu or chest opening can wake the screens) but no CHUNKS (either kind), MAP STYLE, RADAR, INVENTORY or WAYPOINTS until the bit clears, then carries on from where it stopped |
| 1 | battery: bits 0-2 = level 0-5, bit 7 = charging; 0xFF = unknown. A battery change alone does not trigger a send; it rides on the heartbeat |
| 1 | protocol version of the 3DS app (5). Absent = 3 |

23 bytes. Receivers must accept >= 20 (older forms lack the soft, battery and/or version bytes).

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

In version 4 the item index can be above 255: actions 4 and 5 carry its high
byte right after the layout, so action 5's text starts at offset 11 instead of 10.

| action | a | b | then |
| --- | --- | --- | --- |
| 6 = say this in chat | 0 | text length (1-120) | u16 0, then the text (UTF-8). Sent from the "Chat" button on the game screen after the 3DS keyboard closes with OK. A line starting with `/` is run as a command |

The PC ignores a menu action whose layout is not the current one. Tapping a
list row selects it; tapping the selected row opens it (joins the world or
server). While a slider is dragged the 3DS sends action 4 at most every 100 ms.
Text boxes are edited with the 3DS system keyboard: the 3DS sends an input
packet with soft bit3 set (3 times), opens the keyboard prefilled with the
box's text, and on OK sends action 5.

Version 4 adds:

| action | a | b | then |
| --- | --- | --- | --- |
| 7 = container gesture | op | 0 | layout (u16), slot s1 (u16), slot s2 (u16); slots are indexes into the CONTAINER list. op 1 = quick move s1 (a tap); 2 = move s1 onto s2, swapping if s2 holds something else (a drag); 3 = throw the stack in s1 (dragged onto "Throw"); 4 = take all (container to player); 5 = store all (player's main inventory, not the hotbar, to container); 6 = store the items the container already holds; 7 = close the container (B at a crafting table with no search). 14 bytes |
| 8 = make a waypoint | 0 | name length (0-32) | u16 0, X (i32, blocks), Z (i32), then the name (UTF-8). Sent after a press and hold of 0.6 s on a bottom-screen map and the keyboard (prefilled "Waypoint") closing with OK. The PC puts it at the surface height there, in Xaero's current waypoint set |

The PC ignores a container action whose layout is not the current one.

Controller crafting (crafting table open, see type 16):

| action | a | b | then |
| --- | --- | --- | --- |
| 9 = search the recipes | 0 | text length (0-32) | u16 0, then the text (printable ASCII). Empty = no search. The PC filters the next RECIPES with it and echoes it |
| 10 = craft a recipe | 0 = one (A), 1 = as many as the inventory allows (X) | 0 | the RECIPES rev (u16), the recipe's index in that list (u16), its result item id (u16). 14 bytes |

The PC ignores action 10 unless rev is the current one, the index is in the
list and holds that item, and nothing is carried on the cursor. It crafts
through the vanilla recipe book: a "place recipe" request for that recipe
(the server moves the ingredients into the grid, one set or as many as fit),
then a shift-click on the result slot, which puts what was made in the
inventory.

### Find `3DSF` (4 bytes, just the magic; version 4)

For networks that drop broadcasts: while it has no PC and a PC address is
saved (typed in from the waiting screen's help, kept in
`sdmc:/3ds/controlcraft3ds/pc.txt`), the 3DS sends this from port 8889 to that
address, port **8890**, once a second. For the next 15 s the mod also sends its
hello straight to the sender. The waiting screen offers this help after 20 s
without a PC.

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
