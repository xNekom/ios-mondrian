# The mondrian patch series

The XNU patch series for the **POCO F5 Pro / Redmi K60** (`mondrian`, Qualcomm
SM8475 / Snapdragon 8+ Gen 1). It is parallel to `xnu/patches/`, which stays the
working `sweet` series: different SoCs, and the patches are not
interchangeable.

The CI picks a series with the `board` input of `.github/workflows/xnu.yml`:

| board | series | machine config |
| --- | --- | --- |
| `sweet` (default) | `xnu/patches/` | `SWEET` |
| `mondrian` | `xnu/patches-mondrian/` | `MONDRIAN` |

## What is in here

| Patch | What |
| --- | --- |
| `0001`–`0002` | the machine config for SM8475 (ARMv9.0, 16 KiB pages, GICv3 with eight redistributors, no PAC) and `config/MASTER.arm64.mondrian` |
| `0003`–`0055` | the generic half of the sweet series: RAM disk root, mockfs, AMFI, HFS+, BearSSL, the console, the crash log, the HID services, the SMP and the iPhone identity |
| `0056`–`0062` | the page-size work (commpage, zone map VA, bootstrap VA zone, no physical timer write, framebuffer alias reservation) and the first UFS 3.1 root device (`0059`); `0058` went away with the 4 KiB software page size |
| `0063`–`0069` | boot diagnostics and the interrupt path: `bsd_init` trail, console beacon, EL1 timer interrupt |
| `0070`–`0082`, `0086`, `0090`–`0116` | the UFS 3.1 root device, its wake sequence, the write path (`0090`), the task name in an unclassified abort (`0091`), the console's 64-bit clear (`0092`), bounded key-store calls (`0093`), the duplicate-surface lookup backboardd needs (`0094`), the userland sampler (`0095`), persistent logging with post-root startup and readback verification (`0096`–`0097`), the iOS swap path and `/private/var/vm` (`0098`), the dump's comma-separated term list (`0099`), the log/sampler paced by the UFS write path instead of dead timeouts (`0100`–`0101`), the one-shot detailed sampler dump (`0102`), the writer woken by console output (`0103`), the dump's six-line tails (`0104`), the console tee at the funnel point (`0105`), the opt-in personas/display diagnostics (`0106`), the lost-wakeup/exit-log fix (`0107`), the `AMFI` dyld-policy answer (`0108`), the target-aware detailed-sample trigger (`0109`), timer/GIC register snapshots (`0110`), the CNTV IMASK correction (`0111`), per-daemon injection modes (`0112`), the sampler kept out of the console and UFS paths (`0113`), the display mode plus empty `IOAcceleratorES` that let CoreAnimation fall back to its software renderer (`0114`), the panel written through the console alias with the console paused without unmapping it (`0115`), and the vtimer PPI fix (active state, Group 1 modifier) with the timer/interrupt diagnostics (`0116`) |
| `0083`–`0085` | panel memory reservation, IOSurface/IOMobileFramebuffer presentation (`0084`'s colour-bar self-test is off since `0208`) |
| `0087`–`0089` | GIC remap after the VM takes over, `VFS_ROOT` errno before the panic, unsealed root accepted |
| `0117`–`0180` | the hardware bring-up after the display: the Goodix touch (TLMM, GENI SPI, 220 KB firmware, vsync reports), the GPU probe (GMU SMMU and firmware, HFI power tables, GX, the ARC votes), the `0173` timer arm, the boot bisect marks, the canvas CFData types, and the cmd-db/RSC mapping cache |
| `0181`–`0184` | the CP path and its SMMU context (`0181`), the `MondrianGPU` user client (`0182`), the surface wrap refusal (`0183`) and the inert `mondrian_gpu_uc_*` fallback when the local CP profile is absent (`0184`) |
| `0185`–`0202` | the submission path: the CP's SMMU ASID invalidate when the tables change (`0185`), diagnostics that survive a wedged CP (`0186`–`0188`), the GPU left stopped after a missed fence (`0191`), the draw-state expansion behind `gpunostate=1` (`0193`, `0195`), the doorbell written from its own thread and then defaulted back to inline (`0196`, `0197`), `gen7_start` + `CP_ME_INIT` behind `gpuinit=1`/`gpuinit=2` (`0198`), and the diagnostics that answer the wedged draw: `CB_FAR`/syndrome in the dump (`0199`), the latched-SMMU-fault clear plus a page-table walk for the faulting address (`0200`), and kgsl's IFPC/IB1LIST bracket, which is what lets the first draw fence (`0201`, behind `gpunomark=1`), and the submit-step markers plus `RBBM_STATUS` that say where a boot died (`0202`) |
| `0203`–`0216` | what made the first draw complete and then stay healthy: the bracket off by default (`0203`), kgsl's ring wrap with backpressure (`0204`), the `uc enter` marker (`0205`), a 512 KiB CP page-table region (`0206`), IOVA range reuse (`0207`), no colour bars over the boot logo (`0208`), the digitizer event marked display integrated so backboardd delivers it (`0209`), the kernel log painted on the panel with a page scroll (`0210`), GPU buffers allowed above the lowest 4 GiB (`0211`), a console painter the log cannot outrun (`0212`), that painting moved off the printf path into the log thread (`0213`), the console following the newest line and reporting its rate (`0214`–`0216`), and the GPU keepalive held around every register read by default (`0215`) |
| `0217`–`0230` | the frame path: the CP's page tables covering the whole IOVA window (`0217`), the console painting every line (`0218`), more than 64 buffers a submission (`0219`), the kernel installing the CoreAnimation dylibs at boot (`0220`), writing back only the buffers the CPU touched (`0221`), a cheaper ring clean and one rptr read a lap (`0222`), the wallpaper's poster extensions getting the UI library (`0223`), the CP proving it consumed the bring-up before the ring is published, the lap end published and waited for on wrap, and `cpstress=0` (`0224`), the ring clean keeping the low 14 bits of the 16 KiB page offset (`0225`), `gpuperf=N` moving the GMU's default perf vote off kgsl's 285 MHz (`0226`), real cache maintenance (`0227`), the off-by-default `BIT(27)` event bisect (`0228`), the off-by-default A725/A730 SP warm-up stream (`0229`), and the fix that points its nested IB at the PM4 stream at `iova+64`, not at the shader at `iova` (`0230`) |

| `0231`–`0252` | the surface and 2D paths: `RB_DONE` and the render target (`0231`–`0232`), surface IOVA and the 2D fill/readback probes with their spill, physical-address, scan and sysmem variants (`0233`–`0250`), submission timing (`0251`) and the sync-map limit (`0252`) |
| `0254`–`0263` | the measurement path: touch at 60 Hz (`0254`), the HID drag probe (`0255`), the framebuffer vsync selector and console pause (`0256`–`0257`), HID wake (`0258`–`0259`), the memory line, the selector log and the wired breakdown (`0260`–`0262`), and the digitizer event marked integrated (`0263`) |
| `0264`–`0266` | iteration and the ring: the userland hook carried as a kernel blob so a dylib change costs one kernel build (`0264`), the wedged-ring diagnostic that names the submission (`0265`), and the lap boundary closed the way kgsl closes it, with a 128 KiB ring and a fenced doorbell (`0266`) |
| `0267`–`0269` | the geometry and its cost: `BOOT_LINE_LENGTH` raised to 1024 so a long measurement cmdline is not silently cut (`0267`), the canvas scaled through a column map built once and a lookup-free 32/25 block of 16-byte stores instead of a 64-bit divide per pixel (`0268`), and the fps line split into `clean avg`/`scale avg` so the next optimisation has a number to aim at (`0269`) |
| `0270`–`0283` | the cadence: the part's report rates on the fps line (`0270`), the reports read on every look while a finger is down (`0271`), the canvas scale in 16-byte NEON lanes (`0272`), the interval between frames and the finer buckets (`0273`, `0275`), the vsync armed from a deadline chain and its clock printed (`0274`), one touch position per display tick (`0276`), a five-second-in-ten window without the panel copy and the point counts (`0277`, `0278`), the frame presented at the tick instead of on the renderer's thread (`0279`), the unattended drag (`0280`), the records each tick was handed (`0281`), two finished frames queued so a burst spreads over two ticks instead of holding one for two periods (`0282`), and the sweep's shape: horizontal, with the unlock swipe behind `mondriandragunlock=1` (`0283`) |
| `0284`–`0288` | the CPU and the tick: the four A510s levelled through `l2-access-penalty` (`0284`), the `IOMFBDisplayRefresh` property the window server paces its link on (`0285`), the touch tick sampled after the drain so one event comes out per tick (`0286`), UI-priority threads taking an idle X2 first (`0287`), and the publish moved to the first report of the wake with the report thread woken before the panel copy (`0288`) |
| `0289`-`0296`, `0298`-`0303` | what the live tree had and the series did not: the panic and fault report on the HUD rows, the secondary-core stage marks and the lock-owner panic (`0289`), the small-core scheduler made opt-in and its topology line (`0290`), the command-mode panel's per-frame CTL start and the host's panel capture (`0291`), the GPU buffer histogram and the on-demand `VMSTAT` line (`0292`), the USB gadget and the control channel (`0293`), the upstream-clang/SDK build gaps (`0294`), the final physmap with the framebuffer alias and the opt-in panel console (`0295`), the memory accounting that closed the window plus the `CONFIG_JETSAM` the config had left out (`0296`), the gadget re-arming its endpoints after a bus reset (`0298`), the EPSS governor that takes the idle clusters off their top row (`0299`), the touch edge bit that makes the home and app-switcher gestures work (`0300`), the SPMI poller behind the power and volume keys (`0301`), the black frame that takes the last picture off a sleeping command-mode panel (`0302`), and the panel that follows the power key and the finger (`0303`), the battery level published as an `IOPMPowerSource` from its own thread (`0304`), the panel's brightness through the DSI command DMA (`0305`), the Settings probe carried in the kernel image (`0306`), the gadget quiesced before a reset (`0307`), the `poweroff` order (`0308`), and the restart reason written to the PMIC SDAM so `reboot` reaches fastboot (`0309`), and the DWC3 reset retried and reported when the bootloader did not leave the controller clocked (`0310`), and the control channel's `wfile`/`wstat`/`kill`/`say`, which replace a file in the mounted root and signal a process inside the same boot (`0311`), and the DWC3 reset a cold boot can complete with the PHY powered and the PIPE clock taken from UTMI (`0312`), and the eUSB2 repeater's rails voted through RPMh, without which the link never trains outside a fastboot handoff (`0313`). `0335` is the mass-storage interface: a third interface, bulk-only over the GPT `userdata` partition, read-only, kept out of the descriptor until its endpoint pair can carry a byte (`docs/MONDIAN_PORT.md`). `0336` publishes `IODeviceTree:/options` with the kernel's command line as `boot-args`: `watchdogd` reads it there and traps when it is missing, which was a crash every ten seconds (`docs/UI_PERFORMANCE.md`). `0337` adds the PMIC die temperature on the USB channel (`temp`), the first channel of the thermal work. |

| `0344` | the window server's injector, behind `mondrian_gpu_hook=1`, so `backboardd` can pick CoreAnimation's GLES renderer; the CP bring-up stress off by default |
| `0354`-`0355` | the sandbox's request 4 (container path) answered from `CFFIXED_USER_HOME=` instead of `ENOENT`, so an application extension can start (adopted from HakiOS, `docs/MONDIAN_REFERENCE.md`); and the root flushed with `MNT_WAIT` before `reboot`/`poweroff`, so a reset no longer drops the HFS+ allocation bitmap. `0376` prints the blank timer's parsed seconds and, behind `mondrianbtrace=1`, the age of the last present and the input grace every ten seconds; it named the last-wins boot-argument rule that had kept the timer at 0; `0398` grows the 16 GiB root to the userdata partition on its first writable boot, leaving the console ring at the end of the partition outside the volume; `0399` adds the `com.apple.uart.sk.bluetooth` kernel control the H4:POSIX transport connects to, keeps the tty for the daemon's address check, and translates the daemon's legacy LE scan pair to the extended one (the chip refuses the legacy pair), turning the extended reports back into the legacy form it parses, searches a classic inquiry response for its EIR name (the firmware prefixes it with junk) to bridge onto the matching LE report, and forwards Remote Name Request unchanged (an earlier revision padded it to eleven parameters and the controller answered 0x12); `0400` traces that control's lookups and connect path in the ring; `0401` keeps every freed IOVA range and names the `gem_new` step that refuses; `0402` gives an app in `/Applications` the picture bridge alone, matched on the whole exec path (`cn_pnbuf`; `cn_nameptr` is the last component there), with the app bridge answering the CGImage to UIKit and the surface to QuartzCore's commit; `0403` gives the UI hook to `kbd` and `Spotlight` (bit 11, part of the default mask), where the software keyboard's layout lives; the hook corrects the automatic's 414 pt frame to the 480 pt panel; `0404` prints `MONDRIAN KILL: <name>[<pid>] by <name>[<pid>]` for every SIGKILL, because an app that is reaped names no sender; `0412` makes a submission carry the buffers the client marks as CPU-written (`MSM_SUBMIT_BO_CPU_WRITE`), so with `gpusyncwrites=1` the kernel writes back only those instead of every mapped buffer (`tools/mesa/mondrian-gpu-writes.patch`); `0413` votes the PM8350B haptics boost through PMK8350 SDAM/PBS, keeps HBST read-only and adds `hapb` plus the SDAM read block; `0414` adds `hapv MV` so VMAX can be changed from the live ring without another kernel build; `0415` adds the opt-in Wi-Fi W1 worker (`mondrianwifi=1`): PCIe0 rails/clocks/PHY/link and QCA6490 config identity, with bus mastering off and no DMA/SMMU/MSI/MHI/firmware; `0416` adds the opt-in AW88261 identity probe (`mondrianaudioprobe=1`), bit-banging SE15 I2C to read `0x2113` from `0x34/0x35` without clocks, rails, ADSP or control-register writes; `0417` adds guarded single-register 32-bit MMIO for hypervisor-trapped spaces; `0418` programs an apps-SMMU stage-1 context and SID `0x1c01` route with a wired canary; this phone reports `ATOSNS=1`, so the measured milestone is context/route proof without endpoint DMA or an ATS walk; `0419` exports the shared SCM call loop; `0420` adds opt-in Venus PAS 9/HFI bring-up and HEVC decode (`mondrianvenus=1`) with a file-provided, provenance-verified `vpu20_4v.mbn`: dual-SID SMMU (`0x2180`+`0x2187`), Bank 0 release/Bank 1 queue after `SETTINGS_CHANGE`, `RESUME`+`DRAIN` return a filled 128x128 NV12 frame (`data=24576`), and Annex B access-unit streaming with two input buffers in flight decodes a 60-frame 128x128 HEVC sample 60/60, a 320x240 6-frame sample 6/6 and a 1280x720 3-frame sample 3/3 with stride from the first port change and 720p buffer/SMMU sizing; `mondrianvideo=1` retains filled raw slots and `/dev/mondrian-video` serializes them as a 32-byte header plus NV12 for userland; without `mondrianvenus=1` the node is a streaming decode service (`MV_IOC_OPEN/EOS/CLOSE/GEOM`, one Annex B AU per `write()` with two BS slots in flight, NV12 frames in a four-frame read ring), measured 720p 3/3 from userland |
| `0615` | the ath11k module linked into the kernel: the board half
(`bsd/dev/mondrian_wifi_bundle.c`: `lx_platform`, `nw_board`, a physically
contiguous uncached DMA arena, firmware reads, the control transport
`cfg80211_init` binds), the driver's 1 MiB BAR window mapped from
`kernel_map`, and the W18 entry point behind `mondrianwifistack=1`
| `0616` | the side button published as Keyboard/Keypad Power (0x66) instead
of Consumer Power, so backboardd times it like stock iOS (tap locks,
hold summons Siri, hold with a volume key raises the power-off slider,
tap with volume up screenshots) instead of locking on any press
| `0617` | the panel blank deferred to a power tap's release (<600 ms), so a
held press no longer blacks the panel instantly and long-press gestures
get their chance
| `0618` | power held two seconds (without volume-up) powers off cleanly
from the SPMI key thread (`mondrian_poweroff`), since backboardd never
engages its long-press gestures for our HID button service

| `0609` | the PCM test samples the pads with signal in the ring (the tool behind the 128-bit frame finding) |
| `0610` | the soft TDM default frame is four 32-bit slots (128 bits), so the AW88261 pair locks (`0x0311`) and plays |
| `0611` | the `adspsoft` bring-up keeps the four-slot frame instead of resetting it to 64 bits |
| `0612` | hBoost PBS bytes go to SID 3 and VSET is forced on every play |
| `0613` | the hBoost SDAM write goes past the ownership gate |
| `0614` | the hap_cfg SDAM is PPID `0x09d` on this unit's SPMI map |
| `0619` | the side button returns to the Consumer page; `0616`'s Keyboard page did not engage long-press (measured, no gesture) |
| `0620` | the buttons service shape SpringBoard's gesture arbiter recognises (Telephony `0x0B`/`0x01`, built-in); no long-press measured yet |
| `0621` | the buttons service transport names CoreDevice; untested on the phone |
| `0622` | the `irqregs` ring command and IRQ line sample counters; used to prove GPIO21 asserts low |
| `0623` | UI-hook mask bit `0x2000` for migrationpluginwrapper |
| `0624` | `wfile` path buffer 96 -> 256 bytes |
| `0625` | `ls` takes an optional entry count |
| `0626` | HFS `ls` pagination does not lose records (32-entry cap on a 319-entry directory) |
| `0627` | UI-hook mask bits `0x4000`/`0x8000` for installd and installcoordinationd |
| `0628` | `aks_get_lock_state` returns the `ss` flags so the first-unlock gate opens |
| `0629` | inject the UI hook into `MobileInstallationHelperService` so the HFS+ copy path is fixed |
| `0630` | `wfile` accepts spaces in the path |
| `0631` | the GPU drops to the idle OPP (index 2, 285 MHz) after a quiet second and raises the active vote before the next submission (`gpuidle=0` disables) |
| `0632` | the board supplicant handles the WPA2 group-key msg1/msg2 at stage 9 (unwrap GTK, install, reply; read-verified, live rekey not observed) |
| `0634` | glblob=1 carries the app picture bridge (`mondrian-layer-bridge.dylib`) as well and writes it once at boot, so SpringBoard and every app keep the snapshot/contents bridge after a fresh root (`0633` was the reverted fb double-buffer prototype, now declared in `GAPS`) |
| `0635` | stepped thermal ceiling: four levels at 76/80/84/88 C (3/5, 1/2, 2/5, 1/4 rows with a two-row floor) and one-step releases with hysteresis, instead of the 84 C row-0 cap; the first step sits at 76 C because the phone idles at ~65 C and the old 72 C cap engaged within seconds of scrolling (measured 2026-12-17) |
| `0636` | Apple80211 surface for `wifid`: selector 0/1/7 user client, `SIOCGA80211`/`SIOCSA80211` on en0, class-6 KEV events, cached scan results with a fresh scan before associate; Settings lists/joins networks and DHCP runs on en0 |
| `0637` | camera probe votes the Android always-on rails `pm8350c_bob` (`bobc1` 3296 mV), `ldoc9` 3200 mV and `ldob2` 3075 mV; the CCI bus stays 0/0 (needs the meter) |
| `0638` | scrub the boot-logo dot pill (dark/grey/dark bands at panel y 2126..2142, x from 648 growing right) in the straight present copy when the pattern is in any rect column; `mondriandot=0` logs only |
| `0639` | touch report thread keeps the published finger state when a wake finds no report waiting, instead of reading the cleared buffer as a lift and restarting the gesture next wake |
| `0657` | clean the 16 KiB GMU HFI buffer with the manual `dc civac` helper before the doorbell, before the CM3 start and before each reply poll; the doorbell-led flush raced the GMU and left 3 of 12 boots without a GPU service (`hfi vote r 0`, `cp clock cntl readback 0x0`), and 12 of 12 boots published the service after it |
| `0658` | map every permanent Wi-Fi premap window (PARF/PHY/DBI/ELBI/iATU/CFG/TLMM, the APPS SMMU window and the BAR) with `ml_io_map_unmappable(..., VM_WIMG_IO)` in `kernel_map`; the shared 8 MiB `io_submap` was exhausted and the USB repeater probe's `ml_io_map()` hung after `premap bar done` (measured 2026-12-18) |
| `0659` | cap the ath11k bundle log at 32 lines a second with a suppressed count (83k warnings in one 4 MiB capture before, ~440 KiB/s of console writes while idle); `tools/wifi/fix-reo-hp.py` also limits the invalid `buf_id` (with ring/mac/tp/hp), `msdu_done` and invalid MSDU length warnings to the first eight and every 4096th |
| `0660` | sleep the ath11k bundle worker 4 ms when idle instead of 1 ms (~850 wakes/s before) while the busy path still spins without sleeping, and print `bundle_status` every 2000 loops instead of 500 |
| `0661` | map each core to its EPSS domain by the ADT core number (`reg` Aff1<<8) instead of topology `cluster_id`, which `0347` collapses to the P/E type: domain 2 (X2) had no core and stayed at the thermal row 12/20 (2246 MHz) while domain 1 averaged A710s with the X2; each cluster now follows its own busy fraction and the X2 decays to row 0 when idle |
| `0662` | point the Wi-Fi endpoint's MSI at a reserved scratch page at the top of the DMA arena instead of `BUNDLE_IOVA`, whose first allocation is `hal->rdp`: MSI writes were overwriting `rdp[0]` (REO2SW1's head pointer) with vector numbers, making the driver sweep stale REO descriptors (`invalid buf_id`, `invalid msdu len`, `msdu_done` drops) |
| `0663` | free every GPU buffer in `freeAll()` (advancing an index while `bufferFree()` swap-removed entries left about half the array leaked on client close) and raise the per-client GPU buffer table from 8192 to 32768 with a 131072-slot hash, so a boot's GPU working set no longer hits `gem_new refused (buffer count)` and crashes `libOSMesa` under backboardd during repeated Control Center open/close |
| `0664` | vote the GPU active OPP (index 13, 900 MHz) from `mondrian_gpu_uc_submit` as soon as a submission arrives after the idle vote, instead of waiting for a finger down or two 250 ms presentation windows; the first frames after an idle pause had run at 285 MHz with 16-32 ms submits. The idle/active state is an atomic 0 active / 1 idle / 2 voting flag so the framebuffer tick and the submit path cannot send two HFI votes at once |
| `0665` | run the EPSS governor at 100 Hz with a time-based 50 ms one-row decay, follow the busiest core of the two performance domains (A710 and X2), set a rising load at once and hold them at the top while a finger is down or a frame was submitted/presented in the last 200 ms, keeping the A510 domain on the cluster average and smoothing; domain 1 had stayed near rows 6-10 (1.3-1.65 GHz) while one render thread was its critical path |
| `0666` | apply the iOS 16 `0x7fffffff` `minutesToIdleSleep` sentinel conversion when `MONDRIAN` is defined too: the kernel builds with `XNU_TARGET_OS_OSX`, so the `!XNU_TARGET_OS_OSX` guard skipped the conversion and the idle timer overflowed to 49.7 days (`4292567296 ms`), matching redfin's IOPMrootDomain fix; prerequisite for the real auto-lock path (phase 2.8) |

`0085` is the IOSurface + IOMobileFramebuffer pair. Each patch's symptom and
the trap behind it are in `NOTES.md`. The series count in "Applying it" below is
`tools/check-patches.sh`'s `NN/NN` line, not a constant.

## Applying it

```
git clone --depth 1 --branch xnu-8796.141.3 \
    https://github.com/apple-oss-distributions/xnu.git xnu8796
tools/apply-series.py xnu8796 --series xnu/patches-mondrian --machine MONDRIAN
```

A patch that does not apply fails the CI run (the workflow's "No skipped
patches" step greps dxb's log), but it costs a run; the command above (or
`tools/check-patches.sh`) names it in seconds. Its `NN/NN` line
is the count for the current series. Two traps it catches: `git apply` rejects a hunk
that ends with added lines and no trailing context, and a patch touching a
staged source (HFS, BearSSL, libpthread) only applies after its staging script
ran; `NO_STAGE=1` makes `0036` fail for that reason alone. A *cancelled* job is
reported as `failure` too.

`tools/validate-repo.py` is stricter than `git apply`, and three of its
findings on this series are known and harmless: the prose preamble of `0087`
(its diff starts further down, which `git apply` accepts) and a hunk count in
`0060`. Every patch applies with `git apply`; CI validates the kernel build.

## What is still missing

The open subsystems are in `docs/MONDIAN_PORT.md`. `HARDWARE_PATCHES` in
`tools/port-series.py` marks the sweet patches that need a hardware delta; a
new port starts there.

`tools/port-series.py` does the mechanical part of a port: it takes a patch from
the sweet series, renames the board identifiers, drops the context lines that
name something a not-yet-ported patch adds, and lists the hunks that need
hardware work.
