# Implementation plan: settings, containers, status LED, Xaero waypoints

Target versions: mod 1.4.0, 3DS app 1.4.0, protocol 4. The 3DS app keeps accepting
protocol 3 games, and the mod keeps accepting 1.3.x consoles (they ignore the new packets).

## Open questions (answer before I start)

1. **Battery-saver timer: what counts as "unused"?**
   - (a) No input at all (buttons, sticks, touch). The screens only dim when you put the 3DS down or go AFK.
   - (b) No touch. The screens dim during normal play and any touch brings them back. Saves much more battery, but the map goes dark while you play.
2. **Xaero waypoints: show them only, or also create them from the 3DS?** The plan assumes show only (read Xaero's waypoints and draw them on the map).
3. **Health and food on the 3DS duplicate the PC HUD.** Should I add a mod-menu option to hide them (keeping them on by default), or leave them alone?

## Feature summary

| # | Feature | Default |
|---|---|---|
| F1 | Mod settings screen (Mod Menu → Controlcraft3DS), sent live to the 3DS | – |
| F2 | What each screen shows: Top = Map / Inventory / Off; Bottom = Inventory / Map / Off | Map / Inventory |
| F3 | Left-handed layout (mirrored bottom screen) | off |
| F4 | Idle timer: dim after N s, screens off after M s (0 = never) | 30 s / 60 s |
| F5 | Xaero's Minimap waypoints on the 3DS map (optional dependency) | on if Xaero is installed |
| F6 | Coordinates and facing (`X Y Z`, `NE`) in a corner of the map | off |
| F7 | Chests and other containers on the touch screen | on |
| F8 | Menus longer than 96 items (all key bindings, big server lists) | – |
| F9 | Notification (StreetPass) LED: damage flashes and status-effect colours | on |
| F10 | Quick commands: buttons that run saved chat lines or commands | empty = hidden |
| F11 | Help with connecting, shown only after 20 s with no game found | – |

---

## F1. Mod settings screen

- Built with YACL (already installed as Controlify's dependency) and opened from **Mod Menu**
  (an optional dependency; without Mod Menu the settings stay editable in the properties file).
- Stored in `config/threedspad.properties` (the existing `ip`, `pair` and `toggles` keys stay).
- Changes reach the 3DS at once through a new SETTINGS packet. Nothing is saved on the 3DS, so the
  PC is the single source of truth and a second PC brings its own settings.

Options:
- Screens: top (Map / Inventory / Off), bottom (Inventory / Map / Off)
- Left-handed layout: on/off
- Dim after (s), screens off after (s)
- Xaero waypoints: on/off; Coordinates: on/off
- Status LED: Off / Damage only / Damage + effects
- Quick commands: list of `label = command` (at most 8)

**Files**
- [NEW] `mod/src/main/java/threedspad/Settings.java`: load/save/defaults; serializes the SETTINGS packet
- [NEW] `mod/src/main/java/threedspad/SettingsScreen.java`: the YACL screen
- [NEW] `mod/src/main/java/threedspad/ModMenuEntry.java`: `modmenu` entrypoint
- [MODIFY] `ThreeDSPadClient.java`: use `Settings` instead of loose properties
- [MODIFY] `fabric.mod.json`: `modmenu` entrypoint, `suggests` modmenu and xaerominimap
- [MODIFY] `mod/build.gradle`: Mod Menu as `modCompileOnly` (Terraformers maven)
- [MODIFY] `GameFeed.java`: send SETTINGS on connect, on change and every 5 s

## F2. What each screen shows

- Top: Map (3D as now), Inventory (view only, centred), or Off (top backlight off).
- Bottom: Inventory (as now), Map (2D, 320 px wide), or Off (bottom backlight off; a touch wakes it for 10 s).
- An open menu or container always takes the bottom screen (it needs touch) and wakes it.
- `draw_map` gets a surface width instead of the fixed `UI_TOP_W`, and the inventory gets an x offset.

**Files**
- [MODIFY] `3ds/source/ui.c`: parametrize `draw_map` and `draw_inventory`; route screens per setting
- [MODIFY] `3ds/source/ui.h`: settings struct in `UiState`
- [MODIFY] `3ds/source/main.c`: per-screen backlight (`GSPLCD_SCREEN_TOP` / `_BOTTOM` instead of `_BOTH`)

## F3. Left-handed layout

- Reverses the bottom button row (Battery saver, Chat, Drop, Swap, Perspective) and moves the armour
  and off-hand block to the right. The item grid stays (vanilla order). It also mirrors the
  container screen's bulk buttons (F7).
- Physical buttons are not touched: those are rebound in Controlify.
- [MODIFY] `ui.c` / `ui.h`: button and slot rects computed from the setting (`ui_slot_rect`, button hit-testing).

## F4. Idle dimming and screens off

- After `dim` seconds idle (definition: open question 1), both screens drop to the lowest brightness
  (`GSPLCD_SetBrightnessRaw`). After `off` seconds they turn off exactly like the existing battery
  saver (so the PC also stops sending screen data). Any input restores the user's brightness at once.
  The original brightness is read at start and restored on exit, HOME and sleep.
- Menu and container opening, damage and death also wake the screens.
- The manual "Battery saver" button keeps working as now.
- [MODIFY] `main.c`: idle clock, dim/off states, brightness restore paths
- [MODIFY] `ui.c`: `ui_set_saver` gains an "automatic" reason so a touch ends it without counting as a tap

## F5. Xaero's Minimap waypoints

- The mod reads the current waypoint set from Xaero's Minimap **at run time by reflection** (no compile
  dependency; if Xaero is absent or its internals changed, the feature turns itself off and logs one line).
  It skips disabled waypoints and those in other dimensions.
- New WAYPOINTS packet: up to 32 × (x, z, y, colour index from Xaero's 16-colour palette, initials, name).
  It is sent on change and every 5 s.
- The 3DS draws each waypoint as a coloured diamond with its initials. Off the map, it gets an edge arrow
  with the distance (the same code as players).
- Risk: Xaero's internal classes change between versions and I cannot run Xaero here. I will
  code against its current public classes, and the gametest checks that the feature is skipped cleanly
  without it. It needs testing on your PC with Xaero installed.
- [NEW] `mod/.../XaeroWaypoints.java`
- [MODIFY] `GameFeed.java`, `ui.c` (parse + draw), `ui.h`

## F6. Coordinates and facing

- Optional (off by default): the top-left of the map shows `X 123 Y 64 Z -45  NE` in small text.
  It uses data already sent (STATE), so there is no protocol change beyond the setting bit.
- [MODIFY] `ui.c` (`draw_map`)

## F7. Containers on the touch screen

How it works: when any container screen is open on the PC (chest, barrel, shulker box, furnace,
crafting table, anvil, modded containers), the bottom screen shows **the same screen layout as
on the PC**. The mod sends every slot with its real position. Vanilla container screens are
at most 176 × 222 GUI pixels, which fits the 320 × 240 bottom screen at 1×, so one generic mirror covers
all of them. Taller modded screens scroll.

Touch gestures (designed for speed):
| Gesture | Effect |
|---|---|
| Tap a slot | Moves the stack to the other side (= shift-click): chest → inventory, inventory → chest, crafting result → crafts as many as possible |
| Drag a slot onto another slot | Moves the stack there (swaps if taken, merges if same item) |
| Drag a slot off the panel | Drops the stack |
| **Take all** button | Moves everything from the container into the inventory |
| **Store all** button | Moves the main inventory (not the hotbar) into the container |
| **Store matching** button | Moves only items the container already holds (quick-stack) |

- The bulk buttons appear only for storage containers (chest-like menus), not for furnaces, crafting or anvils.
- The mod performs each gesture with vanilla clicks (`QUICK_MOVE`, `PICKUP`, `THROW`) on the
  open menu, so servers see ordinary inventory clicks and nothing is cheat-like.
- Top screen: unchanged (map), so screen space is not duplicated.
- New CONTAINER packet (split over parts like MENU): rev, menu size, title, then per slot
  x, y, item id, count, damage, flags, side (container/player). Up to 128 slots.
- New action 7: container op (quick-move / move / drop / take all / store all / store matching) + rev + slot numbers.
- Icons drawn at 1× (16 px) in 18 px slots; the same icon cache is used.

**Files**
- [NEW] `mod/.../ContainerFeed.java`: builds the packet from `AbstractContainerScreen`, runs action 7
- [MODIFY] `GameFeed.java`, `Link.java` (action 7 parsing)
- [MODIFY] `ui.c` / `ui.h`: container mode (parse, draw, touch handling, 1× icon draw)
- [MODIFY] `main.c`: hook container touch handling into the loop

## F8. Long menus

- MENU `total`, `first` and `count` become u16 in protocol 4 (protocol 3 consoles still get the 96-item cap).
- 3DS cap raised from 96 to 400 items (about 40 KB more RAM, fine on both models).
- [MODIFY] `MenuFeed.java` (`MAX_ITEMS` per protocol), `ui.c` / `ui.h` (`UI_MENU_MAX_ITEMS`, parser)

## F9. Notification LED

- Damage: 2 quick flashes in the damage type's colour. Status effects: a slow, dim breathing cycle through
  the colours of the active effects (Minecraft's own effect colours). With no effects it is off.

  | Damage | LED colour |
  |---|---|
  | Mob / player / generic | red |
  | Fire, lava, hot floor, explosion | orange |
  | Drowning | blue |
  | Freezing | cyan |
  | Poison | green |
  | Wither | purple-grey |
  | Starving | yellow |
  | Fall, void, other | white |

- STATE gains (at the end, so older apps ignore it): hurt counter, hurt colour, up to 8 effect colours.
- 3DS: `ptm:sysm` SetInfoLedPattern. The previous LED state is restored on exit, HOME and sleep.
  `ptm:sysm` is added to `cia.rsf`. If the service is not available (it may not be under every
  Homebrew Launcher setup), the feature silently does nothing.
- Risk: not verifiable without hardware (the render test covers only the pattern maths).
- [NEW] `3ds/source/led.c`, `led.h`
- [MODIFY] `GameFeed.java` (hurt and effect tracking), `ui.c` (STATE parse), `main.c`, `3ds/cia.rsf`, `3ds/Makefile` if needed

## F10. Quick commands

- Set in the mod menu (label + command, at most 8). They are sent in SETTINGS.
- If any exist, the bottom row gets a "Cmds" button that opens a list. A tap runs one through the
  existing chat action (6), so no new action is needed. With no commands set, nothing changes on screen.
- [MODIFY] `ui.c` / `ui.h` (button + list overlay), `Settings.java`

## F11. Help with connecting

- Shown only after 20 s on "Waiting for Minecraft" with no game heard. Before that, the screen is unchanged.
- The help shows this 3DS's address and the exact line for `threedspad.properties`, plus an
  **"Enter PC address"** button: the 3DS keyboard → saved to `sdmc:/3ds/controlcraft3ds/pc.txt` →
  the 3DS sends a new `3DSF` packet to that address every second.
- The mod also listens on UDP **8890** for `3DSF` and, on receiving one, treats the sender as the 3DS (as if
  `ip=` were set). This makes it work on routers that block broadcasts without editing files on the PC.
- [MODIFY] `Link.java` (second socket on 8890), `ui.c` (help panel), `main.c` (keyboard, `3DSF` sender, `pc.txt`)

## Protocol 4 (PROTOCOL.md)

- PC → 3DS: type 10 SETTINGS, 11 CONTAINER, 12 WAYPOINTS; STATE extension (LED); MENU u16 counters.
- 3DS → PC: action 7 (container), `3DSF` find packet to port 8890.
- Hello version byte = 4. Each side sends new data only to a peer that announced version 4.

## Tests

- `3ds/tools/render_test.c`: renders new screens (each screen layout, left-handed, container 1×/double chest,
  waypoints, coordinates, connect help, Cmds list) and fuzzes the new parsers.
- `mod/src/gametest/.../PadLinkTest.java` + `FakePad.java`: SETTINGS delivery, chest open → CONTAINER packet,
  each container gesture moves the right items, 120-item menu, `3DSF` pairing, Xaero absent = no packets.
- Not testable here: LED, brightness and backlight per screen on real hardware, Xaero integration.

## Docs

- [MODIFY] `README.md` (features, controls table for containers, settings), `PROTOCOL.md`
- Version bumps: `fabric.mod.json`/gradle 1.4.0, `UI_APP_VERSION` + `tools/make_cia.sh` 1.4.0

## Order of work

1. Protocol 4 groundwork + SETTINGS + mod settings screen (F1)
2. F2, F3, F4, F6 (3DS-side display features)
3. F7 containers
4. F8 long menus, F10 quick commands, F11 connect help
5. F9 LED, F5 Xaero
6. Tests, docs, version bump; commit and push to `claude/wonderful-ride-nearkb`, open a draft PR
