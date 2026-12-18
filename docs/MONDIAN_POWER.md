# Battery, heat and idle

The port boots to SpringBoard with the GPU drawing, shows a battery level in the
status bar, and still gets hot. Nothing on the AP turns charging on or off, so
the level is a measurement and the charger is the bootloader's business. Both
are measured here, not guessed. This is the work list for
`docs/MONDIAN_PORT.md` §5. It also covers the two other PMIC blocks the port
drives: the thermal sensors and the haptics driver.

## Battery

**There is no SPMI fuel gauge on this board.** `pm8350b@3` carries only the
temp alarm, PBS, pinctrl, BCL, haptics and AMOLED blocks; the charger is
`qcom,battery_charger`, a child of `pmic_glink` on the ADSP's
`PMIC_RTR_ADSP_APPS` rpmsg. `0669` now serves that channel as a BATTMGR
client, so the real fuel-gauge values replace the VADC estimate once the
ADSP is up (`docs/MONDIAN_REFERENCE.md`).

### BATTMGR over PMIC_RTR_ADSP_APPS (measured 2026-12-18)

The ADSP opens `PMIC_RTR_ADSP_APPS` itself, so `0669` registers a second
channel on the ADSP GLINK transport with four 1 KiB receive intents and waits
for the remote OPEN (`open_now = 0`, which records the channel id on OPEN and
does not need the old OPEN_ACK probe patches). The ADSP glink worker stays
alive after the audio probe so it keeps polling: the render loop calls the
PMIC service after every `qcom_glink_poll`. The 28-byte enable request (owner
32778, type 2 NOTIFY, opcode 4) is answered in a 16-byte message; then one
24-byte property request (`BAT_PROPERTY_GET` `0x30`, or USB `0x32`) is in
flight with a 2 s timeout, and opcode 7 notifications (`0x30`/`0x80`/`0x81`/
`0x83`) trigger an immediate refresh. Replies arrive in 1-7 ms.

Measured SM8475 vendor map (Linux's sm8350 map is shifted by one at the upper
properties): 4 = capacity in 0.01 % (`10000` = 100 %), 7 = voltage in uV
(`4444000` = 4.444 V), 9 = signed current in uA (positive charging: `-420`
mA on status 2, `+300` mA on status 1), 13 = temperature in 0.01 C (`3890` =
38.9 C), 16 = cycle count (`22`), 17 = design capacity in uAh (`5160000` =
5160 mAh), 18 = full-charge capacity in uAh (`4746000` = 4746 mAh), 0 =
status (1 charging, 2 discharging) and USB property 0 = online.
`MondrianPowerSource::updatePmic` publishes these into the same
`IOPMPowerSource` (mAh capacity, mV, mA, centi-C temperature, cycle count,
`AppleRaw*` and legacy dictionary), logs only on change, and stops the VADC
sample from overwriting it; the boot log shows external/charging moving
`1/0 -> 1/1 -> 0/0 -> 1/1` as the firmware settles. The VADC read below stays
as the pre-ADSP fallback. Charger control: `0670` adds the USB command `battctl get PROP` and
`battctl set PROP VALUE`, which queues one 0x30/0x31 BAT_PROPERTY request on
the same ADSP service (one in flight, 2 s timeout) and returns the reply and
result. Measured GETs (1-4 ms each): 0 status (4 full, 1 charging,
2 discharging), 1 health, 2 present, 3 charge type, 4 capacity 10000, 5 SOH
94, 6 OCV 4423000, 7 voltage 4413000, 8 max voltage 4415000, 9 current
379000 uA, 10 and 12 both 2000000, 11 12400000, 13 temperature 3620
(36.2 C), 14 technology 3, 15 charge counter 4746, 16 cycles 22, 17 design
5160000, 18 full 4746000, 19 model `M11A`, 20 0, 21 0xffff, 22 100000,
23 10000000, 24 5000000, 25/26 0; 27-40 answer result 514. The 24-26 block
is the likely charge-control map (mainline SM8350 has CHG_CTRL_EN 24,
START 25, END 26), but 24 does not read as a boolean and the mainline
charge-limit SET goes through opcode 0x48 (`enable/target_soc/delta_soc`).
`0671` adds `battctl limit ENABLE TARGET DELTA` on the same mailbox to send
that 0x48 body and return its reply word. On the 0671 kernel (banner
15:48:17) `battctl limit 0 100 5` and `battctl limit 1 80 5` both returned
`rc=-1` after the 2 s timeout (`pmic ctl limit timeout`) while property GETs
still answered in 1-4 ms, so this firmware/app does not answer opcode 0x48 in
the 24-byte layout sent; 0x48's payload size/layout or opcode still needs
verification against qcom_battmgr. 0x31 GET/SET remain the only tested
control path; no charging limit has been applied on the phone.

What the AP can read over SPMI, through PMK8350's VADC (peripheral `0x31`,
register base `0x3100`, mapping `0x0c42d000`; arbiter v7 layout in
`shim/spmi.c`). The ADC itself sits on SID 0 and an `ADC_APP_SID` write picks
the PMIC whose channel is converted - 3 for the PM8350B, which is why the codes
below read `0x3xx`:

| channel | ADC | channel code | prescale | use |
| --- | --- | --- | --- | --- |
| `pm8350b_vbat_sns` | ADC7 | `0x38f` | 1/3 | pack voltage → percentage |
| `pm8350b_usb_in_v_div_16` | — | `0x311` | 1/16 | `ExternalConnected` |
| `pm8350b_chg_temp` | — | `0x310` | — | `Temperature` |

Pack capacity is **5160 mAh** (`M11A_5160mah` in the vendor model), not
sweet's 5020. Measured against the vendor kernel (an OrangeFox boot, where the
gauge answers): `charge_full` 4900 mAh, `voltage_max` 4.42 V, `cycle_count` 9,
and **3.701 V reads 18 %** while charging at 229 mA. The board's `battfix`
table is those anchors plus the device tree's 3.35 V shutdown point
(`3350:0,3701:18,4420:100`); the table it replaced (4.15 V full, 3.80 V = 36 %)
read the same pack as 1 % on iOS. With the new one the same pack reads **20 %**
at 3.724 V, which is where Android's 18 % at 3.701 V puts it.

Before the ADSP brings PMIC GLINK up (and if it is absent), what the port
publishes (`MondrianPowerSource`, sampled once every 2 s by the
SPMI thread): `BatteryInstalled`, `CurrentCapacity`/`MaxCapacity` **in mAh**,
`ExternalConnected` and `IsCharging` from `usb_in_v_div_16` (a cable is the
only charger fact the AP has; there is no charge-status register to read), and
the `AppleRaw*` pair plus the legacy `IOBatteryInfo` dictionary, because that
is what iOS 16's status bar reads.

`MaxCapacity = 100` with a 0..100 percentage looks right and is not what powerd
uses; with the mAh pair the icon tracks the value. One bad ADC sample is enough
to spoil it for the rest of the boot - 816 mV read once, the curve answered 1%,
and the icon stayed there - so the reader range-checks vbat (3.0-4.6 V) and
drops anything outside. The ceiling is 4.6 V, not the 4.4 V a single cell
usually sees: a full pack on a charger reads 4.42 V, measured 2026-11-11, and
at 4.4 every sample of a charging phone was dropped, nothing was published and
the status bar drew the empty battery with the red sliver that means "no
data". The cable is read before the level so a dropped vbat sample cannot
freeze `ExternalConnected` either.

One sample is not a level either: the pack sags with the load and 20 mV of that
is three points of this curve, so the value is smoothed with alpha 1/4 and the
published percentage keeps its number until the reading is two points away. A
steady 3.86 V walked 68-71 % before that.

`keys` on the USB channel answers with the button poller's state and one live
read of both registers (`pon`, the volume-up pin), which tells a dead button
from a dead bus: the poller shares the arbiter with the conversion, and a
collision is a busy bus, not a fault — the code that treated one as fatal ended
button polling for the rest of the boot.

### Reading the VADC

`mondrian_spmi_adc_mv(sid, chan, div)` and the live `sa SID CHAN DIV` command
over the USB channel share one path; `sav` is the same conversion with its
internals on the ring (the seven writes, STATUS1, the data bytes). The channel
number is the **low byte of the device tree's `reg`**: this tree packs the PMIC
in the high byte, so `pm8350b_vbat_sns` reads `<3 0x8f>` (SID 3, channel 0x8f)
and `pmk8350_die_temp` reads `<0 3>` (SID 0, channel **3**, not the 6 that
mainline's ADC5 binding numbers it). A wrong channel does not read junk: the
arbiter sets its fault bit and the driver prints `adc conversion fault`. ADC7 has no
polling mode, so the reader sleeps `MONDRIAN_SPMI_ADC_US` (5 ms) after the
writes and then requires STATUS1 `EOC` set with `REQ_STS` clear and no fault
bit: polling earlier returns the previous conversion, which is where 816 mV,
3.2 V and 11 V in one series came from. `DATA0` (`0x50`) is the **low** byte and
`DATA1` (`0x51`) the high one -- the old kernel builds `(byte 0x51) << 8 |
(byte 0x50)`, and swapping them moves a junk low byte into the high one. A
sample is published only when two conversions agree (120 mV for vbat, 800 for
vbus). The divider is not a register: it comes from the channel's
`qcom,pre-scaling`, 3 for `vbat_sns` and 16 for `usb_in_v_div_16`, and one code
is 1875 mV / 28900. A cable counts as present above 4.3 V and gone below 4.0 V,
the gap being what keeps the icon from flapping.

### Die temperatures

Every PMIC answers its own die temperature on channel 3 of its own SID
(`pmk8350_die_temp` = `<0 3>`, `pm8350` `<1 3>`, `pm8350b` `<3 3>`,
`pmr735a` `<4 3>`). `tools/usb-ring.py temp` prints the pmk8350's, and
`sa SID 3 1` reads any of them. Measured with the cable attached and the phone
idle: SID 1, 3 and 4 answer 673, 664 and 655 mV, i.e. 63, 59 and 54 °C, while
SID 0 (the ADC's own PMIC) answers 794 mV, 124 °C — double the others. All five
`die_temp` channels declare the same `qcom,pre-scaling` (1 1), so this is not a
missing divider.

**SID 0 reads the right channel but is not a temperature.** The pmk8350 owns
the ADC and answers its own die_temp on channel 3 like the others. A sweep of
all sixteen channels of that SID shows references at 1226 mV (channel 1) and
1915 mV (2 and 7), floating pins at about 40 mV (4-15) and channel 3 alone in
between -- so channel 6, which mainline's ADC7 table calls `die_temp`, is a
dead pin here (58 mV) and must not be used. What the channel does answer
tracks the three PMICs (794 to 772 mV as the phone cooled, the same 22 mV they
lost) but sits about 155 mV high: 113 °C on a phone the vendor kernel puts at
34. `temp` therefore prints SID 1, 3 and 4 in degrees and SID 0 as a voltage,
labelled as a value that moves but is not a temperature.

The vendor's own VADC agrees the channel works in its hands
(`in_temp_pmk8350_die_temp_input` = 34.1 °C on the same PMIC), so this is the
ADC's own-die path and not a broken sensor: it is the one channel where the
port knows the reading is off and by how much, and nothing depends on it.

Cold and charging, the vendor reads 36.5 (`pm8350`), 40.6 (`pm8350b`) and
35.8 °C (`pmr735a`); our VADC reads 59-63 °C for the same three on a phone that
has been in iOS for half an hour with the panel on. Part of that is real (iOS
does not throttle anything yet) and part may be the 0.5 °C/LSB scale, so treat
SID 1/3/4 as monotonic until a same-moment A/B exists. The reading is
quantised in 0.5 °C steps (1 mV) and wanders 1 °C over minutes; the charger
PMIC is the one to watch.

Cold and charging, the vendor reads 36.5 (`pm8350`), 40.6 (`pm8350b`) and
35.8 °C (`pmr735a`); our VADC reads 59-63 °C for the same three on a phone that
has been in iOS for half an hour with the panel on. Part of that is real (iOS
does not throttle anything yet) and part may be the 0.5 °C/LSB scale, so treat
SID 1/3/4 as monotonic until a same-moment A/B exists. The reading is
quantised in 0.5 °C steps (1 mV) and wanders 1 °C over minutes; the charger
PMIC (`sa 3 3 1`) is the one to watch.

### The SoC's own sensors (TSENS)

Two `qcom,tsens-v2` blocks of sixteen sensors each: TM at `0xc263000` and
`0xc265000`, SROT at `0xc222000` and `0xc223000`. Sensor *n* is at TM + `0xa0` +
4*n*, the code in bits 11:0 (sign in bit 11) and VALID at bit 21; `TM_TRDY` is
at `0xe4` and the SROT CTRL register at +`0x4`. The block is already enabled by
the time we run: CTRL reads `0x9d67fff9`, whose low bits are exactly mainline's
EN (bit 0) plus the sixteen per-sensor enables (bits 3-18), and TRDY bit 3 is
set.

`tools/usb-ring.py tsens` logs all 32 sensors, one flushed line each (`MONDRIAN
TSENS: <block>.<n> code <c> valid <v> raw <hex>`), so a read of an unclocked
block cannot be mistaken for a hang. Measured 2026-11-16 with the phone idle in
iOS: every sensor `valid 1`, codes from 410 to 463, block 0 the warm one.

Those codes are **not degrees**. `tsens.c` turns a code into °C with
`(code * 1000 - offset) / slope`, and both numbers are per-sensor calibration
from the SoC's efuse; the live device tree carries no calibration cells (no
`qfprom`, no `nvmem-cells`), and mainline's fallback (`slope 3200`, offset 0)
would put these codes at 128-145 °C, which is impossible here. The vendor gets
that calibration from a source outside the AP's device tree.

Two things make the codes usable anyway. The vendor's tree maps every zone to a
controller and a sensor index (`thermal-sensors = <&tsens0 N>`, where phandle
`0x5f` is `@c263000` and `0x6d` is `@c265000`): block 0 carries `cpuss-0..3`
(N 1-4), `cpu-1-0..8` (5-13) and `gpuss-0/1` (14-15); block 1 carries
`cpu-0-0..3` (1-4), `ddr` (9), `mdmss-0..3` (10-13) and `camera-0/1` (14-15).
And an idle pair of reads against the vendor's cold numbers fits a straight
line of **about 0.1 °C per code** (residual ±2 °C): with `gpuss` at 40.5-41.3 °C
reading 416-424 and `cpu-0` at 43.0-43.8 reading 434-446, `T ≈ code/10 - 1.6`.
So `tsens` prints `~24.6 C` next to each code, with the tilde: it is a fit that
gates a thermal decision, not a calibrated degree.

### Thermal pressure

The sensors drive something. A thread samples the hottest block-0 sensor twice
a second and caps the CPU through the EPSS governor in four steps: at 76 °C
three fifths of each domain's rows, at 80 °C one half, at 84 °C two fifths, and
at 88 °C one quarter with a floor of two rows (never row 0). A cooler reading
releases one step at a time with 4 °C of hysteresis per step; level 1 keeps the
older 7 °C band, so level 0 returns below 69 °C. The governor keeps running
underneath, so releasing gives the frequency back to the load instead of to a
value chosen here. The first step moved from 72 °C on 2026-12-17: measured
that day, the phone sits at about 65 °C idle and a Settings scroll reached
the old cap within seconds (domain 0 held at 1228 MHz), and a `thermalthr=78`
A/B read compositor peaks of 114-116 fps on scrolls against 110-113 at the
72 °C cap, with the hottest reading at 82.5 °C; the frame cost itself
(about 6.4 ms, submit-bound) barely moved, so 76 °C is the compromise, not
a frame-rate fix.

The thresholds started at 62/72 °C with the release at 55 °C and that was too
early: the SoC throttles itself at 83-86 °C (measured 2026-12-07, with this loop
off: at 84 °C the panel copy doubled from 3.7 to 15 ms and the fence wait from
2.7 to 15 ms), so a 72 °C hard cap took a usable UI down to its lowest row 12 °C
before the hardware would have asked. 84 °C is where the hardware's own limit
is; the CPU is not the phone's only heat source and the unit still gets hot to
hold, which is the price of the dedicated-test-unit policy. `0635` split the old
two-step ceiling (3/5 of the rows at 72 °C, row 0 at 84 °C) into four steps
above: the row-0 cap parked every domain at 300/633/787 MHz and measured
10-11 fps on the UI at the hardware's own throttle point, while the last step
keeps a quarter of the rows with a two-row floor.

`tools/usb-ring.py thermal` prints the decision and the p-states behind it
(`thermal 68.9 C level 1 d0 8/14 1228 MHz cap 8 d1 10/17 1651 MHz cap 10`) and
each change is one ring line (`MONDRIAN THERM: 76.3 C level 2 capped`).
`mondriantherm=0` turns the loop off and `thermalthr=N` moves the first threshold
to N °C (the steps follow 4 °C apart, the release 7 °C below), which is how the
mechanism is exercised on a phone at 40 °C.

Measured 2026-12-17 on the normal boot with the four steps: at 72.8 °C level 1
capped the domains to caps 8/10/12; at 76.3 °C level 2 capped `domain 0 row 8 ->
7 (1132 MHz)`, `domain 1 row 10 -> 8 (1555 MHz)` and `domain 2 row 12 -> 10
(1996 MHz)`, and at 70.8 °C it stepped back to level 1 (`domain 0 row 7 -> 8,
1228 MHz`). A `thermalthr=60` boot moved the thresholds to 60/64/68/72 °C and
showed the next step: `70.8 C level 3 capped` with `thermal` reading `level 3 d0
5/14 940 MHz cap 5 d1 6/17 1324 MHz cap 6 d2 8/20 1766 MHz cap 8`, then a
one-step release at 63.8 °C to level 2. The old `thermalthr=30` measurement put
every domain at row 0 (300/633/787 MHz) with `cap 0`; that row-0 cap is gone,
and level 4's quarter-of-rows cap keeps a floor of two rows.

`tools/usb-ring.py burn N` keeps one core busy for N seconds from a kernel
thread (`delay()` in a loop), because the port cannot run a spinner in userland
yet. One core is not a load test: 60 s of it moved the hottest reading from
40.4 to 42.0 °C, inside the ±1 °C the estimate wanders by itself, which is why
the cap is verified by the boot's own load and by moving the thresholds.

### The charger is behind the ADSP

`qcom,battery_charger` hangs off `qcom,pmic_glink`, and `pm8350b@3` in the live
tree has no `chgr@1000` node at all. The AP's APID table has 540 entries and
none is `ppid 0x310` (SMB5, SID 3, page 0x10); `sf 0x310` answers that over the
USB channel. Adding the entry by hand is not a way in - `smw APID MAP OWNER`
wedges the arbiter, measured twice, and the SPMI command thread never returns -
so this AP cannot read the charge status or the input current limit, and cannot
turn charging on. VBUS and vbat are the only charger facts available.

What remains:

1. The pack does reach full: measured 2026-11-11 with the cable in, iOS
   running and the panel on, vbat sat at 4.42-4.43 V for minutes, which is a
   full cell on a charger. Whether the AP is charging it or the charger the
   bootloader set up is still running is not established; blank the panel,
   watch vbat for ten minutes and pair it with `sa 3 0x11 16` to tell the two
   apart.
2. A real charger driver means `pmic_glink` (ADSP firmware and an rpmsg
   protocol), which is the same piece `docs/MONDIAN_REFERENCE.md` lists as
   absent; nothing on the AP side substitutes for it.

## Heat

**The heat is static, not load.** In the last two ring dumps the boot CPU's
sampled PC is inside `_machine_idle` (WFI) in 43/62 and 34/49 samples (~69 %),
and the busiest window-server thread is at 0-3 % CPU once SpringBoard has
settled (`MONDRIAN UI: sample …` lines). In order of contribution:

1. **The GPU subdomain stays powered, clocked and held for the whole boot.**
   The probe votes the mx/cx/mxc/gfx rails (0x1a0), clears the CX and GX GDSC
   collapse bits, starts the GMU and the CP, and nothing releases any of it:
   no IFPC, no GMU power collapse, no unvote, no hold drop. The command line
   also used to pin the GMU's default vote to index 13 (900 MHz); the board now
   leaves kgsl's index 2 (285 MHz), which the frame-rate work measured is not
   the limit. Either boot without the GPU (`gpu=0`) or add a release after
   `MondrianGPUStart()` that unvotes the RPMh batch, sets `GDSC_SW_COLLAPSE` on
   both GDSCRs, stops the SQE and drops the hold. The GPU is needed for the UI,
   so this is the release path, not `gpu=0`.

   Two attempts, and what each proved (`0317`, `docs/MONDIAN_GPU.md`):

   - **Dropping the hold on a running system works.** `0317` adds
     `gpukeep 0|1|2` on the USB channel; `gpukeep 0` (kgsl's raise-before and
     drop-after, plus a 2 ms wait after the raise) survives 45 s idle and still
     draws a Control Center frame. The boot-time death of `gpukeep=0` is the
     first client access, not the mode itself.
   - **Dropping it when the panel blanks does not.** A release tied to the blank
     faults within seconds: submissions keep arriving while the panel is black
     (`MONDRIAN GPU: uc prog seq ...` still prints after the blank), one of their
     writes reaches a collapsed core, and the CPU takes a data abort (console
     `KDBRT: esr 0x96000047`, `far 0xffffffa0...`) with the panel stuck black
     until a reset. The release has to bracket the *submit* path -- every ring
     write as well, not only the client's register reads -- before a timer, a
     blank or a frame may drop the hold.
2. **Brightness, and the MDSS idle path.** Measured 2026-11-09: the power key
   reaches SpringBoard and the compositor stops presenting (`present 0/s`,
   `panel 0/60 sampled ticks changed`). `0302` turns that into a black panel;
   `0303` makes it follow the user: the power key blanks it on the press itself
   (the lock animation's frames are dropped for 1.2 s), the fallback is
   `mondrianfb_blank` seconds without a present (the board now ships 0: the
   driver's idle blank froze CoreAnimation because iOS never saw the display
   sleep, `docs/UI_PERFORMANCE.md`), and the
   first frame after a key or a touch wakes it; a touch or wake also gets five
   seconds of grace before the timer can blank a still lock screen or a
   launching app, and a lone housekeeping frame does not wake it. So a
   sleeping AMOLED no longer shows the last frame. The DCS write exists
   (`0305`, `usb-ring.py bl LEVEL`: DCS `0x51`, max `0xfff`, inverted DBV),
   iOS now drives it: the UI hook catches
   `-[SBDisplayBrightnessController _setBrightnessLevel:animated:]` after a
   deferred retry (the class is loaded later than the dylib) and sends the
   level to the driver's user client. Measured 2026-11-28: a synthetic
   brightness key makes SpringBoard log `_setBrightnessLevel:animated: 0.606
   -> 2480` and the kernel log `MONDRIAN BL: level 2480 fmt 8 cmd 0x51 dbv
   0x9b0 path dma`; `0515` supplies the two HID brightness keys for the ring.
   `0530` adds the other half: an `AppleARMBacklight` IOService under
   `AppleCLCD` with `backlight-control = true`, which is what CoreBrightness
   (and so the Settings and Control Center sliders) drives - it publishes
   `IODisplayParameters` brightness 0..255 and maps the `{brightness,
   FadePeriod}` it is given onto the same DCS packet through
   `mondrian_fb_set_brightness`; `mondrianbacklight=0` leaves it out. The ABI
   is ios-apollo `0154` (MIT) / ios-sailfish `0168`. Measured 2026-12-01: the
   boot logs `AppleARMBacklight published at 127 of 255`, and locking and
   waking the phone makes CoreBrightness drive it without any ring command -
   `CoreBrightness sets brightness 128`, `0`, `128 of 255` - with the DCS write
   answering `sent rc 0 ack 0` on the same path `bl` uses. The slider therefore
   has a working device behind it. Confirmed with a hand on it (2026-12-02):
   dragging the Control Center slider makes CoreBrightness set `58`, `56` and
   `55 of 255`, each followed by `MONDRIAN BL: sent rc 0 ack 0x00000000`, and
   the panel follows. The slider is done.
   The MDSS/DSI driver would also stop the 120 Hz timer and the full-canvas
   rescale (`docs/MONDIAN_PORT.md` §3).
3. **The EPSS rows are no longer pinned** (`0299`): `cpufreq=2` runs a
   governor that follows each cluster's busy fraction from the idle hook
   around WFI (`processor_idle`, sampled at 50 Hz), so a quiet cluster reaches
   its bottom row in about two seconds. A 690 s SpringBoard boot logs domain 0
   between rows 4 and 6 (806-1056 MHz) once the UI is idle; the top rows appear
   only in short bursts. What remains is core power collapse:
   idle is WFI only, with no `cpu_idle_notify` consumer beyond that accounting
   (the A510 at Aff1 0 is parked with the firmware,
   `docs/MONDIAN_PORT.md`). `cpufreqrow=N` pins row N for a one-boot
   experiment and `cpus=4` stays the cheap check.

Suspend (S2R) is a project of its own and would not cool anything today:
nothing registers `IOPlatformSleepAction`, nothing calls
`setSleepSupported`, and `ml_arm_sleep` has no caller, so a
`IOPMSleepSystem` would suspend tasks with the panel and GPU still on and no
wake source. It needs a platform sleep driver, PSCI `SYSTEM_SUSPEND`, GIC
save/restore with wake masks, `CNTVOFF`/`CVAL` save, PMIC wake and an RPMh
DDR self-refresh vote.

## Sensors

`0578` publishes one HID temperature service per zone: the 32 TSENS sensors and
three PMIC die thermometers (`pm8350`, `pm8350b`, `pmr735a`), each dispatching a
temperature event at 2 Hz from one 500 ms timer in `MondrianHIDSensors`.
`mondrianhidtemp=MS` changes the interval and `mondrianhidtemp=0` registers the
zones and publishes no event, the control for "does thermalmonitord need events
at all". SID 0's die channel is not published: it reads about 155 mV high,
113 C on a phone the vendor puts at 34 C (see above). `0514` was the
single-service version: its 2026-11-28 `temperature 39300 mC` line proved the
TSENS path, and `0578` keeps the same fit (`mondrian_tsens_mc()`) per zone.
`backboardd` owns the HID event system and opens every zone (`MONDRIAN HID:
<zone> client ... by backboardd`); `thermalmonitord` consumes the resulting
thermal state through it, and the CPU governor keeps acting on the same boot
(`MONDRIAN THERM: 72.0 C level 1 capped`). Measured 2026-12-10: 35 zones
registered, 35 clients, values 39.7-45.9 C on the SoC and 43.8-51.8 C on the
PMICs, hottest logged every 120 samples. Accelerometer/gyro hardware is still
absent.

## Haptics

### The iOS Actuator node

`0511` creates `/dev/mondrian-haptic` (major assigned dynamically) next to the
audio node. `MondrianAudio.driver` publishes an `Actuator` output and writes S16
mono frames there; the cdev records the peak and the frame count, then calls
`mondrian_haptics_buzz()` once on close so the HAL's writer thread never blocks
on the boost wait. Measured 2026-11-28 on the `01:05:39` kernel:
`MONDRIAN HAPTIC: /dev/mondrian-haptic major 20 node ok`. No iOS client has been
seen opening it yet: the kernel half is proven, the userland route is not.

**The system-sound route asks and is dropped (measured 2026-12-11).**
`AudioServicesPlaySystemSound` with the vibrate ID `4095` and the peek/pop
haptics `1519`/`1520`/`1104`, called from a process the UI hook spawns
(`tools/mondrian-haptic-test.c`, armed through `/private/var/vm/mondrian-run`),
is accepted by iOS 16 — the ring reads `haptic: play 4095` through
`haptic: done` — and the node is never opened: the same ring has no
`actuator node opened`. So that path gives up inside iOS before the kernel, and
the only route that reaches the cdev is the UI bridge (`mondrianhaptic=1`)
described below.

The vibrator is not an I²C part. SM8475 drives an LRA from the PMIC's HV
haptics block on `pm8350b@3`, three SPMI pages (`reg = <0xf000 0xf100 0xf200>`):
CFG at 0xf000 (enable 0x46 bit 7, VMAX 0x48 = mV/50, play 0x4c = source | 0x80,
autoresonance 0x63 bit 7), PTN at 0xf100 (waveform FIFO at 0x20 and the
direct-play amplitude at 0x26) and HBST at 0xf200 (read-only boost status,
0x46 bit 7). The I²C scan of a vendor boot has no haptic address, and
the vendor's three matching modules (AW86927, AW862xx, QCOM_HV_HAPTICS) are
`=m` because only the last one matches this board.

**The PPID carries the SID.** A peripheral is `(sid << 8) | page`, measured with
`tools/usb-ring.py spmimap`: the three pages above are `0x3f0`, `0x3f1` and
`0x3f2` — APID 465 and 466 are owner 0 (this AP), while `0x3f2` is APID 400,
owner 3, the charger firmware. Addressing the block as `0xf0` finds nothing,
which reads exactly like "the block is not there". `mondrian_spmi_reg_read()/
reg_write(ppid, reg, val)` are the primitives, gated on the owner bits, because
a write to a channel another EE owns is refused by the arbiter. Reads are not
restricted the same way (`qcom-hv-haptics.c` reads HBST on every play), and
`mondrian_spmi_reg_read_raw()` exists for that one page.

The boost is the PMIC's own PBS sequencer, not an HBST write and not the enable
bit: PMK8350 SDAM `0x9d00` byte `0x42` selects on (`1`) or off (`2`), then byte
`0xe5 = 1` triggers it. CFG 0x46 bit 7 only enables the module. The vendor's
`qcom,pbs-client` handle is for the charger ISC event, not for this haptics vote.

`tools/usb-ring.py haps` walks the block one register at a time and stops at the
first one that does not answer, `hapr BLOCK REG` reads a single byte and `hapw
BLOCK REG VAL` writes one. The first boot that read it (16:45) reported the
state the bootloader left: `cfg-rev 0x00 ptn-rev 0x02 status 0x04 hpwr 0x00
fault 0x00 vmax 0x1c amp 0xff play 0x01` — the block answers, no fault, PTN
revision 2 (the vendor's own log agrees), the direct-play source selected and
idle, VMAX at 1.4 V, and `hpwr` at 0, which the vendor's masks read as
`HPWR_DISABLED`: the PMIC's boost is not up. The vendor reads two bytes from
0x00 and takes the second, so its CFG revision is register 0x01, not 0x00:
measured 0x02, and PTN 0x01 is 0x02 too. That pair is the vendor's **HAP520**
(cfg V2 + ptn V2, PM8350B), not HAP525_HV.

**Measured: the AP can configure the block, but a direct HBST write is
forbidden.** The vendor kernel reports `HAP_HBST 0x1` and the live map puts that
page on the charger firmware (owner 3). An older build's `vib 100 64 2` wrote
HBST 0x46 and never answered; neither did any later command. The current series
keeps HBST read-only: `hapw` refuses block 2 and `vib`'s third argument is
force-VSET, not a boost vote.

`0413` takes the vendor's actual boost path: owner-gated writes to SDAM `0x9d00`
bytes `0x42` and `0xe5`, then a read-only poll of HBST. `hapb 1` performs just
that vote, `hapr 3 REG` reads the SDAM, and `haps` includes both pages. `0414`
adds `hapv MV` so VMAX can be changed from the live ring without a rebuild;
the command is capped at 2000 mV. The first boot must show `spmimap` PPID
`0x09d` with owner 0 before `hapb` is used; a foreign owner closes this path
without a store. Measured 2026-11-25: APID 428 answers PPID `0x09d` with
owner 0. An off→on vote (`hapb 0`, then `hapb 1`) lifts `hbst-vreg` to `0x80`
and `hbst-status4` to `0x01`; a `vib` votes it off again, so a zero read after
a play only means the driver already dropped the boost. The SDAM bytes read
back as zero even though the trigger runs, so the boost status is the proof.
Measured again 2026-11-26: `hapb 0`, `hapb 1`, `haps` read `hbst-vreg 0x80`,
then `vib 120 64` logged `playing amp 0x40`, `stopped` and `buzz 120 ms ...
sent`; the ring holds the verdict even when the host's two-second command
timeout expires first.

`0421` gives the drive its open-loop period: CFG 0x5c is the high nibble and
0x5d the low byte (the two defines were swapped), and the play writes the DT's
5882 us as `0x498`. It forces VREG-ready only while the boost is up; bit 1 of
VSET belongs to HAP525_HV, which this part is not. The play clears the fault
latch and disables auto-resonance, as the stock's `DIRECT_PLAY` path does.
`impedance 0x00` is not a measurement on this part: register 0x0e exists only
on HAP525_HV, and `status 0x04` is the multiplexed `STATUS_DATA_MSB`, not a
fault: fault reads 0. SDAM `0x46/0x47` returns `0x04/0x6E`, a measured count distinct from
the open-loop `0x498`, so the block does see the LRA. Measured: two 2 s tones
at `0xff` produced no motion (felt), so direct play is silent on this LRA; the
stock PTN click is the next drive, and its first attempt is the trap below.
**2700 mV is unsafe in
this sequence:** the following readback returned corrupted CFG/TLRA/HBST values,
`vbat 825 mV out of range` appeared, and SpringBoard stopped presenting
(`fps 0`, `DL total 0/0`). Do not repeat it.

`vib [ms [amp [force]]]` plays a constant tone: a deliberately low 1.25 V VMAX,
amplitude 0x40 of 0xff and 100 ms by default for the first drive. It sets
sine drive, disables auto-resonance, clears faults, starts PLAY and then votes
hBoost; stop clears PLAY, leaves EN_CTL set and votes hBoost off two seconds
later. It logs impedance and status 20 ms in. The DT's `effect_0..5` tables are
a click waveform, not filler: eight samples of (amplitude, period, f_lra_x2) =
(0x1f,0,0) (0x3f,0,0) (0x5f,0,0) (0x7f,0,0) (0x17f,0,0) (0x15f,0,0)
(0x13f,0,0) (0x11f,0,0), written as 24 bytes at PTN 0x34 with TLRA 0x30 =
period/5 and the source field set to PATTERN1.

`0433` implements that click as `hapclick [mv]` (default 3600 mV, the effect's
VMAX) and votes the boost up before forcing VREG-ready, which is the vendor's
order rather than `vib`'s. Measured 2026-11-26: the first live `hapclick 1800`
never answered and took the ring command thread with it; ICMP to 192.168.7.2
still answered, so the kernel itself stayed up and one SPMI transaction is the
suspect. The PTN block had never been written past 0x26 before this test.
Replaying all 24 bytes in one command hides which register did it: stage the
sequence with one `hapw 1 REG VAL` per line, first PTN 0x30/0x31, then each
0x34.. byte, with `haps` between groups. The cycle log names the last command
that ran, so the register that wedges is the one after the last entry that
answered.

The walk settled the block itself: all 24 bytes at PTN 0x34, TLRA
0x30/0x31 = 0x535, VMAX 0x48 and a PATTERN1 play complete and answer on a live
boot; the block does not wedge on the pattern or the play. The first click's
`fault 0x01` is `HPWR_RDY_FAULT`: it played without the boost. `hapb 1` after
`0x66=0x07` raises `hbst-vreg` to `0x80` and `hapb 0` drops it to `0x00`;
`hbst-status4` bit 0 is already 1 with the boost off, so it is not proof of the
rail. Gate the play on `hbst-vreg == 0x80` and keep `hpwr 0x0b` (READY is 3)
as the in-play check.

Measured during the 53 ms PATTERN1 play: CFG 0x4c reads 0x82 (engine active),
fault stays 0, and HPWR 0x0b stays 0 in every sample; the vendor treats
HPWR_DISABLED as a valid terminal state, so that alone does not prove the rail
is down. `hbst-follow` reads 0xe0 (hardware follow), the SDAM status pair
0x46/0x47 stays 0x0470 before and during drive, and impedance 0x0e stays 0
because the register is HAP525_HV-only. Motion is still unproven by registers,
so the next evidence has to be mechanical (feel, or a current/accelerometer
trace).

The HAP520 impedance path is the vendor's `haptics_detect_lra_impedance`:
square drive, 10 V VMAX, no headroom, a DIRECT_PLAY amplitude sweep, and the SC
flag at 0x0c brackets the LRA. Measured 2026-11-26 with amplitudes 0x10 to
0xff: SC stayed 0 at every step. That zero is not conclusive, because the
HAP520 branch first triggers the PBS ISC event (250 mA), this port cannot
trigger PBS events yet, and the default SC threshold is unmeasured.

**The iDroid port shows the userland half of haptics (`tiann/iDroid`, GPL-3.0).**
Its architecture doc and PR #448: iOS synthesizes haptics as a **waveform** and
plays it on an audio device whose UID is `Actuator`, which its speaker HAL also
publishes; the driver opens `/dev/idroid-haptic` while iOS runs that device, the
host finds the taps and vibrations in the waveform (`HapticDetector`) and plays
them on the phone's motor with Android's vibrator, using OPPO's linear-motor
effects or RichTap for taps. `panel` in that fork name is iDroid's own app
package (`dev.idroid.panel`, the full-screen host), not a display or backlight
patch set, so there is no panel work to borrow from it. The trigger is explicit: **iOS's haptic server
starts only once `AHSFirmwareReadyNotifier` is in the IOKit registry**
(`add_haptics` in their `kernel/iokit.cpp`). Our port already publishes an
`Actuator` device in CoreAudio, so the shape to copy is: register
`AHSFirmwareReadyNotifier`, let iOS render its haptics into the `Actuator`
device as PCM, and feed that stream to the PM8350B's pattern engine (or its
direct-path amplitude) instead of trying to make iOS drive the SWR slave. That
turns haptics into an audio sink with a known waveform, which is the same shape
our `mondrian_haptics.c` already knows how to play.

**Tried 2026-12-11: the notifier publishes, and nothing starts.** `0592` adds the
class under `AppleCLCD`; the ring reads `MONDRIAN HAPT:
AHSFirmwareReadyNotifier published under AppleCLCD`, and no process appears.
The reason is the root, not the class: this iOS 16.7.16 firmware has **no
`com.apple.audio.hapticd`** (`rf
/System/Library/LaunchDaemons/com.apple.audio.hapticd.plist` answers ENOENT, and
`proc` lists 146 processes with no haptics daemon), which fits iDroid being an
iOS 27 project. So on this root the haptic path is the 16.x one: the
`ButtonResolver` gate and its audio assets under
`/Library/Audio/Tunings/D22/ButtonHaptics` (that directory exists), with
backboardd matching a service named **`AppleSPUHapticsAudioDriver`**
(`IOK backboardd: IOServiceMatched ... AppleSPUHapticsAudioDriver` in the ring).
The bare name is not enough: the runtime wants a real IOAudio2 engine behind
it, and the bridge route below reaches the node without it.

**The gate is the audio driver, not ButtonResolver (measured 2026-12-11).**
`tools/mondrian-haptic-feedback.c`, run inside the firmware through the same run
file, reads `_feedbackSupportLevel` = **2** — iOS believes the device has a
Taptic Engine — and sends `impactOccurred`, `selectionChanged` and
`notificationOccurred:`; all three return and `/dev/mondrian-haptic` is still
never opened (`actuator node opened` = 0). So the userland feedback gate is
open, and what is missing is the system's haptic *audio driver*. `0594`
publishes a bare service named `AppleSPUHapticsAudioDriver` to settle whether
the registry name is enough or a real IOAudio2 engine has to sit behind it.

**The bare name is not enough, and the UI bridge closes the software half
(measured 2026-12-11).** With `0594` booted, the ring reads
`MONDRIAN HAPT: AppleSPUHapticsAudioDriver published under AppleCLCD` and the
same feedback probe still leaves the node closed, so the runtime wants an engine
behind the name, not the name. With `mondrianhaptic=1` on the command line the
same probe does reach the kernel:
`MONDRIAN HAPTIC: generators bridged in mondrian-haptic-feedback-*` ->
`actuator node opened` -> `actuator 96 frames -> 2 ms amp 0x3f, click` ->
`tap 1`, `tap 2`, `tap 3` for the impact, selection and notification
generators. The chain iOS generator -> bridge -> `/dev/mondrian-haptic` -> the
PM8350B click path works, and note what this settles: `_feedbackSupportLevel`
already answers **2** without the bridge, so the level never was the gate; the
bridge is what catches the calls.

The bridge costs 17 bytes of command line and the line plus the 24-byte time
stamp is already at 607, so making it the default means dropping
`mondrianautolock=86400` and `keepsyms=1` (582 + 24 = 606 bytes); the
deployment line already drops the first. Whether the LRA moves is the separate
SWR/DSP question above, and that boot carried `adspnograph=1`.

**The LRA is the PM8350B's SWR slave, not its pattern engine (measured
2026-12-12).** The live tree has exactly two haptics devices: `qcom,hv-haptics@f000`
on SPMI and `qcom,pm8350b-swr-haptics` under the RX macro's SWR master, and the
bootloader leaves `HAP_CFG_SWR_ACCESS_REG` (`0x4E`) at `0xE0` — SWR pattern
config, SWR pattern input and reset-N all on — so the block listens to SoundWire,
not to the pattern engine the port drives. With `0x4E` forced to `0x00` and two
0.7 s `vib 700 127` plus a click at 3600 mV (boost reports `vreg 0x80 status4
0x01`), the motor still does not move (user-confirmed), and `ISNDAT`-style
readback showed the block's autocal status fine (`0x09/0x0A = 0x04/0x6d`) with no
fault (`0x0C = 0x00`). `0x4E` is restored to `0xE0`. The master is
`rx_swr_master` under `rx-macro@3200000` in LPASS (`swrm-io-base` `0x3210000`,
master id 2, two slaves), so no AP register read can witness it — reading
LPASS blocks from the AP hangs the SoC. The slave node is
`swr_haptics@f0170220` with `reg = <0x01 0xf0170220>` (the Android log's
`1f0170220` is that devnum cell plus the id) and
`qcom,rx_swr_ch_map = <0x00 0x01 0x01 0x00 0x21>`. The vendor driver
(`swr_haptics_dlkm.ko`, static analysis 2026-12-13) is an ASoC component
(`HAPTICS_AIF Playback`, `SWR DAC_Port` widget via `swr_connect_port`) whose
Android backend is `CODEC_DMA-LPAIF_RXTX-RX-6`, one channel, enabled by the
mixer control `SWR DAC_Port Switch`. So the LRA path is the AudioReach APM's
SWR haptics port — a haptics stream added to the same DSP graph the audio
work now boots (CODEC_DMA source into the SWR DAC sink), not an SPMI click.
The numeric AFE port/module IDs are not named in this tree yet; they come
from the vendor kernel headers, not from guessing an encoding.

**The internal path is dead on this board (measured 2026-12-12).** With the
module enabled (`0x46=0x80`), VMAX 3600 mV (`0x48=0x48`), PATTERN1 programmed
with real amplitudes (`0x35/0x36=0x00/0x1f`, `0x39=0x3f`), fault clear, VREG
forced ready (`0x68`), the vendor's exact play sequence BY HAND (`0x66=0x07`,
`0x68=0x01`, `0x4C=0x82` for a second) and finally `DIRECT_PLAY` at full
amplitude (`0x26=0xff`, `0x4C=0x81`, brake forced open loop `0x50=0x00`) with
fault status `0x0C=0x00`, the motor still does not move (user-confirmed twice).
Android enumerates the haptics slave on the RX SoundWire master —
`swrm_get_logical_dev_num: devnum 1 assigned for dev 1f0170220` — so the working
route is SoundWire samples, either through the DSP's AFE/APM haptics port or a
SoundWire master in this kernel; nothing on the SPMI side of the PM8350B drives
this LRA. The registers are back to the boot values (`0x4E=0xe0`, `0x50=0x41`).

**Synthetic UI does not fire the generators (measured 2026-12-12).** On the DSP image with `mondrianhaptic=1` and `adspkeepgraph=1` (599 bytes) the bridge
installs (`MONDRIAN HAPTIC: generators bridged in SpringBoard` and in
Spotlight), but a long-press context menu and three Spotlight key taps produce
no `actuator … frames` line; the standalone probe spawns
(`MONDRIAN RUN: /private/var/vm/mondrian-haptic-feedback`) and leaves neither
output nor an exit line in the ring. So the chain is proven when the generators
are called directly (above) and synthetic touches do not call them; the LRA
test needs a real hand on the screen.

**The self-test inside SpringBoard does produce the frames (measured
2026-12-12).** The standalone probe hangs when the run watcher spawns it, so the
hook now runs the taps where UIKit is already up, armed by
`/private/var/vm/mondrian-hapself` and only in SpringBoard. On the DSP image the
ring reads `MONDRIAN HAPTIC: tap 1` -> `actuator node opened` -> `actuator 96
frames -> 2 ms amp 0x3f, click`, and the same for taps 2 and 3: the frames and
the PM8350B click are there on the DSP build too. Whether the LRA moves is still
the physical half, and the marker is deleted after the measurement so a normal
boot does not tap by itself.

Android keeps its own copy of that idea: `/vendor/etc/vibrator/effect_*.bin` are
the predefined effects as short amplitude waveforms (243-681 bytes, 8-bit
values climbing like an envelope), played sample by sample by the vibrator HAL.
They are a working reference for the waveform-to-motor step, and the sizes are
in `docs/ANDROID_VENDOR_MAP.md`.

`0579` makes the cdev's close play the vendor's PTN click
(`mondrian_haptics_click_quick`, the same drive without the two-second boost
tail) instead of the direct-play tone: measured 2026-11-25, two 2 s tones at
`0xff` moved nothing, while a gated PTN play finishes with the boost at `0x80`
and fault 0. The cdev logs `MONDRIAN HAPTIC: actuator N frames -> N ms amp
0xNN, click`.

The UI side is a bridge in both userland dylibs. `mondrianhaptic=1` installs it;
it answers `-[UIDevice _feedbackSupportLevel]` with 2 and writes one 96-sample
burst to `/dev/mondrian-haptic` from `impactOccurred`,
`impactOccurredWithIntensity:`, `selectionChanged`, `notificationOccurred:` and
`UIFeedbackGenerator`'s `prepare`. The UI hook carries it for SpringBoard,
assetsd and Spotlight; `mondrian-layer-bridge.dylib` carries it for the apps
that draw pictures, because the app mask injects the bridge and not the hook.
An app's constructor runs before its UIKit is loaded, so the install waits for
the classes on a thread (measured 2026-12-10: SpringBoard bridged immediately,
the app-side install needs the wait).

Measured 2026-12-10 with the bridge live in SpringBoard: the Airplane switch in
Settings toggles from a synthetic tap and a long-press on the home screen opens
its menu, but **no generator call reaches the bridge** -- no `tap` line and no
`actuator` line. Synthetic touches do not fire the UIKit generators; direct
calls through the bridge do (2026-12-12, above).

The cdev route does fire from a real touch: with
`/private/var/vm/mondrian-touch-haptic` present, SpringBoard's
`-[UIApplication sendEvent:]` swizzle opens the node on every touch-down and the
ring reads `MONDRIAN HAPTIC UI: touch-down 480 frames` -> `actuator 480 frames
-> 10 ms amp 0xbf, click` -> `hboost ready: vreg 0x80` -> `click 3600 mV play
0x82` (fault 0). **The LRA still does not move.** Measured the same day, all
silent to the hand: direct play at 1250 mV and at 3600 mV (`0x48 = 0x48`, PTN
`0x26 = 0x7f`), and the PTN click at 3600 mV.

The block is wired for the SoundWire path, not for the SPMI pattern engine:
`HAP_CFG_SWR_ACCESS` (`0x4e`) reads `0xe0` (SWR pattern input enabled), the
status source reads 4 (`SWR` in the vendor's `enum pattern_src`), and the
vendor's `swr_slave_reg` provider in the DT (`qcom,hap-swr-slave-reg`) is what
enables it. Clearing `0x4e` and setting `SWR_IGNORE` (`0x4b` bit 4) makes the
SPMI play answer (`0x4c = 0x81`, fault 0, boost `0x80`) but the motor is still
silent. The next comparison has to be the vendor's own debugfs dump on a stock
Android boot, which is the only place the working `0x4e`/`0x46`/`0x68` set is
recorded.

**The Android sequence, traced on a LineageOS boot (2026-12-10).** It is in
`docs/ANDROID_CAPTURE.md`, from the stock `qcom_hv_haptics` driver.
A real 600 ms vibration writes `0xf048 = 0x25` (1850 mV), brake samples at
`0xf170` (8 bytes) and `0xf070`/`0xf071`, `0xf126 = 0xbf` (direct amplitude),
`0xf066 = 0x07`, `0xf04c = 0x81`, then the SDAM boost and `0xf126 = 0xff`;
there is **no `0xf068` VSET write** and the brake registers are written, which
`mondrian_haptics.c` never does. That sequence vibrates on Android; the exact
replay on iOS is silent (next paragraph), because SoundWire mode outranks the
SPMI trigger on this block.

**Measured 2026-12-10, the replay is silent on iOS.** `0580` writes exactly
those registers (`haps` reads back `vmax 0x25`, `hboost-vreg 0x80`, `status 0`,
fault 0) and the hand feels nothing, while the same sequence on Android vibrates.

**The block is in SoundWire mode on Android, and that is why SPMI play is
silent.** The stock driver registers `qcom,hap-swr-slave-reg` as a regulator;
`swr_slave_reg_enable()` sets the three `HAP_CFG_SWR_ACCESS` (0x4e) bits and
clears `SWR_IGNORE` (0x4b bit 4), and the enable leaves `SWR_IGNORE` clear so
the SWR input outranks a SPMI play. The Android dump shows exactly that state:
`regulators.txt` lists `hap-swr-slave-reg enabled`, and 0x4e reads 0xe0
(`docs/ANDROID_CAPTURE.md`). The play trace's `0x4c = 0x81` is written but the
trigger priority discards it; the LRA is driven by the SWR slave, whose samples
come from the audio SWR master.

The ADSP-graph boot (`adspkeepgraph=1`) does not unlock it: the graphs start
(`apm start graph opcode 0x1001002 status 0`) but the media path itself is not
up (`MONDRIAN AUDIO: pads: the TDM pads are not mapped yet`, the audio client
exits rc 2), so nothing feeds the SWR slave. Haptics therefore follows audio:
the SWR master and the pads have to work before the LRA can move, and
`swr_haptics_dlkm.ko` is the Android side of the same path. Do not spend more
boots on SPMI register sequences; the next step is the iOS SWR/LPASS master
(`docs/ADSP_BRINGUP.md`).

The DT is not the difference: the stock `dtbo_a` carries 44 overlays, and
**`ov-19` is "Mondrian"** with the same haptics node as the live tree
(`qcom,vmax-mv = 0x4e2` = 1250 mV, `lra-period-us = 0x16fa` = 5882 us,
`effect_0` at `0xe10` / `0x1a0b`, no `qcom,hpwr-supply`). The `hpwr` strings in
`vendor_boot_a` are the driver module, not a DT property. So the live values
are right and the silent LRA is a runtime path question.

## Measuring it

One change per boot, same `mondrianreset`, and read the ring
(`tools/mondrian-boot-log.sh`, `tools/decode-mondrian-log.py`):

- `gpu=0`: proof is the absence of any `MONDRIAN GPU:` line; if the probe
  still reports `gpucc cx … on`, the bootloader left the GPU up and this alone
  saves nothing.
- `cpus=4`: `MONDRIAN CPU: requested=4 selected=4`.
- no `cpufreq=2`: no `MONDRIAN CPUFREQ: governor` line; `cpufreq=0` leaves the
  bootloader's rows alone and `cpufreqrow=N` prints the row it pinned.

Temperature is read in XNU from two places: `tsens` prints the 32 sensor codes
with the fitted `~C` beside each, and `0578` publishes the same fit as the HID
temperature zones (`MONDRIAN HID: zone <name> ...`). The fit gates a decision;
for a calibrated number measure the same spot from Android recovery
(`/sys/class/thermal/thermal_zone*/temp`,
`gpuss-*`/`cpuss-*`, and `/sys/class/power_supply/battery/temp`), or with an
IR thermometer on the same spot.

**Idle heat (measured 2026-12-17).** The home screen's live Clock icon
redraws the compositor at 10 frames a second for ever, so the `0631` idle
vote ("a full second with no submission") never fired: `gpuperf` read 13
(900 MHz) on an idle phone. `0644` votes the idle OPP (index 2, 285 MHz) on
presented frames: two 250 ms windows at <= 24 frames/s with no finger down;
a finger down or a window above 24 frames/s votes the active OPP back.
Counting submits (the first form of the rule) misread the Clock: one 10 fps
frame carries 10-13 submits, so `gpuperf` stayed 13 at rest on the home
screen (measured on the 14:02 image). On the 14:10 image the vote holds at
idle: `idle vote 2 (285 MHz) 3 frames/s`, `gpuperf 2` for a full minute on
the home screen with the live Clock, and the idle reading is 66.9-68.9 °C
against 70-71 °C before (level 0). On the 14:45 image the panel also drops
to its 60 Hz timing whenever frames trickle (`0646`: <= 24 a second and no
finger down, back to 120 Hz on touch or fast frames), and the double
buffer (`0645`/`0647`) removes the copy race: idle on the home screen is
62.3-63.0 °C, level 0, with `gpuperf 2` held for a minute. The panel is also kicked only when a frame changed (`0640`): at rest on
the Clock page `fps 10 present 10 intf +10 kick 10/0` instead of 120 kicks a
second for an unchanged frame (`fps 0 ... intf +0 kick 0/0` on a page without
the Clock). The CPU-clocked TDM thread (`adspsoft`) busy-waited on
`cntvct_el0` (`softtdm: stopped after 200196099 frames`), but `tdm off` left
the ~70 °C idle reading unchanged for 14 minutes (level 0, d0/d1/d2 rows
unchanged), so that core was not the whole idle heat; the default audio path
is now the DSP graph with its `gpr rx` flood rate-limited (`0643`).
