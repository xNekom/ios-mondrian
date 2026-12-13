#!/usr/bin/env python3
"""Mask the REO dst-ring head pointer to the entry boundary (local fixup).

Measured on mondrian (2026-12-13): the shared hp word for the REO2SW1 dst
ring reads 5 (then 21, 37, ...: a small constant bias plus entry_size per
entry) while the driver walks tp in entry_size steps, so tp never equals
cached_hp and ath11k_dp_process_rx loops forever inside the first NAPI poll.
Masking hp down to the entry boundary in access_begin breaks the loop and
lets core_start, HTC and WMI complete; the bias itself is still unexplained
(device HP register reads 0 and the descriptors are zero at that point).
Idempotent; run from tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
path = root / "out/ath11k-src/hal.c"
text = path.read_text()
old = "\t\thp = READ_ONCE(*srng->u.dst_ring.hp_addr);\n"
new = ("\t\thp = READ_ONCE(*srng->u.dst_ring.hp_addr);\n"
       "\t\t/* hp masked: shared word read back 5 for a 16-unit entry (measured) */\n"
       "\t\thp &= ~(srng->entry_size - 1);\n")
if new in text:
    print("reo hp mask already present")
elif old in text:
    path.write_text(text.replace(old, new, 1))
    print("reo hp mask applied")
else:
    raise SystemExit("access_begin hp anchor missing in %s" % path)
