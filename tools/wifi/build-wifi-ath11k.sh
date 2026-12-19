#!/bin/bash
# Compile every unit of the ath11k flavor (tools/sources-ath11k.txt) with the
# marble shim, host side, and report the first error of each failing unit.
#
#   tools/wifi/build-wifi-ath11k.sh [SRC] [OUT]
#
# SRC defaults to /root/ath12kwifi: the tree fetched by
# tools/import-marble-ath12kwifi.py with tools/prepare-ath11k.py and the
# generated mac80211/cfg80211/crypto trees staged. Linux builds one directory
# at a time; this puts the unit's own tree first and `out` next, which is how
# "cfg80211/core.h" and "net/mac80211/..." resolve here.
set -u
SRC=${1:-/root/ath12kwifi}
OUT=${2:-/root/ath11k-obj}
cd "$SRC" || exit 1
# Donor fixups that must survive a refetch of the tree (see tools/wifi/fix-scan-ssids.py).
python3 "$(cd "$(dirname "$0")" && pwd)/fix-scan-ssids.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-reo-hp.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-restart-work.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-mutex-reentry.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-wmi-history.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-force-hang.py" "$SRC" || exit 1
python3 "$(cd "$(dirname "$0")" && pwd)/fix-rddm-dump.py" "$SRC" || exit 1
R=$(clang -print-resource-dir)/include
rm -rf "$OUT" && mkdir -p "$OUT"
SUP=deps/wpa_supplicant-2.12/src/crypto
BASE=(-target arm64-apple-macos11 -mkernel -O2 -ffreestanding -fno-builtin
 -fno-common -fno-strict-aliasing -fwrapv -fno-stack-protector
 -fno-delete-null-pointer-checks -mgeneral-regs-only -momit-leaf-frame-pointer
 -std=gnu11 -Wno-incompatible-pointer-types -Werror=implicit-function-declaration
 -Wno-macro-redefined -Wno-unused-function -nostdinc
 -isystem shim/libc -isystem "$R"
 -I shim/include -I include -I out/pinned
 -DCONFIG_CFG80211=1 -DCONFIG_MAC80211=1
 -DCONFIG_ATH11K_DEBUG=1
 -DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0
 -DCONFIG_MAC80211_RC_DEFAULT='""'
 -Daes_encrypt=nw_aes_encrypt -Daes_decrypt=nw_aes_decrypt
 -Dsock_release=nw_sock_release)
dir_of() {
	case "$1" in
	ath11k) echo ath11k-src ;;
	mhi) echo mhi-src ;;
	qmi) echo os-src ;;
	*) echo "$1" ;;
	esac
}
ok=0; bad=0
: > /root/ath11k-fail.log
HOOKS=$(cd "$(dirname "$0")" && pwd)/sources-ath11k-native.txt
for list in tools/sources-ath11k.txt "$HOOKS"; do
while IFS= read -r raw; do
	row=$(echo "$raw" | sed 's/#.*//; s/^[[:space:]]*//; s/[[:space:]]*$//')
	[ -z "$row" ] && continue
	case "$row" in
	generated:*) tree=generated; src=out/${row#generated:} ;;
	deps/*) tree=deps; src=$row ;;
	*:*) tree=${row%%:*}; src=out/$(dir_of "$tree")/${row#*:} ;;
	*) tree=; src=$row ;;
	esac
	[ -f "$src" ] || { echo "missing $src" >> /root/ath11k-fail.log; bad=$((bad+1)); continue; }
	inc=""
	case "$tree" in
	mac80211) inc="-I out/mac80211" ;;
	cfg80211) inc="-I out/cfg80211" ;;
	crypto) inc="-I out/crypto -I shim/crypto -I deps/wpa_supplicant-2.12/src -I deps/wpa_supplicant-2.12/src/utils -I $SUP" ;;
	generated) inc="-I out/cfg80211 -I out/mac80211" ;;
	deps) inc="-I deps/linux/include -I deps/linux/arch/arm64/include" ;;
	esac
	case "$row" in
	src/nw_crypto_mac80211.c|src/nw_crypto.c)
		inc="$inc -I out/crypto -I out/mac80211 -I shim/crypto -I deps/wpa_supplicant-2.12/src -I deps/wpa_supplicant-2.12/src/utils -I $SUP" ;;
	src/nw_cfg80211_*)
		# These include cfg80211's core.h by bare name; it must win over
		# ath11k's own core.h.
		inc="$inc -I out/cfg80211 -I out/mac80211 -I out/ath11k-src" ;;
	src/*)
		inc="$inc -I out/ath11k-src -I out/mac80211 -I out/cfg80211 -I $SUP" ;;
	esac
	case "$row" in
	crypto:aes-siv.c)
		inc="$inc -Daes_siv_encrypt=nw_aes_siv_encrypt -Daes_siv_decrypt=nw_aes_siv_decrypt" ;;
	esac
	# Last, so "cfg80211/core.h" resolves without shadowing a unit's own headers.
	inc="$inc -I out"
	obj="$OUT/$(echo "${tree}" | tr '/' '_')_$(basename "$src" .c).o"
	# shellcheck disable=SC2086
	if clang "${BASE[@]}" $inc -include "$PWD/shim/include/lx_pci.h" -c "$src" -o "$obj" \
			2> /root/one.err; then
		ok=$((ok+1))
	else
		bad=$((bad+1))
		{ echo "== $row"; grep -E 'error:' /root/one.err | head -3; } >> /root/ath11k-fail.log
	fi
done < "$list"
done
echo "ok=$ok bad=$bad"
head -70 /root/ath11k-fail.log
