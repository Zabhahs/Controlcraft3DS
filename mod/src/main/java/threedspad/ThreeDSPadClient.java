package threedspad;

import java.io.IOException;
import java.io.Reader;
import java.io.Writer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Properties;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.loader.api.FabricLoader;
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
		try {
			Properties config = readConfig();
			forceToggles = !"controlify".equalsIgnoreCase(config.getProperty("toggles", "").trim());
			String ip = System.getProperty("threedspad.ip", config.getProperty("ip", ""));
			link = new Link(ip, Pairing.parse(config.getProperty("pair")));
		} catch (IOException e) {
			LOGGER.error("Controlcraft3DS could not open its network socket; the 3DS will not connect", e);
			return;
		}

		GameFeed feed = new GameFeed(link);
		ClientTickEvents.END_CLIENT_TICK.register(feed::tick);
		Pairing.registerOverlay(link);
		LOGGER.info("Controlcraft3DS is looking for a 3DS on the local network");
	}

	/**
	 * config/threedspad.properties: "ip" pins the 3DS address for networks that block broadcasts; "pair" is this
	 * game's pairing code (three coloured shapes), made up once and kept so a 3DS can recognise the game again.
	 */
	private static Properties readConfig() {
		Path file = FabricLoader.getInstance().getConfigDir().resolve("threedspad.properties");
		Properties props = new Properties();
		try {
			if (Files.exists(file)) {
				try (Reader reader = Files.newBufferedReader(file)) {
					props.load(reader);
				}
			}
		} catch (IOException | IllegalArgumentException e) {
			LOGGER.warn("Could not read {}", file, e);
		}
		if (props.getProperty("ip") != null && Pairing.parse(props.getProperty("pair")) >= 0) return props;

		props.putIfAbsent("ip", "");
		props.setProperty("pair", Pairing.describe(Pairing.random()));
		try (Writer writer = Files.newBufferedWriter(file)) {
			props.store(writer, "Controlcraft3DS. ip: leave empty to find the 3DS automatically, otherwise the address "
					+ "shown on the 3DS. pair: the symbols this game shows when a 3DS finds several games; "
					+ "delete the line to get new ones.");
		} catch (IOException e) {
			LOGGER.warn("Could not write {}", file, e);
		}
		return props;
	}
}
