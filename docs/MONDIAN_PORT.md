# Porting ios-sweet to the POCO F5 Pro (mondrian)

`sweet` is a Redmi Note 10 Pro: Snapdragon 732G (SM7150), ARMv8.2, 16 KiB
pages, an LCD in DSC video mode, a Goodix touch on I²C and a PM6150.
`mondrian` is a POCO F5 Pro (the global Redmi K60): Snapdragon 8+ Gen 1
(SM8475), ARMv9.0, an AMOLED on DSI D-PHY, a Goodix touch on SPI and a
PM8008.

Same idea (stock iOS 16 userland on a patched XNU), different silicon. This
document is the work list: what is in place, what each remaining subsystem
needs, and where the numbers come from. The boot history and the traps are in
`NOTES.md`.

## The hardware delta

| | sweet (SM7150) | mondrian (SM8475) |
| --- | --- | --- |
| CPU | 2x Cortex-A76 + 6x Cortex-A55, ARMv8.2 | 1x Cortex-X2 + 3x Cortex-A710 + 4x Cortex-A510, ARMv9.0 |
| Page size | 16 KiB (`__ARM_16K_PG__`) | 16 KiB: `TGran16=1` measured, iOS userland needs it |
| Page tables | L2 block = 32 MB | L2 block = 2 MB (`ARM_4K_TT_L2_SIZE`) |
| Pointer auth | none | none (compile plain arm64, like sweet) |
| GICD | 0x17a00000 | **0x17100000** |
| GICR | 0x17a60000, 2 RDs, stride 0x20000 | **0x17180000, 8 RDs, stride 0x40000** |
| Timer INTID | 19 (Qualcomm PPI numbering) | **27 (GIC INTID; DT PPI 11)** |
| UFS host | ufshc@1d84000, UFSHCI 2.1 | ufshc@1d84000, **UFS 3.1** |
| Touch | Goodix GT9896 on I²C (GENI SE) | **Goodix on QUPv3 SPI** (`xiaomi,m11a-spi`, SE4 @ 0x990000) |
| Buttons | PM6150 PON / SPMI | **PM8008** (PMR735A + PM8350B); volume up on PM8350 GPIO6 |
| Display | 1080x2400 LCD, DSC video mode, splash at 0x9c000000 | **1440x3200 AMOLED, DSI D-PHY, command mode** (one `CTL_START` a frame); splash at 0xb8000000 |
| Memory | 0x80000000+2 GiB, 0x100000000+0xfcc00000 | `0x80000000+0x6a000000`, `0xf4600000+0xba00000` |
| PMIC rails | PM6150 LDO11 (touch), fuel gauge | PM8350B/PMR735A/PMK8350 rails (the board table's `keys='pm8008'` layout), VADC fuel gauge (`0304`) |

## What is already in this fork

| Piece | State |
| --- | --- |
| `tools/boards.py` | board table (MMIO, memory, CPU topology, page size, boot args) for both boards |
| `tools/mkadt.py --board` | builds the Apple Device Tree for either board, refuses values still marked provisional |
| `tools/mkpayload.py --board` | packs kernel + ADT + boot arguments with the board's payload magic and L2 block size |
| `shim/board.h`, `shim/build.sh BOARD=` | the shim for either board; `fdt.c` parses the live device tree so the table can be filled from the device |
| `xnu/patches-mondrian/0001`–`0002` | the XNU machine config for SM8475 and `config/MASTER.arm64.mondrian` |
| `xnu/patches-mondrian/0003`–`0055` | the generic half of the sweet series, ported (RAM disk root, AMFI, HFS+, BearSSL, console, crash log, HID, SMP, iPhone identity) |
| `xnu/patches-mondrian/0056`–`0062` | page-size work (commpage, zone map VA, bootstrap VA, no physical timer, framebuffer alias) and the first UFS root device (`0059`); `0058` is gone with the 4 KiB software page size |
| `xnu/patches-mondrian/0063`–`0082`, `0086` | the boot diagnostics and the UFS 3.1 root device |
| `xnu/patches-mondrian/0083`–`0085`, `0087`–`0088` | panel memory reservation, framebuffer presentation, GIC remap after the VM, VFS_ROOT errno |
| `xnu/patches-mondrian/0089`–`0615` | the hardware bring-up and the drivers: the UFS root and its wake, display/DPU and the panel console, touch, buttons/battery/thermal, the USB gadget and its ring commands, the GPU (GMU, CP, 2D, GLES) with the `MondrianGPU` user client, audio (ADSP, TDM, AW88261), haptics, Bluetooth, and the ath11k Wi-Fi integration (`0615`). The per-range table is `xnu/patches-mondrian/README.md` |
| `tools/wifi/` | the ath11k module: pinned Linux v7.0.14 ath11k/mac80211/cfg80211/MHI/QMI, the `lx_*` shim and native glue, and the archive the kernel links whole (`-force_load`) |
| `tools/apply-series.py`, `tools/check-patches.sh` | apply a series to a fresh xnu tree in seconds and report what does not apply |
| `tools/port-series.py` | ports a patch of the sweet series, renaming the board identifiers, and lists the hardware patches it skips |

`0085` (the framebuffer presentation driver) is in this series. `MondrianFramebuffer`
presents userland IOSurface swaps and kicks the command-mode interface, so the
lock screen and the home screen render on-device. UI probe `0106` injects a
diagnostic dylib into the processes selected by `mondrian_ui_hook` (`0112`; bit 8/0x100 is MobileSlideShow, `0378`);
dyld needs the `AMFI` answer to `__mac_syscall` 0x5a (`0108`) or drops `DYLD_INSERT_LIBRARIES`. **A stale copy in
`/private/var/vm` is what kept the glass black; check which copy the ring says a
process loaded (`docs/MONDIAN_GPU.md`).** Build with the script named there.
`/product` needs `research/ipsw-x/d22ap.adt`; `disp0` `canvas-width`/
`canvas-height` must be 4-byte data (`u32` ADT, `OSData` driver), because
`getEDTProperty` reads them with `getBytes:range:` and an OSNumber or
OSString aborts backboardd. `0110`/`0111` expose and correct the virtual timer
mask; `0173` arms `CNTV_TVAL` before clearing IMASK for the clean shim.

### Exporting the full console ring

The raw area is a 4 KiB header plus a 4 MiB ring at the end of `userdata`.
Root ADB in recovery reads its final 1,025 blocks; `fastboot fetch` is absent.

**Boot the recovery first (measured 2026-12-03).** The OrangeFox image for
this phone is a kernel-less ramdisk (`ANDROID!`, header v4, `kernel_size = 0`,
ramdisk 37 MiB), so the bootloader cannot boot it alone: `fastboot boot`
refuses it with `Bad Buffer Size` and `fastboot reboot recovery` with the shim
in `boot_b` boots iOS instead. The recipe that works:

```sh
# 1. the kernel comes from an Android boot image in boot_b
fastboot flash boot_b "boot.img"                 # the stock one (192 MiB)
fastboot flash recovery_b OrangeFox-mondrian.img  # the 100 MiB kernel-less image
fastboot reboot recovery                          # OrangeFox, with adb
# 2. read the ring from the recovery (below), then put the port back
fastboot flash boot_b shim/out/shim-boot.img
```

`adb reboot bootloader` from the recovery returns to fastboot for the restore.
The same image also works in `boot_b` combined with the stock kernel
(`repack: stock kernel + OrangeFox ramdisk, 82 MiB`), but the phone answers
fastboot instead, so the recovery-partition route above is the one to use.

**Asking for the recovery from the port (0533).** `mondrian_reboot_to_recovery()`
writes the BCB `boot-recovery`, sets reason 1 and resets; a Power + volume-up
chord held for two seconds calls it, and so does the ring's `recovery` command.
That BCB now lands: the bootloader boots `boot_b` with
`androidboot.force_normal_boot=0`, the shim reads that key from
`/chosen/bootargs` (`recovery_forced()`) and chainloads OrangeFox directly,
without the menu (measured 2026-12-03). `fastboot reboot recovery` is the same
path and the quickest way in from a host. `recovery_b` stays untouched and the
port keeps `boot_b`.

**The chainload from the shim (measured 2026-12-03, branch
`feat/recovery-chainload`).** The shim carries a recovery Image (LZ4) and the
recovery's own cpio in its payload (`mkpayload.py --recovery`, the `RECIMG02`
descriptor); `loader_boot_recovery()` unpacks both below the payload, publishes
`linux,initrd-start/end` in the live `/chosen`, fixes `bootargs` and jumps to
the Image. Volume-up at power-on, the shim menu, or the bootloader's
`force_normal_boot=0` take this path; without any of them the payload boots iOS
as usual. OrangeFox comes up this way with the port still in
`boot_b` and `recovery_b` untouched, and it reports the battery level once
`androidboot.hardware=qcom` reaches init: that key selects
`/vendor/etc/init/hw/init.qcom.rc`, without which no vendor service starts (no
charger, no module load, no USB). The touch screen and the USB gadget are still
missing; `androidboot.usbcontroller=a600000.dwc3` is the key adbd waits for.

**The shim shows a boot menu on every start (measured 2026-12-03).** Two cards,
iOS and Recovery, with a five second countdown that starts iOS if nobody
touches a key, so the normal boot is unchanged. Volume-up at power-on
preselects the recovery, volume moves and power confirms; a payload built
without a recovery prints its refusal and falls through to iOS, so the menu
cannot strand the phone. `shim/menu.c` draws it (logos are one-bit silhouettes
generated by `tools/gen-menu-logos.py`), `shim/shim.c` runs it before
`loader_boot()`. The Recovery card reuses the Android glyph on purpose: the
recovery it boots is OrangeFox, an Android image, so the mark is accurate;
a dedicated recovery icon is cosmetic and stays open (it changes no boot path,
and the card's label and note already name the target).

`androidboot.*` normally travels in the bootconfig section ABL appends to the
end of its initrd, and Linux only looks for it there: appending the recovery
cpio after it leaves the trailer in the middle and every key is dropped
(measured 2026-12-03). The loader cuts the trailer out, forces
`force_normal_boot=0`, puts it back last over a recomputed checksum, and appends
the two keys the recovery cannot live without (`hardware`, `usbcontroller`) to
the kernel command line in place of tokens that only matter to a normal boot.
`hardware=qcom` is what makes init include `/vendor/etc/init/hw/init.qcom.rc`:
without it there is no battery reading, `usbcontroller=a600000.dwc3` is what
brings adbd up, and with both the chainloaded recovery behaves like the one the
documented recipe boots.

Two measurements around it. **Holding volume-up at power-on with the stock
`boot.img` in `boot_b` boots OrangeFox directly and quickly** - that is ABL
reading the key, not this path, and it is the cheap escape (`fastboot flash
boot_b boot.img` + the key). **The touch screen does not work in OrangeFox in
either route** (measured 2026-12-03, same `goodix_cfg_group_m11a.bin` `-2` and
the same `goodix_core: disagrees about version of symbol
register_xiaomi_touch_client`), so it is an OrangeFox/vendor-module problem:
`firmware_class.path` is empty in recovery, and the vendor partition's
`goodix_core.ko` (the ROM the phone still carries) does not match the kernel in
the `boot.img` we flash. Not a defect of the chainload.

The vendor ramdisk that the recovery kernel needs (UFS, display and panel
modules) is neither carried nor read from UFS: ABL has already loaded it and
points `/chosen` at it, so the loader copies that range in front of the
recovery cpio - the initrd ABL composes for a real recovery boot. That keeps
the payload at the size that boots iOS (kernel + recovery cpio, 78.9 MB).

ABL composes **three** ramdisks, in this order: `vendor_boot`'s, the boot
image's own 2.6 MB GKI first-stage init (`/init`, `first_stage_ramdisk/`, no
modules) and the recovery's. The shim gets only the first from `/chosen`,
because its own image declares no ramdisk, and a recovery booted without the
first-stage init comes up with no touch and no battery reading (measured
2026-12-03) while the UI looks fine. So the payload carries the stock boot
ramdisk in front of OrangeFox's cpio and the loader prepends ABL's vendor
ramdisk to that, which is ABL's order. Carrying the vendor ramdisk too reached
102 MB and did not boot, but the cause was the UFS call below, not the size; a
payload that boots iOS is the only one this path may be built from.

**Never call the UFS helpers outside the full build (measured 2026-12-03).**
`board_ufs()` seeds `ufs_base` from the live tree's `qcom,ufshc` node, and that
parse is wrong: the node sits on a 1/1 bus while `fdt_node_regs()` reads the
root's 2/2, so the base becomes one 64-bit value holding the address cell in its
high half and the size in its low half (`0x01b8400000003000`, which the screen
prints as `UFS at=00003000`). The first `ufs_read()` then sends a SCSI command
there and dies in `scsi()` with `ESR 0x96000040` (address size fault, `DFSC 0`,
MMU on with a 36-bit VA) at `FAR 0x01b8400000003058`. A `ufs_base == 0` guard
does not catch it, because the value is not zero. The same misparse is the
milestone-5 fault of the full `test_ufs()`; read the parent's `#address-cells`
and `#size-cells` before trusting any `reg` that is not the root's.

**The recovery partition's own kernel is never used (measured 2026-12-03).**
`fastboot reboot recovery` boots `boot_b`'s kernel with `recovery_b`'s ramdisk:
a self-contained image in `recovery_b` (stock kernel + OrangeFox ramdisk, 82 MiB,
signature zeroed) returns to fastboot, and so does the shim itself in that
partition, so the bootloader reads no kernel from `recovery_b` at all. Both
slots now hold the pair the recipe needs (`boot_b` shim, `recovery_b` the
kernel-less OrangeFox); a recovery from the port needs an Android kernel in
`boot_b`, a chainload from the shim, or the port moved off `boot_b`.

Before reading, verify `userdata` is absent from `/proc/mounts` so recovery
cannot write or repair it:

```sh
bytes=$(adb shell blockdev --getsize64 /dev/block/by-name/userdata | tr -d '\r')
skip=$((bytes / 4096 - 1025))
adb shell "dd if=/dev/block/by-name/userdata of=/tmp/mondrian-log.raw bs=4096 skip=$skip count=1025"
adb pull /tmp/mondrian-log.raw mondrian-log.raw
tools/decode-mondrian-log.py mondrian-log.raw > mondrian-console.log
```

## Safety: what can and cannot brick the phone

The boot chain is Qualcomm firmware below the Android images:
`xbl` → `xbl_config` → `abl` → `tz`/`hyp`/`uefisecapp`/modem. An image in that
chain cannot be repaired by the OS or by fastboot — on this device the only
way back is EDL with an authorized Xiaomi account — so it stays out of bounds
permanently. Everything this port writes lives above it, where the stock
fastboot ROM can restore any image.

### Partition policy

Written — the allow-list; everything else is off:

| Partition | Role | Extra rule |
| --- | --- | --- |
| `boot_a` | the shim slot (iOS) | the routine target since the dual boot; `fastboot --set-active=a` boots it |
| `boot_b` | Android's kernel (the OTA `boot.img`) | never write the shim here: it deletes the only Android kernel; the extracted OTA image is the copy |
| `vendor_boot` | the shim reads its live device tree from it | dump verified by SHA256 first |
| `misc` | the A/B boot-control block; nothing here switches slots | wrong content only selects the wrong slot; `fastboot --set-active` fixes it without flashing |
| `recovery_b` | the kernel-less OrangeFox ramdisk | booted with `boot_b`'s kernel when a recovery is needed (`docs/MONDIAN_PORT.md`, "Exporting the full console ring") |
| `darwin` | the iOS root (65,536 MiB) | written by `tools/flash-root.sh`, which asks first; the touch blob lives in its tail |
| `userdata` | Android's data (f2fs, 159.6 GiB) | erasing it is acceptable on this test unit and recoverable; it is no longer the iOS root |
| `init_boot` | absent on this device | the same safeguards whenever a write is needed |

The dual boot was adopted on 2026-12-10: `userdata` was shrunk from 228,969 MiB
to 163,433 MiB and a `darwin` partition of 65,536 MiB was added at the end of
LUN 0 (GPT entry 37; the backup GPT rewritten at LBA 61,731,835). iOS is
`darwin` plus the shim in `boot_a`; Android keeps `boot_b`, `super`'s `_b`
partitions and its own `userdata`. `--set-active=a` boots iOS and
`--set-active=b` boots Android; the details are in "Dual boot" below.

Repeated volatile `fastboot boot` runs — including failures and panics — touch
no partition, and `fastboot --set-active` only marks state.

Never written — an irreversible brick: `xbl`, `xbl_config`, `abl`, `tz`,
`hyp`, `uefi*`/`uefisecapp`, `modem*`, `persist`, and every other low-level
image the stock ROM ships. Also read-only because nothing needs them and a bad
copy can break verified boot or device-tree delivery: `vbmeta`, `dtbo`.

### A definitive write, in graded steps

1. **Volatile proof first.** `fastboot boot` the same image. A bad image
   leaves the phone in fastboot and nothing worse.
2. **Name the target.** `fastboot getvar current-slot`; the write pins to that
   `boot_<slot>`, so `boot_a` is never hit by accident.
3. **Verified originals.** For `boot_<slot>` and `vendor_boot`, dump the
   target, pull it to `backup/`, record it in `SHA256SUMS` and check the sum
   before writing. `userdata` is exempt on this test unit: it is erased and
   rewritten freely, and a reachable fastboot is the recovery path.
4. **Write, read back, reboot, confirm the slot** the next boot came from.
5. **Keep the disaster baseline.** The complete stock fastboot ROM of this
   exact model restores every allow-list partition; keep it on disk when
   convenient. The hard requirement is that fastboot stays reachable.

Two rules cover the other failure mode, writing to the wrong place:

- **The shim takes its addresses from the device tree the bootloader
  passed**: the framebuffer from the splash region, the UFS host from the
  `qcom,ufshc` node. The board table carries a documented fallback, never a
  guess.
- **No image is built from guessed numbers.** `tools/boards.py` marks
  unmeasured fields (`Board.provisional`) and `mkadt.py` / `mkpayload.py`
  refuse such a board; `--allow-provisional` is the deliberate way past it.
  Values are cleared by feeding a shim facts dump (`--facts facts.txt`).

## The window of RAM

The kernel gets `phys_base = 0x840000000`, `mem_size = 0x240000000`: the
clean 9 GiB run of the live tree (its 3 GiB and 6 GiB `/memory` regions are
adjacent, with no reservation inside). The phone's 12 GiB are six regions
summing 11.8 GiB, so one contiguous window cannot hold them all; the rules
and the measured map are in `NOTES.md` ("The window of RAM", "Measured
hardware facts").

**Measured 2026-11-09**: iOS 16 boots to SpringBoard on the 9 GiB window, 208
processes and 5.2 GiB free. The 864 MiB window had the page queues full (616
MiB) and the compressor at another 221-251 MiB. The high-window boot is
slower: the shim wipes 9 GiB before the jump and iOS runs `fsck`/`mount_hfs`
on the root after an unclean reset.

**A plain `fastboot boot` boots it.** ABL's `/chosen/bootargs` (its Android
line) used to fill the 1024-byte command line and push `rd=ufsroot0` out; the
shim now reserves the payload's room first and puts the Android line in front.
`PE_parse_boot_argn` keeps the **last** occurrence of a key (measured
2026-11-19), so the payload wins over a key the Android line repeats, and
`fastboot boot --cmdline` cannot override the payload. Inside the payload,
`EXTRA_ARGS` lands last and overrides a board default; `PREFIX_ARGS` loses.

## Page size

The port started on 4 KiB pages because the stock kernel is built with
`PAGE_SIZE=4096`, and that cost a handful of panics (the table in `NOTES.md`
has them). It was the wrong default: iOS userland, its dyld shared cache and
the code signatures on it are built for 16 KiB, and the SoC implements the
granule (`ID_AA64MMFR0_EL1.TGran16 = 1`, measured 2026-10-23). The shim, the
payload and the kernel now all run 16 KiB, which removes those workarounds
and lets launchd register the shared cache.

ARMv9.0 is binary compatible with the ARMv8.5 baseline; the kernel builds plain `arm64`.

## Remaining work

### Work order (2026-12-10)

Fastest first, when the goal is the largest number of working components. The
detail is in the sections below and in the per-subsystem docs. The values the
device tree does not carry — camera part numbers, sensor buses and addresses,
the vendor audio route and the Wi-Fi configuration — were read from the Android
build on slot `b` and are in `docs/ANDROID_VENDOR_MAP.md`.

1. **GLES** - no driver work left: one `mondrianfb_fps=1` boot and a swipe; the
   magnifier and the battery outline were closed by the bridge in SpringBoard
   (`docs/UI_PERFORMANCE.md`).
2. **Audio** - media files play through the aggregate (measured 2026-12-10), and
   the soft TDM is audible with the stock four-slot frame: `0610`/`0611` make
   128 bits the default and the pair locks at `0x0311` (measured 2026-12-12,
   user-confirmed). The CoreAudio NULL bundle-id is patched in the root image,
   which closed the `mediaserverd` crash loop and let the panel and Settings
   run. System sounds still need the VirtualAudio route decision
   (`docs/MONDIAN_AUDIO.md`).
3. **Thermal** - done: `0578` publishes the 32 TSENS sensors and three PMIC die
   thermometers as separate HID temperature services at 2 Hz, `backboardd`
   opens all 35 and `thermalmonitord` acts on them; the 72/84 C CPU cap exists
   (`docs/MONDIAN_POWER.md`).
4. **Haptics** - the cdev plays the vendor PTN click on close (`0579`) and a
   real touch-down reaches it (`mondrian-touch-haptic`); the LRA still does not
   move. The SPMI/PM8350B path is exhausted: the Android dump shows the LRA is
   driven by the SWR haptics slave (`HAP_CFG_SWR_ACCESS` 0x4e = 0xe0, the slave
   regulator enabled), whose samples come from the audio SWR master, so haptics
   follows audio. The next step is the iOS SWR/LPASS master
   (`docs/MONDIAN_POWER.md`).
5. **GPU 120** - pass fusion; the 54 fps home is CoreAnimation's 3.6
   full-panel passes, not the driver (`docs/UI_PERFORMANCE.md`). Performance,
   not a new component.
6. **Video** - the raw port's second `SETTINGS_CHANGE`, then `vtvenc` (§8).
   Decode before encode.
7. **Auto-brightness** - SLPI/SSC, because the ALS is not on the AP's I2C
   (`NOTES.md`, "Brightness"). The SSC config names the candidate parts:
   STK3BCX at `0x48` (IRQ 122) and TSL2522 at `0x39` (IRQ 154), with the IMU
   (LSM6DSO over SPI 3, IRQ 99) and the magnetometer (QMC6308, `0x2c`, IRQ 119)
   on the same island (`docs/ANDROID_VENDOR_MAP.md`).
8. **Camera** - the live DTB already carries `cam-sensor0..3` with CCI0/1,
   CSIPHY and the rails, and the part numbers are known from the camera modules
   (OV64B40 wide, OV08D10 ultra, OV16A1Q front, OV02B10 macro). The wall is
   electrical, not software: the sensor's bus is dead even with its three rails
   enabled and its power pins held, which points at the module's I/O rail or a
   level shifter and needs a meter on the board (`NOTES.md`, blocker 7, and the
   bench checklist there). The register-side avenues are measured and closed.
9. **Wi-Fi: the standing goal is a fully functional, stable interface.**
   Acceptance, all measured on the phone: `en0` published with the firmware's
   real MAC; a scan that lists nearby BSS entries; a WPA2-PSK join that
   survives the rekey; DHCP and IPv4 traffic in both directions for ten
   minutes without a drop; radio off/on and a sleep/wake that recover without a
   reboot; and no kernel panic and no firmware crash loop across those runs.
   The real `ath11k` module is linked into the kernel and runs
   (`docs/MONDIAN_WIRELESS.md`, measured 2026-12-13): the probe completes, MHI
   loads `amss20.bin` over BHI/BHIe, the device reports `EE MISSION MODE`,
   MHI reaches M0, the `IPCR` channels exist and QRTR/QMI complete (host-cap,
   memory segments, BDF and `m3.bin` upload, `FW_INIT_DONE`), `core_start`
   finishes HTC/WMI and the radio reaches stage 4 (idle). A scan driven by
   the board's own control client (`mondrianwifiscan=1`) returns 32 nearby
   BSS entries with SSID, frequency, RSSI and MAC. With
   `mondrianwifijoin=1` the board client also authenticates and associates
   (measured 2026-12-13): `RX AssocResp status=0 aid=6`, `associated`, and
   the AP's EAPOL-Key msg1 captured by the board transport before the
   expected `4WAY_HANDSHAKE_TIMEOUT` deauth. The board supplicant then
   completes the handshake with the real PSK (measured 2026-12-14): msg3
   MIC verified, keys installed, port authorized, no deauth; en0 is
   published and running, the board DHCP client leases an address from
   the gateway (DORA complete, ARP reply received) and data frames flow
   both ways. The system lease works too: the IO80211 registry is
   published at connect time, the system opens the network stack and
   completes its own DORA on en0 (the board client is gated off by
   default). A soak with no reboot held the link for about 35 minutes
   with frames moving both ways and no panic (measured 2026-12-14),
   then the firmware crashed (`MHI_CB_EE_RDDM`, hardware restart
   requested, repeated system errors) and the station deauthenticated
   by local choice. The crash recovery now completes on the
   dispatcher (donor fixups in `tools/wifi/fix-restart-work.py`:
   IO-flagged recovery queues, power-cycle before the recovery_start
   wait, WMI held back while `ATH11K_FLAG_RECOVERY`, `CRASH_FLUSH`
   cleared only after the rings rebuild, `support_fw_mac_sequence`
   off for WCN6855 so mac80211 reconfigures instead of disconnecting,
   and a free-list DMA arena so recovery cycles stop leaking ring
   allocations): two crashes in one boot recovered with the restart
   work completing, the link up in every sampled diag and frames
   growing across both, no reboot (measured 2026-12-15). The board
   rejoin on `link_lost` remains as backstop. The board supplicant
   also answers GTK rekey (stage-9 msg1 with the established PTK;
   code-verified, no rekey observed in a 61-minute board-time watch).
   What remains is the firmware crash trigger itself, the live rekey
   observation, radio toggle and sleep/wake (no board-reachable rfkill
   or sleep test surface yet; wake needs a physical button), the
   intermittent worker wedge and the iOS `wifid` surface. The vendor
   configuration the port must satisfy is
   `/vendor/etc/wifi/qca6490/WCNSS_qcom_cfg.ini`, a 1x1 tx/rx chain.
10. **Modem/mobile data** - MPSS/IPA/QRTR, the last and most expensive
    (`docs/REFERENCE_PORTS.md` for the donors, `NOTES.md` for the modem FAT
    state).

### Dual boot: Android and iOS on one phone (2026-12-10)

The phone now carries both systems. `userdata` was shrunk from 228,969 MiB to
**163,433 MiB (159.6 GiB)** and a **`darwin` partition of 65,536 MiB (64 GiB)**
was added at the end of LUN 0 (GPT entry 37; the backup GPT was rewritten at
LBA 61,731,835). The original GPT is in `out/android-files/gpt/` (ignored). The
primary and backup CRCs were verified after the write.

**LineageOS is installed on slot B, not A (measured 2026-12-11).** In the LOS
recovery `ro.boot.slot_suffix=_b` and `/dev/block/mapper` lists only
`system_b`, `vendor_b`, `product_b`, `system_ext_b`, `odm_b` and
`vendor_dlkm_b`: slot A has no system at all. The installer flashed the OTA to
the then-inactive slot, which was B.

That decides the layout:

- **Android** = slot B: `boot_b`, `vendor_boot_b`, `dtbo_b`, `vbmeta_b`,
  `super`'s `_b` partitions and `userdata` (f2fs, 159.6 GiB).
- **iOS** = `darwin` plus the shim in **`boot_a`**: the shim carries
  `ufsroot=darwin` (`shim/out/shim-boot.img`; the line stays under the
  607-byte ceiling and `tools/wsl/image.sh` refuses more), so it boots
  iOS from any slot. `fastboot --set-active=a` boots iOS, `--set-active=b`
  boots Android.
- **Writing the shim to `boot_b` deletes Android's kernel.** That was the whole
  "Android no longer boots" symptom: the slot was fine, its kernel was gone.
- **The touch blob must be written to `darwin`'s tail**, not `userdata`'s:
  `PART=darwin tools/flash-touch-firmware.sh ...`. A format of Android's
  `userdata` erases the old copy, and the part then answers the 0xAA echo but
  reports nothing (`docs/MONDIAN_TOUCH.md`).
- **A recovery writes `boot-recovery` into `misc`**, so `adb reboot` from a
  recovery boots the recovery again. `fastboot erase misc` from the bootloader
  is the way to get a normal boot; the ABL then logs `Recovery:0`.
- **`fastboot boot IMAGE` does not RAM-boot here**: it resets and boots the
  active slot, so a kernel cannot be tested in isolation that way.

**Android's normal boot failed on `/data`, not in the kernel or the images (measured 2026-12-11).**
The POCO logo that never leaves and the fall back to recovery are first-stage
init giving up on `/data`: it retries the mount, then reboots to recovery, which
prints `Can't load Android system ... Reason: enablefilecrypto_failed`.
`fastboot -w` had left `userdata` raw (`Invalid f2fs superblock`), and a shell
`make_f2fs` of `userdata` alone does not put back what Android expects. **A
factory data reset from the LineageOS recovery fixes it**, because it formats
`userdata` and `metadata` through the same path Android uses; after it the
build boots to the launcher. The images were never the problem: boot,
vendor_boot, dtbo and vbmeta on `_b` are the OTA's own
(`tools/ota-extract.py`), and kernel and modules both report
`5.10.269-gki-geff4b40407a1`. `docs/ANDROID_CAPTURE.md` has the log channel that
proved it — `minidump`, plus `hung_task_panic` to turn a stuck boot into a
recorded panic.

**Slot layout after 2026-12-11: iOS on A, Android on B.** The shim lives in
`boot_a` (`fastboot flash boot_a shim/out/shim-boot.img`, `--set-active=a`) and
boots iOS from `darwin`; `boot_b` carries the LOS kernel. `--set-active=b`
boots Android. The BCB trick that reaches the LOS recovery from fastboot:

```sh
python3 - <<'PY'
d = bytearray(4 * 1024 * 1024)
d[0:13] = b'boot-recovery'
d[64:64 + 12] = b'--wipe_data\n\0'
open('out/bcb-wipe-4m.bin', 'wb').write(d)
PY
fastboot erase recovery_b            # the ABL otherwise boots OrangeFox, which ignores --wipe_data
fastboot flash misc out/bcb-wipe-4m.bin
fastboot --set-active=b; fastboot reboot
```

**Both slots verified again (measured 2026-12-12).** `boot_a` is the shim (the
ring comes up as `1209:0001 iOS on SM8475 (USB Ethernet)`) and `boot_b` is the
OTA's own `boot.img` from `out/ota/` (`sys.boot_completed=1` under adb). The
shim must never be written to `boot_b`: that is Android's kernel, and the only
copy is the extracted OTA image.

### 1. The iOS root

Reads and writes work end to end (UFS → GPT → `userdata` → HFS). With the iOS
16 root built by `tools/mkiosroot.sh`, prepared by `tools/ios-root-tweaks.py`
and flashed with `tools/flash-root.sh`, the lock screen comes up; a rebuilt
`mondrian-ui-hook.dylib` goes into the image with `tools/install-ui-hook.sh`.
One HFS+ volume holds what iOS splits into System, Data and Preboot; the pieces
launchd looks for come from `tools/ios-root-tweaks.py` (`/private/preboot/
<boot-manifest-hash>/usr/standalone/firmware`, containers, `/private/var/vm`).

The persistent console log is `0096`; `0174` arms its writer at the end of the
UFS probe, before the root mount, so a failed mount still flushes its error. Read
a prior boot over USB with `tools/usb-ring.py prev` (`0329`), or on the panel
with a dump kernel (`mondriandump=1`). `ls`/`deltree` (`0390`) list and empty the root from the kernel.

### 2. The UFS root device

The driver supports WRITE(10), read-modify-write and SYNCHRONIZE CACHE through
`0090`; `tools/backup-gpt.sh` records both GPT copies. The bring-up sequence,
register state and remaining GPT-reader overflow debt are in `NOTES.md`.

### 3. The display

The panel is command mode, not a scanout the ABL keeps running: it needs one
`CTL_START` per frame, which `MondrianFramebuffer` issues (`NOTES.md`,
"Display"). `0083` reserves the panel memory and `0085` presents IOSurface
swaps, so the lock screen and the home screen draw, and `0210` paints the
kernel log and clears the boot splash. CoreAnimation needs
`TimingElements`/`ColorElements` and an `IOAcceleratorES` service (`0114`);
`0351` stops the console at the first swap (`0115`), the dylib forces activation.

120 Hz is reached; a Settings list scroll shows 113-118 fps and the home screen
58-63 under the m2v CoreAnimation path (81-87 before it, through the GL blob).
`docs/UI_PERFORMANCE.md` has the frame breakdown and the measurement that makes
the compositor's own frame, not the panel copy, the limit of the home screen.
`mfs=4` (`0410`) scans out and measures *slower* (68-71), so the copy stays the
default.
`0302`/`0303` blank the panel on the power key and idle sleep, `0342` switches
it off with DCS `0x28`: iOS stops presenting when it sleeps, so a key or touch
un-blanks and the tick sends `0x29`. The fallback timer (`mondrianfb_blank`) is
30 s in the board cmdline: the 2026-11-17 reset was fixed on 2026-11-19
(`docs/MONDIAN_GPU.md`); the home screen keeps presenting, so the fallback only
fires on a still screen, and iOS's own timer never arms --
`SBLockScreenAutoLockTime` was missing and the hook writes it, and
`SBLockScreenManager` has no `_idleTimerPolicyAggregator`. `0305` brightness
and `0304` battery are done. Sweet's display patches (`0056` throttled present,
`0079` display power) were superseded by this series' own panel work (`0085`,
`0302`, `0303`, `0342`), so no rebase is pending.

### 4. The touch

Sweet drives a Goodix GT9896 over GENI I²C. Mondrian's Goodix on SPI is up
(`0153`): TLMM, the GCC SE clocks, the GENI SPI transport and the firmware load
work. The part reports at about 350/s; the report thread is ticked from the
vsync and coalesces each drain into one HID event per finger per display tick
(`0288`), with repeats counted. The home and app-switcher gestures work
(`0300`): a contact that starts within ~3 mm of an edge carries
`kIOHIDDigitizerEventFromEdgeTip`, UIKit's touch edge type; a tap inside one
tick still loses its down event (`docs/MONDIAN_TOUCH.md`).

The firmware package is read from the 64 blocks in front of the log ring at the
end of the **root partition**; in the dual-boot layout that is `darwin`
(`PART=darwin tools/flash-touch-firmware.sh ...`). Measured 2026-12-10: the part
loads the firmware (`firmware 225232 bytes, 7 sections`) but GPIO21 never goes
low, so the IRQ-gated report read sees nothing and the digitizer is silent;
`0581` makes the report thread read every 10 ms by default and the physical
touch works (`mondriantouchpoll=0` restores the gate). The IRQ pad's pull/edge
is the open question, not the part.

### 5. The buttons and the battery

The shim reads the keys over SPMI; `0301` polls PMK8350 PON and PM8350
GPIO6 in the kernel and publishes both edges through `MondrianHIDButtons`.
`0304` publishes the pack level as an `IOPMPowerSource`; `0305` sends panel
brightness as a DCS long write. Charging is out of the AP's hands: the charger
is PM8350B's SMB5 behind `pmic_glink` on the ADSP, and the percentage normally
comes from ADSP firmware this port never starts (`NOTES.md`,
`docs/MONDIAN_POWER.md`).

### 6. USB

Done. The DWC3 gadget (`bsd/dev/mondrian_usb.c`, `usb=2`) enumerates as an ECM
Ethernet device at 192.168.7.2; udp/5141 drives the debug loop from
`tools/usb-ring.py` (see `README.md`). `0335` carries a read-only disk over `userdata` but keeps it out of
the descriptor (`DEPCFG` on 0x02/0x03/0x83 stalls); `usb=1` probes.

### 7. The apps

Settings, Messages, Safari and Photos launch and draw real content. Safari's
page content is black: WebKit asks for `w30r` surfaces and the GPU process draws
nothing (`0379`/`0380`; see `docs/REFERENCE_FINDINGS.md` for the 8-bit fix).
Metal on Vulkan works (`docs/MONDIAN_GPU.md`): device in 125 ms, clear 1.76 ms,
and the window server itself composes the UI through it
(`mondrianmetalui=1 mondrianmetalca=1 metal_m2v=1`, measured 2026-12-05). With
`metal_all=1` the poster extensions and apps get the device too: AegirPoster
draws the Astronomy previews, and `com.apple.WebKit.GPU` asks for the device,
resolves CoreAnimation's shaders and submits draws (measured 2026-12-06); its
page content is untested here because the phone has no internet. MobileSlideShow
aborts at launch with sig 6 and its uncaught exception names the cause: `Access
to the photo library is not allowed until the photo library is obtainable`
(from PhotoLibraryServices, after `MONDRIAN PLPRIV` answers allowed). The
library daemon is the reason: `assetsd` ships at
`/System/Library/Frameworks/AssetsLibrary.framework/Support/assetsd` and its job
`/System/Library/LaunchDaemons/com.apple.assetsd.plist` is there (services
`com.apple.photos.service` and friends, `UserName=mobile`), but the ring never
prints `exec assetsd` (only `axassetsd` runs) and
`/private/var/mobile/Media/PhotoData/Photos.sqlite` does not exist, so the app's
library init throws before the database can be opened. The gate is not the
library object's own getters: `PLPhotoLibrary` answers `-managedObjectContext`
but has no `-isObtainable`/`-libraryURL`/`-isSystemPhotoLibrary`,
`PLPhotoLibraryBundle` only answers `-libraryURL`, and the app calls none of
them (nor `-persistentStoreCoordinator` on `PLManagedObjectContext`, nor the
class getters) before the throw, whose real encodings the hook prints
(`+systemPhotoLibraryIsObtainable` is `B16@0:8`, `-initWithName:libraryBundle:
options:` is `@40@0:8r*16@24@32`). Replacing those getters with guessed
prototypes made the app SIGSEGV, and a connection to `com.apple.photos.service`
resumes but does not make launchd exec `assetsd`, so neither the check nor the
daemon has been fixed. The throw site is symbolized: Photos `+0x31b68` calls
the library load at `0x19aa02400`; when it returns nil the app logs `failed to
load photo library %{public}s with url %@, %@`, and PhotoLibraryServices raises
the exception from its helper at `0x19aa1c4fc` (the CFString at
`0x1d6f69948`). That call is the `__objc_stubs` entry for
`-newPhotoLibraryWithName:loadedFromBundle:options:error:` (its selref at
`0x1d6f43788` resolves to that string in the shared cache), so the load that
returns nil is that method. It is a **class method**, which the first probes
missed: `+[PLPhotoLibrary newPhotoLibraryWithName:loadedFromBundle:options:
error:]` answers `@48@0:8r*16@24@32^@40` (the name is a C string, then bundle,
options and an `NSError **`). The hook installs a wrapper with exactly that
signature and prints the returned object and the error, but the app never sends
it in-process (installed on every launch, never called), so the caller is a peer
(assetsd/photolibraryd) or another class. assetsd is reachable: a message to
`com.apple.photos.service` makes launchd exec it at once (through xpcproxy),
and the connection then reports `Connection interrupted` because assetsd dies.
Its crash log names the reason: `Returning NULL path from
CPSharedResourcesDirectory for uid 501`; after the unguarded spawn storm a
second crash adds `couldn't dlopen libobjc-trampolines.dylib ... errno=24`
(EMFILE). The lookup lands (launchd execs assetsd) but the connection reports
`Connection interrupted`. `CPSharedResourcesDirectory` itself lives in
`AppSupport.framework` and is **not an exported symbol**: interposing it by name
makes dyld abort every hooked process with `symbol not found in flat namespace
'_CPSharedResourcesDirectory'` (measured 2026-12-06), so that interpose was
removed. The kernel mask now gives assetsd the UI hook as well
(`0573`, `mondrian_ui_hook=3358`; the ring shows `armed prog assetsd`). The
reason the path is NULL is not a missing file: the phone's
`/private/etc/master.passwd`, `passwd` and `group` are the stock 16.7.16 files
(master.passwd 3000 B, `mobile` at uid 501), and the user database parses. The
stock iPhone X 16.7.16 IPSW (20H392), downloaded and mounted 2026-12-07, does
**not** carry `opendirectoryd` or `com.apple.opendirectoryd.plist` at all — 491
LaunchDaemons and 275 `usr/libexec` entries, none matches — so "restore it from
the IPSW" is not a path, and the earlier note that the plist was installed on
the phone was wrong (it answers ENOENT too). CoreFoundation's lookup of
`com.apple.system.opendirectoryd.api` fails for something other than an absent
stock file, and the next step is to find what this iOS serves it with (launchd's
own service list or the `libsystem_info` path) rather than a binary the firmware
does not ship.
`PhotosFileProvider` and Phone still fail.

The app switcher's cards have a separate cause. The kernel's exec hook logs
`MONDRIAN EXECFAIL /usr/local/bin/snapshottool err 2`, but the stock 16.7.16
IPSW carries no `snapshottool` either, so that exec is not a missing stock tool:
the card is filled by SpringBoard's own snapshot service and the black body is
the capture or its surface, not a binary to copy. The snapshot surfaces are
created (1080×2400 BGRA, 10 371 072 bytes each, ids 221-229, and a 1380×1812
card) and the question is what fills them. The switcher itself opens
noninteractively on `SBMainSwitcherControllerCoordinator` -
`-activateMainSwitcherNoninteractivelyWithSource:animated:`, source 0, animated
YES (`B28@0:8q16B24`); `-handleHomeButtonDoublePress` fires but leaves the home
screen.

### 8. Video, HEVC and audio

`0420` accepts the iris2 path on `vpu20_4v.mbn`: `START` succeeds on both ports
and a 128x128 HEVC Main sample reports its resolution; V19 still returns raw 0
with `LAST`/`data=0`, so the raw port's second `SETTINGS_CHANGE` is next.

The ADSP authenticates and the graph plays (2026-12-04): the phone's own
`adsp.mbn` reaches PAS1 `rc=0`, the APM answers, and `adspkeepgraph=1` starts
the device graph with the stock ACF's four-slot TDM4S frame (4x32, slots 0/1,
SD1). The AW88261 pair locks (`0x0011` then `0x0311`) and the HAL's frames reach
the speaker; `0561`-`0563` restore the endpoint, keep the ACF's interface
registers and restart the pair on the first write, and `0564` logs the PCM peak
(`docs/MONDIAN_AUDIO.md`). The PRM clock vote is refused with this frame and is
not needed. The 2026-11-27 boot used the same frame; a December detour through a
two-slot I2S endpoint answered `apm speaker config` status=3.

The CPU-clocked frame remains the fallback: `adspnograph=1 adspsoft=1
adspsoftpcm=1` keeps the node and the GLINK up without the graph. Its gate was
the frame width, not the tone: with the stock four-slot TDM the pair receives
zeros, and `0610`/`0611` make 128 bits the default so the amplifiers lock
(`0x0311`) and the speaker plays — audible and user-confirmed on 2026-12-12
(`docs/MONDIAN_AUDIO.md`).

**Media plays; system sounds are separate (2026-12-10).** A patched root (the
kind-1 dsc patch in the image, the HAL as its own `MondrianAudio.driver`,
`adsp.mbn`) plays a WAV through the aggregate: `start -> 0`, 369465 frames,
`audio node: PCM ... peak 32768`, both amplifiers at `0x0311`; the file player
is `/private/var/vm/mondrian-audio-aggregate` with its `hold` fallback. The
system-sound route needs the bundle-id patch instead: VirtualAudio + the kind-1
patch crashes `mediaserverd` in `GetNumberDevices`, and the aggregate's own
`HALS_MetaManager` is keyless. `docs/MONDIAN_AUDIO.md` has the measurements.

**iOS sounds reach the speaker through the aggregate the hook holds.** The HAL,
the node and the DSP are measured; the UI hook spawns
`mondrian-audio-aggregate` in `hold` mode 25 s into every SpringBoard, which
sets `'dOut'` and `'sOut'` to an aggregate over `Speaker`
(`tools/wsl/install-audio-clients.sh` installs it). A tap on a Spotlight key then
produced `audio node: PCM` and both amplifiers restarted at -24 dB (measured
2026-12-04); the click is only -38 dBFS, so a lower amplifier mutes it. The
`AudioServicesPlaySystemSound` probe from a spawned process produces no frames;
a real UI sound does.

**The iOS side writes into the node through an aggregate device.** The HAL
plug-in loads and opens `/dev/mondrian-audio` (`audio node opened`,
`client: init: sink 3`), and iOS gives a raw plug-in device no I/O context, so
`AudioQueueStart`/`AudioDeviceCreateIOProcID` on `Speaker` answer `-66680` /
`'unop'`. An aggregate device created from `Speaker` (master, clock and only
sub-device) accepts the IOProc, reaches the plug-in (`client: start io 2`) and
the plug-in's writer puts 143,360 frames (2.98 s) into the node, none dropped
(measured 2026-11-30, `tools/mondrian-audio-aggregate.c`). The device list was
the earlier gate: CoreAudio's kind-1 filter hid every `HALS_PlugInDevice` from
`kAudioHardwarePropertyDevices`, which `tools/dsc-patch.py` closes; the list
then names Speaker, Hawking, Actuator and Codec (`docs/MONDIAN_AUDIO.md`).

The **ADSP** firmware comes out of the phone's own `modem` partition (patch
`0519` plus `usb-ring.py blkdump`) and is in the root as
`/private/var/vm/adsp.mbn`. The 2026-11-27 boot that authenticated reached that
file over the ring after the root was up; with the worker at `bsd_init` the
same calls fail, which is why the sequence in `docs/ADSP_BRINGUP.md` is the one
to reproduce rather than another precondition to add. `0510` remaps the PCM
buffer when a client re-runs the worker.

With `VirtualAudio.plugin` active, ANY plug-in that initialises makes
`mediaserverd` crash in `HALS_System::DeviceManagerCreated` (CoreFoundation
`+0x7ab64`, NULL C-string), so the root tweak disables it; the aggregate route
does not need it. See `docs/REFERENCE_FINDINGS.md` for the controlled A/B
table and the exhausted hypotheses; do not re-test UID, BundleID,
ResourceBundle, open timing, the Bluetooth plug-in or `/product/audio`.

## Donor deltas, second pass (2026-12-01)

A second, unbounded pass over the same donors answered "what do they have that
we do not" per subsystem, with each file's licence. The per-repo licences are
in `docs/REFERENCE_PORTS.md`; this section keeps only what would become a
patch. Provenance: *code* = the file was read, *log* = the donor published a
device record.

| area | donor | what to take | patch |
| --- | --- | --- | --- |
| Wi-Fi firmware load | `Emilelu/UniXNU-mondrian` (BSD-2, *log*) | the sequence is the real driver's now (`0615`): BHI loads `amss20.bin`, BHIe carries the AMSS, `EE MISSION MODE` creates the IPCR channels; `amss.bin` does not reach mission mode | done (`0615`) |
| Wi-Fi MSI | same (code) | resolved for bring-up: the endpoint's MSI points at the DMA arena's first page and the shim raises every registered line once a millisecond (`nw_wifi_irq_mode(0)`), so no GIC attach is needed to reach the firmware; the PARF `MSI0` -> SPI 140 / INTID 172 route stays for interrupt-driven operation | `0496`, `0615` |
| Brightness slider | `aTechGeekDev/ios-apollo` (MIT, code) | an `AppleARMBacklight` IOService under `AppleCLCD` publishing `IODisplayParameters` brightness 0..255 and accepting `{brightness, FadePeriod, backlight-level}` | `0530` (in the tree) |
| Haptics, iOS half | `DenialOfGravity/ios-redfin` (MIT, code) | the SpringBoard/app dylib that maps the UIKit feedback generators onto a `kern.*` write, plus the exec-time dylib injection | `0537`-`0538` |
| Runaway daemons | apollo (MIT, code) | a task-wide CPU budget with `TASK_POLICY_RESOURCE_ATTRIBUTE_THROTTLE` instead of `mondriankill`, plus idle-time sampling for the governor | `0539` |
| USB | `UniXNU/QcomDwc3` (BSD-2, code) | role switch from the cable (UCSI over the charger channel) first; the Apple XDCI/XHCI stacks are a project and need the stream-0x40 identity map | `0540`+ |
| BT | apollo (MIT, code) + `Emilelu` (BSD-2) | answer the vendor commands and honour the transport speed byte (921600 ceiling) before any qbt rewrite; `qbt_k60.c` and `hpbtfw21.tlv` are the fallback | `0541`-`0543` |
| Storage | redfin (MIT, code) | the RPMB relay (LUN override, SECURITY PROTOCOL OUT/IN, quiet, autosense) only if keymaster/gatekeeper is attempted | `0544` |
| Camera | redfin (MIT, code) | reference only: the `/dev/redwood-camera` ABI, three sub-4 GiB write-combined places and a write master per RDI0 start of frame; the CSID/VFE map and the sensors differ | - |
| Tooling | redfin (MIT, code) | its `tools/agent` ring/panel/fps/trace readers instead of re-writing slices; `RamBlock`'s solid-state identity if a RAM disk is used; `XnuPrelink` only for an 18/26 kernel | - |

Nothing in the survey is ahead of this port in: ICE/inline crypto, UFS discard,
GPT handling, PSCI/SMC/watchdog/RTC, SMMU stage-2, TZ logging, the SPI/SE4
touch transport, the UFS write path, the RPMh batch, the PAS/SHM-bridge work,
and nobody has a CI runner for this tree. Do not search those again.

The amplifier's supply is settled the same way: no donor and not this phone's
own vendor DTS (`MiCode/kernel_devicetree`, `qcom/mondrian-sm8475.dtsi`) gives
the pair a `vdd-supply`; the only board property is `spksw-gpio = <&tlmm 52 0>`,
and the K60 port's patch says in as many words "do not write guessed PMIC
votes" for it. `UniXNU_marble`, which plays system audio, brings the parts up
with the reset GPIO and register writes alone.

## Getting the numbers off the device

Two sources, and both are the phone's own: the live device tree read in
recovery (`docs/DEVICE_MAP.md` lists what it declares, with the command that
re-reads each row) and the shim's `FACT` dump at boot. They answer different
questions - what the firmware declares versus what the bootloader handed over -
so a value from one is checked against the other before it becomes a constant.

Boot the mutable shim (`BOARD=mondrian shim/build.sh`, `fastboot boot
shim/out/shim-boot.img`): the panel prints `FACT` lines, and `mkadt.py --facts`
plus `tools/boards.py` (`parse_facts`) fill the banks, UFS host and GIC.

## Boot arguments

The board table carries the default line (`tools/boards.py`); the less obvious
ones:

| Boot-arg | Effect |
| --- | --- |
| `rd=ufsroot0 ufsrw=1 rootrw=1` | root on the `userdata` partition, writable |
| `cpus=8` | every core the tree has, which is seven: the X2, the three A710s and three of the A510s. The A510 at Aff1 0 runs the shim and is parked, left out of the device tree (PSCI `CPU_OFF` does not take it down on this TZ). `cpus=1` is the safe fallback |
| `launchd_unsecure_cache=1` | launchd accepts its job cache without AMFI |
| `wdt=-1 wdt_test=no_user_checkin` | no hardware watchdog, no userspace watchdog check-in |
| `mondrianfb_noconsole=1` | stop drawing kernel text over the GUI (panics are still drawn); the frame tick is a compile-time 120 Hz (`MONDRIAN_FB_REFRESH_HZ`), not a boot argument |
| `mondrianwifi=1` | run the W1 worker: PCIe0 rails, clocks, PHY and link, the BAR and SMMU windows, and the BHI/MHI probe. Without it no Wi-Fi hardware is touched (`docs/MONDIAN_WIRELESS.md`) |
| `mondrianwifistack=1` | hand the live link to the ath11k module (`0615`) instead of the hand-rolled W6 loader; the module's own `MONDRIAN WIFI` lines carry its progress and `wifistat` reads the BHI/MHI registers |
| `mondrian_gpu_hook=1` | bit 2 of `mondrian_ui_hook` hands `backboardd` `/private/var/vm/mondrian-inject.dylib` instead of the hook, the only configuration in which CoreAnimation can pick its GLES renderer (`0344`); without the blob backboardd is left alone |
| `glblob=1` | write the kernel's embedded GL, injector and UI-hook dylibs into `/private/var/vm` at mount; `kern_exec` prefers them, so a userland change needs one kernel build, not a userdata flash |
| `mondrianunlock=1` | the hook unlocks the lock screen and re-requests it every minute |
| `mondrianautolock=86400` | writes the root's `SBLockScreenAutoLockTime`; a root flash loses the preference and iOS falls back to 30 s, which blanks the panel and disables the digitizer mid-test (measured 2026-12-03) |
| `mondriankeepawake=0` | the hook stops holding `UIApplication`'s idle timer down (it does that every two seconds on purpose: the first time iOS blanked the display by itself the frames never came back). One boot with it off is how the idle path gets watched |
| `battfix=mv:pct,...` | replace `0304`'s built-in voltage table with measured points, up to four, any order (sorted by voltage). The vendor tree carries no mondrian profile, so the Android `capacity` against `voltage_now` pairs are the anchors: 3.80 V read 36 % there where the built-in table said 58 |
| `mondriankill=none` | refuse the exec of the jobs that abort in their own code on this port (calendar, speech, `watchdogd`, `bluetoothd`, `fairplayd.H2`, `aggregated`); `0316`, replaceable at run time with `execdeny` -- not `kill`, which takes a pid. `quiet` is the built-in list. A denied exec must still create a `signature_failure_reason` (`0328`): without one the assert in `kern_exec.c` fires and the half-initialised image dies inside the shared cache -- which cost the bench 400 of its 500 execs. Measured with the UI up, one-minute windows: off 1 crash/min, the three voice daemons 12, `quiet` 55, exec count flat at 28-30/min. A refusal is a SIGKILL the crash reporter counts, so the list is a loss once the UI runs; it stays as a switch |
| `mondrian_ui_probe=1` | inject the UI hook into `assetsd`, `fileproviderd`, `PhotosFileProvider`, `photolibraryd` and `iconservicesagent`, which the mask never covers (`0353`). In those processes the hook installs an uncaught-exception handler and returns, so the service keeps its own behaviour. Off unless the boot says so, but `/private/var/vm/mondrian-probe` (any byte but `0`) arms it at the next exec, so an experiment costs no boot; `/private/var/vm/mondrian-exc` then selects what is installed -- `2` the exception-construction hooks only (the death mode stays the service's), `3` the exception handlers without the URL resolvers, `4` nothing at all (injection only) |
| `-noprogress` | keep the graphical boot indicator out of the console text |
| length | 607 bytes at most. The kernel field is 1024, but iOS userland asks for `kern.bootargs` with a 608-byte buffer and the handler copies the whole string, so one byte over is `ENOMEM` for every reader; `watchdogd` reads it on each launch and aborts, and launchd answers with a respawn loop (34 aborts in one boot at 631 bytes, 0 at 607, measured). The shim appends nothing to the line: its four phase marks go to its console, so the payload's line plus the bootloader's own fits and `tools/mkpayload.py` refuses to build past it. **`tools/wsl/image.sh` adds `mondrianprevlines=200` when `PREV_ARGS` is unset, and the board's own 600-byte line then measures 625 and is refused (measured 2026-12-07): build the board's line with `PREV_ARGS=""`**, or drop that diagnostic, before adding anything else |

## References

Sources for the numbers above:

* `MiCode/kernel_devicetree`, branch `mondrian-s-oss`
  * `qcom/cape.dtsi` — GICD/GICR, TLMM, SPMI, the CPU nodes
  * `qcom/cape-reserved-memory.dtsi` — the firmware carve-outs in DRAM
  * `qcom/mondrian-sm8475.dtsi` — the Goodix touch on QUPv3 SPI
  * `qcom/xiaomi-sm8475-common.dtsi` — the volume-up key on the PM8350
  * `qcom/waipio-qupv3.dtsi` — the QUPv3 wrapper and the SE addresses
* `MiCode/Xiaomi_Kernel_OpenSource`, branch `mondrian-s-oss`
  * `build.config.msm.mondrian` — `PAGE_SIZE=4096`
* mainline Linux `qcom/sm8450.dtsi` — the UFS host, MDSS/DPU, GIC strides
* `apple-oss-distributions/xnu`, tag `xnu-8796.141.3` — page table geometry
  (`osfmk/arm64/proc_reg.h`) and page size selection
  (`osfmk/mach/arm/vm_param.h`)

Other ports, what each solves and its licence are in `docs/REFERENCE_PORTS.md`;
the WiFi/Bluetooth hardware and what iOS expects are in `docs/MONDIAN_WIRELESS.md`.

The Wi-Fi module's own provenance: `UniXNU/Ath12kWifi` carries the pinned Linux
ath11k/mac80211/cfg80211/MHI/QMI sources and the `lx_*`/`nw_*` boundary the
kernel side implements (`0615`, `tools/wifi/`), and `UniXNU-sheng`'s
`package/WifiProbe.cpp` is the reference board implementation the callbacks
follow (PCIe, MSI, DMA, firmware).
