package threedspad.test;

import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.SocketAddress;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/** A stand-in for the 3DS: speaks PROTOCOL.md from the handheld's side and records what the mod sends. */
final class FakePad implements AutoCloseable {
	final byte[][] fontParts = new byte[2][];
	volatile byte[] palette;
	volatile byte[] state;      // payload after the type byte
	volatile byte[] inventory;
	final Map<Long, byte[]> chunks = new ConcurrentHashMap<>();
	final Map<Integer, byte[]> icons = new ConcurrentHashMap<>();
	volatile int pairCode = -1;
	volatile int helloCount, helloLength, assetsId, statePackets, chunkPackets, menuPackets;
	final byte[][] skinParts = new byte[48][];
	final byte[][] logoParts = new byte[32][];
	volatile Menu menu;
	private Menu pending;
	volatile byte[] settings;   // last SETTINGS payload
	volatile int settingsPackets, containerPackets, waypointPackets;
	volatile int mapStylePackets, rgbChunkPackets, radarPackets; // protocol 5 (Xaero's Minimap look)
	volatile Container container;
	private Container pendingContainer;
	volatile byte[] waypoints;
	volatile Recipes recipes;
	volatile int recipePackets;

	/** The last RECIPES packet (type 16): what can be crafted at the open crafting table. */
	static final class Recipes {
		int rev;
		boolean open;
		String query;
		int[] items, counts;
	}

	static final class Slot {
		int x, y, item, count, damage, flags;
	}

	static final class Container {
		int rev, layout, flags, w, h;
		String title;
		Slot[] slots;
	}

	static final class MenuItem {
		int kind, flags, x, y, w, h, bx, by, bw, bh, value;
		String label;
	}

	static final class Menu {
		boolean titleScreen;
		int rev, layout, guiWidth, guiHeight, canvasHeight;
		boolean open;
		String title;
		MenuItem[] items;
	}

	private final DatagramSocket socket;
	private volatile SocketAddress pc;
	private volatile byte[] input;
	private volatile boolean running = true;
	private int actionSeq;
	final int protocol;

	FakePad() throws IOException {
		this(4);
	}

	/** protocol 3 sends the old 21-byte input packet, so the mod must fall back to the version 3 formats. */
	FakePad(int protocol) throws IOException {
		this.protocol = protocol;
		input = inputPacket(0, 0, 0, 0, 0, 0);
		socket = new DatagramSocket(8889, java.net.InetAddress.getLoopbackAddress());
		socket.setSoTimeout(100);
		Thread thread = new Thread(this::run, "fake 3DS");
		thread.setDaemon(true);
		thread.start();
	}

	void setInput(int keys, int circleX, int circleY, int cStickX, int cStickY, int soft) {
		input = inputPacket(keys, circleX, circleY, cStickX, cStickY, soft);
	}

	/** A touch gesture in the container view (action 7): op 1 quick move, 2 move, 3 throw, 4 take all, 5 store all, 6 store same. */
	void containerAction(int op, int s1, int s2) {
		Container c = container;
		ByteBuffer b = ByteBuffer.allocate(14).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 7).put((byte) op).put((byte) 0);
		b.putShort((short) (c == null ? 0 : c.layout)).putShort((short) s1).putShort((short) s2);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	/** Controller crafting: the search typed on the 3DS keyboard (action 9). */
	void recipeSearch(String text) {
		byte[] ascii = text.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
		ByteBuffer b = ByteBuffer.allocate(10 + ascii.length).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 9).put((byte) 0).put((byte) ascii.length);
		b.putShort((short) 0).put(ascii);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	/** Controller crafting: A (all = false) or X (all = true) on recipe `index` of the list `rev` (action 10). */
	void recipeCraft(boolean all, int rev, int index, int item) {
		ByteBuffer b = ByteBuffer.allocate(14).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 10).put((byte) (all ? 1 : 0)).put((byte) 0);
		b.putShort((short) rev).putShort((short) index).putShort((short) item);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	/** Press and hold on the bottom-screen map, then a name typed (action 8). */
	void makeWaypoint(int x, int z, String name) {
		byte[] utf = name.getBytes(java.nio.charset.StandardCharsets.UTF_8);
		ByteBuffer b = ByteBuffer.allocate(18 + utf.length).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 8).put((byte) 0).put((byte) utf.length);
		b.putShort((short) 0).putInt(x).putInt(z).put(utf);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	/** What the 3DS sends to a PC address typed in by hand, from its own port, while it waits. */
	void find(int port) {
		try (DatagramSocket s = new DatagramSocket()) {
			byte[] data = {'3', 'D', 'S', 'F'};
			s.send(new DatagramPacket(data, 4, java.net.InetAddress.getLoopbackAddress(), port));
		} catch (IOException ignored) {
			// the test checks the outcome
		}
	}

	/** What the 3DS sends to every game in its chooser. */
	void identify() {
		send(new byte[] {'3', 'D', 'S', 'I'});
	}

	void request(int kind, int arg) {
		ByteBuffer b = ByteBuffer.allocate(7).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'R'}).put((byte) kind).putShort((short) arg);
		send(b.array());
	}

	void action(int action, int a, int b) {
		byte[] packet = {'3', 'D', 'S', 'A', (byte) ++actionSeq, (byte) action, (byte) a, (byte) b};
		for (int i = 0; i < 3; i++) send(packet); // the real app repeats each action three times
	}

	void menuTap(int index, int across) {
		Menu m = menu;
		ByteBuffer b = ByteBuffer.allocate(10).order(ByteOrder.LITTLE_ENDIAN);
		ByteBuffer b4 = ByteBuffer.allocate(11).order(ByteOrder.LITTLE_ENDIAN);
		if (protocol >= 4) b = b4;
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 4).put((byte) index).put((byte) across);
		b.putShort((short) (m == null ? 0 : m.layout));
		if (protocol >= 4) b.put((byte) (index >> 8));
		for (int i = 0; i < 3; i++) send(b.array());
	}

	/** The "Chat" button: a line typed on the 3DS keyboard. */
	void chat(String text) {
		byte[] utf = text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
		ByteBuffer b = ByteBuffer.allocate(10 + utf.length).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 6).put((byte) 0).put((byte) utf.length);
		b.putShort((short) 0).put(utf);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	void menuText(int index, String text) {
		Menu m = menu;
		byte[] utf = text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
		int head = protocol >= 4 ? 11 : 10;
		ByteBuffer b = ByteBuffer.allocate(head + utf.length).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 5).put((byte) index).put((byte) utf.length);
		b.putShort((short) (m == null ? 0 : m.layout));
		if (protocol >= 4) b.put((byte) (index >> 8));
		b.put(utf);
		for (int i = 0; i < 3; i++) send(b.array());
	}

	private void run() {
		byte[] buf = new byte[2048];
		DatagramPacket packet = new DatagramPacket(buf, buf.length);
		long lastInput = 0;
		while (running) {
			long now = System.currentTimeMillis();
			if (pc != null && now - lastInput >= 50) {
				send(input);
				lastInput = now;
			}
			try {
				packet.setLength(buf.length);
				socket.receive(packet);
			} catch (SocketTimeoutException e) {
				continue;
			} catch (IOException e) {
				return;
			}
			int len = packet.getLength();
			if (len < 4 || buf[0] != '3' || buf[1] != 'D' || buf[2] != 'S') continue;
			if (buf[3] == 'H') {
				pc = packet.getSocketAddress();
				helloLength = len;
				if (len >= 9) assetsId = ByteBuffer.wrap(buf, 5, 4).order(ByteOrder.LITTLE_ENDIAN).getInt();
				pairCode = len >= 11 ? (buf[9] & 0xFF) | (buf[10] & 0xFF) << 8 : -1;
				helloCount++;
			} else if (buf[3] == 'M' && len >= 5) {
				byte[] payload = new byte[len - 5];
				System.arraycopy(buf, 5, payload, 0, payload.length);
				record(buf[4], payload);
			}
		}
	}

	private void record(int type, byte[] p) {
		ByteBuffer in = ByteBuffer.wrap(p).order(ByteOrder.LITTLE_ENDIAN);
		switch (type) {
			case 1 -> {
				if (p.length == 1025 && p[0] >= 0 && p[0] < 2) fontParts[p[0]] = p;
			}
			case 2 -> palette = p;
			case 3 -> {
				state = p;
				statePackets++;
			}
			case 4 -> {
				chunkPackets++;
				int count = p[2] & 0xFF;
				for (int i = 0; i < count && 3 + (i + 1) * 520 <= p.length; i++) {
					int at = 3 + i * 520;
					byte[] colours = new byte[512]; // colours then heights
					System.arraycopy(p, at + 8, colours, 0, 512);
					chunks.put(key(in.getInt(at), in.getInt(at + 4)), colours);
				}
			}
			case 5 -> inventory = p;
			case 6 -> icons.put(in.getShort(0) & 0xFFFF, p);
			case 7 -> recordMenu(in, p);
			case 9 -> {
				if (p.length == 1025 && p[0] >= 0 && p[0] < 32) logoParts[p[0]] = p;
			}
			case 8 -> {
				if (p.length == 1025 && p[0] >= 0 && p[0] < 48) skinParts[p[0]] = p;
			}
			case 10 -> {
				settings = p;
				settingsPackets++;
			}
			case 11 -> recordContainer(in);
			case 16 -> recordRecipes(in);
			case 12 -> {
				if (p.length < 1 || p.length != 1 + (p[0] & 0xFF) * 32) throw new IllegalStateException("waypoint packet of " + p.length + " bytes");
				waypoints = p;
				waypointPackets++;
			}
			case 13 -> rgbChunkPackets++;
			case 14 -> mapStylePackets++;
			case 15 -> radarPackets++;
			default -> { }
		}
	}

	private void recordMenu(ByteBuffer in, byte[] p) {
		menuPackets++;
		int rev = in.getShort() & 0xFFFF, layout = in.getShort() & 0xFFFF;
		int menuFlags = in.get();
		boolean open = (menuFlags & 1) != 0;
		int total, first, count;
		if (protocol >= 4) {
			total = in.getShort() & 0xFFFF;
			first = in.getShort() & 0xFFFF;
			count = in.getShort() & 0xFFFF;
		} else {
			total = in.get() & 0xFF;
			first = in.get() & 0xFF;
			count = in.get() & 0xFF;
		}
		Menu m = pending;
		if (m == null || m.rev != rev) {
			m = new Menu();
			m.rev = rev;
			m.items = new MenuItem[total];
			pending = m;
		}
		m.layout = layout;
		m.open = open;
		m.titleScreen = (menuFlags & 2) != 0;
		m.guiWidth = in.getShort() & 0xFFFF;
		m.guiHeight = in.getShort() & 0xFFFF;
		m.canvasHeight = in.getShort() & 0xFFFF;
		byte[] title = new byte[in.get() & 0xFF];
		in.get(title);
		m.title = new String(title, java.nio.charset.StandardCharsets.US_ASCII);
		for (int i = 0; i < count; i++) {
			MenuItem item = new MenuItem();
			item.kind = in.get() & 0xFF;
			item.flags = in.get() & 0xFF;
			item.x = in.getShort();
			item.y = in.getShort();
			item.w = in.getShort() & 0xFFFF;
			item.h = in.getShort() & 0xFFFF;
			item.bx = in.getShort() & 0xFFFF;
			item.by = in.getShort() & 0xFFFF;
			item.bw = in.getShort() & 0xFFFF;
			item.bh = in.getShort() & 0xFFFF;
			item.value = in.get() & 0xFF;
			byte[] label = new byte[in.get() & 0xFF];
			in.get(label);
			item.label = new String(label, java.nio.charset.StandardCharsets.US_ASCII);
			if (first + i < m.items.length) m.items[first + i] = item;
		}
		if (in.hasRemaining()) throw new IllegalStateException("menu packet has " + in.remaining() + " stray bytes");
		for (MenuItem item : m.items) if (item == null) return;
		menu = m;
	}

	private void recordContainer(ByteBuffer in) {
		containerPackets++;
		int rev = in.getShort() & 0xFFFF, layout = in.getShort() & 0xFFFF, flags = in.get() & 0xFF;
		int w = in.getShort() & 0xFFFF, h = in.getShort() & 0xFFFF;
		int total = in.get() & 0xFF, first = in.get() & 0xFF, count = in.get() & 0xFF;
		byte[] title = new byte[in.get() & 0xFF];
		in.get(title);
		Container c = pendingContainer;
		if (c == null || c.rev != rev || c.slots.length != total) {
			c = new Container();
			c.rev = rev;
			c.slots = new Slot[total];
			pendingContainer = c;
		}
		c.layout = layout;
		c.flags = flags;
		c.w = w;
		c.h = h;
		c.title = new String(title, java.nio.charset.StandardCharsets.US_ASCII);
		for (int i = 0; i < count; i++) {
			Slot s = new Slot();
			s.x = in.getShort();
			s.y = in.getShort();
			s.item = in.getShort() & 0xFFFF;
			s.count = in.get() & 0xFF;
			s.damage = in.get() & 0xFF;
			s.flags = in.get() & 0xFF;
			if (first + i < c.slots.length) c.slots[first + i] = s;
		}
		if (in.hasRemaining()) throw new IllegalStateException("container packet has " + in.remaining() + " stray bytes");
		for (Slot s : c.slots) if (s == null) return;
		container = c;
	}

	private void recordRecipes(ByteBuffer in) {
		recipePackets++;
		Recipes r = new Recipes();
		r.rev = in.getShort() & 0xFFFF;
		r.open = (in.get() & 1) != 0;
		int count = in.get() & 0xFF;
		byte[] query = new byte[in.get() & 0xFF];
		if (count > 200 || query.length > 32) throw new IllegalStateException("recipe packet with " + count + " recipes, search of " + query.length);
		in.get(query);
		r.query = new String(query, java.nio.charset.StandardCharsets.US_ASCII);
		r.items = new int[count];
		r.counts = new int[count];
		for (int i = 0; i < count; i++) {
			r.items[i] = in.getShort() & 0xFFFF;
			r.counts[i] = in.get() & 0xFF;
			in.get();
		}
		if (in.hasRemaining()) throw new IllegalStateException("recipe packet has " + in.remaining() + " stray bytes");
		recipes = r;
	}

	static long key(int cx, int cz) {
		return ((long) cx << 32) | (cz & 0xFFFFFFFFL);
	}

	private void send(byte[] data) {
		SocketAddress to = pc;
		if (to == null) return;
		try {
			socket.send(new DatagramPacket(data, data.length, to));
		} catch (IOException ignored) {
			// test will notice missing replies
		}
	}

	private byte[] inputPacket(int keys, int cx, int cy, int sx, int sy, int soft) {
		ByteBuffer b = ByteBuffer.allocate(protocol >= 4 ? 23 : 21).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'P'}).putInt(keys);
		b.putShort((short) cx).putShort((short) cy).putShort((short) sx).putShort((short) sy);
		b.putShort((short) 0).putShort((short) 0).put((byte) soft);
		if (protocol >= 4) b.put((byte) 0xFF).put((byte) protocol); // battery unknown, then the version
		return b.array();
	}

	@Override
	public void close() {
		running = false;
		socket.close();
	}
}
