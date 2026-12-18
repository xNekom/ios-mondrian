/*
 * Minimal form of the VirtualAudio restore dylib: one rename, no libc beyond
 * rename/access, so the file stays small enough for the control channel's bulk
 * writer, which stalls past ~28 KB on this boot (measured 2026-12-03).
 * Without a marker it restores VirtualAudio into the HAL folder. With
 * /private/var/vm/mondrian-vad-park present it moves the plug-in back to
 * HAL.disabled so a boot with VAD live can be recovered over the ring.
 * The result is read from the filesystem, not logged.
 */
#include <stdio.h>
#include <unistd.h>
__attribute__((constructor))
static void
mondrian_vad_restore(void)
{
	if (access("/private/var/vm/mondrian-vad-park", F_OK) == 0) {
		rename("/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin",
		    "/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin");
		return;
	}
	rename("/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin",
	    "/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin");
}
