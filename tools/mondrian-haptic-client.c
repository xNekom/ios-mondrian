/*
 * Userland haptic client for /dev/mondrian-haptic.
 *
 * The iOS path cannot reach the actuator on this port: ButtonResolver builds
 * its feedback from audio assets played by AppleSPUHapticsAudioDriver, and
 * CoreHaptics drives the Actuator through CoreAudio. Both need a device in
 * kAudioHardwarePropertyDevices, which is empty here (docs/MONDIAN_AUDIO.md).
 * This client bypasses CoreAudio and writes the feedback pattern straight to
 * the kernel cdev, whose close path coalesces the burst into one PM8350B buzz
 * (patch 0511).
 *
 * Usage: mondrian-haptic-client <pattern>
 *   tap | impact-light | impact-medium | impact-strong | selection |
 *   success | warning | error | click
 *
 * Spawned from the host with:
 *   usb-ring.py wfile /private/var/vm/mondrian-haptic-client <binary>
 *   printf '/private/var/vm/mondrian-haptic-client impact-medium run$N\n' \
 *       > /private/var/vm/mondrian-run
 * The UI hook mounts /private/var/vm/mondrian-run in SpringBoard and logs the
 * client's printf lines on the console ring.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define HAPTIC_NODE "/dev/mondrian-haptic"
#define RATE 48000u

struct pattern {
	const char *name;
	unsigned frames;
	int peak;
};

static const struct pattern patterns[] = {
	{ "tap",            480,  0x7000 },  /* 10 ms */
	{ "click",          576,  0x5a00 },  /* 12 ms */
	{ "impact-light",   720,  0x5800 },  /* 15 ms */
	{ "impact-medium",  960,  0xa000 },  /* 20 ms */
	{ "impact-strong", 1440,  0x7fff },  /* 30 ms */
	{ "selection",      624,  0x4800 },  /* 13 ms */
	{ "success",       2400,  0x9000 },  /* 50 ms, double tap */
	{ "warning",       2880,  0xb000 },  /* 60 ms */
	{ "error",         3840,  0x7fff },  /* 80 ms */
};

static int
play(const struct pattern *p)
{
	int fd, chunk = 256;
	int16_t buf[256];
	unsigned left = p->frames;
	unsigned i = 0;

	fd = open(HAPTIC_NODE, O_WRONLY);
	if (fd < 0) {
		printf("MHCLIENT: open %s failed errno %d\n", HAPTIC_NODE, errno);
		return 1;
	}
	printf("MHCLIENT: %s %u frames peak 0x%04x fd %d\n", p->name,
	    p->frames, (unsigned)p->peak, fd);
	while (left > 0) {
		unsigned n = left < (unsigned)chunk ? left : (unsigned)chunk;

		for (unsigned j = 0; j < n; j++) {
			/* Decaying 220 Hz carrier; the cdev uses peak and count. */
			unsigned phase = (i + j) % 218;
			int env = p->peak - (int)((long)p->peak * (i + j) /
			    (p->frames * 2));

			buf[j] = (int16_t)(phase < 109 ? env : -env);
		}
		if (write(fd, buf, n * sizeof(*buf)) != (ssize_t)(n * sizeof(*buf))) {
			printf("MHCLIENT: write failed errno %d\n", errno);
			(void)close(fd);
			return 1;
		}
		i += n;
		left -= n;
	}
	/* close() is the trigger: the kernel buzzes once with the peak/duration. */
	if (close(fd) != 0) {
		printf("MHCLIENT: close failed errno %d\n", errno);
		return 1;
	}
	printf("MHCLIENT: %s delivered (%u ms)\n", p->name,
	    p->frames * 1000u / RATE);
	return 0;
}

int
main(int argc, char **argv)
{
	const char *want = argc > 1 ? argv[1] : "tap";

	for (unsigned k = 0; k < sizeof(patterns) / sizeof(patterns[0]); k++) {
		if (strcmp(want, patterns[k].name) == 0)
			return play(&patterns[k]);
	}
	printf("MHCLIENT: unknown pattern '%s'\n", want);
	printf("MHCLIENT: patterns:");
	for (unsigned k = 0; k < sizeof(patterns) / sizeof(patterns[0]); k++)
		printf(" %s", patterns[k].name);
	printf("\n");
	return 2;
}
