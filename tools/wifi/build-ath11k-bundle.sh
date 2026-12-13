#!/bin/bash
# Compile the pinned ath11k (Linux v7.0.14) with the marble lx_* shim and pack
# it as a static archive for the XNU link.
#
#   tools/wifi/build-ath11k-bundle.sh [ATH12K_SRC]
#
# ATH12K_SRC defaults to /root/ath12kwifi: the Ath12kWifi tree fetched by
# tools/import-marble-ath12kwifi.py, copied into WSL's filesystem, with
# `tools/fetch-sources.py` (Linux deps) and `tools/prepare-ath11k.py` already
# run. The donor links its bundle with Apple's `ld -r`; LLVM 18's ld64.lld
# answers "Option `-r' is not yet implemented", so the bundle is an archive and
# the kernel link has to absorb it whole (-all_load).
#
# Measured 2026-12-13 on WSL (Ubuntu clang 18.1.3): 21 ath11k units + the shim
# compile with no errors, and the archive exports _ath11k_pci_init and
# _ath11k_core_init.
set -u
SRC=${1:-/root/ath12kwifi}
OUT=${OUT:-/root/ath11k-obj}
cd "$SRC" || exit 1
R=$(clang -print-resource-dir)/include
rm -rf "$OUT" && mkdir -p "$OUT"
FLAGS="-target arm64-apple-macos11 -mkernel -O2 -ffreestanding -fno-builtin
 -fno-common -fno-strict-aliasing -fwrapv -fno-stack-protector
 -fno-delete-null-pointer-checks -mgeneral-regs-only -momit-leaf-frame-pointer
 -std=gnu11 -Wno-incompatible-pointer-types -Werror=implicit-function-declaration
 -nostdinc -isystem shim/libc -isystem $R
 -I shim/include -I include -I out/pinned -I out/ath11k-src
 -include $PWD/shim/include/lx_pci.h"
ok=0; bad=0
while IFS= read -r row; do
	row=$(echo "$row" | sed 's/#.*//; s/^[[:space:]]*//; s/[[:space:]]*$//')
	[ -z "$row" ] && continue
	case "$row" in ath11k:*) name=${row#ath11k:} ;; *) continue ;; esac
	src=out/ath11k-src/$name
	[ -f "$src" ] || { bad=$((bad+1)); continue; }
	clang $FLAGS -c "$src" -o "$OUT/ath11k_$(basename "$name" .c).o" 2>/dev/null \
		&& ok=$((ok+1)) || { bad=$((bad+1)); echo "fail $name"; }
done < tools/sources-ath11k.txt
clang $FLAGS -c shim/src/lx_rt.c -o "$OUT/shim_lx_rt.o" 2>/root/lx_rt.err \
	|| { echo "shim failed"; grep -E 'error:' /root/lx_rt.err | head -5; exit 1; }
echo "ath11k ok=$ok bad=$bad"
/usr/lib/llvm-18/bin/llvm-ar rcsD /root/libath11k.a "$OUT"/*.o || exit 1
ls -l /root/libath11k.a
