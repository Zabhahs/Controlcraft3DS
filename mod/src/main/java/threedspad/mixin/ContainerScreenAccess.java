package threedspad.mixin;

import net.minecraft.client.gui.screens.inventory.AbstractContainerScreen;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** The size of a container screen's panel, so the 3DS can draw it at the same proportions. */
@Mixin(AbstractContainerScreen.class)
public interface ContainerScreenAccess {
	@Accessor("imageWidth")
	int threedspad$imageWidth();

	@Accessor("imageHeight")
	int threedspad$imageHeight();
}
