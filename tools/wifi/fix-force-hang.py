#!/usr/bin/env python3
"""Export a WMI force-firmware-hang entry point for the RDDM diagnostic.

The board bundle polls /private/var/vm/mondrian-wifi-force-hang and calls
nw_wifi_force_fw_hang(), which sends WMI_FORCE_FW_HANG_CMDID with the ASSERT
type.  The firmware then enters RDDM and xnu patch 0683 logs the SMMU
syndrome and the WMI command history.  Idempotent; run by
tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
src = root / "src/nw_wifi_ath11k.c"
text = src.read_text()
if "nw_wifi_force_fw_hang" in text:
    print("force-fw-hang hook already present")
    raise SystemExit(0)

decl_anchor = "void nw_wifi_set_platform(const struct lx_platform *p) { lx_plat = p; }\n"
if text.count(decl_anchor) != 1:
    raise SystemExit("platform anchor missing (%d)" % text.count(decl_anchor))
text = text.replace(
    decl_anchor,
    "int ath11k_wmi_force_fw_hang_cmd(struct ath11k *ar, u32 type, u32 delay_time_ms);\n"
    + decl_anchor
    + "int nw_wifi_force_fw_hang(void) {\n"
    + "  struct ath11k *ar;\n"
    + "  if (!g_hw) return -ENODEV;\n"
    + "  ar = g_hw->priv;\n"
    + "  if (!ar || !ar->wmi) return -ENODEV;\n"
    + "  return ath11k_wmi_force_fw_hang_cmd(ar, ATH11K_WMI_FW_HANG_ASSERT_TYPE,\n"
    + "      ATH11K_WMI_FW_HANG_DELAY);\n"
    + "}\n",
    1,
)
src.write_text(text)
print("force-fw-hang hook added")
