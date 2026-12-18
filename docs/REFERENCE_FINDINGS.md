# Reference-port findings (2026-11-27)

What other iOS-on-Qualcomm ports have published about the subsystems we still need.
Use this as the first stop before re-deriving a trap; each entry names the repo
and the concrete mechanism, not just a status.

## Audio routing — `Lakr233/vphone-cli`, `Research/Guest/virtio_sound.html`

A HAL device is only routed by VirtualAudio when its UID is one VirtualAudio's
device factory knows. `Speaker` is `Unhandled UID`; **`PuffinOutput`** publishes
the `pspk` speaker port and becomes `master` of the default VAD (`vdef`), which
is what makes CoreAudio bind our stream. The same page documents the remaining
gates: a `ProductIDOverride` in `com.apple.audio.virtualaudio` (not present in
our iOS 16.7 build), the speaker-protection throws, a mute-set throw, and the
I/O-block lifecycle (AudioServerDriver clears blocks at every stop, so they must
be reinstalled before each start).

`Research/Guest/virtualaudio_speaker_route_throws.html` patches six throw sites
plus the mute-set throw in VirtualAudio so a non-codec speaker cannot abort
`mediaserverd`. The patches are found by string anchors and code shape, not by
offset, so they could be re-derived for iOS 16.7. Our crash is the same class of
failure: a device manager without a bundle id reaches `objc_msgSend` with NULL
in `HALS_System::DeviceManagerCreated` (REA/Rizin confirmed).

Applied here: our HAL now publishes `PuffinOutput`. `VirtualAudio` still
crashes on this port, so routing without it is unresolved.

Tried 2026-11-27: REA/Rizin located the six fatal sites in our iOS 16.7
`VirtualAudio` (2x `bl std::terminate` after a fault log at 0xdac0c/0x18ac64;
4x `__cxa_throw` for `Precondition failure.`, `Unexpected HAL speaker
protection` and `No default VAD present` at 0x18a21c/0x18a370/0x18ad70/
0x18ae40). A reproducible patcher (`out/patch-virtualaudio.py`) branches each
to its function epilogue; the patched bytes were verified on the device. The
crash did **not** change: it stays at `CoreFoundation+0x7ab64` in
`HALS_System::DeviceManagerCreated` (a NULL C-string reaching
`stringWithUTF8String:`), which is a different path from vphone's walker
throws. Do not re-run the VirtualAudio patch as the fix for our crash; the
next front is the NULL bundle-id in CoreAudio's device manager. Also note the
bundle must be re-sealed after patching (`sealGuestBundle`) when AMFI is not
permissive, and copying 6.6 MB with `wfile` damages the HFS volume.

## Haptics — `jebbranch/ios-port-marble`, `docs/haptics-abi-2026-10-30.md`

Kernel Callan/PM8350B haptics work, but UI haptics never reach the kernel:
`AppleHapticsSupport::newUserClient` is never called. The decision is made in
userland: `ButtonResolver.framework` builds `GlobalForceFeel`/`GlobalConfig`,
and `BKSButtonHapticsController` loads haptics as **audio assets**
(`/Library/Audio/Tunings/D22/**/*.wav`, 18 ButtonHaptics groups) through
`AppleSPUHapticsAudioDriver`, not through IOKit. `GlobalForceFeel=1` means the
userland side considers haptics enabled; the missing piece is the per-button
definition/asset lookup. Our `Actuator` audio device is the right kernel sink;
we need the ButtonResolver asset path, not more SPMI work.

`akshaynexus/OneiOS` hosted 0086: CoreHaptics plays through the Actuator with a
DSP chain; ringtone vibration is a separate system-sound path that still does
not vibrate.

## Metal — `UniXNU/AdrenoMetal`, `bangprovn/ios-fuxi` `docs-lanes/metal-m9b.md`

A working system compositor uses `AdrenoMetal` (metal2vulkan + Turnip) with a
`NativeAdrenoMetal` plugin published through `MTLAddDevice`; backboardd and
SpringBoard must be admitted by name. The frontend lives in
`NativeAdrenoMetalPlugin.mm` / `NativeBridgeMetalFrontend.mm`; precompiled
shader caches and process-local Vulkan caches matter for first-frame latency.
`ios-fuxi` explicitly does **not** enable system CA Metal yet; it keeps a
deny-by-default process allowlist. Our kernel already has the Adreno 740 path;
the missing piece is the CoreAnimation-facing frontend and compositor
admission, not the GPU driver.

`Jesvi-iOS` (credited by OneiOS-A56) is a Metal-on-Mesa-Gallium AIR frontend for
iOS 16.5 and is the closest iOS 16 reference.

**`oosexgang/hakios-xnu-kernel` (branch `common`), `graphics/arcturus` (MIT) —
updated 2026-12-10, the newest GPU lead.** *Arcturus Engine* is a userspace
Adreno A6xx/A7xx engine that skips Vulkan and OpenGL: Apple AIR/`.metallib` is
compiled in process (AIR → NIR → Mesa `ir3`) and emitted as PM4 indirect buffers
to the kernel transport, with an adaptive GMEM/sysmem pass scheduler, draw-state
dedup, UBWC compression, a 128 MiB BO/surface pool and a persistent
`.stage`/`.kernel` shader cache. `runtime/ArcturusEngineCA.m` is the
CoreAnimation plug-in: a `_MTLDevice` subclass that conforms to `MTLDeviceSPI`
at runtime and publishes through `MTLAddDevice`, written against iOS 16.5 /
Metal 306.6.4 measurements (the same CA shader selection and `default.metallib`
stand-ins our `0569`/`0571` path lacks). The Makefile targets **iOS 16.5
arm64** (`make ios`), which is this port's userland. It also carries
`tools/check-a6xx.py` (1,652 register constants against Mesa's XML) and a
fake-GPU PM4 interpreter for host tests. This is the donor to try for the 120 Hz
compositor ceiling before writing more Metal frontend: it addresses exactly the
pass count and shader stalls `docs/UI_PERFORMANCE.md` measures. The sparse clone
is `research/donors/hakios-xnu/graphics/arcturus` (ignored).

## Video / HEVC — `DenialOfGravity/ios-redfin`

`ios-redfin` now reports hardware video working: its `phone/video/venus_core.c`,
`sweet_venus.c`, `vtvenc.c` and `venusd.c` decode HEVC Main10 bit-exact against
Apple's software decoder at 74.6 fps on 1080p HDR10 (device log). Its Venus is
the older HFI gen1 protocol; the buffer rules on a sequence change (hold output,
flush, set format on the raw port, re-queue, `SESSION_CONTINUE`) are the
reference. For our gen2 `SETTINGS_CHANGE`, mainline iris sends `HFI_CMD_RESUME`
on both the bitstream and raw ports; `UniXNU-zizhan` `ZizhanVpuDecodePlan.h`
has the same decode sequence on SM8475, and its `ZizhanVpuService.cpp` records
the two SMMU SIDs the decoder needs: non-pixel `0x2180` and pixel `0x2187`,
both mask `0x0400`, routed to the same context bank. On mondrian the missing
pixel SID resets the SoC on the first `DRAIN`; with both SIDs mapped, `RESUME`
and `DRAIN` return a filled 128x128 NV12 frame (`docs/MONDIAN_VIDEO.md`).
Encoder support on our port remains unproven.

## Wi-Fi — `DenialOfGravity/ios-redfin`, `bangprovn/ios-fuxi`

`ios-redfin`: Wi-Fi is driven from userland (`wland`) with an `Apple80211`
bridge; `Settings -> Wi-Fi`, join and rejoin work. `ios-fuxi`: `fuxi_wlan.c`
brings up WCN7850 and the iOS side is `fuxi-wifi-ios` (Apple80211 ioctl/station
bridge, property-only WLAN discovery, network-stack stand-in, WPA2 arithmetic).
The reusable piece for us is the iOS-side bridge, not the chip-specific power
sequence: our `mondrianbt=1` already supplies a transport token to bluetoothd.

## The audio crash on mondrian — conclusive controls (2026-11-27)

Three controls with the same kernel, root and ADT:

| Setup | mediaserverd crashes | node opened |
| --- | --- | --- |
| VirtualAudio only, our HAL absent | **0** | 0 |
| our HAL only, VirtualAudio absent | 0 | 1 |
| VirtualAudio + our HAL (any UID, any BundleID/ResourceBundle value) | **20-32** | 5-8 |
| VirtualAudio + **HackiOS donor HAL** (no factory export) | 0 | 0 |
| VirtualAudio + HackiOS donor HAL with `MondrianAudio_Create` exported | **20** | 5 |

So the crash is not the UID, not BundleID/ResourceBundle, not the `open()` of
the cdev (deferring it to StartIO changed nothing), not the Bluetooth plugin,
not `/product/audio`: it is `HALS_System::DeviceManagerCreated` registering a
device manager for a HAL plug-in while VirtualAudio is live. REA/Rizin put the
fault at `CoreFoundation+0x7ab64` with `x0 = 0` (a CFString/NULL C-string from
the manager's `+0x30` bundle-id). vphone only sees this class of failure in
its own walker throws, which we patched (6 sites) without effect: their crash
is in `VirtualAudio`, ours is in the CoreAudio host.

Do not spend another boot on the same variants. Either patch the host
`CoreAudio` framework in the dyld shared cache (not editable from this WSL
host: no `hfsplus` kernel module, `7z u` fails, `hfsutils` cannot mount HFS+)
or accept VirtualAudio disabled and route from our plug-in without it. The
other ports' fallback is exactly that: "no route, all clients see Null_Device".

## The VirtualAudio crash is a NULL sort key (read 2026-12-10)

`HALS_System::DeviceManagerCreated` inserts each manager into a
`std::vector<HALS_DeviceManager*>` with `std::lower_bound`, comparing the
manager's `+0x30` `CFStringRef`; `StartServer` fills that key from
`HALB_CFPlugIn::GetBundleID()` (`CFBundleGetIdentifier`). A manager with no
bundle id is inserted with NULL, and the next manager's insert calls
`CFStringCompare` on NULL (`CoreFoundation+0x7ab64`). The two guards in the
block already expect NULL, which is why the defect is the insert, not the
lookup.

Two words in `dyld_shared_cache_arm64.13` replace the NULL with a constant
CFString: `0x1af7e8b38` `bl GetBundleID` -> `adrp x1` and `0x1af7e8b3c`
`mov x1,x0` -> `add x1,x1,#0xb20`, which lands on CoreAudio's own `__cfstring`
entry for `com.apple.audio.CoreAudio` at `0x1d8907b20`. `tools/dsc-patch.py`
applies them and a 2026-12-10 boot on the patched root read no
`CRASH mediaserverd`, with Settings rendering. The lower-risk layout fix still
applies to the HAL: install it as its own `.driver` with a valid `Info.plist`
so its bundle id is never NULL. Measured 2026-12-10: a root with VirtualAudio
live, the DSP graph up and the hook's aggregate holding `dOut`/`sOut` ran with
two crashes total and no `CRASH mediaserverd`; the aggregate's device list
named the VAD devices. The HAL bundle layout is the variable to check before
touching CoreAudio.

The same NULL key appears for the `HALS_MetaManager` that
`AudioHardwareCreateAggregateDevice` inserts
(`CreateAndInsert<HALS_MetaManager>`, `0x1af7e492c`): with VirtualAudio removed
from both HAL trees, a file-player aggregate still made `mediaserverd` crash
twice at `CoreFoundation+0x7ab64`, while the media played. A bundle-id patch for
the system-sound path has to cover that insert as well as `StartServer`'s.

## The in-process CoreAudio guard is not a fix (2026-11-28)

Patch 0512 injects `MondrianNullGuard.dylib` into mediaserverd when
`mondrianmsguard=1` and a dylib is present in `/private/var/vm`. The guard
uses `vm_protect` (kr=0) to patch the observed `ldr x8,[x0,#0x10]` at
CoreFoundation `__TEXT+0x7ab64` into `mov x8,#0`. Result: the original crash
site is avoided but mediaserverd crash-loops elsewhere (**93 corpses in one
boot**) because the same CF routine is used by many other paths. Do not ship
this guard; boot with `mondrianmsguard` absent. The NULL string needs a fix at
the caller in CoreAudio's DeviceManagerCreated, not a blanket instruction
replacement.

## Safari / WKWebView blank — `Lakr233/vphone-cli` issue #756 and `AdyaGMD/ios-spes/NOTES.md`

WebKit asks for `w30r`/`b3a8` (extended-colour, 10-bit) IOSurfaces. When the
kernel hands it plain BGRA, layout and JS work but nothing paints: only a
layer's backgroundColor shows. Forcing `MGGetBoolAnswer("HasExtendedColorDisplay")`
and `WebCore::screenSupportsExtendedColor()` to false makes WebKit use 8-bit
BGRA backing stores and pages render correctly, with nothing else changed. A
process hook (SystemHook/inserted dylib) in WebKit clients is enough. This is
the cheapest fix for our "Safari content is black; w30r surfaces stay zero"
(`docs/MONDIAN_PORT.md` §7), and it does not need GPU work. `ios-spes` reset
the MobileGestalt cache (`sweetmgreset=1`) for the same reason.

## The 8-bit colour hook on our port (2026-11-28)

The Gestalt interposer in `tools/mondrian-webkit-color.c` is injected by patch
0385 into `com.apple.WebKit.GPU` and by 0513 into
`com.apple.WebKit.WebContent` (before 0402's picture-bridge branch claims the
process). Measured: the kernel logs both injections and AMFI logs the dylib,
but WebKit still creates `0x77333072` (`w30r`) surfaces and the page remains
black. A further probe interposed `CVPixelBufferCreate` and
`CVPixelBufferCreateWithIOSurface` and logged format plus stack to file,
stderr and `syslog(LOG_ALERT)`. With `MobileSafari` and two `WebContent`
processes running (confirmed in the ring), **no interposer fired at all** —
not even the Gestalt ones — so `DYLD_INSERT_LIBRARIES` interposing is not
reaching these symbols in WebKit on this build. Neither `MGGetBoolAnswer` nor
`MGCopyAnswer` is ever called, so WebKit does not get the extended-colour
answer from MobileGestalt on this port. Do not repeat the Gestalt hook.

The wider reference directory (below) shows `AdyaGMD/ios-spes`,
`andyleenz/pixel3-ios` and `NWylynko/ios-flame` render Safari pages when
CoreAnimation has an EAGL/Mesa or Metal device. On this port the black page was
fixed on 2026-12-16 without either path: setting WebKit's experimental default
`WebKitExperimentalUseGPUProcessForDOMRenderingEnabled` to `false` in
MobileSafari's preferences makes the page render (see
`docs/MONDIAN_PORT.md`). Neither the Gestalt hook nor
`CAEnableDeepFramebuffer=NO` was needed.

## Camera — `DenialOfGravity/ios-redfin`, `EthanArbuckle/vcam-ios`

`ios-redfin` runs Camera.app with live preview and photos on IMX363/IMX355,
focus and flash from the kernel. `vcam-ios` establishes that `mediaserverd`
connects to the camera hardware and forwards frames to clients, and hooks
there to replace the image — the same interception point a port needs. Our
Photos path already works; Camera is the missing client.
The live device tree carries the whole generic camera graph (measured
2026-12-10): `qcom,cam-sensor0..3` (wide/front/ultra/macro) with their
`eeprom0..3`, CCI0 `0xac15000` for the first three and CCI1 `0xac16000` for the
macro, `csiphy-sd-index` 2/4/1/0, `cam_clk` from `cam_cc_titan_top_gdsc`
(`0xadf31dc`), per-sensor MCLK/reset GPIOs, the fixed LDOs
(`gpio-regulator@5/6/7`, `@2`, `@3`, `@4`), six `qcom,csiphy*` blocks,
`cam-cpas`, `cam-isp`, `cam-icp`/`cam-jpeg`, `camera_region` and the
`cam_sensor_mclk*` pin states. What the tree does **not** carry is the sensor
part number (`imx*`, `ov*`, `s5k*` are absent); it comes from the camera modules
under `/vendor/lib64/camera`: **OV64B40** wide, **OV08D10** ultra, **OV16A1Q**
front, **OV02B10** macro, with DW9800V actuators and GT24P128E/GT24P64E/P24C64F
EEPROMs (`docs/ANDROID_VENDOR_MAP.md` has the supplier variants and the bus
tables for every sensor).

The 2026-11-29 CCI scan powered only the GDSC and the CCI branch and got no ACK
on any address 0x08..0x77; the sensor rails and MCLK have to be powered from
those nodes before the scan means anything. `Camera.app` still returns 0 from
`LSApplicationWorkspace openApplicationWithBundleID:` until a capture graph
exists.

Bringing up a real
camera means discovering the sensor on the bus first; the BW-node injection
cannot help until a capture graph exists.

`coreycusick/ios-guacamole` gets a real preview and photos in Camera.app by
publishing `/dev/hakios-camera` from the kernel and handing raw frames to
`ISP.mediacapture`; `DenialOfGravity/ios-redfin` serves camera frames through
its `RedwoodAudio.driver`. Those are the implementation references once a
sensor is discovered; the tracker's BW-node map below is only the userland end.

`yiffysec/Wam-Bam-A-Free-Cam-VCam` (MIT, iOS 15-18) is the clearest map of
that point: `BWNodeOutput -emitSampleBuffer:`, `BWImageQueueSinkNode
-renderSampleBuffer:forInput:`, `BWRemoteQueueSinkNode`, `BWPhotoEncoderNode`
and `BWStillImageSampleBufferSinkNode` in mediaserverd (cameracaptured from
iOS 18); video sinks need `420v` and still sinks BGRA. It registers no new
AVCaptureDevice, so it still depends on a real capture graph existing — do
not assume it makes Camera.app work on a board with no camera device.

## Sensors and thermals — `DenialOfGravity/ios-redfin`, `ResistanceTo/MiniWatts`

`ios-redfin` runs `fastrpcd` (DSP FastRPC) and publishes accelerometer,
gyroscope, light, compass and pressure to iOS as HID services through `sensd`.
`MiniWatts` documents the private iOS APIs for the PMU and all 30 temperature
sensors (Apache-2.0). Our thermal/HID path should follow the same shape:
kernel publishes HID events, iOS sees IOHIDEventService; no Apple driver needed.

## Battery and charging — `ios-redfin`

`ios-redfin` reports real percentage from the fuel gauge (seeded, then
coulomb-counted) and still lists charging-while-iOS-runs as broken; charging
in the bootloader is the workaround. Ours already publishes the level via
`IOPMPowerSource`; the AP cannot control the SMB5, so do not expect charging
to work without a similar workaround.

## General

`jebbranch/ios-port-marble` (`docs/smmu-dead-ends.md`, `docs/gpu-probe.md`) and
`bangprovn/ios-fuxi` keep their negative results explicitly; read those before
re-testing a discarded approach. Both are iOS 16 generation and close to our
hardware.

## The wider reference directory (2026-11-28)

The six base projects are not the full picture: `GET /api/forks` on the tracker
lists **600 repos** with per-area evidence. Filtering them by subsystem found a
device-verified reference for every open area, often on iOS 16.7.16 and a
nearby Snapdragon:

- `DenialOfGravity/ios-redfin` runs iOS 16.7.16 with `RedwoodAudio.driver`
  serving speaker, microphone, haptics **and camera**, plus `wland`, `btd`,
  `fastrpcd`/`sensd`, Venus video, native Metal, auto-brightness, Night Shift
  and True Tone.
- `akshaynexus/iOSPlus10` with `akshaynexus/slop` (also
  `MellysInformejtik/slop`) carries 128 xnu-8796 patches for SM8450 and
  Metal2Vulkan, Wi-Fi, Bluetooth, audio, haptics, brightness and battery.
- `aTechGeekDev/ios-apollo` proves ath11k Wi-Fi, Bluetooth A2DP at 921600
  baud, AW8697 vibration, CS35L41 audio, brightness and a runaway-daemon
  limit of 10 % of a core on iOS 16.7.16.
- `andyleenz/pixel3-ios`, `joranv1/ios-sailfish` and `AdyaGMD/ios-spes` show
  Safari, text, App Library blur and stock wallpaper are GPU/EAGL/Metal
  results, not MobileGestalt results. `ios-sailfish` converts HEIC wallpaper
  layers to PNG at root-build time (`tools/wallpaper-heic2png.sh`).
- `UniXNU/QcaBluetooth` is the working Qualcomm Bluetooth driver with
  `BlueTool` and `Type0`; `coreycusick/ios-guacamole` publishes camera frames
  from `/dev/hakios-camera` to `ISP.mediacapture` and fixes audio cut-outs
  with a 24 MHz timebase on a 19.2 MHz timer.
- `FFT-infra/UniXNU-alioth` reaches `WALLPAPER stage=5` with a staged Metal
  device; `ry-diffusion/Crimson` is the maintained AIR→NIR→ir3 Metal frontend.
- `qiumochen/UniXNU-zizhan` and `Chengdong-Yu/pong-wifi` remain the same-SoC
  Wi-Fi authority already recorded in `REFERENCE_PORTS.md`.

Consequence: stop re-testing CoreAudio discovery, Gestalt interposers and the
BHI doorbell. Port the implementations above; files and licences are in
`REFERENCE_PORTS.md`.

## iDroid (`tiann/iDroid`, GPL-3.0) — a user-space XNU that speaks to three of our blockers

iDroid runs unmodified iOS on Android in an app, with `ikernel` standing in for
XNU (syscalls intercepted by seccomp, iOS processes as Linux processes). The
architecture is not ours, but its findings map onto ours:

- **System sounds are started by a daemon that did not list our device.** PR
  #491: every compressed sound is decoded by an AudioConverter in *another*
  process, the converter and its client meet on an `os_eventlink`, and with
  `mach_eventlink_create` answering `MIG_BAD_ID` the `AudioQueue` was never
  made, `audiomxd` never started IO on the speaker and nothing played. Our iOS
  16 kernel carries `osfmk/ipc/ipc_eventlink.c` and
  `osfmk/mach/mach_eventlink.defs`, but neither `osfmk/kern/syscall_sw.c` nor
  `osfmk/mach/mach_traps.h` names an eventlink trap — expected, since our tree
  is the iOS 16 one and the trap is the iOS 27 ABI, so #491's exact mechanism
  does not apply here. What does is the architecture it exposes: the daemon
  that starts playback is not the one whose device list our aggregate was
  created in.
- **Haptics on the device's motor.** PR #448 (the `dev.darwinkms.panel` fork
  carries it as "iOS haptics, LinearMotor/RichTap/HapticLink") drives the
  phone's actuator from iOS's haptic API. That is the userland half our
  PM8350B/SWR work lacks: iOS 16's feedback generators reach `HapticLink`
  before any kernel node.
- **Metal through Vulkan, with the compositor fixes.** `gpu/patches/metal2vulkan`
  has four in-place attachment-read fixes (clear `DontCare` colour loads to
  zero; enable `VK_EXT_rasterization_order_attachment_access`; emit an explicit
  load-to-first-read `BY_REGION` barrier; use a two-subpass own-inputs render
  pass on Qualcomm drivers for single-sample passes with two or more colour
  attachments, dodging an Adreno FlexRender/GMEM split bug). Those are the
  passes our `m2v` CoreAnimation path runs, and
  `docs/gpu/adreno-740-turnip.md` adds metal2vulkan's device floor
  (`shaderInt64` cannot be worked around) plus the Turnip lessons: load it as
  the loader's HAL module through libadrenotools, build Mesa with
  `-Dandroid-strict=false`, and expect diamond-shaped black dots when Turnip
  and the system driver disagree on UBWC (`TU_DEBUG=noubwc`, or
  `FD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1` where the firmware's driver sets
  the hint). Their 120 Hz numbers (100-108 fps page drag, 111 in Settings) sit
  in the same range as our GLES path.
- **Firmware prep.** `tools/fwprep/aea/` is blacktop's AEA tooling (MIT), the
  piece our root builder lacks for an AEA-encrypted IPSW.

Licences: iDroid is GPL-3.0; the `reims-vgpu`/`metal2vulkan` patches carry
GPL-2.0-or-later or LGPL-3.0-or-later; the AEA tooling is MIT, Turnip MIT and
libadrenotools BSD-2-Clause. Read the code, and reuse the GPU patches under
their own terms rather than iDroid's.

## The sibling mondrian port (audited 2026-11-28)

[Emilelu/UniXNU-mondrian](https://github.com/Emilelu/UniXNU-mondrian) targets
the same phone. Its repo is archived; its current `main` is an iOS 27 stage-0
defconfig with no storage, display or GPU enabled, and its last
device-verified UI is SpringBoard on a **software renderer** (0.9-7.8 fps
against our 81-118 fps). It is not a source of UI or performance fixes. These
are the concrete deltas:

- **PAC gate (import first).** `patches/ios-mondrian/pac-probe-arm64e-gate.patch`
  (commits `f67aee8703`, `ec0863fe63`, `8cc3855376`) applies to our
  `shim/pac.c` and `shim/start.S`: `APA=5` is FEAT_PAuth (with EPAC and PAuth2),
  `API=0` only means no generic keys, and the exception frame restores
  `x29/x30` from `#272` with `add sp,#34*8`. Our note that pointer auth is
  "none" describes a compile choice, not the hardware. READ-ONLY on the donor
  side (offline objdump); one boot is still needed after import.
- **Layered transparency.** `patches/xnu/0600-k60-display-composition.patch`
  keeps unmentioned layers, composes old and new footprints with
  premultiplied-BGRA `sourceOver()` and writes only damaged rects. It is the
  only donor code aimed at transparency rather than one full-screen surface,
  but its own header says verification was not run. Treat as a candidate to
  diff against our `0085`, not as a proven fix.
- **Wallpaper selection.** `patches/xnu/0618-k60-wallpaper-seed.patch`,
  `userland/ui_compat.c:628-741` and
  `docs/research/springboard/WALLPAPER-CHAIN.md`: a staged still is not a
  selected wallpaper. The donor needed a native `WKSystemShellWallpaperManager`
  call and the correct `logicalScreenClass`; pixels were never confirmed.
- **Touch-driven responsiveness.** `patches/xnu/0626-k60-touch-activity.patch`
  and `drivers/PongPower/K60CpuFreqProbe.cpp` raise the P-domain to 1.8048 GHz
  in a ~1 s window from touch reports. This is the donor's only
  device-verified latency work and is the closest near-term lever for the
  app switcher. GPU DCVS in the same series is build-only.
- **Metal traps.** `drivers/PongMetal/PongMetalPlugin.mm`,
  `PongQuartzCorePolicy.h`, `seeds/PongAdrenoMetal.clients` and
  `docs/engineering/GPU-IOSURFACE-ROOT-CAUSE.md` §6: the plugin was deployed
  to `/private/var/ngpu/addons/` while the injector read `/private/var/pong/`,
  so no process ever loaded it and `MTLCreateSystemDefaultDevice()` stayed nil.
  A CA allow-list covers `backboardd`, `SpringBoard`, `CollectionsPoster`,
  `WidgetRenderer_Default`, `PosterBoard` and the poster extensions.
- **4 KiB pages are not excluded by the SoC.** The donor boots iOS 16.6.1 to
  SpringBoard at 4 KiB with `native-4k-*.patch`; our failure was deriving 4 KiB
  code-sign hashes from the 16 KiB cache, not a hardware limit.
- IOSurface renaming is a dead end (the donor's IOSurface-renaming patches were retired; our `0622`/`0623` are the unrelated touch `irqregs` command and hook bit); the donor's
  thermal status contradicts itself, so check a log before treating it as a
  result. Its sealed-root `bindfs` trap does not apply to our single HFS+
  volume, and its committed Bluetooth firmware blobs are not license-clean
  for this tree.

No adaptive text colour, text legibility fix, Safari rendering, HEIC wallpaper
converter or HFS+ work exists there; do not look for a UI fix in this donor.

## Display surface reuse and app-opening bands (read 2026-12-18)

- **[Martinvlba/hakios-xnu-kernel](https://github.com/Martinvlba/hakios-xnu-kernel)
  `MiniIOMobileFramebuffer.cpp` / `MiniIOSurface.{h,cpp}`.** A swap's source
  surfaces are marked in use (`IOSurfaceIsInUse`, the shared state page's u64
  at `+0x18`) from SwapEnd, while they wait in the queue and while the
  presenter waits for the GPU. Without that hold CoreAnimation reused a
  surface a later frame drew half over and the panel got "half redrawn, tile
  by tile" strips and "bands of the picture with pieces missing, at the start
  of a gesture". The same file notes QuartzCore 20F66's `IOMFBDisplay` keeps
  three flip buffers and polls SwapWait (selector 6, flags bit 31) before
  reusing one; answering busy makes it take another flip buffer.
- **[andyleenz/pixel3-ios](https://github.com/andyleenz/pixel3-ios)
  `docs/LOG.md`, `0158-blueline-display-in-use.patch`,
  `0159-blueline-swapwait.patch`.** IOSurfaceIsInUse is the state-page u64 at
  `+0x18`; 0158 alone did not change the buffer count, 0159's SwapWait
  (pending `0xe00002d5` until the swap's buffer is free) made backboardd cycle
  three pool buffers instead of alternating two.
- **[lanyueliang12/k30pro-ios-por](https://github.com/lanyueliang12/k30pro-ios-por)
  `patches/kernel/01-display-tearing-oled-sleep.patch`.** Same lesson from the
  opposite direction: a source surface must not be handed back to
  CoreAnimation while the CPU is still scaling/copying it; their command-mode
  fix composes into a private staging buffer and copies to the panel in a TE
  idle window. Their `fb_ca_hz` note also records CoreAnimation drawing at
  half the refresh rate it is told unless something asks for more (not our
  case: our display link and IOMFBDisplayRefresh publish 120 Hz).
- **[oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)
  `userland/userland/src/inject_sb.c`.** For launch animations it hooks
  `preferredFrameRateRange` (`anim_max=1`, 80-120) because CAAnimation with no
  range went at 24 fps through Metal; through OpenGL ES it did not. It also
  keeps `UIViewInProcessAnimationManager`'s display link at the panel rate
  (our hook already ports this). `Reduce Motion` changes app open/close from a
  zoom to a fade. No donor fixes `SBCrossfadeView` directly.

## Donor findings checked 2026-12-16 (read-only)

- **Audio (`ios-redfin`, `ios-apollo`).** `ios-redfin`'s kernel publishes five
  `IOAudio2Device` services named Speaker, Hawking, Actuator, Codec and
  Baseband Voice; Apple's VirtualAudio consumes them and redfin retired its HAL
  plug-in. Hawking is a silent one-channel input VirtualAudio requires; Codec's
  output element 3 mute is the receiver route. `ios-apollo` publishes the same
  Speaker/Hawking/Actuator/Codec set from its MIT plug-in and boots with no
  `mediaserverd` crash. A missing device or duplicate UID in the VAD lookup is
  a hypothesis, not measured here. Our aggregate's keyless `HALS_MetaManager`
  remains a separate insert (`0x1af7e492c`).
- **Haptics (`qcom-hv-haptics.c`, `UniXNU-zizhan`).** Vendor source:
  `HAP_CFG_SWR_ACCESS` (`0x4E`) bits 7:5 enable the SoundWire pattern path and
  `swr_slave_reg_disable` clears them; a stuck SWR play sets `SWR_IGNORE`
  (`0x4B` bit 4) and toggles `HAPTICS_EN` (`0x46` bit 7). Clearing `0x4E` and
  setting `0x4B` bit 4 was already measured silent on our unit, and zizhan's
  PM8350B sequence never writes `0x4E`/`0x4B` either. Our remaining path is the
  LPASS SWR master's haptics DAC stream (`CODEC_DMA-RX-6`).
- **Display zero-copy (`andyleenz/pixel3-ios`, `UniXNU-zizhan`, `marble`).**
  The DPU can scan out backboardd's IOSurface directly: pixel3-ios `0145` and
  `0157`-`0160` (flip returns after `CTL_FLUSH`, SwapWait answers pending,
  IOSurface in-use, flip thread waits for the GPU fence); zizhan flips with
  `SSPP_SRC0_ADDR` + `CTL_FLUSH` under TE autorefresh and no `CTL_START`;
  marble reads the bootloader's pipe registers first and triple-buffers inside
  the splash carve-out (18,782 latches, 0 timeouts). The buffers must be below
  4 GiB and in the display SMMU's mapped range; restore the bootloader's display
  registers before a warm reset.
- **IOSurface coherence and WebKit (`ios-redfin`, `pixel3-ios`).** redfin's
  `SweetSurfaceCoherence` waits for the GPU write and refreshes the CPU cache on
  a read lock (`sweet_surf_coh=2`, 0/427 corrupted switcher blocks), fixes the
  change counter on GPU writes, and serves 10-bit surfaces to WebKit as BGRA
  (`sweetsurf10`). pixel3-ios sets `CAEnableDeepFramebuffer=NO` and resets the
  MobileGestalt cache; iDroid documents 256-byte row alignment for linear tiles
  and the WebKit GPU process's `hw.pagesize` denial. `w30r`/`b3a8` are the
  extended-colour tiles behind our black page.
- **Video (`UniXNU-zizhan`, mainline iris).** After `SETTINGS_CHANGE` the decode
  plan releases internal buffers, sets raw-port NV12/stride/count properties,
  queues DPB + linear buffers, starts the raw port and sends `RESUME` then
  `DRAIN`; mainline iris sends `HFI_CMD_RESUME` on both ports. Not yet tried on
  our firmware.
- **Bluetooth (`aTechGeekDev/ios-apollo`, `UniXNU/QcaBluetooth`).** apollo's
  device-logged daemon fixes: answer BlueTool `deepsleep` with 0, answer
  `0x204a` and `0xfcxx` locally, publish `transport-speed` as 4-byte OSData,
  fill the H4 table's empty `+0x60` slot, sync the paired-device plist every
  10 s, and switch the UART before downloading (921600 for A2DP). QcaBluetooth
  adds volatile root keys and IBS wake/sleep rules (some files GPL-2.0-only,
  reimplement).
- **Sleep and battery (`UniXNU-zizhan`, `ios-redfin`).** redfin's real suspend
  modes and the fix for the IOPMrootDomain idle timer overflowing to 49.7 days;
  zizhan's suspend-to-idle (CPUs 1-7 off, GIC wake masking, RPMh low votes
  without zero) measured 952 mW on battery. zizhan's battery manager over PMIC
  GLINK matches Android sysfs; charging stays with ADSP firmware. No donor has a
  drain measurement with real suspend enabled.
- **Photos and 120 Hz.** No public commit fixes `CPSharedResourcesDirectory`
  NULL or assetsd EMFILE on this userland; two ports (houji, hakios-onyx) claim
  re-enabling the `com.apple.assetsd` job fixed Photos. Tracker rows claiming
  120 Hz are hosted or unverified; mix-fold-2 (same SM8475) reports 95.3 fps
  synthetic scroll and explicitly not 120 Hz.
