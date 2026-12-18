#!/bin/bash
# Build the ws-vtvenus VideoToolbox decoder plug-in (donor: ios-redfin MIT)
# against the iOS 16.5 SDK. The socket and log live in /private/var/tmp,
# which mediaserverd and the uid-501 daemon can both write; the enable marker
# stays in /private/var/vm (readable by both).
#
#   tools/build-mondrian-vtvenus.sh out/vtvenus.dylib
set -euo pipefail

out=${1:?usage: build-mondrian-vtvenus.sh OUT}
root=$(cd "$(dirname "$0")/.." && pwd)
donor=$root/research/donors/video
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}
sock=${VENUSD_SOCK:-/private/var/tmp/venusd.sock}
on=${VENUS_ON_FILE:-/private/var/vm/venus.on}
log=${VT_LOG:-/private/var/tmp/vtvenus.log}

[ -f "$donor/vtvenus.c" ] || { echo "error: $donor/vtvenus.c not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

src=$(mktemp /tmp/vtvenus.XXXXXX.c)
o1=$(mktemp /tmp/vtvenus.XXXXXX.o)
o2=$(mktemp /tmp/venus_hevc.XXXXXX.o)
trap 'rm -f "$src" "$o1" "$o2"' EXIT

# The donor hard-codes /var/local paths; rewrite them for this port.
sed -e "s|#define LOG_PATH.*|#define LOG_PATH \"$log\"|" \
    -e "s|#define OFF_FILE.*|#define OFF_FILE \"$on.off\"|" \
    -e "s|#define ON_FILE.*|#define ON_FILE \"$on\"|" \
    "$donor/vtvenus.c" > "$src"
clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -O2 -fno-common \
	-Wno-macro-redefined \
	-I"$donor" \
	-DVENUSD_SOCK="\"$sock\"" \
	"$src" -o "$o1"
clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -O2 -fno-common \
	-I"$donor" "$donor/venus_hevc.c" -o "$o2"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -dylib -adhoc_codesign \
	-install_name /System/Library/VideoDecoders/ExampleIPB.videodecoder \
	-syslibroot "$sdk" -F"$sdk/System/Library/Frameworks" \
	-framework CoreFoundation -framework CoreMedia -framework CoreVideo \
	-framework IOSurface -framework VideoToolbox \
	-L"$sdk/usr/lib" -lSystem -undefined dynamic_lookup \
	-o "$out" "$o1" "$o2"

echo "built $out (socket $sock, marker $on)"
ls -l "$out"
