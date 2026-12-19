#!/usr/bin/env python3
"""Call the board RDDM dump from the driver's MHI_CB_EE_RDDM callback.

The bundle's polled EXECENV check (0683) misses the RDDM state when reset_work
reloads the firmware within the 2000-loop sample interval.  Call
mondrian_wifi_rddm_dump() (defined in bsd/dev/mondrian_wifi_bundle.c by xnu
patch 0684) from ath11k_mhi_op_status_cb as soon as MHI reports the crash.
Idempotent; run by tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
src = root / "out/ath11k-src/mhi.c"
text = src.read_text()
if "mondrian_wifi_rddm_dump" in text:
    print("rddm dump callback already present")
    raise SystemExit(0)

anchor = (
    "\tcase MHI_CB_EE_RDDM:\n"
    "\t\tath11k_warn(ab, \"firmware crashed: MHI_CB_EE_RDDM\\n\");\n"
)
if text.count(anchor) != 1:
    raise SystemExit("rddm case anchor missing (%d)" % text.count(anchor))
text = text.replace(
    anchor,
    "\tcase MHI_CB_EE_RDDM:\n"
    "\t\tath11k_warn(ab, \"firmware crashed: MHI_CB_EE_RDDM\\n\");\n"
    "\t\t{\n"
    "\t\t\textern void mondrian_wifi_rddm_dump(void);\n"
    "\n"
    "\t\t\tmondrian_wifi_rddm_dump();\n"
    "\t\t}\n",
    1,
)
src.write_text(text)
print("rddm dump callback added")
