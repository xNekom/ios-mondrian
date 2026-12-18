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
#include <unistd.h>

typedef uint32_t AudioObjectID;
typedef int32_t OSStatus;
struct pa { uint32_t selector, scope, element; };
struct abuf { uint32_t channels, bytes; void *data; };
struct abl { uint32_t count; struct abuf b[8]; };

/*
 * play PATH: a RIFF/WAVE PCM16 file, resampled to 48000 and rendered by this
 * aggregate's own IOProc. The aggregate's master is the plug-in's Speaker,
 * which publishes 48000 Hz S16 stereo (tools/mondrian-hal/format_of()), so an
 * IOProc buffer is 4 bytes per frame whatever the file is: a 44.1 kHz sample
 * has to be resampled here, not handed over as it is.
 */
static int16_t *wav_pcm;                /* 48000 Hz, S16, L R interleaved */
static volatile uint32_t wav_frames, wav_pos, wav_peak;
static volatile int wav_on;
static volatile uint32_t ioproc_calls;

static uint16_t
wav_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t
wav_le32(const uint8_t *p)
{
	return (uint32_t)wav_le16(p) | (uint32_t)wav_le16(p + 2) << 16;
}

/* One IOProc buffer at 48000: S16 stereo, so four bytes per frame. */
static void
file_fill(struct abl *out)
{
	uint32_t i, f;

	for (i = 0; i < out->count && i < 8; i++) {
		int16_t *p = (int16_t *)out->b[i].data;
		uint32_t frames = out->b[i].bytes / 4;

		if (p == NULL) {
			continue;
		}
		for (f = 0; f < frames; f++) {
			int16_t l, r;
			int32_t al, ar;

			if (wav_pos >= wav_frames) {
				p[f * 2] = 0;
				p[f * 2 + 1] = 0;
				continue;
			}
			l = wav_pcm[wav_pos * 2];
			r = wav_pcm[wav_pos * 2 + 1];
			al = l < 0 ? -(int32_t)l : (int32_t)l;
			ar = r < 0 ? -(int32_t)r : (int32_t)r;
			if (al > (int32_t)wav_peak) {
				wav_peak = (uint32_t)al;
			}
			if (ar > (int32_t)wav_peak) {
				wav_peak = (uint32_t)ar;
			}
			p[f * 2] = l;
			p[f * 2 + 1] = r;
			wav_pos++;
		}
		if (wav_pos >= wav_frames) {
			wav_on = 0;
		}
	}
}

/*
 * Read one RIFF/WAVE PCM16 file (mono or stereo, any rate) into wav_pcm at
 * 48000 and log both frame counts: that pair is what says a 44.1 kHz file was
 * resampled here and not played fast. Anything else is refused with a line.
 */
static int
wav_load(const char *path)
{
	uint8_t hdr[12];
	uint32_t rate = 0, frames = 0, ch = 0, bits = 0, format = 0;
	int16_t *in = NULL;
	uint32_t i;
	long size = 0;
	int have_data = 0;
	FILE *f = fopen(path, "rb");

	if (f == NULL) {
		return -1;
	}
	if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) != 0 ||
	    memcmp(hdr + 8, "WAVE", 4) != 0) {
		goto bad;
	}
	while (fread(hdr, 1, 8, f) == 8) {
		size = (long)wav_le32(hdr + 4);
		if (memcmp(hdr, "fmt ", 4) == 0) {
			uint8_t fmt[16];

			if (size < 16 || fread(fmt, 1, 16, f) != 16) {
				goto bad;
			}
			format = wav_le16(fmt);
			ch = wav_le16(fmt + 2);
			rate = wav_le32(fmt + 4);
			bits = wav_le16(fmt + 14);
			if (fseek(f, size - 16, SEEK_CUR) != 0) {
				goto bad;
			}
		} else if (memcmp(hdr, "data", 4) == 0) {
			have_data = 1;
			break;
		} else if (fseek(f, size + (size & 1), SEEK_CUR) != 0) {
			goto bad;
		}
	}
	if (!have_data || format != 1 || bits != 16 || ch < 1 || ch > 2 ||
	    rate == 0 || size <= 0) {
		goto bad;
	}
	frames = (uint32_t)size / (ch * 2u);
	/* 60 s at the file's rate: a broken header must not ask for the heap. */
	if (frames == 0 || (uint64_t)frames > (uint64_t)rate * 60u) {
		goto bad;
	}
	in = malloc((size_t)frames * ch * 2u);
	if (in == NULL) {
		goto bad;
	}
	if (fread(in, 1, (size_t)frames * ch * 2u, f) !=
	    (size_t)frames * ch * 2u) {
		free(in);
		goto bad;
	}
	fclose(f);
	f = NULL;
	wav_frames = (uint32_t)((double)frames * 48000.0 / (double)rate);
	if (wav_frames == 0) {
		free(in);
		return -1;
	}
	free(wav_pcm);                          /* a repeated request */
	wav_pcm = malloc((size_t)wav_frames * 4u);      /* S16 stereo */
	if (wav_pcm == NULL) {
		free(in);
		return -1;
	}
	{
		double step = (double)rate / 48000.0;

		for (i = 0; i < wav_frames; i++) {
			double src = (double)i * step;
			uint32_t i0, i1;
			double frac;
			int32_t l, r;

			if (src >= (double)frames - 1.0) {
				src = (double)frames - 1.0;
			}
			i0 = (uint32_t)src;
			frac = src - (double)i0;
			i1 = i0 + 1 < frames ? i0 + 1 : i0;
			l = (int32_t)((double)in[i0 * ch] * (1.0 - frac) +
			    (double)in[i1 * ch] * frac);
			r = ch == 2 ?
			    (int32_t)((double)in[i0 * ch + 1] * (1.0 - frac) +
			    (double)in[i1 * ch + 1] * frac) : l;
			if (l < -32768) {
				l = -32768;
			}
			if (l > 32767) {
				l = 32767;
			}
			if (r < -32768) {
				r = -32768;
			}
			if (r > 32767) {
				r = 32767;
			}
			wav_pcm[i * 2] = (int16_t)l;
			wav_pcm[i * 2 + 1] = (int16_t)r;
		}
	}
	free(in);
	printf("MONDRIAN AGG: wav %u Hz %u ch %u bit, %u frames -> %u at 48000\n",
	    (unsigned)rate, (unsigned)ch, (unsigned)bits, (unsigned)frames,
	    (unsigned)wav_frames);
	return 0;
bad:
	if (f != NULL) {
		fclose(f);
	}
	return -1;
}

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

static long
ms_since(const struct timespec *t0)
{
	struct timespec t1;

	(void)clock_gettime(CLOCK_MONOTONIC, &t1);
	return (long)((t1.tv_sec - t0->tv_sec) * 1000 +
	    (t1.tv_nsec - t0->tv_nsec) / 1000000);
}

static OSStatus
ioproc(AudioObjectID dev, const void *now, const void *in, const void *in_time,
    struct abl *out, const void *out_time, void *user)
{
	uint32_t i, k;

	(void)dev; (void)now; (void)in; (void)in_time; (void)out_time; (void)user;
	if (out == NULL) {
		return 0;
	}
	__atomic_fetch_add(&ioproc_calls, 1, __ATOMIC_RELAXED);
	if (wav_on) {
		file_fill(out);
		return 0;
	}
	for (i = 0; i < out->count && i < 8; i++) {
		int16_t *p = (int16_t *)out->b[i].data;
		uint32_t frames = out->b[i].bytes / 2;

		for (k = 0; k < frames; k++) {
			/*
			 * Idle is silence. The 1 kHz test tone that used to live
			 * here played at every boot whenever the bridge was not
			 * rendering a request, and on 2026-12-12 it was audible
			 * often enough that the phone had to be stopped by hand.
			 * The ring's own `tdm tone` and `tdm pcm test` are the
			 * loud bring-up paths now.
			 */
			p[k] = 0;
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

	/*
	 * play PATH: the file is rendered by the aggregate's own IOProc, the only
	 * transport measured to play on this port. The uid is a second aggregate,
	 * so a held one spawned by the UI hook keeps its own; the process exits
	 * when the file ends, and that is what releases the device it created.
	 */
	const char *play_path = argc > 2 && strcmp(argv[1], "play") == 0 ?
	    argv[2] : NULL;
	struct timespec play_t0;

	(void)clock_gettime(CLOCK_MONOTONIC, &play_t0);

	/*
	 * The UI hook spawns the aggregate path with "hold" 25 s into SpringBoard,
	 * and that is the one spawn that always happens: the run watcher can be
	 * blocked in a probe while the lock screen is up. When that path carries
	 * this binary, "hold" means play the sample once and exit, so the file
	 * proof does not need the watcher.
	 */
	if (play_path == NULL && argc > 1 && strcmp(argv[1], "hold") == 0 &&
	    access("/private/var/vm/mondrian-sample.wav", R_OK) == 0) {
		play_path = "/private/var/vm/mondrian-sample.wav";
	}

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
	/*
	 * Non-private, like the tone/hold client: a private aggregate created by
	 * this process still answered AudioDeviceStart with 'nobj' (1852797029) in
	 * the 2026-12-10 A/B, while the non-private hold aggregate starts. The
	 * file player therefore runs with `mondrianaudio=0` (no hold) so its own
	 * aggregate is the only one; it sets dOut/sOut and exits when the file ends.
	 */
	int private = 0;
	CFNumberRef priv = CFNumberCreate(NULL, kCFNumberSInt32Type, &private);

	keys[0] = cfstr("name");
	vals[0] = cfstr("Mondrian Aggregate");
	keys[1] = cfstr("uid");
	/*
	 * The same UID as the tone/hold client: `com.mondrian.aggregate.play`
	 * created an aggregate whose AudioDeviceStart answered 'nobj' on
	 * 2026-12-10, while this one starts. The hook spawns this binary with
	 * "hold" and the file fallback above makes it the player, so there is no
	 * second aggregate to collide with.
	 */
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
	{
		struct pa dp = { DEFAULT_OUT, GLOBAL, 0 };
		struct pa sp = { FOURCC('s', 'O', 'u', 't'), GLOBAL, 0 };
		uint32_t d = 0, s = 0, ds = sizeof(d), ss = sizeof(s);

		(void)get(SYS, &dp, 0, NULL, &ds, &d);
		(void)get(SYS, &sp, 0, NULL, &ss, &s);
		printf("MONDRIAN AGG: read back dOut %u sOut %u (want %u)\n",
		    (unsigned)d, (unsigned)s, (unsigned)agg);
		fflush(stdout);
	}
	dump_devices(get_size, get);

	/*
	 * Does the default stay on the aggregate? The set returns noErr and the
	 * next reader still sees the Actuator, so watch it: read both system
	 * properties every 5 s for the first 40 s, print what the system really
	 * holds, and re-set whatever moved. That separates "the set never took"
	 * from "something reset it afterwards".
	 */
	if (hold && access("/private/var/vm/mondrian-sound-bridge", F_OK) != 0) {
		int i;

		for (i = 0; i < 8; i++) {
			struct pa dp = { DEFAULT_OUT, GLOBAL, 0 };
			struct pa sp = { FOURCC('s', 'O', 'u', 't'), GLOBAL, 0 };
			uint32_t d = 0, s = 0, ds = sizeof(d), ss = sizeof(s);
			OSStatus e1 = get(SYS, &dp, 0, NULL, &ds, &d);
			OSStatus e2 = get(SYS, &sp, 0, NULL, &ss, &s);

			printf("MONDRIAN AGG: t%ds dOut %d -> %u sOut %d -> %u\n",
			    i * 5, (int)e1, (unsigned)d, (int)e2, (unsigned)s);
			if (e1 == 0 && d != agg) {
				printf("MONDRIAN AGG: dOut reset -> %d\n",
				    (int)set(SYS, &dp, 0, NULL, sizeof(agg), &agg));
			}
			if (e2 == 0 && s != agg) {
				printf("MONDRIAN AGG: sOut reset -> %d\n",
				    (int)set(SYS, &sp, 0, NULL, sizeof(agg), &agg));
			}
			fflush(stdout);
			if (i < 7) {
				struct timespec ts = { 5, 0 };

				nanosleep(&ts, NULL);
			}
		}
	}

	/*
	 * play PATH: fetch the file, render it through this aggregate's own
	 * IOProc and exit. The aggregate's master is the plug-in Speaker, so the
	 * IOProc is fed 48000 Hz S16 stereo and wav_load has already resampled to
	 * that; a 44.1 kHz file handed over as it is would play 8.8 % fast.
	 */
	if (play_path != NULL) {
		void *proc = NULL;

		printf("MONDRIAN AGG: play %s\n", play_path);
		fflush(stdout);
		if (wav_load(play_path) != 0) {
			printf("MONDRIAN AGG: play: no PCM16 RIFF/WAVE at %s\n",
			    play_path);
			fflush(stdout);
			return 1;
		}
		wav_pos = 0;
		wav_peak = 0;
		wav_on = 1;             /* before the start: the first buffer is PCM */
		e = mk(agg, ioproc, NULL, &proc);
		printf("MONDRIAN AGG: ioproc -> %d %p\n", (int)e, proc);
		fflush(stdout);
		if (e == 0 && proc != NULL) {
			e = start(agg, proc);
			printf("MONDRIAN AGG: start -> %d (+%ld ms)\n",
			    (int)e, ms_since(&play_t0));
			fflush(stdout);
		}
		if (e == 0) {
			int first = 0;

			while (wav_on && wav_pos < wav_frames) {
				struct timespec ts = { 0, 20 * 1000 * 1000 };

				if (!first && wav_pos > 0) {
					first = 1;
					printf("MONDRIAN AGG: first frames (+%ld ms)\n",
					    ms_since(&play_t0));
					fflush(stdout);
				}
				nanosleep(&ts, NULL);
			}
			wav_on = 0;
			printf("MONDRIAN AGG: played %u frames, peak %u (+%ld ms)\n",
			    (unsigned)wav_pos, (unsigned)wav_peak,
			    ms_since(&play_t0));
			fflush(stdout);
			if (stop != NULL) {
				printf("MONDRIAN AGG: stop -> %d\n",
				    (int)stop(agg, proc));
			}
		}
		if (rm != NULL && proc != NULL) {
			rm(agg, proc);
		}
		return e == 0 ? 0 : 1;
	}
	if (hold || !tone) {
		printf("MONDRIAN AGG: holding aggregate %u\n", (unsigned)agg);
		fflush(stdout);
		/*
		 * Keep the aggregate and default output alive without starting an
		 * IOProc on silence. Measured 2026-12-18: the process still spun
		 * its internal audio threads at ~52% of one core even with this
		 * pause() path, so the hook now spawns it only when
		 * /private/var/vm/mondrian-audio-hold exists; the bring-up bridge
		 * runs only when /private/var/vm/mondrian-sound-bridge exists.
		 */
		if (access("/private/var/vm/mondrian-sound-bridge", F_OK) != 0) {
			for (;;) {
				(void)pause();
			}
		}
		/*
		 * Autonomous system-sound probe: with the marker present, report the
		 * default output the system sees and play one AudioToolbox system
		 * sound, so the ring shows whether a client other than this one
		 * reaches the plug-in (docs/MONDIAN_AUDIO.md).
		 */
		if (access("/private/var/vm/mondrian-syssound", R_OK) == 0) {
			struct pa dp = { DEFAULT_OUT, GLOBAL, 0 };
			uint32_t def = 0, dsz = sizeof(def);
			void *at = dlopen("/System/Library/Frameworks/"
			    "AudioToolbox.framework/AudioToolbox", RTLD_LAZY);
			void (*snd)(uint32_t) = at != NULL ?
			    (void (*)(uint32_t))dlsym(at,
			    "AudioServicesPlaySystemSound") : NULL;

			if (get != NULL &&
			    get(SYS, &dp, 0, NULL, &dsz, &def) == 0) {
				printf("MONDRIAN AGG: default output %u\n",
				    (unsigned)def);
			}
			if (snd != NULL) {
				snd(1104);      /* Tock */
				printf("MONDRIAN AGG: system sound 1104 sent\n");
			} else {
				printf("MONDRIAN AGG: AudioToolbox missing\n");
			}
			fflush(stdout);
		}
		/*
		 * The bridge's player half: keep this aggregate's IOProc running on
		 * silence and render a WAV whenever a path appears in
		 * /private/var/vm/mondrian-sound-req. One device and one IOProc, so
		 * a system sound costs a file write instead of a process. A request
		 * that arrives while a sound is still playing is retried on the
		 * next tick, because wav_pcm is swapped and the audio thread reads
		 * it.
		 */
		{
			void *proc = NULL;
			char req[160] = "";
			uint32_t calls = 0;
			OSStatus me = mk != NULL ? mk(agg, ioproc, NULL, &proc) : -1;
			OSStatus se = (me == 0 && start != NULL) ? start(agg, proc) : me;

			printf("MONDRIAN AGG: bridge ioproc %d start %d proc %p\n",
			    (int)me, (int)se, proc);
			fflush(stdout);
			/*
			 * Prime: a request left by the previous boot is not a sound.
			 * Without this the bridge replays the last file once per
			 * start, which is how a stale tone-c kept sounding.
			 */
			{
				FILE *pf = fopen("/private/var/tmp/mondrian-sound-req",
				    "r");

				if (pf != NULL) {
					if (fgets(req, sizeof(req), pf) != NULL) {
						size_t n = strlen(req);

						while (n > 0 && (req[n - 1] == '\n' ||
						    req[n - 1] == '\r')) {
							req[--n] = '\0';
						}
					}
					fclose(pf);
				}
			}
			for (;;) {
				char line[160] = "";
				struct timespec ts = { 0, 50 * 1000 * 1000 };
				FILE *sf = fopen("/private/var/tmp/mondrian-sound-req",
				    "r");

				if (sf != NULL) {
					if (fgets(line, sizeof(line), sf) != NULL) {
						size_t n = strlen(line);

						while (n > 0 && (line[n - 1] == '\n' ||
						    line[n - 1] == '\r')) {
							line[--n] = '\0';
						}
					}
					fclose(sf);
				}
				if (line[0] != '\0' && strcmp(line, req) != 0 &&
				    !wav_on) {
					strlcpy(req, line, sizeof(req));
					if (wav_load(req) == 0) {
						wav_pos = 0;
						wav_peak = 0;
						wav_on = 1;
						printf("MONDRIAN AGG: sound %s\n", req);
					} else {
						printf("MONDRIAN AGG: sound %s: not a WAV\n",
						    req);
					}
					fflush(stdout);
				}
				nanosleep(&ts, NULL);
				if (++calls % 40 == 0) {
					printf("MONDRIAN AGG: ioproc calls %u\n",
					    (unsigned)__atomic_load_n(&ioproc_calls,
					    __ATOMIC_RELAXED));
					fflush(stdout);
				}
			}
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
