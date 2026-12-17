#!/bin/bash
# Build the /dev/mondrian-video streaming decode client for iOS arm64.
#
#   tools/build-mondrian-video-stream.sh out/mondrian-video-stream
set -euo pipefail

out=${1:?usage: build-mondrian-video-stream.sh OUT}
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/mondrian-video-stream.c
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}

[ -f "$src" ] || { echo "error: $src not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

obj=$(mktemp /tmp/mondrian-video-stream.XXXXXX.o)
trap 'rm -f "$obj"' EXIT

clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -Os -fno-common \
	-Wall -Wextra -Wno-unused-parameter -I"$root/tools" \
	"$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -execute -adhoc_codesign \
	-syslibroot "$sdk" \
	-L"$sdk/usr/lib" -lSystem \
	-undefined dynamic_lookup \
	-o "$out" "$obj"

chmod 0755 "$out"
echo "built $out"
ls -l "$out"
