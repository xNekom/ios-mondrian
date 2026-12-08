#!/usr/bin/env python3
"""The compositor's commit interval, from a ring dump's `telemetry FA` rows.

    tools/frame-period.py out/ring.txt [--process backboardd]

The runtime bins every command buffer by the interval since the previous one and
prints, for each bin, the frame count `n`, the mean interval `I` (microseconds)
and the mean render-target area `kpx`:

    telemetry FA0 n420 I9138 pg8460 enc389 res1403 kpx9786 hv0

Those rows are **cumulative for the process**, not per window: a dump late in a
run carries the sums since the process started, so two cases measured on one boot
only compare through `--since PREVIOUS-DUMP`, which subtracts the earlier totals.

`I` is the compositor's own frame period - the number that has to reach 8333 us
for 120 Hz - and it is the only one that can: the panel's count needs the
kernel's `MONDRIAN FB: fps ... present` line, and `usb-ring.py fps` samples the
glass too slowly to resolve it.

Do not measure the period from the spacing of `telemetry K` rows: the ring drops
rows under load, so consecutive rows in a dump can be several frames apart
(measured 2026-12-08: 10.0 and 16.0 ms from `K` spacing against a fast bin of
8.8-9.1 ms in the same dump).
"""

import argparse
import re
import sys

BIN = re.compile(
    rb"\[(?P<proc>\w+)[ \d]*\]: telemetry FA(?P<bin>\d) n(?P<n>\d+) "
    rb"I(?P<interval>\d+) pg(?P<pg>-?\d+) enc(?P<enc>\d+) res(?P<res>-?\d+) "
    rb"kpx(?P<kpx>\d+)"
)


def bins(path, process):
    """The last FA group: the run's totals, per bin."""
    found = {}
    for line in open(path, "rb"):
        m = BIN.search(line)
        if not m or m.group("proc").decode() != process:
            continue
        found[int(m.group("bin"))] = (
            int(m.group("n")),
            int(m.group("interval")),
            int(m.group("kpx")),
        )
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ring")
    parser.add_argument("--process", default="backboardd")
    parser.add_argument("--since", default=None,
                        help="a dump taken before this one: the FA rows are cumulative for "
                             "the process, so the difference is the window's own figures")
    args = parser.parse_args()

    found = bins(args.ring, args.process)
    if not found:
        print(f"no FA rows for {args.process} in {args.ring}", file=sys.stderr)
        return 1
    if args.since:
        before = bins(args.since, args.process)
        for index, (n, interval, kpx) in list(found.items()):
            if index not in before:
                continue
            n0, i0, k0 = before[index]
            dn = n - n0
            if dn <= 0:
                found.pop(index)
                continue
            found[index] = (dn, (n * interval - n0 * i0) // dn, (n * kpx - n0 * k0) // dn)
        if not found:
            print("no new frames between the two dumps", file=sys.stderr)
            return 1

    frames = sum(n for n, _, _ in found.values())
    total = sum(n * i for n, i, _ in found.values())
    print(f"{args.process}: {frames} frames")
    for index in sorted(found):
        n, interval, kpx = found[index]
        share = 100.0 * n / frames if frames else 0.0
        print(f"  FA{index} n{n:5d} {interval / 1000:6.2f} ms kpx{kpx:6d} {share:4.0f}%")
    if total:
        print(f"  weighted {total / frames / 1000:.2f} ms -> {1e6 * frames / total:.0f} frames a second")
        fastest = min(interval for _, interval, _ in found.values())
        print(f"  fastest bin {fastest / 1000:.2f} ms "
              f"({'reaches' if fastest <= 8333 else 'misses'} 8.33 ms)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
