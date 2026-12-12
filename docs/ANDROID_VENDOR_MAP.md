# The vendor side: what to read from Android for each subsystem

The Android build on slot `b` is the reference for every value the iOS side
cannot get from the device tree. Nothing here is committed: pull with `adb pull`
into `out/` and read the paths below. The values are the ones measured on
2026-12-11 from LineageOS 24 with root adb on this phone, and each row says what
the value is good for.

## Camera: the sensor identity the DTB does not carry

`docs/ANDROID_CAPTURE.md` records that the DTB has the whole camera graph but no
sensor part number. It is in the file names of the camera modules, one set per
logical camera and per supplier:

| camera | sensor | actuator | EEPROM |
| --- | --- | --- | --- |
| wide | **OV64B40** | DW9800V | GT24P128E |
| ultra | **OV08D10** | - | P24C64F |
| front | **OV16A1Q** | - | GT24P64E |
| macro | **OV02B10** | - | GT24P64E |

Each appears twice, `..._sunny_..._i` and `..._ofilm_..._i` / `..._aac_..._ii`,
because the module supplier differs while the sensor part does not: an I2C probe
for the sensor id answers for either. `com.qti.sensormodule.*.bin` and
`com.qti.tuned.*.bin` are per-module calibration and tuning, not needed to
detect a part.

`/vendor/etc/camera` is 419 MB of AI models (`.dlc`) and calibration blobs; of
its text only `camxoverridesettings.txt` and `eisoverridesettings.txt` are
worth reading, and neither names a sensor.

## Sensors: bus, address and IRQ of every part

`/vendor/etc/sensors/config/*.json` carries one file per part with the bus, the
address and the DRI IRQ the SSC uses. This is the table a kernel driver needs
before any register is known:

| part | role | bus | address | IRQ |
| --- | --- | --- | --- | --- |
| LSM6DSO | accelerometer + gyroscope | SPI 3 | - | 99 |
| QMC6308 | magnetometer | I2C 2 | `0x2c` | 119 |
| STK3BCX | ambient light + proximity | I2C 2 | `0x48` | 122 |
| TSL2522 | ambient light (alternate part) | I2C 1 | `0x39` | 154 |
| SX933X | SAR | I2C 1 | `0x28` | 210 |

`sm8450_default_sensors.json` says which part answers each logical sensor (for
example `sensor_temperature` -> `lsm6dso`), and `sns_reg_config` is the registry
template. `/vendor/etc/sensors/hals.conf` loads `sensors.ssc.so` and
`sensors.touch.detect.so`: the ADSP owns these parts in Android, which is why
the AP side has no driver for them.

## Audio: which amplifier the vendor drives

`/vendor/etc/audio/sku_cape/` is the sku this board uses (waipio-mtp):
`mixer_paths_waipio_mtp.xml`, `resourcemanager_waipio_mtp.xml`,
`audio_policy_configuration.xml`, `audio_effects.xml`.

The `speaker` path enables `aw_dev_0_switch` and `aw_dev_1_switch`, the two
**AW88261**; the `WSA SpkrLeft/Right` blocks are only the ultrasound and
VI-feedback paths. That confirms the awinic pair our kernel drives
(`docs/MONDIAN_AUDIO.md`) is also the vendor's music path, and that the DSP
route should target it rather than the WSA macro.

## Haptics: the predefined effects are waveforms

`/vendor/etc/vibrator/effect_{0,2,3,4,5}.bin` hold the predefined effects as
short amplitude waveforms (243-681 bytes, values climbing like an envelope,
8-bit). Android plays them sample by sample; they are the Android equivalent of
the waveform iOS sends to the `Actuator` device (`docs/MONDIAN_POWER.md`).

## Wi-Fi: chip and configuration

The board is QCA6490 / WCN6750. `/vendor/etc/wifi/qca6490/WCNSS_qcom_cfg.ini` is
the live configuration (the `qca6750` directory is the other variant), with
`wpa_supplicant.conf` and its two overlays. The ini fixes the 1x1 tx/rx chain
masks (`gSetTxChainmask1x1`, `gSetRxChainmask1x1`) and the 2.4/5 GHz roaming
parameters; the chip's firmware is not in `/vendor/etc`.

**The firmware is on the phone, in `firmware_mnt` (measured 2026-12-12).**
`/vendor/firmware_mnt/image/qca6490/` holds 222 files: `amss20.bin` (5,296,128 B,
the image Android's `cnss_pci` actually loads — dmesg `Direct firmware load for
qca6490/amss20.bin`), `amss.bin` (5,470,128 B, the hw2.0 variant), `m3.bin`,
`bdwlan.e01…`, `bd_*.elf`, `regdb.bin` and `regdb_xiaomi.bin`. `adb pull` reads
them; keep them in `out/`, never in git.

**A working XNU stack exists on the sibling POCO F5 (marble) and is imported.**
`jebbranch/ios-port-marble` embeds the whole ath11k/MHI backend in the kernel —
270 files, 779 kB, `vendor/foxlinne-wifi/Ath12kWifi` — with the board glue
(`MarbleWifi*.cpp`, `sweet_wifi_*.c`) and five integration patches (`0299`-`0303`),
now under `research/donors/wifi/marble/` (`tools/import-marble-ath12kwifi.py`
re-fetches the subtree). Their PBL fetches because the **MHI host driver** does
the BHI transfer, not a hand-rolled sequence: the runtime only observes it
(`bhi-transfer`, `bhi-state`). Their build compiles the bundle to a relocatable
arm64 Mach-O object and links it into XNU with `SWEET_WIFI_EMBEDDED=1` in
`makedefs/MakeInc.def`. That, not another W6 register experiment, is the route
to `en0` here.

## Thermal: not readable

`thermal-*.conf` are encrypted binaries (random first bytes) and
`thermal-engine.conf` is an empty placeholder, so the vendor throttling table
cannot be read from here. Measure it, or use the DTB `thermal-zones`.
