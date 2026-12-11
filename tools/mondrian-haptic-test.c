/*
 * Ask iOS for a haptic with no touch at all: the classic vibrate system sound
 * and the peek/pop haptics, through AudioToolbox.
 *
 * For one boot this binary is installed as /private/var/vm/mondrian-audio-
 * aggregate, the path the UI hook spawns on its own, so the requests reach
 * iOS 16 without anybody touching the phone. What the kernel then says is the
 * evidence: MONDRIAN HAPTIC/audio-node lines if the request reaches the
 * actuator sink, or silence if iOS 16 cannot route a haptic on this port.
 *
 * AudioToolbox is dlopen()ed like CoreAudio in the aggregate client, so the
 * binary links only libSystem.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

typedef void (*play_fn)(uint32_t);

int
main(void)
{
	void *h;
	play_fn play;
	static const uint32_t ids[] = {4095, 1519, 1520, 1104};

	h = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
	    RTLD_LAZY);
	if (h == NULL) {
		printf("haptic: no AudioToolbox: %s\n", dlerror());
		return 1;
	}
	play = (play_fn)dlsym(h, "AudioServicesPlaySystemSound");
	if (play == NULL) {
		printf("haptic: no AudioServicesPlaySystemSound\n");
		return 1;
	}
	printf("haptic: AudioToolbox %p play %p\n", h, play);
	fflush(stdout);
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		printf("haptic: play %u\n", ids[i]);
		fflush(stdout);
		play(ids[i]);
		sleep(2);
	}
	printf("haptic: done\n");
	fflush(stdout);
	return 0;
}
