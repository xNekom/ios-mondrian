#!/usr/bin/env python3
"""Sweep the AW88261 PLL dividers (PLLCTRL2 0x55 / PLLCTRL3 0x56).

The datasheet documents neither register, the vendor driver only copies them
from the ACF (0x0202 / 0x3800) and the frame is now the one the datasheet and
the vendor tree agree on, so the divider pair is the only unknown left. This
speaks the ring's UDP protocol on one socket, so thousands of trials fit in
seconds instead of one process per register write.
"""
import socket
import sys

PHONE = ("192.168.7.2", 5141)


class Ring:
    def __init__(self, timeout=2.0):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.settimeout(timeout)

    def cmd(self, text):
        self.s.sendto(text.encode(), PHONE)
        try:
            return self.s.recvfrom(2048)[0].decode(errors="replace").strip()
        except socket.timeout:
            return ""

    def wr(self, dev, reg, val):
        return self.cmd("amp wr 0x%02x 0x%02x 0x%04x" % (dev, reg, val))

    def rd(self, dev, reg):
        line = self.cmd("amp rd 0x%02x 0x%02x" % (dev, reg))
        try:
            return int(line.split("=")[1].strip(), 16)
        except (IndexError, ValueError):
            return None


def rates(r):
    """Move the bit clock, keeping BCK/WCK the ratio the profile asks for.

    The amp's PLL divides BCK, so a lock at a slower clock and none at 6.144 MHz
    names the software loop's edge rate as the limit; a lock nowhere leaves the
    DSP as the only path.
    """
    hits = 0
    for bits, ws in ((128, 1), (64, 32)):
        r.cmd("tdm bits %u" % bits)
        r.cmd("tdm ws %u 0" % ws)
        for khz in (192, 256, 384, 512, 768, 1024, 1536, 2048, 3072, 4608, 6144):
            r.cmd("tdm rate %u" % khz)
            for reg, val in ((0x06, 0x34e8), (0x07, 0x3020), (0x08, 0x00f6)):
                r.wr(0x34, reg, val)
            r.wr(0x34, 0x04, 0x32c2)
            st = r.rd(0x34, 0x01)
            note = ""
            if st is not None and st & 0x11:
                r.wr(0x34, 0x04, 0x32c0)
                st2 = r.rd(0x34, 0x01)
                note = " -> amp on 0x%04x" % (st2 or 0)
                hits += 1
            print("%u bits, %u kHz frame %u Hz: sysst 0x%04x%s"
                  % (bits, khz, khz * 1000 // bits,
                     st if st is not None else 0, note))
            sys.stdout.flush()
    print("rate sweep done, %u locks" % hits)
    return 0


def main():
    phase = sys.argv[1] if len(sys.argv) > 1 else "pll"
    r = Ring()
    if r.rd(0x34, 0x00) != 0x2113:
        print("no amp at 0x34")
        return 1
    if phase == "rates":
        return rates(r)
    # The frame the vendor tree and the profile agree on: 4 slots of 32 bits.
    r.cmd("tdm on")
    r.cmd("tdm bits 128")
    r.cmd("tdm ws 1 0")
    for reg, val in ((0x06, 0x34e8), (0x07, 0x3020), (0x08, 0x00f6)):
        r.wr(0x34, reg, val)
    # PWDN=0 so the bias/OSC/PLL run; AMPPD=1 keeps the power stage off while
    # the PLL is being tried.
    r.wr(0x34, 0x04, 0x32c2)

    pll3 = [0x3800, 0x3000, 0x2800, 0x2000, 0x1800, 0x3c00, 0x4800, 0x4000]
    hits = 0
    tried = 0
    for hi in pll3:
        r.wr(0x34, 0x56, hi)
        for low in range(0, 0x400):
            r.wr(0x34, 0x55, low)
            st = r.rd(0x34, 0x01)
            tried += 1
            if st is None:
                continue
            if st & 0x11:
                r.wr(0x34, 0x04, 0x32c0)
                st2 = r.rd(0x34, 0x01)
                print("HIT pllctrl2=0x%04x pllctrl3=0x%04x sysst=0x%04x amp_on=0x%04x"
                      % (low, hi, st, st2 or 0))
                hits += 1
            elif st:
                print("nonzero pllctrl2=0x%04x pllctrl3=0x%04x sysst=0x%04x"
                      % (low, hi, st))
                hits += 1
            if hits >= 12:
                print("stopping at %u hits after %u trials" % (hits, tried))
                return 0
        print("pllctrl3 0x%04x done, %u trials, %u hits" % (hi, tried, hits))
        sys.stdout.flush()
    print("sweep done: %u trials, %u hits" % (tried, hits))
    return 0


if __name__ == "__main__":
    sys.exit(main())
