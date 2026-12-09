# Changelog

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

### Changed
- The config file options (`ip`, `pair`, `toggles`) are in the settings screen too.
- The mod needs UDP port 8890 as well as 8889 for the find-by-address path.

### Not yet seen on real hardware
The notification light, the dimming and the backlight switching were checked
in the 3DS render test only; the Xaero integration was built against Xaero's
Minimap 26.6.3 but not run with it installed.
