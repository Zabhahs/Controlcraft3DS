package threedspad;

import java.awt.image.BufferedImage;
import java.io.InputStream;
import java.util.Optional;

import javax.imageio.ImageIO;

import net.minecraft.client.Minecraft;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;

/** Minecraft's own ASCII font sheet as a 128x128 1-bit bitmap, so the 3DS draws text in the game's font. */
final class FontFeed {
	private static final Identifier ASCII = Identifier.withDefaultNamespace("textures/font/ascii.png");

	private FontFeed() {
	}

	/** 2048 bytes: 128 rows of 16 bytes, most significant bit = leftmost pixel. Honours resource packs. */
	static byte[] bitmap(Minecraft mc) {
		byte[] bits = new byte[2048];
		try {
			Optional<Resource> resource = mc.getResourceManager().getResource(ASCII);
			if (resource.isEmpty()) return bits;
			BufferedImage image;
			try (InputStream in = resource.get().open()) {
				image = ImageIO.read(in);
			}
			if (image == null) return bits;
			// Higher-resolution font packs are sampled down to the 8x8 cell grid.
			int sx = Math.max(1, image.getWidth() / 128), sy = Math.max(1, image.getHeight() / 128);
			for (int y = 0; y < 128; y++) {
				for (int x = 0; x < 128; x++) {
					int px = Math.min(image.getWidth() - 1, x * sx + sx / 2);
					int py = Math.min(image.getHeight() - 1, y * sy + sy / 2);
					if ((image.getRGB(px, py) >>> 24) >= 128) {
						bits[y * 16 + (x >> 3)] |= (byte) (0x80 >> (x & 7));
					}
				}
			}
		} catch (Exception e) {
			ThreeDSPadClient.LOGGER.warn("Could not read Minecraft's font for the 3DS", e);
		}
		return bits;
	}
}
