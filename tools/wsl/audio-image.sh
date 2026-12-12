#!/bin/bash
# Build the image whose command line carries mondrianaudioprobe=2 first.
#
# That token is what starts the AW88261 pair on the CPU path; without it every
# node write answers "the pair did not start" and the speaker stays silent even
# though the HAL's IOProc runs (measured 2026-12-12). It costs 20 bytes, so the
# line drops `keepsyms=1` and `glblob=1` (docs/MONDIAN_AUDIO.md); PREV_ARGS=""
# covers the rest and the result is 602 bytes against the 607 ceiling.
#
#   tools/wsl/audio-image.sh && fastboot flash boot_a shim/out/shim-boot.img
set -euo pipefail
cd "$(dirname "$0")/../.." || exit 1
CM=$(python3 -c "from tools.boards import BOARDS; print(BOARDS['mondrian'].cmdline)")
CM=${CM/keepsyms=1 /}
CM=${CM/glblob=1/}
CMDLINE_REPLACE="mondrianaudioprobe=2 $CM" PREV_ARGS= bash tools/wsl/image.sh
python3 tools/verify-image.py
