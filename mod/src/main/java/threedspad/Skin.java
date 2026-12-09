package threedspad;

import java.awt.image.BufferedImage;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.Optional;

import javax.imageio.ImageIO;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import net.minecraft.client.Minecraft;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;

/**
 * The GUI textures of the resource packs in use, composed into the fixed
 * 128x96 atlas described in PROTOCOL.md (type 8) so the 3DS can draw buttons,
 * slots, tooltips, hearts and backgrounds the way the PC does.
 */
final class Skin {
	static final int WIDTH = 128, HEIGHT = 96, PARTS = 48;

	private record Sprite(BufferedImage image, int left, int top, int right, int bottom, boolean stretch) {}

	private Skin() {
	}

	/** RGBA, row-major. Cells whose texture is missing stay fully transparent. */
	static byte[] build(Minecraft mc) {
		int[] atlas = new int[WIDTH * HEIGHT];
		String sprites = "textures/gui/sprites/";

		nine(atlas, sprite(mc, sprites + "widget/button", 200, 20, 3), 0, 0, 40, 20);
		nine(atlas, sprite(mc, sprites + "widget/button_highlighted", 200, 20, 3), 40, 0, 40, 20);
		nine(atlas, sprite(mc, sprites + "widget/button_disabled", 200, 20, 3), 80, 0, 40, 20);

		nine(atlas, sprite(mc, sprites + "widget/slider", 200, 20, 1), 0, 20, 40, 20);
		nine(atlas, sprite(mc, sprites + "widget/slider_handle", 8, 20, 2), 40, 20, 8, 20);
		nine(atlas, sprite(mc, sprites + "widget/slider_handle_highlighted", 8, 20, 2), 48, 20, 8, 20);
		nine(atlas, sprite(mc, sprites + "widget/text_field", 200, 20, 1), 56, 20, 24, 20);
		nine(atlas, sprite(mc, sprites + "widget/text_field_highlighted", 200, 20, 1), 80, 20, 24, 20);

		nine(atlas, sprite(mc, sprites + "tooltip/background", 100, 100, 9), 0, 40, 32, 32);
		nine(atlas, sprite(mc, sprites + "tooltip/frame", 100, 100, 10), 0, 40, 32, 32);

		plain(atlas, sprite(mc, sprites + "container/slot", 18, 18, 0), 32, 40);
		plain(atlas, sprite(mc, sprites + "hud/hotbar_selection", 24, 23, 0), 50, 40);
		tile(atlas, sprite(mc, "textures/gui/menu_background", 16, 16, 0), 74, 40);
		tile(atlas, sprite(mc, "textures/gui/menu_list_background", 16, 16, 0), 74, 56);

		plain(atlas, sprite(mc, sprites + "hud/heart/container", 9, 9, 0), 90, 40);
		plain(atlas, sprite(mc, sprites + "hud/heart/full", 9, 9, 0), 99, 40);
		plain(atlas, sprite(mc, sprites + "hud/heart/half", 9, 9, 0), 108, 40);
		plain(atlas, sprite(mc, sprites + "hud/food_empty", 9, 9, 0), 90, 49);
		plain(atlas, sprite(mc, sprites + "hud/food_full", 9, 9, 0), 99, 49);
		plain(atlas, sprite(mc, sprites + "hud/food_half", 9, 9, 0), 108, 49);

		// The inventory window is a 176x166 panel in the corner of a 256x256 sheet: keep its four corners.
		Sprite inventory = sprite(mc, "textures/gui/container/inventory", 256, 256, 0);
		if (inventory != null && inventory.image.getWidth() >= 176 && inventory.image.getHeight() >= 166) {
			// Corners and edges only; the middle takes the panel's base colour (the real middle is full of slots).
			for (int y = 0; y < 24; y++) {
				int sy = y < 5 ? y : y >= 19 ? 166 - (24 - y) : 5;
				for (int x = 0; x < 24; x++) {
					int sx = x < 5 ? x : x >= 19 ? 176 - (24 - x) : 5;
					blend(atlas, x, 72 + y, inventory.image.getRGB(sx, sy));
				}
			}
		}

		byte[] out = new byte[WIDTH * HEIGHT * 4];
		for (int i = 0; i < atlas.length; i++) {
			out[i * 4] = (byte) (atlas[i] >> 16);
			out[i * 4 + 1] = (byte) (atlas[i] >> 8);
			out[i * 4 + 2] = (byte) atlas[i];
			out[i * 4 + 3] = (byte) (atlas[i] >>> 24);
		}
		return out;
	}

	/** Loads a texture at its vanilla pixel size (higher-resolution packs are sampled down) with its nine-slice border. */
	private static Sprite sprite(Minecraft mc, String path, int width, int height, int border) {
		try {
			Identifier id = Identifier.withDefaultNamespace(path + ".png");
			Optional<Resource> resource = mc.getResourceManager().getResource(id);
			if (resource.isEmpty()) return null;
			BufferedImage source;
			try (InputStream in = resource.get().open()) {
				source = ImageIO.read(in);
			}
			if (source == null) return null;

			int left = border, top = border, right = border, bottom = border;
			boolean stretch = false;
			Optional<Resource> meta = mc.getResourceManager().getResource(Identifier.withDefaultNamespace(path + ".png.mcmeta"));
			if (meta.isPresent()) {
				try (Reader reader = new InputStreamReader(meta.get().open(), StandardCharsets.UTF_8)) {
					JsonObject root = JsonParser.parseReader(reader).getAsJsonObject();
					JsonObject scaling = root.has("gui") && root.getAsJsonObject("gui").has("scaling")
							? root.getAsJsonObject("gui").getAsJsonObject("scaling") : null;
					if (scaling != null && "nine_slice".equals(scaling.get("type").getAsString())) {
						if (scaling.has("width")) width = Math.clamp(scaling.get("width").getAsInt(), 1, 512);
						if (scaling.has("height")) height = Math.clamp(scaling.get("height").getAsInt(), 1, 512);
						stretch = scaling.has("stretch_inner") && scaling.get("stretch_inner").getAsBoolean();
						JsonElement b = scaling.get("border");
						if (b != null && b.isJsonPrimitive()) {
							left = top = right = bottom = b.getAsInt();
						} else if (b != null && b.isJsonObject()) {
							JsonObject o = b.getAsJsonObject();
							left = o.get("left").getAsInt();
							top = o.get("top").getAsInt();
							right = o.get("right").getAsInt();
							bottom = o.get("bottom").getAsInt();
						}
					}
				} catch (RuntimeException ignored) {
					// odd metadata: keep the vanilla defaults
				}
			}

			BufferedImage image = new BufferedImage(width, height, BufferedImage.TYPE_INT_ARGB);
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < width; x++) {
					int sx = Math.min(source.getWidth() - 1, (x * 2 + 1) * source.getWidth() / (width * 2));
					int sy = Math.min(source.getHeight() - 1, (y * 2 + 1) * source.getHeight() / (height * 2));
					image.setRGB(x, y, source.getRGB(sx, sy));
				}
			}
			left = Math.clamp(left, 0, width / 2);
			right = Math.clamp(right, 0, width / 2);
			top = Math.clamp(top, 0, height / 2);
			bottom = Math.clamp(bottom, 0, height / 2);
			return new Sprite(image, left, top, right, bottom, stretch);
		} catch (Exception e) {
			return null;
		}
	}

	/** Draws the sprite as the game would at w x h: corners kept, edges and middle tiled (or stretched). */
	private static void nine(int[] atlas, Sprite s, int dx, int dy, int w, int h) {
		if (s == null) return;
		int sw = s.image.getWidth(), sh = s.image.getHeight();
		for (int y = 0; y < h; y++) {
			int sy = axis(y, h, sh, s.top, s.bottom, s.stretch);
			for (int x = 0; x < w; x++) {
				int sx = axis(x, w, sw, s.left, s.right, s.stretch);
				blend(atlas, dx + x, dy + y, s.image.getRGB(sx, sy));
			}
		}
	}

	private static int axis(int at, int size, int source, int near, int far, boolean stretch) {
		if (size >= source) return Math.min(at, source - 1) == at ? at : source - 1;
		near = Math.min(near, size / 2);
		far = Math.min(far, size - near);
		if (at < near) return at;
		if (at >= size - far) return source - (size - at);
		int inner = Math.max(1, source - near - far), span = Math.max(1, size - near - far);
		return near + (stretch ? (at - near) * inner / span : (at - near) % inner);
	}

	private static void plain(int[] atlas, Sprite s, int dx, int dy) {
		if (s != null) copy(atlas, s.image, 0, 0, dx, dy, s.image.getWidth(), s.image.getHeight());
	}

	/**
	 * Background tiles. Vanilla's are a see-through dark wash meant to sit over the panorama, which the 3DS does not
	 * have, so a mostly translucent tile is left out and the 3DS keeps its own background; an opaque one from a pack is used.
	 */
	private static void tile(int[] atlas, Sprite s, int dx, int dy) {
		if (s == null) return;
		long alpha = 0;
		int w = s.image.getWidth(), h = s.image.getHeight();
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) alpha += s.image.getRGB(x, y) >>> 24;
		if (alpha / Math.max(1, w * h) >= 250) plain(atlas, s, dx, dy);
	}

	private static void copy(int[] atlas, BufferedImage image, int sx, int sy, int dx, int dy, int w, int h) {
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				if (sx + x < image.getWidth() && sy + y < image.getHeight()) blend(atlas, dx + x, dy + y, image.getRGB(sx + x, sy + y));
			}
		}
	}

	/** The 3DS only tests alpha, so translucent pixels are flattened over what is already there. */
	private static void blend(int[] atlas, int x, int y, int argb) {
		if (x < 0 || y < 0 || x >= WIDTH || y >= HEIGHT) return;
		int a = argb >>> 24;
		if (a == 0) return;
		int under = atlas[y * WIDTH + x];
		if (a == 255 || (under >>> 24) == 0) {
			atlas[y * WIDTH + x] = argb | 0xFF000000;
			return;
		}
		int r = (((argb >> 16) & 0xFF) * a + ((under >> 16) & 0xFF) * (255 - a)) / 255;
		int g = (((argb >> 8) & 0xFF) * a + ((under >> 8) & 0xFF) * (255 - a)) / 255;
		int b = ((argb & 0xFF) * a + (under & 0xFF) * (255 - a)) / 255;
		atlas[y * WIDTH + x] = 0xFF000000 | (r << 16) | (g << 8) | b;
	}
}
