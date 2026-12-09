package threedspad;

/** How fast a held drop control repeats. */
public final class DropRate {
	private DropRate() {
	}

	/** Items per second after holding for the given number of ticks. */
	public static double at(int heldTicks) {
		return InventoryFeed.dropRate(heldTicks);
	}
}
