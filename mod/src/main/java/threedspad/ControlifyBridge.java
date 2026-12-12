package threedspad;

import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.function.Supplier;

import dev.isxander.controlify.api.action.ActionBinding;
import dev.isxander.controlify.impl.Controlify;
import dev.isxander.controlify.impl.config.settings.profile.ProfileSettings;
import dev.isxander.controlify.impl.controller.ControllerImpl;
import dev.isxander.controlify.impl.controller.ControllerInfo;
import dev.isxander.controlify.impl.controller.battery.BatteryLevelComponent;
import dev.isxander.controlify.impl.controller.battery.PowerState;
import dev.isxander.controlify.impl.controller.input.InputComponentImpl;
import dev.isxander.controlify.impl.controller.misc.DriverNameComponent;
import dev.isxander.controlify.impl.controller.misc.UIDComponent;
import dev.isxander.controlify.impl.controllermanager.ControllerManager;
import dev.isxander.controlify.impl.controllermanager.ControllerType;
import dev.isxander.controlify.impl.controllermanager.UniqueControllerID;
import dev.isxander.controlify.impl.driver.Driver;
import dev.isxander.controlify.impl.hid.HIDID;
import dev.isxander.controlify.impl.input.mapping.GamepadInputs;
import dev.isxander.controlify.impl.input.pipeline.InputPipeline;
import dev.isxander.controlify.impl.input.signal.PhysicalInputSignal;
import dev.isxander.controlify.impl.input.signal.PhysicalSignal;
import dev.isxander.controlify.impl.utils.CUtil;
import net.minecraft.client.Minecraft;
import net.minecraft.resources.Identifier;

/**
 * The ONLY class that touches Controlify internals. It presents the 3DS to
 * Controlify 4.1.x as one more gamepad: a ControllerImpl with a Driver that
 * feeds the latest network input into Controlify's input pipeline every update.
 *
 * Everything visual (Nintendo glyphs, default bindings, the controller icon)
 * is plain resource files under assets/threedspad keyed by {@link #TYPE}, which
 * Controlify picks up by itself. assets/controlify/controller/
 * controller_identification.json5 gives the 3DS the made-up {@link #HID}, so
 * that Controlify's re-identification on every resource reload maps it back to
 * {@link #TYPE} and leaves it alone (otherwise it would try to reopen it
 * through SDL and drop it).
 */
public final class ControlifyBridge {
	public static final Identifier TYPE = Identifier.fromNamespaceAndPath("threedspad", "n3ds");
	/** Not a USB id: 0x10000 is out of USB's 16-bit range, so no real device can share it. */
	static final HIDID HID = new HIDID(0x3D5, 0x10000);
	private static final String NAME = "New Nintendo 3DS";
	public static final String UID = "threedspad-n3ds";

	// Full deflection as reported by libctru, with a little margin so "all the way" really is 1.0
	private static final float CIRCLE_PAD_RANGE = 145f;
	private static final float C_STICK_RANGE = 135f;

	private static final Identifier DROP = Identifier.fromNamespaceAndPath("controlify", "drop");

	private static volatile boolean ready;

	private final Supplier<PadInput> input;
	private final ZoomToggle zoom;
	private static volatile Set<Identifier> lastHeld = Set.of();

	/** Whether the 3DS last reported this Controlify input as held (after the zoom and SELECT toggles); for the game test. */
	public static boolean rawHeld(Identifier input) {
		return lastHeld.contains(input);
	}
	private ControllerImpl controller;
	private PadDriver driver;

	ControlifyBridge(Supplier<PadInput> input, ZoomToggle zoom) {
		this.input = input;
		this.zoom = zoom;
	}

	static void markReady() {
		ready = true;
	}

	/** Call every client tick: adds the controller when the 3DS appears and removes it when it goes. */
	public void sync(boolean padConnected) {
		if (!ready) return;
		if (padConnected && controller == null) {
			attach();
		} else if (!padConnected && controller != null) {
			detach();
		}
	}

	/** True while the button bound to "drop" is held on the 3DS. */
	boolean dropHeld() {
		ControllerImpl entity = controller;
		PadDriver pad = driver;
		if (entity == null || pad == null) return false;
		try {
			var action = entity.input().getAction(DROP);
			if (action == null) return false;
			for (ActionBinding binding : action.bindings()) {
				if (pad.held(binding.input().physicalInputs())) return true;
			}
			return false;
		} catch (RuntimeException e) {
			return false;
		}
	}

	private void attach() {
		Optional<ControllerManager> managerOpt = Controlify.instance().getControllerManager();
		if (managerOpt.isEmpty()) return;
		ControllerManager manager = managerOpt.get();

		try {
			ControllerType type = Controlify.instance().controllerTypeManager().getControllerType(HID);
			if (!type.id().equals(TYPE)) {
				// our controller_identification.json5 did not load; still show up, with our glyphs and binds
				type = new ControllerType(TYPE, Optional.of(NAME), Optional.empty(), false, false);
			}
			ControllerInfo info = new ControllerInfo(PadId.INSTANCE, type, HID);
			PadDriver padDriver = new PadDriver();
			ControllerImpl entity = new ControllerImpl(
					info,
					padDriver,
					CUtil.LOGGER.createSubLogger("Controlcraft3DS"),
					Controlify.instance().config().getActiveProfile(),
					ProfileSettings.createDefault()
			);
			// Before addController: it may select the controller and update it at once.
			controller = entity;
			driver = padDriver;
			manager.addController(entity, true);
		} catch (Throwable t) {
			ThreeDSPadClient.LOGGER.error("Could not register the 3DS with Controlify", t);
			controller = null;
			driver = null;
			try {
				// do not leave a half-registered controller behind
				if (manager.getControllerByUcid(PadId.INSTANCE).isPresent()) manager.removeController(PadId.INSTANCE);
			} catch (Throwable ignored) {
				// nothing more we can do
			}
			ready = false; // do not retry every tick
		}
	}

	private void detach() {
		controller = null;
		driver = null;
		Controlify.instance().getControllerManager().ifPresent(manager -> {
			try {
				if (manager.getControllerByUcid(PadId.INSTANCE).isPresent()) manager.removeController(PadId.INSTANCE);
			} catch (Throwable t) {
				ThreeDSPadClient.LOGGER.error("Could not remove the 3DS from Controlify", t);
			}
		});
	}

	private enum PadId implements UniqueControllerID {
		INSTANCE;

		@Override
		public String toString() {
			return "Controlcraft3DS";
		}
	}

	/** Turns each snapshot of the 3DS's input into the change signals Controlify's pipeline expects. */
	private final class PadDriver implements Driver {
		private static final Set<Identifier> BUTTONS = Set.of(
				GamepadInputs.SOUTH_BUTTON, GamepadInputs.EAST_BUTTON, GamepadInputs.WEST_BUTTON, GamepadInputs.NORTH_BUTTON,
				GamepadInputs.LEFT_SHOULDER_BUTTON, GamepadInputs.RIGHT_SHOULDER_BUTTON,
				GamepadInputs.LEFT_STICK_BUTTON, GamepadInputs.RIGHT_STICK_BUTTON,
				GamepadInputs.BACK_BUTTON, GamepadInputs.START_BUTTON, GamepadInputs.GUIDE_BUTTON,
				GamepadInputs.DPAD_UP_BUTTON, GamepadInputs.DPAD_DOWN_BUTTON, GamepadInputs.DPAD_LEFT_BUTTON, GamepadInputs.DPAD_RIGHT_BUTTON);
		private static final Set<Identifier> AXES = Set.of(
				GamepadInputs.LEFT_TRIGGER_AXIS, GamepadInputs.RIGHT_TRIGGER_AXIS,
				GamepadInputs.LEFT_STICK_AXIS_UP, GamepadInputs.LEFT_STICK_AXIS_DOWN,
				GamepadInputs.LEFT_STICK_AXIS_LEFT, GamepadInputs.LEFT_STICK_AXIS_RIGHT,
				GamepadInputs.RIGHT_STICK_AXIS_UP, GamepadInputs.RIGHT_STICK_AXIS_DOWN,
				GamepadInputs.RIGHT_STICK_AXIS_LEFT, GamepadInputs.RIGHT_STICK_AXIS_RIGHT);

		private final InputPipeline pipeline = new InputPipeline();
		private final Map<Identifier, Boolean> buttons = new HashMap<>();
		private final Map<Identifier, Float> axes = new HashMap<>();
		private volatile Set<Identifier> held = Set.of();
		private BatteryLevelComponent batteryComponent;
		private long lastFrame = -1;
		private boolean selectOn, selectWasHeld;

		boolean held(Set<Identifier> inputs) {
			return !inputs.isEmpty() && held.containsAll(inputs);
		}

		@Override
		public void addComponents(ControllerImpl controller) {
			controller.addComponent(new DriverNameComponent(NAME));
			controller.addComponent(new UIDComponent(UID));
			controller.addComponent(batteryComponent = new BatteryLevelComponent());
			controller.addComponent(new InputComponentImpl(controller.info().type().id(), pipeline, BUTTONS, AXES, true));
		}

		@Override
		public void update(ControllerImpl controller) {
			PadInput pad = input.get();
			Map<Identifier, Boolean> b = new LinkedHashMap<>();
			// Face buttons by position: on Nintendo pads A is on the right and B at the bottom.
			b.put(GamepadInputs.EAST_BUTTON, pad.held(PadInput.KEY_A));
			b.put(GamepadInputs.SOUTH_BUTTON, pad.held(PadInput.KEY_B));
			b.put(GamepadInputs.NORTH_BUTTON, pad.held(PadInput.KEY_X));
			b.put(GamepadInputs.WEST_BUTTON, pad.held(PadInput.KEY_Y));
			b.put(GamepadInputs.LEFT_SHOULDER_BUTTON, pad.held(PadInput.KEY_L));
			b.put(GamepadInputs.RIGHT_SHOULDER_BUTTON, pad.held(PadInput.KEY_R));
			// SELECT toggles in game (the player list by default: press to show, press again to hide); in a
			// screen it is a plain button and the toggle lets go.
			boolean select = pad.held(PadInput.KEY_SELECT);
			Minecraft mc = Minecraft.getInstance();
			if (mc.gui.screen() != null || mc.player == null) selectOn = false;
			else if (select && !selectWasHeld) selectOn = !selectOn;
			selectWasHeld = select;
			b.put(GamepadInputs.BACK_BUTTON, selectOn || (select && mc.gui.screen() != null));
			b.put(GamepadInputs.START_BUTTON, pad.held(PadInput.KEY_START));
			b.put(GamepadInputs.DPAD_UP_BUTTON, pad.held(PadInput.KEY_DUP));
			b.put(GamepadInputs.DPAD_DOWN_BUTTON, pad.held(PadInput.KEY_DDOWN));
			// With Zoomify installed, d-pad left toggles its zoom in game and Controlify does not see it (see ZoomToggle).
			boolean left = pad.held(PadInput.KEY_DLEFT);
			b.put(GamepadInputs.DPAD_LEFT_BUTTON, !zoom.takeDpadLeft(left) && left);
			b.put(GamepadInputs.DPAD_RIGHT_BUTTON, pad.held(PadInput.KEY_DRIGHT));
			// The 3DS sticks do not click; two touch-screen buttons stand in.
			b.put(GamepadInputs.LEFT_STICK_BUTTON, (pad.soft() & PadInput.SOFT_LEFT_STICK) != 0);
			b.put(GamepadInputs.RIGHT_STICK_BUTTON, (pad.soft() & PadInput.SOFT_RIGHT_STICK) != 0);

			Map<Identifier, Float> a = new LinkedHashMap<>();
			float lx = axis(pad.circleX(), CIRCLE_PAD_RANGE), ly = axis(pad.circleY(), CIRCLE_PAD_RANGE);
			float rx = axis(pad.cStickX(), C_STICK_RANGE), ry = axis(pad.cStickY(), C_STICK_RANGE);
			a.put(GamepadInputs.LEFT_STICK_AXIS_RIGHT, Math.max(0, lx));
			a.put(GamepadInputs.LEFT_STICK_AXIS_LEFT, Math.max(0, -lx));
			a.put(GamepadInputs.LEFT_STICK_AXIS_UP, Math.max(0, ly));
			a.put(GamepadInputs.LEFT_STICK_AXIS_DOWN, Math.max(0, -ly));
			a.put(GamepadInputs.RIGHT_STICK_AXIS_RIGHT, Math.max(0, rx));
			a.put(GamepadInputs.RIGHT_STICK_AXIS_LEFT, Math.max(0, -rx));
			a.put(GamepadInputs.RIGHT_STICK_AXIS_UP, Math.max(0, ry));
			a.put(GamepadInputs.RIGHT_STICK_AXIS_DOWN, Math.max(0, -ry));
			// ZL and ZR are digital on the 3DS.
			a.put(GamepadInputs.LEFT_TRIGGER_AXIS, pad.held(PadInput.KEY_ZL) ? 1f : 0f);
			a.put(GamepadInputs.RIGHT_TRIGGER_AXIS, pad.held(PadInput.KEY_ZR) ? 1f : 0f);

			long now = System.nanoTime();
			// Releases first, so a button that moved to another input never looks like a chord.
			for (boolean down : List.of(false, true)) {
				b.forEach((id, value) -> {
					if (value == down && !value.equals(buttons.getOrDefault(id, false))) {
						buttons.put(id, value);
						pipeline.accept(new PhysicalInputSignal.ButtonChanged(now, id, value));
					}
				});
			}
			a.forEach((id, value) -> {
				if (!value.equals(axes.getOrDefault(id, 0f))) {
					axes.put(id, value);
					pipeline.accept(new PhysicalInputSignal.AxisMoved(now, id, value));
				}
			});
			pipeline.accept(new PhysicalSignal.Frame(now, lastFrame < 0 ? 0 : now - lastFrame));
			lastFrame = now;

			Set<Identifier> nowHeld = new java.util.HashSet<>();
			buttons.forEach((id, value) -> { if (value) nowHeld.add(id); });
			axes.forEach((id, value) -> { if (value > 0.5f) nowHeld.add(id); });
			held = Set.copyOf(nowHeld);
			lastHeld = held;

			batteryComponent.setBatteryLevel(power(pad.battery()));
		}

		/** The 3DS reports its battery in five bars rather than a percentage. */
		private static PowerState power(int battery) {
			if (battery == PadInput.BATTERY_UNKNOWN) return new PowerState.Unknown();
			int percent = Math.min(battery & 7, 5) * 20;
			if ((battery & 0x80) == 0) return new PowerState.Depleting(percent);
			return percent >= 100 ? new PowerState.Full() : new PowerState.Charging(percent);
		}

		private static float axis(int raw, float range) {
			return Math.clamp(raw / range, -1f, 1f);
		}
	}
}
