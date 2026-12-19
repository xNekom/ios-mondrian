<div align="center">

# ios-mondrian

**Apple's iOS 16 userland on a POCO F5 Pro (Snapdragon 8+ Gen 1).**

`iOS 16.7.16` · `XNU 8796` · `SM8475 / Snapdragon 8+ Gen 1` · `16 KiB pages` · `GLES via Mesa/freedreno` · `dual boot with Android`

</div>

`ios-mondrian` runs the iOS 16.7.16 userland of the iPhone X on the **POCO F5
Pro / Redmi K60** (`mondrian`, Qualcomm SM8475). It is a fork of
[dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet), which targets
the Redmi Note 10 Pro (`sweet`, SM7150) and supplies the reference XNU patch
series, boot arguments and root-image tooling.

The kernel is Apple's open-source XNU (`xnu-8796.141.3`, the iOS 16
generation) with a board port for SM8475; `launchd`, `backboardd`, SpringBoard
and the stock apps are iOS's own. The phone dual-boots: iOS lives in the shim
in `boot_a` plus the `darwin` root partition, while Android keeps slot B
(`boot_b`, `super`'s `_b` partitions and its own `userdata`).

> [!WARNING]
> **Experimental bring-up, not a usable phone OS.** Many pieces are missing or
> stubbed and Apple's security model is mostly off. **Never write the shim or
> any other image to `boot_b`:** that is Android's only kernel. The partition
> rules are summarised under **Safety and partitions** below.

> [!NOTE]
> **Frozen (2026-12-19).** The iOS 27 work moved to the native HakiOS route
> (OpenDuet + `loader.efi` + `hakios-xnu-kernel`) in a separate device
> repository; this tree targets iOS 16 only. Changes here are limited to fixes
> that restore booting. The repository stays as the reference for the K60
> hardware facts measured here.

> [!IMPORTANT]
> **Not affiliated with Apple.** This is an independent educational and
> research effort, not endorsed by or developed with Apple Inc. Apple, iPhone,
> iOS, iPadOS, macOS and XNU are trademarks of Apple Inc. No Apple firmware,
> IPSW, filesystem image or other copyrighted Apple material is distributed
> here: you download and prepare those yourself. Only Apple's open-source
> releases (xnu, IOHIDFamily, libpthread, hfs) are used as source, under their
> own licences. Third-party components keep their own licences.

## 📊 Status at a glance

| Area | State | Snapshot |
| --- | --- | --- |
| Boot & dual boot | ✅ `works` | The shim in `boot_a` boots XNU from the HFS+ root in `darwin` and reaches SpringBoard; Android stays on slot B. |
| UFS & root filesystem | ✅ `works` | UFS 3.1 read/write on `darwin`; all 32 stock apps installed. |
| UI rendering & apps | ✅ `works` | Home screen, Settings, Control Center, app switcher and icons draw through the GLES (Mesa/freedreno) default; Calculator launches, Photos opens its Library and viewer with an imported asset, Safari renders local pages. |
| Fluidity, heat & panel | 🟡 `partial` / 🔴 `broken` | Page swipes run 92-119 fps and Settings scrolls 101-112 fps, but drag stalls, idle heat and a persistent black band/streaks on the panel remain open. |
| Touch | ✅ `works` | Goodix on SPI drives taps, swipes and home/switcher gestures; latency polish and true 480 Hz reads are open. |
| Wi-Fi | 🟡 `partial` | `wifid` starts, Settings scans and joins WPA2-PSK, and `configd` completes DHCP; saved-network keychain, RX warning flood, an ICMP/TCP round trip and sleep/wake are open. |
| Bluetooth | 🟡 `partial` | LE scan and PC-initiated pairing; no A2DP and `bluetoothd` aborts. |
| Audio | 🟡 `partial` | The speaker path plays (DSP graph default, CPU TDM fallback); system sounds are not routed, microphone/haptics need the LPASS SWR master, and `mediaserverd` crashes. |
| Video | 🟡 `partial` | Kernel HEVC streaming decode up to 720p through `/dev/mondrian-video`; the userspace VideoToolbox bridge is open. |
| Power, thermal & sensors | 🟡 `partial` / ⛔ `blocked` | VADC battery estimate, manual brightness and stepped thermal policy work; sleep/wake is broken and SLPI/SSC sensors and charging are open. |
| Camera | ⛔ `blocked` | The CCI bus reads `0/0`; the next check is a meter reading at the camera connector. |
| Modem / cellular | ⚪ `unknown` | Not started. |
| Stability | 🟡 `partial` | The UI holds, but `mediaserverd` (2), `bluetoothd` (2) and `driverkitd` (3) crash per boot. |
| Security & DRM | 🔒 `limit` | Emulated key store, no passcode; no SEP, Touch ID, FairPlay, Apple Pay, App Store or iCloud. |

The full acceptance matrix — one row per subsystem with evidence, source and
next step — is in [`docs/MONDIAN_PORT.md`](docs/MONDIAN_PORT.md). Measured
hardware facts and the traps already paid for are in
[`NOTES.md`](NOTES.md). Active work is fluidity, touch latency and heat.

## 🧱 How it boots

```text
ABL (stock Xiaomi bootloader, unlocked)
  -> shim image in boot_a, or a volatile boot
     -> shim: own MMU setup, reads the live device tree, unpacks the LZ4 payload
        -> XNU (xnu-8796) + generated Apple Device Tree + boot arguments
           -> UFS 3.1 host -> GPT -> HFS+ root in darwin
              -> dyld + shared cache -> launchd -> daemons -> backboardd + SpringBoard
```

There is no serial port (the debug UART is wired as SPI on these boards). The
kernel paints its console into the framebuffer the bootloader leaves —
1440x3200 at `0xb8000000` on mondrian (120 Hz tick), 1080x2400 at `0x9c000000`
on sweet (30 Hz) — and keeps the whole log in a 4 MiB ring at the end of the
root partition (`darwin` on mondrian, `0096`). The ring is written from the
UFS path, so a boot reset before userland writes leaves the previous ring:
unchanged is not proof of failure.

## 📱 Boards

The shim, the Apple Device Tree builder and the payload packer take a `--board`
argument. The numbers live in [`tools/boards.py`](tools/boards.py) and, for the
shim, in [`shim/board.h`](shim/board.h); change both together (CI check `R06`).

| Board | Phone | SoC | Page size | Kernel series |
| --- | --- | --- | --- | --- |
| `sweet` | Redmi Note 10 Pro | SM7150 / Snapdragon 732G | 16 KiB | [`xnu/patches/`](xnu/patches/) |
| `mondrian` | POCO F5 Pro / Redmi K60 | SM8475 / Snapdragon 8+ Gen 1 | 16 KiB | [`xnu/patches-mondrian/`](xnu/patches-mondrian/) |

The shim prints what the bootloader says about the phone, so the board table
can be corrected from the device instead of guesswork:

```text
FACT memory reg0 0x0 0x80000000
FACT reg /soc/intc 0x17100000 0x10000 0x17180000 0x200000
FACT reg /soc/ufs_mem 0x1d84000 0x3000
```

```sh
python3 tools/mkadt.py mondrian.adt --board mondrian --facts facts.txt
```

## 🚀 Quick start

You need an unlocked phone, a Linux host (or WSL2) for the iOS root image, and
a host that can build the kernel. The hosted GitHub workflow is disabled, so
build locally: [`tools/wsl/build-kernel.sh`](tools/wsl/build-kernel.sh) on
Windows/WSL2 or [`tools/build-kernel-local.sh`](tools/build-kernel-local.sh)
on macOS. Setup for the Linux/WSL2 toolchain is in
[`docs/BUILD_LINUX.md`](docs/BUILD_LINUX.md).

### 1. Back up and collect the stock DTB

Back up the calibration data (`persist`, `modemst1`, `modemst2`, `fsg`, `fsc`,
`boot`, `dtbo`, `vbmeta`) from rooted Android or an EDL tool, and keep the copy
off the phone along with the complete stock fastboot ROM for this exact model.
`.gitignore` already excludes `backup/`, `dtb/` and `recovery/`.

```sh
python3 tools/unpack_bootv2.py backup/boot.img dtb/boot_unpacked   # -> dtb/boot_unpacked/dtb
```

The shim reads addresses from the live device tree the bootloader passes. The
boot image also embeds the phone's own DTB (`dtb/mondrian-live.dtb`) so ABL
patches `/chosen` for the appended payload; without it the image is header v3
and the payload is not found.

```sh
adb pull /proc/device-tree /private/tmp/mondrian-dt                # in a recovery
python3 tools/dtdump.py --build /private/tmp/mondrian-dt --out dtb/mondrian-live.dtb
```

### 2. Build the kernel

The build fetches `xnu-8796.141.3`, resets the checkout, stages the pinned
open-source libpthread, HFS and BearSSL sources, and applies the board's series
in order. A patch that does not apply fails the build instead of producing a
kernel missing it.

```sh
tools/wsl/build-kernel.sh        # Windows/WSL2, mondrian (BOARD=sweet for sweet)
tools/build-kernel-local.sh      # macOS reference build
```

The kernel lands in `xnu/out/kernel.development.mondrian` (or `.sweet`). To
check a patch before spending a build, [`tools/apply-series.py`](tools/apply-series.py)
applies a whole series to a fresh tree in seconds; [`tools/xnu-cc.py`](tools/xnu-cc.py)
replays the compile command of one file from a previous log. See
[`xnu/README.md`](xnu/README.md) and
[`xnu/patches-mondrian/README.md`](xnu/patches-mondrian/README.md).

### 3. Build the iOS root image

Download the iPhone X (iPhone10,3) iOS 16.7.16 (20H392) IPSW from Apple
yourself. Extract its `OS.dmg`, `SystemOS.dmg` and `AppOS.dmg` (names in
`BuildManifest.plist`), then on Linux with `apfs-fuse`, `hfsprogs` and sudo:

```sh
tools/mkiosroot.sh OS.dmg SystemOS.dmg AppOS.dmg ios16-root.img 16G
sudo fsck.hfsplus -fy ios16-root.img
sudo mount -t hfsplus -o loop,force ios16-root.img /mnt/iosroot
sudo python3 tools/ios-root-tweaks.py /mnt/iosroot
sudo umount /mnt/iosroot && sudo fsck.hfsplus -fy ios16-root.img
img2simg ios16-root.img ios16-root.simg
```

`mkiosroot.sh` builds one case-sensitive HFS+ volume with the OS, both
cryptexes, dyld cache links, the system keybag and the log directories launchd
expects. `ios-root-tweaks.py` applies the bring-up changes (skip Setup, seed
activation, drop daemons that need missing hardware, disable slow-app
watchdogs); its header explains each one.

The device tree builder copies `/product` from the real iPhone X device tree,
which MobileGestalt needs. Extract it once without downloading the whole IPSW:

```sh
python3 tools/remotezip.py IPSW_URL Firmware/all_flash/DeviceTree.d22ap.im4p research/ipsw-x/dt
python3 tools/adt.py unwrap research/ipsw-x/dt/Firmware/all_flash/DeviceTree.d22ap.im4p research/ipsw-x/d22ap.adt
```

To edit an existing root from WSL, where the kernel has no HFS+ driver, use
[`tools/wsl/hfs-tool.sh`](tools/wsl/hfs-tool.sh). macOS mounting and dyld
cache patching are covered in [`docs/HANDOFF_MACOS.md`](docs/HANDOFF_MACOS.md).

### 4. Build the boot image

On Windows/WSL2 the helper builds the payload and boot image in one shot from
`xnu/out/kernel.development.mondrian` and `dtb/mondrian-live.dtb`:

```sh
tools/wsl/image.sh
```

For explicit control (or macOS):

```sh
python3 tools/mkadt.py shim/out/mondrian.adt --board mondrian
python3 tools/mkpayload.py xnu/out/kernel.development.mondrian \
    shim/out/mondrian.adt shim/out/payload.bin --board mondrian
BOARD=mondrian SMALL_SHIM=1 DTB=dtb/mondrian-live.dtb \
    shim/build.sh shim/out/payload.bin   # -> shim/out/shim-boot.img
```

`--board sweet` and `BOARD=sweet` do the same for the reference phone. Boot
arguments come from `Board.cmdline` in [`tools/boards.py`](tools/boards.py)
(explained in [`docs/MONDIAN_PORT.md`](docs/MONDIAN_PORT.md)); `mkpayload.py`
enforces the 607-byte userland limit and refuses a mondrian image without
`usb=2`.

### 5. Boot, install and read the log

```sh
tools/phone-boot.sh                    # volatile boot; writes no partition
tools/flash-root.sh ios16-root.simg    # iOS root (darwin); asks first
tools/deploy-userspace.sh              # put the runtime back in /private/var/vm

fastboot getvar current-slot           # must be a
fastboot flash boot_a shim/out/shim-boot.img
```

A root flash wipes `/private/var/vm`, which holds the runtime files (Metal
runtime, Turnip, the UI hook and the stock wallpaper copies); run
`deploy-userspace.sh` afterwards in one pass. It also overwrites the touch
firmware stored in the 64 blocks in front of the log ring at the end of
`darwin`: if touch answers nothing (`bad firmware blob` or `no firmware, no
reports` in the ring), restore it from a recovery with adb using
`PART=darwin tools/flash-touch-firmware.sh goodix_firmware_m11a.bin`
(`PART` defaults to `darwin`).

`fastboot --set-active=a` boots iOS; `--set-active=b` boots Android. **Never
write `boot_b`.** The recovery is reached with `fastboot reboot recovery`
(slot B's kernel plus `recovery_b`'s OrangeFox ramdisk); `adb reboot
bootloader` returns to fastboot.

With `usb=2` the kernel runs a USB gadget: [`tools/ios-usbnet.sh`](tools/ios-usbnet.sh)
brings the link up at `192.168.7.1` and streams the live console;
[`tools/usb-ring.py`](tools/usb-ring.py) dumps the ring, photographs the panel,
injects input and reboots to the bootloader; [`tools/phone-log.sh`](tools/phone-log.sh)
reads the ring through recovery. A rebuilt hook needs no kernel rebuild:
[`tools/build-mondrian-ui-hook.sh`](tools/build-mondrian-ui-hook.sh) builds it,
and [`tools/install-ui-hook.sh`](tools/install-ui-hook.sh) or
[`tools/deploy-userspace.sh`](tools/deploy-userspace.sh) installs it.

For the iterative device loop, [`tools/wsl/cycle.sh`](tools/wsl/cycle.sh) builds,
boots from RAM, proves which kernel answered and runs ring commands in one
call; [`tools/wsl/cycle-userspace.sh`](tools/wsl/cycle-userspace.sh) does the
same for userspace-only changes. Read [`AGENTS.md`](AGENTS.md) before driving
the phone.

## 🛡️ Safety and partitions

The boot chain is Qualcomm firmware below the Android images: `xbl` →
`xbl_config` → `abl` → `tz`/`hyp`/`uefisecapp`/modem. A bad image there cannot
be repaired by the OS or fastboot; only EDL with an authorized Xiaomi account
brings it back. Everything this port writes lives above that chain, where the
stock fastboot ROM can restore any image.

| Partition | Role | Rule |
| --- | --- | --- |
| `boot_a` | Shim (iOS boot) | iOS slot; `fastboot --set-active=a` boots it. |
| `boot_b` | Android kernel | **Never write here.** The shim here deletes Android's only kernel. |
| `darwin` | iOS root (HFS+) | Written by the root-flash tool, which asks first; the tail holds the log ring and touch firmware. |
| `userdata` | Android data (f2fs) | Android's; not the iOS root. |
| `vendor_boot` | Supplies the live device tree the shim reads | Dump and verify by SHA256 before any write. |
| `misc` | A/B boot-control block (BCB) | Wrong content only selects the wrong slot; `fastboot --set-active` fixes it. |
| `recovery_b` | Kernel-less OrangeFox ramdisk | Booted with `boot_b`'s kernel when a recovery is needed. |
| `init_boot` | Absent on this phone | — |

**Never written** (irreversible brick): `xbl`, `xbl_config`, `abl`, `tz`,
`hyp`, `uefi*`/`uefisecapp`, `modem*`, `persist` and every other low-level
image the stock ROM ships. **Read-only:** `vbmeta` and `dtbo` (verified boot and
device-tree delivery).

- **Prove a volatile boot first.** `fastboot boot` writes no partition; a bad
  image leaves the phone in fastboot. The root and `userdata` are recoverable
  on this test unit; `boot_b` is not.
- **Never build an image from guessed addresses.** `tools/boards.py` marks
  unmeasured fields provisional, and `mkadt.py` / `mkpayload.py` refuse a
  provisional board; `--allow-provisional` is the deliberate way past it. Feed
  the board table from a shim facts dump.
- **A mondrian image must carry `usb=2`.** With `usb=1` the gadget probe stops:
  no console ring, no control channel, and only the hardware buttons reach
  fastboot. `mkpayload.py` refuses a mondrian payload without it
  (`--allow-silent-boot` for a deliberate test).
- **Keep the 607-byte boot-argument ceiling.** iOS reads `kern.bootargs` into a
  608-byte buffer; one byte over aborts `watchdogd` in a launchd respawn loop.
- **Never pipe a build, flash or daemon.** Log to a file and read the exit
  status; a pipe dies of SIGPIPE or hides a fastboot failure.
- **A failed RAM boot can mark the slot unbootable.** `fastboot --set-active`
  resets the flag and writes no partition; `cycle.sh` retries this.

## 📚 Documentation map

| Topic | Start here |
| --- | --- |
| Port plan, hardware delta, acceptance matrix, work list | [`docs/MONDIAN_PORT.md`](docs/MONDIAN_PORT.md) |
| Port state, measured hardware facts, paid-for traps | [`NOTES.md`](NOTES.md) |
| Repository rules, checks, safety and development loop | [`AGENTS.md`](AGENTS.md) |
| XNU build and per-patch state | [`xnu/README.md`](xnu/README.md), [`xnu/patches-mondrian/README.md`](xnu/patches-mondrian/README.md) |
| Device map: reserved memory, partitions, SPMI, IPCC, modem FAT | [`docs/DEVICE_MAP.md`](docs/DEVICE_MAP.md) |
| TrustZone, hypervisor and secure world | [`docs/SECURE_WORLD.md`](docs/SECURE_WORLD.md) |
| ADSP bring-up and the SHM bridge | [`docs/ADSP_BRINGUP.md`](docs/ADSP_BRINGUP.md) |
| Audio: graph, amplifiers, PCM, media HAL | [`docs/MONDIAN_AUDIO.md`](docs/MONDIAN_AUDIO.md) |
| Wi-Fi and Bluetooth | [`docs/MONDIAN_WIRELESS.md`](docs/MONDIAN_WIRELESS.md) |
| Touch bring-up | [`docs/MONDIAN_TOUCH.md`](docs/MONDIAN_TOUCH.md) |
| GPU, boot time and frame cadence | [`docs/MONDIAN_GPU.md`](docs/MONDIAN_GPU.md) |
| UI performance, frame budget and crashes | [`docs/UI_PERFORMANCE.md`](docs/UI_PERFORMANCE.md) |
| CoreAnimation over GLES (EAGL injector) | [`docs/COREANIMATION_GLES.md`](docs/COREANIMATION_GLES.md) |
| Power, battery, heat, brightness and charging | [`docs/MONDIAN_POWER.md`](docs/MONDIAN_POWER.md) |
| Video and HEVC decode | [`docs/MONDIAN_VIDEO.md`](docs/MONDIAN_VIDEO.md) |
| Android reference capture and hardware map | [`docs/MONDIAN_REFERENCE.md`](docs/MONDIAN_REFERENCE.md), [`docs/ANDROID_CAPTURE.md`](docs/ANDROID_CAPTURE.md), [`docs/ANDROID_VENDOR_MAP.md`](docs/ANDROID_VENDOR_MAP.md) |
| Donor ports, findings and per-file licences | [`docs/REFERENCE_PORTS.md`](docs/REFERENCE_PORTS.md), [`docs/REFERENCE_FINDINGS.md`](docs/REFERENCE_FINDINGS.md) |
| Building on Windows/WSL2 without a Mac | [`docs/BUILD_LINUX.md`](docs/BUILD_LINUX.md) |
| Handoffs to macOS and Windows/WSL | [`docs/HANDOFF_MACOS.md`](docs/HANDOFF_MACOS.md), [`docs/HANDOFF_WINDOWS.md`](docs/HANDOFF_WINDOWS.md) |
| Booting the payload on QEMU | [`docs/QEMU_TESTING.md`](docs/QEMU_TESTING.md) |
| PAC / arm64e probe | [`docs/PAC_PROBE.md`](docs/PAC_PROBE.md) |

### Repository layout

| Path | What |
| --- | --- |
| [`shim/`](shim/) | Bare-metal boot shim (C + asm) packed as an Android boot image; `board.h` holds per-board constants, `console.c` the text console, `ufs.c` the read-only UFS probe and log viewer. |
| [`xnu/patches/`](xnu/patches/) | XNU patch series for sweet, plus staging scripts for libpthread, HFS and BearSSL. |
| [`xnu/patches-mondrian/`](xnu/patches-mondrian/) | XNU patch series for mondrian (see its README for per-patch state). |
| [`tools/boards.py`](tools/boards.py), [`shim/board.h`](shim/board.h) | Board table: MMIO, memory, CPU topology, page size, boot args (kept in sync). |
| [`tools/mkadt.py`](tools/mkadt.py), [`tools/mkpayload.py`](tools/mkpayload.py) | Generate the Apple Device Tree and pack kernel + ADT + boot arguments. |
| [`tools/build-kernel-local.sh`](tools/build-kernel-local.sh), [`tools/wsl/`](tools/wsl/) | Local kernel builds on macOS and Windows/WSL2. |
| [`tools/mkiosroot.sh`](tools/mkiosroot.sh), [`tools/ios-root-tweaks.py`](tools/ios-root-tweaks.py), [`tools/install-ui-hook.sh`](tools/install-ui-hook.sh), [`tools/deploy-userspace.sh`](tools/deploy-userspace.sh) | Build and populate the iOS root and its runtime files. |
| [`tools/phone-boot.sh`](tools/phone-boot.sh), [`tools/phone-deploy.sh`](tools/phone-deploy.sh), [`tools/flash-root.sh`](tools/flash-root.sh) | Volatile boot, boot-partition deploy and iOS root flash. |
| [`tools/usb-ring.py`](tools/usb-ring.py), [`tools/ios-log-pull.sh`](tools/ios-log-pull.sh), [`tools/ios-log.py`](tools/ios-log.py), [`tools/ios-crash.py`](tools/ios-crash.py) | Read and symbolicate the persistent kernel log, capture the panel and inject input. |
| [`tools/apply-series.py`](tools/apply-series.py), [`tools/check-patches.sh`](tools/check-patches.sh), [`tools/validate-repo.py`](tools/validate-repo.py), [`tools/check-agent.py`](tools/check-agent.py) | Apply, validate and check the patch series and repository rules. |
| [`tools/qemu-ios.py`](tools/qemu-ios.py), [`tools/qemu-triage.py`](tools/qemu-triage.py) | Host boots of the same payload on QEMU's `virt` machine. |
| [`tools/adt.py`](tools/adt.py), [`tools/remotezip.py`](tools/remotezip.py), [`tools/unpack_bootv2.py`](tools/unpack_bootv2.py), [`tools/dtdump.py`](tools/dtdump.py), [`tools/hfs-audit.py`](tools/hfs-audit.py) | IPSW, DTB and root-image helpers; `hfs-audit.py` checks what `fsck` does not. |

Not in git: partition backups, live device trees, recovery images, Apple
firmware, root images and build trees — no serials, calibration data or Apple
files.

## 🙏 Credits and licences

Built on Apple's open-source releases (xnu, IOHIDFamily, libpthread, hfs),
[BearSSL](https://bearssl.org),
[blacktop](https://github.com/blacktop)'s `darwin-xnu-build` and `ipsw`,
Qualcomm/Xiaomi's published Linux kernel sources for the hardware details, and
[OrangeFox Recovery](https://orangefox.download). iOS itself is Apple's and is
not distributed here.

The sweet half of this repository is the work of
[dipa-studio](https://github.com/dipa-studio); this fork adds the mondrian
(POCO F5 Pro) port on top of it. It also builds on HackiOS, ios-topaz,
OneiOS/iOSPlus10, UniXNU, the MIX Fold 2 Wi-Fi work and the Pixel 5 port.
[`docs/REFERENCE_PORTS.md`](docs/REFERENCE_PORTS.md) records what each donor
solves, its evidence and its licence.
