# Reference ports and credits

The mondrian half of this repository is a fork of
[dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet). The projects
below are the main donors; the table says what each answers, what the evidence
is, and what may be reused. The per-subsystem docs credit the smaller
references they use. A README claim is not a device proof: the evidence column
separates a device-verified result from code that was only read.

| Project | What it gives | Evidence | Licence |
| --- | --- | --- | --- |
| [dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet) | the base XNU/shim/root tooling and the sweet patch series | works on sweet; this fork's base | MIT |
| [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | the GLES/GPU path, the Mesa patches, the userland dylibs, the virtual audio HAL plug-in, and the AW88261 speaker (`drivers/board/speaker.c`) plus WCD938x SoundWire codec (`mic.c`) register code | its phones; the reference behind `docs/MONDIAN_GPU.md`; redwood marks audio working through the ADSP, but that graph is SC7280/APR and does not transfer to SM8475/AudioReach | APSL 2.0 kernel, MIT userland (per its README) |
| [MakrSas/ios-topaz](https://github.com/MakrSas/ios-topaz) | `SweetSurface`, the `IOMobileFramebuffer`/`AppleCLCD` presenter and the EAGL/OSMesa path | read; `docs/MONDIAN_GPU.md` | no root licence declared; read, do not copy |
| [akshaynexus/OneiOS](https://github.com/akshaynexus/OneiOS) | the VideoToolbox paravirtualization service, the HEVC tile session and the Rust runtime tools | its README marks the iOS 27 tile session host-tested, not booted | MIT since 2026-11-29 (`LICENSE` added), so its code may be reused with attribution; its recent work (kgsl-SVM page-fault containment, 4 KiB-page exec hashing) does not transfer - this port runs 16 KiB pages - and nothing there addresses the open blockers |
| [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10) | QCA6490 Wi-Fi, PM8350B hBoost/PBS haptics and Adreno 730 Metal2Vulkan | the repo's plans report built stages; its Wi-Fi audit says the host side has not run on the chip; the haptics PBS sequence raised `hbst-vreg` on mondrian (`0413`), motion pending; its audio path never played and never started the WCD938x | MIT |; development paused 2026-10-28 (its author moved to another device) and its last active work was GPU/RAM, not the ADSP
| [UniXNU/Adreno740](https://github.com/UniXNU/Adreno740), [UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal) | the a7xx GPU driver and the Metal-to-Vulkan frontend | device-verified on the Pad 6S Pro | MIT |
| [qiumochen/UniXNU-zizhan](https://github.com/qiumochen/UniXNU-zizhan) | `PongWifi`: QCA6490 PCIe/MHI/ath11k and Apple80211 on the same SM8475, and - read 2026-12-01 - a **single-command RPMh vote** (`PongRpmh.cpp`: `TCS[+0x30]=0x10108`, address, value, trigger, wait) plus an AudioReach service path with device logs (`docs/progress/2026-11-18-audio-service-device.md`) on this same SoC | network device-verified: WPA2 join, DHCP/HTTPS and roaming; its PCIe cold-link sequence also reached Gen2 x1 and endpoint `17cb:1103` on mondrian (`0415`) | BSD-2-Clause-Patent; `PongAth11k.c` derives from Linux ath11k (GPL-2.0), check before mixing |
| [Chengdong-Yu/pong-wifi](https://github.com/Chengdong-Yu/pong-wifi) | the QCA6490 transport `UniXNU-zizhan` vendors, standalone: the SMMU takeover in `PongWifiPlatform.cpp` and the host `tests/mhi_host_test.c` | read; Pong (Nothing Phone 2) is the same SM8475 and QCA6490, and this is the upstream of the zizhan result above | BSD-2-Clause-Patent |
| [Denis0x00/UniXNU-j716f](https://github.com/Denis0x00/UniXNU-j716f) | a QCA6390 (same ath11k/MHI/BHI family) taken to `en0`, `wifid` and a host `wpa_supplicant` | listed device-verified on the tracker (`unixnu.com/devices/j716f`, iPadOS 17.7.11); code not read here | not checked |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa) (`freedreno`, `turnip`) | the GLES driver on the Adreno and the Vulkan driver behind Metal2Vulkan | `FD725` GLES and `Turnip Adreno (TM) 725` measured on the phone | MIT |
| [DenialOfGravity/ios-redfin](https://github.com/DenialOfGravity/ios-redfin) | native `HakiosMetal`, the Venus video encoder/decoder, MPSS/IPA/QRTR, camera and sensor services | device-verified on the Pixel 5 | MIT |
| [Emilelu/UniXNU-mondrian](https://github.com/Emilelu/UniXNU-mondrian) | a sibling port for the same phone: boot args, IOSurface pitch, PMIC-GLINK battery; its `docs/plans/BT-AUDIO-PORT-PLAN.md` is a live-DT audit of this phone's audio hardware (AW882xx at 0x34/0x35, `qcom,msm-mi2s-tx-lines=<3>`, `tdm-max-slots=8`, SID 0x1801) and states that no PAS1 image authenticated, and four sibling forks (`mzyxsl`, `wohusaixing`, `XTOM0706`, `ZxbMsl160918`) carry independent PAS1 groundwork | read 2026-11-20; facts only, no code imported | BSD-2-Clause-Patent |
| [FoXLinne/UniXNU_marble](https://github.com/FoXLinne/UniXNU_marble) | an in-XNU (EL1 IOKit) PAS1 that authenticates **without an SHM bridge and without the pre-PAS shutdown** on a Gunyah board, plus a speaker path that played system audio, the GLINK-before-auth ordering and the rail vote (`lcx`/`lmx`/**`xo`**) with the handover zero vote | `package/MarbleAdsp.cpp`, `package/MarbleAudio.cpp`, `records/audio-2026-11-11/README.md`, `docs/STATUS.md`; code read 2026-12-01 | BSD-2-Clause-Patent (SPDX in both files) |
| [MiCode/kernel_devicetree](https://github.com/MiCode/kernel_devicetree) (`mondrian-s-oss`) | the phone's own vendor device tree: `qcom/mondrian-sm8475.dtsi` carries the pair's only board property (`spksw-gpio = <&tlmm 52 0>`) and every TDM/UFS/PMIC constant this port cites | read 2026-12-01; the source of the DT facts | vendor tree, treat as reference |
| [UniXNU/QcomDwc3](https://github.com/UniXNU/QcomDwc3) | Apple's own USB stacks on dwc3 (`AppleUSBXDCI`/`XHCI`), UCSI role switch over the charger's GLINK channel, and the stream-0x40 identity-map contract | code read 2026-12-01; `docs/MONDIAN_PORT.md` "Donor deltas" | BSD-2-Clause-Patent, except the PHY headers (GPL-2.0-only) |
| [UniXNU/RamBlock](https://github.com/UniXNU/RamBlock), [UniXNU/XnuPrelink](https://github.com/UniXNU/XnuPrelink), [UniXNU/ArmSmmu4K](https://github.com/UniXNU/ArmSmmu4K) | a RAM block device that reports a solid-state medium, an MH_FILESET prelink path for an 18/26 kernel, and the library form of the apps-SMMU driver | code read 2026-12-01 | BSD-2-Clause-Patent |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) | the ADSP/PAS sequence of the same hypervisor generation: the SMP2P item and doorbell, the QMP `load_state`, the RPMh `lcx`/`lmx` levels, `init_image`/`mem_setup`, the segment copies and `auth_and_reset` in `package/AdspProbe.cpp`, with no SHM bridge | code read 2026-12-01; the DSP comes up on sheng (its GLINK serves PMIC-GLINK and GPR), and whether its speaker plays is not stated in its README; `docs/ADSP_BRINGUP.md` | BSD-2-Clause-Patent |
| [mariqnetr/hakios-shennong](https://github.com/mariqnetr/hakios-shennong) | the SHM-bridge implementation (`SCM_SVC_MP` `0x1c`/`0x1e`/`0x1d`, the one-VM bit, vmid 3 for HLOS) and the `adsp_dtb`-before-`adsp` order on SM8650: `port/xnu/files/bsd/dev/redwood_adsp.c`, `scripts/get-adsp.sh` | read 2026-12-01; the file carries its own bring-up notes | MIT for `src/`, `scripts/`, `tools/`, `docs/`; `port/` extends APSL-2.0 code (`NOTICE.md`) |
| [cotunjr/hakios-xnu-kernel](https://github.com/cotunjr/hakios-xnu-kernel) (`mayfly-port`) | the `minisandbox` container path, the `miniamfi` policy and entitlement grants | `0354` and `0108` in this series | APSL 2.0 kernel, MIT userland |
| [rui12366B/UniXNU-gts7xlwifi](https://github.com/rui12366B/UniXNU-gts7xlwifi) | GPU-fault recovery on the Adreno 650 | device-verified on the Tab S7+ | BSD-2-Clause-Patent |

| [akshaynexus/slop](https://github.com/akshaynexus/slop) (also [MellysInformejtik/slop](https://github.com/MellysInformejtik/slop)) | 128 xnu-8796 patches, shim, `mkadt` and root tools for SM8450; the substrate under `iOSPlus10` | device-verified on negroni with iOS 16 | MIT/APSL per file |
| [UniXNU/QcaBluetooth](https://github.com/UniXNU/QcaBluetooth) | Qualcomm BT controller over GENI UART, H4/IBS, UART.SK pipe, `BlueTool` and `Type0` | pairing, reconnect, A2DP and AirPods device-verified on sheng | GPL-2.0 kernel parts, APSL/BSD userland; check each SPDX |
| [aTechGeekDev/ios-apollo](https://github.com/aTechGeekDev/ios-apollo) | ath11k Wi-Fi, A2DP at 921600 baud, CS35L41 audio, AW8697 haptics, brightness, runaway-daemon CPU limit | iOS 16.7.16 on apollo | check its README/NOTICE |
| [nishant713/ios-pipa](https://github.com/nishant713/ios-pipa) | a complete SM8250-AC (Xiaomi Pad 6) port on iOS 26 with audio listed working: `userland/audio/audio_plugin.c` (the HakiosAudio HAL plug-in, four devices plus a volume control and a codec data source), `tools/root-files/audio-on.txt` (restores Apple's `VirtualAudio.plugin` and installs the plug-in beside it) and `xnu/patches/0138`/`0139` (the ADSP and AW882xx/CS35L41 drivers inherited from ios-apollo) | README marks audio playback operational; code read 2026-12-02. Its routing needs `VirtualAudio` live, which crashes our `mediaserverd` for the NULL bundle-id reason in `docs/REFERENCE_FINDINGS.md`; the plug-in is the same family as ours, so only the recipe and the ADSP ordering transfer | MIT (`LICENSE`), APSL 2.0 for the kernel patches |
| [andyleenz/pixel3-ios](https://github.com/andyleenz/pixel3-ios) | Safari over Wi-Fi, stock wallpaper, App Library and Control Center blurs, GPU UI, zero-copy flips and hitch measurements | device-verified on Pixel 3 | MIT/APSL per file |
| [joranv1/ios-sailfish](https://github.com/joranv1/ios-sailfish) | App Library, layered stock wallpaper, HEIC→PNG at root build, EAGL over Mesa | device-verified on Pixel 1 | check its README/NOTICE |
| [coreycusick/ios-guacamole](https://github.com/coreycusick/ios-guacamole) | mobile camera via `/dev/hakios-camera` + `ISP.mediacapture`, 24 MHz timebase audio fix, haptics, A2DP | device-verified on guacamole; archived | check its README/NOTICE |
| [lty2ytl31/linux-mondrian](https://github.com/lty2ytl31/linux-mondrian) | Linux on this same SM8475 phone: speakers, earpiece, microphones, haptics, BT A2DP, s2idle, sensors and GNSS work, so its device facts guide the remaining audio, haptics, Bluetooth and power work | read; facts only, no code imported | GPL; use as reference only |
| [ry-diffusion/Crimson](https://github.com/ry-diffusion/Crimson) | maintained AIR→NIR→ir3 Metal frontend over Turnip, successor of `Chlorophyll` | code and host evidence in its `chlorophyll` branch | MIT |

## Picking a donor

The [iOSOnAnd tracker API](https://hackios.appaiproxy.com/api/devices) is the
cheapest first step: 302 rows, 216 of them Qualcomm, each with `soc`,
`best_result`, `notes` and a source. Read a row as a claim with a provenance,
never as evidence: a README's status line and a device log are different
things, and this file's Evidence column exists because of that difference.

What the rows say about audio, read 2026-12-01: **no SM8475 row reports it**
(ten rows, one of them this port). The reports that do exist come from older
silicon - `redmi-note-10-pro` (SM7150, the sweet this port forks) names audio
and `mi-10t` (SM8250) the speaker and BT audio - plus one SM8450 row
(`oneplus-10-pro`, whose own audio plan says it never played), one SM8650 row
that runs as a DroidVM guest (`oneplus-pad-pro`, so its sound is no evidence
about a bare-metal DSP) and one that says "partial" (`xiaomi-14-pro`). On
SM8550 nothing on the tracker claims audio; the evidence there is
`UniXNU/UniXNU-sheng`'s source, where the DSP comes up and GLINK serves
PMIC-GLINK and GPR.

That leaves a generation split worth one experiment, not a conclusion: the
bare-metal audio reports are all on pre-Gunyah silicon, and no device of this
phone's generation or the two around it (SM8450, SM8475, SM8550) reports audio
from the DSP. TODO: confirm `/hypervisor` on a sweet tree before treating the
hypervisor as the reason. `docs/SECURE_WORLD.md` describes this phone's.

The source evidence, read 2026-12-01, breaks that split and is the reason not
to treat `0x300047` as inevitable: `FoXLinne/UniXNU_marble` (SM7475, and a
Gunyah board - it carries `package/MarblePkg/GunyahWatchdog.h`) authenticates
PAS1 **with no SHM bridge and no pre-PAS shutdown** and its own record shows
system audio played through the DSP, and `qiumochen/UniXNU-zizhan` authenticates
PAS1 from an IOKit worker on **this same SM8475**. The differences worth a boot
each are listed in `docs/ADSP_BRINGUP.md`; the generation is not the gate.

The files worth reading for that question, with the licence each carries:

| project | licence | files |
| --- | --- | --- |
| [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10) | MIT | `patches/xnu/0240-negroni-adsp-boot.patch` (the PAS sequence and the carve-out layout), `0242-negroni-adsp-glink.patch` (the GLINK half), `scripts/audio/mkadsparea.py` (how the carve-out is laid out) |
| [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) | BSD-2-Clause-Patent | `package/AdspProbe.cpp` (the whole sequence from SMP2P to ready), `package/QcomGlink.c`, `package/QcomSmem.c`, `package/ShengAudioReach.c`, `package/tests/qcom_adsp_host.c` |
| [mariqnetr/hakios-shennong](https://github.com/mariqnetr/hakios-shennong) | MIT for `src/`, `scripts/`, `tools/`, `docs/`; `port/` extends APSL-2.0 code | `port/xnu/files/bsd/dev/redwood_adsp.c` (the SHM bridge in C, and the `adsp_dtb` order), `scripts/get-adsp.sh` (pulling the firmware out of an OTA) |

## What to take for the open areas

- **Wi-Fi.** Start with `qiumochen/UniXNU-zizhan`: `drivers/PongWifi/`
  (`PongWifiPlatform.cpp` for PCIe0/PHY/rails/MSI, `ath11k/PongAth11k.c` for
  the real ath11k PCI/MHI/QMI and `PongWifiNet.cpp` for the ifnet/Apple80211
  side), `configs/zizhan-wifi-sm8475.json` for the board facts, and
  `docs/progress/2026-11-03-wifi-bringup.md` plus `2026-11-05-wifi-lifecycle.md`
  for the device evidence. The SoC and the QCA6490 are the same as ours; the
  board constants still come from our live DT.
- **The donor's Wi-Fi ladder is the same wall.** g272 stopped on
  `ArmSmmu4KStateMismatch` with `SCTLR=0` until the context used the shared ASID
  (`0x1c01` in TTBR0), a low-32-bit TBI policy and a lease against UFS, and
  wrote TCR2/TCR before TTBR0 (`SCTLR=0x27`, `TCR2=0x38071` once working); g274
  then reached QCN6855 hw2.1 and QMI, g275 scanned. Its WMI stall was a
  `wait_event_timeout` whose condition sent twice. Two limits: its RX is
  polled rather than a real GIC MSI, and native Settings joins took two more
  days of `wifid` work.
- **BHI is not hand-written there.** The donor compiles Linux v7.0.14
  `drivers/bus/mhi/host/boot.c`, so that file is the authority for the split we
  implement: the first `min(sbl_size, file)` bytes over BHI, the remaining
  segments over BHIe, `BHI_STATUS` cleared before the doorbell, a random
  non-zero 30-bit session id, success at the top two bits `0x2`, and a 50 s
  timeout.
- **Haptics.** `akshaynexus/iOSPlus10`: `patches/xnu/0300-negroni-haptic-direct-play.patch`,
  `0302` and `0303`, `bsd/dev/negroni_haptic.c` and `docs/haptics-plan.md`. It
  is the same PM8350B block and it supplies the PBS/SDAM hBoost vote that our
  `docs/MONDIAN_POWER.md` names as missing.
- **Audio.** Start the ADSP/graph path from `qiumochen/UniXNU-zizhan`:
  `drivers/PongPower/PongAudio.cpp`, `ShengAudioReach.c`, `QcomGlink.c`,
  `QcomSmp2p.c` and the live DT's `remoteproc-adsp`. Its ADSP/PRM/AudioReach
  ladder is device-verified on the same SM8475, though its README still calls
  the speaker path silent data awaiting listening. Measured on mondrian
  2026-11-27: PAS1 `init_image`, `mem_setup` and `auth_and_reset` returned 0 and
  the ADSP reported READY | HANDOVER without the donor's QMP load-state or
  `lcx`/`lmx` votes. The 2026-12-03 boot with the phone's own `adsp.mbn` on the
  default path authenticates again (`rc=0`, GLINK and APM up); the refusals in
  between were measured with `adspbare=1 adspnoipcc=1`, which are now suspect.
  The PAS half is in `docs/ADSP_BRINGUP.md`. GLINK then comes up on `adsp_apps`
  and the APM answers the SPF probe with status 1. `akshaynexus/iOSPlus10` is
  not a WCD938x donor: its own `docs/audio-plan.md` calls the codec "nothing,
  weeks", its amp is a TFA9874 and its audio never played. For the AW88261,
  take the protocol facts from mainline `aw88261.c` (GPL, facts only) and the
  stock vendor `aw882xx` driver; the ACF profile is mandatory and the live DT
  has no `firmware-name`. **Read 2026-12-04:** every AudioReach donor that plays
  frames the speaker endpoint as four 32-bit TDM slots (marble, zizhan) or two
  32-bit MI2S slots (asteroids, because its TFA9873 takes two), keeps the
  amplifier's stock interface registers, starts the amps only after
  `GRAPH_START`, and does not need the PRM clock vote on this board. That is
  `0561`-`0563`; the two-slot `PARAM_I2S_INTF` frame is refused with status=3.
  The HAL side has a working reference:
  `oosexgang/hakios-xnu-kernel`'s `userland/src/audio_plugin.c` is a virtual
  `AudioServerPlugIn` (MIT) that presents Speaker, Actuator and Codec, and
  `open-mapple/mapple_userland/audio` installs it beside `VirtualAudio.plugin`
  and uses it in its realme 8i release (iOS 16.7.16). Our kernel still needs the
  `/dev` sink that drives the WCD938x and the AW882xx. The AW88261 identity
  probe now reads `0x2113` from both speaker amps on mondrian (`0416`).
- **The DSP's own bring-up (PAS).** Read `docs/ADSP_BRINGUP.md` first: the PIL
  proxy, the bridge ABI and the measured refusals. Compare the sheng sequence
  in the table above against ours step by step - it is the closest thing to a
  working reference on a Gunyah SoC. The shennong driver is the opposite
  lesson: on SM8650 the TZ reads nothing it was not handed as a bridge, so copy
  its argument encoding and check the licence of `port/` first, and drop its
  `adsp_dtb` step, which this phone does not have (`qcom_q6v5_pas.ko`, the modem
  FAT and the live node all agree).
- **Video and HEVC.** `DenialOfGravity/ios-redfin`: `phone/video/venus_core.c`
  is the whole sequence to copy before writing power or HFI code (PAS 9,
  `init_image`/`mem_setup`/`auth_and_reset`, SMMU, HFI), and it records the two
  traps that cost mondrian builds: a GDSC in `HW_CONTROL` ignores
  `SW_COLLAPSE` until the domain is taken back to SW mode, and a CBCR reading
  `0x0` has `CLK_OFF` clear, so it is running, not dead. `vtvenc.c` registers
  the VideoToolbox hardware encoder and `venusd.c` plus `venus_*` drive the
  block. Our `tools/mondrian-venusd.c` speaks the `research/donors/video/venus_proto.h`
  socket protocol (MIT) over the kernel `0420` decode service, and
  `tools/build-mondrian-vtvenus.sh` compiles the donor `vtvenus.c` + `venus_hevc.c`
  (MIT) plug-in against the iOS SDK; the kernel owns the MMIO/PAS/HFI path.
  This is the native path; `akshaynexus/OneiOS`
  (`kernel/patches/oneios-hosted/codec` and `runtime/bridges/encoder`) is the
  hosted MediaCodec alternative and the reference for iOS 27's tile session.
- **Metal.** `akshaynexus/iOSPlus10` has the Adreno 730 Metal2Vulkan path
  (`userland/metal/`, `patches/xnu/0298-negroni-gpu-kgsl-parity.patch`), the
  same GPU as ours, and steelbrain's `metal2vulkan` runtime is the userland
  half (`docs/MONDIAN_GPU.md`). `DenialOfGravity/ios-redfin`'s `phone/hmetal/`
  is a complete native Metal driver for a6xx, not a drop-in for the a730; its
  `hmetal/upstream/` is MIT (LICENSE + NOTICE). `oosexgang/hakios-xnu-kernel`
  at `2631f5d`, `userland/src/HakiosMetalCA.m` (MIT) is the Metal plug-in that
  serves CoreAnimation: a `_MTLDevice` subclass with `<MTLDeviceSPI>`, the CA
  pipeline selection and the four methods `MTLAddDevice` requires. It is kept
  at `research/donors/metal/hakios_HakiosMetalCA.m` to read; the CA shader
  selection in it comes from vcvkk/darwin-redwood, whose licence stays **to
  verify**, so do not copy that part until its origin is confirmed.
  `open-mapple/mapple_gpu_mali` (viva-gpu, GPL-3.0 with attribution) is a
  native Metal front-end on Mesa for Mali; its Adreno overlay is host-tested
  only and expects the `sweetgpuabi` client, so read the AIR/NIR path, do not
  drop it in.
- **Cellular, camera, brightness and sensors.** `DenialOfGravity/ios-redfin`
  has the native MPSS/IPA/QRTR path (`xnu/patches/1295-1297`, `1067`, `1072`,
  `1076`, `1124`, `phone/wifi/ipa*`), the camera services and the TCS3701
  auto-brightness/True Tone work (`1298`). The modem and the camera sensors
  are different hardware; the auto-brightness path only applies if our ALS is
  the same chip. Our sensors are behind SSC/ADSP, so treat these as
  architecture references, not drop-in drivers.

- **Bluetooth.** Start from `UniXNU/QcaBluetooth`: `src/qbt_core.c`,
  `qbt_geni.c`, `qbt_transport.c` and `userland/BlueTool.c`/`Type0.c`, plus the
  `bt_quirks` table in HackiOS `Documentation/bluetooth.md`. `ios-apollo`
  shows 921600 baud when A2DP is needed. Do not keep extending the
  environment-only shim.
- **Audio and haptics together.** `DenialOfGravity/ios-redfin`'s
  `phone/RedwoodAudio.driver` serves speaker, microphone, Actuator and camera
  from one AudioServerPlugIn; `open-mapple/mapple_userland/audio` shows the
  install beside `VirtualAudio.plugin`. `ios-guacamole` fixes cut-outs by
  presenting a 24 MHz timebase on a 19.2 MHz timer.
- **WebKit, text, App Library and wallpaper.** `ios-spes`, `pixel3-ios`,
  `ios-flame` and `ios-sailfish` get Safari, text and blur with an EAGL/Mesa or
  Metal device and an allow-list containing `backboardd`; `ios-sailfish`
  converts HEIC wallpaper layers to PNG at root build and `UniXNU-alioth`
  proves `WALLPAPER stage=5`. Our Gestalt interposers are a closed path.
- **Performance.** `ios-apollo`'s 10 % cap on runaway daemons and
  `pixel3-ios`'s shader cache plus row-aligned images are the concrete fixes
  for slow multitasking; `ios-guacamole` shows `locationd` and `wland` polling
  as two avoidable full-core loops.

## Booting a second OS or a recovery

No donor chainloads a second kernel with a composed initrd, so the recovery
from the shim (`docs/MONDIAN_PORT.md`) has no reference implementation to
follow. What does exist:

- **`UniXNU/scripts/unixnu/vendor_boot.py`** (BSD-2-Clause-Patent) models
  `vendor_boot` v4 the way the bootloader does: it keeps the header, the dtb,
  the ramdisk table (including `VENDOR_RAMDISK_TYPE_RECOVERY`), the bootconfig
  and vbmeta, and replaces only the vendor ramdisk. It is the model to follow
  when a ramdisk has to change without losing the bootconfig trailer.
- **`UniXNURamDiskDxe.c`** (BSD-2) publishes ABL's `/chosen` initrd as a block
  device - the same range our loader already copies, with the parsing and
  verification ours lacks.
- **HakiOS** (`hakios-uefi/u-boot/files/board/hakios.env`) and **munch**
  (`GPLDrivers/Drivers/BootSlotDxe/BootSlotDxe.c`) show the working menu in
  practice: entries are "boot this OS", "boot the other slot" and "reset", and
  the other OS is booted by ABL, never chainloaded. Renegade's LinuxLoader for
  the Odin 2 also lists `recovery` as a target, but it replaces ABL, so the
  boot image's own ramdisk is already loaded.
- **slop** (`unixnu-negroni/package/linux-ref/kexec-ref.cpp`, MIT) kexecs a
  Linux Image from a running Linux session; it does not apply to a bare-metal
  shim.

## Licence rules

- MIT and BSD code can be reused with its notice and attribution.
- APSL 2.0 code stays under APSL 2.0 when it is copied into XNU; keep the file
  headers.
- GPL code (Linux ath11k, `hci_qca` and most vendor drivers) is a reference,
  not code to paste into this tree. Check the file's own SPDX header rather
  than the repository name.
- No Apple IPSW, firmware or device dump is committed. Cite the source, not a
  copy.
