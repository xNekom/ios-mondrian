# Video on mondrian

`0420` brings Venus up through PAS 9 and proves the iris2 data path with a
128x128 HEVC Main sample, but the raw port answers `data=0` with `LAST` and
its second `SETTINGS_CHANGE` arrives after the frame was queued. The next
lead was to re-queue the raw output after that reconfigure (`0520`).

## The second-settings probe did not reach the data path

Measured 2026-11-28 with `mondrianvenus=1` and the stock
`/private/var/vm/vpu20_4v.mbn` (2,023,560 bytes, SHA-256
`532c97f749e83906…`, matching `0420`):

    MONDRIAN VENUS: worker started; polled HFI, SPI 174 unused
    MONDRIAN VENUS: thread entry; holding 30 s
    MONDRIAN VENUS: hold done; starting bringup
    MONDRIAN VENUS: firmware present at start size=2023560
    MONDRIAN VENUS: step: map core/videoCC

No `step: core=… videocc=…` followed, and no V19 or V20 line ever appeared
even in a ring dump several minutes later. The worker is stuck in the
`ml_io_map()` pair immediately after that log, before the clock votes, SMMU
programming and PAS load. This matches the `io_submap` pressure already
measured on the Wi-Fi path: the 8 MiB submap with `KMA_NOFAIL` is the shared
resource, and the later boot has other workers mapping windows.

`0520` therefore said nothing about the raw-port reconfigure. The mapping
question was fixed by `0521`, which takes `VENUS_CORE` and `VENUS_VIDEOCC` on
the boot thread beside the Wi-Fi/ADSP premaps; the worker reuses them.

## The mapping gate is fixed; re-queueing is not the answer

Measured 2026-11-28 with `0521`, `mondrianvenus=1`, the stock firmware and
`/private/var/vm/venus.hevc` (the 2,797-byte 128x128 single-IDR sample, NALs
35/32/33/34/20):

    MONDRIAN VENUS: V21 premap core=0xfffffe… videocc=0xfffffe…
    MONDRIAN VENUS: V19 props: 128x128, 6 DPB + 6 raw
    MONDRIAN VENUS: bitstream 2797 bytes loaded
    MONDRIAN VENUS: V19 frame queued data=2797 from the second region
    MONDRIAN VENUS: V20 re-queued raw + frame after SETTINGS_CHANGE
    MONDRIAN VENUS: HFI buffer type=2 index=… size=262144 data=0 flags=0x0
    MONDRIAN VENUS: V19 PASS DATA PATH; full batch waits
    MONDRIAN VENUS: pas shutdown(9) -> rc=0

So the worker now completes the whole PAS/HFI data path instead of wedging in
`ml_io_map()`. Re-queuing the raw buffers and the frame after the raw port's
`SETTINGS_CHANGE` does **not** make the firmware fill them: all six raw
buffers come back with `data=0`, and the session closes cleanly. That closes
the re-queue hypothesis.

The remaining question is why a valid single-IDR stream produces no filled
output: check the output format/stride/scanline the driver sends for the raw
port and the `data_size` reported by the firmware, or try a different HEVC
sample. Do not repeat the mapping fix or the re-queue probe; both are
measured.

`0522` tested one of those inputs. `DenialOfGravity/ios-redfin` names `2` as
`HFI_COLOR_FORMAT_NV12` (`CF_NV12`, with `0x8002` for the UBWC variant) while
our driver sent `1`. Measured 2026-11-28 with `mondrianvenus=1`:

    MONDRIAN VENUS: V19 props: 128x128, 6 DPB + 6 raw fmt=2
    MONDRIAN VENUS: V19 frame queued data=2797 from the second region
    MONDRIAN VENUS: HFI buffer type=2 index=0..5 size=262144 data=0 flags=0x0

So the donor's enum is accepted but does not fill the raw buffers either;
the second `SETTINGS_CHANGE` re-queue is not reached in this run. The value
is overridable with `mondrianvenusfmt=N` for a one-build A/B, but the
command line has no room for another argument alongside the standard boot
line, so another value needs a trimmed cmdline. The remaining lead is the
stride/scanline the driver sends (`0x00800080`, `0x00800040` for 128x128;
the donor aligns Y stride to 128 and scanlines to 32) or a different HEVC
sample. Neither has been measured.

A second sample was measured: `out/venus-128-multi.hevc`, 60 frames of
`testsrc2` at 128x128/H.265 generated with ffmpeg (38,949 bytes, SHA-256
`fe61df17…`, NALs of every type). With `mondrianvenus=1`:

    MONDRIAN VENUS: bitstream 38949 bytes loaded
    MONDRIAN VENUS: V19 frame queued data=38949 from the second region
    MONDRIAN VENUS: HFI buffer type=2 index=0..5 size=262144 data=0 flags=0x0

Zero raw buffers with `data!=0`, same as the single-IDR sample. The stream
is not the cause either. `0543`/`0544` also summed the first 4 KiB of the raw
VA after the decode attempt: `V21 raw bytes 00 00 00 00 sum=0 nonzero=0/4096`.
The buffer is genuinely empty, so `data=0` is not a reporting quirk. The
remaining lead is the stride/scanline values
the driver sends; video output is still not produced by this port. Do not
repeat the mapping, re-queue, format or sample probes: all are measured.

`0523` changes the second word of `PROP_LINEAR_STRIDE` from `0x00800040` to
`0x00800080` (both words donor-aligned). The first cycle lost fastboot and
needed a physical power + volume-down recovery; a later boot answered with
the new kernel (`Darwin Kernel Version 22.6.0: Sat Nov 28 23:23:10 CET 2026`):

    MONDRIAN VENUS: V19 props: 128x128, 6 DPB + 6 raw fmt=2
    MONDRIAN VENUS: bitstream 38949 bytes loaded
    MONDRIAN VENUS: HFI buffer type=2 index=0..5 size=262144 data=0 flags=0x0
    MONDRIAN VENUS: pas shutdown(9) -> rc=0

Still zero raw buffers with `data!=0`. The donor-aligned stride is not the
gate either. Every short lead on this path is now measured negative (mapping,
re-queue, color enum, sample, stride); do not spend another boot on Venus
without a new hypothesis from the firmware's own response words.

## Hardware decode works: dual-SID SMMU, Bank 1, RESUME and DRAIN (2026-12-17)

Measured with `mondrianvenus=1`, the stock `/private/var/vm/vpu20_4v.mbn` and
the 2,797-byte 128x128 HEVC IDR sample. The first raw buffer comes back filled:

    MONDRIAN VENUS: V22 first input port change rc=1 paused=1
    MONDRIAN VENUS: V22 subcr res=0x800080 depth=0x80008 min=6 prof=2 lvl=0 tier=0 color=0x34021202
    MONDRIAN VENUS: V22 bank0 released
    MONDRIAN VENUS: V22 raw subscribe rc=1 flags=0x1
    MONDRIAN VENUS: V22 bank1 queued; stage/pipe set
    MONDRIAN VENUS: V19 START raw rc=1 flags=0x1
    MONDRIAN VENUS: V22 RESUME sent rc=0; waiting
    MONDRIAN VENUS: HFI pkt type=0x1000008 flags=0x1 port=1 id=71 payload0=0x0
    MONDRIAN VENUS: V22 RESUME bitstream rc=1 flags=0x1
    MONDRIAN VENUS: V22 DRAIN bitstream rc=0
    MONDRIAN VENUS: HFI pkt type=0x1000007 flags=0x1 info=0 port=1 id=72 payload0=0x0
    MONDRIAN VENUS: HFI buffer type=2 index=0 size=262144 data=24576 flags=0x0
    MONDRIAN VENUS: HFI raw 0 Y 4f 2a 4f 2a
    MONDRIAN VENUS: HFI pkt type=0x3000162 flags=0x1 info=1 port=2 id=0 payload0=0x1
    MONDRIAN VENUS: V19 PASS INPUT START
    MONDRIAN VENUS: pas shutdown(9) -> rc=0 transport=0 result=0

`data=24576` is exactly one 128x128 NV12 frame (16384 luma + 8192 chroma), and
`0x03000162` payload `1` is `PICTURE_TYPE_IDR`. A second raw buffer comes back
empty with `flags=0x10000000` (`LAST`, drain marker) and is requeued. The
session then stops and closes cleanly.

The steps that made it work:

1. **Both non-secure SMMU SIDs.** The live DT has `non_secure_cb` on SID
   `0x2180` (mask `0x400`) and `non_secure_pixel_cb` on SID `0x2187` (mask
   `0x400`), both in the APPS SMMU. `ZizhanVpuService.cpp` programs two SMR
   slots routing both SIDs to the same context bank. With only `0x2180` the
   session reaches `DRAIN` and then resets the SoC when the decoder starts
   writing pixels; adding `0x2187` removes the reset and produces the frame.
2. **Release Bank 0 and queue Bank 1.** The first `SETTINGS_CHANGE` pauses
   port 1 (`paused=1`). Release BIN/COMV/NON_COMV/LINE of Bank 0 with the exact
   PA and size they were registered with (host flag `RELEASE`, flags
   `INTR|RESP`), echo the settings-change properties on port 1 and port 2,
   subscribe the raw port twice (wait for both ACKs), queue Bank 1 internal
   buffers plus STAGE/PIPE on port 0, then `START(2)`.
3. **RESUME and DRAIN.** Queue DPB and empty raw buffers (raised `data_size=0`,
   not the buffer size) on port 2, send `RESUME` on port 1 (`PAYLOAD_NONE`)
   and wait for its success ACK, then `DRAIN` on port 1 (`PAYLOAD_NONE`).
4. **No second bitstream copy.** The frame is queued once before the first
   port change; re-queueing it at `BS_PA + BS_SIZE` is not needed.

The raw-buffer lines above are the proof. The remaining F6 work is userspace
wiring (VideoToolbox / `AppleVideoToolbox` bridge, larger resolutions,
encoder); the kernel path now decodes.

## A 60-frame HEVC stream decodes frame by frame (2026-12-17)

`out/venus-128-multi.hevc` (38,949 bytes, 60 frames of 128x128 HEVC) shows
three things about the firmware:

- **One HFI bitstream buffer is one access unit.** Sending the whole file as a
  single buffer returns one NV12 frame (`data=24576`), then an empty raw buffer
  with `flags=0x10000000` (`LAST`): the remaining 59 frames are never decoded.
- **Do not queue the whole stream at once.** Queueing 59 access units before
  `RESUME` makes the firmware answer `HFI pkt type=0x5000003 flags=0x8`
  (`HFI_SYS_ERROR_FATAL`) on `RESUME`.
- **Two input buffers in flight stream all 60 frames.** Split Annex B into
  AUs (a first-slice VCL NAL starts the next AU once the current AU has a VCL;
  parameter sets before the first VCL stay with it). Queue AU 0 before the
  first port change and AU 1 after the raw port starts, then queue AU N+2 when
  `HFI buffer type=1` (port 1) comes back, and send `DRAIN` once the last AU
  is queued. The first port change reports `fw_min=7`, which now selects 7
  DPB and raw slots (the layouts hold 8 each). Measured with the stock
  firmware and the 60-frame sample:

        MONDRIAN VENUS: V23 bitstream 38949 bytes -> 60 AUs
        MONDRIAN VENUS: V23 AU 0 queued data=4779
        MONDRIAN VENUS: V22 subcr res=0x800080 depth=0x80008 min=7 prof=2 lvl=0 tier=0 color=0x34021202
        MONDRIAN VENUS: V23 capture buffers queued slots=7
        MONDRIAN VENUS: V23 AU 1 queued data=2394; streaming
        MONDRIAN VENUS: V23 AU 59 queued on input return
        MONDRIAN VENUS: V23 DRAIN after last AU rc=0
        MONDRIAN VENUS: HFI raw 2 Y 50 1f 59 24
        MONDRIAN VENUS: HFI buffer type=2 index=4 size=262144 data=0 flags=0x10000000
        MONDRIAN VENUS: V23 decode wait done frames=60 expected=60 requeued=61 next_au=60 drain=1
        MONDRIAN VENUS: V19 PASS INPUT START
        MONDRIAN VENUS: pas shutdown(9) -> rc=0 transport=0 result=0

  Every decoded frame reports `data=24576`; the Y samples change frame to
  frame (for example `4a 2f 45 20`, `4f 2a 4f 2a`, `50 24 59 36`), so the
  output is not a repeated first frame. Filled and empty raw/DPB buffers are
  requeued during the wait.

## Higher resolution: 320x240 decodes 6/6 (2026-12-17)

The first port change now drives the output geometry instead of the initial
128x128 hint. Width/height are read from `HFI_PROP_BITSTREAM_RESOLUTION`
(`320x240` -> `res=0x14000f0`), the destination is aligned as the donor does
(`dst_w=ALIGN(w,128)=384`, `dst_h=ALIGN(h,32)=256`), and `LINEAR_STRIDE` is
`0x1800100` / `0x1800080`; the raw NV12 size is 384x256x1.5 = 147456 bytes,
which still fits the 256 KiB raw slot. The 20,350-byte 320x240 stream has 6
AUs and reports `fw_min=5`:

    MONDRIAN VENUS: V23 bitstream 20350 bytes -> 6 AUs
    MONDRIAN VENUS: V22 subcr res=0x14000f0 depth=0x80008 min=5 prof=2 lvl=1 tier=0 color=0x34021202
    MONDRIAN VENUS: V24 picture 320x240 dst=384x256 stride=0x1800100/0x1800080 raw=147456
    MONDRIAN VENUS: V23 capture buffers queued slots=5
    MONDRIAN VENUS: HFI buffer type=2 index=0 size=262144 data=147456 flags=0x0
    MONDRIAN VENUS: HFI raw 0 Y 47 8b d2 26
    MONDRIAN VENUS: V23 decode wait done frames=6 expected=6 requeued=7 next_au=6 drain=1
    MONDRIAN VENUS: V19 PASS INPUT START
    MONDRIAN VENUS: pas shutdown(9) -> rc=0 transport=0 result=0

The Y samples advance across frames (`47 8b d2 26`, `47 8b d2 29`,
`49 93 d2 2b`).

## 720p: 1280x720 decodes 3/3 (2026-12-17)

The buffer window was repacked so 720p fits without crossing the UC region:

- DPB and RAW: 8 slots of 1.5 MiB each (720p QC08C DPB = 1,445,888 bytes,
  raw NV12 = 1,413,120 bytes); COMV: 8 MiB per bank (720p x 8 = 7,373,312
  bytes); BIN 8 MiB, NON_COMV/LINE 2 MiB, PARTIAL/PERSIST 1 MiB.
- The layout fills `0xa7800000..0xabe00000` (70 MiB); the SMMU page-table pool
  grows from 128 KiB to 512 KiB (128 pages), with the canary moved to
  `0x80000` inside the aux window (SFR at `0xe0000`, PAS metadata at
  `0xf0000`).
- Annex B AUs are packed at 4 KiB alignment in the second half of the 2 MiB
  bitstream window instead of a fixed 8 KiB stride, so a 22 KB 720p access
  unit fits.

Measured with the 38,821-byte 1280x720 HEVC sample (3 AUs, max AU 22,352
bytes) and the stock firmware:

    MONDRIAN VENUS: V23 bitstream 38821 bytes -> 3 AUs, packed 45056
    MONDRIAN VENUS: V22 subcr res=0x50002d0 depth=0x80008 min=5 prof=2 lvl=4 tier=0 color=0x34021202
    MONDRIAN VENUS: V24 picture 1280x720 dst=1280x736 stride=0x50002e0/0x5000170 raw=1413120
    MONDRIAN VENUS: V23 capture buffers queued slots=5
    MONDRIAN VENUS: HFI buffer type=2 index=0 size=1572864 data=1413120 flags=0x0
    MONDRIAN VENUS: HFI raw 0 Y 4b 4c 51 51
    MONDRIAN VENUS: HFI buffer type=2 index=2 size=1572864 data=0 flags=0x10000000
    MONDRIAN VENUS: V23 decode wait done frames=3 expected=3 requeued=4 next_au=3 drain=1
    MONDRIAN VENUS: V19 PASS INPUT START
    MONDRIAN VENUS: pas shutdown(9) -> rc=0 transport=0 result=0

The 720p Y samples change between frames (`4b 4c 51 51`, `51 4c 51 51`,
`51 93 ...`), and the session closes cleanly. Larger than 720p needs the
1080p layout in `0680` (next section).

## 1080p: 1920x1080 and 1080x1920 decode 60/60 (measured 2026-12-18)

`0680` moves the buffer window after the UC region: `0xaca00000..0xb7000000`
(166 MiB, below the `0xb8000000` splash). DPB and RAW are 8 slots of 4 MiB
each, COMV 24 MiB per bank, BIN 16 MiB, NON_COMV/LINE 4 MiB, PARTIAL/PERSIST
2 MiB, and the 2 MiB bitstream window starts the span; the 512 KiB SMMU
page-table pool still fits the range. A 1920x1080 picture aligns to
1920x1088 (`raw=3133440`); 1080x1920 aligns to 1152x1920
(`stride=0x4800780/0x48003c0`, `raw=3317760`), which is why RAW uses a 4 MiB
slot rather than the 3 MiB a landscape picture alone needs.

`tools/mondrian-venusd.c` also has to stop its frame reader at kernel EOF:
the read returns 0 bytes when EOS is done, and the old `done == 0 ? 0 : -1`
left the previous header in place and resent the last frame in a tight loop;
venusd then sat in its 30 s `reader_done` wait before answering EOS and
blocked the next session. Returning -1 on a zero-byte read fixes both.

On the diagnostic boot with `mondrianvideo=1`, `vpu20_4v.mbn`, `venus.on`,
`venusd` and `vtvenus` installed:

    avplay 1920x1080: 60 frames in 6.0 s, 1920x1080 420v, exit 0
    server: OPEN codec=2 hint=1920x1080
    server: reusing powered Venus
    server: subcr res=0x7800438 depth=0x80008 min=6 prof=2 lvl=5 tier=0 color=0x34021202
    server: picture 1920x1080 dst=1920x1088 stride=0x7800440/0x7800220 raw=3133440
    server: EOS at 60 AUs / DRAIN ack / frame 0..59 ready
    server: loop end rc=0 frames=60 acked=1 errors=0
    mondrian-venusd: client disconnected frames 60
    avplay 1080x1920: 60 frames in 6.0 s, 1080x1920 420v, exit 0
    server: subcr res=0x4380780 depth=0x80008 min=6 prof=2 lvl=5 tier=0 color=0x34021202
    server: picture 1080x1920 dst=1152x1920 stride=0x4800780/0x48003c0 raw=3317760
    server: loop end rc=0 frames=60 acked=1 errors=0

Safari plays the 1080p HEVC MP4 from the local HTTP page `video1080.html`
through the hardware path: `out/video1080-before.png` and
`out/video1080-after.png` show different advancing frames of the loop,
sessions reach `reusing powered Venus`, `EOS at 60 AUs`, `loop end rc=0
frames=60 acked=1 errors=0`. Safari loop seams open a new decoder session
each loop (1 AU preview plus the 59/60-AU playback session). `0681` gives
`venus_hfi_drain_log()` a quiet limit and passes 20 ms at server teardown,
so the fixed 500 ms STOP-response wait no longer holds venusd blocked:
`vtvenus.log` has no `DecodeFrame blocked >500 ms (send)` lines, `venusd
session ... open` reads 0-1 ms on every reopen, the session timestamps keep
the 2.0 s clip period, and the run ends at 48.2 C level 0 with 0 `HFI
error`/`DRAIN timed out`, 0 `mediaserverd`/`SpringBoard`/`backboardd`
crashes and 0 fence gate. The daily image keeps the software decoder path
and does not start `venusd`.

## Userland NV12 frames over /dev/mondrian-video (2026-12-17)

With `mondrianvenus=1 mondrianvideo=1`, the worker keeps filled raw slots
instead of requeueing them and exposes `/dev/mondrian-video` (major created
with `cdevsw_add`, mode 0666). The name passed to `devfs_make_node` is
`mondrian-video`, not `/dev/mondrian-video`: a full path creates
`/dev/dev/...` and userland gets `ENOENT` (the trap `0518` fixed for the
haptic node).

Each `read()` consumes a serialized stream, per frame: a 32-byte
`struct mv_hdr` (`magic=0x56494445`, frame, width, height, stride,
scanlines, data_size, flags) followed by `data_size` bytes of NV12
(`stride * scanlines * 3 / 2`). `tools/mondrian-video-test.c`
(`tools/build-mondrian-video-test.sh`) reads it. Measured on the 1280x720
sample:

    MONDRIAN VIDEO TEST: open ok
    MONDRIAN VIDEO TEST: frame 0 1280x720 stride=1280 scan=736 size=1413120 flags=0x0 Y[0]=4b Ymean=123
    MONDRIAN VIDEO TEST: frame 1 1280x720 stride=1280 scan=736 size=1413120 flags=0x0 Y[0]=51 Ymean=123
    MONDRIAN VIDEO TEST: frame 2 1280x720 stride=1280 scan=736 size=1413120 flags=0x0 Y[0]=51 Ymean=123
    MONDRIAN VIDEO TEST: done frames=3

The probe still decodes the fixed `/private/var/vm/venus.hevc` once at boot;
feeding arbitrary streams per VideoToolbox session is the next kernel-side
step for the `venusd`/`vtvenus` bridge.

## Streaming decode service on /dev/mondrian-video (2026-12-17)

With `mondrianvideo=1` and without `mondrianvenus=1` the same node is a
session-oriented decode service (`tools/mondrian_video.h`):

- `MV_IOC_OPEN` (`_IOW('V', 1, struct mv_open_req)`) starts a session with
  codec/width/height hints; `MV_IOC_EOS` flushes; `MV_IOC_CLOSE` stops it;
  `MV_IOC_GEOM` reads the output geometry. ioctl data uses the `_IOW`/`_IOR`
  encoding: a bare constant is not copied and arrives as zeros.
- `write()` accepts one Annex B access unit per call. The kernel keeps two
  512 KiB BS slots in flight, blocks the writer when both are busy (the
  backpressure `venusd` expects) and queues the next AU when the firmware
  returns a bitstream buffer.
- `read()` returns decoded frames as the same 32-byte `mv_hdr` plus NV12 from
  a four-frame kernel ring; the worker copies a filled raw slot out and
  requeues it immediately.

`tools/mondrian-video-stream.c` (`tools/build-mondrian-video-stream.sh`)
reads `/private/var/mobile/venus.hevc`, splits its Annex B access units and
streams them from a reader thread while draining frames. Measured on the
1280x720 3-frame sample with the stock firmware:

    MONDRIAN VENUS: server: OPEN codec=2 hint=1280x720
    MONDRIAN VIDEO STREAM: input 38821 bytes -> 3 AUs
    MONDRIAN VIDEO STREAM: frame 0 1280x720 stride=1280 scan=736 size=1413120 Y[0]=4b Ymean=123
    MONDRIAN VIDEO STREAM: frame 1 1280x720 stride=1280 scan=736 size=1413120 Y[0]=51 Ymean=123
    MONDRIAN VIDEO STREAM: frame 2 1280x720 stride=1280 scan=736 size=1413120 Y[0]=51 Ymean=123
    MONDRIAN VIDEO STREAM: done frames=3 expected=3

`tools/mondrian-venusd.c` implements the donor `venusd` socket protocol
(HEVC only; H.264 is refused so VideoToolbox keeps the software decoder;
CREDIT is answered `-ENOTSUP`, the payload copy path) over this device, and
`tools/build-mondrian-vtvenus.sh` compiles the donor `vtvenus` plug-in into
`ExampleIPB.videodecoder`.

## Display properties and the venusd socket (measured 2026-12-18)

`0673` publishes `DisplayPipePlaneBaseAlignment` and
`DisplayPipeStrideRequirements` as dictionaries (`PlaneBaseAlignmentLinear`
64; `StrideLinearHorizontal` 64, `StrideLinearVertical` 1) and writes a
plane's bytes per row at `+0x10` of the IOSurface lock result as well as
`+0x08` (ported from ios-redfin `0925`/`0927`). On the 0673 kernel
`avplay` opens a 720p HEVC MP4, loads `ExampleIPB.videodecoder` and decodes
all 60 frames with the software fallback (`item` advances and 60 frames in
3 s, no `-11819` and no `mediaserverd` crash).

Running `venusd` through SpringBoard's run watcher (uid 501) showed that
`/private/var/vm` is root-owned: binding a socket there fails `Permission
denied`, and a log file precreated there by `wfile` (mode 0755) is not
writable by mediaserverd. Both defaults now live in `/private/var/tmp`
(`venusd.sock`, `vtvenus.log`), while the enable marker stays in
`/private/var/vm/venus.on`. On a diagnostic boot with `mondrianvideo=1`
(without `mondrianvenus=1`) and the 2 MB `vpu20_4v.mbn`, `mondrian-venusd`
listens on `/private/var/tmp/venusd.sock`, `avplay` connects (msg OPEN
codec=2 1280x720), Venus powers on and the kernel decodes and queues two
frames; `vtvenus.log` is created by mediaserverd and records the session.
With an `avplay` run longer than the kernel's cold start, the hardware path
delivers the whole clip: a 5 s run shows 0 frames because the first session
spends 5.8 s mapping/zeroing the Venus windows and powering Venus
(`DecodeFrame resumed after 5836 ms` in `vtvenus.log`; the earlier
`venusd session error -5` was that test cancelling the session at 5 s), while
a 15 s run reads `t=7.0 item=1.07 frames=32 1280x720 420v`, then
`60 frames in 15.0 s` and exits 0. The ring shows `server: frame 0..59 ready`
and `EOS at 60 AUs`/`DRAIN ack`, and `vtvenus.log` shows `first CreateInstance
... venusd connected`, `hvc1 1280x720`, `venusd session 1 open ... in 0 ms`
and `frame 0 copied from the socket (venusd had no credit)`. The log file must
not be precreated by `wfile` (root-owned 0755): mediaserverd creates it itself
in `/private/var/tmp` with mode 0644 and appends to it. `0674` moves
`venus_map_windows()` (mapping, zeroing and flushing the BS/DPB/RAW/BIN/COMV/
LINE/PARTIAL/PERSIST/BANK1 windows) to `venus_server_thread` before it waits
for sessions, so the worker starts at boot and the first session only powers
Venus and opens the HFI session. On the 0674 diagnostic boot the ring shows
`step: canary ok` and `server thread waiting for sessions` before any OPEN;
a 12 s `avplay` run reads `t=1.0 item=0.12 frames=4 new=4 1280x720 420v`,
`t=3.0 item=2.00 frames=60` and `60 frames in 12.0 s` (exit 0), so the first
frame now arrives within the first second instead of after 5.8 s.

## Video in apps and Venus session reuse (measured 2026-12-18)

On the daily image (no `mondrianvideo=1`, no `venusd`, no `venus.on` or
`ExampleIPB.videodecoder` installed), a local HTTP page served from the USB
host at `http://192.168.7.1:8000/video.html` opens in Safari through
`/private/var/vm/mondrian-open`. The page carries
`<video src="/venus-play-720p.mp4" autoplay muted loop playsinline controls>`,
the 1280x720 HEVC MP4 also used by `avplay` (60 frames, 2 s). Safari autoplays
it with the software decoder: `out/video-safari.png` shows the colour-bar
frame at `00:00:01.033`, mediaserverd creates 1280x720 `v024`
(`fmt 0x34323076`, stride 2652) surfaces, and the 18 s run ends with 0
`CRASH mediaserverd`, 0 `fence gate` and 44.3 C level 0. This path needs no
kernel video node; it is the working daily behaviour.

With `mondrianvideo=1`, `vpu20_4v.mbn`, `venus.on`, `mondrian-venusd` (started
through `/private/var/vm/mondrian-run`) and `out/vtvenus.dylib` installed as
`/System/Library/VideoDecoders/ExampleIPB.videodecoder`, the same page makes
VideoToolbox connect to venusd and Venus decode frame 0
(`server: OPEN codec=2 hint=1280x720`, `frame 0 ready`). Safari/AVFoundation
then sends `EOS at 1 AUs` and closes the session, leaving the first frame on
screen, and the next decoder session in the same boot resets the phone:
`venus_smmu_teardown()` cleared only S2CR and left the SMR valid bit set
(this SMMU has idr0 bit 8 clear), so the second `venus_smmu_pick_slots()`
logged `SMR slot 9 already matches Venus SID`; cleanup then called
PIL_SHUTDOWN with `venus_pas_accepted` still set from the first session and
the phone stopped at `pas shutdown enter`.

`0678` clears SMR after S2CR in the teardown and resets `venus_pas_accepted`
after a successful shutdown. With it the second session passes SMMU setup
(`smmu cb=73 slot=9`) and reaches `pas auth_and_reset enter`, where the phone
resets again: the donor port records that `auth_and_reset` unpowered resets
the phone and `venusd` defaults its idle timeout to 0 so a warm session never
does a full PAS shutdown. Hardware decode in apps therefore needs the Venus
worker to keep power/SMMU/firmware up across userland sessions instead of
shutting PAS down after each `venus_server_session()`.

`0679` does that: `venus_server_session()` runs the power/SMMU/firmware and
HFI system init once, sets `venus_server_up`, and on later sessions logs
`server: reusing powered Venus`; the session teardown closes only the HFI
session and logs `server: leaving Venus powered for the next session`.

Measured on the diagnostic boot with kernel `20:59:27`, `mondrianvideo=1`,
`vpu20_4v.mbn`, `venus.on`, `venusd` and `vtvenus` installed: four sessions
in one boot (Safari `video2.html` frames 0-1, `avplay` 60/60 frames in 3.0 s,
another Safari frame 0, one aborted client), three `reusing powered Venus`,
four `server: session closed`, `pas auth_and_reset` only once, zero
`pas shutdown`, zero SMR mismatch, the same boot banner throughout, 0
`CRASH`/0 fence gate and 49.0 C level 0 after activity. `avplay` through
`venusd` still decodes the whole 720p clip on a reused powered Venus.

Safari's 1-2 AU `EOS` is a preview/poster decoder session, not the playback
session: VideoToolbox calls `FinishDelayedFrames` after the first frames and
the plugin sends `VD_EOS` for that session by design. On the `20:59:27`
diagnostic boot, tapping the video's play control started playback; muted
autoplay later ran on its own on the 0681 1080p boot (seven complete 60-frame
loops before any tap). Ring `out/ring-video-final.txt` then shows
four closed sessions in one boot and no reset: session 0 frames 1 / `EOS at 1
AUs` (`loop end rc=0 frames=1`), session 1 `reusing powered Venus` frames 60
/ `EOS at 60 AUs` (`loop end rc=0 frames=60 acked=1 errors=0`), session 2
frames 1, session 3 `reusing powered Venus` frames 60 (`loop end rc=0
frames=60 acked=1 errors=0`). There are 3 `reusing powered Venus`, 0 SMR
mismatch, 1 `pas auth_and_reset` (initial bring-up only), 0 `pas shutdown`,
0 `CRASH`, 0 fence gate and 41.2 C level 0 after playback. Screenshots
`out/video-play-after2.png` at `00:00:00.000` and `out/video-now.png` at
`00:00:01.967` show the frame advancing. Full 720p HEVC hardware playback
inside Safari is therefore working with `0679`.

Video with audio works once `VirtualAudio` is restored
(`docs/MONDIAN_AUDIO.md`): `avplay-audio` advances at `rate 1.0` with 60/60
frames (software on the plain diagnostic boot, 60-AU Venus sessions on the
`mondrianvideo=1` boot) and Safari's `videoaud.html` shows the 1080p frame at
0:02 with the speaker control, 0 `CRASH mediaserverd`; the daily boot stays at
41.6 C level 0. Muted video-only autoplay also works:
`out/ring-1080-safari-before.txt`, saved before any tap, already has seven
complete 60-frame loops of the 1080p page. Unmuted autoplay without a tap is
Safari policy (measured 2026-12-18): `videoauto.html` with `autoplay` and an
audio track stays at `0:00` with the play control after 15 s and produces no
`client: start io`, while the same page plays 60/60 frames and starts audio
after a tap. Still open: the speaker ear check of media audio. The daily image
keeps the software decoder path (verified above) and does not start `venusd`.
