# ADSP bring-up: PAS on this phone

The ADSP starts on this port: with the phone's own `adsp.mbn`, PAS1 answers
`rc=0`, the ADSP reports READY | HANDOVER, GLINK and APM are up, and the
AudioReach TDM graph plays through the AW88261 pair (`docs/MONDIAN_AUDIO.md`;
measured 2026-12-03, graph from the flashed slot 2026-12-12). Earlier sections
of this file record the refusals met before that and the PAS traps that still
apply. This file is the home for the PAS half: the PIL proxy that answers the
call, the shared-memory bridge ABI and its refusals, the rows that were
measured, the ADSP node and the PAS traps.

The secure world itself - the images, the hypervisor's trap rule, the status
families and the method for reading them - is in `docs/SECURE_WORLD.md`. The
carve-out addresses, the partitions, the SMP2P items and the IPCC map are in
`docs/DEVICE_MAP.md`. The work item is in `docs/MONDIAN_PORT.md`, the donors and
their licences in `docs/REFERENCE_PORTS.md`.

## The status the AP reads is not the TZ's

QHEE traps the AP's PAS SMC and re-issues every step to the TZ over its own
channel, so the value this call returns is QHEE's status and QHEE's value
replaces the TZ's own return. `0x300047` therefore does not say "the TZ refused
the image": it says QHEE's auth-and-reset step failed, and the TZ's reason for
it is discarded. Read every PAS status with that in mind before writing another
probe (`docs/SECURE_WORLD.md` has the general rule and the status families).

## QHEE's PIL proxy

The hypervisor carries the whole PAS path as strings and functions, which is
how to find it in a disassembly of `hyp_a`:

`PILSubsys_envAuthImage`, `PILSubsys_envAuthReset`,
`PILSubsys_verifyMetadata`, `PILSubsys_memAssign`,
`pil_init_image_api_ns`, `pil_auth_reset_api_ns`, `pil_set_mem_area_api_ns`,
`pil_set_state_api_ns`, `pil_lpass_mem_assign`, `pil_map_memory` (at
`0x3b5d0`), `PIL_parseMetadata`, `PIL_validateMemoryRange`,
`lpass_bring_up`, `lpass_tear_down`, and an `ADSP Table` that is QHEE's own
copy of the segment table. It re-issues each step to the TZ under its own
channel ids (`docs/SECURE_WORLD.md`), and reports which one failed:

| status | meaning on the PAS path |
| --- | --- |
| `0x300017` | the descriptor is at state 0: a second auth in the same boot, an auth before `init_image`, or an id with no descriptor |
| `0x300042`, `0x300043` | invalid or empty VM list in `pil_map_memory` |
| `0x300044` | `pil_map_memory`'s address-space map call failed; its callers in `pil_lpass_mem_assign` log "Map subsys region failed", "Map segment failed" and "Map DMA segment failed" |
| `0x300045` | the `0x200201` step failed (measured when `init_image` gets a corrupted metadata hash table) |
| `0x300046` | the `0x200202` step failed |
| `0x300047` | the `0x200205` step failed: auth and reset |
| `0x300048` | the `0x200206` step failed |
| `0x300049` | built by the hypervisor, not yet exercised; TODO its meaning |
| `0x30005c` | the TZ refused a bridge create: the AP asked for a VM it does not own |
| `0x300061` | QHEE's own bridge create failed inside `envAuthReset` |

Every code in that table is QHEE's; `docs/SECURE_WORLD.md` says how the owner
was established and which codes are the TZ's. The numbers are
`0x300044 + index`, so `0x300047` is "step 3", not "the hash is wrong": an
unsupported PAS id (PAS2, measured) answers `0x300047` as well, which is the
strongest single argument that the code is a step name and not a verdict. Two consequences decide every
experiment. **The map runs before the TZ call**, so `0x300044` means the AP's
PAS never reached the TZ at all - it is not a partial fix and not a weaker
refusal. And **a code is a step name, not a verdict**: `0x300045` names the
image step that failed, not "the hash is wrong", which is why a corrupted hash
and a corrupted segment have to be compared by which step they land on.

The transport codes an older build reported are these values negated, because
its SMC wrapper returned the raw negative `x0`: `0xffcfffb9` is `-0x300047` and
`0xffcfffb8` is `-0x300048` (what `shutdown` answers after a failed auth).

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
| none | slot b active (the iOS slot) instead of slot a | `0x300047` |
| none | slot a instead of slot b (the two TZ images are identical: `docs/SECURE_WORLD.md`) | `0x300044` |

In every one of those boots the inbound SMP2P item 443 read `0xffffffff`
(missing): the ADSP never checked in, so no row is a "late" firmware.

Read the table as two groups. Every row that answers `0x300047` is QHEE's
auth-and-reset step, and it answers that whatever the AP changes: the image,
the rails, the AOP vote, the call convention, the shutdown, the bridge feature,
the vmid it is allowed to name and the active slot whose DEVCFG the bootloader
loads. The rows that answer `0x300044` are QHEE's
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
| `memory-region` | `adsp_region@9fd00000` (base and size in `docs/DEVICE_MAP.md`) |
| `qcom,smem-states` | `smp2p-adsp/master-kernel` |
| interrupts | `wdog`, `fatal`, `handover`, `ready`, `stop-ack`, `shutdown-ack` |

Absences carry as much: there is **no `qcom,rmb`** (no RMB boot handshake),
**no `firmware-name`**, and **no `qcom,signal-aop`**. The last one is not the
gate: the vendor driver gets the QMP mailbox from `qcom,qmp` (present), names
the subsystem `adsp` and sends `{class: image, res: load_state, name: adsp,
val: on}` before the auth, and its probe fails if that mailbox is missing. The
port sent it too and it did not move. A port that copies an SM8550 sequence
adds a step this board does not have - harmless, but it explains nothing. The SMP2P item pair, the remote pid and the IPCC client are in
`docs/DEVICE_MAP.md`.

Nothing here is readable from the AP: `0x03000000` is the LPASS island, and it
is unclocked until the TZ powers it, so a mapped read of it stops the SoC before
USB (`NOTES.md`). The SMP2P item and the auth status are the only witnesses.

The phone's own `/lib/modules/qcom_q6v5_pas.ko` confirms the absences: it lists
`qcom,cape-adsp-pas` and carries no adsp-dtb firmware name and no rmb symbol,
and the modem FAT carries no `adsp_dtb.*` (its firmware set is in
`docs/DEVICE_MAP.md`). **The ADSP-DTB step that exists on SM8550 does not exist
here**, so a donor sequence that authenticates an `adsp_dtb` under its own PAS
id first must be read with that step removed.

## The same SoC authenticates elsewhere

Two donors authenticate PAS1 on hardware this port should match, and neither
uses the bridge this port tried: `qiumochen/UniXNU-zizhan`, on **this same
SM8475**, does it from an IOKit worker (`drivers/PongPower/PongAdsp.cpp`), and
`FoXLinne/UniXNU_marble`, on an SM7475 Gunyah board, does it with no SHM bridge
and no pre-PAS shutdown and its own record shows system audio playing. So the
AP-side variables are not exhausted by argument alone, so the two ordering
differences were implemented and measured (patch `0528`, boot with
`adspxo=1 adspglinkearly=1`, 2026-12-01):

1. **GLINK before the auth - measured, does not move it.** `adspglinkearly=1`
   starts GLINK between the segment copies and `auth_and_reset` and logs
   `glink started before auth_and_reset`; `auth_and_reset` still answers
   `0x300047` (`transport = -3145799`).
2. **`xo.lvl` in the rail vote - measured, does not move it.** `adspxo=1`
   (the default) adds `xo.lvl` at index 3 to the six-rail batch; the log shows
   the vote and the status is unchanged. `adspxo=0` leaves it out, so the two
   are bisected over boots without a rebuild.
3. **The RPMh command shape is untested**, but the batch form is not the
   blocker on this path: `init_image` and `mem_setup` both answer transport 0
   through it, so the rail commands do reach the RSC.

Zizhan's own `start()`, read line by line on 2026-12-01, is this port's
sequence almost exactly: `PAS_SHUTDOWN` when the inbound SMP2P item is nonzero,
the outbound SMP2P item and doorbell, the QMP `load_state`, the `lcx`/`lmx`
vote, `init_image` with a page-aligned physically-contiguous metadata buffer
that is cleaned to the point of coherency, `mem_setup` for a relocatable image,
the segment copies, `auth_and_reset` with arginfo 1 and `(pas, 0, 0)`, and
GLINK only afterwards. The call shape, the bridge being absent, the metadata
placement and the ordering are therefore all already matched, which leaves the
platform's own firmware - the ABL, the DEVCFG table and the TZ build of this
phone - as the difference between the two SM8475 boards. That conclusion was
superseded on 2026-12-03: with the phone's own `adsp.mbn` on the default path
PAS1 authenticates (`rc=0`) and GLINK/APM come up (`docs/MONDIAN_AUDIO.md`).

One difference is **not** worth a build: marble's SCM wrapper resumes
`QCOM_SCM_INTERRUPTED` with the session in `x6` and retries `V2_EBUSY`, and so
does `mondrian_scm_call` (`0419`); it also returns x1 as the result, as this
port does.

## Donors

What each one proves for the PAS path; the files worth reading and the licence
of each are in `docs/REFERENCE_PORTS.md`.

| project | what it proves for PAS |
| --- | --- |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) (SM8550) | a DSP of this generation starts on this hypervisor generation with the sequence this port already runs, and **without** an SHM bridge - the sequence to compare against, step by step |
| [mariqnetr/hakios-shennong](https://github.com/mariqnetr/hakios-shennong) (SM8650) | the bridge ABI written out in C, including a note that an `assign_mem` whose argument page is not itself a bridge answers `-2`, and the `adsp_dtb`-before-`adsp` order that this phone does not need |
| [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10) (SM8450) | the carveout layout and the GLINK half of the same bring-up on the same hypervisor generation; its own audio never played |
| [qiumochen/UniXNU-zizhan](https://github.com/qiumochen/UniXNU-zizhan) (SM8475) | the graph above the DSP on the same SoC, which this port already uses |

No SM8475 port reports working audio; the survey behind that sentence is in
`docs/REFERENCE_PORTS.md`.

## Traps

- **A nonzero PAS status does not say why.** QHEE substitutes its own code for
  the TZ's, so `0x300047` is QHEE's auth-and-reset step and the TZ's reason is
  gone. Use the table above to know which step to instrument, and do not read a
  TZ meaning into the number (`docs/SECURE_WORLD.md`).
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

## What to try next

The AP-side variables are measured out. **The one open sequence was run on
2026-12-03**: `adspbare=1 adspnoipcc=1` (the 2026-11-27 path with the IPCC
receive-enable skipped, as one boot) still answers

    pas auth_and_reset arg0=0x1 arg1=0x0 arg2=0x0 info=0x1
    pas auth_and_reset -> rc=0 transport=-3145799 result=0
    after auth: inbound item 443 missing/0xffffffff

so the receive-enable was not what broke the ladder. **That conclusion is now
superseded (measured 2026-12-03):** with the image joined from the phone's own
`modem_b` FAT and the worker on its default path - no `adspbare`, no
`adspnoipcc` - the same unit answers `pas auth_and_reset -> rc=0 transport=0`,
GLINK comes up (`up=1 rx=373 tx=267 spf=2 status=1`), the APM answers its
graph opcodes with `status=0`, and `/dev/mondrian-audio` is created. The DSP is
not closed on this firmware; the refusals above were all measured with those
two flags set, so they are the first thing to re-test one at a time.

Two controls that the research of 2026-12-03 leaves, in order of value:

- **The boot path is already excluded.** Every failing boot since 2026-11-30
  comes from the flashed `boot_b` (`fastboot reboot`), not from
  `fastboot boot`, and it refuses the same way. The 2026-11-27 success ran the
  worker after SpringBoard was up (`docs/MONDIAN_PORT.md`); `adspdelay` only
  moves the worker inside `bsd_init`, so reproducing that ordering is the one
  path that has not been repeated.
- **The platform control needs Android.** Booting the stock `boot_a` and
  reading `dmesg | grep 3000000.remoteproc` (or
  `/sys/class/remoteproc/*/state`) would say whether this unit's TZ still
  authenticates PAS1 at all. It also hands Android a `userdata` that is an HFS
  volume, and a first boot may format it: only run it with the iOS root backed
  up.

The CPU-clocked frame that remains does **not** take the USB gadget down: that
was `0480`'s PHY guard (`NOTES.md`), and with `0536` the gadget stays
enumerated with `adspsoft=1` (measured 2026-12-03).
