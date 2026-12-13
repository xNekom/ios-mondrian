#!/usr/bin/env python3
"""Compile the whole Ath12kWifi bundle (sources.txt) with the shim, host-side.

  tools/wifi/build-wifi-bundle.py [SRC] [OUT]

SRC defaults to /root/ath12kwifi (the imported tree copied into WSL, with
fetch-sources.py and prepare.sh run). Mirrors the donor's jobs_for(): one
translation unit per row of tools/sources.txt, with the include directory the
row's tree needs. Reports how many units compile and the first errors per unit.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

SRC = Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
OUT = Path(sys.argv[2] if len(sys.argv) > 2 else "/root/wifi-obj")
DIRS = {"ath11k": "ath11k-src", "ath12k": "ath12k-src", "mhi": "mhi-src",
        "qmi": "os-src", "mac80211": "mac80211", "cfg80211": "cfg80211",
        "crypto": "crypto", "generated": ""}

resource = subprocess.check_output(["clang", "-print-resource-dir"], text=True).strip()
OPTS = ["-target", "arm64-apple-macos11", "-mkernel", "-O2", "-ffreestanding",
        "-fno-builtin", "-fno-common", "-fno-strict-aliasing", "-fwrapv",
        "-fno-stack-protector", "-fno-delete-null-pointer-checks",
        "-mgeneral-regs-only", "-momit-leaf-frame-pointer", "-std=gnu11",
        "-Wno-incompatible-pointer-types", "-Werror=implicit-function-declaration",
        "-Wno-nullability-completeness", "-DCONFIG_ATH11K_DEBUG",
        "-DCONFIG_CFG80211=1", "-DCONFIG_MAC80211=1",
        "-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0", '-DCONFIG_MAC80211_RC_DEFAULT=""',
        "-nostdinc", "-isystem", str(SRC / "shim/libc"), "-isystem",
        str(Path(resource) / "include"), "-include", "lx_pci.h"]
for d in ("shim/include", "include", "out/pinned", "src", "out"):
    OPTS += ["-I", str(SRC / d)]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    ok = bad = 0
    fails = []
    for raw in (SRC / "tools/sources.txt").read_text().splitlines():
        row = raw.split("#")[0].strip()
        if not row:
            continue
        tree, name = row.split(":", 1) if ":" in row else ("", row)
        source = SRC / "out" / DIRS[tree] / name if tree else SRC / name
        if not source.is_file():
            fails.append((str(source), ["missing"]))
            bad += 1
            continue
        includes = [DIRS[tree]] if tree in DIRS and tree != "generated" else []
        if tree == "generated" or name.startswith("src/nw_cfg80211_"):
            includes = ["cfg80211"]
        elif name == "src/nw_fils.c":
            includes = ["mac80211"]
        elif name == "src/nw_crypto_mac80211.c":
            includes = ["crypto", "mac80211"]
        elif name.startswith("src/"):
            includes = ["ath11k-src"]
        extra = []
        if "crypto" in includes:
            extra += ["-I", str(SRC / "shim/crypto")]
        for inc in includes:
            extra += ["-I", str(SRC / "out" / inc)]
        if tree == "crypto" and name == "aes-siv.c":
            extra += ["-Daes_siv_encrypt=nw_aes_siv_encrypt",
                      "-Daes_siv_decrypt=nw_aes_siv_decrypt"]
        obj = OUT / ("%s_%s.o" % (tree or "native", source.stem))
        cmd = ["clang", "-c"] + extra + OPTS + [str(source), "-o", str(obj)]
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode == 0:
            ok += 1
        else:
            bad += 1
            errs = [l for l in result.stderr.splitlines() if "error:" in l][:3]
            fails.append((str(source), errs))
    print("ok=%d bad=%d" % (ok, bad))
    for source, errs in fails[:12]:
        print("==", source)
        print("\n".join(errs))


if __name__ == "__main__":
    main()
