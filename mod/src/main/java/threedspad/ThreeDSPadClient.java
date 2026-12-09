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

	/** The live link, or null if the socket could not be opened. */
	public static Link link() {
		return link;
	}

	@Override
	public void onInitializeClient() {
		javax.imageio.ImageIO.setUseCache(false); // decode textures in memory, not through temp files
		try {
			link = new Link(readConfiguredIp());
		} catch (IOException e) {
			LOGGER.error("Controlcraft3DS could not open its network socket; the 3DS will not connect", e);
			return;
		}

		GameFeed feed = new GameFeed(link);
		ClientTickEvents.END_CLIENT_TICK.register(feed::tick);
		LOGGER.info("Controlcraft3DS is looking for a 3DS on the local network");
	}

	/** config/threedspad.properties: "ip" pins the 3DS address for networks that block broadcasts. */
	private static String readConfiguredIp() {
		String override = System.getProperty("threedspad.ip");
		if (override != null) return override;

		Path file = FabricLoader.getInstance().getConfigDir().resolve("threedspad.properties");
		Properties props = new Properties();
		try {
			if (Files.exists(file)) {
				try (Reader reader = Files.newBufferedReader(file)) {
					props.load(reader);
				}
			} else {
				props.setProperty("ip", "");
				try (Writer writer = Files.newBufferedWriter(file)) {
					props.store(writer, "Controlcraft3DS. Leave ip empty to find the 3DS automatically; "
							+ "otherwise set it to the address shown on the 3DS.");
				}
			}
		} catch (IOException | IllegalArgumentException e) {
			LOGGER.warn("Could not read {}", file, e);
		}
		return props.getProperty("ip", "");
	}
}
