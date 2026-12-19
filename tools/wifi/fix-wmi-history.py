#!/usr/bin/env python3
"""Keep a short WMI command history for the RDDM crash report.

The firmware crash path (MHI_CB_EE_RDDM) has no trigger yet and the last
commands sent before it are the first thing a diagnosis needs. Record the last
16 WMI command ids in a global ring in ath11k_wmi_cmd_send(); the XNU board
glue logs them when bundle_execenv() reports RDDM. Idempotent; run from
tools/wifi/build-wifi-ath11k.sh against the donor tree.

The globals go before ath11k_wmi_cmd_send_nowait and the store inside
ath11k_wmi_cmd_send, leaving fix-restart-work.py's anchor (held_back helper
followed directly by int ath11k_wmi_cmd_send) intact.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
wmi = root / "out/ath11k-src/wmi.c"
text = wmi.read_text()
if "nw_wmi_history" in text:
    print("wmi history already present")
    raise SystemExit(0)

decl_anchor = (
    "static int ath11k_wmi_cmd_send_nowait(struct ath11k_pdev_wmi *wmi, struct sk_buff *skb,\n"
)
if text.count(decl_anchor) != 1:
    raise SystemExit("wmi nowait anchor missing (%d)" % text.count(decl_anchor))
decl = "unsigned int nw_wmi_history[16];\nunsigned int nw_wmi_history_n;\n\n"
text = text.replace(decl_anchor, decl + decl_anchor, 1)

send_anchor = (
    "\tstruct ath11k_base *ab = wmi_ab->ab;\n"
    "\n"
    "\tmight_sleep();\n"
    "\n"
    "\tif (ab->hw_params.credit_flow) {\n"
)
if text.count(send_anchor) != 1:
    raise SystemExit("wmi send body anchor missing (%d)" % text.count(send_anchor))
text = text.replace(
    send_anchor,
    "\tstruct ath11k_base *ab = wmi_ab->ab;\n"
    "\n"
    "\tmight_sleep();\n"
    "\tnw_wmi_history[(nw_wmi_history_n++) & 15] = cmd_id;\n"
    "\n"
    "\tif (ab->hw_params.credit_flow) {\n",
    1,
)
wmi.write_text(text)
print("wmi history added")
