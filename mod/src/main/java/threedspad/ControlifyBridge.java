package threedspad;

import java.util.Optional;
import java.util.function.Supplier;

import dev.isxander.controlify.Controlify;
import dev.isxander.controlify.config.settings.profile.ProfileSettings;
import dev.isxander.controlify.controller.ControllerEntity;
import dev.isxander.controlify.controller.battery.BatteryLevelComponent;
import dev.isxander.controlify.controller.battery.PowerState;
import dev.isxander.controlify.controller.id.ControllerType;
import dev.isxander.controlify.controller.impl.ControllerStateImpl;
import dev.isxander.controlify.controller.info.ControllerInfo;
import dev.isxander.controlify.controller.info.DriverNameComponent;
import dev.isxander.controlify.controller.info.GUIDComponent;
import dev.isxander.controlify.controller.info.UIDComponent;
import dev.isxander.controlify.controller.input.GamepadInputs;
import dev.isxander.controlify.controller.input.InputComponent;
import dev.isxander.controlify.controllermanager.ControllerManager;
import dev.isxander.controlify.controllermanager.UniqueControllerID;
import dev.isxander.controlify.driver.Driver;
import dev.isxander.controlify.utils.CUtil;
import net.minecraft.client.Minecraft;
import net.minecraft.resources.Identifier;
import threedspad.mixin.ControllerManagerAccess;

/**
 * The ONLY class that touches Controlify internals. It presents the 3DS to
 * Controlify 3.5.x as one more gamepad: a ControllerEntity with a Driver that
 * pushes the latest network input every tick.
 *
 * Everything visual (Nintendo glyphs, default bindings, the controller icon)
 * is plain resource files under assets/threedspad keyed by {@link #TYPE}, which
 * Controlify picks up by itself.
 *
 * Porting to Controlify 4.x: the same three ideas exist under new names
 * (impl.controller.ControllerImpl, impl.driver.Driver, impl.controllermanager.
 * ControllerManager.addController/removeController). Only this file and the
 * mixin accessor need to change.
 */
public final class ControlifyBridge {
	public static final Identifier TYPE = Identifier.fromNamespaceAndPath("threedspad", "n3ds");
	private static final String NAME = "New Nintendo 3DS";
	private static final String UID = "threedspad-n3ds";

	// Full deflection as reported by libctru, with a little margin so "all the way" really is 1.0
	private static final float CIRCLE_PAD_RANGE = 145f;
	private static final float C_STICK_RANGE = 135f;

	private static volatile boolean ready;

	private final Supplier<PadInput> input;
	private final ZoomToggle zoom;
	private ControllerEntity controller;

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
		ControllerEntity entity = controller;
		if (entity == null) return false;
		try {
			var binding = entity.input().orElseThrow()
					.getBinding(net.minecraft.resources.Identifier.fromNamespaceAndPath("controlify", "drop"));
			return binding != null && binding.digitalNow();
		} catch (RuntimeException e) {
			return false;
		}
	}

	private void attach() {
		Optional<ControllerManager> managerOpt = Controlify.instance().getControllerManager();
		if (managerOpt.isEmpty() || !(managerOpt.get() instanceof ControllerManagerAccess access)) return;

		ControllerEntity added = null;
		try {
			ControllerType type = new ControllerType(NAME, "default", TYPE, false, false);
			// No HID info on purpose: Controlify re-identifies HID controllers on resource reload through SDL.
			ControllerInfo info = new ControllerInfo(PadId.INSTANCE, type, Optional.empty());
			ControllerEntity entity = new ControllerEntity(
					info,
					new PadDriver(),
					Controlify.instance().config().getActiveProfile(),
					ProfileSettings.createDefault(),
					CUtil.LOGGER.createSubLogger("Controlcraft3DS")
			);
			access.threedspad$addController(PadId.INSTANCE, entity);
			added = entity;
			access.threedspad$onControllerConnected(entity, true);
			controller = entity;
			// PlayStation habits: sneak is a toggle (it sits on the D-pad), sprint is held (A).
			if (ThreeDSPadClient.forceToggles()) {
				entity.settings().generic.toggleSneak = true;
				entity.settings().generic.toggleSprint = false;
			}
		} catch (Throwable t) {
			ThreeDSPadClient.LOGGER.error("Could not register the 3DS with Controlify", t);
			if (added != null) {
				try {
					access.threedspad$onControllerRemoved(added); // do not leave a half-registered controller behind
				} catch (Throwable ignored) {
					// nothing more we can do
				}
			}
			ready = false; // do not retry every tick
		}
	}

	private void detach() {
		ControllerEntity entity = controller;
		controller = null;
		Optional<ControllerManager> managerOpt = Controlify.instance().getControllerManager();
		if (managerOpt.isPresent() && managerOpt.get() instanceof ControllerManagerAccess access) {
			try {
				access.threedspad$onControllerRemoved(entity);
			} catch (Throwable t) {
				ThreeDSPadClient.LOGGER.error("Could not remove the 3DS from Controlify", t);
			}
		}
	}

	private enum PadId implements UniqueControllerID {
		INSTANCE;

		@Override
		public String toString() {
			return "Controlcraft3DS";
		}
	}

	private final class PadDriver implements Driver {
		private InputComponent inputComponent;
		private BatteryLevelComponent batteryComponent;
		private boolean selectOn, selectWasHeld;

		@Override
		public void addComponents(ControllerEntity controller) {
			controller.setComponent(new DriverNameComponent(NAME));
			controller.setComponent(new GUIDComponent(UID));
			controller.setComponent(new UIDComponent(UID));
			controller.setComponent(batteryComponent = new BatteryLevelComponent());
			controller.setComponent(inputComponent = new InputComponent(
					controller, 15, 10, 0, true, GamepadInputs.DEADZONE_GROUPS, controller.info().type().mappingId()));
		}

		@Override
		public void update(ControllerEntity controller, boolean outOfFocus) {
			PadInput pad = input.get();
			ControllerStateImpl state = new ControllerStateImpl();

			// Face buttons by position: on Nintendo pads A is on the right and B at the bottom.
			state.setButton(GamepadInputs.EAST_BUTTON, pad.held(PadInput.KEY_A));
			state.setButton(GamepadInputs.SOUTH_BUTTON, pad.held(PadInput.KEY_B));
			state.setButton(GamepadInputs.NORTH_BUTTON, pad.held(PadInput.KEY_X));
			state.setButton(GamepadInputs.WEST_BUTTON, pad.held(PadInput.KEY_Y));
			state.setButton(GamepadInputs.LEFT_SHOULDER_BUTTON, pad.held(PadInput.KEY_L));
			state.setButton(GamepadInputs.RIGHT_SHOULDER_BUTTON, pad.held(PadInput.KEY_R));
			// SELECT toggles in game (the player list by default: press to show, press again to hide); in a
			// screen it is a plain button and the toggle lets go.
			boolean select = pad.held(PadInput.KEY_SELECT);
			Minecraft mc = Minecraft.getInstance();
			if (mc.gui.screen() != null || mc.player == null) selectOn = false;
			else if (select && !selectWasHeld) selectOn = !selectOn;
			selectWasHeld = select;
			state.setButton(GamepadInputs.BACK_BUTTON, selectOn || (select && mc.gui.screen() != null));
			state.setButton(GamepadInputs.START_BUTTON, pad.held(PadInput.KEY_START));
			state.setButton(GamepadInputs.GUIDE_BUTTON, false);
			state.setButton(GamepadInputs.DPAD_UP_BUTTON, pad.held(PadInput.KEY_DUP));
			state.setButton(GamepadInputs.DPAD_DOWN_BUTTON, pad.held(PadInput.KEY_DDOWN));
			// With Zoomify installed, d-pad left toggles its zoom in game and Controlify does not see it (see ZoomToggle).
			boolean left = pad.held(PadInput.KEY_DLEFT);
			state.setButton(GamepadInputs.DPAD_LEFT_BUTTON, !zoom.takeDpadLeft(left) && left);
			state.setButton(GamepadInputs.DPAD_RIGHT_BUTTON, pad.held(PadInput.KEY_DRIGHT));
			// The 3DS sticks do not click; two touch-screen buttons stand in.
			state.setButton(GamepadInputs.LEFT_STICK_BUTTON, (pad.soft() & PadInput.SOFT_LEFT_STICK) != 0);
			state.setButton(GamepadInputs.RIGHT_STICK_BUTTON, (pad.soft() & PadInput.SOFT_RIGHT_STICK) != 0);

			float lx = axis(pad.circleX(), CIRCLE_PAD_RANGE), ly = axis(pad.circleY(), CIRCLE_PAD_RANGE);
			float rx = axis(pad.cStickX(), C_STICK_RANGE), ry = axis(pad.cStickY(), C_STICK_RANGE);
			state.setAxis(GamepadInputs.LEFT_STICK_AXIS_RIGHT, Math.max(0, lx));
			state.setAxis(GamepadInputs.LEFT_STICK_AXIS_LEFT, Math.max(0, -lx));
			state.setAxis(GamepadInputs.LEFT_STICK_AXIS_UP, Math.max(0, ly));
			state.setAxis(GamepadInputs.LEFT_STICK_AXIS_DOWN, Math.max(0, -ly));
			state.setAxis(GamepadInputs.RIGHT_STICK_AXIS_RIGHT, Math.max(0, rx));
			state.setAxis(GamepadInputs.RIGHT_STICK_AXIS_LEFT, Math.max(0, -rx));
			state.setAxis(GamepadInputs.RIGHT_STICK_AXIS_UP, Math.max(0, ry));
			state.setAxis(GamepadInputs.RIGHT_STICK_AXIS_DOWN, Math.max(0, -ry));
			// ZL and ZR are digital on the 3DS.
			state.setAxis(GamepadInputs.LEFT_TRIGGER_AXIS, pad.held(PadInput.KEY_ZL) ? 1f : 0f);
			state.setAxis(GamepadInputs.RIGHT_TRIGGER_AXIS, pad.held(PadInput.KEY_ZR) ? 1f : 0f);

			inputComponent.pushState(state);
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
