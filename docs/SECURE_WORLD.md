# The secure world on mondrian

The POCO F5 Pro runs the AP's SMC calls through a hypervisor that the AP cannot
see or configure, and that hypervisor replaces the TrustZone's answers with its
own. Every secure-world failure on this port looks the same from EL1: a status
that names a step the AP never called. This file is the general reference - the
images, the hypervisor's rule, the status families and the method for reading
them - and it applies to every secure-world client, not only the audio DSP.

Per-subsystem material lives elsewhere: the PAS path and its measured refusals
in `docs/ADSP_BRINGUP.md`, the partitions and the device-tree map in
`docs/DEVICE_MAP.md`, the port state and the traps in `NOTES.md`.

## The images

| partition | what it is | how to check |
| --- | --- | --- |
| `tz_a`, `tz_b` | a 4 MiB ELF64 QTEE, the TrustZone OS. The two carry identical code: they differ in a single 102-byte run at file offset `0x3b8619`, the per-image signature | dump and `cmp` the two: the only difference is that run |
| `hyp_a`, `hyp_b` | ELF64 QHEE, the Gunyah hypervisor that owns EL2; `hyp_a` is 8 MiB | dump; the strings name every PIL step it forwards |
| `tzsc` | 128 KiB and **not code**: nothing in it is an image and there is nothing to disassemble (TODO: its purpose) | dump and look for an ELF header: there is none |
| `devcfg_a`, `devcfg_b` | the DEVCFG table that slot a's or slot b's PAS authentication reads as its load region; size TODO | dump; the TZ's auth function reads it before it powers anything |

The per-partition block device and the size each one reports are in
`docs/DEVICE_MAP.md`; the dump procedure is step 1 under "Reading an image"
below. **The two TZ images carrying the same code is the fact to remember**: a
slot-a boot cannot differ from a slot-b boot because of the TZ image, so a
status that changes with the slot comes from somewhere else (the DEVCFG table,
or the state the bootloader left behind) - not from a different TZ.

## The hypervisor's memory

| node | measured | how to read |
| --- | --- | --- |
| `/hypervisor` | compatible `qcom,gunyah-hypervisor-1.0` | `cat /sys/firmware/devicetree/base/hypervisor/compatible` |
| `hyp_region@80000000` | 6 MiB at `0x80000000` | `xxd` the node's `reg` |
| `hyp_reserved_region@e0a00000` | base `0xe0a00000`, size TODO | same |
| `qheebsp_reserved_region@e0000000` | base `0xe0000000`, size TODO | same |
| `qtee_region@e9b00000` | 5 MiB at `0xe9b00000` | same |
| `qcom,hyp-core-ctl` | present | `find /sys/firmware/devicetree/base -name 'qcom,hyp-core-ctl'` |

These are firmware islands, not RAM: XNU ignores `/reserved-memory`, so
`tools/boards.py` lists the ones that fall inside the kernel window
(`qheebsp_reserved_region`, `cpusys_vm_region`, `hyp_reserved_region`,
`trust_ui_vm_*`, `tz_stat_region`, `tags_region`, `qtee_region`) in its
`reserved` tuple. A page handed to the VM from one of them aborts in the
physmap. A new window over different memory has to repeat that list.

## The rule: QHEE traps the AP's SMC

QHEE runs at EL2 and traps the AP's `smc` instruction. It does not pass the
call through: it forwards it to the TrustZone over its own channel, and it
**returns its own status in place of the TZ's**. That is true of every SMC
client on this phone - PAS, `qseecom`, the keymaster - so a nonzero result from
an SMC means "QHEE's step N failed", not "the TZ refused". The TZ's own reason
is not available to the AP at all.

The channel is QHEE's own SMC id space; the ids this port has seen in use are:

| id | used for |
| --- | --- |
| `0x200201` | the image authentication step |
| `0x200202` | the metadata verification step |
| `0x200205` | the auth-and-reset step |
| `0x200206` | the memory-assign step |

`docs/ADSP_BRINGUP.md` maps the status each of those produces on the PAS path;
the ids themselves belong here because every client that QHEE fronts sees the
same scheme.

## Status families, and who builds them

The owner of a status is decided by disassembling the images and collecting the
constants they build. On this phone:

| status | built by | note |
| --- | --- | --- |
| `0x300040`, `0x300041`, `0x30004b`, `0x30004c`, `0x30004d` | QTEE (`tz_b`) | the only `0x003000NN` codes in its executable segments |
| `0x300042` through `0x300049` | QHEE (`hyp_a`) | `0x300042`/`0x300043` are an invalid or empty VM list in the map, `0x300044` the map itself failing, `0x300045`-`0x300048` the forwarded steps, `0x300049` is built but not yet exercised |
| `0x300017` | QHEE front end | not built by `tz_b`, so the "descriptor at state 0" answer is QHEE's too |
| `0x30005c`, `0x300061` | QHEE | a bridge create the TZ refused, and one QHEE's own create failed |
| `0xffcfffxx` | QHEE, negated | the raw negative `x0` an older SMC wrapper returned: `0xffcfffb9` is `-0x300047` |

Consequences to carry into any new probe: a code that appears in neither image
belongs to QHEE's front end; a code in `0xffcfffxx` form is a QHEE `0x3000NN`
seen through a wrapper that negated it; and no `0x3000NN` should be read as a
TZ verdict until the constant scan says the TZ builds it.

## Reading an image

The method, so a new question costs an hour and not a day:

1. **Dump read-only from recovery.** Never write the partition; read it into a
   file on a writable one: `dd if=/dev/block/by-name/tz_b` to a file on the
   phone's data area (recovery mounts `/data`; `userdata` is not mounted, which
   is what keeps the iOS root safe), then `adb pull` that file. `sha256sum` it
   on the phone and on the host and compare: a truncated dump produces
   plausible garbage. Nothing on the never-written list in `AGENTS.md` is
   mounted, formatted or written.
2. **Disassemble a segment as raw bytes.** The images are ELF64 but the
   interesting code is inside `PT_LOAD` segments whose file offset is not a
   virtual address: `aarch64-elf-objdump -D -b binary -m aarch64
   --adjust-vma=<segment VA> --start-address=<VA> --stop-address=<VA+filesz>
   seg.bin`. Ghidra's arm64 decompiler on the whole ELF is faster to read.
3. **Find a status constant.** It appears as `mov wN, #0xNN` followed by
   `movk wN, #0x30, lsl #16` (the value `0x003000NN`), or as its negated form
   `0xFFCFFFxx` when the caller returns `-status`. Collect the set per image:
   the set, not a single hit, is what proves which world owns a code.
4. **Find the step that produced it.** QHEE names every step in its strings and
   its log call is `"%s [%lx]"` with the function name and the substituted
   status, so a string address is the entry point of that step.

## No warm handoff, and no secure-memory reads

The recovery kernel has `CONFIG_KEXEC`, `CONFIG_KEXEC_FILE`, `CONFIG_DEVMEM` and
`CONFIG_PROC_KCORE` all disabled, and the AP cannot read physical memory from
Android either. Two routes are therefore closed for good: a running subsystem
cannot be started under Android and handed to iOS (kexec), and the AP cannot
read what the secure world or another processor left in DRAM. A subsystem has to
be started by the boot that uses it, and the only witness the AP has for a
secure-world step is the status the SMC returned.

QHEE's own memory is not readable from the AP: mapping the page that holds its
console buffer (VA `0x236b14` in its image, PA `0x80000000` + VA) succeeds, but
the first read stalls the calling kernel thread for good - the rest of the
system keeps running and the log stops after the marker (measured 2026-12-01).
That closes the only route to the hypervisor's log from iOS, so a status it
substitutes cannot be explained by reading its side; it has to be inferred
from what the AP can still observe.
