/*
 * Minimal form of the VirtualAudio restore dylib: one rename, no libc beyond
 * the call itself, so the file is small enough for the control channel's bulk
 * writer, which stalls past ~28 KB on this boot (measured 2026-12-03).
 * The result is read from the filesystem, not logged.
 */
#include <stdio.h>
__attribute__((constructor))
static void
mondrian_vad_restore(void)
{
	rename("/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin",
	    "/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin");
}
