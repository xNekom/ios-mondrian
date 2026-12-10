#!/bin/bash
# Put the touch image where the kernel reads it: a 256 KiB area in front of the
# log ring at the end of the ROOT partition, so the driver needs no file system.
#
#   PART=darwin tools/flash-touch-firmware.sh FIRMWARE.bin [CONFIG_GROUP.bin]
#
# PART defaults to `darwin`, the iOS root in the dual-boot layout (Android owns
# `userdata` there). On a single-boot image the root is `userdata`:
# PART=userdata. The area follows `ufsroot` because the ring and the firmware
# read `su.first_block + su.nblocks` of the root partition in
# `bsd/dev/mondrian_ufs.c`.
#
# The config group defaults to goodix_cfg_group_m11a.bin next to the firmware.
# tools/mk-touch-blob.py repacks both files into the single blob the kernel
# expects (firmware package plus the config as a seventh section). Needs the
# phone in a recovery with adb (OrangeFox); writes nothing else in userdata.
set -euo pipefail

blob=${1:?usage: flash-touch-firmware.sh FIRMWARE.bin [CONFIG_GROUP.bin]}
[ -f "$blob" ] || { echo "error: $blob not found" >&2; exit 1; }
cfg=${2:-$(dirname "$blob")/goodix_cfg_group_m11a.bin}
[ -f "$cfg" ] || { echo "error: $cfg not found" >&2; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
# The blob is built inside the repository: a Windows adb called from WSL only
# sees C:\ paths, and /tmp is a WSL path it cannot open.
image=$here/../out/touch-blob.bin
mkdir -p "$here/../out"
"$here/mk-touch-blob.py" "$blob" "$cfg" "$image"

bytes=$(wc -c < "$image" | tr -d ' ')
# 64 blocks, in step with MONDRIAN_FW_BLOCKS in bsd/dev/mondrian_ufs.c.
if [ "$bytes" -gt $((64 * 4096)) ]; then
	echo "error: the blob is larger than the 64-block area" >&2
	exit 1
fi

dev=/dev/block/by-name/${PART:-darwin}
sectors=$(adb shell "cat /sys/class/block/\$(basename \$(readlink -f $dev))/size" | tr -d '\r')
case "$sectors" in
''|*[!0-9]*) echo "error: cannot read the size of $dev" >&2; exit 1 ;;
esac
# sysfs counts 512-byte sectors; the ring is the last 1025 4 KiB blocks.
seek=$((sectors / 8 - 1025 - 64))
echo "userdata is $((sectors / 8)) blocks; writing $bytes bytes at block $seek"

tmp=$(mktemp /tmp/touch-fw.XXXXXX)
cp "$image" "$tmp"
rm -f "$image"
# adb push takes a path in the adb's own world: a Windows adb (the WSL setup)
# needs C:\..., a native one takes the path as it is. Piping the blob into
# `adb shell dd` instead is not an option: it arrived corrupted (measured
# 2026-12-03, the readback checksum differed), which is why the push plus a
# device-side dd and a readback are the sequence here.
push=$image
case "$(command -v adb)" in
*.exe) push=$(wslpath -w "$image") ;;
esac
if ! adb push "$push" /data/local/tmp/touch-fw.bin >/dev/null 2>&1; then
	# The resolved `adb` may be the other one (a Windows adb resolves `adb`
	# to a path without `.exe`), so try the other spelling of the same file.
	case "$push" in
	/*) push=$(wslpath -w "$image") ;;
	*) push=$image ;;
	esac
	adb push "$push" /data/local/tmp/touch-fw.bin >/dev/null
fi
adb shell "dd if=/data/local/tmp/touch-fw.bin of=$dev bs=4096 seek=$seek conv=notrunc 2>&1 | tail -1"
blocks=$(( (bytes + 4095) / 4096 ))
want=$(md5sum "$image" | cut -d' ' -f1)
got=$(adb shell "dd if=$dev bs=4096 skip=$seek count=$blocks 2>/dev/null | head -c $bytes | md5sum" | tr -d '\r' | cut -d' ' -f1)
adb shell 'rm -f /data/local/tmp/touch-fw.bin'
if [ "$want" != "$got" ]; then
	echo "error: readback differs (wrote $want, read $got)" >&2
	exit 1
fi
echo "verified $bytes bytes at block $seek ($want)"
echo "done; boot the kernel and look for 'MONDRIAN TOUCH: firmware' in the log"
