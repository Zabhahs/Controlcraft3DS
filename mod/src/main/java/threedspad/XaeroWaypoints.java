package threedspad;

import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.player.LocalPlayer;

/**
 * Xaero's Minimap waypoints on the 3DS map (PROTOCOL.md, type 12), and new ones made there (action 8). Xaero's
 * Minimap is optional and not compiled against: everything goes through reflection, written against version
 * 26.6 (fabric, 26.3). If anything is missing the feature switches itself off with one log line.
 *
 * Path: BuiltInHudModules.MINIMAP.getCurrentSession() -> getWorldManager().getCurrentWorld()
 * -> getCurrentWaypointSet().getWaypoints(); saving: session.getWorldManagerIO().saveWorld(world).
 */
final class XaeroWaypoints {
	private static final int TYPE_WAYPOINTS = 12;
	private static final int MAX = 32, RECORD = 32;

	private final Link link;
	private boolean available, failed;
	private Object minimapModule;
	private Method getCurrentSession, getWorldManager, getCurrentWorld, getCurrentWaypointSet, getWaypoints, addWaypoint,
			getWorldManagerIO, saveWorld;
	private Method wpX, wpY, wpZ, wpName, wpSymbol, wpColor, wpDisabled, wpTemporary, colorHex;
	private Constructor<?> newWaypoint;
	private Object[] colors;
	private byte[] lastSent = new byte[0];
	private long sentTick;

	XaeroWaypoints(Link link) {
		this.link = link;
		if (!FabricLoader.getInstance().isModLoaded("xaerominimap")) return;
		try {
			Class<?> modules = Class.forName("xaero.hud.minimap.BuiltInHudModules");
			minimapModule = modules.getField("MINIMAP").get(null);
			getCurrentSession = minimapModule.getClass().getMethod("getCurrentSession");
			Class<?> session = Class.forName("xaero.hud.minimap.module.MinimapSession");
			getWorldManager = session.getMethod("getWorldManager");
			getWorldManagerIO = session.getMethod("getWorldManagerIO");
			Class<?> manager = Class.forName("xaero.hud.minimap.world.MinimapWorldManager");
			getCurrentWorld = manager.getMethod("getCurrentWorld");
			Class<?> world = Class.forName("xaero.hud.minimap.world.MinimapWorld");
			getCurrentWaypointSet = world.getMethod("getCurrentWaypointSet");
			saveWorld = Class.forName("xaero.hud.minimap.world.io.MinimapWorldManagerIO").getMethod("saveWorld", world);
			Class<?> set = Class.forName("xaero.hud.minimap.waypoint.set.WaypointSet");
			getWaypoints = set.getMethod("getWaypoints");
			Class<?> waypoint = Class.forName("xaero.common.minimap.waypoints.Waypoint");
			addWaypoint = set.getMethod("add", waypoint);
			wpX = waypoint.getMethod("getX");
			wpY = waypoint.getMethod("getY");
			wpZ = waypoint.getMethod("getZ");
			wpName = waypoint.getMethod("getName");
			wpSymbol = waypoint.getMethod("getSymbol");
			wpColor = waypoint.getMethod("getWaypointColor");
			wpDisabled = waypoint.getMethod("isDisabled");
			wpTemporary = waypoint.getMethod("isTemporary");
			Class<?> color = Class.forName("xaero.hud.minimap.waypoint.WaypointColor");
			colorHex = color.getMethod("getHex");
			colors = color.getEnumConstants();
			newWaypoint = waypoint.getConstructor(int.class, int.class, int.class, String.class, String.class, color);
			available = true;
			ThreeDSPadClient.LOGGER.info("Xaero's Minimap found: its waypoints are shown on the 3DS");
		} catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
			ThreeDSPadClient.LOGGER.warn("Xaero's Minimap is installed but its waypoints could not be reached (another version?)", e);
		}
	}

	boolean available() {
		return available && !failed;
	}

	void reset() {
		lastSent = new byte[0];
	}

	/** The current world's waypoint set, or null if Xaero has none right now (title screen, loading). */
	private Object currentSet(Object[] worldOut) throws ReflectiveOperationException {
		Object session = getCurrentSession.invoke(minimapModule);
		if (session == null) return null;
		Object manager = getWorldManager.invoke(session);
		Object world = manager == null ? null : getCurrentWorld.invoke(manager);
		if (world == null) return null;
		if (worldOut != null) {
			worldOut[0] = world;
			worldOut[1] = session;
		}
		return getCurrentWaypointSet.invoke(world);
	}

	void tick(LocalPlayer player, long tick) {
		if (!available() || tick % 20 != 0) return;
		byte[] now;
		try {
			now = encode(player);
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return;
		}
		// On change, and every 10 s against loss.
		if (Arrays.equals(now, lastSent) && tick - sentTick < 200) return;
		lastSent = now;
		sentTick = tick;
		link.send(TYPE_WAYPOINTS, now, now.length);
	}

	/**
	 * The nearest 32 waypoints Xaero's minimap shows, as its own settings choose them (see
	 * {@link XaeroMap#waypoints}); if those cannot be read, the enabled, permanent ones of the current set
	 * (PROTOCOL.md, type 12).
	 */
	private byte[] encode(LocalPlayer player) throws ReflectiveOperationException {
		record Wp(int x, int y, int z, int rgb, String symbol, String name, double d) {}
		List<Wp> list = new ArrayList<>();
		List<?> shown = XaeroMap.get().waypoints(player, wpX, wpY, wpZ, wpDisabled);
		Object set = shown == null ? currentSet(null) : null;
		if (shown != null || set != null) {
			for (Object w : shown != null ? shown : (Iterable<?>) getWaypoints.invoke(set)) {
				if (shown == null && ((boolean) wpDisabled.invoke(w) || (boolean) wpTemporary.invoke(w))) continue;
				int x = (int) wpX.invoke(w), y = (int) wpY.invoke(w), z = (int) wpZ.invoke(w);
				Object color = wpColor.invoke(w);
				int rgb = color == null ? 0xFFFFFF : (int) colorHex.invoke(color);
				String name = String.valueOf(wpName.invoke(w)), symbol = String.valueOf(wpSymbol.invoke(w));
				double dx = x + 0.5 - player.getX(), dz = z + 0.5 - player.getZ();
				list.add(new Wp(x, y, z, rgb, symbol, name, dx * dx + dz * dz));
			}
		}
		list.sort((a, b) -> Double.compare(a.d(), b.d()));
		int n = Math.min(list.size(), MAX);
		// The nearest ones, in a fixed order: walking around does not change the packet (or redraw the 3DS)
		// unless the set itself changes.
		list = new ArrayList<>(list.subList(0, n));
		list.sort(java.util.Comparator.comparingInt(Wp::x).thenComparingInt(Wp::z).thenComparingInt(Wp::y).thenComparing(Wp::name));
		ByteBuffer out = ByteBuffer.allocate(1 + n * RECORD).order(ByteOrder.LITTLE_ENDIAN);
		out.put((byte) n);
		for (int i = 0; i < n; i++) {
			Wp w = list.get(i);
			out.putInt(w.x()).putInt(w.z()).putShort((short) Math.clamp(w.y(), Short.MIN_VALUE, Short.MAX_VALUE));
			out.put((byte) (w.rgb() >> 16)).put((byte) (w.rgb() >> 8)).put((byte) w.rgb());
			out.put(GameFeed.ascii(w.symbol(), 3)).put(GameFeed.ascii(w.name(), 16));
		}
		return out.array();
	}

	/** A waypoint made on the 3DS: added to the current set and saved, like one made with Xaero's own key. */
	void create(LocalPlayer player, Link.Action action) {
		if (!available() || player == null) return;
		String name = action.text() == null ? "" : action.text().strip();
		if (name.isEmpty()) name = "Waypoint";
		StringBuilder clean = new StringBuilder();
		for (char c : name.toCharArray()) clean.append(c < 32 || c == 127 || c == 167 || c == ':' ? ' ' : c);
		name = clean.toString().strip();
		if (name.isEmpty()) name = "Waypoint";
		String symbol = name.substring(0, name.offsetByCodePoints(0, 1)).toUpperCase();
		// Height: the surface there if that chunk is loaded, else the player's own.
		int x = action.x(), z = action.z(), y = player.getBlockY();
		var level = player.level();
		if (level.hasChunk(x >> 4, z >> 4)) {
			y = level.getHeight(net.minecraft.world.level.levelgen.Heightmap.Types.MOTION_BLOCKING, x, z);
		}
		try {
			Object[] ws = new Object[2];
			Object set = currentSet(ws);
			if (set == null) return;
			Object color = colors[Math.floorMod(x * 31 + z, colors.length)];
			Object waypoint = newWaypoint.newInstance(x, y, z, name, symbol, color);
			addWaypoint.invoke(set, waypoint);
			Object io = getWorldManagerIO.invoke(ws[1]);
			if (io != null) saveWorld.invoke(io, ws[0]);
			lastSent = new byte[0];   // show it on the 3DS at once
			ThreeDSPadClient.LOGGER.info("Waypoint \"{}\" made on the 3DS at {} {} {}", name, x, y, z);
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
		}
	}

	private void fail(Exception e) {
		if (failed) return;
		failed = true;
		ThreeDSPadClient.LOGGER.warn("Xaero's Minimap waypoints stopped working on the 3DS", e);
	}
}
