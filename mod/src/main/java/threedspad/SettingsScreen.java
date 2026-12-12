package threedspad;

import java.util.ArrayList;

import dev.isxander.yacl3.api.ConfigCategory;
import dev.isxander.yacl3.api.LabelOption;
import dev.isxander.yacl3.api.ListOption;
import dev.isxander.yacl3.api.Option;
import dev.isxander.yacl3.api.OptionDescription;
import dev.isxander.yacl3.api.OptionGroup;
import dev.isxander.yacl3.api.YetAnotherConfigLib;
import dev.isxander.yacl3.api.controller.EnumControllerBuilder;
import dev.isxander.yacl3.api.controller.IntegerSliderControllerBuilder;
import dev.isxander.yacl3.api.controller.StringControllerBuilder;
import dev.isxander.yacl3.api.controller.TickBoxControllerBuilder;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.Component;

/** The settings screen (opened from Mod Menu), built with YACL, which Controlify already requires. */
public final class SettingsScreen {
	private SettingsScreen() {
	}

	public static Screen create(Screen parent) {
		Settings s = Settings.get();
		Settings d = Settings.defaults();

		ConfigCategory screens = ConfigCategory.createBuilder()
				.name(Component.literal("3DS screens"))
				.option(Option.<Settings.Screen>createBuilder()
						.name(Component.literal("Top screen"))
						.description(OptionDescription.of(Component.literal("What the 3DS's top screen shows while you are in a world. "
								+ "Off keeps its backlight off to save battery.")))
						.binding(d.top, () -> s.top, v -> s.top = v)
						.controller(o -> EnumControllerBuilder.create(o).enumClass(Settings.Screen.class).formatValue(SettingsScreen::screenName))
						.build())
				.option(Option.<Settings.Screen>createBuilder()
						.name(Component.literal("Bottom screen"))
						.description(OptionDescription.of(Component.literal("What the touch screen shows. With the map there, hold the "
								+ "stylus still on it to make a waypoint (needs Xaero's Minimap). Off: dark until touched; menus and "
								+ "chests still appear there.")))
						.binding(d.bottom, () -> s.bottom, v -> s.bottom = v)
						.controller(o -> EnumControllerBuilder.create(o).enumClass(Settings.Screen.class).formatValue(SettingsScreen::screenName))
						.build())
				.option(bool("Left-handed layout", "Mirrors the touch screen's buttons and armour slots.", d.leftHanded,
						() -> s.leftHanded, v -> s.leftHanded = v))
				.option(bool("Coordinates on the map", "X / Y / Z and the compass letters.", d.coordinates,
						() -> s.coordinates, v -> s.coordinates = v))
				.option(bool("Waypoints on the map", "Shows the current set of Xaero's Minimap waypoints (if installed).", d.waypoints,
						() -> s.waypoints, v -> s.waypoints = v))
				.group(OptionGroup.createBuilder()
						.name(Component.literal("Battery"))
						.description(OptionDescription.of(Component.literal("Times without touching the touch screen. A menu, a chest "
								+ "or getting hurt lights the screens again; so does a touch.")))
						.option(seconds("Dim after", d.dimSeconds, () -> s.dimSeconds, v -> s.dimSeconds = v))
						.option(seconds("Screens off after", d.offSeconds, () -> s.offSeconds, v -> s.offSeconds = v))
						.build())
				.option(Option.<Settings.Led>createBuilder()
						.name(Component.literal("Notification light"))
						.description(OptionDescription.of(Component.literal("The 3DS's notification LED flashes in the colour of the "
								+ "damage you take (fire orange, drowning blue, fall yellow...). \"All\" also glows in the colours of "
								+ "your active status effects.")))
						.binding(d.led, () -> s.led, v -> s.led = v)
						.controller(o -> EnumControllerBuilder.create(o).enumClass(Settings.Led.class).formatValue(SettingsScreen::ledName))
						.build())
				.build();

		ConfigCategory commands = ConfigCategory.createBuilder()
				.name(Component.literal("Quick commands"))
				.group(ListOption.<String>createBuilder()
						.name(Component.literal("Quick commands"))
						.description(OptionDescription.of(Component.literal("With any set, the 3DS's Chat button opens a list of them "
								+ "(plus \"Type a message\"). Write \"Label | /command\", or just \"/command\" or a chat line. Up to 8.")))
						.binding(new ArrayList<>(), () -> new ArrayList<>(s.commands), v -> s.commands = new ArrayList<>(v))
						.controller(StringControllerBuilder::create)
						.initial("Day | /time set day")
						.maximumNumberOfEntries(Settings.MAX_COMMANDS)
						.insertEntriesAtEnd(true)
						.build())
				.build();

		java.net.InetAddress caller = ThreeDSPadClient.link() == null ? null : ThreeDSPadClient.link().foundAddress();
		ConfigCategory connection = ConfigCategory.createBuilder()
				.name(Component.literal("Connection"))
				// What to type on the 3DS ("Enter PC address" on its waiting screen) when discovery is blocked.
				.option(LabelOption.create(Component.literal("This PC's address: " + lanAddresses())))
				.option(LabelOption.create(Component.literal(caller == null ? "No 3DS is calling this PC by its address"
						: "A 3DS at " + caller.getHostAddress() + " is calling this PC by its address")))
				.option(Option.<String>createBuilder()
						.name(Component.literal("3DS address"))
						.description(OptionDescription.of(Component.literal("Leave empty: the 3DS is found automatically. On networks "
								+ "that block that, enter the address the 3DS shows (applies after a restart), or type this PC's "
								+ "address on the 3DS instead.")))
						.binding("", () -> s.ip, v -> s.ip = v.trim())
						.controller(StringControllerBuilder::create)
						.build())
				.option(bool("Use Controlify's toggle settings", "Off: sneak and sprint are toggles on the 3DS whatever Controlify "
						+ "says (applies after a restart).", false, () -> s.controlifyToggles, v -> s.controlifyToggles = v))
				.option(bool("D-pad left zooms (Zoomify)", "With Zoomify installed (it comes with Fabulously Optimized), "
						+ "d-pad left zooms in while playing and a second press zooms out; pick block then has no 3DS button "
						+ "unless you bind one in Controlify. Off, or without Zoomify: d-pad left does whatever Controlify "
						+ "binds to it.", d.zoomDpad, () -> s.zoomDpad, v -> s.zoomDpad = v))
				.build();

		return YetAnotherConfigLib.createBuilder()
				.title(Component.literal("Controlcraft3DS"))
				.category(screens)
				.category(commands)
				.category(connection)
				.save(s::save)
				.build()
				.generateScreen(parent);
	}

	/** The PC's IPv4 addresses on its local networks (the ones a 3DS on the same Wi-Fi can reach). */
	static String lanAddresses() {
		java.util.List<String> found = new ArrayList<>();
		try {
			for (java.net.NetworkInterface nif : java.util.Collections.list(java.net.NetworkInterface.getNetworkInterfaces())) {
				if (!nif.isUp() || nif.isLoopback() || nif.isVirtual()) continue;
				for (java.net.InetAddress a : java.util.Collections.list(nif.getInetAddresses())) {
					if (a instanceof java.net.Inet4Address && a.isSiteLocalAddress()) found.add(a.getHostAddress());
				}
			}
		} catch (java.net.SocketException | RuntimeException e) {
			return "unknown";
		}
		return found.isEmpty() ? "none found (not on a local network?)" : String.join(", ", found);
	}

	private static Option<Boolean> bool(String name, String description, boolean def, java.util.function.Supplier<Boolean> get,
			java.util.function.Consumer<Boolean> set) {
		return Option.<Boolean>createBuilder()
				.name(Component.literal(name))
				.description(OptionDescription.of(Component.literal(description)))
				.binding(def, get, set)
				.controller(TickBoxControllerBuilder::create)
				.build();
	}

	private static Option<Integer> seconds(String name, int def, java.util.function.Supplier<Integer> get,
			java.util.function.Consumer<Integer> set) {
		return Option.<Integer>createBuilder()
				.name(Component.literal(name))
				.binding(def, get, set)
				.controller(o -> IntegerSliderControllerBuilder.create(o).range(0, Settings.MAX_SECONDS).step(5)
						.formatValue(v -> Component.literal(v == 0 ? "Never" : v + " s")))
				.build();
	}

	private static Component screenName(Settings.Screen v) {
		return Component.literal(switch (v) {
			case MAP -> "Map";
			case INVENTORY -> "Inventory";
			case OFF -> "Off";
		});
	}

	private static Component ledName(Settings.Led v) {
		return Component.literal(switch (v) {
			case OFF -> "Off";
			case DAMAGE -> "Damage";
			case ALL -> "Damage + effects";
		});
	}
}
