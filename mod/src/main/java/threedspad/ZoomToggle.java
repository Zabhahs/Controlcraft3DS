package threedspad;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.KeyMapping;
import net.minecraft.client.Minecraft;
import threedspad.mixin.KeyMappingAccess;

/**
 * D-pad left toggles Zoomify's zoom (the zoom mod in Fabulously Optimized) while playing: one press zooms in, the
 * next zooms out. Zoomify has no Controlify binding or API, so this drives its key mapping ("zoomify.key.zoom")
 * the way a keyboard would, and holds it down while zoomed: that works whether Zoomify's zoom key is set to hold
 * (its default) or to toggle. Zoomify is optional and not compiled against; without it nothing here does anything
 * and d-pad left stays whatever Controlify has bound to it (pick block by default).
 *
 * While the zoom owns d-pad left (in a world, no screen open, option on) the button is hidden from Controlify, so
 * pick block does not fire with it. Menus still get it for navigation. Leaving that state lets go of the zoom.
 */
final class ZoomToggle {
	static final String ZOOMIFY_KEY = "zoomify.key.zoom";
	private static final boolean ZOOMIFY = FabricLoader.getInstance().isModLoaded("zoomify");
	/** Ticks to wait for Zoomify to act on the key before checking that it zoomed the way we wanted. */
	private static final int VERIFY_TICKS = 2;

	private KeyMapping key;
	private MethodHandle zooming;
	private boolean lookedForZooming;
	private boolean on, wasHeld;
	private int verify;

	/**
	 * The key mapping to drive, or null without a zoom mod. The system property threedspad.zoomKey names another
	 * mapping instead (another zoom mod's, or the test's).
	 */
	private KeyMapping key() {
		String name = System.getProperty("threedspad.zoomKey", ZOOMIFY ? ZOOMIFY_KEY : null);
		if (name == null) return null;
		if (key == null || !key.getName().equals(name)) key = KeyMapping.get(name);
		return key;
	}

	/** True while d-pad left belongs to the zoom rather than to Controlify. */
	boolean ownsDpadLeft() {
		Minecraft mc = Minecraft.getInstance();
		return Settings.get().zoomDpad && mc.gui.screen() == null && mc.player != null && key() != null;
	}

	/** Called by the controller driver with the d-pad left state; true if the zoom took it (Controlify must not see it). */
	boolean takeDpadLeft(boolean held) {
		boolean pressed = held && !wasHeld;
		wasHeld = held;
		if (!ownsDpadLeft()) return false;
		if (pressed) set(!on);
		return true;
	}

	/** Every client tick: lets go of the zoom when d-pad left stops being the zoom's, and keeps the key in step. */
	void tick(boolean connected) {
		if (key == null) return;
		// A screen opened, the world was left, the 3DS went away or the option was turned off.
		if (on && (!connected || !ownsDpadLeft())) set(false);
		if (!connected) wasHeld = false;
		// Vanilla re-reads every key from the keyboard when the window gets focus back; keep ours down.
		if (on && !key.isDown()) key.setDown(true);
		if (verify > 0 && --verify == 0) {
			Boolean now = zooming();
			if (now != null && now != on) click(); // Zoomify's key is set to toggle: it needs a press each way
		}
	}

	private void set(boolean zoom) {
		on = zoom;
		key.setDown(zoom);
		if (zooming() == null) click(); // cannot see the zoom: press like a keyboard, which suits hold and toggle keys
		else verify = VERIFY_TICKS;
	}

	private void click() {
		KeyMappingAccess access = (KeyMappingAccess) key;
		access.threedspad$setClickCount(access.threedspad$clickCount() + 1);
	}

	/** Whether Zoomify is zoomed, or null if that cannot be read (another mod's key, or a Zoomify that changed). */
	private Boolean zooming() {
		if (!ZOOMIFY_KEY.equals(key.getName())) return null;
		if (!lookedForZooming) {
			// Only now: by the time its key mapping exists, Zoomify has set itself up.
			lookedForZooming = true;
			try {
				Class<?> zoomify = Class.forName("dev.isxander.zoomify.Zoomify");
				zooming = MethodHandles.publicLookup().findVirtual(zoomify, "getZooming", MethodType.methodType(boolean.class))
						.bindTo(zoomify.getField("INSTANCE").get(null));
			} catch (ReflectiveOperationException | LinkageError | RuntimeException e) {
				ThreeDSPadClient.LOGGER.info("Could not read Zoomify's zoom state; d-pad left presses its key like a keyboard");
			}
		}
		if (zooming == null) return null;
		try {
			return (boolean) zooming.invokeExact();
		} catch (Throwable t) {
			zooming = null;
			return null;
		}
	}
}
