#!/usr/bin/env python3
"""Read a console ring dump and answer the questions every boot asks.

    python3 tools/ring-triage.py out/ring-foo.txt
    python3 tools/ring-triage.py out/ring-foo.txt --expect 'RasterOrderGroups=0' \
        --expect 'device: Turnip' --expect 'CRASH backboardd=0'
    python3 tools/ring-triage.py out/ring-foo.txt --no-args   # skip the cmdline check

It prints, in this order:

* the Darwin banner (which kernel answered: a RAM boot that died falls back to
  boot_b and answers with the previous kernel),
* the boot arguments the kernel actually received, diffed against
  `tools/boards.py` for the board (the trap: a payload built from a stale board
  or a flash that never ran boots the previous image, and every later reading
  is about the wrong build),
* the crashes, grouped by process, from the hook's `CRASH name[pid] sig N`,
* the last `metal2vulkan:` counters and the patterns the caller asked about.

`--expect NAME=PATTERN` or `--expect NAME=PATTERN=N` turns a boot into a test:
the exit status is 0 only when every assertion holds (a bare PATTERN means "at
least once"; `=N` means exactly N).
"""

import argparse
import importlib.util
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def read_ring(path):
    data = pathlib.Path(path).read_bytes()
    return data.decode("utf-8", "replace").replace("\x00", "")


def load_board_args(board):
    path = ROOT / "tools" / "boards.py"
    spec = importlib.util.spec_from_file_location("boards", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    if board not in mod.BOARDS:
        raise SystemExit(f"ring-triage: no board {board!r} in tools/boards.py")
    return mod.BOARDS[board].cmdline.split()


def deployed_args(ring):
    """The kernel's own copy of boot-args, from launchd's first notice.

    Some early lines carry a truncated copy (`boot-args = console=ttyMSM0,`), so
    the longest match is the kernel's full line.
    """
    best = None
    for m in re.finditer(r"boot-args = ([^\r\n]+)", ring):
        line = m.group(1).strip()
        if best is None or len(line) > len(best):
            best = line
    return best.split() if best else None


def darwin_banner(ring):
    for line in ring.splitlines():
        if "Darwin Kernel Version" in line:
            return line.strip()
    return None


def crashes(ring):
    """Process name -> count, from the crash hook's own lines.

    The hook writes `CRASH AegirPoster[261] sig 5 ...`; the pid differs per
    instance of a crash loop, so it is stripped to group by process.
    """
    counts = {}
    for m in re.finditer(r"^CRASH (\S+)", ring, re.M):
        name = re.sub(r"\[\d+\]$", "", m.group(1))
        counts[name] = counts.get(name, 0) + 1
    return counts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ring")
    ap.add_argument("--board", default="mondrian")
    ap.add_argument("--no-args", action="store_true",
                    help="do not diff the boot-args against tools/boards.py")
    ap.add_argument("--expect", action="append", default=[],
                    metavar="NAME=PATTERN[=N]")
    ap.add_argument("--tail", type=int, default=3,
                    help="how many matching lines to show per report (default 3)")
    args = ap.parse_args()

    ring = read_ring(args.ring)
    failed = 0

    banner = darwin_banner(ring)
    print("== kernel")
    print(banner or "ring-triage: no Darwin banner in this ring")

    if not args.no_args:
        want = set(load_board_args(args.board))
        got = deployed_args(ring)
        print("\n== boot args")
        if got is None:
            print("ring-triage: no 'boot-args =' line (kernel died before launchd?)")
            failed += 1
        else:
            # `console=ttyMSM0,...` is added by the shim, not tools/boards.py, and
            # the ring sometimes shows it truncated at the comma.
            got_set = {t for t in got if not t.startswith("console=")}
            missing = sorted(want - got_set)
            extra = sorted(got_set - want)
            print(f"{len(got_set)} args on the phone, {len(missing)} from the "
                  f"board missing, {len(extra)} on the phone and not in the board")
            if missing:
                print("  missing:", " ".join(missing))
                failed += 1
            if extra:
                print("  extra:  ", " ".join(extra))
            # A stale image is the commonest reason a reading is about the
            # wrong build; say it in the text the caller reads, not a count.
            stale = [t for t in ("mondrianmetalui=1", "mondrianmetalca=1",
                                 "metal_m2v=1") if t in got_set]
            if stale and missing:
                print("  -> the phone booted an image that disagrees with the "
                      "board; treat every count below as about another build")

    counts = crashes(ring)
    print("\n== crashes")
    if counts:
        for name, n in sorted(counts.items(), key=lambda kv: -kv[1]):
            print(f"{n:5d} x {name}")
    else:
        print("none")

    print("\n== metal")
    lines = [ln.strip() for ln in ring.splitlines() if "metal2vulkan:" in ln]
    if not lines:
        print("no metal2vulkan lines")
    else:
        for ln in lines[-args.tail:]:
            print(ln)

    totals = {
        "RasterOrderGroups refusals": ring.count("RasterOrderGroups"),
        "pipeline refused": ring.count("render pipeline refused"),
        "backboardd aborts": len(re.findall(r"CRASH backboardd\b", ring)),
        "HakiosMetal lines": len(re.findall(r"HakiosMetal\[", ring)),
        "injector in backboardd": ring.count("backboardd gets the injector"),
        "Metal over Turnip": ring.count("backboardd gets Metal over Turnip"),
    }
    print("\n== totals")
    for name, n in totals.items():
        print(f"{n:5d}  {name}")

    if args.expect:
        print("\n== assertions")
        for spec in args.expect:
            name, sep, rest = spec.partition("=")
            if not sep:
                # A bare pattern is a "at least once" assertion.
                name, rest = spec, spec
            want = None
            pattern = rest
            m = re.match(r"(.*)=(\d+)$", rest)
            if m:
                pattern = m.group(1)
                want = int(m.group(2))
            n = len(re.findall(pattern, ring))
            ok = (n == want) if want is not None else (n >= 1)
            print(f"{'PASS' if ok else 'FAIL'}  {name}: {n} x {pattern!r}"
                  + ("" if want is None else f" (want {want})"))
            if not ok:
                failed += 1

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
