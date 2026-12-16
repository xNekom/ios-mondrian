#!/bin/bash
# Flash a built boot image into the iOS slot from the host fastboot, safely.
#
#   tools/wsl/flash-rider.sh                  # shim/out/shim-boot.img -> boot_a
#   tools/wsl/flash-rider.sh IMAGE            # another image
#   tools/wsl/flash-rider.sh --no-reboot      # leave the phone in fastboot
#
# The trap this exists for: `usbipd attach --wsl` moves the phone out of
# Windows, and the fastboot that writes the slot is a Windows binary. A flash
# step that runs while the device is still attached to WSL prints nothing useful
# and exits non-zero, and the phone then boots whatever the active slot already
# held -- which reads exactly like a build that did not change anything
# (measured 2026-12-05: two boots were diagnosed against a stale image). So this
# script detaches the device from WSL first, waits for the bootloader to
# enumerate on the host, and refuses to report success unless the write is in
# fastboot's own output.
#
# boot_b is Android's kernel and is never written here: the shim lives in
# boot_a. The slot must already be `a`; `--set-active` is left to the caller
# because a failed RAM boot needs it deliberately.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1

IMAGE=shim/out/shim-boot.img
REBOOT=1
for arg in "$@"; do
	case "$arg" in
	--no-reboot) REBOOT=0 ;;
	*) IMAGE=$arg ;;
	esac
done
[ -f "$IMAGE" ] || { echo "flash-rider: no $IMAGE" >&2; exit 1; }

FB=${FB:-/mnt/c/platform-tools/fastboot.exe}
SLOT=${SLOT:-a}
if [ "$SLOT" != a ]; then
	echo "flash-rider: refusing to write boot_$SLOT: the iOS shim lives in boot_a and boot_b is Android's kernel" >&2
	exit 1
fi

# Fastboot may be attached to WSL (a reboot through the ring leaves it that
# way): Windows fastboot cannot see it there.
detach_all() {
	local b
	for b in $(usbipd.exe list 2>/dev/null |
		grep -aE '18d1:d00d|1209:0001' | awk '{print $1}'); do
		usbipd.exe detach --busid "$b" >/dev/null 2>&1
	done
}

ok=0
for _ in $(seq 1 30); do
	detach_all
	if "$FB" devices 2>/dev/null | grep -q fastboot; then
		ok=1
		break
	fi
	sleep 3
done
[ "$ok" = 1 ] || {
	echo "flash-rider: the phone is not in fastboot on the host" >&2
	echo "  (from iOS: python3 tools/usb-ring.py reboot; from a dead boot: hold power+volume down)" >&2
	exit 1
}

cur=$("$FB" getvar current-slot 2>&1 | tr -d '\r' | sed -n 's/current-slot: *//p' | head -1)
[ "$cur" = "$SLOT" ] || {
	echo "flash-rider: current slot is '$cur', refusing to write boot_$SLOT" >&2
	exit 1
}

echo "== flash boot_$SLOT <- $IMAGE"
out=$(timeout 400 "$FB" flash "boot_$SLOT" "$(wslpath -w "$PWD/$IMAGE")" 2>&1)
rc=$?
printf '%s\n' "$out" | tail -3
if [ $rc -ne 0 ] || ! printf '%s' "$out" | grep -q 'Finished'; then
	echo "flash-rider: the write did not finish (rc=$rc); the phone still holds its old image" >&2
	exit 1
fi

if [ "$REBOOT" = 1 ]; then
	"$FB" reboot >/dev/null 2>&1
	echo "== flashed; the ring answers in about three minutes (tools/usb-ring.py pos)"
fi
