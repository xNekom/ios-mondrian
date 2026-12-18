#!/bin/bash
# Put this port's userland back after a userdata flash.
#
#   tools/deploy-userspace.sh                 # the product stack and the UI files
#   M2V_DYLIB=out/m2v-next/out/libmondrianmetal.dylib tools/deploy-userspace.sh
#
# A root image does not carry the runtime files: they are pushed to
# /private/var/vm at run time, so `tools/flash-root.sh` (a userdata write) wipes
# them and the phone comes up with iOS's own wallpaper, no Metal runtime and the
# old hook. This is the one pass that puts back everything the port needs:
#
#   libmondrianmetal.dylib   the Metal device (provider + frontend + runtime)
#   libvulkan_freedreno.dylib  Turnip, the Vulkan driver it opens
#   MondrianMetal.bundle/    the Metal plug-in the window server loads for its
#                            device (CoreAnimation); without it the compositor
#                            silently falls back to Mesa GLES
#   mondrian-ui-hook.dylib   the UI hook (the kernel's own copy needs a writable
#                            /private/var/vm, which this unit has never had)
#   mondrian-gl.dylib        the CoreAnimation GLES library (eagl.c over Mesa)
#   mondrian-inject.dylib    the GL injector (also /usr/libexec for the hook)
#   mondrian-sound-player    the one-shot aggregate player spawned on
#                            AudioServicesPlaySystemSound requests
#   mondrian-click.wav       the system-sound click it renders
#   mondrian-wallpaper.png   the stock still (only for opt-in diagnostics)
#   mondrian-wallpaper-blur.png  its blur (only for opt-in diagnostics)
#
# The hook leaves the system wallpaper and the App Library backdrop alone by
# default: no overlay (`mondrian-wallpaper-overlay`), wallpaper fill
# (`mondrian-wallpaper-fill`), library substitute (`mondrian-library-substitute`)
# or card blur (`mondrian-cardblur`) trigger is armed. Old `/private/var/vm`
# triggers from earlier images are removed so the system default stays visible.
#
# The boot arguments, the kernel and the rest of the root are the image's job.
# The caches are deliberately not touched: they are part of the product (see
# docs/UI_PERFORMANCE.md), and clearing them is what breaks the image paths.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cd "$here/.."

M2V_DYLIB=${M2V_DYLIB:-out/m2v/out/libmondrianmetal.dylib}
TURNIP=${TURNIP:-out/mesa-turnip/stage/libvulkan_freedreno.dylib}
HOOK=${HOOK:-out/gpu/mondrian-ui-hook.dylib}
GL=${GL:-out/gpu/mondrian-gl.dylib}
INJECT=${INJECT:-out/gpu/mondrian-inject.dylib}
SND_PLAYER=${SND_PLAYER:-out/mondrian-audio-aggregate}
CLICK=${CLICK:-out/mondrian-click.wav}
WALL=${WALL:-out/wallpaper.png}
BLUR=${BLUR:-/root/wallpaper/mondrian-wallpaper-blur.png}
# The Metal plug-in CoreAnimation loads for its device. It is not the dylib:
# without this bundle the window server falls back to Mesa GLES and says so
# only in its own lines ("CA GLES injector loaded"), while every other process
# still gets the Metal runtime.
CA_BUNDLE=${CA_BUNDLE:-out/gpu/MondrianMetal.bundle}

bash tools/wsl/attach.sh

R="python3 tools/usb-ring.py"

push() {       # remote-path, local-file, marker
	local dst=$1 src=$2 marker=$3 off i got

	[ -f "$src" ] || { echo "warning: $src not found, leaving $dst as it is" >&2; return 0; }
	off=$(python3 - "$src" "$marker" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
print(data.find(sys.argv[2].encode()))
PY
)
	for i in 1 2 3 4; do
		$R del "$dst" >/dev/null 2>&1 || true
		$R wfile "$dst" "$src" >/dev/null
		got=$($R rf "$dst" "$off" "${#marker}" 2>&1 | tail -1)
		case "$got" in *"$marker"*) echo "installed $dst"; return 0 ;; esac
	done
	echo "error: $dst did not verify (read back [$got])" >&2
	return 1
}

push /private/var/vm/libmondrianmetal.dylib "$M2V_DYLIB" "mondrian-metal: loaded"
push /private/var/vm/libvulkan_freedreno.dylib "$TURNIP" "Turnip"
push /private/var/vm/mondrian-ui-hook.dylib "$HOOK" "MONDRIAN"
push /private/var/vm/mondrian-gl.dylib "$GL" "mondrian-gl"
push /private/var/vm/mondrian-inject.dylib "$INJECT" "mondrian-gl"
push /usr/libexec/mondrian-inject.dylib "$INJECT" "mondrian-gl"
push /private/var/vm/mondrian-sound-player "$SND_PLAYER" "MONDRIAN"
push /private/var/vm/mondrian-click.wav "$CLICK" "RIFF"
push /private/var/vm/mondrian-wallpaper.png "$WALL" "IHDR"
push /private/var/vm/mondrian-wallpaper-blur.png "$BLUR" "IHDR"

# wfile cannot create the directory holding a file (0568), and a missing bundle
# is silent: CoreAnimation falls back to GLES and the UI still draws. mkdir
# first, and verify the binary by its own print format string.
ca_dir=/System/Library/Extensions/MondrianMetal.bundle
$R mkdir "$ca_dir" >/dev/null 2>&1 || true
push "$ca_dir/Info.plist" "$CA_BUNDLE/Info.plist" "plist"
push "$ca_dir/MondrianMetal" "$CA_BUNDLE/MondrianMetal" "HakiosMetal"

# Disarm, never arm: see the header. Leftover triggers from older images or
# experiments would paint staged stills over the user's wallpaper.
for t in mondrian-wallpaint mondrian-wallpaper-overlay mondrian-wallpaper-fill \
    mondrian-library-substitute mondrian-cardblur mondrian-replica-paint; do
	if $R rf "/private/var/vm/$t" 0 1 2>/dev/null | grep -q .; then
		$R del "/private/var/vm/$t" >/dev/null 2>&1 || true
		echo "disarmed /private/var/vm/$t (the system wallpaper draws)"
	fi
done
echo "done: reboot or respring, then check the home screen"
