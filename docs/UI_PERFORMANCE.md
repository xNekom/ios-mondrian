# UI performance

What makes the phone feel slow, measured from the console ring. The frame
budget is only one of three faults: a static screen draws no frames at all, and
the system spends about three of its seven cores on a launch/crash loop. Which
fault a slow moment belongs to decides what to fix.

Every number comes from a ring dump (`tools/usb-ring.py dump`); the lines are
already printed by the kernel and the injector, so a measurement costs one boot
and no rebuild.

**The poster extension crash-looped and `mondrianwallpaper=1` stops it
(measured 2026-12-05).** AegirPoster and PosterBoard trap in WallpaperKit at the
same pc with the same backtrace (they build a Metal device, and this port binds
no Metal at exec), so SpringBoard relaunched the poster 120 times in one boot:
that is CPU stolen from the compositor, the grey poster previews in Settings and
the poster windows that never fill. The port's own switch, `mondrianwallpaper=1`
(hide the wallpaper/poster windows), takes the loop to **zero** crashes and the
painted still stays on the home screen. Stock iOS would render the poster; the
Metal-over-Turnip provider (`libmondrianmetal.dylib`, `tools/mk-m2v-ios.sh`) is
staged in `/private/var/vm` for the boot that gives the poster a device instead
(0561 appends it to the poster's injection). `driverkitd` still traps three
times per boot on its own; nothing in this port uses DriverKit.

## The Metal window server: 120 Hz tick, 36-52 frames produced (measured 2026-12-06)

The window server runs on this port's Metal (`mondrianmetalui=1
mondrianmetalca=1 metal_m2v=1`: CoreAnimation's plug-in over
AdrenoMetal/metal2vulkan/Turnip) and the panel takes its 120 Hz timing. With
`mondrianfb_fps=1` and a CA animation on screen (`mondriananim=1`) the
per-second line reads `vsync 8333 us`, `intf +110..+116` and `present 36..52`
(`out/ring-fps2.txt`). **The tick and the interface are at 120; the compositor
produces 36-52 unique frames a second, so the UI is not at 120.**

| | measured |
| --- | --- |
| tick and panel timing | 120 Hz (`vsync 8325-8336 us`, `intf +110..+116`) |
| frames the compositor produced | 36-52/s (`fps` and `present`, same count) |
| ticks that found no frame | 68-84 of 120 (`tick 69 51 0 0`) |
| gap between presents | 19.3-27.7 ms average, 43.7-53.6 ms max |
| copy into the panel | 1.4-3.0 ms average (4.1-8.5 ms max) |
| fence wait in present | 0.3-1.8 ms |
| GPU per submission (`gpuacct`) | 3.0 ms of GPU, 2.7 ms of wait, top OPP |
| the hook's display link | 120/s (`MONDRIAN DL: early 600` in 5 s, `iv[1]` 594) |

The GPU is not the limit: `gpuacct` reports 25.9 s of GPU time and 23.9 s of
fence waits across 214 s at `perf 13` (900 MHz), and the panel copy plus its
fence stay under 5 ms. The missing 15-20 ms per frame is CPU on the render
server's side, so the next instrument is the CA plug-in's own `ca_prof=US`,
which samples every thread of the window server and prints the dominant stacks
per named thread. Do not read `tools/usb-ring.py fps` as the frame rate: it
samples eight rows over USB at about 26 Hz and only counts the rows that
change, so it under-reports a moving animation.

**Measured 2026-12-15 on the GLES window server (`mondrian_gpu_hook=1`,
`mondrianfb_fps=1`):** Settings scrolls present 101-112/s and home-screen
page swipes 112-119/s (`tick` mostly in the carried bucket, `vsync`
8333 us, `intf +105..+120`, copy 1.2-3.1 ms, `gpuwait` under 1.7 ms), at
thermal level 1 (68-72 C, domain 0 capped at 1228 MHz); at thermal level
0 (57.6 C, domain 0 at 1324 MHz) Settings scrolls sustained 98-116/s, the
same range -- the governor cap is not the scroll limit at these clocks.
The panel tick
stays at 120 and the misses are the 1-13 ticks a second that find no
finished frame, concentrated at swipe starts and settles. The idle frame
rate is 0-1/s by design; read the meter only while the screen moves and
always next to the `MONDRIAN THERM` level.

**Every frame rate above is a throttled one, and the throttle is the first
thing to rule out (measured 2026-12-06).** The kernel's thermal loop at 72 °C
capped every CPU domain to row 0 (`MONDRIAN THERM: 72.0 C level 2 capped`,
`domain 0 -> 300 MHz`, `domain 1 -> 633`, `domain 2 -> 787`), and the same page
swipes then measured **10-11 fps** with `copy avg 11970 us` and `gpuwait avg
10318 us`; the 36-52 fps boot was at level 1 (62.6 °C), and the 24-31 fps boot
reached level 2. The Metal renderer itself is not the cost: the runtime's own
histograms read `H frame-enc <1=2974` (2974 of 3045 frames encode in under a
millisecond) and the kernel's `gpuacct` puts the GPU at 24.2 s of work in 297 s
(8%, 1.2 ms a submission), so `G commit-to-complete` (~30 ms) is queue and
present waiting, not GPU time. The phone reaches 72-78 °C after a few minutes
of UI work at 120 Hz, and the governor then makes 120 fps impossible whatever
the driver does: record the `MONDRIAN THERM` line next to every frame-rate
number, measure below 55 °C (level 0) or with `mondriantherm=0`, and treat the
governor's row-0 cap as a performance bug of its own, not as a Metal
regression.

**Direct scanout does not engage on this build (measured 2026-12-07).** With
`mfs=6` the per-second line still reads `mode copy` and the scan report is
`frames 0 surface 0 src0 0xb8000000 fsr 0x400 far 0x892001080204`: SRC0 still
carries the physical carve-out instead of the compositor's surface, and the
fault address names the SMMU, so the copy stays. At 83.7 °C with
`mondriantherm=0` the same swipes measured `copy avg` 14.9-16.7 ms and
`gpuwait avg` 13.8-15.5 ms (13-24 fps): turning the governor off does not make a
hot SoC fast, so let the unit cool below 55 °C between runs and record the
temperature with the frame rate.

**0574 takes the GPU's wait out of the tick (measured 2026-12-07).** With the
governor off and the phone at 83-86 °C, the same eight page swipes measured
`gpuwait avg` 2.5-3.1 ms and `copy avg` 3.5-4.1 ms, against 10-15 ms and
14.9-16.7 ms on the previous build at the same temperature; the present count
stayed 18-21/s. The present path is no longer the frame's cap: at about 7 ms of
copy plus fence it fits inside the 8.3 ms period, and what limits the swipe is
the renderer's own frame. The patch queues a record until its fence has retired
(or for two periods), so the panel shows each frame one period later; that
latency is the price of the wait leaving the tick.

**A frame is submitted 20-50 ms after it is committed (measured 2026-12-07).**
The runtime's per-frame rows (`K`/`E`/`FA`, printed by the CA plug-in's
telemetry) put the encode at 0.2-2.7 ms, the GPU work at 2-5 ms (`gpuacct`),
and `scheduled` — commit to the runtime's `Scheduled` transition, which is the
time the scheduler's `vkQueueSubmit` takes — at **20-49 ms**, with 1 or with 14
render passes. `FA` bin 3 (frames at 33 ms or more) reads `I` 44-48 ms, `pg`
45-54 ms (the previous frame's commit-to-complete), `enc` 3-4 ms. Hiding the
wallpaper (`mondrianwallpaper=1`) takes a transition frame from 14 passes /
19.5 Mpx to **1 pass / 9 draws / 4.5 Mpx** and the fps does not move (13-20), so
the passes, the blur and the overdraw are not the limit. Turnip
(`msm_queue_submit`, Mesa 25.0.7) makes one `DRM_MSM_GEM_SUBMIT` ioctl per
`VkSubmitInfo`; it does not merge the runtime's submit infos, so the runtime's
grouped path (`CompletionPolicy::Grouped`, gated on a measured driver fact)
cannot cut the kernel submissions. The original frame breakdown is in
`out/ring-k.txt` (14 passes) and `out/ring-nowp.txt` (1 pass); the next
instrument is the submit ioctl itself, one timestamp around the GPU user
client's submit, not the scene.

**The submit's cost is the kernel writing back every mapped buffer.** The
kernel logs it: `MondrianGPU: wrote back 25 of 27 buffers (131792 KiB), held 2
back (18544 KiB), 4635 us` — 132 MB of cache clean in one submission, 2.5-20 ms,
and a frame makes two or three of them. The per-buffer log (`gpusynclog=1`,
measured 2026-12-07) names the source: every buffer of the fourth submission is
`mapped 1 wrote 0 stream 0` (two are `stream 1`), and the bulk is **three
64 MiB buffers** (the runtime's memory pools) plus the 18 MB surfaces, so this
is not the client's announcement and not a command stream: it is "mapped means
written" flushing the pools whole on every submission. The argument that trusts
the client's `MSM_SUBMIT_BO_CPU_WRITE` announcement was tried the same day: the
runtime announces some big surfaces (216 MB, 19 ms) and not others, and the
glass then shows a black panel with garbage rows (`out/syncw.png`) — the
announcement is not trustworthy for this client, exactly the stale-dword
failure the kernel's own comment warns about. The writeback shrinks only when
the runtime's CPU writes into those pools go through an announced path
(per-buffer `CPU_WRITE` or a flush the driver can see); until then "mapped means
written" is the safe default and the submit keeps costing 4-20 ms.

**The fix that works is `gpusyncmapmax` plus smaller runtime blocks (measured
2026-12-07).** The kernel now defaults to `4096` KiB (the measured exemption:
a mapped buffer larger than that is written back only when it is a command
stream or the kernel wrote it) holds the pools: `wrote back 35 of 40 buffers
(1804 KiB), held 5 back (233008 KiB), 64 us`, and the same eight page swipes
went from 13-20 fps to **58-63 fps**, the home screen correct and the present
gap 15-17 ms (`out/ring-mapmax.txt`, `out/mapmax-b.png`). A kernel mapping that
is write-combined removes the clean altogether but hangs the boot: the CPU's
uncached reads of the large surfaces cost seconds each, and the system stops at
the Apple logo (`out/wc-a.png`); it was reverted the same night. The runtime's
64 MiB pooled blocks were also cut to 8 MiB
(`metal2vulkan-block-bytes.patch`) so a submission names fewer bytes. What is
left is the present path (copy 5-6 ms plus a 4-5 ms fence wait) and the
runtime's commit-to-scheduled, not the writeback.

**A cacheable panel view does not buy the copy back (measured 2026-12-07).** A
surface is mapped twice: the compositor's own view is cacheable, the panel's
copy reads through a Normal Non-Cacheable kernel view, and the two are the
mismatched alias `MONDIAN_GPU.md` records. Mapping the panel's view cacheable
too changes nothing: the same sixteen swipes read `copy avg 5248/6045/5668 us`
against 5.5-6.7 ms before, with the phone at level 1 (69.3 C, 1228/1766 caps,
`present` 43-49, `out/ring-576b`). The change was reverted.

**That 5-6 ms is the GPU's write drain, not the memcpy (measured
2026-12-07).** With `mondrianfb_gpuwait=0` the same swipes read `copy avg
1094/1667/1928 us` and `clean avg 250-431 us`: the 36 MB memcpy takes 1.3 ms
and the rest of the 5-6 ms is the copy starting the instant the fence retires,
behind 18 MiB of DRAM the GPU has just written and the memory controller is
still draining (`tick 74 46 0 0` at a clean 120 ticks, `present` 33-57,
`out/cycle-gpuwait0`). Removing the wait is not the fix either: the copy then
runs while the GPU draws the same surface and the compositor's frames arrive
later, which is the same direction the GL path measured (86 → 74-79 fps). What
the present needs for 120 is the frame's submit plus GPU work inside one
period, so the record is retired before the tick that follows its swap.

**The copy path's swap never blocks, so the panel follows the compositor
(measured 2026-12-07).** The swap wait (`fSwapWait`) is armed only for the direct
scanout (`mondrian_fb_scan >= 4`); with the copy, `swap()` queues the record and
returns. In the best second of the sixteen swipes the panel presented **62**
frames with `copy avg 2336 us` and `gpuwait avg 933 us`, and `tick 57 63` says
57 of the 120 ticks had no record at all; the next seconds read 41-51 presents
with the copy paying the GPU's drain (6.7-7.6 ms) and the wait 5.4-6.2 ms. The
tick is not what limits that rate: the records are missing, and the compositor
produces 50-62 frames a second. Presenting a record as soon as its own fence had
retired was measured against that and came out worse (`copy 5.2-6.5 ms`,
`present` 43-45), because the copy then runs inside the next frame's GPU work
instead of after it. `mondrianmetalca=0` (backboardd composites through the GL
blob) is not a fallback either: it drops the panel to 7-8 presents a second
(`out/cycle-glca`). The m2v CoreAnimation path is the compositor that works, and
its own frame is what has to come down before the panel can pass 60.

**The compositor's own frame is what the home screen pays (measured
2026-12-07).** The runtime's `K` rows give each command buffer: `K22041
t=11166.597s rp9 dr71 kpx14193 cs0 bl0 ctc=22844us` is nine render passes, 71
draws, 14.2 Mpix of render-target area (`kpx` is each pass's
`width * height`, summed, not the drawn pixels) and 22.8 ms from commit to the
completion callback. Under the page swipes they read `rp14-19`,
`kpx19909-24870`, `ctc 29-34 ms`, and consecutive rows are 17 ms apart - a row
spacing, not the frame period (the runtime's `FA` bins are the period; see the
measurement traps). `scheduled` (`E` rows) is 0.3-1.4 ms, so the submit is not the
cost. `ctc` is not the GPU's work either: a three-pass 1.3 Mpix frame in the
same window read 15 ms, so it carries whatever that frame waited behind, and a
per-pixel rate derived from it is not a measurement. What survives is the
period: the Settings list (one pass, 4.5 Mpix) runs at 8.5 ms and the home
screen's swipes at 17. Hiding the wallpaper window does not move it (`rp14` and
`ctc` unchanged, `MONDRIAN HIDE: wallpaper 1 (1 windows)`) and corrupts the
composite, so the wallpaper is baked into the icon surface the compositor
redraws. Mapping the GPU's surfaces write-back instead of non-cacheable
(`MAIR0 = 0xff44`, and every buffer was on index 0, the `0x44` non-cacheable
one) left the same numbers: `rp14`, `ctc` 30-34 ms, `present` 59-60. The next
instrument is the per-pass record (`tu_pass_ring`: memory mode, pixels and the
GPU's own begin/end per pass), which the port already writes to the trace file -
with one catch measured the same day: the trace exists only with `sheng-diag=1`,
the ring does not carry the memory mode (`tu_render_mode_stats` does not resolve
in the loaded Turnip), and summarizing `frames.trace` needs a hook change, which
`/private/var/vm` being read-only blocks (`MONDIAN_GPU.md`, the `glblob=1` note:
every boot wrote `-> 30`). A hook iteration therefore starts with a root the
kernel can write, not with a push.

**The compositor commits ~77-83 a second, and that is the 120 ceiling (measured
2026-12-07).** The `FA` bins put the compositor's commit interval at 12.9 ms
weighted (8.4 ms for 1208 frames, 13.5 for 1601, 18.1 for 447, from the
`ring-freeze3` boot) and 12.0 ms in the next one, against the panel's 60
presents: the panel is not what caps it there, the compositor's own frame is.
That frame is the fourteen passes' GPU work - the lock screen reads `rp1 dr3
kpx4500 ctc=4438us` and Settings one pass at 4.5 Mpix for 113-118 fps, while
every extra pass costs ~0.35 ms of a 12-13 ms frame. The panel adds a present
that only fits one tick in two when the SoC is capped: at level 1 it read `copy
6297-6540 us` plus `gpuwait 4581-6216`, ~11 ms; at level 0 (50 C, `ring-mapmax`)
`copy 3.5-4` plus `2.5-3.1` and the presents were still 58-63, because the
compositor there was the 16 ms side of the same fork. Every kernel-side knob is
now measured and closed: GMEM against SYSMEM is 17.8 against 17.1 ms (the
plugin's own note), the surfaces' PTE cache attribute changes nothing, the
wallpaper freeze (`sheng-wallpaper-freeze=1`) leaves `rp14` and 60-61 presents
and breaks the status bar and dock materials, and hiding the wallpaper changes
nothing either. 120 therefore needs the compositor to encode one pass instead of
fourteen - which is CoreAnimation's encoding, not the bridge's - or the display
to compose layers in hardware planes; there is no remaining kernel or runtime
knob in this port's stack.

**The stack holds 120 presents a second (measured 2026-12-08).** With the driver's
per-second line switched on (`mondrianfb_fps=1`, which is what the product line has
been missing) and the hook's own probe animation as the load (`mondriananim=1`, a
moving layer on the render server's clock, no touch involved), 200 consecutive lines
read `fps 120 ... present 120 ... tick 0 120 0 0 ... copy avg 1.1 ms max 2.8 ms
gpuwait 0 ... vsync 8333 us intf +115`. Every one of the 120 ticks finds exactly one
record - no empty tick and no doubled tick - so CoreAnimation, the runtime, Turnip and
this port's single-record tick swap hold the panel's period frame for frame. The client's
own bins agree (`tools/frame-period.py` over the same dumps): **23,530 of 23,625 frames at
8.33 ms** with `kpx 4506`, weighted 8.37 ms - 119 a second, and the fastest bin *reaches*
8.33 ms. The display path is therefore not what keeps the UI at 60, and neither triple
buffering nor the direct scan is needed for 120 presents: the floor belongs to the scene,
which in that animation is a third of the home screen's render-target area. The home
screen's own frame (`rp7 dr73 kpx14669`, 9-16 ms) cannot fit 8.33 ms, and that is where
120 for the UI comes from - fewer passes or less area, not another buffer. The same
line at rest reads `fps 0 ... tick 120 0 0 0`, so a static screen and a missing touch
look identical in it: `present` 0 with `intf +120` means the compositor supplied nothing.

**Every render pass of the compositor draws the whole screen (measured 2026-12-08).** With
the runtime counting its own render-pass extents - `tools/m2v/metal2vulkan-pass-extent.patch`,
one line per extent every 512 Vulkan render passes, written to `/dev/console` because a
CoreAnimation bundle never sets the bridge's stderr relay - the first batch of 512 passes on
the home screen reads `1440x3200 n478`, `602x435 n29`, `1356x318 n2`, `776x24 n2`,
`128x64 n1`. Nine of every ten passes cover the whole 4.6 Mpix panel; there is no small
canvas with a few layer passes around it. The same dump's per-command-buffer rows read
`rp14 dr97 kpx19547`, so the plugin's `kpx` and this counter do not measure the same thing
(19.5 Mpix over fourteen passes is 1.4 Mpix a pass, not 4.6), and which of the two is the
Vulkan render area is open. What the counter settles is the shape: cutting the area means
cutting the **number of full-screen passes**, which is CoreAnimation's encoding, not a layer
that can be hidden.

**The render area repeats from pass to pass, so fusion's geometry condition holds (measured
2026-12-08).** The same extent counter now also counts a pass whose render area equals the
one before it, and on the home screen the first batch reads
`MONDRIAN PASS batch 512 at 512 same 447 encoders 1158`: **447 of the 511 consecutive
pairs cover exactly the same 1440x3200 area**. That is the condition a parked
`vkCmdBeginRendering` needs, so on this path - and in this runtime - CoreAnimation's
canvas passes can share a render pass. The earlier "fusion is inapplicable" verdict came
from the newer stack, whose own accounting reported a `reach` mismatch for 7524 of 8668
pairs; on the product runtime the areas agree, and the field to distrust is that
accounting, not the idea. The other conditions (the same attachment identity and
`LOAD`/`STORE` on both) were already the ones the newer stack's counters cleared.

**CoreAnimation opens more encoders than the runtime begins passes (measured 2026-12-08).**
The same counter also counts `render_command_encoder` calls, and the first batch reads
`MONDRIAN PASS batch 512 at 512 encoders 1151`: 1151 encoders produced 512 render-pass
instances, so most of CoreAnimation's encoders never begin a Vulkan pass (state-only
encoders, or draws the runtime serves without one). The fourteen passes a command buffer
are therefore CoreAnimation's own non-empty encoders and not a runtime split, and cutting
the count means CoreAnimation encoding fewer of them - which is what pass fusion was for.
That refusal was recorded as a geometry mismatch in the newer stack, but this counter puts
477 of 512 passes on the same 1440x3200 extent, so the field to re-read is `reach`: the
passes cover the same attachment without covering the same viewport. (The line carries no
pid, so a batch is one process's but not a named one.)

**`present` equals `fps` in every line: the display path loses nothing (measured 2026-12-08).**
Across 95 lines from two boots and both kernels, the driver's own line reads `fps N ... present M`
with M = N or N+-1: `107/105`, `48/46`, `33/33`, `28/29`, `23/24`, `10/10`, `12/12`, and the tick
histogram accounts for it - `fps 107 ... tick 17 99 4 0` is 99 ticks with one record, 4 with two and
17 empty. So the panel shows what the compositor produces: with `fps 12` and `copy 6896 gpuwait 5851`
it still presents 12. The "present 33-63 against 63-81 produced" figure was two different scenes
compared as if they were one line, and the tick does not drop a record it has. The display path is
not the cap; the compositor's per-frame cost is - fourteen full-screen clears and renders that
cannot merge.

**No pair is covered, so a merge cannot be justified (measured 2026-12-08).** The batch line now
carries every pass's reach and the containment count:
`reach 3/474/35 covered 0 chainable 211 mergeable 0`. 474 of 512 passes reach only the tiles their
own primitives touch (`Draws`), 35 reach every texel (`Every`) and 3 reach nothing, and **not one of
the 211 chainable pairs has its second pass covering the first's reach**. Skipping the clear is
therefore safe only where the second pass's draw geometry contains the first's, which the runtime
records as a boolean and not as rects; proving it needs a new per-draw geometry instrument and a much
larger change than the merge itself. That closes fusion on this port: the lever for the compositor's
frame is CoreAnimation encoding fewer passes, not the runtime merging them.

**CoreAnimation binds no texture through `set*Texture`, so the sample trace is empty by construction
(measured 2026-12-09).** Moving the binding event into the funnel every caller passes
(`DrawState::set_texture`, which the public `set_fragment_texture` and `set_vertex_texture` reach
through their one call site) changed nothing: **zero `sample:` events and zero `feedback` lines** in
a full boot with the marker armed, while the same dump carries the passes' `write:` events and the
copies. A pass that draws 39 draws without one binding is not binding per draw: this runtime gives
the pipeline its textures through **set 1, the heap arrays** (`AGENTS.md`, "link numbers set 0
densely in `ResourceSlot` order; set 1 holds the heap arrays"), so CoreAnimation's textures arrive
through heaps and argument buffers, not through `setTexture:atIndex:`. The question "does the
backdrop sample what it writes" therefore cannot be answered on this path at all, and the next probe
has to sit on the heap binding (`use_resource`/`use_heap`, the argument-buffer writer).

**The feedback probe printed nothing, and no binding is ever recorded (measured 2026-12-09).** Two
deployments with the pass-end probe armed produced **zero** `feedback` lines and, in every log the
copy lines carry, **zero `sample:` events** - only `write:` and `copy:`. So either no pass samples an
image it also writes, or the hook that records a binding is not on the path CoreAnimation binds
through; the trace cannot tell the two apart yet. The funnel every caller passes is
`DrawState::set_texture`, which the public `set_fragment_texture` calls, so the event belongs there
rather than in the outer function.

**Correction: the panel copy lives in the XNU tree, and the file edited was a stale copy (measured
2026-12-09).** `out/mondrian-fb-live.cpp` is not compiled by anything in this repository (no script
names it, and `git grep` finds it only under the ignored `out/`). The framebuffer that prints the
`MONDRIAN FB:` lines is `iokit/Kernel/arm/MondrianFramebuffer.cpp` in the XNU tree, created by
`xnu/patches-mondrian/0085-mondrian-display-iomobileframebuffer.patch` and changed by about twenty
patches of the series. The 64-byte copy loop written into that stale file therefore never reached an
image: the `copy avg 5185-5393 us` rows against `7170` were run-to-run spread of the same `memcpy`,
not a gain. Any change to the panel copy is a new numbered patch in the series, applied with
`tools/apply-series.py`, built by the kernel CI and downloaded with `gh run download` before it can be
measured.

**A 64-byte copy loop in the real file is null too (measured 2026-12-10).** `0577` replaced the row
`memcpy` in `iokit/Kernel/arm/MondrianFramebuffer.cpp` itself with 64-byte `__builtin_memcpy` steps,
was built and booted (the banner matched the build), and the copy reads 961-1152 us on the rows where
the fence is already retired, against 1094-1928 us that `mondrianfb_gpuwait=0` read before it
(2026-12-07): inside the spread. Reverted; the panel copy is not where 120 Hz is lost.

**Correction (measured 2026-12-09, later window): `mfs=4` does not take - the copy stays.** In a clean
launch window on the `mfs=4` boot the framebuffer reads `fps 11 copy avg 9033 us gpuwait 8050` and
`fps 13 copy avg 5392 us`: the copy is still 5-9 ms of a launch frame and the launch runs at 11-13 fps
against the copy path's 24. The `copy avg 1062-2334 us` rows that looked like a win were frames with
few or no canvas copies (overlays), and the `mode copy` in every row was the tell: SRC0 never took
over. Direct scanout remains unimplemented in practice - `scan 4` only reads the argument.

**`copy avg` is the whole swap, not the memcpy: the panel's copy is about 1 ms (measured 2026-12-10).**
`fCopyTicks += elapsed` and `elapsed` starts where the record is read, before the fence wait and the
cache clean, so a row's `copy avg` carries both: the launch reads `copy 5170 gpuwait 4143` and
`copy 1133 gpuwait 0` in the same window, which is the same ~1 ms of copying with and without the
drain in front of it. So the earlier "7.17 ms copying the panel (18.4 MB, 2.6 GB/s)" read the wait as
a memcpy: 18.4 MB at ~1 ms is 15-19 GB/s, and the launch's display cost is the GPU's write drain, not
the copy. `mondrianfb_gpuwait=0` isolates the copy the same way. With `mfs=2` the framebuffer reports
`scan 2`, keeps `mode copy` and still copies, so direct scanout needs more than the argument - the
SRC0 path through the SMMU's 32-bit IOVA window has to be proven on its own before it can be measured.

**The area sets the floor; it does not decide the frame (measured 2026-12-10).** A 60-second window of
home-page swipes (913 frames, `tools/frame-period.py pwB --since pwA`) reads **18.66 ms weighted, 54 a
second**, in three bins: 73% at 19.65 ms (`kpx 17211`), 23% at 15.72 ms (`kpx 15001`) and 3% at 9.30 ms
(`kpx 16016`). The last two are the same area at a third of the time, so the area alone does not predict
a frame: the row's `pg` (the passes' GPU time, summed over the encoders that overlap) reads 20.5, 28.4
and 34.2 ms against intervals of 9.3, 15.7 and 19.6, and what separates the bins is how much of that
work overlaps, not how many pixels it covers. The extent table says what the area is
(`tools/pass-area.py`): of 512 passes, **93% draw the whole `1440x3200` panel** (4608 kpx each), so a
16-17k `kpx` frame is **3.6 full-panel passes**. And the product does not copy the canvas:
`telemetry L` moves about 5 MB a second during those swipes (`cp` in the dozens), where one 18.4 MB copy
a frame would be 900 MB/s - the round trip belongs to the in-place experiment (`Form::Copied`), not to
the shipped path, so the area is shaded passes and 3.6 of them cannot fit 8.33 ms at any slope measured
here.

The earlier fit stands as a bound: the `K` rows of the launch put three scenes side by side - settled
home `rp1 dr3 kpx4500` at 8.13 ms, Settings scroll `rp4 dr37 kpx9602` at 17.40 ms, app launch `rp22
dr215 kpx34825` at 42.08 ms - which fits 1.8 ms per 1000 kpx, and the December bins fitted 0.6 ms a
megapixel plus a 4.7 ms fixed part. One canvas is 4.6 Mpix, so **one full-screen canvas is about 3 ms**
at the second slope and a whole 120 Hz period at the first, which is why the probe animation (kpx 4506)
is the only scene that ever reached 120.

**The pass table comes from the tree's bundle, not from the dylib (measured 2026-12-10).** A boot whose
root held the older deploy answered `telemetry FA/MEM/L` rows for every second and **no `MONDRIAN
PASS` row at all**; after `tools/wsl/cycle-userspace.sh` pushed `out/gpu/MondrianMetal.bundle/
MondrianMetal` the same scene printed the batches the numbers above read. An empty table therefore
means the deployed runtime, not a frame with no passes: check for the marker itself before concluding
anything from its absence, the same way `device: Turnip` gates every other reading.

**The App Library corruption came with the runtime build, not with the kernel (measured 2026-12-10).**
The band of black and white blocks across the top and the streaks over the lower half (`out/pw-shot.png`,
`out/top1.png`, `out/top3.png`) appear with the bundle built on **2026-12-09 18:12** and not with the
one from the 8th (`out/product-backup5`): same kernel, same swipes, clean App Library and a normal
status bar (`out/b5-applib-a.png`, `out/b5-applib-b.png`). The rate is the same on both - **18.66 ms
weighted (54 a second) with the corrupt build against 18.71 ms (53)** with the clean one, 1041 frames
over a 60 s window - so the corruption buys nothing and the product keeps the 8th's bundle. The build
that corrupts is the one the in-place work went into, and its damage is the shape that experiment
produced ("the App Library's lower half is noise"); until that path is fixed the tree's own build must
not be deployed. `0577` (the layer-shape log) stays in the series as the instrument that names the
layer if the corrupt bundle comes back.

**An app launch is the most expensive frame in the system: 42.08 ms, kpx 30k (measured 2026-12-09).**
Driven by a tap on Settings, with the window taken from two dumps (`tools/frame-period.py fp1
--since fp0`): 28 compositor frames - one at 12.64 ms (`kpx 34759`), **14 at 29.32 ms** (`kpx 30770`),
13 at 58.08 ms (`kpx 19270`) - weighted **42.08 ms, 24 frames a second**, against the 17.40 ms of a
Settings scroll and the 14-18 ms the page swipes were believed to cost. `kpx` near 31k is about 6.7
canvas areas per frame: the launch zoom composites the outgoing home screen, the app's snapshot, the
wallpaper and the dock every frame. The phone's `device: Turnip` line was not in the window dump (the
ring had wrapped by then); `out/fp-launch.png` shows Settings open, and the FA rows are the
runtime's own counters. That is the frame to attack: six to seven full-screen passes, not two.

**The app switcher is not reachable with the ring's synthetic swipes (measured 2026-12-09).** Four
gestures from the panel's bottom edge - `720,3100 -> 720,1200` at 800 ms, `-> 720,1000` at 1500 ms,
and two diagonals to `900,1500` and `300,1500` - each leave the **home screen** (`out/g1.png` ..
`out/g4.png`), so the phone resolves the injected flick as "go home" and never holds the switcher.
The card cache's A/B therefore has no drive: the switcher has to be opened by hand (swipe up and
hold) with the dump taken while it is on screen, or the hook needs a switch that opens it itself.
Until one of those exists, the switcher's 12-25 fps cannot be measured or improved from the ring.

**The card cache is in, and the A/B could not be judged because the switcher never opened (measured
2026-12-09).** The layer bridge's single filled card is now eight slots keyed by `(source, width,
height)`, capped at 24 MiB, with the marker read per call so both arms fit in one boot
(`/private/var/vm/mondrian-card-cache-off` brings the single slot back). The image built and the
phone booted it (Dec 8 kernel, 4 device lines), but the synthetic up-swipe from the panel's bottom
edge leaves the home screen (`out/cardA.png`, `out/cardB.png` are both the home screen), so neither
dump carries a switcher frame and the two arms' card lines are identical (54 each, and none of them
the `filled WxH` message). The cache is harmless and stays; the measurement needs a gesture that
actually opens the switcher, verified by a screenshot before the dump.

**`TU_DEBUG=gmem` at the compositor's device open does not boot (measured 2026-12-09).** The
TU_DEBUG lever is not read by either frontend (grep finds no `tu-debug` in them), so the boot
argument would have been a silent no-op; it was injected with `setenv("TU_DEBUG", "gmem")` in the CA
bundle's device-open patch, armed by `/private/var/vm/mondrian-tudebug`. The boot after it never
answered on the ring, and it took two fastboot recoveries (`out/product-image/shim-boot.img`,
8781824 B) to bring the phone back; the second reboot, with the marker already deleted and the
product bundle pushed, also failed to come up. What that means for the plan: the tile-memory lever
cannot be A/B'd from the compositor's process, and a bundle that changes the device open needs a
recovery path planned before the reboot, not after. The lever itself is untested.

**In place corrupts a second canvas: the App Library's lower half is noise (measured 2026-12-09).**
With the presented-surface declaration working (the framebuffer publishes `MondrianPanelSurface`,
the frontend marks that surface's texture, the runtime keeps the copy for it) and Turnip's linear
relaxation in, the panel's surfaces come back `copied(Surface)` while another canvas is `plain`/in
place - and the screen is worse than before: the dock icons had speckled, and the App Library shows
its lower half as noise over a clean upper half (`out/panel-screen.png`). The declaration is right -
the panel's surfaces are the ones the framebuffer names, and they keep their copy - so what corrupts
is the **in-place form itself** on the other canvases, the same texel permutation the 2026-12-08 note
described. Until that is fixed at the source, the copy stays for every canvas and the in-place lever
is closed: it is not a missing declaration, it is a correctness defect in the in-place path.

**`isDrawable` is false on every canvas, so no Metal property names the panel (measured
2026-12-09).** The texture line now prints both flags (`... img 0x.. fb1 dr0`), and a full boot reads
`fb1 dr0` on all three surface canvases, `fb0 dr0` on the runtime's own images - **not one texture
is a drawable**. CoreAnimation does not mark the canvas it presents as `isDrawable`, so neither that
flag nor `framebufferOnly` (set on every canvas) nor geometry, usage or pitch separates the panel
from the other canvases. The display's own side is the only one that knows, which is what Reims
patched for itself ("tells metal2vulkan which texture the display presents", macbox's Reims patch
0009). A hybrid therefore starts with a **display-side declaration** - the framebuffer or the hook
publishing the surface it scans out, and the frontend handing that to the runtime - not with another
look at the descriptor.

**Every CoreAnimation canvas is framebufferOnly, so that flag does not name the panel (measured
2026-12-09).** The frontend's `framebufferOnly` is already in the C ABI and in the bridge, and the
runtime's descriptor lacked it; with the field plumbed through (`NmbTextureDescriptor` ->
`NativeMetalTexture::runtime` -> `texture::TextureDescriptor`) and `check_over` keeping the copy form
for framebuffer-only textures, **all four** `1440x3200` canvases come back `copied(Surface)` - so CA
marks its whole set of canvases framebufferOnly, not just the drawable's, and the flag cannot
separate the panel. Geometry cannot either (all four are the same size), nor usage, nor pitch. The
only side that knows which surface the display reads is the display's, which is why Reims carries a
patch for exactly this ("tells metal2vulkan which texture the display presents", macbox's Reims
0009): the hybrid needs that declaration from the frontend, not another property of the texture.

**The geometry probe for the panel catches every canvas, so the hybrid was not tested (measured
2026-12-09).** Forcing the copy form on `1440x3200` under a marker put **all three** canvases back on
`copied(Surface)` - the panel and the two others share the geometry - so the run measured "all
copied", not the hybrid, and its rate (`42 panel changes in 8.27 s`, a still screen) is not
comparable. The panel has to be named by something structural the runtime can see; the frontend's
descriptor carries `framebufferOnly` (`textureFlag(d,"framebufferOnly")`), and the runtime's
`TextureDescriptor` does not, which is the field to plumb through before the hybrid can be measured.

**The display already cleans the surface before reading it, so the missing flush is not the gap
(read 2026-12-09).** `out/mondrian-fb-live.cpp` has `mondrian_fb_clean(s)` (`mondrian_gpu_uc_flush`
over each physical segment, `clean avg` in the frame line) and calls it before the copy
(`mondrian_fb_coherent = 1` by default, at the swap and in the probe), with the comment that
CoreAnimation's own mapping of the same pages is cacheable and DRAM is not what a plain read sees
until it runs. So the plan's "add a flush" step is already in the shim, and the in-place screen's
speckle has a different cause: the copy was also the **double buffer** - with the surface in place,
the renderer writes the next frame into the pages the framebuffer is reading - or the GPU's in-place
writes fall outside what the flush orders. The experiment to tell them apart is ordering: the same
patch with the framebuffer's wait pinned on (`mondrianfb_gpuwait=1`, its default), then the hybrid of
a panel-only copy with the other canvases in place.

**In-place works, and without a flush it speckles the whole screen (measured 2026-12-09).** Turnip
answers `requiresDedicatedAllocation` for **every** external image (`tu_image.cc`:
`image->vk.external_handle_types != 0`), and an image over an imported host pointer is created for
one, so the in-place form was refused for a reason that is one condition wide. With that condition
relaxed for linear and explicit-modifier images (tracked as `tools/mesa/turnip-linear-dedicated.
patch`), the canvases come back as `tex 1440x3200 ... in-place pitch 5888` - three of the four; the
packed `5760` one stays `copied(Pitch)` because the driver lays it at 5888. The copies go. And the
screen gets **worse**: the dock icons, which the copy form left clean, turn speckled along with the
Search pill's text and dots across the wallpaper. So the copy was also doing the display's coherence
work: with the surface written by the GPU in place, the display path reads the pages without a clean
in between. In place plus a surface flush (or a copy out only for the panel) is the next shape to
measure; the patch is kept for that, not applied.

**The canvas is copied because the driver wants a dedicated allocation, and the numbers say so
(measured 2026-12-09).** With the refusal probed, the panel surface reads `unfit ImageMemory
1440x3200 fmt 44 bpr 5888 pitch 5888 off 0 layout 18841600 req 18841600 align 64 ded 1 type_ok 1 at 0
block 18841600 reach 18841600` - the image's layout size and the driver's requirement are the same
18841600 bytes, the block is the same size, the alignment is 64 and the memory type matches. The one
thing that fails is `ded 1`: Turnip **requires a dedicated allocation** for that linear render-target
image, and the runtime refuses to bind the caller's imported block to it. The second canvas (`bpr
5760`) is refused for the other reason (`Pitch`: the driver lays it out at 5888), and `chronod`'s
`510x510` for `RenderReach`. So the copy the whole display path pays is one driver requirement away
from gone, and the way around it is a **dedicated import of the same surface** (a `VkDeviceMemory`
imported from the surface's handle with `VkMemoryDedicatedAllocateInfo` naming the image, which
matches size and alignment exactly), not a different format or pitch.

**The canvas is written before it is copied out, so the schedule is right (measured 2026-12-09).** With
the pass's colour 0 recorded as a `write:` event in the same log, the canvas reads `copy cb
0x148ab0000 seq 6 img 0x14504e400 back 1 1440x3200 ... | write:0x14504e400@2 write:0x14504e400@5
copy:0x14504e400@6` - the pass writes the canvas at sequence 2 and 5, and the copy out follows at 6 -
and the copy back in comes at 19, with no write of that image in between. So the round trip is
**writes, then out, then in**, in that order: the schedule is right and the ordering hypothesis is
refuted as well. The corruption is in the content - what the backdrop passes draw or sample - not in
when the copies run.

**Nothing copied in is a material a pass wrote; the whole canvas round-trips in one segment
(measured 2026-12-09).** Matching the two traces image by image (`tools/match-copies.py`), the
sixteen images the copy segments carry in are **fourteen read-only textures** - masks and gradients
at `23x23`, `121x43`, `170x62`, `230x186`, `256x1`, `510x510`, `635x79`, `704x387`, none with
`ShaderWrite` - and **two render targets**, the `1440x3200` canvases at pitches 5888 and 5760. So no
material image is copied in before the pass that wrote it: the materials are never written by a pass
at all. What the traces do show is the canvas's **whole round trip inside one upload buffer**: `copy
cb 0x10b890000 seq 4 img 0x10383ea00 back 1440x3200` then `copies cb 0x10b890000 seq 13 back 0 in 1
in:0x10383ea00`, with six to eight material images between the two - image to surface and back in
the same segment, around the passes of the frame. `tools/list-targets.py` names the four
`1440x3200` BGRA8 targets: one `plain` (the runtime's own image) and three `copied(ImageMemory)`.

**The canvas copy-out is recorded in an upload command buffer, before the pass buffers (measured
2026-12-09).** The copy segment names itself now: `copies cb 0x10ed24000 seq 215 back 0 in 7
in:0x10506fc00 in:0x10383ea00 …`, and every one of the forty-three lines carries **back 0** with six
to eight `in` images - the masks, gradients and material inputs. The canvas copy **out** appears on
the copy line of a different buffer (`copy cb 0x10b890000 … back 1 1440x3200`), and that buffer is
one of the uploads' (`order_fills` puts the uploads first), while every pass submission carries one
command buffer with two or three bindings and no copy of its own. So the copies are recorded into
upload buffers that run **before** the frame's passes, which is double buffering, not a wrong
order - the ordering hypothesis weakens with this too. What is left to measure is the **content**:
whether an `in` copy of one of those six to eight material images lands after the pass that wrote
it, which the traces can now answer image by image.

**A pass submission carries one command buffer with bindings and no copies; the copies are
submitted apart (measured 2026-12-09).** The submission trace reads `submit seq 4 cbs
0x157029610(c0s2)`, `seq 11 cbs 0x15689c010(c0s2)`, `seq 19 cbs 0x1598a3610(c0s3)`, `seq 27 cbs
0x15604e210(c0s3)`, `seq 47 ... (c0s3)`, `seq 79 ... (c0s3)`: each submission carries **one** command
buffer with two or three texture bindings and **zero copies**, and one line carries an empty list
(`submit seq 0 cbs`), which is a submission whose command buffer is not in the pass list at all. The
canvas copy's buffers (`0x15bb6c000`, `0x155f2c000`, `0x15aca0000`) never appear in a pass
submission, so the copies travel in a submission of their own. The order that can go wrong is
therefore between **two distinct submissions**, and the copy path has to name its own segment before
that order can be checked - which is the next line to print, in the same place, with the identity of
the copy command buffer.

**Copies are recorded in command buffers of their own, so "same buffer" was the wrong question
(measured 2026-12-09).** With the per-buffer event log carried on every copy line, twenty-six copies
came back with their buffer's log: `copy cb 0x127f2c000 seq 5 img 0x128057a00 back 1 1440x3200 ...
| copy:0x128057a00@5`, then the same buffer at `seq 163`, `seq 835` and `seq 896` with logs holding
**only copies** - while the global sequence jumps from 5 to 163 between two of them, so 158 texture
bindings were recorded in between, in other buffers. Every copy of a submission lands in one of a
few buffers of its own (`0x127f2c000`, `0x12cf80000`, `0x12cba0000`), and the passes that sample
those images are in different ones. The order that can go wrong is therefore **the submission order
between the copy segment and the pass segment**, not the recording order inside one command buffer -
the initial form of the question was structurally impossible.

**Copies carry a command buffer and an order now; the sample trace needs a per-buffer summary
(measured 2026-12-09).** The copy line reads `copy cb 0x10b890000 seq 0 img 0x1060fea00 back 1
1440x3200 at 0,0,0 row 1472 into 0 bytes 18432000`, and twenty-one distinct copies arrived with
their buffers and sequence numbers: the canvas four times out of four different buffers
(`0x10b890000`, `0x103b60000` twice, `0x116ba4000`), `510x510` and `1356x318` out, and the small
sampled targets in. The sample line (`sample cb 0x.. seq N img 0x.. index I`) exists and compiles,
and its events are visible **only as gaps in the sequence** - 3, 11, 14, 19, 20 and 22 are missing
from the copy list - because the console relay drops the rest: six samples printed and were lost.
So the order question cannot be answered by one line per binding either; it needs **one summary
line per command buffer at commit**, carrying that buffer's copies and samples in sequence, which
is about one line a frame and survives the relay.

**Every copy is a whole level, with the surface's own row length (measured 2026-12-09).** Fifteen
distinct copies on the next stack, from `over.rs`: the panel canvas goes **out** (image to buffer)
four times, `1440x3200 ... row 1472` - the surface's 5888 bytes per row - and once `row 1440` for a
packed buffer; the dock-sized `1356x318` goes out with `row 1360` (5440 bytes); and the small
sampled-and-written textures (`635x79`, `230x186`, `23x23`, `170x62`, `181x62`, the `256x1`
gradients) go **in** with their own padded rows. No canvas copy goes *in*: the runtime keeps the
image authoritative and pushes it to the surface's bytes, which is the product's shadow shape too.
So the region is not the difference either - the extents and row lengths match the surfaces' real
pitches, which the surface print measured independently - and what is left is the **order**: whether
a copy back lands before the composite that samples that surface. The next line to print is that
order: the command buffer a copy lands in, beside the command buffers that sample the same image.

**Both stacks copy the panel canvas, and only the next stack speckles (measured 2026-12-09).** The same
line on the same screen, from each stack's runtime at texture creation:

| texture | product (624bab3) | next (87a869f) |
|---|---|---|
| `1440x3200` BGRA8 `ShaderRead\|RenderTarget` | **shadow** (copied) | **copied(ImageMemory)** |
| `594x594` SpringBoard layers | image (its own) | plain (its own) |
| `510x510` chronod | shadow | copied(ImageMemory) |
| `192x192` | **alias** (in place) | none in 78 textures |

Their captures are the same home screen: the product's is clean, the next stack's has the speckled
dock background, Search pill and widget card. So the canvas round-trips through a copy in **both**
stacks and the product stays clean, which rules the copy's existence and the pitch out together: the
defect is inside the next stack's copy - its extent, or its order against the pass that reads it.
The product copies by shadow only what a pass's instances drew and only after they wrote it
(`texture/attached_reads.rs`), while the next stack's `over` copy takes the whole level per
submission, which is where the two behaviours part. One numbering difference to keep in mind: the
product prints Metal's format (80 = `BGRA8Unorm`), the next stack Vulkan's (44 = `B8G8R8A8_UNORM`),
the same format.

**The canvas and every sampled-and-written texture take the copy form, and the noise is in the
backdrops (measured 2026-12-09).** A per-texture print at creation (`tools/m2v-next/
metal2vulkan-texture-log.patch`) shows what the next stack binds: the panel surface
`1440x3200 fmt 44 (BGRA8) ShaderRead|RenderTarget **copied(ImageMemory)** pitch 5888 img 0x10583a800`,
a second `1440x3200 ... copied(ImageMemory) pitch 5760`, `chronod`'s `510x510 ... copied(ImageMemory)
pitch 2048`, SpringBoard's `594x594` layers `plain` (the runtime's own image), a `635x79 fmt 9`
mask and the `256x1` gradients `copied(ImageMemory)`, and exactly one `copied(Pitch)`: the `230x186
fmt 16` at pitch 480. So the linear-image path is refused for memory reasons - not for pitch - on
everything a render target and a sampler share, and the display's own surface is among them: the
canvas round-trips through a copy of the whole screen every time it is used.

Where the corruption lands is narrower than "the dock": on the same capture the **app icons are
clean** (Phone, Safari, Messages, Photos, App Store, Settings) while the **backdrops are speckled** -
the dock's background, the Search pill's background, the Photos widget's card - and two isolated
specks sit in the wallpaper. Settings, a plain full-screen app, renders clean. Those backdrops are
the layers CoreAnimation draws through its blur/material passes, the ones the pass log shows as the
`O362x802 → O186x406` scale chain, i.e. a downsampled read of the canvas. So the suspect is the
sampled copy of a target that the same submission also writes, not the pitch of a surface.

**The pitch the runtime is handed is the surface's own (measured 2026-12-09).** The next stack's
bridge now prints every surface texture at the caller both the plane and the single-plane paths pass:
`surf id 2 1440x3200 fmt 0x42475241 ('BGRA') planes 0 | plane 0 offset 0 row 5888 | tex 1440x3200
fmt 80 usage 5 storage 0 | bpr 5888`, `id 77 510x510 ... row 2048 | bpr 2048` and `id 44 230x186
fmt 0x4c413038 ('LA08') ... row 480 | bpr 480`. The row and offset handed to the runtime **are** the
surface's own bytes per row and base offset in all three, so the copy cannot inherit a wrong pitch
there and the synthesized 64-byte rounding has nothing to correct. Two instrument lessons came with
it: a texture window prints nothing because a boot makes only a handful of surfaces (three), and
arming after the boot prints nothing because they are all made before it - the line has to be per
texture with the marker written before the reboot.

**The copy form does not clean the dock (measured 2026-12-08).** The test both of them pointed at -
a host-page texture whose Vulkan usage has `COLOR_ATTACHMENT|SAMPLED` returns
`Err(OverCause::ImageMemory)` in `texture.rs`'s `check_over`, so the surface takes `Form::Copied`
instead of being bound in place - was built and captured: the dock, the Search pill and the dock
icons are speckled exactly as before. So the two-image story alone is not the cause. The copy form
builds its `vkCmdCopyBufferToImage` from the caller's `bytes_per_row`, and the bridge *synthesizes* a
64-byte-rounded pitch for a `b3a8` surface that reports no plane rows
(`NativeBridgeMetalFrontend.mm:1794-1796`), so the copy can inherit the same wrong pitch the in-place
form had. The next line to print is the one both readings converge on: the surface's real plane pitch,
the `bytes_per_row` the region is built with, and the sampled and written `VkImage` handles, in the
same diagnostic.

**CoreAnimation names its own encoders (measured 2026-12-09).** A per-pass line armed by
`/private/var/vm/mondrian-passlog` prints each render pass with the label CoreAnimation gave its
encoder: `metal2vulkan: pass N draws M size WxH f F lL sS label ...` reads
`com.apple.coreanimation.assembly-encoder` for the canvas composite and
`com.apple.coreanimation.offscreen-encoder` for a layer's own pass, which is the split the counters
could only guess at, and the framebuffer's own composite carries `com.MONDRIAN FB`. The shape comes
from the render pass descriptor (`renderTargetWidth/Height`, colour 0's format and its load and store
actions), taken when the encoder is created because the label is only set by the time it ends.

**`fps 0` at rest is not a stall (measured 2026-12-09).** The framebuffer line reads `fps 0 ...
tick 120 0 0 0 ... vsync 8329` on an idle home screen: the display link ticks at 120 Hz and nothing
is presented, because a static screen composites no frames. A rate measurement therefore has to
drive the UI first (the page swipes of the `FA` rows did), and a `fps 0` line in a dump is only
evidence of idleness - claiming a stall from it, or a present from it, would be wrong either way.

**A page transition is two full-canvas assembly passes plus a quarter-size scale chain (measured
2026-12-09).** Five 200 ms windows during one-second drags read `A17 O47`, `A13 O51`, `A16 O48`,
`A14 O50` and `A12 O52` for 64 passes each, against `A49 O15` on the idle home screen. At about six
passes a frame that is one canvas pass at rest and **two `A1440x3200 l1 s1` assembly passes a frame
during the transition**, the second drawing into the same loaded canvas, beside eight offscreens: the
dock (`O1358x320`), the page's snapshot chain (`O362x802 l1` then `O186x406 l2` and `O203x423 l2` -
quarter size, a quarter of the pixels of the page) and a run of text-sized captures (`O32x56`,
`O22x25`, `O24x27`). So the three canvas-sized passes the `K` rows counted are two assembly passes
and one offscreen (`O1443x3203 l2` in the launch window), and the cheap part is the offscreens: the
lever is the count of assembly passes, not the captures.

**An app launch is about five passes a frame and the canvas loads, it does not clear (measured
2026-12-09).** With the windowed line, three consecutive windows of 64 passes while Settings opened
read `A49 O15`, `A10 O54` and `A11 O53` - about five passes per frame at 60 Hz, the canvas
(`A1440x3200 l1 s1`) once or twice a frame with load action **Load**, and the rest offscreens
(`O1358x320 l2 s1`, `A816x224 l2 s1`, `O335x124`, `O62x36` and smaller). The launch's zoom shows as
`O722x1602 l1 s1` (the half-size snapshot) followed by `O1443x3203 l2 s1`, one pixel row and column
wider than the panel. So the canvas composite is already incremental - it loads the previous frame
and draws its three to thirty-nine draws into it - and the `Clear` in the pass counters belongs to
the layer offscreens and the kernel passes, not to the canvas. A frame's cost is therefore its draws
and its offscreen captures, not a full-screen clear plus composite.

**The console relay drops a process's stderr in bursts (measured 2026-12-09).** One line per pass
does not work: two separate captures of an app launch, on two boots, each delivered **three** of the
ten or more passes a frame encodes (the ring read `pass 9`, `pass 10`, `pass 23` and nothing between),
and a three-second drag delivered two. The passes are not lost by the budget in the diagnostic - it
counts 800 - but by the relay between the process's stderr and the ring, which paces what it takes
from one process. So a pass diagnostic has to aggregate: record every pass in memory and print one
line every 200 ms carrying the window's histogram and its last entries, which is five lines a second
and survives the relay.

**A transition is three canvas passes; the settled frame fits the period (measured 2026-12-08).** From the
same 805 command buffers, commit-to-completion by shape: `rp1` (565 frames) **6.20 ms** at `kpx 4500`
(one canvas), `rp4` (192) **14.28 ms** at `kpx 9560`, `rp10` (36) **17.80 ms** at `kpx 14201` and `rp12`
(12) 17.85 ms at 14110. The settled home screen composites in one full-screen pass at 6.2 ms - inside
the 8.33 ms period - while a page transition is **three canvas passes** (13.8 of its 14.2 Mpix; the
seven to nine small captures add area but little time) and costs 14-18 ms. The transitions are what
the 14-20 ms bins are made of, so the lever there is the number of canvas passes a transition needs,
not the material captures. And the surfaces' pitches are padded everywhere (`1440x3200` at `bpr 5888`
against `w*4` 5760, small ones to 128-byte steps), which is normal, so the dock noise is not a plain
unpadded-pitch case: the pitch has to be printed at the runtime's copy, not inferred from the surfaces.

**The settled home screen is one canvas pass; the transitions are ten (measured 2026-12-08).** The `K`
rows now carry each command buffer's encoders split by size (`big` = a colour 0 of at least 3 Mpix,
`small` otherwise). Over 805 rows: **565 read `rp1 big1 small0`** (one full-screen encoder, 39 draws
on the icon page and 3 on the light scenes, `kpx 4500`), 192 read `rp4 big2 small2`, 36 `rp10 big3
small7` and 12 `rp12 big3 small9`. So the compositor draws the settled home screen in **one**
full-screen pass - the same shape as the probe animation that reaches 120 - and the ten-encoder
frames are the page transitions. No frame carries fourteen: that number came from a swipe frame read
as the steady state, and the fourteen-pass model, the fusion work and the `kpx 19547` arithmetic were
all built on it. What costs at rest is the 39 draws of the single pass; what the 14-20 ms bins are
made of is the transition frames.

**The runtime records one render pass per Vulkan command buffer (measured 2026-12-08).** The batch
line now carries the process and how many command buffers it spans: `pid 57 cbs 512` for 512 passes,
i.e. **every pass lands in a command buffer of its own** - this runtime gives each Metal render
encoder its own `VkCommandBuffer`. So the pass count *is* the encoder count, `rp14` is
CoreAnimation's own number for one command buffer, and the earlier "1151 encoders to 512 passes" was
a ratio between two different counters (encoders created against passes begun), not a split made by
the runtime. What still does not reconcile is the area: 14 encoders at `kpx 19547` average 1.4 Mpix
while 478 of the 512 passes in the same histogram are 1440x3200, and the per-encoder dump
(`NATIVE_METAL_DUMP_CB`, already in the frontend) is the instrument that settles it.

**"Fourteen full-screen passes" is not what the counters say (read 2026-12-08).** `rp` and `kpx` are
counted when CoreAnimation *creates* an encoder, and `kpx` is the level-0 colour attachment's area
(`NativeBridgeMetalFrontend.mm:3040-3047`), while the pass counter counts lowering-time instances; 14
encoders at `kpx 19547` is 4.3 canvases, so a home-screen frame is about four canvas-sized encoders
plus ten small ones - the donor Pixel 4a reads 7 passes and 2.2 screens per command buffer - and the
`MONDRIAN PASS` histogram carries no pid, so its 478 canvas-sized passes may come from another
process. The experiment that settles whether CoreAnimation or our runtime makes the split is one
counter: the encoders of each command buffer beside its `rp`, printed in the `K` row.

**The clears are the runtime's own note, not CoreAnimation's (measured 2026-12-08).** The `pf6=512`
above is the *planned* load action, and the runtime rewrites it: `clear_reach::dont_care_loads` maps
every `DontCare` load of a stored attachment in a pass that draws to `Clear` (`clear_reach.rs:204-234`),
announced as the precision note `DontCareLoadTiles` (`degradation.rs:774`) because Metal leaves a
`DontCare` attachment's tiles undefined where nothing draws and the port chooses zero. So the
compositor's descriptor says `DontCare` and the fourteen clears are the port's answer to it, which is
why a merged instance would keep the previous pass's texels exactly where Metal promised nothing: the
merge is refused by the note, not by CoreAnimation. The corrected condition for a merge is therefore
narrower and measurable: the second pass's draws must cover every texel the first filled, i.e. the
first pass's reach has to be inside the second's, and until that is counted the guard stays.

**Pass fusion is refused by the port's own clear, not by CoreAnimation (measured 2026-12-08).** With
the command buffer in the key the pairs are real intra-frame ones (`chainable 214`, about thirteen a
frame), and with `fetch_inputs` and `DontCare` allowed the one guard left is the colour attachment's
load action: `pf6=512`, every pass clearing - and that clear is the port's note, not the compositor's
descriptor. A merged instance would skip it and keep the first pass's pixels where Metal promised
nothing, which changes what the port shows rather than what CoreAnimation asked for, so the guard
stays until the second pass is known to draw over everything the first filled. The fourteen passes
remain fourteen clears and full-screen renders of the same surface, and with the display path proven
1:1 the lever is CoreAnimation's encoding. That also retires the newer stack's "fusion rejected on
geometry" reading: the geometry matches (447 of 512 pairs).

**Every compositor pass reads its own destination (measured 2026-12-08).** The refusal counters
in the batch line name the field that keeps the pairs apart, and one code answers for all 512
passes: `pf4=512`, `fetch_inputs` - every pass draws reading its colour attachment as an input
attachment in rasterization order, which is the destination read of the blend. That is also why
the translator's `FieldValue::FetchedColor` path never ran here: on a device with a framebuffer
fetch the runtime lowers `[[color(n)]]` to an input attachment, not to the pushed raw view, so
"CoreAnimation never fetches its attachments" was true of the translator's path and false of the
pass. The guard refused it because an input-attachment read needs the attachment in the
feedback-loop layout; the same `vk::RenderPass` already fixes that on both sides of a pair, and
the continuation records the pass's own self-dependency between the two executions, so `plain`
now allows a feedback pass with that reason written where the guard is.

**The merge's guards refuse every pair on the home screen (measured 2026-12-08).**
`render/pass_chain.rs` holds the three guards - `plain` (single sample, single layer, colours that
load and store, no depth/stencil, no input attachment, no resolve, no memoryless), `nothing_after`
and `nothing_before` (no copy, dispatch, moved attachment, resolve, plane, reload, shadow or
stand-in on either side, because a barrier or a layout transition between the two would land
inside the instance) - and the batch line prints both counts: `same 445 fusable 3 chainable 213
mergeable 0 encoders 1151`. So 213 consecutive pairs name the same rendering and **not one of
them passes the guards**, which means a merge as specified would fire zero times here. The guard
that refuses is not named yet: the next instrument is one counter per conjunct (the field of
`plain`, `nothing_before`, `nothing_after` that said no), printed in the same line. The frame is
the best measured on the home screen so far - `FA0` 8.33 ms for **61%** of frames with the
fastest bin reaching 8.33 ms, weighted 12.92 ms (77 a second) - and that is `0576`'s doing plus
the scene, not this counter.

**With the corrected key a third of the passes chain (measured 2026-12-08).** `FramebufferObject`
now carries the views it was made over with its extent and layers, and every pass hashes
(render pass, attachment views, extent, layers, area): the `MONDRIAN PASS` line reads
`same 404 fusable 8 chainable 168 encoders 1095`, i.e. **168 of 511 consecutive pairs** name
exactly the same rendering - a third of the frame's passes can merge - where the old
framebuffer-handle key found 8. The same dump's gate holds
(`IOAcceleratorES metalca 1 plugin MondrianMetal class HakiosMetalDevice`, 2915
`HakiosMetal[backboardd` lines), so the numbers come from this bundle. The frame itself is
unchanged (FA 8.34 ms for 54% at `kpx 5157`, weighted 19.6 ms over a mixed swipe-and-idle
window): a counter records, it does not merge.

**The queued record's own fence takes the GPU wait out of the tick (measured 2026-12-08).**
`0576` stamps `mondrian_uc_fence` into the display record at `swap()` and the tick tests *that*
value (`mondrian_gpu_retired_at`) instead of the live global, so it no longer waits for work the
compositor submitted after the frame it is about to copy. Booted from RAM with
`mondrianfb_fps=1`: `gpuwait avg` reads **0, 2552 and 3220 us** where the product kernel read
3.4-6.0 ms, `copy avg` falls from 4.8-7.5 ms to 1.1-4.7 ms, and `vsync 8332 us` with
`intf +115..+120` are unchanged. The scenes are not identical - the tap that opens Settings did
not land in that run, so the frames are a mixed idle/home sequence - so this is a first reading,
not a closed A/B: the `FA` bins read 8.34 ms for 56% of frames (`kpx 7996`) with a 42 ms tail
from the idle gaps.

**A runtime merge cannot move `rp`/`kpx`, and `fusable` is 0 by construction (read 2026-12-08).**
`rp` and `kpx` are counted by the bridge when CoreAnimation creates each
`MTLRenderCommandEncoder`, before the runtime sees a pass, so they identify the scene and
cannot be the proof of a merge. The diagnostic's `fusable` compares `vk::Framebuffer`
handles, and `render_target::made_framebuffer` creates a fresh framebuffer for every pass,
so two mergeable passes never match there. The merge key has to be the attachment views,
extent and layers plus the same `vk::RenderPass` (which `KeptRenderPasses` does share, and
which already fixes every load/store action). What can move is what the runtime itself
counts - the render passes it begins per encoder - and a counter of its own.

**The dock noise is a permutation, not garbage (measured 2026-12-08, from the two captures).**
Over the dock region, `out/gap.png` against `out/gap2.png` (minutes apart) has a median patch
SSD of 166 with 248 of 468 patches matching at offset (0,0): deterministic, not per-frame
garbage. Against the correct capture the region's mean is 106.8 against 105.0 (1.7%), its mean
local deviation 30.1 against 8.9 (x3.4), the flat band of the dock reads exactly right
(MAD 5-12 of 255 against 35-50 in the icon band), and a 4x4 block structure survives in the
edges while the blocks themselves are not constant (10.5% constant). A mean preserved, flat
areas exact, geometry exact and reproducible means the corrupted pixels are that region's own
texels rearranged - a layout or pitch mismatch between where they were written and where they
are read - and not memory nothing wrote. The same boot's `PF1C cmd 0 ... loop 0 shad 0` rules
out the attachment-read machinery for these draws. The suspect is a host-page surface that is
both rendered into and sampled (`texture.rs`'s `Form::Copied` host-memory arm), which keeps the
write and the read in two images with different layouts.

**The app switcher is the client, not the passes (measured 2026-12-08).** Its command buffers
are lighter than the home screen's - `rp4-7`, `kpx9.5` against `rp13-14`, `kpx14` - and the
period is spent outside them: `res` 39 ms with `pg` 3.4 ms and `enc` 0.7 ms, `scheduled`
11-12 ms, and the runtime's surface cache at 154 imports for 2.3 GB with 45x the copies of the
home screen (`L cp 358` against 8). The switcher's rate tracks SpringBoard's own `ca
begin/commit` (17-30 a second), so the frame is missing before the compositor. The earlier note
in this file that blamed near-full-screen card targets is wrong and is corrected here.

**The s24-ultra donor's "post-submit scheduling" does not transfer (read 2026-12-08).** Their
`0031` is a one-frame-late flush: the scanout flush ran from CoreAnimation's `didSchedule`
handler, which in their runtime fired *before* the frame's own `vkQueueSubmit`, so each flush
carried the previous frame's pixels. That is a virtio-gpu/KGSL transport and a later runtime
lineage (`WorkState`, `hold`/`stage`) than ours; our pin has none of it, our present is the
kernel's tick over queued records, and our `scheduled` is 0.3-1.4 ms against a `ctc` of
10-30 ms, so the invariant has nothing to buy here. Their `0032` (`A8Unorm` fetch) does not
apply either: our `[[color(n)]]` lowers to a real input attachment with no component swizzle on
the image, and a BGRA8 canvas never enters that path. What does transfer from the same donor
document is their swap-fence snapshot: their flip waited on a "latest submitted" fence that
moved with the next frame and they now take the fence at the swap. Ours has that shape -
`mondrian_gpu_retired()` reads the live `mondrian_uc_fence`, so the tick can wait on work
submitted *after* the record it is about to copy. The change is to stamp the fence into the
queued record at `swap()` and test that value in the tick.

**The wallpaper costs the copy, not a render pass (measured 2026-12-08).** Booting with
`mondrianfb_fps=1` and toggling the hook's own knobs (`/private/var/vm/mondrian-hide-wall`,
`mondrian-hide-replica`, polled every second, no reboot), the compositor's bins
(`tools/frame-period.py --since PREVIOUS-DUMP`, because the `FA` rows are cumulative for
the process) read **15.1-19.9 Mpix** per frame with the wallpaper shown and with it hidden,
so hiding the window removes no pass: the area belongs to the canvas. What does change is
the present path - `copy avg 7.5 -> 4.8 ms`, `gpuwait avg 6.0 -> 3.4 ms`, the panel's
`fps 50 -> 63` - because the wallpaper is one more layer the swap copies into the panel.
For 8.33 ms that means two separate things to fix and they are not the same one: the canvas
passes for the compositor's frame, and the number of layers the crop copies for the panel.
The replica knob changed nothing measurable in either account.

**The donor's two CA boot arguments change nothing measurable (measured 2026-12-08).**
Built the product image with `ca-triple-buffer=1 ca-free-wakeup=1` appended - 603
bytes, `usb=2` and the stamp kept, and `mondriankill=none` (absent behaves the same),
`mondrianaudioprobe=2`, `glblob=1` and `mondrianbt=1` dropped to make room - and
booted it with the older stack in the root: both arguments reach the kernel, 0
`CRASH backboardd`, a device in backboardd, SpringBoard and chronod, and the UI is
correct. The compositor's own intervals (the runtime's `FA` bins, `tools/frame-period.py`)
read `8.80 ms` for 45% of the frames, 12.93 for 43%, 21.9 and 60.3 for the rest,
**13.88 ms weighted (72 a second)**, against `9.14/43%`, 13.39, 20.98, 39.75 and
**15.62 ms weighted (64 a second)** with the arguments. Neither boot's fastest bin
reaches 8.33 ms, so the flags unlock nothing, and the two aggregates are not a clean
A/B either (their per-bin `kpx` differ - the page decides that). Triple buffering and
free wakeups are the driver's swap path (`fSwapWait` and the tick), not a boot flag;
and with a frame at 9-16 ms the buffer is not what caps 120 either - the frame's own
work is. The two light bins fit a fixed cost of about 4.7 ms a frame plus 0.6 ms a
megapixel (8.80 ms at 6.7 Mpix, 12.93 at 13.3), so the home screen's 14.7 Mpix cannot
fit 8.33 ms at that slope.

**The frame waits; it does not work, and it is already a frame ahead (measured
2026-12-08).** The same `FA` rows carry the client's encode (`enc`) and `res`, the
interval minus the previous frame's commit-to-complete: encode reads 0.46-0.86 ms
against intervals of 8.80-12.93 ms, and `res` is negative (-2.0 to -9.3 ms) in every
light bin, so the next frame is committed before the previous one completes. The
client is therefore not blocked on a buffer, and a third buffer cannot shorten the
~8.8 ms cadence. With the probe animation the same path presents 120 a second (below),
so the cadence belongs to the scene and not to the tick: the heavy frames are the ones
that cannot be handed to the panel inside 8.33 ms.

**The donor proves the route, and it is three things this port lacks (read
2026-12-07).** The same stack - AdrenoMetal, metal2vulkan, Turnip - is validated at
120 Hz on `sheng` (SM8550, Adreno 740, 3048x2032): a full-screen 3048x2032 blur
chain runs 119.4-119.7 fps with P99 8.56 ms, and the system 120 Hz unlock is
`vsync=120 vsync-fixed=1 ca-triple-buffer=1 ca-free-wakeup=1` plus a three-level
direct scan over two planes (`LLM-Docs`, `native-metal/M2V_REFERENCE_BASELINE.md`).
Measured on this port 2026-12-08: the third, fourth and fifth of those are not what
makes 120 - the existing single-record tick swap already presents 120 a second under a
light scene, and the boot arguments change nothing. What is left to make the *UI* run at
120 is the scene's own frame cost.
1. **Pass fusion.** The newer runtime fuses adjacent compatible render encoders of
   one command buffer
   (`AdrenoMetal/bridge/patches/0006-runtime-opt-pf-pass-fusion.patch`,
   `METAL2VULKAN_PASS_FUSION=1`; the boot argument `m2v-pass-fusion` is default-on
   in the newer stack). That is this port's fourteen passes exactly - same surface,
   all `load=LOAD store=STORE`, so they are fusible. Our runtime (steelbrain
   `624bab39`) predates the restructure the patch targets (no `command.rs` or
   `render_encoder.rs`), so it cannot take it; the newer stack is
   `UniXNU/metal2vulkan@87a869f` (on `0c9db497`) plus `AdrenoMetal@main`
   (`bfb49d4`), whose fifteen bridge patches apply cleanly to that fork (measured,
   kept in `out/m2v-next`). AdrenoMetal@main no longer carries a standalone
   `bridge/Cargo.toml`: it builds inside the UniXNU superproject, so this is a
   stack migration and not a pin bump in `tools/mk-m2v-ios.sh`. Measured
   2026-12-07: the newer runtime, with all fifteen AdrenoMetal bridge patches
   applied cleanly, builds for iOS 16 (`nightly-2026-11-03` plus `rust-std` for
   `aarch64-apple-ios`, `cargo build -p metal2vulkan-runtime --target
   aarch64-apple-ios`, 1m16s, kept in `out/m2v-next/runtime`); the bridge is the
   piece left, because AdrenoMetal@main carries the sources and the UniXNU
   superproject carries the manifest and flags that build them.
2. **Display triple buffering and free wakeups** (`ca-triple-buffer=1`,
   `ca-free-wakeup=1`): CoreAnimation's three-buffer mode and waking its submitter
   when a buffer frees, which is what removes the 120 Hz three-frame stall. This
   port's swap path is `fSwapWait` and the tick; it has no equivalent.
3. **Zero-copy direct scan** over two planes (their VIG0+VIG1): ours is `mfs`,
   blocked by the display SMMU fault at `0x01080204`.
So the way to 120 is a m2v stack migration, then the display-side triple buffer and
free wakeup, then the direct scan.

**Two traps from the migration (measured 2026-12-07).** `tools/install-mondrian-metal.sh`
arms `/private/var/vm/mondrian-wallpaint`, and on this stack the hook's painted still
draws with the wrong pitch: the clownfish comes out as diagonal bands across the
screen, icons included. It is worse than cosmetic: the paint covers the user's own
wallpaper (a Pride wallpaper came back as the staged clownfish whenever the trigger
was armed), and it must stay off - iOS's own wallpaper draws on this stack, and the
still is only a stand-in for the boards where the wallpaper renderer does not. After
a root redeploy the *choice* is gone as well, because it lives in `userdata` (the
system default draws until it is set again). The m2v caches are the second trap:
`/private/var/tmp/m2v`, `org.unixnu.metal` under both user ids and
`/Library/GPUBundles/NativeAdrenoMetal.cache` are shared state, an entry written by one
runtime is misread by the other (black wallpaper and partial icons until the cache was
cleared), and clearing *all* of them leaves the image paths drawing wrong until a good
cache exists again. Treat the cache as part of the product: separate it by build
identity, and do not clear it to switch stacks. A third one turned up while
recovering: with both stacks having run, the compositor's large surfaces came out
*sheared* - diagonal bands over the wallpaper, the icons and the dock - and it
survives reboots with the known-good bundle, runtime and Turnip re-pushed. The panel
copy reads each surface with its `s->bytesPerRow` (the log's `1440x3200 bpr 5888`),
so a surface whose real pitch differs is copied one stride per row and the image
shears; the recovery is a redeploy of the built root (the userspace that shipped the
matching bundle, runtime and caches), not another push.

**The newer stack builds, runs and fuses the idle frame (measured 2026-12-07).** The
donor's stack - `UniXNU/metal2vulkan@87a869f` with AdrenoMetal@main's fifteen bridge
patches, and the new frontend - builds for iOS 16: the runtime with `cargo +1.98.0
--target aarch64-apple-ios` (rust-std added to that toolchain), the frontend with the
iOS 16.5 SDK once `tools/m2v/ios16-compat.h` adds `MTLTextureUsageShaderAtomic` (32)
and the iOS 18 math enums (Safe 0, Relaxed 1, Fast 2; Fast 0, Precise 1), and the
dylib (frontend + bridge + `mondrian-metal-provider.m`) links. **Its floor refuses
this port's Turnip until two dependencies are relaxed (measured 2026-12-07).** The
first boot with the bundle in place refused every device, in every process, with
`runtime floor: BelowFloor { missing: [Extension("VK_EXT_calibrated_timestamps"),
Feature { structure: "VkPhysicalDeviceVulkan12Features", member: "storageBuffer8BitAccess" }] }`.
Turnip reports both only for later silicon: `VK_EXT_calibrated_timestamps` where
`has_persistent_counter` (a740 and later), `storageBuffer8BitAccess` where
`storage_8bit` (a740 and later); the Adreno 725 in this phone is FD725, a7xx **gen1**,
which reports neither. The port's runtime fork therefore enables both **where the
device reports them** instead of requiring them: without calibrated timestamps the
GPU times are not placed on the host clock (a precision note, the old stack's
`uncalibrated-gpu-times` degradation), and without 8-bit storage the translator
refuses only the functions whose buffers hold `char`/`uchar`, so the compositor's
shaders still build. A third one followed the first two: the floor also asked for
a memory type `HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` for Shared storage, and
kgsl maps host memory write-combined, with no cached type at all (its types carry
`HOST_VISIBLE | HOST_COHERENT`, `DEVICE_LOCAL`, or both). The port takes the
coherent type without the cache: every Metal operation still runs, and only the
host's readback speed differs (a known gap, not a refusal). The device then got
past the floor and the frontend refused it with `native-metal: unexpected
_MTLDevice ABI`: it holds `_MTLDevice`'s instance size to 536 bytes, iPadOS 17's,
and iOS 16.5's differs. The subclass adds no ivars and reads none of the base's,
so the size is not a contract; the old frontend already carries that relaxation
for iOS 16.5 and the new one now does too. The next refusal was a crash, not a
message: CoreAnimation's iOS 16 pipeline library builder asks
`-[NBLibrary newFunctionWithName:constantValues:functionCache:error:]`, the newer
frontend did not implement it, the missing-selector hook answered nil, and
backboardd and SpringBoard aborted (SIGABRT) right after the log line
`no -[NBLibrary newFunctionWithName:constantValues:functionCache:error:]`. The
old frontend's answer is the fix: ignore the function cache, which holds nothing
of this device, and answer from the library. **Then came the pipeline the
translator cannot build.** CoreAnimation's `downsample_4_frag_lph` (its XR10
downsample, from the journal at `/private/var/tmp/NativeAdrenoMetal.trace/
pipelines-<pid>.log`) renders with color 0 of `MTLPixelFormatRGB10A8_2P_XR10`
(raw 550, two 10-bit planes and an alpha byte) and `blendingEnabled`, and the
newer translator refused it: `Unsupported { feature: Format, needs:
NotImplemented, location: Some(Metadata { entry: Some("downsample_4_frag_lph"),
arg: None, key: None } at Color(0)), symbol: None }`. The format itself is
mapped (its raw candidate is `R32G32_UINT` with the extended-range emulation),
but `FormatEmulation::ExtendedRange::admits` admits `SampledImage`,
`StorageImage` and `ColorAttachment`, not `ColorAttachmentBlend`: an integer
image takes no fixed-function blend, and the older translator computed the blend
in the shader (`lower/arith/extended_range/blend.rs`, 2,576 lines measured on
Apple hardware), which this version does not carry. Rather than fail every
pipeline CoreAnimation needs, the port records the pass **without** the blend
and keeps that port as its work item: where the source covers the target the
result is the same, where a fragment's alpha is below one the colour differs
(a known gap, not a silent no-op - the journal still prints the descriptor's
`blendingEnabled`). That did not unblock it either, and the journal named the
real site: `lower/fragment/color.rs` refuses a fetch of an Apple extended-range
attachment in `codes_round_the_tile` (which is true for every XR10 form: Metal's
tile holds the draw's `half`, the image only its rounded codes), *before* the
identity-domain branch and the blend state are reached. The older translator read
those codes and decoded them with `extended_range::tile_value`, recording the
half-versus-code rounding as a precision note; the newer one refuses. That read,
not the class or the blend state, is the port that must land before the newer
stack can compose CoreAnimation at all. A first cut of it is in the tree: the
refusal is replaced by the fetch, an extended-range input fetches the raw
`uint` texels (`texture_class`), and the rounding is a new
`PrecisionNote::ExtendedRangeFetchRounds`. Measured 2026-12-07 on the phone, the
refusal's shape changed with it, which proves the code ran: `downsample_4_frag_lph`
now stops at a `select_param` refusal and CoreAnimation's `fixed_frag_lph_cpf` at
a pipeline-state `Format` refusal (`RenderPipeline at Color(0)`), with backboardd
still aborting. The next sites to take are those two, then the in-shader blend.
The pipeline-state one is identified in the source: `reads_alpha_to_coverage`
(`pipeline/link/graphics.rs`) refuses an extended-range attachment 0 when the
pipeline enables alpha-to-coverage, which is exactly the `fixed_frag_lph_cpf`
descriptor's `c0=550` variant (the same function builds for BGRA8, R8, RG8,
BGRA4 and RGBA16Float with `ok=1`). The `downsample` one is a remaining
`select_param` path, to name before the next boot. The bridge now prints its
refusal in 180-byte chunks (each carrying `metal2vulkan:`, which the plug-in's
stderr capture keeps) and that settled both: `symbol: None` in both means neither
came from the named `link:state` or `format:` sites. The `fixed_frag_lph_cpf`
refusal is `reads_alpha_to_coverage` (an XR10 attachment 0 with
alpha-to-coverage), and the `downsample` one is
`lower/stage_io/extended_color.rs`'s blend refusal - reached because the
lowering inputs build `ExtendedRangeColor` from the descriptor's
`blending_enabled` directly, so the link's dropped blend usage never reached
them. The port now plans the write unblended in `color_writes::
extended_range_colors` (matching the dropped pipeline state) and links an XR10
attachment 0 without alpha-to-coverage instead of refusing, both as documented
gaps; the in-shader blend and the coverage model are the work items those gaps
stand in for. (The `Xghfc` -> `Xhf` rewrite is not the cause of the XR10
pipelines either: measured 2026-12-08 with `HMB_NO_XHF=1` the same two refusals
appear, so they come from the pipelines' IR.)
So the newest stack is parked: the phone
runs the older one again, and the work list is (1) the extended-range fetch by
its codes with the rounding note, (2) the fusion counters, (3) the display's
triple buffer. That list is what a strict floor and a
newer frontend cost on an older OS and on silicon the driver does not fully
describe. On the phone it opens the device and draws: the idle home-screen frame reads `rp1 dr9 kpx4500 ctc 3.4-3.8
ms` where this port's read `rp9 dr71 kpx14193 ctc 21-22 ms`, but the *page swipe*
frames still read `rp14` and present 44-58 a second - so the passes that cost the
frame are not the ones the fusion takes, and the idle difference may be the content
(one encoder) rather than a fused chain. The instrument that distinguishes them is the runtime's PF execution report (`fused_pairs`,
`deferred_parks`, `deferred_flushes`). The render server's sandbox refuses its
`/private/var/tmp` trace directory, so the port reads the same counters through a
row added to the frontend's telemetry (`PF fused ... parks ... flush ... chain ...`,
in the migration's `out/m2v-next` tree), and the CA bundle built over that tree
prints the rows every two seconds while `/private/var/vm/mondrian-phase1` exists.
The bundle is the point that is easy to miss: **the compositor's Metal device is
`/System/Library/Extensions/MondrianMetal.bundle/MondrianMetal`, not
`/private/var/vm/libmondrianmetal.dylib`** - the window server opens the bundle's
class, so a runtime change that skips `tools/gpu/build-ca-bundle.sh` leaves
backboardd on the old stack while every other process runs the new one, and
backboardd never sees the provider's `setenv` (`METAL2VULKAN_PASS_FUSION`,
`SHENG_PHASE1_OBS`), so the fusion runs off in the one process that composes.
The plug-in sets both itself before `native_bridge_metal_open`, and the bundle
is loaded once at boot: a `respring` (SpringBoard only) keeps the old one, and
even the telemetry rows of a `respring` come from the previous boot's bundle.
**A missing bundle directory is silent.** `usb-ring.py wfile` replaces a file
but cannot create the directory holding it (kernel 0568), and a root flash
leaves `/System/Library/Extensions` without the port's bundle, so the push
reports its bytes delivered, the file is not there, and CoreAnimation falls
back to Mesa GLES while the UI still draws (the only trace is the hook's
`CA GLES injector loaded` and the absence of `HakiosMetal[backboardd` lines).
`tools/deploy-userspace.sh` now does the `mkdir`, pushes `Info.plist` and the
binary, and verifies both read back. Building the bundle over the newer bridge also needs the weak definition of
`native_bridge_metal_variant_hook` in `tools/gpu/hakios-metal/hakios_stubs.c`: the
plug-in stores its uber-shader variant resolver in that pointer and the newer
frontend no longer defines it, so the link fails without the stub (the weak
definition lets the bridge's strong one win in the old build). The shared
shader cache at `/private/var/tmp/m2v` is a trap of its own: an entry written by one
runtime is misread by the other - the new stack drew a black wallpaper and partial
icons until the cache was cleared, and after rolling back the old stack did too;
clearing it fixed both. Rolled back to the product; the next question is which
condition refuses the swipe chain (`can_defer_pass_spec` / `can_fuse_pass_specs` in
the runtime). The stack stays in `out/m2v-next` with its build recipe above.

**The passes are screen-size loads of the canvas (measured 2026-12-07).** The
runtime's `DF` rows name them: every pass is `p80 s80` (BGRA8 target and
pipeline), and the largest group is `p80 s80 l1 SB` - a screen-size target with
`loadAction` LOAD over an IOSurface - 93503 of them against 28654 `l2` clears on
offscreen targets and 8355 `l1` loads off-surface. The compositor therefore
loads the canvas it draws over once per window or layer pass, and that is the
20-25 Mpix of target area a frame pays for. Cutting it means fewer screen-size
passes per frame, or a pass that can start from `dontCare` because it covers the
canvas opaquely; it is not the panel, the copy or the submit.

**A lock-screen cycle can leave a stale layer in the next composite.** After a
boot that landed on the lock screen and the hook unlocked it, Settings drew with
diagonal fragments of the lock screen's wallpaper over it
(`out/stab-settings.png`), while the home screen after the next press was clean
(`out/stab-home.png`): the artefact is in the compositor's surface during that
transition, not in the panel or the copy, and it is the same family as the
wallpaper/icon surfaces the compositor invalidates. On the product image at
60 fps the UI stayed usable throughout: the ring's `crash 5` is the session's
own `respring` (which kills `backboardd` on purpose, `kill 57 -> 0`) plus four
`driverkitd` starts that abort harmlessly, not the compositor failing on its
own.

**The same-ring syncobj waits were serializing the submits (measured
2026-12-07).** Turnip's stand-in libdrm waited, in userland, for every
`MSM_SUBMIT_SYNCOBJ_IN` point before it handed a batch to the kernel; with one
ring the hardware already executes the batches in order, so the wait only held
the scheduler's thread behind the previous frame's GPU work. Removing it
(keeping the explicit CPU fence waits) halved the worst commit-to-scheduled
(10.7 → 2.9-3.5 ms on the steady commits) and the UI stayed correct, but the
frame period did not move: the tick's copy plus its fence wait (~10 ms) still
spans more than the 8.3 ms period, so the presents land on every other tick and
the glass sits at 60. The 120 path is a present that fits the period *and* a
compositor that fills it: direct scanout (`mfs`) takes the copy out, and its
SMMU bank faults at boot on a display DMA read of `0x01080204` (`fsr 0x400`,
`far` low word) before any scan frame - the next thing to decode, with the 0407
AP fix for the other DMA address as the precedent.

**The app switcher scrolls at 12-25 fps (measured 2026-12-06).** With the
switcher open (`-activateMainSwitcherNoninteractivelyWithSource:animated:` on
`SBMainSwitcherControllerCoordinator`, see `docs/MONDIAN_PORT.md`) a horizontal
card drag measures `present` 19-25 then 12-19 a second, `copy avg` 1.8-4.5 ms
and `gpuwait avg` 0.7-3.3 ms, with present gaps up to 78-113 ms. A switcher that
is not being dragged presents **0**: command-mode iOS keeps the last frame, and
`present 0` on a still switcher is not a freeze. The Settings card is black
because its snapshot was never captured, not because of the compositor; stock
16.7.16 ships no `snapshottool`, so the capture is SpringBoard's own service
(`docs/MONDIAN_PORT.md`). Neither is fixed: the cards are 1380x1812 surfaces
(`MONDRIAN SURF`), so every card is a near-full-screen target and the same
compositor frame that holds the home screen at 60 holds the switcher lower.

## When the screen stops presenting

**The device clock is 1970 and every elapsed-time gate was dead (measured
2026-12-05).** `CFAbsoluteTimeGetCurrent()` returns about -978307080 s, so
`now - last > 5.0` is never true and every "every N seconds" pass in the hook
was skipped: the home wallpaper was never asked for (the layer kept the
gradient), the live App Library backdrop never refreshed and the relabel
cache never re-read its trigger. The wallpaper fix, the stock PNG staged at
`/private/var/vm/mondrian-wallpaper.png` and the `mondrian-wallpaint` trigger
were all in place and had been working, which is why the regression looked like
a missing feature. Elapsed-time gates use `clock_gettime(CLOCK_MONOTONIC)` now
(`mondrian_mono()`), which advances from boot whatever the wall clock says, and
the Clownfish wallpaper decoded from the iOS root's own HEIC renders behind the
icons. Any new gate must not be written against `CFAbsoluteTime`.

**The driver's blank froze the compositor (measured 2026-12-05).** With the
board's `mondrianfb_blank=30` the panel blanks after thirty seconds without a
frame, but the blank is the driver's own DCS write: iOS never sees its display
sleep and never knows to resume, so CoreAnimation stays at
`ca begin 0 commit 0 display 0`, the clock in the status bar freezes, and a
touch brings the panel back (`MONDRIAN FB: panel wake (touch)`) with the last
frame still on it - the phone looks hung. `mondrianfb_blank=0` keeps the
compositor presenting and the clock ticks again (two captures 70 s apart moved
from 4:03 to 4:04). Stock idle blanking needs the framebuffer's power state
wired to iOS, not this timer.

A boot that reaches SpringBoard and then stops drawing is not always a frame
budget problem: the compositor only presents when something changes, so `fps 0`
on a still screen is normal, and what matters is whether a touch brings a frame.
`tools/usb-ring.py fps` asks the screen dump for eight rows over USB and counts
the samples whose hash changed, so it cannot see more than 10 to 21 frames a
second -- and it cannot see a gesture at all: `swipe` runs `ud_cmd_touch` on the
gadget's command thread and that sleeps 8 ms per step, so the whole ~1.9 s
gesture blocks the same thread the rows are requested from. A sampler started
during a drag prints `no screen rows` or a low count because of that, not because
the UI was slow; measured 2026-11-18. For frames during motion read the driver's
own summary instead (`MONDRIAN FB: fps`, `present`, `panel n/60`, one every 3 s,
and they stay in the ring after the gesture).

- **Idle is the driver's, not the compositor's.** Measured on a boot left
  untouched: the ring carries `MONDRIAN UI: idle timer left armed
  (mondriankeepawake=0)`, then `MONDRIAN FB: panel blank after 30 s without a
  frame` (the seconds are `mondrianfb_blank`) with the DCS write that follows it
  (`MONDRIAN BL: dma len 0 size 4 ... done 1`), then on the first touch
  `MONDRIAN FB: panel wake (touch)` and `MONDRIAN FB: panel on (dcs)`. Those
  lines are the check: a missing blank means frames never stopped (the home
  screen presents at least every ten seconds, so its timer never reaches 30),
  `panel off refused` means the panel rejected `0x28` and the black-paint
  fallback ran, and a missing wake line means the touch never reached the
  driver. None of it costs a rebuild.
  `present 0/s` in the same dump is the still screen, not a fault: the samples
  that follow a touch read 4-5/s.
  Measured 2026-11-19 with `EXTRA_ARGS=mondrianfb_blank=30 mondrianbtrace=1`
  (the appended value, so it wins) and the trace of `0376`: the setup line read
  `blank timer 30 s`, the gate counted to `last 25 s`, the blank and wake lines
  appeared as above, and the boot kept running. The earlier "no blank" with
  `PREFIX_ARGS` was the argument order, not the gate: `PE_parse_boot_argn` keeps
  the last occurrence of a key, so the prefixed 30 lost to the board's later 0.
  The board now carries 30 by default; the 2026-11-17 resets at ~30 s belong to
  a boot stage where the panel never left the logo, so no CA present had armed
  this timer.

- **Auto-lock: the timer fires now, the wake half still freezes (measured
  2026-12-18).** The iOS 16 idle timer exists: `SBIdleTimerGlobalCoordinator`
  receives `SBMainWorkspace` proposals (`duration: Unlocked; mode: Auto;
  warnMode: Warn`, `CoverSheetDidDismiss`) and sets an
  `SBIdleTimerDescriptor` (`mode: Auto; quickUnwarn: 282.0s; warn: 280.0s;
  total: 300.0s`). Three things kept it from firing: `SBLockScreenAutoLockTime
  = 30` does not change the descriptor (`MCFeatureAutoLockTime` is nil, so the
  provider uses the 300 s default); `SBTelephonyManager`'s `updateSpringBoard`
  (`+0x1267b8`), `updateCalls` (`+0x126a74`) and `handleCallControlFailure:`
  (`+0x1273c0`) call `resetIdleTimerForReason:@"IdleTimerReset"` about once a
  second (30 resets and 30 descriptor updates in 30 s of untouched screen);
  and `LayoutMonitorDidUpdateDisplayLayout` re-sets the Auto descriptor
  repeatedly, re-arming it. For a boot with `mondrianautolock=N` (or
  `/private/var/vm/mondrian-idledbg`) the hook installs on
  `SBIdleTimerGlobalCoordinator`, clamps the Auto total to N seconds (warn
  0.9N, quickUnwarn 0.95N), drops duplicate Auto descriptors while one is
  active and ignores resets whose return address is in `SpringBoard.framework`
  `+0x125000..+0x129000` (the telephony callers). Measured with `keepawake=0
  autolock=30` and no `mondrianunlock=1`: after unlock and 40 s with no input
  the ring reads `CoreBrightness sets brightness 3 of 255`, then `brightness
  0`, `SBDashBoardScreenOff`, `MONDRIAN LOCK: ui 1` and `lock screen up`. The
  wake path is `-[SBBacklightController
  turnOnScreenFullyWithBacklightSource:]` (likewise
  `-[SBLockScreenManager _wakeScreenForTapToWake]`): from `screenOn=0 state=4`
  either takes `CoreBrightness sets brightness 41 of 255` back, raises `fps`
  from 0 to 10-31/50, leaves `screenOn=1 state=1` with the lock screen drawn,
  and a following swipe unlocks. HID input does not reach SpringBoard's
  UIApplication while the display link is stopped, so `0667` adds
  `AppleCLCD::fInputEvents` (touch-down and every HID key) as
  IOMobileFramebuffer selector 101, and a 50 ms SpringBoard poller (started
  only with the autolock token or marker) calls the wake entry when the count
  moves while `screenIsOn` is false. Measured on the diagnostic autolock boot:
  after the 30 s lock a touch logs `MONDRIAN WAKE: input woke screen`,
  brightness 41, `fps 1` then 24/20/10 and the lock screen; a home key wakes
  to brightness 41 and `fps 31/50`. A 20-cycle soak with `autolock=15` ran at
  40-45 C level 0 and completed 20/20: the ring carries 40 `MONDRIAN LOCK:
  ui 1`, 40 `MONDRIAN LOCK: ui 0`, 40 `lock screen up`, 40 `lock screen
  gone` (each hook line is written twice), 20 `CoreBrightness sets brightness
  0 of 255`, and 21 `CoreBrightness sets brightness 41 of 255` (20 wakes plus
  the boot wake); 38 of the 40 `MONDRIAN WAKE: input woke screen` copies
  survive the ring wrap, so every cycle locked, woke on tap, unlocked and
  returned home. Parse the whole ring: the two console copies interleave and
  the per-cycle line windows misattribute events (cycle 6 looked unlocked
  until the whole-file counts showed its complete sequence).

- **The auto-lock now powers the panel off with DCS 0x28/0x29 (measured
  2026-12-18).** That soak's ring had zero `panel blank/wake` lines: SpringBoard
  turned the backlight to 0 and stopped CoreAnimation while the panel kept
  scanning a black frame at 120 Hz. `0668` adds IOMobileFramebuffer selector
  102: input 0 asks the tick to blank through the power-key request path
  (DCS 0x28, frame kept in panel RAM), input 1 cancels the hold and arms DCS
  0x29. A 200 ms main-thread check of `SBBacklightController screenIsOn` sends
  the selector on each transition, and the input waker sends 1 before
  `turnOnScreenFullyWithBacklightSource:`. Hook idle/wake hooks now also arm
  for `mondriankeepawake=0` without a token, clamping the Auto descriptor to
  120 s; `tools/wsl/daily-image.sh` swaps `keepawake=1` for `0` and drops the
  `autolock` token, so the daily boot auto-locks. Measured on the 0668
  diagnostic image: one cycle logs brightness 3 then 0, `MONDRIAN FB: panel
  blank (power key)`, `dma len 0 size 4 ... done 1` (0x28), lock `ui 1`; a tap
  logs `panel wake (touch)`/`panel on (dcs)` with `dma len 0 size 4 ... done 1`
  (0x29), `MONDRIAN WAKE: input woke screen`, brightness 41 and lock `ui 0`.
  A second 20-cycle soak at `autolock=15` completed 20/20 plus three locks
  during the launch test: 23 `LOCK: ui 1`, 23 `LOCK: ui 0`, 23 `panel blank
  (power key)`, 23 `panel on (dcs)` (21 touch wakes, 2 key wakes),
  46 short DCS writes and 0 `fence gate`/`CRASH backboardd`; the ring settled
  at 43.9 C level 0 after the cycles. Only Auto descriptors are clamped and
  deduplicated: the cover-sheet unlock gesture also emits an Inherit 300 s
  descriptor, and clamping that one marked the Auto slot used and skipped the
  real Auto descriptor, so the first daily boot armed no timer (clamped
  Inherit 300 -> 120, `skipped duplicate auto descriptor`, no lock after
  130 s). After that fix the daily boot clamps the Auto descriptor 300 -> 120,
  then logs `MONDRIAN FB: panel blank (power key)` and `MONDRIAN LOCK: ui 1`
  at 120 s, reading 42.4 C level 0. The idle/wake hooks stay gated off without
  `mondrianautolock=`, `mondriankeepawake=0` or the debug markers.

- **An app launch that times out freezes the compositor.** Measured chain, all
  in the ring: SpringBoard's launch thread waits on an `os_unfair_lock` inside
  `-[FBProcess bootstrapLock:]`, entered from
  `FBProcessManager _bootstrap_consumeLock_addProcess:synchronously:`; the
  thread that holds it is in `-[FBProcess _bootstrapAndExec]` waiting for the
  XPC reply to `-[RBSConnection executeLaunchRequest:...]`; runningboardd is in
  `AppServerSupport`, waiting for launchd. Nothing reaches `posix_spawn`, so no
  `exec` of the app appears and no `MONDRIAN EXECFAIL` either. The lock stays
  held, and the UI stays in the launch transition: `fps 0` from then on. The
  launch probe therefore only runs with `mondrianprobe=1`; a boot without it is
  a boot whose screen keeps working.
- **A black screen with only console text is a black frame, not a missing
  frame.** The copy of the layer into the panel runs (`mode copy`, `panel n/60`
  follows the content), so the glass shows whatever the layer holds. When the
  GLES path stops submitting, that layer is black and the only text left is what
  the kernel HUD wrote. Measured on one such boot: 2 323
  `MESA: error: msm_dump_submit` plus 56 `flush_submit_list:135: submit
  failed: -5`, while the driver reported `uc retired 0 of 2000`: the ring stopped
  retiring, so every later frame is empty. `mondrian-gl: rate` falls to 0.0 a
  second and `fps` follows it. This is a GPU problem, not a compositor one. The
  `-5` is the driver's own gate timing out: `uc fence gate seq 2001 waits for
  1953 … rptr 0x4669 wptr 0x4669 int 0x0`, and `0322`'s fence-page dump shows
  every slot reading 0 while the CP had consumed the ring, so the fence the gate
  waits for never appears where the driver looks and the ring stays full.
- **The fence path itself works, and this is the ladder that rules things out.**
  At bring-up the same page takes both writes: `cp memwrite … canary 0x600dc0de
  fence 0x600dc0df` into memptr `+0x800` / `+0x810`, and `cp ib … canary
  0x1b00dead fence 0x1b00deae`. The page's first word is the CP's own read
  pointer and it keeps tracking the write pointer (`uc prog seq 1984 … sh
  0x3e10` with `rptr 0x3e10 wptr 0x3e10`), so the CP still writes into that page
  late in the boot. `cpfence=mem` was booted and changes nothing (same stuck
  sequence, same zeros), so the fence opcode is not the difference either: the CP
  parks at the end of one specific submission, before the fence packet, with
  `int 0x0` and no `CP_HW_FAULT`. `cpevent=4` (CACHE_FLUSH_TS, the event mainline
  and Mesa use) was booted as well and is identical. `0323` prints the ring dwords
  behind the cursor and they name it: `70460004 08000031 00300834 00000000
  000007d0` is `CP_EVENT_WRITE`, CACHE_CLEAN, to page `+0x800` + slot 13 (the
  fence of sequence 1997) with value 2000, sitting in the ring unexecuted. So the
  packet is present, its destination is right and the same dword took the
  bring-up canary. The driver's `0323`/`0324` ring dumps and
  `tools/decode-pm4.py` name what it is: every one of those submissions is
  `CP_INDIRECT_BUFFER_PFE` to iova `0x400000`, size 9, then its fence — that is
  `mondrian_cp_ib`, the driver's own buffer, so the ring was full of the
  **bring-up stress loop** (2 000 back-to-back submissions) and not of Mesa.
  When one of them stops being answered the driver marks the GPU as stopped
  (`gpu stopped answering, submissions refused`) and every later Mesa submit
  returns `-5`, which is the black layer.
- **`cpstress=0` is the default for a usable boot.** With the stress loop skipped
  the same boot has *zero* `flush_submit_list` errors, the fence gate never
  fires, and `fps` ramps to 60 with the home screen on the glass. The loop is a
  bring-up diagnostic (it proves ordering across two ring laps); it must not run
  in an image that is meant to be used, so `0344` leaves it off unless
  `cpstress=1` is passed.
- **`/private/var/vm` keeps the previous boot's hook.** `kern_exec` injects the
  copy in `/private/var/vm` when it exists, and launchd and xpcproxy exec before
  the kernel rewrites it, so they load the previous build. A hook change reaches
  them one boot later; a build with no guard for launchd takes the boot down to
  two processes.
- **`usb-ring.py screen` reads the panel itself.** Half scale, RGB565, one row
  per request, straight out of the memory the panel scans out: what the capture
  shows is what is on the glass, kernel console text included. That is how the
  console-over-UI text below was measured -- and why a capture can show the
  console where the glass has the UI: both write the same memory.

## The frame budget

`MONDRIAN FB: fps` prints once a second and `mondrian-gl: frame` every 20th
frame (and the first 40), both steered by boot args (`mondrianfb_fps=1`,
`glframes=1`). `gpuperf` moves the GPU's perf index at run time. `gpustat` is
listed by `tools/usb-ring.py` but nothing handles it, so it answers with its own
name and no counters.

The m2v CA bundle's `telemetry` rows decode as follows (the definitions are in
AdrenoMetal's `NativeBridgeMetalFrontend.mm`): `FA` bins frames by interval
(<11, <16.7, <33, <200 ms) and averages that bin's `pg` (the previous buffer's
commit-to-callback), `enc` (this buffer's creation-to-commit), `res` (the rest,
negative when the two overlapped), `kpx` (the earlier buffer's thousands of
pixels) and `hv` (how many were over 30 Mpix); `K` is one command buffer - `rp`
render passes, `dr` draws, `kpx` thousands of pixels, `cs` dispatches, `bl`
blits, `ctc` commit-to-callback - with `E` giving its `age` and `scheduled`;
`J` counts the scheduler's waits and `V` the vkpipe. The `K` and `E` rows are
what separates a slow submit from a slow GPU.

Measured 2026-11-24 at the panel's own 120 Hz, eight flicks in one boot each
(`MONDRIAN FB: fps`; `tick` is how many swap records each tick found):

| | Settings list | Home screen pages |
| --- | --- | --- |
| frames the compositor produced | 113-118/s | 81-87/s |
| copy into the panel | 2.8 ms | 4.7-5.3 ms |
| wait for the GPU fence | 0.5 ms | 1.9-2.3 ms |
| `late` (the swap after its tick) | 3.2-3.7 ms | 3.5-4.1 ms |
| ticks that found no frame | 2-8/s | 35-43/s |
| backboardd's GL frame | -- | 11.7-13.6 ms, 700-800 calls, 129 draws |
| of that, waiting for the GPU | -- | 0.5-1.0 ms |

- **The page swipe is CPU inside the GL calls, not the present path.** Its
  frames hand 700-800 commands to Mesa for 129 draws and wait 0.6 ms for the
  picture to be drawn; the copy and the fence fit beside them. `glflushdraws=0`
  (the pre-2026-11-21 behaviour) takes the same swipes from 81-87 to 90-102 by
  dropping the submits between draws, and it is also what corrupted the Control
  Center's backdrop, so it stays an option and not the default.
- **Direct scanout is not the faster path.** `mfs=4` measured 68-71 fps on the
  same pages: the surface on the glass is held for a whole period,
  CoreAnimation has one buffer left and the renderer serialises on the flip.
  The copy frees the surface at the tick, which is why it wins despite the
  memcpy.
- **Turning the fence wait off makes the page swipe worse.** `gpuwait=0` drops
  the copy from 5.3 to 3.0 ms and the frames from 86 to 74-79: the copy then
  runs while the GPU still draws the surface it reads, and the renderer pays
  for the contention.

Measured 2026-11-17 with the same eight page swipes (~20 s of motion) in one
boot each, so the three columns differ only in what changed:

| | 285 MHz | 900 MHz | 900 MHz + AMP |
| --- | --- | --- | --- |
| frames at the panel (`intf` `fc`) | 60/s | 60/s | 60/s |
| frames the compositor produced | 41-47/s | 48-52/s | 52-57/s |
| `mondrian-gl` frame total | 17.1 ms | 17.1 ms | **9.2 ms** |
| of which waiting for the GPU | 13.3 ms | 8.5-10.5 ms | **4.5 ms** |
| CPU inside the GL calls | 7.9 ms | 7.9 ms | **3.85 ms** |
| kernel copy into the panel | 4.2 ms | 3.5 ms | **2.4 ms** |
| of which the cache clean | 1.2 ms | 1.2 ms | **0.49 ms** |
| frames ending on a P core | 32 % | 32 % | **99.8 %** |

- **The panel is not what drops frames.** The interface sends one frame every
  tick (`intf fc` +59..+61 a second) throughout; the compositor produces
  52-57. The frames that are missing are the ones whose work crosses the
  period: `late` averages 7.5 ms and peaks at 11-12, the copy peaks at 3.3-5.4,
  and that sum is where a 33 ms cadence comes from.
- **The GPU was at its idle OPP** (index 2, 285 MHz) for the whole session
  because the HFI vote is sent once at GMU start and kgsl on Android re-sends
  it per submission. `gpuperf 13` at run time gives the top OPP and, by
  itself, 3.2x less GPU time per submission and +15 % frames; `0349` sends
  that vote from the first submission of the session, so nothing has to be
  asked for after a boot (`MONDRIAN GPU: active vote 13 (900 MHz) acked`).
  With the vote automatic and no ring command, the same swipe gives 55-58 fps.
  Index 13 in the *boot* vote does not come back to fastboot; the run-time vote
  does (`docs/MONDIAN_GPU.md`).
- **The scheduler treated all seven cores as equal**: `NO_ECORE`,
  `MAX_CPU_CLUSTERS 1` and `cluster-type` 0 in every ADT CPU node left
  `__ARM_AMP__` undefined, one `PSET_SMP`, and 68 % of frames finishing on an
  A510. `0347` declares the A510 cluster `CLUSTER_TYPE_E` and the A710/X2 one
  `CLUSTER_TYPE_P`, which halves the CPU cost of a frame and moves almost all
  of it to the P cores. This is the single largest win measured so far and it
  costs nothing at run time.
- **The copy is not what drops frames, measured, and the panel is a single
  full-canvas layer.** `mondrianfb_nocopy=5` skips the copy five seconds out of
  ten, and the same swipe in one boot gives 54-56 fps in the `copy` seconds
  against 41-59 in the `nocopy` ones -- no gain, more variance, and a worse
  `late`, because a panel that never changes breaks the pacing the UI keeps
  against it. `swap` records show why the copy can be 1:1: one layer,
  1440x3200, `bpr 5760` (exactly `width * 4`), and CoreAnimation alternating
  two canvas surfaces (`s2`/`s3`), so the canvas is already double-buffered and
  a full-frame copy at present reads a complete image. A sliced copy (the caller
  plus kernel threads) was written and does not boot -- the first frame it
  serves ends the boot -- so it is not in the tree.
- **Nothing waited for the submission that named the surface.** The GL
  interposer skips its `glFinish` (a full sync drops the display to about twenty
  swaps a second) and the driver never looked at the fence, so `swap()` could
  copy a canvas the GPU was still drawing. `mondrianfb_gpuwait` (`0350`)
  waits, bounded at 100 ms, on the fence the submission path already handed out;
  measured on the lock screen it costs `gpuwait avg 155-447 us` a frame -- the
  GPU had retired the frame in most of them -- and the swap rate is 59-61 with
  `late max` 4.0-4.4 ms. It is on by default (`mondrianfb_gpuwait=0` is the
  A/B): the panel copy must not read a surface the GPU is still drawing, and
  that is a drawing fault before it is a frame-rate question. The board's
  cmdline is 599 bytes, so the 22-byte override does not fit under the 607-byte
  ceiling: the A/B is a build with the default flipped, not an `EXTRA_ARGS`.
  Measured that way on 2026-11-22, with the same fourteen swipes in one boot
  each: 43-50 fps with the fence and `gpuwait avg 0.7-1.3 ms`, 41-51 fps with
  the default flipped and `gpuwait avg 0` -- the difference is the boot, not
  the wait, so the fence costs no frame rate. What limits the page swipe is the
  compositor's own frame time (9.3-18.9 ms, 400-830 GL calls, 75-139 draws),
  not the present path.
- **The display waits now, so the client stopped waiting too (`0405`).** The GL
  interposer decides at install time whether it must `glFinish` a frame
  (`display_waits()` in `tools/gpu/eagl.c`) by reading `MondrianWaitsForGPU`
  from `IOMobileFramebuffer`. Nothing published that property, so even with the
  fence on the client kept its own full sync. `0405` publishes it (an
  `OSBoolean`, `kOSBooleanTrue`: the kernel has no `kCFBooleanTrue`) while
  `mondrianfb_gpuwait` is on, and the interposer logs `a frame is waited for by
  the display's driver, not here`. Measured 2026-11-22, fourteen swipes:
  `waiting` in the `mondrian-gl: frame` line falls from 2.4-6.2 ms to 0.4-0.6 ms
  and `gpuwait avg` in the present from 0.7-1.3 ms to 65-211 us; the swap rate
  is 42-50 before and after, because the frame's 13-16 ms is CPU inside the GL
  calls, not a wait. The panel copy still cannot read a surface the GPU is
  drawing: the flush the interposer does with a zero-timeout fence hands the
  submission to the kernel first.
- **Corruption in the image is one layer's content, not the path to the glass.**
  Measured 2026-11-17 on the App Library, finger held still on the glass: the
  blurred backdrop is drawn sheared -- a sawtooth of black blocks and a blue
  gradient cut on a diagonal -- while the status-bar clock, the cards
  (`Suggestions`, `Utilities`) and the dock icons in the same frame are crisp.
  The ring at that moment reads `fps 0`, `touch 355/s`, `0 textures refilled
  from IOSurfaces`, `0 pictures copied out` and no GL error, and the frames
  before it carry the usual 629-676 calls and 109 draws. The corruption
  survives new frames (the clock advances 1:06 -> 1:07 with the backdrop still
  sheared) and it survives the finger being held, so it is redrawn, not
  retained.
  A pitch or stride error in the copy would shear the clock and the dock too and
  they are correct, so the canvas, the double buffer and the panel are not where
  it starts. The backdrop layer is a **blurred snapshot of the panel**, so
  anything painted on the panel while the snapshot is taken ends up in it,
  blurred and enlarged: see the console bullet below.
  The backdrop layers are also the only ones at the wrong resolution, measured
  with the walker below: `UIScreen` reports scale 3.000 (native 1440x3200) while
  `SBHomeScreenBackdropView` and `SBSearchBackdropView` sit at
  `contentsScale 1.00` with layer bounds 480x1066.7. **That is not the cause**:
  forcing them, and the nested `CABackdropLayer`'s own `scale`, to 3.00 at run
  time left the artifact exactly as it was, and the layer classes, frames and
  transforms are all as expected. Do not spend another boot on the scale.
  Re-measured 2026-11-22 on the image with `0351`/`0352`: the App Library's
  backdrop is a smooth blue gradient, no sawtooth and no black blocks, with the
  finger held still (`out/glitch-library-a.png`, `out/glitch-library-b.png`).
  `mondriangeom=1` runs the walker (`mondrian_effect_walk`): every visible
  window, each effect/backdrop view with frame, bounds, layer bounds,
  contentsScale, rasterizationScale and whether its transform is identity.
- **The kernel console was painting the log over a live UI; `0351` stops it.**
  Measured 2026-11-17: the bootstrap
  console (`osfmk/arm64/mondrian_early.c`) paints the tail of the log on the
  panel by default, and the ring counted **3.4 million characters painted in one
  session** -- about six 1440x32 lines a second -- on a boot whose UI was up.
  Two things make that visible rather than harmless: the console draws text
  *by position* over whatever the compositor put there, and `mondrian_early_scroll()`
  copies the frame buffer's own pixels up half a screen and fills the rows it
  frees with black. The compositor only repaints what changed, so the text, the
  shifted content and the black rows stay in the panel; the App Library's
  backdrop is a blurred snapshot of that panel (its clock, cards and dock are
  drawn crisp afterwards, so only the backdrop shows the damage). A panic
  that painted before the UI existed leaves `early_panicking` set, and from then
  on every line and every status row paints over the UI for the rest of the boot.
  `0351` gives the panel to the compositor at its first swap (the ring is fed
  before any quiet flag, so nothing is lost), stops a *recovered* copyin
  fault from painting six `KABORT` rows, and makes the status rows (`st …`,
  `SC …`, the console rate -- one of them a filled black band) follow the
  console off the panel; `mondrianfb_noconsole=0` restores all of it for a
  bring-up boot, and a panic still paints either way. Measured after it: the
  lock screen of a fresh boot has no console text and no bands at all, where the
  boot before it had six `KABORT` rows and two black bands.
  `0352` closes the other half, the fault the machine **survives** with no
  copyio recovery entry: `handle_kernel_abort()` printed its six rows and called
  `mondrian_early_panic_begin()` before it knew anything, and the `arm_fast_fault()`
  / `vm_fault()` below can still fix such a fault, after which the thread returns
  and the boot carries on with the panel taken -- measured 2026-11-18 as
  `KABORT esr 0x96000047 far 0xfffffe1f15edc000` on the glass of a boot that kept
  running, the lock screen answering no touch until a retry.
  `mondrian_early_panic_begin()` has no other caller, so that survived fault was
  the only case it served, and it is the one case that must not paint.
  Those numbers now go to the ring, `MONDRIAN KABORT: recovered|unrecovered
  esr … far … pc … lr … cpsr … x0 …`, and a fault that really panics still paints:
  `mondrian_early_fault()` writes its three rows with `hud_row_text()` directly,
  past `panel_text_allowed()`. Note for the next reader: `mondrian_early_reg()`
  writes with `putc` alone, so the old `KABORT` rows never reached the ring and no
  saved ring holds one -- a boot that shows them on the glass leaves no record
  after a reboot. Where the observed one comes from: its `lr`
  (`0xfffffe0007584a68`) resolves to `_mapping_free_prime_internal`, in the pmap
  pv-free path this board is documented to die in when the panel alias is torn
  out -- so the panel was being taken by a pmap fault, not by the UI.
  The fault has not reproduced since: three boots of the 0352 build and a
  `respring` (18 SpringBoard crash records, a lot of mappings freed and rebuilt)
  left zero `MONDRIAN KABORT` lines, so what is verified is the mechanism -- the
  only caller of `mondrian_early_panic_begin()` is gone -- not a boot that
  exercised it.
- **The `CRASH SpringBoard` records were this hook's own out-of-bounds read.**
  A record names `mh`, the **main executable**, and that binary
  (`CoreServices/SpringBoard.app/SpringBoard`) is only `0x98000` bytes: the hook
  is loaded right behind it, so `pc - mh = 0xa4b54` is not an offset in
  SpringBoard, it is `hook + 0xcb54`. Two things make that arithmetic safe
  instead of a guess: the hook prints its own base and size at load
  (`MONDRIAN UI: image0 <base> size <size> <path>`, added 2026-11-18), and the
  same dylib's `llvm-nm` names the function at that offset. Both records of one
  boot give the same `pc - mh`, and in the boot they came from the hook sat at
  `mh + 0x98000`: the site is `ldrb w12, [x11, #0x2]` in
  `mondrian_wall_inspect()`, the probe that prints `MONDRIAN WALL: pixel`.
  `places[]` there is written in full-panel coordinates (720x300, 720x1600,
  720x2900, 200x1600) and the probe runs on whatever image the wallpaper view
  holds -- measured once as **192x192**, where three of the four samples read up
  to 0.9 MB past the buffer, so the load lands in whatever is mapped after the
  allocation, which is the hole the record's `map before`/`map after` lines
  bracket. That is the intermittency: the same read crashes when the next page is
  not mapped and is silently accepted when it is. The `far`'s low bits are the
  arithmetic (`y * row + x * 4 + 2`), so treating them as an ivar offset was
  reading tea leaves.
  The fix skips a place outside the image and says so (`MONDRIAN WALL: pixel
  720,1600 outside 192x192`). The counts corroborate but do not prove it, because
  the read only crashed when the page after the buffer was unmapped: boots of the
  kernel before the fix left 0, 6, 12 or 18 records, and one of them left 0. What
  proves it is the skip: the three samples that were out of bounds on a 192x192
  image are now logged and not read, so the load cannot happen at all. And match
  the image by the record's own base, never by name: `dsc-image.py` takes the
  first cache image whose name matches, and SpringBoard.app, SpringBoard.framework
  and SpringBoardHome all do.
- **Which addresses a record carries, and which of them name anything.**
  `mondrian_crash_log()` prints run-time addresses plus `slide 0x…` and `mh 0x…`
  (its own comment: `unslid = pc - slide`), so a cache address is named by
  subtracting the slide and looking the result up; `pc - mh` is only useful for
  the main executable's own code. For a `SIGABRT` the `pc` names the abort, not
  the bug: read it as bytes and it is the return address after
  `mov x16, #328; svc #0x80; b.lo`, and 328 in `bsd/kern/syscalls.master` is
  `__pthread_kill` -- the thread sent itself `SIGABRT`, so the instruction after
  the syscall is where the signal was raised. Two processes aborting in the same
  library with the same `far` (`PhotosFileProvider` and `fileproviderd`, both
  `sig 6 code 0x0`) are running one shared assert, not corrupting one variable;
  the registers say which call, the ring's `exec`/`exit` lines say what the code
  was trying to start. `tools/dsc-va.py CACHE --slide 0x… ADDR…` does the whole
  lookup -- it finds the header by scanning back from the address, because the
  split cache has no single image table -- and `--disasm N` prints the code
  around it. Measured that way, the pair's backtrace is
  `__pthread_kill <- pthread_kill <- abort <- libc++abi ×5 <- CoreFoundation <-
  PlugInKit`, and `assetsd` plus the three speech plug-in hosts
  (`SiriTTSSynthesizer`, `KonaSynthesizer`, `MacinTalkAUSP`) share the same six
  frames before they diverge: four services running one libc++abi terminate
  path, which means an exception nobody caught, not a memory fault. Do not read
  the frames below `terminate` as a call chain -- measured, they land on function
  prologues, `bl` stubs and an address in DriverKit's half of the cache, because
  the frame-pointer walk has lost the stack by then. Naming the exception itself
  needs code inside the process, and `mondrian_ui_hook` injects the hook into
  backboardd and SpringBoard only (`mondrian_ui_hook=6`), so no probe of ours
  sees these services without widening that mask -- which puts our code inside
  the very process being measured.
- **The exception behind the abort family, named.** Measured 2026-11-18 with a
  probe injected into the services (`mondrian_ui_probe=1`, `0353`): fileproviderd
  raises

  ```
  NSInvalidArgumentException: *** -[NSFileManager createDirectoryAtURL:
  withIntermediateDirectories:attributes:error:]: URL is nil
  ```

  and nobody catches it, so it reaches `std::terminate` (the type the C++
  handler reads is `NSException`) and aborts. That is the shape of the family in
  one sentence -- a path that resolved to nil, treated as fatal -- and it is
  measured for this process, not for all five: assetsd never constructs an
  `NSException` under the same probe (see below). The probe also rules out two
  guesses: `com.apple.pluginkit.pkd` answers `bootstrap_look_up` with 0 (the
  broker is registered) and `containermanagerd` has its own log in the root
  showing it starts and finishes its first-boot cleanup, so neither is missing
  from the root.

  How it was read, because the loop is cheap and worth reusing: the hook only
  needs one `wfile` of `out/gpu/mondrian-ui-hook.dylib` to
  `/private/var/vm/mondrian-ui-hook.dylib` plus a `respring`; the services take
  the new copy at their next exec, so an iteration costs a build and about two
  minutes, not a kernel build and a boot. `glblob=1` rewrites that copy from the
  kernel's blob at mount, so after a reboot the delivered dylib must be sent
  again (or the kernel rebuilt) before the probe is armed. The injection itself
  is armed by a file too -- `/private/var/vm/mondrian-probe` holding something
  other than `0`, the same existence check the kernel already does for the dylib
  -- so instrumenting a service no longer needs the boot argument
  `mondrian_ui_probe=1` and therefore no longer needs a boot at all: measure, then
  write that file, and the next exec of a target is instrumented.

  What worked was hooking the exception
  at construction -- `+[NSException exceptionWithName:reason:userInfo:]` and
  `-[NSException initWithName:reason:userInfo:]` -- because CoreFoundation
  builds and throws it itself, so `-[NSException raise]`, the objc uncaught
  handler and `std::terminate`'s previous handler all miss it.

  Two traps in that probe, both measured: a hook that recurses changes how the
  process dies (the XPC interposer below did exactly that, so a `sig 11` in the
  guard page is evidence about the hook first and the process second), and calling
  the handler that `std::set_terminate` returns branches to a pointer that is not
  callable here (`pc 0xffffffffa7f9aa80`). The reason string is still valid
  because the exception is raised, and printed, before either of those.
- **A mobile-uid process resolves every container the appex needs, so the nil
  URL is not a missing container service.** Measured 2026-11-18 from SpringBoard
  (uid 501, the appex's own uid) with the URL probe (`/private/var/vm/mondrian-urltest`
  holding something other than `0`, then a respring): `group.com.apple.
  mobileslideshow.PhotosFileProvider` ->
  `/private/var/mobile/Containers/Shared/AppGroup/61F74B4E-…`, `group.com.apple.
  tipsnext` -> its own AppGroup, `NSHomeDirectory()` -> `/var/mobile`, and
  `URLsForDirectory:inDomains:` answers for Documents, Library, Caches and
  Application Support. That refutes the earlier guess that the nil URL is the
  group container waiting for `containermanagerd`: the service is still never
  exec'd (0 of 2870 `exec` lines, `bootstrap_look_up` answers 0, and this root
  has no `launchctl` at all -- `posix_spawn("/bin/launchctl")` returns `ENOENT`
  -- so asking launchd about a job means its private job API), and the lookups
  work without it. Nor is it on the path that opens Photos: tapping Photos
  starts no `fileproviderd` and no `photolibraryd`, only `assetsd`, which dies
  30 times in the same boot. Absence in an image proves nothing either: the root
  ships 129 app data containers and `com.apple.Preferences` is not one of them,
  yet Settings draws, so a container appears the first time an app asks for
  one.
- **`-URLForDirectory:inDomains:appropriateForURL:create:error:` is not on this
  Foundation, and calling it anyway aborts the caller.** `respondsToSelector:`
  says 0 and `class_getInstanceMethod` agrees, yet a probe that called it
  directly killed SpringBoard 20 times in a row (`sig 6`, the same
  `__pthread_kill <- abort` trace as the services). That is what made the panel
  go black between taps and read as "Photos draws nothing": the process drawing
  it had died. Use `URLsForDirectory:inDomains:`, which is there, and ask
  `respondsToSelector:` before every call into Foundation.
- **assetsd's guard-page death was the hook's own XPC interposer, and the
  exception was never in the way.** The dylib interposes
  `xpc_connection_create_mach_service` and asked `dlsym(RTLD_NEXT)` for the
  original, which resolves to the *replacement*: the first call recursed into
  itself, 0x140 of stack per level, until the guard page (`far = sp + 0x100`,
  `prot 0/7`, `bt` repeating one return address). `pc - mh` puts the fault at
  the interposer's second instruction, and the same trap was already paid for in
  `sandbox_container_path_for_pid` -- a `dlsym` on an interposed symbol cannot
  reach the definition. Taking the original from the `__interpose` tuple's
  second field fixes it, and with the fix assetsd dies `sig 6` again, which is
  the real abort. Reading pc against each process's own image table is what
  named it: the table is printed at exec by `/private/var/vm/mondrian-images`,
  `_dyld_get_image_header` already returns the slid address (adding
  `_dyld_get_image_vmaddr_slide` doubles the slide and reads nothing), and only
  `__TEXT` gives a usable range (a shared-cache segment at vmaddr 0 turns a
  segment union into a base in the middle of nowhere).
- **The exception is `NSInternalInconsistencyException`, and its reason names
  the wall: `assetsd requires TCCPhotosService access`.** It is read at throw
  time, not in the uncaught handler: the handler runs with 0x100 bytes of stack
  above the guard page, `-reason` faults there, and the report collapses to
  `reason ns 2 code 0xb: (none)`. Interposing `objc_exception_throw` (switch
  `/private/var/vm/mondrian-throw`) prints class, name, reason and a
  frame-pointer trace while the stack is intact, and that trace is the same one
  the image's 25 `assetsd-*.ips` reports carry:

  ```
  MONDRIAN THROW[555]: NSInternalInconsistencyException
     reason assetsd requires TCCPhotosService access
     #0 assetsd+0x162f0   #1 PhotoLibraryServicesCore+0x85250
     #2 PhotoLibraryServicesCore+0x85910   #3 Foundation+0x9de58
  ```

  So those reports are this build's, not an older one, and the failure predates
  the filesystem work.
- **The reason is decided by entitlements the port never attaches.** On a real
  device `assetsd` carries `com.apple.private.tcc.allow = [kTCCServicePhotos]`
  and TCC never prompts it; the image's own signature agrees (SuperBlob slot 5,
  5635 bytes of XML, `magic 0xfade7171`, with the same key). But
  `csops(CS_OPS_ENTITLEMENTS_BLOB)` answers `0` -- "no entitlements object" --
  in *every* process with the hook, SpringBoard included, and a `0` here is not
  an error: `proc_csops` returns it without setting one when
  `csblob_os_entitlements_get()` is NULL. `mondrian_amfi_vnode_check_signature`
  (`xnu 0030`) attaches them only when `cs_blob != cs_blob->csb_ro_addr`, and
  prints nothing when it skips, so the loop from blob to process is where the
  next measurement goes. That is also why nothing caught this earlier: the
  sandbox stand-in (`xnu 0043`) grants every privilege without asking, so only
  a userland consumer of entitlements -- TCC -- could notice. `mondrian-tccok`
  does not help, and neither `TCCAccessPreflight` nor
  `TCCAccessCheckAuditToken` is ever called by assetsd: it links
  `TCC.framework` but imports no `TCCAccess*` symbol.
- **Measured 2026-11-19: the blob reaches the process.** `0367` prints the blob
  `CS_OPS_ENTITLEMENTS_BLOB` looked at, and with `/private/var/vm/mondrian-images`
  armed, `assetsd` answers `5643 bytes magic 0xfade7171 tcc.allow yes photos
  yes`; `SecTask` gives the same `kTCCServicePhotos` and TCC preflight answers 1.
  The old `0` was the blob lookup, not the signature. `assetsd` still aborts
  `sig 6`, now in an uncaught C++ exception (the trace ends in `libc++abi`
  `terminate`); a boot without `mondrian-probe` shows the same crash at the same
  pc, so the hook is not the cause.
- **A TCC preflight in the hook's constructor can hang a daemon and the whole
  UI.** Measured 2026-11-21: `iconservicesagent`'s constructor sat in the real
  `TCCAccessPreflight` (the status probe's `mondrian_tcc_ask`) -> synchronous
  XPC to `tccd`, which never answered for that process. The daemon never
  reached its own main, `lsd`'s only worker waited forever on the IconServices
  call, and SpringBoard's main thread waited on the `_LSDatabase` lock -- the
  panel never drew. Killing `tccd` does not clear it (the TCC client retries
  the synchronous call); the probe is now behind
  `/private/var/vm/mondrian-tccs`, so no boot pays for it.
- **A hook change is only in the kernel when the kernel build rebuilds it.**
  `tools/wsl/build-kernel.sh` embeds `out/gpu/mondrian-ui-hook.dylib` when the
  file exists and never rebuilt it from `tools/mondrian-ui-hook.m`, so a kernel
  built after a hook edit carried the previous copy: on 2026-11-18 a probe added
  to the hook was absent from a fresh boot and read as a probe that never fires.
  The build now rebuilds the hook when the source is newer. The `/private/var/vm`
  copy is written by `glblob=1` at boot and answers `-> 30` (`EROFS`) while the
  root is still read-only, then retries; until that write lands, execs load
  whatever the file held from the previous boot, so compare sizes before
  believing a new hook is running.
- **The appex's death now has a message, and it is not the nil URL.** Measured
  2026-11-18 with the probe in mode 3 (`mondrian-exc` holding `3`: exception
  handlers, no URL resolvers), on the first `exec PhotosFileProvider` of a boot:

  ```
  MONDRIAN EXC[289]: init name   NSInternalInconsistencyException
  MONDRIAN EXC[289]: init reason plugin has invalid sandbox or container:
                                 error 2 path ?
  MONDRIAN EXC[289]: terminate NSException
  ```

  `error 2` is `ENOENT` and the path is literally unknown, so the appex is being
  told it has no container to be sandboxed with. That is a different failure from
  the `createDirectoryAtURL: URL is nil` fileproviderd raised: this one happens
  before the appex runs any of its own code. Seeding a container by hand for
  `com.apple.mobileslideshow` (directory tree plus the metadata plist an existing
  container carries, written by SpringBoard as uid 501) does not change the
  message, so libcontainer needs more than a directory with metadata to answer.
  Nor does the container manager add one: with it running, the directory holds
  130 containers, 3 of them photo-flavoured, and the only
  `com.apple.mobileslideshow` is the seeded `8F2B1C64-...`, so the daemon is not
  creating one for Photos either.
- **launchd was skipping the container manager because of its job plist.**
  Replacing `/System/Library/LaunchDaemons/com.apple.containermanagerd.plist`
  with `tools/launchd/com.apple.containermanagerd.plist` -- the same program and
  Mach services, without the `#IfFeatureFlagEnabled`/`#Then`/`#Else` dicts inside
  `ProgramArguments` and without the `_PanicOnCrash` dictionary -- makes launchd
  start it: `exec containermanagerd` appears in the next boot, the first time on
  this port. The appex still raises `plugin has invalid sandbox or container`
  with the daemon running and `KeepAlive` keeping it up, so that message is not
  waiting on the daemon either. Install the job with `wfile` and reboot; launchd
  reads that directory only at boot.
- **With the container manager running, `assetsd` starts -- and its uncaught
  exception is what blocks Photos.** Measured 2026-11-18 on the same root: before
  the job above was installed no `exec assetsd` appears in a boot at all; after it,
  `assetsd` execs and dies within seconds, 18 times in half a minute, each one
  `status 0xb` (SIGSEGV) with no `NSException` constructed, so the photo library
  is never there when Photos asks. The image itself carries **25 identical
  `assetsd-*.ips` reports** (2026-10-27/28; the HFS reader in `tools/hfs-audit.py`
  copies them out of the image):
  `EXC_CRASH`/`SIGABRT` after `std::terminate`, with `lastExceptionBacktrace`
  `objc_exception_throw` <- `assetsd+0x162f0` <-
  `-[PLLibraryServicesOperation _runOperationBlock:]` <- `-[NSBlockOperation main]`
  <- dispatch. So an Objective-C exception is thrown from inside a library
  services operation and nothing on that path catches it: this is the blocker for
  Photos, it predates the filesystem work, and it is not the sandbox query the
  appex raises. Today's throw-time trace reproduces that backtrace exactly
  (`assetsd+0x162f0`, `PhotoLibraryServicesCore+0x85250`), so the offsets do
  name this build's line; the reason is read at throw time, not from the
  reports.
- **A black capture with only a battery icon is the panel off.** Measured
  2026-11-18: `usb-ring.py key 116` is the power button, so using it to "wake"
  the phone turns the display off, and the next `screen` comes back black with
  the battery and the home indicator -- which reads exactly like an app drawing
  black. Wake with a tap or a swipe, and check the capture for the time in the
  status bar before concluding anything about what an app draws. Photos' own
  blank state is white with the status bar, not black.
- **A tap opens the appex, but only the launch that starts the app.** Measured
  2026-11-18: with Photos not running, tapping the icon starts `MobileSlideShow`
  and then `exec PhotosFileProvider` right after the touch (pids 494, 368, 319),
  which dies in the PlugInKit check below. Once it has died, tapping the icon
  again only brings the app's blank window back; the extension is not requested
  a second time. A `respring` did not restore the request in one measured pass
  (the app then opened with no new `exec`), so a fresh app launch is the trigger
  and a boot is the reliable way to get one.
- **The appex does have a container; the query for it is what fails.** Measured
  2026-11-18 inside the appex: its bundle identifier is
  `com.apple.mobileslideshow.PhotosFileProvider`, `HOME` and `NSHomeDirectory()`
  are `/var/mobile/Containers/Data/PluginKitPlugin/9702DC55-...`, and that tree
  exists with 414 entries (a plug-in gets a container under `PluginKitPlugin`,
  not under `Application`, which is why seeding an app container changed
  nothing). `sandbox_container_path_for_pid(getpid(), ...)` returns `-1` with an
  empty buffer, and `0043` explains it: the sandbox stand-in answers **ENOENT**
  to operation 4 (container path), 5 and 6 (extension issue/consume) and 0x43.
  `launchd op 4` appears in the ring too, so this is not specific to the appex.
  Error 2 is the exception's own number, so the message is that query failing.
- **Request 4 now answers, and a plug-in takes the path.** Measured 2026-11-18
  with `0354`: the stand-in scans the target's stack for `CFFIXED_USER_HOME=`
  and copies it back, logging `MONDRIAN Sandbox: <proc> container <path>`. Two
  different extensions received theirs on their own, `SiriTTSSynthesizer` and
  `MacinTalkAUSP`, both under `Data/PluginKitPlugin/<uuid>`. A process without
  the variable keeps `ENOENT` (0043's answer) instead of success with the buffer
  untouched: `launchd` asks about processes that have no container, and telling
  it they do hands it whatever the buffer held.
- **The appex's message is PlugInKit's, and its caller is in the cache.** The
  string sits at PlugInKit `+0x25697`, between
  `-[PKService launchContainingApplicationForPlugInNamed:]` and `missing data key
  in reply`, so the failure is the plug-in launch handshake, not the sandbox
  layer. The hook prints the raising stack as `image+0x...`; the frames land at
  `PlugInKit+0x18d5c`, `+0x4de0`, `+0x17f44`, `+0x5998`, `+0x4d44`, which are
  offsets inside the cache image (base `0x1aaf21000`), and `tools/dsc-va.py`
  names the image from them. The imported calls in those frames point into the
  stub region of the *main* cache file, which is truncated on this workstation
  (`nowhere (below every mapping)`), so the callee has to be named by hooking it,
  not by reading it.
- **The App Library's background is a capture nobody fills.** Measured
  2026-11-17: the library's background is one full-screen quad (program 21,
  blend off) over a material that asks the window server to capture the wallpaper
  group (`MTMaterialLayer`, `groupName` `WallpaperCaptureGroup`). On this port
  that capture is an empty surface, so the glass shows its memory: black on a
  fresh boot, and fine vertical stripes -- `(165,165)` then `(8,8)` per four
  panel pixels -- when the memory held something. A picture inserted behind the
  home screen does not show: the quad is drawn above it.
  The picture the backdrop does receive arrives with the wrong label: a colour
  bitmap four bytes a pixel (`f47c5b`, `68a4d9` at the sampled points) whose
  colour space says monochrome, which CoreAnimation hands to the GPU one byte a
  pixel. That mismatch turns any picture into the same stripes, so both ends are
  fixed in `tools/mondrian-ui-hook.m`: `mondrian_wall_relabel` gives such a
  bitmap its real colour space, and `mondrian_layer_set_contents` applies it to
  the pictures the UI sets.
  What the library shows today is drawn, not captured: the wallpaper is a still
  picture generated in the hook (720x1600 gradient), painted as the first
  sublayer of `SBHLibraryPodFolderView` (dimmed) and of `SBRootFolderView` (full
  strength), and refreshed every two seconds because the views are rebuilt.
  Measured on the glass: the library is a smooth gradient with no stripes and no
  black. Files `/private/var/vm/mondrian-nolibrary` or `-nowallpaper` holding `0`
  turn either one off, for an A/B with no build and no boot.
  Not worth repeating: setting `allowsInPlaceFiltering`, `allowsSubstituteColor`
  and `disablesOccludedBackdropBlurs` to `NO` on every backdrop layer turns the
  grey into black with a white blob; hiding `SBHomeScreenBackdropView` (the only
  `*Backdrop*` in `SBHomeScreenView`) leaves the stripes.
- **The App Library's cards are drawn by the port.** Measured 2026-11-18 with the
  card dump (`/private/var/vm/mondrian-cards`, off at `0`): every card is an
  `_SBHLibraryPodIconView` 170x184 in `_SBHLibraryPodIconListView` with **one**
  child, an `SBFTouchPassThroughView` of the same size, two sublayers, no
  `MTMaterialView` anywhere and no `backgroundColor` on any of them. So the grey
  square is the card layer's own `contents`, and on three of the four cards there
  is none -- which is why they showed their tiles on bare wallpaper.
  The model is a chain: the card's `icon` is an `SBHLibraryPodCategoryIcon` whose
  only accessor is `-category`, and `SBHLibraryCategory -icons` returned one to
  four `SBApplicationIcon`s. `tools/mondrian-ui-hook.m` composes those into one
  bitmap (`mondrian_card_picture`, tile clip `CGPathCreateWithRoundedRect` at
  0.2237 of the tile, or they come out as squares) and hangs it on the card as a
  sublayer of a card layer it owns: `backgroundColor` 82/93/107 at 0.97, read off
  the one card that drew itself, `cornerRadius` 0.16 of the side, `masksToBounds`.
  Verified on the glass: four cards each with their material and their icons,
  SpringBoard's pid unchanged for 30 s with the library displayed.
  The pass is switched by `/private/var/vm/mondrian-cardspaint` (on unless the
  file holds `0`). It was not the source of the `CRASH SpringBoard` records;
  the section below has what those were.
  **Do not paint the card into the tiles' bitmap.** That version (one bitmap with
  a filled rounded rect under the tiles) is the one whose boots crash-looped
  SpringBoard the moment the library opened -- pid changing every few seconds,
  `CRASH SpringBoard` at a wild address. Tiles-only and separate-layer both ran
  with a stable pid in the same session. Correlation, not proof: keep the card a
  layer of its own, which is also what iOS does.
- **`fps 0` means nothing was presented that second, not that the UI is dead.**
  Measured 2026-11-18: `MONDRIAN FB: fps 0` and `panel 0/60 sampled ticks
  changed` both read while the phone was responsive with the library on the
  glass, because a still screen produces no frames at all. Read the meter while
  the screen moves: two drag windows between pages reported `fps 49, 60, 45` and
  `fps 55, 52, 46, 44, 46` second by second, and the per-tick histogram in one of
  them `tick rec0 14 rec1 44 rec2 2` -- 46 of 60 ticks carried a frame, which is
  the number to compare against 60. Measured again 2026-11-18 on a steady boot
  (SpringBoard pid unchanged) with a sustained horizontal drag: `fps 47, 48, 49,
  50, 51, 54, 59`, `present 46 to 60/s drop 0` and `panel 46/60 … 59/60 sampled
  ticks changed`, with `copy avg 2.0 to 2.3 ms` per frame.
  The CoreAnimation counters are **not** a frame meter: `ca begin 0 commit 0 slow
  0 display 0 loop 20 in 1 s` was measured while that dragging was happening.
  `+[CATransaction begin]`/`+commit` and `-[CALayer displayIfNeeded]` are not on
  the path CoreAnimation takes internally; `loop` only proves the main run loop
  is being serviced. Use `/private/var/vm/mondrian-ca` (a file, `0` turns it off)
  for the run-loop number and the framebuffer meter for frames.
  The dump is armed by writing a number into `/private/var/vm/mondrian-deep` (a
  new number buys one dump, four a process) and read out of the ring.
- **Which apps open, and what they draw.** Measured 2026-11-18 on the
  `04:27:29` kernel, each app launched from its icon and left eight seconds:
  **Settings** draws its whole list -- title, Sign in, Airplane Mode, Wi-Fi
  (Off), Notifications, Sounds, Focus, Screen Time, General, Control Center,
  Display & Brightness, Home Screen, Accessibility, Wallpaper, Siri & Search,
  Passcode, Emergency SOS, Exposure Notifications, Battery; **Messages** draws
  the "Shared with You" welcome with its illustration and blue OK button;
  **Safari** draws its start page -- Favorites (Apple, Bing, Google, Yahoo),
  search field, toolbar. All three spawn (`exec MobileSMS`, `exec MobileSafari`)
  and composite real content, so LaunchServices, the icon model, the graphics
  stack and the fonts are all working. What comes up blank comes up blank for a
  reason of its own: **Phone** draws only the status bar and home indicator (no
  telephony stack), **Photos** does the same (its library services abort, below),
  and the **App Store** stops at `LOADING` because it needs the network. So a
  black screen after a tap is not one failure: read the ring's `exec` line to
  tell "never launched" from "launched and had nothing to draw".
- **The first-party apps are installed by the restore, not by the filesystem.**
  This root is built from the IPSW's disk images, so the apps iOS keeps staged
  are still staged: `/Applications` carries the service bundles plus Photos,
  Settings, Safari, App Store, Messages and Phone, while Notes, Books, Health,
  Reminders, Podcasts, TV, Files, Maps, Mail, Weather, Music, Calendar, Wallet,
  Shortcuts and 20 more sit **complete, executable included**, in
  `/private/var/staged_system_apps`, with their icons in
  `/System/Library/AppPlaceholders`. `installd`'s own log from the image build
  (2026-10-27) records `System App Migration is complete` without adding them,
  and `MISystemAppMigrator` does not run again. Hard-linking the 32 bundles into
  `/Applications` (3 840 files; the staged copies stay) is not an install: the
  App Library showed four categories in the boot that followed, but SpringBoard
  rewrote `IconState.plist` without the added bundle ids and the page kept its
  four icons. The gate is the installation record (`MISystemAppStateWrapper`
  and LaunchServices' map), so the fix is to run or seed the migrator
  (`/System/Library/DataClassMigrators/SystemAppMigrator.migrator`), not to put
  files under `/Applications`.
  **Measured 2026-12-15: DataMigration does not finish here, and the
  migrator never installs.** Removing `LastSystemVersion` from
  `/private/var/mobile/Library/Preferences/com.apple.migration.plist` (the
  seed `ios-root-tweaks.py` writes) opens the gate and the progress bar
  runs. On the first run `MISystemAppMigrator` emptied
  `/private/var/staged_system_apps` (valence 32 to 0) while
  `/Applications` kept valence 143 and the App Library still listed only
  the six preinstalled apps. With only Calculator restored to staged, two
  further runs left it staged and untouched for about 110 minutes at a
  full progress bar, and `LastSystemVersion` was never written back: the
  migration does not complete on this port, so whether the migrator
  capability-skips every app or simply never gets scheduled is still open.
  Parsing the phone's unified-log store (49 Persist `.tracev3` files with
  the Mandiant parser) shows the datamigrator and plugin wrapper spawning
  but their own messages are DSC shared strings, unresolved offline. The
  string blobs live on the phone in `/private/var/db/uuidtext/dsc/` (287
  files, about 1.3 MB each); a blob's filename is its descriptor UUID
  with the last byte XORed by 0xFF (measured on the blobs in the host
  image), but no blob under the computed names for datamigrator,
  migrationpluginwrapper, installd or MobileInstallation exists there.
  Disassembling `MICapabilitiesManager checkCapabilities:withOptions:error:`
  (InstalledContentLibrary, resolved via the DSC symbols cache) shows a
  per-capability loop: an installation-blacklist check first, then for
  each required capability a device-value lookup (a C call with the
  capability string and a null second argument) compared for equality
  with the required value into a mismatches dictionary. The lookup is
  `MGCopyAnswer(capability, NULL)` (trampoline in libMobileGestalt,
  followed through the DSC), and measured live through a temporary
  SpringBoard hook probe on 2026-12-15 it answers true for `arm64`,
  `bluetooth`, `telephony`, `accelerometer`, `gyroscope`, `gps`, `wifi`,
  `microphone` and `arkit`, false for `nfc`, and null for `wlan` and
  `camera`: every staged app requires only `arm64` (Measure also
  `arkit`), so the capability check passes here and is not why nothing
  installs. Seeding alone does not fix it either (measured 2026-12-15):
  with Calculator copied into `/Applications` and
  `SystemAppInstallState.plist` in installd's MobileInstallation
  directory recording it and the six preinstalled apps as state 1, the
  file survives reboot untouched but Calculator appears nowhere -- the
  missing piece is the LaunchServices/container registration a real
  installd install creates. Driving that install directly also does
  nothing (measured 2026-12-15): a temporary SpringBoard hook probe
  called `MIInstallerClient installURL:identity:targetingDomain:2`
  on the staged Calculator and completed with no error, yet created no
  journal entry, no container and no icon even after a reboot. The IX
  route is equally stuck (same day): a global RestoringDemoted
  coordinator for Calculator already exists (creator SystemAppMigrator,
  from the aborted migrations), process-scoped creation conflicts with
  its scope, cancel from SpringBoard fails to connect to
  installcoordinationd, and reusing that coordinator -- importance,
  empty ODR promises, transfer promise fulfilled -- creates no journal
  entry and no icon either. Deleting its persisted seed
  (`.../systemgroup.com.apple.installcoordinationd/Library/InstallCoordination/Coordinators/com.apple.calculator_P.plist`,
  valence 32 to 31) unblocks creation: a fresh process-scoped
  Initiating coordinator accepts importance, empty ODR promises and a
  completed transfer promise with no error, yet still writes no journal
  entry and shows no icon -- the migrator's own install-options and
  observer steps, skipped there, are apparently load-bearing. Adding
  them does not change the outcome (measured 2026-12-15): with a real
  observer registered, the placeholder promise created and completed,
  install options set (`setInstallTargetType:1`, `setLsInstallType:6`,
  `setSystemAppInstall:YES`, `setPerformAPFSClone:NO`) and the transfer
  promise fulfilled, every step returns no error yet no journal entry,
  container or icon appears -- the daemon appears to ignore installs
  from this process context entirely. From containermanagerd (root,
  hook mask bit 1, measured 2026-12-16) the same flow cannot even
  connect to installcoordinationd (NSCocoa 4097). From the migrator's
  own context (hook mask bit 0x2000, patch 0623: the image name is
  `com.apple.migrationpluginwrapper`, so the match takes the suffix
  after the dot and logs it) the daemon does act, and the measured
  sequence is now complete (2026-12-16): the migrator parks Calculator
  in a global RestoringDemoted job (IX code 46 blocks process-scoped
  creation; that flow only installs a demoted placeholder -- a user-data
  promise, no asset transfer -- so cancel it with
  `cancelForReason:client:error:`), then runs install-or-update
  (Initiating coordinator, placeholder install type 6, transfer promise
  over the staged bundle, install options target type 1 / LS type 6 /
  system-app install / no APFS clone, transfer complete). With the full
  observer protocol registered from the start, the first synchronous
  setter after registration deadlocks (at `setInitialODR`, at the
  placeholder factory, from a bare thread and from the main queue
  alike); complete every setter under a minimal observer first, then
  swap in the full observer (the `coordinatorShouldBegin*` gatekeepers)
  and the daemon executes. Execution then fails at the daemon's rename
  of the staged bundle into its PromiseStaging directory with EACCES:
  the image-created `staged_system_apps` tree is root-owned and the
  daemon is not. Making it world-writable from containermanagerd fixes
  the rename -- the migrator then moves the bundle itself and staged
  empties -- but installd still never installs: no journal entry, no
  app container, no icon (Calculator absent from App Library's
  Utilities, measured 2026-12-16). The remaining wall is inside
  installd's hop, not IX. Unified logs now resolve the wrapper side
  (measured 2026-12-16): fetching the phone's main DSC string blob
  (4301 ranges; the InstallCoordination and MobileInstallation entries
  live in it, not in per-library uuidtext) and re-parsing shows every
  DataMigration boot's wrapper failing to delete the staged bundle
  entry by entry -- `_removefile_error_callback: removefile hit error
  for /private/var/staged_system_apps/Calculator.app/... : Permission
  denied` (183 times per boot, root-owned tree vs the wrapper's user).
  No rename or PromiseStaging line exists in the daemon logs at any
  level (the failure returns over XPC only), and installd's own lines
  still sit in the unfetched subcache blobs. Restoring the complete
  staged bundle (18 files plus the 41 empty `.lproj` directories; the
  migrator-moved copy in PromiseStaging is already gone -- 521 staging
  dirs scanned, no `Calculator.app` among them) and opening the gate
  again does not make the migrator install it either: the bar advances
  to ~97% over ~27 minutes while staged, journal and PromiseStaging
  stay untouched (measured 2026-12-16). The job the daemon executed in
  December was the probe's, not the migrator's. Re-running that probe
  with the complete bundle restored executes the same way
  (2026-12-16): `staged_system_apps` measures mode 0777 uid 501 and
  chmod succeeds, yet the daemon's rename still fails EACCES when our
  job gets there first -- and when the migrator's own job gets there
  first (its CreatingProcess coordinator) it consumes the staged
  bundle itself (staged empties, one new PromiseStaging dir while the
  job runs, then the staging copy is deleted with the job). Either way
  installd shows nothing: no journal entry at any poll, no app
  container, no icon after reboot (Utilities unchanged). Tracing from
  inside both daemons (patch 0627: hook bits 0x4000/0x8000, mask
  60703) shows the hop itself (2026-12-16): installcoordinationd's
  `IXFileManager _moveItemAtURL:...` moves ~880 PromiseStaging entries
  in 8 minutes, every one succeeding, and its `MIInstallerClient`
  never runs: the only install entry point there is
  `installURL:identity:targetingDomain:withOptions:returningResultInfo:completion:`
  (`v60@0:8@16@24Q32@40B48@?52`, void, domain Q, options, BOOL, block;
  the `options:` spelling does not exist on the class), and it is
  called zero times. The migrator's own CreatingProcess coordinator
  owns the job (the probe's request gets IX code 46), consumes the
  staged bundle and leaves the daemon moving its staging pieces, so
  the stall is before any installd call. The daemon binary itself
  (`InstallCoordination.framework/Support/installcoordinationd`, 897 KB)
  has `IXSCoordinatedAppInstall` with the phase methods
  (`_onQueue_acquireAssertionAndDoInstall`, `_onQueue_doInstall`,
  `_onQueue_installPlaceholder`,
  `_limitedConcurrency_installApplication:isPlaceholder:options:retries:error:`,
  `_finishAppInstallAtURL:result:recordPromise:error:`,
  `_onQueue_fireObserversForClient:`, `IXSTerminationAssertion`).
  Hooking those inside the daemon on a plain DM boot (no probe) shows
  only `_onQueue_updateLoadingProgress` (66 enters) and
  `_onQueue_fireObserversForClient:` (33) across four coordinators over
  four minutes; no coordinator ever enters an assertion, doInstall,
  installPlaceholder, installApplication or finish method. The staged
  bundle stays untouched (valence 1), PromiseStaging gains three dirs,
  the journal stays 0: the migrator's own job never gets past the
  loading phase, so the daemon never attempts the install. The client
  side is NOT what is missing (measured 2026-12-16 with the same
  wrappers in migrationpluginwrapper): the migrator itself runs the
  whole coordinator setup for the first app (Calculator) -- setObserver,
  importance 3, initial ODR promises, two completed transfer promises
  for placeholder pieces, setPlaceholderPromise, placeholder config
  complete, a transfer promise over the staged bundle, setAppAssetPromise
  (YES), setInstallOptions (YES), setComplete:YES on that transfer
  promise -- then releases the coordinator (setObserver:nil); it goes on
  to create 33 placeholder coordinators and 197 transfer promises for
  the other staged apps. So the daemon receives complete promises and
  still spins in loading progress. The daemon binary answers why
  (measured 2026-12-16): `-[IXSCoordinatedAppInstall state]` returns
  WaitingForFirstUnlock (2) whenever `_MKBDeviceUnlockedSinceBoot()`
  is not 1, and `_onQueue_checkState` does nothing for state 2, so no
  coordinator reaches acquireAssertion/installPlaceholder/doInstall.
  The phone's unified log shows that call answering `unlocked:NO` on
  every boot: `0392` split the ss flags (0x6) from sls (3) for the DER
  device state but left `kAKSGetLockState` returning sls, whose bit 2
  is clear. `0628` returns the ss flags from selector 7 again. With it
  (measured 2026-12-16) every coordinator leaves state 2 and reaches
  `installPlaceholder`; `MIInstallerClient installApplication` then
  fails staging every app with `MIInstallerErrorDomain 107/4 Failed to
  clonefile .../Icon.png`: the staging copy is clonefile-only (APFS),
  the data volume is HFS+, and the copy runs in
  `com.apple.MobileInstallationHelperService`, a separate pid that did
  not carry the hook. `0629` injects the hook there under the installd
  bit (the mask must also carry 0x1 for containermanagerd, 0x4000 for
  installd and the helper, and 0x8000 for installcoordinationd). The
  hook then makes the HFS+ copy path work: it chowns the staged tree
  from containermanagerd, replaces MIFileManager's clone-mode
  `_stageURLByCopying` with a recursive copy, and forces
  `_copyItemAtURL:...alwaysClone:NO`; the libc interposes for clonefile
  and copyfile never fire because the shared-cache binds skip them.
  With the fixed `installApplication` return type (id, not BOOL; the
  wrong one broke every coordinator) Calculator completes the whole
  flow (measured 2026-12-16): doInstall, installApplication ph=0 ->
  LSRecordPromise, finishAppInstall result=1, state 27, and its bundle
  lands full in
  `/private/var/containers/Bundle/Application/813819CA-.../Calculator.app`
  (Mach-O Calculator, Info.plist, Assets.car, PkgInfo); the App Library
  Utilities icon draws and the app launches. `/Applications/Calculator.app`
  itself is only the placeholder skeleton (41 empty `.lproj` plus
  `_CodeSignature`, valence 42). The same flow then installed all 31
  remaining staged apps on the migration boot (measured 2026-12-16):
  `finishAppInstall` 31 with `result=1`, `doInstall` 31, 0 failures, and
  the staged set is empty; all 32 stock apps are installed and Calculator
  launches. `0630` makes the ring's `wfile` accept spaces in the path and
  restored the 51 spaced-name staged files (`DONE bad=0`). Do not open the
  gate on a flashed root: it can consume the staged bundles without
  installing, and the remaining copies live only in the host image.
- **Wallpapers set and render; the Settings previews do not (measured
  2026-12-15).** Settings > Wallpaper opens, the gallery lists every
  collection from `/Library/Wallpaper` (Emoji, Color and the still
  Collections render real thumbnails), and picking a still, Add, then
  "Set as Wallpaper Pair" puts it on the lock and home screens. Two holes
  remain: the CURRENT previews in Settings > Wallpaper stay flat gray and
  the Astronomy cards stay blank white (those two preview paths share a
  renderer that produces nothing here), and gradients show horizontal
  banding on screen. On the 11:00 clean boot the image's
  `/private/var/vm` was also missing `libvulkan_freedreno.dylib` (Turnip)
  and `mondrian-wallpaper.png`: pushing both (`tools/install-mondrian-metal.sh`
  artifacts, verified by read-back) removes the AegirPoster nil-insert
  crash (`- [__NSArrayM insertObject:atIndex:]: object cannot be nil`),
  which had come from `mondrian-metal: no device for AegirPoster`.
  In a clean boot with Turnip present the extension does reach the
  device: the ring shows `mondrian-metal: device "Turnip Adreno (TM) 725"
  for AegirPoster` (measured 2026-12-16). Without the `mondrian-gpu-log`
  trigger it then dies on the nil insert again; with the trigger present
  from boot the provider hooks `NUNIAegirRenderer` (`AegirRenderer device
  nil (-)` then `AegirRenderer device replaced`), makes 85 buffers and 3
  surfaces with zero `NSInvalidArgumentException` (the provider also
  logs refusals for `gpuCoreCount`, `maxVertexAmplificationCount`,
  `maxComputeThreadgroupMemory`, `isLargeMRTSupported`,
  `supportsComputeCompressedTextureWrite`, `supportsConditionalLoadStore`).
  Those first two launches (pids 268 and 273) then exit with `status 0x5`
  (SIGTRAP, the NanoUniverse teardown path in MONDIAN_GPU.md), and the
  next launches fall into a loop of `extension check-in timeout` (pids
  up to 308); the Astronomy gallery cards stay blank white and opening
  the card shows only a dimmed sheet. Hooking NUNIAstronomyVistaView's
  dealloc in `tools/gpu/mondrian_inject.c` (the dylib actually injected
  into poster extensions; the UI hook is not) and skipping the original
  when `/private/var/vm/mondrian-wp-skip-dealloc` exists removes both
  the SIGTRAP and the timeout loop (measured 2026-12-16): AegirPoster
  logs `vista dealloc enter` then `skipped` 8 times in a launch, keeps
  running, and the Featured Astronomy card draws a black band across
  its top while the rest stays white; the other Astronomy cards stay
  white. An earlier boot with
  Turnip pushed mid-session (after many no-device crashes) showed the
  extension stopping after `loaded into AegirPoster` before `device open`
  and timing out on every launch; that was the dirty-session state, not
  the missing-Turnip one. The CURRENT previews stay flat gray and the
  Color preview still bands.
  With the extension alive, the command-window probe confirms two facts
  (2026-12-16): `NUNIQuad renderWithCommandBuffer:` is called with
  `cb=0x0` and a non-nil pass descriptor, and `CLKUIMetalQuadView` is
  paused at init (`setPaused:YES`); no `isDrawableAvailable` call is
  logged. A later capture with the probe triggers present carried only
  the hook-arm lines and no AegirPoster runtime lines, so the focused
  drawable/queue capture is still open. The probe lives on branch
  `test/wallpaper-ck-probe` (not in the product tree).
- **A switch draws its track and not its knob, and the knob is an image.**
  Measured 2026-11-20 on the Settings list (its Airplane Mode row is the first
  one on screen): the track is a plain colour layer (`bg 78788052`,
  `cornerRadius 15.5`) and the knob is a 43x43 pt `UIImageView` whose layer
  holds a 129x129 CGImage, `model 1` (grayscale), 32 bits a pixel, 544 a row.
  Nothing of it reaches the glass, and the ring says why: the app builds the
  image and the window server answers with `MONDRIAN SURF: backboardd create ...
  129x129 ... size 81920`, a surface it then leaves at zero -- the CGImage
  transfer of `docs/COREANIMATION_GLES.md`. The same switch built inside
  SpringBoard draws the same way and its layer tree reads
  `MONDRIAN SW: L3 CALayer -6,-3 43x43 ... contents CGImage 129x129`
  (`/private/var/vm/mondrian-switch`, probe `mondrian_switch_probe`), so the
  row is not a Settings problem. The probe is disarmed in the source now:
  armed, it puts SpringBoard in a crash loop thirty lines after
  `MONDRIAN SW: V0 UISwitch` (measured 2026-11-20), and the marker at 0
  crashes none. The app bridge (`tools/mondrian-layer-bridge.m`) is what draws
  it: it converts a layer's CGImage to a client surface, covers every size (the
  old 300x200 floor is why the knob was left out), and answers `-contents` with
  the surface only to QuartzCore's commit, so the picture still reaches UIKit.
  `0402` injects it into every process whose path carries `.app/` or
  `/WebKit.framework/`, so Settings gets the bridge without the hook's
  interposers.
- **SpringBoard received the hook instead of the bridge (2026-11-22).** The
  bridge branch of `0402` runs only for an image the mask does not already
  claim, and SpringBoard is bit 4, so every CGImage SpringBoard set kept the
  broken road: the status bar battery drew as a green fill with no outline and
  the home screen's Search pill had no magnifier, while the same pictures drew
  inside Settings. `load_gpu_test` in `tools/mondrian-ui-hook.m` now dlopens
  `/private/var/vm/mondrian-layer-bridge.dylib` when the process is SpringBoard;
  the ring answers `MONDRIAN UI: picture bridge in SpringBoard` and
  `MONDRIAN BRIDGE[<pid>]: in SpringBoard, CALayer up`, and the next frame draws
  both. The lock screen clock is a different gap: `SBFLockScreenDateView` keeps
  the time and date inside `BSUIVibrancyEffectView`, behind a
  `BSUIVibrancyAnimatingPortalView` (`CAPortalLayer`) and a `CABackdropLayer`,
  and that group draws nothing here; the same screen's "Swipe up to open" is an
  `SBUILegibilityLabel` and does draw once the bridge is in SpringBoard. A
  missing element is a CGImage (bridge), a vibrancy portal (no CA filter or
  portal support) or Metal (no renderer): name which one before touching the
  app.
- **The lock screen's clock is painted by the hook (2026-11-22).** The date and
  time live in `BSUIVibrancyEffectView` (32,96 416x234 in the app-side dump),
  the time view at 0,21 416x129 and the date at 0,0 416x36, behind a
  `BSUIVibrancyAnimatingPortalView` (`CAPortalLayer`) and a `CABackdropLayer`;
  that group draws nothing here, so the glass showed the wallpaper alone.
  `mondrian_lockscreen_clock_step` puts two `UILabel`s on the cover sheet window
  -- the date view sits below the wallpaper replica, which covers a label added
  there (measured: the log printed and the glass stayed wallpaper) -- with those
  frames, updated when the minute changes. Armed by
  `/private/var/vm/mondrian-lockscreen-clock`; the ring answers
  `MONDRIAN CLOCK: '7:51' 'Sunday, November 22' host SBCoverSheetWindow`, and a
  power-wake capture shows the date over the clock. The PMK8350 RTC is owned by
  processor 4, so it cannot be set from APPS and every boot starts from the
  image instead: `tools/wsl/image.sh` stamps the host's time into the boot
  arguments (`mondriantime`, read by `bsd/dev/mondrian_clock.c`) and
  `tools/wsl/cycle.sh` refreshes the running clock from the host after every
  proven boot, because the image may be older than the boot.
- **The Control Center capsules draw and take a drag, not a tap (2026-11-22).**
  The brightness capsule's fill is its own thumb: a light band from the bottom
  whose rounded top edge is the level, and it moves with the panel brightness
  (`MONDR USB: brightness 1024 of 4095`). A 0 ms tap inside it changes nothing,
  exactly as with a UISwitch; a 150 ms drag upwards moves the edge
  (`tools/wsl/ui-cc-capsule.sh drag 860 1000` then
  `tools/png-capsule-fill.py`: row 718 -> 690 of 1600). The volume capsule stays
  a faded blue with its speaker glyph and no fill, the look iOS gives a volume
  control with no audio route, which is this port's state. There is no general
  picture failure here: read a capsule's fill edge before calling one missing.
  Three opens in a row on the 2026-11-22 image (`out/glitch-cc-1.png` to
  `-3.png`) are identical and clean: the media module reads "Not Playing" with
  white glyphs and no blue blob, the platter and both capsules draw.
- **Control Center draws every module over the home screen (2026-11-22).** A
  swipe from the top-right corner draws the connectivity platter, the media
  module, Focus, the toggles and both capsules. The sheared blue block the
  module materials used to show is the 0402 submission-order bug (see the
  backdrop entry below), not a drawing gap.
- **The Today view's suggestion cards are not a lost CGImage (2026-11-22).**
  Pulling down on the home screen gives a "Siri Suggestions" card whose content
  is a blur with no app icon, and the ring names both halves: Spotlight creates
  its own `192x192 fmt 0x42475241` surfaces (keys 6) and the render server
  creates `192x192 fmt 0x0` (keys 8) beside them, so the server-side zeros are
  backing stores, not a picture that failed to cross. The layers answer
  `contents picture for QuartzCore` with nothing to convert (their contents are
  nil at commit), so the picture bridge has nothing to fix here.
  The card is not a SpringBoard view either: the hook's deep dump
  (`tools/wsl/ui-deep-today.sh 7`) walks the open view and finds only
  `SBSearchBackdropView`, `SBHSearchPillView` and a `_UIPortalView` whose layer
  is a `CAPortalLayer` -- the content is a portal into another process.
  That process cannot stay up: `exec Spotlight` is followed every time by
  `exit Spotlight[<pid>] status 0x9`, and the A/B with the bridge removed
  (`tools/wsl/ui-spotlight-ab.sh without`, which 0402 reads as "no bridge in
  /private/var/vm") shows the same loop, so the bridge is not what kills it and
  the view has no live provider. What the Today view shows is SpringBoard's
  backdrop over a portal with no source. Name the kill reason next (a crash
  report or the job's check-in), not the picture path.
- **An app can launch, draw, and still be killed before its first frame
  (2026-11-22).** After a RAM boot of the 08:21 kernel, tapping Settings gives
  `exec Preferences` followed by `exit Preferences[<pid>] status 0x9`, and the
  capture stays on the home screen while the ring shows the app's own surfaces
  (`MONDRIAN BRIDGE[<pid>]: loaded in Preferences`, the 87x87 row icons), so the
  process ran and rendered. It reproduces with the picture bridge deleted
  (`del /private/var/vm/mondrian-layer-bridge.dylib`, which 0402 reads as "no
  bridge") and no `MONDRIAN BRIDGE[<pid>]` line for the new pid, so the bridge is
  not the killer, and a sleep/wake plus unlock (`tools/wsl/ui-wake-cycle.sh`)
  does not restore the launch. `0x9` is the signal number in this kernel's exit
  report (`p_xstat`), so the app is being killed, not exiting. The app is also
  not idle: the bridge's dump timer runs every half second, and one armed launch
  wrote exactly one header (38 bytes), so the app's main thread never came back
  to its run loop between the first pass and the kill. Read `exec`/`exit` pairs
  before blaming an icon (`tools/wsl/ui-launch-ab.sh`, which counts deltas: a tap
  that never reached SpringBoard otherwise reads as a dead app), and capture the
  launch itself (`tools/wsl/ui-catch-launch.sh`): it lasts about a second. A
  second RAM boot of the same image reproduces it (`exec Preferences` and `exit
  Preferences[240]/[241] status 0x9`), with the bridge loaded in both, so it is
  not a per-session leak either. `0404` names the sender, and it is our own
  shim: `MONDRIAN KILL: Preferences[240] by bluetoothd[85]`. The request was a
  `kill Preferences` left in `/private/var/vm/bt-poke` by an earlier session;
  the poke thread is one-shot and clears the marker, but the file outlives the
  boot in the image, so every boot replayed it once. Writing `none` into the
  marker brings the app back within one launch (`tools/wsl/ui-switch-shot.sh`
  then draws the Airplane switch and the Bluetooth pane stays up), and the shim
  drops the marker at startup. The lesson generalises: a request a script
  leaves on the phone is replayed after a reboot, so clear it in the same
  script, and read `MONDRIAN KILL:` before blaming a launch path.
- **The launch animation showed magenta twice, from two different layers (2026-11-22).**
  The backdrop behind the zoom is `PBUIPosterFloatingLayerReplica` (and
  `PBUISnapshotReplicaView`) in `_SBWallpaperSecureWindow`, whose layers hold the
  poster's uninitialised surface, so the animation has nothing to show behind
  the zoom. `mondrian_replica_paint_step` in `tools/mondrian-ui-hook.m` paints
  every `Replica` and `Poster` view and its full-screen sublayers with
  `mondrian_wallpaper_image()`, the gradient the wallpaper window carries, and
  `-[CALayer setContents:]` replaces the picture when the animation sets it
  later. The `Poster` match is what removes the last strip: the animation also
  uses `PBUIPosterFloatingView`, which is not named `Replica`. Armed by
  `/private/var/vm/mondrian-replica-paint`.
  The other one is the cold-launch snapshot itself: a full-screen `UIImageView`
  whose `contents` is a 1440x3200 IOSurface with every pixel magenta, shown for
  about 450 ms until the white launch screen fades in (measured with the panel's
  row sampler: 81-95% magenta at 2.4-2.5 s after the tap, on every cold launch
  after a respring). A solid magenta full-screen picture is not a drawing the
  system meant to show, so `mondrian_layer_set_contents` replaces it, surface or
  CGImage, with the system background before it reaches the glass. On by
  default; `mondrian-launch-fix-off` is the A/B. Cold Settings and cold Messages
  now report zero magenta samples, and so does a warm launch: on 2026-11-22 the
  six sampled rows read no magenta pixel through a warm and a cold Settings
  launch (the fix's lines are in the ring for both). An earlier "10 samples"
  was a row count, not a frame count: those rows carried 3-4 % magenta pixels
  (row mean 102,108,149, the wallpaper) and the sampler calls a frame magenta
  only above 20 % of a row. Read the percentage, not the line count, before
  calling a launch pink. The hook the kernel loads is written from the image at mount
  (`glblob=1`), so a copy pushed to `/private/var/vm` only lives until the next
  boot; a fix that must survive a reboot goes into the image.
- **The app switcher's cards now carry the app's own picture (2026-11-22/23).**
  The cards used to show a blank card, a black card or a flat colour. The cache
  request completes (`create for SBDisplayItem full 0`, `load`, `finished,
  XBApplicationSnapshotImage 336x746`, `cached ...`), and `_FBSSnapshot` runs in
  SpringBoard (`init 480x1067 scale 3.00 layers 1` or `4`, `capture ok`), but the
  picture it returns is one flat colour: the 1440x3200 image is 16-bit
  DisplayP3 starting `ff ff 00 00` (red), the 1008x2240 image is `ff 00 00 ff` in
  one run and `ff 00 b7 ff` in another. Drawing the image into a zeroed bitmap
  (`bridge_bitmap_probe`) gives 100 % of one colour, so the source is allocator
  memory; `glClear` records zero clears, so the shim does not paint it either.
  `_FBSSnapshotLayer` has only `baseTransform`,
  `initWithContextID:baseTransform:` and `contextID`; its `w30r` surface's ID
  never appears in backboardd's GL log, so the render server creates the
  destination and never draws into it.
  The picture therefore comes from the app. The bridge observes
  `UIApplicationWillResignActiveNotification` and
  `UIApplicationDidEnterBackgroundNotification`, draws the key window with
  `drawViewHierarchyInRect:afterScreenUpdates:` into a bitmap on the main queue,
  and writes
  `/private/var/mobile/Library/Preferences/mondrian-app-snap-<bundle>.png`. A
  window snapshot has no status bar (iOS draws it in another window), so the
  first painted row's colour is copied up into the transparent rows. In
  SpringBoard the bridge reads that PNG when the snapshot request names its app
  (`SBDisplayItem.bundleIdentifier`), hands it to the cache, and draws the app
  picture at the exact pixel size of the card image it replaces; cards are
  matched to apps by request order, deduplicated, because the card view chain
  answers none of `displayItem`, `appLayout` and `bundleIdentifier`. The strip
  cards are a second slot size: the focused card is 1008x2240 and the cards
  either side are 1080x2400, both allocator poison, so the patch takes any card
  image of at least 900x1800 on a layer 250-478 points wide. Patching only
  1008x2240 left the side cards black or checked while the focused one drew
  (measured 2026-11-23).
  Measured 2026-11-23: a four-app switcher (App Store focused, Settings,
  Messages, Safari) draws every card with its own app, and
  `CARD <bundle> filled 1080x2400` names the join in the chain log. A dylib
  reload is a reboot plus `tools/wsl/cycle.sh --no-build` (`respring` leaves the
  panel black, see the trap below). Since 2026-12-17 the bridge travels in the
  kernel blob (`0634`, along with the hook) and the snapshot hooks are on by
  default (`/private/var/vm/mondrian-snap-off` is the A/B), so a fresh root
  does not lose the cards. MobileSlideShow gets the bridge from the UI hook
  (its constructor returns through the probe branch before the end of the
  constructor), and the hook's `-contents` getter returns the raw surface to a
  `mondrian-layer-bridge.dylib` caller as well as QuartzCore: without that the
  bridge converted a rebuilt CGImage into a second, black card surface. The
  app PNG is also written every two seconds while an app is active, because a
  noninteractive switcher open requests the snapshot before the app handles
  `WillResignActive`. Card identity comes from the view chain
  (`SBAppSwitcherReusableSnapshotView.appLayout -> SBAppLayout.allItems[0] ->
  SBDisplayItem.bundleIdentifier`); the old request-order queue and last-app
  fallback mapped Photos onto other cards and are removed. The foreground app's
  card hosts a live `SBDeviceApplicationSceneView` (remote `CALayerHost`, black
  on this GLES port) over a populated `SBAppSwitcherReusableSnapshotView`; the
  bridge's half-second timer hides the live `SBHitTestExtendedView` branch and
  shows the snapshot view (`SWLIVE`, 2026-12-17). The handoff runs only while
  `SBMainSwitcherControllerCoordinator.isAnySwitcherVisible` is true and
  restores the live portal view (`hidden NO`) otherwise: the switcher window is
  visible during an app-open transition too, and hiding that view then left
  every opened app black (Settings and Photos; fixed 2026-12-17). For UI tests
  that need the keyboard's symbols, the bridge also inserts the text in
  `/private/var/vm/mondrian-type` into the focused text field once per distinct
  content (never logged; `out/a11h-typed.png`); the Settings Wi-Fi join test
  used it for the WPA2 passphrase. The
  display is still not a substitute for the snapshot:
  `CARenderServerRenderDisplay` from the bridge returns black (diagnostic
  marker `mondrian-snap-probe` mode `2` prints the layer class, `contextID`
  and the surface, and `/private/var/vm/mondrian-dump-picture` writes a
  quarter-scale copy of a picture too large for the ring;
  `tools/card-surface-map.py` measures its box and colours).
  Frame rate with the pictures in place: **24 fps steady** for eight drag
  seconds, `submits: 17 a frame, 5366 us a frame inside them`,
  `copy avg 1.9-2.2 ms` (measured 2026-11-24, the kernel that writes back only
  the buffers the client announced). Re-measured 2026-12-17 with the `0635`
  stepped thermal policy at 68-73 °C (level 1): a 2.5 s switcher drag commits
  `ca begin 24 commit 24`, then 19, 7, 4, 5 a second in the hook's
  one-second counter (`out/ring-switcher-fps-final.txt`). The submission path is the cost here, not
  the scanout copy, so the next lever is what each card's draw submits.

- **An app's console output does not reach the ring (2026-11-22).** The bridge
  logs `loaded in <app>` to `/dev/console` and `Preferences` shows it; Spotlight
  never does, yet its surfaces appear (`MONDRIAN SURF: Spotlight create`), so the
  dylib runs and its console text is dropped. The bridge therefore writes a
  view dump to `/private/var/mobile/Library/Preferences/mondrian-appdeep-<pid>.log`
  (armed by `/private/var/vm/mondrian-deep-app`, four dumps per process, written
  from a main-queue timer) and one `...-alive.log` line per load. Apps can write
  that directory on this port (measured: `Preferences pid 1940: loaded`), so a
  missing file means the process never ran the dylib, not that the write failed.
  `-[UIApplication windows]` is empty for a scene-based app even in the
  foreground (measured 2026-11-22: `MONDRIAN APPDEEP: Preferences pid 2481` and
  nothing after it), so the dump walks `connectedScenes`' windows as well.
  Read one with `tools/wsl/ui-deep-app-pull.sh PID NUMBER`.
- **Two presses wake, and the unlock swipe starts at the screen's bottom edge
  (2026-11-22).** The power button is a toggle: one press on a lit screen puts
  the phone to sleep, and the swipe afterwards lands on a dark panel, which
  reads as a wedged lock screen. Two presses a second apart end on, and the
  swipe up must start at the home indicator (panel y=3120); one starting at
  mid-screen is ignored. `tools/wsl/ui-unlock.sh` does both.
- **A switch without its knob can be a kernel without the app bridge
  (2026-11-22).** After a power cycle the phone booted the flashed image from
  2026-11-17, which predates 0402: Settings drew the Airplane Mode track in
  both states and never the knob, the ring had no `MONDRIAN BRIDGE` line at all,
  and `bluetoothd` exec'd and exited (`exit bluetoothd[299] status 0x0`) so the
  Bluetooth row was missing from Settings. Prove the boot before reading a
  drawing or a Bluetooth fault: the ring's `Darwin Kernel Version` must be the
  kernel just built, and `loaded in <app>` must appear for the app being read.
  When the bridge is loaded and the knob is still missing, read the picture
  itself instead of guessing: `tools/wsl/ui-pic-dump.sh 202 756 Preferences`
  writes the raw BGRA the bridge handed over, and `tools/bgra-to-png.py` turns
  it into a PNG with and without alpha. The Airplane knob measured this way is a
  white disc with transparent corners, so a blank knob on screen means the
  surface never reached the server, not that the app drew nothing.
- **A plain UISlider keeps its thumb; the Control Center capsules do not
  (2026-11-22).** Settings > Sounds draws three switches (Change with Buttons,
  Keyboard Clicks, Lock Sound) and the ringtone volume slider with its round
  white thumb, and `tools/wsl/ui-switch-audit.sh 1240 1126` flips Change with
  Buttons and rewrites its footer. So the thumb a UISlider gets through the same
  0402 bridge is drawn; the Control Center's missing thumb is that control's own
  drawing, not a general picture failure.
- **Interposing XPC in the layer bridge paints apps red (2026-11-22).** The
  bridge loads in every app, so it looked like the place to log what Settings
  sends to bluetoothd. Adding interposers for
  `xpc_connection_send_message`, `..._with_reply` and `..._with_reply_sync`
  built and installed cleanly, and after the respring Settings painted a solid
  red window while other apps kept drawing; reverting to the committed source
  and respringing brought it back. The trap is the bridge: it is the app's only
  injected code and a wrong XPC shim there breaks the app's own UI. Log the
  message from the daemon side, or from a separate dylib.
- **The Settings row icons and the Wi-Fi switch draw (2026-11-22).** The
  Settings root draws every full-colour row tile (Airplane, Wi-Fi, Bluetooth,
  Notifications, General, Accessibility, ...), the Airplane switch draws track
  and knob, and the Wi-Fi pane's switch draws the same way. The Wi-Fi switch is
  the first control found that draws but does not react: neither
  `tools/wsl/ui-switch-audit.sh 1240 480` nor a plain tap at the same point
  changes its state, and the root row keeps reading "Off" afterwards, so its row
  is "not wired yet" rather than a drawing fault; a control is disabled on iOS
  when its controller is absent, and this port has no Wi-Fi driver, so read
  `isEnabled` before treating the silence as a UI bug.
  The home screen draws its icons, labels, the Messages badge, the Search pill
  and the dock; the Photos widget shows iOS's own "No content available".
  **The icon walk kept only 8 SBIconViews (measured 2026-12-16).** The hook's
  `MONDRIAN_ICON_VIEWS` cap stopped the home-screen walk at 8 icons, so only
  those got the bundle-artwork view and the rest stayed label-only. Raising the
  cap to 64 paints every page-1 icon and the dock (`out/icons-64b.png`:
  FaceTime, Photos, Mail, Notes, Clock, News, TV, Podcasts, App Store, Maps,
  Health, Settings and the dock now draw); Calendar, Reminders and Wallet still
  show a label only and need their bundle artwork checked.
- **A UISwitch draws in Settings and in another app, in both states
  (2026-11-22).** The bridge's switch test (`/private/var/vm/mondrian-switch-test`,
  armed with `tools/wsl/switch-apps.sh`) adds an off and an on `UISwitch` to the first
  visible window of whichever app it enters. Messages draws both: a light grey
  track with the white thumb on the left for off, a green track and the thumb on
  the right for on; Settings draws the on switch the same way. The off track is
  Apple's faint grey on white and reads as "almost missing" at a glance, which is
  the control's own look, not a picture failure. `tools/wsl/ui-switch-audit.sh`
  still flips the Settings switches (a 150 ms drag inside the control; a 0 ms
  tap is ignored), and a switch that draws but ignores a tap is
  a control with no controller behind it (Wi-Fi), not a drawing fault.
- **The Notifications pane aborts Preferences; the root image has no
  notification daemon.** Measured 2026-11-23 with the current and the pre-fix
  app bridge: opening `Settings > Notifications` builds the page
  (`MONDRIAN APPDEEP: NCNotificationListView`) and then aborts Preferences with
  `sig 11` and `pc 0x0`, so nothing is drawn. `7z` over the expanded root image
  finds no `usernotificationsd`, and the page's settings query therefore has no
  server; that is the expected cause, not a proven one. The neighbouring Sounds
  pane opens and draws its slider and three switches in both appearances, so a
  Preferences abort is not a renderer fault.
- **`respring` is not a reload path; only a reboot brings the panel back.**
  Measured 2026-11-23 from a healthy SpringBoard (UI loop 19/s, panel mean 95.7):
  killing SpringBoard alone gives a new pid with `ca begin 0 ... loop 0 in 1 s`
  and a black panel; killing backboardd afterwards gives a new pair, still
  `loop 0`. The reverse order (backboardd, 4 s, SpringBoard), both pids together,
  and a wake tap afterwards all end black. The loop counter says SpringBoard's
  main queue is blocked before it presents, and the panel is not the DCS blank
  because a tap does not wake it. A 2026-11-21 pass had backboardd-only present
  a new SpringBoard at 27/s, so that result does not generalise. Reload a dylib
  with `usb-ring.py reboot` and `tools/wsl/cycle.sh --no-build`: the reboot lands
  in fastboot, `cycle.sh` re-activates the slot, and the uploaded hook and app
  bridge are read again.
- **The keyboard is full width and its first presentation is the one that was
  clipped.** Measured 2026-11-21: the Search pill under the dock opens Spotlight
  and puts the keyboard on the glass; before the fix the ten-key row sat at
  x 37.3..517.3 pt on a 480 pt screen, so `p`, delete and `search` were cut at
  the right edge. The cause is UIKit's phone keyboard width, not the host:
  SpringBoard's `UIKeyboardWillChangeFrameNotification` reports
  `0,765.7 480x301`, the keyboard scene layer is 480x1066.7 at 0,0 and the safe
  area is `59,0,34,0`, while in the Spotlight process the chain is
  `UIInputSetHostView 480 -> _UIKBCompatInputView 480 -> UIKeyboardAutomatic
  414 at x 33 -> UIKeyboardImpl 480 -> UIKeyboardLayoutStar 480`. 414 pt is the
  widest iPhone keyboard, and the automatic is centred in the 480 pt window. The
  plane is laid out in **Spotlight**, not in SpringBoard and not in kbd:
  SpringBoard registers the whole keyboard class family
  (`UIKeyboardLayoutStar`, `UIKeyboardLayout`, `TUIKeyplaneView`,
  `UIKBKeyplaneView`) and instantiates none of it, and kbd has no layout class
  at all. `-[UIKeyboardAutomatic setFrame:]` and `setBounds:` clamp back to 414,
  so the hook replaces `setFrame:` and, when the incoming frame is narrower than
  the window, writes bounds 480 wide and centre 240 through UIView's own
  setters: the automatic goes to x 0 and the impl stops shifting. It runs twice
  on the first presentation and not again (measured: the counter stayed at 2
  for ten seconds and across a second presentation, and a tap on `v` typed
  `v`). Bit 11 (`0x800`, kbd and Spotlight) is part of the default mask for
  this reason, so a normal boot carries the fix.
- **The layout probe is the diagnostic on top.** With bit 11 set, `MONDRIAN KL:`
  lists the layout classes a process registers and prints the frame, superview
  chain, window and screen of each `layoutSubviews` pass; rewriting
  `/private/var/vm/mondrian-kbd` still dumps the SpringBoard side (screen,
  windows, keyboard chain with safe areas, layer host). kbd's sandbox cannot
  read that file, which is why the boot mask, not a file, gates the probe.
- **Aim with points, not pixels.** `tap`/`swipe` take panel pixels (1440x3200) and
  `screen` returns half of that, so multiply a runtime frame by three: the hook
  prints `MONDRIAN UI: icon Settings live <base> frame 35,227 64x78` in points and
  the icon's centre is `201,798` in the ring's pixels. One gesture at a time --
  the gadget's command thread is busy until the swipe finishes. Run only one
  `usb-ring.py` command at a time: parallel `screen`/`dump` requests lose data
  or time out (`no screen data`).
- **Photos runs on a default boot.** Measured 2026-11-19: the app calls
  `+[PHPhotoLibrary enableMultiLibraryMode]` at launch and then opens
  `file:///var/mobile/Library/Photos/Libraries/Syndication.photoslibrary/`.
  Keeping the flip off -- what the hook did on 2026-11-18 -- makes that open
  throw `Requesting different library while in single library mode` and the app
  dies `sig 6` before its first frame; allowing it reaches the Library and the
  viewer. Before the TCC stand-in, the same launch died one layer earlier in
  `TCCAccessRequest`. The app now carries the hook through the kernel mask's
  Photos bit (0x100), not through a file in `/private/var/vm`. assetsd's
  `assetsd requires TCCPhotosService access` is the same denial one layer in,
  through `-[PLPrivacy photosAccessAllowedWithScope:]`, which the hook answers
  now that the app and the daemons both carry it.
  What the port must not believe: tccd really denies. The original behind the
  interpose tuple answers 1 for `kTCCServicePhotos` while `SecTask` reads
  `com.apple.private.tcc.allow` through the same process's audit token
  (`MONDRIAN SEC`: `audit present`), so the denial is tccd's, not the kernel's.
  And a `dlsym` for `TCCAccessPreflight` returns the interposer: a probe that
  reads the symbol reads its own shim (`mondrian-tccok`) and calls it the OS
  answer. Use `mondrian_tcc_preflight_interpose.replacee`.
  The stand-in is on by default, so a restored root needs no seed: it answers
  the preflight, the audit-token check and `TCCAccessRequest` for every service,
  and `/private/var/vm/mondrian-tccoff` (any content) turns it off for an A/B.
  Measured 2026-11-18 on a boot with no `wfile` at all: pressing the Photos icon
  opened the app and it reached its Library tab, with `standin 1` in the ring.
- **A synthetic tap is a hold, and the home screen ignores it while it settles.**
  Measured 2026-11-18: `tap x y` sends down, down, up inside one frame and iOS
  drops it; `swipe x y x y 140` is the same point held 140 ms and works -- it
  opened Search, dismissed dialogs, answered the Photos onboarding, and on a
  settled home screen a 200 ms hold on the Photos icon opened the app. What does
  not work is a press while the home screen is still setting up: the widgets read
  `Waiting...` and the icon view does not react, so read a screenshot first
  (`No content available` in the Photos widget is a home screen that will
  respond). The host launcher stays as the deterministic path: write a bundle id
  to `/private/var/vm/mondrian-open` and the hook in SpringBoard calls
  `-[LSApplicationWorkspace openApplicationWithBundleID:]`, which answers 1 only
  while the device is unlocked, and every rewrite of the file is a new request.
- **A marker left by an earlier boot is a request at every start.** Measured
  2026-11-21: `/private/var/vm/mondrian-open` held `com.apple.Preferences`, so
  every SpringBoard start called `-[LSApplicationWorkspace
  openApplicationWithBundleID:]`; one thread sat in that synchronous
  LaunchServices call while the main thread waited on the same `_LSDatabase`
  lock. The thread now primes from the file at start and acts only on a later
  change, so a request must differ from the value the file already held.
  Deleting a stale marker does not clear that wait (measured: the main thread
  stayed in `__ulock_wait`), so the open is a defect of its own, not the whole
  hang.
- **`mondrianprobe=1` kills SpringBoard on this port.** Measured 2026-11-21:
  the probe's launch thread calls the application workspace, which creates
  `SBLockScreenManager` before `UIApplication` exists; SpringBoard raises
  `NSInternalInconsistencyException` with that exact reason, aborts `sig 6`
  and launchd relaunches it -- twice in one boot, the abort stack ending in
  `mondrian_launch_thread`. Give the process table its own boot; mixing it
  with a UI test makes the panel look like the thing under test crashed.
- **The LaunchServices wait is an IconServices round trip.** Measured
  2026-11-21: SpringBoard's main thread waits on the `_LSDatabase` lock, the
  holder sits in a synchronous CoreServices call, and `lsd`'s only worker is in
  a synchronous IconServices call that `iconservicesagent` never answers.
  Denying the agent's exec makes SpringBoard exit `status 0x1` around the time
  the boot reaches the UI, before the hook's thread samples (100 s), so the
  deny proves the agent is required but not that the wait disappears. A
  boot-arg deny matches `p->p_name` (33 bytes), not the 16-character `p_comm`,
  so a name longer than 16 characters must be written in full
  (`iconservicesagent`); the USB `execdeny` command replaces the list at run
  time. A boot that reaches the shell has `/private/var/vm/mondrian-xpc`
  present: its probe at about four seconds starts the named services and keeps
  the icons agent ahead of lsd's icon request (boot 33/34); without it the boot
  stayed in the cycle (boot 31), and killing lsd once at run time also breaks it
  (boot 32, the home screen then drew).
- **`mondrian_probe=1` cannot reach a process the UI hook already takes.**
  `exec_extract_strings` tries the hook environment first and the probe only in
  the `else` branch, so `iconservicesagent` (a service mask target) never sees
  the thread probe even with the exact name: the ring says
  `MONDRIAN HOOK: iconservicesagent uses the /private/var/vm copy` and no
  `injected probe`. Instrument those processes from the hook itself; an
  on-demand dump keyed on `/private/var/vm/mondrian-thrprobe` is what answers
  "where is this daemon waiting" without a second injection slot.
- **A private selector called unguarded in a constructor is a SpringBoard crash
  loop.** Measured 2026-11-18: a probe that called `-[PLPrivacy _TCCForScope:]`
  without `respondsToSelector:` raised inside the hook's constructor, and
  SpringBoard re-exec'd 16 times with the same `sig 6`; a `grep 'exec
  SpringBoard'` in the ring is what tells that apart from a probe that hangs.
  Guard every private selector, and never `CFRelease` a value a getter did not
  own.
- **`csops` answers ERANGE when the buffer is small, not "no entitlements".**
  Measured 2026-11-18: the same probe read `-1 errno 34` for SpringBoard and
  5643 bytes for assetsd, because SpringBoard's blob is larger than the 8 KB the
  probe passed. A `-1` with errno 34 means the buffer, not the signature.
- **ReportCrash faults on its own work, and the loop is closed by not running
  it.** Measured 2026-11-18 on a boot whose UI was clean: 81 ReportCrash crashes
  in ten minutes, each `sig 11` at the same `pc` in `libc++`
  (`std::__fs::filesystem::path::lexically_relative`), reached from
  `libsystem_info` through a branch the dyld shared cache pre-links, so no
  interposer sees the call, with the faulting `this` unreadable and different
  every run. Every crash writes the report it then cannot process, so it feeds
  itself. The kernel's `CRASH` record already carries the `pc` and the frame
  chain, so the reporter is redundant on this port: the hook exits at load in
  that process unless the boot arguments carry `mondrianreportcrash=1`. Measured
  with it in place: 0 `CRASH ReportCrash` over a five-minute window, and 30
  `exec`/`exit status 0x0` pairs.
- **A switch written by `wfile` cannot be turned off again.** `wfile` creates the
  file root-owned, and the process that would delete it runs as the user, so a
  seed written once keeps applying (measured 2026-11-18: a stale
  `mondrian-reportcrash` brought the crash loop back to three crashes in a boot
  and no later write could undo it). A default-off switch that must never come
  back belongs in the boot arguments, where the next boot clears it.
- **A fault handler names the image, because the crash reporter cannot.** The
  hook arms `SIGSEGV`/`SIGBUS` for the probe targets and prints
  `MONDRIAN FAULT[pid]: sig <n> code <n> pc <image>+0x<off> far 0x<addr>`, which
  is how the `pc` above was named: walk the dyld image list and the segment
  tables in the handler, since the stack is already gone by the time a report is
  read. `SA_RESETHAND` restores the default action, so returning still dies the
  way the process would have.
- **The volume really is full, and `f_bavail` was zero with 164 MB free.**
  Measured 2026-11-18 with `xnu 0370`, which counts the allocation bitmap once per
  mount: `MONDRIAN HFSAUDIT: total 4194304 counter 55600 bitmap 63774 diff 8174`,
  so **249 MB free by the bitmap** and 217 MB by the counter `statfs` reports. The
  volume is full of files, not of lost blocks: a userland walk sees 12644 MB in
  159230 files and cannot enter 43 root-owned trees, and the same root's backup
  image carries only about 7.2 GB in a 7-Zip listing while `tools/hfs-audit.py`
  counts 2.4 GB free, so a walk undercounts by gigabytes and only the bitmap is
  authoritative. `/lost+found` is exonerated (`getattrlist`: one entry, no
  blocks). Measured 2026-11-19: `statfs` answered **f_bfree 41946 (164 MB) with
  f_bavail 3 (12 KB)** because the root mount withholds one percent of the volume
  as a free-block reserve (`HFS_MINFREE`). Every writer that honours the available
  count refused, PhotoKit answered `3305 (NotEnoughSpace)`, and 164 MB sat
  unusable. `0371` drops the reserve for this mount; `f_bavail` then equals
  `f_bfree`.
- **The free path leaked every range it did not own entirely, and the volume hit
  zero.** Measured 2026-11-19: deleting a 1 MiB file moved the counter from 0 to
  **24 blocks of its 256**, because `BlockMarkFreeInternal` abandoned the range at
  the first word that was not entirely allocated, returned `hfsNotAllocatedErr`
  and left the rest marked allocated, and `BlockDeallocate` skipped the counter on
  that error. Every log rotation therefore leaked what it had just written: the
  volume fell from 164 MB free to 0 inside one session, and a full volume is what
  makes app launches, catalog writes and log rotation fail. `0372` clears the bits
  that are set, counts them and adds that count to `freeBlocks`. The disagreement
  runs both ways -- deleting the 348 KB `mondrian-gl.dylib` afterwards returned
  **no** blocks because the bitmap already called them free while the file still
  held them -- so the allocation side is the next audit, not a settled story.
- **Photos needs multi-library mode, then the volume.** Measured 2026-11-19:
  `+[PLPhotoLibraryPathManager systemLibraryURLIfResolvable]` answers nil while
  `isSystemLibraryURLDefined` answers 1; `+[PHPhotoLibrary authorizationStatus]`
  answers 2 (denied), and `-[PLPrivacy _authStatusForScope:]` answers 0 (the raw
  TCC status, allowed). The app calls `+[PHPhotoLibrary enableMultiLibraryMode]`
  within eight seconds of loading and then opens its Syndication library. The
  hook used to keep that switch from flipping, which turned the open into
  `Requesting different library while in single library mode` and killed the
  app; with the flip allowed the app draws its Library. The
  `Calling single library mode API while in multi library mode` death that the
  old block was avoiding belongs to the import probe's `performChanges`, not to
  the app: removing `mondrian-import` removes it. The volume side is unchanged:
  a change answers `PHPhotosErrorDomain 3305 (NotEnoughSpace)` until `0370` puts
  the bitmap within 32 MB of the counter, `0371` stops the mount withholding
  164 MB as `f_bavail` 0, and `0372` stops the free path leaking what it deletes.
- **The import works, the asset persists, and the picture draws through a client
  surface.** Measured 2026-11-19 on the restored volume: `library has 0`,
  `staged 1 at /var/tmp/mondrian-photo.png`, `free 2078 MB of 16384 MB`,
  `shared available`, `submitted via shared`, **`shared success 1`**; the Library
  draws one tile, the viewer opens on it with `Today` and its toolbar, and the
  next boot answers `library has 1`, so the asset is in the store and survives a
  reboot.
  The pixels are not the decoder's: `MONDRIAN DECODE[266]: 800x600 bpp 32
  quadrants 208,63,53 | 54,152,195 | 230,194,44 | 48,171,88`, and PhotoKit's own
  `PHImageManager requestImageForAsset:targetSize:200x200` answers a 200x150
  image with the same four colours. The layer is given a 640 x 480 CGImage with
  them too (`MONDRIAN LAYER[496]`), and CoreGraphics fills an IOSurface of that
  size with the same colours inside the app (`MONDRIAN CGSURF[425] ... drew 1`).
  What fails is the transfer into the render server: `0374` shows backboardd
  creating the surface for the tile (1105 x 1160 this run), taking one write lock
  and leaving it all zero, and the app never looks it up or locks it; the
  compositor's own `photo surface 43 ... seed 1` readback is zero in the four
  quadrants. `0375` puts the user stack on that sequence, and the decompressed
  symbols cache names it (`tools/dsc-sym.py`):
  `CA::Render::Image::retain_iosurface() const` creates the surface (`+0x14060c`,
  the create at `+0x140a10`), and its lock and unlock (`+0x140a2c`, `+0x140a40`)
  only move the image's seed -- there is no store between them. The fill is not
  there and not expected to be: the GL context
  (`CA::OGL::GLESContext::retain_image`, `+0x184794`) uploads the image with
  `glTexImage2D` from a CPU pointer, and `CA::Render::Image::copy_cgimage()`
  (`+0x140bec`) only wraps that pointer in a bitmap context. The
  `mondrian-gl: a 650x683 picture ... 0 of 2600 bytes 0xff` line reads that
  pointer: it is all zero before any surface is involved, so the render server
  received an image whose data is zero. The `Failed to create
  IOSurfaceAccelerator` message belongs to `CA::HDRProcessorInternal`
  (`+0x1e1c68/+0x1e3d7c`), off this path. The tile and the viewer draw the four
  quadrants when the layer's contents is that filled IOSurface instead of a
  CGImage, which is what `tools/mondrian-ui-hook.m` does for CGImages of
  300 x 200 and up whose width is a multiple of four;
  `/private/var/vm/mondrian-layercsurf-off` keeps the CGImage path for an A/B.
  The bridge is installed on every launch of the app, not behind
  `mondrian-import`: with that file absent the tile went black, so the working
  state depended on a seed. `0378` gives the app the hook through the kernel
  mask's Photos bit (0x100, `mondrian_ui_hook=262`), and on that default boot --
  `mondrian-probe` and `mondrian-import` both absent -- the Library tile and the
  viewer draw the four quadrants. The open cause is the app-to-server image
  data, not the surface.
  A `deltree` of the trees a boot regrows frees nothing on this image: their
  catalog valence is 4, 9 and 10 and the plain readdir returns only the two dots,
  so the entries the valence counts are not in the catalog at all. Probes:
  `mondrian-import` prints the library answers at load and runs the import,
  `mondrian-doimport` alone submits one picture, `mondrian-du` prints the volume
  and the tree sizes, `mondrian-decode`'s readback is the `MONDRIAN DECODE` line.
  They reach the app through the exec probe, and an app does not exec under its
  bare name: it arrives as `/Applications/MobileSlideShow.app/MobileSlideShow`
  through a `posix_spawn` with no nameidata, so `0371` compares the last component
  and falls back to the executable's vnode name. The gate itself has to run before
  the probe-service branch, which returns for `MobileSlideShow`: that early return
  is why two sessions of "the import prints nothing" looked like a missing hook.
- **PhotosFileProvider still aborts `sig 6` in the PlugInKit check.** Measured
  2026-11-18: `PhotosFileProvider` and `fileproviderd` die at the same
  `mov x16, #328; svc #0x80` (`__pthread_kill`, a self-`abort`) while the app
  itself now draws its library, so the extension's container query is a separate
  defect from the app's TCC one.
- **Which hook is running, and whether it arrived whole.** The hook prints
  `MONDRIAN UI: hook tag cc56 uid <uid> prog <name> built <date> <time>` at load
  (`__DATE__`/`__TIME__`), and the ring holds several SpringBoard instances at
  once, so cut the log at the last tag before reading a probe: a line from the
  previous instance reads exactly like a probe that never ran.
  `tools/usb-ring.py wfile` now retries and only succeeds on `N of N bytes`; a
  partial delivery leaves a truncated dylib whose first functions still run,
  which is enough to make every later reading wrong.
  The step's liveness has its own line too: `MONDRIAN UI: lock watch <n> cycles,
  <m> steps, k with an app` says whether the watcher is posting and whether the
  posted step got past `UIApplication sharedApplication`. Without it, a dead
  watcher and a blocked main queue look identical -- and `steps 0` with `cycles`
  climbing is the main queue not draining at all, which is a wedged system, not
  this file (`mondrian_step_calls++` is the first statement of the step).
- **A rebuilt hook only reaches the phone through a kernel build.** Measured
  2026-11-18: the kernel carries the hook inside itself (`tools/gen-glblob.py`
  from `out/gpu/mondrian-ui-hook.dylib`, called by `tools/wsl/build-kernel.sh`)
  and writes it to `/private/var/vm/` while the root is being mounted, so the
  copy a `wfile` leaves behind is replaced by the boot's own -- and the tag line
  loses its `built` stamp, which is how it was noticed. `wfile` plus a SpringBoard
  restart is the cheap loop for iterating; a kernel build is what makes a change
  survive a reboot. Anything read after a reboot without that build is describing
  the old hook. The rebuild itself can fail without failing the kernel build:
  measured 2026-11-19, the kernel's cross environment left `objc/objc.h`
  unfound, the warning was one line among the build's output, and the kernel
  embedded a hook whose `built` stamp was 90 minutes older than the source.
  `tools/wsl/build-kernel.sh` now runs the hook build under `env -i`, and the
  tag's `built` time is the first thing to compare with the source's.
  Restarting SpringBoard is not free either: measured 2026-11-18, a
  `kill <SpringBoard pid>` was followed by `KABORT esr 0x96000047 far
  0xfffffe3c7c480000 pc 0xfffffe007c2dfc98 lr 0xfffffe0007584a68` on the console
  and a panel the console then drew over, which is a kernel fault and not this
  file's, but it costs the screen. Baking the hook into the kernel and booting is
  the clean way to get a picture.
- **Waking the panel is half of every failed unlock.** Measured 2026-11-18: the
  power key (`usb-ring.py key 0`) toggles, it does not wake -- pressed on a lit
  lock screen it blanks the panel, the framebuffer keeps the last image, so the
  screenshot looks like a lock screen that ignores every swipe and the next
  diagnostic is about the wrong thing. Swipe first; only press the key when the
  screenshot does not change, and then swipe again. With the panel lit,
  `swipe 720 3050 720 900 400` unlocks; `MONDRIAN FB: panel blank (power key)` /
  `panel wake (touch)` in the ring says which state it was in.
- **A boot that answers with another kernel really did fall back.** Measured
  2026-11-18: the ring is cleared at boot, so the first `Darwin Kernel Version`
  line is the kernel running, and `tools/wsl/cycle.sh` reads exactly that. When a
  RAM boot dies, `usb-ring.py prev` reads the *previous* boot's console out of
  userdata -- a panic flushes into it -- which is the only way to see why it
  died. The same day the RAM boot of the 19:21 kernel failed twice and then
  worked with no change at all to the image: retry (the slot is re-activated
  before every `fastboot boot`) before blaming what was built.
- **The framebuffer fetch extension has to stay offered.** Measured 2026-11-17
  by taking `GL_EXT_shader_framebuffer_fetch` away (write `0` to
  `/private/var/vm/mondrian-gl-fetch`, restart the window server -- an A/B with
  no build and no boot): the App Library's cards come out flat and light, so the
  extension is doing real work.
- **What the App Library transition costs, from the ring.** Measured 2026-11-17
  while swiping home -> App Library (the whole ring holds exactly two of these,
  both in that window): `readback 1440x3200 bgra invert 0 shared 0 mirror 0:
  read 9170 us` -- a full-canvas CPU readback, 18.8 MB, 9.2 ms -- then
  `2 textures refilled from IOSurfaces (23438 KB); 1 picture copied out` on a
  **52 469 us** frame, with `rate 10.9 frames in 1008 ms` at its side and frames
  of 101 ms and 131 ms in the same window. That is real, it is the stutter, and
  it is not the corruption: the picture copied out feeds the blur, and the blur
  samples whatever the panel held, console text included.
- **The copy-out path is a cliff, not a slope**: some frames take
  `1 textures refilled from IOSurfaces (18400 KB)` plus 10-13 ms of
  `copying out` for two or three draws. It shows up at boot and on app launch,
  not while scrolling.

## The renderer

The context line says it once per process:

    mondrian-gl: an OpenGL ES 3 context for CoreAnimation, by Mesa,
    off-screen (OSMesa): 4.6 (Compatibility Profile) Mesa 25.0.7; FD725;
    shaders 4.60

`GL_RENDERER` is `FD725`: Mesa's freedreno driver, rasterising on the Adreno.
OSMesa is only the window system (a memory surface, no `CAMetalLayer`). The
`waiting` half of the frame line is therefore real GPU time, or the cost of the
submit/fence pair, not a CPU rasteriser. `docs/COREANIMATION_GLES.md`'s "CPU
rasterization" note is stale.

## Three faults

### 1. A synchronous DSI write in the flush path freezes the compositor

Every boot that carried the hand-written DSI command-DMA brightness code (it
lived only in the local build tree, never in the series, and is gone) read
`mondrian-gl: rate 1 frames in ~5000 ms` and `present 0/s`, while the panel's
memory changed 0.2 times a second during a 2.5 s swipe: the transition advanced
one frame per five seconds. Five seconds is a timeout, not a frame cost.

The same tree rebuilt from `xnu/patches-mondrian` alone, with that code absent,
composites at **24 fps at rest and 60 fps while a swipe animates**, and the
glass follows: two captures of the panel a second apart differ in 35 000
pixels at rest, 942 000 during a 2.5 s swipe, and 0 once it settles. So CA's
commit/present loop, the render server and the panel copy are all healthy on
this hardware; what stops them is a blocking wait inside the flush or present
path -- in the measured case, the DSI command-DMA brightness write.

Treat `mondrian-gl: rate` as the frame-path probe: `N frames in ~1000 ms` is a
healthy compositor, `1 frame in ~5000 ms` means something in that path is
timing out. The UI hook prints the client side with `mondrianca=1`: one line a
second from `SpringBoard` and `backboardd`,
`ca begin N commit N slow N display N loop N`, where `loop` is a 20 Hz timer on
the main run loop and holds 20 for as long as that loop is serviced. A healthy
boot commits in bursts (3, 17, 1 a second) and the render server draws at 24 Hz
between them.

### 2. The system burns three cores while the UI is idle

`MONDRIAN CPU: busy` read a median of **48 % of 7 cpus** over 396 one-second
samples on the same boot, with SpringBoard, backboardd and launchd all in
`mach_msg` (idle). The burn is elsewhere:

| process | in one boot | note |
| --- | --- | --- |
| `xpcproxy` | ~800 execs | the on-demand launcher, ~1-3/s |
| `lskdd` | every ~1 s | exits and is relaunched, no error line |
| `watchdogd` | 39-100 crashes | SIGTRAP `BRK #1`, `pc == lr` in its own code, via libdispatch |
| `AegirPoster` | 48 crashes | extension check-in timeout |
| speech assets | 18 crashes | `SiriTTSSynthesizer`, `MacinTalkAUSP`, `KonaSynthesizer` |

110 crashes and ~800 execs in one boot is a process spawn every few seconds,
each one reading dyld and HFS+ through a synchronous UFS driver, plus a crash
report. It is also what a "slow static screen" is: a still screen legitimately
draws nothing, so the delay a finger feels is the wake/first-frame path waiting
behind this loop, not a low frame rate. Measure from a physical touch to the
first `present`, not in frames per second.

**Refusing the exec is what stops a job, not killing it.** `0316` refuses exec
with EACCES for a list of names, set from `mondriankill=quiet` (the built-in
list) and replaceable at run time with `execdeny NAME[,NAME]` and `execdeny off`
on the USB channel. A refused exec is reported as a SIGKILL, so the crash
reporter counts it: over two four-minute windows of one boot with the UI up,
the eight-name list (`calaccessd`, the three speech synthesisers, `watchdogd`,
`bluetoothd`, `fairplayd.H2`, `aggregated`) produced 97 crash lines against 25
without it, 24 of them for each refused name, and the exec count went up, not
down. The list is a loss once the UI runs; it stays as a switch.
`MONDRIAN PROC: exec N crash M denied K` prints every sample, so a boot reports
its own churn, and the counters are cumulative, which is what makes two windows
of one boot comparable without a second boot.

**`watchdogd` is the loop the list cannot touch.** 24 to 31 crash lines per four
minutes in both windows, i.e. one every ten seconds, with or without its exec
refused: it dies inside its own libdispatch callback (`pc == lr`) after being
started, so refusing the *next* exec changes nothing.

**It dies because the boot arguments are not in IOKit.** The signal is
`sig 5 code 0x600000001` at `watchdogd+0xb620`, which is the `brk` after its own
`__os_crash("could not retrieve device boot-args")`: `watchdogd` reads
`IODeviceTree:/options` through `IORegistryEntryFromPath` and
`IORegistryEntryCreateCFProperty("boot-args")`, and this port publishes no
NVRAM node, so the lookup fails and its failure path is a trap rather than a
fallback. `0336` attaches an `options` node to the device-tree root with the
kernel's command line as `boot-args`; nothing writes it back, which is what an
NVRAM controller would be for. Measured, same four-minute window: watchdogd
went from 24-31 crash lines to 4, and the boot's own total from
`exec 1301 crash 210` to `exec 629 crash 59`. The four that remain report a pc
inside its `os_log` wrapper (`watchdogd+0xa620`), not the `brk` at `0xb620`, so
they are a second failure of the same daemon and not this lookup. A crash at
`+0xb620` means the `options` node or its `boot-args` property is missing again.

**The four heavy daemons spin only on the early-boot copy (measured
2026-12-18).** `ps -A -o pid,pcpu,time,comm` and `/bin/ps -M` found `vmd` at
96.5% (two threads, 27.4% and 69.3%), `mediaserverd` at 50.1%, `bluetoothd`
at 40-44% and `launchd` at 48%; none of them is a hooked image, and `ps -M`
showed the hot work on one or two threads while the rest slept. Killing `vmd`
(no KeepAlive, never returns) lowered the temperature from 56.4 to 47.1 C,
`launchd` from 48 to 24% and `bluetoothd` from 40 to 12%; killing `bluetoothd`
and `mediaserverd` let launchd respawn them and the new copies idled (TIME
0.35 s and 0.70 s over minutes), with the temperature at 43.2 then 40.4 C.
Neither the hook nor a missing sleep syscall is the cause: `select(0, ...,
{1 s})` sleeps a full second in `tools/seltest`, a `dispatch_main()` timer
binary idles at 0%, and the hot stacks are ordinary `CFRunLoop`/`posix_spawn`
work. The hook's one-shot `mondrian_reap_spinners` thread (60 s after
SpringBoard loads, only while uptime is under 900 s) sends SIGKILL to those
three daemons. On the next daily boot the ring logged `MONDRIAN REAP: killed
vmd[229]`, `bluetoothd[86]`, `mediaserverd[29]`; the respawned `bluetoothd[295]`
and `mediaserverd[296]` idled, `thermal` read **37.3 C level 0** in steady
state and HTTPS still answered `status 200 bytes 577`. The held audio aggregate
is also not spawned by default now; it needs
`/private/var/vm/mondrian-audio-hold` and sleeps in `pause()` otherwise
(`docs/MONDIAN_AUDIO.md`).

**The EPSS governor followed the P/E label, not the three clusters (measured
2026-12-18, kernel `0661`).** `0347` makes the board AMP with `HAS_CLUSTER`
off, so `ml_parse_cpu_topology` gives every P core (the three A710s and the
X2) `cluster_id` 1 and every A510 `cluster_id` 0. The governor compared that
field with the EPSS domain index: domain 0 (A510) followed the P cores, domain
1 (A710) followed the E cores, and domain 2 (X2) matched no core at all, so it
stayed at the thermal-capped row 12/20 (2246 MHz) while the phone was at
36-37 C. `0661` maps each core to its domain from the ADT `reg` core number
(Aff1 << 8: 0-3 A510, 4-6 A710, 7 X2). On the next boot the ring showed domain
2 decaying to row 0/1 (787-921 MHz), domain 1 at rows 1-3 (768-998 MHz) and
domain 0 following the background daemons at rows 7-12 (1132-1670 MHz);
`thermal` read **36.5 C level 0** with `d0 9/14 1324 MHz d1 1/17 768 MHz
d2 1/20 921 MHz`, and HTTPS still answered `status 200 bytes 577`. During a
Settings drag the ring now shows domain 2 at rows 17-18 (2822-2918 MHz) and
domain 1 at rows 7-10 (1440-1651 MHz), where the X2 had been capped at row
12 (2246 MHz).

### 3. The frame path is marginal

Even with a quiet system, the median frame is 11.0 ms and a scroll's extra
draws push the p90 past the period. This is the real cost once 1 and 2 are
gone; the levers are the draw count and the copy-out path
(`glflushdraws`, `glcopy`, `glfetch`), not the panel.

Measured with a CoreAnimation animation as the load (`mondrianunlock=1
mondriananim=1`, the probe square moving on the render server's clock): the path
holds **60 presents a second**, `copy avg 3.0-3.2 ms` (max 5.5), `late avg
3.5-3.8 ms` (max 16.6 once a window), `vsync avg 16.666 ms` with `over17` 5-7
and `drop 0`. Driving the same square from the display link instead
(`mondriananim=2`) moves nothing: the layer attaches to the key window
(`probe attached (480x1067, key 1)`) and no `probe moves` line ever appears, so
the client-side commit path is not reachable for a measurement until that is
fixed.

### 4. The UI can stop presenting, and then it stays dark

Two ways into the same end state: a lost compositor, which is still open, and
the idle blank, which `0342` closes.

Opening Safari brings up its window with `google.com` in the address bar and a
black page, `MobileSafari` exits 0x9, the `com.apple.WebKit.WebContent` helper
execs again, `pipelined` crashes, and from there `MONDRIAN FB: present 0/s` with
`touch 0/s` while SpringBoard keeps its heartbeat and does not crash. Treat a
black panel with a live ring as this state, not as a dead kernel: the USB channel
answers, and only a reset leaves it. The ring is what to read, and
`MONDRIAN FB: present`/`ev` are the two numbers that name it.
Measured 2026-11-19: the black page reproduces, but the home gesture still
presents, so the compositor is not lost in this boot; the `AA` menu opens and
draws white, and the address field does not focus under the synthetic touch. A
local page at `http://192.168.7.1:8000/` opens through `mondrian-open` and loads:
the host's HTTP server logs the page's icon GETs from 192.168.7.2, `pipelined`
exits 0 and no WebContent crash appears -- and the page still draws black.
Measured 2026-11-19: the `com.apple.WebKit.GPU` process creates 1440 x 1536,
1440 x 2622 and 1440 x 2625 surfaces with format `0x77333072` (`w30r`, 10-bit
RGB), and `0379`/`0380` read the first 16 bytes at both ends of its write lock:
all zero, seed 0, every time. SpringBoard's own `w30r` surfaces draw, so the
format is not the fault: the GPU process never renders into its page surfaces
because it draws through Metal, and this port has no Metal driver. Writing
`UseGPUProcessForDOMRenderingEnabled` and `WebKit2GPUProcessForDOMRendering` as
false in the app and global WebKit defaults does not stop the GPU process: it is
launched for the remote layer tree, not only for DOM rendering. The network and
the surface transfer are not the cause; the page does not reach the glass
because its renderer never runs. The URL path
uses `LSApplicationWorkspace openURL:withOptions:`; the `UIApplication openURL:`
variant aborted SpringBoard in a loop (sig 6, libc++abi terminate) because the
`mondrian-open` thread is not the main thread.

**Fixed 2026-12-16: turn off WebKit's GPU Process DOM Rendering.** With the
experimental default `WebKitExperimentalUseGPUProcessForDOMRenderingEnabled`
set to `false` in MobileSafari's container plist, `com.apple.WebKit.GPU` creates
8-bit `0x42475241` surfaces at 1440x2622 (bpr 5760) and Safari draws the page:
a local page with a yellow background, text and a PNG came out fully rendered
(`out/safari-final.png`, ring `MONDRIAN OPEN[...]: http://192.168.7.1:8000/safarip.html
-> 1`). `CAEnableDeepFramebuffer=NO` in `backboardd` alone left the page black
and was reverted; the BGRA remap probe was also reverted. The preference is
written straight to the container plist from the SpringBoard hook because the
injected `CFPreferences` call crashed MobileSafari in CoreFoundation
(`0393`); `/private/var/vm/mondrian-safari-domgpu` keeps the old default for an
A/B.

Measured 2026-11-21: with the UI up, the Control Center (swipe from the top-right)
draws its modules, and one state corrupts the left column — the connectivity
platter and the two below it — with a sheared blue/cyan block that survives new
frames. The trigger is the backdrop: opened over the home screen or over
Settings' root the sheet is clean on every open; opened over Settings > Bluetooth
the block is there every time. It is not the wallpaper (turning
`/private/var/vm/mondrian-nowallpaper` off leaves it) and not the sheet's own
blur (the background around the block is the correct blurred pane). The tree
dump names the platters' shared capture: each `MTMaterialView` is an
`MTMaterialLayer` with `groupName ControlCenterModuleBackground.modules`, while
the sheet background is `...modulesBackground` and draws correctly. The place
trace (`/private/var/vm/mondrian-gl-place`) shows what the platter samples: the
module capture is a 218 x 267 target that CoreAnimation's own programs 3 and 46
fill from the whole 1440 x 3200 screen. The group name is not the cause: with a
fresh SpringBoard, the first sheet over Settings > Bluetooth carries
`ControlCenterModuleBackground.modules` on its module materials (11 layers) and
the block is there, and `glgroup=0` leaves it there too. The cause is the
submission order: a draw that samples a texture written earlier in the same
submission reads the pixels from before the write, so the module backdrop
captured the frame before it (the wallpaper where the pane should be) and the
media module's next glyph was a blue blob. `glflushdraws=2` draws both correctly
and is the default now (`flush_draws` in `tools/gpu/eagl.c`); the Control
Center's frames stay at 12-17 ms. `glflushdraws=0` returns to the old behaviour
for an A/B. Do not walk the raw layer tree from the
Control Center pass: it runs on the main thread and a full `sublayers` walk there
froze the sheet at its blurred background on a second open (measured the same
day, main thread idle in `CFRunLoopRunSpecific` afterwards). The media module's
next button also shows a blue blob in some opens and the correct double arrow in
others.

The idle path had a second cause and it was ours. Until `0342` the driver
painted the framebuffer black when the blank fired, and the wake lived inside
`present()`: by then iOS has dimmed and stopped its own display link, so a tap
is delivered (`MONDRIAN HID: touch 0 down`) and produces **no present at all**.
Measured on a still lock screen: `panel blank after 30 s`, no wake line,
`present 0/s`, `panel 0/60 sampled ticks changed`, and the panel read 0.0 on
every capture afterwards -- the black paint had destroyed the only frame it
could show. The fix switches the panel off with DCS `0x28` (its RAM keeps the
image) and back on with `0x29` from the tick, so the wake needs no frame.

**The newer stack composes CoreAnimation (measured 2026-12-08).** With
`textured_fetches` accepting an extended-range attachment's raw `uint` view (the
fragment decodes it), the write planned unblended and the XR10 coverage dropped,
backboardd stays up: 0 `CRASH backboardd` lines, a device in backboardd,
SpringBoard and PosterBoard, and the compositor's frames in telemetry (`rp14
dr70 kpx38780 ctc≈22-23 ms`, about 43 a second under a swipe). The dock, the
Search pill and the dock icons come out as saturated noise while the widget's
opaque content is identical to the old stack's, so the corruption is in the
blurred and translucent materials and not in a dropped blend: the compositor
targets plain BGRA8 (see the measurement traps). The UI is therefore not usable
as the product, and the phone still runs the old stack for that.
**The fusion counters now read (measured 2026-12-08):** in backboardd,
`parks 12250, flush 12250, fused 0`. Every finishing encoder parks (the defer
conditions pass) and every park is flushed unmerged, so the rejection is in the
fuse conditions (`can_fuse_pass_specs`), not the defer ones. The OBS-5 `PF1`
report (`nmb_device_phase1_pf_report`, 12 words) is printed as a telemetry row
with the `counters::can_fuse_adjacent` reasons (body-unsafe, geometry,
attachment, load/store action, resolve/ineligible, none-active) to name the one
that fires. **Measured 2026-12-08 (swipes, new stack):** `pairs 14997, fused 0,
unsafe 12100 (80.7%), geom 2780 (18.5%), att 117, action 0, resolve 0`. So the
fuse step is rejected on `body_unsafe` for four fifths of the adjacent pairs and
on a geometry mismatch (the passes' area or layer count) for the rest; no pair
fails on store/load actions. The next question is which of `pf_body_unsafe`'s
sets - fences (`updateFence:`/`waitForFence:`), commands that interrupt the
rendering, shader writes outside the attachments, indirect draws, or depth tests
without a depth attachment - fires for CoreAnimation's encoders, then whether the
geometry mismatch is the per-layer offscreen passes (which cannot fuse with the
screen-size canvas ones) or a difference the fusion could accept. **Measured
2026-12-08: not the fences and not `memoryBarrier:`.** Removing either mark left
the counters where they were (`unsafe` 12 951/15 990 with fences unmarked, 12 682/
15 710 with the barrier unmarked), so the flag comes from a draw's body. The
draw-body conditions are now counted per cause and printed in the `PF1` row's
`causes` field (`cmd ind unsl wmem wnon alias loop shad dep`), with the PF1
snapshot grown to 21 words. **The execution counters' own reasons (measured
2026-12-08):** `can_fuse_pass_specs` now reports why the begin refused the parked
pass, printed in the `PFE` row (`vis cmd alias over resolve geom att action`).
Under a swipe the compositor read `PF fused 0 parks 8874 flush 8874`, and the
begin refused 8638 of them **on geometry** (`area/reach/layers/samples`), 0 on
the attachment identity's coarse check, 0 on the action, and none on visibility,
the command buffer, aliasing, over conflicts or resolving. The identity's
fields are counted per field (`PFEA`) and the only one that fires is `texture`
(236 pairs), so where the attachments disagree at all the textures themselves
differ. (The first `PFE` row printed the counters one word off - it read reason 7
under the `att` label - and the corrected row now maps reason `r` to `[10+r]`.)
The geometry's four fields are counted and printed (`PFEG`), and the answer is
`area`: 8704 of 8874 refusals are a different attachment extent (reach, layers
and samples are 0). Relaxing `area` alone moved every rejection to **`reach`**
(7524 of 8668): the render areas differ in Vulkan's own terms too. So the
adjacent encoders of a CoreAnimation frame draw into genuinely different
surfaces - the screen-size canvas and the layer-sized offscreens - and a parked
`vkCmdBeginRendering` has its render area fixed. Those pairs cannot fuse by
definition, and pass fusion is not the lever for this frame: what is left for 120
is the display path (the donor's `ca-triple-buffer`/`ca-free-wakeup` and the
direct scan), plus the extended-range blend/coverage for correctness.
**Measured 2026-12-08 on the product runtime: that verdict does not hold there** -
447 of 511 consecutive pass pairs carry exactly the same 1440x3200 render area, so
the accounting that produced the `reach` refusal is the newer stack's own (see
"the render area repeats"), and fusion is a lever on the product path.

## Measurement traps

- **The per-pass trace is not in the deployed bridge (measured 2026-12-08).** AdrenoMetal
  records every render pass - type 7 of `frames.trace`: extent, memory mode, format, `kpx`
  and the GPU's own begin and end - when the plug-in starts with `SHENG_DIAG`, which
  `sheng-diag=1` sets. On this port it never writes the file: the bridge the product bundle
  links (`out/m2v/out/libadreno_metal_bridge.a`) carries neither `frames.trace` nor the
  `sheng-diag` string, so it predates `out/m2v/AdrenoMetal`, and the records would also need
  Turnip's `tu_pass_ring_read`, which this Mesa does not carry. Booted with `sheng-diag=1`,
  created both cache directories by hand (`mkdir` answers 0, the writer does not make them)
  and read the path back: `rf ... at : -2` (ENOENT) with the directory listed empty.
  `tools/pass-cost.py` parses the file the day a build carries it. Until then a pass's area
  is only reachable scene by scene - the `K` row sums a command buffer's passes into one
  `kpx`, and the `FA` bins carry the previous frame's `kpx`, which is how the animation's
  4.5 Mpix against the home screen's 14.7 was named.
- **The kernel banner cannot prove a RAM boot once the active slot carries the same kernel (measured
  2026-12-08).** `cycle.sh` proves the boot by the `Darwin Kernel Version` line and an uptime under
  240 s; after the product image is built from the same kernel both images answer with the same
  banner, so a RAM boot that dies at the shim handoff and falls back to the active slot passes that check.
  The tell is the arguments: a boot meant to carry a test flag must show it in the dump's
  `MONDRIAN BOOT: args 60x bytes ...` line. Measured: a `cycle.sh --no-build` boot with
  `mondrianfb_fps=1` in the cmdline answered with the product line, no `MONDRIAN FB: fps` line at
  all and `fps flag in args: False`.
- **A gate line can pass while the diagnostic is absent (measured 2026-12-08).** `device: Turnip`
  comes from whatever bundle is loaded; a counter added to a newer bundle prints nothing when a
  parallel deploy of the older one landed last. Two deploys racing means the last boot wins, and the
  dump then carries the device line, 1130 `telemetry K` rows and **no** `MONDRIAN PASS` line at all.
  Check for the diagnostic's own line in the same dump before reading any number, and never run a
  deploy beside another job that touches the phone.
- **A dump without `device: Turnip` is not a measurement (measured 2026-12-08).** CoreAnimation
  picks its renderer once per process, at the window server's start: it asks Metal for a device
  and only when that answers nil falls back to GLES, and `MTLRegisterDevices` drops a plug-in that
  returns nil without a word. The boundary is invisible: the kernel says what it published
  (`MONDRIAN FB: IOAcceleratorES metalca 1 plugin MondrianMetal class HakiosMetalDevice`) and the
  plug-in says what it did (`device: Turnip ...`), and nothing between them says whether Metal ever
  opened the bundle. Read both lines in the *same* dump before believing any number from it -
  `MONDRIAN FB: layer ... canvas 1` proves the panel got frames and proves nothing about which
  renderer made them. Two failures are silent, in this order: the bundle directory missing (`wfile`
  does not create it) and a bundle whose `NSPrincipalClass` is not the class the kernel publishes -
  two builders write the same `out/gpu/MondrianMetal.bundle` with different classes
  (`MondrianMetalDevice` against `HakiosMetalDevice`), which a kernel carrying the class name from
  `0571` can never resolve. A push is only in effect on the next boot: `tools/deploy-userspace.sh`
  does not reboot and a respring does not reload the bundle.
- **The spacing of `telemetry K` rows is not the frame period.** The ring drops rows under
  load, so consecutive rows in a dump can be several frames apart: measured 2026-12-08, the
  `K` spacing read 10.0 ms and 16.0 ms for boots whose own `FA` bins put 43-45% of the
  frames at 8.8-9.1 ms. Use the `FA` histogram (`tools/frame-period.py`), which is the
  runtime's own binning of every command buffer's interval.
- **A quiet compositor swallows the synthetic touch (measured 2026-12-08).** Once the
  screen stops changing, the compositor stops encoding (`0 panel changes` in
  `usb-ring.py fps`, no new `telemetry K` rows for minutes) and the panel keeps the last
  frame, which reads as a freeze. In that state `usb-ring.py tap 208 750` did not open
  Settings and a stuck touch mark stayed on the wallpaper; after a reboot the same tap
  opened Settings, which rendered complete (`out/tap-after-reboot.png`). Before calling
  touch broken, confirm the compositor is live and reboot if it has gone quiet.
- **A home-screen frame is only comparable at equal `kpx`.** The same `rp7` frame reads
  `kpx14669` with the widget page up and `kpx9842` on the first page, so two boots that
  show a different page cannot be compared by `ctc` or by the period alone (measured
  2026-12-08). Pin the scene - Settings, or the same page - and read `kpx` before the cost.
- **The runtime's artifact cache is keyed by `NMB_RUNTIME_ID`, not by the code.** The bridge
  builds with a fixed `NMB_RUNTIME_ID` (`mondrian-degrade` here) and the cache namespace is
  that name, so a rebuilt runtime reuses the previous build's compiled pipelines: measured
  2026-12-08, a build whose fragment inputs had changed failed the pipeline with
  `NeedsInput(ColorWrites)` against the stale artifact. Bump the id (a new namespace) or
  clear `/private/var/tmp/m2v/runtime-<id>` on every translator or bridge change.
- **The compositor's colour target is plain BGRA8, so the extended-range work is not on
  its path (measured 2026-12-08).** The runtime's pass diagnostic (`pass c0 pf <metal>
  image <vk>`, now printed periodically instead of once per process) reads `pf 80 image 44`
  in backboardd, SpringBoard and chronod: `MTLPixelFormatBGRA8Unorm` into
  `VK_FORMAT_B8G8R8A8_UNORM`, a single-plane image of the format's own. No CoreAnimation
  pass on the home screen targets XR10 - the `w30r` surfaces exist only in boots that ran a
  poster extension or Photos - and neither `color::select_param` nor
  `FieldValue::FetchedColor` ever runs in the compositor, so it fetches no attachment
  either. Consequence: the extended-range blend and the raw-code fetch cannot be what
  corrupts the dock. The in-shader source-over is implemented in the newer translator
  (`BlendSpec` in `LoweringInputs`, planned in `stage_io::extended_color`, the destination
  through `color::pushed_texel` and `extended_range::tile_value`, `out = src + dst *
  (1 - src.a)` in `f32`, trimmed to the raw components at the store) and stays disabled in
  `color_writes::extended_range_colors`; do not spend another boot on it for this
  corruption.
- **What the new stack's corruption is (measured 2026-12-08).** Comparing the two stacks'
  screens: the widget's opaque content is identical, and what is wrong is exactly the
  blurred and translucent materials - the dock's backdrop, the Search pill and the dock
  icons drawn through them - which come out as saturated salt-and-pepper noise, plus black
  speckles outside the widget's rounded corners. Noise rather than sheared or mis-scaled
  content says those passes sample memory nothing wrote (an intermediate left
  uninitialised, a mip level never generated, or a sampled view of a second image), which
  is a runtime binding or store problem and not a blend formula.
- **The refusal's tail never reaches the ring.** The plug-in's stderr capture
  prints a long line in `fgets` chunks of 399 bytes and logs only chunks that are
  among the first 40 or contain `metal2vulkan:`; a runtime refusal's `symbol:` sits
  past the first chunk and is silently dropped. The journal that would hold it is
  written under the cache directory (`/private/var/db/m2v` or
  `/private/var/tmp/m2v`) when the render server's trace directory is not
  writable, and the stale file at
  `/private/var/tmp/NativeAdrenoMetal.trace/pipelines-57.log` is *not* this boot's
  (it is appended across boots, and with the sandbox refusing the write it never
  changes). Read a refusal's symbol by making the frontend print it in 100-byte
  chunks, not by pulling that path.
- **The render server's pipeline journal is not per boot.** Its path is
  `/private/var/tmp/NativeAdrenoMetal.trace/pipelines-<pid>.log`; the frontend
  unlinks it only when the trace directory is *not* writable, and in the render
  server it is, so each boot appends to the previous boot's file and the same pid
  (57) names it. A pull after a reboot can show the last boot's refusals as if
  they were this one; delete the file over the ring (`usb-ring.py del`) before a
  boot whose journal is to be read, or read only the entries whose `t=` follows
  the boot's.
- **A runtime refusal arrives cut in half.** The frontend keeps the first problem in
  a fixed buffer and the CA plug-in asked for less than that, so the boot's
  `BelowFloor { missing: [...] }` stopped at the first requirement and read as if
  the device were missing one thing. Both buffers were 200/256 bytes; the port's
  copies hold 2 KiB and the frontend also prints the refusal to stderr in
  100-byte chunks (`native-metal refusal N: ...`), which the plug-in's stderr
  capture reaches the ring with whole. Widening the plug-in's own buffer alone does
  nothing: the cut is the frontend's first-problem buffer, not the log's.

- **A panel capture in the same second pollutes the frame numbers.** Right after
  `usb-ring.py screen` the copy reads 3.9 ms and `tick rec0` 20-22, against
  2.8 ms and 2-8 with the same image and no capture: take the capture after the
  flicks, never before.
- **A corrupt iOS root looks exactly like a compositor fault.** Measured
  2026-11-17: `hfs_mark_inconsistent: Runtime corruption detected on iOSRoot`
  31 268 times in one boot. Two consequences that read as other bugs: the ring
  is 4 MiB and the repeated line fills it, so the early boot lines are gone and
  the log looks like it simply never printed them; and SpringBoard's main thread
  stops draining its queue (`MONDRIAN UI: lock step stuck; reposting`) with
  `fps 0`, `touch 0/s` and a panel that keeps its last image. That is
  indistinguishable, from the ring alone, from a display that slept or a
  compositor that hung, and a reboot does not clear it -- the forced `fsck`
  still leaves 1357 marks in the next boot. Check `hfs_mark_inconsistent` first
  in any boot that stops presenting, and restore
  `backup/ios-root.simg` when it is there.
- **A verified-clean root degrades because a catalog record can claim more bytes
  than the blocks it owns.** Measured 2026-11-18:
  `backup/ios-root.simg` expanded and checked with `fsck.hfsplus`
  ("appears to be OK"), written to `userdata`, and the first boot on it already
  produces them: `knowledgeC.db-shm` at 32768 bytes with **one** block, and a
  fresh 37-byte file with **none** every boot (a new cnid each time, so they are
  created then). Each such record fails `hfs_getnewvnode`'s size-versus-blocks
  check, which returns `EINVAL` and calls `hfs_mark_inconsistent` -- ~9 000 marks
  a boot, the number that decides whether the screen keeps presenting (see the
  first bullet of this section). Two paths make them:
  `ExtendFileC`'s deferred allocation (`kEFDeferMask`) grows `ff_size` and
  `ff_blocks` together without touching the disk; when the reservation is given
  back for a real allocation (`ff_blocks -= loanedBlocks`,
  `ff_unallocblocks = 0`) and that allocation or its extent record fails, the loop
  breaks with the size advanced and the blocks missing, and
  `hfs_prepare_fork_for_update` -- the last gate before `cat_update` -- only had
  its fast path look at invalid ranges, so the record went to disk as is. `0365`
  makes that fast path require the size to fit the blocks, so the existing trims
  cap it. Separately, `TruncateFileC` assigns `ff_blocks` *before* it frees and
  leaves through `ErrorExit` on the first failed `BlockDeallocate`, and
  `BlockMarkFreeInternal` reported a range that was already free as `EIO`, the
  code for a real read or write failure, marking the volume on the way out: a fork
  whose blocks were already free ended with a zeroed count and its extents still
  listed (`write id=84595901 size 850 blocks 0 extents 4012768+1, was blocks 1`
  next to `free 4012768+1 asked by mobileassetd`). `0363` gives that case its own
  code and finishes the truncate: measured, the failed frees fall from **275 in
  one boot to 4 in the next**. Neither can repair a record already on disk, because
  the check refuses it with `EINVAL` before anything can open it -- and a file that
  cannot be opened cannot be written back into shape. `0364` clamps that descriptor
  to the bytes its blocks can back before the check runs, so the file opens at its
  real length and the next `hfs_update` stores it. Measured with all three in
  place: **0 marks and 0 bad vnodes in two consecutive boots**, no record written
  with a size beyond its blocks (`writes 0`), and the failed frees still falling
  (275, then 4, then 9 of a different set). The 32768-byte records healed on disk
  during the first boot -- they are rewritten, so the clamp is stored -- and what
  remains is four small files with a size and no blocks that nothing writes; they
  are presented empty on every boot and mark nothing. `0355` flushes the root with
  `MNT_WAIT` before `reboot`/`poweroff`, which keeps a hard reset from adding to it.
- **`fsck` does not look for two forks claiming one block, and only an audit can
  say whether there are any.** `fsck.hfsplus` compares the bitmap with the *union*
  of every fork's extents, which passes when two files overlap. Measured
  2026-11-18 with `tools/hfs-audit.py` on the original dump and on the repaired
  image, byte for byte the same numbers: 0 overlaps, 0 records whose size exceeds
  their blocks, and the bitmap's free count equal to the header's. The extents
  overflow file does hold 3 extent records past the end of their fork, left by a
  truncate that failed to delete them, but `SearchExtentFile` stops at the fork's
  `totalBlocks`, so the kernel never reads them and they are not a defect. Reading
  them anyway invents overlaps with whichever file owns those blocks today -- an
  earlier version of the tool reported 52 that way. Keep the `totalBlocks` filter,
  and keep a running end when sweeping: comparing each extent with the one before
  it misses the nested claims. The tool is the check, in seconds and without a
  boot: bitmap against the header, overlaps, and sizes against blocks.
- **`panel 0/60` does not mean "not presenting".** It counts sampled ticks that
  changed, so a still screen reads 0/60 too -- a lock screen with the clock, the
  date and the camera button, captured 191 s into a repaired boot, reads 0/60.
  The proof that nothing is being presented is the *capture*: the Apple logo of
  the bootloader, i.e. the last image the panel was given, kept while SpringBoard
  runs (`SMP` lines keep counting). Measured 2026-11-18 on a root with 12 000-27 000
  marks: logo, 0/60, `present 0/s`; on the repaired root, with 2 500 marks: the
  lock screen draws. So the number of marks does not decide presentation either;
  the capture does, and `grep -c hfs_mark_inconsistent` only says how far the
  volume has drifted.
- **Measure the glass, not the counters.** `tools/usb-ring.py fps N` hashes
  eight panel rows over the ring about 30 times a second and counts the
  changes: that is the frame rate the eye gets. `fps` counts swaps, `present`
  counts the driver's own presents and `mondrian-gl: rate` only sees frames
  that end in the GL shim's flush, so each answers a narrower question;
  `panel n/120` is what actually reaches the glass, and `gap avg/max` measures
  between `swap()` calls, not between frames on the panel. `mondrianfb_verbose`
  delays the tick and must not be used to measure fluidity. The row
  sampler counts only what moves: a still screen reads 0 while the compositor
  is healthy, so pair it with two `screen` captures and diff them (PIL is in
  the WSL image) before calling a boot frozen. It also under-reads a *small*
  moving layer: with the probe animation running, the driver counts `fps 60`
  and `present 60/s` while the sampler reports 7-14 changes a second, because a
  120 pt square crosses those eight rows only now and then. For an animation,
  read the driver's line and use the sampler only to prove the glass moves.
- **`stat()` is refused to a daemon in `/private/var/vm`; `access()` and
  `fopen()` are not.** Measured 2026-11-17: a probe armed by a file's mtime
  never fired -- in SpringBoard and in backboardd -- while the same file could
  be read at load. Arm a probe by comparing the file's *content* (a counter, or
  the rectangle itself), never by `stat()`.
- **Do not ask the display for a picture while SpringBoard is starting.**
  `CARenderServerRenderDisplay` exists and returns pixels, but calling it during
  startup leaves the phone on a black screen with a spinner, with SpringBoard
  alive and the compositor stopped; a respring does not clear it and only a RAM
  boot does. Take such a picture only on the running home screen.
- **The probe can kill the app it measures.** With `mondriananim=2` the probe
  moved with `-setPosition:`; that lookup fails on this runtime (the
  `mondriandnr=1` log reads `class CALayer sel setPosition present 0`, caller
  `-[MondrianLinkTarget tick:]`), and an uncaught exception inside a
  display-link callback takes SpringBoard with it -- which reads as "SpringBoard
  crashes when leaving the lock screen", not as a probe bug. The move now uses
  `-setFrame:`, the call the attach path already makes, and `mondriananim=0`
  keeps the probe out of the frame path entirely. Any code that runs per
  vsync must not be able to throw.
- **A still screen legitimately reads 0.** With the probe off, `fps` reads 0 at
  rest and 4-7 during a swipe while the compositor draws 24-43 fps; only two
  captures settle whether frames reach the glass.
- **`glwait=0` wedges the board.** Booted 2026-11-11 with `glwait=0`: the
  gadget enumerated and answered for about a minute, then went silent (RX 0, no
  ARP, `fastboot devices` empty) with the kernel still running. Recovering
  needs power + volume down, so only try it with the buttons in reach.
- **The power key toggles the panel.** Pressing it on a lit screen blanks it
  (`MONDRIAN FB: panel blank (power key)`) and a second press wakes it
  (`panel wake (power key)` + `panel on (dcs)`). Injected touches wake it as
  well: `tools/usb-ring.py tap` ends in `mondrian_hid_touch`, the same call the
  touch driver makes. Send both edges of a synthetic press (`key 0 down`, then
  `key 0 up`): a held key auto-repeats, and each repeat blanks again right after
  the wake.
- **Injected input does not drive SpringBoard's lock screen.** Measured on the
  lock screen: the unlock gesture (`swipe 720 3150 720 900 250`) leaves
  `panel 0/60 sampled ticks` with `1 present/s` and byte-identical captures, and
  a tap on a modal button ("Turn On Siri") does the same. The events reach the
  driver (`MONDRIAN HID: touch 0 down`), so it is SpringBoard that ignores
  them: a UI test must not assume it can unlock the device, and a transition has
  to be produced by the port (`mondriananim=2`) or by a boot.
- **A synthetic tap does not move a UISwitch; a short drag does.** Measured
  2026-11-21 on Settings > Control Center > "Access Within Apps", a local
  preference with no daemon behind it: `usb-ring.py tap 1256 626` left it On;
  `swipe 1330 626 1200 626 150` turned it Off and the knob drew on the left;
  the reverse drag turned it back, and the state survived a Preferences
  relaunch. Control Center's own controls take a plain tap -- its Bluetooth
  toggle put up the iOS 16 "Disconnecting Bluetooth Accessories Until Tomorrow"
  alert. The Settings > Bluetooth switch takes the same drag and raises iOS
  16's "Turn off Bluetooth?" alert, but confirming it leaves the Inquiry
  cadence unbroken (`docs/MONDIAN_WIRELESS.md`): the gesture path is not the
  fault, and the pane's dimmed title or spinner is the manager's state, not the
  radio's. `tools/wsl/verify-local-switch.sh` runs the tap/drag comparison.
- **Settings rows are 108 px tall and the list shifts when the large title
  collapses.** Measured 2026-11-21: a tap 3 px into the General/Control Center
  boundary opened General, and after a pane was dismissed the same y landed on
  a different row. Capture the list, aim at the row centre (General 1984,
  Control Center 2078 on the expanded layout), and capture again to confirm
  before the next tap.
- **An app that is not installed still shows a home-screen icon.** Measured
  2026-11-21: `rf /Applications/Photos.app/Info.plist` answers `-2` while
  Preferences, Safari and App Store return `bplist00`; the Photos icon sits on
  the home screen, its widget reads "No content available", and a tap on the
  icon does nothing. Read `rf` before calling a missing launch a SpringBoard
  fault.
- **`0402` reaches every app in `/Applications`, not only Preferences.**
  Measured 2026-11-21: Safari logs `loaded in MobileSafari` and hands 27x39 and
  49x50 surfaces to QuartzCore with its toolbar drawn; App Store logs
  `loaded in AppStore` and hands 60x60 surfaces (its content stays at LOADING
  without a network); Control Center draws its whole grid, brightness slider
  included. `tools/wsl/verify-second-app.sh NAME X Y` opens an icon at a
  coordinate taken from the same boot's capture and reports the load line, the
  callers, the server's zero-format copies, present and crashes.
- **Control Center shows a home-screen strip across its lower quarter.** Measured
  2026-11-21 on a live boot, reproducible on every open: the sheet draws its
  tiles correctly, but the bottom ~760 of 3200 rows show the home wallpaper and
  icons at full brightness (no dim), with a hard seam at the boundary. It is the
  same over the home screen and over an app, and identical in captures four
  seconds apart, so it is a composited image, not a transition frame. The
  compositor names its own copies of the display surface (`MONDRIAN FB: layer 0
  surface 2/3 1440x3200`) and the seam survives both, which puts it in the GL
  picture/backdrop draw (`tools/gpu/eagl.c`), where CoreAnimation draws only the
  changed box and our renderer keeps the rest of the surface. The bridge does not
  run in SpringBoard and `mondrianwallpaper=1` is absent. OPEN.
- **locationd crash-loops and forks ReportCrash each time.** Measured
  2026-11-21: `CRASH locationd ... sig 11 code 0x100000001`, 5 crashes by the
  third minute of the boot and 8 by the fifth, `Process[229] crashed: locationd.
  Too many corpses being created.` The UI still presents (48/s during a launch
  animation) but the churn costs CPU; `grep -c 'CRASH locationd'` before blaming
  the renderer for a low frame rate.
- **A blanked panel keeps its last image.** `0342` switches the panel off and
  leaves its RAM alone, so a capture taken while it is off shows the frame from
  before the blank: an old clock, not a frozen compositor. A capture that reads
  0.0 means the panel rejected `0x28` and the black-paint fallback ran.
- **`cpufreq=0` disables the idle accounting** (`md_governor` gates the idle
  hook), so the busy figure reads 100 %. Keep `cpufreq=2` when the CPU line
  matters.
- **The sampler perturbs what it measures.** 200 stack samples at 1 ms, every
  5 s, in every injected process. It suspends the busiest thread 200 times per
  burst; it now starts only with `mondrian_ui_sample=1` (`mondrian-ui-hook.m`,
  `start_heartbeat()`), and the per-process CPU line replaces it as the cheap
  default.
- **The boot arg `mondrianfb_blank` is a fallback timer** (seconds without a
  present, 0 disables it), not the power key. The board carries 30, and the
  2026-11-19 lock-screen test blanked and woke three times with no reset
  (line 40 above).

## Next probes

1. Done: the sampler is behind `mondrian_ui_sample=1` and the kernel prints
   `MONDRIAN CPU: top name(pid) N% ... in Nms` every 5 s
   (`mondrian_sample.c`). That line is the decisive measurement for fault 2:
   launchd churn, crash reporting, or a kernel thread.
2. **Brightness and the battery.** Done as `0305` and `0304`: the brightness is
   one DCS long write out of a fixed low page, sent by the tick behind a pending
   flag, and the battery is a 2 s thread that publishes an `IOPMPowerSource`, so
   the frame path gained a bool test. Check it at the panel with
   `usb-ring.py bl LEVEL` after a boot.
3. **The crash loop, if the UI still feels slow.** A boot with the probe off
   still logs ~160 crashes and ~800 execs: `watchdogd` (SIGTRAP `0x600000001`,
   `pc == lr` in its own libdispatch callback, every ~10 s), the speech trio
   (`SiriTTSSynthesizer`, `MacinTalkAUSP`, `KonaSynthesizer`) and `assetsd`.
   Pinning every cluster to its top row (`cpufreq=1`) does not move the frame
   cost (median 19.9 ms against 20.0 ms), so the governor is not the limit: the
   frame waits 13-15 ms for the GPU to finish drawing. Measure from a touch to
   the first `present` before optimizing draws.
4. A/B the frame path (`glcopy`, `mondrianfb_fps=0`) on a
   screen something is actually animating. `glwait=0` and `glflushdraws=0` are
   off the table: the first loses half-drawn frames, and `0` was measured on
   2026-11-21 to shear the Control Center backdrop into the wallpaper and turn
   the media glyph into a blue blob; `2` is the default for that reason. The
   cost left is a 9.8 ms full-canvas `glReadPixels` on every App Library swipe
   (measured 2026-11-28) and 17 submits per switcher frame: both live in the
   GPU path (`tools/gpu/eagl.c`), not in the UI hook. The wait itself is 2.4-6.2 ms of a frame (`waiting` on the
   `mondrian-gl: frame` line), so the open question is how many frames the
   submission path can hold in flight: a third one would let the CPU run a frame
   ahead without skipping the wait. TODO, not measured.
5. **App Library transparency is a Metal result, not a backdrop-key result**
   (measured 2026-11-28). Two boots of the same image, one with the hook's
   backdrop fix and one with `mondrianbackdrop=0`, both show grey category cards
   with the wallpaper gradient behind them; disabling the fix only adds a black
   wedge at the panel's top-right corner. Keep the fix. `AdyaGMD/ios-spes` and
   `andyleenz/pixel3-ios` get the Library's blur by giving CoreAnimation a
   GPU/Metal device; the 600-repo survey in `REFERENCE_FINDINGS.md` has the
   donor list. A third A/B with only `allowsInPlaceFiltering` disabled
   (`mondrianbackdrop=1`) left the substitute colour and occlusion keys alone
   and drew horizontal line artefacts over the lock screen, so the three-key
   fix stays. The stock wallpaper now works without the GPU path:
   `tools/wsl/install-stock-wallpaper.sh` converts the iPhone X iOS 16 still
   (`7400.WWDC_2022`) to PNG off the phone and stages it at
   `/private/var/vm/mondrian-wallpaper.png`. A RAM boot that dies and falls back
   to the active slot loses these staged files: the next good boot shows the old
   gradient and slate cards even though the kernel is current. Re-run the
   installer and respring before judging the UI after any failed boot.
   `mondrian_wallpaper_image()` prefers the staged still over the generated
   gradient when a debug opt-in asks for it (since 2026-12-17 it is never
   painted by default: the system wallpaper draws and the hook leaves it
   untouched). Measured 2026-11-28: the ring logs
   `MONDRIAN WALLPAPER: stock PNG loaded ...` and a screen capture shows the
   real WWDC 2022 artwork behind the icons and dock. The HEIC asset is never
   committed; only the converter is.
   The cards no longer need a GPU blur either: `install-stock-wallpaper.sh`
   also stages a 36 px Gaussian blur at `mondrian-wallpaper-blur.png`, and
   `mondrian_wallpaper_blur_image()` sets it as the `contents` of each App
   Library card in place of the old slate square (82/93/107 at 0.97). The icon
   bitmap is transparent between its four tiles, so the wallpaper's colour
   reads through. Measured 2026-11-28: the ring logs `card material = blurred
   wallpaper` and a settled capture shows all four cards with the artwork's
   colour and continuous corners -- neither backdrop boot-arg did this.
   The home wallpaper layer used to be painted from `CARenderServerRenderDisplay`,
   a picture of the screen it was itself painting: a staged stock still decoded
   (`MONDRIAN WALLPAPER: stock PNG loaded`) but never reached the glass, so the
   fallback gradient stayed on screen forever. `mondrian_wallpaint()` now prefers
   the staged still and only renders the display when no still decoded. A boot
   that fails and falls back to the active slot loses both staged PNGs, so re-run
   `tools/wsl/install-stock-wallpaper.sh` before judging the wallpaper again.
   During an App Library swipe the live backdrop blurs the wallpaper, but the
   settled view used to be covered by `mondrian_library_image()`, a painted
   substitute, so the blur vanished as soon as the gesture ended. Measured
   2026-11-28: once the home wallpaper is the real still, the live backdrop
   blurs the settled Library too, so the hook now paints **no background** and
   lets CoreAnimation do it (the ring logs `live backdrop, no painted
   substitute`). The old painted background is kept behind
   `/private/var/vm/mondrian-library-substitute` (a file with `1`) for an A/B.
   A host-generated blur PNG was tried in between: it works but is static and
   too bright, so it is not the default; only use it if the live backdrop
   regresses to grey. `mondrian-nolibrary` still disables the whole step.
6. **The category names are drawn by the hook** (measured 2026-11-28).
   `SBIconLegibilityLabelView` renders them black even though the backdrop is
   dark. The glyph colour is baked in before CA sees it: hooking the settings'
   `_configureForStyle:contentColor:`, `primaryColor`/`secondaryColor`, their
   initialisers, `NSString -drawAtPoint:/-drawInRect:withAttributes:` and the
   CGImage in `-setContents:` changed nothing (no hook fired). The model does
   answer `-icon:displayNameForLocation:` with the name, so
   `mondrian_library_cards` adds a white `UILabel` over the card's bottom edge
   at the same frame. On unless `/private/var/vm/mondrian-whitelibrary` holds
   `0`. Verified on a full RAM boot: all four names (`Suggestions`, `Social`,
   `Utilities`, `Photo & Video`) read white, no crashes, and the cards keep
   their material. **Beware the missing `alloc`**: sending `initWithFrame:` to
   the `UILabel` class instead of an allocated instance crash-looped
   SpringBoard on the App Library swipe; always allocate before init.

6. **Arcturus Engine, the pass-ceiling donor (2026-12-10).** The 120 Hz
   ceiling is the compositor's 14 encoded passes and the per-frame 9.8 ms
   `glReadPixels`, not the GPU clock. `oosexgang/hakios-xnu-kernel`
   `graphics/arcturus` (MIT, iOS 16.5 arm64) is a direct PM4 engine with an
   in-process AIR→NIR→ir3 compiler and an adaptive GMEM/sysmem pass scheduler;
   its `runtime/ArcturusEngineCA.m` is a working `_MTLDevice`/`MTLDeviceSPI`
   CoreAnimation plug-in. Try it as the CA device (replacing the Turnip path) or
   take its scheduler/shaders into `tools/gpu/eagl.c`. Details and clone path in
   `docs/REFERENCE_FINDINGS.md`, "Metal".

7. **GLES composites the swipe at 108-119 fps, and the panel corruption follows both renderers
   (2026-12-11).** Booting with `mondrian_gpu_hook=1` (backboardd on the GLES injector, no
   metal2vulkan in the compositor) and `mondrianfb_fps=1`, twenty page swipes over twenty seconds
   read `fps 119, 117, 115, 114, 112, 110, 108` with `copy avg 2.3-3.5 ms` and `gpuwait 1.1-2.7 ms`,
   against **53 fps (18.71 ms weighted, 1041 frames)** for the same gestures on the Metal product; the
   App Library's own swipes read 113, 90 and 79, and `mondrian-gl: rate` confirms the client side
   (`116 frames in 1257 ms, 92 a second`). The launch tap missed the icon, so the launch still has no
   GLES number.
   The corruption is not the renderer's: the first App Library capture on that boot is clean, and
   after a further tap and swipes the same screen returns with a black band across the top (a hard
   edge at about row 620) and horizontal streaks over the lower half while the frame rows read
   `fps 1` - the screen is static, the copy rewrites the whole panel every second from a 1440x3200
   surface with `bpr 5888` into `row 5760` (the shape log's only entry, `mask 0x80000007`), and the
   corruption survives the rewrite. The surface itself carries it, so the compositor's writes and the
   display's read of the same surface race while the UI animates. Next test: two captures a second
   apart on the static corrupt screen, then a copy pinned to a frame the compositor has retired (a
   second surface) - the double-buffer question the in-place note raised from the other side.
   The GLES line is 605 bytes: the board's line with `mondrianmetalui=1`, `mondrianaudioprobe=2`,
   `mondrianautolock=86400` and `mondrianbt=1` dropped and `mondrian_gpu_hook=1 mondrianfb_fps=1`
   added; the 607-byte ceiling is why four tokens go, and audio loses its boot probe with them.
   **It is the default since 2026-12-11**: the board line now carries `mondrian_gpu_hook=1` in place
   of `mondrianmetalui=1`, and a ring-driven run (twelve 300 ms page swipes, `mondrianfb_fps=1`)
   reproduced fps 92-115, peak 115, `copy avg 3.7-5.1 ms`, `gpuwait 2.1-3.5 ms`.

8. **The panel is a single buffer, so the copy races the scanout (read 2026-12-11).**
   `MondrianFramebuffer` never allocates a frame: `fPhys = video.v_baseAddr` and
   `fPixels = mondrian_early_fb_va()` are the ABL's splash framebuffer at `0xb8000000`, and the SSPP
   scans that same memory while `swap()` copies 18.4 MB into it in 2.3-3.5 ms of an 8.33 ms period.
   The display therefore reads a buffer that is being rewritten, and the tear line follows the copy:
   that is the black band across the top and the streaks below, why they appear only while the UI
   animates, and why the last torn frame stays once the compositor stops presenting (two captures two
   seconds apart are byte-identical, `out/st-a.png` = `out/st-b.png`). It is neither the renderer (GLES
   shows it too) nor the copy's geometry (the shape log's one entry covers the whole panel with the
   right strides). The fix is a second panel buffer: write the back one, flip the SSPP's source to it
   at the vsync the framebuffer already tracks (`fLastVsync`), and never copy into the buffer being
   scanned - `mondrian_scan_src0` already programs that address for direct scanout. It costs 18.4 MB
   and one address in the flip; the copy itself stays, and with it the 2.3-3.5 ms.

9. **The App Library substitutes are off by default; the system wallpaper shows
   (measured 2026-12-17).** Earlier boots painted a staged still under the library and
   its blur into the category cards to hide the live `CABackdropLayer` streaks on the
   GLES renderer (measured 2026-12-16: `out/posthook-applib3.png`). That replaced the
   user's own wallpaper in App Library and home. The hook now leaves the system
   wallpaper and the library backdrop alone by default: `mondrian-wallpaper-fill`,
   `mondrian-wallpaper-overlay`, `mondrian-library-substitute` and
   `mondrian-cardblur` are opt-in debug markers only, and the deploy scripts delete old
   triggers. A kernel with this hook logs `live backdrop, no painted substitute`, no
   `stock PNG loaded` and no `painted` lines; `out/wp-fix-home.png`,
   `out/wp-fix-applib.png` and `out/wp-fix-lock.png` show the system Pride wallpaper on
   home/lock and its live blurred backdrop in App Library with slate card fallbacks
   (no staged wallpaper layer). The small pill below the
   Apple logo during boot (panel x 648 growing right, y 2126..2142) is not
   the system ProgressUI progress bar: hiding both backboardd PUI windows
   removed the logo and left the pill (measured 2026-12-17), and the GL
   place trace over that rect never saw its colours in the render target.
   `0638` scrubs it in the present copy when the dark/grey/dark band
   pattern is present in any column of the rect; the writer is still
   unnamed, so treat any new claim about its source with suspicion until
   a scrub log line (`MONDRIAN FB: dot scrub`) is seen next to it. Point 8's scanout race is separate and still unmeasured with
   a capture on the glass.

10. **The double-buffer prototype alternated frames and was removed (measured 2026-12-16).**
    A second frame at `0xb91a0000` inside the carve-out, with `present()` copying to the
    back frame and the tick flipping SRC0 before `CTL_START`, booted (`MONDRIAN FB:
    double buffer 1 front 0xb8000000 draw 0xb91a0000`) but the glass flickered between
    the lock screen and SpringBoard and a capture mixed successive frames row by row
    (`out/dbuf-home.png`). `mondrianfb_dbuf=0` restored a stable screen during the test
    (`double buffer 0`) and the patch was removed from the series. A next attempt needs
    the flip tied to a completed panel frame instead of one per present, and capture
    pinned to one front buffer. Separately, the App Library substitute must paint only
    `LibraryPodFolderView`: painting `SBRootFolderView` with the staged still covered the
    user's wallpaper (lock showed Pride while home showed the staged Clownfish). The
    SBRootFolderView paint was removed, and with the WWDC 2022 still and blur staged plus
    `/private/var/vm/mondrian-wallpaint` armed, home and App Library now show the same
    wallpaper family (`out/final-clean-home.png`, `out/final-clean-applib.png`).

11. **120 Hz refresh and 480 Hz touch sampling are requirements, not current
    facts (measured 2026-12-17).** The panel timing is switched to 120 Hz
    once (`timing@2` command sequence from the live DT) and the display tick
    is fixed at 120 Hz; CoreAnimation's published mode is that same 120 Hz
    timing. The tick only copies records that are queued, so at rest it
    costs the timer and the touch wakeup, not a frame copy; the heat under
    motion is CPU/GPU work, which `0635` caps (first step 76 °C: idle about
    65 °C, brief level-1 excursions to 77.1 °C during switcher drags, back
    to level 0 near 68 °C in the same drags, no runaway). A 120-to-60 panel
    mode switch on idle is not implemented: it needs the 60 Hz timing
    sequence (`timing@0`/`timing@1` in the DT) coupled to the tick period
    and to tsleep-fed consumers (touch wakeup, sampler tick), and that
    coupling is unmeasured. Touch publishes at most one event per display
    tick (120/s) and the part itself produces reports at about 100 Hz in
    the current firmware configuration. Measured with a diagnostic boot
    (`mondrianfb_fps=1 mondrianfb_verbose=1`, 2026-12-17) during a real
    finger drag in Settings: published-event gaps averaged 8333 us with
    no gap over 14 ms (the publications include retained-position repeats
    from `0639`), while swaps ran at 81-102/s with present-gap averages
    near 10.5 ms and maxima of 84-148 ms about once every one to two
    seconds, and the GL profile read 6.6 ms in calls plus 1.7 ms outside
    with 22 submits a frame. Drag-along judder is therefore renderer
    frame production sitting on the 120 Hz budget, not input cadence:
    `0639` removed the finger-up/down churn and the judder stayed.
    480 Hz sampling needs the scan-rate
    configuration the vendor writes for its game mode. Our ic_info parse
    reads `counts 0 6 0 0 0` (no active scan rates listed), which is either
    a parse offset error or proof the config block carries the rate
    elsewhere. Next step for that item: dump the full 193-byte ic_info and
    the config block the vendor driver writes, against mainline
    `goodix_berlin`, before writing any register.

12. **Frames now reach the glass in full, the panel is kicked on demand and
    the renderer is the next front (measured 2026-12-17, kernel 13:48).**
    `present()` skipped the layer whose surface was `fSurface`, a leftover
    from `0085` when that surface was the panel memory; since `0115` it is
    ordinary VM memory and CoreAnimation alternates it with its own surface,
    so half its frames were dropped (`fps 119 present 119` with
    `panel 30/120`, `out/rp-ring.txt:8069`; the one boot without surface 1
    read `panel 85/120`). `0640` copies it like any other layer, counts
    copies per surface (`def`/`oth`) and kicks the command-mode panel only
    when a frame or scanout changed (`kick done/busy`), since the panel
    keeps its frame between starts. Measured at rest on the home screen with
    the live Clock icon: `fps 10 present 10 intf +10 kick 10/0 def 5 oth 5`
    (before: 120 kicks a second for an unchanged 18 MB frame); on a home
    page without the Clock: `fps 0 present 0 intf +0 kick 0/0`.

    That idle Clock redraw (10 fps) also kept the `0631` GPU idle vote from
    firing: its rule wanted a full second with no submission, so `gpuperf`
    read 13 (900 MHz) on an idle phone. `0644` votes the idle OPP (index 2,
    285 MHz) on **presented frames**: two 250 ms windows at <= 24 frames/s
    with no finger down; a finger down or a window above 24 frames/s votes
    the active OPP back. Counting submits (the first form of the rule)
    misread the Clock: one 10 fps frame carries 10-13 submits, so
    `gpuperf` stayed 13 at rest on the home screen (measured on the 14:02
    image). On the 14:10 image the vote holds: `idle vote 2 (285 MHz) 3
    frames/s`, `gpuperf 2` for a full minute on the home screen with the
    live Clock, and the idle reading is 66.9-68.9 °C against 70-71 °C
    before (level 0). The idle GL profile on this kernel reads 7.5-7.9 ms a frame in GL
    calls plus 1.8-1.9 ms outside, with 14 submits a frame (program reads
    the picture 10, texture written 3, draw after a picture read 2): the
    flush rules in `tools/gpu/eagl.c` are the next cost, and
    `/private/var/vm/mondrian-gl-flush` selects the mode at run time (0 the
    old default, 1 without the picture-read submit and with the fetch
    flush off, 2 with the texture rule limited to textures actually drawn
    into, 3 no shim submits), resetting the profile counters on a change
    (`docs/COREANIMATION_GLES.md`).

    **GL flush A/B (2026-12-17, widget page, 40-120 frames a mode, same
    GL build).** Mode 0: 14.7-14.9 ms a frame in GL calls, 38-39 submits a
    frame (program reads the picture 25-26, texture written 12, draw after
    a picture read 2), 11.6-11.9 ms inside submits. Mode 1: **7.1 ms** in
    GL calls, 13 submits (texture written 12, program reads the picture 1).
    Mode 2: 6.7-6.9 ms, 23 submits (the draw-time mark fires more often
    than the bind-time one). Mode 3: 6.1 ms, 0-1 submits. Captures of the
    same static screen: mode 3 and mode 0 both show a dark band across the
    lower part of the widget page; mode 1 draws the blurred wallpaper
    continuously (`out/glab-mode1.png` against `out/glab-mode0.png` and
    `out/glab-mode3.png`). Control Center is clean in mode 1 (blurred
    backdrop, no blue glyph) and identical to mode 0 (`out/cc-mode1.png`,
    `out/cc-mode0.png`). **Mode 1 is the default** since this change
    (`glflushdraws=3`, `glfbflush` default off; `glflushdraws=2` or the
    runtime file with `0` restores the old behaviour).

    The touch side: `0641` reads one 26-byte Goodix block a tick (8-byte
    header + two points + checksum; status 0 = nothing new, no clear;
    header and point checksums; remaining contacts only when n > 2), sends
    `0xC0/1` once after coordinate mode (measured: `MONDRIAN TOUCH: report
    rate 0xC0/1 (480 Hz) -> 0`) and makes the proven IRQ gate the default.
    The old four-pass drain re-read the same frame after its clear; at the
    measured ~3 us a bit on the bit-banged SPI that was ~3.9 ms a tick with
    a finger down (~47 % of one core) and the "480/s" was four passes per
    120 Hz wake. The fps line now carries `touch` (fresh blocks/s), `rep`
    (retained repeats) and `ev` (events/s).

    The CPU-clocked TDM (`adspsoft`) was spinning a core on `cntvct_el0`
    (`softtdm: stopped after 200196099 frames` when switched off at run
    time), but `tdm off` left the ~70 °C idle reading unchanged for 14
    minutes: the idle temperature was not that core alone. The default audio
    path is now the DSP graph (`adspkeepgraph=1`), with the graph's
    `gpr rx` flood rate-limited by `0643`.

    Next: the GL flush A/B (modes 0-3 above) with real finger drags, then
    the double buffer (copy a complete frame to the back buffer, flip with
    SRC0 of VIG0/VIG1 and one flush after START clears), then 60/120 Hz
    switching by kick and timing DCS.

13. **Double buffer and on-demand 60/120 Hz (measured 2026-12-17, kernel
    14:45).** `0645` copies a complete panel frame into a back frame at
    `0xb91a0000` and flips SRC0 of both fetch streams to it in the tick,
    only when `CTL_START` reads clear (partial layers such as the
    1125x2436 surface still write the front directly). `0647` maps two
    32 MiB blocks in the early framebuffer alias: with the old one-block
    32 MiB alias the back frame ran 3.2 MiB past the end, the first
    present corrupted kernel memory and swaps stopped after swap 1 (the
    screen stayed on the boot frame; `mondrianfb_dbuf=0` worked). With
    both, the diagnostic boot reads at rest on the Clock page `present 10
    intf +10 kick 10/0 def 5 oth 5 flip 10 hz 60` and during a swipe
    `present 25 flip 21 kick 21/4`. `0646` switches the timing with the
    vendor DCS sequence from the live DT: 60 Hz (timing@0: 0x2f 0x02,
    0x8b 0x00, 0xdf 0x21) when frames trickle at <= 24 a second and no
    finger is down, 120 Hz (timing@2: 0x2f 0x00, 0x8b 0x00, 0xdf 0x20) on
    a finger or > 24 frames a second; 200 ms minimum hold, three DSI
    errors turn it off, `mondrianfb_hz=0` disables it. Measured switches:
    `timing 60 -> 120 Hz (rate 31 frames/s)`, `timing 120 -> 60 Hz (rate
    15 frames/s)`. The flashed standard image idles at 62.3-63.0 °C, level
    0, with `gpuperf 2` held for a minute (66.9-68.9 °C before 0646, about
    70 °C before 0644); capture `out/dbuf-fixed.png` / `out/final-dbuf.png`
    show the UI clean. One `runningboardd` SIGSEGV was seen at that boot
    and it restarted.

14. **The flush mode is the source of the swipe glitches; touch goes back to
    polling (measured 2026-12-17).** The user saw glitches when sliding
    between home and widgets / App Library and when moving a foreground
    card in the switcher, and the touch missed fast retouches. A/B boots:
    with the double buffer off and the timing switch off the glitches
    stayed, and switching `/private/var/vm/mondrian-gl-flush` to `0` at run
    time (no reboot) made them disappear: the glitch source was GL flush
    mode 1 (no program-read submit / fetch flush), not the display
    patches. Mode 0 is the compiled default again, with its picture-read
    submit coalesced to one per run of picture-reading draws: the 15:17
    image logs 4 submits a frame and 1.6-2.5 ms GL at rest, up to 7 submits
    and 3.6 ms during swipes (was 39 / 14.7 ms). `0649` puts the touch
    report thread back on the 10 ms poll default because the IRQ gate of
    `0641` missed rapid swipes with the finger lifted between them; the
    gate stays behind `mondriantouchpoll=0`. `0645`/`0648` double buffer
    and `0646` timing switching stay in the kernel; the double buffer became
    the default in `tools/boards.py` (`mondrianfb_dbuf=1`) on 2026-12-18 after
    the switcher fix and drag run below, with `=0` kept as the single-buffer
    fallback. On the 15:17 image the user reports no glitches,
    touch better but improvable, and the drag still not fluid.

15. **The flush submit is CPU cache writeback, not GPU work (measured
    2026-12-17).** `0653` adds `gpusubstats=1`: every 512 submissions it
    prints the average call time, the `bufferSync` slice, the command-loop
    slice, bytes written back and the buffers synced. On the stock 4 MiB
    freedreno heaps the idle submit was **386-669 us**, of which 372-435 us
    was `bufferSync` (14 MB across 18-21 mapped buffers) and 9-12 us the
    command loop: the client's `mapped` fallback writes every mapped buffer
    back on every submission. With the CPU-write marks in
    `tools/mesa/mondrian-gpu-writes.patch` (also marking the direct
    `resource_transfer_map_unsync` texture-upload path and the shadow
    staging map; without those marks home text/icons and Control Center
    buttons showed stale or striped textures) and `gpusyncwrites=1`:
    256 KiB heaps gave 106-116 us idle / 161-194 us active (3.3-5.4 MB
    written back, 6-9 buffers), 64 KiB heaps 64-71 us idle (<= 256 KiB
    slice 555-651 KiB), and 16 KiB heaps 63-71 us idle with 85-111 us
    active (<= 256 KiB slice 420-720 KiB; the occasional >256 KiB buffer
    averages ~1 MB per submit and is still the largest writeback item).
    That >256 KiB buffer was freedreno's `u_upload_create_default` 1 MiB
    persistent vertex/const upload BO; above a 16 KiB heap block it is a
    standalone BO, and `pipe_buffer_flush_mapped_range` marks it
    CPU-written every frame, so every submit wrote back the whole 1 MiB.
    `tools/mesa/mondrian-small-heaps.patch` shrinks it to 64 KiB (it still
    grows on demand when a frame needs more): with 16 KiB heap blocks the
    synthetic run has **0 >256 KiB buffers** (0-80 KiB), 28 buffers
    <=256 KiB (~960 KiB) and sync 47-50 us, a submit average of 78-84 us
    (uc 30-32 us). 64 KiB heap blocks with the 64 KiB uploader are better
    still (measured 2026-12-17, same kernel): **39-44 us idle (sync
    28-30 us, uc 10-13 us, 12-13 buffers, 740-830 KiB) and 71-73 us active
    (sync 42-44 us, uc 27 us, 17 buffers, ~1030 KiB)**, live 1224-1579
    buffers, no >256 KiB buffer; the patch now sets 64 KiB blocks with
    `blocks[4096]`. The CPU-write marks and heaps 256/64 KiB ship as
    `tools/mesa/mondrian-gpu-writes.patch` and
    `tools/mesa/mondrian-small-heaps.patch`; `0654` raises the client
    buffer limit to 8192 and adds a handle hash because 512 KiB heaps hit
    the old 1024-buffer limit (`gem_new refused (buffer count)`, then
    `fd_bo_new` NULL and a backboardd SIGSEGV in `fd_bo_mark_for_dump`).
    `gpuwritethru=1` (mapping the client buffers `kIOMapWriteThruCache`) was
    tried and removed: submissions returned refused after ~250 ms each and
    the panel stayed on the boot logo. `0655` moves the CP fence ring to 256
    slots (wrap marker 0xc00, 240 inflight, cleared before the first user
    submission) because at 34-36 submits a frame the 64-slot/48-inflight
    gate blocked `glFlush` for 8-18 ms every ~1.4 frames, and skips
    `expandDrawState()`'s two 2 MiB allocations when no `CP_SET_DRAW_STATE`
    group is present.

    **Glitches.** The triangle with remnants of another app's icon over the
    Calendar/Stocks text when Control Center opened or closed quickly was
    **not** the coalesced mode 0 rule: eagl's own `group_over` and
    `group_flat` programs (the vibrant-group fade) use `gl_LastFragData`
    outside `flush_before_draw()`'s program tracking, so no submit was made
    before them. `picture_read_flush()` now submits before every such draw
    (2026-12-17: the triangle disappeared on the glass; it stays gone in
    both the uncoalesced default and the coalesced runtime rule). The
    sampled-texture hazard is also checked now on
    picture-reading draws (the old early return skipped it). `0656` adds
    `RLH1`/`RLU1` to the USB control channel (`tools/usb-ring.py hold`/`up`)
    so a finger can stay down mid-gesture while the slow panel capture is
    taken; the held Settings-to-switcher slide showed the focused card black
    for the first seconds after the drag settled. The cause is the
    foreground card's snapshot: on this GLES port the live portal
    (`SBDeviceApplicationSceneView`, a remote `CALayerHost`) draws black or
    banded, and SpringBoard's own snapshot for the focused app completes
    only seconds after the switcher asks (the bridge patches the completed
    `XBApplicationSnapshotImage` with the app's PNG and the card is clean
    once that finishes; the static switcher is clean). A blank snapshot
    written at resign-active (12.9 KB blank PNG overwriting the good
    120 KB one, leaving a grey card) is rejected by `bridge_image_is_blank()`
    (`APPSNAP ... blank, kept previous`). Hiding the live portal earlier
    (a per-page hook when a card layer receives its picture) and filling
    the snapshot view's 1440x3200 layer directly from the app PNG were both
    tried; the card still stayed black until SpringBoard's snapshot
    completed, and both experiments were reverted. Open.

    **Idle 10 fps removed (measured 2026-12-17).** The home-screen live
    Clock icon alone kept the renderer at 10 fps while the rest of the UI was
    still: `-[SBHClockApplicationIconImageView isAnimationAllowed]` enables
    `-[SBHClockApplicationIconImageView _setAnimating:]` and its main-run-loop
    CADisplayLink (10 frames a second, `rate 10.0 a second`; a home page
    without the Clock reads 0). The UI hook now answers `isAnimationAllowed`
    NO by default unless `/private/var/vm/mondrian-clock-live` exists. With it
    off, the same home screen logs `rate 0.0-0.1 a second` (occasional single
    frames), `gpuperf 2` (285 MHz) and idle 58.7 °C level 0, and the
    unanimated clock still redraws on the minute change (captures at 8:20
    and 8:22 show the minute hand moved).

    **Open: intermittent boot GPU wedge (measured 2026-12-17).** With
    `gpusyncwrites=1` and the patched libOSMesa at `/private/var/vm`, the CP
    stopped during boot on 2 of 12 boots (`uc fence gate seq 2690 waits for
    2450 after 200000 us`, `rbbm 0x800005`, `int 0x1`; the latched `fsr` is
    the stale bring-up fault), then refused every later submit (`-5`) and
    left a stale/corrupted home frame on the panel. With `gpusyncwrites=0`
    4 of 4 boots were clean, too few against 2 of 12 to separate a writeback
    miss from chance. A `gpusynclog=1` submit dump plus a temporary Mesa
    map-name log named the held mapped BOs (`pipe-control`, the per-stage
    bindless descriptor BOs (`VS/TCS/TES/GS/FS bindless`), the shader BOs
    (`VERT/FRAG/BVERT`) and untouched heap blocks); all are GPU-written or
    marked when written, so no unmarked BO was identified and the root cause
    is still open. **Trap:** when `tools/wsl/build-kernel.sh` rebuilt the GL
    dylib for an `eagl.c` change, `tools/gpu/build.sh` with no Mesa dir
    linked `$HOME/libOSMesa*.dylib` (install name `/usr/lib/libOSMesa.8.dylib`),
    so the phone loaded the stock libOSMesa instead of the patched one; with
    `gpusyncwrites=1` that stock lib announces no CPU writes and five
    consecutive boots wedged the same way (`uc fence ... in 81000-88000 us`
    first). `build-kernel.sh` now passes `${MONDRIAN_OSMESA_DIR:-/root/osmesa-test}`
    and `otool -L out/gpu/mondrian-gl.dylib` must name
    `/private/var/vm/libOSMesa.8.dylib`; that false alarm also wrongly
    pointed at the coalesced default (same bad lib in both arms).
    **Separate boot fault: the GMU HFI queue raced its doorbell.** Three of
    the 12 boots in this sample published no `MondrianGPU` service: the probe
    logged `hfi perf/bw/core r 1` then `hfi vote r 0 cnt 0`, `hfi oob info
    0x5`, `hfi hold r 0`, `gfx pwr clk 0x2`, `cp hw clock cntl 0x0` and `cp
    clock cntl readback 0x0`, and userland logged `backboardd: no MondrianGPU
    after 300 ms, the renderer stays iOS's` (the UI still drew through the
    fallback renderer). The HFI queue is cacheable kernel memory read by the
    GMU through the SMMU; `mondrian_gpu_hfi_send` rang the doorbell before
    cleaning it and only `mondrian_gpu_hfi_wait` flushed, after the doorbell.
    `0657` flushes the 16 KiB HFI buffer before the doorbell; 12 of 12
    boots then published the service and started the CP (no
    `clock cntl readback`). The same failure is in the 18:04 and 20:49
    rings. The CP wedge above is a different fault: when `gpusyncwrites=1`
    and the warm-up libOSMesa ran it stopped 2 of 12 boots, while a
    warm-up-disabled libOSMesa (`nowarmup`, now
    `tools/mesa/mondrian-no-warmup.patch`) ran 24 boots with no fence gate
    (21 with the CP started; the other 3 were the HFI fault above).

    **Where the frame still goes.** With the 64 KiB heaps and 256 fence
    slots the synthetic Control Center / home gesture run reads a median
    75-77 fps (max 111), Settings scrolls stay 120 fps. Same-boot A/B of the
    coalesced picture-read rule (`coalesce_reads = 1`, the compiled default
    since 2026-12-17) against the uncoalesced rule (runtime digit 8), same
    home swipes + Control Center open/close: **coalesced 24-27 submits a
    frame and 4.2-5.1 ms in GL calls against 39-42 submits and 7.3-10.2 ms
    uncoalesced**; the Control Center capture was clean in both. Mode 4 (no
    program-read submit) still glitches the Control Center next-song button,
    so the program-read submit stays. A flush now costs ~96-107 us in eagl
    against a 71-73 us active kernel submit (most of the old ~260 us
    userspace overhead was the submit's buffer lists, now 12-20 buffers).
    The gap is also in the GL draws (~1.5 ms) and the app/CA work outside
    eagl's measured frame. The app-side frame cadence still quantises to the
    120 Hz tick: frames whose render+CA work fits in 8.33 ms land every tick,
    the rest every second tick. Heat is unchanged by these changes (idle
    58-65 C, thermal level 0; the GPU idle vote still drops to 285 MHz on a
    quiet screen).

    **Switcher card, double buffer and flush-mode A/B (measured 2026-12-18,
    kernel 0659, `mondrianfb_dbuf=1 mjank=1 mondrianfb_fps=1`, `glblob=0`).**
    The black focused card during the app-close swipe was the server's
    snapshot (`XBApplicationSnapshotImage` 1007x2240) on
    `SBSwitcherSnapshotImageView` while the bridge already held the app's
    real PNG (480x1067). The bridge now substitutes that PNG when the
    server image differs or is blank, reveals the hidden snapshot subtree,
    and hides the live portal only once the picture is present; the held
    mid-swipe capture shows Settings on the moving card
    (`out/swipe-mid-fixed4.png`). On the double buffer, eight alternating
    1.6 s Settings drags read per-second `fps`/`present` 103-115, `panel`
    98-114/120, `hz 120` while dragging and `hz 60` at rest, `copy avg
    2.4-2.5 ms` (max 4-7 ms), `gpuwait avg 0-0.2 ms`, `def/oth` 57/57 and
    `flip` matching `present`; an active second without a swipe boundary
    has `gap max 16-19 ms`, while the 48-102 ms gaps sit at the host's
    finger-up/down boundary between two synthetic swipes. The renderer
    still submits 22 times a frame (8 picture-read, 13 texture-written, 1
    fetch flush; 2.5 ms inside submits, 3.7 ms GL calls, 1.1 ms outside).
    Runtime flush modes 5 (no picture-read, narrow marks) and 6
    (picture-read + narrow marks) measured 26 and 30 submits a frame
    against 22 for mode 0, so mode 0 stayed until 2026-12-18. The new
    rules cut the submit count to the target on a same-boot Settings scroll:
    mode 10 (picture-read submit only when the draw's own framebuffer was
    drawn into since the last submit; `dirty_fb` in `eagl.c`) measured 18
    submits and 2401 us GL calls against 16 and 2322 us for mode 0; mode 11
    (`only_sampled_textures`, texture-written hazard only on the units the
    current program's active sampler uniforms use, tracked by the hand
    `glUniform1i` slot and `sampler_program_of()`) measured 20-22 -> 11
    submits and 2876 -> 2399 us; mode 12 (mode 11 plus the mode 10 rule)
    measured 11 submits and 2172-2182 us; mode 13 (mode 12 with the plain
    picture-read fetch flush off) measured **9-10 submits a frame, 1796-1841
    us inside submits and 2785-2903 us in GL calls** (mode 0 in the same
    boot: 14-19 submits and 2552 us, and 20 submits/2876 us in the other A/B).
    Mode 13 is the compiled default since 2026-12-18; a later boot with no
    mode file logged `submits: 10 a frame, 2529 us inside them; causes:
    program reads the picture 4, texture written since the last submit 6,
    list full 0, draw after a picture read 0`. Static captures of Settings
    and of Control Center over Settings in mode 0 vs mode 13 differ only in
    the status-bar pixels (148 of 720x1600 pixels in Settings, 284 in
    Control Center, none above 32 levels except 22 status pixels); runtime
    mode 0 (or `glfbflush=1`) restores the old rule for an A/B without a
    rebuild. A single `RLT1` swipe is clamped
    to 240 steps (about 1.92 s of touch), so a 20 s drag has to repeat
    shorter swipes. Idle on the same boot reads `fps 0`, `hz 60`, `kick
    0/0`, `gpuperf 2` and about 62 C level 0 after test activity; heat
    reduction remains open (`docs/MONDIAN_POWER.md`).

    **User check of mode 13 and the repeated-Control-Center crash (measured
    2026-12-18).** On the phone, mode 13's blur and home-page swipes are
    fluid with no static glitches (home-page swipes still leave fluidity on
    the table), but the app-switcher preview still glitches, the switcher is
    less fluid than the rest of the UI, and opening an app and returning home
    glitches and drags. Opening and closing Control Center several times
    made the UI respring: a synthetic loop of ten top-right open / bottom-up
    close swipes reproduced it in the same boot. The kernel log shows the
    direct cause: `MondrianGPU: gem_new 0x8000 refused (buffer count) ...
    bufs 8192` from backboardd, immediately followed by `CRASH backboardd
    sig 11` (`far` inside `mondrian-gl.dylib`, through `flush_for` and
    libOSMesa `glFlush`), exit status 0xb, and the launchd respring. It is
    the per-client GPU buffer limit of `0654` being reached, not a mode-13
    flush rule: at the same moment `MONDRIAN MEM` showed 6853 live GPU
    buffers (537 MiB), and after the respring the `mem` histogram read 10083
    live buffers / 662 MiB (5355 between 64 KiB and 1 MiB, 4694 below
    64 KiB). The 8192 limit was simply below a boot's working set, which
    already read 8007 buffers / 621 MiB right after a fresh boot; and
    `freeAll()` advanced an index while `bufferFree()` swap-removed entries
    and decremented `fBufferCount`, so a closing client freed only about half
    its array and leaked the rest (respringing left 10083 buffers / 662 MiB
    live). `0663` frees slot 0 until the array is empty and raises the
    per-client table to 32768 buffers (131072 hash slots). Verified on a
    fresh boot: 15 synthetic Control Center open/close cycles produced zero
    `gem_new refused` lines and no backboardd crash (4857 buffers / 461 MiB
    after the loop), and respringing SpringBoard dropped the count from 4857
    to 169 buffers (83 MiB). Switching the runtime to mode 12 (mode 11 plus
    the dirty-framebuffer rule, plain fetch flush kept on; 11 submits and
    2172-2182 us GL calls in the measured A/B) did not remove the user's
    switcher-preview or app-open/close glitches and lag on the phone, so
    those transitions are not explained by mode 13's flush rules; the launch
    zoom is still the 6-7 full-screen layer composite (42 ms/frame measured
    on 2026-12-09, 18 submits / 3.9 ms inside and 5.7 ms GL calls per frame
    in the mode-12 profile) and the snapshot/live-portal handoff stays open.
    The user described those app-open/close glitches as black/flat-colour
    flicker plus bands/tearing. Two bugs in the mode 11-13 rules were fixed in
    `eagl.c`: `sampler_program_of()` cached a program's sampler locations and
    units across `glLinkProgram`/`glDeleteProgram`, so a reused program name
    checked the wrong texture units and could skip a written-texture flush;
    and `glClear` did not mark its framebuffer dirty, so the picture-reading
    submit could be skipped after a clear under `read_only_dirty_fb`. The
    rebuilt GL dylib was pushed to `/private/var/vm` (glblob=0) and the phone
    rebooted cleanly (0 `fence gate`, 0 backboardd aborts). A Settings
    open/close on mode 12 measured backboardd's animation frames at **24-25
    submits/frame** (15-16 picture-read, 7-8 texture-written, 1 fetch),
    3.3-3.6 ms inside submits and 5.5-5.6 ms in GL calls, with 0 crashes
    and 0 fence gates. The user reported on 2026-12-18 that the flicker and
    bands still persisted with this dylib in mode 12 (the pushed
    `/private/var/vm/mondrian-gl.dylib` read back byte-identical to the
    rebuilt library), so the sampler-cache and clear fixes did not remove
    them. Runtime was switched to **mode 0** (the old coalesced rule with
    all-unit texture checks and the fetch flush) for a same-boot A/B and
    confirmed in the ring (`flush mode 0`); the user reported the flicker
    and bands still persisted in mode 0. **Mode 8** (uncoalesced
    picture-read submit, the pre-coalescing rule with all-unit checks and
    fetch flush, the only difference left from mode 0) was then selected and
    confirmed (`flush mode 8`) for the next A/B; if it stays clean the
    coalescing rule is the culprit, otherwise the snapshot/live-portal
    handoff and the display double buffer are next. Static captures of the
    home screen, Settings and Control Center are clean in mode 0, so the
    artefacts are confined to transitions. The user reported the flicker
    persisting in mode 8 as well, and a boot with `mondrianfb_dbuf=0`
    (single buffer, `double buffer 0 front 0xb8000000 draw 0xb8000000`) also
    still flickered: every `eagl` flush rule and the display double buffer
    are ruled out. In `tools/mondrian-layer-bridge.m`, `bridge_switcher_walk`
    was then found to treat `mode == 2` (an active gesture transaction)
    like the settled switcher (`mode != 0`): during an interactive app
    close/drag it hid the live portal and swapped in the snapshot mid-gesture.
    The handoff was restricted to `mode == 1` while the real causes were
    isolated. A donor check led to the SpringBoard card-clip workaround:
    `oosexgang/hakios-xnu-kernel` (`userland/src/inject_sb.c`, 2026-12-01)
    documents the same horizontal band during app close —
    `_SBFActualClippingView` jumps to its final close bounds (about 46% of
    the card) and commits before the presentation modifiers that animate the
    clip are attached; with SpringBoard's main thread still busy with the
    opening (150-400 ms here), the window server draws the card clipped
    straight across for 2-4 frames. The donor holds the old `bounds` and
    `position` with same-value CA animations for 0.6 s and removes them at
    `addPresentationModifier:`; our tree had no such hook (though
    `_SBFActualClippingView` appears in the `out/appdeep-switch.log` layer
    dumps). Implemented in `tools/mondrian-ui-hook.m` (SpringBoard watcher,
    opt-out `/private/var/vm/mondrian-no-clip-hold`); the ring confirms
    `MONDRIAN UI: clip hold installed` in SpringBoard. The same build
    re-tested mode 4 (no picture-read submit): home/close frames fell to
    **5-7 submits/frame** (0 picture-read, 4 texture-written, 1 fetch) with
    2.1-2.9 ms inside submits, but a static Control Center capture in mode 4
    showed the next-song glyph as a striped green block and a flat green band
    across the bottom, while mode 12 was clean in the same session. Mode 4
    stays rejected; mode 12 was restored and confirmed active in the ring
    (`flush mode 12`).

    **Switcher glitch fixed: snapshot pre-reveal and card shadow (measured
    2026-12-18).** Two separate causes produced the black card and the bands
    the user still saw after the clip hold. First, the focused card stayed
    black for the whole interactive close: the reusable snapshot view starts
    at alpha 0 while the live portal draws black on this port, and
    `bridge_switcher_live_fix` returned early whenever
    `isAnySwitcherVisible` was false, so the handoff never ran before
    presentation (`SWLIVE page mode=2 liveHid=0 snapA=0.00 ready=1` in the
    ring with `mondrian-swlive-dump` armed). A visible switcher window
    (`alpha > 0.01`) while not presented is now mode 4:
    `bridge_fix_snapshot_image()` and the snapshot reveal (alpha 1) run
    there, without hiding the live portal; the portal is hidden only in the
    presented modes 1/2 after the picture is ready, and mode 0 restores it.
    The held capture `out/final-hold.png` shows Settings on the moving card
    and `out/final-post.png` the settled switcher. Second, the remaining
    stripes along the card edges came from the page shadow:
    `SBAppSwitcherPageShadowView -> SBFView` renders with CA's
    shadow/filter path and leaves horizontal and vertical green/grey lines
    in the card's top strip and along its right edge (static capture
    `out/static-a.png`; the bridge's IOSurface for the PNG itself is uniform
    in `mondrian-pic-480x1067-1920-0.bgra`). Hiding the page shadow view in
    `bridge_switcher_walk` removes every one of them (`out/noshadow2.png`,
    `out/final-post.png`); `/private/var/vm/mondrian-card-shadow` restores
    it for an A/B. The user confirmed the glitch is gone after this boot;
    the UI is still laggy, which remains open. For rapid open/minimize the
    500 ms timer was also late: hooks on
    `-[SBAppSwitcherReusableSnapshotView didMoveToWindow]` and
    `-[SBAppSwitcherPageView didMoveToWindow]` (`SWLIVE immediate snapshot
    hook` / `SWLIVE immediate page hook`) schedule the walk on the main queue
    as soon as a page enters a window, and `bridge_app_image_for()` checks
    `mondrian-app-snap-<bid>.png` by mtime and loads it on demand instead of
    waiting for the snapshot cache request to patch it. Pre-presentation mode
    4 runs only while `activeGestureTransaction` is non-nil: the switcher
    window is non-hidden at alpha 1 behind a running app, so revealing its
    snapshot on every launch added another full-screen layer to the app-open
    zoom and could show the previous card over the opening app. A rapid
    minimize then logs `SWLIVE mode 0 -> 4 ... tx=1`, `SWLIVE snapshot image
    com.apple.Preferences 480x1067`, `page mode=4 ... ready=1`, `snapshot
    alpha 1` before the presentation tick. The opening zoom is still slow
    (65 ms swap gaps at d1 2496 MHz / d2 2995 MHz in the mjank run): its
    6-7 full-screen layer composite is GPU-bound and remains the next thing
    to cut.

    **Lag after the switcher fix: GPU idle ramp and P-cluster clocks (measured
    2026-12-18, diagnostic image with `mondrianfb_fps=1 mjank=1` and
    `gpusubtime=1`).** With the GPU at the active OPP (900 MHz) synthetic home
    swipes read `present 112 intf +105 tick 17 94 9 0` (panel 90-96/120, copy
    avg ~2.3-4 ms, gap max 17-32 ms) and Settings scroll `present 114-115`/
    `panel 107-111/120`; idle is `fps 0 hz 60 kick 0/0`. The idle vote drops
    the GPU to 285 MHz after two 250 ms windows at <= 24 presented frames a
    second (0644), and the wake waited for a finger down or two more windows:
    during that ramp the mjank log read 16-32 ms per `gp submit` (fence pairs
    `10145...11606`), `gpusubtime` split the slow calls as sync 17-87 us
    against total 16-32 ms, so the time is in `mondrian_gpu_uc_submit`/the
    fence queue and not `bufferSync`. The same boot's swaps stalled 40-100 ms
    and the panel logged `panel 20/120` while the GPU climbed back. In
    addition the 0661 governor used a cluster-average busy fraction with a
    1/4-weight EMA; the A710 domain (three cores) sat near rows 6-10
    (1324-1651 MHz) while a single render thread was the critical path, and
    the X2 domain 1651-1996 MHz. `0664` votes the active GPU OPP from the
    submit path as soon as work arrives after the idle vote (atomic 0/1/2
    state shared with the framebuffer tick) and `0665` runs the governor at
    100 Hz, follows the busiest core of the two performance domains, sets a
    rising load at once and holds them at the top while a finger is down or
    a frame was submitted or presented in the last 200 ms (10 ms tick,
    `mondrian_cpufreq_active()` from `mondrian_gpu_uc_submit` and
    `mondrian_gpu_note_present`), keeping the A510 cluster on its average
    and smoothing, with a time-based 50 ms one-row decay. The first build
    with both patches logged `active vote 13 (900 MHz) acked (submit)` on
    the first frame after the idle vote and read `present 118` /
    `tick 7 106 7 0` / `gap 8315/20151 us` on a home swipe at
    2342-2995 MHz (against `present 112` before), but its fast attack also
    pinned the A510 domain at row 13 while idle; the adjusted 0665 keeps the
    A510 on the old smoothing. A continuous 1.8 s swipe on that earlier
    build still read `present 108`, panel 101-106/120, 18 submits and
    4989 us GL with d1/d2 at 1401-1651 MHz: the render thread migrates
    across the P cores, so per-domain busy fractions each saw only part of
    it. With the 200 ms frame-active hold and the A510 fix, two continuous
    1.8 s home swipes at 40.4 C idle read `present` 104-111, panel
    90-110/120, `fps 105-111`, tick 20-33 empty, `copy avg 2.3-2.8 ms`,
    `gpuwait 0.26-0.58 ms`, gap max 20-27 ms, with d1/d2 at 2342-2995 MHz
    while frames arrived and the A510 at row 1-3; the 112-cycle ceiling
    remains eagl's ~5 ms GL frame (18 submits) plus the ~2.3 ms panel copy,
    so 120 Hz on the home screen still needs fewer submits or a cheaper
    frame. A runtime **mode 14** experiment skipped the picture-read submit
    only on the 1440x3200 display canvas (the `prdebug` marker showed 90 of
    96 submissions there): home swipes fell from 12 submits and 2.7 ms GL to
    4-7 submits and 1.2-2.4 ms, but Settings then rendered a blank white
    window and stayed blank until a respring even after returning to mode
    13; the rule and instrumentation were reverted and the phone is back on
    mode 13. The display-canvas picture-read submits are needed for app
    content, so a narrower rule would have to name the programs that can
    safely skip them. These diagnostic runs also drove
    the SoC to 76-84 C and 0635 capped the clocks (level 1-3) within seconds
    of continuous synthetic swipes, so short bursts at 42 C idle are required
    to measure the governor without the thermal cap. The `0666` IOPMrootDomain
    sentinel fix (`!XNU_TARGET_OS_OSX || defined(MONDRIAN)`) is in the daily
    kernel (built clean, booted 10:39:02); a quick `mondriankeepawake=0
    mondrianautolock=30 mondrianfb_blank=0` boot still stayed in Photos
    without locking, so the real auto-lock path (2.5) stays open and the
    daily image is back on `keepawake=1`.

    **Idle logging and hook overhead removed (measured 2026-12-18).** The
    living ring was filling at 2.1-3.4 KB/s while the screen was still, and
    `MONDRIAN DRM: map handle` alone was 782 of the last 3000 lines: every
    buffer map opened and wrote `/dev/console` from backboardd. `drm_say()`
    now returns unless `/private/var/vm/mondrian-drmlog` exists. The hook's
    two-second watcher ran in all ~190 hooked processes and rescanned the
    Objective-C class list every tick in eight daemons (`MONDRIAN KL: still
    no keyboard layout class`), while `isInSetupMode -> NO` (157 lines),
    `SBSetupManager sharedInstance` (97) and `ca begin ...` (85) logged on
    every call/second per SpringBoard because CA counting defaulted on. The
    watcher now starts only in SpringBoard, Spotlight, kbd and UIKit
    processes, `mondrian_kbd_mask()` is cached, the class scan is skipped
    until a keyboard class exists and stops after 30 ticks (the enter lines
    went from eight processes to SpringBoard and Spotlight), the setup-answer
    and sharedInstance hooks log once, and CA counting is opt-in
    (`mondrianca=1` or `/private/var/vm/mondrian-ca` holding `1`). After
    rebuilding `libOSMesa` with the gated map log (install id
    `/private/var/vm/libOSMesa.8.dylib`) and pushing hook + library, the
    ring settles at 1.1-1.2 KB/s with the diagnostic `mondrianfb_fps=1`
    lines still on; idle reads 60-62 C level 0 with domain 1 at 768 MHz
    (battery full on external power), so the remaining heat is not these log
    paths. `0660` also sleeps the ath11k bundle worker 4 ms instead of 1 ms
    when idle (bundle busy still spins) and prints its status every 2000
    loops; the next boot links, completes DHCP, resolves DNS and fetches an
    HTTPS URL with `status 200`. The clean final cmdline (no `mjank` or
    `mondrianfb_fps` diagnostic lines, `dbuf=1`, Wi-Fi tokens, `glblob=0`)
    settles at **0.5 KB/s** and reads 59.5 C level 0 with d2 at 1996 MHz
    (row 10/20) while charging.

    **Launch and minimize stalls are the GPU composite (measured 2026-12-18,
    diagnostic image with `mondrianfb_fps=1 mjank=1`, 42.8-45 C level 0).**
    Opening Settings from home runs at 56-106 presents a second with gap max
    15-38 ms for the launch zoom, then about one second at 15 frames/s
    (65-67 ms swap gaps, late 3-6 ms, copy ~2.2 ms, `gpuwait 0`, GPU active
    at 900 MHz and P clusters at their top rows) while the app creates its
    surfaces. Closing it with the home key runs 52-87 frames/s with a single
    56-80 ms vsync spike at the start. The interactive minimize (bottom-edge
    swipe held 400 ms, then up) is the slow one: during the drag the
    compositor drops to 6-18 frames/s (swap gaps 75-292 ms, late up to
    103 ms, drop up to 49, copy avg 10-15 ms max 125-135 ms, `gpuwait` avg
    9-14 ms, a 43-86 ms GPU submit on the first transition), and after the
    release it settles at 100-137 frames/s. Three warm open/minimize cycles
    in the same boot reproduce the drag stalls, so this is not first-use
    pipeline compilation. An earlier minimizing run at 77 C level 1 capped
    stayed at 65-70 ms gaps throughout, so thermal headroom still matters.
    The immediate hooks were active in these logs (`SWLIVE mode 0 -> 4
    tx=1`, `SWLIVE snapshot image com.apple.Preferences 480x1067`, `page
    mode=4 ready=1`, `snapshot alpha 1` before presentation; 0 fence gate,
    0 `CRASH backboardd`), so the card picture is in place before the
    animation starts. Setting `ReduceTransparencyEnabled` through
    CFPreferences for an A/B (temporary marker knob, reverted and cleared
    afterwards) did not change the drag stalls: the cost is the full-screen
    layer composite, not the blur materials, and the remaining lever is
    fewer CA passes/layers per transition, not more `eagl` flush tuning.
    Hiding the live portal in mode 4 as soon as the snapshot is ready (the
    same condition as modes 1/2, instead of waiting for presentation) cuts
    the gesture: a held switcher open then reads 69-119 frames/s with gaps
    of 10-25 ms after one 93-300 ms transition spike, and a quick swipe-up
    to home reads 96-118 frames/s, where the portal-visible build stayed at
    6-18 frames/s during the drag. The held capture (`out/hide-hold1.png`)
    shows the Settings card over the blurred home screen and the Photos
    card beside it, and the return to home restores the portal (`mode 4 ->
    0`, `SWLIVE restored live portal view`) with 0 fence gate and 0
    `CRASH backboardd`. The user's check after this deployment: the
    swipe from home into the switcher is smoother, sliding between open
    apps in the settled switcher still feels slow, and opening/closing apps
    is better than before but still glitches.

    **The transition spike instrumented, and the page walk cached (measured
    2026-12-18 on the 0666 diagnostic image).** The bridge's `SWLIVE timing`
    lines put the first switcher/minimize walk at 34.4 ms total (walk 34.0
    ms), of which 5.0 ms is the Preferences PNG load and 10.5 ms the Photos
    PNG load; the force walks that follow cost 2.0-3.9 ms each. In the same
    transitions `eagl`'s longest fetch flush was 52 ms on the first and
    243-284 ms on the next, so the 93-300 ms frame spike is partly the
    main-thread walk and mostly the GPU submission at the switcher's first
    frame; the horizontal card drag then runs at 55-57 frames/s with 16-25
    ms gaps at 43-51 C level 0 (35 fps on the return swipe), 12 submits a
    frame and 2.0 ms inside them, while the `eagl` profile reads ~4.4 ms
    in GL calls and 1.1 ms outside them, present copy 2.6 ms and `gpuwait`
    0.1 ms: the remaining carousel cost is outside `eagl`'s submits. The
    walk now collects a page's live view, snapshot view, live root, shadow
    and scene flag in one traversal instead of five, caches the fixed
    `SBSwitcherSnapshotImageView` keyed by snapshot and CGImage (validated
    by hidden state and `CGImage` identity, cleared on mode 0), and the
    dump state uses the computed `ready` instead of re-testing pixels.
    After the first walk, force walks take 266-1010 us (page work 197-317
    us against 1.5-2.6 ms before), the presented mode-1 walk 600 us and the
    drag mode-3 walk 2.4 ms; the first walk falls to 27.7 ms (the two PNG
    loads are 11 ms of it), cards and portal restore stay correct and there
    are 0 fence gate / 0 `CRASH backboardd`. A `vblur=0` diagnostic boot made
    rubber-band swipes read 73-74 fps, but on the same boot a real swipe that
    moved to the centred Settings card still read 55 fps, so variable blur is
    ruled out as the carousel cause and the remaining cost is the CA/GPU
    composite outside `eagl`'s submits. The user's next check separates the
    two transitions: closing to home is fluid and glitch-free, while opening
    an app is still slow and glitchy. Burst captures of a Settings open
    (`out/l-open-1.png`, `out/rp-open-1.png`) show a mid-zoom frame with a
    doubled/ghosted status bar, a black band and a smeared Settings view
    before the clean settled frame. Arming `/private/var/vm/mondrian-replica-paint`
    logs `PBUISnapshotReplicaView painted` and `PBUIPosterFloatingView painted`
    but turns the backdrop dark-blue ghosting because the hook gradient does
    not match the system Pride wallpaper; the marker was removed and is not
    the fix. The superview chain of the magenta surface is `UIImageView ->
    PBUISnapshotReplicaView -> PBUIEffectTrackingReplicaView -> ... ->
    _SBWallpaperSecureWindow`: it is the launch zoom's wallpaper backdrop,
    not the app snapshot. Hiding that replica view as soon as `setContents`
    sees the magenta surface (default; `/private/var/vm/mondrian-replica-show`
    restores the white fallback) logs `MONDRIAN LAUNCH: hid
    PBUISnapshotReplicaView` and the mid-zoom capture `out/lr-open-1.png`
    keeps the home screen behind the zoom without the white/magenta layer.
    With the replica hidden, the diagnostic launch budget at 44 C
    (`autolock=15` image, `fps`/`mjank`) reads 46 then 57 frames/s (max gap
    124 ms then 11 ms) for the first open, 96/53 on the warm relaunch with a
    152 ms start gap and 20-23 ms GPU submits, and 136 then 6 frames/s on the
    third; one full-screen layer is gone but the 20-84 ms GPU submit at the
    start of the zoom remains. The `1080x2400` magenta surfaces come from
    `SBWallpaperEffectView` inside `SBAppSwitcherPageView` (page subtree:
    `UIImageView -> PBUISnapshotReplicaView -> PBUIWallpaperView ->
    PBUIFakeBlurView -> SBWallpaperEffectView`), so the switcher page walk now
    hides that wallpaper effect too (`SWLIVE hid card wallpaper effect`,
    opt-out `/private/var/vm/mondrian-card-wallpaper`). At 44 C the same
    carousel swipes read 59/42 then 33/107 then 68 frames/s (the 107 burst has
    gap max 17 ms) against 55-57 earlier, with the Photos and Settings cards
    intact. The user still describes the app-open glitch as a white/black
    flash plus bands; the launch transition's snapshot view is the next
    target.

    **The launch zoom snapshot is an all-black 1440x3200 surface (measured
    2026-12-18).** Arming `/private/var/vm/mondrian-launchdump` logs every
    full-screen `setContents` with a five-row surface sample and the view
    chain at +150 ms. A Settings open from home sets a `UIImageView`'s layer
    to a 1440x3200 IOSurface that samples `000000` at set, +60, +140, +250
    and +400 ms, and its chain is `UIImageView > UIView > SBFullscreenZoomView
    > _SBOrientationTransformedContentView >
    _SBDeviceApplicationSceneViewPlaceholderContentView > ... >
    SBDeviceApplicationSceneView`: the app snapshot placeholder of the launch
    zoom, never painted on this port. The hook hides that view when its
    full-screen IOSurface samples all black (`MONDRIAN LAUNCH: hid black zoom
    snapshot`; opt-out `/private/var/vm/mondrian-black-zoom-show`), resolves
    the launching app's bundle from the superview chain (`bundleIdentifier`,
    `applicationIdentifier`, `displayItem`/`appLayout`, `application`,
    `sceneHandle`) and puts the bridge's own snapshot PNG
    (`/private/var/mobile/Library/Preferences/mondrian-app-snap-<bid>.png`)
    into the view on the next main-queue turns (`MONDRIAN LAUNCH: zoom
    snapshot filled com.apple.Preferences`), falling back to staying hidden
    if no PNG exists. Measured 2026-12-18 on the daily image: the first
    Settings open hid the black surface and filled the Preferences PNG at
    +150 ms (0 `fence gate`/`CRASH backboardd`). The warm open's 1440x3200
    surface through `SBCrossfadeView` sampled `f3f2f8/fdfdfe/fdfdfe/f3f5fc/
    edeced` at +60..+400 ms, but it is a stale light placeholder, not the
    app picture, and leaving it visible left a dark dip when SpringBoard
    crossfaded to the live app. The hook now treats any detached 1440x3200
    `UIImageView` IOSurface in SpringBoard as the launch placeholder, hides
    it, verifies at +10..200 ms that its superview chain contains
    `SBFullscreenZoomView`/`SBCrossfadeView`, fills it from the bridge PNG
    (logging `hid zoom placeholder snapshot` and `zoom snapshot filled
    com.apple.Preferences`), and restores it if no PNG exists. `tools/
    rowtrace.py` samples 20 panel rows per round (~25-35 ms): before the fix
    a warm open fell from home green to neutral dark frames (row averages
    #242422/#3c3e38) before the white app; after the fix a cold open rose
    monotonically (147 -> 242 brightness, 0 dark samples) and a warm open
    stayed bright (no sample below 187 average). Two traps bound
    what a capture
    proves: `tools/usb-ring.py screen` takes about 5.1 s per 720x1600 frame
    (one row request at a time), so any screenshot taken during a transition
    is a composite of rows from different moments and its streaks/ghost edges
    are not one real frame; and the boot A/B budget marks `boot_a` unbootable
    after seven unconfirmed boots, which silently boots Android's `boot_b`
    until `fastboot set_active a` resets `slot-retry-count:a` to 7. With the
    hide in place on the 0668 image, three Settings opens hid the black zoom
    snapshot twice with 0 `fence gate` and 0 `CRASH backboardd`; the first
    open's launch windows read 66-119 fps with copy avg 2.2-5.3 ms, and the
    warm opens 50-120 fps with gaps still reaching 0.5-1.9 s on one window.

    **The snapshot shape and the switcher's card path (measured 2026-12-18).**
    The remaining "white flash plus bands" at the end of the launch zoom had
    a style mismatch behind it: a fresh Preferences process paints Settings
    flat white on this GLES port (its root/table layers carry
    `systemGroupedBackground` 0.95/0.95/0.97 in the live layer tree, yet the
    panel shows white) while UIKit's `drawViewHierarchy` snapshot draws the
    grey grouped cards (`mondrian-layercsurf-off` and `mondrian-backdrop-off`
    in a fresh process both still painted flat white, measured 2026-12-18).
    The PNG background worker now flattens that light neutral grey (238-249
    per channel, b - r <= 8) to white before encoding, so the snapshot
    background reads 255 where the live app reads 255
    (`prefs-snap-flat2.png` against `q96-live.png`). A respring can leave the
    panel black with SpringBoard and the backlight alive: backboardd's MESA
    log then prints `flush_submit_list: submit failed: -5 (Bad file
    descriptor)` for every buffer (the GPU context is wedged). A full reboot
    through fastboot restores the lock screen; prefer it over a respring when
    reloading the hook/bridge. `window.contentScaleFactor`
    answers 1 on this port, so the app PNG was 480x1067 stretched over the
    card; the bridge now draws it at 2.25x (1080x2400, opaque context), copies
    the first clean row into the unwritten top ~12 pt (rows 0-11 had
    white/black streaks; see `bridge_paint_top_from_bitmap`) and prefers the
    root view background (243) over the window's dimmer grey (198). The
    hierarchy draw takes 56-70 ms on the app's main thread; the PNG encode
    (72-120 ms) now runs on a background serial queue writing a temp file and
    renaming it (`APPSNAP ... draw=... png=... async`). App snapshots are
    prewarmed in the background (seven PNGs, 5-70 ms each in SpringBoard) and
    their 9-12 MiB surfaces cached (four slots, 12 MiB cap); the same-size
    card shortcut avoids a second CGImage, and SpringBoard's launch-zoom hook
    takes the same cached picture through `mondrian_bridge_cgimage`
    (`SWFIX total=770 us` on a cache hit). A trap in the earlier page timing:
    the `SWLIVE page fix=12-14 ms` lines were inflated by the marker's
    one-time 120-line BRTREE dump (~12 ms of logging); with the page tree
    already dumped, or the marker off, the fix costs sub-millisecond. With the
    probe marker off, slow carousel drags measure 113-118 gl-rate fps at 53 C
    level 0 (home sweeps 81-112 fps); running `usb-ring.py fps` row sampling in
    parallel with the synthetic swipe drops the same drag to 30-40 fps because
    the row requests compete with the injected touch. The user's in-hand
    check of opening and carousel remains the deciding test.

    **Background work moved off SpringBoard's main thread (measured
    2026-12-18).** The bridge's 500 ms timer ran `bridge_prewarm_step` every
    second on the main queue, walking the ~375-entry Preferences directory
    (stat on each snapshot PNG, opendir/readdir for all entries); the scan now
    runs on the prewarm serial queue. The wake poller called framebuffer
    selector 101 every 50 ms (20 Hz) with the screen on and logged a kernel
    line per call (the one-shot selector guard only covers selectors below
    64), 192 lines in a 10 s idle sample. It was cut to 5 Hz (50 lines in
    10 s idle) and now does not call selector 101 at all while the panel is
    on: 0 lines in a 10 s idle sample, with a resync flag taking a fresh
    baseline when the backlight goes off. A power-key blank and tap wake
    still work (`panel blank (power key)`, brightness 0; `panel wake (touch)`,
    `panel on (dcs)`, `input woke screen`, brightness 41). Panel-off polling
    stays at 20 Hz and still logs per call, about 19 lines a second; the
    on-screen idle ring is now dominated by Wi-Fi/80211 txcompl and type
    get/set lines (~15/s) with 27 CPUFREQ row changes in 10 s. A fastboot
    reboot while charging reads 68-74 C before settling
    to 40-45 C idle, and the thermal level 1 cap starts at 76 C with release
    below 69 C; testing immediately after boot can therefore run capped.

    **Display uses and SwapWait do not remove the opening glitch (measured
    2026-12-18).** `0672` implements the `IOSurfaceIsInUse` u64 at `+0x18` of
    the shared state page, retains every enabled layer surface of a queued
    copy-mode swap until `present()` has copied it (releasing on a queue
    drop), and answers `SwapWait` (selector 6) with `0xe00002d5` while the
    polled swap id is still queued, blocking at most 50 ms for non-polling
    callers. On the flashed 0672 kernel CoreAnimation polls it as the donors
    describe (`MONDRIAN FB: SwapWait id 4 flags 0x80000000 done 3 -> busy`) and
    alternates a third 1440x3200 surface (id 434 beside 1 and 2), with 0
    `CRASH` and 0 `fence gate` in the ring. The user still sees the
    app-opening glitch; the dark samples `tools/rowtrace.py` catches while
    the app is open are the dark Settings screen, not a black zoom frame.
    Surface reuse was therefore not the whole cause; the copy path memcpys
    one full-screen layer per swap and only scales the 1125-wide canvas, so
    overlay/alpha layers and placeholder fill timing were the next candidates
    to instrument.

    **The launch placeholder is filled when it attaches (measured 2026-12-18).**
    The placeholder `UIImageView` arrives detached with its black/blank
    1440x3200 surface; the hook hid it and waited for `dispatch_after` checks
    at 10-800 ms to resolve the app bundle and fill the bridge PNG, so a busy
    main thread left the zoom without its picture. The hook now swizzles
    `UIImageView` `didMoveToWindow` in SpringBoard and runs the hold check
    synchronously when the held placeholder enters a window, before the commit;
    the fill line gets an `(attach)` suffix. On the rebuilt hook (tag
    `19:02:36`) the ring reads `MONDRIAN LAUNCH: zoom snapshot filled
    com.apple.Preferences (attach)`, with 0 `CRASH SpringBoard`/`backboardd`
    and 0 `fence gate`. `tools/rowtrace.py` from home into Settings now shows
    a gradual transition (row-average 74/93/67 dark 16% at +1.03 s, 32/35/35
    dark 32% at +1.19 s) instead of a single jump from home green to the dark
    app; the visual check of the launch zoom is still the user's call.

    **The per-frame surface cache clean is skipped by default (measured
    2026-12-18).** A same-kernel A/B with `mondrianfb_fps=1 mjank=1` on the
    0675 probe kernel: with `mondrian_fb_clean()` active the swipes read
    `clean avg 507-614 us`, `copy avg 2.28-3.16 ms` and 68-110 fps; with
    `mondrianfb_nocoh=1` clean is 0, `copy avg 1.65-1.70 ms` and the same
    swipes reach 114-119 fps, with 0 `CRASH`/0 `fence gate` and home, swipe
    and Settings screenshots unchanged (home pixel mean diff 0.03). `0675`
    makes the clean off by default and keeps `mondrianfb_nocoh=0` as the
    switch that turns it back on. Verified on the 0675 daily kernel (banner
    `19:25:58`) with `fps=1 mjank=1`: swipes read `clean avg 0 us`,
    `copy avg 1.68-1.85 ms`, `fps 119-120`, 0 `CRASH`/0 `fence gate`; the
    home and Settings captures match the earlier ones (home mean diff
    0.013/0.007/0.016).

    **Fluency and heat baseline on the daily kernel; locked-idle churn removed
    (measured 2026-12-18).** A diagnostic packaging of the 0675 kernel
    (`mondrianfb_fps=1 mjank=1`, same code as daily) reads at rest
    `fps 0 hz 60 kick 0/0 clean 0` at 43.2 C level 0; a 20 s home drag queues
    twenty 1 s swipes and reads steady 105-111 fps (median 110), `present
    109-112`, `panel 105/120` sampled ticks, `copy avg 1.56-1.77 ms` (max
    2.2-7.7 ms), `clean 0`, `late avg 4.6-4.9 ms` and `kick 109-112/0-2`,
    with `def/oth 48-55/54-61` and `flip` equal to `present`; the GL profile
    is 18 submits a frame, 15 program-read and 3 texture-written, 3.5 ms in
    GL calls and 2.0 ms inside submits. The first ~3 s after boot/drag start
    are 20-82 fps while clocks and the GPU idle vote ramp, then the 105-111
    plateau is the renderer. `0682` removes the selector-101 log the
    SpringBoard wake poller caused at 20 Hz while the panel was off (2236
    `SpringBoard sel 101` lines in one boot; 0 after, with
    `panel blank (power key)` and brightness 0 still logged). The AegirPoster
    loop was a second idle churn: without `/private/var/vm/mondrian-gpu-log`
    the poster aborted on the nil uniform-buffer insert 12 times in one boot
    and kept looping (19 execs, 58 crash lines in 2.5 minutes, 2.4 KB/s ring)
    because the provider's NanoUniverse device hook was gated on that logging
    trigger; with the trigger it reached the teardown trap in
    `-[NUNIAstronomyVistaView dealloc]`. `mondrian-metal-provider.m` now arms
    the device replacement unconditionally and `mondrian_inject.c` skips that
    dealloc by default (opt-outs `mondrian-wp-keep-device` and
    `mondrian-wp-keep-dealloc`): a clean daily boot logs one `exec AegirPoster`
    with 0 poster crashes and only the driverkitd crash, the poster stays
    running, the locked idle ring grows 0.66 KB/s and reads 40.8 C level 0
    (41.2 C after waking to the home screen).

    **AegirPoster's CLKUI resource manager had a nil device and its atlas
    retried to the jetsam limit (measured 2026-12-19).** Tracing `CLKUIResourceManager`
    and `CLKUIMetalAtlas` in the poster showed `-bind:slot:` called with a nil
    encoder and `+[CLKUIMetalResourceManager sharedDevice]` returning nil, so
    `+[CLKUIMetalAtlas _createMTLTextureWithBacking:device:encoder:]` saw a nil
    device, returned nil and left the atlas texture ivar nil. Every retry of
    the same 720x1600 mipmapped atlas grew the process footprint from 34 MiB
    to 212 MiB; at `os_proc_available_memory` = 0,
    `ensureMemoryAvailable:` returned NO and the eviction walk ran in the
    render path (47 spindump samples in `CLKUIResourceManager`; AegirPoster
    stayed above 80% CPU, elevating the screen-on idle reading to 56-65 C).
    `tools/gpu/mondrian_inject.c` now wraps `+sharedDevice`: it keeps the
    original result when non-nil and otherwise returns this port's bridged
    device from `MTLCreateSystemDefaultDevice`. A clean daily boot with the
    home screen on logs one `exec AegirPoster`, 0 poster crashes, 0
    burning-CPU reports and 39.3-40.0 C level 0, and the atlas loads its
    textures once.

    All bring-up markers left in `/private/var/vm` were removed
    (`mondrian-gpu-log`, `mondrian-gl-flush`, `mondrian-wp-*`,
    `mondrian-hap*`, `mondrian-inspect`, old haptic/probe binaries); a daily
    boot must not carry them.

    **The app-open zoom hid the live switcher page under the snapshot
    (measured 2026-12-19).** With `mondrianfb_fps=1 mjank=1 glframes=1` on the
    diagnostic image, a warm Settings launch from Home drew a median 212 (max
    218) draws into the 1440x3200 display surface per zoom frame at 29-32 fps,
    while idle home drew 9. `glframes` and the slow-animation view dump showed
    the cause: `SBMainSwitcherWindow` is visible during the zoom and its
    `SBAppSwitcherPageView` carries the app's live layer tree under the opaque
    launch snapshot, so CoreAnimation redraws those layers every frame while
    the snapshot covers them. Hiding the visible page views when the launch
    placeholder attaches and restoring them 900 ms later (the zoom itself is
    about 0.6 s) drops the display draws to a median 82 (max 136) and the warm
    open to 46-61 fps; a cold launch, where the page appears mid-zoom, is
    caught by rescans at 80-780 ms and also loses the 212-draw plateau
    (median 82, max 165, 50/35/6 fps for the three seconds against 22/46/7
    before). Settings and home captures are unchanged, with 0 fence gate and
    0 crashes; `/private/var/vm/mondrian-zoom-show-page` restores the old
    path. A same-boot A/B that set `shouldRasterize` on `SBHomeScreenWindow`
    was rejected: it cut draws by 77 but cost 10-22 fps during the zoom
    (29-32 baseline), because the window's moving content rebuilt the cache
    instead of reusing it. The close/minimize carousel remains a separate
    GPU composite.

    **The scissor-union blit was rejected, and the big-core count was
    restored (measured 2026-12-19).** An opt-in mode
    (`/private/var/vm/mondrian-gl-blitbox`=`1`) tracked the union of the
    viewport/scissor rectangles written since the last blit of a mirrored
    target and blitted only that rectangle. On the phone during Settings
    scrolling the union averaged **99 %** of the 1440x3200 canvas (4559 box
    blits, one full, `scissor blit off (box 4559 full 1, box area 99%)`,
    `out/ring-toggle-off.txt`), because the frame's draws cover almost the
    whole surface anyway, while querying viewport/scissor per draw added
    ~200 us of GL work: at the same 13 submits a frame, GL calls read
    3172 us against 2969 us and the frame 4111 us against 3910 us, with the
    GPU wait unchanged (191-192 against 193-195 us). The mode and switch were
    removed; the full-canvas blit stays. The same boot showed the core label
    had been swapped by mistake: XNU numbers the cores in `mkadt.py` order
    (CPU 0 the boot X2, 1-3 the A710s, 4-6 the A510s), so the render thread's
    frames ended on CPU 0-3 (`big 3159, little 1` in
    `out/ring-glblitbox-off.txt`); the original `< 4` big-core rule is back.
