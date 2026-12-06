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
s = s.replace(anchor, patch, 1)
# hakios's metal_m2v=1 branch returns from -initWithAcceleratorPort: before the
# donor's own ca_prof_start() below it, so ca_prof=US never starts the profiler
# on this port's Metal path (measured 2026-12-06: no ca-prof line in a boot
# whose args carry ca_prof=5000). Start it before that return.
anchor2 = "\t\t\treturn [device retain];  /* (self not released:"
assert s.count(anchor2) == 1
s = s.replace(anchor2, "\t\t\tca_prof_start();\n" + anchor2, 1)
# The profiler printed "0%" for every stack: the percentage is count/400 looks
# and a work stack appears a few dozen times at most. Print the count too, and
# do not filter the thread names: the interesting thread on this port is not
# named "render" or "coreanimation" (measured 2026-12-06: every printed stack
# was mach_msg on an idle thread while the compositor produced 36-52 fps).
count_old = ('at = snprintf(line, sizeof(line), "ca-prof: %s %.0f%%:", '
             'ca_prof_table[i].name, 100.0 * ca_prof_table[i].count / looks);')
count_new = ('at = snprintf(line, sizeof(line), "ca-prof: %s %u/%u:", '
             'ca_prof_table[i].name, ca_prof_table[i].count, looks);')
assert count_old in s
s = s.replace(count_old, count_new, 1)
filter_old = ('\t\t\tif (strstr(ca_prof_table[i].name, "render") == NULL && '
              'strstr(ca_prof_table[i].name, "coreanimation") == NULL &&\n'
              '\t\t\t    strstr(ca_prof_table[i].name, "hakios") == NULL && '
              'strcmp(ca_prof_table[i].name, "(unnamed)") != 0) continue;\n')
assert filter_old in s
s = s.replace(filter_old, "\t\t\t/* every thread name: the work is not always named render */\n", 1)
# The runtime's own frame histograms (H frame-enc / frame-gpu, G commit-to-
# complete): the profiler cannot sample CoreAnimation's threads reliably (one
# sample per dump), and these answer directly whether the ~20 ms frame is
# encode, GPU, or neither.
status_old = ('\t\t\t\t\thm_print("metal2vulkan: %s | %s\\n", status, formats);\n')
assert s.count(status_old) == 1
status_new = status_old + (
    '\t\t\t\t\t{\n'
    '\t\t\t\t\t\tstatic char telemetry[8192];\n'
    '\t\t\t\t\t\tchar *row, *save;\n'
    '\t\t\t\t\t\textern size_t native_bridge_metal_telemetry(char *, size_t);\n'
    '\t\t\t\t\t\tnative_bridge_metal_telemetry(telemetry, sizeof telemetry);\n'
    '\t\t\t\t\t\tfor (row = strtok_r(telemetry, "\\n", &save); row != NULL;\n'
    '\t\t\t\t\t\t    row = strtok_r(NULL, "\\n", &save)) {\n'
    '\t\t\t\t\t\t\tif (row[0] == \'G\' || row[0] == \'H\' || row[0] == \'P\' ||\n'
    '\t\t\t\t\t\t\t    row[0] == \'L\' || row[0] == \'J\') {\n'
    '\t\t\t\t\t\t\t\thm_print("telemetry %s\\n", row);\n'
    '\t\t\t\t\t\t\t}\n'
    '\t\t\t\t\t\t}\n'
    '\t\t\t\t\t}\n')
s = s.replace(status_old, status_new, 1)
p.write_text(s)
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
