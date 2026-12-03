/*
 * Milestone 5 probe: can we talk to the internal UFS that ABL booted from?
 *
 * Runs with the MMU off (all memory Device, so DMA is coherent with no cache
 * maintenance). Dumps the UFSHCI registers ABL left behind and, if the host
 * is enabled and the link is up, points the transfer request list at our own
 * buffers and issues READ-ONLY SCSI commands on LUN 0. Nothing is ever
 * written to the device: there is no SCSI WRITE in this file.
 *
 * Register layout and descriptor formats: JEDEC UFSHCI (JESD223).
 */
#include <stdint.h>
#include "board.h"
#include "console.h"
#include "ufs.h"

#define REG_CAP		0x00
#define REG_VER		0x08
#define REG_IS		0x20
#define REG_HCS		0x30
#define REG_HCE		0x34
#define REG_UTRLBA	0x50
#define REG_UTRLBAU	0x54
#define REG_UTRLDBR	0x58
#define REG_UTRLCLR	0x5c
#define REG_UTRLRSR	0x60

#define HCS_DP		(1u << 0)
#define HCS_UTRLRDY	(1u << 1)
#define HCS_UCRDY	(1u << 3)

#define BLOCK		4096u
/* The PRDT byte count field is 16 bits in UFS 3.x: 64 KiB per descriptor. */
#define PRDT_CHUNK	(64u << 10)

/* The UFS host address comes from the device tree when it is there: a
 * guessed address could be a peripheral register. */
static uintptr_t ufs_base = UFS_BASE;

void ufs_set_base(uintptr_t base)
{
	ufs_base = base;
}

/*
 * The address a device has to use to reach our memory. The image is linked
 * at 0 and ABL loads it at 0xA8000000, so the link address is not the
 * physical one.
 */
static inline uintptr_t phys_of(const void *p)
{
	return (uintptr_t)p + shim_base;
}

static inline uint32_t ufs_rd(uint32_t off) { return *(volatile uint32_t *)(ufs_base + off); }
static inline void ufs_wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(ufs_base + off) = v; }

/*
 * UTP transfer request descriptor, UFS 3.x: 16 dwords (64 bytes). UFS 2.x
 * used 8 dwords; 3.x adds the task tag, which the host and the device both
 * require, plus the racing buffer fields.
 */
struct utrd {
	uint32_t dw0;		/* [31:28] CT, [26:25] DD, [24] I */
	uint32_t dw1;
	uint32_t dw2;		/* [7:0] OCS */
	uint32_t dw3;
	uint32_t ucdba;		/* command descriptor base, 128-byte aligned */
	uint32_t ucdbau;
	uint32_t resp;		/* [31:16] response UPIU offset, [15:0] length (DWORDs) */
	uint32_t prdt;		/* [31:16] PRDT offset, [15:0] entries (DWORDs/entries) */
	uint32_t task_tag;	/* the task tag, UFS 3.x */
	uint32_t rblen;		/* the racing buffer's length */
	uint32_t rbaddr_lo, rbaddr_hi;
	uint32_t dw12, dw13, dw14, dw15;
};

/* UTP command descriptor: command UPIU, response UPIU, PRDT. */
struct ucd {
	uint8_t cmd[512];
	uint8_t resp[512];
	struct {
		uint32_t addr_lo, addr_hi, rsvd, dbc;	/* dbc = byte count - 1 */
	} prdt[1];
};

static struct utrd utrl[32] __attribute__((aligned(1024)));
static struct ucd ucd __attribute__((aligned(128)));
static uint8_t data[2 * BLOCK] __attribute__((aligned(4096)));

static uint64_t ticks(void)
{
	uint64_t t;
	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(t));
	return t;
}

static void zero(void *p, unsigned n)
{
	volatile uint8_t *b = p;
	for (unsigned i = 0; i < n; i++)
		b[i] = 0;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/*
 * Issue one SCSI command (read direction or no data) in slot 0.
 * Returns 0 on success, otherwise a code describing the failure stage.
 */
static uint32_t scsi(uint8_t lun, const uint8_t *cdb, unsigned cdb_len, void *buf, uint32_t len,
    uint32_t *ocs_out, uint32_t *status_out)
{
	static uint8_t tag;
	zero(&utrl[0], sizeof(utrl[0]));
	zero(&ucd, sizeof(ucd));

	/* Command UPIU: header (12 bytes), expected length, CDB. */
	ucd.cmd[0] = 0x01;			/* transaction type: COMMAND */
	ucd.cmd[1] = len ? 0x40 : 0x00;		/* flags: R (data in) */
	ucd.cmd[2] = lun;
	ucd.cmd[3] = ++tag;
	ucd.cmd[12] = len >> 24;
	ucd.cmd[13] = len >> 16;
	ucd.cmd[14] = len >> 8;
	ucd.cmd[15] = len;
	for (unsigned i = 0; i < cdb_len; i++)
		ucd.cmd[16 + i] = cdb[i];

	uintptr_t ucd_pa = phys_of(&ucd);
	utrl[0].dw0 = (1u << 28) | ((len ? 2u : 0u) << 25) | (1u << 24);	/* UFS storage, dev->host */
	utrl[0].dw2 = 0x0f;			/* OCS: invalid until the host updates it */
	utrl[0].ucdba = (uint32_t)ucd_pa;
	utrl[0].ucdbau = (uint32_t)(ucd_pa >> 32);
	utrl[0].resp = (512u / 4) << 16 | (512u / 4);
	utrl[0].task_tag = ucd.cmd[3];
	if (len) {
		uintptr_t buf_pa = phys_of(buf);
		ucd.prdt[0].addr_lo = (uint32_t)buf_pa;
		ucd.prdt[0].addr_hi = (uint32_t)(buf_pa >> 32);
		ucd.prdt[0].dbc = len - 1;		/* the count is 16 bits in 3.x */
		utrl[0].prdt = (1024u / 4) << 16 | 1;
	}
	__asm__ volatile("dsb sy" ::: "memory");

	ufs_wr(REG_UTRLDBR, 1);
	uint64_t start = ticks();
	while (ufs_rd(REG_UTRLDBR) & 1) {
		if (ticks() - start > 19200000) {	/* 1 s */
			ufs_wr(REG_UTRLCLR, ~1u);	/* clear slot 0 (write 0 to the bit) */
			return 1;			/* timeout */
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
	*ocs_out = utrl[0].dw2 & 0xff;
	*status_out = ucd.resp[7];		/* SCSI status in the response UPIU */
	if (*ocs_out)
		return 2;
	if (ucd.resp[0] != 0x21)		/* RESPONSE UPIU */
		return 3;
	return *status_out ? 4 : 0;
}

static uint32_t read_blocks(uint32_t lba, uint32_t count, void *buf)
{
	uint8_t cdb[10] = { 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, count >> 8, count, 0 };
	uint32_t ocs, st;
	return scsi(0, cdb, sizeof(cdb), buf, count * BLOCK, &ocs, &st);
}

static uint64_t le64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

/* Name the filesystem whose superblock starts at block lba (f2fs/ext4). */
static const char *fs_type(uint32_t lba)
{
	if (read_blocks(lba, 1, data))
		return "read error";
	const uint8_t *sb = data + 1024;
	if (sb[0] == 0x10 && sb[1] == 0x20 && sb[2] == 0xf5 && sb[3] == 0xf2)
		return "f2fs";
	if (sb[56] == 0x53 && sb[57] == 0xef)
		return "ext4";
	return "other";
}

/* One line per GPT entry of at least 64 MiB: name, first LBA, size in MiB (4K blocks). */
static uint64_t ud_first, ud_last;

static void list_partitions(uint32_t entry_lba, uint32_t nent)
{
	static uint8_t ents[128 * 128] __attribute__((aligned(4096)));
	uint32_t blocks = (nent * 128 + BLOCK - 1) / BLOCK;
	if (read_blocks(entry_lba, blocks, ents)) {
		con_str("UFS PART", "read error");
		return;
	}
	for (uint32_t i = 0; i < nent; i++) {
		const uint8_t *e = ents + i * 128;
		uint64_t first = le64(e + 32), last = le64(e + 40);
		if (!first)
			continue;
		char name[17];
		for (int c = 0; c < 16; c++) {
			uint8_t ch = e[56 + 2 * c];
			name[c] = (ch >= 32 && ch < 127) ? ch : (ch ? '?' : 0);
		}
		name[16] = 0;
		if (!__builtin_strcmp(name, "userdata")) {
			ud_first = first;
			ud_last = last;
		}
		if (((last - first + 1) >> 8) < 64)	/* keep the screen to the big ones */
			continue;
		con_hex2(name, "lba=", (uint32_t)first, "MiB=", (uint32_t)((last - first + 1) >> 8));
		if (!__builtin_strcmp(name, "userdata") || !__builtin_strcmp(name, "cust") ||
		    !__builtin_strcmp(name, "cache"))
			con_str(" fs", fs_type((uint32_t)first));
	}
}

/*
 * The persistent console log (xnu 0096): block 0 of the area is a header
 * ("MONDLOG", version, ring size, total bytes written, flush sequence) and a
 * 4 MiB ring follows. The kernel rewrites its dirty blocks a few seconds
 * behind, and the area sits at the end of userdata, past the HFS image, so
 * nothing else touches it.
 *
 * The panel shows one screenful and the boot log is chatty enough to push the
 * lines that matter off it, so this is how a boot is read back: boot this
 * image with `fastboot boot`, photograph the screen, power+vol-down.
 */
#define LOG_RING	(4u << 20)
#define LOG_WINDOW	(256u << 10)	/* how much of the tail is looked at */
#define LOG_LINES	92
#define LOG_COLS	86

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/*
 * The chainloader reads vendor_boot from the disk while the MMU is still off,
 * one 4 KiB block at a time (the probe's own transfer buffer is that size).
 */
int
ufs_read(uint32_t lba, uint32_t bytes, void *dst)
{
	uint8_t *p = dst;

	if (ufs_base == 0)
		return 0;
	while (bytes) {
		if (!read_blocks(lba, 1, p))
			return 0;
		lba++;
		p += BLOCK;
		bytes -= bytes > BLOCK ? BLOCK : bytes;
	}
	return 1;
}

int
ufs_vendor_ramdisk(uintptr_t dst, uint32_t max, uint64_t *got)
{
	uint32_t vlba = 0, vblocks = 0;
	uint8_t hdr[4096];
	uint32_t ver, page, vrs;

	*got = 0;
	if (ufs_base == 0)
		return 0;
	if (!ufs_part("vendor_boot_b", &vlba, &vblocks) &&
	    !ufs_part("vendor_boot_a", &vlba, &vblocks))
		return 0;
	if (vlba < 1 || vblocks < 128)
		return 0;
	if (!ufs_read(vlba, sizeof hdr, hdr))
		return 0;
	if (hdr[0] != 'V' || hdr[1] != 'N' || hdr[2] != 'D' || hdr[3] != 'R' ||
	    hdr[4] != 'B' || hdr[5] != 'O' || hdr[6] != 'O' || hdr[7] != 'T')
		return 0;
	ver = le32(hdr + 8);
	page = le32(hdr + 12);
	vrs = le32(hdr + 24);
	if (ver < 3 || page != 4096 || vrs == 0 || vrs > max)
		return 0;
	if (!ufs_read(vlba + 1, vrs, (void *)dst))
		return 0;
	*got = vrs;
	return 1;
}

/* A GPT entry's name is 36 UTF-16LE units at +56; every name here is ASCII. */
static int
part_name_is(const uint8_t *e, const char *name)
{
	const uint8_t *n = e + 56;
	unsigned i;

	for (i = 0; name[i]; i++) {
		if (i >= 36 || n[2 * i] != (uint8_t)name[i] || n[2 * i + 1] != 0)
			return 0;
	}
	return i < 36 && (n[2 * i] != 0 || n[2 * i + 1] != 0);
}

int
ufs_part(const char *name, uint32_t *lba, uint32_t *blocks)
{
	static uint8_t entries[128 * 128];
	uint32_t nent, esz, elba, i;

	if (!read_blocks(0, 2, data))
		return 0;
	const uint8_t *gpt = data + BLOCK;

	if (gpt[0] != 'E' || gpt[1] != 'F' || gpt[2] != 'I')
		return 0;
	elba = le32(gpt + 72);
	nent = le32(gpt + 80);
	esz = le32(gpt + 84);
	if (esz < 128 || esz > 256 || nent == 0 || nent > 128)
		return 0;
	if (!ufs_read(elba, nent * esz, entries))
		return 0;
	for (i = 0; i < nent; i++) {
		const uint8_t *e = entries + i * esz;

		if (!part_name_is(e, name))
			continue;
		*lba = (uint32_t)le64(e + 32);
		*blocks = (uint32_t)le64(e + 40);
		return 1;
	}
	return 0;
}


/* bsd/kern/mondrian_amfi.c and bsd/net print these on every denied call. */
static int
log_prefix(const char *l, const char *p)
{
	while (*p && *l == *p) {
		l++;
		p++;
	}
	return *p == 0;
}

static int
log_skip(const char *l)
{
	/* No table of literals: the shim is loaded with no relocation pass. */
	return log_prefix(l, "MONDRIAN Sandbox:") || log_prefix(l, "MONDRIAN NET:") ||
	       log_prefix(l, "MONDRIAN AKS:") || log_prefix(l, "MONDRAN");
}

void log_dump(void)
{
	static char text[LOG_WINDOW + 1];
	static char *lines[LOG_LINES];
	uint64_t base, total, pos;
	uint32_t ring, have, got = 0, nlines = 0, first = 0, i;

	if (!ud_last) {
		con_str("LOG", "no userdata partition in the GPT");
		return;
	}
	base = ud_last + 1 - (LOG_RING / BLOCK + 1);
	if (read_blocks((uint32_t)base, 1, data)) {
		con_str("LOG", "header read failed");
		return;
	}
	if (__builtin_memcmp(data, "MONDLOG", 7)) {
		con_str("LOG", "no MONDLOG header: the ring never flushed");
		return;
	}
	ring = le32(data + 12);
	if (ring == 0 || ring > LOG_RING) {
		con_str("LOG", "header: bad ring size");
		return;
	}
	total = le64(data + 16);
	con_hex2("MONDLOG", "total=", (uint32_t)(total >> 10), "seq=", (uint32_t)le64(data + 24));

	have = total < ring ? (uint32_t)total : ring;
	if (have > LOG_WINDOW)
		have = LOG_WINDOW;
	if (have == 0) {
		con_str("LOG", "empty ring");
		return;
	}
	/* The newest byte is the one before the next write position. */
	pos = (total % ring + ring - have) % ring;
	while (got < have) {
		uint32_t off = (uint32_t)(pos % BLOCK), take = BLOCK - off;
		if (take > have - got)
			take = have - got;
		if (read_blocks((uint32_t)(base + 1 + pos / BLOCK), 1, data))
			break;
		__builtin_memcpy(text + got, data + off, take);
		got += take;
		pos = (pos + take) % ring;
	}
	if (!got) {
		con_str("LOG", "ring read failed");
		return;
	}
	text[got] = 0;

	/*
	 * Keep the last LOG_LINES lines that are not the sandbox and network
	 * spam: it repeats on every denied call and would push everything else
	 * out of the window.
	 */
	char *line = text;
	for (char *c = text; ; c++) {
		if (*c != '\n' && *c != 0)
			continue;
		char stop = *c;
		*c = 0;
		if (c > line && !log_skip(line)) {
			lines[first] = line;
			first = (first + 1) % LOG_LINES;
			if (nlines < LOG_LINES)
				nlines++;
		}
		if (!stop)
			break;
		line = c + 1;
	}
	uint32_t from = nlines < LOG_LINES ? 0 : first;
	for (i = 0; i < nlines; i++) {
		char *l = lines[(from + i) % LOG_LINES];
		uint32_t len = 0;
		while (l[len] != 0)
			len++;
		if (len > LOG_COLS)
			l[LOG_COLS] = 0;
		con_line(l);
	}
	con_str("LOG", "power+vol-down for fastboot");
}

void test_ufs(void)
{
	con_str("UFS", "milestone 5 probe (read-only)");
	uint32_t cap = ufs_rd(REG_CAP), hcs = ufs_rd(REG_HCS), hce = ufs_rd(REG_HCE);
	con_hex2("UFS", "ver=", ufs_rd(REG_VER), "cap=", cap);
	con_hex2("UFS", "hce=", hce, "hcs=", hcs);
	con_hex2("UFS", "is=", ufs_rd(REG_IS), "rsr=", ufs_rd(REG_UTRLRSR));
	con_hex2("UFS", "utrlba=", ufs_rd(REG_UTRLBA), "hi=", ufs_rd(REG_UTRLBAU));
	con_hex2("UFS", "dbr=", ufs_rd(REG_UTRLDBR), "nutrs=", (cap & 0x1f) + 1);

	if (!(hce & 1) || !(hcs & HCS_DP) || !(hcs & HCS_UTRLRDY)) {
		con_str("UFS", "host not enabled/ready: stop");
		return;
	}
	if (ufs_rd(REG_UTRLDBR)) {
		con_str("UFS", "requests outstanding: stop");
		return;
	}

	/* Take over the transfer request list: stop, point at ours, run. */
	ufs_wr(REG_UTRLRSR, 0);
	uintptr_t list = phys_of(utrl);
	ufs_wr(REG_UTRLBA, (uint32_t)list);
	ufs_wr(REG_UTRLBAU, (uint32_t)(list >> 32));
	ufs_wr(REG_UTRLRSR, 1);
	con_hex2("UFS", "ours=", (uint32_t)list, "rsr=", ufs_rd(REG_UTRLRSR));
	/*
	 * Never ring a doorbell unless the host really uses our list: otherwise
	 * it would execute whatever ABL left in its own slot 0 (maybe a write).
	 */
	if (ufs_rd(REG_UTRLBA) != (uint32_t)list || ufs_rd(REG_UTRLBAU) != (uint32_t)(list >> 32) ||
	    !(ufs_rd(REG_UTRLRSR) & 1)) {
		con_str("UFS", "list base not taken: stop");
		return;
	}

	uint32_t ocs = 0, st = 0, rc;
	static const uint8_t tur[6] = { 0x00 };
	/* A first command may report a unit attention; retry a few times. */
	for (int i = 0; i < 3; i++) {
		rc = scsi(0, tur, sizeof(tur), 0, 0, &ocs, &st);
		con_hex2("UFS TUR", "rc=", rc, "ocs/st=", ocs << 8 | st);
		if (!rc)
			break;
	}

	static const uint8_t cap10[10] = { 0x25 };	/* READ CAPACITY(10) */
	rc = scsi(0, cap10, sizeof(cap10), data, 8, &ocs, &st);
	con_hex2("UFS CAP", "rc=", rc, "ocs/st=", ocs << 8 | st);
	if (!rc)
		con_hex2("UFS LUN0", "lastlba=", be32(data), "blk=", be32(data + 4));

	/* READ(10) LBA 0, 2 blocks: protective MBR and the GPT header. */
	static const uint8_t rd10[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 2, 0 };
	rc = scsi(0, rd10, sizeof(rd10), data, 2 * BLOCK, &ocs, &st);
	con_hex2("UFS READ", "rc=", rc, "ocs/st=", ocs << 8 | st);
	if (rc)
		return;
	con_hex2("UFS MBR", "sig=", data[510] | data[511] << 8, "type=", data[450]);
	const uint8_t *gpt = data + BLOCK;
	char sig[9];
	for (int i = 0; i < 8; i++)
		sig[i] = (gpt[i] >= 32 && gpt[i] < 127) ? gpt[i] : '.';
	sig[8] = 0;
	con_str("UFS GPT", sig);
	uint32_t nent = gpt[80] | gpt[81] << 8 | gpt[82] << 16, esz = gpt[84] | gpt[85] << 8;
	uint32_t elba = gpt[72] | gpt[73] << 8;
	con_hex2("UFS GPT", "entries=", nent, "lba=", elba);
	if (esz != 128 || nent > 128)
		return;
	list_partitions(elba, nent);
}
