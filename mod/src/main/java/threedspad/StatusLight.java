package threedspad;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

import net.minecraft.client.player.LocalPlayer;
import net.minecraft.tags.DamageTypeTags;
import net.minecraft.world.damagesource.DamageSource;
import net.minecraft.world.damagesource.DamageTypes;
import net.minecraft.world.effect.MobEffectInstance;

/**
 * What the 3DS's notification LED shows (protocol 4 STATE extension): a counter that changes on every hit, with
 * the colour of that damage type, and the colours of the active status effects.
 */
final class StatusLight {
	static final int MAX_EFFECTS = 8;

	private int hurtSeq, lastHurtTime, hurtRgb = 0xFF0000;

	/** Call every tick: a hit restarts the player's hurt animation. */
	void tick(LocalPlayer player) {
		if (player == null) {
			lastHurtTime = 0;
			return;
		}
		int ht = player.hurtTime;
		if (ht > lastHurtTime) {
			hurtSeq = (hurtSeq + 1) & 0xFF;
			hurtRgb = colour(player.getLastDamageSource());
		}
		lastHurtTime = ht;
	}

	/** Damage type -> LED colour. Anything not listed (mobs, players, arrows...) is red. */
	static int colour(DamageSource source) {
		if (source == null) return 0xFF0000;
		if (source.is(DamageTypeTags.IS_FIRE)) return 0xFF6000;
		if (source.is(DamageTypeTags.IS_DROWNING)) return 0x2060FF;
		if (source.is(DamageTypeTags.IS_FALL)) return 0xFFD000;
		if (source.is(DamageTypeTags.IS_FREEZING)) return 0x90E0FF;
		if (source.is(DamageTypeTags.IS_LIGHTNING)) return 0xC0C0FF;
		if (source.is(DamageTypeTags.IS_EXPLOSION)) return 0xFFFFFF;
		if (source.is(DamageTypes.MAGIC) || source.is(DamageTypes.INDIRECT_MAGIC)) return 0xA040FF;
		if (source.is(DamageTypes.WITHER)) return 0x505050;
		if (source.is(DamageTypes.STARVE)) return 0x8B5A20;
		if (source.is(DamageTypes.CACTUS) || source.is(DamageTypes.SWEET_BERRY_BUSH)) return 0x30C030;
		if (source.is(DamageTypes.DRAGON_BREATH)) return 0xFF40C0;
		return 0xFF0000;
	}

	/** hurt seq, R, G, B, effect count, then R, G, B per effect (at most 8, those with an icon). */
	void write(ByteBuffer out, LocalPlayer player) {
		out.put((byte) hurtSeq).put((byte) (hurtRgb >> 16)).put((byte) (hurtRgb >> 8)).put((byte) hurtRgb);
		List<Integer> colours = new ArrayList<>();
		if (player != null) {
			List<MobEffectInstance> effects = new ArrayList<>(player.getActiveEffects());
			effects.sort((a, b) -> a.getEffect().getRegisteredName().compareTo(b.getEffect().getRegisteredName()));
			for (MobEffectInstance e : effects) {
				if (colours.size() >= MAX_EFFECTS) break;
				if (e.isVisible()) colours.add(e.getEffect().value().getColor() & 0xFFFFFF);
			}
		}
		out.put((byte) colours.size());
		for (int c : colours) out.put((byte) (c >> 16)).put((byte) (c >> 8)).put((byte) c);
	}
}
