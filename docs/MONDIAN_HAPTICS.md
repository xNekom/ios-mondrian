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

The client is a host-driven test sink, not an iOS event source. Wiring it to
`UIFeedbackGenerator` or to the button assets still requires either the
CoreAudio publication fix or a hook in `ButtonResolver`/`CHHapticEngine` that
calls this write path from the app process.
