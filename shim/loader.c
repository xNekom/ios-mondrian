/*
 * Milestone 4: act as iBoot for xnu.
 *
 * mkpayload.py already resolved the kernel's chained fixups and built the
 * ADT, so this only has to: find the payload in the ABL ramdisk, copy the
 * segments to phys_base + (vmaddr - virt_base), place the ADT and
 * boot_args behind the kernel, and jump to the entry point with the MMU
 * and caches off, x0 = boot_args (physical).
 */
#include <stdint.h>
#include "board.h"
#include "console.h"
#include "fdt.h"
#include "loader.h"
#include "lz4.h"
#include "mmu.h"

/* libc.c: no header carries them, and an implicit declaration is a bug. */
void *memmove(void *dst, const void *src, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define BOOT_LINE_LENGTH	1024
#define PAGE_16K		0x4000UL

struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};

struct payload {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};

/* pexpert/pexpert/arm64/boot.h, Revision/Version 2 */
struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct boot_args {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct boot_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char CommandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags, memSizeActual;
};

_Static_assert(__builtin_offsetof(struct payload, segs) == 0x448, "payload header layout");
_Static_assert(__builtin_offsetof(struct boot_args, Video) == 40, "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, CommandLine) == 108, "boot_args layout");
_Static_assert(sizeof(struct boot_args) == 1152, "boot_args layout");

/* MMU off: everything is Device memory, so copy in aligned 8-byte words. */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	for (uint64_t i = 0; i < n / 8; i++)
		d[i] = 0;
}

/* The same, with 16-byte stores: under the non-cacheable wipe map the
 * interconnect merges them into full-width bursts, and a wider store is a
 * wider burst. */
static void zero64_wide(uintptr_t dst, uint64_t n)
{
	uintptr_t p = dst, e = dst + (n & ~15UL);

	for (; p < e; p += 16)
		__asm__ volatile("stp xzr, xzr, [%0]" : : "r"(p) : "memory");
	for (; p < dst + n; p += 8)
		*(volatile uint64_t *)p = 0;
}

/* The memory regions of the phone, from the device tree. */
static uint64_t mem_regs[64];
static int n_mem_regs;

/* Wipe the window the kernel is going to get.
 *
 * The real bootloader hands the kernel memory it has scrubbed, and the
 * kernel counts on it: on sweet the window is DRAM that Android never
 * touched, so it is zero already. On this phone the window is Android's
 * live memory, and the kernel read a stale pointer out of it and jumped
 * to it ("Undefined kernel instruction", pc inside its own heap).
 *
 * Only the parts of the window that the device tree says are memory are
 * wiped: this phone's RAM has a hole (0xea000000..0xf4600000) and writing
 * there faults. The framebuffer is left alone so the console stays on the
 * screen, and so is the firmware's own memory: it is not a hole, it
 * belongs to the secure world, and scribbling on it makes the phone reset.
 */
static void wipe_window(uint64_t base, uint64_t size)
{
	const uint64_t chunk = 0x10000;	/* 64 KiB at a time */
	uint64_t end = base + size;
	uint64_t next = base + 0x20000000UL;
	int fast;

	con_hex64("WIPE", base);
	con_hex64("WIPEND", end);
	/*
	 * With the MMU off this loop is minutes of Device-nGnRnE stores (the
	 * kernel enters 15 ms after arm_init, so the wipe is the boot). The
	 * temporary non-cacheable map makes the stores merge and the loop
	 * costs seconds; if it cannot be built the old path still runs.
	 */
	fast = mmu_wipe_begin(base, end, mem_regs, n_mem_regs) == 0;
	con_str("WIPEMAP", fast ? "normal non-cacheable" : "device (slow)");

	for (int i = 0; i < n_mem_regs; i++) {
		uint64_t rb = mem_regs[i * 2], rs = mem_regs[i * 2 + 1];
		uint64_t a = rb > base ? rb : base;
		uint64_t b = (rb + rs) < end ? (rb + rs) : end;

		if (a >= b)
			continue;
		for (uint64_t p = a; p < b; p += chunk) {
			uint64_t q = p + chunk;
			if (q > b)
				q = b;
			int skip = 0;
			if (FB_BASE < q && FB_BASE + FB_SIZE > p)
				skip = 1;			/* the console */
			for (int k = 0; !skip && k < BOARD_RESERVED_N; k++)
				if (board_reserved[k][0] < q &&
				    board_reserved[k][0] + board_reserved[k][1] > p)
					skip = 1;		/* the secure world */
			if (!skip) {
				if (fast)
					zero64_wide(p, q - p);
				else
					zero64(p, q - p);
			}
			/* Every 512 MiB, so a wipe that stalls says where. */
			if (p >= next) {
				next = p + 0x20000000UL;
				con_hex64("WIPE", p);
				con_skip();
			}
		}
	}
	mmu_wipe_end();
	con_str("WIPE", "done");
}

static int magic_ok(const char *m)
{
	static const char want[] = PAYLOAD_MAGIC;
	for (int i = 0; i < 8; i++)
		if (m[i] != want[i])
			return 0;
	return 1;
}

/* The window of RAM the kernel gets. The device tree of the phone is the
 * truth about it; the payload header only knows what the image was built
 * for. */
static uint64_t win_base, win_size;

void loader_set_window(uint64_t base, uint64_t size)
{
	win_base = base;
	win_size = size;
}

void loader_set_regions(const uint64_t *regs, int n)
{
	if (n > 32)
		n = 32;
	for (int i = 0; i < n * 2; i++)
		mem_regs[i] = regs[i];
	n_mem_regs = n;
}

/* The memory regions, so the console can show what the shim picked. */
void loader_report_regions(void)
{
	for (int i = 0; i < n_mem_regs; i++)
		con_hex2("MEM", "at=", (uint32_t)(mem_regs[i * 2] >> 32),
			 "size=", (uint32_t)mem_regs[i * 2]);
}

typedef void (*xnu_entry_t)(uint64_t boot_args_pa);

/* How much of the ramdisk the payload takes. */
static uint64_t
payload_size(const struct payload *p)
{
	uint64_t end = p->adt_off + p->adt_size;

	for (uint32_t i = 0; i < p->nsegs; i++) {
		uint64_t e = p->segs[i].file_off + p->segs[i].file_size;
		if (e > end)
			end = e;
	}
	return end;
}

/*
 * The bootloader does not always tell us where it put the ramdisk: it
 * publishes the address in the device tree, and only when the image carries
 * a tree for it to patch. Look for the payload ourselves.
 */
static uintptr_t
loader_scan_payload(void)
{
	uint64_t want = 0;

	for (int k = 0; k < 8; k++)
		want |= (uint64_t)(unsigned char)PAYLOAD_MAGIC[k] << (8 * k);

	for (int i = 0; i < n_mem_regs; i++) {
		uint64_t base = mem_regs[i * 2], size = mem_regs[i * 2 + 1];
		con_hex2("SCAN", "at=", (uint32_t)(base >> 32), "size=", (uint32_t)base);
		for (uint64_t a = base; a + 64 <= base + size; a += 64) {
			if (*(volatile uint64_t *)a == want)
				return (uintptr_t)a;
		}
	}
	return 0;
}

/* The end of the shim image: the payload is appended right after it. */
extern char _end[];	/* the payload follows it: the compiler cannot know */

/* The appended payload, LZ4 compressed: the build cannot send 15MB over
 * the USB link of this phone. The header is read as bytes because the
 * compiler does not know that the payload follows _end.
 *
 *   0  "LZ4P"      4  version   8  raw size   16  compressed size   24 data
 */
#define BLOB_RAW	8
#define BLOB_COMP	16
#define BLOB_DATA	24

static uint64_t
blob_u64(const uint8_t *p)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t
blob_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int
blob_ok(const uint8_t *p)
{
	return p[0] == 'L' && p[1] == 'Z' && p[2] == '4' && p[3] == 'P' &&
	       blob_u32(p + 4) == 1;
}

#if BOARD_BOOT_CORE
/*
 * The kernel on another core (BOARD_BOOT_CORE).
 *
 * The firmware runs on core 0, one of this SoC's four A510s, and the core
 * the kernel's boot processor runs on is the one the scheduler keeps for
 * what it cannot place better (and the one its real-time threads go to
 * first). PSCI starts the kernel on the X2 instead, and this core stays
 * here, parked: the kernel's device tree does not list it (tools/mkadt.py),
 * so the kernel never tries to start it, and the machine runs on the seven
 * cores that are left.
 *
 * Parking, not PSCI CPU_OFF: measured 2026-11-08, CPU_OFF from EL2 does not
 * take this core down on this TZ. It returns, and the core is left running
 * at EL2, where the only vectors are the shim's: the next interrupt goes
 * somewhere no one planned, and the kernel later sees that core inside its
 * own scheduler with no state of ours behind it. A parked core with DAIF
 * masked takes nothing and touches nothing.
 *
 * The core that PSCI switches on has the reset state of one: no CPACR (the
 * first NEON instruction traps), no vectors, no translation tables. It gets
 * the ones the running core has, read back from the system registers, which
 * is exactly the state the kernel is about to start in.
 */
#define PSCI_CPU_ON	0xC4000003UL

static struct {
	uint64_t stage;		/* 1: that core is entering the kernel */
	uint64_t vbar, cpacr, mair, tcr, ttbr0, sctlr;
	uint64_t entry, args;
	uint64_t target;	/* MPIDR, for the photograph */
} handoff __attribute__((aligned(64)));

extern void kernel_handoff_entry(void);

#define READ_SYSREG(name) ({ uint64_t _v; __asm__ volatile("mrs %0, " name : "=r"(_v)); _v; })

static long
psci_call(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;

	__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : :
	    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
	    "x14", "x15", "x16", "x17", "cc", "memory");
	return (long)x0;
}

/* Everything below runs with the image cached (write-back), so the core that
 * is switched on next must not find its copy of this before the cache line
 * reaches the point of coherency. */
static void
dc_clean(const void *p, uint64_t len)
{
	uint64_t line = 4UL << ((READ_SYSREG("ctr_el0") >> 16) & 0xf);
	uintptr_t a = (uintptr_t)p;

	for (uintptr_t x = a & ~(line - 1); x < a + len; x += line)
		__asm__ volatile("dc cvac, %0" : : "r"(x) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

/* x0 = boot_args (physical), as core 0 would have passed them.
 *  1: that core took the kernel (this one is parked; does not return)
 *  0: PSCI refused to start it, nothing was started
 * -1: it started but never reached the entry point */
static int
loader_boot_on_core(uintptr_t entry_pa, uintptr_t ba_pa)
{
	uint64_t target = (uint64_t)BOARD_BOOT_CORE << 8;
	uint64_t start, hz;
	long rc;

	handoff.stage = 0;
	handoff.vbar = READ_SYSREG("vbar_el1");
	handoff.cpacr = READ_SYSREG("cpacr_el1");
	handoff.mair = READ_SYSREG("mair_el1");
	handoff.tcr = READ_SYSREG("tcr_el1");
	handoff.ttbr0 = READ_SYSREG("ttbr0_el1");
	handoff.sctlr = READ_SYSREG("sctlr_el1");
	handoff.entry = entry_pa;
	handoff.args = ba_pa;
	handoff.target = target;
	dc_clean(&handoff, sizeof(handoff));

	con_hex64("BOOTCPU", target);
	rc = psci_call(PSCI_CPU_ON, target, (uintptr_t)&kernel_handoff_entry,
	    (uintptr_t)&handoff);
	con_hex64("CPUON", (uint64_t)rc);
	if (rc != 0)
		return 0;

	/* Three seconds: PSCI answers before the core is even out of reset and
	 * the kernel's own entry is the next instruction after the stub. */
	hz = READ_SYSREG("cntfrq_el0");
	start = READ_SYSREG("cntvct_el0");
	while (!handoff.stage && READ_SYSREG("cntvct_el0") - start < 3 * hz)
		__asm__ volatile("isb" ::: "memory");
	con_hex64("STAGE", handoff.stage);
	if (!handoff.stage)
		return -1;

	/*
	 * The kernel owns the machine, and this core is not part of it: the
	 * device tree does not list it. Park here with everything masked.
	 * Not PSCI CPU_OFF: on this TZ it returns and leaves the core running
	 * at EL2 with the shim's vectors (see the comment above).
	 */
	__asm__ volatile("msr daifset, #0xf" ::: "memory");
	for (;;)
		__asm__ volatile("wfi");
}
#endif /* BOARD_BOOT_CORE */

extern uint64_t shim_start_ticks;

static uint64_t
shim_ticks(void)
{
	uint64_t t;

	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t));
	return t;
}

static uint32_t
shim_ms(uint64_t from)
{
	return (uint32_t)((shim_ticks() - from) * 10 / 192000);	/* 19.2 MHz */
}

static uint32_t
shim_uint(char *out, uint32_t value)
{
	char tmp[12];
	uint32_t n = 0, i;

	do {
		tmp[n++] = (char)('0' + value % 10);
		value /= 10;
	} while (value != 0);
	for (i = 0; i < n; i++) {
		out[i] = tmp[n - 1 - i];
	}
	return n;
}

const char *loader_boot(uintptr_t dtb)
{
	uint64_t rd_start, rd_end;
	uint64_t t_loader = shim_ticks();
	uint32_t ms_wipe = 0, ms_unpack = 0, ms_jump = 0, ms_pre;

#if BOARD_WIPE
	/*
	 * Before anything is placed in the window: the kernel expects it to
	 * be scrubbed.
	 */
	if (win_base && win_size)
		wipe_window(win_base, win_size);
	ms_wipe = shim_ms(t_loader);
#endif

	/* The payload the build appended to this image, unpacked in place. */
	if (blob_ok((const uint8_t *)&_end[0])) {
		const uint8_t *b = (const uint8_t *)&_end[0];
		uint64_t raw = blob_u64(b + BLOB_RAW);
		uint64_t comp = blob_u64(b + BLOB_COMP);
		/*
		 * Unpack at the top of the window, not at a fixed offset past
		 * the kernel: the kernel image spans one L2 block below its
		 * link address, which is 32 MiB with the 16 KiB pages this
		 * board runs, and the image then reaches past a 32 MiB offset
		 * (the ramdisk copy used to overwrite the payload it was
		 * reading from). The window is the free DDR region, so its top
		 * is as good as any other and nothing else lives there.
		 */
		uint64_t scratch = (win_base + win_size - raw) & ~0xFFFUL;

		con_hex64("BLOB", (uint64_t)(uintptr_t)b);
		con_hex64("BCMP", comp);
		con_hex64("BRAW", raw);
		con_hex64("BDST", scratch);
		con_hex64("BWIN", win_base);
		con_hex64("BWSZ", win_size);
		if (!win_size || scratch < win_base)
			return "no room to unpack the payload";
		long n = lz4_decompress_frame(b + BLOB_DATA, comp,
					      (uint8_t *)(uintptr_t)scratch, raw);
		ms_unpack = shim_ms(t_loader);
		if (n < 0 || (uint64_t)n != raw) {
			con_hex2("BADUNP", "n=", (uint32_t)n, "raw=", (uint32_t)raw);
			return "cannot unpack the payload";
		}
		con_hex2("UNPACK", "n=", (uint32_t)n, "at=", (uint32_t)(scratch >> 32));
		rd_start = scratch;
		rd_end = scratch + raw;
	} else if (!fdt_chosen_u64(dtb, "linux,initrd-start", &rd_start) ||
	    !fdt_chosen_u64(dtb, "linux,initrd-end", &rd_end))
		return "no initrd in /chosen";
	con_hex2("INITRD", "lo=", rd_start, "hi=", rd_end);

	const struct payload *p = (const struct payload *)rd_start;
	if (!magic_ok(p->magic)) {
		/* Not there: show what is, and go looking for the payload. */
		con_bytes("RD", (const void *)rd_start, 32);
		uintptr_t found = loader_scan_payload();
		if (!found)
			return "no payload (" PAYLOAD_MAGIC ")";
		con_hex("FOUND", found);
		rd_start = found;
		p = (const struct payload *)rd_start;
		if (!magic_ok(p->magic))
			return "no payload (" PAYLOAD_MAGIC ")";
		rd_end = rd_start + payload_size(p);
	}
	if (p->version != 1 || (p->adt_off & 7) || (rd_start & 7))
		return "bad payload header";

	uint64_t phys_base = p->phys_base, mem_size = p->mem_size;

	/* The window the bootloader reported wins over the payload header. */
	if (win_size)
		phys_base = win_base, mem_size = win_size;

	uint64_t pa_of_va_base = phys_base - p->virt_base;	/* pa = va + this */
	con_hex2("PHYS", "base=", phys_base, "size=", mem_size);
	con_hex("VIRT", p->virt_base);
	con_hex("ENTRY", p->entry_va);
	/*
	 * The payload must not overlap where the kernel goes. Compare with
	 * the kernel image, not with the whole window: the window is the
	 * 885MB region the device tree describes, and the unpacked payload
	 * lives in it, past the kernel image.
	 */
	uint64_t kern_pa = p->kernel_end + pa_of_va_base;
	if (rd_end > kern_pa && rd_start < kern_pa + 0x100000)
		return "ramdisk overlaps kernel memory";

	/* What we are about to copy, and from where. */
	con_bytes("PAY", (const void *)rd_start, 16);
	for (uint32_t i = 0; i < p->nsegs; i++)
		con_hex2("SEG", "dst=", (uint32_t)((p->segs[i].vmaddr + pa_of_va_base) >> 32),
			 "off=", (uint32_t)(p->segs[i].file_off >> 32));

	for (uint32_t i = 0; i < p->nsegs; i++) {
		const struct payload_seg *s = &p->segs[i];
		uintptr_t dst = s->vmaddr + pa_of_va_base;
		copy64(dst, rd_start + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			zero64(dst + ((s->file_size + 7) & ~7UL), s->vmsize - ((s->file_size + 7) & ~7UL));
	}
	con_hex2("SEGS", "n=", p->nsegs, "end=", p->kernel_end + pa_of_va_base);
	/* What is at the entry point now: proof that the copy worked. */
	con_bytes("KERN", (const void *)(p->entry_va + pa_of_va_base), 16);

	/* ADT, then boot_args, behind the kernel; everything below topOfKernelData is ours. */
	uintptr_t adt_pa = p->kernel_end + pa_of_va_base;
	copy64(adt_pa, rd_start + p->adt_off, p->adt_size);
	uintptr_t ba_pa = (adt_pa + p->adt_size + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uintptr_t top = ba_pa + PAGE_16K;

	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = phys_base;
	ba->memSize = mem_size;
	ba->topOfKernelData = top;
	ba->Video.v_baseAddr = FB_BASE;
	ba->Video.v_display = 1;
	ba->Video.v_rowBytes = FB_STRIDE;
	ba->Video.v_width = FB_W;
	ba->Video.v_height = FB_H;
	ba->Video.v_depth = 32;
	ba->deviceTreeP = adt_pa - pa_of_va_base;	/* xnu reads it with the MMU on: a VA */
	ba->deviceTreeLength = (uint32_t)p->adt_size;
	/*
	 * The payload carries this board's command line, and it has to reach
	 * XNU whole: boot_args.CommandLine holds 1024 bytes and PE_parse_boot_argn
	 * keeps the last occurrence of every key (measured 2026-11-19). The
	 * bootloader's /chosen/bootargs is only sometimes useful -- booted with
	 * `fastboot boot`, ABL fills it with its own Android line
	 * (console=ttyMSM0..., androidboot.*), which XNU does not parse and
	 * which is long enough to push ours out of the buffer. Give the payload
	 * its room first and let the bootloader's line take only what is left in
	 * front of it: the payload goes last, so it wins a key the Android line
	 * also carries, and `fastboot boot --cmdline` cannot override it.
	 *
	 * The 1024 is the kernel's, not the reader's: iOS userland asks for
	 * kern.bootargs with a 608-byte buffer and XNU copies the whole string
	 * (sysctl_io_string, trunc = 0), so a longer line is ENOMEM for every
	 * daemon that reads it -- watchdogd reads it on each launch and aborts
	 * when the call fails, and launchd answers with a respawn. Measured: an
	 * Android line plus a 526-byte payload line came to 939 bytes and cost
	 * four watchdogd aborts in the first ninety seconds.
	 */
	{
		uintptr_t bdata = 0;
		uint32_t blen = 0;
		uint32_t used = 0;
		uint32_t plen = 0;
		uint32_t room;

		/*
		 * The tail of the line belongs to the bootloader's own arguments:
		 * `room` is what the Android line may take, and it leaves the
		 * payload's line and one byte for the terminator inside the 607 the
		 * userland can read. Measured 2026-11-18: nothing is appended after
		 * the payload's line any more -- the shim's marks go to the console --
		 * so the whole line stays inside the ceiling.
		 */
#define CMDLINE_SHIM_ROOM 1u
#define CMDLINE_USERLAND_MAX 607u
		while (p->cmdline[plen] != 0 && plen < BOOT_LINE_LENGTH - 1) {
			plen++;
		}
		room = 0;
		if (plen + CMDLINE_SHIM_ROOM < CMDLINE_USERLAND_MAX) {
			room = CMDLINE_USERLAND_MAX - plen - CMDLINE_SHIM_ROOM;
		}
		if (fdt_node_prop(dtb, "/chosen", "bootargs", &bdata, &blen) && blen > 0) {
			const char *s = (const char *)bdata;

			for (uint32_t i = 0; i < blen && s[i] != 0 && used < room; i++) {
				ba->CommandLine[used++] = s[i];
			}
			if (used > 0 && ba->CommandLine[used - 1] != ' ') {
				ba->CommandLine[used++] = ' ';
			}
		}
		for (uint32_t i = 0; i < plen; i++) {
			ba->CommandLine[used++] = p->cmdline[i];
		}
		/*
		 * The shim's own phases, in milliseconds: before the loader, the
		 * window wipe, the unpack, and everything up to the jump. They go
		 * to the console, never into CommandLine: iOS userland reads
		 * `kern.bootargs` with a 608-byte buffer, so every byte spent here
		 * is taken from an argument the kernel needs. Measured 2026-11-18:
		 * a 631-byte line made that read ENOMEM and `watchdogd` aborted on
		 * every launch, a respawn loop the ring counted 34 times a boot.
		 */
		ms_jump = shim_ms(t_loader);
		ms_pre = shim_ms(shim_start_ticks);
		con_hex2("SHIMT", "s0=", ms_pre, "s1=", ms_wipe);
		con_hex2("SHIMT", "s2=", ms_unpack, "s3=", ms_jump);
		ba->CommandLine[used] = 0;
		con_str("CMDLINE", (const char *)ba->CommandLine);
	}
	ba->memSizeActual = mem_size;
	con_hex2("BOOTARG", "pa=", ba_pa, "top=", top);

	uintptr_t entry_pa = p->entry_va + pa_of_va_base;
	con_hex("JUMP", entry_pa);

#ifndef SMALL_SHIM
	/*
	 * A verdict in words: the console is read from a photograph, so the
	 * numbers are hard to make out but short words are not.
	 */
	{
		int fb_ok = FB_BASE >= phys_base && FB_BASE < phys_base + mem_size;
		int jmp_ok = entry_pa >= phys_base && entry_pa < phys_base + mem_size;
		const uint32_t *k = (const uint32_t *)entry_pa;
		int kern_ok = (k[0] | k[1] | k[2] | k[3]) != 0;

		/* Which window: the low bank (the one with the splash) or above 4G. */
		con_str("VERDICT", phys_base == 0x80000000UL ? "window-low-bank" :
			(phys_base == 0x800000000UL ? "window-above-4g" : "window-other"));
		con_str("VERDICT", fb_ok ? "fb-inside" : "FB-OUTSIDE");
		con_str("VERDICT", jmp_ok ? "jump-inside" : "JUMP-OUTSIDE");
		con_str("VERDICT", kern_ok ? "kernel-copied" : "KERN-EMPTY");
	}
#endif
	con_str("XNU", "jumping (fbcon clears screen)");

#if BOARD_BOOT_CORE
	/*
	 * Hand it to the core the board's kernel has to run on; this one goes
	 * off. A refused start (PSCI) is a stop, not a fallback: the device tree
	 * does not list this core, so booting the kernel here would leave it
	 * without its own CPU node. A core that started and never arrived is not
	 * entered twice either: two kernels on one phone is worse than a boot
	 * that stops here.
	 */
	{
		int handoff_rc = loader_boot_on_core(entry_pa, ba_pa);

		if (handoff_rc < 0) {
			return "the boot core started but never entered the kernel";
		}
		if (handoff_rc == 0) {
			return "PSCI refused to start the boot core";
		}
	}
#endif

	/* Everything was written with the MMU and caches off; drop any stale I-cache lines too. */
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
	shim_set_stage("xnu");
	((xnu_entry_t)entry_pa)(ba_pa);
	return "xnu returned";
}

/* ---- the recovery image: a Linux arm64 Image the payload carries ----
 *
 * mkpayload.py --recovery appends the kernel Image and the ramdisk cpio at
 * the end of this container and a 48-byte descriptor ("RECIMG01") right
 * behind the segment table. The payload in front is byte-for-byte what an
 * image without the rider builds, so an old shim boots this container
 * unchanged.
 */
struct rec_desc {
	char magic[8];		/* "RECIMG02" */
	uint32_t version;	/* 2 */
	uint32_t hdr_bytes;	/* sizeof(struct rec_desc) */
	uint64_t kernel_off;	/* LZ4 frame of the Image */
	uint64_t kernel_comp;	/* its size */
	uint64_t kernel_raw;	/* the Image size it unpacks to */
	uint64_t ramdisk_off;	/* vendor + recovery initrd, raw */
	uint64_t ramdisk_size;
};
_Static_assert(sizeof(struct rec_desc) == 56, "recovery descriptor layout");

static int
rec_ok(const struct rec_desc *r)
{
	static const char want[] = "RECIMG02";

	for (int i = 0; i < 8; i++)
		if (r->magic[i] != want[i])
			return 0;
	return r->version == 2 && r->hdr_bytes == sizeof(*r);
}

/* FDT cells are big endian. */
static void
put_be64(volatile uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (56 - 8 * i));
}

/*
 * Remove one whole " tok" from the command line, in place, and return the new
 * length. Used to make room for the androidboot.* keys below.
 */
static uint32_t
drop_token(uint8_t *s, uint32_t n, const char *tok)
{
	uint32_t l = 0;

	while (tok[l])
		l++;
	for (uint32_t i = 0; i + l <= n; i++) {
		if ((i == 0 || s[i - 1] == ' ') &&
		    (i + l == n || s[i + l] == ' ') &&
		    memcmp(s + i, tok, l) == 0) {
			uint32_t after = i + l;

			if (after < n && s[after] == ' ')
				after++;
			memmove(s + i, s + after, n - after);
			n -= after - i;
			s[n] = 0;
			return n;
		}
	}
	return n;
}

/*
 * ABL's own line, edited in place. skip_initramfs would make the kernel drop
 * the initrd this path publishes, and the androidboot.* keys are what init
 * turns into ro.boot.*: `hardware` selects /vendor/etc/init/hw/init.qcom.rc
 * (the modules, the charger and the USB gadget), `usbcontroller` names the
 * dwc3 node adbd needs, `slot_suffix` is what fs_mgr appends to every
 * partition it mounts, and `force_normal_boot=0` is recovery mode. The
 * bootconfig section that normally carries them cannot be relied on (the shim
 * image declares no ramdisk), so they are appended here and the tokens that
 * only matter to a normal boot make room. The slot is always _b: the shim only
 * ever boots from boot_b.
 */
static void
fix_bootargs(uint8_t *s, uint32_t len)
{
	/* No pointer tables: an array of pointers is an absolute relocation, and
	 * this image is linked at 0 and runs wherever ABL puts it. */
	static const char drop_all[] =
	    "skip_initramfs\0"
	    "disable_dma32=on\0"	/* the line carries it twice */
	    "mtdoops.fingerprint=24.0-20261018-NIGHTLY-mondrian\0"
	    "log_buf_len=256K\0"
	    "mtdoops.record_size=2097152\0";
	static const char add_all[] =
	    "androidboot.hardware=qcom\0"
	    "androidboot.usbcontroller=a600000.dwc3\0"
	    "androidboot.slot_suffix=_b\0"
	    "androidboot.force_normal_boot=0\0";
	uint32_t n = 0;

	while (n < len && s[n])
		n++;
	if (n + 1 > len)
		return;
	for (uint32_t i = 0; i < sizeof(drop_all) - 1; ) {
		uint32_t l = 0;

		while (drop_all[i + l])
			l++;
		n = drop_token(s, n, drop_all + i);
		i += l + 1;
	}
	for (uint32_t i = 0; i < sizeof(add_all) - 1; ) {
		uint32_t l = 0;

		while (add_all[i + l])
			l++;
		if (n + 2 + l <= len) {
			s[n++] = ' ';
			memcpy(s + n, add_all + i, l);
			n += l;
		}
		i += l + 1;
	}
	s[n] = 0;
}

/*
 * The state Linux asks for (Documentation/arch/arm64/booting.rst): DAIF
 * masked, x0 = the device tree, x1..x3 = 0, MMU and D-cache off.
 */
static void __attribute__((noreturn))
linux_jump(uintptr_t entry, uintptr_t dtb)
{
	__asm__ volatile(
		"msr daifset, #0xf\n"
		"mov x0, %0\n"
		"mov x1, xzr\n"
		"mov x2, xzr\n"
		"mov x3, xzr\n"
		"dsb sy\n"
		"ic iallu\n"
		"dsb sy\n"
		"isb\n"
		"br %1\n"
		: : "r"(dtb), "r"(entry) : "memory");
	__builtin_unreachable();
}

/*
 * True when [a, a + n) is inside one of the memory regions the device tree
 * describes. Used before trusting a pointer the firmware wrote.
 */
/* The bootconfig trailer's checksum: a 32-bit sum of the parameter bytes. */
static uint32_t
bc_checksum(const uint8_t *p, uint32_t n)
{
	uint32_t sum = 0;

	for (uint32_t i = 0; i < n; i++)
		sum += p[i];
	return sum;
}

static int
range_in_mem(uint64_t a, uint64_t n)
{
	if (n == 0 || a + n < a)
		return 0;
	for (int i = 0; i < n_mem_regs; i++) {
		uint64_t rb = mem_regs[i * 2], rs = mem_regs[i * 2 + 1];

		if (a >= rb && a + n <= rb + rs)
			return 1;
	}
	return 0;
}

/*
 * The recovery Image and its initrd live below the unpacked payload, each
 * one clear of the other, so the payload stays at the top of the window
 * exactly where loader_boot() puts it: a container that boots iOS boots
 * here too, whatever its size.
 *
 * The vendor ramdisk is not carried in the payload: ABL has already loaded
 * vendor_boot's ramdisk and written its range into /chosen, which is the
 * same copy it hands a real recovery kernel. Copying it in front of the
 * recovery cpio recreates the initrd ABL composes for a recovery boot (the
 * last cpio wins, so the recovery's own /init is the one that runs).
 *
 * ABL also appends the bootconfig ("#BOOTCONFIG\n" trailer) to the end of
 * its initrd, and Linux only looks for it there. Appending the recovery cpio
 * after it leaves the trailer in the middle and the kernel drops every
 * androidboot.* key (slot_suffix, hwid, force_normal_boot), which is what
 * leaves a recovery with no /vendor - no touch, no battery. So the trailer is
 * cut from ABL's initrd, force_normal_boot is forced to 0 and the block is
 * placed at the end again, over a recomputed checksum.
 */
/*
 * `use_abl` is set when the bootloader itself started this boot in recovery
 * mode (`fastboot reboot recovery`, the BCB, the power menu). Its initrd then
 * already is the composition its own kernel would get - vendor ramdisk, the
 * boot image's, the recovery's and the bootconfig trailer - so it is published
 * as it is. The composition below is for the menu path, where this image
 * declares no ramdisk and ABL therefore leaves only the vendor ramdisk in
 * /chosen.
 */
const char *
loader_boot_recovery(uintptr_t dtb, int use_abl)
{
	const uint64_t kres = 64ULL << 20;	/* room for the arm64 Image */
	uintptr_t args, ird_start, ird_end;
	uint32_t alen, ird_slen, ird_elen;
	uint64_t abl_lo = 0, abl_hi = 0, abl_sz = 0, image_size = 0;
	uint64_t sctlr, el;

	if (!win_size)
		return "no window";
	if (!blob_ok((const uint8_t *)&_end[0]))
		return "no payload blob";
	const uint8_t *b = (const uint8_t *)&_end[0];
	uint64_t raw = blob_u64(b + BLOB_RAW);
	uint64_t comp = blob_u64(b + BLOB_COMP);
	uint64_t win_end = win_base + win_size;
	uint64_t scratch = (win_end - raw) & ~0xFFFULL;

	if (raw > win_size || scratch < win_base)
		return "the payload does not fit the window";

	/*
	 * ABL's initrd, read before /chosen is rewritten. Only the range that
	 * the device tree calls memory is trusted: a stale or empty pair is
	 * no initrd, not a pointer to copy from.
	 */
	if (fdt_chosen_u64(dtb, "linux,initrd-start", &abl_lo) &&
	    fdt_chosen_u64(dtb, "linux,initrd-end", &abl_hi) &&
	    abl_hi > abl_lo && abl_hi - abl_lo <= (64ULL << 20) &&
	    range_in_mem(abl_lo, abl_hi - abl_lo))
		abl_sz = abl_hi - abl_lo;
	else
		abl_lo = abl_hi = 0;
	con_hex64("ABLINI", abl_lo);
	con_hex64("ABLSZ", abl_sz);

	con_hex64("BRAW", raw);
	con_hex64("BDST", scratch);
	long n = lz4_decompress_frame(b + BLOB_DATA, comp,
	    (uint8_t *)(uintptr_t)scratch, raw);
	if (n < 0 || (uint64_t)n != raw)
		return "cannot unpack the payload";

	const struct payload *p = (const struct payload *)scratch;
	if (!magic_ok(p->magic) || p->version != 1 ||
	    p->nsegs == 0 || p->nsegs > 64)
		return "unpacked container is not a payload";
	const struct rec_desc *r = (const struct rec_desc *)(p->segs + p->nsegs);
	if (!rec_ok(r))
		return "no recovery section in the payload";
	if (r->kernel_off + r->kernel_comp > raw ||
	    r->ramdisk_off + r->ramdisk_size > raw)
		return "the recovery section is cut short";
	if (r->kernel_raw == 0 || r->kernel_raw > kres)
		return "the recovery Image does not fit the reserve";

	/* The Image goes below the payload, so unpacking cannot eat its input. */
	uintptr_t kdst = (uintptr_t)((scratch - kres) & ~0x1FFFFFULL);
	if (kdst < win_base)
		return "the window is too small for the recovery";
	long kn = lz4_decompress_frame(
	    (const uint8_t *)(scratch + r->kernel_off), (size_t)r->kernel_comp,
	    (uint8_t *)kdst, (size_t)r->kernel_raw);
	if (kn < 0 || (uint64_t)kn != r->kernel_raw)
		return "cannot unpack the recovery kernel";

	const volatile uint8_t *k = (const volatile uint8_t *)kdst;
	for (int i = 0; i < 8; i++)
		image_size |= (uint64_t)k[0x10 + i] << (8 * i);
	if (k[0x38] != 'A' || k[0x39] != 'R' || k[0x3a] != 'M' ||
	    k[0x3b] != 0x64)
		return "the recovery blob has no arm64 Image magic";
	if (!image_size || image_size > r->kernel_raw ||
	    kdst + image_size > scratch)
		return "the Image header does not fit its reserve";
	con_hex64("RECKRN", kdst);
	con_hex64("REKSZ", image_size);

	/*
	 * ABL's bootconfig trailer: [#BOOTCONFIG\n][checksum][size][params],
	 * read backwards from the end of its initrd. It is not part of the
	 * ramdisk and it has to end up last.
	 */
	uint64_t bc_off = 0, bc_len = 0, vendor_sz = abl_sz;

	if (abl_sz >= 32) {
		const uint8_t *e = (const uint8_t *)(uintptr_t)abl_hi;

		if (memcmp(e - 12, "#BOOTCONFIG\n", 12) == 0) {
			uint32_t sz = (uint32_t)e[-20] | ((uint32_t)e[-19] << 8) |
			    ((uint32_t)e[-18] << 16) | ((uint32_t)e[-17] << 24);

			if (sz && (uint64_t)sz + 20 <= abl_sz) {
				bc_off = abl_hi - (sz + 20);
				bc_len = (uint64_t)sz + 20;
				vendor_sz = bc_off - abl_lo;
			}
		}
	}
	con_hex64("BCSZ", bc_len);

	/*
	 * A boot the bootloader started in recovery mode arrives with the whole
	 * initrd already composed. Appending a second copy of the recovery
	 * there doubled it and the boot never reached userland (measured
	 * 2026-12-03), so that case publishes what the bootloader built.
	 */
	int abl_whole = use_abl && abl_sz >= (40ULL << 20);

	/* The initrd: ABL's vendor ramdisk, the recovery cpio, the bootconfig. */
	uint64_t total = abl_whole ? abl_sz : vendor_sz + r->ramdisk_size + bc_len;
	if (total == 0 || total > (128ULL << 20))
		return "the initrd is not a sane size";
	uint64_t idst =
	    (kdst - ((total + 0x1FFFFFULL) & ~0x1FFFFFULL)) & ~0x1FFFFFULL;
	if (idst < win_base)
		return "the initrd does not fit the window";
	if (abl_whole)
		memmove((void *)(uintptr_t)idst, (const void *)(uintptr_t)abl_lo,
		    (size_t)abl_sz);
	else if (vendor_sz)
		memmove((void *)(uintptr_t)idst, (const void *)(uintptr_t)abl_lo,
		    (size_t)vendor_sz);
	if (!abl_whole)
		memmove((void *)(uintptr_t)(idst + vendor_sz),
		    (const void *)(scratch + r->ramdisk_off),
		    (size_t)r->ramdisk_size);
	if (bc_len && !abl_whole) {
		uint8_t *bc = (uint8_t *)(uintptr_t)(idst + vendor_sz +
		    r->ramdisk_size);
		static const char key[] = "androidboot.force_normal_boot=";
		uint32_t params = (uint32_t)bc_len - 20;

		memmove(bc, (const void *)(uintptr_t)bc_off, (size_t)bc_len);
		for (uint32_t i = 0; i + sizeof(key) < params; i++) {
			if (memcmp(bc + i, key, sizeof(key) - 1))
				continue;
			bc[i + sizeof(key) - 1] = '0';
			con_str("BOOTCFG", "force_normal_boot=0");
			break;
		}
		uint32_t sum = bc_checksum(bc, params);
		bc[params] = (uint8_t)sum;
		bc[params + 1] = (uint8_t)(sum >> 8);
		bc[params + 2] = (uint8_t)(sum >> 16);
		bc[params + 3] = (uint8_t)(sum >> 24);
	}
	con_hex64("RECINI", idst);
	con_hex64("INITRD", total);
	con_str("RECABL", abl_whole ? "the bootloader's, used as it is" :
	    "composed here");

	if (!fdt_node_prop(dtb, "/chosen", "linux,initrd-start",
	    &ird_start, &ird_slen) || ird_slen < 8 ||
	    !fdt_node_prop(dtb, "/chosen", "linux,initrd-end",
	    &ird_end, &ird_elen) || ird_elen < 8 ||
	    !fdt_node_prop(dtb, "/chosen", "bootargs", &args, &alen))
		return "the FDT has no /chosen initrd or bootargs";

	put_be64((volatile uint8_t *)ird_start, idst);
	put_be64((volatile uint8_t *)ird_end, idst + total);
	fix_bootargs((uint8_t *)args, alen);
	con_str("CMDLINE", (const char *)args);

	__asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
	__asm__ volatile("mrs %0, currentel" : "=r"(el));
	con_hex2("LINUX", "sctlr=", (uint32_t)sctlr, "el=", (uint32_t)(el >> 2));
	if (sctlr & 5)
		return "the MMU or the D-cache is on";

	con_str("LINUX", "jumping to the recovery");
	linux_jump(kdst, dtb);
	return "the recovery kernel returned";
}
