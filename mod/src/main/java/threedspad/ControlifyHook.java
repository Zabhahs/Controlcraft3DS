package threedspad;

import dev.isxander.controlify.api.ControlifyEntrypoint;
import dev.isxander.controlify.api.controllermanager.ControllerEvents;

/** Controlify's own entrypoint: tells us when it is safe to add a controller. */
public final class ControlifyHook implements ControlifyEntrypoint {
	@Override
	public void onControlifyInitialize() {
		ControllerEvents.DISCOVERY_COMPLETED.subscribeForever(controlify -> ControlifyBridge.markReady());
	}
}
