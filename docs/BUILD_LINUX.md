# Building the kernel without a Mac

XNU cannot be compiled natively on Windows: the kernel is a Mach-O image, and
the link needs Apple's `ld64` (`-image_base`, `-segaddr`, `-segment_order`,
`-alias_list`), Apple's `mig`, Xcode's `iig` for the DriverKit stubs, and the
macOS SDK headers. This document is the local, Mac-free path: **WSL2 + a Linux
Mach-O toolchain**. Two other paths exist and are not described here: the CI
(`.github/workflows/xnu.yml`) which needs no local toolchain at all, and
`tools/build-kernel-local.sh` on the macOS machine, which stays the reference
build.

Everything lives under `tools/wsl/`; the patch series and the staging scripts
are the same ones the Mac and the CI use, untouched. Moving an existing checkout
and its OpenCode session to this path is `docs/HANDOFF_WINDOWS.md`.

## One-time setup

In PowerShell (once per machine):

```powershell
wsl --install -d Ubuntu-24.04
```

In the Ubuntu shell, from the repository root:

```sh
sudo tools/wsl/apt-deps.sh          # clang, llvm, cmake, ninja, flex, bison, tcsh, ruby, libbsd
tools/wsl/bootstrap-toolchain.sh    # ~10 minutes, installs ~/.local/xnu-linux
```

`bootstrap-toolchain.sh` builds and pins (`~/.local/xnu-linux/versions.txt`):

| component | what it is for |
| --- | --- |
| cctools-port `ld64` | the kernel link; `ld64.lld` implements none of the six XNU-specific options |
| cctools `ar`/`strip`/`nm`/`otool`/`lipo` | GNU `ar` archives are rejected by `ld64`, which then drops the whole `.a` silently |
| `mig`/`migcom` (`bootstrap_cmds`, `cross_platform`) | Mach interface generation (it is not in cctools) |
| `iig` (Python) | DriverKit stub generator, replaces Xcode's |
| `xcrun`, `plutil`, `codesign`, `ditto`, `sw_vers` | shims for the tools xnu's makefiles call |
| `libhostcompat` | BSD calls the build-time tools need (`setmode`, `fcopyfile`, `swap_*`) |

The WSL2 checkout must be LF, or every `set -euo pipefail` fails with
`invalid option name` and no patch applies: `.gitattributes` pins `eol=lf`, so
a fresh clone is correct. On an existing checkout run `git config core.autocrlf
false && git rm -r --cached . -q && git reset --hard` once.

## Building

```sh
tools/wsl/build-kernel.sh                  # DEVELOPMENT, mondrian
KERNEL_CONFIG=RELEASE tools/wsl/build-kernel.sh
BOARD=sweet tools/wsl/build-kernel.sh
STAGE=hdrs tools/wsl/build-kernel.sh       # stop after make installhdrs
WORK=~/xnu-build tools/wsl/build-kernel.sh # move the tree and the fakeroot
```

The script fetches `xnu-8796.141.3`, resets the tree, runs the staging scripts
(libpthread, BearSSL, HFS), applies every patch of the board's series (183 for
mondrian, 81 for sweet) plus `tools/wsl/patches/`, assembles the fakeroot, runs
`make installhdrs`, builds `libfirehose_kernel.a` and then `make install`. The
kernel lands in `xnu/out/kernel.development.<board>`; the full log in
`xnu/out/kernel-linux.log`. A patch that does not apply stops the build instead
of producing a kernel missing it, which is the failure mode CI had with `0161`.

Nothing else survives. A run whose series hash differs resets and cleans
`$WORK/xnu` before replaying the series, so a driver edited there and never
exported to a patch is gone at the next series change; only `$WORK/local` is
copied back. Measured on 2026-11-11: the DSI command-DMA brightness driver
(`MONDRIAN BL`, `kMondrianFBSetBrightness`, the `mondrianbl` boot argument) and
the ring's debug commands (`bl`, `dcs`, `rd`, `dr`/`dw`, `bcb`, `smw`, `sr`/`sw`/
`si`/`sf`, `sa`, `blob`) lived only in that tree and are missing from
`xnu/patches-mondrian`, while `xnu/out/kernel.development.mondrian` still has
them. Export the tree's work to patches before the next build, and check
`tools/usb-ring.py`'s commands against the phone after it.

Caches (the xnu tree, the fakeroot, the object directory) live in
`~/.cache/ios-mondrian/xnu-linux`. Deleting `fakeroot/` forces a fresh
`installhdrs`.

Local inputs that are not in git go in `$WORK/local` (default
`~/.cache/ios-mondrian/xnu-linux/local`); the script copies every `*.h` there
into `bsd/dev` **after** applying the series, so a reset does not drop them.

A mondrian build needs `mondrian_gmu_fw.h`, made from a `gmu_gen70000.bin`.
The public linux-firmware copy is a valid input:

```sh
# git.kernel.org answers the plain URL with a bot check; the GitLab mirror serves the bytes.
curl -fsSL -o gmu_gen70000.bin \
  https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/qcom/gmu_gen70000.bin
sha256sum gmu_gen70000.bin   # b2d3f0e2a98fd6259ab9ffef16df63265542e6cc9a970d53d476e823d432042a
tools/gen-gmu-fw.py gmu_gen70000.bin "$WORK/local/mondrian_gmu_fw.h"
```

That copy is byte-identical to the firmware inside the kernel that boots: the four
blobs (`0x0` 476 B, `0x4000` 56492 B, `0x10007f98` 40 B, `0x10007fdc` 24 B) recovered
from the binary's `_mondrian_gmu_b0..b3` compare equal, so the public blob can stand
in for the phone's `/vendor/firmware/gmu_gen70000.bin`. The `xnu.yml` workflow
fetches and verifies the same file, so a CI kernel carries the firmware too.

**The workflow is disabled, and a mondrian kernel comes from the local build (2026-12-10).** Three
dispatches on `xNekom/ios-mondrian` were spent learning that its macOS arm64 runners are capacity
starved: two sat fifteen minutes and died with `The job was not acquired by Runner of type hosted`,
one built and failed on the series (which is what found the missing GMU header). Every dispatch mails
its failure, and a CI kernel would still lack the CP headers, so `tools/wsl/build-kernel.sh` is the
gate: it applies the same series and carries the four local headers. Re-enable with
`gh workflow enable xnu.yml -R xNekom/ios-mondrian` when an arm64 runner is free and a
header-less kernel is what the question needs.

The CP path wants `mondrian_cp_profile.h`, `mondrian_sqe_fw.h` and
`mondrian_zap_fw.h`. All of them are generated from the phone's own firmware and
from Qualcomm's open driver, so a Windows build needs no Mac for them:
`docs/MONDIAN_GPU.md`, "Local build inputs". Without the profile `0184` answers
the `mondrian_gpu_uc_*` surface with the inert fallback: the kernel links and
boots, but the GPU user client does nothing and `gpusubmit=1` has no CP to drive.

## What replaces what

| macOS | here |
| --- | --- |
| Xcode SDK / KDK | a fakeroot: `SDKROOT_RESOLVED` and `DSTROOT` are the same tree, filled by `installhdrs` |
| Xcode clang | host clang with `-target <arch>-apple-macos13.5` (`arm64` on these boards); `--ld-path` points the driver at cctools' `ld64` |
| SDK `usr/local/include/kernel`, `Kernel.framework` | `$FAKEROOT/usr/local/include/kernel`, `$FAKEROOT/System/Library/Frameworks/Kernel.framework` |
| `availability.pl` (AvailabilityVersions) | built from the same `macos-135` release as the xnu tag |
| libplatform headers | copied into `$FAKEROOT/usr/local/include` |
| `xcodebuild` for libfirehose | `tools/wsl/build-firehose.sh`: the one file the Xcode target compiles, plus two `mig` outputs |
| DTrace CTF tools | absent; xnu turns `DO_CTFMERGE` off when `ctfmerge` cannot be found, as in the CI kernel |

The kernel is compiled with `PLATFORM=MacOSX` and `XNU_TARGET_OS_OSX`, exactly
like the CI kernel, because the series is validated against that platform. The
page size (16 KiB on both boards) and the arch string (plain `arm64`: these
cores have no pointer authentication) come from the board's patch, not from the
host.

## Linux-specific code

The host-tool, kalloc, crypto, link-shim, iig and symbol-set changes are
`xnu/patches-mondrian/0294-mondrian-linux-build-gaps.patch`; each bullet
names the file it changes.

- `XCRUN`, `PLUTIL`, `PAX`
  and `HOST_CODESIGN` are hardcoded `/usr/bin` paths in `MakeInc.cmd`; `?=`
  lets the shims be used. macOS sees the same values.
- `tools/wsl/sdk/usr/include/TargetConditionals.h` — the kernel includes it
  from `osfmk/mach/message.h` and `OSMetaClass.h`. 938 uses of
  `TARGET_OS_OSX` mean a missing definition would silently select other code
  (an undefined macro is 0 in `#if`), so the values match the macOS build.
- `tools/wsl/shim/target-clang`, `host-clang` — the kernel target and the
  build-time tools (ELF) need different treatment: the kernel is told apart by
  its `-arch` flag and gets a Darwin target, the host tools lose `-isysroot`,
  `-mmacosx-version-min` and friends.
- `tools/wsl/build-firehose.sh` — builds `libfirehose_kernel.a` the way the
  Xcode target does: `mig` on `firehose.defs` (client) and `firehose_reply.defs`
  (server), then `firehose_buffer.c`. `os/firehose_buffer_private.h` is guarded
  by `#if OS_FIREHOSE_SPI`, so the installed copy in the fakeroot defines it;
  libdispatch compiles with that define and the kernel includes the same header.
- `tools/wsl/patches/0002-linux-kalloc-builtins.patch` —
  `__builtin_xnu_type_summary`/`_signature`/`_types_compatible` are Apple clang
  extensions for `kalloc_type`. Upstream clang has none of them, so the fallback
  reports data-only batches: the static asserts hold and the type-metadata fast
  paths (and their runtime checks) are gone.
- the SHA/AES macros in
  `arm64_isa_compatibility.h` use `qN` register names unless
  `__apple_build_version__` is new enough; upstream clang does not define it and
  its assembler rejects `sha256su0 q0, q1`.
- `bsd/pgo/profile_runtime.c`
  and libkern's C++ bootstrap reference Apple's compiler-rt profile helpers and
  `__cxa_atexit`; `osfmk/vm/vm_link_compat.c` provides empty versions.
- the DriverKit forwarder
  `IOUserClient::CreateActionKernelCompletion` is emitted by Apple's `iig` into
  the generated `.iig.cpp`, which the Linux `iig` leaves as a declaration.
- the symbolset and
  export/import check compares the kernel's symbol table with Apple's `.exports`
  lists; the Linux `iig` emits a different set of DriverKit `_Invoke` overloads
  and OSAction subclasses, so the check cannot pass. Symbol sets only feed kext
  linking, so the build takes the branch xnu already has for library builds.
- `config/Makefile` skips the
  sets in `config/Makefile`, but the Kcov and Kasan rules in `san/coverage` and
  `san/memory` also run from `config_all` and need `config/allsymbols`, which
  only the finished kernel produces. A clean build stops there before the
  kernel exists; those makefiles take the `xnu_libraries` branch too.
- `0395-mondrian-symbolsets-link.patch` - skipping the sets in
  `config/Makefile` is not enough: `makedefs/MakeInc.def` still lists
  `symbolsets.plist` in `LDFILES_KERNEL_ONLY` and asks `ld` for the
  `__LINKINFO` section, so a cache that never generated it dies at the link
  with `No rule to make target '.../symbolsets.plist'`. A cache that still
  carries the file from an older build hides it. `0395` drops both when
  `XNU_SKIP_SYMBOLSETS=1`.

## Verifying a build

```sh
file xnu/out/kernel.development.<board>           # Mach-O 64-bit arm64
"$HOME/.local/xnu-linux/cctools/bin/otool" -l xnu/out/kernel.development.<board> | head -40
grep -c 'Skipping patch' xnu/out/kernel-linux.log # must be 0
```

`__TEXT` must sit at the kernel link address for this platform
(`0xfffffe0007004000` with `PLATFORM=MacOSX` and `ARM_LARGE_MEMORY`, as the
`otool -l` output of a good build shows; the embedded layout uses
`0xfffffff007004000`) and the segments must appear in
`__TEXT:__DATA_CONST:__TEXT_EXEC:__KLD:...:__BOOTDATA` order; `otool -h` must
report `NOUNDEFS`. A kernel linked by `ld64.lld` would sit at `__TEXT` 0 with
every vtable slot off by 2^52, which prelink and kext binding then reject.

## Boot image and iOS root

The rest of the chain runs here too; `tools/mkiosroot.sh` has a Linux path:

```sh
python3 tools/remotezip.py IPSW_URL Firmware/all_flash/DeviceTree.d22ap.im4p research/ipsw-x/dt
python3 tools/adt.py unwrap research/ipsw-x/dt/Firmware/all_flash/DeviceTree.d22ap.im4p research/ipsw-x/d22ap.adt
python3 tools/mkadt.py shim/out/mondrian.adt --board mondrian
python3 tools/mkpayload.py xnu/out/kernel.development.mondrian \
    shim/out/mondrian.adt shim/out/payload.bin --board mondrian
BOARD=mondrian SMALL_SHIM=1 DTB=dtb/mondrian-live.dtb \
    shim/build.sh shim/out/payload.bin        # -> shim/out/shim-boot.img
sudo tools/mkiosroot.sh OS.dmg SystemOS.dmg AppOS.dmg ios16-root.img 16G
```

Build the shim in a shell that has **not** sourced `tools/wsl/env.sh`: its
cctools Mach-O `as` makes `aarch64-linux-gnu-gcc` fail with
`as: unknown host architecture`.

`apfs-fuse` is not packaged on Ubuntu 24.04: build
<https://github.com/sgan81/apfs-fuse> (needs `libfuse3-dev`). `lzfse` (for
`tools/adt.py unwrap`) and `hfsprogs`/`img2simg` are packages. The shim needs the
phone's own device tree (`DTB=`), or it builds a v3 image and the payload is not
found at boot.

## The iOS userland (dylibs and Mesa)

`mondrian-gl.dylib`, `mondrian-inject.dylib` and `libOSMesa.8.dylib` are iOS
dylibs built against the iPhoneOS SDK, not the kernel toolchain:

```sh
tools/wsl/bootstrap-ios-toolchain.sh   # libtapi, cctools' ld64 with TAPI, the SDK
source tools/wsl/env-ios.sh            # in a shell that is NOT using env.sh
tools/gpu/build.sh out/gpu
tools/mk-mesa-ios.sh
```

The SDK is a sparse checkout of `theos/sdks` (`iPhoneOS16.5.sdk`): headers plus
`.tbd` stubs, which is why ld64 needs libtapi. `env.sh` and `env-ios.sh` each put
an `xcrun` first in `PATH` for a different SDK, so keep the prefixes apart.

## Editing the root image without HFS+

WSL's kernel has no `hfsplus`, so the iOS root cannot be mounted here (and
`mkiosroot.sh` stops at its `mount -t hfsplus`). `tools/wsl/hfs-tool.sh` boots a
stock Ubuntu kernel in qemu and copies through an ext4 image (`mke2fs -d`):

```sh
tools/wsl/hfs-tool.sh setup                                  # once, ~120 MB of .debs
tools/wsl/hfs-tool.sh put ROOT.img /usr/libexec out/gpu      # dylibs into the image
tools/wsl/hfs-tool.sh get ROOT.img /private/var/vm/some.log logs/
```

The kernel mounts the root read-write (`rootrw=1`) and writes to it every boot,
so getting the image back onto the phone is the other half of the problem:
`fastboot flash userdata` rewrites all 15.5 GiB. `tools/wsl/push-root.sh` keeps
a base image of the partition and sends only the blocks an install changed:

```sh
tools/wsl/push-root.sh --save-base                        # dump + fsck, base.img
tools/wsl/push-root.sh --dylib out/gpu/mondrian-gl.dylib  # a few MB over adb
tools/wsl/push-root.sh --flash                            # whole partition, -S 64M
```

The base must be what the phone holds *now*. `/root/ios/base.note` records the
volume header it was taken from, and a push refuses when the live header
differs, because that means the phone booted and wrote to the volume: a diff
from an older base lands file data on blocks the volume now uses for metadata,
the loader reports the dylib as `not a mach-o file` and fsck finds the catalog
out of order. `--save-base` after every boot; the way back from a bad push is
the same dump plus `fsck.hfsplus -fy`. A successful push adopts its copy as the
new base, so repeated pushes need no dump. The diff push needs the phone in
recovery with adb; `--flash` is the only path when fsck had to repair the dump
(a diff cannot carry the repairs) and needs fastboot.

## Known gaps

- The `iig` shim's `*_Invoke` bodies are stubs; the DriverKit RPC path is unused here.
- No CTF section (DTrace type data), no kext symbol sets and no export/import
  check (`0006`/`0007`), and no kexts: the build produces the monolithic kernel
  only. The link itself still uses `all-kpi.exp` and `all-alias.exp`.
- The `iig` implementation is fetched at a pinned commit from
  `Allenwdk/xnu-linux-toolchain`; the rest comes from Apple's and
  Fabian/tpoechtrager's trees.
- A **mondrian** build needs `mondrian_gmu_fw.h`: `0177` uses
  `mondrian_gmu_blocks` without the `#ifdef MONDRIAN_GMU_FW` guard, so a tree
  without the header fails to compile. Nothing about it is Linux-specific: the
  local script refuses to start without it and `xnu.yml` fetches the public blob
  and generates it, so both carry the firmware. The CP path's three headers are
  the ones still local-only, and a CI kernel therefore links the inert user
  client (`0184`): measure a GPU-path change with the local build.
- The CP profile (`mondrian_cp_profile.h`) is also local and optional. Without
  it `0184` keeps the `mondrian_gpu_uc_*` surface inert; the kernel builds and
  boots, but there is no CP path for `gpusubmit=1` to drive.

## When it breaks

| symptom | cause and fix |
| --- | --- |
| `set: invalid option name` | CRLF working tree; see the LF note above |
| `xcrun: unable to find utility` | `$PREFIX` is stale; re-run `bootstrap-toolchain.sh` |
| `cannot find -lhostcompat` | same: the shims are copied on every bootstrap run |
| `Skipping patch .../00NN-` | the series does not apply to the pinned xnu tag; run `tools/apply-series.py` |
| `No rule to make target .../config/allsymbols` | the cached tree predates `0007`; delete `$WORK/.series-state` and rebuild |
| kernel built but wrong page size | the board's `0001` patch and `tools/boards.py` disagree |
| `Error reading sparse file` partway through `flash userdata` | `fastboot` here is `platform-tools/fastboot.exe` (a symlink in `/usr/local/bin`), so it cannot read `/root` or a `/mnt/c` cwd (UNC) and it re-chunks the sparse image itself: `-S` must exceed the image's largest sparse chunk (64 MiB in `backup/ios-root.simg`), so use `-S 512M` and a Windows path |
| `fastboot devices` empty while `usbipd list` still shows the bootloader | the USB link wedged after a partial write; power-cycle into fastboot (Vol-down + Power) and repeat the same command |
