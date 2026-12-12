package threedspad;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.util.function.BiConsumer;
import java.util.function.Consumer;

import net.fabricmc.fabric.api.client.rendering.v1.hud.HudElement;
import net.fabricmc.fabric.api.client.screen.v1.ScreenEvents;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.InputType;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.AbstractWidget;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.client.input.MouseButtonInfo;

/**
 * The places where Minecraft 26.3 and 26.4 (with their Fabric API) differ in
 * source. Everything here compiles against both and the same bytecode runs on
 * both, so the rest of the mod can be written once. Use these instead of:
 * <ul>
 * <li>{@code widget.visible}: public in 26.3, protected in 26.4 (which adds isVisible(), missing in 26.3);</li>
 * <li>{@code new KeyEvent(key, scancode, modifiers)}: 26.4 adds a fourth "repeat" argument;</li>
 * <li>a {@code (graphics, delta) ->} HudElement lambda: 26.4's HudElement.extractRenderState drops the DeltaTracker;</li>
 * <li>a {@code (screen, graphics, mouseX, mouseY, delta) ->} ScreenEvents.AfterExtract lambda: 26.4 drops the last three.</li>
 * </ul>
 * And call {@link #pointerInput} before a synthesized click: 26.4's AbstractWidget.isMouseOver
 * ignores the mouse unless the last input was the mouse (26.3 does not check). Synthesized
 * clicks use {@link #leftButton}: 26.4 numbers mouse buttons like SDL (left = 1) and checks
 * it, for example in the world list; 26.3 uses GLFW's 0.
 * The listener classes below declare both versions' method; the game calls the one its version has.
 */
public final class McCompat {
	private McCompat() {
	}

	private static final VarHandle VISIBLE;
	private static final MethodHandle KEY_EVENT;
	private static final int LEFT_BUTTON;

	static {
		try {
			VISIBLE = MethodHandles.privateLookupIn(AbstractWidget.class, MethodHandles.lookup())
					.findVarHandle(AbstractWidget.class, "visible", boolean.class);
			MethodHandle keyEvent = null;
			for (var constructor : KeyEvent.class.getConstructors()) {
				if (constructor.getParameterCount() == 3 || constructor.getParameterCount() == 4) {
					keyEvent = MethodHandles.publicLookup().unreflectConstructor(constructor);
				}
			}
			if (keyEvent == null) throw new NoSuchMethodException("KeyEvent(int, int, int[, boolean])");
			KEY_EVENT = keyEvent;
			int left = 0; // 26.3: GLFW numbering, and no isLeftMouse() to ask
			try {
				var isLeft = MouseButtonInfo.class.getMethod("isLeftMouse");
				for (int button = 0; button <= 1; button++) {
					if ((boolean) isLeft.invoke(new MouseButtonInfo(button, 0))) left = button;
				}
			} catch (NoSuchMethodException absent) {
				// 26.3
			}
			LEFT_BUTTON = left;
		} catch (ReflectiveOperationException e) {
			throw new ExceptionInInitializerError(e);
		}
	}

	/** {@code widget.visible} on every version. */
	public static boolean visible(AbstractWidget widget) {
		return (boolean) VISIBLE.get(widget);
	}

	/** A key press (not a repeat) with the given GLFW key code, scancode and modifiers. */
	public static KeyEvent keyPress(int key, int scancode, int modifiers) {
		try {
			return (KeyEvent) (KEY_EVENT.type().parameterCount() == 4
					? KEY_EVENT.invoke(key, scancode, modifiers, false)
					: KEY_EVENT.invoke(key, scancode, modifiers));
		} catch (Throwable t) {
			throw new IllegalStateException("Could not create a KeyEvent", t);
		}
	}

	/** Marks the next input as a pointer (a touch counts as one), so 26.4 lets synthesized clicks reach widgets. */
	public static void pointerInput(Minecraft mc) {
		mc.setLastInputType(InputType.MOUSE);
	}

	/** The left mouse button's number in {@link MouseButtonInfo} on this version. */
	public static int leftButton() {
		return LEFT_BUTTON;
	}

	/** A HUD element that draws with {@code draw} on every version. */
	public static HudElement hud(Consumer<GuiGraphicsExtractor> draw) {
		return new Hud(draw);
	}

	/** A screen after-extract listener that draws with {@code draw} on every version. */
	public static ScreenEvents.AfterExtract afterExtract(BiConsumer<Screen, GuiGraphicsExtractor> draw) {
		return new AfterExtract(draw);
	}

	// No @Override: each version sees only one of the two methods as the interface's.
	private record Hud(Consumer<GuiGraphicsExtractor> draw) implements HudElement {
		public void extractRenderState(GuiGraphicsExtractor graphics, DeltaTracker delta) { // 26.3
			draw.accept(graphics);
		}

		public void extractRenderState(GuiGraphicsExtractor graphics) { // 26.4
			draw.accept(graphics);
		}
	}

	private record AfterExtract(BiConsumer<Screen, GuiGraphicsExtractor> draw) implements ScreenEvents.AfterExtract {
		public void afterExtract(Screen screen, GuiGraphicsExtractor graphics, int mouseX, int mouseY, float delta) { // 26.3
			draw.accept(screen, graphics);
		}

		public void afterExtract(Screen screen, GuiGraphicsExtractor graphics) { // 26.4
			draw.accept(screen, graphics);
		}
	}
}
