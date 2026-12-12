# Changelog

## Unreleased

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
  Same layout as before: D-pad down is bound to "Toggle Sneak" and A to
  "Sprint"; "Drop stack" and "Toggle sprint" are unbound so they do not clash.
- Controlify 4 has no toggle-sneak / toggle-sprint switches, so the "Use
  Controlify's toggle settings" option has no effect any more; rebind "Sneak" /
  "Toggle Sneak" in Controlify instead.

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
