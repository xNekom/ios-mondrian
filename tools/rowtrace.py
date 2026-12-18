#!/usr/bin/env python3
"""Trace panel rows over time while a synthetic tap launches an app.

`tools/usb-ring.py screen` takes about 5 s for a full frame, far too slow for
a 300-400 ms launch transition. This requests 20 rows spread over the panel in
each round (~25-35 ms per round) and writes the per-row mean colour and dark
pixel share to `out/rowtrace.csv` plus a time-versus-height colour image to
`out/rowtrace.png`. Run it inside WSL after `tools/wsl/attach.sh`:

    python3 tools/rowtrace.py 906 2010

The tap is panel pixels (1440x3200). It caught the launch zoom's dark dip on
2026-12-18: the full-screen average dropped from home green to #242422 before
the filled placeholder kept the transition monotonically bright.
"""
import argparse
import importlib.util
import os
import socket
import statistics
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "usb_ring", os.path.join(HERE, "usb-ring.py"))
ur = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ur)


def parse_row(body):
    n = len(body) // 2
    r = g = b = dark = 0
    for i in range(n):
        p = struct.unpack_from("<H", body, i * 2)[0]
        rr = (p >> 11) & 0x1f
        gg = (p >> 5) & 0x3f
        bb = p & 0x1f
        r += rr
        g += gg
        b += bb
        if rr < 4 and gg < 8 and bb < 4:
            dark += 1
    if n == 0:
        return (0, 0, 0, 0)
    return (int(r * 255 / (31 * n)), int(g * 255 / (63 * n)),
            int(b * 255 / (31 * n)), int(100 * dark / n))


def state(e):
    if e is None:
        return "--"
    r, g, b, d = e
    if d > 2:
        return "%02x%02x%02x/%d" % (r, g, b, d)
    return "%02x%02x%02x" % (r, g, b)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("x", type=int, help="tap x in panel pixels (0..1439)")
    ap.add_argument("y", type=int, help="tap y in panel pixels (0..3199)")
    ap.add_argument("--seconds", type=float, default=2.6)
    ap.add_argument("--tap-at", type=float, default=0.25)
    ap.add_argument("--csv", default="out/rowtrace.csv")
    ap.add_argument("--png", default="out/rowtrace.png")
    args = ap.parse_args()

    rows = [20 + i * 160 for i in range(20)]
    rows[-1] = 3060
    s = ur.open_socket(0.03)
    t0 = time.monotonic()
    tap_at = t0 + args.tap_at
    tapped = False
    samples = []

    while time.monotonic() - t0 < args.seconds:
        if not tapped and time.monotonic() >= tap_at:
            s.sendto(b"RLT1" + struct.pack("<5H", args.x, args.y,
                                           args.x, args.y, 0), ur.PHONE)
            tapped = True
        got = {}
        start = time.monotonic()
        for _ in range(2):
            missing = [row for row in rows if row not in got]
            if not missing:
                break
            for row in missing:
                s.sendto(b"RLS1" + struct.pack("<H", row), ur.PHONE)
            deadline = time.monotonic() + 0.035
            while len(got) < len(rows) and time.monotonic() < deadline:
                try:
                    data, _ = s.recvfrom(2048)
                except socket.timeout:
                    break
                if len(data) >= 6 and data[:4] == b"RLP1":
                    got[struct.unpack("<H", data[4:6])[0]] = data[6:]
        ts = (time.monotonic() - t0) * 1000.0
        entries = [parse_row(got[row]) if row in got else None
                   for row in rows]
        samples.append((ts, entries, (time.monotonic() - start) * 1000.0,
                        len(got)))
    s.close()
    if not samples:
        print("no samples", file=sys.stderr)
        return 1
    dt = statistics.mean(b[0] - a[0] for a, b in zip(samples, samples[1:])) \
        if len(samples) > 1 else 0.0
    print("samples %d, dt avg %.1f ms" % (len(samples), dt))
    os.makedirs(os.path.dirname(args.csv) or ".", exist_ok=True)
    with open(args.csv, "w") as f:
        for ts, entries, dur, ngot in samples:
            f.write("%.1f,%d,%.1f,%s\n" % (
                ts, ngot, dur, "|".join(state(e) for e in entries)))
    try:
        from PIL import Image
    except ImportError:
        Image = None
    if Image is not None:
        im = Image.new("RGB", (len(samples), len(rows) * 8))
        px = im.load()
        for x, (ts, entries, dur, ngot) in enumerate(samples):
            for yi, e in enumerate(entries):
                col = (255, 0, 0) if e is None else e[:3]
                for k in range(8):
                    px[x, yi * 8 + k] = col
        im.save(args.png)
    prev = None
    for ts, entries, dur, ngot in samples:
        valid = [e for e in entries if e]
        if not valid:
            continue
        cur = tuple(round(sum(e[i] for e in valid) / len(valid))
                    for i in range(4))
        if prev is None or any(abs(cur[i] - prev[i]) > 8
                               for i in range(3)) or \
                abs(cur[3] - prev[3]) > 1:
            print("t=%6.1f ms n=%d avg=(%3d,%3d,%3d) dark=%.1f%% dt=%.0f"
                  % (ts, ngot, cur[0], cur[1], cur[2], cur[3], dur))
            prev = cur
    return 0


if __name__ == "__main__":
    sys.exit(main())
