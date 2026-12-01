#!/usr/bin/env python3
"""Sweep the AW88261 interface/PLL registers from the live ring.

The pair never locks its PLL with the CPU's bit clock, and the profile only
carries the vendor's own divider values. The interface fields are the ones the
upstream "fix changing sample rate and bit width" patch selects from
hw_params, so this tries every combination of them and reports the first one
whose SYSST reports PLLS|CLKS.

    tools/amp-sweep.py [--addr 0x34|0x35] [--frame 64|128|both]
"""
import argparse
import subprocess
import sys

RING = "tools/usb-ring.py"


def ring(*args):
    out = subprocess.run([sys.executable, RING] + [str(a) for a in args],
                         capture_output=True, text=True, timeout=20)
    return (out.stdout or "").strip().splitlines()[-1:] or [""]


def last(*args):
    return ring(*args)[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--addr", default="0x34")
    ap.add_argument("--frames", default="64,128")
    args = ap.parse_args()

    frames = [int(f) for f in args.frames.split(",")]
    # I2SSR: 8 = 48 kHz. I2SBCK: 0/1/2 = 32/48/64 fs. I2SFS: 0..3 = 16/20/24/32
    # bits. I2SMD: 0/1/2 = Philips/MSB/LSB. BCKINV is SYSCTRL bit 4.
    found = []
    for bits in frames:
        last("tdm", "bits", bits)
        for bck in (0, 1, 2):
            for fs in (0, 1, 2, 3):
                for md in (0, 1, 2):
                    for inv in (0, 1):
                        ctrl1 = 8 | (bck << 4) | (fs << 6) | (md << 8)
                        sysctrl = 0x73c0 | (inv << 4)
                        last("amp", "wr", args.addr, "0x06", hex(ctrl1))
                        last("amp", "wr", args.addr, "0x04",
                             hex(sysctrl))
                        line = last("amp", "rd", args.addr, "0x01")
                        try:
                            value = int(line.split("=")[1].strip(), 16)
                        except (IndexError, ValueError):
                            continue
                        if value:
                            found.append((bits, bck, fs, md, inv, value))
                            print("bits %3u bck %u fs %u md %u inv %u -> "
                                  "sysst 0x%04x" %
                                  (bits, bck, fs, md, inv, value))
                            sys.stdout.flush()
    if not found:
        print("no combination reported a status: the PLL stays unlocked")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
