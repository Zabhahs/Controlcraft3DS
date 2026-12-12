package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.inventory.AbstractContainerScreen;
import net.minecraft.client.gui.screens.inventory.CreativeModeInventoryScreen;
import net.minecraft.client.gui.screens.inventory.InventoryScreen;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.entity.player.Inventory;
import net.minecraft.world.inventory.AbstractContainerMenu;
import net.minecraft.world.inventory.ChestMenu;
import net.minecraft.world.inventory.ContainerInput;
import net.minecraft.world.inventory.DispenserMenu;
import net.minecraft.world.inventory.HopperMenu;
import net.minecraft.world.inventory.ShulkerBoxMenu;
import net.minecraft.world.inventory.Slot;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.ItemStack;
import threedspad.mixin.ContainerScreenAccess;

/**
 * Mirrors an open chest, furnace, crafting table... to the 3DS touch screen (PROTOCOL.md, type 11) and carries out
 * what is done there (action 7): tap = shift-click, drag onto a slot = move, drag onto Throw = throw, and for
 * chest-like containers the bulk buttons Take all / Store all / Store matching. A crafting table is flagged so the
 * 3DS offers controller crafting (RecipeFeed), whose B button closes it (op 7). Protocol 4 only.
 */
final class ContainerFeed {
	private static final int TYPE_CONTAINER = 11;
	private static final int ACTION_CONTAINER = 7;
	private static final int OP_QUICK = 1, OP_MOVE = 2, OP_THROW = 3, OP_TAKE_ALL = 4, OP_STORE_ALL = 5, OP_STORE_MATCHING = 6, OP_CLOSE = 7;
	private static final int MAX_SLOTS = 128, MAX_TITLE = 40, SLOTS_PER_PACKET = 100;

	private final Link link;
	private AbstractContainerScreen<?> screen;  // what `slots` was built from
	private final List<Slot> slots = new ArrayList<>();
	private boolean storage, crafting;
	private byte[] lastBlob = new byte[0];
	private int rev, layout;
	private boolean forceSend = true, repeatFull, wasOpen;
	private long lastFullTick;
	private int closedSends;

	ContainerFeed(Link link) {
		this.link = link;
	}

	void reset() {
		forceSend = true;
	}

	void clear() {
		screen = null;
		slots.clear();
		lastBlob = new byte[0];
		forceSend = true;
	}

	/** The screens mirrored here: every container screen but the player's own inventory (the 3DS shows that anyway). */
	static boolean handles(Screen s) {
		return s instanceof AbstractContainerScreen<?> && !(s instanceof InventoryScreen) && !(s instanceof CreativeModeInventoryScreen);
	}

	void tick(Minecraft mc, long tick) {
		if (tick % 2 != 0 && !forceSend) return;
		Screen current = mc.gui.screen();
		boolean open = handles(current) && mc.player != null;
		AbstractContainerScreen<?> acs = open ? (AbstractContainerScreen<?>) current : null;

		slots.clear();
		int w = 0, h = 0;
		byte[] title = new byte[0];
		if (open) {
			AbstractContainerMenu menu = acs.getMenu();
			for (Slot slot : menu.slots) {
				if (slots.size() >= MAX_SLOTS) break;
				if (slot.isActive()) slots.add(slot);
			}
			ContainerScreenAccess access = (ContainerScreenAccess) acs;
			w = Math.clamp(access.threedspad$imageWidth(), 1, 1024);
			h = Math.clamp(access.threedspad$imageHeight(), 1, 1024);
			title = GameFeed.ascii(acs.getTitle().getString(), MAX_TITLE);
			int end = 0;
			while (end < title.length && title[end] != 0) end++;
			title = Arrays.copyOf(title, end);
			storage = isStorage(menu);
			crafting = RecipeFeed.handles(menu);
		}
		screen = acs;

		// Everything the 3DS will see, as one blob; the layout is what decides where taps land.
		ByteBuffer blob = ByteBuffer.allocate(8 + title.length + slots.size() * 9).order(ByteOrder.LITTLE_ENDIAN);
		ByteBuffer shape = ByteBuffer.allocate(16 + slots.size() * 4).order(ByteOrder.LITTLE_ENDIAN);
		blob.putShort((short) w).putShort((short) h).put((byte) ((storage ? 1 : 0) | (crafting ? 2 : 0))).put(title);
		shape.putInt(open ? acs.getMenu().containerId : -1).putInt(open ? System.identityHashCode(acs) : 0).putShort((short) w).putShort((short) h);
		int slotsAt = blob.position();
		for (Slot slot : slots) {
			ItemStack stack = slot.getItem();
			boolean player = slot.container instanceof Inventory;
			blob.putShort((short) slot.x).putShort((short) slot.y);
			if (stack.isEmpty()) {
				blob.putShort((short) 0).put((byte) 0).put((byte) 0);
			} else {
				blob.putShort((short) BuiltInRegistries.ITEM.getId(stack.getItem()));
				blob.put((byte) Math.min(stack.getCount(), 255));
				blob.put((byte) (stack.isBarVisible() ? Math.clamp(stack.getBarWidth() * 255 / 13, 1, 255) : 0));
			}
			blob.put((byte) ((stack.hasFoil() ? 1 : 0) | (player ? 2 : 0)));
			shape.putShort((short) slot.x).putShort((short) slot.y);
		}
		byte[] now = Arrays.copyOf(blob.array(), blob.position());
		boolean changed = !Arrays.equals(now, lastBlob);
		if (changed) {
			rev = (rev + 1) & 0xFFFF;
			lastBlob = now;
			layout = Arrays.hashCode(Arrays.copyOf(shape.array(), shape.position())) & 0xFFFF;
		}

		// As for menus: in full on change and once more soon after, a header now and then to keep it alive,
		// "closed" three times.
		boolean full = changed || forceSend || (open && !wasOpen);
		wasOpen = open;
		if (full) {
			repeatFull = true;
			closedSends = 0;
		} else if (tick % 10 != 0) {
			return;
		} else if (!open) {
			if (closedSends >= 3) return;
			closedSends++;
		} else if (repeatFull || tick - lastFullTick >= 60) {
			repeatFull = false;
			full = true;
		}
		forceSend = false;
		if (full) lastFullTick = tick;
		int total = slots.size(), sendable = open && full ? total : 0;

		int index = 0;
		do {
			int count = Math.min(SLOTS_PER_PACKET, sendable - index);
			ByteBuffer out = ByteBuffer.allocate(13 + title.length + Math.max(count, 0) * 9).order(ByteOrder.LITTLE_ENDIAN);
			out.putShort((short) rev).putShort((short) layout);
			out.put((byte) ((open ? 1 : 0) | (open && storage ? 2 : 0) | (open && crafting ? 4 : 0)));
			out.putShort((short) w).putShort((short) h);
			out.put((byte) (open ? total : 0)).put((byte) index).put((byte) Math.max(count, 0));
			out.put((byte) title.length).put(title);
			if (count > 0) out.put(now, slotsAt + index * 9, count * 9);
			link.send(TYPE_CONTAINER, out.array(), out.position());
			index += Math.max(count, 0);
		} while (index < sendable);
	}

	private static boolean isStorage(AbstractContainerMenu menu) {
		return menu instanceof ChestMenu || menu instanceof ShulkerBoxMenu || menu instanceof HopperMenu || menu instanceof DispenserMenu;
	}

	/** A tap, drag or bulk button from the 3DS: ignored unless it was aimed at the container that is still open. */
	void apply(Minecraft mc, LocalPlayer player, Link.Action action) {
		if (action.action() != ACTION_CONTAINER || player == null || mc.gameMode == null) return;
		if (screen == null || mc.gui.screen() != screen || action.layout() != layout) return;
		AbstractContainerMenu menu = screen.getMenu();
		if (player.containerMenu != menu) return;
		int id = menu.containerId;
		boolean carrying = !menu.getCarried().isEmpty();

		switch (action.a()) {
			case OP_QUICK -> {
				Slot s = slot(action.s1());
				if (s != null && s.hasItem()) mc.gameMode.handleContainerInput(id, s.index, 0, ContainerInput.QUICK_MOVE, player);
			}
			case OP_MOVE -> {
				Slot from = slot(action.s1()), to = slot(action.s2());
				if (from == null || to == null || from == to || carrying || !from.hasItem()) return;
				// By hand: pick up the stack, put it down on the target (picking up what was there), put that back.
				mc.gameMode.handleContainerInput(id, from.index, 0, ContainerInput.PICKUP, player);
				mc.gameMode.handleContainerInput(id, to.index, 0, ContainerInput.PICKUP, player);
				if (!menu.getCarried().isEmpty()) mc.gameMode.handleContainerInput(id, from.index, 0, ContainerInput.PICKUP, player);
			}
			case OP_THROW -> {
				Slot s = slot(action.s1());
				if (s != null && s.hasItem() && !carrying) mc.gameMode.handleContainerInput(id, s.index, 1, ContainerInput.THROW, player);
			}
			case OP_TAKE_ALL, OP_STORE_ALL, OP_STORE_MATCHING -> {
				if (!storage || carrying) return;
				Set<Item> inContainer = new HashSet<>();
				for (Slot s : slots) if (!(s.container instanceof Inventory) && s.hasItem()) inContainer.add(s.getItem().getItem());
				for (Slot s : new ArrayList<>(slots)) {
					if (!s.hasItem()) continue;
					boolean mine = s.container instanceof Inventory;
					boolean hotbar = mine && s.getContainerSlot() < 9;
					boolean move = switch (action.a()) {
						case OP_TAKE_ALL -> !mine;
						case OP_STORE_ALL -> mine && !hotbar;          // the hotbar stays: it is what you hold
						default -> mine && !hotbar && inContainer.contains(s.getItem().getItem());
					};
					if (move) mc.gameMode.handleContainerInput(id, s.index, 0, ContainerInput.QUICK_MOVE, player);
				}
			}
			case OP_CLOSE -> player.closeContainer();
			default -> { }
		}
	}

	private Slot slot(int wire) {
		return wire >= 0 && wire < slots.size() ? slots.get(wire) : null;
	}
}
