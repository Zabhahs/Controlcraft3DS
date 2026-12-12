package threedspad.mixin;

import net.minecraft.client.KeyMapping;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** One press of a single key mapping, without touching the other mappings on the same key (see {@link threedspad.ZoomToggle}). */
@Mixin(KeyMapping.class)
public interface KeyMappingAccess {
	@Accessor("clickCount")
	int threedspad$clickCount();

	@Accessor("clickCount")
	void threedspad$setClickCount(int clicks);
}
