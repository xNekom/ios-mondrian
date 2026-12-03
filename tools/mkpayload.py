#!/usr/bin/env python3
"""Pack an xnu kernel Mach-O + ADT into the payload the sweet shim boots.

  mkpayload.py KERNEL ADT OUT [--cmdline "..."] [--ramdisk IMAGE]

The kernel is linked as a PIE with LC_DYLD_CHAINED_FIXUPS. Nobody else
(no kmutil, no iBoot) resolves those for us, and xnu only rebases static
kernelcaches itself, so the chains are walked here and every pointer is
rewritten to its unslid target. The shim then only copies flat segments.

Payload layout (little endian, all offsets from payload start):
  0x000  char  magic[8] = "SWEETXNU"
  0x008  u32   version = 1, nsegs
  0x010  u64   virt_base      kernel VA that maps to phys_base
  0x018  u64   entry_va       LC_UNIXTHREAD pc
  0x020  u64   adt_off, adt_size
  0x030  u64   kernel_end_va  end of the highest segment (page aligned)
  0x038  u64   phys_base      kernel-managed RAM (same values as the ADT's dram-base/size)
  0x040  u64   mem_size
  0x048  char  cmdline[1024]   (keep it <= 607: see USERLAND_BOOTARGS)
  0x448  seg[nsegs] { u64 vmaddr, vmsize, file_off(in payload), file_size }

--ramdisk appends IMAGE as one more segment right after the kernel and moves
kernel_end past it, so the shim needs no changes: the image lands below the
ADT and boot_args, inside topOfKernelData (never handed to the VM), and the
ADT gets /chosen/memory-map "RAMDisk" = <phys, size> for IOFindBSDRoot to
turn into md0 (boot with rd=md0).
"""
import argparse, os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import adt  # noqa: E402
import boards  # noqa: E402

LC_SEGMENT_64, LC_UNIXTHREAD, LC_DYLD_CHAINED_FIXUPS = 0x19, 0x5, 0x80000034
PAGE = 0x4000
BOOT_LINE_LENGTH = 1024
# 1024 is the kernel's field, not what a reader has: iOS userland asks for
# kern.bootargs with a 608-byte buffer and the sysctl handler copies the whole
# string (trunc = 0), so one byte over 607 is ENOMEM for every reader. watchdogd
# reads it on every launch and aborts when the call fails, which launchd answers
# with a respawn: a 622-byte command line cost ~28 watchdogd aborts in ten
# minutes (measured). Keep the line short or the churn comes back.
USERLAND_BOOTARGS = 607
CMDLINE = 0x48
SEG_TABLE = CMDLINE + BOOT_LINE_LENGTH	# 0x448

# The recovery rider: --recovery BOOTIMG appends the kernel Image and the
# ramdisk cpio of an Android boot image (v3/v4, pagesize 4096) to the
# container, with their offsets in a 48-byte descriptor ("RECIMG01") right
# behind the segment table. The XNU payload in front is unchanged, so a
# shim without recovery support boots this container unchanged.
REC_MAGIC = b'RECIMG02'
REC_ALIGN = 0x200000
BOOT_MAGIC = b'ANDROID!'


def parse_recovery(path):
    """Extract (kernel Image, ramdisk cpio) from an Android boot image."""
    img = open(path, 'rb').read()
    if len(img) < 52 or img[:8] != BOOT_MAGIC:
        sys.exit(f'mkpayload: {path} is not an Android boot image')
    kernel_size, ramdisk_size = struct.unpack_from('<II', img, 8)
    header_version, = struct.unpack_from('<I', img, 40)
    if header_version not in (3, 4):
        sys.exit(f'mkpayload: boot image header v{header_version}; this '
                 'packer reads v3/v4 (pagesize 4096)')
    if kernel_size == 0:
        sys.exit('mkpayload: this boot image has no kernel (the OrangeFox '
                 'release image is ramdisk-only): pass the repack that '
                 'carries the stock kernel plus the OrangeFox ramdisk')
    page = 4096
    koff = page
    roff = page + ((kernel_size + page - 1) & ~(page - 1))
    if roff + ramdisk_size > len(img):
        sys.exit('mkpayload: the recovery boot image is truncated')
    kernel = img[koff:koff + kernel_size]
    if kernel[0x38:0x3c] != b'ARM\x64':
        sys.exit('mkpayload: the kernel does not carry the arm64 Image '
                 'magic ("ARM\\x64" at byte 0x38)')
    text_offset, image_size, flags = struct.unpack_from('<QQQ', kernel, 8)
    if image_size == 0:
        sys.exit('mkpayload: the Image header has no image_size')
    if text_offset != 0:
        sys.exit(f'mkpayload: the Image wants text_offset 0x{text_offset:x}; '
                 'this packer only places a text_offset-0 Image')
    import subprocess

    comp = subprocess.run(['lz4', '-c', '-12'], input=kernel,
                          stdout=subprocess.PIPE, check=True).stdout
    return dict(kernel=kernel, kernel_comp=comp,
                ramdisk=img[roff:roff + ramdisk_size],
                kernel_size=kernel_size, ramdisk_size=ramdisk_size,
                image_size=image_size, flags=flags)


def parse_macho(buf):
    magic, cputype, cpusub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from('<8I', buf, 0)
    assert magic == 0xfeedfacf, 'not a 64-bit Mach-O'
    segs, entry, fixups = [], None, None
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', buf, off)
        if cmd == LC_SEGMENT_64:
            name = buf[off + 8:off + 24].split(b'\0')[0].decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<4Q', buf, off + 24)
            segs.append(dict(name=name, vmaddr=vmaddr, vmsize=vmsize, fileoff=fileoff, filesize=filesize))
        elif cmd == LC_UNIXTHREAD:
            flavor, count = struct.unpack_from('<II', buf, off + 8)
            # arm_thread_state64: x0..x28, fp, lr, sp, pc, cpsr
            entry, = struct.unpack_from('<Q', buf, off + 16 + 32 * 8)
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            fixups = struct.unpack_from('<II', buf, off + 8)	# dataoff, datasize
        off += size
    return dict(cputype=cputype, cpusub=cpusub & 0xff, segs=segs, entry=entry, fixups=fixups)


def apply_chained_fixups(buf, m):
    """Rewrite every chained rebase in buf (the whole file) to its plain target VA."""
    if not m['fixups']:
        return 0
    data_off, _ = m['fixups']
    _, starts_off, _, _, imports_count, _, _ = struct.unpack_from('<7I', buf, data_off)
    assert imports_count == 0, 'kernel has binds; only rebases are supported'
    image_base = m['segs'][0]['vmaddr']		# __TEXT, holds the mach header
    seg_count, = struct.unpack_from('<I', buf, data_off + starts_off)
    nfix = 0
    for i in range(seg_count):
        seg_info, = struct.unpack_from('<I', buf, data_off + starts_off + 4 + 4 * i)
        if not seg_info:
            continue
        base = data_off + starts_off + seg_info
        size, page_size, fmt, seg_offset, max_valid, page_count = struct.unpack_from('<IHHQIH', buf, base)
        starts = struct.unpack_from('<%dH' % page_count, buf, base + 22)
        seg = m['segs'][i]
        for p, start in enumerate(starts):
            if start == 0xffff:
                continue
            assert not start & 0x8000, 'DYLD_CHAINED_PTR_START_MULTI not supported'
            loc = seg['fileoff'] + p * page_size + start
            while True:
                raw, = struct.unpack_from('<Q', buf, loc)
                target, nxt, stride = decode(raw, fmt, image_base)
                struct.pack_into('<Q', buf, loc, target)
                nfix += 1
                if not nxt:
                    break
                loc += nxt * stride
    return nfix


def decode(raw, fmt, image_base):
    """Return (unslid target VA, next, stride) for one chained pointer."""
    if fmt in (2, 6):		# DYLD_CHAINED_PTR_64 / _64_OFFSET
        assert not raw >> 63, 'bind in kernel'
        target = raw & ((1 << 36) - 1)
        high8 = (raw >> 36) & 0xff
        nxt = (raw >> 51) & 0xfff
        if fmt == 6:
            target += image_base
        return target | (high8 << 56), nxt, 4
    if fmt == 8:		# DYLD_CHAINED_PTR_64_KERNEL_CACHE
        target = raw & ((1 << 30) - 1)
        nxt = (raw >> 51) & 0xfff
        return image_base + target, nxt, 4
    if fmt in (1, 7, 9, 12):	# arm64e variants (stock VMAPPLE kernel only; PAC is not re-signed)
        auth = raw >> 63
        nxt = (raw >> 51) & 0x7ff
        stride = 4 if fmt in (7, 12) else 8
        if auth:
            target = raw & 0xffffffff
        else:
            target = raw & ((1 << 43) - 1)
            target |= ((raw >> 43) & 0xff) << 56
        if fmt in (7, 9, 12) or auth:
            target += image_base
        return target, nxt, stride
    raise ValueError(f'unsupported chained pointer format {fmt}')


def add_ramdisk_to_adt(adt_blob, phys, size):
    """Return the ADT with /chosen/memory-map RAMDisk = <phys, size> (two uintptr_t)."""
    root, _ = adt.parse(adt_blob)
    chosen = next(c for c in root.children if c.name == 'chosen')
    mmap = next(c for c in chosen.children if c.name == 'memory-map')
    assert mmap.prop('RAMDisk') is None, 'ADT already has a RAMDisk'
    mmap.props.append(('RAMDisk', 0, struct.pack('<2Q', phys, size)))
    return adt.serialize(root)


def adt_dram(adt_blob):
    """Kernel-managed RAM <base, size> from the ADT's /chosen dram-base/dram-size."""
    root, _ = adt.parse(adt_blob)
    chosen = next(c for c in root.children if c.name == 'chosen')
    return (struct.unpack('<Q', chosen.prop('dram-base'))[0],
            struct.unpack('<Q', chosen.prop('dram-size'))[0])


def build(kernel_path, adt_path, cmdline, ramdisk_path=None, board=None,
          recovery_path=None):
    buf = bytearray(open(kernel_path, 'rb').read())
    m = parse_macho(buf)
    nfix = apply_chained_fixups(buf, m)
    segs = [s for s in m['segs'] if s['vmsize']]
    text = m['segs'][0]
    assert text['name'] == '__TEXT' and text['fileoff'] == 0
    # virt_base: one L2 block (ARM_TT_L2_SIZE, which depends on the page
    # size) below the mach header, so start.s's block mapping that starts at
    # the header's block begins exactly at phys_base.
    l2 = board.tt_l2_size if board else 0x2000000
    virt_base = text['vmaddr'] & ~(l2 - 1)
    kernel_end = max(s['vmaddr'] + s['vmsize'] for s in segs)
    kernel_end = (kernel_end + PAGE - 1) & ~(PAGE - 1)

    adt_blob = open(adt_path, 'rb').read()
    # The ADT decides where the kernel's RAM is (mkadt.py --highmem).
    PHYS_BASE, MEM_SIZE = adt_dram(adt_blob)
    pieces = [(s['vmaddr'], s['vmsize'], buf[s['fileoff']:s['fileoff'] + s['filesize']]) for s in segs]
    ramdisk = None
    if ramdisk_path:
        image = open(ramdisk_path, 'rb').read()
        rd_size = (len(image) + PAGE - 1) & ~(PAGE - 1)
        rd_va = kernel_end
        kernel_end = rd_va + rd_size
        rd_pa = rd_va - virt_base + PHYS_BASE
        pieces.append((rd_va, rd_size, image))
        adt_blob = add_ramdisk_to_adt(adt_blob, rd_pa, rd_size)
        ramdisk = (hex(rd_pa), hex(rd_size))

    rec = parse_recovery(recovery_path) if recovery_path else None
    # The descriptor sits behind the segment table, before the segment
    # data, so the shim finds it at 0x448 + 32*nsegs and no existing
    # reader ever looks at it.
    hdr_size = SEG_TABLE + 32 * len(pieces) + (48 if rec else 0)
    out = bytearray(hdr_size)
    seg_table = []
    for vmaddr, vmsize, data in pieces:
        off = len(out)
        out += data
        out += b'\0' * (-len(out) & 0xf)
        seg_table.append((vmaddr, vmsize, off, len(data)))
    adt_off = len(out)
    out += adt_blob
    out += b'\0' * (-len(out) & 0xf)

    if rec:
        # 2 MiB aligned: the Image must land text_offset bytes from a
        # 2 MiB base, and the shim unpacks the container at a 2 MiB
        # aligned scratch, so kernel_off carries the alignment.
        kernel_off = (len(out) + REC_ALIGN - 1) & ~(REC_ALIGN - 1)
        out += b'\0' * (kernel_off - len(out))
        out += rec['kernel_comp']
        ramdisk_off = (len(out) + 0xFFF) & ~0xFFF
        out += b'\0' * (ramdisk_off - len(out))
        out += rec['ramdisk']
        # kernel_off, kernel_comp, kernel_raw, ramdisk_off, ramdisk_size
        struct.pack_into('<8sII5Q', out, SEG_TABLE + 32 * len(pieces),
                         REC_MAGIC, 2, 56, kernel_off, len(rec['kernel_comp']),
                         rec['kernel_size'], ramdisk_off, rec['ramdisk_size'])

    struct.pack_into('<8sII', out, 0, board.payload_magic if board else b'SWEETXNU',
                     1, len(pieces))
    struct.pack_into('<7Q', out, 0x10, virt_base, m['entry'], adt_off, len(adt_blob), kernel_end,
                     PHYS_BASE, MEM_SIZE)
    cl = cmdline.encode()[:BOOT_LINE_LENGTH - 1]
    out[CMDLINE:CMDLINE + len(cl)] = cl
    for i, t in enumerate(seg_table):
        struct.pack_into('<4Q', out, SEG_TABLE + 32 * i, *t)
    info = dict(cputype=hex(m['cputype']), cpusub=m['cpusub'], fixups=nfix, virt_base=hex(virt_base),
                entry=hex(m['entry']), kernel_end=hex(kernel_end), ramdisk=ramdisk, size=len(out),
                recovery=(hex(kernel_off), hex(len(rec['kernel_comp'])),
                          hex(rec['kernel_size']), hex(ramdisk_off),
                          hex(rec['ramdisk_size'])) if rec else None,
                segs=[(s['name'], hex(s['vmaddr']), hex(s['vmsize'])) for s in segs])
    return bytes(out), info


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('kernel'); ap.add_argument('adt'); ap.add_argument('out')
    ap.add_argument('--board', default='sweet', help='sweet | mondrian')
    ap.add_argument('--cmdline', help='kernel boot arguments (default: the board\'s)')
    ap.add_argument('--ramdisk', help='root image for md0 (boot with rd=md0)')
    ap.add_argument('--recovery', help='Android boot image (v3/v4) whose kernel '
                    'Image and ramdisk ride in the payload: Vol+ at power-on '
                    'makes the shim boot it instead of XNU')
    ap.add_argument('--facts', help='shim dtb dump to take the memory map from')
    ap.add_argument('--allow-provisional', action='store_true',
                    help='build even if the board still has guessed values')
    ap.add_argument('--allow-silent-boot', action='store_true',
                    help='mondrian: build without usb=2 (no ring, no control channel)')
    ap.add_argument('--allow-long-cmdline', action='store_true',
                    help='build even if the command line does not fit a 608-byte '
                         'kern.bootargs reader (609+ bytes make watchdogd abort)')
    a = ap.parse_args()
    board = boards.get_board(a.board)
    if a.facts:
        board = boards.apply_facts(board, boards.parse_facts(open(a.facts).read()))
    if not a.allow_provisional:
        boards.require_measured(board, 'mkpayload.py')
    cmdline = a.cmdline if a.cmdline is not None else board.cmdline
    # The only channel out of this phone is its USB gadget, and the gadget is
    # gated on usb=2: with usb=1 `mondrian_usb_probe` runs the probe and no
    # device ever enumerates, so the boot is silent (no ring, no control
    # channel) and the buttons are the only way back to fastboot.
    if a.board == 'mondrian' and 'usb=2' not in cmdline.split() and not a.allow_silent_boot:
        sys.exit('mkpayload: a mondrian payload needs usb=2 in the command line; '
                 'without it the boot has no USB at all (no ring, no control '
                 'channel). Pass --allow-silent-boot for a deliberate test.')
    if len(cmdline.encode()) > USERLAND_BOOTARGS and not a.allow_long_cmdline:
        sys.exit(f'mkpayload: the command line is {len(cmdline.encode())} bytes; iOS '
                 f'userland reads kern.bootargs into a 608-byte buffer, so anything over '
                 f'{USERLAND_BOOTARGS} fails with ENOMEM and watchdogd aborts on every '
                 f'launch. Pass --allow-long-cmdline only for a kernel-side flag that '
                 f'has to be there.')
    blob, info = build(a.kernel, a.adt, cmdline, a.ramdisk, board, a.recovery)
    open(a.out, 'wb').write(blob)
    for k, v in info.items():
        if k != 'segs':
            print(f'{k}: {v}')
    for s in info['segs']:
        print('  ', *s)
