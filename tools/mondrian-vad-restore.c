/*
 * /private/var/vm/mondrian-vad.dylib: put Apple's VirtualAudio.plugin back
 * where the HAL scans for plug-ins, once, with the privileges of the process
 * the kernel injects it into.
 *
 * The root tweaks parked it in HAL.disabled because with no output device it
 * killed mediaserverd; that measurement predates /dev/mondrian-audio, which
 * only exists when the ADSP is started (xnu 0509). The HAL loads the routing
 * layer from /Library/Audio/Plug-Ins/HAL, so the bundle has to be there before
 * mediaserverd starts. A userland process the hook spawns answers EACCES, so
 * the rename runs in a root daemon: xnu 0532 injects this dylib into the
 * process named by `mondrianvad=1`.
 *
 * It does one rename and nothing else. The result goes to syslog, which the
 * port's OSLog bridge puts in the console ring.
 */
#include <errno.h>
#include <stdio.h>
#include <syslog.h>
#include <unistd.h>

#define VAD_FROM "/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin"
#define VAD_TO   "/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin"

__attribute__((constructor))
static void
mondrian_vad_restore(void)
{
	int r;

	errno = 0;
	r = rename(VAD_FROM, VAD_TO);
	syslog(LOG_NOTICE, "MONDRIAN VAD: pid %d uid %d rename -> %d errno %d",
	    (int)getpid(), (int)getuid(), r, errno);
}
