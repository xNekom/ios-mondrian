#!/usr/bin/env python3
"""Hardware description of the phones this tree can boot.

The shim, the Apple Device Tree builder and the kernel patches all need the
same handful of numbers about the phone: where the MMIO windows are, how much
RAM the kernel may use, how the CPUs are numbered, what the panel looks like.
Keeping them in one place makes adding a board a data change instead of a
code change.

Two boards are described here:

  sweet     Redmi Note 10 Pro (Qualcomm SM7150 / Snapdragon 732G, ARMv8.2).
            The upstream project. Every value was measured on the device.
  mondrian  POCO F5 Pro / Redmi K60 (Qualcomm SM8475 / Snapdragon 8+ Gen 1,
            ARMv9.0). This fork's target. The values come from the public
            device tree sources (MiCode/kernel_devicetree, branch
            mondrian-s-oss) unless the comment says otherwise; the ones that
            still need a reading from the live device are marked TODO and can
            be filled in from a shim "dtb dump" (see apply_facts()).

Sources for the mondrian numbers:

  MiCode/kernel_devicetree @ mondrian-s-oss
      qcom/cape.dtsi                 GICD/GICR, TLMM, SPMI, CPUs
      qcom/cape-reserved-memory.dtsi  firmware carve-outs in DRAM
      qcom/mondrian-sm8475.dtsi       Goodix touch over QUPv3 SPI
      qcom/xiaomi-sm8475-common.dtsi  volume-up key on the PM8350
      qcom/waipio-qupv3.dtsi          QUPv3 wrapper and SE addresses
  MiCode/Xiaomi_Kernel_OpenSource @ mondrian-s-oss
      build.config.msm.mondrian      PAGE_SIZE=4096, but the SoC reports
                                     TGran16=1 (ID_AA64MMFR0_EL1, read by
                                     the shim): the port uses 16 KiB pages
                                     like iOS
  mainline Linux qcom/sm8450.dtsi    UFS host, MDSS/DPU, GIC redistributors
"""
from dataclasses import dataclass, replace
import re


@dataclass(frozen=True)
class Cpu:
    """One core. Qualcomm numbers the cores in MPIDR Aff1."""
    aff1: int          # MPIDR Aff1 value (the core number on Qualcomm)
    cluster: int       # cluster id, for the device tree
    freq: int          # clock-frequency, for the device tree
    l2: int            # l2-cache-id, for the device tree
    capacity: int = 0  # capacity-dmips-mhz, the live FDT's own measure of speed
    # 'P' or 'E': the ADT's one-byte cluster-type, which is how the kernel
    # learns that this core belongs to a performance or an efficiency cluster
    # (empty leaves it CLUSTER_TYPE_SMP, one pset for every core).
    ptype: str = ''


@dataclass(frozen=True)
class Board:
    name: str                  # 'sweet', 'mondrian'
    title: str                 # human readable
    soc: str                   # 'SM7150', 'SM8475'
    arch: str                  # 'armv8.2', 'armv9.0'
    machine_config: str        # XNU MACHINE_CONFIG
    dt_prefix: str             # device tree node prefix, e.g. 'sweet-ufs'
    payload_magic: bytes       # magic of the shim payload
    page_size: int             # 4096 or 16384

    # Kernel managed RAM. The low window is the default; --highmem picks the
    # upper one, which is what both boards use on the phone.
    phys_base: int
    mem_size: int
    alt_phys_base: int      # the other window (mkadt.py --alt-mem)
    alt_mem_size: int

    soc_base: int              # base of the /arm-io range
    gicd: int
    gicd_size: int
    gicr: int
    gicr_size: int
    gicr_pe_size: int

    fb: int                    # framebuffer the bootloader leaves running
    fb_size: int
    fb_w: int
    fb_h: int

    ufs: int                   # UFS host controller
    ufs_size: int
    gcc: int                   # global clock controller (the UFS branch lives here)
    ufs_gcc_branch: int        # the GCC branch that clocks the UFS host

    timebase: int              # architected timer frequency
    vtimer_intid: int          # GIC INTID of the virtual timer
    ipi_sgi: int               # GIC INTID of the SGI used for IPIs
    tt_l2_size: int            # size of an XNU L2 block entry (page size dependent)

    cpus: tuple                # tuple of Cpu
    ecid: int                  # synthetic ECID presented to the iOS userland
    cmdline: str = ''          # default kernel boot arguments

    # What the drivers have to talk to. Free-form, the kernel patches read
    # them by name.
    touch: str = ''            # 'goodix-i2c' | 'goodix-spi'
    keys: str = ''             # 'pm6150' | 'pm8008'
    panel: str = ''            # 'lcd-dsc' | 'amoled-dsi'
    # The fields that are still a guess. An image must not be built from
    # them: the values have to be read from the phone first (the shim dumps
    # the live device tree, tools/boards.py reads it back).
    provisional: frozenset = frozenset()
    # The seed the device tree gives the kernel (64 bytes). The kernel
    # derives the physmap slide from it, and the slide decides whether the
    # physmap fits next to the kernel's own image: with a random seed the
    # mondrian boot is a coin flip (one run in three dies in pmap_map_bd).
    # None means random (the sweet's window is big enough for any slide).
    seed: bytes | None = None
    # Firmware memory inside the window, from the live device tree's
    # /reserved-memory (the ones marked no-map). The kernel must not
    # allocate it, so the tree says the memory is what is left.
    reserved: tuple = ()
    # MPIDR Aff1 of the core the firmware gives the kernel. The device tree
    # lists it first, so `state = running` names the core that is really
    # running and `cpus=N` always includes it.
    boot_core: int = 0
    # MPIDR Aff1 of the core the firmware (and the shim) runs on. When it is
    # not the boot core, the shim parks it and the device tree leaves it out:
    # the kernel never starts a core it does not list.
    fw_core: int = 0


# --------------------------------------------------------------------------
# sweet: Redmi Note 10 Pro (SM7150 / Snapdragon 732G)
# --------------------------------------------------------------------------
SWEET = Board(
    name='sweet',
    title='Redmi Note 10 Pro (sweet, SM7150 / Snapdragon 732G)',
    soc='SM7150',
    arch='armv8.2',
    machine_config='SWEET',
    dt_prefix='sweet',
    payload_magic=b'SWEETXNU',
    page_size=16384,
    # Kernel managed RAM: above every Qualcomm XPU carve-out (see NOTES.md)
    phys_base=0xb0000000,
    mem_size=0x4d000000,
    # The live FDT memory node is <0x80000000 2G>, <0x1_00000000 0xfcc00000>;
    # every fixed reserved-memory carve-out is in the low bank and the dynamic
    # pools are limited below 4G.
    alt_phys_base=0x100000000,
    alt_mem_size=0xfcc00000,
    soc_base=0x01000000,
    gicd=0x17a00000,
    gicd_size=0x10000,
    gicr=0x17a60000,
    gicr_size=0x100000,
    gicr_pe_size=0x20000,
    # reserved-memory cont_splash_region
    fb=0x9c000000,
    fb_size=0x1700000,
    fb_w=1080,
    fb_h=2400,
    # Internal UFS host (ufshc@1d84000, sweet live FDT), UFSHCI 2.1
    ufs=0x01d84000,
    ufs_size=0x3000,
    # Qualcomm's global clock controller (every one of these SoCs has it
    # here; the live FDT of the mondrian says clock-controller@100000).
    gcc=0x100000,
    ufs_gcc_branch=0x870,
    timebase=19200000,
    vtimer_intid=19,
    ipi_sgi=1,
    # XNU maps the kernel with L2 block entries: 32 MB with 16 KiB pages
    # (ARM_16K_TT_L2_SIZE in osfmk/arm64/proc_reg.h).
    tt_l2_size=0x2000000,
    cpus=tuple(
        Cpu(aff1=i, cluster=0, freq=2304000000 if i >= 6 else 1804800000, l2=i)
        for i in range(8)
    ),
    ecid=0x5357454554000001,     # 'SWEET' + 1, synthetic
    touch='goodix-i2c',
    keys='pm6150',
    panel='lcd-dsc',
    cmdline=('debug=0xc serial=3 cpus=6 keepsyms=1 -enable_kprintf_spam '
             'rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 '
             'wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 '
             'wdt=-1 sweetfb_noconsole=1 sweetfb_hz=30'),
)

# --------------------------------------------------------------------------
# mondrian: POCO F5 Pro / Redmi K60 (SM8475 / Snapdragon 8+ Gen 1)
# --------------------------------------------------------------------------
# The eight cores are a Cortex-X2, three Cortex-A710 and four Cortex-A510.
# Qualcomm numbers them in MPIDR Aff1, like on sweet. The exact clock values
# are cosmetic for the device tree; the kernel only needs the count.
MONDRIAN = Board(
    name='mondrian',
    title='POCO F5 Pro / Redmi K60 (mondrian, SM8475 / Snapdragon 8+ Gen 1)',
    soc='SM8475',
    arch='armv9.0',
    machine_config='MONDRIAN',
    dt_prefix='mondrian',
    payload_magic=b'MONDRIAN',
    # 16 KiB, as iOS: the dyld cache's code signature is 16 KiB page hashes
    # and a 4 KiB kernel cannot validate it (cs_validate_hash panics on an
    # offset that is not 16 KiB aligned). The SoC supports the granule.
    page_size=16384,
    # Measured on the phone (2026-10-20): the live device tree that the
    # bootloader passes, read from /proc/device-tree in a recovery. The
    # /memory node has six regions: 0x80000000+0x6a000000, then a hole, then
    # 0xf4600000+0x0ba00000 (which ends exactly at 4G), and four regions above
    # 4G. The kernel gets a window inside the first one.
    #
    # The window has to satisfy four rules, each learned by a reset or a
    # panic:
    #
    # - it must contain the splash framebuffer, because the early console maps
    #   VA=PA inside the window;
    # - it must start above the firmware's own memory: the kernel image is
    #   written to the start of the window, and overwriting the hypervisor at
    #   0x80000000+0x600000 resets the phone;
    # - it must end in memory that exists: XNU takes its first heap pages from
    #   the *end* of the window, and a window ending in the hole hands them to
    #   nothing (`Undefined kernel instruction`, pc inside the physmap);
    # - it must not *contain* a carve-out or a hole in the middle. The VM
    #   hands out pages across the whole window, so the first access to a page
    #   the allocator took from 0xe0000000+ is a synchronous external abort
    #   (`Kernel data abort`, far inside the physmap of the carve-out): the
    #   first bank's firmware islands and the gap between the banks were both
    #   inside the old 1.12 GiB window.
    #
    # 0x840000000+0x240000000 (9 GiB): the largest contiguous bank the live
    # tree describes -- its 0x840000000+0xc0000000 (3 GiB) and
    # 0x900000000+0x180000000 (6 GiB) regions are adjacent, with no carve-out
    # inside. The 12 GiB of the phone are six regions: the low 1.66 GiB hold
    # the firmware islands and the splash, the 885 MiB at 0x800000000 sit
    # behind a 139 MiB hole, and 30 MiB are loose at 0x837b00000. XNU takes
    # one contiguous window, so this is the one that buys iOS its memory.
    #
    # The splash framebuffer (0xb8000000) is outside this window. The early
    # console paints it through the explicit kernel VA alias that
    # arm_vm_init installs for it, not through VA=PA (0295).
    phys_base=0x840000000,
    mem_size=0x240000000,
    # Pinned: the physmap slide comes from this seed, and with a random one
    # the boot is a coin flip (one run in three dies in pmap_map_bd). This
    # one is known to work with the window above (checked on the host).
    seed=b'\x11' * 64,
    # The firmware memory inside the window, from the live device tree's
    # /reserved-memory (the ones marked no-map). They are not holes: the
    # memory is there, but it belongs to the secure world, so the kernel
    # must not use it. XNU reads the tree's /memory node (checked on the
    # host: a /memory that describes less memory makes the kernel fail),
    # but it ignores /reserved-memory, so the regions are left out of
    # /memory instead.
    reserved=(
        (0xe0000000, 0x00600000),     # qheebsp_reserved_region
        (0xe0600000, 0x00400000),     # cpusys_vm_region
        (0xe0a00000, 0x00100000),     # hyp_reserved_region
        (0xe55f3000, 0x00009000),     # trust_ui_vm_qrtr
        (0xe55fc000, 0x00004000),     # trust_ui_vm_vblk0_ring
        (0xe5600000, 0x00100000),     # trust_ui_vm_swiotlb
        (0xe8800000, 0x00100000),     # tz_stat_region
        (0xe8900000, 0x01200000),     # tags_region
        (0xe9b00000, 0x00500000),     # qtee_region
    ),
    alt_phys_base=0x800000000,
    alt_mem_size=0x37500000,
    soc_base=0x01000000,
    # GICD/GICR: cape.dtsi and the mainline sm8450.dtsi agree, and the live
    # device tree confirms it: interrupt-controller@17100000 has
    # reg = <0x17100000 0x10000> (GICD) and <0x17180000 0x200000> (GICR),
    # redistributor-stride = 0x40000, one redistributor region.
    gicd=0x17100000,
    gicd_size=0x10000,
    gicr=0x17180000,
    gicr_size=0x200000,          # 8 redistributors, stride 0x40000
    gicr_pe_size=0x40000,
    # The splash the ABL leaves for the display: cont_splash_region at
    # 0xB8000000, 0x2b00000 (43 MiB). Source: the SM8450 display dtsi
    # (cape-sde-display.dtsi, splash_region); the shim prefers the value of
    # the live device tree.
    fb=0xb8000000,
    fb_size=0x2b00000,
    fb_w=1440,
    fb_h=3200,
    # UFS host: ufshc@1d84000 (mainline sm8450.dtsi). Same window as sweet,
    # but a UFS 3.1 controller, not the UFSHCI 2.1 sweet drives. The live
    # device tree agrees: ufshc@1d84000 with reg 0x1d84000+0x3000 (ufs_mem),
    # 0x1d88000+0x8000 (ufs_ice) and 0x1d90000+0x9000 (ufs_ice_hwkms),
    # two lanes per direction, irq SPI 265.
    ufs=0x01d84000,
    ufs_size=0x3000,
    # The live FDT: soc/clock-controller@100000 (the GCC). The UFS host's
    # clock is the branch 0x870 of it (the AXI, AHB, UniPro, ICE, PHY_AUX
    # and aggregate branches all hang off it).
    gcc=0x100000,
    ufs_gcc_branch=0x870,
    timebase=19200000,
    vtimer_intid=27,             # PPI 11 + 16, the Qualcomm virtual timer
    ipi_sgi=1,
    # 16 KiB pages: XNU maps the kernel with 32 MB L2 block entries
    # (ARM_16K_TT_L2_SIZE).
    tt_l2_size=0x2000000,
    cpus=tuple(
        Cpu(aff1=i, cluster=0 if i < 4 else (1 if i < 7 else 2),
            # The EPSS top row each cluster's domain reports (the phone
            # measured 1804/2496/2995 MHz), and the live device tree's own
            # capacity-dmips-mhz: 1024 for the four A510s, 2253 for the three
            # A710s, 2386 for the X2. The kernel sorts the clusters by the
            # capacity and de-prioritises the slow ones (0284).
            freq=1804000000 if i < 4 else (2496000000 if i < 7 else 2995000000),
            l2=0 if i < 4 else i,
            capacity=1024 if i < 4 else (2253 if i < 7 else 2386),
            # AMP: the A510 cluster is the efficiency one, the A710 and X2
            # the performance one (patch 0347; the kernel builds one pset per
            # type and steers UI-priority threads to P).
            ptype='E' if i < 4 else 'P')
        for i in range(8)
    ),
    boot_core=7,                 # the X2: the firmware's core 0 is an A510
    fw_core=0,                   # where ABL (and the shim) run on this board
    ecid=0x4d4f4e445249414e,     # 'MONDRIAN', synthetic
    touch='goodix-spi',          # Goodix over QUPv3 SE4 SPI, not I2C
    keys='pm8008',               # PM8008 (PMR735A + PM8350B), not the PM6150
    panel='amoled-dsi',
    # Nothing is provisional any more: every value above was read from the
    # phone itself.
    provisional=frozenset(),
    # The boot arguments are the ones sweet uses, with the framebuffer
    # arguments renamed for this board. serial=0 keeps the boot log off the
    # 115200-baud UART (it still goes to the ring, mondrianlog defaults on);
    # all eight cores, the EPSS governor and the USB gadget are the normal boot.
    # No gpuperf: the GMU's default vote is index 2 (285 MHz), which the frame
    # rate work measured is not the limit; index 13 (900 MHz) was a bring-up
    # experiment and only keeps the GPU rail at the top OPP.
    # The panel is the canvas: 1440x3200 at scale 3 is 480x1066 pt. Rendering
    # into a smaller 1125x2436 surface and upscaling it in swap() made the UI
    # both soft and 7% oversized, which is what "the UI looks zoomed" was.
    # Binning is on. The a7xx packet (CP_SET_PSEUDO_REG plus
    # CP_SET_BIN_DATA5_OFFSET) is in tools/mesa/mondrian-darwin.patch and
    # measures 93-94 fps on the home-screen pages against 81-87 with
    # `glenv=FD_MESA_DEBUG=nobin`, which stays the fallback: a boot that parks
    # the SQE or draws 50+ ms frames is a binning fault (docs/MONDIAN_GPU.md).
    # `mondrianaudioprobe=2` goes first: the payload builder refuses a line
    # over 607 bytes and appends `mondriantime`, and the probe prepares the
    # AW88261 pair that the ADSP worker unmutes (`docs/MONDIAN_AUDIO.md`).
    # `serial=0` and `keepsyms=1` are dropped to keep the board line short.
    cmdline=('mondrianaudioprobe=2 '
             'debug=0xc cpus=8 cpufreq=2 usb=2 '
             'rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 '
             'wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 '
             'wdt=-1 mondrianfb_noconsole=1 '
             # The driver's fallback blank: seconds without a present and
             # without a touch, then the panel is switched off with DCS 0x28
             # and the first touch switches it back on. 30 s, measured
             # 2026-11-19: the lock screen blanked three times and woke on
             # touch with no reset, while the home screen keeps presenting so
             # its timer never fires. A duplicate key is last-wins
             # (`PE_parse_boot_argn`), so override this one with EXTRA_ARGS,
             # never PREFIX_ARGS (docs/UI_PERFORMANCE.md).
             # The driver's own blank freezes the compositor: iOS never sees the
             # display sleep and does not resume CA when the panel comes back
             # (docs/UI_PERFORMANCE.md, measured 2026-12-05). 0 keeps the UI
             # presenting; only a real display power state may blank it.
             'mondrianfb_blank=0 '
             # Double buffer (0645/0648) is the default since 2026-12-18: the
             # 15:00 glitches were flush mode 1, not the flip (docs/UI_PERFORMANCE.md
             # item 14), the switcher snapshot is fixed, and the drag run read
             # 103-115 fps/present, 98-114/120 panel, copy 2.4 ms, no gap over
             # 19 ms inside a swipe. =0 stays as the single-buffer fallback.
             'mondrianfb_dbuf=1 '
             # The hook in SpringBoard (0x4) renders: lock screen, home screen,
             # Control Center, apps; the whole hook in backboardd or
             # runningboardd leaves the glass black, measured 2026-11-16
             # (docs/MONDIAN_GPU.md). Bit 2 is backboardd, and `mondrianmetalui=1`
             # gives it the injector instead of the hook, so CoreAnimation's
             # GLES renderer can be used there (xnu/patches-mondrian/0344).
             # Bit 8 (0x100) is MobileSlideShow: the CGImage-to-surface bridge
             # is what makes Photos' Library tiles and viewer draw (measured
             # 2026-11-19), so it belongs to the default mask and not to a
             # probe file. Bit 10 (0x400) is every app in /Applications, which
             # carries the same bridge and nothing else (0402): a CGImage does
             # not cross to the window server on this port, so Settings' switch
             # drew its track and no knob without it. Bit 11 (0x800) is
             # kbd and Spotlight, and it belongs here too: the software
             # keyboard is laid out in Spotlight and UIKit gives its
             # automatic 414 pt on this 480 pt panel, which clips `p`,
             # delete and `search` on the first presentation (measured
             # 2026-11-21). 6 | 0x100 | 0x400 | 0x800 = 3334.
             # `mondriankeepawake=0` takes both idle-timer holds off for a boot;
             # the idle timer still never fires, so the holds are the default
             # (docs/MONDIAN_PORT.md). `mondrianautolock=N` writes the root's
             # auto-lock preference (measured missing: SBLockScreenAutoLockTime;
             # the hook prints it). The holds stay on: with them off the phone
             # locks itself mid-experiment and every UI test then needs a hand
             # on the glass (measured 2026-11-19). `mondrianunlock=1` is what
             # makes the boot testable without a hand: a cold boot starts at the
             # lock screen and the hook opens it and re-requests it every
             # minute. `mondrianautolock` is the token a *deployed* image drops:
             # this line plus the 24-byte `mondriantime` stamp and the two
             # separators is 628 bytes against the 607 the userland reads, so
             # `image.sh` is called with `CMDLINE_REPLACE` set to this line minus
             # ` mondrianautolock=86400` and `PREV_ARGS=` (measured 2026-12-10:
             # 605 bytes, the arg probe and the stamp both on the phone, and
             # `tools/ring-triage.py` reports the missing token until the image
             # matches). Drop the probe instead and audio loses its boot probe.
             # The sampler (`mondriansample=`) is a diagnostic and is
             # added per experiment, not carried here: with it the line is
             # 608 bytes and the kernel refuses every reader.
             # 3342 = 3334 + 0x8: the poster extensions get the injector and,
             # when the file is in /private/var/vm, this port's Metal. They are
             # the only way to learn whether WallpaperKit renders through it.
             # `mondrian_gpu_hook=1` puts the window server (backboardd) on the
             # Mesa GLES injector instead of this port's Metal. Measured
             # 2026-12-11 with ring-driven page swipes and `mondrianfb_fps=1`:
             # fps 92-115 (peak 115), against 53 for the Metal product, so it is
             # the default. `mondrianmetalui=1` in its place selects the Metal
             # path (docs/UI_PERFORMANCE.md item 7).
             'mondrian_ui_hook=52511 mondrian_gpu_hook=1 mondriankeepawake=1 '
             # `mondrianmetalca=1` names this port's CoreAnimation plug-in
             # bundle (MondrianMetal.bundle, 0567/0571) in IOAcceleratorES'
             # `MetalPluginClassName`. Measured 2026-12-05: QuartzCore reads it,
             # loads the bundle and gives CA a Turnip device; it is what makes
             # the `metal_m2v=1` CoreAnimation path reachable at all.
             # `mondrianmetalui=1` gives backboardd this port's Metal instead of
             # the GLES injector (kern_exec.c checks it before
             # mondrian_gpu_hook). Measured 2026-12-05 with the CA bundle in
             # place: the window server composes the home screen through
             # AdrenoMetal/metal2vulkan/Turnip (no ROG refusals, no aborts). The
             # apps and poster extensions keep the GLES injector. The fallback
             # is `mondrian_gpu_hook=1` in place of this argument, which puts
             # the window server back on Mesa GLES.

             # mondrianpostermetal gives the poster only this port's Metal
             # provider: the probe for whether the GL injector is what
             # keeps the extension from checking in (0570).
             'metal_m2v=1 mondrianmetalca=1 metal_all=1 '
             'mondrianunlock=1 mondrianautolock=86400 mondrianbt=1 '
             # The media client is a process of its own, spawned by the hook
             # (tools/mondrian-ui-hook.m): CoreAudio linked into the injected
             # dylib leaves the hook inert (measured 2026-12-02), and the client
             # is what makes CoreAudio set the Speaker default and start a
             # queue, which is the step between "the HAL writes frames" and "a
             # system client plays" (docs/MONDIAN_AUDIO.md).
             'mondrianaudio=1 '
             # The ADSP start is also what creates /dev/mondrian-audio
             # (0509 calls mondrian_audio_dev_init() from
             # mondrian_adsp_start()); without it the plug-in answers
             # "No such file or directory" and drops every frame. Needs
             # /private/var/vm/adsp.mbn on the root (docs/MONDIAN_AUDIO.md).
             # `adspkeepgraph=1` makes the DSP the TDM frame's owner: the
             # device graph starts, the AW88261 pair locks to its clock and
             # the HAL's PCM ring is re-queued to the sink (0561-0563,
             # measured 2026-12-04). It is the default since 2026-12-17: the
             # CPU-clocked path (`adspnograph=1 adspsoft=1 adspsoftpcm=1`)
             # keeps a whole core spinning on `cntvct_el0` (measured: the
             # softtdm thread ran 200 million frames) and is now only the
             # fallback; `adspkeepgraph=1` must not be combined with the
             # soft tokens (docs/MONDIAN_AUDIO.md).
             'mondrianadsp=1 adspkeepgraph=1 '
             # Trust the CPU-write announcements on GEM_SUBMIT (0640s / Mesa
             # tools/mesa/mondrian-gpu-writes.patch): the kernel then writes
             # back only the buffers the client marked, instead of every
             # mapped buffer of the submission. Measured 2026-12-17 with the
             # 16 KiB freedreno heaps: ~90 us a submission (68 us bufferSync)
             # against ~260 us with the mapped fallback. Needs the
             # libOSMesa.8.dylib built by tools/mk-mesa-ios.sh with the small
             # heaps + write patches (xnu 0653/0654/0655).
             'gpusyncwrites=1 '
             # bluetoothd only evaluates a serial transport when it has a local
             # Bluetooth address, and the address comes from the preference it
             # reads only when this token is in kern.bootargs: without it the
             # process exits 0 at startup and never looks at /dev/cu.bluetooth
             # (docs/MONDIAN_WIRELESS.md). The value it generates itself is
             # persisted, so the token is all that is needed.
             # The dual-boot layout puts the iOS root on the `darwin` GPT
             # partition and leaves `userdata` to Android; the kernel finds the
             # root by name (0059) and the console ring and touch blob follow it
             # (0096, 0153; docs/MONDIAN_PORT.md, "Dual boot").
             'ufsroot=darwin '
             ''
             # Hand bluetoothd its transport at exec (0388): without it the
             # daemon falls back to USB, has no such device, and exits before
             # it opens /dev/cu.bluetooth. The launchd job table is not an
             # option for this - writing it stops the boot at two processes
             # (docs/MONDIAN_WIRELESS.md).
             
             # The firehose subsystem is 11600: a receive with id 11600 on
             # logd is a buffer registration, 11601 is the synchronous push
             # that blocks a writer. Resolved by name so the traced pid does
             # not depend on the boot.
             ''
             # Measured against Android's own kernel (an OrangeFox boot, the
             # vendor drivers): the pack is 4.42 V full (`voltage_max`), and at
             # 3.701 V the gauge says 18 % -- with the old 4.15/3.80 table the
             # same pack read 1 % on iOS. 3.35 V is the device tree's
             # shutdown-voltage. `battfix=mv:pct,...` replaces the built-in
             # table; the points are sorted by voltage, whatever order they are
             # written in.
             'battfix=3350:0,3701:18,4420:100 '
             'gpu=1 gpupower=1 gmustart=1 gpugx=1 gpucp=1 gpusubmit=1 '
             # The panel comes up at this DBV (of 4095) on every boot: the
             # hardware has no saved brightness of its own, and CoreBrightness
             # starts from its own small value. A quarter of full scale.
             'mondrianbl=1024 '
             # Cut the jobs that abort in their own code on this port: the
             # calendar daemon and the three speech synthesisers were about
             # 400 of one boot's crashes, and each respawn costs a dyld load
             # and a synchronous HFS+ read. The kernel refuses their exec
             # (0316); `quiet` is the built-in list, any other value names
             # processes. Not a number: PE_parse_boot_argn would store one as
             # a binary integer instead of a string. `none` matches nothing.
             # Measured 2026-11-16 with the UI up, over one-minute windows on
             # the live channel (`execdeny`): off = 1 crash/min, the three
             # voice daemons = 12, `quiet` = 55, and the exec count did not
             # move (28-30/min either way). A refused exec is a SIGKILL the
             # crash reporter counts, so the list stays off; the explicit
             # `mondriankill=none` token is gone to make room for
             # `gpusyncwrites=1` (the parser's default is already off).
             # glblob=1: the kernel carries the UI hook, the app picture bridge
             # (0634) and the CoreAnimation dylibs and writes them into
             # /private/var/vm at boot, so a hook/bridge change costs one kernel
             # build and one `fastboot boot` instead of a userdata flash. Without
             # it the boot silently runs the copy the previous boot left there
             # (the existence check cannot tell them apart).
             # No mondrianreset token: the kernel's default is no timer
             # reset to fastboot, and the boot line is at its ceiling.
             'glblob=1'),
)

BOARDS = {b.name: b for b in (SWEET, MONDRIAN)}


def get_board(name):
    """Board by name ('sweet', 'mondrian')."""
    try:
        return BOARDS[name]
    except KeyError:
        raise SystemExit(f'unknown board "{name}"; known: {", ".join(sorted(BOARDS))}')


def provisional_fields(board):
    """The fields of the board that are still a guess, with their values."""
    return {f: getattr(board, f) for f in sorted(board.provisional)}


def is_measured(board):
    """True when every value of the board comes from the phone."""
    return not board.provisional


def require_measured(board, what):
    """Stop unless the board was measured on the phone.

    A bootable image is built from the memory map and the framebuffer of the
    phone. If those are still guesses, the image can write to a register
    that is not a framebuffer, so the build is refused.
    """
    fields = provisional_fields(board)
    if not fields:
        return
    raise SystemExit(
        f'{what}: the board "{board.name}" is not measured yet.\n'
        f'  Still a guess: ' +
        ', '.join(f'{k}={v:#x}' for k, v in fields.items()) + '\n'
        f'  Read them off the phone first (the shim dumps the live device\n'
        f'  tree) and put them in tools/boards.py, or pass --allow-provisional\n'
        f'  if you know what you are doing.')


# --------------------------------------------------------------------------
# Live device tree facts
# --------------------------------------------------------------------------
# The shim can print the device tree the bootloader handed it. The lines look
# like
#
#   FACT memory 0 0x00000000 0x80000000
#   FACT reg /ufs_mem 0x01d84000 0x3000
#
# and are parsed here so that a board can be filled in without guessing.
_FACT_RE = re.compile(r'^FACT\s+(\S+)\s+(\S+)\s*(.*)$')


def parse_facts(text):
    """Parse a shim dtb dump into a dict of facts."""
    facts = {}
    for line in text.splitlines():
        line = line.strip()
        m = _FACT_RE.match(line)
        if not m:
            continue
        kind, key, rest = m.group(1), m.group(2), m.group(3).split()
        facts[(kind, key)] = [int(v, 0) for v in rest]
    return facts


def apply_facts(board, facts):
    """Return a copy of board with the values from a shim dtb dump applied.

    Only the keys the dump actually carries are touched, so a partial dump
    (say, only the memory node) still works. The fields that the dump
    measured are no longer provisional.
    """
    b = board
    done = set()

    # Memory banks: "FACT memory reg0 <base> <size>".
    banks = [(v[0], v[1]) for (kind, key), v in facts.items()
             if kind == 'memory' and key.startswith('reg') and len(v) >= 2]
    if banks:
        banks.sort()
        # The shim gives the kernel the highest region of at least 512MB (the
        # low bank of this phone carries the bootloader, the modem and the
        # firmware carve-outs), so the image has to be built for that one.
        big = [x for x in banks if x[1] >= 0x20000000]
        best = max(big, key=lambda x: x[0]) if big else max(banks, key=lambda x: x[1])
        b = replace(b, phys_base=best[0], mem_size=best[1])
        rest = [x for x in banks if x != best]
        if rest:
            alt = max(rest, key=lambda x: x[1])
            b = replace(b, alt_phys_base=alt[0], alt_mem_size=alt[1])
        done |= {'phys_base', 'mem_size', 'alt_phys_base', 'alt_mem_size'}

    for (kind, key), values in facts.items():
        if kind != 'reg' or len(values) < 2:
            continue
        name = key.rsplit('/', 1)[-1]
        base = name.split('@')[0]
        if name.startswith('ufs') and len(values) >= 2:
            b = replace(b, ufs=values[0], ufs_size=values[1])
            done |= {'ufs', 'ufs_size'}
        elif base in ('intc', 'gic', 'interrupt-controller') and len(values) >= 2:
            # The device tree describes the GIC (GICD plus the redistributor
            # window) with a single reg. The GICR sits 512KB above the GICD on
            # this SoC, and the redistributor stride follows from the size.
            gicd, gicd_size = values[0], values[1]
            b = replace(b, gicd=gicd, gicd_size=gicd_size)
            done |= {'gicd', 'gicd_size'}
            if len(values) >= 4:
                b = replace(b, gicr=values[2], gicr_size=values[3])
                done |= {'gicr', 'gicr_size'}
        elif 'splash' in name or 'screen' in name:
            # the framebuffer the bootloader leaves for the panel
            b = replace(b, fb=values[0], fb_size=values[1])
            done |= {'fb', 'fb_size'}

    b = replace(b, provisional=frozenset(board.provisional - done))
    return b


if __name__ == '__main__':
    import sys
    for b in BOARDS.values():
        print(f'{b.name:9} {b.soc:8} {b.arch:8} page={b.page_size} '
              f'gicd={b.gicd:#x} ufs={b.ufs:#x} fb={b.fb:#x} '
              f'alt={b.alt_phys_base:#x}+{b.alt_mem_size:#x}')
    if len(sys.argv) > 1:
        print(parse_facts(open(sys.argv[1]).read()))
