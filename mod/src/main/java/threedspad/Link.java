package threedspad;

import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * The UDP link to the 3DS (see PROTOCOL.md). A daemon thread finds the 3DS by
 * broadcasting hellos, then keeps the latest input report; everything that
 * touches the game is queued for the client thread.
 */
public final class Link {
	public static final int PORT = 8889;
	/** The mod listens here for "3DSF": a 3DS that was given this PC's address asks to be said hello to directly. */
	public static final int FIND_PORT = 8890;
	/** The protocol this mod speaks; a 3DS says which one it speaks in byte 22 of its input reports. */
	public static final int PROTOCOL = 5;
	private static final int FIND_MS = 15_000;          // a 3DSF keeps that 3DS on the hello list this long
	private static final int PEER_TIMEOUT_MS = 3000;
	private static final int STALE_INPUT_MS = 600;      // four missed heartbeats while something is held
	private static final int KEYBOARD_TIMEOUT_MS = 120_000; // the 3DS is silent while its system keyboard is open

	public record Request(int kind, int arg) {}
	/**
	 * One tap from the 3DS. layout: menu (4, 5), chat (6) and container (7) actions; the recipe list's rev (10).
	 * item: the menu item (4, 5); the recipe's result (10). s1, s2: container slots (7); s1 = the recipe (10).
	 * x, z: a new waypoint's block (8). text: 5, 6, 8 and 9.
	 */
	public record Action(int action, int a, int b, int layout, int item, int s1, int s2, int x, int z, String text) {
		public Action(int action, int a, int b, int layout, String text) {
			this(action, a, b, layout, a, 0, 0, 0, 0, text);
		}
	}

	public final ConcurrentLinkedQueue<Request> requests = new ConcurrentLinkedQueue<>();
	public final ConcurrentLinkedQueue<Action> actions = new ConcurrentLinkedQueue<>();

	private final DatagramSocket socket;
	private final InetAddress fixedAddress;
	private volatile InetSocketAddress peer;
	private volatile long lastPacketMs;
	private volatile PadInput input = PadInput.NEUTRAL;
	private final java.util.concurrent.atomic.AtomicInteger tapped = new java.util.concurrent.atomic.AtomicInteger();
	private final java.util.concurrent.atomic.AtomicInteger softTapped = new java.util.concurrent.atomic.AtomicInteger();
	private final int[] recentSeqs = {-1, -1, -1, -1}; // the 3DS can have up to 4 actions in flight, copies interleaved
	private int recentAt;
	private long lastActionMs;
	private List<InetAddress> broadcasts;
	private long broadcastsAt;
	private volatile int assetsId; // 0 until the game has loaded its resources: no hellos before that
	private final int pairCode;
	private volatile long identifyMs = Long.MIN_VALUE / 2;
	private volatile int padVersion = 3;
	private volatile InetAddress findTarget;
	private volatile long findMs = Long.MIN_VALUE / 2;
	private DatagramSocket findSocket;

	public Link(String fixedIp, int pairCode) throws IOException {
		this.pairCode = pairCode;
		this.socket = new DatagramSocket();
		this.socket.setBroadcast(true);
		this.socket.setSoTimeout(250);
		this.fixedAddress = fixedIp == null || fixedIp.isBlank() ? null : InetAddress.getByName(fixedIp.trim());

		Thread thread = new Thread(this::run, "Controlcraft3DS link");
		thread.setDaemon(true);
		thread.start();

		// Optional: if the port is taken (a second game on this PC), typed addresses just do not work for this one.
		try {
			findSocket = new DatagramSocket(FIND_PORT);
			Thread finder = new Thread(this::runFinder, "Controlcraft3DS finder");
			finder.setDaemon(true);
			finder.start();
		} catch (IOException e) {
			ThreeDSPadClient.LOGGER.info("UDP port {} is in use: a 3DS cannot find this game by its address", FIND_PORT);
		}
	}

	/** The address a 3DS last sent a find packet from, while that is fresh; null otherwise. */
	public InetAddress foundAddress() {
		InetAddress found = findTarget;
		return found != null && now() - findMs < FIND_MS ? found : null;
	}

	/** The protocol version both sides speak: 3 for an older 3DS app, which gets no protocol 4 packets. */
	public int protocol() {
		return peer == null ? 3 : Math.min(padVersion, PROTOCOL);
	}

	/** Monotonic milliseconds: wall-clock steps (NTP, the user changing the time) must not drop or pin the link. */
	private static long now() {
		return System.nanoTime() / 1_000_000L;
	}

	public boolean connected() {
		return peer != null;
	}

	/** The three symbols that identify this game to a 3DS choosing between several. */
	public int pairCode() {
		return pairCode;
	}

	/** True while a 3DS is showing its list of games and wants each of them to show its symbols. */
	public boolean identifyRequested() {
		return now() - identifyMs < 2000;
	}

	/**
	 * The latest report. If the 3DS has gone quiet (quit, lid closed, Wi-Fi dropped) its buttons and sticks read as
	 * released long before the link itself times out, so nothing stays held; the soft bits and battery are kept.
	 */
	public PadInput input() {
		PadInput latest = input;
		if (peer == null) return PadInput.NEUTRAL;
		if (now() - lastPacketMs > STALE_INPUT_MS) {
			// Only the states survive (battery saver, keyboard open); held touch buttons are released too.
			return new PadInput(0, 0, 0, 0, 0, latest.soft() & (PadInput.SOFT_BATTERY_SAVER | PadInput.SOFT_KEYBOARD), latest.battery());
		}
		return latest;
	}

	/** For the controller driver: like {@link #input}, plus any button that was pressed and released since the last call. */
	public PadInput takeInput() {
		PadInput latest = input();
		int taps = tapped.getAndSet(0), softTaps = softTapped.getAndSet(0);
		if ((taps | softTaps) == 0 || peer == null) return latest;
		return new PadInput(latest.keys() | taps, latest.circleX(), latest.circleY(), latest.cStickX(), latest.cStickY(),
				latest.soft() | softTaps, latest.battery());
	}

	/** Fingerprint of the resource packs in use, announced in every hello. */
	public void setAssetsId(int id) {
		boolean changed = assetsId != id;
		assetsId = id;
		InetSocketAddress to = peer;
		if (!changed || id == 0 || to == null) return;
		// Tell a connected 3DS at once, before any font, skin or icon built from the new packs can reach it.
		byte[] hello = hello(id);
		try {
			socket.send(new DatagramPacket(hello, hello.length, to.getAddress(), PORT));
		} catch (IOException ignored) {
			// the regular hello follows within a second
		}
	}

	/** Sends a data packet: "3DSM", the type byte, then the payload. Dropped silently when no 3DS is connected. */
	public void send(int type, byte[] payload, int length) {
		InetSocketAddress to = peer;
		if (to == null) return;
		byte[] data = new byte[5 + length];
		data[0] = '3'; data[1] = 'D'; data[2] = 'S'; data[3] = 'M';
		data[4] = (byte) type;
		System.arraycopy(payload, 0, data, 5, length);
		try {
			socket.send(new DatagramPacket(data, data.length, to));
		} catch (IOException ignored) {
			// Wi-Fi hiccup: the protocol resends state anyway
		}
	}

	private void run() {
		byte[] buf = new byte[256];
		DatagramPacket packet = new DatagramPacket(buf, buf.length);
		long lastHello = 0;

		while (!socket.isClosed()) {
			long now = now();
			int patience = (input.soft() & PadInput.SOFT_KEYBOARD) != 0 ? KEYBOARD_TIMEOUT_MS : PEER_TIMEOUT_MS;
			if (peer != null && now - lastPacketMs > patience) {
				peer = null;
				input = PadInput.NEUTRAL;
			}
			if (now - lastHello >= 1000) {
				sendHello();
				lastHello = now;
			}

			try {
				packet.setLength(buf.length);
				socket.receive(packet);
				handle(buf, packet.getLength(), (InetSocketAddress) packet.getSocketAddress());
			} catch (SocketTimeoutException ignored) {
				// loop round to send the next hello
			} catch (IOException e) {
				try {
					Thread.sleep(200);
				} catch (InterruptedException interrupted) {
					return;
				}
			}
		}
	}

	private void handle(byte[] buf, int len, InetSocketAddress from) {
		if (len < 4 || buf[0] != '3' || buf[1] != 'D' || buf[2] != 'S') return;
		// Only ever listen to devices on the local network.
		InetAddress address = from.getAddress();
		if (!address.isSiteLocalAddress() && !address.isLoopbackAddress() && !address.isLinkLocalAddress()) return;

		InetSocketAddress current = peer;
		if (current != null && !current.getAddress().equals(address)) return; // one 3DS at a time

		ByteBuffer in = ByteBuffer.wrap(buf, 0, len).order(ByteOrder.LITTLE_ENDIAN);
		switch (buf[3]) {
			case 'I' -> {
				if (from.getPort() == PORT) identifyMs = now();
			}
			case 'P' -> {
				if (len < 20) return;
				// A new 3DS must talk from the protocol's port and, if an address was configured, from that address.
				if (current == null && (from.getPort() != PORT || (fixedAddress != null && !fixedAddress.equals(address)))) return;
				int soft = len >= 21 ? buf[20] & 0xFF : 0;
				int keys = in.getInt(4);
				tapped.accumulateAndGet(keys & ~input.keys(), (a, b) -> a | b);
				// The touch-screen stick clicks ("Pick block", "Swap hands") are short taps too.
				softTapped.accumulateAndGet(soft & ~input.soft() & (PadInput.SOFT_LEFT_STICK | PadInput.SOFT_RIGHT_STICK), (a, b) -> a | b);
				input = new PadInput(keys, in.getShort(8), in.getShort(10), in.getShort(12), in.getShort(14), soft,
						len >= 22 ? buf[21] & 0xFF : PadInput.BATTERY_UNKNOWN);
				padVersion = len >= 23 ? Math.max(3, buf[22] & 0xFF) : 3;
				lastPacketMs = now();
				if (current == null) {
					java.util.Arrays.fill(recentSeqs, -1);
					tapped.set(0);
					softTapped.set(0);
					requests.clear();
					actions.clear();
					peer = from;
				}
			}
			case 'R' -> {
				if (len < 7 || current == null) return;
				Request request = new Request(buf[4] & 0xFF, in.getShort(5) & 0xFFFF);
				// The 3DS repeats unanswered requests; while the game is busy that must not pile up duplicates.
				if (requests.size() < 64 && !requests.contains(request)) requests.add(request);
			}
			case 'A' -> {
				if (len < 8 || current == null) return;
				int seq = buf[4] & 0xFF;
				int action = buf[5] & 0xFF, layout = 0, item = buf[6] & 0xFF, s1 = 0, s2 = 0, x = 0, z = 0;
				String text = null;
				boolean v4 = padVersion >= 4;
				if (action == 4 || action == 5) {
					// protocol 4: the item index's high byte follows the layout
					int head = v4 ? 11 : 10;
					if (len < head) return;
					layout = in.getShort(8) & 0xFFFF;
					if (v4) item |= (buf[10] & 0xFF) << 8;
					if (action == 5) {
						int n = buf[7] & 0xFF;
						if (n > 64 || len < head + n) return;
						text = new String(buf, head, n, java.nio.charset.StandardCharsets.UTF_8);
					}
				} else if (action == 6) {
					if (len < 10) return;
					layout = in.getShort(8) & 0xFFFF;
					int n = buf[7] & 0xFF;
					if (n > 120 || len < 10 + n) return;
					text = new String(buf, 10, n, java.nio.charset.StandardCharsets.UTF_8);
				} else if (action == 7) {
					if (len < 14) return;
					layout = in.getShort(8) & 0xFFFF;
					s1 = in.getShort(10) & 0xFFFF;
					s2 = in.getShort(12) & 0xFFFF;
				} else if (action == 8) {
					int n = buf[7] & 0xFF;
					if (len < 18 || n > 32 || len < 18 + n) return;
					x = in.getInt(10);
					z = in.getInt(14);
					text = new String(buf, 18, n, java.nio.charset.StandardCharsets.UTF_8);
				} else if (action == 9) {
					// recipe search typed on the 3DS (controller crafting)
					int n = buf[7] & 0xFF;
					if (len < 10 || n > 32 || len < 10 + n) return;
					text = new String(buf, 10, n, java.nio.charset.StandardCharsets.UTF_8);
				} else if (action == 10) {
					// craft a recipe: layout = the recipe list's rev, s1 = its index, item = its result
					if (len < 14) return;
					layout = in.getShort(8) & 0xFFFF;
					s1 = in.getShort(10) & 0xFFFF;
					item = in.getShort(12) & 0xFFFF;
				}
				// Each action is sent three times, possibly interleaved with the copies of another one.
				long nowMs = now();
				if (nowMs - lastActionMs > 1000) java.util.Arrays.fill(recentSeqs, -1);
				lastActionMs = nowMs;
				for (int recent : recentSeqs) if (recent == seq) return;
				recentSeqs[recentAt] = seq;
				recentAt = (recentAt + 1) % recentSeqs.length;
				if (actions.size() < 64) actions.add(new Action(action, buf[6] & 0xFF, buf[7] & 0xFF, layout, item, s1, s2, x, z, text));
			}
			default -> { }
		}
	}

	private byte[] hello(int assets) {
		return new byte[] {'3', 'D', 'S', 'H', PROTOCOL, (byte) assets, (byte) (assets >> 8), (byte) (assets >> 16),
				(byte) (assets >>> 24), (byte) pairCode, (byte) (pairCode >> 8)};
	}

	private void sendHello() {
		int assets = assetsId;
		if (assets == 0) return;
		byte[] hello = hello(assets);
		InetSocketAddress current = peer;
		List<InetAddress> targets = new ArrayList<>();
		if (current != null) {
			targets.add(current.getAddress());
		} else if (fixedAddress != null) {
			targets.add(fixedAddress);
		} else {
			// A 3DS that was given this PC's address (guest networks drop broadcasts): straight to it.
			InetAddress found = findTarget;
			if (found != null && now() - findMs < FIND_MS) targets.add(found);
			// Listing interfaces is slow on Windows: refresh the list every 15 s, not every hello.
			if (broadcasts == null || now() - broadcastsAt > 15_000) {
				broadcasts = broadcastAddresses();
				broadcastsAt = now();
			}
			targets.addAll(broadcasts);
		}
		for (InetAddress target : targets) {
			try {
				socket.send(new DatagramPacket(hello, hello.length, target, PORT));
			} catch (IOException ignored) {
				// interface down or no route: try again next second
			}
		}
	}

	/** "3DSF" from a 3DS on the local network: send our hellos to it too, for a while. */
	private void runFinder() {
		byte[] buf = new byte[16];
		DatagramPacket packet = new DatagramPacket(buf, buf.length);
		while (!findSocket.isClosed()) {
			try {
				packet.setLength(buf.length);
				findSocket.receive(packet);
				InetAddress from = packet.getAddress();
				if (packet.getLength() < 4 || buf[0] != '3' || buf[1] != 'D' || buf[2] != 'S' || buf[3] != 'F') continue;
				if (!from.isSiteLocalAddress() && !from.isLoopbackAddress() && !from.isLinkLocalAddress()) continue;
				boolean fresh = findTarget == null || !findTarget.equals(from) || now() - findMs >= FIND_MS;
				findTarget = from;
				findMs = now();
				if (fresh && peer == null) {
					ThreeDSPadClient.LOGGER.info("A 3DS at {} asked for this game by address", from.getHostAddress());
					byte[] hello = hello(assetsId);
					if (assetsId != 0) socket.send(new DatagramPacket(hello, hello.length, from, PORT));
				}
			} catch (IOException e) {
				try {
					Thread.sleep(200);
				} catch (InterruptedException interrupted) {
					return;
				}
			}
		}
	}

	private static List<InetAddress> broadcastAddresses() {
		List<InetAddress> result = new ArrayList<>();
		try {
			for (NetworkInterface nif : Collections.list(NetworkInterface.getNetworkInterfaces())) {
				if (!nif.isUp() || nif.isLoopback()) continue;
				for (InterfaceAddress ia : nif.getInterfaceAddresses()) {
					InetAddress broadcast = ia.getBroadcast();
					if (broadcast != null && !result.contains(broadcast)) result.add(broadcast);
				}
			}
			InetAddress limited = InetAddress.getByName("255.255.255.255");
			if (!result.contains(limited)) result.add(limited);
		} catch (IOException ignored) {
			// no usable interfaces right now
		}
		return result;
	}
}
