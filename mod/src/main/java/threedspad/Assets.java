package threedspad;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.CRC32;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.item.Item;

/**
 * The pack-dependent things the 3DS caches (font, GUI skin), rebuilt whenever
 * the player's resource pack selection changes, plus the fingerprint ("assets
 * id") that lets the 3DS recognise a pack combination it already has on SD.
 */
final class Assets {
	private static final int FORMAT = 2; // bump when icons, font or skin are built differently
	private static final String[] SAMPLES = {"item/diamond_sword", "item/apple", "item/iron_pickaxe", "item/bread",
			"block/stone", "block/oak_planks", "block/dirt", "block/cobblestone"};

	private List<String> packs;
	private String language;
	private boolean reloaded = true, ready, fontUsable;
	private byte[] font = new byte[2048];
	private byte[] skin = new byte[Skin.WIDTH * Skin.HEIGHT * 4];
	private byte[] logo = new byte[Logo.WIDTH * Logo.HEIGHT * 2];
	private int id;

	byte[] font() {
		return font;
	}

	byte[] skin() {
		return skin;
	}

	byte[] logo() {
		return logo;
	}

	int id() {
		return id;
	}

	/** False while resources are loading: font, skin and icons would mix the old and the new packs. */
	boolean ready() {
		return ready;
	}

	/** False when the pack's font sheet could not be read; the 3DS then keeps its built-in font. */
	boolean fontUsable() {
		return fontUsable;
	}

	/** Cheap to call often. Returns true when the assets were (re)built. */
	boolean refresh(Minecraft mc) {
		if (!mc.isGameLoadFinished() || mc.gui.overlay() != null) {
			reloaded = true; // resources are (re)loading: rebuild once that is over, even if the pack list is the same
			ready = false;
			return false;
		}
		List<String> selected = new ArrayList<>(mc.getResourcePackRepository().getSelectedIds());
		String language = mc.getLanguageManager().getSelected();
		if (!reloaded && selected.equals(packs) && language.equals(this.language)) return false;
		reloaded = false;
		ready = true;
		packs = selected;
		this.language = language;
		font = FontFeed.bitmap(mc);
		fontUsable = false;
		for (byte b : font) if (b != 0) fontUsable = true;
		skin = Skin.build(mc);
		logo = Logo.build(mc);

		CRC32 crc = new CRC32();
		crc.update(String.join("\n", selected).getBytes(StandardCharsets.UTF_8));
		// The 3DS stores icons and item names by numeric item id, so the id must change whenever those numbers,
		// the names (language) or the way icons are built could differ.
		StringBuilder world = new StringBuilder("format ").append(FORMAT).append('\n').append(language).append('\n');
		world.append(FabricLoader.getInstance().getModContainer("minecraft")
				.map(m -> m.getMetadata().getVersion().getFriendlyString()).orElse("?")).append('\n');
		for (Item item : BuiltInRegistries.ITEM) world.append(BuiltInRegistries.ITEM.getKey(item)).append('\n');
		crc.update(world.toString().getBytes(StandardCharsets.UTF_8));
		// A few item textures, so a pack edited in place (same name, new art) gets a new id as well.
		for (String sample : SAMPLES) {
			try (java.io.InputStream in = mc.getResourceManager().open(
					net.minecraft.resources.Identifier.withDefaultNamespace("textures/" + sample + ".png"))) {
				crc.update(in.readAllBytes());
			} catch (java.io.IOException | RuntimeException missing) {
				// not in this version or pack: nothing to add
			}
		}
		crc.update(font);
		crc.update(skin);
		crc.update(logo);
		int value = (int) crc.getValue();
		id = value == 0 ? 1 : value;
		return true;
	}
}
