#!/usr/bin/env python3
"""Fix the donor shim's scan request: ssids must be NULL when n_ssids is 0.

cfg80211's rdev_scan rejects a request with ssids set but n_ssids == 0
(WARN_ON_ONCE + -EINVAL), which is exactly what a wildcard scan builds.
Idempotent; run from tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
path = root / "src/nw_cfg80211_control.c"
text = path.read_text()
old = """  request->req.ssids = (void *)((u8 *)request + ssid_offset);
  request->req.n_ssids = ssid_bytes / 33;"""
new = """  request->req.n_ssids = ssid_bytes / 33;
  request->req.ssids = request->req.n_ssids ?
      (void *)((u8 *)request + ssid_offset) : NULL;"""
if new in text:
    print("scan ssids fix already present")
elif old in text:
    path.write_text(text.replace(old, new, 1))
    print("scan ssids fix applied")
else:
    raise SystemExit("scan ssids anchor missing in %s" % path)
