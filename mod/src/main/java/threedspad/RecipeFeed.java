package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.inventory.AbstractContainerScreen;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.gui.screens.recipebook.RecipeCollection;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.util.context.ContextMap;
import net.minecraft.world.entity.player.StackedItemContents;
import net.minecraft.world.inventory.AbstractContainerMenu;
import net.minecraft.world.inventory.AbstractCraftingMenu;
import net.minecraft.world.inventory.ContainerInput;
import net.minecraft.world.inventory.CraftingMenu;
import net.minecraft.world.inventory.Slot;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.crafting.display.RecipeDisplay;
import net.minecraft.world.item.crafting.display.RecipeDisplayEntry;
import net.minecraft.world.item.crafting.display.ShapedCraftingRecipeDisplay;
import net.minecraft.world.item.crafting.display.ShapelessCraftingRecipeDisplay;
import net.minecraft.world.item.crafting.display.SlotDisplayContext;

/**
 * Controller crafting (PROTOCOL.md, type 13 and actions 9 and 10). While a crafting table is open, the recipes of the
 * player's recipe book that can be crafted right now, filtered by the search typed on the 3DS, are sent to its top
 * screen. Crafting one goes through the vanilla recipe book: "place recipe" fills the grid (the server moves the
 * ingredients), then a shift-click on the result takes what was made. Protocol 4 peers only; an older 3DS ignores
 * the packet and never sends the actions.
 */
final class RecipeFeed {
	private static final int TYPE_RECIPES = 13;
	private static final int ACTION_SEARCH = 9, ACTION_CRAFT = 10;
	private static final int MAX_RECIPES = 200, MAX_QUERY = 32;
	private static final int RESCAN_TICKS = 40; // also look again now and then: recipes get unlocked

	private final Link link;
	private AbstractContainerScreen<?> screen;   // the crafting table `entries` belongs to
	private final List<RecipeDisplayEntry> entries = new ArrayList<>();
	private final List<ItemStack> results = new ArrayList<>();
	private String query = "";
	private byte[] lastBlob = new byte[0];
	private int rev;
	private boolean forceSend = true, rescan = true, wasOpen;
	private long lastScanTick;
	private int fingerprint, closedSends;

	RecipeFeed(Link link) {
		this.link = link;
	}

	/** The menus with controller crafting: the crafting table's. */
	static boolean handles(AbstractContainerMenu menu) {
		return menu instanceof CraftingMenu;
	}

	void reset() {
		forceSend = true;
	}

	void clear() {
		screen = null;
		entries.clear();
		results.clear();
		query = "";
		lastBlob = new byte[0];
		forceSend = true;
	}

	void tick(Minecraft mc, long tick) {
		if (tick % 2 != 0 && !forceSend && !rescan) return;
		Screen current = mc.gui.screen();
		LocalPlayer player = mc.player;
		ClientLevel level = mc.level;
		boolean open = ContainerFeed.handles(current) && player != null && level != null
				&& handles(((AbstractContainerScreen<?>) current).getMenu());
		AbstractContainerScreen<?> acs = open ? (AbstractContainerScreen<?>) current : null;
		if (acs != screen) {
			screen = acs;
			query = "";                // every crafting table starts without a search
			rescan = true;
		}

		if (open) {
			AbstractCraftingMenu menu = (AbstractCraftingMenu) acs.getMenu();
			int now = contentsFingerprint(menu);
			if (rescan || now != fingerprint || tick - lastScanTick >= RESCAN_TICKS) {
				fingerprint = now;
				lastScanTick = tick;
				scan(player, level, menu);
			}
		} else {
			entries.clear();
			results.clear();
		}
		rescan = false;

		byte[] q = query.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
		ByteBuffer blob = ByteBuffer.allocate(1 + q.length + results.size() * 4).order(ByteOrder.LITTLE_ENDIAN);
		blob.put((byte) q.length).put(q);
		for (ItemStack stack : results) {
			blob.putShort((short) BuiltInRegistries.ITEM.getId(stack.getItem()));
			blob.put((byte) Math.clamp(stack.getCount(), 1, 255));
			blob.put((byte) (stack.hasFoil() ? 1 : 0));
		}
		byte[] list = Arrays.copyOf(blob.array(), blob.position());
		boolean changed = !Arrays.equals(list, lastBlob);
		if (changed) {
			rev = (rev + 1) & 0xFFFF;
			lastBlob = list;
		}

		// At once on change, then every 500 ms (the list is small, and the 3DS drops it after 2 s without one);
		// "closed" three times.
		boolean send = changed || forceSend || (open && !wasOpen);
		wasOpen = open;
		if (send) {
			closedSends = 0;
		} else if (tick % 10 != 0) {
			return;
		} else if (!open) {
			if (closedSends >= 3) return;
			closedSends++;
		}
		forceSend = false;

		ByteBuffer out = ByteBuffer.allocate(4 + list.length).order(ByteOrder.LITTLE_ENDIAN);
		out.putShort((short) rev).put((byte) (open ? 1 : 0)).put((byte) (open ? results.size() : 0));
		if (open) out.put(list);
		else out.put((byte) 0);
		link.send(TYPE_RECIPES, out.array(), out.position());
	}

	/** Cheap: changes whenever the inventory or the grid does, so the recipes are only checked again then. */
	private static int contentsFingerprint(AbstractCraftingMenu menu) {
		int h = 1;
		for (Slot slot : menu.slots) {
			ItemStack stack = slot.getItem();
			h = h * 31 + (stack.isEmpty() ? 0 : BuiltInRegistries.ITEM.getId(stack.getItem()) * 97 + stack.getCount());
		}
		return h;
	}

	/** The recipe book's crafting recipes that fit the 3x3 grid, can be made from what the player has and match the search. */
	private void scan(LocalPlayer player, ClientLevel level, AbstractCraftingMenu menu) {
		entries.clear();
		results.clear();
		StackedItemContents contents = new StackedItemContents();
		player.getInventory().fillStackedContents(contents);
		menu.fillCraftSlotsStackedContents(contents);
		ContextMap context = SlotDisplayContext.fromLevel(level);
		String search = query.strip().toLowerCase(Locale.ROOT);
		for (RecipeCollection collection : player.getRecipeBook().getCollections()) {
			for (RecipeDisplayEntry entry : collection.getRecipes()) {
				RecipeDisplay display = entry.display();
				if (!fits(display, menu) || !display.isEnabled(level.enabledFeatures()) || !entry.canCraft(contents)) continue;
				ItemStack result = entry.resultItems(context).stream().filter(s -> !s.isEmpty()).findFirst().orElse(ItemStack.EMPTY);
				if (result.isEmpty() || BuiltInRegistries.ITEM.getId(result.getItem()) >= 4096) continue; // the 3DS's icon range
				if (!search.isEmpty() && !matches(result, search)) continue;
				entries.add(entry);
				results.add(result);
				if (entries.size() >= MAX_RECIPES) return;
			}
		}
	}

	/** As the vanilla crafting recipe book decides: shaped recipes that fit the grid, shapeless ones with few enough ingredients. */
	private static boolean fits(RecipeDisplay display, AbstractCraftingMenu menu) {
		if (display instanceof ShapedCraftingRecipeDisplay shaped) {
			return shaped.width() <= menu.getGridWidth() && shaped.height() <= menu.getGridHeight();
		}
		if (display instanceof ShapelessCraftingRecipeDisplay shapeless) {
			return shapeless.ingredients().size() <= menu.getGridWidth() * menu.getGridHeight();
		}
		return false;
	}

	/** The search matches the item's name as shown, or its id ("oak_planks" for "oak pl"). */
	private static boolean matches(ItemStack stack, String search) {
		if (stack.getHoverName().getString().toLowerCase(Locale.ROOT).contains(search)) return true;
		String id = BuiltInRegistries.ITEM.getKey(stack.getItem()).getPath();
		return id.contains(search.replace(' ', '_'));
	}

	/** A search typed on the 3DS (action 9), or the recipe chosen with the controller (action 10). */
	void apply(Minecraft mc, LocalPlayer player, Link.Action action) {
		if (player == null || mc.gameMode == null || screen == null || mc.gui.screen() != screen) return;
		if (!(screen.getMenu() instanceof AbstractCraftingMenu menu) || player.containerMenu != menu) return;
		if (action.action() == ACTION_SEARCH) {
			query = clean(action.text());
			rescan = true;
			forceSend = true;
		} else if (action.action() == ACTION_CRAFT) {
			// Only for the list the 3DS saw, and only that recipe.
			int index = action.s1();
			if (action.layout() != rev || index >= entries.size()) return;
			if (BuiltInRegistries.ITEM.getId(results.get(index).getItem()) != action.item()) return;
			if (!menu.getCarried().isEmpty()) return;
			// The server fills the grid from the inventory (as many sets as fit with X), then the shift-click on the
			// result takes them out; both packets are handled in order, so the result is there when the click arrives.
			mc.gameMode.handlePlaceRecipe(menu.containerId, entries.get(index).id(), action.a() == 1);
			mc.gameMode.handleContainerInput(menu.containerId, menu.getResultSlot().index, 0, ContainerInput.QUICK_MOVE, player);
			rescan = true;
		}
	}

	/** Printable ASCII, at most 32 characters: what the 3DS sends, echoed back as is so it can tell the list is filtered. */
	private static String clean(String text) {
		if (text == null) return "";
		StringBuilder out = new StringBuilder();
		for (char c : text.toCharArray()) {
			if (c >= 32 && c < 127 && out.length() < MAX_QUERY) out.append(c);
		}
		return out.toString();
	}
}
