package threedspad.test;

import java.awt.image.BufferedImage;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.function.BooleanSupplier;

import javax.imageio.ImageIO;

import com.mojang.blaze3d.platform.InputConstants;
import dev.isxander.controlify.impl.Controlify;
import dev.isxander.controlify.impl.controller.ControllerImpl;
import net.fabricmc.fabric.api.client.gametest.v1.FabricClientGameTest;
import net.fabricmc.fabric.api.client.gametest.v1.context.ClientGameTestContext;
import net.fabricmc.fabric.api.client.gametest.v1.context.TestSingleplayerContext;
import net.minecraft.client.KeyMapping;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.client.gui.screens.DirectJoinServerScreen;
import net.minecraft.client.gui.screens.PauseScreen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.client.gui.screens.multiplayer.JoinMultiplayerScreen;
import net.minecraft.client.gui.screens.worldselection.SelectWorldScreen;
import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.world.item.Items;
import threedspad.ControlifyBridge;

/**
 * End-to-end check of the PC side with a simulated 3DS: the link, the
 * Controlify controller, glyphs/bindings, the map, inventory and icon feeds,
 * and the touch-screen inventory actions.
 */
public class PadLinkTest implements FabricClientGameTest {
	/** A stand-in for Zoomify's zoom key mapping (the test does not load Zoomify). */
	private static final String ZOOM_KEY = "key.threedspad_test.zoom";

	private final List<String> report = new ArrayList<>();
	private final List<String> failures = new ArrayList<>();
	private ClientGameTestContext context;

	@Override
	public void runTest(ClientGameTestContext context) {
		this.context = context;
		Path out = Path.of("threedspad-test");
		try (FakePad pad = new FakePad()) {
			Files.createDirectories(out);
			menuChecks(pad, out);
			try (TestSingleplayerContext world = context.worldBuilder().setUseConsistentSettings(false).create()) {
			world.getConnection().waitForChunksRender();
			world.getServer().runCommand("gamemode survival @p");
			world.getServer().runCommand("give @p minecraft:stone 5");
			world.getServer().runCommand("give @p minecraft:diamond_pickaxe");
			world.getServer().runCommand("give @p minecraft:grass_block 64");
			world.getServer().runCommand("give @p minecraft:oak_log 12");
			world.getServer().runCommand("give @p minecraft:apple 3");
			world.getServer().runCommand("give @p minecraft:oak_stairs 7");
			world.getServer().runCommand("give @p minecraft:chest 2");

			// --- link + Controlify controller ---
			check("state packets arrive", await(() -> pad.state != null, 100));
			boolean registered = await(() -> controller() != null, 100);
			check("3DS registered as a Controlify controller", registered);
			if (registered) {
				report.add("controller name: " + context.computeOnClient(c -> controller().name()));
				report.add("is current controller: " + context.computeOnClient(c ->
						Controlify.instance().getCurrentController().map(e -> e == controller()).orElse(false)));
				report.add("glyph map loaded for type: " + context.computeOnClient(c ->
						Controlify.instance().inputFontMapper().getMappings(ControlifyBridge.TYPE).namespace()));
				for (String bind : new String[] {"attack", "use", "jump", "sneak", "toggle_sneak", "sprint", "next_slot", "prev_slot", "drop", "inventory",
						"change_perspective", "pick_block", "swap_hands", "open_chat", "show_player_list", "radial_menu", "pause", "gui_press", "gui_back",
						"inv_select", "drop_inventory", "vmouse_lclick"}) {
					report.add("bind " + bind + " -> " + context.computeOnClient(c -> {
						var action = controller().input().getAction(Identifier.fromNamespaceAndPath("controlify", bind));
						return action == null ? "missing" : action.bindings().stream().map(b -> b.input().physicalInputs()).toList().toString();
					}));
				}
				check("glyphs use the 3DS mapping", context.computeOnClient(c -> Controlify.instance()
						.inputFontMapper().getMappings(ControlifyBridge.TYPE).namespace().equals(ControlifyBridge.TYPE)));
				check("3DS identified as its own controller type", context.computeOnClient(c ->
						controller().info().type().id().equals(ControlifyBridge.TYPE)));
				check("3DS default binds: toggle sneak on D-pad down, sprint on A", context.computeOnClient(c ->
						bound("toggle_sneak", "button/dpad_down") && bound("sprint", "button/east") && bound("drop", "button/west")));
				// Controlify re-identifies every controller on a resource reload; the 3DS must survive it.
				ControllerImpl before = context.computeOnClient(c -> controller());
				var reload = context.computeOnClient(c -> c.reloadResourcePacks());
				context.waitFor(c -> reload.isDone() && c.gui.overlay() == null, 1200);
				context.waitTicks(5);
				check("3DS stays registered across a resource reload", controller() == before);
			}

			// --- assets on request ---
			pad.request(1, 0);
			pad.request(1, 1);
			pad.request(2, 0);
			check("font parts delivered", await(() -> pad.fontParts[0] != null && pad.fontParts[1] != null, 60));
			check("palette delivered", await(() -> pad.palette != null && pad.palette.length == 768, 60));
			if (pad.fontParts[0] != null) {
				int set = 0;
				for (byte[] part : pad.fontParts) for (int i = 1; i < part.length; i++) set += Integer.bitCount(part[i] & 0xFF);
				report.add("font pixels set: " + set);
				check("font bitmap is not blank", set > 500);
			}

			// --- map ---
			check("map chunks stream in", await(() -> pad.chunks.size() >= 100, 400));
			byte[] centre = pad.chunks.get(FakePad.key(ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(3) >> 8, ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(7) >> 8));
			if (centre != null) report.add("height byte under the player: " + (centre[256 + 8 * 16 + 8] & 0xFF) + " (player Y " + ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getShort(11) + ")");
			report.add("chunks received: " + pad.chunks.size() + " in " + pad.chunkPackets + " packets");
			ByteBuffer state = ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN);
			check("state says in-world with usable inventory", (state.get(0) & 3) == 3);
			if (pad.palette != null) writeMap(pad, state.getInt(3) >> 8, state.getInt(7) >> 8, out.resolve("map.png"));

			// --- inventory + icons ---
			int stone = BuiltInRegistries.ITEM.getId(Items.STONE);
			check("inventory mirrors the hotbar", await(() -> pad.inventory != null && item(pad, 0) == stone, 100));
			report.add("slot0 item/count: " + item(pad, 0) + "/" + (pad.inventory[2] & 0xFF)
					+ ", slot1 damage byte: " + (pad.inventory[5 + 3] & 0xFF));
			List<Integer> ids = new ArrayList<>();
			for (int slot = 0; slot < 41; slot++) if (item(pad, slot) != 0) ids.add(item(pad, slot));
			for (int id : ids) pad.request(6, id);
			check("icons delivered for every item", await(() -> pad.icons.keySet().containsAll(ids), 100));
			writeIcons(pad, ids, out.resolve("icons.png"));

			// --- touch-screen actions ---
			pad.action(2, 3, 0);
			check("select hotbar slot", await(() -> (pad.state[16] & 0xFF) == 3, 60));
			pad.action(1, 0, 9);
			check("swap moves the stack", await(() -> item(pad, 9) == stone && item(pad, 0) == 0, 60));
			pad.action(1, 9, 0);
			check("swap back", await(() -> item(pad, 0) == stone && item(pad, 9) == 0, 60));
			int apples = BuiltInRegistries.ITEM.getId(Items.APPLE);
			check("apples in slot 4", item(pad, 4) == apples);
			pad.action(3, 4, 0);
			check("drop empties the slot", await(() -> item(pad, 4) == 0, 60));

			// The Drop button: a tap drops one item; holding it keeps dropping, faster and faster.
			int before = pad.inventory[2] & 0xFF;
			pad.action(3, 0, 1);
			check("drop-one takes a single item", await(() -> (pad.inventory[2] & 0xFF) == before - 1, 60));
			context.waitTicks(30);
			check("a tap does not keep dropping", (pad.inventory[2] & 0xFF) == before - 1);
			pad.setInput(0, 0, 0, 0, 0, 16);
			pad.action(3, 0, 1);
			context.waitTicks(7);
			check("holding Drop waits before repeating", item(pad, 0) == stone && (pad.inventory[2] & 0xFF) == before - 2);
			check("holding Drop keeps dropping", await(() -> item(pad, 0) == 0, 60));
			pad.setInput(0, 0, 0, 0, 0, 0);
			report.add("drop rate after 1 s / 3 s / 10 s held: " + threedspad.DropRate.at(20) + " / " + threedspad.DropRate.at(60) + " / " + threedspad.DropRate.at(200));

			// --- controller input reaches the game (needs the game window focused, so reported, not required) ---
			context.waitTicks(10);
			int x0 = ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(3);
			int z0 = ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(7);
			pad.setInput(0, 0, 150, 0, 0, 0);
			context.waitTicks(40);
			pad.setInput(0, 0, 0, 0, 0, 0);
			int x1 = ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(3);
			int z1 = ByteBuffer.wrap(pad.state).order(ByteOrder.LITTLE_ENDIAN).getInt(7);
			double moved = Math.hypot(x1 - x0, z1 - z0) / 16.0;
			report.add(String.format("circle pad forward for 2 s moved the player %.2f blocks", moved));
			report.add("walk_forward seen by Controlify: " + context.computeOnClient(c -> controller().input()
					.getAction(Identifier.fromNamespaceAndPath("controlify", "walk_forward")).continuous().getContinuous()));

			pad.setInput(1 /* A */, 0, 0, 0, 0, 0);
			context.waitTicks(4);
			report.add("A held -> sprint held in Controlify: " + context.computeOnClient(c -> controller().input()
					.getAction(Identifier.fromNamespaceAndPath("controlify", "sprint")).latch().isLatchActive()));
			pad.setInput(0, 0, 0, 0, 0, 0);
			context.waitTicks(10);
			zoomChecks(pad);
			pad.chat("Hello from the 3DS");
			context.waitTicks(20);
			context.takeScreenshot("threedspad-ingame");

			// --- battery saver: screens off on the 3DS, so the PC must go quiet ---
			pad.setInput(0, 0, 0, 0, 0, 4);
			context.waitTicks(10);
			int quietStates = pad.statePackets, quietChunks = pad.chunkPackets;
			context.waitTicks(30);
			check("battery saver stops the data stream", pad.statePackets == quietStates && pad.chunkPackets == quietChunks);
			check("controller stays connected in battery saver", controller() != null);
			pad.chunks.clear();
			pad.setInput(0, 0, 0, 0, 0, 0);
			check("leaving battery saver resends the map", await(() -> pad.chunks.size() >= 50 && pad.statePackets > quietStates, 300));

			protocol4Checks(pad, world);
			}
			worldListChecks(pad);

			// --- disconnect ---
			pad.close();
			check("controller removed when the 3DS goes away", await(() -> controller() == null, 120));
		} catch (IOException e) {
			failures.add("test setup failed: " + e);
		} finally {
			report.add(failures.isEmpty() ? "RESULT: ALL CHECKS PASSED" : "RESULT: " + failures.size() + " FAILED " + failures);
			try {
				Files.createDirectories(out);
				Files.write(out.resolve("report.txt"), report);
			} catch (IOException ignored) {
				// the assertion below still reports the outcome
			}
		}
		if (!failures.isEmpty()) throw new AssertionError("3DSPad checks failed: " + failures);
	}

	/** Menu mirroring from the title screen: buttons, a slider, and typing a server address. */
	private void menuChecks(FakePad pad, Path out) throws IOException {
		check("mod found the 3DS (hello received)", await(() -> pad.helloCount > 0, 400));
		report.add("hello length " + pad.helloLength + ", assets id " + Integer.toHexString(pad.assetsId));
		check("hello carries an assets id", pad.helloLength == 11 && pad.assetsId != 0);
		check("hello carries a valid pairing code", threedspad.Pairing.valid(pad.pairCode)
				&& pad.pairCode == threedspad.ThreeDSPadClient.link().pairCode()
				&& threedspad.Pairing.parse(threedspad.Pairing.describe(pad.pairCode)) == pad.pairCode);
		report.add("pairing code: " + threedspad.Pairing.describe(pad.pairCode));
		check("no pairing overlay before a 3DS asks", !threedspad.ThreeDSPadClient.link().identifyRequested());
		pad.identify();
		check("3DS identify request shows the pairing symbols", await(() -> threedspad.ThreeDSPadClient.link().identifyRequested(), 40));
		context.waitTicks(10);
		context.takeScreenshot("pairing-overlay");

		for (int part = 0; part < 48; part++) {
			pad.request(8, part);
			if (part % 6 == 5) context.waitTicks(2);
		}
		check("skin atlas delivered", await(() -> java.util.Arrays.stream(pad.skinParts).allMatch(java.util.Objects::nonNull), 100));
		writeSkin(pad, out.resolve("skin.png"));

		check("title screen is mirrored", await(() -> find(pad, 1, "Singleplayer") >= 0 && find(pad, 1, "Multiplayer") >= 0, 400));
		check("title screen is flagged and carries the splash", await(() -> pad.menu != null && pad.menu.titleScreen
				&& java.util.Arrays.stream(pad.menu.items).anyMatch(i -> i.kind == 6 && !i.label.isBlank()), 100));
		for (FakePad.MenuItem i : pad.menu.items) if (i.kind == 6) report.add("splash: " + i.label);
		for (int part = 0; part < 32; part++) {
			pad.request(9, part);
			if (part % 6 == 5) context.waitTicks(2);
		}
		check("logo delivered", await(() -> java.util.Arrays.stream(pad.logoParts).allMatch(java.util.Objects::nonNull), 100));
		writeLogo(pad, out.resolve("logo.png"));
		describe(pad);
		check("title is Minecraft", pad.menu != null && pad.menu.title.equals("Minecraft"));
		context.waitTicks(20);
		report.add("title layout " + pad.menu.layout + " rev " + pad.menu.rev);

		pad.menuTap(find(pad, 1, "Options"), 128);
		check("tapping Options... opens the options screen", await(() -> pad.menu.title.equals("Options"), 100));
		describe(pad);
		int fov = find(pad, 2, "FOV");
		check("options has the FOV slider", fov >= 0);
		if (fov >= 0) {
			pad.menuTap(fov, 255);
			check("dragging the slider to the end sets FOV 110", await(() -> context.computeOnClient(mc -> mc.options.fov().get()) == 110, 60));
			check("slider value is mirrored back", await(() -> pad.menu.items[find(pad, 2, "FOV")].value == 255, 60));
			pad.menuTap(find(pad, 2, "FOV"), 77);
			context.waitTicks(10);
			report.add("FOV after tapping 30% across: " + context.computeOnClient(mc -> mc.options.fov().get()));
		}
		context.takeScreenshot("threedspad-options");

		context.runOnClient(mc -> mc.gui.setScreen(new DirectJoinServerScreen(new TitleScreen(), ok -> { },
				new ServerData("3DS test", "", ServerData.Type.OTHER))));
		check("direct connect has a text box", await(() -> find(pad, 3, "") >= 0, 100));
		describe(pad);
		int join = find(pad, 1, "Join");
		report.add("Join button active before typing: " + (join >= 0 && (pad.menu.items[join].flags & 1) != 0));
		pad.menuText(find(pad, 3, ""), "play.example.org:25565");
		check("typed server address lands in the text box", await(() -> {
			int box = find(pad, 3, "");
			return box >= 0 && pad.menu.items[box].label.equals("play.example.org:25565");
		}, 60));
		check("Join Server becomes tappable", await(() -> {
			int button = find(pad, 1, "Join");
			return button >= 0 && (pad.menu.items[button].flags & 1) != 0;
		}, 60));

		context.runOnClient(mc -> mc.gui.setScreen(new JoinMultiplayerScreen(new TitleScreen())));
		check("multiplayer screen is mirrored", await(() -> find(pad, 1, "Direct") >= 0, 100));
		describe(pad);
		context.runOnClient(mc -> mc.gui.setScreen(new TitleScreen()));
		check("back on the title screen", await(() -> find(pad, 1, "Singleplayer") >= 0, 100));
	}

	/** D-pad left toggles a zoom key (Zoomify's in a real game, a stand-in mapping here) and is then hidden from Controlify. */
	private void zoomChecks(FakePad pad) {
		check("without a zoom mod d-pad left goes to Controlify", dpadLeftSeen(pad));
		pressSelect(pad);
		check("SELECT toggles on: held for Controlify after letting go", backDown());
		pressSelect(pad);
		check("a second SELECT press toggles off", !backDown());
		KeyMapping zoom = context.computeOnClient(c -> new KeyMapping(ZOOM_KEY, InputConstants.UNKNOWN.getValue(), KeyMapping.Category.MISC));
		System.setProperty("threedspad.zoomKey", ZOOM_KEY);
		try {
			pad.setInput(32 /* d-pad left */, 0, 0, 0, 0, 0);
			context.waitTicks(4);
			check("d-pad left zooms in", context.computeOnClient(c -> zoom.isDown()));
			check("d-pad left is hidden from Controlify while it zooms", !context.computeOnClient(c -> ControlifyBridge.rawHeld(Identifier.fromNamespaceAndPath("controlify", "button/dpad_left"))));
			pad.setInput(0, 0, 0, 0, 0, 0);
			context.waitTicks(4);
			check("each toggle is one key press (for zoom keys set to toggle)", context.computeOnClient(c ->
					zoom.consumeClick() && !zoom.consumeClick()));
			context.waitTicks(10);
			check("the zoom stays on after letting go", context.computeOnClient(c -> zoom.isDown()));
			check("a second press zooms out", pressLeft(pad) && !context.computeOnClient(c -> zoom.isDown()));
			pressLeft(pad);
			context.runOnClient(mc -> mc.gui.setScreen(new PauseScreen(true)));
			context.waitTicks(4);
			check("opening a screen lets go of the zoom", !context.computeOnClient(c -> zoom.isDown()));
			check("in a menu d-pad left reaches Controlify and does not zoom", dpadLeftSeen(pad)
					&& !context.computeOnClient(c -> zoom.isDown()));
			context.runOnClient(mc -> mc.gui.setScreen(null));
			context.waitTicks(4);
			threedspad.Settings.get().zoomDpad = false;
			check("with the option off d-pad left goes to Controlify", dpadLeftSeen(pad) && !context.computeOnClient(c -> zoom.isDown()));
		} finally {
			threedspad.Settings.get().zoomDpad = true;
			System.clearProperty("threedspad.zoomKey");
			pad.setInput(0, 0, 0, 0, 0, 0);
			context.waitTicks(4);
		}
	}

	/** Presses and releases d-pad left on the 3DS; always true, for use inside a check. */
	private boolean pressLeft(FakePad pad) {
		pad.setInput(32 /* d-pad left */, 0, 0, 0, 0, 0);
		context.waitTicks(4);
		pad.setInput(0, 0, 0, 0, 0, 0);
		context.waitTicks(4);
		return true;
	}

	private void pressSelect(FakePad pad) {
		pad.setInput(4 /* SELECT */, 0, 0, 0, 0, 0);
		context.waitTicks(4);
		pad.setInput(0, 0, 0, 0, 0, 0);
		context.waitTicks(4);
	}

	private boolean backDown() {
		return context.computeOnClient(c -> ControlifyBridge.rawHeld(Identifier.fromNamespaceAndPath("controlify", "button/back")));
	}

	/** Holds d-pad left and reports whether Controlify sees it held, then lets go. */
	private boolean dpadLeftSeen(FakePad pad) {
		pad.setInput(32, 0, 0, 0, 0, 0);
		context.waitTicks(4);
		boolean seen = context.computeOnClient(c -> ControlifyBridge.rawHeld(Identifier.fromNamespaceAndPath("controlify", "button/dpad_left")));
		pad.setInput(0, 0, 0, 0, 0, 0);
		context.waitTicks(4);
		return seen;
	}

	/** Protocol 4: settings from the mod menu, the status LED, chests by touch, waypoints, long menus, finding the PC by address. */
	private void protocol4Checks(FakePad pad, TestSingleplayerContext world) {
		// --- settings ---
		check("settings sent to a version 4 3DS", await(() -> pad.settings != null, 200));
		check("no protocol 5 map packets for a version 4 3DS",
				pad.mapStylePackets == 0 && pad.rgbChunkPackets == 0 && pad.radarPackets == 0);
		if (pad.settings != null) {
			ByteBuffer set = ByteBuffer.wrap(pad.settings).order(ByteOrder.LITTLE_ENDIAN);
			report.add("settings: flags " + set.get(0) + " top " + set.get(1) + " bottom " + set.get(2) + " led " + set.get(3)
					+ " dim " + set.getShort(4) + " s, off " + set.getShort(6) + " s, " + set.get(8) + " commands");
		}
		threedspad.Settings settings = threedspad.Settings.get();
		boolean wasLeft = settings.leftHanded;
		List<String> wasCommands = settings.commands;
		int sentBefore = pad.settingsPackets;
		settings.leftHanded = true;
		settings.commands = new ArrayList<>(List.of("Day | /time set day", "/weather clear"));
		settings.save();
		check("saving the settings resends them at once", await(() -> pad.settingsPackets > sentBefore
				&& (pad.settings[0] & 1) != 0 && pad.settings[8] == 2, 40));
		settings.leftHanded = wasLeft;
		settings.commands = wasCommands;
		settings.save();

		// --- status LED: hurt colour by damage type, and effect colours ---
		check("state carries the LED extension", ledAt(pad) >= 0);
		int seq = ledAt(pad) >= 0 ? pad.state[ledAt(pad)] & 0xFF : -1;
		world.getServer().runCommand("damage @p 1 minecraft:in_fire");
		check("a hit by fire changes the hurt counter, orange", await(() -> {
			int at = ledAt(pad);
			return at >= 0 && (pad.state[at] & 0xFF) != seq && (pad.state[at + 1] & 0xFF) == 0xFF && (pad.state[at + 2] & 0xFF) == 0x60;
		}, 100));
		world.getServer().runCommand("effect give @p minecraft:speed 60");
		world.getServer().runCommand("effect give @p minecraft:poison 60");
		check("two effects give two LED colours", await(() -> ledAt(pad) >= 0 && pad.state[ledAt(pad) + 4] == 2, 100));
		world.getServer().runCommand("effect clear @p");
		check("clearing effects clears the colours", await(() -> ledAt(pad) >= 0 && pad.state[ledAt(pad) + 4] == 0, 100));

		// --- both 3DS screens dark: the map and inventory streams pause, STATE (the LED) goes on ---
		pad.setInput(0, 0, 0, 0, 0, 32);
		context.waitTicks(10);
		int darkChunks = pad.chunkPackets, darkStates = pad.statePackets;
		world.getServer().runCommand("give @p minecraft:apple 1");
		world.getServer().runCommand("tp @p ~40 ~ ~");
		context.waitTicks(40);
		check("dark screens: no chunks, STATE goes on", pad.chunkPackets == darkChunks && pad.statePackets > darkStates);
		pad.setInput(0, 0, 0, 0, 0, 0);
		check("lit again: the map streams again", await(() -> pad.chunkPackets > darkChunks, 100));
		world.getServer().runCommand("tp @p ~-40 ~ ~");
		context.waitTicks(20);

		// --- a chest by touch ---
		// The random test world can leave the player falling or the chunk still loading after the teleports above:
		// wait for the player to stand still, place the chest at fixed coordinates, wait until the client has it,
		// and click it again if the first click was lost.
		await(() -> context.computeOnClient(mc -> mc.player != null && mc.player.onGround()), 200);
		context.waitTicks(5);
		net.minecraft.core.BlockPos chestPos = context.computeOnClient(mc -> mc.player.blockPosition().east(2));
		String at = chestPos.getX() + " " + chestPos.getY() + " " + chestPos.getZ(), above = chestPos.getX() + " " + (chestPos.getY() + 1) + " " + chestPos.getZ();
		world.getServer().runCommand("setblock " + at + " minecraft:chest{Items:[{Slot:0b,id:\"minecraft:diamond\",count:5},{Slot:1b,id:\"minecraft:oak_log\",count:3}]}");
		world.getServer().runCommand("setblock " + above + " minecraft:air");
		await(() -> context.computeOnClient(mc -> mc.level.getBlockState(chestPos).is(net.minecraft.world.level.block.Blocks.CHEST)), 200);
		int diamond = BuiltInRegistries.ITEM.getId(Items.DIAMOND), log = BuiltInRegistries.ITEM.getId(Items.OAK_LOG);
		boolean chest = false;
		for (int attempt = 0; attempt < 4 && !chest; attempt++) {
			context.runOnClient(mc -> {
				if (mc.gui.screen() == null) mc.gameMode.useItemOn(mc.player, net.minecraft.world.InteractionHand.MAIN_HAND,
						new net.minecraft.world.phys.BlockHitResult(net.minecraft.world.phys.Vec3.atCenterOf(chestPos),
								net.minecraft.core.Direction.UP, chestPos, false));
			});
			chest = await(() -> pad.container != null && (pad.container.flags & 3) == 3 && pad.container.slots.length == 63
					&& pad.container.slots[0].item == diamond, 100);
		}
		check("an open chest is mirrored (27 + 36 slots, storage)", chest);
		if (chest) {
			FakePad.Container c = pad.container;
			report.add("container \"" + c.title + "\" " + c.w + "x" + c.h + ", slot 0 at " + c.slots[0].x + "," + c.slots[0].y
					+ ", slot 27 at " + c.slots[27].x + "," + c.slots[27].y);
			check("player slots are flagged", (c.slots[26].flags & 2) == 0 && (c.slots[27].flags & 2) != 0);
			pad.containerAction(1, 0, 0);
			check("tap: quick move takes the diamonds", await(() -> pad.container.slots[0].item == 0 && slotOf(pad, diamond, true) >= 0, 60));
			int mine = slotOf(pad, diamond, true);
			pad.containerAction(2, mine, 5);
			check("drag: moves the diamonds into chest slot 5", await(() -> pad.container.slots[5].item == diamond
					&& pad.container.slots[5].count == 5 && slotOf(pad, diamond, true) < 0, 60));
			pad.containerAction(3, 5, 0);
			check("drag off the panel: throws the stack", await(() -> pad.container.slots[5].item == 0, 60));
			pad.containerAction(4, 0, 0);
			check("Take all empties the chest", await(() -> pad.container.slots[1].item == 0 && slotOf(pad, log, true) >= 0, 60));
			context.takeScreenshot("threedspad-chest");
			context.runOnClient(mc -> mc.player.closeContainer());
			check("closing the chest is mirrored", await(() -> pad.container != null && (pad.container.flags & 1) == 0, 100));
		}

		// --- a crafting table: touch layout flag, controller crafting ---
		craftingChecks(pad, world);

		// --- waypoints: without Xaero's Minimap nothing is sent and a request is ignored ---
		pad.makeWaypoint(10, 20, "Base");
		context.waitTicks(40);
		check("no waypoint packets without Xaero's Minimap", pad.waypointPackets == 0);

		// --- a menu longer than the version 3 limit of 96 items ---
		int[] pressed = {-1};
		context.runOnClient(mc -> mc.gui.setScreen(new net.minecraft.client.gui.screens.Screen(net.minecraft.network.chat.Component.literal("Long list")) {
			@Override
			protected void init() {
				for (int i = 0; i < 150; i++) {
					int n = i;
					addRenderableWidget(net.minecraft.client.gui.components.Button.builder(net.minecraft.network.chat.Component.literal("Item " + i),
							b -> pressed[0] = n).bounds(10 + (i % 3) * 110, 10 + (i / 3) * 22, 100, 20).build());
				}
			}
		}));
		check("a 150-item menu is mirrored whole", await(() -> pad.menu != null && pad.menu.open && pad.menu.items.length >= 150
				&& find(pad, 1, "Item 149") >= 0, 200));
		int last = find(pad, 1, "Item 149");
		if (last >= 0) {
			pad.menuTap(last, 128);
			check("tapping item 149 presses it", await(() -> pressed[0] == 149, 60));
		}
		context.runOnClient(mc -> mc.gui.setScreen(null));

		// --- a 3DS that knows the PC's address asks for hellos ---
		pad.find(8890);
		check("a find packet makes the PC answer that address", await(() -> threedspad.ThreeDSPadClient.link().foundAddress() != null, 60));
	}

	/** Controller crafting: recipes for the open crafting table, the search, crafting through the recipe book, B to close. */
	private void craftingChecks(FakePad pad, TestSingleplayerContext world) {
		world.getServer().runCommand("clear @p minecraft:oak_planks");
		world.getServer().runCommand("give @p minecraft:oak_log 2");
		world.getServer().runCommand("recipe give @p *");
		world.getServer().runCommand("execute at @p run setblock ~-2 ~ ~ minecraft:crafting_table");
		world.getServer().runCommand("execute at @p run setblock ~-2 ~1 ~ minecraft:air");
		context.waitTicks(5);
		context.runOnClient(mc -> {
			net.minecraft.core.BlockPos pos = mc.player.blockPosition().west(2);
			mc.gameMode.useItemOn(mc.player, net.minecraft.world.InteractionHand.MAIN_HAND, new net.minecraft.world.phys.BlockHitResult(
					net.minecraft.world.phys.Vec3.atCenterOf(pos), net.minecraft.core.Direction.UP, pos, false));
		});
		int planks = BuiltInRegistries.ITEM.getId(Items.OAK_PLANKS);
		boolean table = await(() -> pad.container != null && (pad.container.flags & 5) == 5 && pad.container.slots.length == 46, 200);
		check("a crafting table is mirrored and flagged for controller crafting (46 slots)", table);
		if (!table) return;
		check("its craftable recipes arrive, oak planks among them", await(() -> indexOf(pad.recipes, planks) >= 0 && pad.recipes.open, 100));
		FakePad.Recipes all = pad.recipes;
		report.add("craftable at the table: " + (all == null ? 0 : all.items.length) + " recipes");
		pad.recipeSearch("planks");
		boolean searched = await(() -> pad.recipes != null && "planks".equals(pad.recipes.query) && indexOf(pad.recipes, planks) >= 0, 60);
		check("a search filters the list and is echoed back", searched && pad.recipes.items.length < all.items.length);
		if (searched) {
			FakePad.Recipes r = pad.recipes;
			int log = BuiltInRegistries.ITEM.getId(Items.OAK_LOG);
			pad.recipeCraft(false, r.rev, indexOf(r, planks), planks);
			check("A crafts the selected recipe into the inventory (4 oak planks)", await(() -> total(pad, planks) == 4, 60));
			pad.recipeCraft(false, (pad.recipes.rev + 7) & 0xFFFF, indexOf(pad.recipes, planks), planks);
			context.waitTicks(10);
			check("a craft aimed at an older list is ignored", total(pad, planks) == 4);
			int logs = total(pad, log);
			report.add("oak logs left for X: " + logs);
			FakePad.Recipes r2 = pad.recipes;
			pad.recipeCraft(true, r2.rev, indexOf(r2, planks), planks);
			check("X crafts as many as possible (every log)", logs > 0 && await(() -> total(pad, log) == 0 && total(pad, planks) == 4 + 4 * logs, 60));
		}
		context.takeScreenshot("threedspad-crafting");
		pad.containerAction(7, 0, 0);
		check("B closes the crafting table", await(() -> pad.container != null && (pad.container.flags & 1) == 0
				&& pad.recipes != null && !pad.recipes.open, 100));
	}

	/** How many of that item the player has, as the mirrored container shows it. */
	private static int total(FakePad pad, int item) {
		FakePad.Container c = pad.container;
		int n = 0;
		if (c != null) for (FakePad.Slot slot : c.slots) if (slot.item == item && (slot.flags & 2) != 0) n += slot.count;
		return n;
	}

	private static int indexOf(FakePad.Recipes r, int item) {
		if (r == null) return -1;
		for (int i = 0; i < r.items.length; i++) if (r.items[i] == item) return i;
		return -1;
	}

	/** Where the LED extension starts in the last STATE, or -1 if it is missing or malformed. */
	private static int ledAt(FakePad pad) {
		byte[] s = pad.state;
		if (s == null || s.length < 18) return -1;
		int at = 18 + (s[17] & 0xFF) * 24;
		if (s.length < at + 5 || s.length != at + 5 + (s[at + 4] & 0xFF) * 3) return -1;
		return at;
	}

	/** The first mirrored container slot holding that item, among the player's slots or the container's own. */
	private static int slotOf(FakePad pad, int item, boolean player) {
		FakePad.Container c = pad.container;
		if (c == null) return -1;
		for (int i = 0; i < c.slots.length; i++) {
			if (c.slots[i].item == item && ((c.slots[i].flags & 2) != 0) == player) return i;
		}
		return -1;
	}

	/** Pick the test world from the Select World list by touch, then leave through the mirrored pause menu. */
	private void worldListChecks(FakePad pad) {
		context.runOnClient(mc -> mc.gui.setScreen(new SelectWorldScreen(new TitleScreen())));
		boolean rows = await(() -> find(pad, 5, "\n") >= 0, 400);
		check("world list rows are mirrored", rows);
		describe(pad);
		if (!rows) return;

		int row = find(pad, 5, "\n");
		pad.menuTap(row, 128);
		check("tapping a world selects it", await(() -> find(pad, 5, "\n") >= 0 && (pad.menu.items[find(pad, 5, "\n")].flags & 4) != 0, 100));
		int play = find(pad, 1, "Play Selected");
		report.add("Play Selected World active after selecting: " + (play >= 0 && (pad.menu.items[play].flags & 1) != 0));
		pad.menuTap(find(pad, 5, "\n"), 128);
		boolean joined = await(() -> context.computeOnClient(mc -> mc.level != null && mc.player != null), 2400);
		check("tapping the selected world joins it", joined);
		if (!joined) {
			describe(pad);
			return;
		}
		context.waitTicks(40);
		check("no menu while playing", await(() -> pad.menu != null && !pad.menu.open, 100));

		context.runOnClient(mc -> mc.gui.setScreen(new PauseScreen(true)));
		check("pause menu is mirrored", await(() -> find(pad, 1, "Quit") >= 0, 100));
		describe(pad);
		pad.menuTap(find(pad, 1, "Quit"), 128);
		check("Save and Quit returns to the title screen", await(() -> context.computeOnClient(mc -> mc.level == null)
				&& find(pad, 1, "Singleplayer") >= 0, 2400));
	}

	/** Index of the first mirrored item of that kind whose label contains the text, or -1. */
	private static int find(FakePad pad, int kind, String text) {
		FakePad.Menu menu = pad.menu;
		if (menu == null || !menu.open) return -1;
		for (int i = 0; i < menu.items.length; i++) {
			if (menu.items[i].kind == kind && menu.items[i].label.contains(text)) return i;
		}
		return -1;
	}

	private void describe(FakePad pad) {
		FakePad.Menu menu = pad.menu;
		if (menu == null) {
			report.add("menu: none received");
			return;
		}
		report.add("menu \"" + menu.title + "\" open=" + menu.open + " gui " + menu.guiWidth + "x" + menu.guiHeight
				+ " canvas height " + menu.canvasHeight + ", " + menu.items.length + " items");
		for (FakePad.MenuItem item : menu.items) {
			report.add(String.format("   kind %d flags %2d  pc %4d,%4d %3dx%-3d  3ds %3d,%4d %3dx%-2d  v%3d  %s", item.kind, item.flags,
					item.x, item.y, item.w, item.h, item.bx, item.by, item.bw, item.bh, item.value, item.label.replace("\n", " | ")));
		}
	}

	private void writeLogo(FakePad pad, Path file) throws IOException {
		java.awt.image.BufferedImage image = new java.awt.image.BufferedImage(256, 64, java.awt.image.BufferedImage.TYPE_INT_ARGB);
		int opaque = 0;
		for (int y = 0; y < 64; y++) {
			byte[] part = pad.logoParts[y / 2];
			if (part == null) continue;
			for (int x = 0; x < 256; x++) {
				int at = 1 + ((y & 1) * 256 + x) * 2;
				int v = (part[at] & 0xFF) | (part[at + 1] & 0xFF) << 8;
				if ((v & 0x8000) == 0) continue;
				opaque++;
				image.setRGB(x, y, 0xFF000000 | (v & 31) << 19 | ((v >> 5) & 31) << 11 | ((v >> 10) & 31) << 3);
			}
		}
		javax.imageio.ImageIO.write(image, "png", file.toFile());
		check("logo has a picture in it", opaque > 1000);
	}

	private static void writeSkin(FakePad pad, Path file) throws IOException {
		int scale = 4;
		BufferedImage image = new BufferedImage(128 * scale, 96 * scale, BufferedImage.TYPE_INT_RGB);
		for (int y = 0; y < 96; y++) {
			byte[] part = pad.skinParts[y / 2];
			for (int x = 0; x < 128; x++) {
				int rgb = ((x / 4 + y / 4) & 1) == 0 ? 0x303030 : 0x404040; // checkerboard = transparent
				if (part != null) {
					int at = 1 + ((y & 1) * 128 + x) * 4;
					if ((part[at + 3] & 0xFF) >= 128) rgb = ((part[at] & 0xFF) << 16) | ((part[at + 1] & 0xFF) << 8) | (part[at + 2] & 0xFF);
				}
				for (int dy = 0; dy < scale; dy++) for (int dx = 0; dx < scale; dx++) image.setRGB(x * scale + dx, y * scale + dy, rgb);
			}
		}
		ImageIO.write(image, "png", file.toFile());
	}

	private ControllerImpl controller() {
		return Controlify.instance().getControllerManager()
				.flatMap(m -> m.getControllerByUid(ControlifyBridge.UID))
				.orElse(null);
	}

	/** True when the 3DS has the given Controlify action bound to exactly that one input. */
	private boolean bound(String action, String input) {
		var a = controller().input().getAction(Identifier.fromNamespaceAndPath("controlify", action));
		return a != null && a.bindings().size() == 1
				&& a.bindings().getFirst().input().physicalInputs().equals(java.util.Set.of(Identifier.fromNamespaceAndPath("controlify", input)));
	}

	private boolean await(BooleanSupplier condition, int ticks) {
		for (int i = 0; i < ticks; i++) {
			if (condition.getAsBoolean()) return true;
			context.waitTick();
		}
		return condition.getAsBoolean();
	}

	private void check(String what, boolean ok) {
		report.add((ok ? "PASS  " : "FAIL  ") + what);
		if (!ok) failures.add(what);
	}

	private static int item(FakePad pad, int slot) {
		byte[] inv = pad.inventory;
		return inv == null ? -1 : (inv[slot * 5] & 0xFF) | ((inv[slot * 5 + 1] & 0xFF) << 8);
	}

	/** Draws what the 3DS would: 15x15 chunks around the player at 2 px per block. */
	private static void writeMap(FakePad pad, int playerChunkX, int playerChunkZ, Path file) throws IOException {
		BufferedImage image = new BufferedImage(480, 480, BufferedImage.TYPE_INT_RGB);
		for (int cz = -7; cz <= 7; cz++) {
			for (int cx = -7; cx <= 7; cx++) {
				byte[] colours = pad.chunks.get(FakePad.key(playerChunkX + cx, playerChunkZ + cz));
				for (int i = 0; i < 256; i++) {
					int c = colours == null ? 0 : colours[i] & 0xFF;
					int rgb = colours == null ? 0x400000 : ((pad.palette[c * 3] & 0xFF) << 16)
							| ((pad.palette[c * 3 + 1] & 0xFF) << 8) | (pad.palette[c * 3 + 2] & 0xFF);
					int px = ((cx + 7) * 16 + (i & 15)) * 2, py = ((cz + 7) * 16 + (i >> 4)) * 2;
					image.setRGB(px, py, rgb);
					image.setRGB(px + 1, py, rgb);
					image.setRGB(px, py + 1, rgb);
					image.setRGB(px + 1, py + 1, rgb);
				}
			}
		}
		ImageIO.write(image, "png", file.toFile());
	}

	private static void writeIcons(FakePad pad, List<Integer> ids, Path file) throws IOException {
		if (ids.isEmpty()) return;
		int scale = 6;
		BufferedImage image = new BufferedImage(ids.size() * 16 * scale, 16 * scale, BufferedImage.TYPE_INT_RGB);
		for (int n = 0; n < ids.size(); n++) {
			byte[] p = pad.icons.get(ids.get(n));
			for (int i = 0; i < 256; i++) {
				int rgb = 0x8B8B8B; // slot grey behind transparent pixels
				if (p != null && (p[2 + i * 4 + 3] & 0xFF) >= 128) {
					rgb = ((p[2 + i * 4] & 0xFF) << 16) | ((p[2 + i * 4 + 1] & 0xFF) << 8) | (p[2 + i * 4 + 2] & 0xFF);
				}
				for (int dy = 0; dy < scale; dy++) {
					for (int dx = 0; dx < scale; dx++) {
						image.setRGB((n * 16 + (i & 15)) * scale + dx, (i >> 4) * scale + dy, rgb);
					}
				}
			}
		}
		ImageIO.write(image, "png", file.toFile());
	}
}
