// Notification ("StreetPass") LED patterns. Pure C: built here, sent by
// main.c to ptm:sysm SetInfoLEDPattern (command 0x0801).
#ifndef LED_H
#define LED_H

#include <stdint.h>

#define LED_STEPS 32

// The 100-byte layout ptm:sysm expects.
typedef struct {
	uint8_t delay;          // time per step
	uint8_t smooth;         // fade between steps
	uint8_t loopDelay;      // pause before repeating; 0xFF = play once and hold the last step
	uint8_t blinkSpeed;
	uint8_t r[LED_STEPS], g[LED_STEPS], b[LED_STEPS];
} LedPattern;

// All dark.
void led_off(LedPattern *p);
// A hit: a short bright flash of one colour that fades out (plays once).
void led_flash(LedPattern *p, const uint8_t rgb[3]);
// Active status effects: a slow loop through their colours (n = 0: off).
// Kept dim, it is meant to be seen at a glance, not to light the room.
void led_cycle(LedPattern *p, const uint8_t (*rgb)[3], int n);

#endif
