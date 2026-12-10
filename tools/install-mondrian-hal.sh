#!/bin/bash
# Install the mondrian speaker HAL into the root over the USB command channel.
#
#   tools/install-mondrian-hal.sh out/MondrianAudio.driver
#
# iOS loads HAL drivers as flat bundles from /System/Library/Audio/Plug-Ins/HAL,
# and this root mounts read-only for userland: the kernel writes the files as
# root, which is what `wfile` does. The HAL gets its own MondrianAudio.driver
# bundle with its own Info.plist, and the stock AppleAOPAudioPlugin.driver is
# left untouched: a manager whose HALB_CFPlugIn::GetBundleID() is NULL is
# inserted into HALS_System with a NULL sort key and the next insert dies in
# CoreFoundation (docs/REFERENCE_FINDINGS.md). A file that a process has mapped
# must not be truncated under it, so the old binary is deleted first and
# mediaserverd comes back with the new copy.
#
# docs/MONDIAN_AUDIO.md has the derivation: without the dyld-shared-cache patch
# (tools/dsc-patch.py) CoreAudio never lists this device, so install the bundle
# and the cache patch together.
set -euo pipefail

drv=${1:?usage: install-mondrian-hal.sh OUT/MondrianAudio.driver}
for f in MondrianAudio Info.plist; do
	[ -f "$drv/$f" ] || { echo "error: $drv/$f not found" >&2; exit 1; }
done

here=$(cd "$(dirname "$0")" && pwd)
cd "$here/.."
bash tools/wsl/attach.sh
dest=/System/Library/Audio/Plug-Ins/HAL/MondrianAudio.driver

python3 tools/usb-ring.py mkdir "$dest" >/dev/null 2>&1 || true
python3 tools/usb-ring.py del "$dest/MondrianAudio" >/dev/null 2>&1 || true
python3 tools/usb-ring.py wfile "$dest/MondrianAudio" "$drv/MondrianAudio"
python3 tools/usb-ring.py wfile "$dest/Info.plist" "$drv/Info.plist"
echo "installed $dest (reboot to load it)"
