# ADSP bring-up: the secure world behind PAS

The audio DSP is the one block this port cannot start. Every iOS boot fails
`PAS_AUTH_AND_RESET` (PAS id 1), and nothing above the DSP can run without it;
the graph, the amplifiers and the PCM path were proven on the speaker on
2026-11-27 (`docs/MONDIAN_AUDIO.md`). This file is the home for the secure-world
side: the images the phone ships, the proxy that actually answers the AP, the
shared-memory bridge ABI, the refusals that were measured, and the traps. The
port state is in `NOTES.md`, the work item in `docs/MONDIAN_PORT.md`, the donors
and their licences in `docs/REFERENCE_PORTS.md`.

## The status is the hypervisor's, not the TZ's

The AP's PAS SMC is not served by QTEE. The hypervisor (QHEE) traps it and
re-issues every step over its own channel, so the value the AP reads is QHEE's
status and QHEE's value replaces the TZ's own return. `0x300047` therefore does
not say "the TZ refused the image": it says QHEE's auth-and-reset step failed,
and the TZ's reason for it is discarded. Read every PAS status with that in
mind before writing another probe, and read the TZ's own codes only where a
call really is the TZ's.

The evidence is the constants each image builds, disassembled from its
executable segments: `tz_b` builds only `0x300040`, `0x300041`, `0x30004b`,
`0x30004c` and `0x30004d`, while the hypervisor builds `0x300044` through
`0x300049`. The state answer the AP reads, `0x300017`, is built by `tz_b` as
well (the PAS auth handler's state check), so that one does carry the TZ's own
verdict; `0x300044` to `0x300049` do not.

## The secure world this phone ships

| image or node | measured |
| --- | --- |
| `tz_a`, `tz_b` | 4 MiB ELF64 QTEE images, 35 `PT_LOAD` segments; the code is identical and they differ in a single 102-byte run at file offset `0x3b8619`, the per-image signature |
| QTEE version | `TZ.XF.5.18-40341-9` |
| `hyp_a` | 8 MiB ELF: QHEE |
| `/hypervisor` | compatible `qcom,gunyah-hypervisor-1.0` |
| `hyp_region@80000000` | 6 MiB |
| `hyp_reserved_region@e0a00000`, `qheebsp_reserved_region@e0000000`, `qtee_region@e9b00000` | the other secure-world carve-outs; `qtee_region` is 5 MiB |
| `qcom,hyp-core-ctl` | present in the live tree |

`tz_a` and `tz_b` carrying the same code means the boot slot cannot explain a
PAS failure. Do not spend a boot comparing them again; the difference between
the two is one signature, and both are readable over adb in recovery
(`dd if=/dev/block/by-name/tz_b`, then `adb pull`).

`tools/boards.py` lists `qheebsp_reserved_region`, `hyp_reserved_region`,
`cpusys_vm_region` and `qtee_region` in `reserved`, because XNU ignores
`/reserved-memory` and the kernel must not hand those pages out. The ADSP's own
carveout (`adsp_region@9fd00000`) sits below the kernel window, so it is not
there; the kernel driver carries it as `ADSP_CARVEOUT_BASE`/`_SIZE` (`0520`).

## QHEE's PIL proxy

The hypervisor carries the whole PAS path as strings and functions, which is
how to find it in a disassembly of `hyp_a`:

`PILSubsys_envAuthImage`, `PILSubsys_envAuthReset`,
`PILSubsys_verifyMetadata`, `PILSubsys_memAssign`,
`pil_init_image_api_ns`, `pil_auth_reset_api_ns`, `pil_set_mem_area_api_ns`,
`pil_set_state_api_ns`, `pil_lpass_mem_assign`, `pil_map_memory` (at
`0x3b5d0`), `PIL_parseMetadata`, `PIL_validateMemoryRange`,
`lpass_bring_up`, `lpass_tear_down`, and an `ADSP Table` that is QHEE's own
copy of the segment table. It re-issues each step to the TZ under its own ids
`0x200201`, `0x200202`, `0x200205` and `0x200206`, and reports which one failed:

| status | who builds it | meaning |
| --- | --- | --- |
| `0x300017` | QTEE | the descriptor is at state 0 (a second auth in the same boot, an auth before `init_image`, or an id with no descriptor) |
| `0x300042`, `0x300043` | QHEE | invalid or empty VM list in `pil_map_memory` |
| `0x300044` | QHEE | `pil_map_memory`'s address-space map call failed; the callers in `pil_lpass_mem_assign` log "Map subsys region failed", "Map segment failed" and "Map DMA segment failed" |
| `0x300045` | QHEE | the `0x200201` step failed (measured when `init_image` gets a corrupted metadata hash table) |
| `0x300046` | QHEE | the `0x200202` step failed |
| `0x300047` | QHEE | the `0x200205` step failed: auth and reset |
| `0x300048` | QHEE | the `0x200206` step failed |
| `0x300049` | QHEE | built by the hypervisor, not yet exercised; TODO its meaning |
| `0x30005c` | QHEE | the TZ refused a bridge create: the AP asked for a VM it does not own |
| `0x300061` | QHEE | QHEE's own bridge create failed inside `envAuthReset` |

Two consequences decide every experiment. **The map runs before the TZ call**,
so `0x300044` means the AP's PAS never reached the TZ at all - it is not a
partial fix and not a weaker refusal. And **a code is a step name, not a
verdict**: `0x300045` names the image step that failed, not "the hash is
wrong", which is why a corrupted hash and a corrupted segment have to be
compared by which step they land on.

The older transport codes are these values negated, because the earlier SMC
wrapper returned the raw negative `x0`: `0xffcfffb9` is `-0x300047` and
`0xffcfffb8` is `-0x300048` (what `shutdown` answers after a failed auth). A
status in `0xffcfffxx` form is therefore already a QHEE status and decodes
through the table above.

## The shared-memory bridge ABI

Android's `qtee_shmbridge` registers a range so a newer TZ can read memory that
is not its own. `SCM_SVC_MP` ids, all issued as SMC calls:

| id | call | arguments |
| --- | --- | --- |
| `0x1c` | bridge enable | none; answered once, at probe |
| `0x1e` | bridge create | arginfo 4: `paddr \| ns_perms`, `paddr \| tz_perm`, `size \| (vm_count << 9)` (with `\| (1 << 1) \| (0xc)` set when the TZ supports the owner bit), then the packed vmid list |
| `0x1d` | bridge delete | the handle |

Permission bits are `6` (read and write) and `4` (read only). The vmid decides
who owns the range and therefore who may read it: QHEE bridges a PIL region
itself for the subsystem's VM (vmid 4, ns perm 6, tz perm 4), and the AP's own
VM is 3. A create names one owner per range, so the AP can bridge a range only
for itself; asking for vmid 4 is refused with `0x30005c`. Do not build another
probe around "bridge it as the DSP": that door is closed.

Android calls the enable once at `qtee_shmbridge` probe, long before any PIL
call. A port that creates a bridge without the enable first, or enables the
feature and then creates nothing, changes nothing: both are in the measured
table below.

## What the boots measured

One boot per row on 2026-12-01, with the image and the segment copies identical
to Android's:

| bridges | what else the boot did | `auth_and_reset` |
| --- | --- | --- |
| carveout and metadata, for vmid 3 | - | `0x300044` |
| only the metadata | - | `0x300047` |
| none | rails voted and the AOP `load_state` sent, without the pre-PAS `PAS_SHUTDOWN` | `0x300047` |
| none | the SM8550 sequence: the bare path plus rails, `load_state` and the pre-PAS shutdown | `0x300047` |
| none | `STD_CALL` instead of `FAST_CALL` | `0x300044` |
| none | metadata parked in a carveout padding hole below 4 GiB, uncached | `0x300044` |
| none | the SHM-bridge feature enabled first, nothing created | `0x300047` |
| asked for vmid 4 | create refused, `0x5c` | `0x300047` |
| none | slot a instead of slot b | `0x300044` |

In every one of those boots the inbound SMP2P item 443 read `0xffffffff`
(missing): the ADSP never checked in, so no row is a "late" firmware.

Read the table as two groups. Every row that answers `0x300047` is QHEE's
auth-and-reset step, and it answers that whatever the AP changes: the image,
the rails, the AOP vote, the call convention, the shutdown, the bridge feature
and the vmid it is allowed to name. The rows that answer `0x300044` are QHEE's
own map failing, which happens **before** the TZ is called, so those boots
prove nothing about the image and the bridge is not a partial fix. Both groups
are AP-side dead ends; the remaining difference is inside QHEE's call to the
TZ for this subsystem.

## The ADSP node as the phone declares it

From `/sys/firmware/devicetree/base` on the unit, node
`/soc/remoteproc-adsp@03000000`:

| property | value |
| --- | --- |
| `compatible` | `qcom,cape-adsp-pas` |
| `reg` | `0x03000000` + `0x10000` |
| `clocks` | the RSC's RPMH CXO clock, always on |
| `cx-supply`, `mx-supply` | the rpmh-regulator `lcxlvl` and `lmxlvl` level regulators, both with `<reg>-uV-uA = <0x180 0>`, i.e. the top level, whose index is what this port votes |
| `power-domains` | `RPMHPD_LCX` and `RPMHPD_LMX` |
| `qcom,qmp` | the AOSS power controller at `0xc300000` |
| `memory-region` | `adsp_region@9fd00000` = `0x9fd00000` + `0x3100000` |
| `qcom,smem-states` | `smp2p-adsp/master-kernel` |
| interrupts | `wdog`, `fatal`, `handover`, `ready`, `stop-ack`, `shutdown-ack` |

Absences carry as much: there is **no `qcom,rmb`** (no RMB boot handshake), **no
`firmware-name`**, and **no `qcom,signal-aop`**, so the vendor driver would
send no QMP `load_state` on this device at all. A port that copies an SM8550
sequence adds a step this board does not have - harmless, but it explains
nothing. `qcom,smp2p-adsp` declares `qcom,smem = <0x1bb 0x1ad>`, items 443
(`slave-kernel`, written by the ADSP) and 429 (`master-kernel`, ours), remote
pid 2, IPCC client 3.

The phone's own `/lib/modules/qcom_q6v5_pas.ko` confirms it: it lists
`qcom,cape-adsp-pas` and carries no adsp-dtb firmware name and no rmb symbol,
and the modem FAT (`modem_a`/`modem_b`) holds `adsp.mdt`, `adsp.bNN` and
`adspr.jsn`/`adspua.jsn` but no `adsp_dtb.*`. **The ADSP-DTB step that exists on
SM8550 does not exist here**, so a donor sequence that authenticates an
`adsp_dtb` under its own PAS id first must be read with that step removed. Both
FATs have been written during these experiments and are no longer stock;
`NOTES.md` records that and how it is restored.

## No warm handoff from Android

A running ADSP handed to iOS would solve the problem without the TZ, and this
phone cannot do it: its recovery kernel has `CONFIG_KEXEC`, `CONFIG_KEXEC_FILE`,
`CONFIG_DEVMEM` and `CONFIG_PROC_KCORE` all disabled, and the AP cannot read
physical memory from Android either. Treat "start the DSP from Android and keep
it running" as unavailable; the DSP has to be started by the boot that uses it.

## Donors

Claims, with what was read and under which licence. Read the licence before
copying anything.

| project | what it shows | licence |
| --- | --- | --- |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) (Xiaomi Pad 6S Pro, SM8550) | `package/AdspProbe.cpp` is the sequence to compare ours against: it starts the DSP of this generation on this hypervisor generation with no SHM bridge - the SMP2P outbound item and its doorbell, then the QMP `load_state` "adsp", then `lcx.lvl`/`lmx.lvl` at the table's maximum index, then `init_image` with the metadata in an `IOBufferMemoryDescriptor::inTaskWithPhysicalMask` (physically contiguous, `cleanToPoc`), `mem_setup` over the image span, the segment copies through a write-combining carveout window, `auth_and_reset`, and a 5 s wait for ready\|handover. On SM8550 it authenticates an `adsp_dtb` under PAS 36 before `adsp.mbn` under PAS 1 | BSD-2-Clause-Patent (LICENSE and the file's SPDX header) |
| [mariqnetr/hakios-shennong](https://github.com/mariqnetr/hakios-shennong) (Xiaomi 14 Pro, SM8650) | `port/xnu/files/bsd/dev/redwood_adsp.c` implements the bridge itself: `SCM_SVC_MP` `0x1c`/`0x1e`/`0x1d`, `SCM_PERM_RW` `6`, `SCM_BRIDGE_ONE_VM` `1 << 9`, vmid 3 for HLOS, the enable retried only after a create fails, and a note that an `assign_mem` whose argument page is not itself a bridge answers `-2`. `scripts/get-adsp.sh` pulls the firmware out of a Xiaomi OTA | MIT for `src/`, `scripts/`, `tools/`, `docs/`; `port/` extends APSL-2.0 code (its `NOTICE.md`) |
| [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10) (OnePlus 10 Pro, SM8450) | `patches/xnu/0240-negroni-adsp-boot.patch`, `0242-negroni-adsp-glink.patch` and `scripts/audio/mkadsparea.py`: the carveout layout and the GLINK half on the same hypervisor generation | MIT |
| [qiumochen/UniXNU-zizhan](https://github.com/qiumochen/UniXNU-zizhan) (MIX Fold 2, SM8475) | `PongAudio.cpp`, `ShengAudioReach.c`, `QcomSmp2p.c`: the graph above the DSP on the same SoC, which this port already uses | BSD-2-Clause-Patent |

The [iOSOnAnd tracker](https://hackios.appaiproxy.com/api/devices) lists nine
other SM8475 devices (zizhan, pong, udon, RMX3551, diting, unicorn, thor,
liuqin, b4q) and records no audio result for any of them, so there is no
same-SoC proof to copy. Its `oneplus-10-pro` entry claims audio working, while
that project's own `docs/audio-plan.md` and `docs/REFERENCE_PORTS.md` say its
audio never played: treat the tracker row as a claim, not evidence. Whether
sheng's speaker plays is not stated in its README - what is proven there is
that the DSP starts, which is the step this port is missing (TODO: confirm the
rest of its chain).

## Traps

- **Reading `0x03000000` stops the SoC before USB.** The QDSP6SS block inside
  LPASS is unclocked until the TZ powers the island, and a mapped read of it
  hangs the phone on the POCO splash with no console, no ring and no USB. It is
  the same class as the TZ diag area and the touch's 16 MB hole: never map it to
  "check the block is alive". Ask the node, the clock votes and the SMP2P item
  instead.
- **A nonzero PAS status does not say why.** QHEE substitutes its own code for
  the TZ's, so `0x300047` is QHEE's auth-and-reset step and the TZ's reason is
  gone. Use the table above to know which step to instrument, and do not read a
  TZ meaning into the number.
- **The pre-PAS `PAS_SHUTDOWN` is not a requirement.** Android does not send it
  and neither does the working donor; a boot with it and a boot without it both
  answer `0x300047` (measured 2026-12-01). Drop it from the sequence instead of
  giving it a delay.
- **The LPASS IPCC receive-enable is written twice to the same register.** The
  driver stores `(3 << 16) | 2` and then `3 << 16`, so the second store replaces
  the first and the SMP2P bit never sticks; without the enable the ADSP's
  doorbells never reach the AP. `adspnoipcc=1` skips both stores, and
  `adspbare=1 adspnoipcc=1` is then exactly the sequence that authenticated on
  2026-11-27. Fix the two stores into one, and do not read a dead SMP2P item as
  a dead DSP until the enable is right.
- **A `kmem_alloc_contig` metadata buffer always lands above 4 GiB here.** A
  boot that needs a low metadata address has to place it by hand:
  `adspmetagap=1` parks the blob in a carveout padding hole below 4 GiB,
  uncached and unbridged, and the status stays `0x300044`. Where the metadata
  lives is not the gate, so do not spend another build on it.
- **`tz_a` and `tz_b` are the same code.** One 102-byte signature run at
  `0x3b8619` is the whole difference, so the boot slot cannot explain a PAS
  failure and a slot-a boot answering differently is not the image.

## Reading an image's status constants

The method that produced this file, so the next port repeats it in an hour
instead of a day:

1. In recovery, `dd if=/dev/block/by-name/tz_b` (and the same for `hyp_a`),
   then `adb pull` both. They are plain ELF64.
2. Disassemble each `PT_LOAD` executable segment as raw bytes:
   `aarch64-elf-objdump -D -b binary -m aarch64 --adjust-vma=<segment VA>`.
   Ghidra's arm64 decompiler on the ELF works too and is faster to read.
3. A status constant appears as `mov wN, #0xNN` followed by
   `movk wN, #0x30, lsl #16` (the value `0x003000NN`), or as its negated form
   `0xFFCFFFxx`. Collect them per image: the set is what proves which world owns
   a status.
4. The hypervisor names every PIL step in its strings, and its log call is
   `"%s [%lx]"` with the function name and the substituted status, so a string
   address is the entry point of the step that produced a code.

## What to try next

The AP-side variables are measured out, so the next boot is the one sequence
that already worked: `adspbare=1 adspnoipcc=1` - the 2026-11-27 path with the
IPCC receive-enable skipped (TODO: not yet run as one boot). If it
authenticates, that receive-enable is what broke the ladder afterwards, and
`adsprails`, `adspqmp` and `adspshutdown` add the other steps back one at a time
to prove it. If it still answers `0x300047`, the difference from 2026-11-27 is
the DSP's state at the time of the call - that boot pushed `adsp.mbn` over the
ring after the root was up - and the next question is what the AP does between
`bsd_init` and that moment, not another flag.
