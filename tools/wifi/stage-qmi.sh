#!/bin/bash
# Stage the Linux QMI helpers the ath11k flavor links (drivers/soc/qcom).
set -u
cd /root/ath12kwifi || exit 1
out=out/os-src
mkdir -p "$out"
for name in qmi_interface.c qmi_encdec.c; do
	src=deps/linux/drivers/soc/qcom/$name
	[ -f "$src" ] || { echo "missing $src"; exit 1; }
	ln -sfn "$PWD/$src" "$out/$name"
done
ls -l "$out"
