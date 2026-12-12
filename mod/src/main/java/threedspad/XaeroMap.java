package threedspad;

import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.player.Player;

/**
 * The 3DS map as Xaero's Minimap draws it (PROTOCOL.md, types 13-15). Optional and not compiled against: everything
 * goes through reflection, written against version 26.6 (fabric, 26.3). If anything is missing the integration
 * switches itself off with one log line and the map falls back to its own vanilla-map look.
 *
 * Nothing is re-implemented: the block colours are read from the tiles Xaero's own map writer keeps for the chunks
 * around the player, so every setting that changes what Xaero draws (block colours, biome blending, terrain depth,
 * slopes, lighting, cave mode and its depth, flowers, redstone, transparency, light overlay...) changes the 3DS
 * map the same way, the moment Xaero rewrites a tile. The radar dots are Xaero's own radar lists (already filtered
 * by its categories, height limits, entity counts and server rules) in its own colours; zoom and north lock are
 * its effective settings. All of it is read again every tick, so a change in Xaero's settings needs no restart.
 */
final class XaeroMap {
	/** Map pixels per block x 8 on the 3DS (16 = 2 px per block, the map's own zoom). */
	static final int ZOOM_DEFAULT = 16, ZOOM_MAX = 96;

	/** What the 3DS map shows of Xaero's settings (PROTOCOL.md, type 14). */
	record Style(boolean rotate, int zoom8, boolean radar) {}

	/** One radar dot: a 1/16-block position, Xaero's colour for it, and a name for players. */
	record Dot(int x16, int z16, int rgb, boolean player, String name, double distance) {}

	private static XaeroMap instance;

	private boolean available, failed;
	// configuration: HudMod.INSTANCE.getHudConfigs().getClientConfigManager().getEffective(option)
	private Class<?> hudModClass;
	private Method getHudConfigs, getClientConfigManager, getEffective, getSupportMods, shouldUseWorldMapChunks;
	private Object optNorthLocked, optLighting, optDisplayMinimap, optDisplayRadar, optWaypointsOnMinimap, optWaypointMaxDistance,
			optDeathpoints, optTemporaryGlobal;
	// map data: BuiltInHudModules.MINIMAP.getCurrentSession().getProcessor().getMinimapWriter()...
	private Object minimapModule;
	private Method getCurrentSession, getProcessor, getTargetZoom, getMinimapWriter, getRenderer, getSunBrightness;
	private Method getLoadedBlocks, getLoadedMapChunkX, getLoadedMapChunkZ, getLoadedLevels, isLoadedNonWorldMap;
	private Method getTile, tileHasSomething, tileHasTerrain, getRed, getGreen, getBlue;
	// radar: session.getRadarSession().getState().getRadarLists()
	private Method getRadarSession, getRadarState, getRadarLists, listGetEffective, listGetEntities, getColorHelper,
			getFallbackColor, getEntityColor, radarColorFromIndex;
	private Object settingColor;
	// waypoints: session.getWaypointSession().getCollector().collect(list)
	private Method getWaypointSession, getCollector, collect, wpVisibility, wpPurpose, purposeIsDeath, wpDestination,
			wpGlobal, wpTemporary;
	private Object visibilityWorldMapLocal, visibilityWorldMapGlobal;

	/** The one bridge (Xaero's state is global, so is this). */
	static synchronized XaeroMap get() {
		if (instance == null) instance = new XaeroMap();
		return instance;
	}

	private XaeroMap() {
		if (!FabricLoader.getInstance().isModLoaded("xaerominimap")) return;
		try {
			hudModClass = Class.forName("xaero.common.HudMod");
			getHudConfigs = hudModClass.getMethod("getHudConfigs");
			getSupportMods = hudModClass.getMethod("getSupportMods");
			shouldUseWorldMapChunks = Class.forName("xaero.common.mods.SupportMods").getMethod("shouldUseWorldMapChunks");
			getClientConfigManager = Class.forName("xaero.lib.common.config.channel.ConfigChannel").getMethod("getClientConfigManager");
			Class<?> option = Class.forName("xaero.lib.common.config.option.ConfigOption");
			getEffective = Class.forName("xaero.lib.client.config.ClientConfigManager").getMethod("getEffective", option);
			Class<?> options = Class.forName("xaero.hud.minimap.common.config.option.MinimapProfiledConfigOptions");
			optNorthLocked = options.getField("NORTH_LOCKED").get(null);
			optLighting = options.getField("LIGHTING").get(null);
			optDisplayMinimap = options.getField("DISPLAY_MINIMAP").get(null);
			optDisplayRadar = options.getField("DISPLAY_RADAR").get(null);
			optWaypointsOnMinimap = options.getField("WAYPOINTS_ON_MINIMAP").get(null);
			optWaypointMaxDistance = options.getField("WAYPOINT_MAX_DISTANCE").get(null);
			optDeathpoints = options.getField("DEATHPOINTS").get(null);
			optTemporaryGlobal = options.getField("TEMPORARY_WAYPOINTS_GLOBAL").get(null);

			minimapModule = Class.forName("xaero.hud.minimap.BuiltInHudModules").getField("MINIMAP").get(null);
			getCurrentSession = minimapModule.getClass().getMethod("getCurrentSession");
			Class<?> session = Class.forName("xaero.hud.minimap.module.MinimapSession");
			getProcessor = session.getMethod("getProcessor");
			Class<?> processor = Class.forName("xaero.common.minimap.MinimapProcessor");
			getTargetZoom = processor.getMethod("getTargetZoom");
			getMinimapWriter = processor.getMethod("getMinimapWriter");
			getRenderer = processor.getMethod("getRenderer");
			getSunBrightness = Class.forName("xaero.common.minimap.render.MinimapRenderer")
					.getMethod("getSunBrightness", processor, boolean.class);
			Class<?> writer = Class.forName("xaero.common.minimap.write.MinimapWriter");
			getLoadedBlocks = writer.getMethod("getLoadedBlocks");
			getLoadedMapChunkX = writer.getMethod("getLoadedMapChunkX");
			getLoadedMapChunkZ = writer.getMethod("getLoadedMapChunkZ");
			getLoadedLevels = writer.getMethod("getLoadedLevels");
			isLoadedNonWorldMap = writer.getMethod("isLoadedNonWorldMap");
			getTile = Class.forName("xaero.common.minimap.region.MinimapChunk").getMethod("getTile", int.class, int.class);
			Class<?> tile = Class.forName("xaero.common.minimap.region.MinimapTile");
			tileHasSomething = tile.getMethod("isHasSomething");
			tileHasTerrain = tile.getMethod("hasTerrain");
			getRed = tile.getMethod("getRed", int.class, int.class, int.class);
			getGreen = tile.getMethod("getGreen", int.class, int.class, int.class);
			getBlue = tile.getMethod("getBlue", int.class, int.class, int.class);

			getRadarSession = session.getMethod("getRadarSession");
			Class<?> radarSession = Class.forName("xaero.hud.minimap.radar.RadarSession");
			getRadarState = radarSession.getMethod("getState");
			getColorHelper = radarSession.getMethod("getColorHelper");
			getRadarLists = Class.forName("xaero.hud.minimap.radar.state.RadarState").getMethod("getRadarLists");
			Class<?> list = Class.forName("xaero.hud.minimap.radar.state.RadarList");
			Class<?> setting = Class.forName("xaero.hud.category.setting.ObjectCategorySetting");
			listGetEffective = list.getMethod("getEffective", setting);
			listGetEntities = list.getMethod("getEntities");
			settingColor = Class.forName("xaero.hud.minimap.radar.category.setting.EntityRadarCategorySettings")
					.getField("COLOR").get(null);
			Class<?> radarColor = Class.forName("xaero.hud.minimap.radar.color.RadarColor");
			radarColorFromIndex = radarColor.getMethod("fromIndex", int.class);
			Class<?> colorHelper = Class.forName("xaero.hud.minimap.radar.color.RadarColorHelper");
			getFallbackColor = colorHelper.getMethod("getFallbackColor", list);
			getEntityColor = colorHelper.getMethod("getEntityColor", Entity.class, float.class, boolean.class, int.class,
					int.class, boolean.class, radarColor, radarColor);

			getWaypointSession = session.getMethod("getWaypointSession");
			getCollector = Class.forName("xaero.hud.minimap.waypoint.WaypointSession").getMethod("getCollector");
			collect = Class.forName("xaero.hud.minimap.waypoint.WaypointCollector").getMethod("collect", List.class);
			Class<?> waypoint = Class.forName("xaero.common.minimap.waypoints.Waypoint");
			wpVisibility = waypoint.getMethod("getVisibility");
			wpPurpose = waypoint.getMethod("getPurpose");
			wpDestination = waypoint.getMethod("isDestination");
			wpGlobal = waypoint.getMethod("isGlobal");
			wpTemporary = waypoint.getMethod("isTemporary");
			purposeIsDeath = Class.forName("xaero.hud.minimap.waypoint.WaypointPurpose").getMethod("isDeath");
			Class<?> visibility = Class.forName("xaero.hud.minimap.waypoint.WaypointVisibilityType");
			visibilityWorldMapLocal = visibility.getField("WORLD_MAP_LOCAL").get(null);
			visibilityWorldMapGlobal = visibility.getField("WORLD_MAP_GLOBAL").get(null);
			available = true;
			ThreeDSPadClient.LOGGER.info("Xaero's Minimap found: the 3DS map follows its look and settings");
		} catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
			ThreeDSPadClient.LOGGER.warn("Xaero's Minimap is installed but its map settings could not be reached (another version?)", e);
		}
	}

	boolean available() {
		return available && !failed;
	}

	private Object configs() throws ReflectiveOperationException {
		Object mod = hudModClass.getField("INSTANCE").get(null);
		return mod == null ? null : getClientConfigManager.invoke(getHudConfigs.invoke(mod));
	}

	/** An option's effective value (the player's profile, overridden where the server enforces one), or null. */
	private Object effective(Object configs, Object option) throws ReflectiveOperationException {
		return configs == null ? null : getEffective.invoke(configs, option);
	}

	private static boolean bool(Object value, boolean def) {
		return value instanceof Boolean b ? b : def;
	}

	private Object session() throws ReflectiveOperationException {
		return getCurrentSession.invoke(minimapModule);
	}

	/** Zoom, north lock and whether the radar replaces the plain player list; null when Xaero cannot say right now. */
	Style style() {
		if (!available()) return null;
		try {
			Object session = session();
			Object configs = configs();
			if (session == null || configs == null) return null;
			Object processor = getProcessor.invoke(session);
			if (processor == null) return null;
			boolean rotate = !bool(effective(configs, optNorthLocked), true);
			// Xaero's zoom (1-5, 0.5 with "further zoom-out", times the cave zoom; 1 = its default) as 3DS pixels
			// per block x 8. The 3DS cannot show more than 16 x 16 chunks, so it never zooms out past its own 2 px.
			double zoom = (double) getTargetZoom.invoke(processor);
			int zoom8 = (int) Math.clamp(Math.round(zoom * ZOOM_DEFAULT), ZOOM_DEFAULT, ZOOM_MAX);
			return new Style(rotate, zoom8, true);
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return null;
		}
	}

	/**
	 * Xaero's map tiles for this tick: the loaded area, the light level to show (lighting follows the time of day
	 * as on the PC) and whether the tiles are current at all. null = use the 3DS map's own colours.
	 */
	Terrain terrain() {
		if (!available()) return null;
		try {
			Object session = session();
			Object configs = configs();
			if (session == null || configs == null) return null;
			// With the minimap hidden its writer stops; with Xaero's World Map drawing the minimap the writer's
			// tiles are not what is shown. Either way the tiles may be stale: fall back.
			if (!bool(effective(configs, optDisplayMinimap), true)) return null;
			Object processor = getProcessor.invoke(session);
			if (processor == null) return null;
			Object writer = getMinimapWriter.invoke(processor);
			if (writer == null) return null;
			Object mod = hudModClass.getField("INSTANCE").get(null);
			Object support = mod == null ? null : getSupportMods.invoke(mod);
			if (support != null && (boolean) shouldUseWorldMapChunks.invoke(support) && !(boolean) isLoadedNonWorldMap.invoke(writer)) return null;
			Object[][] blocks = (Object[][]) getLoadedBlocks.invoke(writer);
			if (blocks == null || blocks.length == 0) return null;
			int levels = (int) getLoadedLevels.invoke(writer);
			int level = 0;
			if (levels > 1) {
				// As MinimapRenderer picks the texture to draw.
				Object renderer = getRenderer.invoke(processor);
				boolean lighting = bool(effective(configs, optLighting), false);
				float sun = renderer == null ? 1f : (float) getSunBrightness.invoke(renderer, processor, lighting);
				level = Math.clamp((int) ((1f - Math.min(1f, sun)) * (levels - 1)), 0, levels - 1);
			}
			return new Terrain(blocks, (int) getLoadedMapChunkX.invoke(writer), (int) getLoadedMapChunkZ.invoke(writer), level);
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return null;
		}
	}

	/** Xaero's tiles as loaded this tick. One tile is one 16 x 16 Minecraft chunk; one MinimapChunk is 4 x 4 tiles. */
	final class Terrain {
		private final Object[][] blocks;
		private final int mapX, mapZ, level;

		private Terrain(Object[][] blocks, int mapX, int mapZ, int level) {
			this.blocks = blocks;
			this.mapX = mapX;
			this.mapZ = mapZ;
			this.level = level;
		}

		/** Fills rgb565 (index z * 16 + x) with Xaero's colours for chunk cx, cz; false if Xaero has no tile for it. */
		boolean chunk(int cx, int cz, short[] rgb565) {
			int ix = (cx >> 2) - mapX, iz = (cz >> 2) - mapZ;
			if (ix < 0 || iz < 0 || ix >= blocks.length || blocks[ix] == null || iz >= blocks[ix].length) return false;
			Object region = blocks[ix][iz];
			if (region == null) return false;
			try {
				Object tile = getTile.invoke(region, cx & 3, cz & 3);
				if (tile == null || !((boolean) tileHasSomething.invoke(tile) || (boolean) tileHasTerrain.invoke(tile))) return false;
				for (int x = 0; x < 16; x++) {
					for (int z = 0; z < 16; z++) {
						int r = (int) getRed.invoke(tile, level, x, z), g = (int) getGreen.invoke(tile, level, x, z),
								b = (int) getBlue.invoke(tile, level, x, z);
						int c = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
						rgb565[z * 16 + x] = (short) (c == 0 ? 1 : c); // 0 means "nothing here" on the wire
					}
				}
				return true;
			} catch (InvocationTargetException e) {
				return false; // a tile being rebuilt (another light level count): try again next time
			} catch (ReflectiveOperationException | RuntimeException e) {
				fail(e);
				return false;
			}
		}
	}

	/** The entities Xaero's radar shows right now (players first), with its colour for each; null = unknown. */
	List<Dot> radar(Player self) {
		if (!available()) return null;
		try {
			Object session = session();
			Object configs = configs();
			if (session == null || configs == null) return null;
			List<Dot> out = new ArrayList<>();
			// Its lists are also filled for Xaero's World Map radar: the minimap's own switch decides.
			if (!bool(effective(configs, optDisplayRadar), true)) return out;
			Object radar = getRadarSession.invoke(session);
			if (radar == null) return null;
			Object helper = getColorHelper.invoke(radar);
			for (Object list : (Iterable<?>) getRadarLists.invoke(getRadarState.invoke(radar))) {
				Object setting = listGetEffective.invoke(list, settingColor);
				int index = setting instanceof Number n ? n.intValue() : -1;
				Object colour = radarColorFromIndex.invoke(null, index);
				Object fallback = getFallbackColor.invoke(helper, list);
				for (Object o : (Iterable<?>) listGetEntities.invoke(list)) {
					if (!(o instanceof Entity e) || e == self || e.isRemoved()) continue;
					// No height fade: the same colour Xaero gives a dot level with the player.
					int rgb = (int) getEntityColor.invoke(helper, e, 0f, false, 0, 0, false, colour, fallback) & 0xFFFFFF;
					boolean player = e instanceof Player;
					String name = player ? ((Player) e).getScoreboardName() : "";
					out.add(new Dot((int) Math.floor(e.getX() * 16.0), (int) Math.floor(e.getZ() * 16.0), rgb, player, name,
							e.distanceToSqr(self)));
				}
			}
			return out;
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return null;
		}
	}

	/** Waypoint rules for the 3DS map, as Xaero applies them on its minimap. */
	record WaypointRules(boolean shown, double maxDistance, boolean deathpoints, boolean temporaryGlobal) {}

	WaypointRules waypointRules() {
		if (!available()) return null;
		try {
			Object configs = configs();
			if (configs == null) return null;
			Object max = effective(configs, optWaypointMaxDistance);
			return new WaypointRules(bool(effective(configs, optWaypointsOnMinimap), true),
					max instanceof Number n ? n.doubleValue() : 0, bool(effective(configs, optDeathpoints), true),
					bool(effective(configs, optTemporaryGlobal), false));
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return null;
		}
	}

	/**
	 * The waypoints Xaero's minimap would draw (its collector: the current set or all sets, as set, plus third-party
	 * and custom ones), filtered like its minimap renderer: no disabled ones, none meant for the world map only, no
	 * deathpoints unless shown, none further than the maximum distance unless global, a destination or a deathpoint.
	 * null = Xaero cannot say right now.
	 */
	List<Object> waypoints(Player self, Method x, Method y, Method z, Method disabled) {
		if (!available()) return null;
		try {
			WaypointRules rules = waypointRules();
			Object session = session();
			if (rules == null || session == null) return null;
			List<Object> out = new ArrayList<>();
			if (!rules.shown()) return out;
			List<Object> all = new ArrayList<>();
			collect.invoke(getCollector.invoke(getWaypointSession.invoke(session)), all);
			for (Object w : all) {
				if ((boolean) disabled.invoke(w)) continue;
				Object visibility = wpVisibility.invoke(w);
				if (visibility == visibilityWorldMapLocal || visibility == visibilityWorldMapGlobal) continue;
				Object purpose = wpPurpose.invoke(w);
				boolean death = purpose != null && (boolean) purposeIsDeath.invoke(purpose);
				if (death && !rules.deathpoints()) continue;
				boolean always = death || (boolean) wpDestination.invoke(w) || (boolean) wpGlobal.invoke(w)
						|| ((boolean) wpTemporary.invoke(w) && rules.temporaryGlobal());
				if (!always && rules.maxDistance() > 0) {
					double dx = (int) x.invoke(w) + 0.5 - self.getX(), dy = (int) y.invoke(w) - self.getY(),
							dz = (int) z.invoke(w) + 0.5 - self.getZ();
					if (Math.sqrt(dx * dx + dy * dy + dz * dz) > rules.maxDistance()) continue;
				}
				out.add(w);
			}
			return out;
		} catch (ReflectiveOperationException | RuntimeException e) {
			fail(e);
			return null;
		}
	}

	private void fail(Exception e) {
		if (failed) return;
		failed = true;
		ThreeDSPadClient.LOGGER.warn("Xaero's Minimap settings stopped reaching the 3DS map; it shows its own look again", e);
	}
}
