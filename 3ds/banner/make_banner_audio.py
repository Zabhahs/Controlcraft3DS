#!/usr/bin/env python3
"""Synthesise the short original banner jingle for Controlcraft 3DS.

    python make_banner_audio.py [audio.wav]

A rising four-note chime, a soft held chord under the last note, and two
high "signal" pings.  16-bit PCM, mono, 32 kHz, 2.2 s (banner audio must be
shorter than 3 seconds).  Standard library only.
"""

import math
import struct
import sys
import wave

RATE = 32000
LENGTH = 2.2

C4, G4, C5, E5, G5, C6, G6, C7 = (261.63, 392.00, 523.25, 659.25, 783.99,
                                  1046.50, 1567.98, 2093.00)

# (frequency, start time, decay time constant, volume, voice)
NOTES = [
    (C5, 0.00, 0.22, 0.50, "chime"),
    (E5, 0.13, 0.22, 0.50, "chime"),
    (G5, 0.26, 0.22, 0.50, "chime"),
    (C6, 0.39, 0.55, 0.55, "chime"),
    (C4, 0.39, 0.70, 0.22, "pad"),
    (G4, 0.39, 0.70, 0.18, "pad"),
    (E5, 0.39, 0.70, 0.12, "pad"),
    (G6, 1.02, 0.16, 0.22, "ping"),
    (C7, 1.17, 0.28, 0.22, "ping"),
]


def triangle(phase):
    x = phase / (2 * math.pi) % 1.0
    return 4 * abs(x - 0.5) - 1


def voice(kind, freq, t):
    phase = 2 * math.pi * freq * t
    if kind == "chime":      # bell-like: sine plus a little triangle and an octave
        return 0.7 * math.sin(phase) + 0.2 * triangle(phase) + 0.1 * math.sin(2 * phase)
    if kind == "pad":        # soft and round
        return 0.85 * math.sin(phase) + 0.15 * math.sin(2 * phase)
    return math.sin(phase)   # ping: pure sine


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "audio.wav"
    total = int(RATE * LENGTH)
    samples = [0.0] * total
    for freq, start, decay, volume, kind in NOTES:
        attack = 0.03 if kind == "pad" else 0.004
        for i in range(int(start * RATE), total):
            t = i / RATE - start
            envelope = min(1.0, t / attack) * math.exp(-t / decay)
            samples[i] += volume * envelope * voice(kind, freq, t)

    fade = int(0.25 * RATE)                      # fade the tail to silence
    for i in range(fade):
        samples[total - fade + i] *= 1 - i / fade
    peak = max(abs(s) for s in samples)
    gain = 0.8 / peak

    with wave.open(out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(s * gain * 32767)) for s in samples))
    print("%s: %.2f s, %d Hz, mono, 16-bit" % (out, LENGTH, RATE))


if __name__ == "__main__":
    main()
