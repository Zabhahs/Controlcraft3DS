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
	private volatile byte[] input = inputPacket(0, 0, 0, 0, 0, 0);
	private volatile boolean running = true;
	private int actionSeq;

	FakePad() throws IOException {
		socket = new DatagramSocket(8889, java.net.InetAddress.getLoopbackAddress());
		socket.setSoTimeout(100);
		Thread thread = new Thread(this::run, "fake 3DS");
		thread.setDaemon(true);
		thread.start();
	}

	void setInput(int keys, int circleX, int circleY, int cStickX, int cStickY, int soft) {
		input = inputPacket(keys, circleX, circleY, cStickX, cStickY, soft);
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
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 4).put((byte) index).put((byte) across);
		b.putShort((short) (m == null ? 0 : m.layout));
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
		ByteBuffer b = ByteBuffer.allocate(10 + utf.length).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'A'}).put((byte) ++actionSeq).put((byte) 5).put((byte) index).put((byte) utf.length);
		b.putShort((short) (m == null ? 0 : m.layout)).put(utf);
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
			default -> { }
		}
	}

	private void recordMenu(ByteBuffer in, byte[] p) {
		menuPackets++;
		int rev = in.getShort() & 0xFFFF, layout = in.getShort() & 0xFFFF;
		int menuFlags = in.get();
		boolean open = (menuFlags & 1) != 0;
		int total = in.get() & 0xFF, first = in.get() & 0xFF, count = in.get() & 0xFF;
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

	private static byte[] inputPacket(int keys, int cx, int cy, int sx, int sy, int soft) {
		ByteBuffer b = ByteBuffer.allocate(21).order(ByteOrder.LITTLE_ENDIAN);
		b.put(new byte[] {'3', 'D', 'S', 'P'}).putInt(keys);
		b.putShort((short) cx).putShort((short) cy).putShort((short) sx).putShort((short) sy);
		b.putShort((short) 0).putShort((short) 0).put((byte) soft);
		return b.array();
	}

	@Override
	public void close() {
		running = false;
		socket.close();
	}
}
