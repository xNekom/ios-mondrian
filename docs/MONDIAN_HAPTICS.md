# Haptics on mondrian

The kernel sink works: `0511` creates `/dev/mondrian-haptic`, and closing it
coalesces the burst into one PM8350B buzz. The remaining work is userland.

## Why the iOS path is closed

iOS does not reach the actuator through IOKit on this port. `ButtonResolver`
builds `GlobalForceFeel`/`GlobalConfig` and `BKSButtonHapticsController` loads
feedback as **audio assets** (`/Library/Audio/Tunings/D22/**/*.wav`) played by
`AppleSPUHapticsAudioDriver`; `UIFeedbackGenerator` goes through
`_UIFeedbackCoreHapticsEngine` and `CHHapticEngine`
(`createPlayerWithPattern:error:`, `doPlayPattern:error:`), which drives the
`Actuator` device through CoreAudio. Both routes need a device in
`kAudioHardwarePropertyDevices`. Measured 2026-11-28 that list is `size=0 err=0`
even though `MondrianAudio.driver` registers its four devices through the
plug-in object, so neither route can open the actuator (see
`MONDIAN_AUDIO.md`). Do not look for a missing IOKit user client: the decision
is made in userland and gated by CoreAudio publication.

The names above come from the shipped dyld symbol list on the workstation
(`/root/symbols.txt`); REA has no Mach-O provider on the Windows host, so no
function bodies were decompiled.

## The direct userland client

`tools/mondrian-haptic-client.c` writes a feedback pattern straight to the
cdev. It accepts `tap`, `click`, `impact-light`, `impact-medium`,
`impact-strong`, `selection`, `success`, `warning` and `error`; each generates
48 kHz S16 mono frames with a decaying carrier, and the cdev uses the peak and
the frame count for its single buzz. Build with
`tools/build-mondrian-haptic-client.sh out/mondrian-haptic-client`, write the
binary to `/private/var/vm/mondrian-haptic-client`, then write a command line
into `/private/var/vm/mondrian-run`, which the UI hook spawns in SpringBoard:

    usb-ring.py wfile /private/var/vm/mondrian-haptic-client out/mondrian-haptic-client
    printf '/private/var/vm/mondrian-haptic-client impact-medium run%s\n' "$RANDOM" > command.txt
    usb-ring.py wfile /private/var/vm/mondrian-run command.txt

Measured 2026-11-28 in the console ring, with `mondrianadsp=1`:

    MONDRIAN HAPTIC: /dev/mondrian-haptic major 20 node ok
    MONDRIAN HAPTIC: actuator node opened
    MHCLIENT: impact-medium 960 frames peak 0xa000 fd 8
    MONDRIAN HAPTIC: actuator 960 frames -> 20 ms amp 0xff
    MHCLIENT: impact-medium delivered (20 ms)

A second invocation with `success` gave `2400 frames -> 50 ms amp 0xfe`, so the
client is repeatable and the pattern's duration reaches the kernel. The LRA
movement itself is still unproven on this port; only the driver path is
measured.

## Touch-down is now an iOS event source

`tools/mondrian-ui-hook.m` arms the same write path on every
`-[UIApplication sendEvent:]` touch-down when
`/private/var/vm/mondrian-touch-haptic` exists. The hook is already injected
into SpringBoard; the marker file needs no boot argument. The write runs on a
detached pthread because the cdev's `close()` waits for the PMIC boost.

After writing a rebuilt hook to `/private/var/vm/mondrian-ui-hook.dylib`, the
marker file and a `respring`, `usb-ring.py tap 700 1600` produced
(`xnu/out/haptic-touch-ring.txt`, `xnu/out/haptic-touch-second-ring.txt`):

    MONDRIAN HID: touch 0 down at 7000,16000
    MONDRIAN HAPTIC: actuator node opened
    MONDRIAN HAPTIC UI: touch-down 480 frames
    MONDRIAN HAPTIC: actuator 480 frames -> 10 ms amp 0xbf

Three touch-downs across two taps each gave one buzz, so the chain
synthetic touch → UIKit event → userland client → cdev → PM8350B is proven.
It is deliberately generic: every touch-down vibrates while the marker is
present, which is a probe, not the final iOS feedback mapping. `UIFeedbackGenerator`
and the ButtonResolver assets still go through the CoreAudio Actuator device
and remain blocked by the empty device list; wiring those to this write path
is the next step. The LRA movement itself is still unproven on this port.
