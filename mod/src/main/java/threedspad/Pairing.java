package threedspad;

import java.util.concurrent.ThreadLocalRandom;

import net.fabricmc.fabric.api.client.rendering.v1.hud.HudElementRegistry;
import net.fabricmc.fabric.api.client.screen.v1.ScreenEvents;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.resources.Identifier;

/**
 * The three coloured shapes that tell this game apart from others on the same network. The code travels in every
 * hello; when a 3DS finds more than one game it lists their codes and asks every listed game to show its own, so the
 * player can tap the matching one.
 */
public final class Pairing {
	public static final int SYMBOLS = 3, KINDS = 12; // 4 colours x 3 shapes
	private static final String[] COLOUR_NAMES = {"red", "green", "blue", "yellow"};
	private static final String[] SHAPE_NAMES = {"circle", "square", "triangle"};
	// The same colours the 3DS draws.
	private static final int[] COLOURS = {0xFFE0352B, 0xFF35B84A, 0xFF2F6FE4, 0xFFF4CE2A};
	private static final int OUTLINE = 0xFF1A1A1A, PANEL = 0xD0101010, PANEL_EDGE = 0xFFFFFFFF;
	private static final int SIZE = 22;

	private Pairing() {
	}

	/** A fresh random code: symbol i in bits 4i..4i+3, each 0-11 = shape * 4 + colour. */
	public static int random() {
		ThreadLocalRandom random = ThreadLocalRandom.current();
		int code = 0;
		for (int i = 0; i < SYMBOLS; i++) code |= random.nextInt(KINDS) << (4 * i);
		return code;
	}

	public static boolean valid(int code) {
		if (code < 0 || code > 0x0FFF) return false;
		for (int i = 0; i < SYMBOLS; i++) if (((code >> (4 * i)) & 15) >= KINDS) return false;
		return true;
	}

	/** "red-circle blue-square yellow-triangle": what the config file stores. */
	public static String describe(int code) {
		StringBuilder out = new StringBuilder();
		for (int i = 0; i < SYMBOLS; i++) {
			int symbol = (code >> (4 * i)) & 15;
			if (i > 0) out.append(' ');
			out.append(COLOUR_NAMES[symbol & 3]).append('-').append(SHAPE_NAMES[symbol >> 2]);
		}
		return out.toString();
	}

	/** Reverse of {@link #describe}; -1 when the text is not a code. */
	public static int parse(String text) {
		if (text == null) return -1;
		String[] words = text.trim().toLowerCase(java.util.Locale.ROOT).split("\\s+");
		if (words.length != SYMBOLS) return -1;
		int code = 0;
		for (int i = 0; i < SYMBOLS; i++) {
			String[] parts = words[i].split("-");
			if (parts.length != 2) return -1;
			int colour = java.util.Arrays.asList(COLOUR_NAMES).indexOf(parts[0]);
			int shape = java.util.Arrays.asList(SHAPE_NAMES).indexOf(parts[1]);
			if (colour < 0 || shape < 0) return -1;
			code |= (shape * 4 + colour) << (4 * i);
		}
		return code;
	}

	/** Draws the code over the HUD and over every screen while a 3DS is asking which game is which. */
	static void registerOverlay(Link link) {
		HudElementRegistry.addLast(Identifier.fromNamespaceAndPath("threedspad", "pairing"), McCompat.hud(graphics -> {
			Minecraft mc = Minecraft.getInstance();
			if (mc.gui.screen() == null && link.identifyRequested()) draw(mc, graphics, link.pairCode());
		}));
		ScreenEvents.AFTER_INIT.register((mc, screen, width, height) ->
				ScreenEvents.afterExtract(screen).register(McCompat.afterExtract((s, graphics) -> {
					if (link.identifyRequested()) draw(mc, graphics, link.pairCode());
				})));
	}

	private static void draw(Minecraft mc, GuiGraphicsExtractor g, int code) {
		String title = "3DS pairing";
		String hint = "Tap these symbols on your 3DS";
		int width = Math.max(mc.font.width(hint), SYMBOLS * (SIZE + 8)) + 16;
		int height = 12 + SIZE + 6 + 10 + 6;
		int left = (g.guiWidth() - width) / 2, top = 6;

		g.fill(left - 1, top - 1, left + width + 1, top + height + 1, PANEL_EDGE);
		g.fill(left, top, left + width, top + height, 0xFF000000);
		g.fill(left, top, left + width, top + height, PANEL);
		g.centeredText(mc.font, title, left + width / 2, top + 4, 0xFFFFFFFF);
		int x = left + (width - (SYMBOLS * SIZE + (SYMBOLS - 1) * 8)) / 2, y = top + 15;
		for (int i = 0; i < SYMBOLS; i++) {
			int symbol = (code >> (4 * i)) & 15;
			shape(g, x + i * (SIZE + 8), y, symbol >> 2, OUTLINE, 0);
			shape(g, x + i * (SIZE + 8), y, symbol >> 2, COLOURS[symbol & 3], 2);
		}
		g.centeredText(mc.font, hint, left + width / 2, y + SIZE + 5, 0xFFC0C0C0);
	}

	/** One shape in a SIZE x SIZE box, shrunk by inset on every side, drawn as horizontal runs. */
	private static void shape(GuiGraphicsExtractor g, int x, int y, int shape, int colour, int inset) {
		// A light rim first, so the dark outline also shows on the dark panel.
		if (inset == 0) shapeRuns(g, x - 1, y - 1, shape, 0xFFFFFFFF, SIZE + 2);
		shapeRuns(g, x + inset, y + inset, shape, colour, SIZE - 2 * inset);
	}

	private static void shapeRuns(GuiGraphicsExtractor g, int x, int y, int shape, int colour, int size) {
		if (shape == 1) {
			g.fill(x, y, x + size, y + size, colour);
			return;
		}
		for (int row = 0; row < size; row++) {
			double half;
			if (shape == 0) {
				double r = size / 2.0, dy = row + 0.5 - r;
				half = Math.sqrt(Math.max(0, r * r - dy * dy));
			} else {
				half = (row + 1) * (size / 2.0) / size; // triangle: point up, full width at the bottom
			}
			int from = (int) Math.round(x + size / 2.0 - half), to = (int) Math.round(x + size / 2.0 + half);
			if (to > from) g.fill(from, y + row, to, y + row + 1, colour);
		}
	}
}
