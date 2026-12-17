# Android capture: what the port took from a LineageOS boot

On 2026-12-10 the phone was booted into LineageOS 24.0 (`lineage_mondrian-userdebug`,
`ro.bootimage.build.fingerprint=POCO/mondrian_global/mondrian:15/AQ3A.250226.002/OS3.0.5.0.VMNMIXM`,
Linux 5.10 GKI) with `adb root`, and the vendor side was captured so the port
does not need a second Android boot for the same measurement. Everything below
ran on that boot; the binaries are kept outside git, in `out/android-files/`
(ignored), and this page is the index.

The firmware is **Android 15** (`OS3.0.5.0.VMNMIXM`); the older
`out/stock-vendor.img` (Android 12) is a different image and must not be used
as the phone's firmware reference.

## Archives

| file | contents |
| --- | --- |
| `out/android-files/camera-libs.tgz` | `/vendor/lib64/camera`: the `com.qti.sensor.*`, `com.qti.eeprom.*`, `com.qti.actuator.*` and `com.qti.sensormodule.*.bin` for the four sensors |
| `out/android-files/camera-config.tgz` | the small `/vendor/etc/camera` configs (`camxoverridesettings.txt`, xml/json, `xiaomi/`); the multi-hundred-MB AI models were left out |
| `out/android-files/gfx-libs.tgz` | `/vendor/lib64/hw` (audio, camera, bluetooth HALs) and `/vendor/lib64/egl` |
| `out/android-files/audio-config.tgz` | `/vendor/etc/audio`, `/vendor/etc/wifi`, `acdbdata`, `mixer_paths*.xml`, `audio_policy*.xml`, `audio_effects*.xml` |
| `out/android-files/firmware.tgz` | `/vendor/firmware` (Venus `vpu20_4v.*`, `a730_zap.*`, wlan configs) |
| `out/android-files/firmware-mnt.tgz` | `/vendor/firmware_mnt/image` (280 MB): `adsp.mdt + adsp.b00..b25`, `qca6490/amss20.bin`, `m3.bin`, `bdwlan.*`, `modem_pr/` |
| `out/android-files/modules.tgz` | `/vendor_dlkm/lib/modules` (haptics, `aw882xx`, `cnss2`/`qca_cld3_qca6490`, `btpower` and the rest) |
| `out/android-files/configs.tgz` | `/proc/config.gz`, `/vendor/build.prop`, `/system/build.prop`, `fstab.qcom`, `/vendor/etc/init`, thermal configs |
| `out/android-files/modem_a.img` | the whole `modem_a` partition (380 MB), the MPSS image |
| `out/android-files/vendor.img` | the whole `vendor` partition (2.0 GB, ext2, mounted read-only here): every HAL lib and daemon for camera, audio, Wi-Fi, Bluetooth, fingerprint (Goodix/FPC), NFC (NXP), IR, sensors, display and charger |
| `out/android-files/vendor_dlkm.img` | the whole `vendor_dlkm` partition (90 MB, ext2), all the vendor kernel modules |
| `out/android-files/persist.img`, `persistbak.img` | the `persist` partition and its backup (64 MB each), the per-unit calibration store |
| `out/android-files/gpt/` | `gpt-primary.bin`, `gpt-backup.bin`, `modemst1.img`, `modemst2.img` |

`out/android/mondrian-dump/` holds the text side: `identity.txt` (prop dump),
`dmesg.txt`, `logcat.txt`, `live-fdt.dtb`, `thermal.txt`, `regulators.txt`,
`audio.txt`, `audio-flinger.txt`, `audio-policy.txt`, `camera-dumpsys.txt`,
`camera-list.txt`, `gpu.txt`, `surfaceflinger.txt`, `wireless.txt`,
`video.txt`, `modem.txt`, `sensors.txt`, `display-touch.txt`, `kallsyms.txt`
and the haptics traces `hap-trace2.txt` / `hap-trace3.txt`.

To reproduce: boot LineageOS with `adb root`, push
`out/android-full-dump.sh` and `out/android-pack.sh`, run them, and pull
`/data/local/tmp/mondrian-dump` and the `*.tgz` archives.

## Haptics: the working register sequence (measured)

The stock `qcom_hv_haptics` driver (module `qcom-hv-haptics.ko`, input device
`/dev/input/input1`) was traced with kprobes on `regmap_bulk_write` while
`cmd vibrator_manager synced -f oneshot 600 255` ran. One 600 ms vibration is:

```
0xf048 = 0x25            VMAX = 37 * 50 = 1850 mV
0xf170 = 0xff ... (8B)   brake samples
0xf126 = 0xbf            direct-play amplitude (191)
0xf071 = 0x00
0xf070 = 0x05            brake amplitudes
0xf066 = 0x07            clear SC / auto-res / hpwr-ready faults
0xf04c = 0x81            PLAY | DIRECT_PLAY
SDAM 0x9d42 = 1, 0x9de5 = 1   hBoost on AFTER the play
0xf126 = 0xff            amplitude raised after the boost
(then 0xf04c = 0x01, and SDAM 0x9d42 = 2 at +2 s)
```

There is **no `0xf068` (VSET) write** in this path, and the brake registers
`0xf170`/`0xf070` are written, which `mondrian_haptics.c` never does. The DT
node (`/sys/firmware/devicetree/base/soc/qcom,spmi@c42d000/qcom,pm8350b@3/
qcom,hv-haptics@f000`) matches the live iOS tree: `qcom,vmax-mv = 0x4e2`
(1250), `qcom,lra-period-us = 0x16fa` (5882), brake pattern `ff3f1f`, six
effects at `wf-vmax-mv = 0xe10` (3600) and `wf-pattern-period-us = 0x1a0b`.

The SPMI path is not blocked on this board's stock boot: the block accepts the
direct play at `0x81`, and the vibration is real (the user feels it). Replay
the sequence above in `mondrian_haptics.c` before trying the SoundWire route.

## Camera: sensors, addresses and CCI

Probed by the vendor camera HAL (`dmesg` on the Android 15 firmware):

| sensor | module | CCI | slave | sensor id |
| --- | --- | --- | --- | --- |
| wide | `mondrian_sunny_ov64b40_wide_i` | cci0 | `0x20` | `0x5664` |
| front | `mondrian_ofilm_ov16a1q_front_i` | cci0 | `0x20` | `0x1641` |
| ultra | `mondrian_ofilm_ov08d10_ultra_i` | cci0 | `0x6c` | `0x5647` |
| macro | `mondrian_sunny_ov02b10_macro_i` | cci1 | `0x78` | `0x2b` |

`cam-sensor0..2` bind to `ac15000.qcom,cci0` and `cam-sensor3` to
`ac16000.qcom,cci1` (from the Android log). The seven camera devices are
`Device 0..6`; the four sensors above are the rear/front set. The `.so` files
carry the register tables; the `.bin` files are Chromatix tuning, not the
module description.

**The power recipe is in the live tree** (`dt_node` on the four `qcom,cam-sensor`
nodes of `out/android/mondrian-dump/live-fdt.dtb`):

| sensor | CCI master | CSIPHY | MCLK pad | reset pad | rails |
| --- | --- | --- | --- | --- | --- |
| 0 wide | 1 | 2 | 102 | 126 | `cam_vdig` 1.1 V, `cam_vana` 2.8 V, `cam_v_custom1` 1.86 V |
| 1 front | 0 | 4 | 105 | 127 | `cam_vana` 2.8 V |
| 2 ultra | 0 | 1 | 101 | 24 | `cam_vana` 2.8 V |
| 3 macro | 0 | 0 | 100 | 128 | `cam_vio` 1.8 V, `cam_vana` 2.8 V |

The rails are **fixed GPIO regulators**, not PMIC ones: `cam_vana` is
`gpio-regulator@5` (TLMM 70) and `cam_v_custom1` is `gpio-regulator@7` (TLMM
97); `cam_vdig` is `gpio-regulator@6` behind a `vin-supply`, and `cam_vio` is
the PMIC's 1.8 V. The MCLK is CAMCC index `0x50` of
`/soc/clock-controller@ade0000` at 24 MHz (`clock-rates = <0x124f800>`), and the
sensor's `cam_clk` regulator is the always-on clock rail. So a bring-up probe is
two TLMM writes, one CAMCC gate, the reset pad, and a CCI read of the chip-id
register — no PMIC programming beyond `cam_vio`.

**The CCI bus is bit-bangable.** `cci0_active`'s `pins` property is the string
list `"gpio110", "gpio111"`, so CCI0's SDA/SCL are ordinary TLMM pads (drive 4,
pull-up) and a probe can drive them the way `mondrian_audio_probe.c` drives the
AW88261 I2C, without writing a CCI controller driver. CCI0 itself is at
`0xac15000` (4 KiB, IRQ GIC SPI 460 / INTID 492) and takes `cci_0_clk_src` and
`cci_0_clk` from CAMCC (indices 8 and 7). The sensor addresses from the table
above are the 8-bit writes (wide `0x20`), so the 7-bit target is `0x10`.

`0588` is that probe (`mondriancam=1`): rails on TLMM 2/70/97, MCLK2 through
CAMCC (`0x15038` RCG, `0x1503c` CFG, `0x15050` branch), reset on TLMM 126 and
one SCCB read of register `0x300a`. **It hangs the phone before USB enumerates
(measured 2026-12-11), so the boot image that carries `mondriancam=1` must be
replaced with a clean shim before powering the phone on again.** The previous
boot's ring shows the shape of the hang: the kernel is alive at
`SMP t=1174s 1 procs` with only the timer/memory lines and no userspace, and
no panic text at all — the probe wedges the root-mount thread, the boot never
reaches launchd, and the early `camera:` lines are already overwritten when the
ring is read afterwards. The first suspect is the MCLK2 write: the CAMCC root is
written as parent 0 (TCXO) with div 1 and the branch is enabled without polling
the branch halt or waiting for the RCG root to report, and a clock root that
never starts can wedge the interconnect. Rework it as a clk-rcg2 sequence (poll
`CFG_RCGR`/branch halt, verify `CMD_RCGR` root enable) and bring MCLK2 up on its
own before the rails and the I2C. `0589` moves the probe to the ring's
`camera` command so a wedged clock costs the command thread instead of the boot,
and `0590` makes the clock read-only: it logs `cmd`/`cfg`/`en` as the
bootloader left them, then does the rails, the reset pulse and the SCCB read.
**The read-only probe wedges the command thread too** (measured 2026-12-11:
`camera` answers `camera probe` and `pos` never answers again), so the wedge is
the first CAMCC access itself, not the write: a register block whose GDSC or
power domain is off stalls the interconnect on access. The next step is to
leave CAMCC alone, read the CAMSS GDSC/ownership from the vendor kernel or the
SPMI map, and enable that before any MCLK register is touched — not another
probe iteration.

**The missing piece is a GCC clock, not the write (derived 2026-12-11).** The
upstream `camcc` node takes `GCC_CAMERA_AHB_CLK` as its interface clock, and
`gcc-sm8450.c` marks `gcc_camera_ahb_clk` (`0x36004`) and `gcc_camera_xo_clk`
(`0x36020`) `CLK_IS_CRITICAL`, setting both enable bits in its own probe
(`regmap_update_bits(regmap, 0x36004, BIT(0), BIT(0))` and the same at
`0x36020`). This port never did, so CAMCC's register interface had no clock and
the first access stalls the interconnect whether it reads or writes — which is
exactly what `0588`-`0590` measured. `0595` turns both branches on, waits for
`BRANCH_HALT` (bit 31) to clear with a 100 ms ceiling, logs the result as
`camera: gcc camera ahb/xo on`, and only then maps CAMCC.

**Measured with `0595` in (2026-12-11): the clock is not enough.** The ring reads
`camera: gcc camera ahb/xo on` and then nothing — the first CAMCC read still
stops the probe thread. The channel survives (that is `0591`'s async worker
doing its job), so the wedge is now a fact about the *block*, not about the
clock. What is left is the power domain the upstream DT names:
`power-domains = <&rpmhpd SM8450_MMCX>; required-opps = <&rpmhpd_opp_low_svs>;`.
`0596` votes `mmcx.lvl` through the cmd-db with the same
`mondrian_rpmh_write_batch` the ADSP uses for cx/mx, logs
`camera: mmcx.lvl 0x.. -> corner N`, and refuses to read CAMCC when the vote
fails.

**Measured with `0596` in (2026-12-11): the vote lands and the read still
stops.** The ring reads `cmd-db "mmcx.lvl" 0x30080` and `mmcx.lvl 0x30080 ->
corner 5`, next to the ADSP's own `rail 0x30000 -> 0x9` (cx) and `0x30010 ->
0x8` (mx) from the same batch, so the RPMh path works; the first CAMCC read
still stops the worker. The cause is the window, not the block: every access
goes through `ml_io_map(CAMCC_BASE, 0x2000)` and the probe reads `0x15038`,
0x13038 bytes past the end of that mapping. `0597` maps the node's whole
`0x20000` (its `reg` in the DT) and keeps the clock and MMCX work, since both
are what a vendor probe does first.

**Measured with `0597` in (2026-12-11): the block answers.** The ring reads
`camera: camcc mclk2 cmd 0x80000000 cfg 0x0 en 0x80000000` — root and branch
off, as the bootloader left them — then `camera: sensor0 id 0x0000 rc 5`: the
SCCB read runs and NACKs because the sensor has no MCLK. `0598` drives MCLK2 the
way clk-rcg2 does (source TCXO 0, no divider, `CMD_RCGR` bit 0 with the bit-24
off status; the branch CBCR bit 0 with the bit-31 halt), logs the final
registers and elapsed milliseconds, and then lets the rails, the reset pulse and
the SCCB read run in the same command.

**Measured with `0598` in (2026-12-11): the root did not start, and the bits say
why.** The ring reads `mclk2 root cmd 0x80000000 after 0 ms` and `mclk2 branch
en 0x80000001 after 100 ms` — root off, branch halted, sensor still NACKing.
`clk-rcg2.c` defines `CMD_UPDATE = BIT(0)`, `CMD_ROOT_EN = BIT(1)` and
`CMD_ROOT_OFF = BIT(31)`, and the divider field takes `2*h-1` (the `F` macro
stores `2*h-1`, `calc_rate` doubles the parent and divides by `hid+1`, so `hid`
1 is a divider of 1). `0598` wrote `1` — the update bit — and polled bit 24, so
the root was never enabled. `0599` writes `CFG_RCGR = 1`, `CMD_UPDATE`, then
`ROOT_EN`, polls `ROOT_OFF`, and only then enables the branch.

**Measured with `0599` in (2026-12-11): the root runs, the branch does not.**
The ring reads `mclk2 update cmd 0x80000000 after 0 ms`, `mclk2 root cmd 0x2
after 0 ms` (ROOT_EN set, ROOT_OFF clear) and `mclk2 branch en 0x80000001 after
100 ms`: a running root and a branch that stays halted, which is what a branch
in a power domain that is off looks like. `0600` enables `titan_top_gdsc`
(CAMCC `0x131dc`; `SW_COLLAPSE` bit 0, `POWER_ON` bit 31) before it programs the
branch, so the SCCB read after it is the first one with a real MCLK on the
sensor.

**Measured with `0600` in (2026-12-11): the domain and the branch come up.**
The ring reads `titan gdsc 0xf822f000 after 1 ms` (`POWER_ON` set) and `mclk2
branch en 0x1 after 0 ms` (halt clear), so CAMCC does run MCLK2 — and the sensor
still NACKs. What the probe never did is mux the MCLK pad: sensor 0's pad is
TLMM 102, and a TLMM pad stays a GPIO until its function is selected (`cam_mclk`
is selector 5 in `pinctrl-sm8450.c`'s function list). `0601` muxes it (no pull,
2 mA, output) and logs the register before the root is programmed.

**Measured with `0601` in (2026-12-11): the pad takes the function and the sensor
still NACKs.** The ring reads `mclk pad 102 cfg 0x214` (function 5 = `cam_mclk`,
output enabled), `mclk2 root cmd 0x2` and `mclk2 branch en 0x1`, so the clock
does reach the pad. The rest of the recipe was checked against the live tree:
`qcom,cam-sensor0` sits under `qcom,cci0@ac15000` (pads 110/111, which the probe
bit-bangs), its `gpios` are 102 (MCLK2) and 126 (reset), and
`camera_wide_dvdd_ldo`'s `vin-supply` is `pm8350_s12`, an RPMh SMPS with
`qcom,init-voltage = 0x132a40` (1.255 V) that the bootloader leaves off. `0602`
votes S12 at 1255 mV through the cmd-db before the rails.

**Measured with `0602` in (2026-12-11): the vote lands and the sensor still
NACKs.** The ring reads `smpb12 0x40100 -> 1255 mV` (the cmd-db calls the
resource `smpb12`, not `pm8350_s12`), then the pad, root and branch as before,
and `sensor0 id 0x0000 rc 5`. The vote was accepted by the RSC but it only wrote
the voltage word.

The RPMh VRM layout is in `drivers/regulator/qcom-rpmh-regulator.c`: one
resource is **three registers off the cmd-db address**, `0x0` voltage in
millivolts, `0x4` enable, `0x8` mode (PMIC5 SMPS: retention 3, PFM 4, AUTO 6,
PWM 7), and the driver sends each one as its own single-command
`rpmh_write(RPMH_ACTIVE_ONLY_STATE, ...)`. So `0602` left the SMPS disabled and
the LDO without input. `0603` votes 1255 mV, then enable 1, then mode AUTO, one
command per register.

**Measured with `0603` in (2026-12-11):** `smpb12 0x40100 volt+en+mode(6) done`
and still `sensor0 id 0x0000 rc 5`. The rail is now enabled, so the NACK is the
bus, and the live tree says the bus was wrong: `qcom,cci0@ac15000` maps its
`m1_active`/`m1_suspend` to `cci1_active`/`cci1_suspend` ("gpio112"/"gpio113"),
and `qcom,cam-sensor0` declares `cci-master = 1`. The probe bit-banged 110/111,
which are master 0, where nothing is wired. `0604` moves SDA/SCL to 112/113 and
scans the slave addresses a wide OV64B can be strapped to (0x10, 0x36, 0x20,
0x6c), because the node has no `reg`.

**Measured with `0604` in (2026-12-12): master 1 NACKs on all four addresses**
(`m1 addr 0x10|0x36|0x20|0x6c id 0x0000 rc 5`), so the pair is not the whole
story. The vendor camera is closed (mondrian-s-oss ships only a `techpack` stub)
and the node has no `reg`, so neither the reset polarity nor the wired pair can
be read. `0605` scans the four pinctrl groups the tree defines (cci0 m0 =
110/111, cci0 m1 = 112/113, cci1 m0 = 114/115, cci1 m1 = 208/209) with the
reset held low and again released high, logging the idle level of both lines and
the reply of every plausible address (0x10/0x20/0x36/0x3d/0x6c, EEPROM 0x50,
actuator 0x0c). One boot answers polarity, bus and address.

**Measured with `0605` in (2026-12-12): both lines of every pair sit low**
(`m1 rst0 idle sda 0 scl 0`, same for m0, c1m0 and c1m1) with the pull-up
programmed, so every address NACKs and the scan answered nothing. A bus with
both lines low is an electrical fault, not protocol. `0606` logs CFG/IN_OUT of
the CCI pins as the bootloader left them, drives each high at 2 mA, reads back
and releases: a pad that stays 0 while driven has no I/O supply or is not
writable; a pad that reads 1 only while driven lacks the board's pull-ups (the
sensor's I/O rail or a level shifter). Until one of those is known, no address
or reset experiment can succeed.

**Measured with `0606` in (2026-12-12): the pull-up works and the CCI lines are
held low from outside.** Pad 126 released to pull-up reads 1, and pads 110-115
drive high (`inout 0x3` while driven) but read 0 once released to the same
pull-up; the bootloader had left them pulled down (`cfg 0x1`). Pads 208/209 are
not writable at all (`cfg` keeps bit 11 and the pad never reads high). So the
bus is not a protocol problem: something holds both lines down, which is what an
unpowered camera module does through its ESD diodes. The live tree configures
`bias-pull-up` and 4-8 mA on those pads, so the pull-up is the vendor's own.

**Android cannot show the rails at camera-open on this unit.** `debugfs` is not
built in (`mount -t debugfs` answers `No such device`), so `pinmux-pins`,
`pinconf-pins` and `regulator_summary` do not exist; the only camera app is
Google Camera without GMS and it never connects a client (`Active Camera
Clients: []`), so the sensor is only ever powered by the boot probe at 7.4 s.
The sysfs rail table at rest keeps `pm8350c_l2` and `pm8350c_l12` at 1.8 V with
one user each and `pm8350_s12` at 1.35 V with three users; the four camera LDOs
are off.

`0607` measures what `0606` did not: CFG/IN_OUT of the three enable pins (2, 70,
97), the MCLK pad sampled four times, the bus idle level after toggling each
rail off and on, and the bus after voting `ldoc12`/`ldoc2` at 1.8 V.

**Measured with `0607` in (2026-12-12): the enables are high and nothing moves
the bus.** Pads 2/70/97 read `cfg 0x200 inout 0x3` (driving, EN high) before and
after the drive test, and hold high with no pull. The MCLK pad samples `inout
0x0` four times (a 19.2 MHz output should not read the same level four times;
the root and branch registers are correct for TCXO/1, so the pad's input bit may
simply not follow a muxed clock). The bus stays `0/0` after every rail toggle
and after `ldoc12 -> 1800 mV on` and `ldoc2 -> 1800 mV on`.

`0608` closes the electrical list: it votes the two 1.8 V SMPS an Android boot
keeps enabled (`pm8350c_s1`, `pm8350_s10`) with the bus read after each, holds
the three camera rails high 100 ms, low 100 ms and high again (an inverted
enable would show), and pulses the reset with 20 ms on each side, reading 0x10
after each level. A bus that never moves under all that is a hardware wall.

**Measured with `0637` in (2026-12-17): the remaining always-on rails do not
move the bus either.** The live DT has `CAMERA_ULTRA_AVDD`, `CAMERA_MACRO_AVDD`
and `CAMERA_MACRO_IOVDD` as fixed regulators under `pm8350c_bob` (phandle
`0x30d`, cmd-db `bobc1`), and Android keeps `pm8350c_bob` at 3296000 uV,
`pm8350c_l9` at 3.2 V and `pm8350_l2` at 3.075 V. The probe votes `bobc1` 3296
mV, `ldoc9` 3200 mV and `ldob2` 3075 mV: all three print `-> ... mV on`
(`bobc1 -> 3296 mV on`, `ldoc9 -> 3200 mV on`, `ldob2 -> 3075 mV on`) and the
bus stays `0/0`; the 0x10 read still returns `id 0x0000 rc 5`. With the clock,
MMCX, GDSC, pads, reset and every rail from the Android snapshot voted, the bus
reading is an electrical question for the meter.

## Audio

- ALSA card 0 `waipio-mtp-snd-card`; the speaker path is
  `TDM-LPAIF-RX-TERTIARY` (`multicodec-31`), the codec DMAs are
  `CODEC_DMA-LPAIF_RXTX-RX-*`.
- The AW88261 pair answers at I2C `0x34` and `0x35` (the iOS port already uses
  `0x0311` after start).
- HAL libs: `audio.primary.taro.so`, `audio.bluetooth.default.so`,
  `android.hardware.audio@7.0-impl.so`; configs in `acdbdata/`,
  `mixer_paths*.xml`.
- The iOS system-sound path is a CoreAudio question (VAD/bundle-id), not a
  hardware one; this capture does not change it.
- The **ADSP firmware** is `/vendor/firmware_mnt/image/adsp.mdt` plus
  `adsp.b00..b25` (also in `firmware-mnt.tgz`). Join it for the iOS boot with
  `python3 tools/adsp-image.py out/adsp.mbn out/adsp-src` (26 program headers,
  23,630,248 bytes, ELF; the same size the port used before) and push it to
  `/private/var/vm/adsp.mbn` with `tools/usb-ring.py wfile`. The `adsp.mbn`
  on the old iOS root is erased by a root flash, which is why the audio worker
  logs `waiting for /private/var/vm/adsp.mbn (last read=-999)`.

## GPU / GLES

`/sys/class/kgsl/kgsl-3d0/gpu_model` = **Adreno730v310**, frequencies
900/862/815/765/710/645/580/515/439/364/324/285/220 MHz, governor
`msm-adreno-tz`, `default_pwrlevel`/`acd`/`bcl` present. The iOS GLES path
already works through Mesa; the 120 Hz ceiling is the compositor's pass count
(`docs/UI_PERFORMANCE.md`), not a missing GPU fact.

## Wi-Fi / Bluetooth

- Kernel: `cnss2`, `qca_cld3_qca6490` (`hif_get_device_type: QCA6490`), MHI,
  `icnss2`, `cnss_nl`, `wlan_firmware_service`; `wlan0` is up.
- Firmware from `/vendor/firmware_mnt/image/qca6490`: `amss20.bin` (5.3 MB),
  `m3.bin` (267 KB), `Data20.msc`, `bdwlan.*`, `regdb_xiaomi.bin`; the config
  `WCNSS_qcom_cfg.ini` and `wlan_mac.bin` are in
  `/vendor/firmware/wlan/qca_cld/qca6490`.
- Bluetooth: `btpower`, `qbt_handler`, `bt_fm_slim`, `radio-i2c-rtc6226-qca`;
  `bluetooth_power: on` at boot; the properties list LE/A2DP/ASHA profiles.
  The iOS Bluetooth stack already works.

## Fingerprint, NFC, IR and the rest

The full `vendor.img` is the catch-all: it was mounted read-only and holds the
fingerprint service (`bin/hw/android.hardware.biometrics.fingerprint-service.xiaomi`),
both vendors' firmware (`firmware/goodix_firmware_m11a.bin`,
`firmware/goodix_cfg_group_m11a.bin`, and the FPC `fpcmond` image in
`firmware_mnt`), the NXP NFC service and `libnfc-nxp.conf`, the IR driver, the
sensor HAL and the display/charger parts. The per-unit calibration is in
`persist.img`; the TEE images (`tz`, `hyp`, `xbl`) were deliberately not
touched.

Not captured on purpose: the multi-hundred-MB camera AI/tuning models in
`/vendor/etc/camera` (`.dlc`, model bins) and the stock HyperOS `system` /
`vendor` images (the running vendor is the LineageOS one, built from the same
Android 15 blobs). The stock HyperOS ROM would only be needed if a byte-exact
stock image is required; the hardware facts are all here.

## Video

`msm_vidc` loads `vpu20_4v` (`video-firmware.2.4-4774f455...`, build
2024-08-05); `/dev/video0`, `video1`, `video32`, `video33` exist. The firmware
is in `firmware.tgz`; the iOS Venus bring-up (0420) has the same firmware
family.

## Thermal, power, modem

- `thermal.txt` lists the vendor zones (`pa`, `mmw*`, `sub1-*`, `cpuss-*`,
  `gpuss-*`, ...) with the current millidegrees and `step_wise`; the trips are
  in `out/android-extra.log` (most 125 C; the CPU/GPU zones carry the real
  policy). This is the map behind the 35 HID zones of `0578`.
- `regulators.txt` lists every regulator, its state and voltage.
- Modem: `modem_a` image, `modemst1/2`, `modem_pr/mcfg`, and the dmesg
  MPSS/IPA/QRTR lines; the iOS modem work is the last item and has its
  reference here.

## Reading the last Android boot without a recovery

Android writes no log file the port can read, but three partitions do survive a
failed boot, and there are two ways in.

**From a recovery with adb root** (the reliable one):

```sh
adb shell "dd if=/dev/block/by-name/oops of=/tmp/oops.bin bs=1M count=16"
adb pull /tmp/oops.bin
```

**From the iOS kernel** (`0519` exposes one partition at a time as
`/dev/rufsmodem0`; the ring's `alt NAME` retargets it at any GPT entry):

```sh
python3 tools/usb-ring.py alt oops
python3 tools/usb-ring.py blkdump /dev/rufsmodem0 out/oops.bin
```

The ring route is slow **and lossy**: `blkdump` reads in 1,024-byte steps, the
raw node counts blocks of `su.secsize` (4,096 here), and XNU's `physio` drops
the offset inside the block, so every 1 KiB request returns the **first** 1 KiB
of its 4 KiB sector. The dump repeats each sector's head four times and the
other three quarters never arrive. Use it for text that lives near a sector
head, and `adb pull` from a recovery for anything that must be exact.

- **`oops`** (`sda15`, 16 MiB) is an MTD ring (`block2mtd`) of 2 MiB pages.
  `mtdoops` writes the running kernel's log when the power key is held for
  ~8 s (`pwrkey_bark_irq ... start dump mtdoops`) and on a panic. Pages of a
  recovery boot end at `init: powerctl_shutdown_time_ms`; a page that ends
  mid-boot is the boot that died.
- **`misc`** holds the bootloader control block at offset 0. Any recovery
  writes `boot-recovery` there, so `adb reboot` from a recovery re-enters the
  recovery; clear it from the bootloader with `fastboot erase misc` to get a
  normal boot.
- **`logfs`** (8 MiB) is the bootloader's own log and the only place that says
  what the ABL did:

  | line | meaning |
  | --- | --- |
  | `KeyPress:N, BootReason:B` | key state and why this boot started |
  | `BootReason:34` / `32` | normal power-on |
  | `BootReason:1` + `Recovery:1` | the previous boot did not complete; the ABL boots recovery |
  | `BootReason:2` + `Fastboot=1` | the ABL enters fastboot |
  | `Active Slot _x is bootable, retry count N` | which slot and how many attempts are left |
  | `avb_slot_verify ... Hash of data does not match` | `vbmeta` does not describe the images (normal on an unlocked boot) |

  `fastboot boot IMAGE` does **not** RAM-boot on this ABL: it resets and boots
  the active slot, so it cannot be used to test a kernel in isolation.

Measured 2026-12-10/11: the failed boot's record reads `recovery: [libfs_mgr]
Invalid f2fs superblock on '/dev/block/bootdevice/by-name/userdata'`, then
`Failed to mount /data: File exists` and init's
`/system/bin/recovery --prompt_and_wipe_data --reason=enablefilecrypto_failed`.
**`fastboot -w` erases userdata to raw and Android does not format it**, so the
next boot cannot mount `/data` and stops at the wipe prompt. Formatting
`userdata` from a shell is not enough on its own; **the recovery's "Factory data
reset" is what fixes it**, because it also formats `metadata` through the same
path Android uses. After that reset the build boots to the launcher.

## The log that survives a reset: `minidump`

`/dev/block/by-name/minidump` (96 MiB, `sda25`) carries the Qualcomm `md_*.BIN`
sections the ABL writes before the next boot: one section per recorded crash
holds the **whole kernel log** of that boot, `Kernel command line` included.
Read it from any recovery:

```sh
adb shell dd if=/dev/block/by-name/minidump of=/tmp/md.bin bs=1M
adb pull /tmp/md.bin
python3 tools/minidump-logs.py md.bin      # or strings -a, grep "Kernel panic"
```

Two channels that look usable but are not, measured on this phone:

- `ramoops`/`pstore` never survives a reset: the ABL retrains DDR
  (`[ddr_retraining] Do ddr retraining` in `logfs`), so `/sys/fs/pstore` stays
  empty even after `echo c > /proc/sysrq-trigger`. The ramoops console does
  register and does log; the data is simply gone by the time anything can read it.
- `mtdoops` needs its module, which does not load before userspace, so it cannot
  capture a boot that stops early.

A boot that **hangs** instead of panicking leaves no record, so make it panic:
add `hung_task_panic=1 hung_task_timeout_secs=25` to the `boot` command line
with `tools/boot-cmdline.py`. That is what exposed `enablefilecrypto_failed` —
first-stage init blocked on the `/data` mount, the hung-task detector turned it
into a panic, and the recovery then printed the reason the previous boot had
recorded. The LineageOS recovery image has `kernel_size = 0`: it boots the
kernel and command line of the `boot` partition next to it, so a diagnostic
command line goes in `boot`, not in `recovery`.

