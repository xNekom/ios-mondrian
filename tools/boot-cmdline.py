#!/usr/bin/env python3
"""Append arguments to an Android boot image's cmdline (header v0..v4).

The bootloader concatenates the image's cmdline with its own, so this is how a
boot argument reaches the kernel without touching the ABL. The mondrian ABL
ignores `fastboot boot`, so a kernel experiment goes through a flashed image;
this is the tool that puts `console=tty0` (or a panic-on-hang argument) into
that image's header.

    tools/boot-cmdline.py IN OUT "console=tty0 ignore_loglevel loglevel=7"

The cmdline field is 1536 bytes and the file is rewritten in place at the same
offsets, so the result keeps the original image's signatures and layout.
"""

import struct
import sys

MAGIC = b"ANDROID!"
CMDLINE_OFF = 44
CMDLINE_LEN = 1536
HEADER_VERSION_OFF = 40
HEADER_SIZE_OFF = 20


def main(src, dst, extra):
    d = bytearray(open(src, "rb").read())
    if bytes(d[:8]) != MAGIC:
        raise SystemExit("%s: not an Android boot image" % src)
    version = struct.unpack_from("<I", d, HEADER_VERSION_OFF)[0]
    size = struct.unpack_from("<I", d, HEADER_SIZE_OFF)[0]
    cur = bytes(d[CMDLINE_OFF:CMDLINE_OFF + CMDLINE_LEN]).split(b"\x00")[0]
    print("header v%d (%d bytes), cmdline now: %r"
          % (version, size, cur.decode("ascii", "replace")))
    new = (cur + b" " + extra.encode()).strip()
    if len(new) >= CMDLINE_LEN:
        raise SystemExit("cmdline too long: %d bytes" % len(new))
    d[CMDLINE_OFF:CMDLINE_OFF + CMDLINE_LEN] = new.ljust(CMDLINE_LEN, b"\x00")
    open(dst, "wb").write(d)
    print("cmdline new: %s" % new.decode())


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3])
