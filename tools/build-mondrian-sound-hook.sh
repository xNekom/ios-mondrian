#!/bin/bash
# Build the system-sound interposer dylib. The UI hook dlopens it in SpringBoard
# only, so a daemon without AudioToolbox never sees the tuple.
#
#   tools/build-mondrian-sound-hook.sh out/mondrian-sound-hook.dylib
set -euo pipefail
out=${1:?usage: build-mondrian-sound-hook.sh OUT}
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/mondrian-sound-hook.c
sdk=${IOS_SDK:-/root/sdks/iPhoneOS16.5.sdk}
ld=${LD64_LLD:-/usr/lib/llvm-18/bin/ld64.lld}

[ -f "$src" ] || { echo "error: $src not found" >&2; exit 1; }
[ -d "$sdk" ] || { echo "error: iOS SDK not found at $sdk" >&2; exit 1; }

obj=$(mktemp /tmp/mondrian-sound-hook.XXXXXX.o)
trap 'rm -f "$obj"' EXIT

clang -target arm64-apple-ios16.0 -isysroot "$sdk" -c -Os -fno-common \
	-Wall -Wextra "$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -dylib -adhoc_codesign \
	-syslibroot "$sdk" \
	-L"$sdk/usr/lib" -lSystem \
	-undefined dynamic_lookup \
	-install_name /private/var/vm/mondrian-sound-hook.dylib \
	-o "$out" "$obj"
echo "built $out"
