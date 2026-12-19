#!/bin/bash
# A/B the opt-in scissor-union blit of mondrian-gl.dylib on the daily image.
#
# Run after the 12 h soak is finished (the script refuses while tools/soak-12h.sh
# is alive). It builds the current eagl.c into out/gpu, pushes both dylibs and
# the switch file to /private/var/vm, reboots through cycle-userspace.sh, runs
# the same home-page swipe workload with the switch on and then off (the switch
# is polled every 120 frames, no second reboot), saves a capture for each phase
# and prints the renderer profile/submits lines of both rings.
#
#   tools/wsl/gl-blitbox-ab.sh            # label default: glblitbox
#   LABEL=glblitbox-2 tools/wsl/gl-blitbox-ab.sh
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1

LABEL=${LABEL:-glblitbox}
OUT=out
R="python3 tools/usb-ring.py"

if pgrep -f "tools/soak-12h.sh" >/dev/null 2>&1; then
	echo "gl-blitbox-ab: the 12 h soak is still running; wait for it to finish" >&2
	exit 1
fi

if [ ! -f out/gpu/mondrian-gl.dylib ] || [ tools/gpu/eagl.c -nt out/gpu/mondrian-gl.dylib ] ||
    [ tools/gpu/gl_osmesa.c -nt out/gpu/mondrian-gl.dylib ]; then
	if [ -f tools/wsl/env-ios.sh ]; then
		# shellcheck disable=SC1091
		source tools/wsl/env-ios.sh >/dev/null 2>&1 || true
	fi
	bash tools/gpu/build.sh out/gpu "${MONDRIAN_OSMESA_DIR:-/root/osmesa-test}" || exit 1
fi
if [ ! -f out/gpu/mondrian-inject.dylib ]; then
	echo "gl-blitbox-ab: out/gpu/mondrian-inject.dylib is missing" >&2
	exit 1
fi

printf '1\n' > "$OUT/gl-blitbox-1.txt"
printf '0\n' > "$OUT/gl-blitbox-0.txt"

echo "== boot with glblitbox=1"
bash tools/wsl/cycle-userspace.sh "$LABEL-on" \
	"/private/var/vm/mondrian-gl.dylib=out/gpu/mondrian-gl.dylib" \
	"/private/var/vm/mondrian-inject.dylib=out/gpu/mondrian-inject.dylib" \
	"/private/var/vm/mondrian-gl-blitbox=out/gl-blitbox-1.txt" || exit 1

swipes() {
	bash tools/wsl/attach.sh >/dev/null 2>&1 || true
	timeout 10 $R key 3 down >/dev/null 2>&1 || true
	timeout 10 $R key 3 up >/dev/null 2>&1 || true
	sleep 4
	for _ in 1 2 3 4 5 6; do
		timeout 10 $R swipe 1300 900 200 900 250 >/dev/null 2>&1 || true
		timeout 10 $R swipe 200 900 1300 900 250 >/dev/null 2>&1 || true
	done
	sleep 2
}

echo "== phase on (glblitbox=1)"
swipes
timeout 180 $R dump "$OUT/ring-$LABEL-on.txt" >/dev/null 2>&1 || true
timeout 120 $R screen "$OUT/$LABEL-on.png" >/dev/null 2>&1 || true

echo "== phase off (glblitbox=0, live)"
bash tools/wsl/attach.sh >/dev/null 2>&1 || true
timeout 20 $R wfile /private/var/vm/mondrian-gl-blitbox "$OUT/gl-blitbox-0.txt" >/dev/null 2>&1 || exit 1
sleep 6
swipes
timeout 180 $R dump "$OUT/ring-$LABEL-off.txt" >/dev/null 2>&1 || true
timeout 120 $R screen "$OUT/$LABEL-off.png" >/dev/null 2>&1 || true

for phase in on off; do
	echo "== $phase"
	strings "$OUT/ring-$LABEL-$phase.txt" | grep -a -E \
		'mondrian-gl: scissor blit|mondrian-gl: submits:|mondrian-gl: after [0-9]+ frames|frames ended on big cores|MONDRIAN FB: fps' |
		tail -10
done
