#!/bin/bash
# Build the VirtualAudio restore dylib for iOS arm64 (xnu 0532 injects it into
# a root daemon when the boot carries mondrianvad=1).
#
#   tools/build-mondrian-vad-restore.sh out/mondrian-vad.dylib
set -euo pipefail

out=${1:?usage: build-mondrian-vad-restore.sh OUT.dylib}
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/mondrian-vad-restore.c
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}

[ -f "$src" ] || { echo "error: $src not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

obj=$(mktemp /tmp/mondrian-vad.XXXXXX.o)
trap 'rm -f "$obj"' EXIT

clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -Os -Wall \
	"$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -dylib -adhoc_codesign \
	-install_name /private/var/vm/mondrian-vad.dylib \
	-syslibroot "$sdk" -L"$sdk/usr/lib" -lSystem \
	-undefined dynamic_lookup -o "$out" "$obj"

chmod 0755 "$out"
echo "built $out"
ls -l "$out"
