# Audio on mondrian

**The speaker is audible (measured 2026-12-12, user-confirmed).** After months of
"the node gets frames but nothing is heard", the gate was the soft TDM's frame
length. With the code's default of 64 bits/frame the AW88261 pair stays at
SYSCTL `0x0011` (switching bits not set) even while the pads show the data
toggling (`after pcm test: data1 edges 884`) and `ISNDAT` (register `0x24`)
reads `0x0000` on both amplifiers: the amp's TDM4 profile wants four 32-bit
slots and ignores a two-slot frame. The ring's own switch proves it in one
command — `tdm bits 128` with the same tone takes both amps to `0x0311`
(locked, 6.144 MHz bit clock) and the speaker plays. `0610` makes 128 the
default, `0611` stops the `adspsoft` bring-up from overwriting it back to 64
(three `mondrian_audio_soft_slots(64)` calls after `soft_start`), and the
aggregate bridge no longer emits its 1 kHz idle tone, so a boot is silent until
a request asks for a sound.

**VirtualAudio restored: AudioQueue and video with audio work (measured
2026-12-18).** This root had Apple's `VirtualAudio.plugin` parked in
`/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin`. A diagnostic boot
carrying `mondrianvad=powerd` and the `0532`-injected restore dylib moved it
permanently to `/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin` (`Info.plist`
reads `bplist00`; `HAL.disabled` answers `-2`). With
`VirtualAudioDevice_Default` present, `AQMEIO_HAL::Init -> DeviceForUID`
succeeds, the `AQTapIONode` null dereference disappears, and `mediaserverd`
stays up without the old SIGSEGV. An unmuted 1080p HEVC+AAC MP4 now plays:
`avplay-audio` advances at `rate 1.0` and returns 60/60 frames in 6.0-7.0 s
(software decode, then 60-AU Venus sessions on the diagnostic video boot)
instead of stalling at `rate 0.0`. Safari's `videoaud.html` shows the 1080p
frame at 0:02 with the speaker control and no `CRASH mediaserverd` (60-AU
Venus sessions on `mondrianvideo=1`, software on the daily boot); the daily
boot settles at 41.6 C level 0. The USB ring stays up across the diagnostic
and daily boots with VAD live. The hook's one-shot `MONDRIAN REAP: killed
mediaserverd` (SIGKILL by SpringBoard) still appears once per boot and is not
this crash. `tools/mondrian-vad-restore.c` accepts
`/private/var/vm/mondrian-vad-park` to move the plug-in back for recovery.
With the `__interpose` tuple inside `mondrian-ui-hook.m` (an `__interpose`
dylib dlopen'd later did not rebind calls already bound at launch),
`AudioServicesPlaySystemSound(1104)` reaches the node on the daily boot
through a one-shot player and no held aggregate (measured 2026-12-18). The
hook writes `1104 <monotonic-ns>` to `/private/var/tmp/mondrian-sound-req`
(uid 501 cannot write `/private/var/vm`); SpringBoard's 10 Hz watcher spawns
`/private/var/vm/mondrian-sound-player play /private/var/vm/mondrian-click.wav`,
which creates the aggregate, starts IO and exits. Ring: `MONDRIAN SND: id 1104
-> click ok`, `MONDRIAN AGG: play ...`, `client: start io 2 at 48000 Hz`,
`start -> 0 (+95..128 ms)`, `first frames (+121 ms)`, `played 2880 frames, peak
19221 (+145 ms)`, `audio node: PCM 256 frames peak 32768`, `stop -> 0`,
`played pid ... status 0x0`. A second 1104 in the same boot plays again, and
there are 0 `CRASH mediaserverd`. Without `/private/var/vm/mondrian-sound-debug`
the player's stdout goes to `/dev/null` and only the kernel `start io`/`PCM`
lines appear; idle cost is the 100 ms file poll and no audio client (thermal
40.4 C level 0 after the test). `tools/deploy-userspace.sh` pushes the player
and click. The held `mondrian-audio-aggregate hold` bridge remains diagnostic
only because it costs ~53% of a core.

**System sounds do not reach the HAL (measured 2026-12-11).** With the aggregate
held, `'dOut'` and `'sOut'` on the system object both name it
(`MONDRIAN AGG: default output 72`; the 2026-12-12 boots below show that same
set not sticking) and `AudioServicesPlaySystemSound(1104)`
returns without error, but no `audio node opened` or `PCM` line follows: the
system-sound client (mediaserverd) never starts I/O on the aggregate. The
aggregate exists only after SpringBoard spawns our client, so mediaserverd's
device view predates it, and HALS's device-list refresh does not make the
system-sound path adopt it. Our own client's I/OProc does reach the node, which
is why the tone plays. Next step is making the plug-in's Speaker accept an
IOProc directly (the 'unop' of the raw device), or creating the aggregate
before mediaserverd reads its devices — not another `sOut` write.

**The default output was the Actuator (measured 2026-12-12).** The play client's
own log reads `default 54 (Actuator) is live, kept`: every output device claimed
`kAudioDevicePropertyDeviceCanBeDefaultDevice`, and iOS picked the 1-channel
haptic device as the default output, so a system sound had nowhere to render
except the haptic node. Restricting that property to the Speaker was tried and
reverted the same day: HALS then reset the default to the raw Speaker and
`AudioQueueStart` answered `-66680` (`kAudioQueueErr_InvalidDevice`) — the raw
plug-in device has no I/O context — which costs even the client's own playback
path. With the original property restored, the aggregate client sets `'dOut'`
and `'sOut'` to 72 and the read-back is 72, stable in a 5 s poll for 40 s, so the
set does stick; an earlier "it does not stick" reading was the play client
running before the aggregate client had set it. The system-sound question is
therefore not the default: with `default output 72` printed and the ringer at
0.80 (`sysvol`), `AudioServicesPlaySystemSound(1104)` from that same unentitled
process still produces no `start io`, which is consistent with the call being a
no-op outside a UI audio session rather than with a wrong route.

**An active audio session does not change it (measured 2026-12-12).** `sysvol`
now also creates and activates an `AVAudioSession` (`session ambient 0 active 1`,
category Ambient) before sending the sound, with the ringer at 0.80 and
`default output 72` on the aggregate. `AudioServicesPlaySystemSound(1104)` is
still accepted and still produces no `start io`. So the missing piece is the
system-sound renderer itself, not the route, the volume or the session; the
practical way to give apps their sounds is to hook
`AudioServicesPlaySystemSound` in the processes that emit them and play a sound
file through the aggregate, the same shape as the haptics bridge.

**The held aggregate is off by default (measured 2026-12-18).** Even with the
silent bridge IOProc disabled (`/private/var/vm/mondrian-sound-bridge` absent),
`mondrian-audio-aggregate` kept its process at ~53% of one core and the X2
cluster at row 12/20; killing it dropped the temperature from 59.9 to 56.0 C in
13 s. The hook now spawns the hold client only when
`/private/var/vm/mondrian-audio-hold` exists, and the client's default `hold`
path sleeps in `pause()` instead of starting the bridge; create the marker
before boot for an audio experiment. The daily system-sound path is the
one-shot player above and never starts this hold client.

**The bridge's player half works; `peak 0` was a DSP-only metric (measured
2026-12-12).** With `/private/var/vm/mondrian-sound-bridge` present,
`mondrian-audio-aggregate hold` keeps its IOProc running and
renders whatever WAV path appears in `/private/var/vm/mondrian-sound-req`, which
is the write the hook makes per system sound. With `mondrianaudioprobe=2` first
on the command line (`tools/wsl/audio-image.sh`, 602 bytes, drops
`keepsyms`/`glblob`) the ring reads `start io 2 at 48000 Hz`,
`adspsoft: amp start -> 0` and `bridge ioproc 0 start 0`, and the plug-in's own
meter says what it hands the node:
`MondrianAudio:write 18500: 4096 bytes peak 32768 (io puts 18505 peak 32768)`.

The kernel's `PCM ... peak 0` and the HAL's `guard peak in 0 ... least gain
-120.0 dB` are **not** about this path: `mas_dev_write` routes the frames to
`mondrian_audio_soft_pcm()` when `adspsoftpcm=1`, and only the DSP branch updates
`mas_peak_in`/`mas_gain`. The soft path itself is alive — `tdm pcm in 34193527
out 34190167 drop 2953 frames 37182893` keeps advancing at 48 kHz with a
constant drop count while the tone plays. So the CPU audio chain (IOProc →
plug-in ring → node → soft ring → TDM → pair) is complete; audibility is what
this bench cannot read, and the remaining work is the
`AudioServicesPlaySystemSound` interpose that generates the requests.

**On the DSP image the node's own peak proves the samples arrive (measured
2026-12-12).** With `adspkeepgraph=1` the graph is up (`apm start graph
opcode=0x1001002 status=0`) and the same tone request makes the node log
`audio node: PCM 256 frames peak 32768` — the DSP ring carries the client's
samples, not silence. So the `peak 0` above is exactly the bypassed branch, and
both routes (CPU soft TDM and DSP graph) receive the audio; what is left for
either is a listener.

**The interpose lives in the UI hook image (measured 2026-12-18).** Rewriting
`AudioServicesPlaySystemSound`'s entry in place (`ldr x16, #8; br x16; .quad
target`) answered `MONDRIAN SND: patch protect 2` (`KERN_PROTECTION_FAILURE`),
because the framework lives in the dyld shared cache and the page will not
become writable. A separate dylib dlopen'd by the hook loaded (`MONDRIAN SND:
interposer 0x…`) but did not rebind call sites already bound at launch; its
`struct mondrian_interpose` initializer also had an extra brace and it wrote
`/private/var/vm/mondrian-sound-req`, which uid 501 cannot create. Moving the
`__DATA,__interpose` tuples into `tools/mondrian-ui-hook.m` (which already
links AudioToolbox), fixing the initializer, logging to `/dev/console` and
writing `/private/var/tmp/mondrian-sound-req` made a real
`AudioServicesPlaySystemSound(1104)` call fire (`MONDRIAN SND: id 1104 ->
click ok (0)`), and the rebuilt aggregate bridge played it to the node.

**No trigger yet (measured 2026-12-12).** A volume key press produces no
`MONDRIAN SND: id` line in any hooked process: the volume beep is not an
`AudioServicesPlaySystemSound` call there (mediaserverd owns the system-sound
server and is not a hooked process). A real keyboard does not help either: with
Spotlight's field focused and the taps landing (`qwa` typed on screen), four key
taps leave `tdm pcm in/out` exactly where they were, and with the interposer
armed (`/private/var/vm/mondrian-sound-hook.on` plus the dylib, SpringBoard
logging `interposer 0x…`) the same taps still produce no id line. So the click
is not an `AudioServicesPlaySystemSound` call in the hooked processes, and
`com.apple.preferences.sounds.plist` does not exist on this root to say whether
the setting is even on.

**The interposer is always in the UI hook; the player file enables it.** The
first session with the separate dylib loaded ended in a SpringBoard crash loop
(`CRASH SpringBoard sig 6`, 140 crashes, black screen); deleting the dylib and
rebooting brought the UI back, and the signature matched the pre-existing
AegirPoster one. The interpose tuple now lives in `tools/mondrian-ui-hook.m`
and has booted without that loop (measured 2026-12-18); its replacement only
writes a request when `/private/var/vm/mondrian-sound-player` exists, so the
deployed player turns system sounds on and removing it turns them off.

**AegirPoster crash-loops on the current root (measured 2026-12-12).** The ring
carries repeated `CRASH AegirPoster[...] sig 6` with the same `pc 0x1d2b5f198`
and backtrace (35 crashes across one boot, `exec` climbing 752→769). It is the
wallpaper poster, not audio, but it burns CPU and exec budget on every boot and
deserves its own pass (`docs/MONDIAN_GPU.md`).

**The probe's own log did not append (measured 2026-12-12).** `fopen` of
`/private/var/mobile/Library/Logs/ap2.log` stopped appending after one boot, so
`mondrian_play_log` now mirrors every line to stderr, which the run watcher
points at `/dev/console` (the ring). That is how the `-66680` above was read.

**An early aggregate through LaunchDaemons does not work (measured 2026-12-12).**
A `com.mondrian.audio` job in `/Library/LaunchDaemons` and in
`/System/Library/LaunchDaemons` never ran (no `exec` in the ring, the hook's
25 s spawn was still the one that created the aggregate). launchd with
`launchd_unsecure_cache=1` reads its job table from
`/System/Library/xpc/launchd.plist` (`tools/patch-launchd-plist.py`), so an
earlier aggregate needs that binary plist patched on the device — a risky edit
for an unproven gain.

**The plug-in sees a client, but the system sound starts no I/O (measured
2026-12-12).** With `device_client` logging in the HAL and the aggregate created
(`agg=72`, `default` and `sOut` on it), the ring reads one attach,
`client 77 pid 0 on 2` (object 2 is the Speaker), and nothing else: a volume-key
press and `AudioServicesPlaySystemSound(1104)` from a spawned process still
produce no `start io` for any object. So HALS does reach the plug-in; the
system-sound path simply never starts the device's I/O. The reported pid is 0,
so this trace cannot attribute the attach to a process, and whether iOS emitted
the volume beep at all is unverified; the next probe needs the client's pid from
a field the plug-in can read (`mIsNative`/bundle id) or a HALS-side log.

**The speaker produces sound from iOS (measured 2026-12-11).** With the HAL
bundle installed, the aggregate over our `Speaker` as the default output, the
probe-first command line, the four-slot frame with the right channel in slot 2
(`0583`) and the bit clock taken from the real 19.2 MHz timebase (`0584`), the
hook's aggregate plays `/private/var/vm/mondrian-sample.wav` and it is heard on
the speaker. Before `0584` the same path sounded slow and robotic: the boot
frame used the 32-bit default and a 32-tick half period that assume a 400 MHz
timebase, so the pair received a ~295 kHz bit clock instead of 6.144 MHz
(`softtdm: 32 bits/frame, half period 32+141/256 ticks, timebase 19200000 Hz`).
The pair's frame is the stock four-slot TDM, so the default is now 128 bits and
`soft_start` recomputes the half period from the live timebase.

**Sound is not the same as the system's sounds.** The aggregate in `hold` mode
is the default output, so SpringBoard's sounds go through it; the tone above is
the hook's own sample. A real system sound has not been measured writing frames
yet, and the ringer/volume path is userland.

**The Android build drives the same amplifier pair.** In
`/vendor/etc/audio/sku_cape/mixer_paths_waipio_mtp.xml` the `speaker` path
enables `aw_dev_0_switch` and `aw_dev_1_switch` (the two AW88261); the `WSA
SpkrLeft/Right` controls belong to the ultrasound and VI-feedback paths only. So
the vendor's music route is the awinic pair, not the WSA macro, which is what
the DSP graph here should target (`docs/ANDROID_VENDOR_MAP.md`).


**Two audio paths, and the deployment command line can only carry one.** The
CPU path needs `mondrianaudioprobe=2`, the token that maps the pads and
prepares the AW88261 pair; without it `mondrian_audio_soft_start()` answers
`ENOENT` and `amp start` prints `2`, which is why `tdm pcm` stays at zero on
a deployment boot even though the HAL writes 96,000 frames into the node.
The board default now carries `mondrianaudioprobe=2` first (`tools/boards.py`,
600 bytes; the deployment line is 601 with `mondriantime`), and the 2026-12-16
boot log shows `0x34`/`0x35` both at `0x0311` with zero `the pair did not
start` lines. A real sound request and the user's ear are still the open check.
**Put that token first in the line**: the payload builder appends
`mondriantime=<epoch>` and, when the line is too long, the tail is what gets
lost (measured 2026-12-11: with the token last the kernel never saw it and the
soft TDM stayed down). It fits by dropping `keepsyms=1` and `glblob=1`: the
line is 574 bytes and the 25-byte stamp lands at 599 against the 607-byte
ceiling. **A command-line change needs `fastboot flash boot_a
shim/out/shim-boot.img`** (the iOS slot; `boot_b` is Android's kernel):
`fastboot boot` on this ABL resets into the active
slot, so a RAM boot looks like it worked while the phone ran the previously
flashed payload and the new token never reached the kernel. The DSP path
(`adspkeepgraph=1`) must **not** carry
`adspsoft=1 adspsoftpcm=1`: with `adspsoftpcm` the node hands the HAL's frames
to the software ring while the DSP renders `adsp_pcm_va`, so the two halves
never meet and the render loop spins on `WRITE_DONE` status 1. Keep one path
per boot: `adspkeepgraph=1` alone for the DSP, or the probe without the DSP
tokens for the CPU.

**The soft TDM plays frames but the pair receives zeros (measured 2026-12-11).**
With the probe-first line flashed, `amp start` answers 0, both parts log
`amplifier power-down off`, `status 0x0011 after amplifier on` and `unmuted at
the profile volume 0x1900 (-24.000 dB)`, `spksw GPIO52` is high and `tdm pcm`
counts `in == out` (46,146 frames for the 2 s sample, 1,487,938 during a 30 s
one). The amplifier still reads **`ISNDAT (0x24) = 0x0000`** throughout the
playback, so it does not accept our samples: the bit clock and the word select
reach it (the PLL locks) but the data it samples is not framed the way
`I2SCTRL2 = 0x3020` asks for — RX left in slot 0 and **RX right in slot 2** of
the stock four-slot frame, while `audio_soft_frame` put the right channel in
slot 1. `0583` moves it to `2 * word` for four-slot frames and `tdm bits 128`
switches the frame to that shape. Read `ISNDAT` during a playback to tell a
receiving part from a muted one; `I2SCAPCNT (0x27)` reads a fixed `0x07c0` on
this part and proves nothing.

**The tone reaches the HAL and dies at the node (measured 2026-12-11).** With
the bundle installed, CoreAudio's list is
`Speaker 41, PuffinOutput 47, Hawking 51, Actuator 54, Codec 58, Null_Device 67`
and the aggregate (`72`) is the default output over Speaker 41. The hook's
aggregate spawn plays `/private/var/vm/mondrian-sample.wav` when it exists: the
client logs `wav 44100 Hz 2 ch 16 bit, 88200 frames -> 96000 at 48000`,
`ioproc -> 0`, `start -> 0`, the kernel logs `audio node: PCM 256 frames` per
write and the client `played 96000 frames, peak 11996`. **`tdm pcm` stays
`in 0 out 0`**, and no `MONDRIAN AMP`/TDM line appears: the node takes the
frames but the soft ring and the CPU TDM were not started by the open. That,
not the HAL, is the next gap. `amp start` answered 2 (**ENOENT**: the probe
never prepared the bus, not "already started") and `amp rd 0x34 0x00`
**wedged the control channel** — ping still answers, the ring's command thread
never does — so read amplifier registers only with the pair known to be
powered, and expect a reboot after a bad read. `0582` refuses that access
instead of hanging.

**A root flash drops the HAL driver, and then nothing can play.** Measured
2026-12-11 on the dual-boot root: `/System/Library/Audio/Plug-Ins/HAL` had no
`MondrianAudio.driver` (`rf` of its `Info.plist` answered `-2`), so CoreAudio
fell back to the stock VirtualAudio. The aggregate client still reported
`create -> 0`, `default -> 0` and `sOut -> 0`, but over VirtualAudio's Speaker:
`tdm pcm` stayed `in 0 out 0` and a ringtone preview wrote nothing. Install the
bundle with `tools/install-mondrian-hal.sh out/MondrianAudio.driver` and
reboot; mediaserverd loads HAL plug-ins only at startup. The cache patch is
already in the image: `tools/dsc-patch.py out/ios-root-bundle.simg --check`
reports all four sites `patched` (the tool reads the Android sparse image
directly through `tools/sparse-image.py`).

**The `adspkeepgraph=1` render loop floods the ring when no client consumes
it.** The log fills with `gpr rx ... status=1 opcode=0x5001004`, one per token
(`AR_OP_WRITE_DONE`), tens of thousands of lines in minutes: `dsp frame:
rendering the hal ring` re-queues the eight periods of the ring in a `for (;;)`
and the DSP answers each with status 1, so the flood is the loop spinning, not
a decoder failure. It hides every other line, so read the ring on a boot
without `adspkeepgraph=1` (the deployment line has `adspnograph=1 adspsoft=1
adspsoftpcm=1`) and use `rf`/`tdm pcm` for the audio state.

**The speaker plays through the DSP (measured 2026-12-04).** With the ADSP
authenticated and `adspkeepgraph=1`, the device graph starts (`apm speaker
config` status=0 and both `start graph` status=0), the AW88261 pair locks to
the DSP's TDM frame (`SYSST 0x0011`, then `0x0311` once the power stage is up)
at both 0x34 and 0x35, and an aggregate IOProc's PCM reaches
`/dev/mondrian-audio` (`audio node: PCM 256 frames`) and is heard on the
speaker at the amplifier's stock -24 dB start level. The frame is the stock
ACF's four-slot TDM4S (4x32, slots 0/1, lane SD1/gpio124), and the PRM clock
vote is refused (status=1) with it and is not needed: the graph clocks the line
itself. `0561`-`0563` restore that endpoint after a two-slot I2S detour (`apm
speaker config` status=3), keep the ACF's interface registers and restart the
pair on the first HAL write after the idle power-down; `0564` logs the PCM
peak.

**The CPU path also plays, without the DSP (measured 2026-12-02).** The CPU
clocks the TDM line and drives the AW88261 pair directly: `amp start 0`,
`SYSST 0x0011` (PLL locked) for both parts, `0x0311` after the power stage comes
up, and one part unmuted at -24 dB reporting `amplifier switching` while `SWS`
follows the tone. The 1 kHz tone was heard on the speaker. The gate was a
platform bug, not hardware: `ml_get_timebase()` is a tick count, not the
frequency, so the bit clock ran 39 times too slow (see the traps below and
`NOTES.md`); with `MONDRIAN_TIMEBASE_HZ` the frame is 3.072 MHz and the start
succeeds first time.

**The ADSP authenticates and runs (measured 2026-12-03).** With
`/private/var/vm/adsp.mbn` joined from the phone's own `modem_b` FAT (the
2026-03-11 build, `tools/adsp-image.py`, 23.6 MB) and the worker on its default
path - **no `adspbare`, no `adspnoipcc`** - the boot answers

    MONDRIAN ADSP: shmbridge vmid=3 tzperm=6
    MONDRIAN ADSP: pas auth_and_reset -> rc=0 transport=0 result=0
    MONDRIAN ADSP: glink done version=1 agreed=1 up=1 rx=373 tx=267 ... spf=2 status=1
    MONDRIAN ADSP: apm close graph opcode=0x1001004 status=0
    MONDRIAN ADSP: audio node /dev/mondrian-audio major 19

so the DSP is up and the APM answers; the previous refusals (`0xffcfffb9`,
`-3145799`) were measured with `adspbare=1 adspnoipcc=1`, which are now
suspect. The graph ops come and go with the media client (`pid 231 rc 0`), and
whether the speaker sounds on this path is the next thing to hear; the CPU TDM
below is the proven one.

**A reflashed root loses `/private/var/vm/adsp.mbn` (measured 2026-12-10).**
The worker logs `worker start; waiting for /private/var/vm/adsp.mbn (last
read=-999)`, then `still waiting (last read=-2)` every 10 s and gives up after
60 s with `firmware unavailable; no ADSP load`; the hook then spawns
`mondrian-audio-play` and exits `rc 2` because the aggregate client is missing
too. Restore both before a boot that expects the DSP: the 23.6 MB `adsp.mbn`
joined from the phone's own `modem_b` FAT and the aggregate built by
`tools/wsl/install-audio-clients.sh`. The `/private/var/vm` listing after a
fresh root is the check.

**The ringtone never reaches the HAL (measured 2026-12-03).** After a root
flash the patched cache and the bundle are gone, and both are needed:
`tools/dsc-patch.py` applied to the image, `tools/install-mondrian-hal.sh` for
`AppleAOPAudioPlugin.driver` (the stock root brings `VirtualAudio` back; delete
it). With both in place the HAL loads, opens `/dev/mondrian-audio` and a client
initializes a sink, and the ADSP authenticates - yet playing a ringtone adds
**no line at all** to the ring: no `apm start`, no graph, no `amp start`. So the
playback does not route to this device.

What the route actually needs was researched on 2026-12-03 and changes the
next step. **A ringtone is a "system sound", and Apple plays those on the
device's own speaker port, not through `kAudioHardwarePropertyDefaultOutput-
Device`** (`AudioServicesPlaySystemSound`: "played locally on the device
speakers; it does not use audio routing"). On iOS that port belongs to
**VirtualAudio**, which this root has parked in
`/Library/Audio/Plug-Ins/HAL.disabled`, and the client cannot move it back
(`rename -> -1 errno 13`: the root is read-only for userland). So the route is
VirtualAudio, not another plug-in property, and VAD then needs two more things
this port does not have: a 44.1 kHz stream (a RingtonePreview runs at 44100 and
a 48 kHz-only device is dropped; the HAL now offers `44100..48000`) and the
"HAL Speaker Protection" metadata its `'crnp'` route-configuration handler
gates on (the `0x18ac64` family in this build's cache, the same class of site
as the kind-1 filter `dsc-patch.py` patches).

Getting the plug-in back is not userland's job: the client that tries
(`rename HAL.disabled -> HAL`) runs as mobile (uid 501) and gets `EACCES`, and
a `/Library/LaunchDaemons` job written as root did not run (measured
2026-12-04: `HAL/VirtualAudio.plugin/Info.plist` still `-2` after the boot, no
`mondrian.vad` line in the ring). The next attempt is a kernel helper or a
daemon whose exec is verified with a marker file, before any cache work.

**The pair locks at 32 bits/frame, not 64, and that was the silence
(measured 2026-12-04).** `SYSST` bit 11 (`0x800`) is a fault bit, not a lock:
with the frame at 64 bits/frame the pair answered `0x0800` for every start
sequence, `PLLS|CLKS` (`0x11`) never set, and `amp start` then failed with EIO
once the boot ladder had exhausted its retries. The same start at 32
bits/frame locks first time: `SYSST 0x0211` (`PLLS|CLKS|BSTS`), `0x0311` on the
second part once its power stage follows, `SYSCTRL 0x32c0` (out of power-down),
and the kernel's 1 kHz tone - `usb-ring.py tdm tone on` - was heard on the
speaker. Widths are 32, 64 or 128 bits/frame (`tdm bits N`); 64 and 128 both
fail on this unit. `0541` makes the boot path use 32 in both branches, which
is also what `AUDIO_SOFT_BITS` already defaulted to before `0540` overrode it.

**The two TDM masters cannot share the pins (measured 2026-12-04).** With the
VirtualAudio route live (11 devices, and the client setting `'sOut'` to our
Speaker: `sOut before 0 id 49 set 77 -> 0 after 77`) the HAL starts IO
(`client: start io`) and streams (`client: write 1024 frames`,
`audio node: PCM 256 frames`). The APM probe configures the DSP TDM sink and
drives those pins, so `0539` (`adspnograph=1`) keeps the DSP, GLINK and
`/dev/mondrian-audio` up but skips the graph, leaving the pins to `adspsoft`
while `adspsoftpcm` hands the HAL's frames to it.

**The aggregate is the object that plays (measured 2026-12-04).**
`tools/mondrian-audio-aggregate.c` builds an aggregate over `Speaker`, sets it
as both `'dOut'` and `'sOut'`, and starts an IOProc on it: `ioproc -> 0`,
`start -> 0`, then `Speaker starts (writer thread runs)`, `write 1024 frames`
four times and `143360 frames to the kernel, 0 dropped` in 2.98 s. A plain
`AudioQueue` on the plug-in device still fails (below), so the aggregate is the
client, and with `'sOut'` on it a system sound should follow the same path.

**The aggregate reaches the speaker on the DSP path (measured 2026-12-04).**
With `0561`-`0563` and `adspkeepgraph=1`, the aggregate client created its
device (`agg=108`), set `'dOut'` and `'sOut'`, started its IOProc
(`ioproc -> 0`, `start -> 0`) and the kernel logged `audio node: PCM 256
frames`; both amplifiers read `SYSST 0x0311` and the tone was heard. The client
is not in a stock root, so the boot's `mondrianaudio=1` hook prefers the
aggregate when present and spawns it in `hold` mode 25 s into every SpringBoard
only when `/private/var/vm/mondrian-audio-hold` exists (measured 2026-12-18:
without the marker the aggregate is not spawned; see the idle-cost note above);
`tools/wsl/install-audio-clients.sh` builds both clients, installs them at
`/private/var/vm` and verifies the Mach-O magic with `rf`. Measured: the hook
spawned it (`holding aggregate 108`), a tap on a Spotlight key produced
`audio node: PCM 256 frames` and both amplifiers restarted at `0x0311`/-24 dB.

**Measured 2026-12-10: the WAV plays through the DSP.** With the kind-1 dsc
patch, the HAL as its own `MondrianAudio.driver`, `adsp.mbn` and the VAD
parked, the file player's aggregate answers `start -> 0`, writes 369465 frames
(7.7 s at 48 kHz) with peak 22297, and the kernel logs
`audio node: PCM 256 frames peak 32768` with both AW88261 at `0x0311`/-24 dB.
The hook spawns the same binary at `/private/var/vm/mondrian-audio-aggregate`
with `hold`; its hold fallback plays `/private/var/vm/mondrian-sample.wav` once
and exits. The system-sound VAD route is the separate configuration above.

**A file mode is built (2026-12-10; device proof pending).**
`tools/mondrian-audio-aggregate.c` takes `play PATH`: a RIFF/WAVE PCM16 file,
mono or stereo at any rate, resampled to the 48000 Hz S16 stereo the plug-in's
`Speaker` publishes and rendered by the aggregate's own IOProc. Install it under
a new name (`mondrian-audio-file`), because overwriting the held aggregate
truncates a mapped binary, and request it through the run watcher:

    /private/var/vm/mondrian-audio-file play /private/var/vm/mondrian-sample.wav

The ring answers `MONDRIAN AGG: wav <rate> Hz <ch> ch 16 bit, <n> frames ->
<m> at 48000` and `played <m> frames, peak <p>`; the kernel follows with the
`0563` amp restart and `audio node: PCM ... peak`. A 44.1 kHz file handed over
unchanged plays 8.8 % fast.
The `AudioServicesPlaySystemSound` probe from `mondrian-audio-play sysonly`
produces no frames in a spawned process (no session). Later controlled probes
on 2026-12-12 (system sound 1104 and real key taps) also produced no
`start io`, so system sounds are not routed yet (see the top of this file).
While no client writes, the keep-graph loop still re-queues the eight periods
every ~80 ms (the GLINK load noted above) and the idle thread powers the pair
down, so it is quiet but not idle.

**A keyboard click is -38 dBFS; the amplifier's stock -24 dB is the audible
floor (measured 2026-12-04).** `0564` logs `mas_peak_in`: a Spotlight key click
reads `peak 403` of 32768. At the stock -24 dB it is a quiet click; at -30 dB
it is inaudible. Do not lower the amplifier's fixed gain to make media
quieter - it mutes system sounds before media. Media volume is iOS's, and the
ringer volume is the one the keyboard click follows.

**The media volume is set with `vol`, not the amplifier (measured 2026-12-04).**
`mondrian-audio-play vol 0.5` calls `AVSystemController`'s
`setVolumeTo:forCategory:` with `"Audio/Video"` and answers `0.50 -> 1 now
0.50`. The ringer category is separate, so a keyboard click keeps its level
while media plays at half; the amplifier stays at the stock -24 dB.

**The CPU frame is the limit on quality, not the route (measured 2026-12-04).**
The kernel's frames reach the pair and it locks, but the same PCM sounds
robotic/distorted: the pads are toggled one bit at a time by a busy-wait loop,
so the bit clock carries the scheduler's jitter. Shaping WS the way Philips I2S
wants (`tdm ws 16 1`) makes it slightly better and the pair stays locked
(`0x0311`), but it does not fix it. Clean audio needs a hardware bit clock: the
DSP's own TDM sink (the donor `FoXLinne/UniXNU_marble` opens the AudioReach TDM
device, asks the PRM for the clock and starts the pair after `GRAPH_START`)
rather than this loop.

**A ringtone never reaches the plug-in (measured 2026-12-04).** With a fresh
ring, the aggregate set as both `'dOut'` and `'sOut'` (`default -> 0`,
`sOut -> 0`, `agg=108`) and `Speaker` listed, a ringtone adds **no** `start io`
and no write: mediaserverd does not open the device the system says is
default. A lock-screen sound was heard once in an earlier boot, so the path
works when something opens it; the route layer, not the plug-in, is what is
missing.

**Do not inject the route into mediaserverd.** `0512` (`mondrianmsguard=1`,
`tools/mondrian-audio-route.c` as `/private/var/vm/mondrian-msg-guard.dylib`)
hangs the boot: backboardd never starts (`backboardd(-1)`, 72 processes,
SpringBoard stuck at "lock step stuck"). The arg is out of `tools/boards.py`.

**The DSP frame needs the PRM clock vote, and our request goes unanswered
(measured 2026-12-04).** `0542` gives the DSP path the donor's order: ask the
PRM for clock `0x204` at the frame's bit clock (`48000 x 4 x 32` = 6.144 MHz)
before `GRAPH_PREPARE`, mux the four pads to mi2s2 function 1, keep the graph up
and re-queue the PCM ring instead of the beep pass. With `0543` the pads and the
graph are right - `pads: mi2s2 function` and `start graph status=0` twice - but
`amp start` then answers EIO: without the vote the LPASS has no bit clock for
the pair. The vote itself is never answered: `0545` adds the live
`tdm prm ID [HZ] [PORT]` and every combination tried - ids `0x204`, `0x30c`,
`0x307`, `0x100`..`0x103`, `0x200`..`0x202`, source ports 1 and 2 - times out,
so the DSP is dropping the packet rather than refusing the id. Mainline shows
why: PRM is its own GPR service (`qcom,q6prm`), announced by the ADSP and
opened as a service port, while this port only registers for the APM; the
packet needs that registration, not a different body. The CPU frame stays the
default until a GPR client for the PRM service exists.

**The pair's frame is the stock ACF's four-slot TDM4S, and every donor that
plays uses it (corrected 2026-12-04).** The stock profiles program `I2SCTRL1
0x34e8` (48 kHz, `I2SBCK 64 fs`, `I2SFS 32 bits`) and `I2SCTRL2 0x3020`
(`SLOT_NUM` TDM4S, right channel slot 1): four 32-bit slots at 48 kHz. The
earlier `0x3408`/`0x0010` reading was the start path overwriting those
registers for the CPU frame, not what the ACF contains. A two-slot I2S frame is
not what the pair asks for and the DSP refuses it (`apm speaker config`
status=3); `PARAM_I2S_INTF` belongs to a two-slot I2S sink. The device graph is
the TDM sink `0x0700100E` configured with `PARAM_TDM_INTF 0x0800101B`
(four 32-bit slots, the channels in slots 0 and 1), `PARAM_HW_EP_MF`, the frame
size factor, and the lane mask for SD1/gpio124.

Three AudioReach ports agree. `FoXLinne/UniXNU_marble` (AW88263 on the same
tertiary TDM pads) frames 4x32 at 96 kHz, votes the PRM core and clock `0x204`
at 12.288 MHz, starts the graph and starts the amplifiers only afterwards;
`qiumochen/UniXNU-zizhan` uses the same core-then-clock vote on this SM8475;
`rootstockos/UniXNU-asteroids` runs 2x32 at 48 kHz because its TFA9873s take
two slots, with the same vote order and amplifiers after the graph. The port's
2026-11-27 boot followed the same frame (4x32, `slot_mask 3`, lane 1) and the
pair played.

**The PRM answers, and refuses the vote (measured 2026-12-04).** The ring's
receive log carries the reply with the request's own token, so the service is
reachable from this client: `opcode=0x2001002 kind=6` once (`status=1`) and
`opcode=0x2001007 status=1` for the sweep of clock ids `0x204`/`0x30c`/`0x307`
across 6.1 MHz-48 MHz. `kind=6` is `ArPrmDone`, and the exchange used to wait
for `ArBasicResult`, which is why every vote looked like a timeout; `0548`
reads the real status. So the missing piece is the vote's *content* (what the
waipio PRM accepts for `PARAM_ID_RSC_AUDIO_HW_CLK`), not its routing. Note also
that the kept-graph render loop saturates GLINK (`apm prm clock send failed`
while it runs), so any further vote work belongs on the CPU-path boot, with the
DSP worker idle.

**The PRM is usable: core vote, then clock 0x204 at 256 fs (measured
2026-12-04).** The two-part donor sequence works on this ADSP. `tdm prmcore 1 1`
(`PARAM_HW_CORE 0x08001032`, block 1 = LPASS core macros) answers **status 0**,
and with the core on, `tdm prm` accepts **0x204** (and 0x300/0x301) at
**12.288 MHz** = 256 fs while 0x30c/0x307 and the frame's own bit clock are
refused. Two details cost boots: the answer is `ArPrmDone`, not a basic result
(`0548`), and a vote placed before `GRAPH_PREPARE` makes `GRAPH_START` answer
status=1, so the vote goes **after** the two starts (`0555`). That leaves the
endpoint itself: with the vote in place the pair still reports no clock, and the
device graph only started with the original TDM parameter, which frames four
32-bit slots (128 BCK) - more than the pair's PLL takes (32 or 64 fs). A
two-slot TDM frame and the `PARAM_I2S_INTF` variant both leave
`apm speaker config` at status=3 (invalid parameter), so what is missing is the
correct I2S interface encoding (interface index, SD line, word-clock source) for
this board, not the clock vote.

**The clock vote is not needed with the restored TDM frame (measured
2026-12-04).** `0561` restores the four-slot TDM endpoint and keeps the ACF's
TDM4S interface; the device graph then starts with status 0, both pair PLLs lock
(`0x0011` to `0x0311`) and the HAL's frames reach the speaker. The PRM clock
request is refused (status=1) in that boot - the graph clocks the pads itself -
so the vote is a diagnostic, not a precondition.

**A saved default that outlives its aggregate is a trap (measured
2026-12-04).** iOS had a device named `aggregate` as `'dOut'` even though that
id was not in the published list. `AudioQueueNewOutput` then succeeded and
`AudioQueueStart` answered `-66680` (`kAudioQueueErr_InvalidDevice`) with
everything below looking healthy. Force the default onto the plug-in `Speaker`
and the queue fails earlier, at creation, with `'!ses'` (`561210739`). A client
must therefore check that the saved default is still in
`kAudioHardwarePropertyDevices` before trusting it.

**The amplifier is never started on the DSP path.** `0506` already calls
`mondrian_audio_amp_start()` after the two `GRAPH_START`s, and a boot with
`mondrianaudioprobe=2` now proves the call runs and **fails**:
`aw88261 pair did not start (5)` (EIO), the pair answering that there is no
TDM clock to lock to because the probe's graph closes. The order is not
negotiable (vendor `aw882xx_device_start`, donor hakios: frame first, then
amp), so the amp has to be started where a graph that owns the TDM sink is
still running, or on the first `mas_dev_write()` after one is.

The ADSP chain below is built and was proven end to end on 2026-11-27 through
the DSP, and the DSP now authenticates again (`docs/ADSP_BRINGUP.md`); what is
missing for a sound on iOS is the route from CoreAudio to this device, and the
amp start once a graph plays. Everything below is how the path is built, what
each stage needs and which measurements it answers to.

The ADSP chain is implemented (`mondrianadsp=1`): the worker reads the joined
`/private/var/vm/adsp.mbn` (`tools/adsp-image.py` joins the stock `adsp.mdt`
and `adsp.bNN`), maps the APPS-ADSP windows, puts the `master-kernel` outbound
SMP2P item and its LPASS doorbell in before the load because the ADSP looks for
it at boot, and calls PAS1: `init_image`, `mem_setup`, the ELF segment copies
and `auth_and_reset`. Measured 2026-11-27: every call returned 0 and the
`slave-kernel` SMP2P entry answered `0x6` (READY | HANDOVER, the donor's bits 1
and 2) two milliseconds after the reset; that boot pushed the firmware over the
ring after the root was up. Every boot since, with the worker at `bsd_init`,
fails `auth_and_reset`, and the status it reads is the hypervisor's, not the
TZ's: `docs/ADSP_BRINGUP.md` is the home for that call and its measured
refusals, `docs/SECURE_WORLD.md` for the world behind it, and the sequence that
reproduces 2026-11-27 is the one to repeat. None of
that touches the graph above the DSP, which stays proven and is described
below.

The standard `tools/boards.py` line has no `mondrianadsp` and only eight bytes
of headroom. The audio test boots with a trimmed override: drop `battfix=`,
`wlan.debug.generate-mac` and the `mondrianwifi*` arguments, add
`mondrianadsp=1`, and let `image.sh` stamp `mondriantime` (558 bytes). Without
the argument the image reaches SpringBoard and runs no ADSP worker.

The AOP's QMP `load_state` (`{class: image, res: load_state, name: adsp, val:
on}`) and the RPMh votes go in before PAS, as the donor does (patch `0520`):
the AOP owns the LPASS power island and the worker's `bsd_init` slot is before
the GPU's attach votes the rails. Measured 2026-11-30: the AOP takes the
message on the first try (`left=0x0` in 12-14 ms) and the GPU's `rpmh batch
4` precedes the PAS calls, yet `auth_and_reset` still answers `0xffcfffb9`.
CX/MX alone are not the ADSP's supply: the node names
`power-domains = <&rpmhpd RPMHPD_LCX>, <&rpmhpd RPMHPD_LMX>`, so `0524` votes
`lcx.lvl` and `lmx.lvl` at their cmd-db table maximum too.

**The firmware, without Windows (2026-11-30).** The stock ROM is not needed to
get `adsp.mbn`: the phone's own `modem_b` partition carries the images in a
FAT16 volume. Patch `0519` exposes it read-only as `/dev/rufsmodem0` (the stock
GPT pads names with spaces, and the firmware lives on a LUN other than the one
carrying userdata, so the search trims the padding and walks LUN 0..7 with the
LUN in the CDB). `tools/usb-ring.py blkdump /dev/rufsmodem0 modem.img 0x17C00000`
pulls the 380 MiB with sector-aligned `rf` reads (physio truncates the offset to
512 bytes, so an unaligned request shifts the image), `mtools` copies
`image/adsp.mdt` and `image/adsp.bNN` out of the FAT, `tools/adsp-image.py`
joins them, and the file goes into the root image at
`/private/var/vm/adsp.mbn` before the flash.

The `modem_b` image (the 2026-03-11 build) is not accepted as it stands:
`init_image` and `mem_setup` answer 0 but `auth_and_reset` returns transport
`0xffcfffb9` (`rc=0` is the SMC wrapper's return, not the PAS status; the
worker used to treat that as success and return without a word). `modem_a`
carries the older 2025-10-24 build. Both are kept on the host, not in git.

The `0xffcfffb9` is not a lost call: it is the raw negative `x0` the earlier
SMC wrapper returned, `-0x300047`, and `shutdown` on the same boot answered
`0xffcfffb8` (`-0x300048`). Both are QHEE's codes and neither is a TZ verdict
(`docs/ADSP_BRINGUP.md` decodes them). Measured
2026-11-30 on a `modem_a` root: the older 2025-10-24 image answers exactly
the same pair (`init_image`/`mem_setup` 0, `auth_and_reset` `0xffcfffb9`,
`shutdown` `0xffcfffb8`), so the refusal is not the difference between these
two Xiaomi builds. The preconditions
`0520` adds are measured insufficient on their own: `qmp load_state adsp
left=0x0 after 14 ms` (the AOP takes it), and the GPU's `rpmh batch 4` has
already voted cx/mx/mxc when the worker runs. Patch `0521` therefore drops
the retry ladder (its two 15 s `delay()` spins cost the UI and never helped)
and, on the failure, sweeps `PAS_IS_SUPPORTED` over the ids this SoC uses.
The answer is the SMC status, not the payload: supported ids answer transport
0 and every other id answers `0xFFCFFFC0`. Measured 2026-11-30: **1**, 4, 9,
12, 13, 14 and 15 are supported, so PAS1 is the ADSP's id (mainline's
`sm8450-adsp-pas` uses `sm8350_adsp_resource`, pas_id 1) and the id was never
the problem. The TZ's own diag area is **not** a readable source: its IMEM
pointer (`0x14696000`) kills the boot before USB when mapped and read from the
AP, so the worker no longer touches it.

The image itself verifies: its hash segment is MBN v7 (`sw_id` 4 = LPA QDSP6,
26 SHA-384 entries over `filesz`), and recomputing those hashes from
`adsp.mdt` + `adsp.bNN` matches every entry, so the worker's byte-exact copy to
`base + (paddr - min)` is not a hash mismatch. What the worker was **not**
doing is voting the supplies that node names: `power-domains = <&rpmhpd
RPMHPD_LCX>, <&rpmhpd RPMHPD_LMX>`. `0524` votes `lcx.lvl` and `lmx.lvl` at
their cmd-db table maximum next to `cx`/`mx`/`mxc`. Measured 2026-11-30 with
all five written: the status stays `0x300047`, so the power domains are not
the gate. Read that boot with the next fix in mind: the votes were going to a
SLEEP TCS at the time (`0529`), so the rails never moved. `0529` writes the
ACTIVE TCS and `0528` the corner index, and the status is still `0x300047`
(the per-command `0x10101` is a normal completion, `NOTES.md`).

With the id, the hashes, the AOP vote and the supplies all checked, the
**image version** was the next test. Four retail builds now: the phone's 2025-10 and 2026-03, the newest China
`OS3.0.8.0.VMNCNXM` (2026-06, `NON-HLOS.bin`, 23,605,672 B joined) and MIUI 14
Global `V14.0.4.0.TMNMIXM` (2023-04, 23,347,624 B), each with its SHA-384
table verified. All four answer `0xffcfffb9`. The image class and its
version are therefore not the gate either.

What is left is **when** the worker runs. The 2026-11-27 boot that
authenticated loaded `adsp.mbn` after the root was up (it was pushed over
the ring); every boot since loads it at `bsd_init`. `0525` adds
`adspdelay=N`, which holds the worker N seconds before the firmware parse
and gives the pre-PAS `PAS_SHUTDOWN` 500 ms to complete. One boot with
`adspdelay=120` separates a boot-state refusal (the bootloader's charger
image still owning PAS1) from everything else. `adspcorrupt=1` flips one
byte of the first segment's copy: a different TZ status names the segment
hash check as the failing step, the same status puts the refusal before the
comparison.

Measured 2026-11-30: `adspdelay=120` answers `0xffcfffb9` like the immediate
boot (timing is not the gate), and `adspcorrupt=1` (`flipped carveout+0x0`)
answers the **same** status, so the refusal happens before the segment hashes
are compared. The first check after the state machine is the region the
segments fall in: `0526` adds `adspatpaddr=1`, which sets `mem_setup` and the
copy base to the image's own `p_paddr` base (`0x86300000`) instead of the DT's
`adsp_region` (`0x9fd00000`). Measured 2026-11-30: `adspatpaddr=1` answers
`0xffcfffb9` too, so the placement is not it either.

Every boot since 2026-11-27 added a step the working boot did not have (rail
votes, the AOP QMP `load_state`, the pre-PAS shutdown, the support sweep).
`0527` adds `adspbare=1`, which restores exactly the 27 sequence
(`init_image`, `mem_setup`, the copies, `auth_and_reset`) with the June
image still in the root, so the additions and the image are separated by one
boot. `adsprails=1`, `adspqmp=1` and `adspshutdown=1` add one of those steps
back at a time, so the additions are bisected over boots instead of builds.

Measured 2026-11-30: the bare 27 sequence answers `0xffcfffb9` like the full
one, and so does a **cold boot** (the ring's `poweroff`, then Power + Volume
Down into fastboot): the block's state across warm resets is not it either.
Every variable that can be changed from the AP has now been measured; the
secure world behind the call, its images and the way they were read are in
`docs/SECURE_WORLD.md`, and the PAS half in `docs/ADSP_BRINGUP.md`.

The decompilation of `tz_b` names the TZ's half of the PAS path.
`FUN_1c06020c` is the auth wrapper and
negates the handler's status, so a TZ status `0x3000NN` would reach the AP as
`x0 = -0x3000NN`. `FUN_1c05e6b8` is `auth_and_reset`: it checks the DEVCFG
load region (`FUN_1c05e1f0`), powers the subsystem (`FUN_1c05ea48`), verifies
the segment hashes (`FUN_1c05fe0c` -> `FUN_1c05f34c` -> `FUN_1c05f178`) and
releases the reset. `FUN_1c05e4ec` is the init that sets the descriptor state
to 1, `FUN_1c05e108`/`FUN_1c05e1f0` set it to 2, and `FUN_1c05e3c4` (shutdown
and the failure path) clears it. The handler returns `0x300015/16`
(state/overlap), `0x300013` (power callback), `0x30003b/3c` (clocks) or a hash
status. It is the TZ's half only: the constant scan of the whole image finds
none of the codes the AP actually reads for PAS1, so none of them is a TZ
verdict (`docs/SECURE_WORLD.md`).

`FUN_1c05ea48` is where a refusal that precedes the hashes lands.
`FUN_1c05fb6c` is its generic half: it builds an SMC whose payload is a **vmid
list the TZ computes itself** (`3` and `1` for the two directions, each entry
tagged `7`) and answers `0x30003c` if that call fails, or `0x300013` through the
callback at descriptor `+0x488`. The AP never names those vmids, which is why
no AP-side argument moves the code and why a bridge the AP can create (its own
vmid 3, or 4 refused with `0x5c`) cannot stand in for it. The TZ's statistics
region, `tz_stat_region` at `0xe8800000`, is referenced six times in `tz_b` but
is not readable from the AP: the first read stalls the USB command thread and
only the hardware buttons bring the phone back (`NOTES.md`), so the TZ's own
verdict stays out of reach too.

Measured 2026-12-01, every probe in one boot: the baseline `auth_and_reset`
answers `0x300047`, a second identical auth answers **`0x300017`**, `auth` on
PAS4 and PAS9 answers `0x300017`, and the unsupported PAS2 answers `0x300047`
again. Measured 2026-12-01 with `adspx` (patch `0528`): an auth before
`init_image` answers `0x300017` (the front end sees state 0), and the auth
after `init_image`+`mem_setup` answers `0x300047`; re-running `init_image`
and `mem_setup` after that failure and authenticating again answers
`0x300047` again, so the state machine does run and the refusal is
deterministic, not a half-built state.

The two codes come from different hands. `0x300017` is QHEE's front-end state
answer (the state is 0 before `init_image` and again after an auth has run),
and `0x300047` is QHEE's auth-and-reset step, whose TZ reason is discarded -
which is why no branch of the decompiled TZ handler returns `0x300047`. PAS9
(Venus) authenticates on the same TZ with the same init/mem/auth sequence
(`mondrian_venus.c`), so image verification and the PAS framework do work for
another subsystem: the open part is specific to the DSP's own bring-up
(`docs/ADSP_BRINGUP.md`).

The 2026 generic PAS service names the next gate: before `auth_and_reset` it
creates a shared-memory bridge over the firmware memory
(`qcom_tzmem_shm_bridge_create`, SCM `SVC_MP 0x1e`), because a newer TZ cannot
read a subsystem's carveout while authenticating. That bridge is a dead end
here, and the measured table of nine boots that proves it is in
`docs/ADSP_BRINGUP.md`: this TZ enables and creates the bridge over
`0x9fd00000`+`0x3100000` (status 0, handle returned) and `auth_and_reset` moves
from `0x300047` to `0x300044`, but `0x300044` is QHEE's own map failing before
the TZ is ever called. The hunt did find two real bugs on the way: the rail
votes were written to a SLEEP TCS and a level resource takes a corner index,
not a level value (`0528`, `0529`; the rules are in `NOTES.md`).

`init_image` is what validates the image, and it fails honestly: a flipped
byte in the metadata's hash table answers `0x300045`, which is QHEE's image
step, while the clean image answers 0. A corrupted segment leaves
`auth_and_reset`'s `0x300044` unchanged, which is what a status emitted before
the TZ call has to do - no bridged boot compares a hash, so that pair says
nothing about the segments.

**The CPU can clock the TDM line itself (measured 2026-12-01).** The three
TDM pads live in the TLMM, not in the LPASS island, so they answer while the
DSP is down: `adspbb=1` muxes sck (gpio121) to GPIO at 16 mA and toggles its
`IN_OUT` bit in a loop, and the loop reaches about **73 M edges/s** (200,000
edges in 1,071,015 ticks of the 389,659,632 Hz timebase - the value
`ml_get_timebase` returns here, not the 400 MHz the compiled default assumed).
A 48 kHz frame of four 32-bit slots needs 6.144 MHz of bit clock, 12.3 M
edges/s, so the CPU has about six times the headroom it needs to be the
bit-clock master for the AW88261 pair. That is the DSP-free path to sound: the
pads and the amps are reachable, and only the DSP's graph is missing. The cost
is that the frame has to be written by hand; period jitter is not the gate,
because at 3.072 MHz a half period is about 63 ticks.

**The DSP-free path, and how to drive it live (measured 2026-12-01).** With
the LPASS unreachable, the CPU can be the bit-clock master: `tools/usb-ring.py
tdm on|off|bits 64|128`, `tdm pcm` (frames in, consumed and dropped) and
`tdm pcm test N` (N seconds of a 440 Hz square at -24 dB injected into the
ring the HAL writes, so the consumer can be heard and counted without an app;
measured 2026-12-02 with both parts at `0x0311`: `in 96000 out 96000 drop 0`,
two seconds at 48 kHz, and the thread's own rate 49,724 frames/s)
and `tdm tone on|off` (the kernel's 1 kHz square, off by default: the thread
plays silence when the ring is empty, so nothing hums after a start) start,
stop or re-time the frame on sck (gpio121),
ws (gpio123) and both data pads, and `amp start|stop|rd ADDR REG|wr ADDR REG
VALUE` reaches the AW88261 pair through the bit-banged I2C, so an amplifier
register experiment costs a line instead of a build and a RAM boot. The pads
toggle (`sck high 2044 edges 1018` over 4000 reads at 3.072 MHz) and the pair
is alive: `amp rd 0x34 0x01` answers, `sysctrl 0x73c2` shows PWDN cleared,
`vbat`/`pvdd` read `0x263` (about 3.6 V), and stopping the clock flips SYSST to
`0x0020` (NOCLKS), so the part does see the frame. Its PLL does lock, but only to the
frame below: with `I2SCTRL1 0x00e8`, a 50 % word clock or the CCO mux divided
it answers `0x0000`. The vendor's DT and the profile disagree about that frame and both are
covered: every `qcom,msm-dai-tdm-*` node declares
`qcom,msm-cpudai-tdm-clk-rate = 0x177000` (1.536 MHz, 32 fs at 48 kHz) with
`sync-mode = 1` (a one-bit pulse), `invert-sync = 1`, `data-delay = 1` and
`clk-internal = 1`, while the profile's `I2SCTRL2 = 0x3020` asks for four
32-bit slots, i.e. 6.144 MHz. The generator takes both (32/64/128-bit frames,
word-select pulses from one bit to the full half frame in either polarity,
`tdm ws HIGH INVERT`), and the profile's real `I2SCTRL1` (`0x34e8`/`0x38e8`,
whose bits 10, 12 and 13 the port had been clearing by writing the register
whole) and `SYSCTRL = 0x32c0` are now restored instead of overwritten. About
two hundred earlier combinations - those frames, 32/48/64 fs, 16/20/24/32-bit
words, Philips/MSB/LSB justification and both bit-clock polarities - raised
nothing, but every one of them forced the CCO mux divided and never matched the
frame width to `I2SSR`; the matrix below is the one that locks.

The chip's datasheet (AW88261FCR V1.5, 46 pages, from octopart) settles what
the ports' sources did not: `BCK = fs x slot length x slot count`, `I2SBCK`
encodes the SLOT LENGTH (32 fs = 16 bits, 48 = 24, 64 = 32), `I2SCTRL2.SLOT_NUM`
the slot count (0 = I2S, 3 = TDM4s), `SYSCTRL.IPLL` the PLL reference (0 = BCK,
1 = WCK), `SYSCTRL.I2SEN` the interface enable, and `SYSST` bit 4 `CLKS` reads
0 when "at least one clock is not stable" while bit 5 `NOCLKS` reads 0 when the
PLL's reference is available. `0x0000` therefore means the reference arrives and
the PLL does not stabilise, not "everything but the PLL".

**It locks, and the class D switches (measured 2026-12-01).** The working
configuration is two 32-bit slots at 48 kHz with a **one-bit sync pulse**
(`tdm bits 64`, `tdm ws 1`), `I2SCTRL1 = 0x34e8`, `I2SCTRL2 = 0x0010` (I2S, right
channel from slot 1), `I2SCTRL3 = 0x00f6`, `PLLCTRL1` with `CCO_MUX` in
**bypass** and `SYSCTRL = 0x32c0`. With `PWDN` clear the part answers
`SYSST 0x0011` (PLLS and CLKS); with `AMPPD` clear as well it answers `0x0311`
(SWS and BSTS, the class D switching). The start path reaches that state for
both parts at boot, and through `tools/amp-pll-sweep.py` on the same frame.
What never locked in that session was a 50 % word clock (`tdm ws 16`/`32`), so
the pulse is what the working frame uses - the vendor DT's `sync-mode = 1`.
The donor that runs this same amplifier (`oosexgang/hakios-xnu-kernel`,
`drivers/board/sound.c`) states its machine driver runs 48 kHz x 32 bits x 2
slots = 3.072 MHz with `sync mode 0`, `invert sync 1`, `data delay 1` and the
amps at slots 1 and 0, so the DT's 1.536 MHz is not what a working driver runs
either.

Three traps come with it, all measured in the same session and all of them cost
a boot when ignored:

- **A failed power-up leaves the part latched, and only the reset pin clears
  it.** After the first attempt that drops to `0x0000`, no frame, divider or
  `CCO_MUX` setting locks again - measured over thirteen integer divisors in
  one boot, none of them locked, while the boot's own first start had locked
  4/4. The I2C soft reset (`0x55aa` into register 0) plus the profile does
  **not** restore it; the reset-GPIO pulse that `audio_amp_prepare` does at
  boot does. So a live register experiment gets one start per boot, and
  `audio_amp_reprepare` is not a substitute for pulsing GPIO1/3.
- **The interface must be programmed with `PWDN` already clear**, which is why
  the start path writes `I2SCTRL1`/`I2SCTRL2`/`PLLCTRL1` from its failure path,
  not from the prepare.
- **The supply is not the gate, and there is no rail to vote.** The
  amplifier's `0x21` read `0x2f0` (4.43 V) in the boots where both parts locked
  and `0x263` (3.60 V) in the ones where nothing did, which looked like a
  supply fault. It is not: the datasheet's own electrical characteristics are
  measured at `VVBAT = 3.6 V` and its operating range is 3.0-5.5 V, and `0304`
  records that the difference is the charger - the charger sits behind the ADSP
  and a pack on it reads 4.42 V - so the two groups differ in the charger's
  phase, not in a broken rail. The DT declares no `vdd-supply` for the pair
  either, so there is nothing to vote. Look at the clock's edges or the data
  framing instead, not at power.
- **The clock was 39 times too slow, and that was the whole gate (found and
  fixed 2026-12-02).** `ml_get_timebase()` returns the timebase *count*, not
  the frequency (`NOTES.md`), and the probe used it as Hz: the half period was
  divided by a tick count in the hundreds of millions, so the pair saw about
  78 kHz where its configuration (48 kHz, 64 fs) expects 3.072 MHz, and the
  "1 kHz" tone ran at 50 Hz. With `MONDRIAN_TIMEBASE_HZ` (the ADT's
  19,200,000) the frame is exactly 3.072 MHz and the start succeeds on the
  first attempt: `amp start 0`, `status 0x0011, PLL locked` for both parts,
  `status 0x0311 after amplifier on`, and one part unmuted at -24 dB reporting
  `amplifier switching`. `SWS` (bit 8) alternates with the tone's halves
  (`0x0311`/`0x0211`/`0x0011` across reads), which is the class D following the
  signal - so the software clock was never the limit; the arithmetic was.
  The frame is the vendor DT's 1.536 MHz one (two 16-bit slots, `tdm bits 32`,
  `I2SCTRL1 = 0x3408`): at 3.072 MHz the loop sat at the edge of what the MMIO
  stores allow, and two `tdm pcm` reads two seconds apart now show **~49,700
  frames per second**, which is the 48 kHz it is built for.
- **The class D only stays up for about half a second.** With the PLL locked,
  `AMPPD` cleared reaches `0x0311` for roughly 0.5 s and then the part falls
  back to `0x0000` with no fault bit set and `SYSCTRL` still `0x73c0`. That is
  the open item: the profile volume is 0 dB (a half-scale square at full
  volume), and the start path now unmutes at -24 dB and leaves a running part
  running.

## The HAL's frames need a client, and the root has none

`tools/mondrian-audio-play.c` is the media client: it makes the HAL device whose
uid is Speaker the default output, starts an AudioQueue and runs three seconds,
and it logs every step to `/private/var/vm/audio-play.log` because its stdout
(`/dev/console`) shows nothing on this port. Measured 2026-12-02, it never ran,
and the two ways to start it are both closed from the ring:

- **The UI hook is not on the root, and `/usr` cannot take it at run time.**
  `DYLD_INSERT_LIBRARIES` named `/usr/libexec/mondrian-ui-hook.dylib` (`0106`)
  and the file did not exist. A 337 KB `wfile` there reports success and then
  `rf` answers `-2`: `/usr` is on the signed system volume, while the same
  upload to `/private/var/vm` sticks. `0531` therefore points the injection at
  `/private/var/vm/mondrian-ui-hook.dylib`, the place the poster hook (`0223`)
  already uses. The hook now also **builds with Xcode 27's SDK** (the hand
  written `xpc` block is behind `__has_include`, and the one function the SDK
  marks unavailable is reached through a `weak_import` alias), so the host can
  rebuild and drop it without the CI or a root flash. Measured 2026-12-02: the injected dylib **does** run with `0531` and the mask
  `3334` (bits 1 and 2 = backboardd and SpringBoard; `3338` drops both) - the
  ring shows `MONDRIAN RUN: /private/var/vm/mondrian-audio-play pid 260 rc 0
  errno 0`. It only runs if the dylib is built **without** this port's new
  audio client; with that code linked, the hook produced nothing, so the build
  that gets installed is the plain one and the client is spawned, not linked.
  The client is the next blocker, and it is now visible. Its log goes to
  `/private/var/mobile/Library/Logs/audio-play.log` (the client runs as mobile;
  `/private/var/vm` is root's) and a signal handler appends the faulting
  backtrace there. Measured 2026-12-02: with `dyld` also loading the hook into
  the spawned child, the client died with SIGTRAP; the hook now returns at once
  outside containermanagerd/backboardd/SpringBoard, and the client gets to
  `CoreAudio loaded` and `5 devices, speaker=41` before a SIGSEGV at
  `main+2448` inside Foundation - the CFString read of a device property. So
  the HAL is there and the Speaker device exists (id 41); what breaks is the
  tool's own property/CFString handling. Fix that (check the read's status and
  that the object is a CFString before `CFStringGetCString`, and log the
  property id) and the next run should set the default output and start the
  queue, which is what makes the plug-in drain to `/dev/mondrian-audio`.
- **launchd ignores `/Library/LaunchDaemons`.** A job written there, with
  `RunAtLoad` and `sh -c 'chmod +x ...; ...'`, is not started; only the system's
  own daemons are.

So the last link is a root/tooling change, not a boot: install the hook (or a
properly registered daemon) into the root image and the client will write into
`/dev/mondrian-audio`, which the kernel already routes to the soft ring when the
DSP's ring does not exist.

**iOS audio reaches the speaker (measured 2026-12-02).** With the run watcher
fixed to load from `/private/var/vm` (`0531`) and the client spawned with the
Speaker device id, the **aggregate** route is the one that plays:
`mondrian-audio-aggregate hold` ran, exited 0, and `tdm pcm` read
`in 142084 out 142084 drop 1276` - about three seconds of the HAL's own PCM at
48 kHz, consumed by the clock thread while the pair was at `0x0311`. The raw
plug-in device cannot start an AudioQueue: `aq_start` answers `-66680`
(`kAudioQueueErr_InvalidDevice`, from `AudioToolbox/AudioQueue.h`), which is why
the aggregate is the client.
What is **not** yet shown: the HAL's tone heard (the user has only heard the
kernel's own square) and a *system* sound writing frames - both need the client
to run on demand, and the hook's run watcher is unreliable: it fired once in
some boots and not at all in others (three distinct arms in one boot produced no
run), it fires at most once per SpringBoard start, and it ignores a command
identical to the one it last saw, which the file's persistence makes easy to
hit. `mondrianaudio=1` is the reliable trigger instead (measured 2026-12-02):
the hook spawns `/private/var/vm/mondrian-audio-play` 25 s into SpringBoard and
the ring shows `MONDRIAN AUDIO CLIENT: spawning ... pid N rc 0 errno 0`. It
spawns rather than links CoreAudio into the dylib, because a linked client left
the hook inert.

The whole chain is therefore proven end to end on iOS without the DSP:
CoreAudio -> the plug-in's writer -> `/dev/mondrian-audio` -> the soft ring ->
the soft-TDM frame -> the AW88261 pair -> the speaker.

**The node exists only with the ADSP started (measured 2026-12-02).** `0509`
creates `/dev/mondrian-audio` from `mondrian_adsp_start()`, so a boot without
`mondrianadsp=1` has no node and the plug-in logs
`/dev/mondrian-audio: No such file or directory: the Speaker output is dropped`
while everything above it looks healthy (device list, default output, queue
created). Carry `mondrianadsp=1` with `mondrianaudio=1` in
`tools/boards.py`; `/private/var/vm/adsp.mbn` must be on the root (the first
bytes are `7f 45 4c 46`).

**The frame needs the audio probe, not just the ADSP (measured 2026-12-03).**
`mondrian_audio_soft_start()` answers `2` (ENOENT) until the probe has mapped
the pads and brought the AW88261 pair up, and the probe only runs with
`mondrianaudioprobe=2` in the boot line. Without it the soft-TDM thread never
exists: the HAL writes into the node, `tdm pcm` shows `in` frozen with `out 0`
and `drop` growing, and `tdm tone on` answers but stays silent. The audio probe
takes seconds at boot (bit-banged I2C), so the frame starts late.

**What a sessionless client can and cannot do (measured 2026-12-02, both args
in the line).** With the node up, `tools/mondrian-audio-play.c` set the default
output to `Speaker` (`default set=0 read=41`), created the queue and enqueued
three buffers, and stopped at the same wall as 2026-11-30: `ioproc -> 'unop'`
and `aq_start -> -66680`. Two more answers point at the session layer, not at
the plug-in:

- `AudioComponentFindNext('auou','ahal','appl')` returns NULL in this process
  (`auhal comp 0x0`), so an app-style HALOutput unit cannot even be built.
- `AudioServicesPlaySystemSound(1104)` returns without error and produces no
  frames, with `Speaker` or with the aggregate as the default output.

So the plug-in, the node and the soft ring all work (an aggregate IOProc writes
PCM: `in 4096`, `PCM 256 frames`), and what was missing is the iOS audio session
that gives a client its route. `VirtualAudio` is that layer; it was restored
on 2026-12-18 (top section) and AudioQueue now reaches its virtual device.

**Video audio reaches the missing VAD (measured 2026-12-18).** Safari playing
a 1080p HEVC+AAC MP4 crashes `mediaserverd` (`sig 11`, `far 0`) when play
starts. The unslid backtrace (`slide 0xc8e4000`) is
`AQTapIONode::AQTapIONode(AQMEIO_Binding const&, AudioTapSpecifier const&)+0xf8`
through `AQMEIOManager_FindIOUnit()` and `AQMEIO_HAL::Init()`: `Init` calls
`AQMEIO_HAL::DeviceForUID` with `VirtualAudioDevice_Default` (or
`Siri.aggregate` on the feature branch), finds neither, returns an error and
leaves the `shared_ptr<AQMEIO_Interface>` at `this+0x58` null, which the
constructor dereferences at `+0x1c` of `pc` (`ldr x8, [x0]`). This root parks
Apple's plug-in at `/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin`
(its `Info.plist` reads `bplist00`); the active HAL folder has only
`MondrianAudio.driver`. Holding an aggregate with `mondrian-audio-aggregate
hold` (which sets `dOut`/`sOut` to `com.mondrian.aggregate`) does not supply
that device and does not avoid the crash. An unmuted AVPlayer process
(`avplay-audio`) does not reach the crash but stalls at `item=0.00`, `rate 0.0`
with one poster frame and no `mediaserverd` crash: audio playback never starts.
The same AudioQueue output path is what system sound 1104 and app media need,
so restoring the VirtualAudio/IOAudio2 route (Phase 3.3) is the prerequisite
for video with audio; the Venus path is not involved.

**The session API is not the gate (measured 2026-12-02).** The client called the
C audio-session entry points before opening the queue and both answered 0
(`AudioSessionInitialize -> 0`, `AudioSessionSetActive(1) -> 0`), with the
queue's sample rate at the device's 48 kHz; `aq_start` still answered `-66680`.
So a client cannot be fixed from its own side by activating a session.

**VirtualAudio active makes the USB gadget flap (measured 2026-12-03).** With
`VirtualAudio.plugin` in `/Library/Audio/Plug-Ins/HAL` the phone's CDC device
disconnects and reconnects continuously in iOS (Windows plays the USB sound
over and over, the device appears for less than a second, and no ring answer
survives), while fastboot on the same cable is stable. Deleting
`VirtualAudio.plugin/Info.plist` and `VirtualAudio.plugin/VirtualAudio` makes
the link steady again: five consecutive `pos` reads, the ring advancing, no
reconnect. So the routing layer is parked for a reason beyond the old crash,
and `0532` must not be used until the flap is understood; the port runs with
VAD off.

**VirtualAudio cannot be restored from userland; a root daemon can
(measured 2026-12-02/03).** The root tweaks parked it at
`/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin` (its `Info.plist`
still reads `bplist00`), and the HAL only scans `/Library/Audio/Plug-Ins/HAL`.
A `rename()` from a process the hook spawns answers `-1` with `errno 13`
(EACCES), because those processes run as mobile. `0532` injects
`/private/var/vm/mondrian-vad.dylib` at exec into the daemon named by
`mondrianvad=<name>` (default `powerd`), whose constructor does the rename; the
dylib is built by `tools/build-mondrian-vad-restore.sh` and carries no libc
calls beyond `rename`, so it fits the control channel. Measured 2026-12-03 with
`mondrianvad=powerd`: the path answers `bplist00` from the first seconds of the
boot, the client's own rename then fails `errno 2` (nothing left to move) and
CoreAudio lists **10 devices** instead of 5.

**The CPU-clocked TDM frame breaks the USB gadget (measured 2026-12-03, with a
confound).** A boot with `adspsoft=1` (which is what actually starts the frame:
the probe alone does not) never enumerated: Windows saw the CDC device flap and
no ring answer survived. `audio_soft_wait_half()` in
`mondrian_audio_probe.c` is a busy-wait on `cntvct_el0` at the bit clock (about
12 M iterations/s per active bit), so the frame thread keeps a core and starves
the gadget's workloop. The same flapping appeared with `VirtualAudio` loaded
(mediaserverd in a crash loop), so the common cause looked like load. **That
conclusion is confounded**: the same flap happened with audio, the ADSP and the
whole root off, and its real cause was `0480`'s PHY guard skipping
`eusb2_init()` on every cold boot (`NOTES.md`, "USB, both directions"; `0536`
fixes it). Re-measured 2026-12-18 with VAD live and `0536` in the kernel: the
USB ring stayed up across the diagnostic and daily boots, so the flap does not
recur on the current root.

**Measured 2026-12-03, with VirtualAudio live and the HAL publishing
PuffinOutput:** CoreAudio lists 11 devices, including `PuffinOutput` (the UID
VAD's factory knows), `VirtualAudioDevice_Default`, `VirtualAudioDevice_Actuator`
and three `VAD Aggregate Device`s (`VAD [vdef] AggDev 1` is the default virtual
device). A queue still answers `-66680` whether it targets `Speaker` or the VAD
aggregate, and `AudioServicesPlaySystemSound` still writes nothing: with the
soft frame started (`tdm tone on`, "the 1 kHz square is on") `tdm pcm` reads
`in 4096 out 0 drop <growing>`, so the frames the node receives are dropped
rather than consumed. The route is complete in principle (VAD -> PuffinOutput
-> /dev/mondrian-audio) and the remaining gap is the node's PCM consumer.

**An aggregate lives only while its creator does (measured 2026-12-02).** With
the aggregate spawned by the UI hook's watcher (`posix_spawn` from
SpringBoard), the process disappears with a SpringBoard restart and the device
with it: the next client reads five devices and `default set=0 read=50`
(Actuator), not the aggregate. A persistent aggregate needs a daemon that
survives SpringBoard, which is the launchd job the root's own plist mechanism
would have to carry.

## GLINK and GPR

The worker then opens GLINK on the APPS-ADSP FIFOs (SMEM items 478/479, the
DSP's receive item 480) and registers the `adsp_apps` channel as initiator
with 16 512-byte intents. Measured 2026-11-27: the version handshake
completes, the channel comes up, and the GPR query `APM_GET_SPF_STATE` sent
from client port `0x2001` to APM port 1 is answered `APM_SPF_STATE` with
status 1, so the ADSP audio framework is ready. The first three queries
return a basic result with status 1 before the fourth succeeds; the probe
must retry, and the worker allows eight.

**The DSP never authenticates (measured 2026-12-03, read from the recovery
ring).** The worker maps the 25 carveout chunks, copies all 24 firmware
segments (`seg 1`..`seg 24`), votes the rails, gets `qmp load_state adsp
len=0x64` and `mem_setup` accepted, and then stops at:

    pas auth_and_reset arg0=0x1 ... -> rc=0 transport=-3145799 result=0
    after auth: inbound item 443 missing/0xffffffff

`0xFFD00039` is the transport status of the auth request and the SMP2P item
never carries READY/HANDOVER, so the DSP never runs: the ring holds no `gpr`
or `spf` line at all, `adsp_apm_probe()` is never reached, `adsp_pcm_va` stays
0 and `/dev/mondrian-audio` writes fall back to the CPU-clocked frame (the path
that takes the USB gadget down). The graph, the SMMU map and the TDM sink are
not in question until this auth passes.

## The APM speaker graph

Patch 0503 ports the donor's AudioReach builders (`ShengAudioReach.c`,
BSD-2-Clause-Patent) into `mondrian_audioreach.c`: the subgraph, container,
module and parameter encoding, the speaker device graph and the answer parser.
Measured 2026-11-27: subgraph `0x4005` with the I2S sink (`0x0700100A`,
instance `0x6051`) opens, the tertiary MI2S endpoint takes 48 kHz 32-bit
stereo with the internal word select, and the graph closes; each answer is a
basic result with status 0. Patch 0507 opens this subgraph and the playback
stream as one graph.

The graph ids are **client-owned** values in the public APM ranges, not board
resources; the hardware facts come from the live tree. Its active pad group is
`tert_tdm_pinctrl` (`status = "ok"`): sck gpio121, ws gpio123, din gpio122
(function `mi2s2_data0`) and dout gpio124 (function `mi2s2_data1`), 8 mA with
a pull-down on the data pads. Those names are the *codec's* directions, not
the AP's: the pair hears the line the AP drives, which is gpio122 - the live
`tdm_tert_tx` node asks for `qcom,msm-cpudai-tdm-data-out = 0`.
`pinctrl-sm8450.c` puts both data functions at register mux value 1. The two
`aw882xx_smartpa` nodes (i2c bus 2, 0x34 and 0x35, reset gpios 1 and 3, irq
gpios 88 and 63) are `sound-channel` 0 and 1 on that one data line, take
`spksw-gpio = <&tlmm 52 0>`, and carry **no `vdd-supply`**: they hang off the
board's battery rail, so no regulator vote can change them.

## The playback path

**The node feeds the DSP only when its graph exists (code + measurement
2026-12-03).** `mas_dev_write()` in `mondrian_adsp.c` writes the HAL's frames
into `adsp_pcm_va` when that buffer is non-zero, and otherwise hands them to the
CPU-clocked soft TDM. `adsp_pcm_va` is allocated by `adsp_apm_probe()`, which
runs only when the GPR query brings the SPF to `SpfReady`. So a boot where the
DSP's audio framework never answers falls back to the busy-wait frame - the path
that takes the USB gadget down. `SpfReady` is the single gate between "iOS
writes PCM into the node" and "the DSP drives the TDM pins and the pair plays";
the donors (pipa/apollo `sweet_sound.c`, marble) do exactly this with ASM, ADM
and AFE and never clock the bus from the CPU.

Patch 0504 adds the playback stream subgraph (`0x4001`: shared-memory
endpoint, PCM decoder, converter, linked to the device graph's `0x6051`), the
PCM and shared-memory media formats, the native map, the buffer write and the
prepare/start/stop/close commands. Measured 2026-11-27: the graph open, the
speaker config, the stream config and the shared-memory config all answer
status 0; the map and the write are the 0505 step below.

Patch 0507 feeds the sink from the shared-memory endpoint through the donor's
chain (`WR_SHARED_MEM_EP -> PCM decoder -> PCM converter`). The sink is the
AudioReach TDM module (`0x0700100E`) on the tertiary interface, configured as
**four slots of 32 bits** with `slot_mask 3` (the two channels), lane mask 2
(`0x0800106A`), a one-slot sync pulse (`sync_mode 2`, not inverted) and one
BCLK of data delay. The device graph holds only the endpoint; the stream
graph's last connection names it, and both graphs are open before the link is
resolved. `PREPARE`, `START`, `STOP` and `CLOSE` go out once per subgraph: a
command carrying both ids is accepted, so a list that only applied its first
entry would leave the endpoint clocking while the stream idles.

Measured 2026-11-27: with a **two-slot** frame every command answered status 0
and SCK/WS ran at 50 % while no data pad moved, so an accepted graph is not
evidence of a data path. At four slots the sink drives DATA0 and the pair plays
- a 1 kHz square at -6 dBFS is loud enough to startle, which is the milestone
- and the same boot reports `SYSST 0x0311` (class-D switching) with the boost
up, against `0x0011` before.

The worker allocates eight periods (30720 bytes, a whole number of 3840-byte
periods) with `kmem_alloc_contig()`, maps the ring into the ADSP's 32-bit
space, prepares and starts both subgraphs, then queues slots with their own
offsets. The endpoint renders only from a lead of queued periods: a 16 KiB ring
is not a whole number of periods, and one write after the start is consumed
before the sink starts. It writes one silent pass first and then twelve passes
of a gated 150 ms beep, rewriting a slot only after the endpoint has answered
for all eight periods. It logs each write-done address and status, reads SYSST
after the ring is queued, and samples the SCK, WS, both data pads and spksw
through their TLMM input bits after a GPIO self-test of each pad.

Patch 0505 adds `mondrian_audio_smmu.c`. The live tree routes the ADSP audio
master through apps-SMMU stream `0x1801` (`qcom,msm-audio-ion`) and gives the
vendor's 0x10000000 IOVA pool, so the buffer stays a high DDR allocation and
the DSP only sees IOVA `0x10000000`. The context is the donor's native 4K
stage-1 profile (CBAR `0x1f300`, TCR `0x80803520`, TCR2 `0x38071`, MAIR
`0xff44`, SCTLR `0x27`, ASID `0x1801`); its leaf is Normal non-cacheable,
outer shareable, read/write, from the donor's `ArmSmmu4KLive.c` audio range.

Measured 2026-11-27: the context takes the top free bank (74, `cb=0xca000`)
and a free SMR slot, the APM map returns a nonzero handle, and the write
completes with `address=0x1_10000000 status=0`, so the DSP read the mapped
buffer through the SMMU. The context FSR reads `0x400` (bit 10, outside the
donor's `0xc00001fe` fault mask) with GFSR 0, so it is not a translation
fault; the FAR/FSYNR are stale from the previous user of the bank. The context
stays enabled: the graphs close, and tearing it down while the DSP might
still hold a reference would turn a clean test into a fault.

A buffer in an SMEM item remains unusable: with the PCM item added the RAM
boot never answered (12 attempts fell back to the active slot) while the same image
with `mondrianadsp=0` booted, so the DSP's audio DMA does not take the SMEM
path the GLINK FIFOs use.

Patch 0506 programs the AW88261 pair over bit-banged I2C: fuses, soft reset,
the stock `aw882xx_acf.bin` Music profile, the fuse-derived `0x50`
calibration, the parked mute state and both mi2s2 data pads (gpio122 and
gpio124, function 1, with a pull-down). The worker waits for the prepare,
clears power-down, waits for the PLL, enables the power stage, releases both
mutes at the profile volume and powers the pair down after the periods.
Measured 2026-11-27: both parts answer `0x2113`, both 57-register profiles read
back (`0x04=0x73c3`, `0x08=0x00f6/0x00f7`), the fuses gave icalk 992/1001
against vcalk 992/994, both PLLs lock to the bit clock, and the PCM write
completes with status 0. Once the frame is four slots wide the pair reports
`SYSST 0x0311` (class-D switching) and the boost comes up; before that it stays
at `0x0011`.

The pads answer for themselves, and the instrument proves itself too: with
each pin temporarily muxed as a plain GPIO and driven low then high, sck, ws,
data0 and data1 all read 0 then 1. Measured 2026-11-27 with that check in
place: with a **two-slot** frame SCK and WS run at 50 % and neither data line
moves, while with a **four-slot** frame the sink drives DATA0 (gpio122) at
once. The high share of the pad follows the slots that carry samples - about
13 % of the frame with one slot filled and about 25 % with the converter
sending both channels interleaved - and both amplifiers go from `SYSST 0x0011`
to `0x0311` (class-D switching) with the boost up. The frame width was the
gate, and the stock ACF explains why: it runs the pair in four-slot TDM
(`SLOT_NUM = TDM4S` in `I2SCTRL2` 0x07 bits 14:12, `I2SFS` 32 bits, `I2SBCK`
64 fs), and the vendor driver never rewrites those registers, so four slots is
what the phone's amplifier actually runs.

## Traps

- **The speaker pair listens on data0/gpio122; the pinctrl names are the
  codec's.** `qcom,msm-cpudai-tdm-data-out = <0>` on the live `tdm_tert_tx`
  node picks data line 0, and that is the line the DSP drives: with a
  four-slot frame gpio122 (`mi2s2_data0`) carries the samples (12.6 % high,
  48 k frames/s) while gpio124 (`mi2s2_data1`) stays flat. Read
  `tert_tdm_din` (gpio122) and `tert_tdm_dout` (gpio124) as the *codec's*
  directions, not the AP's: the amplifier pair hears the line the AP drives.
  `tert_tdm_pinctrl` is `status = "ok"` and muxes clk gpio121, ws gpio123,
  din gpio122 and dout gpio124; `pinctrl-sm8450.c` maps register mux value 1
  to both data functions, so the raw TLMM write is
  `(1 << 2) | pull | (drive << 6) | (1 << 9)` for either pad. Both
  `aw882xx_smartpa` nodes are `sound-channel` 0 and 1 with `sync-flag = 1`,
  and their stock profile gives the left part slot 1 and the right part
  slot 0.
- **A two-slot frame is accepted and never drives a data line.** With
  `nslots_per_frame 2` every command still answers status 0, SCK and WS run at
  50 %, the amplifiers lock their PLL - and no data pad moves. Only
  `nslots_per_frame 4` starts the sink driving DATA0 (measured 2026-11-27).
  A graph that "runs" is therefore not evidence of a data path; check a data
  pad, not just the clocks.
- **The codec, not the pad, says whether frames arrive.** `I2SINT` (0x26)
  reads `0x0005` with the bit clock running and no buffer queued, and drops to
  `0x0000` as soon as one period is written, so it is the quickest witness that
  the serializer is receiving framed data. `I2SCAPCNT` (0x27) sits saturated
  at `0x1fff` either way. `ISNDAT` (0x24) and `VSNDAT` (0x25) read about zero
  even while the pair switches and the tone is audible, because the stock ACF
  leaves the sense path off: they cannot witness the analog side, and neither
  can `SYSST` alone - a part that renders and a part that only runs its
  modulator both report `0x0311`.
- **The pad sampler resolves 48 kHz, not the bit clock.** Each loop iteration
  reads five TLMM pages and runs at about 0.7 M samples/s (measured 2026-11-27:
  315566 reads over the window), so counting SCK edges per WS period returns
  nonsense (6 "bits per frame"). The WS *frequency* and the high-time *ratios*
  are trustworthy; a bit count is not.
- **Tell the two data-out enables apart before blaming either.** The TDM
  interface parameter (`0x0800101B`) is, in order, `lpaif_type`, `intf_idx`,
  `sync_src`, `ctrl_data_out_enable`, `slot_mask`, `nslots_per_frame`,
  `slot_width`, `sync_mode`, `ctrl_invert_sync_pulse`,
  `ctrl_sync_data_delay`, `reserved`; the live `tdm_tert_tx` node asks for
  `data-out 0`, internal sync, long sync, an inverted pulse and one BCLK of
  delay, which is what 0507 sends. Value 1 means "share data-out with other
  masters" and 0 means this block owns the line, and the pads read flat with
  both. The TLMM `GPIO_IN_OUT` bit 1 is a GPIO-function bit: a pad muxed to
  `mi2s2` ignores it (flat with both values), which is why the GPIO self-test,
  not a register readback, is the only way to trust a pad measurement.
- **The map address is `DDR tag | low 32 bits`, and the upper word must be
  exactly 1.** The low word is the address the DSP's DMA emits, not necessarily
  the physical address. A physical address above 4 GiB cannot be used directly:
  `pa=0x84a200000` was refused with status 1 (measured 2026-11-27). The vendor
  maps an IOVA from the audio-ion pool (`0x10000000`) through apps-SMMU SID
  `0x1801`; 0505 does the same, so the buffer can stay high. The upper word is
  the stream id, as mainline builds it (`phys_addr | (pdata->sid << 32)`, with
  `sid` the low nibble of the `iommus` phandle argument, so `0x1801` becomes
  1). The donor builds the same tag (`dmaPa | (1ull << 32)`) and masks the write
  completion address with `0xffffffff`; our map and write payloads match
  `APM_CMD_SHARED_MEM_MAP_REGIONS` and
  `DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2` field for field.
- **The PCM buffer cannot be an SMEM item.** SMEM is low and contiguous, but a
  PCM item there makes the RAM boot die before USB answers: 12 attempts fell
  back to the active slot, while the same image with `mondrianadsp=0` reached
  SpringBoard. The DSP's audio DMA does not take the SMEM path the GLINK FIFOs
  use. The earlier "no free DRAM below 4 GiB" reading came from
  `kmem_alloc_contig(max_pnum=0x3ffff)`, which searches below 1 GiB; this SoC's
  DRAM starts at 2 GiB, so that call could never find a page. The IOVA path
  makes the search unnecessary.
- **The apps-SMMU is `qsmmu-v500` at `0x15000000` and its context banks are
  not at 0x1000.** IDR1 reports 75 banks and 128 global pages; bank n lives at
  `(128 + n) * 4 KiB` (bank 74 at `0xca000`), with SMR/S2CR at `0x800`/`0xc00`
  plus 4n. `mondrian_wifi_smmu.c` is the in-tree reference that measured this
  geometry on the unit.
- **The context FSR is not a boolean.** Bit 10 (`0x400`) is outside the
  donor's `0xc00001fe` fault mask; an FSR of `0x400` with FSC 0 and GFSR 0 is
  not a translation fault. The FAR/FSYNR are not cleared by the FSR
  write-one-to-clear, so they can describe an earlier user of the bank.
- **Graph management answers are basic results.** `GRAPH_OPEN`, `SET_CFG`,
  `PREPARE`, `START`, `STOP` and `CLOSE` complete with
  `GPR_IBASIC_RSP_RESULT` (`0x02001005`, payload `{command, status}`), not with
  a `0x0200100X` response. The map is two answers: the basic result first and
  `MEM_MAP_DONE` (`0x02001001`, payload `{handle}`) after, so the waiter must
  match the token and the answer kind; treating the basic ACK as the handle
  loses the map.
- **A connection to a module in another open is accepted; it is not the audio
  blocker.** The donor's stream graph lists the converter-to-I2S link while the
  sink lives in the device graph, and the APM answers status 0. Opening both
  subgraphs in one `GRAPH_OPEN` also returns status 0 and left DATA0 at 0.45 %
  (measured 2026-11-27). Build the list once for clarity, but a split open does
  not explain silence.
- **A builder that overflows `GPR_MAX_PACKET` returns zero without a word.**
  The two-subgraph `GRAPH_OPEN` is about 560 bytes; with the old 512-byte
  ceiling the worker left right after the SPF query with no APM line at all.
  The ceiling is 1024 now, and the graph-open caller logs a zero length. Any
  new builder that can grow must be measured against the ceiling and must log
  when it does not fit.
- **The windows cannot come from `ml_io_map()`.** It allocates from the fixed
  8 MiB `io_submap` with `KMA_NOFAIL`: the 2 MiB SMEM map after 49 MiB of
  carveout chunks either panics the boot in `kmem_alloc` or wedges the worker
  there. Map SMEM and the MMIO windows with `ml_io_map_unmappable()` and the
  attributes `ml_io_map` used (`VM_WIMG_IO`), and the carveout in 2 MiB
  `VM_WIMG_WCOMB` chunks.
- **`pmap_find_phys()` returns a ppnum in `PAGE_SIZE` units** (16 KiB here),
  not a 4 KiB page number. Convert with `ptoa_64()`; `pn << 12` hands TZ a
  buffer 4x below the metadata and `init_image` fails with transport
  `0xffcffff6`.
- **Map in the worker, not in `mondrian_log_start`.** A fault in the premap
  kills the boot before USB answers and leaves no ring on disk, so the failure
  is silent. The worker starts after the probes and `adsp_log()` flushes after
  every line.
- **A pad muxed to a peripheral function takes its direction from the block,
  not from the GPIO output-enable bit.** The MI2S2 mux sets the TLMM
  `GPIO_IN_OUT` bit for SCK and WS; the same bit on the data pads changed
  nothing (DATA1 read flat with it clear and set: 0.4 %, about 90 noise edges
  either way). What decides whether the data pads carry a frame is the
  AudioReach endpoint's own configuration - the four-slot frame is the one that
  drives them (measured 2026-11-27) - so a flat data pad with running clocks
  means the endpoint is not transmitting, not that the pad is tri-stated.
- **SWS/BSTS are not a usable ready gate.** Upstream `aw88261` stopped
  requiring them in 2026 ("check sysst fail, reg_val=0x0011"): a part that is
  still muted legitimately reports only PLLS|CLKS. Require PLLS and CLKS
  before the mute release and treat SWS/BSTS as information.
- The firmware must be pushed to `/private/var/vm/adsp.mbn`; the worker waits
  up to 60 s for it and logs every segment it copies.
- **A rail vote can succeed and move nothing.** The TCS the batch uses, the
  corner index a level resource takes and the meaning of the per-command
  `0x10101` are in `NOTES.md` ("An RPMh vote can succeed and change nothing");
  they are not specific to the ADSP, and the rail work above is where they bit.
- **A RAM boot re-enumerates the USB gadget and the host loses its address.**
  After `fastboot boot` the `en6` interface comes back with only a link-local
  IPv6 address, so the ring at 192.168.7.2 is unreachable and a healthy boot
  reads as a hang (measured 2026-12-01 on a boot that reached SpringBoard).
  Re-run `sudo ifconfig en6 inet 192.168.7.1 netmask 255.255.255.0 up` before
  concluding that the boot died.
- **The TZ diag area is not readable from the AP.** The first word at
  `qcom,tz-log@146AA720` points at `0x14696000`; mapping and reading that
  area kills the boot before USB enumerates (measured 2026-11-30, no ring and
  no fastboot). It is TZ-owned memory. Read the SCM return instead, and decode
  it as a QHEE code: `0xffcfffb9` is `-0x300047` (`docs/ADSP_BRINGUP.md`).
- **A restarted `mediaserverd` segfaults, and the dead audio server freezes the
  whole UI.** Measured 2026-11-27: after `killname mediaserverd`, every fresh
  instance dies at startup in CoreFoundation (`pc` `CoreFoundation+0x7ab64`,
  `far 0`, `sig 11`, unslid the same on every boot) and launchd respawns it
  every 5 s. SpringBoard's main thread then waits on the audio server, its
  runloop stops ticking (`MONDRIAN UI: ca ... loop 0 in 1 s`, the hook's own
  `lock step stuck; reposting`) and the panel keeps the last frame: the screen
  looks frozen while the kernel and the ring are fine. Do not restart the daemon
  to reload a HAL plug-in - it is scanned at boot, so a plug-in change is a
  reboot. `tools/dsc-va.py CACHE --slide 0x... ADDR` plus `tools/dsc-sym.py`
  name the frames (`HALS_System::DeviceManagerCreated` -> a CoreFoundation
  string compare reaches a NULL). The crash survives removing every plug-in
  (`/System/Library/Audio/Plug-Ins/HAL` empty, no `VirtualAudio`), deleting the
  CoreAudio preferences and the Bluetooth transport, so it is the root volume,
  not a device: reflashing `backup/ios-root.simg` is the repair.

- **`VirtualAudio` crashes `mediaserverd` on this port, with or without our HAL.**
  Measured 2026-11-27 on a freshly flashed root: loading it from
  `/Library/Audio/Plug-Ins/HAL` gives `crash=20`, five respawns and a frozen UI
  (`loop 0`); without it `crash=0`. Its bundle is complete and its
  `CFBundleIdentifier` is present, so the NULL belongs to a device manager
  Apple creates without a bundle-id. REA/Rizin on `VirtualAudio` (Mach-O arm64)
  and on the reconstructed `CoreAudio.va` shows the `cbz x0` that leaves the
  string NULL before the `objc_msgSend`. This is why `tools/ios-root-tweaks.py`
  moves the plug-in to `HAL.disabled`: do not re-enable it for routing. Copying
  it back with `wfile` also re-damages the HFS volume, so a reflash is needed
  to recover.

  **Measured 2026-12-10, after the patched root flash and the HAL as its own
`.driver`:** `kAudioHardwarePropertyDevices` answers 28 bytes and names
Speaker 41, PuffinOutput 47, Hawking 51, Actuator 54, Codec 58, Null_Device 67
and `com.mondrian.aggregate` 72. The image parks VirtualAudio, so the VAD
devices are absent; the aggregate over Speaker holds `'dOut'`/`'sOut'`. The
patch is in the root image (run `tools/dsc-patch.py` on the raw image before
`tools/mk-simg.py`), and the HAL is installed as
`/System/Library/Audio/Plug-Ins/HAL/MondrianAudio.driver` with its own
`Info.plist`, not inside `AppleAOPAudioPlugin.driver`: each manager then has a
bundle id, so the `HALS_System::DeviceManagerCreated` sort key is never NULL.

**VirtualAudio and the kind-1 patch were incompatible on the 2026-12-10 root
(re-measured 2026-12-18: no longer; see the top section).**
With the VAD restored into `/Library/Audio/Plug-Ins/HAL` on that root, the
device list grows to 48 bytes - the HAL's five, `VirtualAudioDevice_Default`
and `VirtualAudioDevice_Actuator`, three VAD aggregates and `Null_Device` - and
`mediaserverd` dies nine times in one boot in `GetNumberDevices`
(`pc 0x1af7e2b64`, the function the kind-1 patch rewrites at `0x1af7e2b48`).
The same root with the VAD parked runs the 28-byte list and the DSP graph with
no audio crash. The kind-1 patch is the **media/aggregate** path; the
system-sound VAD path needs the bundle-id patch instead
(`docs/REFERENCE_FINDINGS.md`), not both. Installing a HAL as its own
`.driver` with a valid bundle id (below) is what later made VirtualAudio live
co-exist; the aggregate's own meta-manager still needs the second insert
patched or a kernel IOAudio2 path (`ios-redfin`).

**Applied 2026-12-10: the two words stop the crash on this root.** The
address the replacement reaches was derived here, not taken from another build:
`0x1d8907b20` is CoreAudio's own `__cfstring` section start, and its first
0x20-byte entry names `com.apple.audio.CoreAudio` (length 25). After
`tools/dsc-patch.py --apply out/ios-root.raw`, `tools/mk-simg.py` and flashing
`userdata`, a boot with the audio hook off read **no `CRASH mediaserverd`**:
SpringBoard's runloop stayed up (`loop 20 in 1 s`), the panel presented, and
Settings rendered its root list. One `lock step stuck; reposting` still appears
while the audio server starts and the boot recovers from it. The aggregate's
`HALS_MetaManager` insert (`0x1af7e492c`) is a different call and is **not**
covered by these two words; the boot that proved this ran without an aggregate.

**The aggregate's own meta-manager is a third keyless manager (measured
2026-12-10).** With VirtualAudio removed from both HAL trees, the file player's
aggregate (`start -> 0`, 369465 frames, `audio node: PCM` peak 32768) still
made `mediaserverd` crash twice at `CoreFoundation+0x7ab64`: the manager is the
`HALS_MetaManager` that `AudioHardwareCreateAggregateDevice` inserts
(`CreateAndInsert<HALS_MetaManager>`, `0x1af7e492c`), not the VAD and not the
HAL's own `.driver`. The media plays, but the system-sound server's insert is
keyless; the bundle-id patch has to cover that site too.

**Measured 2026-12-10: this root runs VirtualAudio live and does not crash.**
  With `VirtualAudio.plugin` in `/Library/Audio/Plug-Ins/HAL`, the DSP graph
  started, the hook's aggregate held `'dOut'`/`'sOut'` (`agg=76`) and the boot
  read `MONDRIAN PROC: exec 460 crash 2`, with no `CRASH mediaserverd` and the
  aggregate's device list naming `VirtualAudioDevice_Default`,
  `VirtualAudioDevice_Actuator` and the two VAD aggregates. The difference from
  the 2026-11-27 crash is the HAL bundle layout: a manager whose
  `HALB_CFPlugIn::GetBundleID()` is NULL is inserted with a NULL sort key, so
  the next `DeviceManagerCreated` compares against NULL; installing our HAL as
  its own `.driver` with a valid `Info.plist` avoids it. Do not park VirtualAudio
  on this root without reading `docs/REFERENCE_FINDINGS.md` and the bundle
  layout first.
- **The SMMU driver allowed only one PCM buffer.** With `mondrianadsp=1` the
  boot worker mapped the buffer once; a HAL client's second run allocated a
  different VA and `mondrian_audio_smmu_map()` refused it (`one buffer already
  mapped`), tearing down the graph. Patch `0510` releases the old translation
  before installing the new one. Put local source changes in a patch under
  `xnu/patches-mondrian/` before a build: `build-kernel.sh` resets the tree
  from the series and silently compiles the old source otherwise.

## What is next

`tools/mondrian-audio-route.c` was injected into mediaserverd through patch
0512 to set our HAL device as CoreAudio's default output. Measured 2026-11-28:
the dylib loads (`MONDRIAN AMFI: mondrian-msg-guard.dylib`) and, after an
explicit `dlopen` of CoreAudio, `dlsym` finds all three AudioObject calls
(`dlopen 1`, `dlsym 1 1 1`). The thread still never logs a device list or a
`MONDRIAN ROUTE: set default`, and `audio node: PCM` stays 0 while
`audio node opened 1`. So a userland default-output request from a pthread does
not reach a usable CoreAudio object graph in this process; do not repeat the
same injection. The route attempt was then moved inside `MondrianAudio.driver` itself, where
CoreAudio is already loaded (2026-11-28): `dlopen` and all three AudioObject
symbols resolve (`dlopen=1 syms=111`), but
`AudioObjectGetPropertyDataSize(kAudioHardwarePropertyDevices)` answered
`size=0 err=0` (the kind-1 filter below; closed on 2026-11-30), so with the
device list empty there was nothing to make default. That is why the route
work of this round could not reach `audio node: PCM`.

A 2026-11-28 follow-up tried dispatching the same work onto
`mediaserverd`'s main queue (`dispatch_after_f`, 15 s). The constructor logs a
valid queue pointer but the block never runs (no `dlsym` line), and
`audio node: PCM` stays 0. The injected dylib therefore cannot reach a running
CoreAudio object graph by either a pthread or the main queue; stop retrying
this path.

With the list fixed, the probe answers from any process, so the earlier "call
AudioObject from mediaserverd's own run loop" requirement was a symptom of the
empty list, not a property of the port.

**Measured 2026-11-30: the playable object is an aggregate, not the raw
device.** iOS gives a HAL plug-in's device no I/O context of its own:
`AudioDeviceCreateIOProcID` on `Speaker` answers
`kAudioHardwareUnsupportedOperationError` (`'unop'`, HALS's
`CreateIOProcID: no IO context`), and `AudioQueueStart` on it then answers
`-66680`. `AudioHardwareCreateAggregateDevice` (exported by CoreAudio,
selector `'cagg'`) with `Speaker` as `master`, `clock` and its only sub-device
returns a device that accepts the IOProc: `AudioDeviceStart` reaches the
plug-in (`MONDRIAN ADSP: client: start io 2`) and the plug-in's writer puts
143,360 frames (2.98 s) into `/dev/mondrian-audio`, none dropped.
`tools/mondrian-audio-aggregate.c` builds that aggregate, sets it as the
default output and plays a tone; its `hold` argument keeps the aggregate and
the default alive, because a non-private aggregate belongs to the client
connection. VirtualAudio is not part of this path.

**Measured 2026-11-28: the plug-in now registers, but its devices still do not
appear in the client device list.** `tools/mondrian-audio-probe.c` runs from a
process whose stdout is the kernel ring and calls the same AudioObject API.
Before the fix, CoreAudio's owned-object list held 12 plug-ins and none was
ours. Two bugs in the driver were found against Apple's `AudioServerPlugIn.h`:
- `mondrian-asp.h` defined `kAudioPlugInPropertyBundleID` as `'bund'`; the real
  selector is `'piid'`. CoreAudio asked for `piid`, got `who?`, and could not
  identify the plug-in. The log now shows `app.mondrian.audio.hal` as one of
  CoreAudio's plug-in objects.
- `kAudioPlugInPropertyResourceBundle` returned an empty CFString instead of a
  CFURL, so the host could not build a CFBundle to read that identifier;
  `resource_bundle_url()` now supplies the URL and `PropertiesChanged()` is
  called at initialize to publish the device list.

After all three fixes the plugin is visible, CoreAudio scans its Speaker,
Hawking, Actuator and Codec objects, and `PropertiesChanged` returns 0, yet
`AudioObjectGetPropertyDataSize(kAudioHardwarePropertyDevices)` still answers
`size=0 err=0` while `kAudioHardwarePropertyDefaultOutputDevice` is a different
object (ID 50). So registration is solved; the remaining step is making
CoreAudio instantiate the plug-in's devices into the global list, probably by
answering `kAudioObjectPropertyOwnedObjects` with the device class qualifier
the host uses. Do not retry the route/dispatch work above until that is fixed.

A follow-up probe (`probe5`) asked the registered plug-in object (ID 40) for
`kAudioPlugInPropertyDeviceList`: it returns all four devices with their real
UIDs (`Speaker` 41, `Hawking` 47, `Actuator` 50, `Codec` 54), all
`DeviceIsAlive=1`. So CoreAudio sees the devices **through the plug-in**, but
still excludes them from `kAudioHardwarePropertyDevices`. Publishing the
change to the system object as well (`PropertiesChanged` with `dev#` on
object 1) returns 0 and does not change that: the host needs something else
before it publishes them globally. Inspecting the host's decision is the next
step; the plug-in side is as complete as it can be made from the public API.

The host side of that path is now read end to end (2026-11-30).
`HALS_System::GetDeviceList` (`0x1af7e0734`) and
`HALS_System::GetNumberDevices` (`0x1af7e2a34`) walk the device managers, call
`HALS_DeviceManager::CopyDeviceList`, then pass every device through
`HALS_IODevice::CanBeAggregated()` (vtable `+0xe0`), selected by an internal
`DeviceListKind`:

| kind | keeps | used by |
| --- | --- | --- |
| 0 | `CanBeAggregated() != 0` | `'rdv#'` |
| 1 | `CanBeAggregated() == 0` | `'dev#'`, for both the size and the data query |
| 2 | every device | the all-device scan `DeviceManagerCreated` runs |

`HALS_PlugInDevice` does not override `HALS_IODevice::CanBeAggregated()`, which
is `mov w0, #1; ret` (`0x1af6554b4`); the classes the host otherwise publishes
return 0 (`HALS_MetaDevice` `0x1af7874d4`, `HALS_AHPDevice` `0x1af77534c`). So
`kAudioHardwarePropertyDevices` (`'dev#'`, kind 1) counts zero for every device
a HAL plug-in creates, while the system's own kind-2 scan still sees them: the
default-output property answered our Actuator (ID 50) with the same plug-in
loaded (measured). The gates inside `HALS_DeviceManager::CopyDeviceList` are not
the reason: for an output device `IsHidden` is 0 (the driver answers `'hidn'`),
`CanBeSeenByProcess` is true without an access entitlement, and the input-only
flag at `+0x1b0` is clear.

A 2026-11-30 attempt scheduled the query on mediaserverd's main runloop 30 s
in (`CFRunLoopTimer`) and also logged from the injected pthread after a 30 s
sleep. The ring shows hundreds of `main timer scheduled` and `thread start`
lines but neither callout ever logged a device-list result: mediaserverd
relaunches constantly under this hook, so the delay never completes in one
process. The timer code in `tools/mondrian-audio-route.c` is unverified; do
not treat it as a working probe.

The cache can be patched off-device without mounting the root read-write:
`tools/dsc-patch.py` addresses four-byte writes by cache VM address, checks the
instruction it replaces, and accepts either a mounted cache directory or the
unmounted root image, where it resolves the cache files through the HFS+
catalog (hard links included) and writes through their fork extents. The patch
closes the kind-1 filter in both functions, so `'dev#'` returns every device the
managers hold, exactly as kind 2 already does internally:

| VM address | instruction | replacement |
| --- | --- | --- |
| `0x1af7e2b48` | `tbnz w0, #0, ...` (size, kind 1) | `nop` |
| `0x1af7e0858` | `tbnz w0, #0, ...` (data, kind 1) | `nop` |

Both sites live in `dyld_shared_cache_arm64.13`.
`python3 tools/dsc-patch.py <image> --check` reports `expected` on the stock
image and `patched` after `--apply`; `--revert` restores the original words.
Measured 2026-11-30, on the flashed root with `MondrianAudio.driver` installed
as a flat bundle over the ring (`AppleAOPAudioPlugin.driver/MondrianAudio` plus
its `Info.plist`): `kAudioHardwarePropertyDevices` answers `size=20 err=0` and
names five devices, the four the plug-in publishes and the stock `Null_Device`:

| id | UID |
| --- | --- |
| 36 | `Speaker` |
| 42 | `Hawking` |
| 45 | `Actuator` |
| 49 | `Codec` |
| 63 | `Null_Device` |

The same query answered `size=0 err=0` before the write, and `size=4` with the
stock root (only `Null_Device`), which is what pins the difference to this
filter. A root rebuilt from the IPSWs needs the write again.

**Measured 2026-11-28, negative result: setting the default by ID does not make
CoreAudio open the device.** `probe11` called
`AudioObjectSetPropertyData(kAudioHardwarePropertyDefaultOutputDevice, 41)`,
got `0`, and read back `41`. A standalone AudioQueue client (`audio_play`,
spawned by `mondrian-run`) went further: it set and read back the default,
created the queue and its buffers, then `AudioQueueStart` returned `-66680`
(`kAudioQueueErr_InvalidDevice`), with the global device list still
`kAudioHardwarePropertyDevices size=0 err=0`. No `audio node: PCM` line
appeared. So the plug-in properties are not the gate: CoreAudio's host will not
open a device that is absent from the global list, even when it is named as the
default. Do not spend another boot on setting the default by ID.

`tools/mondrian-audio-route.c` remains injected by 0512 under
`mondrianmsguard=1`. Measured: the dylib loads and its constructor starts the
thread (`MONDRIAN ROUTE: thread start`), but from that pthread
`kAudioObjectPropertyOwnedObjects` returns 0, so plug-in discovery cannot run
there. The thread falls back to the deterministic Speaker ID 41. Replacing a
mapped dylib in `/private/var/vm` in place keeps the old copy: delete the file
before writing a new one, as `install-mondrian-hal.sh` does for the HAL binary.

The host also asked the plug-in for `kAudioPlugInPropertyClockDeviceList`
(`clk#`) and got "unknown"; the driver now returns an empty list and a null
UID translation per `AudioServerPlugIn.h`. That removed the "has no `clk#`"
log but did not change the global device list.

**Measured 2026-11-28, static and runtime: the gate is not in the plug-in.**
REA has no Mach-O provider on the Windows host, so the shipped CoreAudio
framework was read with `llvm-objdump-21` on `/root/dsccache/CoreAudio.va`
and named with the decompressed dyld symbols cache (`/root/symbols.txt`,
read through `tools/dsc-sym.py` plus a name-to-address pass). The relevant
functions are `HALS_PlugIn::AddDevice` at `0x1af5de74c`,
`HALS_PlugIn::RebuildDeviceList` at `0x1af5db12c`,
`HALS_System::DeviceManagerCreated` at `0x1af7e4aec` and
`HALS_System::GetDeviceList` at `0x1af7e0734`. `AddDevice` calls
`HALS_PlugInObject::HasResourceBundle` and `CopyResourceBundlePath`; our
plug-in answers `rsrc` with an empty CFString, exactly as the HackiOS donor's
`audio_plugin.c` (commit `a79ff07`) does, so that is not the difference. The
donor calls `PropertiesChanged` only for its volume control, never for the
device list.

A runtime check removed the timing hypothesis: republishing `dev#` on the
plug-in and the system object, and the name property on all four devices,
from a detached thread one second after `Initialize`, returned 0 for all six
host callbacks. An `AudioQueue` probe that queried the global list *after*
those notifications still saw `size=0 err=0`, so the host accepts the
notifications but does not publish the devices. The host also asks `cust`,
`clok`, `cstb`, `taps`, `accs` and `auto`, none of which the donor implements
either. An early query inside mediaserverd returns `!obj`
(`kAudioHardwareBadObjectError`) because its CoreAudio object graph is not
ready yet; a spawned probe later sees the empty list.

The gate is the kind-1 filter above, not a plug-in property: no plug-in-side
property, notification timing or URI change is evidence-backed, so do not spend
another boot on them.


After a userdata reflash the stock root brings VirtualAudio back. Delete
`/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin/VirtualAudio` (and the
`/System/Library/...` copy) over the ring before the boot that loads the HAL:
`usb-ring.py rf <path> 0 4` must answer `-2`. Measured 2026-11-28 on the freshly
flashed root: `MONDRIAN PROC: ... crash 2`, zero `CRASH mediaserverd` lines and
`audio node opened 1`. The old crash-log loop is gone; `audio node: PCM` is
still 0, so the missing piece remains a userland route into this device.


The kernel and userland sides are as complete as they can be without the DSP:
the HAL loads and opens `/dev/mondrian-audio`, the SMMU map works, and the four
devices are published, so the next step used to be the node and then the route.
Booting with `mondrianadsp=1` creates `/dev/mondrian-audio` (measured
2026-11-30: `MONDRIAN ADSP: audio node /dev/mondrian-audio major 20`, then the
HAL's `audio node opened` and `client: init: sink 3`), and the worker then fails
`auth_and_reset`, so the graph never opens. The gate is therefore the DSP bring-up
and not another userland probe: reproduce the 2026-11-27 sequence
(`docs/ADSP_BRINGUP.md`) before spending a boot on the route.
The NULL bundle-id crash in `DeviceManagerCreated` is fixed by the bundle-id
patch in `tools/dsc-patch.py`; with the HAL as its own `.driver`,
`VirtualAudio.plugin` stays live (restored 2026-12-18, top section).

**Measured 2026-11-28: a direct write to the node used to hang, and that is why
`audio node: PCM` stayed 0.** `0509`'s write copied samples through
`adsp_pcm_va`, but the cdev is created when the ADSP worker starts while the PCM
ring is allocated only in that worker's first graph cycle. Until then the
pointer is zero and the writer faulted in the kernel without ever returning:
both `MondrianAudio.driver` and `tools/mondrian-node-test.c` opened the node and
then froze. `0517` drops frames while the ring is absent (the first few drops
are logged) and copies once it exists. With `mondrianadsp=1` a direct test now
logs `audio node: PCM ring not ready, dropping 240 frames` followed by
`audio node: PCM 240 frames (call 0)` and exits 0; the absence of PCM lines in
earlier boots was a kernel hang, not only a missing route. `0518` also fixed
the haptic node: `devfs_make_node()` takes the name under `/dev`, not a path, so
0511's `"/dev/mondrian-haptic"` created a node that could not be opened by that
name; on close the test now logs `actuator 480 frames -> 10 ms amp 0xfd`.

The WCD938x is the headphone and mic path: a SoundWire codec that needs the
LPASS SWR master and its own probe. The donor ladder and the register
references are in `docs/REFERENCE_PORTS.md`; the `master-kernel`/`slave-kernel`
SMP2P names and the ready bits come from the zizhan ADSP worker.
