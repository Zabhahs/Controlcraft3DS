package threedspad;

import dev.isxander.controlify.api.ControlifyApi;
import dev.isxander.controlify.api.entrypoint.ControlifyEntrypoint;
import dev.isxander.controlify.api.entrypoint.InitContext;
import dev.isxander.controlify.api.entrypoint.PreInitContext;

/** Controlify's own entrypoint: tells us when it is safe to add a controller. */
public final class ControlifyHook implements ControlifyEntrypoint {
	@Override
	public void onControllersDiscovered(ControlifyApi controlify) {
		ControlifyBridge.markReady();
	}

	@Override
	public void onControlifyInit(InitContext context) {
	}

	@Override
	public void onControlifyPreInit(PreInitContext context) {
	}
}
