# Camera on mondrian

The live DTB has the ISP/CAS/CIQ blocks and six `csiphy` instances, but no
sensor child under any camera bus, so there is no I2C address or CSI lane
mapping to bind a capture driver to. `0524` gives the ring a `si [bus]`
command that bit-bangs I2C on the pads the DTB does name: `cci0_active` uses
gpio110/111, `cci1_active` gpio112/113 and `cci2_active` gpio114/115.
`0525` powers the domain before the scan using the register facts from
`clk-camcc-sm8450.c`: `cam_cc_titan_top_gdsc` at CAMCC+`0x131dc` and the CCI
branch enables at `0x13144`/`0x13160`. `0526` tries the opposite SDA/SCL order.

## Measured 2026-11-29

    si bus 0 gpio 110/111: gdsc=0022f001 ->f822f000 cbcr=00000001 stretch@08 found=0
    si bus 1 gpio 112/113: gdsc=f822f000 cbcr=00000001 stretch@08 found=0
    si bus 2 gpio 114/115: gdsc=f822f000 cbcr=00000001 stretch@08 found=0

The GDSC reaches `PWRSTS_ON` (bit 31), both CCI branches read as enabled,
and the scan is identical with either pin order: no address in `0x08..0x77`
ACKs, and SCL never releases at the first address. There is no camera sensor
answering on any CCI bus on this board. That closes the bus-discovery lead:
do not write a capture driver until a device responds, and do not spend
another boot on the GDSC, the pin order or `si` itself. The three ring
commands remain implemented (`sr`/`sw` are still unassigned) so they can be
reused if a sensor is later found on another bus.
