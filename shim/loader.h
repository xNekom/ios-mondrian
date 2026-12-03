#pragma once
#include <stdint.h>

/* Boot the payload found in the ABL ramdisk; returns only on error.
 *
 * The payload is copied to the window the loader was given (the RAM the
 * bootloader reported), not to the address in the payload header: the header
 * only knows what the image was built for. */
const char *loader_boot(uintptr_t dtb);

/*
 * Boot the recovery Image the payload may carry (Vol+ held at power-on).
 * Returns only on refusal, with the reason: a successful call jumps to
 * Linux and never comes back.
 */
const char *loader_boot_recovery(uintptr_t dtb, int use_abl);


/* The window of RAM the kernel gets: base and size, 0 if not set. */
void loader_set_window(uint64_t base, uint64_t size);

/* The memory regions of the phone (base/size pairs), to look for the
 * payload when the bootloader does not say where it put it. */
void loader_set_regions(const uint64_t *regs, int n);

/* Name the step the shim is in, for the panic screen. */
void shim_set_stage(const char *s);

/* Print the memory regions the shim knows about. */
void loader_report_regions(void);
