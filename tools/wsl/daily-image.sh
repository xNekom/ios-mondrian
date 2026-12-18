#!/bin/bash
# Build the daily image: Wi-Fi tokens, the double buffer and the current
# userspace dylibs without the diagnostic boot arguments.
#
# Drops `mondrianautolock=86400`, `mondrianbl=1024` (the kernel default is the
# same 1024), and `mondrianbt=1` (Bluetooth stays off until the BT route lands)
# to fit `mondrianwifi=1 mondrianwifistack=1` and the 607-byte userland
# ceiling; keeps `battfix`, audio, GPU sync writes, glblob=0 (the phone's
# /private/var/vm carries the current hook, bridge, GL and libOSMesa) and
# PREV_ARGS="" (no previous-boot line count). 600 bytes measured 2026-12-18.
# `mondriankeepawake=0` replaces the development hold: the hook then installs
# the idle/wake hooks with the 120 s default, blanks the panel with DCS 0x28
# on lock, wakes on input and brings the panel back with 0x29 (0668).
#
#   tools/wsl/daily-image.sh && fastboot flash boot_a shim/out/shim-boot.img
set -euo pipefail
cd "$(dirname "$0")/../.." || exit 1
CM=$(python3 - <<'PY'
from tools.boards import BOARDS
cm = BOARDS['mondrian'].cmdline
for tok in (' mondrianautolock=86400', ' mondrianbl=1024', ' mondrianbt=1'):
    cm = cm.replace(tok, '')
cm = cm.replace('mondrianfb_dbuf=0', 'mondrianfb_dbuf=1')
cm = cm.replace('glblob=1', 'glblob=0')
cm = cm.replace('mondriankeepawake=1', 'mondriankeepawake=0')
cm = ' '.join(cm.split())
print(cm + ' mondrianwifi=1 mondrianwifistack=1')
PY
)
CMDLINE_REPLACE="$CM" PREV_ARGS= bash tools/wsl/image.sh
python3 tools/verify-image.py
