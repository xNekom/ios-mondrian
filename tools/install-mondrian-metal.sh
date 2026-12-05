#!/bin/bash
# Install this port's Metal stack into /private/var/vm over the USB channel.
#
#   tools/install-mondrian-metal.sh
#
# Three files, and all three are needed: the provider and runtime
# (libmondrianmetal.dylib), the Vulkan driver it opens (libvulkan_freedreno,
# Turnip), and the wpaint trigger that lets the UI hook paint the still. Without
# Turnip the provider answers "mondrian-metal: no device for <process>" and the
# poster extensions abort (WallpaperKit needs Metal); with it they report
# `device "Turnip Adreno (TM) 725"` and the wallpaper editor renders.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cd "$here/.."
bash tools/wsl/attach.sh

R="python3 tools/usb-ring.py"

push() {       # remote-path, local-file, marker
	local dst=$1 src=$2 marker=$3 off i got

	[ -f "$src" ] || { echo "error: $src not found (build it first)" >&2; exit 1; }
	off=$(python3 - "$src" "$marker" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
print(data.find(sys.argv[2].encode()))
PY
)
	for i in 1 2 3 4; do
		$R del "$dst" >/dev/null 2>&1 || true
		$R wfile "$dst" "$src"
		got=$($R rf "$dst" "$off" "${#marker}" 2>&1 | tail -1)
		case "$got" in *"$marker"*) echo "installed $dst"; return 0 ;; esac
	done
	echo "error: $dst did not verify (read back [$got])" >&2
	return 1
}

push /private/var/vm/libmondrianmetal.dylib out/m2v/out/libmondrianmetal.dylib "mondrian-metal: loaded"
push /private/var/vm/libvulkan_freedreno.dylib out/mesa-turnip/stage/libvulkan_freedreno.dylib "Turnip"
push /private/var/vm/mondrian-wallpaper.png out/wallpaper.png "IHDR"
printf '1\n' > /tmp/mondrian-wallpaint
$R wfile /private/var/vm/mondrian-wallpaint /tmp/mondrian-wallpaint >/dev/null
echo "done: reboot or respring; the poster needs the Metal injection (mondrian_ui_hook bit 0x8)"
