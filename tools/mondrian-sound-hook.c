/*
 * System-sound interposer: loaded by the UI hook in SpringBoard only.
 *
 * AudioServicesPlaySystemSound renders nothing on this port (measured
 * 2026-12-12, docs/MONDIAN_AUDIO.md), so the call becomes a request for the
 * hold aggregate to play a sound through the CPU audio path: write the WAV path
 * into /private/var/vm/mondrian-sound-req, which `mondrian-audio-aggregate
 * hold` polls. A dyld __interpose tuple is used instead of patching the
 * function's entry: the shared-cache page refuses to become writable
 * (mach_vm_protect answers 2, KERN_PROTECTION_FAILURE).
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern void AudioServicesPlaySystemSound(uint32_t id);

static void
mondrian_sound_request(uint32_t id)
{
	static uint64_t last_ns;
	struct timespec ts;
	uint64_t now;
	int fd;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
	if (now - last_ns < 150000000ull) {
		return;
	}
	last_ns = now;
	fd = open("/private/var/vm/mondrian-sound-req",
	    O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		static const char req[] = "/private/var/vm/mondrian-click.wav\n";

		(void)write(fd, req, sizeof(req) - 1);
		close(fd);
		/*
		 * The process's stdout is not the ring, so the line goes to
		 * /dev/console explicitly: that is how the caller sees the
		 * interposer fire.
		 */
		{
			int c = open("/dev/console", O_WRONLY);

			if (c >= 0) {
				dprintf(c, "MONDRIAN SND: id %u -> click\n",
				    (unsigned)id);
				close(c);
			}
		}
	}
}

struct mondrian_interpose {
	const void *replacement;
	const void *replacee;
};

__attribute__((used, section("__DATA,__interpose")))
static const struct mondrian_interpose mondrian_sound_interpose = {
	{ (const void *)mondrian_sound_request,
	  (const void *)AudioServicesPlaySystemSound },
};
