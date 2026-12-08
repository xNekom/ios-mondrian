#!/usr/bin/env python3
"""What each render pass of the compositor costs, from the bridge's frame trace.

    tools/pass-cost.py out/frames.trace [--limit 40]

The bridge writes 72-byte records to `frames.trace` when the plugin starts with
`sheng-diag=1` (AdrenoMetal, `NativeBridgeMetalFrontend.mm`): type 1 is one
command buffer, and **type 7 is one render pass read back from Turnip's own ring**
- `a` width | height << 16, `b` memory mode | colour attachments << 8 | flags <<
16 | the first colour view's swap << 24, `c` draws | VkFormat << 16, `d` thousands
of pixels, `t2`/`t3` the GPU's begin and end on its always-on counter.

That is the only per-pass account the port has: the telemetry's `K` row sums a
command buffer's passes into one `kpx`, so it cannot say which pass is the area.
This tool groups the type-7 records by extent, memory mode and format and prints
the pixels and GPU time each group accounts for.
"""

import argparse
import collections
import struct
import sys

RECORD = struct.Struct("<IIQQQQIIIIIIII")  # type, idx, t0..t3, a, b, c, d, tid, cpu0, cpu1, tid2

MODES = {0: "gmem", 1: "sys-auto", 2: "sys"}


def records(path):
    data = open(path, "rb").read()
    usable = len(data) - len(data) % RECORD.size
    for at in range(0, usable, RECORD.size):
        yield RECORD.unpack_from(data, at)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("trace")
    parser.add_argument("--limit", type=int, default=25)
    args = parser.parse_args()

    seen = collections.Counter()
    group = collections.defaultdict(lambda: [0, 0, 0, 0])  # n, kpx, gpu us, gpu known
    for kind, _idx, _t0, _t1, gpu_begin, gpu_end, a, b, c, d, *_rest in records(args.trace):
        seen[kind] += 1
        if kind != 7:
            continue
        width, height = a & 0xFFFF, a >> 16
        mode = b & 0xFF
        colors = (b >> 8) & 0xFF
        fmt = c >> 16
        key = (width, height, mode, colors, fmt)
        row = group[key]
        row[0] += 1
        row[1] += d
        if gpu_begin and gpu_end and gpu_end >= gpu_begin:
            row[2] += gpu_end - gpu_begin
            row[3] += 1

    if not group:
        print("no type-7 records: is the trace from a boot with sheng-diag=1?", file=sys.stderr)
        print("record types seen:", dict(sorted(seen.items())), file=sys.stderr)
        return 1

    frames = max(1, seen.get(1, 0))
    rows = sorted(group.items(), key=lambda kv: -kv[1][1])
    total = sum(v[1] for _, v in rows)
    print(f"{args.trace}: {len(rows)} pass groups, {total / 1000.0:.1f} Mpix total, "
          f"{frames} command buffers")
    print(f"{'extent':>11} {'mode':>8} {'c':>2} {'vk':>4} {'passes':>7} {'kpx/frame':>10} "
          f"{'GPU ms/frame':>12}  share")
    for (width, height, mode, colors, fmt), (n, kpx, gpu, gpu_n) in rows[:args.limit]:
        gpu_ms = (gpu / gpu_n / 1000.0) if gpu_n else -1.0
        print(f"{width:5d}x{height:<5d} {MODES.get(mode, mode)!s:>8} {colors:2d} {fmt:4d} "
              f"{n:7d} {kpx / frames:10.0f} {gpu_ms:12.2f}  {100.0 * kpx / total:5.1f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
