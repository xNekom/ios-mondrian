#!/bin/bash
# Build the userland haptic client for iOS arm64, ad-hoc signed.
# Usage: bash tools/build-mondrian-haptic-client.sh out/mondrian-haptic-client
set -euo pipefail
sdk=${IOS_SDK:-/root/.local/ios-tc/sdk}
ld=${LD64_LLD:-$(command -v ld64.lld-21 || echo /usr/lib/llvm-18/bin/ld64.lld)}
src=/mnt/c/Users/Pedro/Documents/GitHub/ios-mondrian/tools/mondrian-haptic-client.c
out=${1:-/root/mondrian-hal/mondrian-haptic-client}
obj=$(mktemp /tmp/haptic-client.XXXXXX.o)
trap 'rm -f "$obj"' EXIT
clang -target arm64-apple-ios16.0 -isysroot "$sdk" -O2 -Wall -Wextra \
	-c "$src" -o "$obj"
"$ld" -arch arm64 -platform_version ios 16.0 16.0 -adhoc_codesign \
	-syslibroot "$sdk" -L"$sdk/usr/lib" -lSystem \
	-undefined dynamic_lookup -o "$out" "$obj"
chmod 0755 "$out"
echo "built $out"
ls -l "$out"
