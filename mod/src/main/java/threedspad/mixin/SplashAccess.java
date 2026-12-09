package threedspad.mixin;

import net.minecraft.client.gui.components.SplashRenderer;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** Reads the text of a splash. */
@Mixin(SplashRenderer.class)
public interface SplashAccess {
	@Accessor("splash")
	Component threedspad$text();
}
