#!/bin/bash
# Build the userspace venusd adapter for /dev/mondrian-video (iOS arm64).
#
#   tools/build-mondrian-venusd.sh out/mondrian-venusd
set -euo pipefail

out=${1:?usage: build-mondrian-venusd.sh OUT}
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/mondrian-venusd.c
proto=$root/research/donors/video
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}
sock=${VENUSD_SOCK:-/private/var/tmp/venusd.sock}

[ -f "$src" ] || { echo "error: $src not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

obj=$(mktemp /tmp/mondrian-venusd.XXXXXX.o)
trap 'rm -f "$obj"' EXIT

clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -Os -fno-common \
	-Wall -Wextra -Wno-unused-parameter \
	-I"$proto" -I"$root/tools" -DVENUSD_SOCK="\"$sock\"" \
	"$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -execute -adhoc_codesign \
	-syslibroot "$sdk" \
	-L"$sdk/usr/lib" -lSystem \
	-o "$out" "$obj"

chmod 0755 "$out"
echo "built $out (socket $sock)"
ls -l "$out"
