package threedspad;

import java.io.IOException;
import java.io.Reader;
import java.io.Writer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Properties;

import net.fabricmc.loader.api.FabricLoader;

/**
 * Everything the player can set, kept in config/threedspad.properties. Edited in the game through Mod Menu (see
 * {@link SettingsScreen}) or by hand. The 3DS-side settings travel to the 3DS as a SETTINGS packet (type 10).
 */
public final class Settings {
	/** What a 3DS screen shows. The wire values are the ordinals. */
	public enum Screen { MAP, INVENTORY, OFF }

	/** The notification LED: off, a flash when hurt, or that plus the colours of active status effects. */
	public enum Led { OFF, DAMAGE, ALL }

	public record Command(String label, String text) {}

	public static final int MAX_COMMANDS = 8, MAX_LABEL = 16, MAX_TEXT = 100, MAX_SECONDS = 600;

	// ---- on the 3DS ----
	public boolean leftHanded = false;
	public boolean coordinates = true;
	public boolean waypoints = true;
	public Screen top = Screen.MAP;
	public Screen bottom = Screen.INVENTORY;
	public Led led = Led.ALL;
	public int dimSeconds = 30;      // no touch for this long: dim; 0 = never
	public int offSeconds = 60;      // ... screens off; 0 = never
	/** Quick commands, each "Label | text" or just "text" (a chat line, or a command starting with '/'). */
	public List<String> commands = new ArrayList<>();

	// ---- on the PC ----
	public String ip = "";           // the 3DS's address, for networks that block broadcasts
	public String pair = "";         // this game's pairing symbols
	public boolean controlifyToggles; // true: Controlify's own toggle sneak / sprint settings apply
	public boolean zoomDpad = true;   // with Zoomify installed, d-pad left toggles its zoom in game

	private static Settings current;
	private static volatile int generation;

	private final Path file;

	private Settings(Path file) {
		this.file = file;
	}

	/** A copy with every value at its default (for "reset" in the settings screen). */
	static Settings defaults() {
		return new Settings(null);
	}

	/** The settings in use. */
	public static synchronized Settings get() {
		if (current == null) current = load(FabricLoader.getInstance().getConfigDir().resolve("threedspad.properties"));
		return current;
	}

	/** Changes each time the settings are saved, so the feed knows to tell the 3DS. */
	public static int generation() {
		return generation;
	}

	static Settings load(Path file) {
		Settings s = new Settings(file);
		Properties p = new Properties();
		boolean exists = Files.exists(file);
		try {
			if (exists) {
				try (Reader reader = Files.newBufferedReader(file, StandardCharsets.UTF_8)) {
					p.load(reader);
				}
			}
		} catch (IOException | IllegalArgumentException e) {
			ThreeDSPadClient.LOGGER.warn("Could not read {}", file, e);
		}
		s.ip = p.getProperty("ip", "").trim();
		s.pair = p.getProperty("pair", "").trim();
		s.controlifyToggles = "controlify".equalsIgnoreCase(p.getProperty("toggles", "").trim());
		s.zoomDpad = bool(p, "zoom_dpad", s.zoomDpad);
		s.leftHanded = bool(p, "left_handed", s.leftHanded);
		s.coordinates = bool(p, "coordinates", s.coordinates);
		s.waypoints = bool(p, "waypoints", s.waypoints);
		s.top = choice(p, "top_screen", Screen.class, s.top);
		s.bottom = choice(p, "bottom_screen", Screen.class, s.bottom);
		s.led = choice(p, "led", Led.class, s.led);
		s.dimSeconds = seconds(p, "dim_after", s.dimSeconds);
		s.offSeconds = seconds(p, "off_after", s.offSeconds);
		for (int i = 1; i <= MAX_COMMANDS; i++) {
			String c = p.getProperty("command." + i, "").trim();
			if (!c.isEmpty()) s.commands.add(c);
		}
		boolean needsWrite = !exists || Pairing.parse(s.pair) < 0 || p.getProperty("top_screen") == null;
		if (Pairing.parse(s.pair) < 0) s.pair = Pairing.describe(Pairing.random());
		if (needsWrite) s.save();
		return s;
	}

	public synchronized void save() {
		Properties p = new Properties();
		p.setProperty("ip", ip == null ? "" : ip.trim());
		p.setProperty("pair", pair);
		if (controlifyToggles) p.setProperty("toggles", "controlify");
		p.setProperty("zoom_dpad", Boolean.toString(zoomDpad));
		p.setProperty("left_handed", Boolean.toString(leftHanded));
		p.setProperty("coordinates", Boolean.toString(coordinates));
		p.setProperty("waypoints", Boolean.toString(waypoints));
		p.setProperty("top_screen", top.name().toLowerCase());
		p.setProperty("bottom_screen", bottom.name().toLowerCase());
		p.setProperty("led", led.name().toLowerCase());
		p.setProperty("dim_after", Integer.toString(clampSeconds(dimSeconds)));
		p.setProperty("off_after", Integer.toString(clampSeconds(offSeconds)));
		int n = 0;
		for (String c : commands) {
			if (c == null || c.isBlank() || n >= MAX_COMMANDS) continue;
			p.setProperty("command." + (++n), c.trim());
		}
		try {
			Files.createDirectories(file.getParent());
			try (Writer writer = Files.newBufferedWriter(file, StandardCharsets.UTF_8)) {
				p.store(writer, "Controlcraft3DS (also editable in game: Mods > Controlcraft3DS). "
						+ "ip: leave empty to find the 3DS automatically. pair: the symbols this game shows when a 3DS "
						+ "finds several games. top_screen / bottom_screen: map, inventory or off. led: off, damage or all. "
						+ "dim_after / off_after: seconds without touching the 3DS screen, 0 = never. "
						+ "command.N: a quick command for the 3DS Chat button, \"Label | /command\" or \"/command\". "
						+ "zoom_dpad: with Zoomify installed, d-pad left toggles its zoom.");
			}
		} catch (IOException e) {
			ThreeDSPadClient.LOGGER.warn("Could not write {}", file, e);
		}
		generation++;
	}

	/** The quick commands as label + text, cleaned and cut to what the 3DS takes. */
	public List<Command> parsedCommands() {
		List<Command> out = new ArrayList<>();
		for (String c : commands) {
			if (out.size() >= MAX_COMMANDS) break;
			Command parsed = parseCommand(c);
			if (parsed != null) out.add(parsed);
		}
		return out;
	}

	static Command parseCommand(String line) {
		if (line == null) return null;
		String label = "", text = line.strip();
		int bar = text.indexOf('|');
		if (bar >= 0) {
			label = text.substring(0, bar).strip();
			text = text.substring(bar + 1).strip();
		}
		StringBuilder clean = new StringBuilder();
		for (char ch : text.toCharArray()) clean.append(ch < 32 || ch == 127 || ch == 167 ? ' ' : ch);
		text = cutUtf8(clean.toString().strip(), MAX_TEXT);
		if (text.isEmpty()) return null;
		StringBuilder l = new StringBuilder();
		for (char ch : label.toCharArray()) {
			if (l.length() >= MAX_LABEL) break;
			l.append(ch >= 32 && ch < 127 ? ch : '?');
		}
		return new Command(l.toString(), text);
	}

	/** SETTINGS payload (PROTOCOL.md, type 10). */
	public byte[] encode() {
		List<Command> cmds = parsedCommands();
		ByteBuffer out = ByteBuffer.allocate(9 + cmds.size() * (2 + MAX_LABEL + MAX_TEXT)).order(ByteOrder.LITTLE_ENDIAN);
		int flags = (leftHanded ? 1 : 0) | (coordinates ? 2 : 0) | (waypoints ? 4 : 0);
		out.put((byte) flags).put((byte) top.ordinal()).put((byte) bottom.ordinal()).put((byte) led.ordinal());
		out.putShort((short) clampSeconds(dimSeconds)).putShort((short) clampSeconds(offSeconds));
		out.put((byte) cmds.size());
		for (Command c : cmds) {
			byte[] label = c.label().getBytes(StandardCharsets.US_ASCII);
			byte[] text = c.text().getBytes(StandardCharsets.UTF_8);
			out.put((byte) label.length).put(label).put((byte) text.length).put(text);
		}
		return java.util.Arrays.copyOf(out.array(), out.position());
	}

	static int clampSeconds(int s) {
		return Math.clamp(s, 0, MAX_SECONDS);
	}

	/** At most maxBytes of UTF-8, never splitting a character. */
	static String cutUtf8(String s, int maxBytes) {
		if (s.getBytes(StandardCharsets.UTF_8).length <= maxBytes) return s;
		StringBuilder b = new StringBuilder();
		int bytes = 0;
		for (int i = 0; i < s.length(); ) {
			int cp = s.codePointAt(i);
			int n = new String(Character.toChars(cp)).getBytes(StandardCharsets.UTF_8).length;
			if (bytes + n > maxBytes) break;
			b.appendCodePoint(cp);
			bytes += n;
			i += Character.charCount(cp);
		}
		return b.toString();
	}

	private static boolean bool(Properties p, String key, boolean def) {
		String v = p.getProperty(key);
		return v == null ? def : Boolean.parseBoolean(v.trim());
	}

	private static int seconds(Properties p, String key, int def) {
		try {
			String v = p.getProperty(key);
			return v == null ? def : clampSeconds(Integer.parseInt(v.trim()));
		} catch (NumberFormatException e) {
			return def;
		}
	}

	private static <E extends Enum<E>> E choice(Properties p, String key, Class<E> type, E def) {
		String v = p.getProperty(key);
		if (v == null) return def;
		for (E e : type.getEnumConstants()) if (e.name().equalsIgnoreCase(v.trim())) return e;
		return def;
	}
}
