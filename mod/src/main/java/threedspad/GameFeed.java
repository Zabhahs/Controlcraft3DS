package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.AbstractClientPlayer;
import net.minecraft.client.player.LocalPlayer;

/** Runs once per client tick: keeps Controlify in step with the link and streams game state to the 3DS. */
public final class GameFeed {
	private static final int TYPE_FONT = 1, TYPE_PALETTE = 2, TYPE_STATE = 3, TYPE_ICON = 6, TYPE_SKIN = 8, TYPE_LOGO = 9, TYPE_SETTINGS = 10;
	private static final int REQUEST_FONT = 1, REQUEST_PALETTE = 2, REQUEST_ICON = 6, REQUEST_SKIN = 8, REQUEST_LOGO = 9;
	private static final int MAX_PLAYERS = 12;
	private static final int ACTION_CHAT = 6, ACTION_CONTAINER = 7, ACTION_WAYPOINT = 8, ACTION_RECIPE_SEARCH = 9, ACTION_RECIPE_CRAFT = 10;

	private final Link link;
	private final ControlifyBridge bridge;
	private final MapFeed map;
	private final InventoryFeed inventory;
	private final MenuFeed menu;
	private final ContainerFeed containers;
	private final RecipeFeed recipes;
	private final XaeroWaypoints waypoints;
	private final StatusLight light = new StatusLight();
	private final ZoomToggle zoom = new ZoomToggle();
	private final Icons icons = new Icons();
	private final Assets assets = new Assets();

	private boolean wasConnected;
	private boolean wasSaving, wasTyping;
	private ClientLevel lastLevel;
	// Random start, so a restarted game never reuses an epoch whose chunks the 3DS still holds from another world.
	private int epoch = (int) (System.nanoTime() & 0xFFFF);
	private long tick;
	private int failures;
	private byte[] lastState = new byte[0];
	private int sentSettings = -1;
	private long settingsTick;

	public GameFeed(Link link) {
		this.link = link;
		this.bridge = new ControlifyBridge(link::takeInput, zoom);
		this.map = new MapFeed(link);
		this.inventory = new InventoryFeed(link);
		this.menu = new MenuFeed(link);
		this.containers = new ContainerFeed(link);
		this.recipes = new RecipeFeed(link);
		this.waypoints = new XaeroWaypoints(link);
	}

	public void tick(Minecraft mc) {
		if (failures >= 20) return;
		try {
			tickUnguarded(mc);
			failures = 0;
		} catch (RuntimeException e) {
			// Never take the game down because of the second screen.
			if (failures++ == 0) ThreeDSPadClient.LOGGER.error("Controlcraft3DS hit an error while feeding the 3DS", e);
			if (failures == 20) ThreeDSPadClient.LOGGER.error("Controlcraft3DS keeps failing and has switched itself off");
		}
	}

	private void tickUnguarded(Minecraft mc) {
		// Resource packs changed (or first run): new font, skin and icons, announced through the hello.
		if (assets.refresh(mc)) {
			icons.clear();
			link.setAssetsId(assets.id());
		}

		boolean connected = link.connected();
		bridge.sync(connected);
		zoom.tick(connected);
		if (!connected) {
			if (wasConnected) {
				menu.clear();
				containers.clear();
				recipes.clear();
			}
			wasConnected = false;
			lastLevel = null; // do not keep a world alive just because a 3DS once saw it
			return;
		}

		tick++;
		LocalPlayer player = mc.player;
		ClientLevel level = mc.level;

		if (!wasConnected || level != lastLevel) {
			// New 3DS session or new world/dimension: everything it has cached is stale.
			wasConnected = true;
			lastLevel = level;
			epoch = (epoch + 1) & 0xFFFF;
			map.reset();
			inventory.reset();
			menu.reset();
			containers.reset();
			recipes.reset();
			waypoints.reset();
			sentSettings = -1;
			icons.clear();
		}

		// Battery saver: the 3DS has its screens off, so send it nothing but hellos.
		boolean saver = (link.input().soft() & PadInput.SOFT_BATTERY_SAVER) != 0;
		if (saver) {
			if (!wasSaving) {
				menu.clear();
				containers.clear();
				recipes.clear();
			}
			wasSaving = true;
			link.requests.clear();
			link.actions.clear();
			return;
		}
		// System keyboard open: the 3DS is not reading the network, so do not fill its socket buffer.
		if ((link.input().soft() & PadInput.SOFT_KEYBOARD) != 0) {
			wasTyping = true;
			return;
		}
		if (wasTyping) {
			wasTyping = false;
			menu.reset();
			containers.reset();
			recipes.reset();
		}

		if (wasSaving) {
			wasSaving = false;
			map.reset();
			inventory.reset();
			menu.reset();
			containers.reset();
			recipes.reset();
			waypoints.reset();
		}

		// While packs are loading, an answer could mix old and new assets under one assets id: let the 3DS ask again.
		if (assets.ready()) answerRequests(mc);
		else link.requests.clear();

		Link.Action action;
		while ((action = link.actions.poll()) != null) {
			if (action.action() == ACTION_CHAT) chat(player, action.text());
			else if (action.action() == ACTION_CONTAINER) {
				if (player != null) containers.apply(mc, player, action);
			} else if (action.action() == ACTION_RECIPE_SEARCH || action.action() == ACTION_RECIPE_CRAFT) {
				if (player != null) recipes.apply(mc, player, action);
			} else if (action.action() == ACTION_WAYPOINT) {
				if (player != null && Settings.get().waypoints) waypoints.create(player, action);
			} else if (action.action() >= 4) menu.apply(mc, action);
			else if (player != null) inventory.apply(mc, player, action);
		}

		int protocol = link.protocol();
		light.tick(player);
		if (protocol >= 4) sendSettings();
		if (tick % 2 == 0) sendState(player, level, protocol);
		menu.tick(mc, tick, protocol);
		if (protocol >= 4) containers.tick(mc, tick);
		if (protocol >= 4) recipes.tick(mc, tick);
		// Both 3DS screens dark (idle or set to Off): no map, inventory or waypoints until one lights up.
		// The feeds mirror what the 3DS holds, so they carry on from where they stopped.
		boolean dark = (link.input().soft() & PadInput.SOFT_DARK) != 0;
		if (protocol >= 4 && !dark && player != null && Settings.get().waypoints) waypoints.tick(player, tick);
		if (player != null && level != null) {
			if (!dark) {
				map.tick(level, player, epoch, tick);
				inventory.tick(player, tick);
			}
			inventory.dropTick(mc, player, (link.input().soft() & PadInput.SOFT_DROP) != 0, bridge.dropHeld());
		}
	}

	/** A line typed on the 3DS keyboard: sent as chat, or run as a command when it starts with a slash. */
	private static void chat(LocalPlayer player, String text) {
		if (player == null || text == null) return;
		StringBuilder clean = new StringBuilder();
		for (char c : text.toCharArray()) clean.append(c < 32 || c == 127 || c == 167 ? ' ' : c);
		String line = clean.toString().strip();
		if (line.isEmpty()) return;
		if (line.startsWith("/")) {
			if (line.length() > 1) player.connection.sendCommand(line.substring(1));
		} else {
			player.connection.sendChat(line.length() > 256 ? line.substring(0, 256) : line);
		}
	}

	private void answerRequests(Minecraft mc) {
		Link.Request request;
		for (int handled = 0; handled < 8 && (request = link.requests.poll()) != null; handled++) {
			switch (request.kind()) {
				case REQUEST_FONT -> {
					if (!assets.fontUsable()) continue;
					int part = request.arg() & 1;
					byte[] payload = new byte[1 + 1024];
					payload[0] = (byte) part;
					System.arraycopy(assets.font(), part * 1024, payload, 1, 1024);
					link.send(TYPE_FONT, payload, payload.length);
				}
				case REQUEST_SKIN -> {
					int part = request.arg() % Skin.PARTS;
					byte[] payload = new byte[1 + 1024];
					payload[0] = (byte) part;
					System.arraycopy(assets.skin(), part * 1024, payload, 1, 1024);
					link.send(TYPE_SKIN, payload, payload.length);
				}
				case REQUEST_LOGO -> {
					int part = request.arg() % Logo.PARTS;
					byte[] payload = new byte[1 + 1024];
					payload[0] = (byte) part;
					System.arraycopy(assets.logo(), part * 1024, payload, 1, 1024);
					link.send(TYPE_LOGO, payload, payload.length);
				}
				case REQUEST_PALETTE -> {
					byte[] palette = MapFeed.palette();
					link.send(TYPE_PALETTE, palette, palette.length);
				}
				case REQUEST_ICON -> {
					if (request.arg() <= 0 || request.arg() >= 4096) continue; // the 3DS never asks outside this range
					Icons.Icon icon = icons.get(mc, request.arg());
					ByteBuffer out = ByteBuffer.allocate(2 + 1024 + 32).order(ByteOrder.LITTLE_ENDIAN);
					out.putShort((short) request.arg());
					out.put(icon.rgba());
					out.put(ascii(icon.name(), 32));
					link.send(TYPE_ICON, out.array(), out.position());
				}
				default -> { }
			}
		}
	}

	/** Screen layout, battery saver and quick commands: on connect, when changed in the mod menu, and every 5 s. */
	private void sendSettings() {
		int generation = Settings.generation();
		if (generation == sentSettings && tick - settingsTick < 100) return;
		sentSettings = generation;
		settingsTick = tick;
		byte[] payload = Settings.get().encode();
		link.send(TYPE_SETTINGS, payload, payload.length);
	}

	private void sendState(LocalPlayer player, ClientLevel level, int protocol) {
		ByteBuffer out = ByteBuffer.allocate(18 + MAX_PLAYERS * 24 + 5 + StatusLight.MAX_EFFECTS * 3).order(ByteOrder.LITTLE_ENDIAN);
		if (player == null || level == null) {
			out.put((byte) 0).putShort((short) epoch);
			out.putInt(0).putInt(0).putShort((short) 0);
			out.put((byte) 0).put((byte) 0).put((byte) 0).put((byte) 0).put((byte) 0);
			if (protocol >= 4) light.write(out, null);
			sendStateIfNew(out);
			return;
		}

		int flags = 1 | (inventory.usable(player) ? 2 : 0);
		out.put((byte) flags).putShort((short) epoch);
		out.putInt(fixed(player.getX())).putInt(fixed(player.getZ()));
		out.putShort((short) Math.clamp(player.getBlockY(), Short.MIN_VALUE, Short.MAX_VALUE));
		// Minecraft yaw: 0 = south, 90 = west. Wire yaw: 0 = north, 64 = east, clockwise.
		double fromNorth = ((player.getYRot() + 180.0) % 360.0 + 360.0) % 360.0;
		out.put((byte) Math.round(fromNorth * 256.0 / 360.0));
		out.put((byte) Math.clamp((int) Math.ceil(player.getHealth()), 0, 255));
		out.put((byte) Math.clamp(player.getFoodData().getFoodLevel(), 0, 20));
		out.put((byte) player.getInventory().getSelectedSlot());

		List<AbstractClientPlayer> others = new ArrayList<>();
		for (AbstractClientPlayer other : level.players()) {
			if (other != player && !other.isSpectator()) others.add(other);
		}
		others.sort(Comparator.comparingDouble(player::distanceToSqr));
		int count = Math.min(others.size(), MAX_PLAYERS);
		out.put((byte) count);
		for (int i = 0; i < count; i++) {
			AbstractClientPlayer other = others.get(i);
			out.putInt(fixed(other.getX())).putInt(fixed(other.getZ()));
			out.put(ascii(other.getScoreboardName(), 16));
		}
		if (protocol >= 4) light.write(out, player);
		sendStateIfNew(out);
	}

	/** The 3DS ignores a repeated STATE, so an unchanged one is only sent twice a second (as a keepalive against loss). */
	private void sendStateIfNew(ByteBuffer out) {
		byte[] now = java.util.Arrays.copyOf(out.array(), out.position());
		if (tick % 10 != 0 && java.util.Arrays.equals(now, lastState)) return;
		lastState = now;
		link.send(TYPE_STATE, now, now.length);
	}

	private static int fixed(double blocks) {
		return (int) Math.floor(blocks * 16.0);
	}

	/** Fixed-width, zero-padded ASCII; anything the 3DS font cannot show becomes '?'. */
	static byte[] ascii(String text, int width) {
		byte[] out = new byte[width];
		int n = Math.min(text.length(), width);
		for (int i = 0; i < n; i++) {
			char c = text.charAt(i);
			out[i] = (byte) (c >= 32 && c < 127 ? c : '?');
		}
		return out;
	}
}
