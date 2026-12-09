# Task checklist (implementation_plan.md)

- [x] Build setup: JDK 25, Controlify/YACL/Mod Menu jars, baseline mod build (devkitARM unavailable: 3DS side host-checked only)
- [/] Protocol 4 groundwork (hello version, SETTINGS packet both sides) — 3DS done, mod pending
- [/] F1 Mod settings screen (Settings.java, SettingsScreen.java, ModMenuEntry.java)
- [/] F2 Screen routing (top/bottom content, per-screen backlight) — 3DS done
- [/] F3 Left-handed layout — 3DS done
- [/] F4 Idle dim/off (no-touch timer) — 3DS done
- [/] F6 Coordinates — 3DS done
- [/] F7 Containers (ContainerFeed.java, 3DS container mode, action 7) — 3DS done
- [/] F8 Long menus (u16 counters) — 3DS done
- [/] F10 Quick commands — 3DS done
- [/] F11 Connect help + 3DSF on port 8890 — 3DS done
- [/] F9 Notification LED (led.c, STATE extension) — 3DS done
- [/] F5 Xaero waypoints (show + create, action 8) — 3DS done
- [/] Tests: render_test (done, ASan clean) + gametest
- [ ] Docs + version bump
- [ ] Commit, push, update PR
