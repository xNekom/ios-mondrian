#!/bin/bash
# Install the iOS-side audio clients into a running phone, over USB.
#
#   tools/wsl/install-audio-clients.sh [out/audio]
#
# The clients are ordinary iOS executables (they dlopen CoreAudio), so they
# live in /private/var/vm beside the UI hook and are started by it. The
# aggregate is the one that plays: the UI hook spawns it in `hold` mode when it
# exists, which keeps the default output and 'sOut' on an aggregate over
# Speaker (docs/MONDIAN_AUDIO.md). The play client is the system-sound probe.
#
# A wfile is not durable until it reads back: each upload is verified with the
# Mach-O magic before the script says it is done.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
out=${1:-$root/out/audio}

cd "$root"

mkdir -p "$out"
[ -f "$out/mondrian-audio-aggregate" ] ||
	bash tools/build-mondrian-audio-aggregate.sh "$out/mondrian-audio-aggregate"
[ -f "$out/mondrian-audio-play" ] ||
	bash tools/build-mondrian-audio-play.sh "$out/mondrian-audio-play"

bash tools/wsl/attach.sh

for client in mondrian-audio-aggregate mondrian-audio-play; do
	remote=/private/var/vm/$client

	echo "== $remote"
	python3 tools/usb-ring.py del "$remote" > /dev/null 2>&1 || true
	python3 tools/usb-ring.py wfile "$remote" "$out/$client"
	magic=$(python3 tools/usb-ring.py rf "$remote" 0 4 | od -An -tx1 | tr -d ' \n')
	[ "$magic" = "cffaedfe" ] || {
		echo "error: $remote does not read back as a Mach-O" >&2
		exit 1
	}
	echo "   verified Mach-O $magic"
done

echo "installed; the UI hook starts the aggregate in hold mode on the next SpringBoard"
