package threedspad.mixin;

import net.minecraft.client.gui.components.SplashRenderer;
import net.minecraft.client.gui.screens.TitleScreen;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** Reads the title screen's splash so the 3DS can show the same one. */
@Mixin(TitleScreen.class)
public interface TitleScreenAccess {
	@Accessor("splash")
	SplashRenderer threedspad$splash();
}
