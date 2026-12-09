package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

import net.minecraft.client.Minecraft;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.entity.player.Inventory;
import net.minecraft.world.inventory.ContainerInput;
import net.minecraft.world.item.ItemStack;

/** Mirrors the player's inventory to the 3DS and carries out the moves tapped on its touch screen. */
final class InventoryFeed {
	private static final int TYPE_INVENTORY = 5;
	private static final int SLOTS = 41; // 0-8 hotbar, 9-35 main, 36-39 armour (feet..head), 40 off hand
	private static final int ACTION_SWAP = 1, ACTION_SELECT = 2, ACTION_DROP = 3;

	private final Link link;
	private byte[] lastSent = new byte[0];
	private long sentTick;
	private boolean repeated;
	private int touchSlot = -1, touchTicks, buttonTicks;
	private double touchOwed, buttonOwed;

	InventoryFeed(Link link) {
		this.link = link;
	}

	void reset() {
		lastSent = new byte[0];
	}

	void tick(LocalPlayer player, long tick) {
		Inventory inventory = player.getInventory();
		ByteBuffer out = ByteBuffer.allocate(SLOTS * 5).order(ByteOrder.LITTLE_ENDIAN);
		for (int slot = 0; slot < SLOTS; slot++) {
			ItemStack stack = inventory.getItem(slot);
			if (stack.isEmpty()) {
				out.putShort((short) 0).put((byte) 0).put((byte) 0).put((byte) 0);
				continue;
			}
			out.putShort((short) BuiltInRegistries.ITEM.getId(stack.getItem()));
			out.put((byte) Math.min(stack.getCount(), 255));
			// getBarWidth() is 0-13, as drawn under the item in the real inventory
			out.put((byte) (stack.isBarVisible() ? Math.clamp(stack.getBarWidth() * 255 / 13, 1, 255) : 0));
			out.put((byte) (stack.hasFoil() ? 1 : 0));
		}
		byte[] now = out.array();
		// On change, once more half a second later in case that packet was lost, then only every five seconds.
		boolean changed = !Arrays.equals(now, lastSent);
		if (changed) repeated = false;
		if (changed || tick - sentTick >= (repeated ? 100 : 10)) {
			if (!changed) repeated = true;
			sentTick = tick;
			lastSent = now;
			link.send(TYPE_INVENTORY, now, now.length);
		}
	}

	/** Moves are only safe while no other container is open and nothing is held on the cursor. */
	boolean usable(LocalPlayer player) {
		return !player.isSpectator()
				&& player.containerMenu == player.inventoryMenu
				&& player.containerMenu.getCarried().isEmpty();
	}

	void apply(Minecraft mc, LocalPlayer player, Link.Action action) {
		if (mc.gameMode == null || !usable(player)) return;
		int container = player.inventoryMenu.containerId;

		switch (action.action()) {
			case ACTION_SWAP -> {
				int a = menuSlot(action.a()), b = menuSlot(action.b());
				if (a < 0 || b < 0 || a == b) return;
				// Exactly what a player does by hand: pick up A, put it on B (picking up B), put that back on A.
				mc.gameMode.handleContainerInput(container, a, 0, ContainerInput.PICKUP, player);
				mc.gameMode.handleContainerInput(container, b, 0, ContainerInput.PICKUP, player);
				mc.gameMode.handleContainerInput(container, a, 0, ContainerInput.PICKUP, player);
				if (!player.containerMenu.getCarried().isEmpty()) {
					// A would not take B's item (armour slot, cursed armour): undo, so nothing is left on the cursor.
					mc.gameMode.handleContainerInput(container, b, 0, ContainerInput.PICKUP, player);
					mc.gameMode.handleContainerInput(container, a, 0, ContainerInput.PICKUP, player);
				}
			}
			case ACTION_SELECT -> {
				if (action.a() < 9) player.getInventory().setSelectedSlot(action.a());
			}
			case ACTION_DROP -> {
				int a = menuSlot(action.a());
				if (a < 0) return;
				boolean single = action.b() == 1; // the Drop button: one item now, more while it stays held
				mc.gameMode.handleContainerInput(container, a, single ? 0 : 1, ContainerInput.THROW, player);
				if (single) {
					touchSlot = a;
					touchTicks = 0;
					touchOwed = 0;
				}
			}
			default -> { }
		}
	}

	/**
	 * Holding a drop control keeps dropping single items, faster the longer it is held (the rate grows with the
	 * logarithm of the hold time). touchHeld is the 3DS Drop button, buttonHeld the controller's drop binding;
	 * the first item of each press is dropped elsewhere (by the tap action, or by Controlify).
	 */
	void dropTick(Minecraft mc, LocalPlayer player, boolean touchHeld, boolean buttonHeld) {
		boolean able = mc.gameMode != null && usable(player);
		if (touchSlot >= 0) {
			touchTicks++;
			// The tap and the "held" bit travel in separate packets: give the bit a moment to arrive.
			if (!able || (!touchHeld && touchTicks > 6)) touchSlot = -1;
			else if (touchHeld) touchOwed = repeat(mc, player, touchSlot, touchTicks, touchOwed);
		}
		if (buttonHeld && able && mc.gui.screen() == null) {
			buttonTicks++;
			buttonOwed = repeat(mc, player, 36 + player.getInventory().getSelectedSlot(), buttonTicks, buttonOwed);
		} else {
			buttonTicks = 0;
			buttonOwed = 0;
		}
	}

	/** Items per second after holding for the given time: nothing for 0.4 s, then 2.5 + 4 ln(1 + t), at most 20. */
	static double dropRate(int heldTicks) {
		double seconds = heldTicks / 20.0;
		if (seconds < 0.4) return 0;
		return Math.min(20.0, 2.5 + 4.0 * Math.log1p(seconds));
	}

	private double repeat(Minecraft mc, LocalPlayer player, int menuSlot, int heldTicks, double owed) {
		owed += dropRate(heldTicks) / 20.0;
		while (owed >= 1) {
			owed -= 1;
			mc.gameMode.handleContainerInput(player.inventoryMenu.containerId, menuSlot, 0, ContainerInput.THROW, player);
		}
		return owed;
	}

	/** Wire slot number -> slot index inside the player's inventory menu. */
	private static int menuSlot(int slot) {
		if (slot < 0 || slot >= SLOTS) return -1;
		if (slot < 9) return 36 + slot;        // hotbar
		if (slot < 36) return slot;            // main inventory
		if (slot < 40) return 8 - (slot - 36); // boots, leggings, chestplate, helmet -> 8, 7, 6, 5
		return 45;                             // off hand
	}
}
