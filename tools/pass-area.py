#!/usr/bin/env python3
"""Which render extents carry a frame's area, from a ring dump's `MONDRIAN PASS` rows.

    tools/pass-area.py out/ring.txt [--since PREVIOUS-DUMP]

The runtime counts one entry per render extent (the passes' render areas) and, every
512 passes, prints the batch as `MONDRIAN PASS batch 512 at <total> pid <pid> cbs <n>
same <n> fusable <n> chainable <n> mergeable <n> covered <n> reach <a>/<b>/<c>
encoders <n>` followed by one `MONDRIAN PASS <w>x<h> n<count>` per extent. The
batches are disjoint, so two dumps bound a window by taking every batch in the
second that the first does not carry, matched on the batch's cumulative `at`.

The area is what the frame costs (docs/UI_PERFORMANCE.md: about 0.6 ms per 1000
kpx plus a fixed part), and `telemetry FA` bins fold a whole command buffer into one
`kpx`, so this table is the only place the per-extent split is visible.

Two dumps taken one after the other without a rendered window print the same
batches; an empty window is the honest answer to "nothing was drawn".
"""

import argparse
import re
import sys

HEADER = re.compile(
    rb"MONDRIAN PASS batch (?P<batch>\d+) at (?P<total>\d+) pid (?P<pid>\d+) "
    rb"cbs (?P<cbs>\d+) same (?P<same>\d+) fusable (?P<fusable>\d+) "
    rb"chainable (?P<chainable>\d+) mergeable (?P<mergeable>\d+) "
    rb"covered (?P<covered>\d+) reach (?P<reach>\d+)/(?P<r1>\d+)/(?P<r2>\d+) "
    rb"encoders (?P<encoders>\d+)(?P<refusals>(?: pf\d+=\d+)*)")
EXTENT = re.compile(rb"MONDRIAN PASS (?P<w>\d+)x(?P<h>\d+) n(?P<n>\d+)")


def batches(path):
    """{cumulative total: (header fields, {extent: passes}, refused)}"""
    found = {}
    current = None
    for line in open(path, "rb"):
        m = HEADER.search(line)
        if m:
            current = {
                "pid": int(m.group("pid")),
                "cbs": int(m.group("cbs")),
                "same": int(m.group("same")),
                "fusable": int(m.group("fusable")),
                "chainable": int(m.group("chainable")),
                "mergeable": int(m.group("mergeable")),
                "covered": int(m.group("covered")),
                "reach": tuple(int(m.group(k)) for k in ("reach", "r1", "r2")),
                "encoders": int(m.group("encoders")),
                "refusals": m.group("refusals").decode(),
                "rows": {},
            }
            found[int(m.group("total"))] = current
            continue
        m = EXTENT.search(line)
        if m and current is not None:
            key = (int(m.group("w")), int(m.group("h")))
            current["rows"][key] = current["rows"].get(key, 0) + int(m.group("n"))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ring")
    parser.add_argument("--since", default=None,
                        help="an earlier dump: its batches are the window's start")
    args = parser.parse_args()

    now = batches(args.ring)
    before = batches(args.since) if args.since else {}
    window = {k: v for k, v in now.items() if k not in before}
    if not window:
        print("no new batch in %s%s" % (args.ring, " since " + args.since if args.since else ""))
        return 1

    rows = {}
    totals = {k: 0 for k in ("cbs", "same", "fusable", "chainable", "mergeable",
                             "covered", "encoders")}
    reach = [0, 0, 0]
    passes = 0
    pids = set()
    for b in window.values():
        pids.add(b["pid"])
        for k in totals:
            totals[k] += b[k]
        for i, v in enumerate(b["reach"]):
            reach[i] += v
        refused = {}
        for key, count in b["rows"].items():
            rows[key] = rows.get(key, 0) + count
            passes += count
    if not passes:
        print("%d batches but no extent row; the print may be newer than the running dylib"
              % len(window))
        return 1

    area = sum(w * h * n for (w, h), n in rows.items())
    print("%d batches, %d passes, pids %s" % (len(window), passes,
                                              ",".join(str(p) for p in sorted(pids))))
    print("mean %.1f passes a batch, %d cbs, reach %d/%d/%d, encoders %d" % (
        passes / len(window), totals["cbs"], reach[0], reach[1], reach[2],
        totals["encoders"]))
    print("same %d fusable %d chainable %d mergeable %d covered %d" % (
        totals["same"], totals["fusable"], totals["chainable"],
        totals["mergeable"], totals["covered"]))
    print()
    print("%-12s %7s %9s %9s %7s" % ("extent", "passes", "share", "kpx/pass", "kpx"))
    for (w, h), n in sorted(rows.items(), key=lambda kv: -kv[0][0] * kv[0][1] * kv[1]):
        kpx = w * h / 1000.0
        print("%-12s %7d %8.1f%% %9.1f %7.1f" % (
            "%dx%d" % (w, h), n, 100.0 * n / passes, kpx, kpx * n / 1000.0))
    print()
    print("area per batch %.0f Mpix over %d passes; a frame's kpx from telemetry FA "
          "divided by 4608 kpx is its full-panel passes" % (
              area / len(window) / 1e6, passes))
    return 0


if __name__ == "__main__":
    sys.exit(main())
