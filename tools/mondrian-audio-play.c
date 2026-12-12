/*
 * Play a 1 kHz tone through the system's default output device, from a
 * process whose stdout is the kernel ring. tools/usb-ring.py arms it through
 * the UI hook's run watcher, like the audio probe:
 *
 *   /private/var/vm/mondrian-audio-play
 *   /private/var/vm/mondrian-audio-play sysonly    (one system sound, no queue)
 *   /private/var/vm/mondrian-audio-play vol 0.5    (set the media volume)
 *
 * It makes the HAL device whose UID is Speaker the default output, starts an
 * AudioQueue on it and runs for three seconds. The kernel logs the frames the
 * HAL writes as "audio node: PCM N frames", which is the evidence that
 * CoreAudio reached the node; with the ADSP graph up, the speaker plays them.
 */
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdarg.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <execinfo.h>

typedef uint32_t AudioObjectID;
typedef int32_t OSStatus;
/*
 * AVSystemController is reached through objc_msgSend. The class and selector
 * types and the three entry points are declared once here: a block-scope
 * `extern` whose parameter is a block-scope struct tag is a different type in
 * each block, and two such declarations of the same function conflict.
 */
struct objc_class;
struct objc_selector;
extern struct objc_class *objc_getClass(const char *);
extern struct objc_selector *sel_registerName(const char *);
extern void *objc_msgSend(void);
struct pa { uint32_t selector, scope, element; };
struct asbd {
	double mSampleRate;     /* Float64, not UInt32: the rest shifts if it is */
	uint32_t mFormatID;
	uint32_t mFormatFlags;
	uint32_t mBytesPerPacket;
	uint32_t mFramesPerPacket;
	uint32_t mBytesPerFrame;
	uint32_t mChannelsPerFrame;
	uint32_t mBitsPerChannel;
	uint32_t mReserved;
};
/*
 * AudioQueueBuffer: UInt32 capacity, padding, void *data, UInt32 size,
 * padding, void *userData. Writing the size at offset 8 lands in the middle
 * of the data pointer and the first fill faults (measured 2026-11-30).
 */
struct aqbuf {
	uint32_t capacity;
	uint32_t pad0;
	void *data;
	uint32_t size;
	uint32_t pad1;
	void *user;
};
typedef void (*aq_cb)(void *user, void *aq, void *buf);

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
    ((uint32_t)(c) << 8) | (uint32_t)(d))
#define SYS ((AudioObjectID)1)
#define GLOBAL FOURCC('g', 'l', 'o', 'b')
#define DEVICES FOURCC('d', 'e', 'v', '#')
#define DEFAULT_OUT FOURCC('d', 'O', 'u', 't')
#define DEFAULT_SYS_OUT FOURCC('s', 'O', 'u', 't')
#define UIDPROP FOURCC('u', 'i', 'd', ' ')
#define STREAMS FOURCC('s', 't', 'm', '#')
#define ALIVE FOURCC('l', 'i', 'v', 'n')
#define LAYOUT FOURCC('s', 'l', 'a', 'y')
#define OUTP FOURCC('o', 'u', 't', 'p')
#define DIRECTION FOURCC('s', 'd', 'i', 'r')
#define TERMINAL FOURCC('t', 'e', 'r', 'm')
#define STARTCH FOURCC('s', 'c', 'h', 'n')
#define VFORMAT FOURCC('s', 'f', 'm', 't')

typedef OSStatus (*size_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t *);
typedef OSStatus (*data_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t *, void *);
typedef OSStatus (*set_fn)(AudioObjectID, const struct pa *, uint32_t,
    const void *, uint32_t, const void *);
typedef unsigned char (*cfstr_fn)(const void *, char *, long, uint32_t);
typedef const void *(*cfmk_fn)(const void *, const char *, uint32_t);

typedef OSStatus (*aq_new_fn)(const struct asbd *, aq_cb, void *, void *, void *,
    uint32_t, void **);
typedef OSStatus (*aq_alloc_fn)(void *, uint32_t, struct aqbuf **);
typedef OSStatus (*aq_enqueue_fn)(void *, struct aqbuf *, uint32_t, const void *);
typedef OSStatus (*aq_start_fn)(void *, void *);
typedef OSStatus (*aq_stop_fn)(void *, int);
typedef OSStatus (*aq_dispose_fn)(void *, int);

static aq_enqueue_fn aq_enqueue;
static uint32_t phase;
static double sample_rate = 48000.0;   /* what the HAL device publishes */

/* AudioBufferList: UInt32 count, then {UInt32 channels, UInt32 bytes, void *data}. */
struct abl { uint32_t count; struct { uint32_t channels; uint32_t bytes; void *data; } b[8]; };

static OSStatus
ioproc(AudioObjectID dev, const void *now, const void *inData, const void *inTime,
    struct abl *out, const void *outTime, void *user)
{
	uint32_t i, k, frames;
	static int calls;

	(void)dev; (void)now; (void)inData; (void)inTime; (void)outTime; (void)user;
	if (out == NULL) {
		return 0;
	}
	for (i = 0; i < out->count && i < 8; i++) {
		int16_t *p = (int16_t *)out->b[i].data;
		frames = out->b[i].bytes / 2;
		for (k = 0; k < frames; k++) {
			p[k] = (((phase++ / 22) & 1) != 0) ? 12000 : -12000;
		}
	}
	if (calls++ == 0) {
		printf("MONDRIAN PLAY: ioproc first call, %u buffers\n",
		    (unsigned)out->count);
	}
	return 0;
}
static struct asbd dev_fmt;      /* the stream's own format, when it reads */

/* The HALOutput render callback: float32 stereo, the format set above. */
static OSStatus
auhal_render(void *ref, uint32_t *flags, const void *ts, uint32_t bus,
    uint32_t frames, struct abl *out)
{
	float *p;
	uint32_t i;

	(void)ref; (void)flags; (void)ts; (void)bus;
	if (out == NULL || out->count == 0 || out->b[0].data == NULL) {
		return 0;
	}
	p = (float *)out->b[0].data;
	for (i = 0; i < frames && i * 2 + 1 < out->b[0].bytes / 4; i++) {
		float v = ((phase++ / 40) & 1) ? 0.05f : -0.05f;

		p[i * 2] = v;
		p[i * 2 + 1] = v;
	}
	return 0;
}

static void
fill(struct aqbuf *buf)
{
	int16_t *p = (int16_t *)buf->data;
	uint32_t frames = buf->size / 4;
	uint32_t i;

	for (i = 0; i < frames; i++) {
		/* ~1 kHz square at 44.1 kHz: 22 samples per half period. */
		int16_t v = (((phase / 22) & 1) != 0) ? 12000 : -12000;
		p[2 * i] = v;
		p[2 * i + 1] = v;
		phase++;
	}
}

static void
callback(void *user, void *aq, void *buf)
{
	(void)user;
	fill((struct aqbuf *)buf);
	(void)aq_enqueue(aq, (struct aqbuf *)buf, 0, NULL);
}

/*
 * The hook spawns this with its stdout on /dev/console, which on this port is
 * the framebuffer console and shows nothing, so a failure is invisible. Every
 * step is also appended to a file the host can read with the ring's `rf`.
 */
static void
mondrian_play_log(const char *fmt, ...)
{
	FILE *f = fopen("/private/var/mobile/Library/Logs/ap2.log", "a");
	va_list ap;

	/*
	 * The file is the durable copy, but on this root it often appends
	 * nothing (measured 2026-12-12: the file stopped growing after one
	 * boot). The caller's stderr is /dev/console, which is the ring, so
	 * mirror every line there and the probe is never blind.
	 */
	if (f != NULL) {
		va_start(ap, fmt);
		vfprintf(f, fmt, ap);
		va_end(ap);
		fputc('\n', f);
		fclose(f);
	}
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

/*
 * A crash before any log line says nothing; the handler writes the signal and
 * the backtrace where mobile can write (the client runs as mobile, and
 * /private/var/vm is root's).
 */
static void
mondrian_play_crash(int sig)
{
	void *frames[32];
	int n = backtrace(frames, 32);
	int fd = open("/private/var/mobile/Library/Logs/ap2.log",
	    O_WRONLY | O_CREAT | O_APPEND, 0644);

	if (fd >= 0) {
		dprintf(fd, "signal %d, %d frames\n", sig, n);
		backtrace_symbols_fd(frames, n, fd);
		close(fd);
	}
	_exit(128 + sig);
}

int
main(int argc, char **argv)
{
	const char *ao = "/System/Library/Frameworks/CoreAudio.framework/CoreAudio";
	void *h = dlopen(ao, RTLD_LAZY);

	signal(SIGSEGV, mondrian_play_crash);
	signal(SIGBUS, mondrian_play_crash);
	signal(SIGTRAP, mondrian_play_crash);
	signal(SIGABRT, mondrian_play_crash);
	signal(SIGILL, mondrian_play_crash);
	mondrian_play_log("start pid %d", (int)getpid());
	/*
	 * sysonly: play one system sound and stop, without touching the default
	 * output. It is how the aggregate-default probe asks the system (not this
	 * process) to render, so the frame counters answer whether the OS can use
	 * whatever is default at that moment. Checked before the cold-boot sleep.
	 */
	if (argc > 1 && strcmp(argv[1], "sysonly") == 0) {
		void *tb = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
		    RTLD_LAZY);
		typedef void (*snd_fn)(uint32_t);
		snd_fn snd = tb ? (snd_fn)dlsym(tb,
		    "AudioServicesPlaySystemSound") : NULL;

		mondrian_play_log("sysonly %s", snd != NULL ? "found" : "MISSING");
		if (snd != NULL) {
			snd(1104);      /* Tock */
			sleep(3);
		}
		return 0;
	}
	/*
	 * sysvol SCALAR: the ringer half of the same probe. A system sound
	 * follows the ringer category and the mute state, neither of which this
	 * port detects or sets; the media category that `vol` writes is not what
	 * the keyboard click reads. Set "Ringtone" to the given scalar, log what
	 * it was and what it became, then play the sound through AudioServices so
	 * the frame counters say whether the ringer volume was the gate.
	 */
	if (argc > 2 && strcmp(argv[1], "sysvol") == 0) {
		void *cel = dlopen("/System/Library/PrivateFrameworks/Celestial.framework/Celestial", RTLD_LAZY);
		struct objc_class *cls = cel != NULL ? objc_getClass("AVSystemController") : NULL;
		float want = (float)atof(argv[2]);
		float before = -1.0f, after = -1.0f;
		int ok = -1;

		if (cls != NULL) {
			void *(*shared)(void *, struct objc_selector *) = (void *(*)(void *, struct objc_selector *))objc_msgSend;
			signed char (*setv)(void *, struct objc_selector *, float, void *) = (signed char (*)(void *, struct objc_selector *, float, void *))objc_msgSend;
			signed char (*getv)(void *, struct objc_selector *, float *, void *) = (signed char (*)(void *, struct objc_selector *, float *, void *))objc_msgSend;
			void *(*mkstr)(void *, struct objc_selector *, const char *) = (void *(*)(void *, struct objc_selector *, const char *))objc_msgSend;
			struct objc_class *nsc = objc_getClass("NSString");
			void *category = mkstr((void *)nsc, sel_registerName("stringWithUTF8String:"), "Ringtone");
			void *ctrl = shared((void *)cls, sel_registerName("sharedAVSystemController"));

			(void)getv(ctrl, sel_registerName("getVolume:forCategory:"), &before, category);
			ok = (int)setv(ctrl, sel_registerName("setVolumeTo:forCategory:"), want, category);
			(void)getv(ctrl, sel_registerName("getVolume:forCategory:"), &after, category);
			mondrian_play_log("sysvol ringer %.2f -> %d before %.2f now %.2f",
			    want, ok, before, after);
		} else {
			mondrian_play_log("sysvol no AVSystemController");
		}
		void *tb = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
		    RTLD_LAZY);
		typedef void (*snd_fn)(uint32_t);
		snd_fn snd = tb ? (snd_fn)dlsym(tb,
		    "AudioServicesPlaySystemSound") : NULL;

		mondrian_play_log("sysvol sound %s", snd != NULL ? "found" : "MISSING");
		/*
		 * AudioServicesPlaySystemSound from a process with no audio
		 * session is allowed to be a no-op. Give it one: an Ambient
		 * category, active, through AVFAudio's AVAudioSession, before the
		 * sound is sent.
		 */
		{
			void *av = dlopen("/System/Library/Frameworks/AVFAudio.framework/AVFAudio", RTLD_LAZY);
			struct objc_class *sc = objc_getClass("AVAudioSession");

			if (av != NULL && sc != NULL) {
				void *(*shared)(void *, struct objc_selector *) = (void *(*)(void *, struct objc_selector *))objc_msgSend;
				signed char (*setcat)(void *, struct objc_selector *, void *, void **) = (signed char (*)(void *, struct objc_selector *, void *, void **))objc_msgSend;
				signed char (*seton)(void *, struct objc_selector *, signed char, void **) = (signed char (*)(void *, struct objc_selector *, signed char, void **))objc_msgSend;
				void *(*mkstr)(void *, struct objc_selector *, const char *) = (void *(*)(void *, struct objc_selector *, const char *))objc_msgSend;
				struct objc_class *nsc = objc_getClass("NSString");
				void *sess = shared((void *)sc, sel_registerName("sharedInstance"));
				void *amb = mkstr((void *)nsc, sel_registerName("stringWithUTF8String:"), "Ambient");
				signed char a = setcat(sess, sel_registerName("setCategory:error:"), amb, NULL);
				signed char b = seton(sess, sel_registerName("setActive:error:"), 1, NULL);

				mondrian_play_log("session ambient %d active %d",
				    (int)a, (int)b);
			} else {
				mondrian_play_log("session: AVFAudio %p class %p",
				    av, (void *)sc);
			}
			fflush(stderr);
		}
		if (snd != NULL) {
			snd(1104);      /* Tock */
			sleep(3);
		}
		return 0;
	}
	/*
	 * vol SCALAR: set the media volume through AVSystemController, the private
	 * class MPVolumeView uses. "Audio/Video" is the media volume; the ringer
	 * (which the keyboard click follows) is a separate category untouched.
	 */
	if (argc > 2 && strcmp(argv[1], "vol") == 0) {
		typedef signed char vol_bool;
		typedef struct objc_class *vol_class;
		typedef struct objc_selector *vol_sel;
		extern vol_class objc_getClass(const char *);
		extern vol_sel sel_registerName(const char *);
		extern void *objc_msgSend(void);
		void *cel = dlopen("/System/Library/PrivateFrameworks/Celestial.framework/Celestial", RTLD_LAZY);
		vol_class cls = cel != NULL ? objc_getClass("AVSystemController") : NULL;

		if (cls == NULL) {
			cel = dlopen("/System/Library/PrivateFrameworks/MediaToolbox.framework/MediaToolbox", RTLD_LAZY);
			cls = cel != NULL ? objc_getClass("AVSystemController") : NULL;
		}
		printf("MONDRIAN VOL: framework %p class %p\n", cel, cls);
		mondrian_play_log("vol framework %p class %p", cel, cls);
		if (cls != NULL) {
			void *(*shared)(void *, vol_sel) = (void *(*)(void *, vol_sel))objc_msgSend;
			vol_bool (*setv)(void *, vol_sel, float, void *) = (vol_bool (*)(void *, vol_sel, float, void *))objc_msgSend;
			vol_bool (*getv)(void *, vol_sel, float *, void *) = (vol_bool (*)(void *, vol_sel, float *, void *))objc_msgSend;
			void *(*mkstr)(void *, vol_sel, const char *) = (void *(*)(void *, vol_sel, const char *))objc_msgSend;
			vol_class nsc = objc_getClass("NSString");
			void *category = mkstr((void *)nsc, sel_registerName("stringWithUTF8String:"), "Audio/Video");
			void *ctrl = shared((void *)cls, sel_registerName("sharedAVSystemController"));
			float want = (float)atof(argv[2]);
			float now = -1.0f;
			vol_bool ok = setv(ctrl, sel_registerName("setVolumeTo:forCategory:"), want, category);

			(void)getv(ctrl, sel_registerName("getVolume:forCategory:"), &now, category);
			printf("MONDRIAN VOL: %.2f -> %d now %.2f\n", want, (int)ok, now);
			mondrian_play_log("vol %.2f -> %d now %.2f", want, (int)ok, now);
		}
		return 0;
	}
	/*
	 * Put Apple's VirtualAudio.plugin back where the HAL scans for plug-ins,
	 * every run: the root tweaks parked it in HAL.disabled when there was no
	 * output device, and the rename is idempotent (it fails once it is in
	 * place). The result is logged, so a permission problem is visible
	 * instead of guessed.
	 */
	{
		int r = rename(
		    "/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin",
		    "/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin");

		mondrian_play_log("vad rename -> %d errno %d", r, errno);
	}
	/*
	 * vad: the same step alone, for a run that must not touch the queue.
	 */
	if (argc > 1 && strcmp(argv[1], "vad") == 0) {
		return 0;
	}
	/* The 45 s are for a cold boot; a client run from a live system skips them. */
	if (!(argc > 1 && strcmp(argv[1], "nosleep") == 0)) {
		sleep(45);
	}
	if (h == NULL) {
		h = dlopen("/usr/lib/libAudioObject.dylib", RTLD_LAZY);
	}
	mondrian_play_log("CoreAudio %s", h ? "loaded" : "MISSING");
	if (h == NULL) {
		printf("MONDRIAN PLAY: no CoreAudio\n");
		return 1;
	}
	size_fn get_size = (size_fn)dlsym(h ? h : RTLD_DEFAULT,
	    "AudioObjectGetPropertyDataSize");
	data_fn get_data = (data_fn)dlsym(h ? h : RTLD_DEFAULT,
	    "AudioObjectGetPropertyData");
	set_fn set_data = (set_fn)dlsym(h ? h : RTLD_DEFAULT,
	    "AudioObjectSetPropertyData");
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
	    RTLD_LAZY);
	cfstr_fn cfstr = cf ? (cfstr_fn)dlsym(cf, "CFStringGetCString") : NULL;
	cfmk_fn cfmk = cf ? (cfmk_fn)dlsym(cf, "CFStringCreateWithCString") : NULL;
	if (get_size == NULL || get_data == NULL || set_data == NULL || cfstr == NULL) {
		printf("MONDRIAN PLAY: missing symbols\n");
		return 1;
	}

	struct pa devs = { DEVICES, GLOBAL, 0 };
	struct pa uidp = { UIDPROP, GLOBAL, 0 };
	struct pa dout = { DEFAULT_OUT, GLOBAL, 0 };
	uint32_t size = 0, i, n;
	AudioObjectID *ids;
	AudioObjectID speaker = 0;
	const void *speaker_ref = NULL;
	int vad_found = 0;
	/*
	 * aggq: the queue's device is an aggregate over Speaker, not the plug-in
	 * device. A queue refuses the plug-in device here (kAudioQueueErr_
	 * InvalidDevice) while the aggregate accepts an IOProc, so this mode says
	 * whether the system's own queue path can play through an aggregate.
	 */
	const char *want = (argc > 1 && strcmp(argv[1], "aggq") == 0) ?
	    "com.mondrian.aggregate" : "Speaker";

	get_size(SYS, &devs, 0, NULL, &size);
	if (size == 0) {
		printf("MONDRIAN PLAY: no devices\n");
		return 1;
	}
	ids = malloc(size);
	get_data(SYS, &devs, 0, NULL, &size, ids);
	n = size / sizeof(*ids);
	/*
	 * The device id can be given on the command line, which skips the CFString
	 * read of the UID - the step that crashed in Foundation on 2026-12-02 with
	 * the id already known (`5 devices, speaker=41`).
	 */
	if (argc > 1 && argv[1][0] >= '0' && argv[1][0] <= '9') {
		speaker = (AudioObjectID)strtoul(argv[1], NULL, 0);
		mondrian_play_log("device %u from the command line",
		    (unsigned)speaker);
	}
	for (i = 0; i < n; i++) {
		const void *ref = NULL;
		uint32_t us = sizeof(ref);
		char text[64] = { 0 };
		struct pa na = { 0x6c6e616d /* 'lnam' */, GLOBAL, 0 };
		struct pa ca = { 0x636c6173 /* 'clas' */, GLOBAL, 0 };
		const void *nref = NULL;
		uint32_t nsz = sizeof(nref), csz = 4;
		char nbuf[64] = "";
		uint32_t cls = 0;

		if (get_data(ids[i], &na, 0, NULL, &nsz, &nref) == 0 &&
		    nref != NULL) {
			cfstr(nref, nbuf, sizeof(nbuf), 0x08000100);
		}
		(void)get_data(ids[i], &ca, 0, NULL, &csz, &cls);
		if (get_data(ids[i], &uidp, 0, NULL, &us, &ref) == 0 && ref != NULL) {
			cfstr(ref, text, sizeof(text), 0x08000100);
		}
		mondrian_play_log("dev %u class '%c%c%c%c' name '%s' uid '%s'",
		    (unsigned)ids[i], (int)(cls >> 24 & 0xff),
		    (int)(cls >> 16 & 0xff), (int)(cls >> 8 & 0xff),
		    (int)(cls & 0xff), nbuf, text);
		if (speaker == 0 && text[0] != 0 && strcmp(text, want) == 0) {
			speaker = ids[i];
			speaker_ref = ref;
		}
		/*
		 * VirtualAudio is the route iOS uses: it publishes aggregate
		 * devices over the ports it knows, and the default virtual device
		 * is what a client plays to. When it is present it wins over the
		 * plug-in's own device, which has no I/O context of its own.
		 */
		if (strncmp(text, "VAD [vdef]", 10) == 0 && !vad_found) {
			vad_found = 1;
			speaker = ids[i];
			speaker_ref = ref;
			mondrian_play_log("using the VAD default aggregate %u",
			    (unsigned)speaker);
		}
	}
	printf("MONDRIAN PLAY: %u devices, %s=%u\n", n, want,
	    (unsigned)speaker);
	mondrian_play_log("%u devices, %s=%u", n, want, (unsigned)speaker);
	if (speaker == 0) {
		printf("MONDRIAN PLAY: no %s uid\n", want);
		return 1;
	}
	(void)cfmk;
	/*
	 * The system-sound output. A ringtone, a keyboard click and the other
	 * UI sounds are "system sounds": Apple plays them on the device's own
	 * speaker port and they do not follow kAudioHardwarePropertyDefault-
	 * OutputDevice, which is why setting 'dOut' did nothing ('sOut' is the
	 * selector that names the device they use). Read it, point it at our
	 * Speaker, read it back and play one, so the ring says whether that
	 * path reaches the plug-in at all.
	 */
	{
		struct pa sys_out = { DEFAULT_SYS_OUT, GLOBAL, 0 };
		AudioObjectID before = 0, after = 0;
		uint32_t bs = sizeof(before), as2 = sizeof(after);
		OSStatus g1 = get_data(SYS, &sys_out, 0, NULL, &bs, &before);
		OSStatus st = set_data(SYS, &sys_out, 0, NULL, sizeof(speaker),
		    &speaker);

		(void)get_data(SYS, &sys_out, 0, NULL, &as2, &after);
		mondrian_play_log("sOut before %d id %u, set %u -> %d, after id %u",
		    (int)g1, (unsigned)before, (unsigned)speaker, (int)st,
		    (unsigned)after);
		printf("MONDRIAN PLAY: sOut before %d id %u set %u -> %d after %u\n",
		    (int)g1, (unsigned)before, (unsigned)speaker, (int)st,
		    (unsigned)after);
		/*
		 * The ringtone test, in one place: with 'sOut' on our Speaker,
		 * ask the system (not this process) for a system sound and see
		 * whether the driver's StartIO follows. It is what tells "the
		 * route is ours" from "the route is ignored".
		 */
		{
			void *tb = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
			    RTLD_LAZY);
			typedef void (*snd_fn)(uint32_t);
			snd_fn snd = tb ? (snd_fn)dlsym(tb,
			    "AudioServicesPlaySystemSound") : NULL;

			printf("MONDRIAN PLAY: system sound %s\n",
			    snd != NULL ? "sending" : "MISSING");
			if (snd != NULL) {
				snd(1104);      /* Tock */
				sleep(2);
			}
		}
	}
	/*
	 * The stream/layout reads below are diagnostics, and on 2026-12-02 the
	 * client died inside one of them (SIGSEGV, Foundation, right after the
	 * device was found). They are not needed to set the default output and
	 * start the queue, so they stay out of the path that has to play.
	 */
#if 0
	{
		struct pa strm = { STREAMS, OUTP, 0 };
		struct pa alive = { ALIVE, GLOBAL, 0 };
		struct pa lay = { LAYOUT, OUTP, 0 };
		uint32_t ss = 0, as = sizeof(uint32_t), ls = 0;
		uint32_t isalive = 0;

		(void)get_size(speaker, &strm, 0, NULL, &ss);
		(void)get_data(speaker, &alive, 0, NULL, &as, &isalive);
		(void)get_size(speaker, &lay, 0, NULL, &ls);
		printf("MONDRIAN PLAY: streams=%u alive=%u layout=%u\n",
		    (unsigned)ss, (unsigned)isalive, (unsigned)ls);
		if (ls > 0 && ls <= 128) {
			uint8_t laybuf[128] = { 0 };
			uint32_t lb = ls;

			if (get_data(speaker, &lay, 0, NULL, &lb, laybuf) == 0) {
				uint32_t nb = *(uint32_t *)laybuf;
				printf("MONDRIAN PLAY: layout buffers=%u\n",
				    (unsigned)nb);
				if (nb > 0 && 8 + 16 <= (int)lb) {
					uint32_t chans = *(uint32_t *)(laybuf + 8);
					uint32_t bytes = *(uint32_t *)(laybuf + 12);
					printf("MONDRIAN PLAY: layout chans=%u bytes=%u\n",
					    (unsigned)chans, (unsigned)bytes);
				}
			}
		}
		if (ss > 0 && ss <= 64) {
			AudioObjectID sid[16];
			uint32_t got = ss <= sizeof(sid) ? ss : sizeof(sid);

			if (get_data(speaker, &strm, 0, NULL, &got, sid) == 0) {
				uint32_t k;
				for (k = 0; k < got / sizeof(*sid); k++) {
					struct pa dir = { DIRECTION, GLOBAL, 0 };
					struct pa term = { TERMINAL, GLOBAL, 0 };
					struct pa schn = { STARTCH, GLOBAL, 0 };
					struct pa vf = { VFORMAT, GLOBAL, 0 };
					struct asbd f = { 0 };
					uint32_t dv = 0, tv = 0, sv = 0, fs = sizeof(f);

					(void)get_data(sid[k], &dir, 0, NULL,
					    (uint32_t[]){4}, &dv);
					(void)get_data(sid[k], &term, 0, NULL,
					    (uint32_t[]){4}, &tv);
					(void)get_data(sid[k], &schn, 0, NULL,
					    (uint32_t[]){4}, &sv);
					if (get_data(sid[k], &vf, 0, NULL, &fs, &f) == 0 &&
					    f.mSampleRate > 0) {
						dev_fmt = f;
					}
					printf("MONDRIAN PLAY: stream %u id=%u dir=%u"
					    " term=0x%x ch=%u rate=%.0f fmt=0x%x"
					    " chans=%u bits=%u\n", k, (unsigned)sid[k],
					    (unsigned)dv, (unsigned)tv, (unsigned)sv,
					    f.mSampleRate, (unsigned)f.mFormatID,
					    (unsigned)f.mChannelsPerFrame,
					    (unsigned)f.mBitsPerChannel);
				}
			}
		}
	}
#endif
	{
		OSStatus se;

		/*
		 * Leave a non-Speaker default alone: the aggregate the route builds
		 * is the only device that accepts I/O, so a run that must play
		 * through it does not need this process to undo that choice.
		 */
		AudioObjectID cur = 0;
		uint32_t cs = sizeof(cur);
		struct pa nameaddr = { 0x6c6e616d /* 'lnam' */, GLOBAL, 0 };
		char curname[64] = { 0 };
		const void *nameref = NULL;
		uint32_t ns = sizeof(nameref);
		int keep = 0;

		if (get_data(SYS, &dout, 0, NULL, &cs, &cur) == 0 && cur != 0 &&
		    get_data(cur, &nameaddr, 0, NULL, &ns, &nameref) == 0 &&
		    nameref != NULL) {
			cfstr(nameref, curname, sizeof(curname), 0x08000100);
			/*
			 * A default that names an aggregate is only worth keeping
			 * while that device is still published: the saved id can
			 * outlive the aggregate, and AudioQueueStart then answers
			 * kAudioQueueErr_InvalidDevice (-66680) while every lower
			 * layer looks healthy (measured 2026-12-04).
			 */
			for (uint32_t k = 0; k < n; k++) {
				if (ids[k] == cur) {
					keep = 1;
				}
			}
			mondrian_play_log("default %u (%s) %s", (unsigned)cur, curname,
			    keep ? "is live, kept" : "is gone, replaced");
		}
		if (keep) {
			goto default_done;
		}
		if (vad_found) {
			mondrian_play_log("VirtualAudio owns the default; left as is");
			goto default_done;
		}
		mondrian_play_log("step: set default output");
		se = set_data(SYS, &dout, 0, NULL, sizeof(speaker), &speaker);
		AudioObjectID back = 0;
		uint32_t bs = sizeof(back);

		(void)get_data(SYS, &dout, 0, NULL, &bs, &back);
		printf("MONDRIAN PLAY: default set=%d read=%u\n", (int)se,
		    (unsigned)back);
		mondrian_play_log("default set=%d read=%u", (int)se,
		    (unsigned)back);
	}
default_done:

	/*
	 * Two probes that do not need this process to own an audio session:
	 *
	 * - a system sound is played by mediaserverd itself, through the
	 *   session of whoever asked, so it says whether the HAL can be
	 *   started by the system at all;
	 * - a HALOutput unit is the unit an app uses; if it starts where the
	 *   AudioQueue does not, the queue's refusal is its own device check
	 *   and not the plug-in.
	 */
	void *at = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
	    RTLD_LAZY);
	{
		typedef void (*snd_fn)(uint32_t);
		snd_fn snd = at ? (snd_fn)dlsym(at, "AudioServicesPlaySystemSound") : NULL;

		mondrian_play_log("system sound %s", snd != NULL ? "found" : "MISSING");
		if (snd != NULL) {
			snd(1104);      /* Tock */
			sleep(2);
		}
	}
	{
		struct cd { uint32_t type, sub, man, flags, reserved; } desc = {
			FOURCC('a', 'u', 'o', 'u'), FOURCC('a', 'h', 'a', 'l'),
			FOURCC('a', 'p', 'p', 'l'), 0, 0 };
		typedef void *(*find_fn)(void *, const struct cd *);
		typedef OSStatus (*new_fn)(void *, void **);
		typedef OSStatus (*setp_fn)(void *, uint32_t, uint32_t, uint32_t,
		    const void *, uint32_t);
		typedef OSStatus (*init_fn)(void *);
		typedef OSStatus (*start_fn)(void *);
		find_fn find = (find_fn)dlsym(h, "AudioComponentFindNext");
		new_fn anew = (new_fn)dlsym(h, "AudioComponentInstanceNew");
		setp_fn aset = (setp_fn)dlsym(h, "AudioUnitSetProperty");
		init_fn ainit = (init_fn)dlsym(h, "AudioUnitInitialize");
		start_fn astart = (start_fn)dlsym(h, "AudioOutputUnitStart");
		void *unit = NULL, *comp = NULL;

		if (find != NULL && anew != NULL && aset != NULL && ainit != NULL &&
		    astart != NULL) {
			comp = find(NULL, &desc);
		}
		mondrian_play_log("auhal comp %p", comp);
		if (comp != NULL && anew(comp, &unit) == 0 && unit != NULL) {
			struct asbd f = { 0 };
			OSStatus s1, s2, s3, s4;

			f.mSampleRate = sample_rate;
			f.mFormatID = FOURCC('l', 'p', 'c', 'm');
			f.mFormatFlags = 1 | 8;     /* float, packed */
			f.mBytesPerPacket = 8;
			f.mFramesPerPacket = 1;
			f.mBytesPerFrame = 8;
			f.mChannelsPerFrame = 2;
			f.mBitsPerChannel = 32;
			s1 = aset(unit, 2000 /* current device */, 0, 0, &speaker,
			    sizeof speaker);
			s2 = aset(unit, 8 /* stream format */, 1, 0, &f, sizeof f);
			s3 = aset(unit, 23 /* set render callback */, 1, 0,
			    &(struct { OSStatus (*proc)(void *, uint32_t *,
			    const void *, uint32_t, uint32_t, struct abl *);
			    void *ref; }){ auhal_render, NULL },
			    2 * sizeof(void *));
			s4 = ainit(unit);
			mondrian_play_log("auhal dev=%d fmt=%d cb=%d init=%d",
			    (int)s1, (int)s2, (int)s3, (int)s4);
			if (s4 == 0) {
				mondrian_play_log("auhal start -> %d",
				    (int)astart(unit));
				sleep(3);
			}
		}
	}

	aq_new_fn aq_new = at ? (aq_new_fn)dlsym(at, "AudioQueueNewOutput") : NULL;
	aq_alloc_fn aq_alloc = at ? (aq_alloc_fn)dlsym(at,
	    "AudioQueueAllocateBuffer") : NULL;
	aq_enqueue = at ? (aq_enqueue_fn)dlsym(at, "AudioQueueEnqueueBuffer") : NULL;
	aq_start_fn aq_start = at ? (aq_start_fn)dlsym(at, "AudioQueueStart") : NULL;
	aq_stop_fn aq_stop = at ? (aq_stop_fn)dlsym(at, "AudioQueueStop") : NULL;
	aq_dispose_fn aq_dispose = at ? (aq_dispose_fn)dlsym(at,
	    "AudioQueueDispose") : NULL;
	typedef OSStatus (*aq_setprop_fn)(void *, uint32_t, const void *, uint32_t);
	aq_setprop_fn aq_setprop = at ? (aq_setprop_fn)dlsym(at,
	    "AudioQueueSetProperty") : NULL;
	if (aq_new == NULL || aq_alloc == NULL || aq_enqueue == NULL ||
	    aq_start == NULL) {
		printf("MONDRIAN PLAY: no AudioQueue\n");
		return 1;
	}

	struct asbd fmt = {
		.mSampleRate = sample_rate,
		.mFormatID = FOURCC('l', 'p', 'c', 'm'),
		.mFormatFlags = 0xc,     /* signed int, packed */
		.mBytesPerPacket = 4,
		.mFramesPerPacket = 1,
		.mBytesPerFrame = 4,
		.mChannelsPerFrame = 2,
		.mBitsPerChannel = 16,
	};
	if (dev_fmt.mSampleRate > 0) {
		fmt = dev_fmt;  /* what the device publishes, so the start can match */
		printf("MONDRIAN PLAY: using device format %.0f/0x%x/%u ch\n",
		    fmt.mSampleRate, (unsigned)fmt.mFormatID,
		    (unsigned)fmt.mChannelsPerFrame);
	}
	{
		/*
		 * iOS gates a queue on its audio session. The Objective-C API
		 * crashes this CLI (Foundation), the C one is a plain call: try
		 * it and log both statuses so the next run says whether it is the
		 * gate.
		 */
		typedef OSStatus (*as_init_fn)(void *, void *, void *, void *);
		typedef OSStatus (*as_setactive_fn)(int);
		as_init_fn as_init = at ? (as_init_fn)dlsym(at,
		    "AudioSessionInitialize") : NULL;
		as_setactive_fn as_active = at ? (as_setactive_fn)dlsym(at,
		    "AudioSessionSetActive") : NULL;

		mondrian_play_log("session init=%p active=%p",
		    (void *)as_init, (void *)as_active);
		if (as_init != NULL) {
			mondrian_play_log("session init -> %d",
			    (int)as_init(NULL, NULL, NULL, NULL));
		}
		if (as_active != NULL) {
			mondrian_play_log("session active -> %d",
			    (int)as_active(1));
		}
	}
	void *aq = NULL;
	OSStatus e;

	mondrian_play_log("step: aq_new");
	e = aq_new(&fmt, callback, NULL, NULL, NULL, 0, &aq);
	mondrian_play_log("aq_new %d", (int)e);
	printf("MONDRIAN PLAY: new %d %p\n", (int)e, aq);
	if (e != 0 || aq == NULL) {
		return 1;
	}
#if 0
	{
		/* iOS refuses to start a queue for a process with no audio session:
		 * activate the Playback category through the ObjC runtime first.
		 * Crashes in Foundation on this port (2026-12-02, main+1776), and the
		 * low-level IOProc below does not need it. */
		void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
		typedef void *(*msg_fn)(void *, const char *, ...);
		msg_fn msg = objc ? (msg_fn)dlsym(objc, "objc_msgSend") : NULL;
		void *(*getclass)(const char *) = objc ?
		    (void *(*)(const char *))dlsym(objc, "objc_getClass") : NULL;
		const char *(*selreg)(const char *) = objc ?
		    (const char *(*)(const char *))dlsym(objc, "sel_registerName") : NULL;
		void *avf = dlopen("/System/Library/Frameworks/AVFAudio.framework/AVFAudio",
		    RTLD_LAZY);
		if (avf == NULL) {
			avf = dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation",
			    RTLD_LAZY);
		}
		printf("MONDRIAN PLAY: session avf=%p msg=%p\n", avf, (void *)msg);
		mondrian_play_log("step: session avf=%d", avf != NULL);
		if (msg && getclass && selreg && avf) {
			void *cls = getclass("AVAudioSession");
			void *str = getclass("NSString");

			if (cls && str) {
				void *session = msg(cls, selreg("sharedInstance"));
				void *cat = msg(str, selreg("stringWithUTF8String:"),
				    "AVAudioSessionCategoryPlayback");

				if (session) {
					msg(session, selreg("setCategory:error:"), cat, NULL);
					msg(session, selreg("setActive:error:"), (void *)1, NULL);
					printf("MONDRIAN PLAY: session active\n");
				}
			}
		}
	}
#endif
	{
		typedef OSStatus (*mk_fn)(AudioObjectID, void *, void *, void **);
		typedef OSStatus (*devstart_fn)(AudioObjectID, void *);
		typedef OSStatus (*devstop_fn)(AudioObjectID, void *);
		typedef OSStatus (*rm_fn)(AudioObjectID, void *);
		mk_fn mk = (mk_fn)dlsym(h, "AudioDeviceCreateIOProcID");
		devstart_fn dstart = (devstart_fn)dlsym(h, "AudioDeviceStart");
		devstop_fn dstop = (devstop_fn)dlsym(h, "AudioDeviceStop");
		rm_fn rm = (rm_fn)dlsym(h, "AudioDeviceDestroyIOProcID");
		void *proc = NULL;

		printf("MONDRIAN PLAY: lowlevel mk=%p start=%p\n", (void *)mk,
		    (void *)dstart);
		mondrian_play_log("lowlevel mk=%d dstart=%d", mk != NULL,
		    dstart != NULL);
		if (mk != NULL && dstart != NULL) {
			OSStatus ce = mk(speaker, (void *)ioproc, NULL, &proc);

			printf("MONDRIAN PLAY: create ioproc -> %d %p\n", (int)ce,
			    proc);
			mondrian_play_log("ioproc -> %d", (int)ce);
			if (ce == 0 && proc != NULL) {
				OSStatus se = dstart(speaker, proc);

				printf("MONDRIAN PLAY: device start -> %d\n", (int)se);
				if (se == 0) {
					struct timespec ts = { 2, 0 };

					nanosleep(&ts, NULL);
					if (dstop) {
						printf("MONDRIAN PLAY: device stop -> %d\n",
						    (int)dstop(speaker, proc));
					}
				}
				if (rm) {
					rm(speaker, proc);
				}
			}
		}
	}
	if (aq_setprop != NULL && speaker_ref != NULL) {
		OSStatus de = aq_setprop(aq, FOURCC('a', 'q', 'c', 'd'),
		    &speaker_ref, sizeof(speaker_ref));

		printf("MONDRIAN PLAY: queue device -> %d\n", (int)de);
	}
	for (i = 0; i < 3; i++) {
		struct aqbuf *buf = NULL;
		e = aq_alloc(aq, 4096, &buf);
		mondrian_play_log("alloc %u -> %d", i, (int)e);
		if (e != 0) {
			printf("MONDRIAN PLAY: alloc %d\n", (int)e);
			return 1;
		}
		buf->size = 4096;
		fill(buf);
		e = aq_enqueue(aq, buf, 0, NULL);
		printf("MONDRIAN PLAY: enqueue %u -> %d\n", i, (int)e);
		mondrian_play_log("enqueue %u -> %d", i, (int)e);
	}
	e = aq_start(aq, NULL);
	printf("MONDRIAN PLAY: start -> %d\n", (int)e);
	mondrian_play_log("aq_start -> %d", (int)e);
	if (e != 0) {
		return 1;
	}
	for (i = 0; i < 60; i++) {
		struct timespec ts = { 0, 50 * 1000 * 1000 };
		nanosleep(&ts, NULL);
	}
	if (aq_stop) {
		aq_stop(aq, 1);
	}
	printf("MONDRIAN PLAY: done\n");
	if (aq_dispose) {
		aq_dispose(aq, 1);
	}
	return 0;
}
