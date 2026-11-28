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

`0520` therefore says nothing about the raw-port reconfigure. Before another
video boot, prove that `venus_map_windows()` completes: either free mappings
in that submap or move the Venus maps to the premap phase, and log both
return values. Do not re-run `0520` hoping for a different answer; the next
boot must answer the mapping question first.
