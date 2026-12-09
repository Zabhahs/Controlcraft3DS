#include "led.h"

#include <string.h>

void led_off(LedPattern *p)
{
	memset(p, 0, sizeof(*p));
	p->loopDelay = 0xFF;
}

static void set_step(LedPattern *p, int i, const uint8_t rgb[3], int num, int den)
{
	p->r[i] = (uint8_t)(rgb[0] * num / den);
	p->g[i] = (uint8_t)(rgb[1] * num / den);
	p->b[i] = (uint8_t)(rgb[2] * num / den);
}

void led_flash(LedPattern *p, const uint8_t rgb[3])
{
	led_off(p);
	p->delay = 0x10;
	p->smooth = 0x10;
	p->loopDelay = 0xFF;                    // once; the last step (dark) is held
	// full for 6 steps, then fade out over 10, then dark
	for (int i = 0; i < LED_STEPS; i++) {
		int k = i < 6 ? 10 : i < 16 ? 16 - i : 0;
		set_step(p, i, rgb, k, 10);
	}
}

void led_cycle(LedPattern *p, const uint8_t (*rgb)[3], int n)
{
	led_off(p);
	if (n <= 0) return;
	if (n > 8) n = 8;
	p->delay = 0x40;
	p->smooth = 0x40;
	p->loopDelay = 0;
	// each colour gets an equal share of the steps, rising and falling
	// (a breathing glow), at no more than half brightness
	int per = LED_STEPS / n;
	for (int i = 0; i < LED_STEPS; i++) {
		int c = i / per;
		if (c >= n) continue;                // the few steps left over stay dark
		int j = i - c * per;
		int k = j + 1 < per - j ? j + 1 : per - j;   // 1 .. top .. 1
		int top = (per + 1) / 2;
		set_step(p, i, rgb[c], k, top * 2);
	}
}
