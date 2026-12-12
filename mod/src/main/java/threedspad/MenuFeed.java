package threedspad;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.AbstractSelectionList;
import net.minecraft.client.gui.components.AbstractSliderButton;
import net.minecraft.client.gui.components.AbstractStringWidget;
import net.minecraft.client.gui.components.AbstractWidget;
import net.minecraft.client.gui.components.EditBox;
import net.minecraft.client.gui.components.ObjectSelectionList;
import net.minecraft.client.gui.components.events.ContainerEventHandler;
import net.minecraft.client.gui.components.events.GuiEventListener;
import net.minecraft.client.gui.screens.ChatScreen;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.client.gui.components.SplashRenderer;
import net.minecraft.network.chat.Component;
import threedspad.mixin.SplashAccess;
import threedspad.mixin.TitleScreenAccess;
import net.minecraft.client.gui.screens.inventory.AbstractContainerScreen;
import net.minecraft.client.gui.screens.multiplayer.ServerSelectionList;
import net.minecraft.client.gui.screens.worldselection.WorldSelectionList;
import net.minecraft.client.input.MouseButtonEvent;
import net.minecraft.client.input.MouseButtonInfo;
import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.world.level.storage.LevelSummary;

import threedspad.mixin.SliderAccess;

/**
 * Mirrors whatever menu is open (title screen, world and server lists, options,
 * pause menu, menus added by other mods) to the 3DS as a list of widgets, and
 * turns taps and typed text from the 3DS back into clicks on those widgets.
 * Works on any screen built from standard widgets; see PROTOCOL.md, type 7.
 */
final class MenuFeed {
	private static final int TYPE_MENU = 7;
	private static final int KIND_BUTTON = 1, KIND_SLIDER = 2, KIND_TEXT = 3, KIND_LABEL = 4, KIND_ROW = 5, KIND_SPLASH = 6;
	private static final int FLAG_ACTIVE = 1, FLAG_FOCUSED = 2, FLAG_SELECTED = 4, FLAG_OFFSCREEN = 8;
	private static final int ACTION_TAP = 4, ACTION_TEXT = 5;
	private static final int MAX_ITEMS_V3 = 96, MAX_ITEMS_V4 = 400, MAX_LABEL = 80, MAX_TITLE = 40;
	private static final int CANVAS_WIDTH = 320, MARGIN = 4, GAP = 3;
	private static final int KEY_ENTER = 257;

	private static final class Item {
		int kind, flags, value;
		int x, y, w, h;         // where it is on the PC screen (GUI units)
		int bx, by, bw, bh;     // where the 3DS draws it on the bottom screen
		String label = "";
		AbstractWidget widget;  // null for a plain list row
		AbstractSelectionList<?> list;
		GuiEventListener entry; // the list entry this item belongs to
		int listIndex, entryIndex;
	}

	private static final class Row {
		double key;
		final List<Item> items = new ArrayList<>();
	}

	private final Link link;
	private Screen screen;              // the screen `items` was built from
	private List<Item> items = List.of();
	private byte[] lastBlob = new byte[0];
	private int rev, layout;
	private boolean forceSend = true, repeatFull;
	private long lastFullTick;
	private int closedSends;
	private boolean failed;
	private int proto = 3, maxItems = MAX_ITEMS_V3;  // the 3DS's protocol: 4 has 16-bit counts and longer menus

	MenuFeed(Link link) {
		this.link = link;
	}

	void reset() {
		forceSend = true;
	}

	/** Lets go of the screen and its widgets while nothing is being mirrored (3DS gone or in battery saver). */
	void clear() {
		screen = null;
		items = List.of();
		lastBlob = new byte[0];
		forceSend = true;
	}

	void tick(Minecraft mc, long tick, int protocol) {
		if (protocol != proto) {
			proto = protocol;
			maxItems = protocol >= 4 ? MAX_ITEMS_V4 : MAX_ITEMS_V3;
			lastBlob = new byte[0];      // another header format: send everything again
			forceSend = true;
		}
		if (tick % 2 != 0 && !forceSend) return;

		Screen current = mc.gui.screen();
		boolean open = current != null && !(current instanceof AbstractContainerScreen<?>);
		List<Item> built = List.of();
		int canvasHeight = 0;
		if (open) {
			try {
				built = collect(current);
				canvasHeight = arrange(built);
				String splash = splash(current);
				if (splash != null && built.size() < maxItems) {
					// Top screen only: no place on the touch layout, never tappable.
					Item item = new Item();
					item.kind = KIND_SPLASH;
					item.label = splash;
					built = new ArrayList<>(built);
					built.add(item);
				}
			} catch (RuntimeException e) {
				// A screen from another mod did something unexpected: show no menu rather than break the game.
				if (!failed) {
					failed = true;
					ThreeDSPadClient.LOGGER.warn("Could not mirror {} to the 3DS", current.getClass().getName(), e);
				}
				built = List.of();
			}
		}

		byte[] title = open ? text(title(current), MAX_TITLE, false) : new byte[0];
		int guiWidth = open ? current.width : 0, guiHeight = open ? current.height : 0;

		// Everything the 3DS will see, as one blob: if it is unchanged there is nothing new to say.
		ByteBuffer blob = ByteBuffer.allocate(16 + title.length + built.size() * (20 + MAX_LABEL)).order(ByteOrder.LITTLE_ENDIAN);
		ByteBuffer shape = ByteBuffer.allocate(8 + built.size() * 20).order(ByteOrder.LITTLE_ENDIAN);
		blob.put((byte) (open ? (current instanceof TitleScreen ? 3 : 1) : 0)).putShort((short) guiWidth).putShort((short) guiHeight).putShort((short) canvasHeight).put(title);
		shape.putInt(open ? System.identityHashCode(current) : 0).putInt(built.size());
		int[] starts = new int[built.size() + 1];
		for (int i = 0; i < built.size(); i++) {
			Item item = built.get(i);
			starts[i] = blob.position();
			byte[] label = text(item.label, MAX_LABEL, item.kind == KIND_ROW);
			blob.put((byte) item.kind).put((byte) item.flags);
			blob.putShort((short) item.x).putShort((short) item.y).putShort((short) item.w).putShort((short) item.h);
			blob.putShort((short) item.bx).putShort((short) item.by).putShort((short) item.bw).putShort((short) item.bh);
			blob.put((byte) item.value).put((byte) label.length).put(label);
			shape.put((byte) item.kind).putShort((short) item.bx).putShort((short) item.by).putShort((short) item.bw).putShort((short) item.bh);
			shape.putShort((short) item.w).putShort((short) item.h);
			if (item.list == null) shape.putShort((short) item.x).putShort((short) item.y);
		}
		starts[built.size()] = blob.position();
		byte[] now = Arrays.copyOf(blob.array(), blob.position());

		boolean changed = !Arrays.equals(now, lastBlob);
		if (changed) {
			rev = (rev + 1) & 0xFFFF;
			lastBlob = now;
			layout = Arrays.hashCode(Arrays.copyOf(shape.array(), shape.position())) & 0xFFFF;
		}
		screen = open ? current : null;
		items = built;

		// Full menu when it changes and once more shortly after (in case of loss); in between, a header-only
		// packet twice a second keeps the 3DS's menu alive without resending every item. A closed menu needs
		// no keepalive: say so three times, then stay quiet.
		boolean full = changed || forceSend;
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
		int sendable = full ? built.size() : 0;

		int index = 0;
		do {
			ByteBuffer out = ByteBuffer.allocate(1100).order(ByteOrder.LITTLE_ENDIAN);
			out.putShort((short) rev).putShort((short) layout).put((byte) (open ? (screen instanceof TitleScreen ? 3 : 1) : 0));
			boolean v4 = proto >= 4;
			if (v4) out.putShort((short) built.size()).putShort((short) index);
			else out.put((byte) built.size()).put((byte) index);
			int countAt = out.position();
			if (v4) out.putShort((short) 0);
			else out.put((byte) 0);
			out.putShort((short) guiWidth).putShort((short) guiHeight).putShort((short) canvasHeight);
			out.put((byte) title.length).put(title);
			int count = 0;
			while (index < sendable && out.position() + (starts[index + 1] - starts[index]) <= 1090) {
				out.put(now, starts[index], starts[index + 1] - starts[index]);
				index++;
				count++;
			}
			if (v4) out.putShort(countAt, (short) count);
			else out.put(countAt, (byte) count);
			link.send(TYPE_MENU, out.array(), out.position());
		} while (index < sendable);
	}

	/** A tap or typed text from the 3DS. Ignored unless it was aimed at the menu that is still showing. */
	@SuppressWarnings({"rawtypes", "unchecked"})
	void apply(Minecraft mc, Link.Action action) {
		if (screen == null || mc.gui.screen() != screen || action.layout() != layout || action.item() >= items.size()) {
			ThreeDSPadClient.LOGGER.debug("Ignored 3DS menu action {} on item {}: layout {} vs {}, screen current {}", action.action(), action.item(),
					action.layout(), layout, screen != null && mc.gui.screen() == screen);
			return;
		}
		Item item = items.get(action.item());
		if (item.kind == KIND_SPLASH) return;
		try {
			if (action.action() == ACTION_TEXT) {
				if (item.widget instanceof EditBox box && box.isActive() && action.text() != null) {
					screen.setFocused(box);
					box.setValue(action.text());
					if (screen instanceof ChatScreen chat && !action.text().isBlank()) {
						// In the chat screen OK on the 3DS keyboard means "send", as Enter does on the PC.
						chat.handleChatInput(action.text(), true);
						mc.gui.setScreen(null);
					}
				}
				return;
			}
			if (action.action() != ACTION_TAP) return;
			McCompat.pointerInput(Minecraft.getInstance());

			if (item.widget != null) {
				AbstractWidget widget = item.widget;
				if (!widget.isActive()) return;
				double across = item.kind == KIND_SLIDER ? action.b() / 255.0 : 0.5;
				double x = widget.getX() + Math.clamp(across * widget.getWidth(), 0.5, Math.max(0.5, widget.getWidth() - 0.5));
				double y = widget.getY() + widget.getHeight() / 2.0;
				// The primary-button number differs between game versions; a widget only reacts to the one it accepts.
				for (int button = 0; button <= 1; button++) {
					MouseButtonEvent click = new MouseButtonEvent(x, y, new MouseButtonInfo(button, 0));
					if (widget.mouseClicked(click, false)) {
						widget.mouseReleased(click);
						break;
					}
				}
			} else if (item.list != null && item.entry instanceof ObjectSelectionList.Entry entry) {
				AbstractSelectionList list = item.list;
				if (!list.children().contains(entry)) return;
				if (list.getSelected() == entry) {
					// Second tap on the selected row: open it, as Enter or a double click would.
					if (!entry.keyPressed(McCompat.keyPress(KEY_ENTER, 0, 0))) {
						MouseButtonEvent click = new MouseButtonEvent(entry.getX() + entry.getWidth() / 2.0,
								entry.getY() + entry.getHeight() / 2.0, new MouseButtonInfo(McCompat.leftButton(), 0));
						entry.mouseClicked(click, true);
					}
				} else {
					screen.setFocused(list);
					list.setFocused(entry);
					list.setSelected(entry);
				}
			}
		} catch (RuntimeException e) {
			ThreeDSPadClient.LOGGER.warn("3DS menu action failed on {}", screen.getClass().getName(), e);
		}
		forceSend = true;
	}

	/** The splash of the title screen ("Also try Terraria!"), or null. */
	private static String splash(Screen screen) {
		if (!(screen instanceof TitleScreen)) return null;
		SplashRenderer renderer = ((TitleScreenAccess) screen).threedspad$splash();
		if (renderer == null) return null;
		Component text = ((SplashAccess) renderer).threedspad$text();
		return text == null || text.getString().isBlank() ? null : text.getString();
	}

	private static String title(Screen screen) {
		if (screen instanceof TitleScreen) return "Minecraft";
		return screen.getTitle() == null ? "" : screen.getTitle().getString();
	}

	// ---------------------------------------------------------------- collecting

	private List<Item> collect(Screen screen) {
		List<Item> fixed = new ArrayList<>(), listed = new ArrayList<>();
		int[] lists = {0};
		walk(screen.children(), null, null, 0, fixed, listed, lists, 0);
		List<Item> all = new ArrayList<>(fixed.subList(0, Math.min(fixed.size(), maxItems)));
		// Buttons outside lists always make it; long lists are cut off at what one menu can carry.
		for (Item item : listed) {
			if (all.size() >= maxItems) break;
			all.add(item);
		}
		return all;
	}

	private void walk(List<? extends GuiEventListener> children, AbstractSelectionList<?> list,
			GuiEventListener entry, int entryIndex, List<Item> fixed, List<Item> listed, int[] lists, int depth) {
		if (depth > 6) return;
		for (GuiEventListener child : children) {
			if (child instanceof AbstractSelectionList<?> inner) {
				if (!McCompat.visible(inner) || list != null) continue;
				int listIndex = lists[0]++;
				int index = 0;
				for (GuiEventListener row : inner.children()) {
					if (listed.size() >= maxItems * 2) break;
					int before = listed.size();
					if (row instanceof ContainerEventHandler container) {
						walk(container.children(), inner, row, index, fixed, listed, lists, depth + 1);
					}
					if (listed.size() == before && row instanceof ObjectSelectionList.Entry<?> plain) {
						Item item = new Item();
						item.kind = KIND_ROW;
						item.label = rowLabel(plain);
						item.x = plain.getX();
						item.y = plain.getY();
						item.w = plain.getWidth();
						item.h = plain.getHeight();
						item.flags = FLAG_ACTIVE
								| (inner.getSelected() == row ? FLAG_SELECTED : 0)
								| (inner.isFocused() && inner.getFocused() == row ? FLAG_FOCUSED : 0);
						item.list = inner;
						item.entry = row;
						listed.add(item);
					}
					for (int i = before; i < listed.size(); i++) {
						Item item = listed.get(i);
						item.listIndex = listIndex;
						item.entryIndex = index;
						if (item.y + item.h <= inner.getY() || item.y >= inner.getBottom()) item.flags |= FLAG_OFFSCREEN;
					}
					index++;
				}
			} else if (child instanceof ContainerEventHandler container) {
				if (child instanceof AbstractWidget widget && !McCompat.visible(widget)) continue;
				walk(container.children(), list, entry, entryIndex, fixed, listed, lists, depth + 1);
			} else if (child instanceof AbstractWidget widget) {
				if (!McCompat.visible(widget) || widget.getWidth() <= 0 || widget.getHeight() <= 0) continue;
				Item item = new Item();
				item.widget = widget;
				item.x = widget.getX();
				item.y = widget.getY();
				item.w = widget.getWidth();
				item.h = widget.getHeight();
				item.flags = (widget.isActive() ? FLAG_ACTIVE : 0) | (widget.isFocused() ? FLAG_FOCUSED : 0);
				if (widget instanceof EditBox box) {
					item.kind = KIND_TEXT;
					item.label = box.getValue();
				} else if (widget instanceof AbstractSliderButton slider) {
					item.kind = KIND_SLIDER;
					item.value = (int) Math.round(Math.clamp(((SliderAccess) slider).threedspad$value(), 0.0, 1.0) * 255.0);
					item.label = widget.getMessage().getString();
				} else if (widget instanceof AbstractStringWidget) {
					item.kind = KIND_LABEL;
					item.flags &= ~FLAG_ACTIVE;
					item.label = widget.getMessage().getString();
				} else {
					item.kind = KIND_BUTTON;
					item.label = widget.getMessage().getString();
				}
				if (list != null) {
					item.list = list;
					item.entry = entry;
					listed.add(item);
				} else {
					fixed.add(item);
				}
			}
		}
	}

	private static String rowLabel(ObjectSelectionList.Entry<?> row) {
		try {
			if (row instanceof WorldSelectionList.WorldListEntry world) {
				LevelSummary summary = world.getLevelSummary();
				return summary.getLevelName() + "\n" + summary.getLevelId() + " - " + summary.getInfo().getString();
			}
			if (row instanceof ServerSelectionList.OnlineServerEntry server) {
				ServerData data = server.getServerData();
				String status = data.status == null ? "" : data.status.getString();
				return data.name + "\n" + data.ip + (status.isEmpty() ? "" : "  " + status);
			}
			return row.getNarration().getString();
		} catch (RuntimeException ignored) {
			// fall through to a blank row: still tappable
		}
		return "";
	}

	// ---------------------------------------------------------------- bottom-screen layout

	/**
	 * Re-lays the widgets out for a 320-pixel-wide touch screen: same rows, same
	 * order, but every row spans the full width at a finger-friendly height, with
	 * list contents slotted in where the list sits. Returns the canvas height and
	 * leaves the items sorted in reading order.
	 */
	private static int arrange(List<Item> items) {
		List<Row> rows = new ArrayList<>();

		List<Item> fixed = new ArrayList<>();
		for (Item item : items) if (item.list == null) fixed.add(item);
		fixed.sort(Comparator.<Item>comparingDouble(i -> i.y + i.h / 2.0).thenComparingInt(i -> i.x));
		Row open = null;
		for (Item item : fixed) {
			double centre = item.y + item.h / 2.0;
			if (open == null || Math.abs(centre - open.key) > 6) {
				open = new Row();
				open.key = centre;
				rows.add(open);
			}
			open.items.add(item);
		}
		for (Row row : rows) row.items.sort(Comparator.comparingInt(i -> i.x));

		Row entryRow = null;
		int lastList = -1, lastEntry = -1;
		for (Item item : items) {
			if (item.list == null) continue;
			if (entryRow == null || item.listIndex != lastList || item.entryIndex != lastEntry) {
				entryRow = new Row();
				entryRow.key = item.list.getY() + item.listIndex * 0.25 + item.entryIndex * 1e-4 + 1e-5;
				rows.add(entryRow);
				lastList = item.listIndex;
				lastEntry = item.entryIndex;
			}
			entryRow.items.add(item);
		}

		// Icon-only buttons (language, accessibility) are too narrow to label next to big ones: give them a row of their own.
		List<Row> extras = new ArrayList<>();
		for (Row row : rows) {
			if (row.items.size() < 2) continue;
			Row extra = null;
			for (int i = row.items.size() - 1; i >= 0; i--) {
				Item item = row.items.get(i);
				if (item.w > 24 || item.kind != KIND_BUTTON || row.items.size() < 2) continue;
				if (extra == null) {
					extra = new Row();
					extra.key = row.key + 0.01;
				}
				extra.items.add(0, item);
				row.items.remove(i);
			}
			if (extra != null) extras.add(extra);
		}
		rows.addAll(extras);
		rows.sort(Comparator.comparingDouble(r -> r.key));

		int y = MARGIN;
		List<Item> ordered = new ArrayList<>(items.size());
		for (Row row : rows) {
			int height = 12;
			for (Item item : row.items) {
				int wanted = switch (item.kind) {
					case KIND_LABEL -> 12;
					case KIND_ROW -> item.label.indexOf('\n') >= 0 ? 30 : 20;
					default -> 24;
				};
				height = Math.max(height, wanted);
			}
			int count = row.items.size();
			int available = CANVAS_WIDTH - 2 * MARGIN - GAP * (count - 1);
			int total = 0;
			for (Item item : row.items) total += Math.max(item.w, 30);
			int x = MARGIN;
			for (int i = 0; i < count; i++) {
				Item item = row.items.get(i);
				int width = i == count - 1 ? CANVAS_WIDTH - MARGIN - x : Math.max(8, available * Math.max(item.w, 30) / total);
				item.bx = x;
				item.by = y;
				item.bw = Math.max(1, width);
				item.bh = height;
				x += width + GAP;
				ordered.add(item);
			}
			y += height + GAP;
		}
		items.clear();
		items.addAll(ordered);
		return y + MARGIN - GAP;
	}

	/** ASCII for the 3DS font, formatting codes stripped, at most max bytes. */
	private static byte[] text(String text, int max, boolean keepNewline) {
		byte[] out = new byte[max];
		int n = 0;
		boolean newlineUsed = false;
		for (int i = 0; i < text.length() && n < max; i++) {
			char c = text.charAt(i);
			if (c == '§') {
				i++; // colour/format code
			} else if (c == '\n') {
				if (keepNewline && !newlineUsed) {
					out[n++] = '\n';
					newlineUsed = true;
				} else {
					out[n++] = ' ';
				}
			} else {
				out[n++] = (byte) (c >= 32 && c < 127 ? c : '?');
			}
		}
		return Arrays.copyOf(out, n);
	}
}
