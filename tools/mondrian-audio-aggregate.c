/*
 * Build a CoreAudio aggregate whose only sub-device is the MondrianAudio
 * HAL's "Speaker", make it the default output and run an IOProc on it for
 * three seconds. tools/usb-ring.py arms it through the UI hook's run
 * watcher, like the probe:
 *
 *   /private/var/vm/mondrian-audio-aggregate            (tone, 3 s)
 *   /private/var/vm/mondrian-audio-aggregate hold       (keep it alive)
 *
 * `hold` leaves the aggregate created and the default output set until the
 * process ends: a non-private aggregate is owned by the client connection,
 * so a long-lived process is what keeps the system default usable.
 *
 * Why: on iOS a plain HAL plug-in device has no I/O context, and
 * AudioDeviceCreateIOProcID (and therefore AudioQueueStart) answers
 * kAudioHardwareUnsupportedOperationError; an aggregate is a meta device
 * with the context and starts the sub-device's StartIO. The kernel logs the
 * HAL's "start io" as MONDRIAN AUDIO ... in the ring, which is the evidence
 * that CoreAudio reached the node.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint32_t AudioObjectID;
typedef int32_t OSStatus;
struct pa { uint32_t selector, scope, element; };
struct abuf { uint32_t channels, bytes; void *data; };
struct abl { uint32_t count; struct abuf b[8]; };

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
    ((uint32_t)(c) << 8) | (uint32_t)(d))
#define SYS ((AudioObjectID)1)
#define GLOBAL FOURCC('g', 'l', 'o', 'b')
#define DEVICES FOURCC('d', 'e', 'v', '#')
#define DEFAULT_OUT FOURCC('d', 'O', 'u', 't')
#define CREATE_AGG FOURCC('c', 'a', 'g', 'g')

typedef OSStatus (*size_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t *);
typedef OSStatus (*data_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t *, void *);
typedef OSStatus (*set_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t, const void *);
typedef OSStatus (*create_agg_fn)(CFDictionaryRef, AudioObjectID *);
typedef OSStatus (*mk_fn)(AudioObjectID, OSStatus (*)(AudioObjectID,
    const void *, const void *, const void *, struct abl *, const void *,
    void *), void *, void **);
typedef OSStatus (*start_fn)(AudioObjectID, void *);
typedef OSStatus (*stop_fn)(AudioObjectID, void *);
typedef OSStatus (*rm_fn)(AudioObjectID, void *);

static float phase;

static OSStatus
ioproc(AudioObjectID dev, const void *now, const void *in, const void *in_time,
    struct abl *out, const void *out_time, void *user)
{
	uint32_t i, k;

	(void)dev; (void)now; (void)in; (void)in_time; (void)out_time; (void)user;
	if (out == NULL) {
		return 0;
	}
	for (i = 0; i < out->count && i < 8; i++) {
		int16_t *p = (int16_t *)out->b[i].data;
		uint32_t frames = out->b[i].bytes / 2;

		for (k = 0; k < frames; k++) {
			/*
			 * A sine, not a square: a square at any level is a buzzer
			 * and says nothing about the path's quality. 1 kHz at -12
			 * dBFS, one step per output frame at 48 kHz.
			 */
			phase += 2 * 3.14159265f * 1000.0f / 48000.0f;
			if (phase > 6.2831853f) {
				phase -= 6.2831853f;
			}
			p[k] = (int16_t)(28000.0f * __builtin_sinf(phase));
		}
	}
	return 0;
}

static CFStringRef
cfstr(const char *text)
{
	return CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
}

static void
dump_devices(size_fn size_of, data_fn get)
{
	uint32_t size = 0, i;
	AudioObjectID *ids;

	struct pa devs = { DEVICES, GLOBAL, 0 };

	size_of(SYS, &devs, 0, NULL, &size);
	printf("MONDRIAN AGG: device list %u bytes\n", (unsigned)size);
	if (size == 0 || size > 256) {
		return;
	}
	ids = malloc(size);
	if (get(SYS, &devs, 0, NULL, &size, ids) != 0) {
		return;
	}
	for (i = 0; i < size / sizeof(*ids); i++) {
		struct pa uidp = { FOURCC('u', 'i', 'd', ' '), GLOBAL, 0 };
		const void *ref = NULL;
		uint32_t us = sizeof(ref);
		char text[64] = { 0 };

		if (get(ids[i], &uidp, 0, NULL, &us, &ref) == 0 && ref != NULL) {
			CFStringGetCString(ref, text, sizeof(text),
			    kCFStringEncodingUTF8);
		}
		printf("MONDRIAN AGG: %u -> %s\n", (unsigned)ids[i], text);
	}
	free(ids);
}

int
main(int argc, char **argv)
{
	const int hold = argc > 1 && strcmp(argv[1], "hold") == 0;
	/*
	 * Silent by default: the hook spawns this at every boot and a tone there
	 * is noise. `tone` is the bring-up test, `hold`/no argument just creates
	 * the aggregate, makes it the default and keeps it alive.
	 */
	const int tone = argc > 1 && strcmp(argv[1], "tone") == 0;

	void *ca = dlopen("/System/Library/Frameworks/CoreAudio.framework/CoreAudio",
	    RTLD_LAZY);
	size_fn get_size = ca ? (size_fn)dlsym(ca,
	    "AudioObjectGetPropertyDataSize") : NULL;
	data_fn get = ca ? (data_fn)dlsym(ca, "AudioObjectGetPropertyData") : NULL;
	set_fn set = ca ? (set_fn)dlsym(ca,
	    "AudioObjectSetPropertyData") : NULL;
	create_agg_fn create = ca ? (create_agg_fn)dlsym(ca,
	    "AudioHardwareCreateAggregateDevice") : NULL;
	mk_fn mk = ca ? (mk_fn)dlsym(ca, "AudioDeviceCreateIOProcID") : NULL;
	start_fn start = ca ? (start_fn)dlsym(ca, "AudioDeviceStart") : NULL;
	stop_fn stop = ca ? (stop_fn)dlsym(ca, "AudioDeviceStop") : NULL;
	rm_fn rm = ca ? (rm_fn)dlsym(ca, "AudioDeviceDestroyIOProcID") : NULL;

	printf("MONDRIAN AGG: syms get=%p set=%p create=%p mk=%p start=%p\n",
	    (void *)get, (void *)set, (void *)create, (void *)mk,
	    (void *)start);
	if (get_size == NULL || get == NULL || set == NULL || create == NULL ||
	    mk == NULL || start == NULL) {
		printf("MONDRIAN AGG: missing symbols\n");
		return 1;
	}
	CFStringRef keys[6];
	const void *vals[6];
	CFStringRef sub_keys[1] = { cfstr("uid") };
	CFStringRef sub_vals[1] = { cfstr("Speaker") };
	CFDictionaryRef sub = CFDictionaryCreate(NULL, (const void **)sub_keys,
	    (const void **)sub_vals, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFArrayRef subs = CFArrayCreate(NULL, (const void **)&sub, 1,
	    &kCFTypeArrayCallBacks);
	int private = 0;
	CFNumberRef priv = CFNumberCreate(NULL, kCFNumberSInt32Type, &private);

	keys[0] = cfstr("name");
	vals[0] = cfstr("Mondrian Aggregate");
	keys[1] = cfstr("uid");
	vals[1] = cfstr("com.mondrian.aggregate");
	keys[2] = cfstr("private");
	vals[2] = priv;
	keys[3] = cfstr("master");
	vals[3] = cfstr("Speaker");
	keys[4] = cfstr("clock");
	vals[4] = cfstr("Speaker");
	keys[5] = cfstr("subdevices");
	vals[5] = subs;
	CFDictionaryRef desc = CFDictionaryCreate(NULL, (const void **)keys,
	    vals, 6, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);

	AudioObjectID agg = 0;
	OSStatus e = create(desc, &agg);
	printf("MONDRIAN AGG: create -> %d agg=%u\n", (int)e, (unsigned)agg);
	if (e != 0 || agg == 0) {
		struct pa p = { CREATE_AGG, GLOBAL, 0 };
		uint32_t size = sizeof(agg);

		e = get(SYS, &p, sizeof(desc), &desc, &size, &agg);
		printf("MONDRIAN AGG: property -> %d agg=%u\n", (int)e,
		    (unsigned)agg);
	}
	if (agg == 0) {
		printf("MONDRIAN AGG: no aggregate\n");
		return 1;
	}

	struct pa dout = { DEFAULT_OUT, GLOBAL, 0 };
	e = set(SYS, &dout, 0, NULL, sizeof(agg), &agg);
	printf("MONDRIAN AGG: default -> %d\n", (int)e);
	/*
	 * System sounds (a ringtone among them) do not follow 'dOut': they play
	 * on the device named by 'sOut'. Point both at the aggregate, which is
	 * the only object that gives this port an I/O context.
	 */
	{
		struct pa sout = { FOURCC('s', 'O', 'u', 't'), GLOBAL, 0 };

		printf("MONDRIAN AGG: sOut -> %d\n",
		    (int)set(SYS, &sout, 0, NULL, sizeof(agg), &agg));
	}
	dump_devices(get_size, get);

	if (hold || !tone) {
		printf("MONDRIAN AGG: holding aggregate %u\n", (unsigned)agg);
		for (;;) {
			struct timespec ts = { 3600, 0 };

			nanosleep(&ts, NULL);
		}
	}

	void *proc = NULL;
	e = mk(agg, ioproc, NULL, &proc);
	printf("MONDRIAN AGG: ioproc -> %d %p\n", (int)e, proc);
	if (e == 0 && proc != NULL) {
		e = start(agg, proc);
		printf("MONDRIAN AGG: start -> %d\n", (int)e);
		if (e == 0) {
			struct timespec ts = { 30, 0 };

			nanosleep(&ts, NULL);
			if (stop != NULL) {
				printf("MONDRIAN AGG: stop -> %d\n",
				    (int)stop(agg, proc));
			}
		}
		if (rm != NULL) {
			rm(agg, proc);
		}
	}
	/*
	 * The tone has been heard or not; either way the aggregate is what iOS
	 * needs, so stay alive: a non-private aggregate belongs to this process
	 * and the system's default output and system-sound device go with it.
	 * Explicit `hold` above skips the tone; a plain run plays it first.
	 */
	printf("MONDRIAN AGG: holding aggregate %u (default and sOut)\n",
	    (unsigned)agg);
	for (;;) {
		struct timespec ts = { 3600, 0 };

		nanosleep(&ts, NULL);
	}
}
