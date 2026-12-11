#!/usr/bin/env python3
"""Check and apply the mondrian audio patch in an iOS dyld shared cache.

    dsc-patch.py TARGET [--check | --apply | --revert]

TARGET is either the mounted cache directory (the one holding
dyld_shared_cache_arm64 and its .NN subcaches; on the ported root
/System/Library/Caches/com.apple.dyld) or the unmounted HFS+ root image that
carries them. For an image the cache files are found through the catalog and
patched through their fork extents, so a read-only or dirty volume is no
obstacle. Every patch is a 4-byte write addressed by its cache VM address, so
the table below works for both.

The patches close two gates. The first two keep the mondrian HAL's devices in
kAudioHardwarePropertyDevices; the other two replace the NULL bundle id that
HALS_System::DeviceManagerCreated uses as its sort key, which crashed
mediaserverd at CoreFoundation+0x7ab64 on every boot. docs/MONDIAN_AUDIO.md
carries the derivation. They only ever touch instructions verified by content
first, so a cache from another build fails loudly instead of patching the
wrong function.

--check reports each site as `expected`, `patched` or `mismatch` and exits 1 on
a mismatch. --apply and --revert are idempotent.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"),
                                                  os.path.join(HERE, name))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_dsc = load("dsc-image.py")
_hfs = load("hfs-audit.py")
_sparse = load("sparse-image.py")

# AArch64: nop.
NOP = 0xD503201F

# (label, vaddr, expected word, replacement word, why).
# The two sites are the kind==1 branches of the two functions that build the
# kAudioHardwarePropertyDevices answer. kind==1 keeps only devices whose
# HALS_IODevice::CanBeAggregated() is false, which excludes every
# HALS_PlugInDevice (it inherits the base implementation, which returns true).
PATCHES = (
    (
        "GetNumberDevices kind==1 filter (device list size)",
        0x1AF7E2B48,   # tbnz w0, #0, 0x1af7e2b50  (skip counting)
        0x37000040, NOP,
        "count every device the manager list returns, as kind==2 already does",
    ),
    (
        "GetDeviceList kind==1 filter (device list data)",
        0x1AF7E0858,   # tbnz w0, #0, 0x1af7e0888  (skip the device)
        0x37000180, NOP,
        "append every device the manager list returns, as kind==2 already does",
    ),
    (
        # HALS_System::DeviceManagerCreated: `ldr x0, [x26,#0x168]` is the
        # HALB_CFPlugIn, `bl GetBundleID` answers a CFStringRef that is NULL
        # for a manager inserted without one, and `mov x1,x0` forwards NULL as
        # the sort key. The next insert then compares against NULL and dies in
        # CFStringCompare (CoreFoundation+0x7ab64). These two words drop the
        # call and point x1 at CoreAudio's own __cfstring entry
        # `com.apple.audio.CoreAudio` (0x1d8907b20), so the key is never NULL.
        "DeviceManagerCreated bundle-id (call)",
        0x1AF7E8B38,   # bl 0x1af9526c0 (HALB_CFPlugIn::GetBundleID)
        0x9405A6E2, 0xF01488E1,
        "adrp x1 -> CoreAudio __cfstring, instead of a NULL bundle id",
    ),
    (
        "DeviceManagerCreated bundle-id (sort key)",
        0x1AF7E8B3C,   # mov x1, x0
        0xAA0003E1, 0x912C8021,
        "add x1, x1, #0xb20: the __cfstring entry named above",
    ),
)


class MountedCache:
    """A cache directory, as on the mounted root."""

    def __init__(self, directory):
        self.cache = _dsc.Cache(directory)
        if not self.cache.files:
            raise SystemExit("no dyld shared cache in %s" % directory)

    def where(self, vaddr):
        for vmaddr, size, index, fileoffset in self.cache.maps:
            if vmaddr <= vaddr and vaddr + 4 <= vmaddr + size:
                return self.cache.paths[index], fileoffset + (vaddr - vmaddr)
        raise SystemExit("no subcache maps %#x" % vaddr)

    def word(self, vaddr):
        return struct.unpack("<I", self.cache.read(vaddr, 4))[0]

    def write(self, vaddr, want, word):
        path, offset = self.where(vaddr)
        with open(path, "r+b") as f:
            f.seek(offset)
            if struct.unpack("<I", f.read(4))[0] != want:
                raise SystemExit("%s+%#x changed between check and write" % (path, offset))
            f.seek(offset)
            f.write(struct.pack("<I", word))

    def name(self, vaddr):
        return os.path.basename(self.where(vaddr)[0])


class Fork:
    """One file's logical content inside an unmounted HFS+ volume."""

    def __init__(self, volume, record, overflow):
        data = record["fork"]["data"]
        self.volume = volume
        self.block = volume.block_size
        self.logical = data["logical"]
        self.extents = list(data["extents"])
        for first, extra in overflow.get((record["cnid"], _hfs.FORK_DATA), []):
            if first < data["blocks"]:          # past the end: never read
                self.extents.extend(extra)

    def read(self, offset, size):
        return self.volume.read({"logical": self.logical, "extents": self.extents},
                                offset, size)

    def physical(self, offset):
        for start, count in self.extents:
            span = count * self.block
            if offset < span:
                return start * self.block + offset
            offset -= span
        raise SystemExit("offset %#x is outside the fork" % offset)


class HfsImage:
    """The cache subcache files of an unmounted HFS+ root image."""

    def __init__(self, path):
        self.path = path
        self.volume = _hfs.Volume(path)
        self.forks = []         # (name, Fork)
        self.maps = []          # (vmaddr, size, fork index, file offset)
        overflow = self.volume.overflow()
        records = list(self.volume.files())
        # A hard link's catalog record carries an empty fork; the content lives
        # in the hidden "iNode<number>" record its special field names.
        inodes = {}
        for record in records:
            if record["name"].startswith("iNode") and record["fork"]["data"]["logical"]:
                inodes[record["cnid"]] = record
        for record in records:
            name = record["name"]
            if not name.startswith("dyld_shared_cache"):
                continue
            holder = record
            if not record["fork"]["data"]["logical"]:
                holder = inodes.get(record["special"])
                if holder is None:
                    continue
            fork = Fork(self.volume, holder, overflow)
            if fork.read(0, 6) != b"dyld_v":
                continue
            head = fork.read(0, 0x18)
            if len(head) < 0x18:
                continue
            offset, count = struct.unpack_from("<II", head, 0x10)
            if not (0x18 <= offset < 0x10000 and 0 < count <= 0x4000):
                continue
            table = fork.read(0, offset + count * 32)
            if len(table) < offset + count * 32:
                continue
            index = len(self.forks)
            self.forks.append((record["name"], fork))
            for vmaddr, size, fileoffset in _dsc.mapping_table(table):
                self.maps.append((vmaddr, size, index, fileoffset))
        if not self.forks:
            raise SystemExit("no dyld shared cache in %s" % path)

    def where(self, vaddr):
        for vmaddr, size, index, fileoffset in self.maps:
            if vmaddr <= vaddr and vaddr + 4 <= vmaddr + size:
                name, fork = self.forks[index]
                return name, fork, fileoffset + (vaddr - vmaddr)
        raise SystemExit("no subcache maps %#x" % vaddr)

    def word(self, vaddr):
        _, fork, offset = self.where(vaddr)
        return struct.unpack("<I", fork.read(offset, 4))[0]

    def write(self, vaddr, want, word):
        name, fork, offset = self.where(vaddr)
        at = fork.physical(offset)
        with _sparse.open_image(self.path, "r+b") as f:
            f.seek(at)
            if struct.unpack("<I", f.read(4))[0] != want:
                raise SystemExit("%s+%#x changed between check and write" % (name, at))
            f.seek(at)
            f.write(struct.pack("<I", word))

    def name(self, vaddr):
        return self.where(vaddr)[0]


def state(cache, vaddr, expect, replacement):
    got = cache.word(vaddr)
    if got == expect:
        return "expected"
    if got == replacement:
        return "patched"
    return "mismatch"


def main(argv):
    args = argv[1:]
    modes = [a for a in args if a in ("--check", "--apply", "--revert")]
    rest = [a for a in args if not a.startswith("--")]
    if len(modes) > 1 or len(rest) != 1 or len(rest) + len(modes) != len(args):
        sys.exit(__doc__.strip().splitlines()[1])
    mode = modes[0] if modes else "--check"
    target = rest[0]

    if os.path.isdir(target):
        cache = MountedCache(target)
    elif os.path.isfile(target):
        cache = HfsImage(target)
    else:
        sys.exit("no such cache directory or image: %s" % target)

    failed = False
    for label, vaddr, expect, replacement, why in PATCHES:
        current = state(cache, vaddr, expect, replacement)
        print("%-10s %s (%s) [%s]" % (current, label, cache.name(vaddr), why))
        if current == "mismatch":
            failed = True
        elif mode == "--apply" and current == "expected":
            cache.write(vaddr, expect, replacement)
            print("%-10s %s" % ("written", label))
        elif mode == "--revert" and current == "patched":
            cache.write(vaddr, replacement, expect)
            print("%-10s %s" % ("reverted", label))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main(sys.argv)
