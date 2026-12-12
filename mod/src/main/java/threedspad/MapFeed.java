package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;

import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.levelgen.Heightmap;
import net.minecraft.world.level.material.MapColor;

/**
 * Turns the chunks around the player into vanilla-map colours (one colour byte and
 * one height byte per block column, the same colour ids and shading rules as an in-game map) and
 * streams the ones that changed. With Xaero's Minimap installed and a version 5 3DS, the chunks Xaero has drawn
 * go in Xaero's own colours instead, and its zoom, north lock and radar travel too (see {@link XaeroMap}).
 */
final class MapFeed {
	private static final int TYPE_CHUNKS = 4, TYPE_CHUNKS_RGB = 13, TYPE_MAP_STYLE = 14, TYPE_RADAR = 15;
	private static final int MAX_DOTS = 64, MAX_NAMED = 12, NAME = 16;
	private static final int RADIUS_X = 7, RADIUS_Z = 5; // chunks; the 3DS map is north-up and shows about 12.5 x 7.5
	private static final int EXAMINED_PER_TICK = 12;
	private static final int PACKETS_PER_TICK = 3;
	private static final int CHUNKS_PER_PACKET = 2;
	// An unchanged chunk is repeated in case its packet was lost: once soon, then only once a minute.
	private static final int FIRST_RESEND_TICKS = 200, RESEND_TICKS = 1200;
	private static final int CAVE_SCAN_LIMIT = 96;

	// Vanilla MapColor.Brightness ids
	private static final int LOW = 0, NORMAL = 1, HIGH = 2, LOWEST = 3;
	private static final int[] BRIGHTNESS = {180, 220, 255, 135};

	private static final int[][] OFFSETS = nearestFirst();

	private final Link link;
	// Mirrors the 3DS's 16x16 direct-mapped chunk cache, so we know exactly what it currently holds.
	private final int[] sentX = new int[256], sentZ = new int[256], sentHash = new int[256];
	private final long[] sentTick = new long[256];
	private final boolean[] sentValid = new boolean[256], sentTwice = new boolean[256];
	private int cursor;
	private final short[] rgb = new short[256];
	private byte[] lastStyle, lastRadar;
	private long styleTick, radarTick;

	MapFeed(Link link) {
		this.link = link;
	}

	void reset() {
		Arrays.fill(sentValid, false);
		cursor = 0;
		lastStyle = null;
		lastRadar = null;
	}

	/** 256 x RGB for the colour bytes produced by {@link #colours}. */
	static byte[] palette() {
		byte[] out = new byte[768];
		for (int i = 4; i < 256; i++) {
			int rgb;
			try {
				rgb = MapColor.byId(i >> 2).col;
			} catch (RuntimeException e) {
				rgb = 0;
			}
			int scale = BRIGHTNESS[i & 3];
			out[i * 3] = (byte) (((rgb >> 16) & 0xFF) * scale / 255);
			out[i * 3 + 1] = (byte) (((rgb >> 8) & 0xFF) * scale / 255);
			out[i * 3 + 2] = (byte) ((rgb & 0xFF) * scale / 255);
		}
		return out;
	}

	void tick(ClientLevel level, LocalPlayer player, int epoch, long tick) {
		XaeroMap.Terrain terrain = null;
		if (link.protocol() >= 5) {
			XaeroMap xaero = XaeroMap.get();
			XaeroMap.Style style = xaero.style();
			sendStyle(style, tick);
			if (style != null && style.radar() && tick % 2 == 0) sendRadar(xaero.radar(player), tick);
			terrain = xaero.terrain();
		}

		int pcx = player.getBlockX() >> 4, pcz = player.getBlockZ() >> 4;
		boolean ceiling = level.dimensionType().hasCeiling();
		// Under a ceiling the map follows the player's height; in steps, so climbing a stair does not resend everything.
		int playerY = ceiling ? (player.getBlockY() & ~3) + 2 : player.getBlockY();

		ByteBuffer packet = null;
		int inPacket = 0, packets = 0;

		for (int i = 0; i < EXAMINED_PER_TICK && packets < PACKETS_PER_TICK; i++) {
			int[] offset = OFFSETS[cursor];
			cursor = (cursor + 1) % OFFSETS.length;
			int cx = pcx + offset[0], cz = pcz + offset[1];

			LevelChunk chunk = level.getChunkSource().getChunk(cx, cz, ChunkStatus.FULL, false);
			if (chunk == null || chunk.isEmpty()) continue;
			LevelChunk north = level.getChunkSource().getChunk(cx, cz - 1, ChunkStatus.FULL, false);
			if (north != null && north.isEmpty()) north = null;

			byte[] colours = colours(level, chunk, north, cx, cz, ceiling, playerY);
			boolean xaeroColours = terrain != null && terrain.chunk(cx, cz, rgb);
			if (xaeroColours) {
				// Xaero's colours (RGB565) with our heights for the 3D map.
				byte[] both = new byte[768];
				for (int k = 0; k < 256; k++) {
					both[k * 2] = (byte) rgb[k];
					both[k * 2 + 1] = (byte) (rgb[k] >> 8);
				}
				System.arraycopy(colours, 256, both, 512, 256);
				colours = both;
			}
			int hash = Arrays.hashCode(colours);
			int slot = (cx & 15) | ((cz & 15) << 4);
			boolean same = sentValid[slot] && sentX[slot] == cx && sentZ[slot] == cz && sentHash[slot] == hash;
			if (same && tick - sentTick[slot] < (sentTwice[slot] ? RESEND_TICKS : FIRST_RESEND_TICKS)) continue;
			sentTwice[slot] = same;
			sentValid[slot] = true;
			sentX[slot] = cx;
			sentZ[slot] = cz;
			sentHash[slot] = hash;
			sentTick[slot] = tick;

			if (xaeroColours) {
				ByteBuffer one = ByteBuffer.allocate(3 + 8 + 768).order(ByteOrder.LITTLE_ENDIAN);
				one.putShort((short) epoch).put((byte) 1).putInt(cx).putInt(cz).put(colours);
				link.send(TYPE_CHUNKS_RGB, one.array(), one.position());
				packets++;
				continue;
			}
			if (packet == null) {
				packet = ByteBuffer.allocate(3 + CHUNKS_PER_PACKET * 520).order(ByteOrder.LITTLE_ENDIAN);
				packet.putShort((short) epoch).put((byte) 0);
			}
			packet.putInt(cx).putInt(cz).put(colours);
			if (++inPacket == CHUNKS_PER_PACKET) {
				flush(packet, inPacket);
				packet = null;
				inPacket = 0;
				packets++;
			}
		}
		if (packet != null) flush(packet, inPacket);
	}

	/** MAP STYLE (PROTOCOL.md, type 14): on change and every 5 s. Without Xaero: the 3DS map's own style. */
	private void sendStyle(XaeroMap.Style style, long tick) {
		int flags = style == null ? 0 : 1 | (style.rotate() ? 2 : 0) | (style.radar() ? 4 : 0);
		byte[] now = {(byte) flags, (byte) (style == null ? XaeroMap.ZOOM_DEFAULT : style.zoom8())};
		if (Arrays.equals(now, lastStyle) && tick - styleTick < 100) return;
		lastStyle = now;
		styleTick = tick;
		link.send(TYPE_MAP_STYLE, now, now.length);
	}

	/** RADAR (PROTOCOL.md, type 15): players first, then the nearest others; on change and every 0.5 s. */
	private void sendRadar(List<XaeroMap.Dot> dots, long tick) {
		if (dots == null) dots = List.of();
		List<XaeroMap.Dot> sorted = new ArrayList<>(dots);
		sorted.sort(Comparator.comparing((XaeroMap.Dot d) -> !d.player()).thenComparingDouble(XaeroMap.Dot::distance));
		int n = Math.min(sorted.size(), MAX_DOTS), named = 0;
		ByteBuffer out = ByteBuffer.allocate(1 + MAX_DOTS * 13 + MAX_NAMED * NAME).order(ByteOrder.LITTLE_ENDIAN);
		out.put((byte) n);
		for (int i = 0; i < n; i++) {
			XaeroMap.Dot d = sorted.get(i);
			out.putInt(d.x16()).putInt(d.z16());
			out.put((byte) (d.rgb() >> 16)).put((byte) (d.rgb() >> 8)).put((byte) d.rgb());
			out.put((byte) (d.player() ? 1 : 0));
			byte[] name = d.player() && named < MAX_NAMED ? GameFeed.ascii(d.name(), NAME) : new byte[0];
			int len = 0;
			while (len < name.length && name[len] != 0) len++;
			if (len > 0) named++;
			out.put((byte) len).put(name, 0, len);
		}
		byte[] now = Arrays.copyOf(out.array(), out.position());
		if (Arrays.equals(now, lastRadar) && tick - radarTick < 10) return;
		lastRadar = now;
		radarTick = tick;
		link.send(TYPE_RADAR, now, now.length);
	}

	private void flush(ByteBuffer packet, int count) {
		packet.put(2, (byte) count);
		link.send(TYPE_CHUNKS, packet.array(), packet.position());
	}

	private static byte[] colours(ClientLevel level, LevelChunk chunk, LevelChunk north, int cx, int cz,
			boolean ceiling, int playerY) {
		byte[] out = new byte[512]; // 256 colours, then 256 heights for the 3D map
		BlockPos.MutableBlockPos pos = new BlockPos.MutableBlockPos();
		int minY = level.getMinY();
		int baseX = cx << 4, baseZ = cz << 4;

		for (int x = 0; x < 16; x++) {
			// Height of the column just north of this strip, for the vanilla "slope" shading.
			int previous = north == null ? Integer.MIN_VALUE
					: floorY(level, north, pos, baseX + x, baseZ - 1, minY, ceiling, playerY);

			for (int z = 0; z < 16; z++) {
				int wx = baseX + x, wz = baseZ + z;
				int y = floorY(level, chunk, pos, wx, wz, minY, ceiling, playerY);
				if (y < minY) {
					previous = Integer.MIN_VALUE;
					continue; // nothing in this column
				}

				BlockState state = chunk.getBlockState(pos.set(wx, y, wz));
				MapColor colour = state.getMapColor(level, pos);
				int brightness;

				if (!state.getFluidState().isEmpty()) {
					// Water and lava: colour by the fluid, shade by depth like a vanilla map.
					int depth = 1;
					for (int yy = y - 1; yy >= minY && depth < 12; yy--) {
						if (chunk.getBlockState(pos.set(wx, yy, wz)).getFluidState().isEmpty()) break;
						depth++;
					}
					colour = state.getFluidState().createLegacyBlock().getMapColor(level, pos.set(wx, y, wz));
					double shade = depth * 0.1 + ((x + z) & 1) * 0.2;
					brightness = shade < 0.5 ? HIGH : shade > 0.9 ? LOW : NORMAL;
				} else if (previous == Integer.MIN_VALUE) {
					brightness = NORMAL;
				} else {
					double slope = (y - previous) * 4.0 / 5.0 + (((x + z) & 1) - 0.5) * 0.4;
					brightness = slope > 0.6 ? HIGH : slope < -0.6 ? LOW : NORMAL;
				}
				previous = y;

				if (colour != MapColor.NONE) out[z * 16 + x] = (byte) (colour.id * 4 + brightness);
				out[256 + z * 16 + x] = (byte) Math.clamp((y + 64) / 2, 0, 255);
			}
		}
		return out;
	}

	/**
	 * The Y of the block a map should show for this column, or minY - 1 if there is none.
	 * Under a ceiling (the Nether) the surface is the bedrock roof, so we look for the
	 * floor of the cave around the player's height instead.
	 */
	private static int floorY(ClientLevel level, LevelChunk chunk, BlockPos.MutableBlockPos pos, int wx, int wz,
			int minY, boolean ceiling, int playerY) {
		int y = chunk.getHeight(Heightmap.Types.WORLD_SURFACE, wx & 15, wz & 15);
		if (ceiling) {
			y = Math.min(y, playerY + 2);
			int limit = Math.max(minY, y - CAVE_SCAN_LIMIT);
			int start = y;
			// Inside rock: go down until the cave opens up.
			while (y > limit && !isOpen(level, chunk, pos.set(wx, y, wz))) y--;
			if (y <= limit) return start; // solid all the way: show the rock itself
		}
		while (y >= minY) {
			BlockState state = chunk.getBlockState(pos.set(wx, y, wz));
			if (state.getMapColor(level, pos) != MapColor.NONE || !state.getFluidState().isEmpty()) return y;
			y--;
		}
		return minY - 1;
	}

	private static boolean isOpen(ClientLevel level, LevelChunk chunk, BlockPos pos) {
		BlockState state = chunk.getBlockState(pos);
		return state.getMapColor(level, pos) == MapColor.NONE && state.getFluidState().isEmpty();
	}

	private static int[][] nearestFirst() {
		List<int[]> offsets = new ArrayList<>();
		for (int dx = -RADIUS_X; dx <= RADIUS_X; dx++) {
			for (int dz = -RADIUS_Z; dz <= RADIUS_Z; dz++) offsets.add(new int[] {dx, dz});
		}
		offsets.sort(Comparator.comparingInt(o -> o[0] * o[0] + o[1] * o[1]));
		return offsets.toArray(new int[0][]);
	}
}
