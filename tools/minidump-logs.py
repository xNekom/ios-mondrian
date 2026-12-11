#!/usr/bin/env python3
"""Print the kernel logs recorded in a Qualcomm minidump partition.

    tools/minidump-logs.py MINIDUMP [--log N] [--tail N] [--panic]

The ABL writes one `md_*.BIN` section per recorded crash into
`/dev/block/by-name/minidump` before the next boot, and one of those sections
holds the whole kernel log of that boot. That makes the partition the only log
channel that survives a reset on this phone: `ramoops`/`pstore` is gone because
the ABL retrains DDR, and `mtdoops` needs a module that does not load before
userspace.

Pull the partition from a recovery or a rooted Android, then read it:

    adb shell dd if=/dev/block/by-name/minidump of=/tmp/md.bin bs=1M
    adb pull /tmp/md.bin
    tools/minidump-logs.py md.bin
    tools/minidump-logs.py md.bin --log 0 --tail 80
    tools/minidump-logs.py md.bin --panic

`--log N` prints the tail of log N; `--panic` prints the region before the last
"Kernel panic" in that log. A boot that hangs instead of panicking writes
nothing, so make the hang panic first: `hung_task_panic=1
hung_task_timeout_secs=25` on the boot command line (`tools/boot-cmdline.py`).
"""

import re
import sys

KLOG = re.compile(rb"\[\s*(\d+\.\d+)\]\s*\[[^\]]{0,8}\]\s*([^\r\n]{0,300})")


def logs(d):
    """Offsets of the recorded kernel logs, in partition order."""
    return [m.start() for m in re.finditer(rb"Linux version", d)]


def bounds(d, i):
    starts = logs(d)
    s = starts[i]
    e = starts[i + 1] if i + 1 < len(starts) else len(d)
    nxt = d.find(b"md_", s + 100)
    if 0 < nxt < e and nxt - s > 200000:
        e = nxt
    return s, e


def lines_of(seg):
    return [(float(m.group(1)), m.group(2).decode("ascii", "replace"))
            for m in KLOG.finditer(seg)]


def summary(d):
    starts = logs(d)
    print("%d kernel log(s) in %d bytes" % (len(starts), len(d)))
    for i in range(len(starts)):
        s, e = bounds(d, i)
        seg = d[s:e]
        ls = lines_of(seg)
        ver = seg.split(b"\n", 1)[0]
        m = re.search(rb"Linux version ([\w.\-+@/]{1,60})", seg)
        name = m.group(1).decode("ascii", "replace") if m else "?"
        uptime = max((t for t, _ in ls), default=0.0)
        print("  log %d: offset %d, %d lines, last uptime %.1f s, %s"
              % (i, s, len(ls), uptime, name))
        last = next((t for ts, t in reversed(ls) if t.strip() and ts > 0), "")
        if last:
            print("           last: %s" % last[:140])
        elif ver:
            print("           %r" % ver[:100])


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    d = open(argv[1], "rb").read()
    which = 0
    tail = 40
    panic = "--panic" in argv
    if "--log" in argv:
        which = int(argv[argv.index("--log") + 1])
    if "--tail" in argv:
        tail = int(argv[argv.index("--tail") + 1])

    if not ("--log" in argv or panic):
        summary(d)
        return

    s, e = bounds(d, which)
    seg = d[s:e]
    if panic:
        hits = list(re.finditer(rb"Kernel panic", seg))
        if not hits:
            print("no 'Kernel panic' in log %d" % which)
            return
        lo = max(0, hits[-1].start() - 12000)
        seg = seg[lo:hits[-1].start() + 2000]
        tail = 400
    out = lines_of(seg)
    while out and out[-1][0] == 0.0:
        out.pop()
    for ts, text in out[-tail:]:
        print("[%10.6f] %s" % (ts, text[:220]))


if __name__ == "__main__":
    main(sys.argv)
