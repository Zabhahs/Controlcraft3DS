package threedspad.mixin;

import net.minecraft.client.gui.components.AbstractSliderButton;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** Reads a slider's position (0-1) so the 3DS can draw its handle in the right place. */
@Mixin(AbstractSliderButton.class)
public interface SliderAccess {
	@Accessor("value")
	double threedspad$value();
}
