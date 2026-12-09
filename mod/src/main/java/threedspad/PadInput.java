package threedspad;

/** One input report from the 3DS. Key bits are libctru's hidKeysHeld() mask. */
public record PadInput(int keys, int circleX, int circleY, int cStickX, int cStickY, int soft, int battery) {
	/** Battery byte: bits 0-2 = level 0-5, bit 7 = charging, 0xFF = unknown. */
	public static final int BATTERY_UNKNOWN = 0xFF;

	public static final PadInput NEUTRAL = new PadInput(0, 0, 0, 0, 0, 0, BATTERY_UNKNOWN);

	public static final int KEY_A = 1, KEY_B = 1 << 1, KEY_SELECT = 1 << 2, KEY_START = 1 << 3;
	public static final int KEY_DRIGHT = 1 << 4, KEY_DLEFT = 1 << 5, KEY_DUP = 1 << 6, KEY_DDOWN = 1 << 7;
	public static final int KEY_R = 1 << 8, KEY_L = 1 << 9, KEY_X = 1 << 10, KEY_Y = 1 << 11;
	public static final int KEY_ZL = 1 << 14, KEY_ZR = 1 << 15;
	public static final int SOFT_LEFT_STICK = 1, SOFT_RIGHT_STICK = 2, SOFT_BATTERY_SAVER = 4, SOFT_KEYBOARD = 8, SOFT_DROP = 16,
			SOFT_DARK = 32;

	public boolean held(int key) {
		return (keys & key) != 0;
	}
}
