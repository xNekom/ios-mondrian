#!/usr/bin/env python3
"""The compositor's frame period, from a ring dump's `telemetry K` rows.

    tools/frame-period.py out/ring.txt [--process backboardd] [--rows 60]

Each `telemetry K<n>` row is one command buffer of the compositor:
`rp` render passes, `dr` draws, `kpx` the summed render-target area and `ctc` the
time from commit to the completion callback. The interval between consecutive
rows is the frame period - the only rate that belongs to the compositor rather
than to the panel, which `usb-ring.py fps` cannot resolve past its sample rate.

Two facts make a naive reading wrong, both measured 2026-12-08:
the dump lists the newest row first, and the ring keeps an earlier boot's rows,
so their indices repeat. An interval computed in file order, or after sorting by
index, reads zero or negative. This keeps the newest run whose indices step down
by one and whose time steps up, which is one continuous sequence of command
buffers.
"""

import argparse
import re
import statistics
import sys

ROW = re.compile(
    rb"\[(?P<proc>\w+)[ \d]*\]: telemetry K(?P<n>\d+) t=(?P<t>[0-9.]+)s "
    rb"rp(?P<rp>\d+) dr(?P<dr>\d+) kpx(?P<kpx>\d+).*?ctc=(?P<ctc>\d+)us"
)


def rows(path, process):
    made = []
    for line in open(path, "rb"):
        m = ROW.search(line)
        if not m or m.group("proc").decode() != process:
            continue
        made.append(
            (
                int(m.group("n")),
                float(m.group("t")),
                int(m.group("rp")),
                int(m.group("dr")),
                int(m.group("kpx")),
                int(m.group("ctc")),
            )
        )
    return made


def last_chunk(made):
    """The newest continuous chunk: indices down by one, time down.

    The runtime prints a telemetry batch as a run of descending rows, and the
    ring keeps an earlier boot's rows plus a wrapped fragment at the start, so
    the units are chunks of a few dozen rows and the newest one is at the end.
    """
    chunks, cur = [], []
    for row in made:
        if cur and row[0] == cur[-1][0] - 1 and row[1] < cur[-1][1]:
            cur.append(row)
            continue
        if cur:
            chunks.append(cur)
        cur = [row]
    if cur:
        chunks.append(cur)
    for chunk in reversed(chunks):
        if len(chunk) >= 8:
            return chunk
    return chunks[-1] if chunks else []


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ring")
    parser.add_argument("--process", default="backboardd")
    parser.add_argument("--rows", type=int, default=60)
    args = parser.parse_args()

    run = last_chunk(rows(args.ring, args.process))
    if len(run) < 3:
        print(f"{args.process}: {len(run)} contiguous rows, too few", file=sys.stderr)
        return 1
    run = run[:args.rows]
    gaps = [round((a[1] - b[1]) * 1000.0, 1) for a, b in zip(run, run[1:])]
    ctc = [r[5] for r in run]
    print(f"{args.process}: {len(run)} frames, "
          f"period {statistics.median(gaps)} ms median "
          f"({min(gaps)}-{max(gaps)}), "
          f"ctc {statistics.median(ctc) / 1000:.1f} ms median, "
          f"rp {sorted({r[2] for r in run})}, "
          f"kpx {sorted({r[4] for r in run})}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
