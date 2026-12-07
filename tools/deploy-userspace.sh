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
#   mondrian-ui-hook.dylib   the UI hook (the kernel's own copy needs a writable
#                            /private/var/vm, which this unit has never had)
#   mondrian-wallpaper.png   the stock still the hook paints behind the icons,
#   mondrian-wallpaper-blur.png  and its blur, the App Library's card material
#   mondrian-wallpaint       the trigger that makes the hook paint the still
#
# The boot arguments, the kernel and the rest of the root are the image's job.
# The caches are deliberately not touched: they are part of the product (see
# docs/UI_PERFORMANCE.md), and clearing them is what breaks the image paths.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cd "$here/.."

M2V_DYLIB=${M2V_DYLIB:-out/m2v/out/libmondrianmetal.dylib}
TURNIP=${TURNIP:-out/mesa-turnip/stage/libvulkan_freedreno.dylib}
HOOK=${HOOK:-out/mondrian-ui-hook.dylib}
WALL=${WALL:-out/wallpaper.png}
BLUR=${BLUR:-/root/wallpaper/mondrian-wallpaper-blur.png}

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
push /private/var/vm/mondrian-wallpaper.png "$WALL" "IHDR"
push /private/var/vm/mondrian-wallpaper-blur.png "$BLUR" "IHDR"

printf '1\n' > /tmp/mondrian-wallpaint
$R del /private/var/vm/mondrian-wallpaint >/dev/null 2>&1 || true
$R wfile /private/var/vm/mondrian-wallpaint /tmp/mondrian-wallpaint >/dev/null
echo "installed /private/var/vm/mondrian-wallpaint"
echo "done: reboot or respring, then check the home screen"
