/*
 * The picture bridge, alone.
 *
 * On this port a layer's CGImage does not cross to the window server: the
 * server creates a surface of the picture's size and leaves it without colour
 * (docs/COREANIMATION_GLES.md). A layer whose `contents` is a filled IOSurface
 * draws, so every process that draws a picture needs this one hook.
 *
 * It is a separate dylib from tools/mondrian-ui-hook.m on purpose. That file
 * carries sixteen dyld interposers (IORegistry, sandbox, TCC, the Objective-C
 * throw path, libc++'s filesystem), and the kernel injects it for the services
 * that need them. An app needs none of that: it needs setContents: and a
 * surface, so this file is the whole of what an app receives and there is
 * nothing left in it that can change how the app behaves.
 *
 * Two measurements shape the conversion, both from the ring:
 *
 * 1. A picture can carry four real bytes a pixel under a colour space that says
 *    "monochrome" -- the Airplane Mode knob is 129x129, 8 bits a component, 32
 *    bits a pixel, 544 a row, model 1. CoreGraphics draws those bytes through
 *    the label, so the copy is labelled RGB before it is drawn
 *    (`mondrian_wall_relabel` in tools/mondrian-ui-hook.m is the same repair
 *    for the wallpaper). Without it the surface holds the picture's bytes read
 *    as one component and the layer draws nothing or a smear.
 *
 * 2. CoreAnimation asks for the same picture again on every layout and state
 *    change: one boot made 1011 surfaces, and the ten-a-second 129x129 knob was
 *    a new surface each time. Each conversion is a CoreGraphics draw plus a GPU
 *    buffer in backboardd, so the arena ran out of IOVAs and began refusing
 *    (`MondrianGPU: gem_new 0x700000 refused` right next to the switch). Small
 *    pictures (<= 1 MiB) are therefore kept per CGImage, which is exact because
 *    the cache holds a reference to the image itself.
 *
 * Build: tools/build-mondrian-layer-bridge.sh [out/gpu/mondrian-layer-bridge.dylib]
 * A/B:   /private/var/vm/mondrian-layercsurf-off (existence keeps the CGImage)
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOSurface/IOSurfaceRef.h>
#include <ImageIO/ImageIO.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <dlfcn.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define BRIDGE_CACHE	8
#define BRIDGE_CACHE_MAX (1024u * 1024u)

static int bridge_console = -1;
static unsigned bridge_made;
static unsigned bridge_hits;
static unsigned bridge_empty;
static bool bridge_log_started;
static long long bridge_dbg_load_us;

static long long
bridge_now_us(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000000LL + (long long)tv.tv_usec;
}

static void bridge_snapshot_hooks(void);
static void bridge_fbs_hooks(void);
static void bridge_switcher_live_fix(void);
static void bridge_switcher_view_hooks(void);
static void bridge_schedule_switcher_walk(void);
static void bridge_chain_line(const char *what);
static void bridge_chain_dump(const char *tag, CGImageRef image);
static void bridge_capture_check(void);
static void bridge_app_snapshot_watch(void);
static void bridge_app_snapshot_tick(void);
static CGImageRef bridge_card_replace(id layer, CGImageRef image);
static CGImageRef bridge_prewarm_lookup(const char *bid, time_t mtime);
static void bridge_prewarm_step(void);

/* Prefix for a dump made from a named checkpoint, so a picture converted from
 * the cache can be told from one converted on its way to a layer. */
static const char *bridge_dump_tag;

/*
 * The pictures apps made for themselves, by bundle id. The switcher can hold a
 * card per display item, and a display item names its app; joining by bundle
 * id is what keeps one app's picture out of another app's card. The last
 * picture is the fallback for a card whose view chain names no bundle id.
 */
#define BRIDGE_SNAP_SLOTS 8
static struct {
	char bid[96];
	CGImageRef image;
	time_t mtime;
} bridge_app_snaps[BRIDGE_SNAP_SLOTS];
static unsigned bridge_app_snap_next;

/*
 * The cards' filled slots, one per (source, size). The switcher's strip draws every card from
 * its own app image, so a single slot rescales the whole strip on each pass; eight slots keep
 * them (measured 2026-12-09: the strip is the switcher's cost). The cap is 24 MiB of pixels,
 * and `mondrian-card-cache-off` brings back the single slot for an A/B in one boot.
 */
#define BRIDGE_CARD_SLOTS 8
#define BRIDGE_CARD_BYTES (64u * 1024u * 1024u)
static struct {
	CGImageRef src;
	CGImageRef scaled;
	size_t w, h;
	unsigned long used;
} bridge_card_slots[BRIDGE_CARD_SLOTS];
static unsigned long bridge_card_clock;

/*
 * A second channel for the dump.
 *
 * Console writes from an app do not reach the kernel ring on this port: the
 * bridge's own `loaded in ...` line never appears for Spotlight, yet Spotlight
 * creates its surfaces (`MONDRIAN SURF: Spotlight create ... keys 6`), so the
 * dylib runs and its console output is dropped. A dump therefore goes to a file
 * the host can pull with `rf`, and -- until an app proves it can write there --
 * to the console as well.
 */
static void
bridge_dump_write(const char *line)
{
	int fd;
	int32_t pid = (int32_t)getpid();
	char path[160];

	snprintf(path, sizeof(path),
	    "/private/var/mobile/Library/Preferences/mondrian-appdeep-%d.log",
	    (int)pid);
	if (!bridge_log_started) {
		fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		if (fd >= 0) {
			close(fd);
			bridge_log_started = true;
		}
	}
	if (!bridge_log_started) {
		return;
	}
	fd = open(path, O_WRONLY | O_APPEND, 0666);
	if (fd < 0) {
		return;
	}
	(void)write(fd, line, strlen(line));
	close(fd);
}

/*
 * One line per load, appended to a file shared by every process: the only way
 * to tell "the dylib is not in Spotlight" from "it is, and its console output
 * is dropped" and from "its sandbox refuses the write". The dump below uses a
 * file per pid, so a process that never writes one is invisible without this.
 */
static void
bridge_alive(const char *what)
{
	static bool wrote;
	char line[160];
	int fd;

	snprintf(line, sizeof(line), "%s pid %d: %s\n",
	    getprogname() != NULL ? getprogname() : "?", (int)getpid(), what);
	fd = open("/private/var/mobile/Library/Preferences/"
	    "mondrian-bridge-alive.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd < 0) {
		return;
	}
	(void)write(fd, line, strlen(line));
	close(fd);
	wrote = true;
	(void)wrote;
}

static void (*bridge_original)(id, SEL, id);

/*
 * One surface per picture, kept while the picture is alive. `image` is owned by
 * the entry, so a stale pointer cannot alias a different CGImage: the address
 * stays that picture's until the entry is released.
 */
static struct {
	CGImageRef image;
	IOSurfaceRef surface;
} bridge_cache[BRIDGE_CACHE];
static unsigned bridge_cache_next;

static int
bridge_file_on(const char *path)
{
	int fd = open(path, O_RDONLY);

	if (fd < 0) {
		return 0;
	}
	(void)close(fd);
	return 1;
}

/* The first byte of a marker, or -1. The snapshot marker doubles as a mode:
 * "1" arms the cache hooks, "2" also asks the layer dump. A separate file for
 * the mode was not visible to SpringBoard (measured 2026-11-22), while the
 * marker this dylib already reads was. */
static int
bridge_file_byte(const char *path)
{
	char c;
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0) {
		return -1;
	}
	n = read(fd, &c, 1);
	(void)close(fd);
	return n == 1 ? (unsigned char)c : -1;
}

/*
 * The A/B is a file, and setContents: runs thousands of times a boot, so the
 * answer is remembered for a second: the marker is not expected to change
 * inside one frame, and one open() per picture is already too many.
 */
static int
bridge_off(void)
{
	static unsigned long long looked;
	static int off;
	struct timeval now;

	(void)gettimeofday(&now, NULL);
	if (looked == 0 ||
	    (unsigned long long)now.tv_sec * 1000000ull + (unsigned)now.tv_usec -
	    looked > 1000000ull) {
		looked = (unsigned long long)now.tv_sec * 1000000ull +
		    (unsigned)now.tv_usec;
		off = bridge_file_on("/private/var/vm/mondrian-layercsurf-off");
	}
	return off;
}

static void
bridge_say(const char *line)
{
	if (bridge_console >= 0) {
		(void)write(bridge_console, line, strlen(line));
	}
}

/*
 * The Settings > Bluetooth switch does not follow a drag that toggles every
 * other UISwitch in the same app (docs/UI_PERFORMANCE.md). The ring cannot say
 * whether the gesture reaches UIControl's action dispatch, so this logs the
 * action and its target. It runs in every app the bridge enters, so it is armed
 * by a marker file: echo > /private/var/vm/bridge-switch-probe, relaunch the
 * app, then drag the switch.
 */
static BOOL (*bridge_switch_orig)(id, SEL, SEL, id, id);

static BOOL
bridge_switch_send(id self, SEL cmd, SEL action, id target, id event)
{
	char line[200];

	snprintf(line, sizeof(line),
	    "MONDRIAN BRIDGE[%d]: switch action %s -> %s\n", getpid(),
	    action != NULL ? sel_getName(action) : "(null)",
	    target != NULL ? object_getClassName(target) : "(nil)");
	bridge_say(line);
	return bridge_switch_orig(self, cmd, action, target, event);
}

/*
 * The picture under a label that does not describe it: four real bytes a pixel
 * declared as one component. Only the label changes, and only when there are
 * four bytes a pixel to keep -- a true 8-bit grey picture has `bytesPerRow`
 * below `width * 4` and is left alone.
 */
static CGImageRef
bridge_drawable(CGImageRef image)
{
	CGColorSpaceRef space = CGImageGetColorSpace(image);
	CGDataProviderRef source;
	CFDataRef data;
	CGDataProviderRef provider;
	CGColorSpaceRef rgb;
	CGImageRef copy = NULL;
	CGColorSpaceModel model;

	if (space == NULL || CGImageGetBitsPerComponent(image) != 8 ||
	    CGImageGetBitsPerPixel(image) < 24 ||
	    CGImageGetBytesPerRow(image) < CGImageGetWidth(image) * 4) {
		return NULL;
	}
	model = CGColorSpaceGetModel(space);
	if (model == kCGColorSpaceModelRGB || model == kCGColorSpaceModelCMYK) {
		return NULL;
	}
	/*
	 * Rebuilt, not CGImageCreateCopyWithColorSpace: that one requires the new
	 * colour space to have the same number of components as the old one, and
	 * one (grey) to three (RGB) is exactly the change wanted here.
	 */
	source = CGImageGetDataProvider(image);
	data = source != NULL ? CGDataProviderCopyData(source) : NULL;
	if (data == NULL) {
		return NULL;
	}
	provider = CGDataProviderCreateWithCFData(data);
	rgb = CGColorSpaceCreateDeviceRGB();
	if (provider != NULL && rgb != NULL) {
		copy = CGImageCreate(CGImageGetWidth(image), CGImageGetHeight(image),
		    8, 32, CGImageGetBytesPerRow(image), rgb,
		    CGImageGetBitmapInfo(image), provider, NULL, false,
		    kCGRenderingIntentDefault);
	}
	if (rgb != NULL) {
		CGColorSpaceRelease(rgb);
	}
	if (provider != NULL) {
		CGDataProviderRelease(provider);
	}
	CFRelease(data);
	return copy;
}

/* How many of a 7x7 grid of the surface's own memory is not zero. */
static unsigned
bridge_coverage(IOSurfaceRef surface)
{
	const uint8_t *base = IOSurfaceGetBaseAddress(surface);
	size_t row = IOSurfaceGetBytesPerRow(surface);
	size_t width = IOSurfaceGetWidth(surface), height = IOSurfaceGetHeight(surface);
	unsigned found = 0, x, y;

	if (base == NULL || width == 0 || height == 0) {
		return 0;
	}
	for (y = 0; y < 7; y++) {
		for (x = 0; x < 7; x++) {
			size_t at = ((height - 1) * y / 6) * row +
			    ((width - 1) * x / 6) * 4;
			const uint8_t *p = base + at;

			if (p[0] | p[1] | p[2] | p[3]) {
				found++;
			}
		}
	}
	return found;
}

static int
bridge_draw(IOSurfaceRef surface, CGImageRef image)
{
	size_t width = IOSurfaceGetWidth(surface), height = IOSurfaceGetHeight(surface);
	size_t row = IOSurfaceGetBytesPerRow(surface);
	CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
	CGContextRef context = space != NULL ? CGBitmapContextCreate(
	    IOSurfaceGetBaseAddress(surface), width, height, 8, row, space,
	    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little) : NULL;

	if (space != NULL) {
		CGColorSpaceRelease(space);
	}
	if (context == NULL) {
		return 0;
	}
	CGContextDrawImage(context,
	    CGRectMake(0, 0, (CGFloat)width, (CGFloat)height), image);
	CGContextFlush(context);
	CGContextRelease(context);
	return 1;
}

/*
 * Draw the picture into a surface of its own. The row is padded to 16 bytes
 * because a picture's width is its own business: the old bridge demanded a
 * width that divided by four and lost every other size.
 *
 * The label is tried first and the picture as it arrived second, so a picture
 * that CoreGraphics cannot draw under the repaired label still gets its own
 * attempt instead of a surface nothing was drawn into. `*coverage` says which
 * one worked, and 0 says neither did.
 */
static IOSurfaceRef
bridge_surface(CGImageRef image, CGImageRef *used, unsigned *coverage)
{
	size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);
	size_t row = (width * 4 + 15) & ~(size_t)15;
	CFMutableDictionaryRef props;
	IOSurfaceRef surface;
	CGImageRef drawable;
	uint32_t seed = 0;
	int values[5];
	const char *keys[5] = { "IOSurfaceWidth", "IOSurfaceHeight",
	    "IOSurfaceBytesPerElement", "IOSurfaceBytesPerRow",
	    "IOSurfacePixelFormat" };
	unsigned i;

	*used = image;
	*coverage = 0;
	if (width < 4 || height < 4 || row * height > 64u * 1024 * 1024) {
		return NULL;
	}
	props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	if (props == NULL) {
		return NULL;
	}
	values[0] = (int)width;
	values[1] = (int)height;
	values[2] = 4;
	values[3] = (int)row;
	values[4] = 'BGRA';
	for (i = 0; i < 5; i++) {
		CFStringRef key = CFStringCreateWithCString(NULL, keys[i],
		    kCFStringEncodingUTF8);
		CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType,
		    &values[i]);

		CFDictionarySetValue(props, key, number);
		CFRelease(number);
		CFRelease(key);
	}
	surface = IOSurfaceCreate(props);
	CFRelease(props);
	if (surface == NULL) {
		return NULL;
	}
	/* A copied layer holds this surface without the box -setContents: leaves. */
	if (IOSurfaceLock(surface, 0, &seed) != 0) {
		CFRelease(surface);
		return NULL;
	}
	drawable = bridge_drawable(image);
	if (drawable != NULL) {
		*used = drawable;
		(void)bridge_draw(surface, drawable);
		*coverage = bridge_coverage(surface);
	}
	if (*coverage == 0 && drawable != NULL) {
		/* The label was not the fault: try the picture as it arrived. */
		*used = image;
		(void)bridge_draw(surface, image);
		*coverage = bridge_coverage(surface);
	} else if (drawable == NULL) {
		(void)bridge_draw(surface, image);
		*coverage = bridge_coverage(surface);
	}
	if (drawable != NULL) {
		CGImageRelease(drawable);
	}
	IOSurfaceUnlock(surface, 0, &seed);
	/*
	 * A raw copy of what the layer will hand the server. The ring can say a
	 * 129x129 picture was converted and how much of it is not zero, but not
	 * whether it is the knob or a transparent square; this writes the bytes a
	 * host can look at. Armed by /private/var/vm/mondrian-dump-picture.
	 */
	if (width >= 300 && height >= 500 &&
	    access("/private/var/vm/mondrian-dump-picture", F_OK) == 0) {
		/*
		 * A budget per geometry, not per process: the wallpaper replica is
		 * converted on every change and used to take all eight slots before
		 * the card's own picture (1080x2400, 360x800 points at 3x) arrived.
		 */
		static struct {
			size_t w, h;
			unsigned n;
		} shown[12];
		static unsigned kinds;
		unsigned slot = kinds, i;
		char path[160];
		const void *base = IOSurfaceGetBaseAddress(surface);
		int fd = -1;

		for (i = 0; i < kinds; i++) {
			if (shown[i].w == width && shown[i].h == height) {
				slot = i;
				break;
			}
		}
		if (i == kinds) {
			if (kinds < 12) {
				shown[kinds].w = width;
				shown[kinds].h = height;
				shown[kinds].n = 0;
				kinds++;
			} else {
				slot = 12;
			}
		}
		if (slot < kinds && shown[slot].n < 2) {
		if (row * height <= 16u * 1024u * 1024u) {
			snprintf(path, sizeof(path),
			    "/private/var/mobile/Library/Preferences/"
			    "mondrian-pic-%s%zux%zu-%zu-%u.bgra",
			    bridge_dump_tag != NULL ? bridge_dump_tag : "",
			    width, height, row, shown[slot].n);
			fd = base != NULL ? open(path,
			    O_WRONLY | O_CREAT | O_TRUNC, 0666) : -1;
			if (fd >= 0) {
				(void)write(fd, base, row * height);
				close(fd);
			}
		} else if (base != NULL) {
			/*
			 * A full-screen card is 1440x3200, 18 MB: too big to pull
			 * over the ring just to see its background. A quarter-scale
			 * copy keeps every fourth row and column, which is enough to
			 * tell a magenta placeholder from a drawn card.
			 */
			size_t sw = width / 4, sh = height / 4, srow = sw * 4;
			uint8_t *small = malloc(srow * sh);

			if (small != NULL) {
				size_t x, y;

				for (y = 0; y < sh; y++) {
					const uint8_t *src =
					    (const uint8_t *)base + (y * 4) * row;

					for (x = 0; x < sw; x++) {
						memcpy(small + y * srow + x * 4,
						    src + (x * 4) * 4, 4);
					}
				}
				snprintf(path, sizeof(path),
				    "/private/var/mobile/Library/Preferences/"
				    "mondrian-pic-%s%zux%zu-%zu-%u.bgra",
				    bridge_dump_tag != NULL ? bridge_dump_tag : "",
				    sw, sh, srow, shown[slot].n);
				fd = open(path, O_WRONLY | O_CREAT | O_TRUNC,
				    0666);
				if (fd >= 0) {
					(void)write(fd, small, srow * sh);
					close(fd);
				}
				free(small);
			}
		}
			if (fd >= 0) {
				shown[slot].n++;
			}
		}
	}
	if (*coverage == 0) {
		bridge_empty++;
	}
	return surface;
}

/* The cached surface for this picture, retained, or NULL. */
static IOSurfaceRef
bridge_cached(CGImageRef image)
{
	unsigned i;

	for (i = 0; i < BRIDGE_CACHE; i++) {
		if (bridge_cache[i].image == image && bridge_cache[i].surface != NULL) {
			return (IOSurfaceRef)CFRetain(bridge_cache[i].surface);
		}
	}
	return NULL;
}

static void
bridge_remember(CGImageRef image, IOSurfaceRef surface)
{
	unsigned slot = bridge_cache_next;

	bridge_cache_next = (bridge_cache_next + 1) % BRIDGE_CACHE;
	if (bridge_cache[slot].surface != NULL) {
		CFRelease(bridge_cache[slot].surface);
	}
	if (bridge_cache[slot].image != NULL) {
		CGImageRelease(bridge_cache[slot].image);
	}
	bridge_cache[slot].image = (CGImageRef)CFRetain(image);
	bridge_cache[slot].surface = (IOSurfaceRef)CFRetain(surface);
}

/*
 * Surfaces for the big pictures: switcher cards and launch snapshots are
 * 9-10 MiB each, above BRIDGE_CACHE_MAX (1 MiB), so every page rebuild used
 * to allocate a fresh surface and redraw the picture with CoreGraphics on
 * the main thread. Cache a few by picture pointer (the app PNG's CGImage is
 * stable while its mtime holds) so reopening a card or building a new zoom
 * view finds the surface already filled.
 */
#define BRIDGE_BIG_CACHE 4
#define BRIDGE_BIG_MAX (12u * 1024u * 1024u)
static struct {
	CGImageRef image;
	IOSurfaceRef surface;
	unsigned long used;
} bridge_big_cache[BRIDGE_BIG_CACHE];
static unsigned long bridge_big_clock;
static pthread_mutex_t bridge_big_lock = PTHREAD_MUTEX_INITIALIZER;

static IOSurfaceRef
bridge_big_cached(CGImageRef image)
{
	unsigned i;
	IOSurfaceRef found = NULL;

	if (image == NULL) {
		return NULL;
	}
	pthread_mutex_lock(&bridge_big_lock);
	for (i = 0; i < BRIDGE_BIG_CACHE; i++) {
		if (bridge_big_cache[i].image == image &&
		    bridge_big_cache[i].surface != NULL) {
			bridge_big_cache[i].used = ++bridge_big_clock;
			found = (IOSurfaceRef)CFRetain(
			    bridge_big_cache[i].surface);
			break;
		}
	}
	pthread_mutex_unlock(&bridge_big_lock);
	return found;
}

static void
bridge_big_remember(CGImageRef image, IOSurfaceRef surface)
{
	unsigned i, slot = 0, oldest = 0;

	if (image == NULL || surface == NULL) {
		return;
	}
	pthread_mutex_lock(&bridge_big_lock);
	for (i = 0; i < BRIDGE_BIG_CACHE; i++) {
		if (bridge_big_cache[i].image == image) {
			slot = i;
			goto store;
		}
		if (bridge_big_cache[i].surface == NULL) {
			slot = i;
			goto store;
		}
	}
	for (i = 1; i < BRIDGE_BIG_CACHE; i++) {
		if (bridge_big_cache[i].used <
		    bridge_big_cache[oldest].used) {
			oldest = i;
		}
	}
	slot = oldest;
store:
	if (bridge_big_cache[slot].surface != NULL) {
		CFRelease(bridge_big_cache[slot].surface);
		CGImageRelease(bridge_big_cache[slot].image);
	}
	bridge_big_cache[slot].image = (CGImageRef)CFRetain(image);
	bridge_big_cache[slot].surface = (IOSurfaceRef)CFRetain(surface);
	bridge_big_cache[slot].used = ++bridge_big_clock;
	pthread_mutex_unlock(&bridge_big_lock);
}

/*
 * UIKit reads a layer's contents back and expects the CGImage it set: measured
 * 2026-11-21, that read cost SpringBoard an assertion in
 * -[_UIImageCGImageContent _initWithCGImageSource:CGImage:scale:] as soon as a
 * converted layer was looked at. CoreAnimation's commit must see the surface
 * instead: measured the same day in an app, answering the commit with the
 * picture made the render server build its own format-less, zero surface for
 * the knob (`MONDRIAN SURF: backboardd create ... 129x129 fmt 0x0 bpr 544`),
 * so the app's `fmt 0x42475241` surface never left the process.
 *
 * `-contents` therefore splits on its caller: QuartzCore, whose commit builds
 * the render tree, gets what the layer holds (the surface); every other
 * reader, UIKitCore's image content included, gets the picture. The caller is
 * named once for the first reads, so the ring says which road was taken.
 *
 * The picture hangs off the layer for its lifetime, with the surface ID it was
 * made for beside it; a fixed table of sixteen cannot hold the hundreds of
 * layers SpringBoard converts, and the evicted ones answered with their
 * surfaces. The box is a CFDictionary because its callbacks hold the CGImage.
 * A copied layer never went through -setContents: and has no box; its surface
 * is rebuilt into a CGImage over its own pixels instead. There is no marker to
 * put on a surface: this port's IOSurface kernel accepts `IOSurfaceSetValue`
 * and stores nothing (MondrianSurface.cpp), so the test is the 32-bit row.
 */
static char bridge_layer_box_key;
static unsigned bridge_reads;
static unsigned bridge_copies;
static unsigned bridge_foreign;
static unsigned bridge_picture_nolock;
static unsigned bridge_contents_reads;
static unsigned bridge_commit_reads;
static unsigned bridge_late;
static id (*bridge_contents_orig)(id, SEL);

/*
 * A layer whose contents are still a CGImage when CoreAnimation reads them.
 *
 * The setter hook only reaches a layer whose `setContents:` is CALayer's own.
 * A subclass that overrides it, or a layer filled by something other than
 * -setContents:, keeps the picture, and the commit then hands it to the server,
 * which builds its own format-less surface and leaves it zero. Measured
 * 2026-11-22 on the Today view: four 192x192 suggestion cards, each answered by
 * `backboardd create ... 192x192 fmt 0x0` right after Spotlight had already
 * made its own `fmt 0x42475241` surface for a sibling card.
 *
 * The commit is the last place the picture is still in the process, so the
 * conversion belongs there as a fallback: a picture read at commit becomes a
 * surface, kept on the layer beside the picture it came from. The box is
 * separate from the setter's so neither path can steal the other's entry.
 */
static char bridge_commit_box_key;

static IOSurfaceRef
bridge_commit_surface(id layer, CGImageRef image)
{
	CFDictionaryRef box = (CFDictionaryRef)objc_getAssociatedObject(layer,
	    &bridge_commit_box_key);
	CGImageRef kept;
	IOSurfaceRef surface;

	if (box == NULL) {
		return NULL;
	}
	kept = (CGImageRef)CFDictionaryGetValue(box, CFSTR("image"));
	surface = (IOSurfaceRef)CFDictionaryGetValue(box, CFSTR("surface"));
	return kept == image ? surface : NULL;
}

static void
bridge_commit_remember(id layer, CGImageRef image, IOSurfaceRef surface)
{
	CFMutableDictionaryRef box = CFDictionaryCreateMutable(NULL, 2,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	if (box == NULL) {
		return;
	}
	CFDictionarySetValue(box, CFSTR("image"), image);
	CFDictionarySetValue(box, CFSTR("surface"), surface);
	objc_setAssociatedObject(layer, &bridge_commit_box_key, (id)box,
	    OBJC_ASSOCIATION_RETAIN);
	CFRelease(box);
}

/* The image and nearest symbol behind a return address, for the ring. */
static const char *
bridge_caller(void *address, char *buffer, size_t size)
{
	Dl_info info;
	const char *base;

	if (address == NULL || dladdr(address, &info) == 0 ||
	    info.dli_fname == NULL) {
		return "?";
	}
	base = strrchr(info.dli_fname, '/');
	snprintf(buffer, size, "%s%s%s",
	    base != NULL ? base + 1 : info.dli_fname,
	    info.dli_sname != NULL ? ":" : "",
	    info.dli_sname != NULL ? info.dli_sname : "");
	return buffer;
}

/* True for CoreAnimation itself: its commit is the reader that needs the
 * surface, and giving it the picture is what produced the server's zero copy.
 * A call through a helper in another image fails this test and answers the
 * picture, which is the old, presenting behaviour. */
static bool
bridge_caller_is_quartzcore(void *address)
{
	Dl_info info;
	const char *base;

	if (address == NULL || dladdr(address, &info) == 0 ||
	    info.dli_fname == NULL) {
		return false;
	}
	base = strrchr(info.dli_fname, '/');
	return strcmp(base != NULL ? base + 1 : info.dli_fname,
	    "QuartzCore") == 0;
}

static void
bridge_side_set(id layer, IOSurfaceRef surface, CGImageRef image)
{
	CFMutableDictionaryRef box;
	CFNumberRef identity;
	int32_t value = (int32_t)IOSurfaceGetID(surface);

	box = CFDictionaryCreateMutable(NULL, 2,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (box == NULL) {
		return;
	}
	CFDictionarySetValue(box, CFSTR("picture"), image);
	identity = CFNumberCreate(NULL, kCFNumberSInt32Type, &value);
	if (identity != NULL) {
		CFDictionarySetValue(box, CFSTR("surface"), identity);
		CFRelease(identity);
	}
	objc_setAssociatedObject(layer, &bridge_layer_box_key, (id)box,
	    OBJC_ASSOCIATION_RETAIN);
	CFRelease(box);
}

static CGImageRef
bridge_side_get(id layer, IOSurfaceRef surface)
{
	CFDictionaryRef box = (CFDictionaryRef)objc_getAssociatedObject(layer,
	    &bridge_layer_box_key);
	CFNumberRef identity;
	int32_t value = 0;

	if (box == NULL) {
		return NULL;
	}
	identity = (CFNumberRef)CFDictionaryGetValue(box, CFSTR("surface"));
	if (identity == NULL || !CFNumberGetValue(identity, kCFNumberSInt32Type,
	    &value) || (uint32_t)value != IOSurfaceGetID(surface)) {
		return NULL;
	}
	return (CGImageRef)CFDictionaryGetValue(box, CFSTR("picture"));
}

#define BRIDGE_PICTURE_CACHE	8
#define BRIDGE_PICTURE_CACHE_MAX (4u * 1024u * 1024u)
static struct {
	IOSurfaceRef surface;
	uint32_t id;
	CGImageRef picture;
} bridge_picture_cache[BRIDGE_PICTURE_CACHE];
static unsigned bridge_picture_cache_next;
static pthread_mutex_t bridge_picture_lock = PTHREAD_MUTEX_INITIALIZER;

static void
bridge_picture_release(void *info, const void *data, size_t size)
{
	(void)data;
	(void)size;
	CFRelease((CFTypeRef)info);
}

/* A CGImage over the pixels a 32-bit surface already holds (see the comment above). */
static CGImageRef
bridge_surface_picture(IOSurfaceRef surface)
{
	CGDataProviderRef provider;
	CGColorSpaceRef space;
	CGImageRef picture;
	const uint8_t *base;
	size_t width, height, row, size;
	uint32_t seed = 0, id = IOSurfaceGetID(surface);
	unsigned i;
	bool locked = false;

	pthread_mutex_lock(&bridge_picture_lock);
	for (i = 0; i < BRIDGE_PICTURE_CACHE; i++) {
		if (bridge_picture_cache[i].surface == surface &&
		    bridge_picture_cache[i].id == id &&
		    bridge_picture_cache[i].picture != NULL) {
			picture = (CGImageRef)CFRetain(
			    bridge_picture_cache[i].picture);
			pthread_mutex_unlock(&bridge_picture_lock);
			return picture;
		}
	}
	pthread_mutex_unlock(&bridge_picture_lock);

	/*
	 * The picture is a view over the surface's mapped pixels, so the lock is
	 * only there to keep a writer from moving them, never to wait for the
	 * render server. Measured 2026-11-21: this code from a main-thread reader
	 * with a plain read lock froze presentation (`ca begin 0 commit 0`, no
	 * crash) -- the lock waited for the server's hold and the commit never
	 * ran. AvoidSync never blocks, and a torn readback is harmless.
	 */
	if (IOSurfaceLock(surface,
	    kIOSurfaceLockReadOnly | kIOSurfaceLockAvoidSync, &seed) == 0) {
		locked = true;
	} else if (bridge_picture_nolock++ < 4) {
		char line[120];

		snprintf(line, sizeof(line),
		    "MONDRIAN BRIDGE[%d]: surface %u picture read without "
		    "the lock\n", getpid(), id);
		bridge_say(line);
	}
	base = IOSurfaceGetBaseAddress(surface);
	width = IOSurfaceGetWidth(surface);
	height = IOSurfaceGetHeight(surface);
	row = IOSurfaceGetBytesPerRow(surface);
	if (locked) {
		IOSurfaceUnlock(surface,
		    kIOSurfaceLockReadOnly | kIOSurfaceLockAvoidSync, &seed);
	}
	if (base == NULL || width == 0 || height == 0 || row < width * 4) {
		return NULL;
	}
	size = row * height;
	CFRetain(surface);
	provider = CGDataProviderCreateWithData((void *)surface, base, size,
	    bridge_picture_release);
	if (provider == NULL) {
		CFRelease(surface);
		return NULL;
	}
	space = CGColorSpaceCreateDeviceRGB();
	picture = space != NULL ? CGImageCreate(width, height, 8, 32, row,
	    space, kCGImageAlphaPremultipliedFirst |
	    kCGBitmapByteOrder32Little, provider, NULL, false,
	    kCGRenderingIntentDefault) : NULL;
	if (space != NULL) {
		CGColorSpaceRelease(space);
	}
	CGDataProviderRelease(provider);
	if (picture == NULL) {
		return NULL;
	}
	if (size > BRIDGE_PICTURE_CACHE_MAX) {
		return picture;
	}
	pthread_mutex_lock(&bridge_picture_lock);
	i = bridge_picture_cache_next++ % BRIDGE_PICTURE_CACHE;
	if (bridge_picture_cache[i].picture != NULL) {
		CGImageRelease(bridge_picture_cache[i].picture);
	}
	bridge_picture_cache[i].surface = surface;
	bridge_picture_cache[i].id = id;
	bridge_picture_cache[i].picture = (CGImageRef)CFRetain(picture);
	pthread_mutex_unlock(&bridge_picture_lock);
	return picture;
}

static id
bridge_get_contents(id self, SEL cmd)
{
	void *caller = __builtin_return_address(0);
	bool commit = bridge_caller_is_quartzcore(caller);
	id real = bridge_contents_orig != NULL
	    ? bridge_contents_orig(self, cmd) : nil;
	CGImageRef picture = NULL;
	id result;
	bool rebuilt = false;
	char line[220];
	char name[96];

	/*
	 * A picture that reached the commit without going through the setter (a
	 * subclass's own setContents:, a layer filled some other way) is
	 * converted here: the server cannot take a CGImage on this port, and
	 * this is the last point where its pixels are still in the process.
	 */
	if (commit && real != nil && !bridge_off() &&
	    CFGetTypeID((CFTypeRef)real) == CGImageGetTypeID()) {
		CGImageRef image = (CGImageRef)real;
		CGImageRef card = bridge_card_replace(self, image);
		size_t w, h;

		if (card != NULL) {
			image = card;
		}
		w = CGImageGetWidth(image);
		h = CGImageGetHeight(image);
		if (w >= 4 && h >= 4) {
			IOSurfaceRef surface = bridge_commit_surface(self, image);
			bool made = false;

			if (surface == NULL) {
				surface = bridge_big_cached(image);
				if (surface != NULL) {
					bridge_commit_remember(self, image,
					    surface);
					CFRelease(surface);
					surface = bridge_commit_surface(self,
					    image);
				}
			}
			if (surface == NULL) {
				CGImageRef used = image;
				unsigned coverage = 0;

				surface = bridge_surface(image, &used,
				    &coverage);
				if (surface != NULL) {
					if (IOSurfaceGetAllocSize(surface) <=
					    BRIDGE_BIG_MAX) {
						bridge_big_remember(image,
						    surface);
					}
					bridge_commit_remember(self, image,
					    surface);
					made = true;
					if (bridge_late++ < 4) {
						snprintf(line, sizeof(line),
						    "MONDRIAN BRIDGE[%d]: %zux%zu "
						    "as surface %u at commit on "
						    "%s drew %u/49\n", getpid(),
						    w, h, IOSurfaceGetID(surface),
						    object_getClassName(self),
						    coverage);
						bridge_say(line);
					}
				}
			}
			if (surface != NULL) {
				real = (id)surface;
				if (made) {
					CFRelease(surface); /* the box holds it */
				}
			}
		}
	}
	/*
	 * The commit keeps the surface the layer was given; building a picture
	 * for it is what hid the app's surface and left the knob zero. Every
	 * other reader gets the picture, which is what UIKitCore asserts on.
	 */
	if (commit && real != nil &&
	    CFGetTypeID((CFTypeRef)real) == IOSurfaceGetTypeID() &&
	    bridge_commit_reads++ < 4) {
		snprintf(line, sizeof(line),
		    "MONDRIAN BRIDGE[%d]: contents surface %u %zux%zu handed "
		    "to QuartzCore\n", getpid(),
		    IOSurfaceGetID((IOSurfaceRef)real),
		    IOSurfaceGetWidth((IOSurfaceRef)real),
		    IOSurfaceGetHeight((IOSurfaceRef)real));
		bridge_say(line);
	}
	if (!commit && real != nil &&
	    CFGetTypeID((CFTypeRef)real) == IOSurfaceGetTypeID()) {
		IOSurfaceRef surface = (IOSurfaceRef)real;

		picture = bridge_side_get(self, surface);
		if (picture != NULL) {
			picture = (CGImageRef)CFRetain(picture);
		} else {
			picture = bridge_surface_picture(surface);
			rebuilt = picture != NULL;
		}
		if (picture == NULL && bridge_foreign++ < 4) {
			snprintf(line, sizeof(line),
			    "MONDRIAN BRIDGE[%d]: contents %zux%zu fmt %08x is "
			    "not a 32-bit picture, left a surface\n", getpid(),
			    IOSurfaceGetWidth(surface),
			    IOSurfaceGetHeight(surface),
			    (unsigned)IOSurfaceGetPixelFormat(surface));
			bridge_say(line);
		}
	}
	if (picture != NULL) {
		result = (id)CFAutorelease(picture);
		if (rebuilt) {
			if (bridge_copies++ == 0) {
				snprintf(line, sizeof(line),
				    "MONDRIAN BRIDGE[%d]: contents read back "
				    "from a surface with no picture on the "
				    "layer, rebuilt\n", getpid());
				bridge_say(line);
			}
		} else if (bridge_reads++ == 0) {
			snprintf(line, sizeof(line),
			    "MONDRIAN BRIDGE[%d]: contents read back as the "
			    "picture, surface kept\n", getpid());
			bridge_say(line);
		}
	} else {
		result = real;
	}
	if (bridge_contents_reads++ < 8) {
		snprintf(line, sizeof(line),
		    "MONDRIAN BRIDGE[%d]: contents %s for %s\n", getpid(),
		    result != nil && CFGetTypeID((CFTypeRef)result) ==
		    IOSurfaceGetTypeID() ? "surface" : "picture",
		    bridge_caller(caller, name, sizeof(name)));
		bridge_say(line);
	}
	return result;
}

static int bridge_watch_on = -1;

/*
 * What the switcher hands its cards. Armed by
 * /private/var/vm/mondrian-switch-watch: the card views are created by
 * SpringBoard and the deep dump says their content view has no contents, so the
 * only way to name the picture's road is to stand in setContents() while the
 * switcher opens and print each distinct layer shape with what it was given.
 */
static int
bridge_watch_contents(id layer, id contents)
{
	Class cls;
	const char *name;
	CGRect bounds;
	id delegate;
	const char *owner;
	static struct {
		const char *name;
		const char *owner;
		int w, h;
	} seen[16];
	static unsigned n;
	unsigned i;
	const char *kind = "nil";
	char line[260];

	if (bridge_watch_on < 0) {
		bridge_watch_on = bridge_file_on(
		    "/private/var/vm/mondrian-switch-watch") ? 1 : 0;
	}
	if (bridge_watch_on == 0 || getprogname() == NULL ||
	    strcmp(getprogname(), "SpringBoard") != 0) {
		return 0;
	}
	cls = object_getClass(layer);
	name = cls != NULL ? class_getName(cls) : NULL;
	if (name == NULL) {
		return 0;
	}
	bounds = ((CGRect (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("bounds"));
	if (!(bounds.size.width >= 300 && bounds.size.height >= 500) &&
	    strstr(name, "Snapshot") == NULL &&
	    strstr(name, "Switcher") == NULL) {
		return 0;
	}
	/*
	 * The card and the wallpaper replica are both a plain `CALayer 480x1067`
	 * to -[CALayer setContents:], and keying only on the layer class and size
	 * folded them into one line -- which is how the replica's wallpaper read
	 * as "the cards get their picture". The owning view is the difference.
	 */
	delegate = ((id (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("delegate"));
	owner = delegate != nil ? object_getClassName(delegate) : "-";
	for (i = 0; i < n; i++) {
		if (seen[i].name == name && seen[i].owner == owner &&
		    seen[i].w == (int)bounds.size.width &&
		    seen[i].h == (int)bounds.size.height) {
			return 0;
		}
	}
	if (n < 16) {
		seen[n].name = name;
		seen[n].owner = owner;
		seen[n].w = (int)bounds.size.width;
		seen[n].h = (int)bounds.size.height;
		n++;
	}
	if (contents != NULL) {
		CFTypeID type = CFGetTypeID((CFTypeRef)contents);

		if (type == CGImageGetTypeID()) {
			kind = "CGImage";
		} else if (type == IOSurfaceGetTypeID()) {
			kind = "IOSurface";
		} else {
			kind = object_getClassName(contents);
		}
	}
	snprintf(line, sizeof(line),
	    "MONDRIAN SW2: %s %.0fx%.0f view %s contents %s\n",
	    name, (double)bounds.size.width, (double)bounds.size.height, owner,
	    kind);
	bridge_say(line);
	return 1;
}

/*
 * The focused card's picture is in, but the switcher may still be showing the
 * (now black) live layer: the snapshot view is the layer whose contents we
 * just set, and its own opacity is what decides. Report it and, a second
 * later, make that layer visible; if the card then shows the app, the missing
 * piece was only the handoff.
 */
static void
bridge_show_card(id layer)
{
	id delegate = ((id (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("delegate"));
	const char *owner = delegate != nil ? object_getClassName(delegate) : "-";

	if (strstr(owner, "SnapshotView") == NULL) {
		return;
	}
	((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("retain"));
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1000000000ull),
	    dispatch_get_main_queue(), ^{
		float opacity = ((float (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("opacity"));
		BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("isHidden"));
		char line[200];

		snprintf(line, sizeof(line),
		    "CARDVIEW %s opacity %.2f hidden %d", owner,
		    (double)opacity, (int)hidden);
		bridge_chain_line(line);
		((void (*)(id, SEL, float))objc_msgSend)(layer,
		    sel_registerName("setOpacity:"), 1.0f);
		((void (*)(id, SEL, BOOL))objc_msgSend)(layer,
		    sel_registerName("setHidden:"), NO);
		((void (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("release"));
	});
}

/*
 * The card's slot is in pixels, and the app's own picture is at the app
 * window's size. Handing the layer a smaller picture lets its gravity decide
 * where the rest of the card goes (measured: the focused card showed the
 * Settings content on the left and black on the right). The replacement is
 * therefore the app's picture drawn at exactly the size of the image it
 * replaces, so the card fills the same way the poison did.
 */
/*
 * The window snapshot has no status bar: iOS draws it in another window, so
 * the top rows of the picture come out transparent and, over the card's black
 * backing, read as a black band. The app's own colour behind the status bar is
 * the first row that is actually painted (the navigation bar), so that row's
 * colour is copied upward into the transparent rows.
 */
static void
bridge_fill_transparent_top(CGContextRef ctx, size_t w, size_t h)
{
	uint8_t *data = CGBitmapContextGetData(ctx);
	size_t row = CGBitmapContextGetBytesPerRow(ctx);
	size_t first = 0, y, x, pick = w / 2;
	uint8_t r, g, b;

	if (data == NULL || row == 0 || w == 0 || h == 0) {
		return;
	}
	for (y = 0; y < h; y++) {
		bool opaque = false;

		for (x = 0; x < w; x += 8) {
			if (data[y * row + x * 4 + 3] > 128) {
				opaque = true;
				break;
			}
		}
		if (opaque) {
			first = y;
			break;
		}
	}
	if (first == 0) {
		return;
	}
	for (x = pick; x < w; x++) {
		if (data[first * row + x * 4 + 3] > 128) {
			pick = x;
			break;
		}
	}
	if (data[first * row + pick * 4 + 3] <= 128) {
		for (x = 0; x < w; x++) {
			if (data[first * row + x * 4 + 3] > 128) {
				pick = x;
				break;
			}
		}
	}
	b = data[first * row + pick * 4 + 0];
	g = data[first * row + pick * 4 + 1];
	r = data[first * row + pick * 4 + 2];
	for (y = 0; y < first; y++) {
		uint8_t *line = data + y * row;

		for (x = 0; x < w; x++) {
			line[x * 4 + 0] = b;
			line[x * 4 + 1] = g;
			line[x * 4 + 2] = r;
			line[x * 4 + 3] = 255;
		}
	}
}

static CGImageRef
bridge_scaled_copy(CGImageRef src, size_t w, size_t h)
{
	CGColorSpaceRef rgb;
	CGContextRef ctx;
	CGImageRef out = NULL;

	if (src == NULL || w == 0 || h == 0) {
		return NULL;
	}
	rgb = CGColorSpaceCreateDeviceRGB();
	if (rgb == NULL) {
		return NULL;
	}
	ctx = CGBitmapContextCreate(NULL, w, h, 8, w * 4, rgb,
	    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
	CGColorSpaceRelease(rgb);
	if (ctx == NULL) {
		return NULL;
	}
	CGContextSetInterpolationQuality(ctx, kCGInterpolationMedium);
	CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), src);
	bridge_fill_transparent_top(ctx, w, h);
	out = CGBitmapContextCreateImage(ctx);
	CGContextRelease(ctx);
	return out;
}

/*
 * A card's app, read from its view chain: the switcher's `SBDisplayItem`
 * names the bundle, and the chain from the card's UIImageView up to the
 * snapshot view carries it. An empty string means the chain did not answer
 * and the caller falls back to the last app picture.
 */
static void
bridge_card_bid(id view, char *buf, size_t len)
{
	id node = view;
	unsigned depth;

	buf[0] = '\0';
	for (depth = 0; depth < 24 && node != nil; depth++) {
		id item = nil;

		/*
		 * The display item is what the switcher builds a card from. Three
		 * shapes occur: the view carries `displayItem` itself, or it carries
		 * an `appLayout` (`SBAppSwitcherReusableSnapshotView` has this
		 * property) whose `displayItem` or `centerItem` is the display item.
		 * `SBAppLayout` has no `-displayItem` (measured from the extracted
		 * SpringBoard.framework Mach-O: its properties are
		 * centerItem/floatingItem), so the old test stopped at the layout and
		 * never found the app.
		 */
		if ([node respondsToSelector:sel_registerName("displayItem")]) {
			item = ((id (*)(id, SEL))objc_msgSend)(node,
			    sel_registerName("displayItem"));
		} else if ([node respondsToSelector:
		    sel_registerName("appLayout")]) {
			id layout = ((id (*)(id, SEL))objc_msgSend)(node,
			    sel_registerName("appLayout"));

			if (layout != nil) {
				if ([layout respondsToSelector:
				    sel_registerName("displayItem")]) {
					item = ((id (*)(id, SEL))objc_msgSend)(
					    layout, sel_registerName("displayItem"));
				} else if ([layout respondsToSelector:
				    sel_registerName("centerItem")]) {
					item = ((id (*)(id, SEL))objc_msgSend)(
					    layout, sel_registerName("centerItem"));
				}
				if (item == nil && [layout respondsToSelector:
				    sel_registerName("floatingItem")]) {
					item = ((id (*)(id, SEL))objc_msgSend)(
					    layout, sel_registerName("floatingItem"));
				}
				if (item == nil && [layout respondsToSelector:
				    sel_registerName("allItems")]) {
					id all = ((id (*)(id, SEL))objc_msgSend)(
					    layout, sel_registerName("allItems"));

					if (all != nil &&
					    [all respondsToSelector:
					    sel_registerName("count")]) {
						NSUInteger n = ((NSUInteger (*)(id, SEL))
						    objc_msgSend)(all,
						    sel_registerName("count"));

						if (n > 0 && [all respondsToSelector:
						    sel_registerName("objectAtIndex:")]) {
							item = ((id (*)(id, SEL, NSUInteger))
							    objc_msgSend)(all,
							    sel_registerName(
							    "objectAtIndex:"), 0);
						}
					}
				}
			}
		}
		if (item != nil && [item respondsToSelector:
		    sel_registerName("bundleIdentifier")]) {
			id name = ((id (*)(id, SEL))objc_msgSend)(item,
			    sel_registerName("bundleIdentifier"));

			if (name != nil) {
				const char *utf8 =
				    ((const char *(*)(id, SEL))objc_msgSend)(name,
				    sel_registerName("UTF8String"));

				if (utf8 != NULL) {
					snprintf(buf, len, "%s", utf8);
					return;
				}
			}
		}
		if ([node respondsToSelector:
		    sel_registerName("bundleIdentifier")]) {
			id name = ((id (*)(id, SEL))objc_msgSend)(node,
			    sel_registerName("bundleIdentifier"));

			if (name != nil) {
				const char *utf8 =
				    ((const char *(*)(id, SEL))objc_msgSend)(name,
				    sel_registerName("UTF8String"));

				if (utf8 != NULL) {
					snprintf(buf, len, "%s", utf8);
					return;
				}
			}
		}
		if ([node respondsToSelector:
		    sel_registerName("applicationIdentifier")]) {
			id name = ((id (*)(id, SEL))objc_msgSend)(node,
			    sel_registerName("applicationIdentifier"));

			if (name != nil) {
				const char *utf8 =
				    ((const char *(*)(id, SEL))objc_msgSend)(name,
				    sel_registerName("UTF8String"));

				if (utf8 != NULL) {
					snprintf(buf, len, "%s", utf8);
					return;
				}
			}
		}
		if (![node respondsToSelector:sel_registerName("superview")]) {
			break;
		}
		node = ((id (*)(id, SEL))objc_msgSend)(node,
		    sel_registerName("superview"));
	}
}

static void
bridge_remember_app_image(const char *bid, CGImageRef cg, time_t mtime)
{
	unsigned i;

	if (bid == NULL || bid[0] == '\0' || cg == NULL) {
		return;
	}
	for (i = 0; i < BRIDGE_SNAP_SLOTS; i++) {
		if (bridge_app_snaps[i].image != NULL &&
		    strcmp(bridge_app_snaps[i].bid, bid) == 0) {
			CGImageRelease(bridge_app_snaps[i].image);
			bridge_app_snaps[i].image = CGImageRetain(cg);
			bridge_app_snaps[i].mtime = mtime;
			return;
		}
	}
	i = bridge_app_snap_next++ % BRIDGE_SNAP_SLOTS;
	if (bridge_app_snaps[i].image != NULL) {
		CGImageRelease(bridge_app_snaps[i].image);
	}
	snprintf(bridge_app_snaps[i].bid, sizeof(bridge_app_snaps[i].bid),
	    "%s", bid);
	bridge_app_snaps[i].image = CGImageRetain(cg);
	bridge_app_snaps[i].mtime = mtime;
}

/*
 * Load an app's own PNG on demand. The switcher normally asks the snapshot
 * cache first, which calls bridge_snap_from_app() and remembers the picture;
 * during a rapid open/minimize the page can enter the window before that
 * request completes, and then the cache still holds the previous launch's
 * or no picture while the app has already written the new PNG on resign
 * active. Loading the file here (re-checked by mtime) keeps the immediate
 * switcher hook from showing a stale or black card for those frames.
 */
static CGImageRef
bridge_load_app_image(const char *bid)
{
	Class ui = objc_getClass("UIImage");
	Class str = objc_getClass("NSString");
	char path_bytes[240];
	struct stat st;
	time_t mtime;
	unsigned i;
	id path, image;
	CGImageRef cg, filled;
	long long load_start;

	bridge_dbg_load_us = 0;
	if (bid == NULL || bid[0] == '\0' || ui == Nil || str == Nil) {
		return NULL;
	}
	snprintf(path_bytes, sizeof(path_bytes),
	    "/private/var/mobile/Library/Preferences/"
	    "mondrian-app-snap-%s.png", bid);
	if (stat(path_bytes, &st) != 0) {
		return NULL;
	}
	mtime = st.st_mtime;
	/*
	 * Prefer the prewarmed picture first: it is the pointer its filled
	 * IOSurface was cached under, so replacing any main-thread copy from an
	 * earlier path turns the card's setImage into a big-cache hit.
	 */
	{
		CGImageRef warm = bridge_prewarm_lookup(bid, mtime);

		if (warm != NULL) {
			bridge_remember_app_image(bid, warm, mtime);
			CFRelease(warm);
			for (i = 0; i < BRIDGE_SNAP_SLOTS; i++) {
				if (bridge_app_snaps[i].image != NULL &&
				    strcmp(bridge_app_snaps[i].bid, bid) ==
				    0) {
					return bridge_app_snaps[i].image;
				}
			}
			return NULL;
		}
	}
	for (i = 0; i < BRIDGE_SNAP_SLOTS; i++) {
		if (bridge_app_snaps[i].image != NULL &&
		    strcmp(bridge_app_snaps[i].bid, bid) == 0 &&
		    bridge_app_snaps[i].mtime == mtime) {
			return bridge_app_snaps[i].image;
		}
	}
	load_start = bridge_now_us();
	path = ((id (*)(id, SEL, const char *))objc_msgSend)(
	    ((id (*)(id, SEL))objc_msgSend)((id)str,
	    sel_registerName("alloc")),
	    sel_registerName("initWithUTF8String:"), path_bytes);
	if (path == nil) {
		return NULL;
	}
	image = ((id (*)(id, SEL, id))objc_msgSend)((id)ui,
	    sel_registerName("imageWithContentsOfFile:"), path);
	if (image == nil || ![image respondsToSelector:
	    sel_registerName("CGImage")]) {
		return NULL;
	}
	cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(image,
	    sel_registerName("CGImage"));
	if (cg == NULL) {
		return NULL;
	}
	filled = bridge_scaled_copy(cg, CGImageGetWidth(cg),
	    CGImageGetHeight(cg));
	if (filled == NULL) {
		filled = CGImageRetain(cg);
	}
	bridge_remember_app_image(bid, filled, mtime);
	CGImageRelease(filled);
	bridge_dbg_load_us = bridge_now_us() - load_start;
	if (bridge_dbg_load_us >= 500 &&
	    bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
		char dl[200];

		snprintf(dl, sizeof(dl), "SWLIVE load %s %lld us",
		    bid, bridge_dbg_load_us);
		bridge_chain_line(dl);
	}
	for (i = 0; i < BRIDGE_SNAP_SLOTS; i++) {
		if (bridge_app_snaps[i].image != NULL &&
		    strcmp(bridge_app_snaps[i].bid, bid) == 0) {
			bridge_schedule_switcher_walk();
			return bridge_app_snaps[i].image;
		}
	}
	return NULL;
}

/*
 * The launch zoom in SpringBoard's hook asks for the same picture the cards
 * use (dlsym, since the hook is a separate dylib): returning the cached
 * CGImage keeps one pointer per PNG, which is what the big-surface cache is
 * keyed by.
 */
__attribute__((visibility("default"))) CGImageRef
mondrian_bridge_cgimage(const char *bid)
{
	return bridge_load_app_image(bid);
}

/*
 * Build the card/zoom surface in the background. The switcher's first card
 * page used to spend 14.3 ms on the main thread inside the drag-up gesture
 * (beat: `SWLIVE page collect=33 fix=14325 us`, 2026-12-18): the PNG load,
 * the CoreGraphics normalization and the 1080x2400 IOSurface draw. A
 * background worker watches the app snapshot directory (the files are
 * written on resign-active or by the app's tick) and leaves the normalized
 * CGImage and its filled surface in the prewarm and big-surface caches, so
 * the page fix becomes a cache hit. SpringBoard only.
 */
#define BRIDGE_PREWARM_SLOTS 16
struct bridge_prewarm_slot {
	char bid[96];
	time_t mtime;
	int state;			/* 1 queued/working, 2 ready */
	CGImageRef filled;
};
static struct bridge_prewarm_slot bridge_prewarm[BRIDGE_PREWARM_SLOTS];
static unsigned bridge_prewarm_next;
static pthread_mutex_t bridge_prewarm_lock = PTHREAD_MUTEX_INITIALIZER;
static dispatch_queue_t bridge_prewarm_queue;

static CGImageRef
bridge_prewarm_lookup(const char *bid, time_t mtime)
{
	unsigned i;
	CGImageRef found = NULL;

	if (bid == NULL || bid[0] == '\0') {
		return NULL;
	}
	pthread_mutex_lock(&bridge_prewarm_lock);
	for (i = 0; i < BRIDGE_PREWARM_SLOTS; i++) {
		if (bridge_prewarm[i].state == 2 &&
		    bridge_prewarm[i].mtime == mtime &&
		    bridge_prewarm[i].filled != NULL &&
		    strcmp(bridge_prewarm[i].bid, bid) == 0) {
			found = (CGImageRef)CFRetain(bridge_prewarm[i].filled);
			break;
		}
	}
	pthread_mutex_unlock(&bridge_prewarm_lock);
	return found;
}

static void
bridge_prewarm_drop(const char *bid, time_t mtime)
{
	unsigned i;

	pthread_mutex_lock(&bridge_prewarm_lock);
	for (i = 0; i < BRIDGE_PREWARM_SLOTS; i++) {
		if (bridge_prewarm[i].state == 1 &&
		    bridge_prewarm[i].mtime == mtime &&
		    strcmp(bridge_prewarm[i].bid, bid) == 0) {
			bridge_prewarm[i].state = 0;
			break;
		}
	}
	pthread_mutex_unlock(&bridge_prewarm_lock);
}

static void
bridge_prewarm_work(const char *bid, const char *path, time_t mtime)
{
	CFURLRef url;
	CGDataProviderRef provider;
	CGImageRef loaded, filled, used;
	IOSurfaceRef surface;
	unsigned coverage = 0, i;

	url = CFURLCreateFromFileSystemRepresentation(NULL,
	    (const UInt8 *)path, (CFIndex)strlen(path), false);
	provider = url != NULL ? CGDataProviderCreateWithURL(url) : NULL;
	if (url != NULL) {
		CFRelease(url);
	}
	loaded = provider != NULL ? CGImageCreateWithPNGDataProvider(provider,
	    NULL, true, kCGRenderingIntentDefault) : NULL;
	if (provider != NULL) {
		CGDataProviderRelease(provider);
	}
	if (loaded == NULL) {
		bridge_prewarm_drop(bid, mtime);
		return;
	}
	filled = bridge_scaled_copy(loaded, CGImageGetWidth(loaded),
	    CGImageGetHeight(loaded));
	CGImageRelease(loaded);
	if (filled == NULL) {
		bridge_prewarm_drop(bid, mtime);
		return;
	}
	used = filled;
	surface = bridge_surface(filled, &used, &coverage);
	if (surface == NULL || coverage == 0) {
		if (surface != NULL) {
			CFRelease(surface);
		}
		bridge_prewarm_drop(bid, mtime);
		CGImageRelease(filled);
		return;
	}
	bridge_big_remember(filled, surface);
	pthread_mutex_lock(&bridge_prewarm_lock);
	for (i = 0; i < BRIDGE_PREWARM_SLOTS; i++) {
		if (bridge_prewarm[i].state == 1 &&
		    bridge_prewarm[i].mtime == mtime &&
		    strcmp(bridge_prewarm[i].bid, bid) == 0) {
			bridge_prewarm[i].filled =
			    (CGImageRef)CFRetain(filled);
			bridge_prewarm[i].state = 2;
			break;
		}
	}
	pthread_mutex_unlock(&bridge_prewarm_lock);
	CFRelease(surface);
	CGImageRelease(filled);
}

/*
 * Runs on bridge_prewarm_queue, never on SpringBoard's main queue. The
 * Preferences directory carries ~375 entries on this port and walking it
 * from the 500 ms timer spent main-thread time in getdirentries every
 * second, dropping frames in whatever animation was running.
 */
static void
bridge_prewarm_scan(void)
{
	struct dirent *de;
	DIR *dir;

	dir = opendir("/private/var/mobile/Library/Preferences");
	if (dir == NULL) {
		return;
	}
	while ((de = readdir(dir)) != NULL) {
		const char *name = de->d_name;
		size_t n = strlen(name), blen;
		char bid[96], path[240];
		struct stat st;
		unsigned i, slot = BRIDGE_PREWARM_SLOTS;
		bool need = false;

		if (strncmp(name, "mondrian-app-snap-", 18) != 0 ||
		    n <= 22 || strcmp(name + n - 4, ".png") != 0) {
			continue;
		}
		blen = n - 18 - 4;
		if (blen == 0 || blen >= sizeof(bid)) {
			continue;
		}
		memcpy(bid, name + 18, blen);
		bid[blen] = '\0';
		snprintf(path, sizeof(path),
		    "/private/var/mobile/Library/Preferences/%s", name);
		if (stat(path, &st) != 0) {
			continue;
		}
		pthread_mutex_lock(&bridge_prewarm_lock);
		for (i = 0; i < BRIDGE_PREWARM_SLOTS; i++) {
			if (bridge_prewarm[i].state != 0 &&
			    strcmp(bridge_prewarm[i].bid, bid) == 0) {
				slot = i;
				break;
			}
		}
		if (slot == BRIDGE_PREWARM_SLOTS) {
			slot = bridge_prewarm_next++ %
			    BRIDGE_PREWARM_SLOTS;
			if (bridge_prewarm[slot].filled != NULL) {
				CGImageRelease(
				    bridge_prewarm[slot].filled);
				bridge_prewarm[slot].filled = NULL;
			}
			snprintf(bridge_prewarm[slot].bid,
			    sizeof(bridge_prewarm[slot].bid), "%s", bid);
			bridge_prewarm[slot].mtime = st.st_mtime;
			bridge_prewarm[slot].state = 1;
			need = true;
		} else if (bridge_prewarm[slot].mtime != st.st_mtime) {
			if (bridge_prewarm[slot].filled != NULL) {
				CGImageRelease(
				    bridge_prewarm[slot].filled);
				bridge_prewarm[slot].filled = NULL;
			}
			bridge_prewarm[slot].mtime = st.st_mtime;
			bridge_prewarm[slot].state = 1;
			need = true;
		}
		pthread_mutex_unlock(&bridge_prewarm_lock);
		if (!need) {
			continue;
		}
		{
			struct bridge_prewarm_task {
				char bid[96];
				char path[240];
				time_t mtime;
			} *task = malloc(sizeof(*task));

			if (task == NULL) {
				bridge_prewarm_drop(bid, st.st_mtime);
				continue;
			}
			snprintf(task->bid, sizeof(task->bid), "%s", bid);
			snprintf(task->path, sizeof(task->path), "%s", path);
			task->mtime = st.st_mtime;
			dispatch_async(bridge_prewarm_queue, ^{
				bridge_prewarm_work(task->bid, task->path,
				    task->mtime);
				free(task);
			});
		}
	}
	closedir(dir);
}

static void
bridge_prewarm_step(void)
{
	static double last;
	struct timeval tv;
	double now;

	if (getprogname() == NULL ||
	    strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	(void)gettimeofday(&tv, NULL);
	now = (double)tv.tv_sec + (double)tv.tv_usec / 1000000.0;
	if (now - last < 1.0) {
		return;
	}
	last = now;
	if (bridge_prewarm_queue == NULL) {
		bridge_prewarm_queue = dispatch_queue_create(
		    "mondrian.bridge.prewarm", DISPATCH_QUEUE_SERIAL);
	}
	if (bridge_prewarm_queue == NULL) {
		return;
	}
	dispatch_async(bridge_prewarm_queue, ^{
		bridge_prewarm_scan();
	});
}

static CGImageRef
bridge_app_image_for(const char *bid)
{
	if (bid != NULL) {
		/*
		 * A named app with no app snapshot keeps its own server image.
		 * Falling back to the last app picture put Photos' snapshot on
		 * Safari's card (measured 2026-12-16: only Photos had a PNG, so
		 * the first card patched drew Photos). The on-disk PNG is
		 * checked by mtime here, so a rapid minimize reloads the picture
		 * the app just wrote for its resign-active state instead of a
		 * previous launch's copy, and it never waits for the snapshot
		 * request to patch the cache first.
		 */
		return bridge_load_app_image(bid);
	}
	/*
	 * No bundle id at all: the queue was exhausted or the view chain
	 * named nothing. Do not guess with another app's picture: the
	 * snapshot cache substitution already has the right card image, and
	 * a fallback here overwrote every later card with the last app
	 * (measured 2026-12-17: after swiping the strip, nine `CARD -` fills
	 * put Photos on the other cards).
	 */
	return NULL;
}

/*
 * A switcher card is a UIImageView-sized layer between the icon, the strip
 * cards (321..464 x 1067) and the focused card (336x747). The full-screen app
 * window image view is 480x1067 and must not be touched: it is the app's own
 * picture, not a card.
 */
static bool
bridge_is_card_layer(id layer)
{
	CGRect bounds;

	if (layer == nil) {
		return false;
	}
	bounds = ((CGRect (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("bounds"));
	return bounds.size.width >= 250 && bounds.size.width <= 478 &&
	    bounds.size.height >= 500 && bounds.size.height <= 1200;
}

/*
 * The filled copy of `src` at `w`x`h`, from the slots or made now. The oldest slot that is not
 * the one asked for gives way; the cap keeps the pixels under 24 MiB. A NULL answer means the
 * copy failed and the caller leaves the contents alone.
 */
static CGImageRef
bridge_card_scaled(CGImageRef src, size_t w, size_t h)
{
	unsigned slot, oldest = 0, i;
	size_t bytes = 0;
	/* Read per call: a card's contents are set once per open, so the syscall is free, and the
	 * two arms can be compared in one boot. */
	int off = access("/private/var/vm/mondrian-card-cache-off",
	    F_OK) == 0;
	if (off) {
		for (i = 0; i < BRIDGE_CARD_SLOTS; i++) {
			if (bridge_card_slots[i].src == src &&
			    bridge_card_slots[i].w == w &&
			    bridge_card_slots[i].h == h &&
			    bridge_card_slots[i].scaled != NULL) {
				return bridge_card_slots[i].scaled;
			}
		}
		slot = 0;
	} else {
		for (slot = 0; slot < BRIDGE_CARD_SLOTS; slot++) {
			if (bridge_card_slots[slot].src == src &&
			    bridge_card_slots[slot].w == w &&
			    bridge_card_slots[slot].h == h &&
			    bridge_card_slots[slot].scaled != NULL) {
				bridge_card_slots[slot].used =
				    ++bridge_card_clock;
				return bridge_card_slots[slot].scaled;
			}
			if (bridge_card_slots[slot].used <
			    bridge_card_slots[oldest].used ||
			    bridge_card_slots[oldest].scaled == NULL) {
				oldest = slot;
			}
		}
		slot = oldest;
	}
	for (i = 0; i < BRIDGE_CARD_SLOTS; i++) {
		if (bridge_card_slots[i].scaled != NULL &&
		    i != slot) {
			bytes += bridge_card_slots[i].w *
			    bridge_card_slots[i].h * 4;
		}
	}
	if (bytes + w * h * 4 > BRIDGE_CARD_BYTES) {
		for (i = 0; i < BRIDGE_CARD_SLOTS; i++) {
			if (i != slot && bridge_card_slots[i].scaled != NULL) {
				CGImageRelease(bridge_card_slots[i].scaled);
				bridge_card_slots[i].scaled = NULL;
				bridge_card_slots[i].src = NULL;
			}
		}
	}
	if (bridge_card_slots[slot].scaled != NULL) {
		CGImageRelease(bridge_card_slots[slot].scaled);
	}
	bridge_card_slots[slot].scaled = bridge_scaled_copy(src, w, h);
	bridge_card_slots[slot].src = src;
	bridge_card_slots[slot].w = w;
	bridge_card_slots[slot].h = h;
	bridge_card_slots[slot].used = ++bridge_card_clock;
	return bridge_card_slots[slot].scaled;
}

/*
 * Replace a switcher card's server picture (allocator poison or black) with
 * the app's own snapshot at the card's exact pixel size. The app comes from
 * the view chain's appLayout (centerItem -> displayItem.bundleIdentifier); no
 * request-order queue or last-app fallback is used, because both mapped wrong
 * apps onto cards as soon as the request count differed from the card layers.
 * Called for both setContents: and the CoreAnimation commit read: the focused
 * card's layer is a subclass whose setter bypasses our swizzle and only the
 * commit sees its CGImage.
 */
static CGImageRef
bridge_card_replace(id layer, CGImageRef image)
{
	size_t w, h;
	id delegate;
	char bid[96];
	CGImageRef src, filled;
	char line[200];

	if (layer == nil || image == NULL || bridge_off()) {
		return NULL;
	}
	if (CFGetTypeID((CFTypeRef)image) != CGImageGetTypeID()) {
		return NULL;
	}
	w = CGImageGetWidth(image);
	h = CGImageGetHeight(image);
	if (w < 900 || h < 1800 || !bridge_is_card_layer(layer)) {
		return NULL;
	}
	delegate = ((id (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("delegate"));
	if (delegate == nil) {
		return NULL;
	}
	bid[0] = '\0';
	bridge_card_bid(delegate, bid, sizeof(bid));
	if (bid[0] == '\0') {
		return NULL;
	}
	src = bridge_app_image_for(bid);
	if (src == NULL) {
		return NULL;
	}
	/*
	 * `src` is already the normalized, full-size picture (the bridge's PNG
	 * load resized it to its own dimensions and filled its top). Redrawing
	 * it through bridge_card_scaled at the same size made a second CGImage
	 * with another pointer, which missed the prewarmed big-surface cache
	 * and cost 12.6 ms on the main thread inside the switcher gesture.
	 */
	if (CGImageGetWidth(src) == w && CGImageGetHeight(src) == h) {
		return src;
	}
	filled = bridge_card_scaled(src, w, h);
	if (filled == NULL) {
		return NULL;
	}
	snprintf(line, sizeof(line), "CARD %s filled %zux%zu", bid, w, h);
	bridge_chain_line(line);
	return filled;
}

static void
bridge_set_contents(id self, SEL cmd, id contents)
{
	IOSurfaceRef surface = NULL;
	int watched;

	bridge_snapshot_hooks();
	bridge_fbs_hooks();
	bridge_capture_check();
	bridge_app_snapshot_watch();
	watched = bridge_watch_contents(self, contents);

	if (contents != NULL && !bridge_off() &&
	    CFGetTypeID((CFTypeRef)contents) == CGImageGetTypeID()) {
		CGImageRef image = (CGImageRef)contents;
		size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);

		/*
		 * The switcher's cards are UIImageViews whose images come from the
		 * render server (1008x2240 for the focused card, 1080x2400 for
		 * the strip) and are allocator poison. The full-screen app window
		 * view is also a UIImageView with a big image, so the layer's own
		 * bounds select the card-sized ones; the app is taken from the
		 * snapshot-request order, then from the view chain.
		 */
		{
			CGImageRef filled = bridge_card_replace(self, image);

			if (filled != NULL) {
				image = filled;
			}
		}
		if (w >= 4 && h >= 4) {
			surface = bridge_cached(image);
			if (surface == NULL) {
				surface = bridge_big_cached(image);
			}
			if (surface != NULL) {
				if (watched) {
					char line[240];
					CGRect lb = ((CGRect (*)(id, SEL))objc_msgSend)(
					    self, sel_registerName("bounds"));

					snprintf(line, sizeof(line),
					    "MONDRIAN SW3: %s %.0fx%.0f image %zux%zu "
					    "cached surface %u\n",
					    object_getClassName(self),
					    (double)lb.size.width, (double)lb.size.height,
					    w, h, IOSurfaceGetID(surface));
					bridge_say(line);
				}
				if (bridge_hits++ < 4) {
					char line[160];

					snprintf(line, sizeof(line),
					    "MONDRIAN BRIDGE[%d]: %zux%zu as "
					    "cached surface %u\n", getpid(), w, h,
					    IOSurfaceGetID(surface));
					bridge_say(line);
				}
			} else {
				CGImageRef used = image;
				unsigned coverage = 0;

				surface = bridge_surface(image, &used, &coverage);
				if (watched) {
					char line[280];
					CGRect lb = ((CGRect (*)(id, SEL))objc_msgSend)(
					    self, sel_registerName("bounds"));

					snprintf(line, sizeof(line),
					    "MONDRIAN SW3: %s %.0fx%.0f image %zux%zu "
					    "surface %s drew %u/49%s\n",
					    object_getClassName(self),
					    (double)lb.size.width, (double)lb.size.height,
					    w, h, surface != NULL ? "made" : "none",
					    coverage,
					    used != image ? " relabelled" : "");
					bridge_say(line);
				}
				if (surface != NULL) {
					size_t alloc = IOSurfaceGetAllocSize(surface);

					if (alloc <= BRIDGE_CACHE_MAX) {
						bridge_remember(image, surface);
					} else if (alloc <= BRIDGE_BIG_MAX) {
						bridge_big_remember(image,
						    surface);
					}
				}
			}
			if (surface != NULL) {
				bridge_side_set(self, surface, image);
				contents = (id)surface;
				if (watched && w == 480 && h == 1067) {
					bridge_show_card(self);
				}
			}
		}
	}
	if (watched && surface == NULL) {
		char line[300];
		CGRect lb = ((CGRect (*)(id, SEL))objc_msgSend)(self,
		    sel_registerName("bounds"));
		id delegate = ((id (*)(id, SEL))objc_msgSend)(self,
		    sel_registerName("delegate"));

		snprintf(line, sizeof(line),
		    "MONDRIAN SW3: %s %.0fx%.0f view %s no surface made "
		    "(contents %s, off %d)\n", object_getClassName(self),
		    (double)lb.size.width, (double)lb.size.height,
		    delegate != nil ? object_getClassName(delegate) : "-",
		    contents != NULL ? object_getClassName(contents) : "nil",
		    bridge_off() ? 1 : 0);
		bridge_say(line);
	}
	if (surface == NULL && contents != NULL &&
	    CFGetTypeID((CFTypeRef)contents) == IOSurfaceGetTypeID()) {
		/*
		 * The card layer that gets an IOSurface and not a picture: the
		 * bridge passes it through, so its bytes are the only way to say
		 * whether the window server filled it or left it poisoned. Read
		 * only; two dumps a process, 8 MiB at most.
		 */
		static unsigned dumped;
		IOSurfaceRef shared = (IOSurfaceRef)contents;
		size_t w = IOSurfaceGetWidth(shared);
		size_t h = IOSurfaceGetHeight(shared);
		size_t row = IOSurfaceGetBytesPerRow(shared);
		uint32_t seed = 0;
		char line[240];

		if (bridge_watch_on <= 0) {
			bridge_watch_on = bridge_file_on(
			    "/private/var/vm/mondrian-switch-watch") ? 1 : 0;
		}
		if (bridge_watch_on > 0 && getprogname() != NULL &&
		    strcmp(getprogname(), "SpringBoard") == 0) {
			kern_return_t lock = IOSurfaceLock(shared,
			    kIOSurfaceLockReadOnly, &seed);

			snprintf(line, sizeof(line),
			    "MONDRIAN SW4: surface %zux%zu row %zu lock %d\n",
			    w, h, row, (int)lock);
			bridge_say(line);
			if (lock == 0) {
				const void *base =
				    IOSurfaceGetBaseAddress(shared);
				char path[160];
				int fd = -1;

				if (dumped < 2 && w >= 300 && h >= 500 &&
				    row * h <= 8u * 1024u * 1024u &&
				    base != NULL) {
					snprintf(path, sizeof(path),
					    "/private/var/mobile/Library/"
					    "Preferences/mondrian-card-%zux%zu-"
					    "%zu-%u.bgra", w, h, row, dumped);
					fd = open(path, O_WRONLY | O_CREAT |
					    O_TRUNC, 0666);
					if (fd >= 0) {
						(void)write(fd, base, row * h);
						close(fd);
						dumped++;
					}
				}
				IOSurfaceUnlock(shared,
				    kIOSurfaceLockReadOnly, &seed);
				snprintf(line, sizeof(line),
				    "MONDRIAN SW4: %zux%zu row %zu dumped %s\n",
				    w, h, row, fd >= 0 ? "yes" : "no");
				bridge_say(line);
			}
		}
	}
	if (bridge_original != NULL) {
		bridge_original(self, cmd, contents);
	}
	if (surface != NULL) {
		CFRelease(surface);     /* the contents retain it */
	}
}

static bool bridge_console_open;
static bool bridge_installed;
static bool bridge_told;

/*
 * The view tree of the process that carries this dylib, for the screens no
 * other dump can reach. The hook's deep dump walks SpringBoard's windows, and
 * on the Today view that names only the backdrop and the search pill: the four
 * 192x192 suggestion cards live in the Spotlight process, behind a
 * `_UIPortalView`/`CAPortalLayer`, so the only way to read their class and
 * whether they hold contents is from inside Spotlight -- and Spotlight gets
 * this dylib, not the hook.
 *
 * Armed by /private/var/vm/mondrian-deep-app holding a new number, four dumps
 * per process, like the hook's. The lines go to /dev/console and to a file;
 * the console is dropped for an app on this port, which is why the file exists.
 */
#define BRIDGE_DEEP_MAX 220

static unsigned bridge_deep_prints;

static void
bridge_deep_view(id view, unsigned depth)
{
	id layer, kids;
	const char *name;
	char line[360];
	CGRect frame;
	const char *lname = "-";
	bool has_contents = false;
	unsigned n, i;
	char bg[72] = "bg -";
	CGFloat corner = -1.0;

	if (view == nil || depth > 12 || bridge_deep_prints >= BRIDGE_DEEP_MAX) {
		return;
	}
	name = object_getClassName(view);
	frame = ((CGRect (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("frame"));
	layer = ((id (*)(id, SEL))objc_msgSend)(view, sel_registerName("layer"));
	if (layer != nil) {
		lname = object_getClassName(layer);
		has_contents = ((id (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("contents")) != nil;
		if ([layer respondsToSelector:sel_registerName(
		    "backgroundColor")]) {
			id colour = ((id (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("backgroundColor"));

			if (colour != nil && CFGetTypeID((CFTypeRef)colour) ==
			    CGColorGetTypeID()) {
				size_t parts = CGColorGetNumberOfComponents(
				    (CGColorRef)colour);
				const CGFloat *c = CGColorGetComponents(
				    (CGColorRef)colour);

				bg[0] = '\0';
				snprintf(bg, sizeof(bg), "bg %zu", parts);
				for (size_t k = 0; k < parts && k < 4; k++) {
					snprintf(bg + strlen(bg),
					    sizeof(bg) - strlen(bg),
					    " %.2f", (double)c[k]);
				}
			}
		}
		if ([layer respondsToSelector:sel_registerName(
		    "cornerRadius")]) {
			corner = ((CGFloat (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("cornerRadius"));
		}
	}
	bridge_deep_prints++;
	snprintf(line, sizeof(line),
	    "MONDRIAN APPDEEP: %*s%s %.0f,%.0f %.0fx%.0f layer %s contents %s %s corner %.1f\n",
	    (int)(depth * 2), "", name != NULL ? name : "?",
	    (double)frame.origin.x, (double)frame.origin.y,
	    (double)frame.size.width, (double)frame.size.height, lname,
	    has_contents ? "yes" : "no", bg, (double)corner);
	bridge_say(line);
	bridge_dump_write(line);

	kids = ((id (*)(id, SEL))objc_msgSend)(view, sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_deep_view([(NSArray *)kids objectAtIndex:i], depth + 1);
	}
}

static void
bridge_deep_layer(id layer, unsigned depth, unsigned *printed,
    unsigned *seen)
{
	id kids;
	const char *name;
	CGRect bounds;
	id contents = nil;
	char bg[64] = "bg -";
	float opacity = -1.0f;
	BOOL hidden = NO;
	CGFloat corner = -1.0;
	const char *lname = "-";
	unsigned n, i;

	if (layer == nil || depth > 9 || *seen >= 6000 ||
	    *printed >= 90) {
		return;
	}
	(*seen)++;
	name = object_getClassName(layer);
	bounds = ((CGRect (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("bounds"));
	if ([layer respondsToSelector:sel_registerName("contents")]) {
		contents = ((id (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("contents"));
	}
	if ([layer respondsToSelector:sel_registerName("backgroundColor")]) {
		id colour = ((id (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("backgroundColor"));

		if (colour != nil && CFGetTypeID((CFTypeRef)colour) ==
		    CGColorGetTypeID()) {
			size_t parts = CGColorGetNumberOfComponents(
			    (CGColorRef)colour);
			const CGFloat *c = CGColorGetComponents(
			    (CGColorRef)colour);

			bg[0] = '\0';
			snprintf(bg, sizeof(bg), "bg %zu", parts);
			for (size_t k = 0; k < parts && k < 4; k++) {
				snprintf(bg + strlen(bg),
				    sizeof(bg) - strlen(bg), " %.2f",
				    (double)c[k]);
			}
		}
	}
	if ([layer respondsToSelector:sel_registerName("opacity")]) {
		opacity = ((float (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("opacity"));
	}
	if ([layer respondsToSelector:sel_registerName("isHidden")]) {
		hidden = ((BOOL (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("isHidden"));
	}
	if ([layer respondsToSelector:sel_registerName("cornerRadius")]) {
		corner = ((CGFloat (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("cornerRadius"));
	}
	{
		id delegate = ((id (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("delegate"));

		if (delegate != nil) {
			lname = object_getClassName(delegate);
		}
	}
	if (bounds.size.width >= 300 && bounds.size.height >= 300) {
		char line[320];
		const char *kind = "no";

		if (contents != nil) {
			CFTypeID type = CFGetTypeID((CFTypeRef)contents);

			if (type == IOSurfaceGetTypeID()) {
				kind = "surface";
			} else if (type == CGImageGetTypeID()) {
				kind = "image";
			} else {
				kind = object_getClassName(contents);
			}
		}
		snprintf(line, sizeof(line),
		    "MONDRIAN APPLAYER: %*s%s %.0fx%.0f %s contents %s "
		    "hidden %d opacity %.2f corner %.1f view %s\n",
		    (int)(depth * 2), "", name != NULL ? name : "?",
		    (double)bounds.size.width, (double)bounds.size.height, bg,
		    kind, (int)hidden, (double)opacity, (double)corner, lname);
		bridge_say(line);
		bridge_dump_write(line);
		(*printed)++;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("sublayers"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_deep_layer([(NSArray *)kids objectAtIndex:i],
		    depth + 1, printed, seen);
	}
}

static void
bridge_deep_dump(void)
{
	Class app_cls = objc_getClass("UIApplication");
	id app, windows, scenes;
	char line[160];
	unsigned count, i;
	if (app_cls == NULL) {
		return;
	}
	app = ((id (*)(id, SEL))objc_msgSend)(app_cls,
	    sel_registerName("sharedApplication"));
	if (app == nil) {
		return;
	}
	snprintf(line, sizeof(line), "MONDRIAN APPDEEP: %s pid %d\n",
	    getprogname() != NULL ? getprogname() : "?", getpid());
	bridge_say(line);
	bridge_dump_write(line);

	/*
	 * `-[UIApplication windows]` is empty for a scene-based app (measured
	 * 2026-11-22: Preferences in the foreground answered 0), so the windows
	 * come from each connected scene as well.
	 */
	windows = ((id (*)(id, SEL))objc_msgSend)(app,
	    sel_registerName("windows"));
	count = windows != nil ? (unsigned)[(NSArray *)windows count] : 0;
	for (i = 0; i < count; i++) {
		id window = [(NSArray *)windows objectAtIndex:i];

		snprintf(line, sizeof(line), "MONDRIAN APPDEEP: window %s\n",
		    object_getClassName(window));
		bridge_say(line);
		bridge_dump_write(line);
		bridge_deep_view(window, 1);
		if (bridge_file_on("/private/var/vm/mondrian-deep-layers")) {
			id wlayer = ((id (*)(id, SEL))objc_msgSend)(window,
			    sel_registerName("layer"));
			unsigned printed = 0, seen = 0;

			bridge_deep_layer(wlayer, 1, &printed, &seen);
		}
	}
	scenes = ((id (*)(id, SEL))objc_msgSend)(app,
	    sel_registerName("connectedScenes"));
	count = scenes != nil ? (unsigned)[(NSSet *)scenes count] : 0;
	if (count > 0) {
		NSArray *each = [(NSSet *)scenes allObjects];

		for (i = 0; i < count; i++) {
			id scene = [each objectAtIndex:i];
			id wins = ((id (*)(id, SEL))objc_msgSend)(scene,
			    sel_registerName("windows"));
			unsigned n = wins != nil ?
			    (unsigned)[(NSArray *)wins count] : 0;
			unsigned k;

			for (k = 0; k < n; k++) {
				id window = [(NSArray *)wins objectAtIndex:k];

				snprintf(line, sizeof(line),
				    "MONDRIAN APPDEEP: scene %s window %s\n",
				    object_getClassName(scene),
				    object_getClassName(window));
				bridge_say(line);
				bridge_dump_write(line);
				bridge_deep_view(window, 1);
			}
		}
	}
}

static void
bridge_deep_probe(void)
{
	static unsigned long asked;
	static unsigned dumps;
	FILE *file;
	unsigned long wanted = 0;

	file = fopen("/private/var/vm/mondrian-deep-app", "r");
	if (file == NULL) {
		return;
	}
	if (fscanf(file, "%lu", &wanted) != 1) {
		(void)fclose(file);
		return;
	}
	(void)fclose(file);
	/*
	 * A new number restarts the series. The first dump lands before the app
	 * has a window, so one dump per arm is useless here: an app can be
	 * killed about two seconds after exec (measured 2026-11-22, `exit
	 * Preferences[pid] status 0x9`), which leaves only the dumps that the
	 * half-second timer fits in that life.
	 */
	if (wanted != asked) {
		asked = wanted;
		dumps = 0;
	}
	if (dumps >= 8) {
		return;
	}
	dumps++;
	bridge_deep_dump();
}

/*
 * The app's own picture of itself, at the moment it stops being frontmost.
 * The render server's snapshot of an app context is the broken path on this
 * port (its destination stays unwritten), while the app's window is already
 * correctly composited on screen; UIKit can draw that same hierarchy into a
 * bitmap without the render server. The picture is left as a PNG in
 * Preferences, where SpringBoard's bridge can read it.
 *
 * The drawing and the encode happen on the main queue, inside the
 * will-resign-active notification: the window is still on screen then, and
 * drawViewHierarchyInRect is main-thread-only.
 */
extern void UIGraphicsBeginImageContextWithOptions(CGSize size, BOOL opaque,
    CGFloat scale);
extern CGContextRef UIGraphicsGetCurrentContext(void);
extern id UIGraphicsGetImageFromCurrentImageContext(void);
extern void UIGraphicsEndImageContext(void);
extern id UIImagePNGRepresentation(id image);
extern void UIRectFill(CGRect rect);

/*
 * The window snapshot has no status bar: iOS draws it in a separate window, so
 * the top of drawViewHierarchyInRect comes out transparent and, over the
 * card's black backing, reads as a black band. The app's own background is
 * what is behind the status bar on the glass, so it is painted first.
 */
static void
bridge_fill_window_rect(id window, CGRect rect)
{
	Class color_cls = objc_getClass("UIColor");
	id bg, root, view;
	CGColorRef cg = NULL;

	if (window == nil) {
		return;
	}
	/*
	 * The root view's colour is the app's content background (the window
	 * often carries a dimmer placeholder grey: measured 198 against the
	 * Settings root view's 243). Prefer it.
	 */
	bg = nil;
	root = ((id (*)(id, SEL))objc_msgSend)(window,
	    sel_registerName("rootViewController"));
	if (root != nil) {
		view = ((id (*)(id, SEL))objc_msgSend)(root,
		    sel_registerName("view"));
		if (view != nil) {
			bg = ((id (*)(id, SEL))objc_msgSend)(view,
			    sel_registerName("backgroundColor"));
			if (bg != nil) {
				cg = ((CGColorRef (*)(id, SEL))objc_msgSend)(bg,
				    sel_registerName("CGColor"));
				if (cg != NULL &&
				    CGColorGetAlpha(cg) >= 0.05) {
					bg = ((id (*)(id, SEL))objc_msgSend)(
					    bg, sel_registerName("retain"));
				} else {
					bg = nil;
				}
			}
		}
	}
	if (bg == nil) {
		bg = ((id (*)(id, SEL))objc_msgSend)(window,
		    sel_registerName("backgroundColor"));
	}
	if (bg != nil) {
		cg = ((CGColorRef (*)(id, SEL))objc_msgSend)(bg,
		    sel_registerName("CGColor"));
	}
	if ((bg == nil || cg == NULL || CGColorGetAlpha(cg) < 0.05) &&
	    color_cls != Nil) {
		bg = ((id (*)(id, SEL))objc_msgSend)((id)color_cls,
		    sel_registerName("whiteColor"));
	}
	if (bg == nil) {
		return;
	}
	((void (*)(id, SEL))objc_msgSend)(bg, sel_registerName("setFill"));
	UIRectFill(rect);
}

/*
 * The status bar lives in another window and the hierarchy draw leaves the
 * first rows of the bitmap as render-server garbage (white/black streaks,
 * measured on the Settings PNG). Copy the colour of the first clean row
 * upward so the picture starts with the app's own background. The bitmap
 * context's channel order does not matter: a whole pixel is copied.
 */
static int
bridge_paint_top_from_bitmap(size_t top_px)
{
	CGContextRef ctx = UIGraphicsGetCurrentContext();
	uint8_t *data;
	size_t row, w, h, ref, x, y;
	uint32_t px;
	uint8_t bytes[4];

	if (ctx == NULL) {
		return 0;
	}
	data = CGBitmapContextGetData(ctx);
	row = CGBitmapContextGetBytesPerRow(ctx);
	w = CGBitmapContextGetWidth(ctx);
	h = CGBitmapContextGetHeight(ctx);
	if (data == NULL || row < w * 4 || w == 0 || h == 0) {
		return 0;
	}
	if (top_px >= h) {
		top_px = h / 4;
	}
	ref = top_px + 8;
	if (ref >= h) {
		ref = h - 1;
	}
	memcpy(bytes, data + ref * row + (w / 2) * 4, 4);
	memcpy(&px, bytes, 4);
	for (y = 0; y < top_px; y++) {
		uint8_t *line = data + y * row;

		for (x = 0; x < w; x++) {
			memcpy(line + x * 4, &px, 4);
		}
	}
	return 1;
}

static id
bridge_app_window(void)
{
	Class app_cls = objc_getClass("UIApplication");
	id app, scenes, fallback = nil;

	if (app_cls == Nil) {
		return nil;
	}
	app = ((id (*)(id, SEL))objc_msgSend)((id)app_cls,
	    sel_registerName("sharedApplication"));
	if (app == nil) {
		return nil;
	}
	/*
	 * A scene-based app answers an empty -windows (measured 2026-11-22), so
	 * the windows come from the connected scenes; the foreground-active
	 * scene's key window is the one on the glass.
	 */
	scenes = ((id (*)(id, SEL))objc_msgSend)(app,
	    sel_registerName("connectedScenes"));
	if (scenes != nil) {
		NSArray *each = [(NSSet *)scenes allObjects];
		unsigned count = (unsigned)[each count], i;

		for (i = 0; i < count; i++) {
			id scene = [each objectAtIndex:i];
			id wins = ((id (*)(id, SEL))objc_msgSend)(scene,
			    sel_registerName("windows"));
			unsigned n = wins != nil ?
			    (unsigned)[(NSArray *)wins count] : 0;
			unsigned k;

			for (k = 0; k < n; k++) {
				id window = [(NSArray *)wins objectAtIndex:k];

				if (((BOOL (*)(id, SEL))objc_msgSend)(window,
				    sel_registerName("isKeyWindow"))) {
					return window;
				}
				if (fallback == nil) {
					fallback = window;
				}
			}
		}
	}
	return fallback;
}

/*
 * A hierarchy draw that produced no visible content (a uniform dark frame):
 * seen on the Settings app at resign-active, where the 12.9 KB blank PNG
 * replaced the previous 120 KB picture and left a grey switcher card. Keep
 * the previous PNG instead of publishing a blank one.
 */
static int
bridge_image_is_blank(CGImageRef cg)
{
	CGColorSpaceRef rgb;
	CGContextRef ctx;
	uint8_t small[8 * 16 * 4];
	int lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
	int x, y, c;

	if (cg == NULL) {
		return 0;
	}
	rgb = CGColorSpaceCreateDeviceRGB();
	if (rgb == NULL) {
		return 0;
	}
	memset(small, 0, sizeof(small));
	ctx = CGBitmapContextCreate(small, 8, 16, 8, 8 * 4, rgb,
	    kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
	CGColorSpaceRelease(rgb);
	if (ctx == NULL) {
		return 0;
	}
	CGContextSetInterpolationQuality(ctx, kCGInterpolationLow);
	CGContextDrawImage(ctx, CGRectMake(0, 0, 8, 16), cg);
	CGContextRelease(ctx);
	for (y = 0; y < 16; y++) {
		for (x = 0; x < 8; x++) {
			const uint8_t *p = small + (y * 8 + x) * 4;

			for (c = 0; c < 3; c++) {
				if (p[c] < lo[c]) {
					lo[c] = p[c];
				}
				if (p[c] > hi[c]) {
					hi[c] = p[c];
				}
			}
		}
	}
	return (hi[0] - lo[0]) + (hi[1] - lo[1]) +
	    (hi[2] - lo[2]) < 24;
}

/*
 * On this GLES port a grouped table's systemGroupedBackground (e.g. Settings'
 * 0.95/0.95/0.97 root and table layers) is not painted live, so the app looks
 * flat white, while UIKit's drawViewHierarchy renders the grey grouped
 * backdrop. The launch zoom then crossfades the grey snapshot into the white
 * live app. After the hierarchy draw, the background worker replaces the
 * light neutral grey (238..249 per channel, b-r <= 8) with white before PNG
 * encoding, so the snapshot matches the flat live look.
 */
static void
bridge_flatten_snapshot_gray(CGContextRef ctx, size_t w, size_t h)
{
	uint8_t *data = CGBitmapContextGetData(ctx);
	size_t row = CGBitmapContextGetBytesPerRow(ctx), x, y;

	if (data == NULL || w == 0 || h == 0) {
		return;
	}
	for (y = 0; y < h; y++) {
		uint8_t *line = data + y * row;

		for (x = 0; x < w; x++) {
			uint8_t *p = line + x * 4;
			unsigned r = p[2], g = p[1], b = p[0], a = p[3];

			if (a >= 250 && r >= 238 && r <= 249 &&
			    g >= 238 && g <= 249 && b >= 238 && b <= 251 &&
			    (r > g ? r - g : g - r) <= 3 &&
			    b >= g && b - g <= 8) {
				p[0] = p[1] = p[2] = p[3] = 255;
			}
		}
	}
}

struct bridge_png_task {
	CGImageRef cg;
	char path[240];
	char bid[96];
	int drew;
	int report;
	long long draw_us;
};

/*
 * PNG encoding and the file write do not need the app's main thread: on the
 * card-sized 1080x2400 picture they measured 39-73 ms inside WillResignActive
 * (Settings 38.8 ms, Photos 73.5 ms, 2026-12-18). The hierarchy draw stays on
 * main (UIKit), the encode goes to a background queue and the file is written
 * to a temp name and renamed so SpringBoard never reads a half PNG.
 */
static void
bridge_png_write_async(CGImageRef cg, const char *path, const char *bid,
    int drew, int report, long long draw_us)
{
	struct bridge_png_task *task;

	if (cg == NULL || path == NULL) {
		return;
	}
	task = calloc(1, sizeof(*task));
	if (task == NULL) {
		return;
	}
	task->cg = CGImageRetain(cg);
	snprintf(task->path, sizeof(task->path), "%s", path);
	snprintf(task->bid, sizeof(task->bid), "%s", bid);
	task->drew = drew;
	task->report = report;
	task->draw_us = draw_us;
	{
		static dispatch_queue_t png_queue;
		static dispatch_once_t once;

		dispatch_once(&once, ^{
			png_queue = dispatch_queue_create(
			    "mondrian.bridge.png", DISPATCH_QUEUE_SERIAL);
		});
		if (png_queue == NULL) {
			CGImageRelease(task->cg);
			free(task);
			return;
		}
		dispatch_async(png_queue, ^{
		char tmp[276];
		CFURLRef url;
		CGImageDestinationRef dest;
		bool ok = false;
		long long t0 = bridge_now_us();
		long long t1;
		size_t sw = CGImageGetWidth(task->cg);
		size_t sh = CGImageGetHeight(task->cg);
		CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
		CGContextRef flat = (rgb != NULL && sw != 0 && sh != 0) ?
		    CGBitmapContextCreate(NULL, sw, sh, 8, sw * 4, rgb,
		    kCGImageAlphaPremultipliedFirst |
		    kCGBitmapByteOrder32Little) : NULL;
		CGImageRef encoded = task->cg;

		if (rgb != NULL) {
			CGColorSpaceRelease(rgb);
		}
		if (flat != NULL) {
			CGContextDrawImage(flat,
			    CGRectMake(0, 0, (CGFloat)sw, (CGFloat)sh),
			    task->cg);
			bridge_flatten_snapshot_gray(flat, sw, sh);
			{
				CGImageRef made =
				    CGBitmapContextCreateImage(flat);

				if (made != NULL) {
					encoded = made;
				}
			}
		}
		snprintf(tmp, sizeof(tmp), "%s.tmp", task->path);
		url = CFURLCreateFromFileSystemRepresentation(NULL,
		    (const UInt8 *)tmp, (CFIndex)strlen(tmp), false);
		dest = url != NULL ? CGImageDestinationCreateWithURL(url,
		    CFSTR("public.png"), 1, NULL) : NULL;
		if (url != NULL) {
			CFRelease(url);
		}
		if (dest != NULL) {
			CGImageDestinationAddImage(dest, encoded, NULL);
			ok = CGImageDestinationFinalize(dest);
			CFRelease(dest);
		}
		if (flat != NULL) {
			if (encoded != task->cg) {
				CGImageRelease(encoded);
			}
			CGContextRelease(flat);
		}
		if (ok) {
			ok = rename(tmp, task->path) == 0;
		}
		if (!ok) {
			(void)unlink(tmp);
		}
		t1 = bridge_now_us();
		if (task->report) {
			char line[260];

			snprintf(line, sizeof(line),
			    "APPSNAP %s drew %d draw=%lld png=%lld us async%s",
			    task->bid, task->drew, task->draw_us,
			    t1 - t0, ok ? "" : " failed");
			bridge_chain_line(line);
		}
		CGImageRelease(task->cg);
		free(task);
		});
	}
}

static void
bridge_app_snapshot(int report)
{
	id window = bridge_app_window();
	id image;
	CGRect bounds;
	CGFloat scale;
	const char *bid = "?";
	char path[240];
	char line[260];
	BOOL drew;
	CGImageRef shot = NULL;
	long long snap_t0 = bridge_now_us();
	long long snap_draw = 0;

	if (window == nil) {
		if (report) {
			bridge_chain_line("APPSNAP no window");
		}
		return;
	}
	{
		Class bundle = objc_getClass("NSBundle");

		if (bundle != Nil) {
			id main = ((id (*)(id, SEL))objc_msgSend)((id)bundle,
			    sel_registerName("mainBundle"));
			id name = main != nil ?
			    ((id (*)(id, SEL))objc_msgSend)(main,
			    sel_registerName("bundleIdentifier")) : nil;
			const char *utf8 = name != nil ?
			    ((const char *(*)(id, SEL))objc_msgSend)(name,
			    sel_registerName("UTF8String")) : NULL;

			if (utf8 != NULL) {
				bid = utf8;
			}
		}
	}
	bounds = ((CGRect (*)(id, SEL))objc_msgSend)(window,
	    sel_registerName("bounds"));
	scale = ((CGFloat (*)(id, SEL))objc_msgSend)(window,
	    sel_registerName("contentScaleFactor"));
	if (scale <= 0) {
		scale = 3;
	}
	/*
	 * Cards are 1080x2400 (side) or 1008x2240 (focused); a 2.25x bitmap is
	 * already 1080x2400 in points, so rendering the full 3x 1440x3200 canvas
	 * only burned main-thread time and PNG bytes. The snapshot runs on the
	 * app's main thread as it resigns active, so keep it near the card size.
	 * This port's windows answer contentScaleFactor 1, which produced a
	 * 480x1067 picture stretched 3x on every card and in the launch zoom
	 * (measured: the Settings PNG was 480x1067 with blurry text); ask for
	 * the card's own 2.25x instead.
	 */
	scale = 2.25;
	UIGraphicsBeginImageContextWithOptions(bounds.size, YES, scale);
	bridge_fill_window_rect(window, bounds);
	drew = ((BOOL (*)(id, SEL, CGRect, BOOL))objc_msgSend)(window,
	    sel_registerName("drawViewHierarchyInRect:afterScreenUpdates:"),
	    bounds, NO);
	/*
	 * The top strip comes out as the render server's garbage (the status
	 * bar lives in another window and the hierarchy draw leaves the first
	 * ~12 pt unwritten; measured: rows 0-11 of the 480x1067 Settings PNG
	 * carried white/black streaks). Paint that strip from the clean row
	 * just below it so the launch zoom and the card never show a banded
	 * top.
	 */
	if (!bridge_paint_top_from_bitmap((size_t)(16.0 * scale))) {
		bridge_fill_window_rect(window,
		    CGRectMake(0, 0, bounds.size.width, 16));
	}
	image = UIGraphicsGetImageFromCurrentImageContext();
	UIGraphicsEndImageContext();
	snap_draw = bridge_now_us();
	if (image == nil) {
		snprintf(line, sizeof(line),
		    "APPSNAP %s drew %d no image", bid, (int)drew);
		bridge_chain_line(line);
		return;
	}
	if ([image respondsToSelector:sel_registerName("CGImage")]) {
		shot = ((CGImageRef (*)(id, SEL))objc_msgSend)(
		    image, sel_registerName("CGImage"));

		if (shot != NULL && bridge_image_is_blank(shot)) {
			snprintf(line, sizeof(line),
			    "APPSNAP %s drew %d blank, kept previous", bid,
			    (int)drew);
			bridge_chain_line(line);
			return;
		}
	}
	if (shot == NULL) {
		snprintf(line, sizeof(line),
		    "APPSNAP %s drew %d no png", bid, (int)drew);
		bridge_chain_line(line);
		return;
	}
	snprintf(path, sizeof(path),
	    "/private/var/mobile/Library/Preferences/"
	    "mondrian-app-snap-%s.png", bid);
	bridge_png_write_async(shot, path, bid, (int)drew, report,
	    snap_draw - snap_t0);
}

/*
 * The switcher asks for a card's snapshot the moment it opens, and a
 * noninteractive activation (the ring's trigger) completes that request in
 * SpringBoard before the app has processed WillResignActive and written its
 * PNG; the card then keeps the server's black placeholder. Keep the PNG fresh
 * while the app is foreground so the first request already finds it. Every
 * two seconds is cheap relative to a frame here and leaves the resign-active
 * write to capture the exact final state.
 */
static void
bridge_app_snapshot_tick(void)
{
	static unsigned tick;
	static bool captured_once;
	Class app_cls;
	id app;
	long state;

	if (getprogname() == NULL || strcmp(getprogname(), "SpringBoard") == 0) {
		return;
	}
	/*
	 * Every two seconds this used to draw the whole window hierarchy and
	 * PNG-encode it on the app's main thread, a periodic multi-frame hitch
	 * in every app. The resign-active notification is the real snapshot;
	 * keep only one early capture for an app that has never resigned, and
	 * let the explicit test marker restore the periodic one for the
	 * noninteractive switcher trigger.
	 */
	if (bridge_file_byte("/private/var/vm/mondrian-snap-tick") != '1') {
		if (captured_once || ++tick < 8) {
			return;
		}
		captured_once = true;
	} else {
		if (++tick % 4 != 0) {
			return;
		}
	}
	app_cls = objc_getClass("UIApplication");
	if (app_cls == Nil) {
		return;
	}
	app = ((id (*)(id, SEL))objc_msgSend)((id)app_cls,
	    sel_registerName("sharedApplication"));
	if (app == nil) {
		return;
	}
	state = ((long (*)(id, SEL))objc_msgSend)(app,
	    sel_registerName("applicationState"));
	if (state != 0) {		/* UIApplicationStateActive */
		return;
	}
	bridge_app_snapshot(0);
}

static double bridge_app_snap_last;

static void
bridge_app_snapshot_watch(void)
{
	static bool once;
	Class center_cls, queue_cls;
	id center, queue;
	void (^handler)(id);

	if (once || getprogname() == NULL ||
	    strcmp(getprogname(), "SpringBoard") == 0) {
		return;
	}
	center_cls = objc_getClass("NSNotificationCenter");
	queue_cls = objc_getClass("NSOperationQueue");
	if (center_cls == Nil || queue_cls == Nil) {
		return;
	}
	once = true;
	center = ((id (*)(id, SEL))objc_msgSend)((id)center_cls,
	    sel_registerName("defaultCenter"));
	queue = ((id (*)(id, SEL))objc_msgSend)((id)queue_cls,
	    sel_registerName("mainQueue"));
	if (center == nil || queue == nil) {
		return;
	}
	handler = ^(id note) {
		struct timeval tv;
		double now;

		(void)note;
		/*
		 * WillResignActive and DidEnterBackground arrive back to back;
		 * the second capture is the same frame twice on the app's main
		 * thread while the switcher animation is starting.
		 */
		gettimeofday(&tv, NULL);
		now = (double)tv.tv_sec + (double)tv.tv_usec / 1000000.0;
		if (now - bridge_app_snap_last < 1.0) {
			return;
		}
		bridge_app_snap_last = now;
		bridge_app_snapshot(1);
	};
	((id (*)(id, SEL, id, id, id, void (^)(id)))objc_msgSend)(center,
	    sel_registerName("addObserverForName:object:queue:usingBlock:"),
	    CFSTR("UIApplicationWillResignActiveNotification"), nil, queue,
	    handler);
	((id (*)(id, SEL, id, id, id, void (^)(id)))objc_msgSend)(center,
	    sel_registerName("addObserverForName:object:queue:usingBlock:"),
	    CFSTR("UIApplicationDidEnterBackgroundNotification"), nil, queue,
	    handler);
	bridge_chain_line("APPSNAP watching");
}

/* Armed by /private/var/vm/mondrian-switch-test, read from the main-queue timer. */
static int bridge_switch_added;

static void
bridge_switch_test(void)
{
	Class app_cls, switch_cls;
	id app, windows, window, sw;
	unsigned count, i;
	char line[200];

	if (bridge_switch_added ||
	    !bridge_file_on("/private/var/vm/mondrian-switch-test")) {
		return;
	}
	if (getprogname() != NULL && strcmp(getprogname(), "SpringBoard") == 0) {
		return;
	}
	app_cls = objc_getClass("UIApplication");
	switch_cls = objc_getClass("UISwitch");
	if (app_cls == Nil || switch_cls == Nil) {
		return;
	}
	app = ((id (*)(id, SEL))objc_msgSend)((id)app_cls,
	    sel_registerName("sharedApplication"));
	windows = app != nil ?
	    ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("windows")) : nil;
	count = windows != nil ? (unsigned)[(NSArray *)windows count] : 0;
	for (i = 0; i < count; i++) {
		window = [(NSArray *)windows objectAtIndex:i];
		if (window == nil ||
		    ((BOOL (*)(id, SEL))objc_msgSend)(window,
		    sel_registerName("isHidden"))) {
			continue;
		}
		sw = ((id (*)(id, SEL))objc_msgSend)((id)switch_cls,
		    sel_registerName("alloc"));
		sw = ((id (*)(id, SEL, CGRect))objc_msgSend)(sw,
		    sel_registerName("initWithFrame:"),
		    CGRectMake(40, 200, 51, 31));
		((void (*)(id, SEL, BOOL))objc_msgSend)(sw,
		    sel_registerName("setOn:"), NO);
		((void (*)(id, SEL, id))objc_msgSend)(window,
		    sel_registerName("addSubview:"), sw);
		sw = ((id (*)(id, SEL))objc_msgSend)((id)switch_cls,
		    sel_registerName("alloc"));
		sw = ((id (*)(id, SEL, CGRect))objc_msgSend)(sw,
		    sel_registerName("initWithFrame:"),
		    CGRectMake(140, 200, 51, 31));
		((void (*)(id, SEL, BOOL))objc_msgSend)(sw,
		    sel_registerName("setOn:"), YES);
		((void (*)(id, SEL, id))objc_msgSend)(window,
		    sel_registerName("addSubview:"), sw);
		bridge_switch_added = 1;
		snprintf(line, sizeof(line),
		    "MONDRIAN BRIDGE[%d]: switch test added in %s\n", getpid(),
		    getprogname() != NULL ? getprogname() : "?");
		bridge_say(line);
		return;
	}
}

/*
 * The foreground app's switcher card hosts a live scene view
 * (SBDeviceApplicationSceneView's remote CALayerHost) that draws nothing on
 * this GLES port; a populated SBAppSwitcherReusableSnapshotView sits beside it
 * under the same page view but stays hidden/transparent until the live overlay
 * is handed off, which never happens while the scene is live. While the
 * switcher window is visible, hide the live SBHitTestExtendedView branch and
 * reveal the snapshot branch (hidden NO, alpha 1) for every page that has both.
 */
static id
bridge_find_view(id view, const char *needle, int depth)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 24) {
		return nil;
	}
	cn = object_getClassName(view);
	if (cn != NULL && strstr(cn, needle) != NULL) {
		return view;
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return nil;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[kids count] : 0;
	for (i = 0; i < n; i++) {
		id found = bridge_find_view([kids objectAtIndex:i], needle,
		    depth + 1);

		if (found != nil) {
			return found;
		}
	}
	return nil;
}

static bool
bridge_view_has_picture(id view, int depth)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 10) {
		return false;
	}
	cn = object_getClassName(view);
	if (cn != NULL && [view respondsToSelector:sel_registerName("image")]) {
		id image = ((id (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("image"));

		if (image != nil && [image respondsToSelector:
		    sel_registerName("CGImage")]) {
			CGImageRef cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(
			    image, sel_registerName("CGImage"));

			if (cg != NULL && !bridge_image_is_blank(cg)) {
				return true;
			}
		}
	}
	if ([view respondsToSelector:sel_registerName("layer")]) {
		id layer = ((id (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("layer"));

		if (layer != nil && [layer respondsToSelector:
		    sel_registerName("contents")]) {
			id contents = ((id (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("contents"));

			if (contents != NULL && CFGetTypeID((CFTypeRef)contents) ==
			    CGImageGetTypeID() &&
			    !bridge_image_is_blank((CGImageRef)contents)) {
				return true;
			}
		}
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return false;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		if (bridge_view_has_picture([(NSArray *)kids objectAtIndex:i],
		    depth + 1)) {
			return true;
		}
	}
	return false;
}

/*
 * During the interactive swipe up from an open app the switcher window is
 * already visible while the snapshot request for the foreground card has not
 * completed: hiding the live portal there leaves the card a black rectangle
 * with black bands as it moves (measured 2026-12-18, held mid-swipe capture).
 * Only swap to the snapshot once the view actually holds a drawn picture.
 */
static bool
bridge_snapshot_ready(id snap)
{
	id layer;
	id contents;

	if (snap == nil) {
		return false;
	}
	if ([snap respondsToSelector:sel_registerName("layer")]) {
		layer = ((id (*)(id, SEL))objc_msgSend)(snap,
		    sel_registerName("layer"));
		if (layer != nil && [layer respondsToSelector:
		    sel_registerName("contents")]) {
			contents = ((id (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("contents"));
			if (contents != NULL &&
			    CFGetTypeID((CFTypeRef)contents) == CGImageGetTypeID() &&
			    !bridge_image_is_blank((CGImageRef)contents)) {
				return true;
			}
		}
	}
	return bridge_view_has_picture(snap, 0);
}

/* The snapshot view is a container whose UIImageView descendants stay
 * hidden/transparent until SpringBoard's own handoff; during the interactive
 * app-close gesture that handoff has not run yet, so show the whole subtree
 * once a real picture is there. */
static void
bridge_snapshot_reveal(id view, int depth)
{
	NSArray *kids;
	unsigned n, i;

	if (view == nil || depth > 8) {
		return;
	}
	if ([view respondsToSelector:sel_registerName("isHidden")] &&
	    ((BOOL (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("isHidden"))) {
		((void (*)(id, SEL, BOOL))objc_msgSend)(view,
		    sel_registerName("setHidden:"), NO);
	}
	/*
	 * Do not force alpha to 1 on every descendant: the snapshot subtree
	 * carries intentionally transparent layers (the SBCrossfadeView's
	 * second snapshot image, the SBWallpaperEffectView with its blank
	 * PBUIFakeBlurView). Raising them exposed blank/stale layers over the
	 * card (black/flat flicker and bands during the switcher animation).
	 */
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_snapshot_reveal([(NSArray *)kids objectAtIndex:i],
		    depth + 1);
	}
}

/*
 * The focused card's server snapshot is black on this renderer during the
 * interactive app-close gesture (measured 2026-12-18: the snapshot view holds
 * an XBApplicationSnapshotImage 1007x2240 while the app's own PNG, 480x1067,
 * is the picture the bridge already cached for that bundle id). Put that PNG
 * on the image view itself; it is the same substitution the non-interactive
 * switcher gets through the snapshot cache, just applied to the visible view.
 */
static bool
bridge_snapshot_set_image(id iv, const char *bid, CGImageRef src)
{
	Class ui;
	id img;

	if (iv == nil || src == NULL || ![iv respondsToSelector:
	    sel_registerName("setImage:")]) {
		return false;
	}
	if ([iv respondsToSelector:sel_registerName("image")]) {
		id cur = ((id (*)(id, SEL))objc_msgSend)(iv,
		    sel_registerName("image"));

		if (cur != nil && [cur respondsToSelector:
		    sel_registerName("CGImage")]) {
			CGImageRef cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(
			    cur, sel_registerName("CGImage"));

			if (bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
				char dl[200];

				snprintf(dl, sizeof(dl),
				    "SWSET iv=%s bid=%s cg=%p src=%p%s",
				    object_getClassName(iv), bid, (void *)cg,
				    (void *)src, cg == src ? " same" : "");
				bridge_chain_line(dl);
			}
			/* Only the PNG the bridge installed counts as ready;
			 * a same-size non-blank server snapshot was the black
			 * card. */
			if (cg == src) {
				return true;
			}
		} else if (bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
			char dl[200];

			snprintf(dl, sizeof(dl), "SWSET iv=%s bid=%s cur=nil/no-cg src=%p",
			    object_getClassName(iv), bid, (void *)src);
			bridge_chain_line(dl);
		}
	} else if (bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
		char dl[200];

		snprintf(dl, sizeof(dl), "SWSET iv=%s bid=%s no-image-selector",
		    object_getClassName(iv), bid);
		bridge_chain_line(dl);
	}
	ui = objc_getClass("UIImage");
	if (ui == Nil) {
		return false;
	}
	img = ((id (*)(id, SEL))objc_msgSend)((id)ui,
	    sel_registerName("alloc"));
	if (img != nil) {
		img = ((id (*)(id, SEL, CGImageRef, CGFloat, long))
		    objc_msgSend)(img,
		    sel_registerName("initWithCGImage:scale:orientation:"),
		    src, (CGFloat)1.0, 0L);
	}
	if (img == nil) {
		return false;
	}
	((void (*)(id, SEL, id))objc_msgSend)(iv,
	    sel_registerName("setImage:"), img);
	{
		char line[180];

		snprintf(line, sizeof(line),
		    "SWLIVE snapshot image %s %zux%zu", bid,
		    CGImageGetWidth(src), CGImageGetHeight(src));
		bridge_chain_line(line);
	}
	return true;
}

static void
bridge_snapshot_fix_walk(id view, const char *bid, CGImageRef src, int depth,
    int *found, bool *ready)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 12) {
		return;
	}
	cn = object_getClassName(view);
	if (cn != NULL && strstr(cn, "SBSwitcherSnapshotImageView") != NULL) {
		(*found)++;
		if (bridge_snapshot_set_image(view, bid, src)) {
			*ready = true;
		}
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_snapshot_fix_walk([(NSArray *)kids objectAtIndex:i],
		    bid, src, depth + 1, found, ready);
	}
}

static bool
bridge_fix_snapshot_image(id page, id snap)
{
	static int said;
	char bid[96];
	CGImageRef src;
	int found = 0;
	bool ready = false;

	bridge_card_bid(page, bid, sizeof(bid));
	if (bid[0] == '\0') {
		bridge_card_bid(snap, bid, sizeof(bid));
	}
	src = bridge_app_image_for(bid);
	if (!said && bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
		char dl[220];

		said = 1;
		snprintf(dl, sizeof(dl), "SWFIX snap=%s bid='%s' src=%p",
		    snap != nil ? object_getClassName(snap) : "(nil)",
		    bid, (void *)src);
		bridge_chain_line(dl);
	}
	if (src == NULL) {
		return false;
	}
	/* Apply the app PNG to every snapshot image view in the subtree: the
	 * visible one can be the second SBSwitcherSnapshotImageView inside
	 * SBCrossfadeView, not the hidden first one bridge_find_view found. */
	bridge_snapshot_fix_walk(snap, bid, src, 0, &found, &ready);
	if (found == 0) {
		id iv = bridge_find_view(snap, "UIImageView", 0);

		if (iv != nil && bridge_snapshot_set_image(iv, bid, src)) {
			ready = true;
		}
	}
	if (bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
		char dl[220];

		(void)said;
		snprintf(dl, sizeof(dl),
		    "SWFIX done bid='%s' found=%d ready=%d", bid, found,
		    (int)ready);
		bridge_chain_line(dl);
	}
	return ready;
}

static void
bridge_tree_dump(id view, int depth, int *budget)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;
	CGRect b;
	BOOL hidden = NO;
	CGFloat alpha = 1.0;
	char extra[200] = "";
	char line[400];

	if (view == nil || depth > 7 || *budget <= 0) {
		return;
	}
	b = ((CGRect (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("bounds"));
	if ([view respondsToSelector:sel_registerName("isHidden")]) {
		hidden = ((BOOL (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("isHidden"));
	}
	if ([view respondsToSelector:sel_registerName("alpha")]) {
		alpha = ((CGFloat (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("alpha"));
	}
	if ([view respondsToSelector:sel_registerName("image")]) {
		id img = ((id (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("image"));

		if (img != nil) {
			CGImageRef cg = NULL;
			if ([img respondsToSelector:sel_registerName("CGImage")]) {
				cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(img,
				    sel_registerName("CGImage"));
			}
			snprintf(extra + strlen(extra),
			    sizeof(extra) - strlen(extra),
			    " img %s %zux%zu blank %d",
			    object_getClassName(img),
			    cg != NULL ? CGImageGetWidth(cg) : 0,
			    cg != NULL ? CGImageGetHeight(cg) : 0,
			    cg != NULL ? (int)bridge_image_is_blank(cg) : -1);
		}
	}
	if ([view respondsToSelector:sel_registerName("layer")]) {
		id layer = ((id (*)(id, SEL))objc_msgSend)(view,
		    sel_registerName("layer"));

		if (layer != nil && [layer respondsToSelector:
		    sel_registerName("contents")]) {
			id contents = ((id (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("contents"));

			if (contents != NULL) {
				CFTypeID tid = CFGetTypeID((CFTypeRef)contents);
				if (tid == CGImageGetTypeID()) {
					CGImageRef cg = (CGImageRef)contents;

					snprintf(extra + strlen(extra),
					    sizeof(extra) - strlen(extra),
					    " layerCG %zux%zu blank %d",
					    CGImageGetWidth(cg),
					    CGImageGetHeight(cg),
					    (int)bridge_image_is_blank(cg));
				} else {
					snprintf(extra + strlen(extra),
					    sizeof(extra) - strlen(extra),
					    " layer %s",
					    object_getClassName(contents));
				}
			}
			if ([layer respondsToSelector:
			    sel_registerName("shadowOpacity")]) {
				float so = ((float (*)(id, SEL))objc_msgSend)(layer,
				    sel_registerName("shadowOpacity"));
				CGFloat sr = [layer respondsToSelector:
				    sel_registerName("shadowRadius")] ?
				    ((CGFloat (*)(id, SEL))objc_msgSend)(layer,
				    sel_registerName("shadowRadius")) : 0;

				if (so > 0.001f || sr > 0.001) {
					snprintf(extra + strlen(extra),
					    sizeof(extra) - strlen(extra),
					    " shadow %.3f/r%.1f", (double)so,
					    (double)sr);
				}
			}
			if ([layer respondsToSelector:
			    sel_registerName("cornerRadius")]) {
				CGFloat cr = ((CGFloat (*)(id, SEL))objc_msgSend)(
				    layer, sel_registerName("cornerRadius"));

				if (cr > 0.001) {
					snprintf(extra + strlen(extra),
					    sizeof(extra) - strlen(extra),
					    " corner %.1f", (double)cr);
				}
			}
		}
	}
	cn = object_getClassName(view);
	snprintf(line, sizeof(line),
	    "BRTREE %*s%s %.0fx%.0f hid %d a %.2f%s",
	    depth * 2, "", cn != NULL ? cn : "?",
	    (double)b.size.width, (double)b.size.height,
	    (int)hidden, (double)alpha, extra);
	bridge_chain_line(line);
	(*budget)--;
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_tree_dump([(NSArray *)kids objectAtIndex:i],
		    depth + 1, budget);
	}
}

/*
 * The five class searches a switcher page used to need were five separate
 * recursive scans of its subtree, and the timer ran the whole page walk every
 * 500 ms for the first three seconds of a switcher open - exactly when the
 * user starts dragging between cards, and heavy enough that the walk had to
 * be throttled later. Collect the parts in one pass, and remember a page's
 * fixed snapshot image view so a settled page costs one property read.
 */
typedef struct {
	id live;
	id snap;
	id liveRoot;
	id shadow;
	id wallpaper;
	bool sceneInLive;
} bridge_page_parts;

static void
bridge_collect_parts(id view, int depth, bool inLive,
    bridge_page_parts *p)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 24) {
		return;
	}
	cn = object_getClassName(view);
	if (cn != NULL) {
		if (p->live == nil &&
		    strstr(cn, "SBDeviceApplicationSceneView") != NULL) {
			p->live = view;
		}
		if (p->snap == nil &&
		    strstr(cn, "SBAppSwitcherReusableSnapshotView") != NULL) {
			p->snap = view;
		}
		if (p->liveRoot == nil &&
		    strstr(cn, "SBHitTestExtendedView") != NULL) {
			p->liveRoot = view;
			inLive = true;
		}
		if (inLive &&
		    strstr(cn, "SBDeviceApplicationSceneView") != NULL) {
			p->sceneInLive = true;
		}
		if (p->shadow == nil &&
		    strstr(cn, "SBAppSwitcherPageShadowView") != NULL) {
			p->shadow = view;
		}
		if (p->wallpaper == nil &&
		    strstr(cn, "SBWallpaperEffectView") != NULL) {
			p->wallpaper = view;
		}
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_collect_parts([kids objectAtIndex:i], depth + 1,
		    inLive, p);
	}
}

#define BRIDGE_PGCACHE 8
struct bridge_page_cache {
	id snap;
	id iv;
	CGImageRef src;
};

static struct bridge_page_cache bridge_page_cache[BRIDGE_PGCACHE];

static void
bridge_page_cache_clear(void)
{
	unsigned i;

	for (i = 0; i < BRIDGE_PGCACHE; i++) {
		bridge_page_cache[i].snap = nil;
		bridge_page_cache[i].iv = nil;
		bridge_page_cache[i].src = NULL;
	}
}

static bool
bridge_page_cache_ok(id snap, CGImageRef src)
{
	unsigned i;

	if (snap == nil || src == NULL) {
		return false;
	}
	for (i = 0; i < BRIDGE_PGCACHE; i++) {
		struct bridge_page_cache *e = &bridge_page_cache[i];
		id image;
		CGImageRef cg;

		if (e->snap != snap || e->src != src || e->iv == nil) {
			continue;
		}
		if (((BOOL (*)(id, SEL))objc_msgSend)(e->iv,
		    sel_registerName("isHidden"))) {
			return false;
		}
		if (![e->iv respondsToSelector:sel_registerName("image")]) {
			return false;
		}
		image = ((id (*)(id, SEL))objc_msgSend)(e->iv,
		    sel_registerName("image"));
		if (image == nil || ![image respondsToSelector:
		    sel_registerName("CGImage")]) {
			return false;
		}
		cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(image,
		    sel_registerName("CGImage"));
		return cg == src;
	}
	return false;
}

static void
bridge_page_cache_put(id snap, id iv, CGImageRef src)
{
	unsigned i;
	unsigned slot = 0;

	if (snap == nil || iv == nil || src == NULL) {
		return;
	}
	for (i = 0; i < BRIDGE_PGCACHE; i++) {
		if (bridge_page_cache[i].snap == snap) {
			slot = i;
			goto store;
		}
		if (bridge_page_cache[i].snap == nil) {
			slot = i;
			goto store;
		}
	}
	slot = (unsigned)((unsigned long)snap % BRIDGE_PGCACHE);
store:
	bridge_page_cache[slot].snap = snap;
	bridge_page_cache[slot].iv = iv;
	bridge_page_cache[slot].src = src;
}

static void
bridge_switcher_walk(id view, int depth, int mode)
{
	NSArray *kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 24) {
		return;
	}
	cn = object_getClassName(view);
	if (cn != NULL && strstr(cn, "SBAppSwitcherPageView") != NULL) {
		static int dumped;
		bridge_page_parts parts;
		id live, snap, liveRoot, shadow, wallpaper;
		bool ready = false;
		bool cache_hit = false;

		memset(&parts, 0, sizeof(parts));
		bridge_collect_parts(view, 0, false, &parts);
		live = parts.live;
		snap = parts.snap;
		liveRoot = parts.liveRoot;
		shadow = parts.shadow;
		wallpaper = parts.wallpaper;
		if (!dumped && mode != 0 &&
		    bridge_file_on("/private/var/vm/mondrian-swlive-dump")) {
			int budget = 120;

			dumped = 1;
			bridge_chain_line("BRTREE begin");
			bridge_tree_dump(view, 0, &budget);
			bridge_chain_line("BRTREE end");
		}

		/*
		 * The card's shadow view (SBAppSwitcherPageShadowView -> SBFView)
		 * draws with the CA shadow/filter path, which on this GLES port
		 * leaves horizontal and vertical striped bands around the rounded
		 * card edges (measured 2026-12-18: a settled switcher capture
		 * showed green/grey lines in the card's top strip and along its
		 * right edge; hiding this view removed every one of them, see
		 * out/noshadow2.png against out/static-a.png). The shadow is
		 * cosmetic; the banded card is not. /private/var/vm/
		 * mondrian-card-shadow puts it back for an A/B.
		 */
		{
			if (shadow != nil && !((BOOL (*)(id, SEL))objc_msgSend)(
			    shadow, sel_registerName("isHidden")) &&
			    !bridge_file_on(
			    "/private/var/vm/mondrian-card-shadow")) {
				static bool shadow_said;

				((void (*)(id, SEL, BOOL))objc_msgSend)(shadow,
				    sel_registerName("setHidden:"), YES);
				if (!shadow_said) {
					shadow_said = true;
					bridge_chain_line(
					    "SWLIVE hid card shadow view");
				}
			}
		}

		/*
		 * Each switcher page carries an SBWallpaperEffectView ->
		 * PBUIFakeBlurView -> PBUISnapshotReplicaView subtree
		 * (measured 2026-12-18 from the page dump: alpha 0.32, its
		 * UIImageView carries a blank 1080x2400 image). It is a
		 * full-screen fake-blur layer per card during the carousel
		 * drag; the real switcher backdrop already comes from the
		 * switcher window, so hide this copy unless the A/B marker
		 * /private/var/vm/mondrian-card-wallpaper asks for it.
		 */
		if (wallpaper != nil &&
		    !((BOOL (*)(id, SEL))objc_msgSend)(wallpaper,
		    sel_registerName("isHidden")) &&
		    !bridge_file_on("/private/var/vm/mondrian-card-wallpaper")) {
			static bool wallpaper_said;

			((void (*)(id, SEL, BOOL))objc_msgSend)(wallpaper,
			    sel_registerName("setHidden:"), YES);
			if (!wallpaper_said) {
				wallpaper_said = true;
				bridge_chain_line("SWLIVE hid card wallpaper effect");
			}
		}

		/* Mode 1 is the settled switcher; mode 2 is the active close
		 * gesture that opened the switcher (swipe up from an app); mode
		 * 3 is a gesture transaction while the switcher was already
		 * settled (card drag or app-open zoom), which must leave the
		 * page alone; mode 4 is the pre-presentation swipe: the
		 * switcher window (and its card) is already on screen while
		 * isAnySwitcherVisible is still false. Mode 4 only reveals the
		 * snapshot subtree (alpha 1, image = app PNG); it does not hide
		 * the live portal, because that portal is the app's own card
		 * until the switcher presents. Measured 2026-12-18: on a fresh
		 * SpringBoard the snapshot view starts at alpha 0 and holding
		 * the swipe showed the black live portal with
		 * `SWLIVE page mode=2 liveHid=0 snapA=0.00 ready=1` until the
		 * walk ran after presentation; revealing it before
		 * presentation makes the snapshot (child above the portal)
		 * cover the black portal for the whole gesture. */
		if ((mode == 1 || mode == 2 || mode == 4) && snap != nil) {
			char bid[96];
			CGImageRef src = NULL;

			bridge_card_bid(view, bid, sizeof(bid));
			if (bid[0] == '\0') {
				bridge_card_bid(snap, bid, sizeof(bid));
			}
			if (bid[0] != '\0') {
				src = bridge_app_image_for(bid);
			}
			if (bridge_page_cache_ok(snap, src)) {
				ready = true;
				cache_hit = true;
			} else {
				if (bridge_fix_snapshot_image(view, snap)) {
					ready = true;
				} else if (bridge_snapshot_ready(snap)) {
					ready = true;
				}
			}
		}

		if (bridge_file_on("/private/var/vm/mondrian-swlive-dump") &&
		    live != nil && snap != nil && liveRoot != nil) {
			static int last_state = -1;
			BOOL lh = ((BOOL (*)(id, SEL))objc_msgSend)(liveRoot,
			    sel_registerName("isHidden"));
			CGFloat sa = ((CGFloat (*)(id, SEL))objc_msgSend)(snap,
			    sel_registerName("alpha"));
			bool pic = ready || bridge_snapshot_ready(snap);
			int state = (mode << 9) | ((int)pic << 8) |
			    ((int)lh << 4) | ((int)(sa * 10.0f) & 0xf);

			if (state != last_state) {
				char sl[220];

				last_state = state;
				snprintf(sl, sizeof(sl),
				    "SWLIVE page mode=%d liveHid=%d snapA=%.2f "
				    "ready=%d", mode, (int)lh, (double)sa,
				    (int)pic);
				bridge_chain_line(sl);
			}
		}
		if (live != nil && snap != nil && liveRoot != nil &&
		    parts.sceneInLive) {
			BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(
			    liveRoot, sel_registerName("isHidden"));

			if ((mode == 1 || mode == 2 || mode == 4) && !hidden &&
			    ready) {
				((void (*)(id, SEL, BOOL))objc_msgSend)(
				    liveRoot, sel_registerName("setHidden:"),
				    YES);
				bridge_chain_line(
				    "SWLIVE hid live portal view");
			} else if (mode == 0 && hidden) {
				/* The same view is the app's visible scene when
				 * it leaves the switcher; restoring it keeps a
				 * foreground app from staying black. */
				((void (*)(id, SEL, BOOL))objc_msgSend)(
				    liveRoot, sel_registerName("setHidden:"),
				    NO);
				bridge_chain_line(
				    "SWLIVE restored live portal view");
			}
		}
		if ((mode == 1 || mode == 2 || mode == 4) && snap != nil &&
		    ready) {
			id node = snap;
			int steps = 0;

			while (node != nil && node != view && steps++ < 8) {
				BOOL sh = ((BOOL (*)(id, SEL))
				    objc_msgSend)(node,
				    sel_registerName("isHidden"));
				CGFloat al = ((CGFloat (*)(id, SEL))
				    objc_msgSend)(node,
				    sel_registerName("alpha"));

				if (sh) {
					((void (*)(id, SEL, BOOL))
					    objc_msgSend)(node,
					    sel_registerName("setHidden:"), NO);
					bridge_chain_line(
					    "SWLIVE showed snapshot view");
				}
				if (al < 0.99) {
					((void (*)(id, SEL, CGFloat))
					    objc_msgSend)(node,
					    sel_registerName("setAlpha:"),
					    (CGFloat)1.0);
					bridge_chain_line(
					    "SWLIVE snapshot alpha 1");
				}
				if (![node respondsToSelector:
				    sel_registerName("superview")]) {
					break;
				}
				node = ((id (*)(id, SEL))objc_msgSend)(node,
				    sel_registerName("superview"));
			}
			if (!cache_hit) {
				char bid[96];
				CGImageRef src = NULL;
				id iv;

				bridge_snapshot_reveal(snap, 0);
				bridge_card_bid(view, bid, sizeof(bid));
				if (bid[0] == '\0') {
					bridge_card_bid(snap, bid, sizeof(bid));
				}
				if (bid[0] != '\0') {
					src = bridge_app_image_for(bid);
				}
				iv = bridge_find_view(snap,
				    "SBSwitcherSnapshotImageView", 0);
				if (iv == nil) {
					iv = bridge_find_view(snap,
					    "UIImageView", 0);
				}
				if (src != NULL) {
					bridge_page_cache_put(snap, iv, src);
				}
			}
		}
		return;
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[kids count] : 0;
	for (i = 0; i < n; i++) {
		bridge_switcher_walk([kids objectAtIndex:i], depth + 1,
		    mode);
	}
}

static volatile int bridge_switcher_force;

static void
bridge_switcher_live_fix(void)
{
	Class app_cls, coord_cls;
	id app, wins;
	id coordinator = nil;
	int presented, mode, force;
	unsigned n, i;
	static int last_presented = -1;
	static unsigned open_ticks;
	long long fix_start = bridge_now_us();
	long long walk_us = 0;
	long long fix_us;
	bool mode_changed = false;

	if (getprogname() == NULL || strcmp(getprogname(), "SpringBoard") != 0) {
		bridge_switcher_force = 0;
		return;
	}
	bridge_switcher_view_hooks();
	force = bridge_switcher_force;
	bridge_switcher_force = 0;
	/* The switcher window is visible during an app-open transition too;
	 * hiding its live portal view then leaves the just-opened app black.
	 * Only the coordinator knows that the switcher is actually presented. */
	coord_cls = objc_getClass("SBMainSwitcherControllerCoordinator");
	if (coord_cls != Nil &&
	    [(id)coord_cls respondsToSelector:sel_registerName("sharedInstance")]) {
		coordinator = ((id (*)(id, SEL))objc_msgSend)((id)coord_cls,
		    sel_registerName("sharedInstance"));
	}
	if (coordinator == nil || ![coordinator respondsToSelector:
	    sel_registerName("isAnySwitcherVisible")]) {
		return;
	}
	presented = ((BOOL (*)(id, SEL))objc_msgSend)(coordinator,
	    sel_registerName("isAnySwitcherVisible")) ? 1 : 0;
	app_cls = objc_getClass("UIApplication");
	if (app_cls == Nil) {
		return;
	}
	app = ((id (*)(id, SEL))objc_msgSend)((id)app_cls,
	    sel_registerName("sharedApplication"));
	if (app == nil) {
		return;
	}
	wins = ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("windows"));
	n = wins != nil ? (unsigned)[(NSArray *)wins count] : 0;
	{
		bool any_win_visible = false;
		CGFloat win_alpha = 0;
		id tx = nil;

		for (i = 0; i < n; i++) {
			id w = [(NSArray *)wins objectAtIndex:i];
			const char *cn = object_getClassName(w);
			CGFloat wa;

			if (cn == NULL || strstr(cn, "Switcher") == NULL) {
				continue;
			}
			if (((BOOL (*)(id, SEL))objc_msgSend)(w,
			    sel_registerName("isHidden"))) {
				continue;
			}
			wa = ((CGFloat (*)(id, SEL))objc_msgSend)(w,
			    sel_registerName("alpha"));
			if (wa > win_alpha) {
				win_alpha = wa;
			}
			/* A non-hidden window behind a running app still exists
			 * with alpha 0: only an on-screen card counts as the
			 * pre-presentation swipe. */
			if (wa > 0.01) {
				any_win_visible = true;
			}
		}
		(void)win_alpha;
		/* During the interactive swipe up from an open app the switcher
		 * window and its card are already on screen while the
		 * coordinator still reports not presented (mode 4). Reveal the
		 * snapshot there so the card never shows the black live portal;
		 * only the presented switcher hides that portal (modes 1/2),
		 * and leaving the switcher restores it (mode 0). */
		static int last_mode = -1;
		static bool gesture_closing;

		if ([coordinator respondsToSelector:
		    sel_registerName("activeGestureTransaction")]) {
			tx = ((id (*)(id, SEL))objc_msgSend)(coordinator,
			    sel_registerName("activeGestureTransaction"));
		}
		mode = presented ? 1 : 0;
		if (!presented) {
			gesture_closing = false;
			/*
			 * Pre-presentation reveal is for the swipe up from an
			 * open app (a live gesture transaction). The switcher
			 * window is non-hidden at alpha 1 even behind a running
			 * app, so revealing its snapshot on every app launch
			 * added a second full-screen layer to the launch zoom
			 * and could show the previous card over the opening app.
			 */
			if ((last_presented == 0 || last_presented == -1) &&
			    any_win_visible && tx != nil) {
				mode = 4;
			}
		} else {
			if (tx != nil) {
				/* A gesture that began before the switcher was
				 * visible is the swipe up from an open app
				 * (interactive close): swap to the snapshot
				 * during it. A gesture started while the
				 * switcher was already settled is a card drag or
				 * app-open zoom: leave its live view alone. */
				if (last_mode == 0 || last_mode == -1) {
					gesture_closing = true;
				} else if (last_mode == 1) {
					gesture_closing = false;
				}
				mode = gesture_closing ? 2 : 3;
			} else {
				gesture_closing = false;
			}
		}
		if (mode != last_mode) {
			struct timeval tv;
			char ml[200];

			gettimeofday(&tv, NULL);
			snprintf(ml, sizeof(ml),
			    "SWLIVE mode %d -> %d t=%lld.%03lld winA=%.2f tx=%d",
			    last_mode, mode,
			    (long long)tv.tv_sec,
			    (long long)tv.tv_usec / 1000,
			    (double)win_alpha, tx != nil ? 1 : 0);
			mode_changed = true;
			last_mode = mode;
			if (bridge_file_on(
			    "/private/var/vm/mondrian-swlive-dump")) {
				bridge_chain_line(ml);
			}
		}
		/*
		 * Walking every window's tree twice a second is more
		 * main-thread work than the handoff needs: run on the
		 * visibility transition, for the first few frames while pages
		 * are built, then sparsely; when the switcher is closed and no
		 * switcher window is visible there is nothing to do.
		 */
		if (!presented) {
			int was = last_presented;

			if (was != 0) {
				last_presented = 0;
				open_ticks = 0;
				if (was == 1) {
					bridge_chain_line("SWLIVE presented 0");
				}
				if (was == -1 && !force) {
					return;
				}
			} else if (!any_win_visible) {
				return;
			}
		} else {
			if (last_presented != 1) {
				last_presented = 1;
				open_ticks = 0;
				bridge_chain_line("SWLIVE presented 1");
			}
			open_ticks++;
			/*
			 * The first six ticks (three seconds) catch pages that are
			 * still being built as the switcher opens and starts to
			 * drag; after that the tree walk is far too heavy to run
			 * during the drag, so only check every four seconds. A
			 * shorter grace left newly-entered pages on their black
			 * live portal view for seconds during a drag. A hook from
			 * the switcher page/snapshot view sets `force` to run at
			 * once instead of waiting for the next timer tick.
			 */
			if (!force && open_ticks > 6 && (open_ticks % 8) != 0) {
				return;
			}
		}
	}
	if (mode == 0) {
		bridge_page_cache_clear();
	}
	for (i = 0; i < n; i++) {
		id w = [(NSArray *)wins objectAtIndex:i];
		const char *cn = object_getClassName(w);
		BOOL hidden;
		long long wt;

		if (cn == NULL || strstr(cn, "Switcher") == NULL) {
			continue;
		}
		hidden = ((BOOL (*)(id, SEL))objc_msgSend)(w,
		    sel_registerName("isHidden"));
		if (!hidden || mode == 0) {
			wt = bridge_now_us();
			bridge_switcher_walk(w, 0, mode);
			walk_us += bridge_now_us() - wt;
		}
	}
	fix_us = bridge_now_us() - fix_start;
	if (bridge_file_on("/private/var/vm/mondrian-swlive-dump") &&
	    (force || mode_changed || fix_us >= 1500)) {
		char tl[200];

		snprintf(tl, sizeof(tl),
		    "SWLIVE timing mode=%d force=%d total=%lld walk=%lld "
		    "load=%lld us", mode, force, fix_us, walk_us,
		    bridge_dbg_load_us);
		bridge_chain_line(tl);
	}
}

/*
 * The dump needs the main thread (UIKit), and the dylib has no run loop of its
 * own: one main-queue timer per process, which reads a marker file every two
 * seconds and does nothing else while the file is absent.
 */
/* Host text injection for tests: /private/var/vm/mondrian-type holds the
 * text to insert into the focused text field once (never logged). */
static id
bridge_find_first_responder(id view, int depth)
{
	id kids;
	unsigned n, i;
	const char *cn;

	if (view == nil || depth > 24) {
		return nil;
	}
	cn = object_getClassName(view);
	if (cn != NULL && (strstr(cn, "UITextField") != NULL ||
	    strstr(cn, "UITextView") != NULL) &&
	    [view respondsToSelector:sel_registerName("isFirstResponder")] &&
	    ((BOOL (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("isFirstResponder")) &&
	    [view respondsToSelector:sel_registerName("insertText:")]) {
		return view;
	}
	if (![view respondsToSelector:sel_registerName("subviews")]) {
		return nil;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(view,
	    sel_registerName("subviews"));
	n = kids != nil ? (unsigned)[(NSArray *)kids count] : 0;
	for (i = 0; i < n; i++) {
		id found = bridge_find_first_responder(
		    [(NSArray *)kids objectAtIndex:i], depth + 1);

		if (found != nil) {
			return found;
		}
	}
	return nil;
}

static void
bridge_host_type(void)
{
	static char last[160];
	static unsigned check_tick;
	char buf[160];
	struct stat st;
	FILE *file;
	size_t len;
	Class app_cls;
	id app, wins;
	unsigned n, i;
	id field = nil;

	if ((++check_tick & 3) != 0) {
		return;
	}
	if (stat("/private/var/vm/mondrian-type", &st) != 0 ||
	    !S_ISREG(st.st_mode)) {
		last[0] = '\0';
		return;
	}
	file = fopen("/private/var/vm/mondrian-type", "r");
	if (file == NULL) {
		last[0] = '\0';
		return;
	}
	len = fread(buf, 1, sizeof(buf) - 1, file);
	fclose(file);
	buf[len] = '\0';
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
		buf[--len] = '\0';
	}
	if (len == 0) {
		last[0] = '\0';
		return;
	}
	if (strcmp(buf, last) == 0) {
		return;
	}
	app_cls = objc_getClass("UIApplication");
	if (app_cls == Nil) {
		return;
	}
	app = ((id (*)(id, SEL))objc_msgSend)((id)app_cls,
	    sel_registerName("sharedApplication"));
	wins = app != nil ?
	    ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("windows")) :
	    nil;
	n = wins != nil ? (unsigned)[(NSArray *)wins count] : 0;
	for (i = 0; i < n; i++) {
		field = bridge_find_first_responder(
		    [(NSArray *)wins objectAtIndex:i], 0);
		if (field != nil) {
			break;
		}
	}
	if (field == nil) {
		return;
	}
	{
		id text = ((id (*)(id, SEL, const char *))objc_msgSend)(
		    (id)objc_getClass("NSString"),
		    sel_registerName("stringWithUTF8String:"), buf);

		if (text != nil) {
			((void (*)(id, SEL, id))objc_msgSend)(field,
			    sel_registerName("insertText:"), text);
			strlcpy(last, buf, sizeof(last));
		}
	}
	memset(buf, 0, sizeof(buf));
}

static dispatch_source_t bridge_timer;

static void
bridge_deep_start(void)
{
	if (bridge_timer != NULL) {
		return;
	}
	bridge_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0,
	    dispatch_get_main_queue());
	if (bridge_timer == NULL) {
		return;
	}
	dispatch_source_set_timer(bridge_timer,
	    dispatch_time(DISPATCH_TIME_NOW, 0), 500ull * NSEC_PER_MSEC,
	    100ull * NSEC_PER_MSEC);
	dispatch_source_set_event_handler(bridge_timer, ^{
		bridge_deep_probe();
		bridge_switch_test();
		bridge_app_snapshot_tick();
		bridge_prewarm_step();
		bridge_switcher_live_fix();
		bridge_host_type();
	});
	dispatch_resume(bridge_timer);
}

static void (*bridge_snap_image_original)(id, SEL, id, id);
static void (*bridge_snap_cache_original)(id, SEL, id, id);

/*
 * What the switcher's snapshot cache is handed. This is the far end of the
 * request: the app has rendered (or not) and SpringBoard receives the picture.
 * A real image here means the loss is downstream; magenta means the render
 * produced the placeholder; no line at all means the request never completed.
 */
static void
bridge_patch_fail(const char *why, const char *path)
{
	static unsigned said;
	char line[280];

	if (said++ >= 6) {
		return;
	}
	snprintf(line, sizeof(line), "PATCH fail %s path %s", why,
	    path != NULL ? path : "-");
	bridge_chain_line(line);
}

/*
 * The picture the app made for itself, if it left one. The cache's own image
 * is a UIImage subclass whose CGImage is the render server's poison; the app's
 * PNG is the same window, drawn by UIKit. The display item names the app, so
 * the two are joined by bundle id, not by geometry.
 */
static id
bridge_snap_from_app(id request)
{
	Class xb = objc_getClass("XBApplicationSnapshotImage");
	Class ui = objc_getClass("UIImage");
	Class str = objc_getClass("NSString");
	id item, bid, path, image, made;
	const char *utf8;
	char path_bytes[240];
	CGImageRef cg;

	if (xb == Nil || ui == Nil || str == Nil || request == nil ||
	    ![request respondsToSelector:sel_registerName("displayItem")]) {
		bridge_patch_fail("no class or request", NULL);
		return nil;
	}
	item = ((id (*)(id, SEL))objc_msgSend)(request,
	    sel_registerName("displayItem"));
	if (item == nil ||
	    ![item respondsToSelector:sel_registerName("bundleIdentifier")]) {
		bridge_patch_fail("no item", NULL);
		return nil;
	}
	bid = ((id (*)(id, SEL))objc_msgSend)(item,
	    sel_registerName("bundleIdentifier"));
	if (bid == nil) {
		bridge_patch_fail("no bid", NULL);
		return nil;
	}
	utf8 = ((const char *(*)(id, SEL))objc_msgSend)(bid,
	    sel_registerName("UTF8String"));
	if (utf8 == NULL) {
		bridge_patch_fail("no utf8", NULL);
		return nil;
	}
	snprintf(path_bytes, sizeof(path_bytes),
	    "/private/var/mobile/Library/Preferences/"
	    "mondrian-app-snap-%s.png", utf8);
	{
		struct stat st;
		time_t mtime = 0;
		unsigned i;

		if (stat(path_bytes, &st) == 0) {
			mtime = st.st_mtime;
		}
		for (i = 0; i < BRIDGE_SNAP_SLOTS; i++) {
			if (bridge_app_snaps[i].image != NULL &&
			    strcmp(bridge_app_snaps[i].bid, utf8) == 0 &&
			    bridge_app_snaps[i].mtime == mtime &&
			    mtime != 0) {
				made = ((id (*)(id, SEL))objc_msgSend)((id)xb,
				    sel_registerName("alloc"));
				made = ((id (*)(id, SEL, CGImageRef, CGFloat, int))
				    objc_msgSend)(made,
				    sel_registerName("initWithCGImage:scale:orientation:"),
				    bridge_app_snaps[i].image, 1.0, 0);
				bridge_schedule_switcher_walk();
				return made;
			}
		}
		/*
		 * Share the one picture pointer (prewarmed or cached) instead of
		 * normalizing the PNG again here: a second CGImage pointer misses
		 * the big-surface cache and pays the 1080x2400 draw in setImage.
		 */
		{
			CGImageRef shared = bridge_app_image_for(utf8);

			if (shared != NULL) {
				made = ((id (*)(id, SEL))objc_msgSend)((id)xb,
				    sel_registerName("alloc"));
				made = ((id (*)(id, SEL, CGImageRef, CGFloat, int))
				    objc_msgSend)(made,
				    sel_registerName("initWithCGImage:scale:orientation:"),
				    shared, 1.0, 0);
				bridge_schedule_switcher_walk();
				if (made != NULL) {
					return made;
				}
			}
		}
		path = ((id (*)(id, SEL, const char *))objc_msgSend)(
		    ((id (*)(id, SEL))objc_msgSend)((id)str,
		    sel_registerName("alloc")),
		    sel_registerName("initWithUTF8String:"), path_bytes);
		if (path == nil) {
			bridge_patch_fail("no path string", path_bytes);
			return nil;
		}
		image = ((id (*)(id, SEL, id))objc_msgSend)((id)ui,
		    sel_registerName("imageWithContentsOfFile:"), path);
		if (image == nil) {
			bridge_patch_fail("no uiimage", path_bytes);
			return nil;
		}
		cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(image,
		    sel_registerName("CGImage"));
		if (cg == NULL) {
			bridge_patch_fail("no cgimage", path_bytes);
			return nil;
		}
		{
			/*
			 * The status bar is not in the window: paint its rows with the
			 * app's own colour before the picture is stored or wrapped.
			 */
			CGImageRef filled = bridge_scaled_copy(cg,
			    CGImageGetWidth(cg), CGImageGetHeight(cg));

			if (filled == NULL) {
				filled = CGImageRetain(cg);
			}
			bridge_remember_app_image(utf8, filled, mtime);
			made = ((id (*)(id, SEL))objc_msgSend)((id)xb,
			    sel_registerName("alloc"));
			made = ((id (*)(id, SEL, CGImageRef, CGFloat, int))objc_msgSend)(
			    made, sel_registerName("initWithCGImage:scale:orientation:"),
			    filled, 1.0, 0);
			CGImageRelease(filled);
		}
	}
	if (made == nil) {
		bridge_patch_fail("no snapshot image", path_bytes);
		return nil;
	}
	bridge_schedule_switcher_walk();
	{
		char line[240];

		snprintf(line, sizeof(line),
		    "CACHE patched %s %s %zux%zu", utf8,
		    object_getClassName(made), CGImageGetWidth(cg),
		    CGImageGetHeight(cg));
		bridge_chain_line(line);
	}
	return made;
}

static void
bridge_snap_image(id self, SEL cmd, id image, id request)
{
	static unsigned said;
	char line[220];

	if (said < 8) {
		said++;
		if (image == nil) {
			snprintf(line, sizeof(line),
			    "MONDRIAN SNAP: finished, image nil\n");
		} else {
			const char *cls = object_getClassName(image);
			size_t w = 0, h = 0;
			CGImageRef cg = NULL;

			if (CFGetTypeID((CFTypeRef)image) == CGImageGetTypeID()) {
				cg = (CGImageRef)image;
				w = CGImageGetWidth(cg);
				h = CGImageGetHeight(cg);
			} else if ([image respondsToSelector:sel_registerName("size")]) {
				CGSize size = ((CGSize (*)(id, SEL))objc_msgSend)(
				    image, sel_registerName("size"));

				w = (size_t)size.width;
				h = (size_t)size.height;
			}
			snprintf(line, sizeof(line),
			    "MONDRIAN SNAP: finished, %s %zux%zu\n", cls, w, h);
			/*
			 * The picture the cache is handed, in pixels: the size alone
			 * cannot tell a real snapshot from a placeholder. The object
			 * is not always a CGImage; `XBApplicationSnapshotImage` keeps
			 * the picture behind a method, so both roads are tried.
			 */
			if (cg == NULL &&
			    [image respondsToSelector:sel_registerName("CGImage")]) {
				cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(image,
				    sel_registerName("CGImage"));
			}
			if (cg != NULL && said <= 4) {
				bridge_chain_dump("CACHE", cg);
			}
		}
		bridge_say(line);
	}
	if (image != nil &&
	    bridge_file_byte("/private/var/vm/mondrian-snap-probe") == '2') {
		static bool told;

		if (!told) {
			unsigned mcount = 0, k;
			Method *methods = class_copyMethodList(object_getClass(image),
			    &mcount);

			told = true;
			snprintf(line, sizeof(line), "SNAPIMG %s %u methods",
			    object_getClassName(image), mcount);
			bridge_chain_line(line);
			for (k = 0; k < mcount && k < 40; k++) {
				snprintf(line, sizeof(line), " snapimg %s",
				    sel_getName(method_getName(methods[k])));
				bridge_chain_line(line);
			}
			free(methods);
			{
				Class super = class_getSuperclass(
				    object_getClass(image));

				snprintf(line, sizeof(line), "SNAPIMG super %s",
				    super != Nil ? class_getName(super) : "-");
				bridge_chain_line(line);
			}
			if ([image respondsToSelector:sel_registerName("IOSurface")]) {
				IOSurfaceRef s = (IOSurfaceRef)
				    ((id (*)(id, SEL))objc_msgSend)(image,
				    sel_registerName("IOSurface"));

				if (s != NULL) {
					snprintf(line, sizeof(line),
					    "SNAPIMG surface %u %zux%zu row %zu fmt 0x%x",
					    IOSurfaceGetID(s), IOSurfaceGetWidth(s),
					    IOSurfaceGetHeight(s),
					    IOSurfaceGetBytesPerRow(s),
					    (unsigned)IOSurfaceGetPixelFormat(s));
				} else {
					snprintf(line, sizeof(line),
					    "SNAPIMG surface nil");
				}
				bridge_chain_line(line);
			}
			if (request != nil &&
			    [request respondsToSelector:sel_registerName("displayItem")]) {
				id item = ((id (*)(id, SEL))objc_msgSend)(request,
				    sel_registerName("displayItem"));
				const char *bid = "-";

				if (item != nil &&
				    [item respondsToSelector:sel_registerName("bundleIdentifier")]) {
					id name = ((id (*)(id, SEL))objc_msgSend)(item,
					    sel_registerName("bundleIdentifier"));

					if (name != nil) {
						bid = ((const char *(*)(id, SEL))objc_msgSend)(
						    name, sel_registerName("UTF8String"));
					}
				}
				snprintf(line, sizeof(line), "SNAPIMG item %s bid %s",
				    item != nil ? object_getClassName(item) : "nil",
				    bid != NULL ? bid : "-");
				bridge_chain_line(line);
			}
		}
	}
	if (bridge_snap_image_original != NULL) {
		id patched = bridge_snap_from_app(request);

		if (patched != nil) {
			image = patched;
		}
		bridge_snap_image_original(self, cmd, image, request);
	}
}

static void
bridge_snap_cache(id self, SEL cmd, id image, id request)
{
	static unsigned said;
	char line[200];

	if (said < 8) {
		said++;
		snprintf(line, sizeof(line),
		    "MONDRIAN SNAP: cached %s\n",
		    image != nil ? object_getClassName(image) : "nil");
		bridge_say(line);
	}
	if (bridge_snap_cache_original != NULL) {
		id patched = bridge_snap_from_app(request);

		if (patched != nil) {
			image = patched;
		}
		bridge_snap_cache_original(self, cmd, image, request);
	}
}

static void (*bridge_snap_load_original)(id, SEL, id, id, id);
static void (*bridge_snap_create_original)(id, SEL, id, id, BOOL);

/*
 * The snapshot render, from the inside. `_FBSSnapshot` is what turns a
 * `_FBSSnapshotContext` into a picture: the context carries the layers to draw
 * and the size, `capture` renders, `CGImage` hands the result out. The cache
 * receives a 100 % magenta 336x746 picture, so the question is whether the
 * context has layers at all, and whether a capture with layers still yields
 * magenta. The answer goes to one file every process appends to, because the
 * app's console output is dropped.
 */
static void
bridge_chain_line(const char *what)
{
	char line[300];
	int fd;

	snprintf(line, sizeof(line), "%s[%d]: %s\n",
	    getprogname() != NULL ? getprogname() : "?", (int)getpid(), what);
	fd = open("/private/var/mobile/Library/Preferences/"
	    "mondrian-chain.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd >= 0) {
		(void)write(fd, line, strlen(line));
		close(fd);
	}
	/*
	 * The file is the channel that survives an app sandbox; the console is
	 * the channel that survives a file the kernel created as root before
	 * the process could. Write both (measured 2026-11-22: a log pre-created
	 * by `wfile` is root-owned and the append fails silently).
	 */
	snprintf(line, sizeof(line), "MONDRIAN CHAIN: %s\n", what);
	bridge_say(line);
}

static void
bridge_bitmap_probe(const char *tag, CGImageRef image)
{
	size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
	size_t sw = w / 4, sh = h / 4, row, x, y;
	uint8_t *buf;
	CGColorSpaceRef rgb;
	CGContextRef ctx;
	char path[200];
	char line[360];
	unsigned nonzero = 0;

	if (sw < 2 || sh < 2) {
		return;
	}
	/*
	 * What the picture is made of, not just how big it is: a solid red result
	 * can come from red source bytes, from a colour space that maps everything
	 * to red, or from an image whose provider has nothing to read. The raw
	 * prefix is the difference between those.
	 */
	{
		CGColorSpaceRef cs = CGImageGetColorSpace(image);
		CGDataProviderRef dp = CGImageGetDataProvider(image);
		CFDataRef raw = dp != NULL ? CGDataProviderCopyData(dp) : NULL;
		const UInt8 *bytes = raw != NULL ? CFDataGetBytePtr(raw) : NULL;
		CFIndex length = raw != NULL ? CFDataGetLength(raw) : 0;
		char space[80] = "none";
		int model = -1;

		if (cs != NULL) {
			CFStringRef name = CGColorSpaceCopyName(cs);

			model = (int)CGColorSpaceGetModel(cs);
			if (name != NULL) {
				CFStringGetCString(name, space, sizeof(space),
				    kCFStringEncodingUTF8);
				CFRelease(name);
			}
		}
		snprintf(line, sizeof(line),
		    "%s image %zux%zu bpc %zu bpp %zu row %zu alpha %u "
		    "info 0x%x model %d space %s raw %ld first %02x %02x %02x %02x",
		    tag, w, h, CGImageGetBitsPerComponent(image),
		    CGImageGetBitsPerPixel(image), CGImageGetBytesPerRow(image),
		    (unsigned)CGImageGetAlphaInfo(image),
		    (unsigned)CGImageGetBitmapInfo(image), model, space,
		    (long)length,
		    bytes != NULL && length > 0 ? bytes[0] : 0,
		    bytes != NULL && length > 1 ? bytes[1] : 0,
		    bytes != NULL && length > 2 ? bytes[2] : 0,
		    bytes != NULL && length > 3 ? bytes[3] : 0);
		bridge_chain_line(line);
		if (raw != NULL) {
			CFRelease(raw);
		}
	}
	row = sw * 4;
	buf = calloc(1, row * sh);
	rgb = CGColorSpaceCreateDeviceRGB();
	if (buf == NULL || rgb == NULL) {
		free(buf);
		if (rgb != NULL) {
			CGColorSpaceRelease(rgb);
		}
		return;
	}
	ctx = CGBitmapContextCreate(buf, sw, sh, 8, row, rgb,
	    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
	if (ctx == NULL) {
		CGColorSpaceRelease(rgb);
		free(buf);
		return;
	}
	CGContextTranslateCTM(ctx, 0, (CGFloat)sh);
	CGContextScaleCTM(ctx, 1, -1);
	CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
	CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)sw, (CGFloat)sh),
	    image);
	CGContextRelease(ctx);
	CGColorSpaceRelease(rgb);
	for (y = 0; y < sh; y++) {
		const uint8_t *p = buf + y * row;

		for (x = 0; x < sw; x++) {
			if (p[x * 4] != 0 || p[x * 4 + 1] != 0 ||
			    p[x * 4 + 2] != 0) {
				nonzero++;
			}
		}
	}
	/*
	 * Zeroed before the draw, so `nonzero` is what CoreGraphics actually
	 * painted. A blank picture and a draw that silently did nothing used to
	 * look the same once the bytes landed in allocator memory.
	 */
	snprintf(line, sizeof(line), "%s bitmap %zux%zu drawn %u/%zu", tag,
	    sw, sh, nonzero, sw * sh);
	bridge_chain_line(line);
	if (nonzero > 0) {
		int fd;

		snprintf(path, sizeof(path),
		    "/private/var/mobile/Library/Preferences/"
		    "mondrian-pic-%sbitmap-%zux%zu-%zu.bgra", tag, sw, sh, row);
		fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		if (fd >= 0) {
			(void)write(fd, buf, row * sh);
			close(fd);
		}
	}
	free(buf);
}

/*
 * A picture handed over at a checkpoint, drawn through the same conversion the
 * layers use so the host can read its pixels. `bridge_surface` already writes
 * the dump file when /private/var/vm/mondrian-dump-picture is present; this
 * only reports where it went. The tag says which end of the chain produced it.
 */
static void
bridge_chain_dump(const char *tag, CGImageRef image)
{
	CGImageRef used = image;
	IOSurfaceRef surface;
	unsigned coverage = 0;
	char line[200];
	/* One file per checkpoint and geometry: a checkpoint is read once. */
	static struct {
		const char *tag;
		size_t w, h;
	} seen[8];
	static unsigned seen_count;

	if (image == NULL) {
		return;
	}
	{
		const char *saved = bridge_dump_tag;
		size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
		unsigned i;

		for (i = 0; i < seen_count; i++) {
			if (seen[i].w == w && seen[i].h == h &&
			    strcmp(seen[i].tag, tag) == 0) {
				return;
			}
		}
		bridge_dump_tag = tag != NULL ? tag : "";
		surface = bridge_surface(image, &used, &coverage);
		bridge_dump_tag = saved;
		if (surface != NULL && seen_count < 8) {
			seen[seen_count].tag = tag;
			seen[seen_count].w = w;
			seen[seen_count].h = h;
			seen_count++;
			bridge_bitmap_probe(tag, image);
			/*
			 * The layer dump has a per-geometry budget, and the card's
			 * own surface takes the 1440x3200 slots before the snapshot
			 * checkpoint does (measured 2026-11-22: the CACHE picture was
			 * written, the FBS one was not). A checkpoint is written by
			 * its own name instead of competing for those slots.
			 */
			{
				size_t row = (w * 4 + 15) & ~(size_t)15;
				const void *base;
				uint32_t seed = 0;
				char path[200];
				int fd = -1;

				if (IOSurfaceLock(surface,
				    kIOSurfaceLockReadOnly, &seed) == 0) {
					base = IOSurfaceGetBaseAddress(surface);
					if (base != NULL &&
					    row * h <= 16u * 1024u * 1024u) {
						snprintf(path, sizeof(path),
						    "/private/var/mobile/Library/"
						    "Preferences/mondrian-pic-%s%zux%zu-"
						    "%zu.bgra", tag, w, h, row);
						fd = open(path, O_WRONLY |
						    O_CREAT | O_TRUNC, 0666);
						if (fd >= 0) {
							(void)write(fd, base, row * h);
							close(fd);
						}
					} else if (base != NULL) {
						size_t sw = w / 4, sh = h / 4;
						size_t srow = sw * 4;
						uint8_t *small = malloc(srow * sh);

						if (small != NULL) {
							size_t x, y;

							for (y = 0; y < sh; y++) {
								const uint8_t *src =
								    (const uint8_t *)base +
								    (y * 4) * row;

								for (x = 0; x < sw; x++) {
									memcpy(small +
									    y * srow + x * 4,
									    src + (x * 4) * 4, 4);
								}
							}
							snprintf(path,
							    sizeof(path),
							    "/private/var/mobile/"
							    "Library/Preferences/"
							    "mondrian-pic-%s%zux%zu-%zu"
							    ".bgra", tag, sw, sh,
							    srow);
							fd = open(path, O_WRONLY |
							    O_CREAT | O_TRUNC, 0666);
							if (fd >= 0) {
								(void)write(fd, small,
								    srow * sh);
								close(fd);
							}
							free(small);
						}
					}
					IOSurfaceUnlock(surface, 0, &seed);
				}
			}
		}
	}
	snprintf(line, sizeof(line), "%s picture %zux%zu surface %s cov %u",
	    tag, CGImageGetWidth(image), CGImageGetHeight(image),
	    surface != NULL ? "made" : "none", coverage);
	bridge_chain_line(line);
	if (used != image) {
		CGImageRelease(used);
	}
	if (surface != NULL) {
		CFRelease(surface);
	}
}

static id (*bridge_fbs_init_original)(id, SEL, id);
static BOOL (*bridge_fbs_capture_original)(id, SEL);
static CGImageRef (*bridge_fbs_cgimage_original)(id, SEL);

static id
bridge_fbs_init(id self, SEL cmd, id context)
{
	id result, layers = nil;
	CGSize size = { 0, 0 };
	double scale = 0;
	unsigned count = 0;
	static bool methods_told;
	char line[300];

	if (context != nil) {
		if ([context respondsToSelector:sel_registerName("snapshotSize")]) {
			size = ((CGSize (*)(id, SEL))objc_msgSend)(context,
			    sel_registerName("snapshotSize"));
		}
		if ([context respondsToSelector:sel_registerName("scale")]) {
			scale = ((double (*)(id, SEL))objc_msgSend)(context,
			    sel_registerName("scale"));
		}
		layers = ((id (*)(id, SEL))objc_msgSend)(context,
		    sel_registerName("layers"));
		count = layers != nil ? (unsigned)[(NSArray *)layers count] : 0;
	}
	snprintf(line, sizeof(line),
	    "_FBSSnapshot init %.0fx%.0f scale %.2f layers %u%s\n",
	    (double)size.width, (double)size.height, scale, count,
	    count > 0 ? "" : " (nothing to draw)");
	bridge_chain_line(line);
	/*
	 * What the renderer was given, only when armed after boot: the first
	 * version ran on every snapshot, including the one SpringBoard takes while
	 * it starts, and the reach into the layer array there is not worth the
	 * risk. The contents are the decisive part: a layer with nil contents
	 * means nothing to draw, a layer with a picture and a blank result puts
	 * the fault in the render.
	 */
	if (layers != nil &&
	    bridge_file_byte("/private/var/vm/mondrian-snap-probe") == '2' &&
	    [layers respondsToSelector:sel_registerName("count")]) {
		unsigned i;

		for (i = 0; i < count && i < 4; i++) {
			id layer = ((id (*)(id, SEL, unsigned))objc_msgSend)(layers,
			    sel_registerName("objectAtIndex:"), i);
			char contents[80] = "nil";

			if (layer != nil &&
			    [layer respondsToSelector:sel_registerName("contents")]) {
				id c = ((id (*)(id, SEL))objc_msgSend)(layer,
				    sel_registerName("contents"));

				if (c != nil) {
					CFTypeID t = CFGetTypeID((CFTypeRef)c);

					if (t == CGImageGetTypeID()) {
						snprintf(contents, sizeof(contents),
						    "CGImage %zux%zu",
						    CGImageGetWidth((CGImageRef)c),
						    CGImageGetHeight((CGImageRef)c));
					} else if (t == IOSurfaceGetTypeID()) {
						snprintf(contents, sizeof(contents),
						    "IOSurface %u %zux%zu",
						    IOSurfaceGetID((IOSurfaceRef)c),
						    IOSurfaceGetWidth((IOSurfaceRef)c),
						    IOSurfaceGetHeight((IOSurfaceRef)c));
					} else {
						snprintf(contents, sizeof(contents),
						    "%s", object_getClassName(c));
					}
				}
			}
			snprintf(line, sizeof(line), " layer %u %s contents %s",
			    i, layer != nil ? object_getClassName(layer) : "nil",
			    contents);
			bridge_chain_line(line);
			if (layer != nil &&
			    [layer respondsToSelector:sel_registerName("contextID")]) {
				unsigned cid = ((unsigned (*)(id, SEL))objc_msgSend)(
				    layer, sel_registerName("contextID"));

				snprintf(line, sizeof(line),
				    " layer %u contextID %u", i, cid);
				bridge_chain_line(line);
			}
			/*
			 * The wrapper is not a CALayer: `contents` on it is nil
			 * while the renderer may read another property. Its own
			 * method list names the accessor to ask for next.
			 */
			if (i == 0 && layer != nil && !methods_told) {
				unsigned mcount = 0, k;
				Method *methods = class_copyMethodList(
				    object_getClass(layer), &mcount);

				methods_told = true;
				for (k = 0; k < mcount && k < 40; k++) {
					snprintf(line, sizeof(line), " method %s",
					    sel_getName(method_getName(methods[k])));
					bridge_chain_line(line);
				}
				free(methods);
			}
		}
	}
	result = bridge_fbs_init_original != NULL ?
	    bridge_fbs_init_original(self, cmd, context) : nil;
	return result;
}

static BOOL
bridge_fbs_capture(id self, SEL cmd)
{
	BOOL ok = bridge_fbs_capture_original != NULL ?
	    bridge_fbs_capture_original(self, cmd) : NO;

	bridge_chain_line(ok ? "_FBSSnapshot capture ok" :
	    "_FBSSnapshot capture failed");
	return ok;
}

static CGImageRef
bridge_fbs_cgimage(id self, SEL cmd)
{
	CGImageRef image = bridge_fbs_cgimage_original != NULL ?
	    bridge_fbs_cgimage_original(self, cmd) : NULL;
	char line[300];

	if (image == NULL) {
		snprintf(line, sizeof(line), "_FBSSnapshot CGImage nil");
	} else {
		size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
		unsigned char pixel[4] = { 0, 0, 0, 0 };
		CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
		CGContextRef ctx = rgb != NULL ? CGBitmapContextCreate(pixel,
		    1, 1, 8, 4, rgb, kCGImageAlphaPremultipliedLast) : NULL;

		if (ctx != NULL) {
			CGContextDrawImage(ctx, CGRectMake(0, 0, 1, 1), image);
			CGContextRelease(ctx);
		}
		if (rgb != NULL) {
			CGColorSpaceRelease(rgb);
		}
		snprintf(line, sizeof(line),
		    "_FBSSnapshot CGImage %zux%zu average %u/%u/%u",
		    w, h, pixel[0], pixel[1], pixel[2]);
	}
	bridge_chain_line(line);
	if (image != NULL &&
	    [self respondsToSelector:sel_registerName("IOSurface")]) {
		IOSurfaceRef s = (IOSurfaceRef)((id (*)(id, SEL))objc_msgSend)(
		    self, sel_registerName("IOSurface"));

		if (s != NULL) {
			snprintf(line, sizeof(line),
			    "_FBSSnapshot IOSurface %u %zux%zu row %zu fmt 0x%x",
			    IOSurfaceGetID(s), IOSurfaceGetWidth(s),
			    IOSurfaceGetHeight(s), IOSurfaceGetBytesPerRow(s),
			    (unsigned)IOSurfaceGetPixelFormat(s));
			bridge_chain_line(line);
		}
	}
	if (image != NULL) {
		static unsigned dumped;

		if (dumped < 4) {
			dumped++;
			bridge_chain_dump("FBS", image);
		}
	}
	return image;
}

static void
bridge_snap_load(id self, SEL cmd, id request, id item, id layout)
{
	static unsigned said;

	if (said < 8) {
		char line[200];

		said++;
		snprintf(line, sizeof(line), "MONDRIAN SNAP: load for %s\n",
		    item != nil ? object_getClassName(item) : "-");
		bridge_say(line);
	}
	if (bridge_snap_load_original != NULL) {
		bridge_snap_load_original(self, cmd, request, item, layout);
	}
}

/*
 * What the display holds when the switcher asks for a snapshot. The render
 * server's offscreen capture is the broken part; the display itself is drawn
 * by the same server and is the one picture known to be right. If the centre
 * still shows the app here, this capture can stand in for the snapshot.
 */
static void
bridge_capture_display(void)
{	void (*render)(unsigned, CFStringRef, CGContextRef, int, int);
	size_t width = 1440, height = 3200, row = width * 4;
	CGColorSpaceRef rgb;
	CGContextRef ctx;
	uint8_t *buffer;
	const uint8_t *middle;
	char line[200];

	render = (void (*)(unsigned, CFStringRef, CGContextRef, int, int))
	    dlsym(RTLD_DEFAULT, "CARenderServerRenderDisplay");
	if (render == NULL) {
		bridge_chain_line("SNAPDISP no CARenderServerRenderDisplay");
		return;
	}
	buffer = calloc(1, row * height);
	rgb = CGColorSpaceCreateDeviceRGB();
	if (buffer == NULL || rgb == NULL) {
		free(buffer);
		if (rgb != NULL) {
			CGColorSpaceRelease(rgb);
		}
		return;
	}
	ctx = CGBitmapContextCreate(buffer, width, height, 8, row, rgb,
	    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
	CGColorSpaceRelease(rgb);
	if (ctx == NULL) {
		free(buffer);
		return;
	}
	render(0, CFSTR("mon"), ctx, 0, 0);
	middle = buffer + (height / 2) * row + (width / 2) * 4;
	snprintf(line, sizeof(line), "SNAPDISP centre %02x %02x %02x",
	    middle[0], middle[1], middle[2]);
	bridge_chain_line(line);
	/*
	 * A quarter-scale copy for the host: the same sampling the layer dump
	 * uses, so a 360x800 `bgra-to-png` can show whether this is the app.
	 */
	{
		size_t sw = width / 4, sh = height / 4, srow = sw * 4;
		uint8_t *small = malloc(srow * sh);

		if (small != NULL) {
			size_t x, y;

			for (y = 0; y < sh; y++) {
				const uint8_t *src = buffer + (y * 4) * row;

				for (x = 0; x < sw; x++) {
					memcpy(small + y * srow + x * 4,
					    src + (x * 4) * 4, 4);
				}
			}
			{
				char path[180];
				int fd;

				snprintf(path, sizeof(path),
				    "/private/var/mobile/Library/Preferences/"
				    "mondrian-pic-SNAPDISP%zux%zu-%zu.bgra",
				    sw, sh, srow);
				fd = open(path, O_WRONLY | O_CREAT | O_TRUNC,
				    0666);
				if (fd >= 0) {
					(void)write(fd, small, srow * sh);
					close(fd);
				}
			}
			free(small);
		}
	}
	CGContextRelease(ctx);
	free(buffer);
}

/*
 * A one-shot capture the host can ask for while an app is on screen, before
 * the switcher covers it: writing a new byte to
 * /private/var/vm/mondrian-capture-now runs the display capture once. It is
 * checked from setContents, which is the main thread, because the render
 * server call is not meaningful from a background queue (measured: black).
 */
static void
bridge_capture_check(void)
{
	static int last = -1;
	static unsigned long long looked;
	struct timeval now;
	unsigned long long at;
	int v;

	(void)gettimeofday(&now, NULL);
	at = (unsigned long long)now.tv_sec * 1000000ull +
	    (unsigned)now.tv_usec;
	if (looked != 0 && at - looked < 1000000ull) {
		return;
	}
	looked = at;
	v = bridge_file_byte("/private/var/vm/mondrian-capture-now");
	if (v != -1 && v != last) {
		last = v;
		bridge_capture_display();
	}
}

static void
bridge_snap_create(id self, SEL cmd, id item, id layout, BOOL full)
{
	static unsigned said;
	static bool captured;

	if (!captured &&
	    bridge_file_byte("/private/var/vm/mondrian-snap-probe") == '3') {
		captured = true;
		bridge_capture_display();
	}
	if (said < 8) {
		char line[200];

		said++;
		snprintf(line, sizeof(line), "MONDRIAN SNAP: create for %s full %d\n",
		    item != nil ? object_getClassName(item) : "-", (int)full);
		bridge_say(line);
	}
	if (bridge_snap_create_original != NULL) {
		bridge_snap_create_original(self, cmd, item, layout, full);
	}
}

/*
 * The app's snapshot service, named. The switcher card is a placeholder because
 * the picture never arrives, and on iOS 16 the request is served in the app, not
 * in SpringBoard. This writes the class and its methods to a file the host can
 * pull; armed by /private/var/vm/mondrian-snap-probe, once per process.
 */
static void
bridge_snapshot_probe(void)
{
	static const char *const names[] = {
		"_UISnapshotService", "UISnapshotService",
		"XBApplicationSnapshotService", "XBSnapshotService",
		"_UIApplicationSnapshotService", "UISceneSnapshotService",
		"SBAppSwitcherSnapshotImageCache", "_FBSSnapshot",
		"_FBSSnapshotContext", "FBSSceneSnapshotRequest",
	};
	static bool done;
	unsigned i;
	int fd;

	if (done || !bridge_file_on("/private/var/vm/mondrian-snap-probe")) {
		return;
	}
	done = true;
	fd = open("/private/var/mobile/Library/Preferences/"
	    "mondrian-snapprobe.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd < 0) {
		return;
	}
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		Class cls = objc_getClass(names[i]);
		char line[220];
		unsigned count = 0, k;

		if (cls == Nil) {
			snprintf(line, sizeof(line), "%s %s: no class\n",
			    getprogname() != NULL ? getprogname() : "?",
			    names[i]);
			(void)write(fd, line, strlen(line));
			continue;
		}
		{
			Method *methods = class_copyMethodList(cls, &count);

			snprintf(line, sizeof(line), "%s %s: %u methods\n",
			    getprogname() != NULL ? getprogname() : "?",
			    names[i], count);
			(void)write(fd, line, strlen(line));
			for (k = 0; k < count && k < 40; k++) {
				snprintf(line, sizeof(line), "  %s\n",
				    sel_getName(method_getName(methods[k])));
				(void)write(fd, line, strlen(line));
			}
			free(methods);
		}
	}
	/*
	 * The guessed names were all absent (measured 2026-11-22), so list the
	 * classes that carry "Snapshot" in their name instead: the real service
	 * is one of them, and the method list says what to hook.
	 */
	{
		int total = objc_getClassList(NULL, 0);
		Class *all = total > 0 ? malloc((size_t)total * sizeof(Class)) : NULL;
		unsigned shown = 0;

		if (all != NULL) {
			total = objc_getClassList(all, total);
			for (i = 0; i < (unsigned)total && shown < 40; i++) {
				const char *name = class_getName(all[i]);
				Method *methods;
				unsigned count = 0, k;
				char line[220];

				if (name == NULL || strstr(name, "Snapshot") == NULL) {
					continue;
				}
				shown++;
				methods = class_copyMethodList(all[i], &count);
				snprintf(line, sizeof(line), "%s class %s: %u methods\n",
				    getprogname() != NULL ? getprogname() : "?",
				    name, count);
				(void)write(fd, line, strlen(line));
				for (k = 0; k < count && k < 40; k++) {
					snprintf(line, sizeof(line), "  %s\n",
					    sel_getName(method_getName(methods[k])));
					(void)write(fd, line, strlen(line));
				}
				free(methods);
			}
			free(all);
		}
	}
	close(fd);
}

static void bridge_fbs_hooks(void);

/*
 * Immediate switcher handoff for fast transitions: a page or reusable
 * snapshot view entering a window requests the same walk the timer runs,
 * without waiting up to 500 ms for the next tick (measured 2026-12-18:
 * rapid open/minimize could show the previous or black card for a few
 * frames before the timer reached it). The hook only schedules the walk on
 * the main queue, where bring-up already runs; the timer refunds `force`
 * to keep the sparse cadence afterwards.
 */
static void (*bridge_reusable_did_move_orig)(id, SEL);
static void (*bridge_page_did_move_orig)(id, SEL);

static void
bridge_schedule_switcher_walk(void)
{
	if (getprogname() == NULL || strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	bridge_switcher_force = 1;
	dispatch_async(dispatch_get_main_queue(), ^{
		if (bridge_switcher_force != 0) {
			bridge_switcher_live_fix();
		}
	});
}

static void
bridge_reusable_did_move(id self, SEL cmd)
{
	if (bridge_reusable_did_move_orig != NULL) {
		bridge_reusable_did_move_orig(self, cmd);
	}
	bridge_schedule_switcher_walk();
}

static void
bridge_page_did_move(id self, SEL cmd)
{
	if (bridge_page_did_move_orig != NULL) {
		bridge_page_did_move_orig(self, cmd);
	}
	bridge_schedule_switcher_walk();
}

static void
bridge_switcher_view_hooks(void)
{
	static bool reusable_hooked, page_hooked;

	if (getprogname() == NULL ||
	    strcmp(getprogname(), "SpringBoard") != 0 ||
	    (reusable_hooked && page_hooked)) {
		return;
	}
	if (!reusable_hooked) {
		Class reusable = objc_getClass("SBAppSwitcherReusableSnapshotView");
		SEL sel = sel_registerName("didMoveToWindow");
		Method m = reusable != Nil ?
		    class_getInstanceMethod(reusable, sel) : NULL;

		if (m != NULL) {
			IMP orig = method_getImplementation(m);

			if (class_addMethod(reusable, sel,
			    (IMP)bridge_reusable_did_move,
			    method_getTypeEncoding(m))) {
				bridge_reusable_did_move_orig =
				    (void (*)(id, SEL))orig;
			} else {
				bridge_reusable_did_move_orig =
				    (void (*)(id, SEL))
				    method_setImplementation(m,
				    (IMP)bridge_reusable_did_move);
			}
			reusable_hooked = true;
			bridge_chain_line("SWLIVE immediate snapshot hook");
		}
	}
	if (!page_hooked) {
		Class page = objc_getClass("SBAppSwitcherPageView");
		SEL sel = sel_registerName("didMoveToWindow");
		Method m = page != Nil ?
		    class_getInstanceMethod(page, sel) : NULL;

		if (m != NULL) {
			IMP orig = method_getImplementation(m);

			if (class_addMethod(page, sel,
			    (IMP)bridge_page_did_move,
			    method_getTypeEncoding(m))) {
				bridge_page_did_move_orig =
				    (void (*)(id, SEL))orig;
			} else {
				bridge_page_did_move_orig =
				    (void (*)(id, SEL))
				    method_setImplementation(m,
				    (IMP)bridge_page_did_move);
			}
			page_hooked = true;
			bridge_chain_line("SWLIVE immediate page hook");
		}
	}
}

/*
 * The hook is installed from setContents, not from the class listing: the
 * cache class is not loaded when the dylib installs (measured 2026-11-22), so
 * the first attempt would silently find nothing.
 */
static void
bridge_snapshot_hooks(void)
{
	static bool hooked;
	static bool told;

	/*
	 * The switcher's snapshot cache hooks are on by default: the server's
	 * own snapshot is the broken path on this port, and without these hooks
	 * SpringBoard never calls bridge_snap_from_app() to substitute the app's
	 * PNG, leaving every card black. `mondrian-snap-off` restores the old
	 * behaviour for an A/B in one boot.
	 */
	if (hooked || getprogname() == NULL ||
	    strcmp(getprogname(), "SpringBoard") != 0 ||
	    bridge_file_on("/private/var/vm/mondrian-snap-off")) {
		return;
	}
	{
		Class cache = objc_getClass("SBAppSwitcherSnapshotImageCache");
		Method method;

		if (cache == Nil) {
			if (!told) {
				told = true;
				bridge_say("MONDRIAN SNAP: cache class not up yet\n");
			}
			return;
		}
		hooked = true;
		bridge_switcher_view_hooks();
		method = class_getInstanceMethod(cache,
		    sel_registerName("_snapshotImage:finishedLoadingForRequest:"));
		if (method != NULL) {
			bridge_snap_image_original = (void (*)(id, SEL, id, id))
			    method_setImplementation(method, (IMP)bridge_snap_image);
		}
		method = class_getInstanceMethod(cache,
		    sel_registerName("_addCacheEntryForImage:fromRequest:"));
		if (method != NULL) {
			bridge_snap_cache_original = (void (*)(id, SEL, id, id))
			    method_setImplementation(method, (IMP)bridge_snap_cache);
		}
		method = class_getInstanceMethod(cache,
		    sel_registerName("_loadSnapshotForRequest:withDisplayItem:inAppLayout:"));
		if (method != NULL) {
			bridge_snap_load_original = (void (*)(id, SEL, id, id, id))
			    method_setImplementation(method, (IMP)bridge_snap_load);
		}
		method = class_getInstanceMethod(cache,
		    sel_registerName("_createSnapshotRequestWithDisplayItem:inAppLayout:forFullSizeSnapshot:"));
		if (method != NULL) {
			bridge_snap_create_original = (void (*)(id, SEL, id, id, BOOL))
			    method_setImplementation(method, (IMP)bridge_snap_create);
		}
		bridge_say("MONDRIAN SNAP: cache hooked\n");
	}
}

/*
 * The render side, in whatever process asks for it. FrontBoardServices is
 * loaded in the app as well as in SpringBoard, so the hook is not limited to
 * one program name; the marker decides. `_FBSSnapshot` is not up when the
 * dylib installs in a small process, so this retries from every setContents.
 */
static void
bridge_fbs_hooks(void)
{
	static bool hooked;
	static bool told;

	if (hooked || bridge_file_on("/private/var/vm/mondrian-snap-off")) {
		return;
	}
	{
		Class snapshot = objc_getClass("_FBSSnapshot");
		Method method;

		if (snapshot == Nil) {
			if (!told) {
				told = true;
				bridge_chain_line("_FBSSnapshot class not up yet");
			}
			return;
		}
		hooked = true;
		method = class_getInstanceMethod(snapshot,
		    sel_registerName("initWithSnapshotContext:"));
		if (method != NULL) {
			bridge_fbs_init_original = (id (*)(id, SEL, id))
			    method_setImplementation(method, (IMP)bridge_fbs_init);
		}
		method = class_getInstanceMethod(snapshot,
		    sel_registerName("capture"));
		if (method != NULL) {
			bridge_fbs_capture_original = (BOOL (*)(id, SEL))
			    method_setImplementation(method, (IMP)bridge_fbs_capture);
		}
		method = class_getInstanceMethod(snapshot,
		    sel_registerName("CGImage"));
		if (method != NULL) {
			bridge_fbs_cgimage_original = (CGImageRef (*)(id, SEL))
			    method_setImplementation(method, (IMP)bridge_fbs_cgimage);
		}
		bridge_chain_line("_FBSSnapshot hooked");
	}
}

/*
 * Install when CoreAnimation is there.
 *
 * A process that receives this dylib before it has loaded QuartzCore has no
 * CALayer to hook, and returning silently made that state indistinguishable
 * from "the dylib was never injected": measured 2026-11-22, Spotlight created
 * its suggestion images (`MONDRIAN SURF: Spotlight create ... 192x192 fmt
 * 0x42475241`) and the server then made its own zero surfaces for them, while
 * no `loaded in Spotlight` line existed anywhere. The install is retried from
 * the dyld add-image callback, which fires again for every image QuartzCore is
 * in.
 */
static void
bridge_install(void)
{
	Class layer;
	Method method;
	char line[200];

	if (bridge_installed) {
		return;
	}
	if (!bridge_console_open) {
		bridge_console = open("/dev/console", O_WRONLY | O_NOCTTY);
		bridge_console_open = true;
	}
	layer = objc_getClass("CALayer");
	if (!bridge_told) {
		bridge_told = true;
		snprintf(line, sizeof(line),
		    "MONDRIAN BRIDGE[%d]: in %s, CALayer %s\n", getpid(),
		    getprogname() != NULL ? getprogname() : "?",
		    layer != NULL ? "up" : "not up yet");
		bridge_say(line);
	}
	if (layer == NULL) {
		return;
	}
	method = class_getInstanceMethod(layer, sel_registerName("setContents:"));
	if (method == NULL) {
		return;
	}
	bridge_installed = true;
	bridge_snapshot_probe();
	bridge_original = (void (*)(id, SEL, id))
	    method_setImplementation(method, (IMP)bridge_set_contents);
	/* And the read side, so UIKit still sees the picture (bridge_get_contents). */
	method = class_getInstanceMethod(layer, sel_registerName("contents"));
	if (method != NULL) {
		bridge_contents_orig = (id (*)(id, SEL))
		    method_setImplementation(method, (IMP)bridge_get_contents);
	}
	if (bridge_file_on("/private/var/vm/bridge-switch-probe")) {
		Class sw = objc_getClass("UISwitch");
		Method sm = sw != NULL ? class_getInstanceMethod(sw,
		    sel_registerName("sendAction:to:forEvent:")) : NULL;

		if (sm != NULL) {
			bridge_switch_orig = (BOOL (*)(id, SEL, SEL, id, id))
			    method_setImplementation(sm, (IMP)bridge_switch_send);
		}
	}
	/*
	 * A load line, because "the dylib is missing", "the dylib is loaded and
	 * the app never set a picture" and "the bridge ran and made a surface"
	 * are three different findings and no other line separates them.
	 */
	snprintf(line, sizeof(line),
	    "MONDRIAN BRIDGE[%d]: loaded in %s, setContents %s%s%s\n", getpid(),
	    getprogname() != NULL ? getprogname() : "?",
	    bridge_original != NULL ? "hooked" : "NOT hooked",
	    bridge_off() ? ", marker on (CGImages kept)" : "",
	    bridge_switch_orig != NULL ? ", switch probe on" : "");
	bridge_say(line);
	bridge_alive("loaded");
	bridge_deep_start();
}

static void
bridge_image_added(const struct mach_header *header, intptr_t slide)
{
	(void)header;
	(void)slide;
	if (!bridge_installed) {
		bridge_install();
	}
}

/*
 * Haptics, for the app process.
 *
 * UIKit's feedback generators are the app-side entry point, and on this port
 * `-[UIDevice _feedbackSupportLevel]` answers 0, so every generator returns
 * before a request exists (docs/REFERENCE_FINDINGS.md). The app receives this
 * dylib and not tools/mondrian-ui-hook.m (an app gets the picture bridge
 * alone), so the sink lives here: the level answers 2 and each generator call
 * writes one short burst to /dev/mondrian-haptic, whose close plays the
 * vendor's PTN click (0579). `mondrianhaptic=1` gates it, the same switch the
 * hook uses.
 */
static unsigned bridge_haptic_taps;
static int bridge_haptic_said;

static int
bridge_haptic_on(void)
{
	char args[2048];
	size_t size = sizeof(args);

	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0 ||
	    size == 0) {
		return 0;
	}
	args[sizeof(args) - 1] = 0;
	return strstr(args, "mondrianhaptic=1") != NULL;
}

static void
bridge_haptic_tap(void)
{
	int16_t buf[96];
	size_t i;
	int fd;

	for (i = 0; i < sizeof(buf) / sizeof(buf[0]); i++) {
		buf[i] = 0x2000;
	}
	fd = open("/dev/mondrian-haptic", O_WRONLY);
	if (fd < 0) {
		if (bridge_haptic_said++ < 2) {
			dprintf(bridge_console >= 0 ? bridge_console : 2,
			    "MONDRIAN HAPTIC: actuator node open failed %d\n",
			    errno);
		}
		return;
	}
	(void)write(fd, buf, sizeof(buf));
	close(fd);
	bridge_haptic_taps++;
	if (bridge_haptic_taps <= 3 || (bridge_haptic_taps % 50) == 0) {
		dprintf(bridge_console >= 0 ? bridge_console : 2,
		    "MONDRIAN HAPTIC: tap %u\n", bridge_haptic_taps);
	}
}

static void
bridge_haptic_impact(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	bridge_haptic_tap();
}

static void
bridge_haptic_impact_intensity(id self, SEL _cmd, double intensity)
{
	(void)self; (void)_cmd; (void)intensity;
	bridge_haptic_tap();
}

static void
bridge_haptic_selection(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	bridge_haptic_tap();
}

static void
bridge_haptic_notification(id self, SEL _cmd, NSInteger type)
{
	(void)self; (void)_cmd; (void)type;
	bridge_haptic_tap();
}

static void
bridge_haptic_prepare(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	bridge_haptic_tap();
}

static NSInteger
bridge_haptic_level(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return 2;
}

static void
bridge_haptic_swizzle(const char *class_name, const char *selector, IMP imp)
{
	Class cls = objc_getClass(class_name);
	Method method;

	if (cls == Nil) {
		return;
	}
	method = class_getInstanceMethod(cls, sel_registerName(selector));
	if (method != NULL) {
		method_setImplementation(method, imp);
	}
}

static void
bridge_haptic_install(void)
{
	bridge_haptic_swizzle("UIImpactFeedbackGenerator", "impactOccurred",
	    (IMP)bridge_haptic_impact);
	bridge_haptic_swizzle("UIImpactFeedbackGenerator",
	    "impactOccurredWithIntensity:", (IMP)bridge_haptic_impact_intensity);
	bridge_haptic_swizzle("UISelectionFeedbackGenerator",
	    "selectionChanged", (IMP)bridge_haptic_selection);
	bridge_haptic_swizzle("UINotificationFeedbackGenerator",
	    "notificationOccurred:", (IMP)bridge_haptic_notification);
	bridge_haptic_swizzle("UIFeedbackGenerator", "prepare",
	    (IMP)bridge_haptic_prepare);
	bridge_haptic_swizzle("UIDevice", "_feedbackSupportLevel",
	    (IMP)bridge_haptic_level);
	dprintf(bridge_console >= 0 ? bridge_console : 2,
	    "MONDRIAN HAPTIC: generators bridged in %s\n", getprogname());
}

/* An app's constructor runs before its UIKit is loaded (measured 2026-12-10). */
static void *
bridge_haptic_deferred(void *unused)
{
	int i;

	(void)unused;
	for (i = 0; i < 150; i++) {
		usleep(100 * 1000);
		if (objc_getClass("UIImpactFeedbackGenerator") != Nil ||
		    objc_getClass("UIDevice") != Nil) {
			bridge_haptic_install();
			return NULL;
		}
	}
	return NULL;
}

static void
bridge_haptic_start(void)
{
	pthread_t thread;

	if (!bridge_haptic_on() || access("/dev/mondrian-haptic", W_OK) != 0) {
		return;
	}
	if (objc_getClass("UIImpactFeedbackGenerator") != Nil ||
	    objc_getClass("UIDevice") != Nil) {
		bridge_haptic_install();
		return;
	}
	if (pthread_create(&thread, NULL, bridge_haptic_deferred, NULL) == 0) {
		(void)pthread_detach(thread);
	}
}

__attribute__((constructor))
static void
bridge_load(void)
{
	bridge_install();
	_dyld_register_func_for_add_image(bridge_image_added);
	bridge_haptic_start();
}
