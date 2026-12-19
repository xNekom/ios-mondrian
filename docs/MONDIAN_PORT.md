# Porting ios-sweet to the POCO F5 Pro (mondrian)

`sweet` is a Redmi Note 10 Pro: Snapdragon 732G (SM7150), ARMv8.2, 16 KiB
pages, an LCD in DSC video mode, a Goodix touch on I²C and a PM6150.
`mondrian` is a POCO F5 Pro (the global Redmi K60): Snapdragon 8+ Gen 1
(SM8475), ARMv9.0, an AMOLED on DSI D-PHY, a Goodix touch on SPI and the
PM8350/PM8350B/PM8350C/PMK8350/PMR735A PMIC set.

Same idea (stock iOS 16 userland on a patched XNU), different silicon. This
document is the work list: what is in place, what each remaining subsystem
needs, and where the numbers come from. The boot history and the traps are in
`NOTES.md`.

## The hardware delta

| | sweet (SM7150) | mondrian (SM8475) |
| --- | --- | --- |
| CPU | 2x Cortex-A76 + 6x Cortex-A55, ARMv8.2 | 1x Cortex-X2 + 3x Cortex-A710 + 4x Cortex-A510, ARMv9.0 |
| Page size | 16 KiB (`__ARM_16K_PG__`) | 16 KiB: `TGran16=1` measured, iOS userland needs it |
| Page tables | L2 block = 32 MiB | L2 block = 32 MiB (16 KiB granule, `tools/boards.py`) |
| Pointer auth | none | none (compile plain arm64, like sweet) |
| GICD | 0x17a00000 | **0x17100000** |
| GICR | 0x17a60000, 2 RDs, stride 0x20000 | **0x17180000, 8 RDs, stride 0x40000** |
| Timer INTID | 19 (Qualcomm PPI numbering) | **27 (GIC INTID; DT PPI 11)** |
| UFS host | ufshc@1d84000, UFSHCI 2.1 | ufshc@1d84000, **UFS 3.1** |
| Touch | Goodix GT9896 on I²C (GENI SE) | **Goodix on QUPv3 SPI** (`xiaomi,m11a-spi`, SE4 @ 0x990000) |
| Buttons | PM6150 PON / SPMI | PMK8350 PON (`KPDPWR`, `RESIN`) and PM8350 GPIO6 (volume up) |
| Display | 1080x2400 LCD, DSC video mode, splash at 0x9c000000 | **1440x3200 AMOLED, DSI D-PHY, command mode** (one `CTL_START` a frame); splash at 0xb8000000 |
| Memory | 0x80000000+2 GiB, 0x100000000+0xfcc00000 | `0x80000000+0x6a000000`, `0xf4600000+0xba00000` |
| PMIC rails | PM6150 LDO11 (touch), fuel gauge | PM8350/PM8350B/PM8350C/PMR735A/PMK8350 rails, VADC battery reading (`0304`) |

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

The raw area is a 4 KiB header plus a 4 MiB ring at the end of the iOS root
partition (`darwin` since the dual boot). Root ADB in recovery reads its final
1,025 blocks; `fastboot fetch` is absent.

**Boot the recovery first.** The OrangeFox image for this phone is a
kernel-less ramdisk (`ANDROID!`, header v4, `kernel_size = 0`, ramdisk 37 MiB),
so the bootloader cannot boot it alone: `fastboot boot` refuses it with
`Bad Buffer Size`. In the dual-boot layout `boot_b` holds Android's kernel and
`recovery_b` the kernel-less OrangeFox ramdisk, so:

```sh
fastboot reboot recovery                          # boot_b kernel + recovery_b ramdisk, with adb
# read the ring from the recovery (below), then return to iOS:
adb reboot bootloader
fastboot --set-active=a
fastboot reboot
```

Never flash the shim to `boot_b`: that is Android's only kernel. Writing the
shim to `boot_a` is the iOS update path (`docs/MONDIAN_PORT.md`, "Dual boot").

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
without the menu (measured 2026-12-03). In the dual-boot layout the quickest
way in from a host is `fastboot reboot recovery` (slot B's kernel with
`recovery_b`'s ramdisk); the shim stays in `boot_a`.

**The chainload from the shim (measured 2026-12-03, branch
`feat/recovery-chainload`).** The shim carries a recovery Image (LZ4) and the
recovery's own cpio in its payload (`mkpayload.py --recovery`, the `RECIMG02`
descriptor); `loader_boot_recovery()` unpacks both below the payload, publishes
`linux,initrd-start/end` in the live `/chosen`, fixes `bootargs` and jumps to
the Image. Volume-up at power-on, the shim menu, or the bootloader's
`force_normal_boot=0` take this path; without any of them the payload boots iOS
as usual. OrangeFox comes up this way with the shim still in
`boot_a` and `recovery_b` untouched, and it reports the battery level once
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

Two measurements around it. **Holding volume-up at power-on with an Android
kernel in `boot_b` can boot OrangeFox directly and quickly** - that is ABL
reading the key, not this path. **The touch screen does not work in OrangeFox in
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
partition, so the bootloader reads no kernel from `recovery_b` at all. The
current slots hold the pair this needs: `boot_a` the shim, `boot_b` Android's
kernel and `recovery_b` the kernel-less OrangeFox.

Before reading, verify `darwin` is absent from `/proc/mounts` so recovery
cannot write or repair it:

```sh
bytes=$(adb shell blockdev --getsize64 /dev/block/by-name/darwin | tr -d '\r')
skip=$((bytes / 4096 - 1025))
adb shell "dd if=/dev/block/by-name/darwin of=/tmp/mondrian-log.raw bs=4096 skip=$skip count=1025"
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
no partition, and `fastboot --set-active` only marks state. Host userspace
cycles in `tools/wsl/cycle-userspace.sh` re-run `fastboot --set-active=a`
before rebooting to reset ABL's seven-boot retry budget; marking the boot
successful in the GPT attributes (plan 2.4 option A) awaits approval and a
GPT backup.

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
   before writing. `darwin` and Android's `userdata` are exempt on this test
   unit: they may be erased and rewritten, and a reachable fastboot is the
   recovery path. `boot_b` is never written.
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

## Acceptance matrix and work order (2026-12-16)

One row per subsystem. Update the row in the same turn a boot or a test
changes it. State is `works`, `partial`, `broken`, `blocked`, `unknown` or
`limit` (a platform limit that is declared, not attempted). Dates are the
measurement date.

| Area | State | Evidence | Source | Next step |
| --- | --- | --- | --- | --- |
| Boot / dual boot | works | slot `a`, `Darwin Kernel Version` matches disk (2026-12-16); `boot_a` shim, `boot_b` Android (2026-12-12) | `docs/DEVICE_MAP.md`; `NOTES.md` | keep tools on `boot_a` (R10) |
| UFS / `darwin` root | works | HFS+ read/write, 32 stock apps installed (2026-12-16) | `NOTES.md` | — |
| USB / ring | works | ECM gadget enumerates cold (2026-12-03); locking with the power key detaches USB (2026-12-02) | `NOTES.md` | re-test lock after `0617` |
| Panel: corruption | broken | persistent black band and streaks; two captures byte-identical (2026-12-11) | `docs/UI_PERFORMANCE.md` | IOSurface cache coherency check |
| Fluency / 120 Hz | partial | `0640` copies the default surface too and kicks only on change (idle `kick 0/0`); `0645`/`0647` double-buffer the panel, `0646` switches 60/120 Hz on demand; `0653`-`0655` cut the submit writeback from 386-669 us to 39-44 us idle / 71-73 us active (64 KiB freedreno heaps + 64 KiB uploader + CPU-write marks + 8192-buffer hash + 256 fence slots), `picture_read_flush` removed the Control Center triangle glitch, default eagl flush is the coalesced picture-read submit; `0675` skips the per-frame surface cache clean (A/B clean 507-614 us -> 0, copy avg 2.28-3.16 -> 1.68-1.85 ms); 2026-12-19 scissor-union blit A/B rejected (box 99 % of the canvas, +200 us GL/frame) and the big/little core labels restored (logical CPU 0-3 are the big cores); 2026-12-18 daily-diag baseline: idle `fps 0 hz 60 kick 0/0 clean 0`, 43.2 C level 0, 20 s drag 105-111 fps (median 110), present 109-112, panel 105/120, copy avg 1.56-1.77 ms, `late avg 4.6-4.9 ms`, 18 submits/frame (15 picture-read, 3 texture-written), ~3.5 ms GL calls; home-screen live Clock animation off by default in the hook (`isAnimationAllowed` NO; `gpuperf 2`); boot CP wedge 2 of 12 with the patched lib (0 of 4 with `gpusyncwrites=0`, within chance; warm-up-disabled libOSMesa has had 0 fence gates in 21 CP-started boots); 2026-12-19 launch zoom hides `SBAppSwitcherPageView` under the snapshot (display draws/frame median 212 -> 82, warm open 29-32 -> 46-61 fps, cold plateau removed, opt-out `mondrian-zoom-show-page`) | `docs/UI_PERFORMANCE.md` item 12-15; `docs/COREANIMATION_GLES.md`; `docs/MONDIAN_GPU.md` | close/minimize carousel composite, user visual check of the zoom, boot GPU wedge root cause, zero-copy scanout |
| GPU power / heat | partial | `0631` votes 900 MHz on work and 285 MHz after 1 s quiet; `0644` drops on presented frames: `idle vote 2 (285 MHz)`, `gpuperf 2` held at rest; Clock animation off by default; `0657` cleans the GMU HFI buffer before the doorbell (12 of 12 clean); `0682` stops the 20 Hz selector-101 log while locked (2236 lines per boot -> 0); AegirPoster boot crash loop fixed (0 poster crashes against 12-36), and its CLKUI `+sharedDevice` nil fallback (in `mondrian-inject.dylib`) ends the atlas retry/eviction loop: clean daily home screen 0 poster crashes, 0 burning-CPU reports, 39.3-40.0 C level 0 (was 56-65 C); no GX collapse or IFPC | `docs/MONDIAN_GPU.md`; `docs/UI_PERFORMANCE.md` item 15 | IFPC/GX collapse, power measurement |
| Touch | works | `0641` one 26-byte checked block a tick, `0xC0/1` acknowledged (`report rate 0xC0/1 (480 Hz) -> 0`), fresh/repeat/event rates in the fps line; `0649` restored the 10 ms poll default because the IRQ gate missed rapid retouches (`mondriantouchpoll=0` keeps the gate); `0652` wakes the touch thread before vsync clients and lifts/resets a stuck contact after 40 reads without a valid block (100 bad blocks at idle); drag measured fresh 119-120 blocks/s, bad 0, gaps 8323-8348 us (2026-12-17) | `docs/MONDIAN_TOUCH.md` | latency polish, GENI transport for true 480 Hz |
| Buttons | partial | tap and volume work; long-press never engages; `0621` untested | `0616`-`0621` headers | boot `0621`, user holds keys |
| Brightness | partial | manual slider via DCS `0x51` (2026-12-02); auto needs SLPI ALS | `docs/MONDIAN_POWER.md` | SLPI sensor path |
| Lock screen / vibrancy | partial | clock painted by the hook; portals draw nothing | `docs/UI_PERFORMANCE.md` | re-measure on GLES |
| Wallpapers | partial | stills work; previews gray, Astronomy white, banding; poster `cb=0`, `setPaused:YES` | `docs/UI_PERFORMANCE.md`; `docs/MONDIAN_GPU.md` | CK probe + XR10/queue logging |
| Home icons | works | page-1 icons and dock painted; stale artwork on recycled `SBIconView`s fixed and bundle-less icons cleared to SpringBoard's own (2026-12-17); labels match artwork | `docs/MONDIAN_GPU.md` | keep the icon-to-bundle mapping on `setIcon:` reuse |
| App switcher | works | background and foreground cards draw app snapshots; the foreground live scene view is hidden and the snapshot view shown (`SWLIVE`, 2026-12-17), gated on `isAnySwitcherVisible` and restored when the switcher closes so foreground apps do not stay black | `docs/MONDIAN_PORT.md` | measure scroll after the live handoff |
| App Library backdrop | partial | live backdrop streaks the lower half on GLES; hook substitute renders clean by default (2026-12-16) | `docs/UI_PERFORMANCE.md` | fix the GLES blur pass, stage the blur PNG |
| Stock app install | works | 32/32 installed, staged empty, Calculator launches (2026-12-16) | `docs/UI_PERFORMANCE.md` | re-prove install after cleanup |
| Photos / assetsd | works | one imported 800x600 asset shows its 4-quadrant tile and the viewer draws it (2026-12-16); assetsd/bookmark/checkpoint fixes | `docs/MONDIAN_PORT.md` | multi-asset/albums; PhotosFileProvider |
| Safari / WebKit | works | local HTTP page and PNG render (2026-12-16); hook writes `WebKitExperimentalUseGPUProcessForDOMRenderingEnabled=false` to MobileSafari's plist; HTTPS 200 measured with Wi-Fi up and USB fallback (2026-12-18) | `docs/UI_PERFORMANCE.md`; `docs/MONDIAN_WIRELESS.md` | autoplay/gesture policy documented; web content polish |
| Keyboard | works | full width, typing works (2026-11-21) | `docs/UI_PERFORMANCE.md` | — |
| Speakers / media | partial | audible (user, 2026-12-12); default cmdline now `mondrianaudioprobe=2 ... adspkeepgraph=1` (DSP graph owner; CPU TDM was spinning a core) and both amps lock at `0x0311` (2026-12-17); VirtualAudio restored 2026-12-18: unmuted `avplay-audio` 60/60 at `rate 1.0`, Safari video+audio plays with 0 `CRASH mediaserverd`, daily 41.6 C level 0 | `docs/MONDIAN_AUDIO.md` | max-volume / ear check of media audio |
| System sounds | partial | `1104` reaches the node on the daily boot via the UI-hook `__interpose` and a one-shot player spawned by a SpringBoard file watcher: `start io 2 at 48000 Hz` in +95..128 ms, first frames +121 ms, `PCM 256 frames`, 0 crashes, repeat works, idle cost is the poll only, 40.4 C level 0 | `docs/MONDIAN_AUDIO.md` | ear check of the click |
| Microphone / receiver | blocked | needs the LPASS SWR master and WCD938x | `docs/MONDIAN_AUDIO.md` | SWR master, then capture graph |
| Haptics | blocked | `0x4e=0xe0` (SoundWire); SPMI silent to the hand | `docs/MONDIAN_POWER.md` | SWR haptics DAC stream |
| Wi-Fi | works / partial | `0636` Apple80211 surface + ADT `wlan` node: wifid scans and joins WPA2-PSK, DHCP/ARP/TCP/DNS and HTTPS 200 measured; `0650` keychain keeps the saved password across reboot and toggle; `0659`/`0660` cap the bundle log and idle loop; mutex re-entry fixed; `0662` moves the MSI target off the REO head pointer, removing the malformed RX MSDU/`invalid buf_id` storm; static route with `PrimaryRank Last` works and falls back to USB; latest daily boot auto-joined the saved network, DHCP `192.168.1.191`, HTTPS 200 bytes 577, 0 RX warnings at 39.7 C level 0; `0683`/`0684` add the RDDM telemetry and a diagnostic WMI force-hang trigger: measured `firmware crashed: MHI_CB_EE_RDDM`, SMMU `fsr 400 far 8200e1`, 16 WMI ids, `reset_work` reloading `amss.bin` and the link returning to 1 with frames growing (2026-12-19) | `docs/MONDIAN_WIRELESS.md` | live group rekey, sleep/wake retention |
| Bluetooth | partial | LE scan and PC-initiated pairing; `0677` gives VSC `0xfce2/0x0d` 8 data bytes and `0x2d` 4, ending the `bluetoothd` SIGABRT after `0xfce2/0x0d` (measured: `vsc e2/0d answered`, 0 `CRASH bluetoothd`, replacement daemon scans on); 30-minute screen-on scan run (2026-12-19) kept `bluetoothd` pid 293 with 0 exec/exit/crash and inquiry active, 40.4-40.8 C; Windows pairing `AlreadyPaired`; paired-device persistence and A2DP open | `docs/MONDIAN_WIRELESS.md` | apollo daemon fixes, higher baud |
| Sleep / wake | broken | no suspend, no wake sources | `docs/MONDIAN_POWER.md` | IOPM idle overflow fix, then suspend plan |
| Battery / charging | works (read) | `0669` serves `PMIC_RTR_ADSP_APPS` with 4x1 KiB intents: 28-byte enable answered, properties 4/7/9/13/16/17/18/status/USB answer in 1-7 ms; real 100%, 4444 mV, current ±mA, 38.9 C, 22 cycles, design 5160/full 4746 mAh; VADC stays as fallback | `docs/MONDIAN_POWER.md` | charger control (property SET), user plug/unplug check |
| Thermal | works | `0635` four steps 76/80/84/88 C (3/5, 1/2, 2/5, 1/4 rows, two-row floor), one-step release with hysteresis; first step raised from 72 C after the 2026-12-17 A/B; idle 62.3-63.0 C level 0 on the 14:45 image (60 Hz trickle timing + 285 MHz GPU + double buffer; was ~70 C) | `docs/MONDIAN_POWER.md` | drag-under-load temperature; sensor calibration |
| Sensors | blocked | ALS, IMU, proximity, compass behind SLPI/SSC | `docs/ANDROID_VENDOR_MAP.md` | start SLPI, HID shape from redfin |
| Video | partial | `0420` dual-SID SMMU (`0x2180`+`0x2187`), Bank 0/Bank 1, streaming: 128x128 1/1 and 60/60 (`data=24576`), 320x240 6/6 (`data=147456`), 1280x720 3/3 (`data=1413120`, bigger slots + 512 KiB SMMU table), `/dev/mondrian-video` probe capture and streaming decode service (720p 3/3 via `tools/mondrian-video-stream.c`, 2026-12-17); `0673` display alignment dictionaries and plane row stride remove `-11819` (`avplay` 60/60 frames with the software fallback); `venusd` listens on `/private/var/tmp/venusd.sock`, the plugin connects and Venus delivers 60/60 frames `1280x720 420v` to `avplay` (`60 frames in 12.0 s`, exit 0; `0674` moves the window map/zero to worker start, first frames by `t=1.0`); Safari plays the 720p HEVC MP4 in HTML5 `<video>` on the daily image through the software decoder (no extra node, 0 crashes, 44.3 C after 18 s); `0678` clears the SMR/PAS teardown state and `0679` keeps Venus power/SMMU/firmware up across sessions; full 720p HEVC hardware playback in Safari works after tapping play (sessions of 60 frames each, 3 `reusing powered Venus`, 0 resets/crashes/fence, 41.2 C after); `0680` moves the window after the UC region to `0xaca00000..0xb7000000` (166 MiB: 8 x 4 MiB DPB/RAW, 24 MiB COMV per bank, 16 MiB BIN) and `venusd` stops at kernel EOF: `avplay` decodes 1920x1080 and 1080x1920 60/60 in 6.0 s (exit 0, `raw=3133440`/`3317760`), and Safari plays the 1080p HEVC MP4 through hardware with looped 60-frame sessions, 0 crashes/fence and 44.7 C after; `0681` cuts the close drain to 20 quiet ms: session opens read 0-1 ms, no `DecodeFrame blocked >500 ms (send)` lines, loops keep their 2.0 s period, 0 HFI errors, 48.2 C level 0 after the run | `docs/MONDIAN_VIDEO.md`; `docs/MONDIAN_AUDIO.md` | user ear check of media audio; Safari blocks unmuted autoplay (policy; muted autoplay works) |
| Camera | blocked | CCI reads 0/0; `0637` votes `pm8350c_bob`/`ldoc9`/`ldob2` and the bus stays 0/0 | `NOTES.md`; `docs/ANDROID_CAPTURE.md` | user meter reading at the camera connector |
| Modem / mobile data | unknown | not started; `modem` FAT not stock since 2026-12-01 | `NOTES.md`; `docs/REFERENCE_PORTS.md` | separate project; user approval to restore FAT |
| Stability | partial | clean daily boot 2026-12-19: 0 `mediaserverd`, 1 `driverkitd`, 0 `AegirPoster` crashes or burning-CPU reports (provider device hook + vista dealloc skip + CLKUI `sharedDevice` fallback; was 12-36 poster crashes and a 56-65 C screen-on loop), 39.3-40.0 C home idle; `bluetoothd` 30-minute scan run clean on one pid; `bluetoothd` SIGABRT fixed by `0677`; partial daily soak 2026-12-19 stopped at 47/144 records (14 126 s): no panic or reboot, `pos` 1 654 840→8 707 761, Wi-Fi `link=1`, frames 5 512→30 257, temperature fell from 37.7 to 33.8-34.2 C level 0, unique crashes only the boot `driverkitd` plus one `pkreporter` SIGKILL at 11 048 s (`CRASH pkreporter sig 9 reason code 0x7`) | `NOTES.md`; `docs/UI_PERFORMANCE.md` | full 12 h soak; open subsystems |
| Security / DRM | limit | emulated key store, no passcode; no SEP, Touch ID, FairPlay, Apple Pay, App Store/iCloud | `docs/MONDIAN_WIRELESS.md` | declare, do not attempt |

### Work order by phase (2026-12-17)

1. **F0 — safety and truth.** Done: tools refuse `boot_b` (R10), 629
   patches apply (`tools/check-patches.sh`), `tools/check-agent.py` is
   green, donor research is in `UPSTREAM-TRIAGE.toml`. `boot_a` carries
   the current kernel since 2026-12-17 (flashed and verified by banner),
   so a normal power-on boots iOS directly and the flashed slot is the
   proven image, not a stale one.
2. **F1 — panel, heat, 120 Hz.** Stepped thermal policy `0635` at
   76/80/84/88 °C (first step raised 2026-12-17 after the A/B in
   `docs/MONDIAN_POWER.md`); GPU idle vote `0631`; direct scanout for the
   exact-size layer at `mfs>=4`. Open: drag-along judder is renderer
   frame production (81-102 swaps/s, present gaps to 148 ms, 22 submits
   a frame; `docs/UI_PERFORMANCE.md` item 11), the panel and tick stay
   at a constant 120 Hz (on-demand 120-to-60 switching is unmeasured),
   touch sampling above the part's roughly 100 reports/s needs the
   vendor scan-rate configuration, and the single-buffer scanout tear
   is still unattributed.
3. **F2 — UI clients.** Safari and Photos verified; the system
   wallpaper shows by default with no substitute (Pride on home/lock,
   live backdrop in App Library); the switcher renders cards from
   snapshots; Home icons repaint when a recycled `SBIconView` changes
   model and bundle-less icons clear to SpringBoard's own artwork
   (2026-12-17, `docs/MONDIAN_GPU.md`). Open: switcher drag smoothness
   (the F1 renderer cost) and the boot-logo pill (`0638` scrubs it in
   the present copy, but no scrub log line has been observed yet and
   its writer is unnamed).
4. **F3 — audio, microphone, haptics.** Blocked: the kernel IOAudio2
   devices exist with VirtualAudio live, but the WCD938x codec and the
   haptics DAC need the LPASS SWR master, and the LRA is an SWR slave
   with the SPMI peripheral space exhausted (`0x3f0` owner bits checked).
   Next step is a donor implementation (PongAudio, AudioReach in
   `docs/REFERENCE_PORTS.md`), not another boot.
5. **F4 — Wi-Fi and Bluetooth.** Apple80211 surface done in `0636`:
   scan, WPA2-PSK join, DHCP, TCP/DNS and HTTPS 200 measured; `0650` keeps
   the saved password across reboot and toggle, `0659`/`0660` keep the ring
   quiet, the nested-mutex halt is fixed, and `0662` removes the malformed
   RX MSDU/REO storm by moving the MSI target off `rdp[0]` (zero warnings
   in recent daily rings). The `MHI_CB_EE_RDDM` recovery and telemetry are now
   proven with `0684`'s diagnostic WMI force-hang trigger and callback dump;
   live GTK group rekey and sleep/wake retention remain open. Bluetooth `0677`
   ends the `bluetoothd` VSC abort, and the 30-minute scan run kept one
   `bluetoothd` pid without a crash; A2DP and paired-device persistence remain
   open. Details in `docs/MONDIAN_WIRELESS.md` and `NOTES.md`.
6. **F5 — energy.** Blocked: the battery percentage comes from the
   `battfix` cmdline mapping and PMIC GLINK fuel-gauge queries get no
   replies. There is no suspend path (no `IOPlatformSleepAction`, no
   PSCI SYSTEM_SUSPEND, GIC wake and CNTVOFF unhandled); `0666` fixes the
   IOPMrootDomain idle-timer overflow, and the SLPI/SSC sensors are not
   started.
7. **F6 — video and camera.** Kernel HEVC streaming decode is measured
   to 720p 3/3 through `/dev/mondrian-video`
   (`tools/mondrian-video-stream.c`, 2026-12-17); `avplay` decodes 720p HEVC
   through `venusd`/`ExampleIPB.videodecoder` (60/60 frames on a reused powered
   Venus after `0679`), and Safari plays the 720p HEVC MP4 both through the
   software decoder on the daily image and through the hardware Venus path
   after tapping play on the diagnostic image (60-frame playback sessions,
   reused powered Venus, no reset). `0680` adds the 1080p window
   (`0xaca00000..0xb7000000`): `avplay` decodes 1920x1080 and 1080x1920 HEVC
   60/60 on the reused powered Venus and Safari plays the 1080p MP4 in
   hardware. `0681` cuts the close drain to 20 quiet ms: session opens read
   0-1 ms, no `blocked >500 ms` lines and loops keep their 2 s period. Muted
   video-only autoplay works (seven 60-frame loops before any tap on the 0681
   boot). VirtualAudio restored (top of `docs/MONDIAN_AUDIO.md`, 2026-12-18)
   removes the `AQTapIONode` crash: unmuted `avplay-audio` plays 60/60 frames
   at `rate 1.0` and Safari's `videoaud.html` shows 1080p with the speaker
   control, 0 `CRASH mediaserverd`, daily 41.6 C level 0. Unmuted autoplay is
   Safari policy (`videoauto.html` stays at 0:00 with the play control and no
   `start io`; muted autoplay loops). Open: the speaker ear check.
   Camera: `0637` votes `pm8350c_bob`/`ldoc9`/`ldob2` and
   the CCI bus still reads 0/0; the next step is the user's meter
   reading at the camera connector.
8. **F7 — modem and close-out.** Not started: MPSS/IPA/QRTR from redfin
   as its own project. The `modem` FAT is not stock since 2026-12-01
   and restoring it needs the user's approval. Close-out still needs a
   combined soak, probe cleanup and the final `boot-proven-*` tag on a
   flashed image that reaches SpringBoard (the `0639` image flashed
   2026-12-17 is the current candidate).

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

Reads and writes work end to end (UFS → GPT → `darwin` → HFS). With the iOS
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

The default window server is the GLES injector (`mondrian_gpu_hook=1`):
Settings scrolls present 101-112/s and home page swipes 112-119/s with the
panel tick at 120 Hz; the Metal product measured about 53 fps
(`docs/UI_PERFORMANCE.md`). The panel is a single buffer copied by the CPU on
each swap. The black band and streaks that follow both renderers are not yet
attributed: two captures of the static corrupt screen are byte-identical, so
the scanout race is a hypothesis and source IOSurface coherence is the
alternative under test. `mfs=4` (`0410`) measured slower (68-71), so the copy
stays the default. `0302`/`0303` blank the panel on the power key, `0617`
defers a tap's blank to its release, and `0342` switches the panel with DCS
`0x28`/`0x29`. The board ships `mondrianfb_blank=0`: the driver's own idle
blank froze CoreAnimation because iOS never saw the display sleep
(`docs/UI_PERFORMANCE.md`, 2026-12-05). `0305` brightness and `0304` battery are
done. Sweet's display patches (`0056` throttled present, `0079` display power)
were superseded by this series' own panel work (`0085`, `0302`, `0303`,
`0342`), so no rebase is pending.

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
(`PART=darwin tools/flash-touch-firmware.sh ...`). Measured 2026-12-16: GPIO21
asserts low on contact and the line-gated read (`mondriantouchpoll=0`) delivers
physical touch (`irqregs` low count frozen idle, +942 for one held finger;
`docs/MONDIAN_TOUCH.md`). `0581` keeps the 10 ms poll as the default until a
latency/FPS A/B says otherwise.

### 5. The buttons and the battery

The shim reads the keys over SPMI; `0301` polls PMK8350 PON and PM8350
GPIO6 in the kernel and publishes both edges through `MondrianHIDButtons`.
`0304` publishes the pack level as an `IOPMPowerSource`; `0305` sends panel
brightness as a DCS long write. Charging is out of the AP's hands: the charger
is PM8350B's SMB5 behind `pmic_glink` on the ADSP. `0669` serves the ADSP's
`PMIC_RTR_ADSP_APPS` GLINK channel as a BATTMGR client and publishes the real
capacity, voltage, current, temperature, cycle count and design/full capacity
through the existing `IOPMPowerSource`; the VADC estimate stays as the
pre-ADSP fallback (`NOTES.md`, `docs/MONDIAN_POWER.md`).

### 6. USB

Done. The DWC3 gadget (`bsd/dev/mondrian_usb.c`, `usb=2`) enumerates as an ECM
Ethernet device at 192.168.7.2; udp/5141 drives the debug loop from
`tools/usb-ring.py` (see `README.md`). `0335` carries a read-only disk over `userdata` but keeps it out of
the descriptor (`DEPCFG` on 0x02/0x03/0x83 stalls); `usb=1` probes.

### 7. The apps

All 32 stock apps are installed and the staged set is empty (measured
2026-12-16). The install plan is `0628` (AKS returns the `ss` flags so the
first-unlock gate opens), `0629` (inject the hook into
`MobileInstallationHelperService`), the hook's fixes (recursive copy in place
of HFS+ clone mode, chown of the staged tree, `installApplication` returning
the LSRecord promise) and `0630` (`wfile` accepts spaces in the path). The
mask carries `0x1` (containermanagerd), `0x4000` (installd and helper) and
`0x8000` (installcoordinationd); `tools/boards.py` carries `52511`. Calculator
installs, its icon draws and it launches; the real bundle lives under
`/private/var/containers/Bundle/Application/813819CA-.../Calculator.app` while
`/Applications/Calculator.app` is the placeholder skeleton
(`docs/UI_PERFORMANCE.md`). Do not open the install gate on a flashed root: it
can consume staged bundles without installing them.

**Safari renders pages once GPU Process DOM Rendering is off (measured
2026-12-16).** WebKit asks for `w30r` (extended colour, 10-bit) surfaces and
`com.apple.WebKit.GPU` draws nothing when the GPU process owns DOM rendering
(`0379`/`0380`). The Gestalt interposer is a closed path
(`docs/REFERENCE_FINDINGS.md`). `CAEnableDeepFramebuffer=NO` in `backboardd`
made `com.apple.WebKit.GPU` create 8-bit ARGB surfaces (`fmt 0x42475241`,
1440x2622, bpr 5760) but the page stayed black, and the probe that remapped
`w30r`/`l10r`/`w30R`/`b3a8` to BGRA for WebKit processes was reverted. Setting
the experimental default `WebKitExperimentalUseGPUProcessForDOMRenderingEnabled`
to `false` in MobileSafari's container plist
(`/private/var/mobile/Containers/Data/Application/<uuid>/Library/Preferences/com.apple.mobilesafari.plist`)
made Safari render a local HTTP test page and its PNG image, with or without
`CAEnableDeepFramebuffer=NO`. Injecting `CFPreferences` into MobileSafari
crashed in CoreFoundation (`0393`), so the SpringBoard hook writes the key
directly before Safari starts (`/private/var/vm/mondrian-safari-domgpu` leaves
the default on for an A/B). The USB-host page at `http://192.168.7.1:8000/`
is opened through `/private/var/vm/mondrian-open`.

**Photos opens the empty Library (2026-12-16).** Four pieces are needed, all
in the hook now:

- **`assetsd` and `CPSharedResourcesDirectory`.** The daemon died in a spawn
  loop with `Returning NULL path from CPSharedResourcesDirectory for uid 501`
  (`Access to the photo library is not allowed until the photo library is
  obtainable` in MobileSlideShow), and later hit EMFILE. The lookup is
  `AppSupport.framework` `__TEXT+0x3998`: uid -> cached path dictionary -> the
  environment variable `IPHONE_SHARED_RESOURCES_DIRECTORY` -> `getpwuid(uid)`
  `pw_dir` -> NULL. `CPSharedResourcesDirectory` is not exported, so
  interposing it aborts dyld and the stock IPSW has no opendirectoryd. The hook
  sets `IPHONE_SHARED_RESOURCES_DIRECTORY=/private/var/mobile` in `assetsd`;
  `assetsd` logs `MONDRIAN ASSETSD: IPHONE_SHARED_RESOURCES_DIRECTORY=...`,
  stays alive and creates `Media/PhotoData/Photos.sqlite`.
- **The system library bookmark.** With no `PLLibraryBookmarkManager` entry for
  the system library, PhotoKit built `PXPhotoKitAssetsManager`'s data source
  with `numberOfSections 0` and MobileSlideShow aborted in PhotosUICore on
  `assetsDataSourceManager.dataSource.numberOfSections == 1`
  (`-[PXZoomableInlineHeadersDataSourceManager initWithAssetsDataSourceManager:]`).
  `PLLibraryBookmarkManager` asserts `PLIsReallyAssetsd`, so only `assetsd` can
  store the bookmark; `systemLibraryURLIfResolvable` is a
  `PLPhotoLibraryPathManagerCore` class method (not on
  `PLPhotoLibraryPathManager`). The hook, in `assetsd`, calls
  `+[PLPhotoLibraryPathManagerCore _persistSystemPhotoLibraryPath:]/private/var/mobile/Media/PhotoData`
  and `-[PLLibraryBookmarkManager _storeSecurityScopedURL:pathKey:]` for
  `/private/var/mobile/Media` under the `/var/mobile/Media` and
  `/private/var/mobile/Media` path keys. The data source then reports one
  empty section (0 assets) and the app opens its What's New screen, then the
  Library tab with `No Photos or Videos` (`out/photos-clean-final2.png`).
  `+[PHPhotoLibrary setSystemPhotoLibraryURL:error:]` from app/helper code
  answers `PHPhotosErrorDomain 5404` (`MissingEntitlements`), so the bookmark
  is the supported path here.
- **The checkpoint cache.** With no
  `/private/var/mobile/Library/Caches/Checkpoint.plist`, PhotoLibraryServicesCore
  blocked in `MCCopyCheckpointValue` waiting for `checkpointd` (running, never
  replies). `libMobileCheckpoint` considers the cache valid only when its mtime
  equals `/System/Library/CoreServices/Checkpoint.xml`; the hook now copies the
  XML into the cache with that mtime when `assetsd` starts (`MONDRIAN
  CHECKPOINT: cache seeded`), so a rebuilt root needs no manual staging.
- **Diagnostics kept out of the working path.** Swizzling
  `-[PLPhotoLibraryPathManager setOrCompareLibraryURL:]` ran an all-classes
  `objc_getClassList` walk from a PhotoLibraryServices worker while UIKit was
  starting and deadlocked in `px_photoLibrary`'s `os_unfair_lock` and
  UIFoundation's `dispatch_once`; `mondrian_pl_init_log` treated the
  `const char *name` argument as an `NSString` and crashed
  `+[PLPhotoLibrary newPhotoLibraryWithName:...]`. Both stay off unless
  `/private/var/vm/mondrian-photoprobe` exists.

**Photos import, tile and viewer (2026-12-16).** Importing one 800x600 test
image after the bookmark fix works when it runs in the MobileSlideShow
constructor, before the app flips into multi-library mode:
`PHPhotoLibrary sharedPhotoLibrary performChanges:` with
`PHAssetChangeRequest creationRequestForAssetFromImageAtFileURL:`
(`MONDRIAN SEEDPHOTO[...]: success 1 error -`; the hook gates it on
`/private/var/vm/mondrian-seedphoto`). The app's older background import
thread fails with `Calling single library mode API while in multi library
mode` once the flip has happened. The Library tile and viewer first drew black
even though the hook's surface held the picture (`MONDRIAN LAYER[...]: 800x600
as surface ... drew 49/49`): the hook's own `-contents` getter answered every
caller with the rebuilt CGImage, so QuartzCore's commit sent a picture and
backboardd created its own `fmt 0x0` surface and left it zero. Returning the
held surface to a QuartzCore caller (the same split
`tools/mondrian-layer-bridge.m` makes) makes the Library tile and the viewer
draw the four quadrants (`out/photos-grid-fixed1.png`,
`out/photos-viewer-fixed1.png`). `PhotosFileProvider` and Phone still fail.
`docs/REFERENCE_PORTS.md` records that `ios-apollo` also leaves `assetsd`
dying with SIGABRT.

**The app switcher's cards carry each app's own picture (2026-12-17).** The
switcher opens noninteractively on `SBMainSwitcherControllerCoordinator` with
`-activateMainSwitcherNoninteractivelyWithSource:animated:` (source 0,
animated YES, `B28@0:8q16B24`; a marker rename in
`/private/var/vm/mondrian-switcher` is the trigger). The kernel's exec hook
still logs `MONDRIAN EXECFAIL /usr/local/bin/snapshottool err 2`, but stock
16.7.16 has no `snapshottool` either: the card is the bridge's app snapshot.

The gaps that broke the card path after a fresh root:
- The app picture bridge (`0402`) is delivered by hand into
  `/private/var/vm/mondrian-layer-bridge.dylib`, and `glblob=1` did not carry
  it. A boot without that file silently injects no bridge (the ring says
  `stays clean, no bridge in /private/var/vm`), so SpringBoard and the apps
  have neither the app-side snapshot watcher nor the card substitution. `0634`
  now carries the bridge in the blob and writes it once at boot.
- Photos (MobileSlideShow) is claimed by the UI hook (mask bit `0x100`) rather
  than the app bridge, and its constructor returns through the probe branch
  before `load_gpu_test()` runs. The hook now loads the bridge for Photos
  early, so Photos writes its app snapshot on resign active and on a 2-second
  foreground timer (`APPSNAP com.apple.mobileslideshow drew 1 480x1067 png
  ...`).
- `bridge_snapshot_hooks` / `bridge_fbs_hooks` were gated behind the
  `mondrian-snap-probe` experiment marker. They are on by default now
  (`/private/var/vm/mondrian-snap-off` restores the old behaviour). SpringBoard
  then substitutes the app picture for the server snapshot
  (`CACHE patched com.apple.mobileslideshow XBApplicationSnapshotImage 480x1067`)
  and card layers get the filled picture (`CARD com.apple.mobileslideshow filled
  1080x2400`).
- The switcher's snapshot request can finish in SpringBoard before the app has
  handled `WillResignActive` and written its PNG, leaving the first-open card
  on the server's black placeholder. The bridge now writes the app PNG from its
  two-second main-queue timer while the app is active as well, so the first
  request finds an existing picture.
- Cards are matched to apps by the view chain, not request order:
  `SBAppSwitcherReusableSnapshotView.appLayout` returns an `SBAppLayout` whose
  `allItems[0]` is the `SBDisplayItem` (`bundleIdentifier`). The old
  request-order queue and its last-app fallback mapped Photos' picture onto
  other cards; both are gone, and a card with no bundle id or PNG keeps its
  cache/server image. The foreground app's page hosts a live
  `SBDeviceApplicationSceneView` (remote `CALayerHost`) over a populated
  `SBAppSwitcherReusableSnapshotView`; on this GLES port the remote host draws
  black. The bridge's half-second timer walks the visible switcher window and,
  for every page with both, hides the live `SBHitTestExtendedView` branch and
  sets the snapshot view hidden NO and alpha 1 (`SWLIVE hid live portal view`,
  `SWLIVE snapshot alpha 1`). The handoff is gated on
  `SBMainSwitcherControllerCoordinator.isAnySwitcherVisible` and the live view
  is restored (`hidden NO`) when the switcher is not presented: the switcher
  window is also visible during an app-open transition, and hiding the live
  portal there left every opened app black (`SWLIVE restored live portal
  view`).

The hook and the bridge both swizzle `-[CALayer contents]` in SpringBoard and
Photos. The bridge's getter wraps the hook's, and the hook rebuilt a CGImage
for every caller that was not QuartzCore; the bridge therefore received a
picture for the card surface, converted it into a second surface, and the card
drew black. The hook now hands the real surface to a
`mondrian-layer-bridge.dylib` caller too. With the fixes a normal boot draws
the Photos card from the app's own snapshot
(`out/switcher-live-final.png`, `out/ring-switcher-live-final.txt`, kernel
build of 2026-12-17), including the foreground Photos card, and Settings and
Safari keep their snapshots.

### 8. Video, HEVC and audio

`/dev/mondrian-video` streams captured NV12 frames to userland as a 32-byte
header plus pixels (`mondrianvideo=1`); `tools/mondrian-video-test.c` read the
three 1280x720 frames (`stride=1280 scan=736 size=1413120`) with changing Y
data. Without `mondrianvenus=1` it is a streaming decode service: ioctl open/
EOS/close, `write()` one Annex B AU (two BS slots in flight), `read()` NV12
frames; `tools/mondrian-video-stream.c` decoded the 720p 3/3 sample from a
userspace file. The node name passed to `devfs_make_node` is relative to
`/dev`; a full path makes the device unreachable (`ENOENT`).

`0420` decodes on `vpu20_4v.mbn` (2026-12-17): both non-secure SMMU SIDs
`0x2180` and `0x2187` route to the one context bank, the session releases
Bank 0 and queues Bank 1 after `SETTINGS_CHANGE`, queues empty DPB/raw buffers,
then sends `RESUME` and `DRAIN` on port 1. The 128x128 HEVC IDR sample returns
raw index 0 with `data=24576` (a full NV12 frame), `Y 4f 2a 4f 2a`, and an IDR
`PICTURE_TYPE`, then a `LAST` marker and a clean `pas shutdown(9)`. A 60-frame
128x128 stream splits into 60 Annex B access units, keeps two input buffers in
flight and decodes all 60 (`frames=60 expected=60`); one whole-file buffer
decodes only the first frame and queueing all AUs before `RESUME` fails with
`0x5000003`. The output stride/size comes from the first port change: 320x240 decodes 6/6
(`data=147456`, `stride=0x1800100/0x1800080`) and 1280x720 decodes 3/3
(`data=1413120`, `stride=0x50002e0/0x5000170`) with 8 x 1.5 MiB DPB/RAW slots,
8 MiB COMV per bank and a 512 KiB SMMU table. Details and the dual-SID reset
trap are in `docs/MONDIAN_VIDEO.md`; userspace VideoToolbox wiring comes next.

The ADSP authenticates and the graph plays (2026-12-04): the phone's own
`adsp.mbn` reaches PAS1 `rc=0`, the APM answers, and `adspkeepgraph=1` starts
the device graph with the stock ACF's four-slot TDM4S frame (4x32, slots 0/1,
SD1). The AW88261 pair locks (`0x0011` then `0x0311`) and the HAL's frames reach
the speaker; `0561`-`0563` restore the endpoint, keep the ACF's interface
registers and restart the pair on the first write, and `0564` logs the PCM peak
(`docs/MONDIAN_AUDIO.md`). The PRM clock vote is refused with this frame and is
not needed. The 2026-11-27 boot used the same frame; a December detour through a
two-slot I2S endpoint answered `apm speaker config` status=3.

The CPU-clocked frame is the default path (`adspnograph=1 adspsoft=1
adspsoftpcm=1` with `mondrianaudioprobe=2` first in `tools/boards.py`): it keeps
the node and the GLINK up without the graph. Its gate was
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
2026-12-04); the click is only -38 dBFS, so a lower amplifier mutes it. Later
controlled probes (system sound 1104 and real key taps, measured 2026-12-12)
never opened I/O, so system sounds are not routed yet
(`docs/MONDIAN_AUDIO.md`). The board cmdline also runs the CPU path without
`mondrianaudioprobe=2`, which leaves a default boot silent.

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

With `VirtualAudio.plugin` active, a HAL plug-in without a valid bundle id
crashes `mediaserverd` in `HALS_System::DeviceManagerCreated` (CoreFoundation
`+0x7ab64`, NULL sort key), and the aggregate's `HALS_MetaManager` hits the
same insert (`docs/REFERENCE_FINDINGS.md`). The root tweak disables VirtualAudio
because the aggregate route does not need it. The kernel-published IOAudio2
devices of `ios-redfin` are the donor alternative with VirtualAudio live.
Do not re-test UID, BundleID, ResourceBundle, open timing, the Bluetooth plug-in
or `/product/audio` (`docs/REFERENCE_FINDINGS.md`).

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
| `rd=ufsroot0 ufsrw=1 rootrw=1` | root on the `darwin` partition (`ufsroot=darwin`), writable |
| `cpus=8` | every core the tree has, which is seven: the X2, the three A710s and three of the A510s. The A510 at Aff1 0 runs the shim and is parked, left out of the device tree (PSCI `CPU_OFF` does not take it down on this TZ). `cpus=1` is the safe fallback |
| `launchd_unsecure_cache=1` | launchd accepts its job cache without AMFI |
| `wdt=-1 wdt_test=no_user_checkin` | no hardware watchdog, no userspace watchdog check-in |
| `mondrianfb_noconsole=1` | stop drawing kernel text over the GUI (panics are still drawn); the frame tick is a compile-time 120 Hz (`MONDRIAN_FB_REFRESH_HZ`), not a boot argument |
| `mondrianwifi=1` | run the W1 worker: PCIe0 rails, clocks, PHY and link, the BAR and SMMU windows, and the BHI/MHI probe. Without it no Wi-Fi hardware is touched (`docs/MONDIAN_WIRELESS.md`) |
| `mondrianwifistack=1` | hand the live link to the ath11k module (`0615`) instead of the hand-rolled W6 loader; the module's own `MONDRIAN WIFI` lines carry its progress and `wifistat` reads the BHI/MHI registers |
| `mondrian_gpu_hook=1` | bit 2 of `mondrian_ui_hook` hands `backboardd` `/private/var/vm/mondrian-inject.dylib` instead of the hook, the only configuration in which CoreAnimation can pick its GLES renderer (`0344`); without the blob backboardd is left alone |
| `glblob=1` | write the kernel's embedded GL, injector, UI-hook and app picture bridge (`0634`) dylibs into `/private/var/vm` at mount; `kern_exec` prefers them, so a userland change needs one kernel build, not a userdata flash |
| `mondrianunlock=1` | the hook unlocks the lock screen and re-requests it every minute |
| `mondrianautolock=86400` | writes the root's `SBLockScreenAutoLockTime`; a root flash loses the preference and iOS falls back to 30 s, which blanks the panel and disables the digitizer mid-test (measured 2026-12-03) |
| `mondriankeepawake=0` | the hook stops holding `UIApplication`'s idle timer down and installs the idle/wake hooks: Auto clamps to `mondrianautolock=N` or 120 s, lock sends IOMobileFramebuffer selector 102 input 0 (DCS 0x28 panel off, `0668`) and input wakes it back with 0x29. `tools/wsl/daily-image.sh` sets this to 0 so the daily phone auto-locks; diagnostic boots leave it at 1 |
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
