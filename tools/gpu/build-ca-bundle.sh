#!/bin/bash
# Build the CoreAnimation Metal plug-in bundle over this port's bridge.
#
#   tools/gpu/build-ca-bundle.sh
#
# hakios's CoreAnimation plug-in (oosexgang/hakios-xnu-kernel, MIT, pinned)
# carries a metal_m2v=1 branch that takes the device from
# native_bridge_metal_open -- this port's AdrenoMetal/metal2vulkan/Turnip
# stack. It compiles against the hakios-metal C header, so this script keeps a
# stub of that core (the branch returns before any of it runs) and links the
# plug-in against out/m2v/out/frontend.o + libadreno_metal_bridge.a.
#
# The CA shader selection is patched to use the non-raster-order-group variant
# (Xhf instead of Xghfc): Turnip has no fragment shader interlock, and the
# translator refuses those pipelines. Its origin (vcvkk/darwin-redwood) is
# marked "to verify" in docs/REFERENCE_PORTS.md: build it, do not vendor it.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
SDK=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
base=https://raw.githubusercontent.com/oosexgang/hakios-xnu-kernel/2631f5d7d4f9d7322aca60991b34ba465dec343b
out=$root/out/gpu/MondrianMetal.bundle
src=${HMB_CA_SRC:-/root/HakiosMetalCA.m}

[ -f "$root/out/m2v/out/frontend.o" ] ||
	{ echo "build the stack first: tools/mk-m2v-ios.sh" >&2; exit 1; }

if [ ! -f "$src" ]; then
	curl -fsSL -o "$src" "$base/userland/src/HakiosMetalCA.m"
fi

python3 - "$src" <<'PY'
import sys, pathlib
p = pathlib.Path(sys.argv[1] + ".2v.m")
s = pathlib.Path(sys.argv[1]).read_text()
s = s.replace("/redwood/lib/libvulkan_freedreno.dylib",
              "/private/var/vm/libvulkan_freedreno.dylib")
anchor = "\tif (variant == nil) {\n\t\treturn NULL;\n\t}\n"
patch = """\t/* Turnip has no fragment shader interlock: prefer CoreAnimation's
\t * non-raster-order-group variant (Xhf) over the Xghfc one. */
\tif (chosen != nil && [chosen rangeOfString:@"Xghfc"].location != NSNotFound) {
\t\tNSString *alt = [chosen stringByReplacingOccurrencesOfString:@"Xghfc" withString:@"Xhf"];
\t\tif (hm_ca_variants[alt] != nil) {
\t\t\thm_print("metal2vulkan: no interlock, %s instead of %s\\n",
\t\t\t    [alt UTF8String], [chosen UTF8String]);
\t\t\tchosen = alt;
\t\t\tvariant = hm_ca_variants[alt];
\t\t}
\t}
""" + anchor
assert anchor in s
p.write_text(s.replace(anchor, patch, 1))
PY

rm -rf "$out"
mkdir -p "$out"
clang -target arm64-apple-ios16.0 -isysroot "$SDK" -O2 -fno-objc-arc -c \
	"$root/tools/gpu/hakios-metal/hakios_stubs.c" -o "$out/stubs.o"
clang -target arm64-apple-ios16.0 -isysroot "$SDK" -O2 -fno-objc-arc \
	-I "$root/tools/gpu/hakios-metal" -bundle -o "$out/MondrianMetal" \
	-x objective-c "$src.2v.m" -x none \
	"$root/out/m2v/out/frontend.o" "$root/out/m2v/out/libadreno_metal_bridge.a" \
	"$out/stubs.o" \
	-framework Foundation -framework Metal -framework IOKit -framework IOSurface \
	-framework CoreFoundation -lc++ -lobjc \
	-Wl,-platform_version,ios,16.0,16.0 \
	--ld-path=$(command -v ld64.lld-21 || echo /usr/lib/llvm-18/bin/ld64.lld)
cp "$root/tools/gpu/MondrianMetalCA.plist" "$out/Info.plist"
rm -f "$out/stubs.o"
file "$out/MondrianMetal"
echo "built $out: tools/make-metal-plugin-bundle.sh --install pushes it"
