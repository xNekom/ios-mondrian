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

## The next hypothesis: RESUME on both ports (2026-12-16)

Two donors name the same step after a `SETTINGS_CHANGE`. Mainline Linux
iris sends `HFI_CMD_RESUME` on both the bitstream and the raw ports after the
last pre-change buffer, and `UniXNU-zizhan`'s `ZizhanVpuDecodePlan.h`
(BSD-2-Clause-Patent, device-verified on SM8475) releases the first internal
buffers, sets the raw-port properties (NV12, linear stride, host buffer count
64), queues the DPB and linear output buffers, starts the raw port, then
sends `RESUME` and `DRAIN`. Our `SETTINGS_CHANGE` handling (`V20`) only
re-queues raw buffers and the frame (`0521`). Neither read has been measured
on this port yet; the identity of the exact HFI command and its payload is the
open question.
