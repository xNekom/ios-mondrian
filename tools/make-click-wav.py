#!/usr/bin/env python3
"""Write a short 48 kHz S16 stereo click for the system-sound bridge.

  tools/make-click-wav.py OUT.wav [HZ] [MS]

The bridge plays a file through the aggregate, so it needs a WAV in the format
the plug-in publishes (48 kHz S16 stereo). The click is a decaying sine with a
2 ms attack, short enough to sit under a keyboard tap.
"""
import math
import struct
import sys

out = sys.argv[1] if len(sys.argv) > 1 else "out/mondrian-click.wav"
hz = float(sys.argv[2]) if len(sys.argv) > 2 else 1000.0
ms = float(sys.argv[3]) if len(sys.argv) > 3 else 60.0

rate = 48000
frames = int(rate * ms / 1000.0)
data = bytearray()
for i in range(frames):
    t = i / rate
    env = math.exp(-t * 60.0)
    if i < rate * 0.002:
        env *= i / (rate * 0.002)
    v = int(22000 * env * math.sin(2.0 * math.pi * hz * t))
    data += struct.pack("<hh", v, v)

hdr = b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
hdr += b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, rate, rate * 4, 4, 16)
hdr += b"data" + struct.pack("<I", len(data))
with open(out, "wb") as f:
    f.write(hdr + data)
print(f"{out}: {frames} frames, {rate} Hz S16 stereo, {hz:.0f} Hz, {ms:.0f} ms")
