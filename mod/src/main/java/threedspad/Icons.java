package threedspad;

import java.awt.image.BufferedImage;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;
import java.util.Optional;

import javax.imageio.ImageIO;

import net.minecraft.client.Minecraft;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.state.BlockState;

/**
 * 16x16 inventory icons for the 3DS, built from the game's own textures (so
 * resource packs apply). Flat items use their item texture; full blocks are
 * drawn as the familiar three-sided cube from their block textures.
 *
 * This reads texture files by naming convention rather than running the real
 * item renderer, so a few items (chests, banners, heads, shields...) fall back
 * to a plain placeholder tile.
 */
final class Icons {
	record Icon(byte[] rgba, String name) {}

	private static final int SIZE = 16;
	private static final String[] SHAPE_SUFFIXES = {
		"_slab", "_stairs", "_wall", "_fence_gate", "_fence", "_pressure_plate", "_button", "_carpet", "_pane"
	};

	/** Blocks drawn by entity renderers have no block texture of their own; borrow the closest one. */
	private static final Map<String, String> ENTITY_BLOCK_TEXTURES = Map.of(
		"chest", "oak_planks",
		"trapped_chest", "oak_planks",
		"ender_chest", "obsidian"
	);

	private final Map<Integer, Icon> cache = new HashMap<>();

	void clear() {
		cache.clear();
	}

	Icon get(Minecraft mc, int itemId) {
		return cache.computeIfAbsent(itemId, id -> build(mc, id));
	}

	private static Icon build(Minecraft mc, int itemId) {
		try {
			Item item = BuiltInRegistries.ITEM.byId(itemId);
			Identifier key = BuiltInRegistries.ITEM.getKey(item);
			String name = new ItemStack(item).getHoverName().getString();
			return new Icon(toBytes(render(mc, item, key)), name);
		} catch (Exception e) {
			ThreeDSPadClient.LOGGER.warn("Could not build an icon for item {}", itemId, e);
			return new Icon(toBytes(placeholder()), "?");
		}
	}

	private static int[] render(Minecraft mc, Item item, Identifier key) {
		String ns = key.getNamespace(), path = key.getPath();

		BufferedImage flat = load(mc, ns, "item/" + path);
		if (flat != null) return scale(flat, path);

		if (item instanceof BlockItem blockItem) {
			BlockState state = blockItem.getBlock().defaultBlockState();
			Identifier blockKey = BuiltInRegistries.BLOCK.getKey(blockItem.getBlock());
			ns = blockKey.getNamespace();
			String block = blockKey.getPath();

			boolean cube;
			try {
				cube = state.isCollisionShapeFullBlock(EmptyBlockGetter.INSTANCE, BlockPos.ZERO);
			} catch (RuntimeException e) {
				cube = false;
			}

			String alias = ENTITY_BLOCK_TEXTURES.get(block);
			if (alias != null) {
				BufferedImage planks = first(mc, "minecraft", alias);
				if (planks != null) return cube(scale(planks, alias), scale(planks, alias));
			}

			for (String base : baseNames(block)) {
				BufferedImage top = first(mc, ns, base + "_top", base, base + "_end", base + "_side");
				BufferedImage side = first(mc, ns, base + "_front", base + "_side", base, base + "_top");
				if (top == null || side == null) continue;
				if (cube) return cube(scale(top, base), scale(side, base));
				BufferedImage face = first(mc, ns, base, base + "_front", base + "_side", base + "_top");
				return scale(face != null ? face : side, base);
			}

			// No texture we can find by name: a plain cube in the colour the block has on maps.
			try {
				int rgb = state.getMapColor(EmptyBlockGetter.INSTANCE, BlockPos.ZERO).col;
				if (rgb != 0) {
					int[] face = new int[SIZE * SIZE];
					java.util.Arrays.fill(face, 0xFF000000 | rgb);
					return cube(face, face);
				}
			} catch (RuntimeException ignored) {
				// fall through to the placeholder
			}
		}
		return placeholder();
	}

	/** "oak_slab" has no texture of its own; it borrows "oak_planks". */
	private static String[] baseNames(String block) {
		for (String suffix : SHAPE_SUFFIXES) {
			if (block.endsWith(suffix)) {
				String stem = block.substring(0, block.length() - suffix.length());
				return new String[] {block, stem, stem + "s", stem + "_planks", stem + "_block"};
			}
		}
		return new String[] {block, block + "_0", block + "_stage0"};
	}

	private static BufferedImage first(Minecraft mc, String ns, String... names) {
		for (String name : names) {
			BufferedImage image = load(mc, ns, "block/" + name);
			if (image != null) return image;
		}
		return null;
	}

	private static BufferedImage load(Minecraft mc, String ns, String path) {
		try {
			Optional<Resource> resource = mc.getResourceManager()
					.getResource(Identifier.fromNamespaceAndPath(ns, "textures/" + path + ".png"));
			if (resource.isEmpty()) return null;
			try (InputStream in = resource.get().open()) {
				return ImageIO.read(in);
			}
		} catch (Exception e) {
			return null;
		}
	}

	/** Nearest-neighbour to 16x16 ARGB, using the first frame of animated textures, with foliage tinted. */
	private static int[] scale(BufferedImage image, String name) {
		int frame = Math.min(image.getWidth(), image.getHeight());
		int[] out = new int[SIZE * SIZE];
		boolean grey = true;
		for (int y = 0; y < SIZE; y++) {
			for (int x = 0; x < SIZE; x++) {
				int argb = image.getRGB(x * frame / SIZE, y * frame / SIZE);
				out[y * SIZE + x] = argb;
				if ((argb >>> 24) != 0) {
					int r = (argb >> 16) & 0xFF, g = (argb >> 8) & 0xFF, b = argb & 0xFF;
					if (Math.abs(r - g) > 6 || Math.abs(g - b) > 6) grey = false;
				}
			}
		}
		// Grass and leaves ship as greyscale and are coloured by biome in game; use a plains-like green.
		if (grey) {
			int tint = name.contains("leaves") || name.contains("vine") ? 0x59AE30
					: name.contains("grass") || name.contains("fern") || name.contains("lily_pad") ? 0x7CBD6B
					: -1;
			if (tint != -1) {
				for (int i = 0; i < out.length; i++) out[i] = multiply(out[i], tint);
			}
		}
		return out;
	}

	/** The inventory look of a block: top face plus two shaded sides. */
	private static int[] cube(int[] top, int[] side) {
		int[] out = new int[SIZE * SIZE];
		// Each texel is splatted at 4x4 sub-positions so the sheared faces have no holes.
		for (int v4 = 0; v4 < SIZE * 4; v4++) {
			for (int u4 = 0; u4 < SIZE * 4; u4++) {
				double u = u4 / 4.0, v = v4 / 4.0;
				int tu = u4 / 4, tv = v4 / 4;
				plot(out, 1 + u * 7 / 16, 4 + u * 3.5 / 16 + v * 8 / 16, shade(side[tv * SIZE + tu], 0.80));
				plot(out, 8 + u * 7 / 16, 7.5 - u * 3.5 / 16 + v * 8 / 16, shade(side[tv * SIZE + tu], 0.62));
			}
		}
		for (int v4 = 0; v4 < SIZE * 4; v4++) {
			for (int u4 = 0; u4 < SIZE * 4; u4++) {
				double u = u4 / 4.0, v = v4 / 4.0;
				plot(out, 8 + (u - v) * 7 / 16, 0.5 + (u + v) * 3.5 / 16, top[(v4 / 4) * SIZE + (u4 / 4)]);
			}
		}
		return out;
	}

	private static void plot(int[] out, double x, double y, int argb) {
		int px = (int) x, py = (int) y;
		if ((argb >>> 24) < 128 || px < 0 || py < 0 || px >= SIZE || py >= SIZE) return;
		out[py * SIZE + px] = argb | 0xFF000000;
	}

	private static int shade(int argb, double factor) {
		int r = (int) (((argb >> 16) & 0xFF) * factor), g = (int) (((argb >> 8) & 0xFF) * factor);
		int b = (int) ((argb & 0xFF) * factor);
		return (argb & 0xFF000000) | (r << 16) | (g << 8) | b;
	}

	private static int multiply(int argb, int tint) {
		int r = ((argb >> 16) & 0xFF) * ((tint >> 16) & 0xFF) / 255;
		int g = ((argb >> 8) & 0xFF) * ((tint >> 8) & 0xFF) / 255;
		int b = (argb & 0xFF) * (tint & 0xFF) / 255;
		return (argb & 0xFF000000) | (r << 16) | (g << 8) | b;
	}

	private static int[] placeholder() {
		int[] out = new int[SIZE * SIZE];
		for (int y = 2; y < 14; y++) {
			for (int x = 2; x < 14; x++) {
				boolean edge = x == 2 || y == 2 || x == 13 || y == 13;
				out[y * SIZE + x] = edge ? 0xFF373737 : 0xFF9A9A9A;
			}
		}
		return out;
	}

	private static byte[] toBytes(int[] argb) {
		byte[] out = new byte[SIZE * SIZE * 4];
		for (int i = 0; i < argb.length; i++) {
			out[i * 4] = (byte) (argb[i] >> 16);
			out[i * 4 + 1] = (byte) (argb[i] >> 8);
			out[i * 4 + 2] = (byte) argb[i];
			out[i * 4 + 3] = (byte) (argb[i] >>> 24);
		}
		return out;
	}
}
