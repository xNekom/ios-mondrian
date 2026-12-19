# ios-mondrian — engineering notes

Port of [ios-sweet](https://github.com/dipa-studio/ios-sweet) to the **POCO F5
Pro / Redmi K60** (`mondrian`, Qualcomm SM8475 / Snapdragon 8+ Gen 1): Apple's
open-source XNU (xnu-8796, the iOS 16 generation) running the unmodified
iPhone X iOS 16.7.16 userland.

This file holds the state of the port and the facts that were expensive to
learn; the work list, the hardware delta and the partition rules are in
`docs/MONDIAN_PORT.md`. The upstream `sweet` port is the reference
implementation and is not re-described here: `xnu/patches/` is its record.

## State (2026-12-18)

- **Boot chain.** ABL → `fastboot boot` (or the `boot_a` image) → shim → XNU.
  The shim reads the live device tree, unpacks the LZ4 payload and jumps. The
  console draws into the splash framebuffer the ABL leaves at **0xB8000000**
  (1440x3200, stride 5760). Build with `SMALL_SHIM=1`; why is in the shim trap.
- **Fastboot, and the only way back to it.** `fastboot devices` answers in the
  bootloader's fastboot (power + volume down); fastbootd refuses `fastboot boot`.
  ABL allows seven `slot-unbootable:b:yes`; `fastboot set_active b` resets them.
  `tools/wsl/cycle-userspace.sh` now runs `fastboot --set-active=a` before its
  reboot, so host userspace cycles reset the retry budget instead of falling
  back to Android on `boot_b` after seven boots; marking the boot successful in
  the GPT (plan 2.4 option A) still needs approval and a GPT backup.
  From iOS the ring's `reboot` writes the BCB with raw blocks, then the PMK8350
  restart reason on its own thread, then PSCI; `hardreset` is that minus the
  HFS sync. ABL reads the reason, so a BCB alone boots the active slot, and a
  reset whose reason write stalls may land on the other slot. Both mappings that write
  needs -- IMEM and PMIC SDAM -- are taken at boot (`0466`, `0468`); doing
  either inside the reset deadlocked behind a wedged driver.

  **`boot` can be refused while `Sending … OKAY` prints:** require `Booting … OKAY` and no `FAILED`; `tools/wsl/flash-image.sh` checks the slot first.
- **Kernel.** Reaches `bsd_init` through `arm_init`, VM init, IOKit, scheduler and AMFI; GIC/vtimer fixes (`0116`, `0173`) are in the traps.
- **UFS, end to end.** Host clocked, NOP/QUERY answered, the LU woken, the GPT
  parsed, `darwin` located, HFS+ root mounted and `launchd` exec'd. `0398`
  grows the 16 GiB volume to the root partition (`darwin`, 65536 MiB in the
  dual-boot layout); the 4 MiB ring at the end of the partition stays outside
  it. The root partition is a boot argument (`ufsroot=`, `0059`); the dual-boot
  layout puts iOS on `darwin` and Android on `userdata`, with the ring and the
  touch blob following the root (`docs/MONDIAN_PORT.md`, "Dual boot").
- **USB, both directions.** `usb=1` probes the DWC3 the ABL leaves powered;
  `usb=2` runs the gadget: an ECM device at 192.168.7.2, control on udp/5141.
  `tools/usb-ring.py` dumps the ring, photographs the panel, injects input and
  reboots to the bootloader. `tools/ios-usbnet.sh` sets the host up, NATs the
  link and streams udp/5140; names resolve only once the hook publishes
  `State:/Network/Service/mondrian-usb/{IPv4,DNS}` in configd's store -- iOS
  never reads `/etc/resolv.conf`. A cold boot now enumerates: `0312` makes the
  DWC3 reset (PHY powered, PIPE clock from UTMI) and `0313` votes the eUSB2
  repeater's rails; it answers nothing on i2c5 even when powered, and
  `mondrianusbfallback=N` returns to fastboot. This core has one RX FIFO per
  OUT endpoint; depth 0 NAKs every packet (`GRXFIFOSIZ`, `DEPCFG`).
  **A bus reset leaves the gadget dead until a reboot** (measured 2026-12-03:
  `event 0x101` / `bus reset` and `event 0x201` / `connected, speed 0` in a
  loop, and replugging does not bring it back). The reset aborts the control
  transfer in flight and `SETEPCONFIG` drops ep0's queue, so the host's next
  SETUP completed into a branch that did nothing; `0534` waits for SETUP again
  right after `connect done` reconfigures ep0, which is the only point where
  the TRB survives. It is **not** the host, the audio path or the root:
  Windows' USB selective suspend off, `mondrianaudio=0`, `mondrianadsp=0` and a
  fresh `backup/ios-root.simg` all leave the same loop, and the ring shows
  `STARTTRANSFER` refused with status 1 (143 times in one boot) with three
  `SET_ADDRESS` and no SETUP answered after the first reset. The rails are
  **required**: with `usbrails=0` the host sees no device at all. The repeater
  is a red herring: the boot that enumerates also logs `i2c5 addr 0x4f no ack`,
  so it never answers and the gadget still runs. The bug is `0480`'s guard,
  which read `EUSB2_HS_PHY_COMMON0 == 0x09090909` as an unclocked bus and
  skipped `eusb2_init()` on every cold boot. That value is not noise: the
  register file is byte wide and `0x09` is `PHY_ENABLE|RETENABLEN` replicated
  across the read, the way a working boot reads `0x5c` as `0x90909090`. Without
  the init the PHY keeps its power-on defaults (APB closed, `FSEL_SEL` unset,
  the 38.4 MHz divider against a 19.2 MHz reference), so the pull-up still shows
  a connect while the high-speed path never comes up. `0536` skips only a
  floating bus (`0xffffffff`), the one state where a write hangs the AHB. With
  it the device stays on the bus (measured 2026-12-03, `1209:0001` present on
  the host for minutes, no reset), which is the first boot since `0480` that
  the gadget survives.
- **A missing `out/gpu/mondrian-gl.dylib` makes the kernel keep the old embedded hook.**
`tools/wsl/build-kernel.sh` only runs `gen-glblob` when both `mondrian-gl.dylib` and
`mondrian-inject.dylib` exist; with `mondrian-gl.dylib` absent the GL rebuild fails for
lack of the Mesa build outputs and the script prints no warning, so the header
`xnu/bsd/dev/mondrian_glblob.h` and the embedded hook stay from the previous build
(measured 2026-12-16: the hook's App Library substitute still logged `live backdrop, no
painted substitute` until the dylibs were restored and the header regenerated). Check
the header's timestamp and `MONDRIAN GLBLOB ... -> 0` before trusting a hook change.

**A `wfile` is not durable until it is read back.** The channel answered
  "23630248 of 23630248 bytes delivered" for `adsp.mbn` and the file was gone
  after the next reset (`still waiting (last read=-2)`), while a 68 KB binary
  written the same way survived. Verify with `usb-ring.py rf PATH 0 4` (the
  first four bytes: `ELF` for the firmware, the Mach-O magic for a binary)
  before rebooting, or the boot silently loses a 23 MB upload.
- **Clock and zone.** The PMK8350 RTC (SPMI PPID `0x61`) belongs to another
  processor (owner 4), so a write is refused, but it ticks (measured:
  1380590 then 1380595 five seconds later). `0315` seeds the date from
  `mondriantime=<seconds>` and `rtc set SECONDS` moves the running clock;
  the hook repoints `/var/db/timezone/localtime` and resets `NSTimeZone`.
  `0676` exposes the raw counter as `kern.mondrian_rtc` and a validated wall
  clock setter as `kern.mondrian_clock`. The SpringBoard hook requires two
  RTC reads one second apart to agree within 2 s (the first read after boot
  can be stale by thousands of seconds: 1376672 then 1381029), keeps
  `offset = wall - rtc` in `/private/var/mobile/Library/Preferences/`
  `mondrian-clock-offset`, updates it when NTP or `rtc set` changes the
  clock, and applies `rtc + offset` at boot before the fixed `mondriantime`
  build stamp stands. Measured after a 19:42 boot: kernel logged
  `MONDRIAN CLOCK: 1797619368 from the command line`, hook logged
  `MONDRIAN CLOCK: set 1797619724 from rtc 1381171 + offset 1796238553`
  (host time 1797619752 seconds) and the offset file survived the reboot.
- **iOS userland.** `0089` handles root-auth ENOTTY; launchd reaches 150
  processes and `0112` injects the UI dylib per daemon. `0090` adds WRITE(10);
  `DKIOCISWRITABLE` must agree or HFS disables writes. Settings, Messages and
  Safari launch; the VADC battery level works (`docs/MONDIAN_POWER.md`).
  All 32 stock apps are installed and staged bundles are empty (measured
  2026-12-16): the install chain is `0628` (AKS returns the `ss` flags), `0629`
  (the hook in `MobileInstallationHelperService`), the hook's HFS+ recursive
  copy, staged-tree chown and `installApplication` returning the LSRecord
  promise, and `0630` (`wfile` paths with spaces). Calculator launches; the
  app bundle is under `/private/var/containers/Bundle/Application/...`
  (`docs/UI_PERFORMANCE.md`). Photos still aborts: `assetsd` dies with
  `CPSharedResourcesDirectory` returning NULL for uid 501 and later runs out of
  descriptors (`EMFILE`); no `opendirectoryd` ships in the 20H392 IPSW.
- **Display and UI.** The home screen and Settings draw on the 1440x3200 canvas
  (120 Hz). The default window server is the GLES injector
  (`mondrian_gpu_hook=1`), measured at 92-119 fps on page swipes and 101-112 on
  Settings scrolls, against about 53 fps for the Metal product
  (`docs/UI_PERFORMANCE.md`). `0631` adds the GPU quiet-period vote: index 13
  (900 MHz) while work arrives, index 2 (285 MHz) after one second quiet, with
  the active vote raised again before the next submission (measured on a
  normal boot 2026-12-16). GX/IFPC collapse is still absent. The panel
  double-buffer prototype (`0633`) was built and booted but alternated frames
  and mixed captures; it was removed (measurement in
  `docs/UI_PERFORMANCE.md` item 10). The hook walks the HomeScreen window for
  `SBIconView`s and paints bundle artwork into its own tagged `UIImageView`;
  since 2026-12-17 it also repaints or clears that view whenever `setIcon:`
  hands the recycled view a different icon (before, a rebuilt layout left
  Health/Settings, Clock/Podcasts and Maps/News with each other's artwork).
  Bundles without a readable `AppIcon60x60@2x.png` (Calendar, Reminders,
  Wallet, Contacts, Calculator, Voice Memos) get no bundle artwork; the hook
  clears its view so SpringBoard's own icon shows. Canvas and icon geometry:
  1440x3200 panel and canvas at stride 5760, `UIScreen` 480.0x1066.7 pt at
  scale 3.00, `SBIconView` 64x78 pt, our artwork frame 64x64 pt, and the
  bundle PNGs are 120x120 px (the root has no @3x copies for these bundles).
  The panel's double buffer (`0645`/`0648`) is `mondrianfb_dbuf=1` (front
  `0xb8000000`, draw `0xb91a0000`): present copies a full frame to the back
  buffer and the tick flips SRC0 when START is clear; partial layers still
  write the front. The board default is still `mondrianfb_dbuf=0` until the
  glass A/B is seen on the phone.
  Since 2026-12-17 `0652` wakes the touch thread before the vsync clients and
  recovers a stuck contact; `0653`-`0655` cut the GPU submit writeback from
  386-669 us to 39-44 us idle / 71-73 us active (sync 28-44 us, 12-20
  buffers, no >256 KiB buffer) with 64 KiB freedreno heap blocks, a 64 KiB
  persistent upload BO, CPU-write marks, an 8192-buffer handle hash and 256
  fence slots (`gpusyncwrites=1` is in the board cmdline and needs the
  small-heap `libOSMesa.8.dylib` at `/private/var/vm/libOSMesa.8.dylib` on
  this phone; the 16 KiB variant measured 78-84 us / 28 buffers),
  `picture_read_flush()` removes the Control Center triangle glitch, and the
  compiled eagl default is the coalesced picture-read submit
  (`coalesce_reads = 1`; runtime digit 8 selects the uncoalesced A/B; same
  boot: 24-27 submits a frame and 4.2-5.1 ms of GL calls coalesced against
  39-42 submits and 7.3-10.2 ms). `0656` adds `hold`/`up` to the USB ring
  (`RLH1`/`RLU1`): a finger held mid-gesture so the slow panel capture can
  be taken. The focused Settings card is no longer black during the swipe
  (measured 2026-12-18): `bridge_fix_snapshot_image()` puts the bridge's
  cached app PNG (`bridge_app_image_for()`) on the card's
  `SBSwitcherSnapshotImageView` when the server's
  `XBApplicationSnapshotImage` differs or is blank. The snapshot container
  starts at alpha 0 and the live portal draws black here, so a visible
  switcher window with `alpha > 0.01` before presentation now runs mode 4 in
  `bridge_switcher_live_fix` (reveal the snapshot subtree, do not hide the
  portal); modes 1/2 hide the portal after the picture is ready and mode 0
  restores it. The held capture (`out/final-hold.png`) shows Settings on the
  moving card, and the settled card is clean (`out/final-post.png`). The
  stripes left around the card edges were the page shadow:
  `SBAppSwitcherPageShadowView -> SBFView` draws horizontal/vertical bands
  through CA's shadow/filter path (`out/static-a.png`); the bridge now hides
  that view (opt-out `/private/var/vm/mondrian-card-shadow`), leaving no
  bands (`out/noshadow2.png`). The user confirmed the glitch is gone with
  Settings; a smaller glitch remained with Photos; lag remains open.
  The 2026-12-18 drag run (`mondrianfb_dbuf=1 mjank=1 mondrianfb_fps=1`) read
  fps/present 103-115, panel 98-114/120, `copy avg 2.4 ms`, `gpuwait
  0-0.2 ms`, balanced `def 57 oth 57` and `flip 114`, with no swap gap over
  19 ms inside a swipe; the 50-100 ms gaps occur only at the host's
  finger-up/finger-down boundary between synthetic swipes. Remaining:
  Control Center/home blur scenes run a median 75-77 fps (Settings 120),
  the renderer still takes 22 submits a frame (2.5 ms inside them, 3.7 ms
  GL calls). The 2026-12-18 idle pass also removed the largest log writers:
  the Mesa `MONDRIAN DRM: map handle` line now needs
  `/private/var/vm/mondrian-drmlog`, hook CA counting is opt-in
  (`mondrianca=1` or `/private/var/vm/mondrian-ca` holding `1`), the
  per-call setup answers log once, and the two-second hook watcher starts
  only in SpringBoard, Spotlight, kbd and UIKit processes with the keyboard
  class scan gated; the ring rate fell from 2.1-3.4 KB/s to 1.1-1.2 KB/s with
  `mondrianfb_fps=1` still on, and idle stays 60-62 C level 0 with domain 1
  at 768 MHz on external power. `0660` sleeps the ath11k bundle worker 4 ms
  instead of 1 ms when idle (its traffic path still spins) and prints
  `bundle_status` every 2000 loops; the next boot auto-joined, got DHCP
  `192.168.1.214`, `tcp ... err 0`, DNS rc 0 and an HTTPS `status 200`. The
  Wi-Fi premap + log cap and the HTTPS / USB fallback checks are in item 2
  below. One boot of the final image (2026-12-18) halted the bundle just
  after `connect_done` with `bug at shim/src/lx_rt.c:118` (`lx_mutex_lock`
  on a mutex already held) and `module halted`, leaving en0 at 169.254.x;
  the next cold boot joined cleanly (`192.168.1.215`, HTTPS 200).
  `tools/wifi/fix-mutex-reentry.py` makes the single-executor shim mutex
  recursive (`struct mutex.depth`): the next boot logged `lx: mutex
  re-entered ... depth 2` right after `wifi connect_done result=0` and went
  on to HTTPS 200 instead of halting. The clean final cmdline without
  diagnostic lines settles at 0.5 KB/s of
  ring writes; its early-boot `vmd`/`bluetoothd`/`mediaserverd` spin (56.4 C)
  is cleared by the hook's one-shot reaper, and `0661` maps each core to its
  EPSS domain correctly so the X2 decays to row 1/20 (921 MHz) instead of
  sitting at the thermal row 12/20; the same boot idles at **36.5 C level 0**
  with HTTPS 200 (`docs/UI_PERFORMANCE.md` item 2). The intermittent boot GPU wedge
  (2 of 12 boots with the patched lib and `gpusyncwrites=1`; `gpusyncwrites=0`
  0 of 4 within chance: CP stops at the boot home-screen frame, fence gate
  waits ~240 submits then refuses everything with -5, panel left on a stale
  home frame). The held mapped BOs of a submit were named (pipe-control,
  bindless and shader BOs, untouched heap blocks), all legitimately
  GPU-written or marked on write, so no unmarked BO was identified and the
  cause stays open; a boot that looks glitched after `ring up` should be
  reset. A separate intermittent boot fault publishes no GPU service at all:
  on 3 of 12 boots the GMU stopped answering HFI after `hfi core` (`hfi
  vote r 0 cnt 0`, `hfi oob info 0x5`, `hfi hold r 0`), GX stayed unclocked
  (`gfx pwr clk 0x2`, `cp clock cntl readback 0x0`) and the UI ran on the
  non-Mesa renderer (`backboardd: no MondrianGPU ... stays iOS's`). The HFI
  queue is cacheable kernel memory and `hfi_send` rang the GMU doorbell
  before the cache clean (only `hfi_wait` flushed, after the doorbell);
  `0657` flushes the 16 KiB HFI buffer before the doorbell and 12 of 12
  boots then published the service and started the CP (9 of 12 before;
  3 failed this way).
  A warm-up-disabled libOSMesa (no A725/A730 compute dispatch;
  `tools/mesa/mondrian-no-warmup.patch`) ran 24 boots with no CP fence
  gate (21 with the CP started; the other 3 were the HFI fault), against
  2 of 12 boots wedged with the warm-up enabled. **Trap:**
  `tools/gpu/build.sh out/gpu` with no Mesa dir links
  `$HOME/libOSMesa*.dylib` (install name `/usr/lib/libOSMesa.8.dylib`), so
  the phone loads the stock libOSMesa; with `gpusyncwrites=1` that wedged
  five consecutive boots (`uc fence ... in 81000-88000 us` first).
  `build-kernel.sh` now passes `${MONDRIAN_OSMESA_DIR:-/root/osmesa-test}`.
  See `docs/UI_PERFORMANCE.md` item 15 and `docs/MONDIAN_GPU.md`.
  The App Library's lower-half streaks are the live `CABackdropLayer` blur on
  the GLES renderer, not the panel copy: at rest `fps 2` reads 0 panel changes.
  The hook no longer substitutes a staged wallpaper or App Library background
  by default (measured 2026-12-17: the new hook logs `live backdrop, no painted
  substitute`, no `stock PNG loaded`, and captures `out/wp-fix-home.png` /
  `out/wp-fix-applib.png` show the system Pride wallpaper on home/lock and its
  live blurred backdrop in App Library). The staged still, overlay and library
  substitute are debug opt-ins (`mondrian-wallpaper-fill`,
  `mondrian-wallpaper-overlay`, `mondrian-library-substitute`,
  `mondrian-cardblur`) and `deploy-userspace.sh` removes old triggers. The
  small pill below the Apple logo during boot (panel x 648 growing right,
  y 2126..2142, dark/grey/dark bands) is not the ProgressUI progress bar:
  hiding both backboardd PUI windows removed the logo and left the pill
  (measured 2026-12-17), and the GL place trace never saw its colours in
  the render target. `0638` scrubs it in the present copy when the band
  pattern is present; its writer is still unnamed. The single-buffer
  scanout tear remains unmeasured on the
  glass. AegirPoster's crash loop is fixed (2026-12-18): without the
  provider's NanoUniverse device hook it aborts on a nil uniform-buffer insert
  (`NSInvalidArgumentException`, 12 crashes per boot and still looping while
  idle: 19 execs and 58 crash lines in 2.5 minutes); with
  `/private/var/vm/mondrian-gpu-log` it replaces the device and traps in
  `-[NUNIAstronomyVistaView dealloc]`. `mondrian-metal-provider.m` now arms the
  device hook without that logging trigger and `mondrian_inject.c` skips the
  vista dealloc by default (`/private/var/vm/mondrian-wp-keep-device` and
  `mondrian-wp-keep-dealloc` restore the old paths for an A/B). A clean boot
  logs one `exec AegirPoster`, 0 poster crashes and only the driverkitd crash;
  the poster stays running. Its command buffer is still nil (`cb=0`) and the
  quad view paused (`docs/MONDIAN_GPU.md`). A second poster churn was the nil
  Metal resource manager device: `+[CLKUIMetalResourceManager sharedDevice]`
  returned nil, so `-[CLKUIMetalAtlas bind:slot:]` with a nil encoder never
  created or stored its texture, retried the same atlas while each attempt grew
  the process footprint, and at the jetsam limit looped in
  `CLKUIResourceManager ensureMemoryAvailable:` at ~81% CPU with the screen on
  (56-65 C). `mondrian-inject.dylib` now returns this port's bridged device from
  `+sharedDevice` when its own answer is nil; a daily boot with the home screen
  on logs one `exec AegirPoster`, 0 poster crashes, 0 burning-CPU reports and
  39.3-40.0 C level 0 (`docs/UI_PERFORMANCE.md` item 15).
- **Video.** `0420` decodes HEVC on `vpu20_4v.mbn` through PAS 9: the APPS SMMU must route both non-secure SIDs `0x2180` (mask `0x400`) and `0x2187` (pixel, mask `0x400`) to the same context bank; with only `0x2180` the first `DRAIN` starts pixel writes and resets the SoC. After `SETTINGS_CHANGE` it releases Bank 0 (BIN/COMV/NON_COMV/LINE by signature), echoes the source properties on ports 1 and 2, queues Bank 1 plus STAGE/PIPE, starts port 2, queues DPB and empty raw buffers (`data_size=0`), sends `RESUME(1, PAYLOAD_NONE)` then `DRAIN(1, PAYLOAD_NONE)`. Measured 2026-12-17: the 128x128 HEVC IDR sample returns raw index 0 with `data=24576` (one NV12 frame), `Y 4f 2a 4f 2a`, `PICTURE_TYPE` payload `1`, then a `LAST` marker and clean `pas shutdown(9)`. The 60-frame 128x128 stream decodes 60/60 when one access unit is one HFI bitstream buffer and two input buffers stay in flight: queue AU 0 before the port change, AU 1 before `RESUME`, refill on each returned `type=1` buffer and send `DRAIN` after the last AU. Queueing all 59 AUs up front fails `RESUME` with `0x5000003`; one whole-file buffer decodes only the first frame. `fw_min=7` needs 7 DPB/raw slots (8 are mapped). The output geometry also comes from the first port change: a 320x240 6-frame stream reports `res=0x14000f0`, aligns to 384x256 (`stride=0x1800100/0x1800080`) and returns `data=147456` for all 6/6 frames. The layout now supports 720p: 8 x 1.5 MiB DPB/RAW slots, 8 MiB COMV per bank, AUs packed at 4 KiB in the bitstream window, a 512 KiB SMMU table (canary at aux+0x80000), 70 MiB buffer window `0xa7800000..0xabe00000`; a 1280x720 3-frame stream reports `res=0x50002d0`, `stride=0x50002e0/0x5000170`, `data=1413120`, frames 3/3 (`docs/MONDIAN_VIDEO.md`). `0680` moves the window after the UC region to `0xaca00000..0xb7000000` (166 MiB, below the splash): 8 x 4 MiB DPB/RAW slots, 24 MiB COMV per bank, 16 MiB BIN, 4 MiB NON_COMV/LINE, 2 MiB PARTIAL/PERSIST; a 1920x1080 picture aligns to 1920x1088 (`raw=3133440`) and 1080x1920 to 1152x1920 (`stride=0x4800780/0x48003c0`, `raw=3317760`), both decode 60/60 in `avplay` (6.0 s), Safari plays 1920x1080 on the reused powered Venus, and the 512 KiB SMMU table fits the 166 MiB span. `venusd`'s frame reader must stop at kernel EOF: `read()` returns 0 bytes at EOS done, and resending the stale header duplicated the last frame and blocked EOS for 30 s; treating a zero-byte read as EOF fixes it (`client disconnected frames 60`). `0681` stops `venus_hfi_drain_log()` after 20 quiet ms at session close instead of the fixed 500 ms wait: Safari 1080p loops reopen in 0-1 ms with no `DecodeFrame blocked >500 ms (send)` lines, keeping the 2 s period (0 HFI errors, 48.2 C level 0). `mondrianvideo=1` retains filled raw slots and `/dev/mondrian-video` serializes them to userland as a 32-byte header plus NV12 (`tools/mondrian-video-test.c` read all three 1280x720 frames); `devfs_make_node` takes the name relative to `/dev` (a full path yields `ENOENT`, the `0518` trap). `mondrianvideo=1` without `mondrianvenus=1` runs the node as a streaming decode service: `MV_IOC_OPEN/EOS/CLOSE/GEOM`, `write()` of one Annex B AU (two BS slots in flight, blocking backpressure), and `read()` of NV12 frames from a four-slot ring (measured 2026-12-17: `tools/mondrian-video-stream.c` streamed the 720p 3-frame sample from a userspace file and read 3/3 frames). `tools/mondrian-venusd.c` and `tools/build-mondrian-vtvenus.sh` implement the `venusd` socket adapter and compile the donor `vtvenus` plug-in. `0673` publishes the display alignment dictionaries and the plane bytes-per-row at `+0x10` of the lock result (ios-redfin `0925`/`0927`): on the 0673 kernel `avplay` loads `ExampleIPB.videodecoder` and decodes 60/60 frames of the 720p HEVC sample (`-11819` gone, 0 `mediaserverd` crashes). On a diagnostic boot with `mondrianvideo=1` and the 2 MB `vpu20_4v.mbn`, `venusd` listens on `/private/var/tmp/venusd.sock` (uid 501 cannot bind in `/private/var/vm`), the plugin connects (`venusd session 1 open ... in 0 ms`) and the hardware path decodes the full 720p clip: `avplay` over 15 s prints `60 frames in 15.0 s` at `1280x720 420v` (exit 0), with `server: frame 0..59 ready` and `EOS at 60 AUs`/`DRAIN ack`. The first session took 5.8 s before the first frame (`DecodeFrame resumed after 5836 ms`, blocking in the kernel's window map/zero and Venus power-on); `0674` moves the window map/zero to `venus_server_thread` at worker start, and on the 0674 diagnostic boot `step: canary ok`/`server thread waiting for sessions` arrive before any OPEN, a 12 s `avplay` run reads `t=1.0 item=0.12 frames=4 new=4 1280x720 420v` and `60 frames in 12.0 s` (exit 0). `vtvenus.log` is created by mediaserverd in `/private/var/tmp` (a root-written 0755 file there cannot be appended by uid 501). Safari plays the same 720p HEVC MP4 in HTML5 `<video>` through the software decoder on the daily image (no `mondrianvideo`, `venusd` or plugin installed; `out/video-safari.png`, 0 crashes, 44.3 C after 18 s). With the diagnostic `mondrianvideo=1` + venusd + `ExampleIPB.videodecoder` path, Safari decodes frame 0, sends `EOS at 1 AUs` and closes; a second session resets the phone. `0678` clears SMR after S2CR in `venus_smmu_teardown()` and resets `venus_pas_accepted` after a successful shutdown, so the second session passes SMMU setup, but it then resets at `pas auth_and_reset`; the donor notes `auth_and_reset` unpowered resets the phone and `venusd` defaults its idle timeout to 0 (no full PAS shutdown between warm sessions). `0679` keeps power/SMMU/firmware and HFI system init up across sessions: `server: Venus powered and firmware loaded` once, `server: reusing powered Venus` on later sessions, leaving only the HFI session closed. Measured on the 20:59:27 diagnostic boot: 4 sessions in one boot (Safari frames 0-1, avplay 60/60 frames in 3.0 s, another Safari frame 0, one aborted client), 3 `reusing powered Venus`, 0 SMR mismatch, 0 `pas shutdown`, same boot banner, 0 crashes/fence gate, 49.0 C after activity. Safari's 1-2 AU EOS is its preview/poster decoder session (`FinishDelayedFrames` sends VD_EOS by design). After tapping play, Safari playback reused powered Venus and decoded full 720p hardware in the same boot: ring `out/ring-video-final.txt` has session 0 frames 1, session 1 frames 60 (`loop end rc=0 frames=60 acked=1 errors=0`), session 2 frames 1, session 3 frames 60, 3 `reusing powered Venus`, 1 `pas auth_and_reset`, 0 `pas shutdown`, 0 reset/crash/fence, 41.2 C after; `out/video-play-after2.png` at 00:00:00.000 and `out/video-now.png` at 00:00:01.967 show the frame advancing. With VirtualAudio parked in `/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin`, Safari's HEVC+AAC playback crashed `mediaserverd` (`sig 11`, `far 0`) in `AQTapIONode` because `AQMEIO_HAL::Init -> DeviceForUID` found no `VirtualAudioDevice_Default`; an aggregate hold did not avoid it and unmuted AVPlayer stalled at `rate 0.0`. Restored VAD on 2026-12-18 via a `mondrianvad=powerd` diag boot with the `0532`-injected rename (now permanently in `/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin`; marker `/private/var/vm/mondrian-vad-park` parks it back): `VirtualAudioDevice_Default` is present, `mediaserverd` stays up, unmuted `avplay-audio` plays 60/60 frames at `rate 1.0` (software, then 60-AU Venus sessions on the video diag boot), Safari `videoaud.html` shows 1080p at 0:02 with the speaker control and no `CRASH mediaserverd`, and the daily boot settles at 41.6 C level 0. The USB ring stayed up across the VAD diag and daily boots. Muted video-only autoplay works (seven 60-frame loops before any tap in `out/ring-1080-safari-before.txt`), while unmuted autoplay is Safari policy: `videoauto.html` with `autoplay` and audio stays at 0:00 with the play control after 15 s and logs no `client: start io`; a tap starts it. System sounds now work through the UI-hook interpose and the one-shot aggregate player (`start io 2 in +95..128 ms`, `PCM 256 frames`, default on the daily boot, no held client; `docs/MONDIAN_AUDIO.md`). Open: speaker ear check of media audio; the daily image uses the software decoder.
- **Audio: the DSP path plays, and the CPU path is the fallback (2026-12-04).**
  With the phone's own `adsp.mbn` the ADSP authenticates, PAS1 answers `rc=0`
  and the APM/GLINK stack is up. `adspkeepgraph=1` starts the `0x0700100E` TDM
  sink with the stock ACF's four-slot TDM4S frame (4x32, slots 0/1, SD1), the
  AW88261 pair locks (`0x0011` then `0x0311`) and the HAL's frames reach the
  speaker at the stock -24 dB start level (`0561`-`0563`,
  `docs/MONDIAN_AUDIO.md`). The PRM clock vote is refused with this frame and
  is not needed. `0564` logs the PCM peak: a keyboard click is only -38 dBFS,
  so lowering the amplifier to make media quieter mutes system sounds; use the
  iOS media volume for that. The UI hook spawns the aggregate client in `hold`
  mode 25 s into SpringBoard (`mondrianaudio=1`), which is what puts iOS's
  `'dOut'`/`'sOut'` on the plug-in; `tools/wsl/install-audio-clients.sh`
  installs the clients. `mondrian-audio-play vol 0.5` sets iOS's media volume
  to half (`AVSystemController`, category `"Audio/Video"`); the ringer and the
  amplifier's stock -24 dB are what keep the keyboard click audible. The CPU
  frame still plays as the fallback (`adspnograph=1 adspsoft=1 adspsoftpcm=1`);
  its gate was `ml_get_timebase()` being used as a frequency: the bit clock ran
  39 times too slow until patch `0528` used the ADT's 19.2 MHz. **The DSP graph
  boots from the flashed slot (measured 2026-12-12):** with `adspkeepgraph=1`
  and the soft tokens removed, the ring reads `apm prepare graph
  opcode=0x1001001 status=0`, `apm start graph opcode=0x1001002 status=0` and a
  steady `gpr rx ... rc=0` exchange; the three failures that looked like "the
  graph wedges the boot" were RAM-boot handoffs, and the graph is fine when the
  slot is flashed (`tools/wsl/to-fastboot.sh` + `fastboot flash boot_a`).

Current blockers, in order:

1. **Audio: the DSP graph is the default path; system sounds play through a
   one-shot aggregate and `mediaserverd` stays up.** The speaker path is
   proven on both paths: with `adspkeepgraph=1` the DSP graph plays, and the
   CPU path with `mondrianaudioprobe=2` plays a WAV through the aggregate
   (369465 frames, both AW88261 at `0x0311`, user-confirmed audible;
   `docs/MONDIAN_AUDIO.md`). Since 2026-12-17 the board cmdline carries
   `mondrianaudioprobe=2` first (the probe prepares the pair the ADSP worker
   unmutes) and `adspkeepgraph=1` instead of the CPU tokens: `adspsoft` kept a
   whole core busy-waiting on `cntvct_el0` (`softtdm: stopped after
   200196099 frames` when switched off), although `tdm off` left the ~70 °C
   idle reading unchanged for 14 min. `0643` rate-limits the graph's `gpr rx`
   flood so an idle graph no longer writes ~100 lines a second to the ring and
   UFS. With VirtualAudio live (2026-12-18, top of the audio doc), AudioQueue/AVPlayer
   play and `AudioServicesPlaySystemSound(1104)` reaches the node on the daily
   boot: the UI-hook `__interpose` writes `1104 <ns>` to
   `/private/var/tmp/mondrian-sound-req`, SpringBoard's 10 Hz watcher spawns
   the one-shot `/private/var/vm/mondrian-sound-player play .../mondrian-click.wav`,
   and the ring shows `MONDRIAN SND: id 1104 -> click ok`, `client: start io 2
   at 48000 Hz`, `start -> 0 (+95..128 ms)`, `first frames (+121 ms)`, `PCM 256
   frames peak 32768`, `stop -> 0` and 0 `CRASH mediaserverd`; a repeat 1104 in
   the same boot plays again and a quiet boot logs only the kernel lines. Idle
   cost is the file poll, no held aggregate (the old hold bridge costs ~53% of
   a core and stays diagnostic); thermal 40.4 C level 0 after the test. An ear
   check of the click and the LPASS SWR master for the microphone and haptics
   DAC remain open (`docs/REFERENCE_FINDINGS.md`).
2. **Wi-Fi: Settings lists networks and joins WPA2-PSK; the system surface
   works.** `0636` publishes the Apple80211 user client and ioctl handler and
   reports class-6 KEV events; with the ADT `wlan` node in `tools/mkadt.py`
   launchd starts `wifid`. Measured 2026-12-17: Settings > Wi-Fi lists 50+
   scanned networks, joins DIGIFIBRA-PLUS-hTKk (legacy `assoc_request`, PMK
   hex64, msg3 MIC ok, GTK installed, `connect_done result=0`), `configd`
   completes DORA on en0 (`add address 192.168.1.198`), the gateway ARP reply
   returns over Wi-Fi, and power off/on without a reboot disconnects
   (`link_lost reason=3`) and re-joins after the password is entered again.
   Since 2026-12-18: `0650` fixes the keychain class so the saved network
   auto-joins across reboot and a Wi-Fi toggle (`associate ... key=1`, no
   password); the Wi-Fi premap maps all permanent windows with
   `ml_io_map_unmappable(..., VM_WIMG_IO)` instead of `ml_io_map()` (the
   shared 8 MiB `io_submap` was exhausted, so the USB repeater's
   `ml_io_map()` hung after `premap bar done`); `0659` caps the bundle log at
   32 lines a second (before: 83k warnings in one 4 MiB capture, 2.2 MB/5 s
   of ring writes while idle; after: ~2.4 KB/s) and `tools/wifi/fix-reo-hp.py`
   limits the `invalid buf_id` / `msdu_done` / `invalid msdu len` warnings
   with ring state. The hook now publishes `State:/Network/Service/mondrian-usb`
   with `PrimaryRank Last` from a static session store and no static default
   route: with Wi-Fi up configd's primary is en0 (`tcp 1.1.1.1:80 err 0
   local 192.168.1.211`, DNS rc 0, HTTPS via `/private/var/vm/mondrian-http`
   `status 200 bytes 577`), and with Wi-Fi off configd installs `0.0.0.0 gw
   192.168.7.1` and HTTPS still returns 200 through the USB gadget
   (`tools/ios-usbnet.sh` must have installed its host NAT first).
   `0662` moves the Wi-Fi MSI target to the last scratch page of the arena, off
   `rdp[0]`; that removes the stale REO walk that caused `invalid buf_id`,
   `msdu_done` and `invalid msdu len`. Remeasured 2026-12-18 on the daily boot:
   tapping DIGIFIBRA-PLUS-hTKk in Settings auto-joined with the saved keychain
   (`associate ssid=DIGIFIBRA-PLUS-hTKk bssid=0 key=1 cipher=6 keylen=32`),
   `wifi connect_done result=0`, DHCP `192.168.1.191`, `wifi link=1 freq 5180
   rssi -40`, `/private/var/vm/mondrian-http` `https://example.com status 200
   bytes 577`, 0 invalid RX warnings in `out/ring-wifi-join.txt`, 39.7 C
   level 0. `0684` adds `nw_wifi_force_fw_hang()` (`WMI_FORCE_FW_HANG_CMDID`
   ASSERT) behind `/private/var/vm/mondrian-wifi-force-hang` and calls
   `mondrian_wifi_rddm_dump()` from the `MHI_CB_EE_RDDM` callback (the polled
   0683 copy stays as a safety net). Measured 2026-12-19: trigger returned 0,
   `firmware crashed: MHI_CB_EE_RDDM`, `RDDM smmu cb sctlr 27 fsr 400 far
   8200e1 fsynr 1a053c gfsr 0 s2cr 49/49 mhi ff05`, 16 WMI ids ending in
   `0x1d008`; `reset_work` reloaded `amss.bin` and the link returned to 1 with
   frames growing. Open: live GTK group rekey and sleep/wake retention.
3. **UI: frames now reach the panel in full; the renderer and idle heat
   are the open fronts.** Measured 2026-12-18 on the 0675 daily kernel
   (`mondrianfb_fps=1 mjank=1` diagnostic): at rest `fps 0 hz 60 kick 0/0
   clean 0`, 43.2 C level 0; a 20 s home drag reads 105-111 fps (median 110),
   `present 109-112`, panel 105/120, `copy avg 1.56-1.77 ms`, `clean 0`,
   `late avg 4.6-4.9 ms` and 18 submits/frame (~3.5 ms GL calls). `0682`
   silences the 20 Hz selector-101 log while the panel is off (2236
   `SpringBoard sel 101` lines in one boot before; 0 after). With the
   AegirPoster loop fixed (previous bullet) a locked idle phone grows the ring
   at 0.66 KB/s and reads 40.8 C level 0. Launch zoom profile (2026-12-19,
   `glframes=1` + `fps=1 mjank=1` diagnostic): a warm Settings open drew
   median 212 (max 218) into the 1440x3200 display surface per zoom frame at
   29-32 fps because the visible `SBAppSwitcherPageView` in
   `SBMainSwitcherWindow` carries the app's live layers under the opaque zoom
   snapshot. The hook hides the page views when the launch placeholder
   attaches (rescans 80-780 ms for the cold-launch page) and restores them at
   900 ms: display draws drop to median 82 (max 136), warm opens read 46-61
   fps and cold drops the 212-draw plateau; Settings and home captures stay
   clean, 0 crashes. Rasterizing `SBHomeScreenWindow` was rejected (29-32 ->
   10-22 fps, cache rebuild cost); `mondrian-zoom-show-page` restores the old
   zoom path. `0640` (2026-12-17, measured on
   the 13:48 kernel)
   stops skipping the default surface in `present()`: since `0115` it is
   ordinary memory, and CoreAnimation alternates it with its own surface,
   so half its frames never reached the glass (`fps 119 present 119` with
   `panel 30/120`, `out/rp-ring.txt`). The tick also kicks the command-mode
   panel only when a frame or scanout changed; the fps line now counts
   copies per surface and kicks. At rest on the home screen (live Clock
   icon): `fps 10 present 10 intf +10 kick 10/0 def 5 oth 5`; on a page
   without the Clock: `fps 0 ... intf +0 kick 0/0`. With both surfaces
   presented the idle GL profile reads 7.5-7.9 ms a frame in GL calls
   (1.8-1.9 outside) and 14 submits a frame (program reads the picture 10,
   texture written 3, draw after a picture read 2): renderer submit cost is
   the next fluidity front (`docs/UI_PERFORMANCE.md` item 12; runtime flush
   switch in `tools/gpu/eagl.c`). `0644` drops the GPU to the idle OPP
   (285 MHz) on presented frames: two 250 ms windows at <= 24 frames/s with
   no finger down; a finger or a window above 24 frames/s brings the active
   OPP back. Frames, not submits: one 10 fps Clock frame carries 10-13
   submits, so the submit-rate rule of `0642` read the Clock as heavy use
   and `gpuperf` stayed 13 at rest on the home screen (measured on the
   14:02 image). On the 14:10 image the vote holds at idle: `idle vote 2
   (285 MHz) 3 frames/s`, `gpuperf 2` for a minute on the home screen with
   the live Clock, and the idle reading is 66.9-68.9 °C against 70-71 °C
   before (level 0). The home-screen live Clock icon itself was the 10 fps:
   `-[SBHClockApplicationIconImageView isAnimationAllowed]` enables
   `_setAnimating:`'s main-run-loop CADisplayLink at 10 frames a second
   (`rate 10.0 a second`; a page without the Clock reads 0). Since
   2026-12-17 the UI hook answers `isAnimationAllowed` NO by default
   (`/private/var/vm/mondrian-clock-live` opts back in), taking the
   unanimated path: the same home screen logs `rate 0.0-0.1 a second`
   (occasional single frames), `gpuperf 2` with idle 58.7 °C level 0, and the
   clock icon still redraws on the minute change (captures at 8:20 and 8:22
   show the minute hand moved). `0645` double-buffers the panel (present copies a
   full frame into the back frame at 0xb91a0000; the tick flips SRC0 of
   both fetch streams to it only when START is clear; partial layers such
   as the 1125x2436 surface still write the front). `0647` extends the
   early framebuffer alias from one 32 MiB block to two: the back frame
   ends at 0xba334000, 3.2 MiB past a 32 MiB alias, and without the
   extension the first present corrupted kernel memory and swaps stopped
   after swap 1 (UI never showed; capture read the boot console). `0646`
   switches the panel timing by the vendor DCS sequence from the live DT:
   60 Hz (timing@0) when frames trickle at <= 24 a second and no finger is
   down, 120 Hz (timing@2) on a finger or > 24 frames a second, 200 ms
   minimum hold, off after three DSI errors (`mondrianfb_hz=0` disables).
   Measured on the 14:45 kernel (diagnostic fps=1): idle Clock page
   `present 10 flip 10 def 5 oth 5 hz 60`; swipe `present 25 flip 21 kick
   21/4`; `timing 60 -> 120 Hz (rate 31 frames/s)` and `timing 120 -> 60 Hz
   (rate 15 frames/s)`; capture clean (`out/dbuf-fixed.png`). Flashed
   standard image 14:45 from `boot_a`: idle 62.3-63.0 °C level 0 with
   `gpuperf 2` held for a minute (against 66.9-68.9 after 0644 alone and
   about 70 before). One `runningboardd` SIGSEGV at that boot (far
   0x145c2c000), restarted as pid 165: watch for recurrence.
   On glass (2026-12-17) the user then saw glitches in the blur/switcher
   transitions and missed touches on rapid swipes with the finger lifted.
   A/B boots: `mondrianfb_hz=0` (dbuf on) still glitched; `dbuf=0`
   (timing on) still glitched; `dbuf=0` + `hz=0` still glitched; switching
   `/private/var/vm/mondrian-gl-flush` to `0` at run time removed them:
   the glitches were GL flush mode 1 (no picture-read submit / fetch
   flush), not the display patches. The coalesced mode 0 (one submit per
   run of picture-reading draws) logs 4 submits / 1.6-2.5 ms GL at rest
   and up to 7 submits / 3.6 ms during swipes on the 15:17 image (was 39 /
   14.7 ms). `0649` returns the touch thread to the 10 ms poll default
   (the 0641 IRQ gate missed fast retouches; the gate is
   `mondriantouchpoll=0`). `0645`/`0648` double buffer stay in the kernel
   but `mondrianfb_dbuf=0` is the board default until proven on glass.
   The 15:17 standard image (flushed to `boot_a`): user reports no
   glitches, touch better but still improvable, drag not fluid yet.
   `0641` reads one 26-byte touch block a tick (status 0 means
   nothing new, both checksums checked, 0xC0/1 sent once and acknowledged:
   `report rate 0xC0/1 (480 Hz) -> 0`), makes the proven IRQ gate the
   default (`mondriantouchpoll=1` restores polling) and exports fresh blocks
   and finger-down state; the old four-pass drain cost ~3.9 ms a tick with
   a finger down (~47 % of a core) and its "480/s" was four passes per wake.
   The default audio path is the DSP graph (`adspkeepgraph=1`): the CPU TDM
   thread spun a whole core on `cntvct_el0` (`softtdm: stopped after
   200196099 frames`) though `tdm off` left the ~70 °C idle reading unchanged
   for 14 min; `0643` rate-limits the graph's `gpr rx` flood. `0639` stops
   the report thread lifting and re-pressing the finger on wakes that find
   no report; measured on glass 2026-12-17 the published-event cadence is a
   clean 120/s. On-demand 120-to-60 switching and true 480 Hz reads are
   still open (`docs/UI_PERFORMANCE.md` item 11). `boot_a` carries the
   current image (2026-12-17: `0639` in the slot, then the 1.1 development
   image with `glblob=0` during the GL A/B), so a normal power-on boots iOS
   directly; RAM boots remain how a kernel is proven before it is flashed.
   `0635` replaces the old 84 C row-0 cap (10-11 fps) with
   four steps at 76/80/84/88 C and one-step releases (the first step moved
   from 72 C on 2026-12-17: the phone idles at about 65 C and a scroll
   reached the old cap within seconds, measured in `docs/MONDIAN_POWER.md`);
   switcher drag commits
   reached 24/s at level 1 and level 2 capped d0/d1/d2 to rows 7/8/10 at
   76.3 C (`docs/UI_PERFORMANCE.md`). The black band and streaks that follow both
   renderers are not yet attributed: two captures of the static corrupt screen
   are byte-identical, which points at the source IOSurface or its CPU
   coherence rather than a race with scanout. Wallpaper posters get a Metal
   device but `NUNIQuad renderWithCommandBuffer:` sees `cb=0` and
   `setPaused:YES`; Safari renders local pages since 2026-12-16 with the
   `WebKitExperimentalUseGPUProcessForDOMRenderingEnabled=false` preference
   written into MobileSafari's container plist by the SpringBoard hook; app
   switcher cards carry the apps' snapshots since 2026-12-17, including the
   foreground card after the bridge hides its live scene view and shows the
   snapshot view (`SWLIVE`; bridge carried by glblob `0634`, snapshot hooks on
   by default, hook getter passes surfaces through to the bridge). Photos opens its empty Library since 2026-12-16:
   the hook gives `assetsd` `IPHONE_SHARED_RESOURCES_DIRECTORY`, persists the
   system library bookmark (`PLLibraryBookmarkManager`) and seeds the
   MobileCheckpoint cache (`docs/MONDIAN_PORT.md` section 7). One imported
   800x600 asset shows its tile and viewer since 2026-12-16; the hook's
   `-contents` getter now returns the surface to QuartzCore so the commit does
   not zero-copy a CGImage.
4. **Haptics: the LRA is silent because the PM8350B is in SoundWire mode.**
   `HAP_CFG_SWR_ACCESS` (`0x4e`) reads `0xe0`; every SPMI play, including the
   exact LineageOS replay, is silent to the hand (`docs/MONDIAN_POWER.md`).
   `0x4e=0x00` with `SWR_IGNORE` (`0x4b` bit 4) still does not move it. The
   working path is the LPASS SWR master's haptics stream (`CODEC_DMA-RX-6`
   into the SWR DAC), which follows the audio sound-card work.
5. **Brightness: the manual slider works; auto-brightness is open.** `0530`'s
   `AppleARMBacklight` is driven by CoreBrightness into DCS `0x51` (measured
   2026-12-02); auto-brightness needs the SLPI/SSC ALS, not an I2C driver
   (`docs/MONDIAN_POWER.md`).
6. **Stability: the UI holds; recurring crashes remain.** A boot reads
   `mediaserverd` twice (aggregate keyless `HALS_MetaManager`) and
   `driverkitd` three times. `bluetoothd`'s `sig 6` was the `0xfce2/0x0d`
   completion payload (`0677`): its `bcm_vsc.c:139` parser reads four 16-bit
   fields and asserted after the control answered two data bytes. With the
   per-subcommand payload it answers `0xfce2/0x0d` and scans without crashing;
   the hook's one-shot cleanup kills the first daemon and the replacement
   stays up (measured 2026-12-18 with `mondrianbt=1`). A 30-minute screen-on
   scan run on 2026-12-19 kept `bluetoothd` pid 293 from start to end with 0
   `exec`/`exit`/`CRASH bluetoothd`, inquiry active, thermal 40.4-40.8 C;
   Windows-initiated pairing returned `AlreadyPaired`. SpringBoard,
   backboardd and the 32 installed apps stay up.
7. **Camera: the sensor bus is dead and the next step is electrical.** CAMCC
   answers with its window fixed, `titan_top_gdsc` is on, MCLK2 runs, the MCLK
   pad is muxed and the wide sensor's rails are enabled; every CCI pair reads
   `sda 0 scl 0` idle with the vendor's own pull-up while pad 126 reads 1.
   `0637` votes the last software candidates from the Android snapshot,
   `pm8350c_bob` (`bobc1`, the parent of CAMERA_ULTRA_AVDD / MACRO_AVDD /
   MACRO_IOVDD, 3296 mV), `pm8350c_l9` (3200 mV) and `pm8350_l2` (3075 mV);
   all three votes land and the bus still reads `0/0` (`docs/ANDROID_CAPTURE.md`).
   The remaining suspect is the module I/O rail or a level shifter, which needs
   a meter on the board at the camera connector.
8. **No suspend, sensors or charging yet.** The GPU stays powered for the whole
   boot; there is no sleep driver, so Wi-Fi sleep retention cannot be tested.
   ALS, IMU, proximity and compass sit behind SLPI/SSC; the SLPI has not been
   started. `0669` serves PMIC_RTR_ADSP_APPS as a BATTMGR client: the 28-byte
   enable is answered and the real capacity, voltage, current, temperature,
   cycle count and design/full capacity arrive in 1-7 ms (measured SM8475 map:
   4/7/9/13/16/17/18, status 0, USB 0); the VADC stays as the pre-ADSP
   fallback. `0671`'s opcode 0x48 charge-limit request (`battctl limit`) timed
   out after 2 s on the device while property GETs still worked, so charging
   control remains open (`docs/MONDIAN_POWER.md`).
9. **Video decodes in the kernel, not yet in userspace.** `0420` passes
   `RESUME`/`DRAIN` after the dual-SID SMMU setup and returns a filled NV12
   frame (`docs/MONDIAN_VIDEO.md`). The VideoToolbox bridge and larger streams
   are the next F6 work.

## Building and booting

**Kernel.** `.github/workflows/xnu.yml`, `tools/build-kernel-local.sh` (Mac) and
`tools/wsl/build-kernel.sh` (Windows/WSL2, `docs/BUILD_LINUX.md`) fetch
xnu-8796.141.3, reset the checkout and apply `xnu/patches-mondrian/`; a skipped
patch fails the run. **The workflow cannot run on this repository since
2026-11-17**: every dispatch is cancelled within seconds with "The
configuration 'macos-14-arm64-us-default' is not supported" (`gh run view`), so
a green `gh run list` is not the thing to wait for -- build with
`tools/wsl/build-kernel.sh` and flash that. Run `tools/apply-series.py` (or
`tools/check-patches.sh`)
after touching the series: it names the patch in seconds (`0161` was silently
missing until 2026-10-28, `0157` carried its first hunk). **The series is the
only source of truth:** a build whose hash changed resets that checkout, so a
driver edited there and never exported is lost (the DSI brightness driver went
that way on 2026-11-11). A mondrian build also needs the local
`mondrian_gmu_fw.h`; `0184` stubs the user-client surface without the CP
profile.

**Apple's clang builtins are load-bearing.** Without `__builtin_xnu_type_*`
(`tools/wsl/patches/0002` stubs them) every kalloc_type view is a data view, none
is kept, the iterator that follows asserts (`kalloc.c:1264`) inside
`kernel_bootstrap` (black panel, no ring), and `0008` returns when none was kept.
A newer Xcode's `iig` also regenerates the DriverKit stubs wrong; seed them from
a build made with Xcode 15 (`docs/MONDIAN_GPU.md`).

**Image and deploy.** `tools/phone-boot.sh` builds if needed and boots
volatile; `tools/phone-deploy.sh` (push/install/backup/reboot) is the adb path
and refuses to write `boot_b` (Android's kernel); the flashing tools default to
`boot_a` (`R10`); `tools/qemu-ios.py` boots the same payload
(`docs/QEMU_TESTING.md`).

**Reading a boot.** `0096` tees kernel and `/dev/console` output into a 4 MiB
ring that `0174` arms before `vfs_mountroot`, and the same ring is the last 4 MiB
of `userdata` behind a `MONDLOG` header, so a boot with no USB still has its log.
`tools/usb-ring.py dump` reads the live ring and `screen` captures the panel
(`usbipd attach --wsl` first; `0298` survives a detach). `prev` prints the
*previous* boot's newest lines (`0329` copies that area into RAM before this
boot's first flush), and its window is the *reader's*: `mondrianprevlines=N` goes
on the boot that reads, because the next boot's flush overwrites the dead area,
and a chatty writer (the iOS-side net script repeating `default route ... err
17`) pushes the lines out of a small window — a wedge followed by a quiet reader
needs `N` in the thousands. `mondrianstop=N` halts at early mark N (`0174` keeps
marks
above 20 visible once the console is off) and `mondrianreset=N` is a second
clock: a boot that ends at about 45 s is that thread rebooting to fastboot.

On the **Android** slot the log that survives a reset is `minidump`, not
`pstore`: the ABL retrains DDR, so `ramoops` is gone, and `mtdoops` needs a
module. `tools/minidump-logs.py` reads it (`docs/ANDROID_CAPTURE.md`).

## Bench checks that need a person

Everything on the register side is measured; these three need eyes, ears, hands or
a meter, and each has a yes/no answer.

1. **Speaker**: resolved 2026-12-12 — the tone and a single 60 ms bridge click are
   audible (user-confirmed) once the soft TDM runs a 128-bit frame (`0610`,
   `0611`). What is left is the default boot line (it needs
   `mondrianaudioprobe=2` or the DSP graph), system sounds and listening to a
   real app.
2. **LRA**: answered no on 2026-12-12 — every SPMI/PATTERN/direct play is
   silent to the hand because the PM8350B takes its pattern from SoundWire.
   After the LPASS SWR haptics stream lands, repeat the self-test
   (`/private/var/vm/mondrian-hapself`, then `respring`) and answer whether the
   motor moves.
3. **Camera I/O rail**: `pm8350c_bob` (`bobc1`), `pm8350c_l9` and
   `pm8350_l2` are now voted by `0637` and the CCI bus still reads `sda 0 scl 0`.
   Probe with the battery connected and the boot at the point where the driver
   has enabled the rails (the wide module's LDOs are TLMM 2/70/97): the module's
   DVDD (1.1 V), AVDD (2.8 V) and DOVDD (1.86 V) at the camera connector, the
   CCI lines (TLMM 112/113) idle high or low, and whether a level shifter sits
   between the
   SoC and the module. The software side already votes the other rails and reads
   the pad levels (`docs/ANDROID_CAPTURE.md`), so a reading of these points is
   what decides the next code change.

## Measured hardware facts
From the live device tree (and from the shim's own dump):

| what | value |
| --- | --- |
| `/memory` | `0x80000000+0x6a000000`, `0xf4600000+0xba00000`, `0x837b00000+0x1e00000`, `0x800000000+0x37500000`, and `0x840000000+0x240000000` as two adjacent regions (9 GiB, no reservation inside) |
| RAM the bootloader offers the kernel | ~1.85 GB (`ddr_size` claims 12) |
| hole that is not RAM | `0xea000000..0xf4600000` |
| `/reserved-memory` | 38 carve-outs; the list with base and size is in `docs/DEVICE_MAP.md`, the secure-world ones in `docs/SECURE_WORLD.md` |
| framebuffer | `0xb8000000`, 1440x3200, stride 5760, 43 MiB |
| GICD / GICR | `0x17100000+0x10000` / `0x17180000+0x200000`, 8 redistributors, stride `0x40000` |
| virtual timer | GIC INTID 27 (DT PPI 11; no `virtual-timer-intid` in the tree) |
| UFS host | `0x1d84000+0x3000`, `ro.boot.bootdevice` = `1d84000.ufshc` |
| touch | Goodix on QUPv3 SPI, `xiaomi,m11a-spi`, SE4 `0x990000`, IRQ TLMM GPIO21, reset GPIO20, AVDD GPIO71; its pin registers are at `0x0f100000`, not the `0x0f000000` the DT node declares: that 16 MB region starts with a 1 MB hole, and a read there wedges the interconnect until the watchdog resets the phone |
| volume up key | PM8350 GPIO6 (`&pm8350_gpios 6`) |
| SPMI arbiter | version 7 (`0x70000000`) |
| secure world | QHEE traps the AP's SMC at EL2 and returns its own status for the TZ's; the images, the carve-outs and the status families are in `docs/SECURE_WORLD.md` |
| ADSP | `remoteproc-adsp@03000000` (`qcom,cape-adsp-pas`); its node and PAS state are in `docs/ADSP_BRINGUP.md`, its carve-out and SMP2P items in `docs/DEVICE_MAP.md` |

Partition geometry (from `fastboot getvar`): `boot` 192 MiB, `vendor_boot`
96 MiB, `recovery` 100 MiB, `misc` 4 MiB (holds the A/B BCB), `vbmeta`
0x20000, `dtbo` 0x1800000. Since 2026-12-10 the phone is dual-boot:
`userdata` was shrunk to 163433 MiB and a `darwin` partition of 65536 MiB was
added at the end of LUN 0 (GPT entry 37, backup GPT at LBA 61731835). iOS is
`darwin` plus the shim in **`boot_a`**; Android is slot B (`boot_b`,
`vendor_boot_b`, `dtbo_b`, `vbmeta_b`, `super`'s `_b` partitions and `userdata`).
`fastboot --set-active=a` boots iOS and `--set-active=b` boots Android.
Writing the shim to `boot_b` deletes Android's kernel. This device has
**no `init_boot`**.

## Traps already paid for

**`kill` takes a PID; a name restarts nothing.** `kill SpringBoard` is `kill 0`
(`kill 0 -> 3`), so the dylib in `/private/var/vm` is never mapped and a rebuilt
probe reads as "did not run" while the old hook keeps answering.
`tools/usb-ring.py respring` kills the PID from the kernel's own `SMP` line.

**`wifid` only starts with a `wlan` ADT node.** `com.apple.wifid`'s launchd
plist carries `_LimitLoadToDeviceTree = ['wlan', 'marconi-wifi']`; launchd
tests it with MIG 2887 `io_device_tree_entry_exists_with_name`
(`IODTFindMatchingEntries(root, recursive, name)`). Without either node the
job never execs, `WiFiManager` has no device and Settings draws the Wi-Fi switch
disabled ("Off"). `tools/mkadt.py` adds `/arm-io/wlan`; rebuild
`shim/out/mondrian.adt` after changing it because `tools/wsl/image.sh` consumes
that file rather than regenerating it.

**Cache `wifid`'s scan results, but scan fresh before `kAssociate`.** wifid
re-requests a scan whenever its list refreshes; a hardware scan updates the
BSS array while it reads `kScanResult`, dropping/reordering rows under the UI.
Answer repeated scan sets from the populated snapshot (1.5 s delayed
`kEvScanDone`) so the list is stable. However cfg80211 expires its BSS entries
and `authenticate()` resolves the BSS with `cfg80211_get_bss`; associating from
an old cached entry returns control status 8 (NOT_FOUND) in a loop. A
`kAssociate` set therefore starts a fresh hardware scan first and joins from
its results.

**Fluidity after the switcher fix (measured 2026-12-18).** At the active GPU
OPP (900 MHz) a synthetic home swipe presents 112/120 (`panel` 90-96/120),
Settings scroll 114-115 (`panel` 107-111/120), idle `fps 0 hz 60 kick 0/0`.
The idle vote (0644) drops the GPU to index 2 (285 MHz) after 500 ms at <= 24
frames/s and the wake waited for a finger down or two presentation windows:
the ramp logged 16-32 ms `gp submit` calls (sync only 17-87 us) and 40-100 ms
swap gaps, with the panel at 20/120. `0664` wakes the active OPP from the
submission path at once. `0665` runs the EPSS governor at 100 Hz with a
time-based 50 ms one-row decay, follows the busiest core of the two
performance domains (A710 and X2), sets a rising load immediately and holds
them at the top while a finger is down or a frame was submitted/presented in
the last 200 ms; the A510 domain keeps the average and smoothing because a
fast attack there pinned it at row 13 (1804 MHz) while idle. At 40.4 C idle,
two continuous 1.8 s home swipes read `present` 104-111 and `fps` 105-111
with d1/d2 at 2342-2995 MHz while frames arrived; the remaining limit is
eagl's ~5 ms GL frame (18 submits) plus the ~2.3 ms panel copy, not the
clocks. Skipping the picture-read submit on the 1440x3200 display canvas
(mode 14 experiment) cut home swipes to 4-7 submits and 1.2-2.4 ms GL, but
Settings rendered blank white until a respring: those submits are required
for app content, and the experiment was reverted. Diagnostic loops of
continuous swipes raise the SoC to 76-84 C and trigger the 0635 stepped caps
(level 1-3), so measure short bursts from ~42 C idle. The runtime flush mode
is 13 (the compiled default).

**Rapid open/minimize snapshot timing (measured 2026-12-18).** The switcher
walk's 500 ms timer is too late for a quick swipe: the page/snapshot view's
`didMoveToWindow` now schedules `bridge_switcher_live_fix()` on the main
queue, `bridge_app_image_for()` loads/checks the app PNG by mtime on demand,
and pre-presentation mode 4 runs only while `activeGestureTransaction` is
non-nil (the switcher window is alpha 1 behind running apps, so launching
from home must not reveal it over the opening app). At 43 C level 0 the
launch zoom runs 56-106 frames/s for its first second, then about a second
at 15 frames/s (65-67 ms gaps) while the app creates its surfaces; the
interactive minimize drag runs 6-18 frames/s (75-292 ms gaps, copy max
125-135 ms) and the released animation 100-137 frames/s, reproduced over
three warm cycles. At 77 C level 1 capped the minimizing run stayed at
65-70 ms gaps throughout, so thermal headroom still matters. Reduce
Transparency did not move these stalls (knob reverted). Hiding the live
portal in mode 4 as soon as the snapshot is ready (same condition as modes
1/2) took the held switcher open from 6-18 to 69-119 frames/s (10-25 ms
gaps after one 93-300 ms transition spike) and the quick swipe-up to home
to 96-118 frames/s, with the card picture and the return to home intact.
Instrumenting the spike (`SWLIVE timing`) puts the first walk at 34.4 ms,
including 5.0 ms and 10.5 ms PNG loads for Settings and Photos; `eagl`'s
longest fetch flush in the same transitions is 52 ms then 243-284 ms, so
the spike is both. The walk now collects a page in one traversal and caches
its fixed snapshot image view: later force walks read 0.2-1.0 ms (mode 3
2.4 ms, mode 1 0.6 ms); the PNG loads remain. Sliding between cards in the
settled switcher reads 55-57 frames/s (16-25 ms gaps, 12 submits a frame,
2.0 ms inside, ~4.4 ms GL calls) at 43-51 C level 0: the remaining cost is
outside eagl's submits. A `vblur=0` boot read 73-74 frames/s on rubber-band
swipes, but a real card-change swipe on the same boot still read 55 fps, so
variable blur is ruled out. Auto-lock now fires: `SBTelephonyManager`
(`updateSpringBoard`/`updateCalls`/`handleCallControlFailure:`) resets the
idle timer every second, the `LayoutMonitorDidUpdateDisplayLayout` re-sets the
300 s Auto descriptor (`MCFeatureAutoLockTime` nil; `SBLockScreenAutoLockTime`
is ignored), and the hook for `mondrianautolock=N` clamps it to N, skips
duplicate Auto descriptors and drops telephony resets. With `keepawake=0
autolock=30` the ring reaches brightness 0, `SBDashBoardScreenOff` and `LOCK:
ui 1` at 30 s. Wake works through `-[SBBacklightController
turnOnScreenFullyWithBacklightSource:]` (or `-[SBLockScreenManager
_wakeScreenForTapToWake]`): brightness 41 returns, `screenOn` goes 0 -> 1 and
`fps` 0 -> 10-31/50 with the lock screen drawn. HID touches do not reach
UIApplication while the display link is stopped, so `0667` counts touch-down
and HID keys in `AppleCLCD::fInputEvents` (IOMobileFramebuffer selector 101)
and a 50 ms SpringBoard poller (only with the autolock token/marker) calls the
wake entry on a change. Measured: `MONDRIAN WAKE: input woke screen`,
brightness 41 and `fps 1` then 24/20/10 after a touch; home key gives
brightness 41 and `fps 31/50`. A 20-cycle soak at `autolock=15` completed
20/20 (whole-ring counts: 40 lock ui 1/0 and lock-screen up/gone lines, 20
brightness 0, 21 brightness 41 with the boot wake; 38/40 wake copies after
the ring wrap): each cycle locked, woke on tap, unlocked and returned home.
Per-marker line windows misattribute cycles because the two console copies
interleave; count across the whole ring. That soak's ring had no panel
blank/wake lines: the panel stayed at 120 Hz on black at brightness 0. `0668`
adds IOMobileFramebuffer selector 102 (0 = blank with DCS 0x28 via the
power-key request path, 1 = cancel hold and send 0x29); the hook follows
`SBBacklightController screenIsOn` every 200 ms on the main thread and sends
it on transitions, and the input waker sends 1 before turning the screen on.
Hook idle/wake hooks now also arm for `mondriankeepawake=0` without a token,
clamping Auto to 120 s; `tools/wsl/daily-image.sh` sets `keepawake=0`, so
daily auto-locks. Measured on 0668: lock logs brightness 0, `panel blank
(power key)` and `dma len 0 size 4 ... done 1` (0x28); tap logs `panel wake
(touch)`, `panel on (dcs)` with the 0x29 write, `input woke screen` and
brightness 41. Second 20-cycle soak (plus 3 locks from the launch test): 23
locks/wakes, 23 panel blanks and 23 DCS ons (21 touch, 2 key), 0 fence/crash,
43.9 C level 0 settled. Clamp and deduplicate only Auto descriptors: the
cover-sheet unlock gesture also emits an Inherit 300 s descriptor, and
clamping it skipped the real Auto descriptor (daily boot never locked until
the fix). On the daily boot after the fix, Auto clamps 300 -> 120 and the
panel blanks with `LOCK: ui 1` at 120 s, 42.4 C level 0. Idle/wake hooks are
gated off without `mondrianautolock=`, `mondriankeepawake=0` or debug markers. Closing to home is fluid and
glitch-free (user check); carousel drags measured 113-118 gl-rate fps at
53 C level 0. Opening had a white/black flash and banded mid-zoom frames:
the launch zoom's detached 1440x3200 `UIImageView` placeholder surface is
all-black on cold opens and a stale light/blank snapshot on warm opens,
and the hook only hid the all-black case. It now hides any detached
1440x3200 full-screen `UIImageView` placeholder in SpringBoard, checks at
+10..200 ms that it is inside `SBFullscreenZoomView`/`SBCrossfadeView`, and
fills it from the bridge snapshot PNG (restoring it if no PNG exists).
`tools/rowtrace.py` (20 rows per round, ~25-35 ms per sample) caught the
old launch dipping to neutral dark frames (row averages #242422/#3c3e38)
before the white app; with the fill a cold open is monotonic 147 -> 242
brightness with no dark sample and a warm open logs `hid zoom placeholder
snapshot` then `zoom snapshot filled com.apple.Preferences`. A fastboot
reboot while charging reads 68-74 C before settling to 40-45 C idle; the
level 1 cap starts at 76 C and releases below 69 C, so a phone tested right
after boot can be capped. A fresh Preferences process paints Settings flat white on this GLES port:
the root/table layers carry `systemGroupedBackground` 0.95/0.95/0.97 (measured
from the app's live layer tree) but the panel shows white, while UIKit's
`drawViewHierarchy` snapshot at 2.25x draws the grey grouped cards; neither
`mondrian-layercsurf-off` nor `mondrian-backdrop-off` in a fresh process
changed the live look (measured 2026-12-18). The background PNG worker now
flattens that light neutral grey (238-249 per channel, b - r <= 8) to white
before encoding, so the snapshot background reads 255 like the live app
(`prefs-snap-flat2.png` against `q96-live.png`), and the launch zoom no
longer swaps grouped cards for flat white. Markers in `/private/var/vm`
persist across boots with `glblob=0`, so clear debug markers before judging
the daily image. The bridge now renders the app
snapshot at 2.25x (`window.contentScaleFactor` answers 1, so the old PNG was
480x1067 stretched across the card), fills the top strip from the first
clean row (the hierarchy draw left the top ~12 pt as white/black streaks),
and prefers the root view background over the dimmer window background; the
PNG encode/write moved to a background serial queue with a temp-name rename
(main hierarchy draw 56-70 ms, encode 72-120 ms). App snapshots are prewarmed
in the background (seven PNGs in 5-70 ms each) and their 9-12 MiB surfaces
cached, the launch zoom reads the same CGImage through
`mondrian_bridge_cgimage`, and the same-size card shortcut skips a second
redraw; `SWFIX` measured 0.77 ms with the cache hit (the 12-14 ms `SWLIVE
page fix` readings included the marker's one-time 120-line BRTREE dump, so
read page timings with the marker off). Carousel drags measured 113-118
gl-rate fps at 53 C level 0 against 81-112 for home swipes; running
`usb-ring.py fps` row sampling in parallel with the synthetic swipe dropped
the reading to 30-40 fps (the row requests compete with the injected drag).
SpringBoard's bridge timer scanned the ~375-entry Preferences directory on
the main queue every second; the scan now runs on the prewarm queue. The
wake poller does not call framebuffer selector 101 while the screen is on:
0 lines in a 10 s idle sample, from 192 before the poll cut and 50 at 5 Hz.
The backlight sync sets a resync flag when the panel goes off and the poll
drops to 50 ms then; measured lock/wake: power key gives `panel blank
(power key)` and brightness 0, a tap gives `panel wake (touch)`, `panel on
(dcs)`, `input woke screen` and brightness 41. Selector 101 still logs
every call because the kernel's one-shot selector guard only covers
selectors below 64, so panel-off idle still logs about 19 lines a second.
The user's in-hand check of opening and carousel is still pending. A respring
that left the panel black (SpringBoard and backlight alive, no frames) showed
backboardd's MESA log `flush_submit_list: submit failed: -5 (Bad file
descriptor)` on every buffer: the GPU context was wedged, and a full reboot
brought the lock screen back. Do not reload the hook/bridge with a respring
when the daily kernel image can be rebooted instead. Magenta launch surfaces are
in `PBUISnapshotReplicaView`/`SBWallpaperEffectView`: `UIImageView ->
PBUISnapshotReplicaView -> PBUIWallpaperView -> PBUIFakeBlurView ->
SBWallpaperEffectView -> ... -> SBAppSwitcherPageView` (the card wallpaper
effect) and the wallpaper-window replica. The hook hides those replica views
(`MONDRIAN LAUNCH: hid PBUISnapshotReplicaView`; marker
`mondrian-replica-show` restores white fallback), and the layer bridge hides
the page `SBWallpaperEffectView` (`SWLIVE hid card wallpaper effect`;
`/private/var/vm/mondrian-card-wallpaper` opt-out): carousel swipes read
59/42, 33/107 (gap max 17 ms), 68 fps at 44 C against 55-57 before.
`mondrian-replica-paint` painted the wrong gradient and was removed. The
launch zoom's placeholder (`UIImageView > UIView > SBFullscreenZoomView >
... > SBCrossfadeView > SBDeviceApplicationSceneView`) is a detached
1440x3200 IOSurface that stays all-black on cold opens and carries a stale
light f3f2f8/fdfdfe/edeced snapshot on warm opens. The hook hides either
form (`MONDRIAN LAUNCH: hid black/blank/zoom placeholder snapshot`, opt-out
`/private/var/vm/mondrian-black-zoom-show`), resolves the launching bundle
from the superview chain and fills the view from the bridge's
`mondrian-app-snap-<bid>.png` (`MONDRIAN LAUNCH: zoom snapshot filled
com.apple.Preferences`), restoring the placeholder if no PNG exists.
`usb-ring.py screen` takes ~5.1 s per
frame, so transition screenshots are row-torn composites, not real frames;
judge animation glitches by hand. `0672` holds each queued swap's layer
surfaces with the `IOSurfaceIsInUse` counter at `+0x18` of the shared state
page and answers `SwapWait` (selector 6, poll bit 31) busy (`0xe00002d5`)
until the tick has copied the record. Measured on the 0672 image: CoreAnimation
polls `SwapWait id 4 flags 0x80000000 done 3 -> busy`, takes a third full-screen
surface (id 434 alongside 1 and 2) and the boot has 0 `CRASH` / 0 `fence gate`,
but the user still sees the app-opening glitch. `tools/rowtrace.py`'s dark
samples during the open are the dark Settings screen once it replaces the
zoom, not a black frame. Since 2026-12-18 the placeholder picture is filled
synchronously from `UIImageView`'s `didMoveToWindow`: the hook swizzles it in
SpringBoard and runs the hold check when the detached placeholder attaches to
`SBFullscreenZoomView`/`SBCrossfadeView`, instead of waiting for the 10-800 ms
`dispatch_after` timers; the fill log gains ` (attach)`. Measured on the
19:02:36 hook: `zoom snapshot filled com.apple.Preferences (attach)`, 0
SpringBoard/backboardd crashes and 0 fence gate, and rowtrace from home to
Settings now changes in steps over about 200 ms (dark 16% at +1.03 s through
32% at +1.19 s) instead of one jump from home green to the dark app. Surface
reuse and placeholder timing were not the whole cause; the remaining glitch
is still the user's visual call. `0675` skips the per-frame surface cache
clean by default: on the same-kernel A/B clean dropped 507-614 us to 0,
copy avg 2.28-3.16 ms to 1.65-1.70 ms and swipes rose 101-110 to 114-119 fps;
the 0675 daily kernel (`19:25:58`) measured `clean avg 0 us`, `copy avg
1.68-1.85 ms`, `fps 119-120`, 0 `CRASH`/`fence gate`, screenshots unchanged
(`mondrianfb_nocoh=0` turns the clean back on). Seven unconfirmed boots mark `boot_a`
unbootable and fall back to Android `boot_b`; `fastboot set_active a` resets
the retry count to 7.

**`SWLIVE` hides the live portal only on the presented switcher and reveals
the snapshot earlier.** `SBMainSwitcherWindow` is visible during the app-open
transition too; hiding the `SBHitTestExtendedView` live portal there leaves
the just-opened app black. The window is often non-hidden at alpha 1 behind an
app, so pre-presentation (mode 4) only reveals the snapshot view of the
switcher pages and leaves the portal alone; `isAnySwitcherVisible` (modes 1/2)
hides the portal once the snapshot picture is ready, and mode 0 restores it
(`hidden NO`). The card shadow view (`SBAppSwitcherPageShadowView`) is hidden
in the page walk because CA shadow rendering stripes the card edges on this
port.

**Wi-Fi link traffic floods the console ring.** With the link up, every RX
attention without `msdu_done` and invalid REO `buf_id` print a warning per
frame (`ath11k_warn` in `dp_rx.c`), filling the 4 MB ring and making a
`usb-ring.py dump` lose chunks and take a full minute. Keep Wi-Fi test images
separate from other diagnostics; `tools/usb-ring.py screen` remains usable.

**The window of RAM.** `phys_base = 0x840000000`, `mem_size = 0x240000000`
(the clean 9 GiB run: the tree's 3 GiB and 6 GiB regions are adjacent, with no
reservation inside). Rules that still cost resets:

- it must start above firmware memory and above the shim **including the
  appended LZ4 payload**, because the loader wipes the window before it
  unpacks. `_end` is a runtime address, not an offset (symbols are
  PC-relative), and the `LZ4P` magic is `0x50345a4c` little-endian;
- the base must be 32 MiB aligned, and `boards.py`/`shim/board.h` must be the
  window the shim passes: `mkadt.py` writes the pair into `/chosen` as
  `dram-base`/`dram-size`, and the shim puts it in `boot_args`;
- it must end in memory that exists (XNU takes its first heap pages from the
  *end*) and not **contain** a carve-out or hole: the VM hands out pages
  across the window, and a page on a firmware island aborts (`Kernel data
  abort`, `far` inside the physmap).

The splash framebuffer (`0xb8000000`) is outside the 9 GiB window; `start.S` no
longer maps it `VA=PA` (`0295` installs a VA alias), and the **physmap slide**
comes from `/chosen/random-seed`, so a random seed makes the boot a coin flip
(about one host boot in three dies); `boards.py` pins the seed, `ADT_SEED`
overrides it.

**The kernel's command line is the payload's, not ABL's.** With `fastboot
boot`, ABL fills `/chosen/bootargs` with an Android line (~1 KiB) and
`BOOT_LINE_LENGTH` is 1024: a shim that copies it first loses `rd=ufsroot0` and
the rest of the payload, and the kernel waits for a root that never appears.
The shim reserves the payload's room first and gives ABL's line what is left;
`fastboot boot --cmdline "..."` still overrides.

**Page size: 16 KiB, and the three pieces must agree.** `ID_AA64MMFR0_EL1`
reports `TGran16=1` (measured 2026-10-23; the shim prints it as `tg16`), so
mondrian runs the granule iOS is built for. These are the failures that cost
time:

| symptom | cause | where |
| --- | --- | --- |
| `disallowing unsupported code signature page shift: 14`, then launchd cannot load `libSystem` | the dyld cache's code directory is 16 KiB; a 4 KiB kernel refuses it (and would panic on a non-16 KiB-aligned hash offset) | `0001` (`__ARM_16K_PG__`), `tools/boards.py` |
| `LOADER ramdisk overlaps kernel memory` | `virt_base` must sit one L2 block (32 MiB) below the text, so the kernel image reaches past a fixed 32 MiB scratch offset and the ramdisk copy overwrites the payload it reads from | `shim/loader.c` (unpack at the top of the window) |
| no console at all after the shim | the granule is `BOARD_PG_SHIFT`: TCR TG0/TG1, 2048-entry tables, 32 MiB blocks | `shim/board.h`, `shim/mmu.c` |

**QHEE owns the physical timer.** Writing `CNTP_CTL_EL0` from EL1 is an
*undefined instruction* (EC 0, not 0x18), so `0061` drops the write; the virtual
timer fires once the guest unmasks it for EL1 (`0069`), and `0173` programs
`CNTV_TVAL` before clearing IMASK or the level-sensitive PPI storms.
`-march=armv8.5-a+crypto` also emits 226 RCpc `ldapr`s these cores lack (no PAC
either), unlike QEMU's `-cpu max`: keep plain `arm64`.

**LPASS is not readable from the AP.** The QDSP6SS block at `0x03000000` is
unclocked until the TZ powers the island, so mapping and reading it stops the
SoC before USB and leaves the phone on the POCO splash: no console, no ring, no
control channel. It is the third region of this kind after the TZ diag area and
the touch's 16 MB hole - never "check the DSP is alive" with a register read.
The SMP2P item and the auth status are the only witnesses the AP has
(`docs/ADSP_BRINGUP.md`).

**`ml_get_timebase()` is a tick count, not a frequency.** XNU's
`osfmk/arm64/machine_routines.c` builds it from `cpu_base_timebase` plus the
hardware clock, so it grows with time - 389M to 754M in one afternoon's logs -
and the ADT's real rate is `tools/boards.py`'s `timebase = 19200000`, written
by `tools/mkadt.py` as `timebase-frequency`. Anything that divides by it as if
it were Hz is wrong by two orders of magnitude: the soft TDM did, which made
the bit clock ~150 kHz instead of 3.072 MHz (patch `0528` now uses the constant
and logs it). `mondrian_touch.c` (`mondrian_spi_hz`), `mondrian_clock.c`
(`mondrian_utc_hz`) and the ADSP worker's timing logs still take it from there
and want the same audit.

**Locking the phone with the ring's power key takes the ring away.** Pressing
`key 0` (power) to lock, and even the wake that follows, leaves the USB gadget
detached: `en6` stays configured on the Mac but the phone is no longer on the
bus, does not answer ARP or ping, does not re-enumerate when the cable is
replugged, and only a reboot brings it back (measured 2026-12-02). Do not lock
or sleep the phone in the middle of a measurement; drive the UI with `tap` and
`swipe`, which do not touch the power state.

**The mediaserverd route injection hangs the boot.** `mondrianmsguard=1`
(patch `0512`, `tools/mondrian-audio-route.c` pushed as
`/private/var/vm/mondrian-msg-guard.dylib`) leaves backboardd dead
(`backboardd(-1)`, 72 processes, "lock step stuck") and only a reflash of the
image without the arg brings the phone back (measured 2026-12-04). The dylib
loads (`MONDRIAN AMFI: mondrian-msg-guard.dylib: no XML available`), so the
damage is in what it does to mediaserverd, not in the injection itself.

**The AW88261 locks at 32 bits/frame; `SYSST` bit 11 is a fault.** With the
soft frame at 64 bits/frame both parts answer `SYSST 0x0800` for every start
sequence and `amp start` ends in EIO; `PLLS|CLKS` (`0x11`) is what a locked part
reports. At 32 bits/frame the same sequence locks first time (`0x0211`, then
`0x0311` with `BSTS`) and the 1 kHz tone is audible (measured 2026-12-04 with
`tdm bits N`, `amp start`, `amp rd 0x34 0x01`). 128 bits/frame fails too, and
the width is per frame, so a driver that changes it must restart the pair.

**The AW88261 wants its reset pin, not the I2C soft reset.** Writing `0x55aa`
into register 0 leaves the part in whatever state a failed power-up put it in:
after one start that falls back to `SYSST 0x0000`, no frame, divider or
`CCO_MUX` setting locks again (measured 2026-12-01 over thirteen integer
divisors in a single boot, none locked, while the same boot's first start had
locked both parts). Only the reset-GPIO pulse that `audio_amp_prepare` does at
boot restores it, so an amplifier register experiment gets one start per boot
and a `0x55aa`-only re-prepare is a trap.

**The TZ's statistics region is the fourth such hole.** `tz_stat_region` at
`0xe8800000` (1 MiB, referenced six times in `tz_b`) is not readable either: the
first read stalls the USB command thread for good, while the rest of the
kernel keeps running, so the phone answers ping and logs normally but no ring
command is ever served again and only the hardware buttons reach fastboot.
Measured 2026-12-01 with `tdm tzstat`. A boot that needs a ring command after
that read does not get one - never put it in a sequence.

**An RPMh vote can succeed and change nothing, in three ways.** The TCS indices
follow the DT's `qcom,tcs-config` pair order, ACTIVE first: the apps RSC
(`rsc@17a00000`, `qcom,drv-id = 2`, drv-2 at `0x17a20000`) declares
`<ACTIVE_TCS 3>, <SLEEP_TCS 2>, <WAKE_TCS 2>, <CONTROL_TCS 0>`, so TCS 0-2 are
ACTIVE, 3-4 SLEEP and 5-6 WAKE. A command written to a SLEEP TCS does not run
while the AP is awake: it reads idle with the trigger set, never raises the RSC
done bit, and the caller still reads success. A level resource takes the
**corner index** into the cmd-db table, not the level value (mainline
`rpmhpd_send_corner` writes `.data = corner`), so writing the level `0x1a0`
runs the command and the RPMh rejects the data while the rail stays where it
was. And a batch's per-command status `0x10101` is ISSUED|COMPL with the
response flag clear - a normal completion, the same value the GPU's own batch
reports - so it is not an error. The ADSP's `cx`/`mx` are the `lcxlvl`/`lmxlvl`
level regulators its node names, and the vote carries that level's index
(`docs/ADSP_BRINGUP.md`).

**The modem FAT is no longer stock.** The 2026-12-01 ADSP experiments
put `adsp.*` images into the modem FAT, which is not why the auth failures
happen (they predate the writes) but leaves `modem` off the never-written list.
Restoring it is a `fastboot flash` of the stock image and needs the user's
explicit approval first; until then, do not treat the FAT as evidence of the
vendor's layout.

**`ml_io_map()` traps twice: it never unmaps, and an early mapping dies.** The
I/O submap is 8 MiB, so re-mapping a 128 KiB touch DB per lookup, 4 MiB of SPMI
channels for one byte, or a driver's windows on every command (BT mapped 480 KB
per `btuart`) exhausts it: the first command after boot works, the next aborts.
A request larger than the free hole blocks in `kmem_alloc(KMA_NOFAIL)` instead
(Venus's 1 MiB SMMU map hung its worker: use `ml_io_map_unmappable`). The same
window limit makes `flush_dcache64(pa, ..., TRUE)` spin on a low-bank PA; pass the VA.
Map each window once and keep it (`0179`), and remember it belongs to one APID --
the next peripheral re-maps or the byte lands in the previous page. A mapping
taken before `STARTUP_SUB_KMEM` comes from `virtual_space_start`: once the VM
owns that space the next read is a bus abort (`fault_code=0x10`), which is why
`0087` re-maps GICD/GICR after the VM is up and `0062` keeps the early framebuffer alias.

**`delay()` takes microseconds.** Venus's "after 1 s" `CTRL_STATUS` poll was
`delay(1)` (1 ms total); at 1 ms per try the same firmware answers `0x40000001`.

**The HFS journal cannot be replayed, and a dirty volume hides as a dead kernel.**
The `HFS_ENABLE_JOURNALING` sysctl creates one, and then every mount hangs *before*
the framebuffer: no ring, no userland left to undo it. `mondriannojnl=1` mounts
ignoring it; the disable sysctl panics (`journal_close(NULL)` has no NULL check),
and a copy of `backup/ios-root.simg` expanded and repaired with `fsck.hfsplus` mounts a volume that will not.

**A record whose size outruns its blocks is what marks the volume.** `ExtendFileC`
reserves blocks without touching the disk (`kEFDeferMask`) and grows the size with
them; giving the reservation back for a real allocation that then fails leaves the
size without the blocks, and the record goes to disk because
`hfs_prepare_fork_for_update` only checked invalid ranges (`0365` trims it). Every
lookup then fails `EINVAL`; `0364` presents only the bytes the blocks can back.

**The ABL does not hand the ramdisk over.** It gunzips it, and the bytes at
`/chosen/linux,initrd-start` are not the payload: that travels **appended to the
shim image** as an LZ4 blob (`shim/out/payload.lz4p`, unpacked by `shim/lz4.c`).
Never write the blob over `shim/out/payload.bin`, the raw payload (a header
promising 0 bytes, so `LOADER cannot unpack the payload`); the checker is
`tools/check-shim-blob.py IMAGE`.

**The shim is not a no-op, and it can hide kernel bugs.** The full shim runs
`test_gic()` before the jump: it arms `CNTV_TVAL`, storms until it gives up and
leaves the UFS warm. With `SMALL_SHIM=1` the kernel arms the timer itself
(`0173`) and wakes the UFS, and `test_ufs()` faults on a fastboot boot, so that
build also needs `SHIM_NO_UFS`. IRQ lines and no `MONDRIAN EARLY` means the
shim, not the kernel.

**A UFS call without the probe writes to a made-up address.** `board_ufs()`
sets `ufs_base` from the live tree's `qcom,ufshc` `reg`, but the node sits on a
1/1 bus and `fdt_node_regs()` reads the root's 2/2: the base becomes the address
cell in the high half and the size in the low half (`0x01b8400000003000`, shown
as `UFS at=00003000`). A `ufs_base == 0` guard misses it because the value is
not zero; the first `scsi()` store then faults with `ESR 0x96000040` (address
size fault, `DFSC 0`, MMU on with a 36-bit VA) at `FAR` equal to that base plus
`0x58`. So `SMALL_SHIM` must never call `ufs_read()`/`ufs_part()`/`ufs_set_base()`
with a `reg` it has not verified, and the recovery chainload takes the vendor
ramdisk from `/chosen` instead of the disk.

**fastboot serves 768 MiB per download and cannot split a raw image.** A bigger
raw file is resparsed and fails to read back; flash sparse (`tools/mk-simg.py`).

**Kernel timeouts stop after userland starts.** Threads paced by
`tsleep(timeout)` wake once and never again; pace from work (`0100`) or `delay()`.

**The console paints the kernel log and scrolls.** `0210` clears the panel once
and scrolls half a screen at the last text row, `0213` paints from the log thread,
and `0005`'s fbcon puts text over the ABL logo. `0351` gives the panel to the
compositor at its first swap and `0352` sends a survived kernel abort to the ring;
`mondrianfb_noconsole=1` takes the screen at probe, `=0` is the only log with USB dead.

**dyld ignores `DYLD_INSERT_LIBRARIES` unless the MAC policy named exactly
`AMFI` answers `__mac_syscall` 0x5a.** Any other name returns `ENOPOLICY`;
dyld then drops the variable silently (no error, no crash, the process stays
healthy) and the library never loads. `0108` registers `AMFI` and allows
everything for 0x5a and 0x60.

## UFS bring-up, the sequence that works

UFS 3.1 host at `0x1d84000`; the sweet driver's register names still exist but
the UTRD is 16 dwords and the PRDT entries are 64-bit. The sequence that wakes
it — GCC branch, transfer-list takeover, `hce 0x1 hcs 0x10f`, START STOP UNIT
active on the well-known LUN `0xd0`, then TUR on LUN 0 — is in the
`mondrian-ufs-debug` skill. The ABL leaves the UFS powered on a normal boot and
powers it down in fastboot; the kernel brings the host up itself either way
(`0074`-`0076`). Wait loops are spin counts, not `delay()`: a wait that never
completes has to be non-fatal and dump `hcs/is/dbr` plus the UTRD. The write
path is `0090` (WRITE(10), read-modify-write, SYNCHRONIZE CACHE).
`0516` bounds the GPT entry table with `nent > BOUNCE_SIZE / esz`: the earlier
`nent * esz > BOUNCE_SIZE` was a 32-bit product that a corrupt header could wrap,
passing the check and asking `ufs_read_blocks()` for a bogus count.

## Display

The panel is **command mode** (`dsi_cmd_mode`, boot arg
`msm_drm.dsi_display0=qcom,mdss_dsi_m11a_42_02_0a_dsc_cmd`, 1440x3200, DSC;
the property list is in `docs/MONDIAN_REFERENCE.md`), so it needs one
`CTL_START` per frame: a store into the framebuffer memory never reaches it,
and the ABL's scan is not a driver. The ABL leaves a 43 MiB splash carve-out at
`0xb8000000` (`0x2b00000`) that the DPU scans; the kernel writes the same memory
through the early WC alias. The boot arguments call it RAM: keep the frames off
the free list (`mondrian_page_is_screen()`) or `vm_page_init`'s assert fires
(`0083`); `0085` presents IOSurface swaps through `AppleCLCD` on
`/arm-io/disp0`.

**A frozen interface is the bootloader's autorefresh.** It leaves
`INTF_TEAR_AUTOREFRESH_CONFIG = 0x8000003c` (60 frames) and
`INTF_TEAR_CHECK_EN = 1`; clear both **before the first `CTL_START`**, or the
interface stops after 60 frames and only `CTL_SW_RESET` (`0x030` = 1) brings it
back. `CTL_START` (`0x01c`) bit 0 clears on completion and stays 1 if it never did.

**A short DCS write is four bytes,** `(type << 16) | data0 | data1 << 8`; the
`0xc0` long form is dropped by the panel and the 120 Hz switch stays at 60 (`0408`).

**The kick is the default.** `MondrianFramebuffer` writes the frame, `dsb sy`,
`CTL_FLUSH` (`0xc00607ff`) then `CTL_START`, Normal Non-cacheable: CTL0 is the
active controller, INTF1 the interface, and both timing-engine enables are 0.

**`copy avg` is the whole swap, not the copy.** In `MondrianFramebuffer::swap()`
the `fCopyTicks` window starts before the GPU fence wait and the cache clean, so
a row reading `copy 5170 gpuwait 4143` and one reading `copy 1133 gpuwait 0` are
the same 18.4 MB at 15-19 GB/s: the memcpy is about 1 ms and the rest is the
drain behind the GPU's writes. `mondrianfb_gpuwait=0` isolates the copy; a row's
`copy avg` does not, and reading it as a memcpy cost sent a whole patch at a
target that was not there.

**Direct scanout is slower and strands the bootloader.** `mfs=4` (`0410`) holds
the surface on the glass for a period (68-71 fps against 81-87 with the copy);
even `mfs=2` leaves ABL with **no USB at all** on a warm reset, and restoring the
bank's registers does not fix it. The copy path is the default.

**Brightness: one DMA path, one low page.** DCS `0x51` only reaches the panel
through the embedded DMA (a FIFO send wedges the engine: `INT_CTRL` `0x500`,
no `DMA_DONE`; reset the FIFO first), and `DSI_CTRL.CMD_MODE_EN` stops it
reporting completion. `DSI_DMA_CMD_OFFSET` is 32 bits while the window starts at
`0x840000000`: the splash's last page, `0xbaaf0000` (`shim/board.h`), is the only
low page this port owns. `mondrianbl=<DBV>`
(0xfff full scale), `bl LEVEL [FMT [CMD]]` and `IOMobileFramebuffer` selector 100
(`0314`) set the level, `mondrianblfmt` the byte order; `brightness-nits` 0 is
"display asleep".

**The battery's VADC read: sleep, never poll.** ADC7 has no polling mode, so a
reader that polls the arbiter's EOC word takes the *previous* conversion (0.8 V
to 11 V in one series), and `DATA0` is the low byte. `0304` waits, checks EOC
and fault, publishes only a pair that agrees (`sav` prints one), and stays off
the frame path: in `vsyncFired` that wait was `1 frame in ~5000 ms`.

## Keys over SPMI

The shim no longer shows a boot menu: `shim.c` boots the payload directly and
the key probe still runs, because the status bytes are worth a photo of a failed boot.

The arbiter is version 7: observer channel stride `0x20`, APID
map at `core+0x2000+4n`, owner table at `cnfg+4n`. `KPDPWR` is bit 7 (power),
`RESIN` bit 6 (volume down — hence no `vol_down` node); volume up is PM8350
GPIO6 on peripheral page `0x8d`, level bit 0, held LOW. A PMIC gpio is its own
page (`0x88 + index - 1`), and the PON node has no `__symbols__` label: find it
by the `pon` compatible. A refusal prints
`spmi code N` with N naming the failing step in `shim/spmi.c`: one photo names
it. A failed transaction is a busy arbiter, not a broken bus -- the battery's
conversion runs on it every 2 s -- and treating one collision as fatal ended
button polling for the rest of the boot; `keys` prints the poller's state and
one live read of both registers.

**The APID table cannot be written from the AP.** It only holds what XBL gave
EE0 (540 of 1024 here, `si APID` over the USB channel); the charger has no entry
at all (`ppid 0x310`, PM8350B's SMB5) because `pmic_glink` on the ADSP reaches
it. An `smw` write wedges the arbiter: the SPMI thread never returns and the ADC
tick dies with it, while ping still answers.

Other ports worth reading, with what each solves and its licence: `docs/REFERENCE_PORTS.md`.
