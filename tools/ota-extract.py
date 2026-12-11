#!/usr/bin/env python3
"""Extract partition images from an Android A/B OTA `payload.bin`.

    tools/ota-extract.py OTA.zip OUTDIR [PARTITION ...]

Reads the delta payload's manifest (protobuf) with a small wire decoder and
writes the requested partitions whole. A/B OTA payloads carry no boot.img and
no vendor_boot.img of their own; the images live only here, which is why a
device whose slot was overwritten needs this to get the exact official pair
back.

Supported operations: REPLACE (raw), REPLACE_XZ, REPLACE_BZ, ZERO. Anything
else (SOURCE_COPY, SOURCE_BSDIFF, PUFFDIFF) needs the source image and is
refused, not guessed.

The manifest is decoded by field number, not by a generated schema, so a field
it does not know is skipped by its wire type instead of failing.
"""

import sys
import zipfile
import lzma
import bz2

HEADER_MAGIC = b"CrAU"

# InstallOperation.Type
TYPE_REPLACE = 0
TYPE_REPLACE_BZ = 1
TYPE_REPLACE_XZ = 8
TYPE_ZERO = 6


def varint(buf, off):
    shift = 0
    value = 0
    while True:
        b = buf[off]
        off += 1
        value |= (b & 0x7F) << shift
        if not b & 0x80:
            return value, off
        shift += 7


def fields(buf, start=0, end=None):
    """Yield (field, wire, value) for one protobuf message."""
    off = start
    end = len(buf) if end is None else end
    while off < end:
        key, off = varint(buf, off)
        field, wire = key >> 3, key & 7
        if wire == 0:
            value, off = varint(buf, off)
        elif wire == 2:
            n, off = varint(buf, off)
            value = buf[off:off + n]
            off += n
        elif wire == 1:
            value = buf[off:off + 8]
            off += 8
        elif wire == 5:
            value = buf[off:off + 4]
            off += 4
        else:
            raise SystemExit("unsupported wire type %d" % wire)
        yield field, wire, value


def parse_operation(buf):
    op = {"type": 0, "data_offset": 0, "data_length": 0, "dst": []}
    for f, w, v in fields(buf):
        if f == 1 and w == 0:
            op["type"] = v
        elif f == 2 and w == 0:
            op["data_offset"] = v
        elif f == 3 and w == 0:
            op["data_length"] = v
        elif f == 6 and w == 2:          # Extent { start_block = 1, num_blocks = 2 }
            start = num = 0
            for ef, ew, ev in fields(v):
                if ef == 1 and ew == 0:
                    start = ev
                elif ef == 2 and ew == 0:
                    num = ev
            op["dst"].append((start, num))
    return op


def parse_partition(buf):
    part = {"name": None, "size": 0, "ops": []}
    for f, w, v in fields(buf):
        if f == 1 and w == 2:
            part["name"] = v.decode("ascii", "replace")
        elif f == 8 and w == 2:
            part["ops"].append(parse_operation(v))
        elif f == 7 and w == 2:
            for pf, pw, pv in fields(v):
                if pf == 1 and pw == 0:
                    part["size"] = pv
    return part


def payload_layout(f):
    head = f.read(20)
    if head[:4] != HEADER_MAGIC:
        raise SystemExit("not a CrAU payload")
    version = int.from_bytes(head[4:12], "big")
    manifest_size = int.from_bytes(head[12:20], "big")
    # This build's payload puts the metadata signature size *before* the
    # manifest (the bytes say 267 at offset 20, and the data begins at
    # 20 + 4 + manifest_size + 267), unlike the AOSP order.
    sig_size = int.from_bytes(f.read(4), "big")
    manifest = f.read(manifest_size)
    f.read(sig_size)
    data_start = 20 + 4 + manifest_size + sig_size
    return version, manifest, data_start


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    zip_path, outdir = argv[1], argv[2]
    want = argv[3:]

    z = zipfile.ZipFile(zip_path)
    with z.open("payload.bin") as f:
        version, manifest, data_start = payload_layout(f)
        print("payload v%d, manifest %d bytes, data at %d"
              % (version, len(manifest), data_start))
        parts = []
        for fld, w, v in fields(manifest):
            if fld == 13 and w == 2:
                parts.append(parse_partition(v))
        print("%d partitions" % len(parts))
        for p in parts:
            if want and p["name"] not in want:
                continue
            if not p["ops"]:
                continue
            print("%-16s %10d bytes %3d ops" % (p["name"], p["size"], len(p["ops"])))
            image = bytearray()
            for op in p["ops"]:
                t = op["type"]
                if t == TYPE_ZERO:
                    blocks = sum(n for _, n in op["dst"]) or p["size"] // 4096
                    image += b"\x00" * (blocks * 4096)
                    continue
                if t not in (TYPE_REPLACE, TYPE_REPLACE_XZ, TYPE_REPLACE_BZ):
                    raise SystemExit("%s: operation %d needs the source image" %
                                     (p["name"], t))
                f.seek(data_start + op["data_offset"])
                blob = f.read(op["data_length"])
                if t == TYPE_REPLACE_XZ:
                    blob = lzma.decompress(blob)
                elif t == TYPE_REPLACE_BZ:
                    blob = bz2.decompress(blob)
                start = len(image)
                if op["dst"]:
                    start = op["dst"][0][0] * 4096
                    end = start + sum(n for _, n in op["dst"]) * 4096
                    if len(image) < end:
                        image += b"\x00" * (end - len(image))
                image[start:start + len(blob)] = blob
            if p["size"] and len(image) > p["size"]:
                image = image[:p["size"]]
            if p["size"] and len(image) < p["size"]:
                image += b"\x00" * (p["size"] - len(image))
            path = "%s/%s.img" % (outdir, p["name"])
            with open(path, "wb") as out:
                out.write(image)
            print("  -> %s (%d bytes)" % (path, len(image)))


if __name__ == "__main__":
    main(sys.argv)
