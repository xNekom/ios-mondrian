#!/bin/bash
# Install this port's Metal stack into /private/var/vm over the USB channel.
#
#   tools/install-mondrian-metal.sh
#
# The Metal runtime and Turnip are needed for the poster extensions to report
# `device "Turnip Adreno (TM) 725"` and for the wallpaper editor to render.
# The hook does not paint a staged wallpaper by default: the system wallpaper
# stays visible. Leftover wallpaper-override triggers are removed here.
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
for t in mondrian-wallpaint mondrian-wallpaper-overlay mondrian-wallpaper-fill \
    mondrian-library-substitute mondrian-cardblur mondrian-replica-paint; do
	$R del "/private/var/vm/$t" >/dev/null 2>&1 || true
done
echo "done: reboot or respring; the poster needs the Metal injection (mondrian_ui_hook bit 0x8)"
