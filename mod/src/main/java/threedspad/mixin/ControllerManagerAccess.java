package threedspad.mixin;

import dev.isxander.controlify.controller.ControllerEntity;
import dev.isxander.controlify.controllermanager.AbstractControllerManager;
import dev.isxander.controlify.controllermanager.UniqueControllerID;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

/** Opens the three protected methods Controlify's own SDL manager uses to add and remove controllers. */
@Mixin(value = AbstractControllerManager.class, remap = false)
public interface ControllerManagerAccess {
	@Invoker("addController")
	void threedspad$addController(UniqueControllerID ucid, ControllerEntity controller);

	@Invoker("onControllerConnected")
	void threedspad$onControllerConnected(ControllerEntity controller, boolean hotplug);

	@Invoker("onControllerRemoved")
	void threedspad$onControllerRemoved(ControllerEntity controller);
}
