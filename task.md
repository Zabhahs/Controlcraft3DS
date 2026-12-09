# Task checklist (implementation_plan.md)

- [x] Build setup: JDK 25, Controlify/YACL/Mod Menu jars, baseline mod build (devkitARM unavailable: 3DS side host-checked only)
- [x] Protocol 4 groundwork (hello version, SETTINGS packet both sides)
- [x] F1 Mod settings screen (Settings.java, SettingsScreen.java, ModMenuEntry.java)
- [x] F2 Screen routing (top/bottom content, per-screen backlight)
- [x] F3 Left-handed layout
- [x] F4 Idle dim/off (no-touch timer)
- [x] F6 Coordinates
- [x] F7 Containers (ContainerFeed.java, 3DS container mode, action 7)
- [x] F8 Long menus (u16 counters)
- [x] F10 Quick commands
- [x] F11 Connect help + 3DSF on port 8890
- [x] F9 Notification LED (led.c, STATE extension)
- [x] F5 Xaero waypoints (show + create, action 8)
- [x] Tests: render_test (ASan clean) + gametest (all checks pass)
- [x] Docs + version bump
- [x] Commit, push, update PR
