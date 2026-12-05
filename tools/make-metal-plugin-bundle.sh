#!/bin/bash
# Build the Metal driver bundle CoreAnimation loads from IOAcceleratorES.
#
#   tools/make-metal-plugin-bundle.sh [--install]
#
# The bundle is the plugin half of the accelerator: `0114` publishes
# IOAcceleratorES empty, and CoreAnimation only looks for a Metal renderer when
# that service names one (MetalPluginName/MetalPluginClassName), which 0567
# adds behind `mondrianmetalca=1`. iOS keeps driver bundles at
# /System/Library/Extensions (measured: AGXMetalA11.bundle lives there), so
# --install writes /System/Library/Extensions/MondrianMetal.bundle and verifies
# both files by reading their first bytes back.
#
# The executable is the principal class only: it opens libmondrianmetal.dylib
# (tools/install-mondrian-metal.sh put it in /private/var/vm) and answers the
# device Metal asks for. Nothing of the frontend is linked twice.
set -euo pipefail

SDK=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/out/gpu/MondrianMetal.bundle

[ -d "$SDK" ] || { echo "no iOS SDK at $SDK (set IOS_SDK)" >&2; exit 1; }
rm -rf "$out"
mkdir -p "$out"

clang -target arm64-apple-ios16.0 -isysroot "$SDK" -O2 -fno-objc-arc \
	-bundle -o "$out/MondrianMetal" \
	"$root/tools/gpu/MondrianMetalPlugin.m" \
	-framework Foundation -framework Metal -framework IOKit \
	-Wl,-platform_version,ios,16.0,16.0 \
	--ld-path=$(command -v ld64.lld-21 || echo /usr/lib/llvm-18/bin/ld64.lld)

cp "$root/tools/gpu/MondrianMetalPlugin.plist" "$out/Info.plist"
file "$out/MondrianMetal"
echo "built $out"

if [ "${1:-}" = "--install" ]; then
	cd "$root"
	bash tools/wsl/attach.sh
	remote=/System/Library/Extensions/MondrianMetal.bundle
	R="python3 tools/usb-ring.py"
	# wfile replaces a file but cannot make the directory holding it (0568).
	$R mkdir "$remote"
	for pair in "Info.plist:$out/Info.plist" "MondrianMetal:$out/MondrianMetal"; do
		name=${pair%%:*}
		local_path=${pair#*:}
		$R del "$remote/$name" >/dev/null 2>&1 || true
		$R wfile "$remote/$name" "$local_path"
	done
	first=$($R rf "$remote/Info.plist" 0 6 2>&1 | tail -1)
	case "$first" in
	bplist|bplist*|'<?xml'*) echo "installed $remote" ;;
	*) echo "error: $remote/Info.plist does not read back, got [$first]" >&2; exit 1 ;;
	esac
fi
