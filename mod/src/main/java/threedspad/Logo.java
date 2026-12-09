package threedspad;

import java.awt.image.BufferedImage;
import java.io.InputStream;
import java.util.Optional;

import javax.imageio.ImageIO;

import net.minecraft.client.Minecraft;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;

/**
 * The title-screen logo of the resource packs in use ("MINECRAFT" with the edition strip under it), laid out as
 * on the PC title screen and shrunk to 256x64 for the 3DS top screen.
 */
final class Logo {
	static final int WIDTH = 256, HEIGHT = 64, PARTS = 32; // 2 rows of 16-bit pixels per part

	private Logo() {
	}

	/** WIDTH x HEIGHT pixels, 2 bytes each, little-endian: bits 0-4 red, 5-9 green, 10-14 blue, bit 15 opaque. */
	static byte[] build(Minecraft mc) {
		int[] canvas = new int[WIDTH * HEIGHT];
		// Vanilla: a 1024x256 sheet drawn 256x64, and a 512x64 strip drawn 128x16, centred, 37 pixels down.
		draw(canvas, load(mc, "textures/gui/title/minecraft.png"), 0, 0, 256, 64);
		draw(canvas, load(mc, "textures/gui/title/edition.png"), 64, 37, 128, 16);

		byte[] out = new byte[WIDTH * HEIGHT * 2];
		for (int i = 0; i < canvas.length; i++) {
			int argb = canvas[i];
			if ((argb >>> 24) < 128) continue;
			int value = 0x8000 | ((argb >> 19) & 31) | (((argb >> 11) & 31) << 5) | (((argb >> 3) & 31) << 10);
			out[i * 2] = (byte) value;
			out[i * 2 + 1] = (byte) (value >> 8);
		}
		return out;
	}

	private static BufferedImage load(Minecraft mc, String path) {
		try {
			Optional<Resource> resource = mc.getResourceManager().getResource(Identifier.withDefaultNamespace(path));
			if (resource.isEmpty()) return null;
			try (InputStream in = resource.get().open()) {
				return ImageIO.read(in);
			}
		} catch (Exception e) {
			return null;
		}
	}

	/** Area-averaged shrink (or nearest enlargement) of the whole image into a w x h box, drawn over the canvas. */
	private static void draw(int[] canvas, BufferedImage image, int dx, int dy, int w, int h) {
		if (image == null) return;
		int sw = image.getWidth(), sh = image.getHeight();
		for (int y = 0; y < h; y++) {
			int y0 = y * sh / h, y1 = Math.max(y0 + 1, (y + 1) * sh / h);
			for (int x = 0; x < w; x++) {
				int x0 = x * sw / w, x1 = Math.max(x0 + 1, (x + 1) * sw / w);
				long a = 0, r = 0, g = 0, b = 0;
				for (int sy = y0; sy < y1; sy++) {
					for (int sx = x0; sx < x1; sx++) {
						int p = image.getRGB(Math.min(sx, sw - 1), Math.min(sy, sh - 1));
						int pa = p >>> 24;
						a += pa;
						r += pa * ((p >> 16) & 255);
						g += pa * ((p >> 8) & 255);
						b += pa * (p & 255);
					}
				}
				int n = (y1 - y0) * (x1 - x0);
				if (a == 0 || a / n < 128) continue;
				canvas[(dy + y) * WIDTH + dx + x] = 0xFF000000 | (int) (r / a) << 16 | (int) (g / a) << 8 | (int) (b / a);
			}
		}
	}
}
