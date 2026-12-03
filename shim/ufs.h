#pragma once
void test_ufs(void);

/*
 * Print the tail of the persistent kernel console log (xnu 0096), which lives
 * in the last 4 MiB of userdata. test_ufs() has to have run first: it is what
 * finds the partition in the GPT.
 */
void log_dump(void);

/*
 * Read BYTES from LBA into DST (4 KiB blocks, one SCSI READ per block).
 * The chainloader uses it to take the vendor ramdisk out of vendor_boot.
 */
int ufs_read(uint32_t lba, uint32_t bytes, void *dst);

/*
 * Copy vendor_boot's ramdisk into DST (the UFS host answers before the
 * payload is unpacked; it is done early for that reason). Returns 1 and
 * the size in *GOT when the partition and the image are there.
 */
int ufs_vendor_ramdisk(uintptr_t dst, uint32_t max, uint64_t *got);

/* First LBA and block count of a GPT partition, by name. 0 if absent. */
int ufs_part(const char *name, uint32_t *lba, uint32_t *blocks);

/* Point the UFS probe at the host the device tree names. */
void ufs_set_base(uintptr_t base);
