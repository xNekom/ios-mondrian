/*
 * Injected into mediaserverd by patch 0512 (`mondrianmsguard=1`).
 *
 * CoreAudio's global kAudioHardwarePropertyDevices list is empty on this
 * port, but the Mondrian HAL plug-in is registered and exposes its four
 * devices through kAudioPlugInPropertyDeviceList. Measured 2026-11-28: the
 * default output can be set directly by AudioObjectID even though the list
 * is empty (AudioObjectSetPropertyData -> 0, default 50 -> 41). This thread
 * discovers the Speaker's ID the same way a diagnostic probe did and sets
 * it as the default output, so an app that plays sound reaches the kernel
 * node instead of Null_Device.
 *
 * CoreFoundation only at constructor time (Foundation aborts this early);
 * the work runs on a detached pthread after a short delay. Log to the console
 * ring through printf: mediaserverd's own files are sandboxed.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

typedef uint32_t AudioObjectID;
typedef int32_t OSStatus;
struct audio_property_address {
	uint32_t selector, scope, element;
};
#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
    ((uint32_t)(c) << 8) | (uint32_t)(d))
#define kAudioObjectSystemObject             ((AudioObjectID)1)
#define kAudioHardwarePropertyDevices        FOURCC('d', 'e', 'v', '#')
#define kAudioHardwarePropertyDefaultOutputDevice FOURCC('d', 'O', 'u', 't')
#define kAudioObjectPropertyScopeGlobal      FOURCC('g', 'l', 'o', 'b')
#define kAudioObjectPropertyOwnedObjects     FOURCC('o', 'w', 'n', 'd')
#define kAudioObjectPropertyName             FOURCC('l', 'n', 'a', 'm')
#define kAudioDevicePropertyDeviceUID        FOURCC('u', 'i', 'd', ' ')
#define PLUG_BUNDLE_ID                       "app.mondrian.audio.hal"

typedef OSStatus (*get_size_fn)(AudioObjectID,
    const struct audio_property_address *, uint32_t, const void *, uint32_t *);
typedef OSStatus (*get_data_fn)(AudioObjectID,
    const struct audio_property_address *, uint32_t, const void *, uint32_t *,
    void *);
typedef OSStatus (*set_data_fn)(AudioObjectID,
    const struct audio_property_address *, uint32_t, const void *, uint32_t,
    const void *);
static get_size_fn get_size;
static get_data_fn get_data;
static set_data_fn set_data;

/*
 * mediaserverd leaves with status 0 about twice a second on this port (219
 * `xpcproxy` exits in 112 s, measured 2026-12-02), so it is a clean exit and
 * not a crash. Name the caller: `dladdr` gives the image and offset of each
 * frame even when the code lives in the dyld shared cache, and the offset
 * survives ASLR.
 */
static void
mondrian_exit_log(int code)
{
	void *frames[8];
	int n = backtrace(frames, 8), i;

	syslog(LOG_NOTICE, "MONDRIAN ROUTE: exit(%d) with %d frames", code, n);
	for (i = 1; i < n; i++) {
		Dl_info info;

		if (dladdr(frames[i], &info) != 0 && info.dli_fname != NULL) {
			syslog(LOG_NOTICE,
			    "MONDRIAN ROUTE: exit frame %d %s+0x%lx %s", i,
			    info.dli_fname,
			    (unsigned long)((char *)frames[i] -
			    (char *)info.dli_fbase),
			    info.dli_sname != NULL ? info.dli_sname : "");
		}
	}
	_exit(code);
}

__attribute__((used)) static struct {
	const void *replacement;
	const void *replacee;
} mondrian_interpose_exit __attribute__((section("__DATA,__interpose"))) = {
	(const void *)mondrian_exit_log, (const void *)exit
};

/* 0546: ask on the main runloop, 30 s in, rather than from an early pthread. */static void
mondrian_runloop_query(CFRunLoopTimerRef timer, void *context)
{
	struct audio_property_address devs = {
		kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0
	};
	struct audio_property_address owned = {
		kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, 0
	};
	uint32_t ndev = 0, nowned = 0;
	OSStatus e1, e2;

	(void)timer;
	(void)context;
	if (get_size == NULL) {
		void *handle = dlopen(
		    "/System/Library/Frameworks/CoreAudio.framework/CoreAudio",
		    RTLD_LAZY);

		get_size = (get_size_fn)dlsym(handle != NULL ? handle :
		    RTLD_DEFAULT, "AudioObjectGetPropertyDataSize");
	}
	if (get_size == NULL) {
		printf("MONDRIAN ROUTE: main query has no size symbol\n");
		return;
	}
	e1 = get_size(kAudioObjectSystemObject, &devs, 0, NULL, &ndev);
	e2 = get_size(kAudioObjectSystemObject, &owned, 0, NULL, &nowned);
	printf("MONDRIAN ROUTE: main dev#=%u err=%d owned=%u err=%d\n",
	    (unsigned)ndev, (int)e1, (unsigned)nowned, (int)e2);
}

static void
mondrian_schedule_main_query(void)
{
	CFRunLoopTimerContext context = {0, NULL, NULL, NULL, NULL};
	CFRunLoopTimerRef timer = CFRunLoopTimerCreate(kCFAllocatorDefault,
	    CFAbsoluteTimeGetCurrent() + 30.0, 0, 0, 0,
	    mondrian_runloop_query, &context);

	if (timer != NULL) {
		CFRunLoopAddTimer(CFRunLoopGetMain(), timer,
		    kCFRunLoopDefaultMode);
		CFRelease(timer);
	}
	printf("MONDRIAN ROUTE: main timer scheduled\n");
}

static uint32_t
find_speaker(void)
{
	struct audio_property_address owned = {
		kAudioObjectPropertyOwnedObjects,
		kAudioObjectPropertyScopeGlobal, 0
	};
	struct audio_property_address devlist = {
		kAudioHardwarePropertyDevices,
		kAudioObjectPropertyScopeGlobal, 0
	};
	struct audio_property_address nameaddr = {
		kAudioObjectPropertyName,
		kAudioObjectPropertyScopeGlobal, 0
	};
	struct audio_property_address uidaddr = {
		kAudioDevicePropertyDeviceUID,
		kAudioObjectPropertyScopeGlobal, 0
	};
	uint32_t size = 0, i, j;
	AudioObjectID *plugins, *devices;
	OSStatus err;

	if (get_size(kAudioObjectSystemObject, &owned, 0, NULL, &size) != 0 ||
	    size == 0)
		return 0;
	plugins = malloc(size);
	if (plugins == NULL)
		return 0;
	err = get_data(kAudioObjectSystemObject, &owned, 0, NULL, &size, plugins);
	if (err != 0) {
		free(plugins);
		return 0;
	}
	for (i = 0; i < size / sizeof(*plugins); i++) {
		CFStringRef name = NULL;
		char buf[128];

		uint32_t ns = sizeof(name);
		if (get_data(plugins[i], &nameaddr, 0, NULL, &ns, &name) != 0 ||
		    name == NULL)
			continue;
		buf[0] = 0;
		CFStringGetCString(name, buf, sizeof(buf), kCFStringEncodingUTF8);
		if (strcmp(buf, PLUG_BUNDLE_ID) != 0)
			continue;
		printf("MONDRIAN ROUTE: plugin %u found\n", (unsigned)plugins[i]);
		ns = 0;
		if (get_size(plugins[i], &devlist, 0, NULL, &ns) != 0 || ns == 0)
			break;
		devices = malloc(ns);
		if (devices == NULL)
			break;
		err = get_data(plugins[i], &devlist, 0, NULL, &ns, devices);
		if (err == 0) {
			for (j = 0; j < ns / sizeof(*devices); j++) {
				CFStringRef uid = NULL;
				char u[64];

				uint32_t us = sizeof(uid);
				if (get_data(devices[j], &uidaddr, 0, NULL, &us,
				    &uid) != 0 || uid == NULL)
					continue;
				u[0] = 0;
				CFStringGetCString(uid, u, sizeof(u),
				    kCFStringEncodingUTF8);
				printf("MONDRIAN ROUTE: device %u uid %s\n",
				    (unsigned)devices[j], u);
				if (strcmp(u, "Speaker") == 0) {
					AudioObjectID found = devices[j];

					free(devices);
					free(plugins);
					return found;
				}
			}
		}
		free(devices);
		break;
	}
	free(plugins);
	return 0;
}

/*
 * The aggregate, built where the session lives. A plug-in device has no I/O
 * context of its own on this port (CreateIOProcID answers 'unop'), while an
 * aggregate over it accepts an IOProc and reaches the node; an aggregate made
 * by the media client dies with that client (measured 2026-12-02). Built from
 * inside mediaserverd it belongs to the process that owns the audio session,
 * which is the piece a system client needs.
 */
static AudioObjectID
make_aggregate(void *handle, AudioObjectID speaker)
{
	typedef OSStatus (*create_fn)(CFDictionaryRef, AudioObjectID *);
	create_fn create = handle != NULL ?
	    (create_fn)dlsym(handle, "AudioHardwareCreateAggregateDevice") : NULL;
	int zero = 0;
	CFStringRef name, uid, master, clock, sub[1];
	CFArrayRef subdevices;
	CFNumberRef priv;
	const void *keys[6], *vals[6];
	CFDictionaryRef desc;
	AudioObjectID agg = 0;
	OSStatus e;

	(void)speaker;
	if (create == NULL) {
		printf("MONDRIAN ROUTE: no AudioHardwareCreateAggregateDevice\n");
		return 0;
	}
	name = CFStringCreateWithCString(NULL, "com.mondrian.aggregate",
	    kCFStringEncodingUTF8);
	uid = CFStringCreateWithCString(NULL, "com.mondrian.aggregate",
	    kCFStringEncodingUTF8);
	master = CFStringCreateWithCString(NULL, "Speaker", kCFStringEncodingUTF8);
	clock = CFStringCreateWithCString(NULL, "Speaker", kCFStringEncodingUTF8);
	sub[0] = CFStringCreateWithCString(NULL, "Speaker", kCFStringEncodingUTF8);
	subdevices = CFArrayCreate(NULL, (const void **)sub, 1,
	    &kCFTypeArrayCallBacks);
	priv = CFNumberCreate(NULL, kCFNumberIntType, &zero);
	keys[0] = CFSTR("name");      vals[0] = name;
	keys[1] = CFSTR("uid");       vals[1] = uid;
	keys[2] = CFSTR("private");   vals[2] = priv;
	keys[3] = CFSTR("master");    vals[3] = master;
	keys[4] = CFSTR("clock");     vals[4] = clock;
	keys[5] = CFSTR("subdevices"); vals[5] = subdevices;
	desc = CFDictionaryCreate(NULL, keys, vals, 6,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (desc == NULL) {
		printf("MONDRIAN ROUTE: no description\n");
		return 0;
	}
	e = create(desc, &agg);
	printf("MONDRIAN ROUTE: aggregate create -> %d agg=%u\n", (int)e,
	    (unsigned)agg);
	CFRelease(desc);
	return agg;
}

static void *
mondrian_route_thread(void *unused)
{
	struct audio_property_address def = {
		kAudioHardwarePropertyDefaultOutputDevice,
		kAudioObjectPropertyScopeGlobal, 0
	};
	void *handle;
	uint32_t speaker, agg = 0, current = 0, size = sizeof(current);
	OSStatus err;
	unsigned try;

	(void)unused;
	handle = dlopen("/System/Library/Frameworks/CoreAudio.framework/CoreAudio",
	    RTLD_LAZY);
	if (handle == NULL)
		handle = dlopen("/usr/lib/libAudioObject.dylib", RTLD_LAZY);
	get_size = (get_size_fn)dlsym(handle != NULL ? handle : RTLD_DEFAULT,
	    "AudioObjectGetPropertyDataSize");
	get_data = (get_data_fn)dlsym(handle != NULL ? handle : RTLD_DEFAULT,
	    "AudioObjectGetPropertyData");
	set_data = (set_data_fn)dlsym(handle != NULL ? handle : RTLD_DEFAULT,
	    "AudioObjectSetPropertyData");
	printf("MONDRIAN ROUTE: thread start dlopen=%d syms=%d%d%d\n",
	    handle != NULL, get_size != NULL, get_data != NULL, set_data != NULL);
	if (get_size == NULL || get_data == NULL || set_data == NULL)
		return NULL;
	sleep(25);
	/*
	 * The plug-in's object ids are assigned in registration order; every
	 * probe so far names the Speaker as 41, and discovery from this pthread
	 * has answered 0, so a failed lookup falls back to that id.
	 */
	speaker = find_speaker();
	printf("MONDRIAN ROUTE: speaker=%u\n", (unsigned)speaker);
	if (speaker == 0)
		speaker = 41;
	agg = make_aggregate(handle, speaker);
	if (agg == 0)
		return NULL;
	for (try = 0; try < 120; try++) {
		current = 0;
		size = sizeof(current);
		err = get_data(kAudioObjectSystemObject, &def, 0, NULL, &size,
		    &current);
		if (err != 0 || current != agg) {
			err = set_data(kAudioObjectSystemObject, &def, 0, NULL,
			    sizeof(agg), &agg);
			printf("MONDRIAN ROUTE: set default %u -> %d (was %u)\n",
			    (unsigned)agg, (int)err, (unsigned)current);
		}
		sleep(5);
	}
	return NULL;
}

__attribute__((constructor))
static void
mondrian_route_init(void)
{
	pthread_t thread;
	int r;

	/*
	 * VirtualAudio is the routing layer iOS clients need (a plug-in device has
	 * no I/O context of its own). The root tweaks parked it in HAL.disabled
	 * because with no output device it killed the server; the node exists
	 * now. This runs as mediaserverd, the process that scans the directory,
	 * and before its HAL is up: a rename, whose result the ring records.
	 */
	errno = 0;
	r = rename("/Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin",
	    "/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin");
	syslog(LOG_NOTICE, "MONDRIAN ROUTE: load pid %d vad rename -> %d errno %d",
	    (int)getpid(), r, errno);
	if (pthread_create(&thread, NULL, mondrian_route_thread, NULL) == 0)
		pthread_detach(thread);
	mondrian_schedule_main_query();
}
