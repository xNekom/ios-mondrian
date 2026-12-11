# The device map

What this phone declares about itself, read from
`/sys/firmware/devicetree/base` in recovery and from the partitions. It is the
reference every porting step needs - memory islands, block devices, the
inter-processor mailboxes - so a number is looked up here instead of re-derived
or guessed.

Every row says how to read it again. These are the live tree's values: a vendor
dtsi is a close relative, not the same file, and the phone is the authority -
the touch's pin block is the example that already cost a reset (`NOTES.md`). A
size that was not measured says **TODO**; fill it from the row's own command
rather than estimating.

Cells in an FDT are big-endian. `od -An -tx4` byte-swaps them on this host and
has produced "measured" addresses that were nonsense; use `xxd -p` or
`hexdump -C` and read the groups of four in order.

## Reserved memory

`/reserved-memory` carries 38 nodes (`NOTES.md` counts them). The ones this
session measured; the node itself declares `#address-cells = <2>` and
`#size-cells = <2>`, so `reg` is eight cells - check those two properties
before decoding a row whose command output looks short:

| node | base + size | read again |
| --- | --- | --- |
| `adsp_region@9fd00000` | `0x9fd00000` + `0x3100000` | `xxd -p /sys/firmware/devicetree/base/reserved-memory/adsp_region@9fd00000/reg` |
| `adsp_heap_region` | size TODO | same path with the node's own name |
| `sdsp_region` | TODO | same |
| `smem_region@80900000` | base `0x80900000`, size TODO | same |
| `aop_image_region@80800000` | base `0x80800000`, size TODO | same |
| `aop_cmd_db_region@80860000` | base `0x80860000`, size TODO | same |
| `aop_config_region@80880000` | base `0x80880000`, size TODO | same |
| `mpss_region@8bc00000` | `0x8bc00000` + `0x13200000` | same |
| `cdsp_region@89900000` | base `0x89900000`, size TODO | same |
| `slpi_region@88000000` | base `0x88000000`, size TODO | same |
| `ipa_fw_region@8b900000` | base `0x8b900000`, size TODO | same |
| `gpu_microcode_region@8b91a000` | base `0x8b91a000`, size TODO | same |
| `camera_region@9f500000` | base `0x9f500000`, size TODO | same |
| `cvp_region@9ee00000` | base `0x9ee00000`, size TODO | same |
| `cpucp_fw_region@80b00000` | base `0x80b00000`, size TODO | same |
| `qseecom_region` | base and size TODO | same |
| `qseecom_ta_region` | base and size TODO | same |
| `global_sync_region@a6f00000` | base `0xa6f00000`, size TODO | same |
| `ramoops@a7000000` | base `0xa7000000`, size TODO | same |
| `linux,cma` | base and size TODO | read its `size` (and `alloc-ranges` where present), not a `reg` |

Every entry whose base is listed sits in the low bank the tree also calls
`/memory` (`0x80000000+0x6a000000`), below the kernel window at `0x840000000`,
so XNU never hands any of it out; the rows with a TODO base are expected to sit
there too, but that is unverified. The secure-world islands and the splash are
listed in `docs/SECURE_WORLD.md` and `NOTES.md` because they need their own
rule.

To enumerate what this table does not have yet:
`ls /sys/firmware/devicetree/base/reserved-memory/` and read each node's `reg`
and `compatible`.

## The partitions that resolve

The by-name links are the stable interface; the `sde` numbers are what the
kernel's block layer calls them, and they are what a dump or a `dd` names.

| name | block device | size | what it is |
| --- | --- | --- | --- |
| `tz_a` | `sde5` | TODO | QTEE, slot a |
| `tz_b` | `sde34` | 4 MiB | QTEE, slot b |
| `hyp_a` | `sde6` | 8 MiB | QHEE, slot a |
| `hyp_b` | `sde35` | TODO | QHEE, slot b |
| `tzsc` | `sde72` | 128 KiB | TZ scratch, not code |
| `abl_a` | `sde11` | TODO | the bootloader |
| `abl_b` | `sde40` | TODO | the bootloader, slot b |
| `devcfg_a` | `sde15` | TODO | the DEVCFG table that slot a's PAS authentication reads |
| `devcfg_b` | `sde44` | TODO | the same for slot b |
| `keymaster_a` | `sde13` | TODO | the keymaster image, slot a |
| `keymaster_b` | `sde42` | TODO | the same for slot b |

Read a row again with `ls -l /dev/block/by-name/` (name to `sde`),
`blockdev --getsize64 /dev/block/by-name/<name>` (the size the kernel sees) and
the dump procedure in `docs/SECURE_WORLD.md`. **Every partition in this table is
on the never-written list in `AGENTS.md`**: read them, never write them, and
never mount one.

The names, the `sde` numbering and the A/B pairing are the device's own; a
`by-name` link that does not appear here is one this session did not resolve.

## The boot slots and how the phone picks one (measured 2026-12-11)

The boot images live on **LUN 4** (`sde`), the dynamic partitions and the data
partitions on **LUN 0** (`sda`). Read again with `ls -l /dev/block/by-name/`
and `grep ' sda' /proc/partitions` in the recovery.

| name | block device | size | what it is |
| --- | --- | --- | --- |
| `boot_a` | `sde14` | 192 MiB | the **iOS shim** (`ufsroot=darwin`, slot a) |
| `boot_b` | `sde43` | 192 MiB | the LineageOS 24 kernel (slot b) |
| `vendor_boot_a` | `sde25` | 96 MiB | the shim's vendor ramdisk |
| `vendor_boot_b` | `sde54` | 96 MiB | LOS's GKI modules and vendor ramdisk |
| `dtbo_a` / `dtbo_b` | `sde18` / `sde47` | 24 MiB | the per-slot device tree overlays |
| `vbmeta_a` / `vbmeta_b` | `sde17` / `sde46` | 128 KiB | the per-slot AVB descriptors |
| `recovery_a` / `recovery_b` | `sde28` / `sde56` | 100 MiB | the recovery ramdisks (OrangeFox in b) |
| `vbmeta_system_a` / `_b` | `sda29` / `sda30` | 128 KiB | the dynamic-partition descriptors, **on LUN 0** |
| `super` | `sda28` | 8.5 GiB | the logical partitions; metadata slot 2 holds both `_a` and `_b` |
| `userdata` | `sda37` | 159.6 GiB | Android's data (f2fs) |
| `darwin` | `sda38` | 64 GiB | the iOS root (HFS+) |
| `misc` | `sda11` | 4 MiB | the bootloader control block |

**Nothing has to be rewritten to switch systems.** The ABL boots
`boot_<active>` with `vendor_boot_<active>`, `dtbo_<active>` and
`vbmeta_<active>`, and the active slot is the only switch:

    fastboot --set-active=a    # iOS: boot_a holds the shim, which mounts darwin
    fastboot --set-active=b    # Android: boot_b holds the LOS kernel

Two rules follow from the same table. A boot control block of `boot-recovery`
in `misc` (written by a recovery, or by the ABL itself after a failed boot,
which reports it as `BootReason:1`) sends the next boot to
`recovery_<active>`; and `fastboot boot IMAGE` is ignored by this ABL — it
resets into the active slot, so a RAM boot of a new image never happens and a
command-line change only takes effect after `fastboot flash boot_<slot>`.

## SMP2P items

Each `qcom,smp2p-*` node names two SMEM items and the remote processor that owns
the other end. The first `qcom,smem` cell is the entry the remote writes and the
second is ours on the ADSP node (`slave-kernel`, then `master-kernel`); TODO:
confirm that order on the other three.

| node | `qcom,smem` | items | `qcom,remote-pid` | IPCC client |
| --- | --- | --- | --- | --- |
| `qcom,smp2p-adsp` | `<0x1bb 0x1ad>` | 443 / 429 | 2 | 3 |
| `qcom,smp2p-cdsp` | `<0x1b0 0x1ae>` | 432 / 430 | 5 | TODO |
| `qcom,smp2p-dsps` | `<0x1ae 0x1e1>` | 430 / 481 | 3 | TODO |
| `qcom,smp2p-modem` | `<0x1ac 0x1b3>` | 428 / 435 | 1 | TODO |

Read one again with `xxd -p <node>/qcom,smem`, `xxd -p <node>/qcom,remote-pid`
and `xxd -p <node>/interrupts`; find the nodes with
`find /sys/firmware/devicetree/base -name 'qcom,smp2p-*'`. A bit in the entry
the remote writes is the cheapest witness that a processor is alive - the ADSP's
came back `0xffffffff` (no entry) in every iOS boot that failed PAS.

## The IPCC map

An IPCC interrupt is named by `(client << 16) | signal`, and the tree's
`interrupts` property names the client and signal the node listens on. The
kernel driver uses the same encoding for the ADSP (`(3 << 16) | 2`), which is
how these were decoded:

| node | value | decoded |
| --- | --- | --- |
| `ipcc_0` | GIC 261 | the IPCC block's own interrupt, not a client signal |
| `aoss-qmp` | 0 | client 0, signal 0 |
| `smp2p_2` | 196610 | client 3, signal 2: the ADSP's SMP2P |
| `glink-native-adsp` | 196608 | client 3, signal 0: the ADSP's GLINK |
| `qcom,qmp-tme` | 1507328 | client 23, signal 0 |
| `qsee_ipc_irq_spss` | 1048577 | client 16, signal 1 |
| `qcom-scm` | GICv3 962 | the SCM interrupt, not an IPCC client signal |

Read one again with `xxd -p /sys/firmware/devicetree/base/soc/<node>/interrupts`
and decode the value, or `cat .../interrupt-names` where the node has it. The
ADSP driver writes the LPASS IPCC block at `0x0ed18000` (send at `0x0c`,
receive-enable at `0x14`) and selects the ADSP with `(3 << 16) | 2`; that base
is the driver's, and TODO: read the `ipcc` node's `reg` to confirm it.

## The modem FAT

`modem_b` carries the firmware in a FAT16 volume with an `image/` directory;
`modem_a` holds the older build this port also authenticated
(`docs/MONDIAN_AUDIO.md`). The set read from `modem_b`:

| file | what it is |
| --- | --- |
| `adsp.mdt` + `adsp.b00` … `adsp.bNN` | the ADSP's signed image and its segments; `tools/adsp-image.py` joins them |
| `adspr.jsn`, `adspua.jsn` | the ADSP's resource and unsigned-PD descriptions |
| `slpi.mdt` + `slpi.bNN` | the SLPI (sensor low-power island) image |
| no `adsp_dtb.*` | this phone has no ADSP device-tree blob, unlike SM8550 (`docs/ADSP_BRINGUP.md`) |

Read it again by dumping the partition as `docs/SECURE_WORLD.md` describes and
listing the volume on the host: `mdir -i modem_b.img ::/image`. Extract with
`mcopy`. The `modem` FAT was written during the 2026-12-01 experiments and is
no longer stock; `NOTES.md` records that and what restoring it needs.
