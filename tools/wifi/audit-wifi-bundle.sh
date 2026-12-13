#!/bin/bash
# Pack the ath11k-flavor objects into libwifi.a and print the imports that no
# archive member defines, i.e. what the kernel image has to provide.
set -u
OBJ=${1:-/root/ath11k-obj}
OUT=${2:-/root/libwifi.a}
NM=/usr/lib/llvm-18/bin/llvm-nm
AR=/usr/lib/llvm-18/bin/llvm-ar
cd "$OBJ" || exit 1
rm -f "$OUT"
$AR rcsD "$OUT" ./*.o || exit 1
echo "archive $(ls -l "$OUT" | awk '{print $5}') bytes, $($AR t "$OUT" | wc -l) members"
$NM --defined-only "$OUT" 2>/dev/null | awk '$2 ~ /^[TtDdBbRrSsWw]$/ {print $3}' | sort -u > /root/wifi-defined.txt
$NM -u "$OUT" 2>/dev/null | grep -v ':$' | awk 'NF {print $NF}' | sort -u > /root/wifi-undef.txt
comm -23 /root/wifi-undef.txt /root/wifi-defined.txt > /root/wifi-missing.txt
echo "defined $(wc -l < /root/wifi-defined.txt) undefined $(wc -l < /root/wifi-undef.txt) missing $(wc -l < /root/wifi-missing.txt)"
head -80 /root/wifi-missing.txt
