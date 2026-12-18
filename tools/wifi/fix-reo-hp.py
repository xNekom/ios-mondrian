#!/usr/bin/env python3
"""Keep HAL dst-ring walking bounded on mondrian (local fixups).

Measured on mondrian (2026-12-13):
- The shared hp word for the REO2SW1 dst ring reads 5 (then 21, 37, ...: a
  small constant bias plus entry_size per entry) while the driver walks tp
  in entry_size steps, so tp never equals cached_hp and
  ath11k_dp_process_rx loops forever inside the first NAPI poll. Subtracting
  hp % entry_size in access_begin drops the bias and lets core_start, HTC
  and WMI complete; the bias itself is still unexplained (device HP register
  reads 0 and the descriptors are zero at that point). The subtraction is
  not a mask: entry sizes are not all powers of two (the hp-init log shows
  esz 9 and 26), and masking those broke congruence with tp, wedging the
  REO status walk on the first authenticated peer (2026-12-13).
- On the join boot the REO status ring then flooded the console ring with
  "Unknown reo status type 0" (28k lines in one capture round, erasing the
  join evidence): once tp passes ring_size without equalling it, the ==
  wrap is missed and tp walks off the ring into zeroed arena forever.
  Reducing hp modulo ring_size in access_begin and wrapping tp on >= bound
  the walk; the unknown-status warn is rate-limited so a bad slot cannot
  churn the whole ring buffer again.
Idempotent; run from tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
hal = root / "out/ath11k-src/hal.c"
text = hal.read_text()

raw = "\t\thp = READ_ONCE(*srng->u.dst_ring.hp_addr);\n"
mask_old = ("\t\t/* hp masked: shared word read back 5 for a 16-unit entry (measured) */\n"
            "\t\thp &= ~(srng->entry_size - 1);\n")
slide = ("\t\t/* hp slid: shared word reads entry_size*k + bias (measured) */\n"
         "\t\thp -= hp % srng->entry_size;\n")
sanitize = ("\t\tif (srng->ring_size && hp >= srng->ring_size) {\n"
            "\t\t\t{ static unsigned grem; if (grem < 8) { grem++;\n"
            "\t\t\t  lx_log(3, \"hal: hp sanitize ring %u raw %u esz %u rsize %u\", srng->ring_id, hp, srng->entry_size, srng->ring_size); } }\n"
            "\t\t\thp %= srng->ring_size;\n"
            "\t\t}\n")

if slide in text:
    print("reo hp slide already present")
elif raw + mask_old + sanitize in text:
    hal.write_text(text.replace(raw + mask_old + sanitize,
                                raw + slide + sanitize, 1))
    print("reo hp mask replaced by slide")
elif raw + mask_old in text:
    hal.write_text(text.replace(raw + mask_old, raw + slide + sanitize, 1))
    print("reo hp slide+sanitize applied")
elif raw in text:
    hal.write_text(text.replace(raw, raw + slide + sanitize, 1))
    print("reo hp slide+sanitize applied")
else:
    raise SystemExit("access_begin hp anchor missing in %s" % hal)

text = hal.read_text()
wrap_old = "\tif (srng->u.dst_ring.tp == srng->ring_size)\n"
wrap_new = "\tif (srng->u.dst_ring.tp >= srng->ring_size)\n"
if wrap_new in text:
    print("reo tp wrap already present")
elif wrap_old in text:
    hal.write_text(text.replace(wrap_old, wrap_new, 1))
    print("reo tp wrap applied")
else:
    raise SystemExit("dst_get_next_entry wrap anchor missing in %s" % hal)

dp = root / "out/ath11k-src/dp_rx.c"
text = dp.read_text()
warn_old = "\t\t\tath11k_warn(ab, \"Unknown reo status type %d\\n\", tag);\n"
warn_new = ("\t\t\t{ static unsigned unk; if (++unk <= 16) "
            "ath11k_warn(ab, \"Unknown reo status type %d\\n\", tag); }\n")
if warn_new in text:
    print("reo unknown warn limit already present")
elif warn_old in text:
    dp.write_text(text.replace(warn_old, warn_new, 1))
    print("reo unknown warn limit applied")
else:
    raise SystemExit("reo unknown warn anchor missing in %s" % dp)

# The invalid buf_id warning also fires tens of thousands of times a second
# when the REO ring walks descriptors whose cookies are not in the idr
# (measured 2026-12-18: 83k lines and ~440 KiB/s of console traffic while the
# screen was idle). Print the first eight with the ring state, then every
# 4096th, so the ring stays readable and the walk stays cheap.
text = dp.read_text()
inv_old = ('\t\tif (unlikely(!msdu)) {\n'
           '\t\t\tath11k_warn(ab, "frame rx with invalid buf_id %d\\n",\n'
           '\t\t\t\t    buf_id);\n'
           '\t\t\tspin_unlock_bh(&rx_ring->idr_lock);\n'
           '\t\t\tcontinue;\n'
           '\t\t}\n')
inv_new = ('\t\tif (unlikely(!msdu)) {\n'
           '\t\t\tstatic unsigned inv;\n'
           '\t\t\tif (++inv <= 8 || (inv % 4096) == 0)\n'
           '\t\t\t\tath11k_warn(ab,\n'
           '\t\t\t\t    "frame rx with invalid buf_id %d ring %d mac %d tp %u hp %u n %u\\n",\n'
           '\t\t\t\t    buf_id, ring_id, mac_id,\n'
           '\t\t\t\t    srng->u.dst_ring.tp,\n'
           '\t\t\t\t    srng->u.dst_ring.cached_hp, inv);\n'
           '\t\t\tspin_unlock_bh(&rx_ring->idr_lock);\n'
           '\t\t\tcontinue;\n'
           '\t\t}\n')
if inv_new in text:
    print("reo invalid buf_id warn limit already present")
elif inv_old in text:
    dp.write_text(text.replace(inv_old, inv_new, 1))
    print("reo invalid buf_id warn limit applied")
else:
    raise SystemExit("reo invalid buf_id anchor missing in %s" % dp)

# The malformed-MSDU warnings also repeat on every background frame while the
# RX attention/length parsing is wrong for this firmware (~32 a second idle,
# measured 2026-12-18). Keep the first eight and every 4096th of each kind.
text = dp.read_text()
limits = [
    ("msdu_done bit in attention is not set",
     '\t\tath11k_warn(ab, "msdu_done bit in attention is not set\\n");\n',
     '\t\t{\n'
     '\t\t\tstatic unsigned mdone;\n'
     '\t\t\tif (++mdone <= 8 || (mdone % 4096) == 0)\n'
     '\t\t\t\tath11k_warn(ab,\n'
     '\t\t\t\t    "msdu_done bit in attention is not set n %u\\n",\n'
     '\t\t\t\t    mdone);\n'
     '\t\t}\n'),
    ("invalid msdu len",
     '\t\t\tath11k_warn(ab, "invalid msdu len %u\\n", msdu_len);\n',
     '\t\t\t{\n'
     '\t\t\t\tstatic unsigned mlen;\n'
     '\t\t\t\tif (++mlen <= 8 || (mlen % 4096) == 0)\n'
     '\t\t\t\t\tath11k_warn(ab,\n'
     '\t\t\t\t\t    "invalid msdu len %u n %u\\n",\n'
     '\t\t\t\t\t    msdu_len, mlen);\n'
     '\t\t\t}\n'),
]
for label, old, new in limits:
    if new in text:
        print("rx warn limit already present:", label)
    elif old in text:
        text = text.replace(old, new, 1)
        print("rx warn limit applied:", label)
    else:
        raise SystemExit("rx warn anchor missing (%s) in %s" % (label, dp))
dp.write_text(text)
