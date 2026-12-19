#!/bin/bash
# Change only the userspace side of this port and read the result in one call.
#
#   tools/wsl/cycle-userspace.sh LABEL            # push the default artifacts
#   tools/wsl/cycle-userspace.sh LABEL --no-push  # just reboot and triage
#   tools/wsl/cycle-userspace.sh LABEL \
#       /System/Library/Extensions/MondrianMetal.bundle/MondrianMetal=out/gpu/MondrianMetal.bundle/MondrianMetal
#
# The Metal stack is a dylib plus a plug-in bundle: neither needs a kernel
# build, a payload, TWRP or `fastboot flash`. A full `cycle.sh` is for
# XNU/shim changes; using it for userspace work costs a rebuild and two extra
# minutes per experiment. This script pushes with `usb-ring.py wfile`, reboots
# through the ring, waits for the ring to come back, dumps it, captures the
# screen and hands both to `tools/ring-triage.py` (which also verifies that the
# booted kernel's boot-args agree with `tools/boards.py` --- the stale-image
# trap: a failed flash silently boots the previous image and every later
# reading is about another build).
#
# Extra triage assertions go through EXPECT:
#   EXPECT="rog=RasterOrderGroups=0,bbabort=CRASH backboardd=0" \
#       tools/wsl/cycle-userspace.sh ca
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1

LABEL=${1:?usage: cycle-userspace.sh LABEL [REMOTE=LOCAL ...] [--no-push]}
shift
PUSH=1
PAIRS=()
for arg in "$@"; do
	case "$arg" in
	--no-push) PUSH=0 ;;
	*=*) PAIRS+=("$arg") ;;
	*) echo "cycle-userspace: unknown argument $arg" >&2; exit 2 ;;
	esac
done

RING=out/ring-$LABEL.txt
SHOT=out/$LABEL.png
DEFAULT_PAIRS=(
	"/private/var/vm/libmondrianmetal.dylib=out/m2v/out/libmondrianmetal.dylib"
	"/System/Library/Extensions/MondrianMetal.bundle/MondrianMetal=out/gpu/MondrianMetal.bundle/MondrianMetal"
)
if [ "$PUSH" = 1 ] && [ ${#PAIRS[@]} -eq 0 ]; then
	PAIRS=("${DEFAULT_PAIRS[@]}")
fi

bash tools/wsl/attach.sh >/dev/null 2>&1 || {
	echo "cycle-userspace: cannot attach the phone" >&2; exit 1; }

for pair in "${PAIRS[@]}"; do
	remote=${pair%%=*}
	local=${pair#*=}
	if [ ! -f "$local" ]; then
		echo "cycle-userspace: $local does not exist" >&2; exit 1
	fi
	echo "== push $local"
	python3 tools/usb-ring.py wfile "$remote" "$local" || exit 1
done

echo "== reboot"
# `usb-ring reboot` points the BCB at the bootloader (it is the flash chain's
# first step), so the system boot after this push needs a host `fastboot
# reboot`: waiting for the ring straight after it waits forever.
python3 tools/usb-ring.py reboot || exit 1
FB=${FB:-/mnt/c/platform-tools/fastboot.exe}
# The bootloader is only reachable from Windows fastboot while the device is
# *not* attached to WSL, so every round detaches it; the running shim
# (1209:0001) is the only id attach.sh may be given, because attaching the
# bootloader is what left the phone sitting in fastboot with no ring.
sleep 8
booted=0
asked=0
for _ in $(seq 1 40); do
	b=$(usbipd.exe list 2>/dev/null | grep -a '18d1:d00d' | awk '{print $1}' | head -1)
	if [ -n "$b" ]; then
		usbipd.exe detach --busid "$b" >/dev/null 2>&1
		sleep 1
	fi
	if "$FB" devices 2>/dev/null | grep -q fastboot; then
		if [ "$asked" = 0 ]; then
			# Re-activating boot_a clears ABL's retry budget and the
			# unbootable flag; without it the seventh host cycle falls
			# back to Android on boot_b (the kernel never marks the
			# boot successful). `--set-active=a` writes no partition.
			if timeout 60 "$FB" --set-active=a >/dev/null 2>&1; then
				echo "   slot a re-activated"
			else
				echo "cycle-userspace: fastboot --set-active=a failed" >&2
				exit 1
			fi
			"$FB" reboot >/dev/null 2>&1
			asked=1
			sleep 5
		fi
	fi
	if usbipd.exe list 2>/dev/null | grep -qa '1209:0001'; then
		bash tools/wsl/attach.sh >/dev/null 2>&1 || true
		if timeout 10 python3 tools/usb-ring.py pos >/dev/null 2>&1; then
			booted=1
			break
		fi
	fi
	sleep 5
done
if [ "$booted" != 1 ]; then
	echo "cycle-userspace: the ring never answered (see $RING)" >&2
	exit 1
fi
sleep 45     # let launchd/backboardd reach the state under test

echo "== dump"
timeout 180 python3 tools/usb-ring.py dump "$RING"
timeout 120 python3 tools/usb-ring.py screen "$SHOT"

expect=()
if [ -n "${EXPECT:-}" ]; then
	IFS=',' read -ra expect <<< "$EXPECT"
fi
echo "== triage"
python3 tools/ring-triage.py "$RING" ${expect[@]+"${expect[@]/#/--expect=}"}
