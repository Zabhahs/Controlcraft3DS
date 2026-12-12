# Changelog

## 1.5.0 (mod and 3DS app)

### Minecraft 26.4
- **Minecraft 26.4 support**, and 26.3 still works: one mod jar for both
  (`minecraft` `>=26.3 <26.5`). The release workflow compiles and game-tests the
  mod on each version and checks that the jars have the same content.
- **Needs Controlify 4.1** (`>=4.1.0 <4.2.0`) for your Minecraft version, in place
  of Controlify 3.5: there is no Controlify 3.5 for 26.4. The 3DS is added
  through Controlify 4's public `ControllerManager.addController`, so the mixin
  into Controlify is gone. It gets its own made-up HID in Controlify's
  controller list, so Controlify's re-identification on every resource reload
  no longer drops it.
- The default binds, glyph map and glyph font moved to Controlify 4's formats
  (`controller/default_bind`, `controller/font_mapping`, glyphs from U+E000).
  D-pad down is bound to "Toggle Sneak" and A to
  "Sprint"; "Drop stack" and "Toggle sprint" are unbound so they do not clash.
- Controlify 4 has no toggle-sneak / toggle-sprint switches, so the "Use
  Controlify's toggle settings" option is gone; rebind "Sneak" / "Toggle
  Sneak" in Controlify instead.

### Build
- `mod/versions/<mc>.properties` holds the per-version Minecraft, Fabric API,
  Controlify, YACL and Mod Menu versions; `gradlew build -Pmc=26.4` builds against
  26.4 (26.3 is the default). `sh mod/libs/fetch.sh` downloads and checks the
  compile-time mods. `McCompat.java` covers the 26.3/26.4 differences
  (`AbstractWidget.visible`, `KeyEvent`, Fabric API's HUD and screen-extract
  listeners, and 26.4 ignoring clicks unless the last input was the mouse: a
  3DS tap now counts as mouse input, so menu taps keep working after the
  controller was used; and 26.4's SDL mouse-button numbering, so tapping the
  selected world or server opens it).
- The game test checks the 3DS's controller type and default binds and that it
  survives a resource reload.

### New
- **Zoom on d-pad left** with [Zoomify](https://modrinth.com/mod/zoomify)
  (optional; it is the zoom mod in Fabulously Optimized): press once to zoom
  in, again to zoom out, while playing. Works whether Zoomify's zoom key is set
  to hold or toggle. A menu opening, leaving the world or the 3DS
  disconnecting zooms back out. "D-pad left zooms (Zoomify)" in the settings
  (Connection) turns it off.
- **The 3DS map follows Xaero's Minimap** (optional; needs both halves, protocol 5).
  The chunks Xaero has drawn arrive in Xaero's own colours, read from its map
  tiles, so its block colours, biome blending, terrain depth, terrain slopes,
  lighting (with the time of day), cave mode and the rest of its look settings
  show on the 3DS as on the PC. The map zooms with Xaero's zoom (including
  cave zoom and the enlarged map; never further out than the 3DS map's own
  2 px per block), turns with the player when Xaero is not north-locked, and
  shows Xaero's radar: the mobs, players and items it shows, in its colours.
  Waypoints follow its minimap rules (current or all sets, deathpoints,
  maximum distance, "waypoints on minimap"). Changes in Xaero's settings reach
  the 3DS within a second or two, without a restart. With Xaero absent, its
  minimap hidden, its World Map drawing the minimap, or an older 3DS app, the
  map looks as before.
- **Controller crafting**: at a crafting table the top screen lists what you
  can craft right now (from your recipe book, with what you carry and what is
  in the grid). Circle pad or D-pad picks, A crafts one, X crafts as many as
  you can, B clears the search or, with none, closes the table. The
  magnifier on the bottom screen opens the 3DS keyboard to search by name.
  Crafting goes through the vanilla recipe book (place recipe, then take the
  result), so it works on servers. While the list is shown those buttons
  drive it instead of Minecraft.

### Changed
- **Containers fill the bottom screen**: chests, large chests, crafting
  tables, furnaces and the rest are scaled up to the largest size that fits
  (slot size worked out from the container: 28 px at a crafting table, 26 at
  a chest, 20 at a large chest, was 18), the empty band above the inventory
  is squeezed, and the column beside the panel takes the rest of the width.
- Throwing a stack from a container is now a drag onto the **Throw** box in
  that column (the panel no longer leaves room around it to drag into).
- The crafting grid, the result and the inventory work by touch like any
  other container (tap = shift-click, drag = move), with an arrow between the
  grid and the result.
- **Buttons moved**: pick block is on d-pad right (was d-pad left) and SELECT
  toggles the player list: press once to show it, again to hide it (it was a
  hold on d-pad right). D-pad left is the Zoomify zoom, or free to bind
  without Zoomify. Controlify keeps bindings you have already saved: reset
  the 3DS's controls to their defaults in Controlify to get the new layout.

### Protocol
- Controller crafting (older peers ignore these):
  container flag bit2 (crafting table), RECIPES (type 16), container op 7
  (close), actions 9 (recipe search) and 10 (craft). See `PROTOCOL.md`.

### Not yet seen on real hardware
The Xaero map was built against Xaero's Minimap 26.6.3 (from its classes) and
checked in a host render test of the 3DS drawing code; it has not been run
with Xaero installed or on a 3DS. A turned or zoomed map has no 3D depth.

## 1.4.0 (mod and 3DS app)

Both halves speak protocol 4; a 1.4.0 mod still works with a 1.3.x app and the
other way round (the new features need both).

### New
- **Settings screen** (Mod Menu, optional): what each 3DS screen shows (map,
  inventory or off), left-handed layout, coordinates, waypoints, the
  notification light, the dim / off timers, quick commands and the connection
  options. Saved settings reach the 3DS at once.
- **Chests and other containers by touch**: the open container appears on the
  bottom screen at 1:1 scale. Tap to quick-move, drag to a slot, drag off the
  panel to throw; "Take all", "Store all" and "Store same" for chests, shulker
  boxes, hoppers and dispensers.
- **Notification light**: flashes in the colour of the damage you take (fire,
  drowning, fall, freezing, lightning, explosion, magic, wither, starving,
  cactus, dragon's breath; red for the rest), then cycles through the colours
  of your status effects. Off when the 3DS sleeps or exits.
- **Xaero's Minimap waypoints** (optional): the 32 nearest are drawn on the 3DS
  map with their initials; with the map on the bottom screen, press and hold
  a spot and name it to make one.
- **Quick commands**: up to 8 chat lines or commands behind the Chat button.
- **Screen timers**: the screens dim after 30 s and turn off after 60 s
  without a touch; a touch wakes them without doing anything else. Brightness
  goes back to what you set.
- **Coordinates and compass letters** on the map (can be turned off).
- **Long menus**: up to 400 entries are mirrored (was 96).
- **Connection help**: only after 20 s without a game, the 3DS lists what to
  check and lets you type the PC's address (shown in the mod's settings); it
  then asks that PC directly (UDP port 8890), for networks that block discovery.

### Battery
- While both screens are dark the PC stops sending map, inventory and waypoint
  data; the map carries on from where it stopped when they light up.
- A screen set to Off, or a screen that does not show what changed, is not redrawn.
- The 3DS asks a saved PC address once a second at first, then every 10 s.

### Fixed
- **HOME button freeze**: pressing HOME could hang the console until a long
  press of POWER. The app held a `gsp::Lcd` session (backlights, brightness)
  for its whole run; the HOME Menu needs one of that service's few session
  slots, so each side waited for the other. The app now opens `gsp::Lcd`, and
  `ptm:sysm` for the notification light, only for each switch, never waits for
  a free slot, and retries a switch that could not be made.
- **Dark HOME Menu**: when the app had turned the screens off or dimmed them
  (waiting screen left alone, battery saver, screen timers, a screen set to
  Off), HOME, POWER and exit now light them at your brightness first.
- **Black screens after coming back** from the HOME Menu or sleep: that now
  counts as use, so the waiting screen and the screen timers start over.
- **Backlight control lost for the whole run** if the service was busy at
  launch: it is asked for again every few seconds.
- **CIA title version**: makerom drops the middle number, so 1.3.2 went out
  stamped 1.0.2 and 1.4.0 would have looked older than it. The CIA script now
  writes the version itself and takes it from the version the app shows.

### Changed
- The config file options (`ip`, `pair`, `toggles`) are in the settings screen too.
- The mod needs UDP port 8890 as well as 8889 for the find-by-address path.
- **D-pad right shows the player list** (hold) instead of opening the PC chat
  screen; chat is typed on the 3DS with the Chat button. Controllers Controlify
  already knows keep their saved binds until reset in Controlify's settings.

### Build
- `cia.rsf` has one `SystemControlInfo` block (it had two).
- The banner is packed as checked in; README and `make_cia.sh` now say how it
  was made, and `bannertool` is no longer listed as needed for the CIA.
- `make_banner_model.py` writes glTF bounds that match the stored data; the
  experimental sway banner is marked as not for the CIA.

### Not yet seen on real hardware
The HOME button fix, the notification light, the dimming and the backlight
switching were checked in the 3DS render test and by building the app only; the Xaero integration was built against Xaero's
Minimap 26.6.3 but not run with it installed.
