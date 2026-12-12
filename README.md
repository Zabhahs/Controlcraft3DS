# Controlcraft3DS

Play Minecraft: Java Edition with a New Nintendo 3DS as a wireless controller
and second screen. The 3DS talks over Wi-Fi straight to a small Fabric mod,
which hands its input to [Controlify](https://modrinth.com/mod/controlify) as a
real controller. No drivers, nothing installed system-wide on the PC.

- **Controller:** circle pad, C-stick, every button, with Nintendo button prompts in game.
- **Top screen:** live map of the chunks around you, with you and other players on it (an edge arrow and distance when they are off the map). Push the 3D slider up and the terrain gets real depth.
- **Bottom screen:** your inventory. Tap to move, select and drop items.
- **Menus:** whenever a Minecraft menu is open (title screen, world and server lists, options, pause menu, menus from other mods) it appears on the 3DS as touch buttons, with an overview on the top screen that floats in 3D. The title screen shows your resource pack's Minecraft logo and the splash text in 3D instead. Text boxes (server address, world name) open the 3DS keyboard.
- **Matches your resource pack:** font, buttons, slots, tooltips, hearts and item icons come from the packs you have loaded, and are kept on the SD card so each pack is only transferred once.
- **Chests and other containers by touch:** scaled to fill the bottom screen. Tap a stack to move it across, drag it to a slot, drag it onto "Throw" to throw it; "Take all", "Store all" and "Store same" for chests, shulker boxes, hoppers and dispensers.
- **Controller crafting:** at a crafting table the top screen lists what you can craft; pick with the circle pad or D-pad, A crafts, X crafts as many as you can, and the magnifier on the bottom screen searches with the 3DS keyboard.
- **Status light:** the 3DS notification LED flashes in the colour of the damage you take (fire orange, drowning blue, fall yellow...) and glows in the colours of your status effects.
- **Waypoints** from [Xaero's Minimap](https://modrinth.com/mod/xaeros-minimap) (optional) appear on the 3DS map; with the map on the bottom screen, press and hold a spot to make one there.
- **Battery saver:** one tap turns both screens off and leaves a pure controller. The screens also dim after 30 s and turn off after 60 s without a touch; a tap wakes them.
- **Your choice of layout** in the mod's settings (Mod Menu, or Controlify's settings): what each screen shows (map, inventory or off), a left-handed layout, coordinates on the map, the LED, the screen timers and up to 8 quick commands behind the Chat button.

> Not tested on real hardware yet at the time of the first release: the PC side
> is verified end to end against a simulated 3DS, and the 3DS screens are
> verified by rendering them on a PC. Please open an issue with what you see.

## What you need

| | |
| --- | --- |
| Handheld | New Nintendo 3DS / 3DS XL / 2DS XL with custom firmware (Luma3DS) and the Homebrew Launcher. An old 3DS works without C-stick, ZL and ZR. |
| Game | Minecraft: Java Edition **26.3 or 26.4** with [Fabric Loader](https://fabricmc.net/use/) 0.19 or newer (the same mod jar works on both) |
| Required mods | **[Controlify](https://modrinth.com/mod/controlify) 4.1.x** for your Minecraft version (and its own requirement, YetAnotherConfigLib) and **[Fabric API](https://modrinth.com/mod/fabric-api)** |
| Optional mods | [Mod Menu](https://modrinth.com/mod/modmenu) (a settings button for this mod), [Xaero's Minimap](https://modrinth.com/mod/xaeros-minimap) (waypoints, and the 3DS map in its look, zoom, rotation and radar) and [Zoomify](https://modrinth.com/mod/zoomify) (zoom on d-pad left; part of [Fabulously Optimized](https://modrinth.com/modpack/fabulously-optimized)) |
| Network | PC and 3DS on the same Wi-Fi network |

## Install

Download the files from the [latest release](../../releases/latest).

**PC**

1. Install Fabric Loader, Fabric API and Controlify 4.1 for your Minecraft version (26.3 or 26.4) if you have not already. Controlcraft3DS 1.4.0 and older need Controlify 3.5 on 26.3; this version needs Controlify 4.1.
2. Put `controlcraft3ds-1.4.0.jar` in your `.minecraft/mods` folder.

**3DS** (either way)

- Homebrew Launcher: copy `Controlcraft3DS.3dsx` to `sdmc:/3ds/Controlcraft3DS/` on the SD card.
- HOME Menu icon with a 3D banner: install `Controlcraft3DS.cia` with FBI, or scan this code with FBI's "Remote Install > Scan QR Code":

  ![QR code for the latest CIA](qr-latest.png)

  The code always installs the newest release (`https://github.com/Zabhahs/Controlcraft3DS/releases/latest/download/Controlcraft3DS.cia`). The app shows its version at the bottom of the "Waiting for Minecraft" screen, so you can tell which one is installed.

  The Homebrew Launcher build is the safer first choice: the HOME Menu banner has not been seen on a real console yet. If the HOME Menu ever misbehaves after installing, delete the title in FBI (Titles > Controlcraft > Delete).

## Play

1. Connect the 3DS and the PC to the same Wi-Fi network.
2. Start Minecraft.
3. Start Controlcraft3DS on the 3DS. **That is all: they find each other and connect by themselves**, and Controlify shows "New Nintendo 3DS" as connected. The title screen appears on the 3DS, so you can pick a world or server from there.
4. Hold START + SELECT on the 3DS to quit.

If they do not find each other (some routers block broadcasts between devices),
the 3DS offers help after 20 s: tap it and type the PC's address (shown by
`ipconfig` on Windows); the 3DS remembers it. Or type the address shown on the
3DS into the mod's settings ("Connection") or into
`.minecraft/config/threedspad.properties` as `ip=192.168.x.x` and restart the game. (The `pair` line in that file is the
game's pairing shapes; delete it to get new ones.) The first time, Windows may ask
whether Java may use the network: allow it for private networks.

## Controls

These are the defaults. The face buttons sit where they do on a PlayStation 4 controller (B is Cross, A is Circle, Y is Square, X is Triangle), except that A sprints. Change them in Controlify's settings like any controller.

| 3DS | Minecraft |
| --- | --- |
| Circle pad / C-stick | Move / look |
| B (bottom) | Jump (confirm in menus) |
| A (right) | Sprint while held (back in menus) |
| X (top) | Inventory |
| Y (left) | Drop one item; hold to keep dropping, faster the longer you hold |
| R / L | Attack-destroy / use item-place block |
| ZR / ZL | Next / previous hotbar slot |
| D-pad down | Sneak (press once to sneak, again to stand up) |
| D-pad right / up | Pick block / radial menu |
| D-pad left | With [Zoomify](https://modrinth.com/mod/zoomify) installed, zoom: press once to zoom in, again to zoom out. Opening a menu, leaving the world or the 3DS disconnecting zooms back out. Without Zoomify: nothing by default (free to bind) |
| START | Pause |
| SELECT | Player list: press once to show it, again to hide it (opening a menu hides it) |
| Touch "Perspective", "Swap hands" | Change perspective / swap hands (they stand in for stick clicks) |
| Touch "Chat" | Opens the 3DS keyboard; OK sends the line as chat (start it with / for a command). With quick commands set, it opens a list: "Chat..." or one tap per command |
| Drag an item to another slot | Moves it there (swaps if the slot is taken) |
| Touch "Drop" | Drops one of the selected item; hold to keep dropping, faster the longer you hold |
| Drag an item to "Drop" | Drops the whole stack |
| Touch a slot, then another | Swap those two slots |
| Touch the same hotbar slot twice | Hold that slot |
| Touch "Battery saver" | Screens off, controller only. Touch the screen to come back. |
| In menus: tap a button | Presses it |
| In menus: tap a world or server | Selects it; tap it again to join |
| In menus: drag | Scrolls; on a slider, moves it |
| In menus: tap a text box | Opens the 3DS keyboard |
| Chest / furnace / other container: tap a stack | Moves it to the other side (like shift-click) |
| Container: drag a stack to a slot | Moves it there (swaps if the slot is taken) |
| Container: drag a stack onto "Throw" | Throws the whole stack |
| Crafting table: circle pad / D-pad | Picks a recipe on the top screen (these buttons, A, B and X stay with the 3DS while the table is open) |
| Crafting table: A / X | Crafts the picked recipe once / as many times as you can |
| Crafting table: B | Clears the search; with no search, closes the table |
| Crafting table: tap the magnifier | Search the recipes by name with the 3DS keyboard |
| Chest: "Take all" / "Store all" / "Store same" | Empties the chest into your inventory / puts your main inventory (not the hotbar) in / puts in only items the chest already holds |
| Map on the bottom screen: press and hold a spot | Makes a Xaero's Minimap waypoint there (name it on the keyboard) |
| Any touch while the screens are dimmed or off | Wakes them (a touch on dark screens does nothing else) |

Sneak is a toggle and sprint is held: D-pad down is bound to Controlify's "Toggle Sneak" and A to "Sprint". Controlify 4 has no separate toggle switches any more; to hold-to-sneak instead, bind "Sneak" in Controlify's controls and unbind "Toggle Sneak" (the mod's "Use Controlify's toggle settings" option no longer changes anything).

## Settings

Open them from Mod Menu (Mods > Controlcraft3DS > configure), or edit
`.minecraft/config/threedspad.properties`. Changes reach the 3DS as soon as you save.

| Setting | Default | What it does |
| --- | --- | --- |
| Top screen | Map | Map, Inventory (look only) or Off (backlight off) while in a world |
| Bottom screen | Inventory | Inventory (touch controls), Map (press and hold makes a waypoint) or Off (a touch lights it for 10 s) |
| Left-handed layout | Off | The touch buttons and the inventory swap sides |
| Coordinates | On | X / Y / Z and N / E / S / W on the map |
| Waypoints | On | Xaero's Minimap waypoints on the map, and making them from the 3DS |
| Dim after / Turn off after | 30 s / 60 s | Time without touching the touch screen (0 = never). A menu, chest or hit counts as use |
| Notification light | Hurt + effects | Off; flash in the damage type's colour when hurt; or that plus the colours of your status effects |
| Quick commands | none | Up to 8, each `Label \| text` or just `text`; a text starting with `/` is a command |
| 3DS address | empty | Only for networks that block discovery (applies after a restart) |
| D-pad left zooms (Zoomify) | On | With Zoomify installed, d-pad left toggles its zoom while playing (menus still get d-pad left). Off: d-pad left does what Controlify binds to it |

The Connection page also shows this PC's address, to type on the 3DS when it
offers "Enter PC address" (after 20 s without finding a game).

## Things to know

- The map shows what your game has loaded, so it reaches as far as your render
  distance, and other players appear only while the server is sending them to
  your game anyway. Nothing is revealed that your client does not already have.
- In the Nether the map shows the cave floor around your height rather than the bedrock roof.
- Item icons are built from texture files. Full blocks are drawn as cubes; a few
  specially rendered items (banners, heads, shields, beds...) get a plain stand-in.
- **More than one game on the network:** every game has its own three coloured shapes (red, green, blue or yellow circles, squares and triangles). If the 3DS finds several games it lists their shapes, and each of those games shows its own on screen: tap the row that matches. The 3DS remembers your choice and goes straight to that game next time; hold L + R while it is searching to choose again. A second 3DS only sees games that do not have a 3DS yet. With a single game nothing is asked.
- While a container is open the bottom screen shows it instead of the inventory, scaled up to fill the screen. At a crafting table the top screen shows the recipes you can craft, whatever it is set to.
- Menus of up to 400 entries are mirrored (96 with a 3DS app older than 1.4.0).
- The settings take effect on the 3DS as soon as you save them; there is nothing to set on the 3DS itself.
- The 3DS keeps up to 8 resource-pack sets in `sdmc:/3ds/controlcraft3ds/packs/` and replaces the least recently used one by itself.
- For the longest battery life: lower the 3DS brightness, keep the 3D slider down, and use battery saver when you do not need the screens. The app never enables the New 3DS's faster CPU mode.

## Other games

`pc/3dspad.ps1` is a fallback that maps the 3DS to keyboard and mouse for any
Windows game (run `Start-3DSPad.bat`). It needs no mod, and gives no map or inventory.

## Building from source

**Mod** (Java 25 JDK; Gradle downloads itself). The mod compiles against
Controlify, YACL and Mod Menu, which are not redistributed here:
`sh libs/fetch.sh` downloads them into `mod/libs/` and checks their hashes.
Xaero's Minimap is only reached by reflection at run time and is not needed
to build.

    cd mod
    sh libs/fetch.sh
    gradlew build              # against Minecraft 26.3 (the default)
    gradlew build -Pmc=26.4    # against Minecraft 26.4

`mod/versions/<mc>.properties` holds what differs per Minecraft version
(Minecraft, Fabric API, Controlify, YACL, Mod Menu). The code is written so
that both builds produce the same class files: the few places where 26.3 and
26.4 differ in source go through `McCompat.java`. So the jar,
`mod/build/libs/controlcraft3ds-1.4.0.jar`, is one for both versions, and the
release workflow builds and game-tests it on each and checks the jars have the same content (the manifest's informational
`Fabric-Minecraft-Version` line aside). `gradlew runClientGameTest` (add `-Pmc=26.4` for 26.4) launches the game with a simulated 3DS and checks
the whole PC side: link, Controlify controller, glyphs, bindings, map,
inventory, icons, touch actions, menus, text entry, joining a world, the skin,
settings, the status light, a chest by touch, controller crafting at a crafting table, a 150-entry menu, the find packet and the d-pad zoom toggle
(against a stand-in key, as Zoomify is not loaded in the test).

**3DS app** (devkitPro with devkitARM, libctru and 3dstools):

    cd 3ds
    make

`sh tools/run_render_test.sh` renders every 3DS screen on the PC and fuzzes the
packet parsers and the SD cache. `sh tools/make_cia.sh` builds the installable
`.cia` (needs `makerom` on the PATH). It packs the checked-in
`banner/banner.bnr` as is. The banner's source model is generated by
`banner/make_banner_model.py`, but turning it into `banner.bnr` (pycgfx for
the model, bannertool for the container and audio) was done by hand and is
not scripted, so rerunning the model script does not change the banner in
the `.cia`. `MAKEROM=/path/to/makerom` points the script at a makerom that is
not on the PATH.

Where devkitPro's package server cannot be reached (it blocks some networks),
the `devkitpro/devkitarm` Docker image has the same toolchain under
`/opt/devkitpro`.

**Releases** are published by `.github/workflows/release.yml`: when `main`
holds a version (`UI_APP_VERSION` in `3ds/source/ui.h`, equal to `version` in
`mod/gradle.properties`) that has no release yet, it builds the `.3dsx`, the
`.cia` and the mod jar and publishes them as the latest release, with that
version's `CHANGELOG.md` section as the notes. So a release is: bump both
versions, add the changelog section, merge.

`PROTOCOL.md` documents the UDP protocol between the two halves.

### Controlify versions

Only `ControlifyBridge.java` touches Controlify's internals (Controlify 4.1:
`ControllerImpl`, `impl.driver.Driver`, the public
`ControllerManager.addController`); the button glyphs, default bindings,
controller icon and the controller's made-up HID
(`assets/controlify/controller/controller_identification.json5`, so a
resource reload keeps the 3DS) are plain resource files. The mod accepts
Controlify 4.1.x only, as its internals can change between minor versions.

## Licence

MIT. Not affiliated with Mojang, Microsoft or Nintendo. No game assets are
included: everything the 3DS shows is read from your own game at run time.
