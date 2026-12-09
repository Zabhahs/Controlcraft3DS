package threedspad;

import java.io.IOException;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ThreeDSPadClient implements ClientModInitializer {
	public static final Logger LOGGER = LoggerFactory.getLogger("Controlcraft3DS");

	private static Link link;
	private static boolean forceToggles = true;

	/** False when the config says "toggles=controlify": then Controlify's own toggle sneak / sprint settings apply. */
	static boolean forceToggles() {
		return forceToggles;
	}

	/** The live link, or null if the socket could not be opened. */
	public static Link link() {
		return link;
	}

	@Override
	public void onInitializeClient() {
		javax.imageio.ImageIO.setUseCache(false); // decode textures in memory, not through temp files
		Settings settings = Settings.get();
		forceToggles = !settings.controlifyToggles;
		try {
			String ip = System.getProperty("threedspad.ip", settings.ip);
			link = new Link(ip, Pairing.parse(settings.pair));
		} catch (IOException e) {
			LOGGER.error("Controlcraft3DS could not open its network socket; the 3DS will not connect", e);
			return;
		}

		GameFeed feed = new GameFeed(link);
		ClientTickEvents.END_CLIENT_TICK.register(feed::tick);
		Pairing.registerOverlay(link);
		LOGGER.info("Controlcraft3DS is looking for a 3DS on the local network");
	}
}
