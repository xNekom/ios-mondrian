/*
 * System-sound interposer: loaded by the UI hook in SpringBoard only.
 *
 * AudioServicesPlaySystemSound renders nothing on this port (measured
 * 2026-12-12, docs/MONDIAN_AUDIO.md), so the call becomes a request for the
 * hold aggregate to play a sound through the audio path: write the WAV path
 * into /private/var/tmp/mondrian-sound-req, which `mondrian-audio-aggregate
 * hold` polls (writable by uid 501; /private/var/vm is root-only). A dyld
 * __interpose tuple is used instead of patching the function's entry: the
 * shared-cache page refuses to become writable (mach_vm_protect answers 2,
 * KERN_PROTECTION_FAILURE).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern void AudioServicesPlaySystemSound(uint32_t id);
extern void AudioServicesPlaySystemSoundWithCompletion(uint32_t id,
    void (^completion)(void));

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
	fd = open("/private/var/tmp/mondrian-sound-req",
	    O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		static const char req[] = "/private/var/vm/mondrian-click.wav\n";

		(void)write(fd, req, sizeof(req) - 1);
		close(fd);
	}
	/*
	 * The process's stdout is not the ring, so the line goes to /dev/console
	 * explicitly: that is how the caller sees the interposer fire or why
	 * the request could not be written.
	 */
	{
		int c = open("/dev/console", O_WRONLY);

		if (c >= 0) {
			dprintf(c, "MONDRIAN SND: id %u -> click%s (%s)\n",
			    (unsigned)id, fd >= 0 ? "" : " FAILED",
			    fd >= 0 ? "ok" : strerror(errno));
			close(c);
		}
	}
}

struct mondrian_interpose {
	const void *replacement;
	const void *replacee;
};

__attribute__((used, section("__DATA,__interpose")))
static const struct mondrian_interpose mondrian_sound_interpose = {
	(const void *)mondrian_sound_request,
	(const void *)AudioServicesPlaySystemSound,
};

/*
 * UIKit's keyboard click does not reach the plain symbol on this root (no id
 * line from any hooked process), and the completion variant is the one the
 * system sound server exposes for client-supplied work: interpose both, so the
 * request is written whichever door the click comes through.
 */
static void
mondrian_sound_request_complete(uint32_t id, void (^completion)(void))
{
	mondrian_sound_request(id);
	if (completion != NULL) {
		completion();
	}
}

__attribute__((used, section("__DATA,__interpose")))
static const struct mondrian_interpose mondrian_sound_complete_interpose = {
	(const void *)mondrian_sound_request_complete,
	(const void *)AudioServicesPlaySystemSoundWithCompletion,
};
