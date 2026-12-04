#!/bin/bash
# Build the aggregate route client as an iOS arm64 executable.
#
#   tools/build-mondrian-audio-aggregate.sh out/mondrian-audio-aggregate
#
# Same shape as build-mondrian-audio-play.sh: CoreAudio is dlopen()ed, so the
# only link inputs are libSystem. docs/MONDIAN_AUDIO.md explains why the route
# is an aggregate over the plug-in's Speaker rather than the plug-in device.
set -euo pipefail

out=${1:?usage: build-mondrian-audio-aggregate.sh OUT}
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/mondrian-audio-aggregate.c
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}

[ -f "$src" ] || { echo "error: $src not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

obj=$(mktemp /tmp/mondrian-audio-aggregate.XXXXXX.o)
trap 'rm -f "$obj"' EXIT

clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -Os -fno-common \
	-Wall -Wextra -Wno-unused-parameter \
	"$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -execute -adhoc_codesign \
	-syslibroot "$sdk" \
	-L"$sdk/usr/lib" -lSystem \
	-undefined dynamic_lookup \
	-o "$out" "$obj"

chmod 0755 "$out"
echo "built $out"
ls -l "$out"
