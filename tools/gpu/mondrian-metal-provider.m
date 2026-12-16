/*
 * The m2v Metal device as a dylib a process can load: AdrenoMetal's frontend
 * over metal2vulkan over Turnip (tools/mk-m2v-ios.sh). It interposes Metal's
 * two factory functions, so a client that asks for a system default device
 * gets this one without knowing anything changed; a process that never loads
 * this dylib is unaffected.
 *
 * Meant for com.apple.WebKit.GPU, whose page surfaces stay zero because it
 * renders through Metal (0379/0380). Loaded by name, not by the UI hook: the
 * hook is injected into processes that must not depend on Metal.framework.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

id native_bridge_metal_open(const char *loader, const char *cache, uint64_t registryID, void (*missing)(const char *, const char *));
/*
 * The frontend's telemetry rows, the same table the CA bundle prints at device
 * status time: the fusion counters (PF) are in it, and that status print lands
 * in the ring once, at boot.
 */
size_t native_bridge_metal_telemetry(char *out, size_t size);

#define TURNIP "/private/var/vm/libvulkan_freedreno.dylib"
#define CACHE "/private/var/tmp/m2v"

static pthread_once_t mondrian_metal_once = PTHREAD_ONCE_INIT;
static id mondrian_metal_device;
static id mondrian_metal_default_device(void);
static int mondrian_metal_logging;
static void mondrian_metal_watch_aegir(void);
static void mondrian_image_added(const struct mach_header *header, intptr_t slide);
static id mondrian_layer_device(void);
static int mondrian_metal_console = -1;

/* stderr in a WebKit process goes nowhere: the ring is /dev/console. */
static void
mondrian_metal_say(const char *format, ...)
{
	char line[512];
	va_list args;
	int n;

	va_start(args, format);
	n = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (n <= 0) {
		return;
	}
	/*
	 * WebKit's GPU process is sandboxed and cannot open /dev/console; logd
	 * is what reaches the ring from there (the hook's own lines are
	 * `|SpringBoard| MONDRIAN ...` for the same reason). Both paths, so
	 * the same dylib still talks in an unsandboxed process.
	 */
	NSLog(@"%s", line);
	if (mondrian_metal_console < 0) {
		mondrian_metal_console = open("/dev/console", O_WRONLY);
	}
	if (mondrian_metal_console >= 0) {
		(void)write(mondrian_metal_console, line, (size_t)n);
	}
	(void)write(STDERR_FILENO, line, (size_t)n);
}

static void
mondrian_metal_missing(const char *class, const char *selector)
{
	mondrian_metal_say("mondrian-metal: missing -[%s %s]\n", class, selector);
}

/*
 * Loaded is not the same as used: DYLD_INSERT_LIBRARIES can be refused, and a
 * client that never asks for a device says nothing either way. The line this
 * prints at load is what tells the two apart from the ring.
 */
/*
 * Why PridePoster's particle.usdc fails: two candidates, one probe. The file
 * exists and starts with PXR-USDC, so either this process cannot open it (the
 * appex's sandbox) or it can, and the failure is the sandbox extension the
 * ModelIO AssetLoader XPC needs (issue returns nil). Switch:
 * /private/var/vm/mondrian-usd. Prints once per process, the poster only.
 */
static void
mondrian_metal_usd_probe(void)
{
	static int done;
	const char *path =
	    "/System/Library/PrivateFrameworks/PridePoster.framework/particle.usdc";
	char magic[5] = {0};
	ssize_t got = -1;
	int fd, err;
	typedef char *(*issue_t)(const char *, const char *, uint64_t);
	issue_t issue;
	int i;

	if (done) {
		return;
	}
	done = 1;
	errno = 0;
	fd = open(path, O_RDONLY);
	err = errno;
	if (fd >= 0) {
		got = read(fd, magic, 4);
		close(fd);
	}
	mondrian_metal_say("mondrian-usd[%s %d]: open %d errno %d read %ld magic %.4s\n",
	    getprogname(), getpid(), fd, err, (long)got, magic);
	issue = (issue_t)dlsym(RTLD_DEFAULT, "sandbox_extension_issue_file");
	if (issue == NULL) {
		mondrian_metal_say("mondrian-usd: no sandbox_extension_issue_file\n");
		return;
	}
	for (i = 0; i < 2; i++) {
		const char *cls = i == 0 ? "com.apple.app-sandbox.read"
		    : "com.apple.app-sandbox.read-write";
		char *token;

		errno = 0;
		token = issue(cls, path, 0);
		err = errno;
		mondrian_metal_say("mondrian-usd: issue %s -> %s errno %d\n",
		    cls, token != NULL ? "ok" : "nil", err);
		if (token != NULL) {
			free(token);
		}
	}
	/*
	 * The same issue for a file this process writes: if that one answers a
	 * token, the failure is the framework path; if it also answers nil, the
	 * process cannot issue at all (no entitlement / not sandboxed).
	 */
	{
		const char *writable = "/private/var/tmp/mondrian-sbx-test";
		int wfd = open(writable, O_CREAT | O_WRONLY, 0644);
		char *token;

		if (wfd >= 0) {
			(void)write(wfd, "1", 1);
			close(wfd);
		}
		errno = 0;
		token = issue("com.apple.app-sandbox.read", writable, 0);
		err = errno;
		mondrian_metal_say(
		    "mondrian-usd: issue tmp com.apple.app-sandbox.read -> %s "
		    "errno %d\n", token != NULL ? "ok" : "nil", err);
		if (token != NULL) {
			free(token);
		}
	}
}

/*
 * The launch exception an app dies of is not in the ring: launchd gives the
 * process no console. An uncaught-exception handler installed at load prints
 * the name, the reason and the symbols, so the next MobileSlideShow abort names
 * itself. Switch: /private/var/vm/mondrian-exc.
 */
static void
mondrian_metal_uncaught(NSException *exception)
{
	NSArray *symbols = [exception callStackSymbols];
	NSUInteger i;

	mondrian_metal_say("mondrian-exc[%s %d]: %s: %s\n", getprogname(), getpid(),
	    exception.name != nil ? [exception.name UTF8String] : "(nil)",
	    exception.reason != nil ? [exception.reason UTF8String] : "(nil)");
	for (i = 0; i < symbols.count && i < 32; i++) {
		NSString *line = symbols[i];

		mondrian_metal_say("mondrian-exc[%s]: %s\n", getprogname(),
		    [line UTF8String]);
	}
}

static void
mondrian_metal_exc_probe(void)
{
	static int done;

	if (done) {
		return;
	}
	done = 1;
	NSSetUncaughtExceptionHandler(mondrian_metal_uncaught);
	mondrian_metal_say("mondrian-exc[%s %d]: handler installed\n",
	    getprogname(), getpid());
}

/*
 * Does the AssetLoader service itself accept a nil token? The client refuses to
 * send one (ModelIO +0x508a4 is a hard check), so ask the service directly:
 * if it loads the framework file by path, the token is a client-side refusal
 * and the client can be patched to call it with nil; if it answers an error,
 * the service needs the token too. Switch: /private/var/vm/mondrian-xpc.
 */
/* The single-argument initializer is the one iOS exposes to system apps. */
@interface NSXPCConnection (MondrianMachService)
- (instancetype)initWithMachServiceName:(NSString *)name;
@end

@protocol MondrianMDLAssetLoader
- (void)loadURL:(NSURL *)url extensionToken:(NSData *)token
    withReply:(void (^)(id asset))reply;
@end

static void
mondrian_probe_assetloader(void)
{
	NSXPCConnection *connection;
	id proxy;

	if (access("/private/var/vm/mondrian-xpc", F_OK) != 0 ||
	    getprogname() == NULL ||
	    strcmp(getprogname(), "PridePosterExtension") != 0) {
		return;
	}
	connection = [[NSXPCConnection alloc] initWithMachServiceName:
	    @"com.apple.ModelIO.AssetLoader"];
	if (connection == nil) {
		mondrian_metal_say("mondrian-xpc: no connection\n");
		return;
	}
	connection.remoteObjectInterface = [NSXPCInterface
	    interfaceWithProtocol:@protocol(MondrianMDLAssetLoader)];
	[connection setInvalidationHandler:^{
		mondrian_metal_say("mondrian-xpc: invalidated\n");
	}];
	[connection setInterruptionHandler:^{
		mondrian_metal_say("mondrian-xpc: interrupted\n");
	}];
	[connection resume];
	proxy = [connection remoteObjectProxyWithErrorHandler:^(NSError *error) {
		mondrian_metal_say("mondrian-xpc: error %s\n",
		    error != nil ? [[error localizedDescription] UTF8String] :
		    "(nil)");
	}];
	[proxy loadURL:[NSURL fileURLWithPath:
	    @"/System/Library/PrivateFrameworks/PridePoster.framework/particle.usdc"]
	    extensionToken:nil withReply:^(id asset) {
		mondrian_metal_say("mondrian-xpc: reply %p %s\n", asset,
		    asset != nil ? [[asset description] UTF8String] : "(nil)");
	}];
	mondrian_metal_say("mondrian-xpc: sent\n");
}

__attribute__((constructor))
static void
mondrian_metal_loaded(void)
{
	/* The executable's own path: the poster extensions' bundles are not where
	 * a guessed path puts them, and the ring's exec line carries the basename
	 * only (measured 2026-12-06). */
	{
		char path[1024];
		uint32_t size = sizeof(path);

		if (_NSGetExecutablePath(path, &size) == 0) {
			mondrian_metal_say("mondrian-metal: loaded into %s (%s)\n",
			    getprogname(), path);
		} else {
			mondrian_metal_say("mondrian-metal: loaded into %s\n",
			    getprogname());
		}
	}
	/*
	 * NanoUniverse loads after this image: hook its renderer's device when
	 * dyld adds it, and name the device the poster keeps. The trigger gates
	 * both the journal and the hook because the unconditional registration
	 * left the extension at check-in on every launch (measured 2026-12-05).
	 */
	if (access("/private/var/vm/mondrian-usd", F_OK) == 0) {
		mondrian_metal_usd_probe();
	}
	if (access("/private/var/vm/mondrian-exc", F_OK) == 0) {
		mondrian_metal_exc_probe();
	}
	mondrian_probe_assetloader();
	if (access("/private/var/vm/mondrian-gpu-log", F_OK) == 0) {
		/*
		 * The frontend reads these in its own constructors, which run when
		 * Metal loads the CA bundle after this image: set them here and not
		 * in mondrian_metal_make, which runs too late. SHENG_LOG_GPU keeps
		 * the pipeline journal, NMB_LOG_STDERR mirrors refusals to stderr
		 * (the plug-in's log), NATIVE_METAL_ABORT_PROBE prints the registers
		 * and frames of an abort.
		 */
		setenv("SHENG_LOG_GPU", "1", 1);
		setenv("NMB_LOG_STDERR", "1", 1);
		setenv("NATIVE_METAL_ABORT_PROBE", "1", 1);
		mondrian_metal_logging = 1;
		_dyld_register_func_for_add_image(mondrian_image_added);
		mondrian_metal_watch_aegir();
	}
}

/*
 * Does the GPU process actually submit work through this device? The page
 * surfaces stay zero with the device created, which is either "WebKit never
 * draws" or "WebKit draws and the result never lands". Counting the command
 * buffers and their commits separates the two, and nothing else does: the
 * client's own errors do not reach the ring.
 */
static unsigned mondrian_cb_count;
static unsigned mondrian_commit_count;
static unsigned mondrian_present_count;
static unsigned mondrian_wait_count;
static unsigned mondrian_queue_count;
static IMP mondrian_orig_new_queue;
static IMP mondrian_orig_command_buffer;
static IMP mondrian_orig_commit;
static IMP mondrian_orig_present;
static IMP mondrian_orig_wait;

static void
mondrian_metal_counts(const char *what)
{
	mondrian_metal_say(
	    "mondrian-metal: %s queues %u buffers %u commits %u presents %u waits %u\n",
	    what, mondrian_queue_count, mondrian_cb_count, mondrian_commit_count,
	    mondrian_present_count, mondrian_wait_count);
}

static void
mondrian_metal_commit(id self, SEL _cmd)
{
	mondrian_commit_count++;
	if (mondrian_commit_count <= 3 || (mondrian_commit_count % 200) == 0) {
		mondrian_metal_counts("commit");
	}
	((void (*)(id, SEL))mondrian_orig_commit)(self, _cmd);
}

static void
mondrian_metal_present(id self, SEL _cmd, id drawable)
{
	mondrian_present_count++;
	if (mondrian_present_count <= 3 || (mondrian_present_count % 200) == 0) {
		mondrian_metal_counts("present");
	}
	((void (*)(id, SEL, id))mondrian_orig_present)(self, _cmd, drawable);
}

static void
mondrian_metal_wait(id self, SEL _cmd)
{
	mondrian_wait_count++;
	if (mondrian_wait_count <= 3 || (mondrian_wait_count % 200) == 0) {
		mondrian_metal_counts("wait");
	}
	((void (*)(id, SEL))mondrian_orig_wait)(self, _cmd);
}

/* Swizzles once per class; a class that does not answer is left alone. */
static void
mondrian_metal_hook_class(id object, SEL selector, IMP replacement, IMP *original)
{
	Class cls;
	Method method;

	if (object == nil || *original != NULL) {
		return;
	}
	cls = object_getClass(object);
	method = class_getInstanceMethod(cls, selector);
	if (method == NULL) {
		return;
	}
	*original = method_setImplementation(method, replacement);
}

static id
mondrian_metal_command_buffer(id self, SEL _cmd)
{
	id buffer = ((id (*)(id, SEL))mondrian_orig_command_buffer)(self, _cmd);

	mondrian_cb_count++;
	if (mondrian_cb_count <= 3 || (mondrian_cb_count % 200) == 0) {
		mondrian_metal_counts("buffer");
	}
	if (buffer != nil) {
		mondrian_metal_hook_class(buffer, @selector(commit),
		    (IMP)mondrian_metal_commit, &mondrian_orig_commit);
		mondrian_metal_hook_class(buffer, @selector(presentDrawable:),
		    (IMP)mondrian_metal_present, &mondrian_orig_present);
		mondrian_metal_hook_class(buffer, @selector(waitUntilCompleted),
		    (IMP)mondrian_metal_wait, &mondrian_orig_wait);
	}
	return buffer;
}

static id
mondrian_metal_new_queue(id self, SEL _cmd)
{
	id queue = ((id (*)(id, SEL))mondrian_orig_new_queue)(self, _cmd);

	mondrian_queue_count++;
	mondrian_metal_counts("queue");
	if (queue != nil) {
		mondrian_metal_hook_class(queue, @selector(commandBuffer),
		    (IMP)mondrian_metal_command_buffer, &mondrian_orig_command_buffer);
	}
	return queue;
}

static void
mondrian_metal_watch_nil_inserts(void);

/*
 * The nil NanoUniverse inserts is a uniform buffer, and no buffer refusal
 * reaches the ring, so either the creation succeeded or it never used this
 * device. These two hooks answer which: they log every buffer the bridged
 * device makes (and its nil), in the process that loads this dylib, while the
 * GPU log trigger exists.
 */
/*
 * The poster's renderer takes its device from [<an external class>
 * sharedDevice] and inserts nil when that device refuses a buffer
 * (measured in NanoUniverse 2026-12-05:
 * -[NUNIAegirRenderer getOrCreateUniformBufferforFrameBufferIndex:] does
 * [self->_device newBufferWithLength:0x1b0 options:1] then addObject:). This
 * names that device and, with the trigger, replaces it with this port's so the
 * poster's own Metal objects are made here.
 */
static IMP mondrian_orig_aegir_init;
static int mondrian_device_kept;

static id
mondrian_aegir_init(id self, SEL _cmd, id first, id second, id third)
{
	id result = ((id (*)(id, SEL, id, id, id))mondrian_orig_aegir_init)(
	    self, _cmd, first, second, third);

	if (result != nil) {
		Ivar ivar = class_getInstanceVariable(object_getClass(result), "_device");

		if (ivar != NULL) {
			id device = object_getIvar(result, ivar);
			id ours = mondrian_layer_device();

			mondrian_metal_say(
			    "mondrian-metal: AegirRenderer device %s (%s)\n",
			    device != nil ? class_getName(object_getClass(device)) : "nil",
			    device != nil ? [[device name] UTF8String] : "-");
			if (device != ours) {
				object_setIvarWithStrongDefault(result, ivar, ours);
				mondrian_metal_say(
				    "mondrian-metal: AegirRenderer device replaced\n");
				/*
				 * The teardown trap is an objc_release in NanoUniverse's
				 * dealloc; one extra reference keeps this port's device out
				 * of that count while the poster is tested.
				 */
				if (!mondrian_device_kept) {
					CFRetain((__bridge CFTypeRef)ours);
					mondrian_device_kept = 1;
				}
			}
		}
	}
	return result;
}

static void
mondrian_metal_watch_aegir(void)
{
	Class cls = objc_getClass("NUNIAegirRenderer");
	Method method;

	if (cls == Nil || mondrian_orig_aegir_init != NULL) {
		return;
	}
	method = class_getInstanceMethod(cls,
	    @selector(initWithPixelFormat:textureSuffix:rendererStyle:));
	if (method == NULL) {
		return;
	}
	mondrian_orig_aegir_init = method_getImplementation(method);
	method_setImplementation(method, (IMP)mondrian_aegir_init);
}

/* NanoUniverse loads after this dylib: hook it when dyld adds it. */
static void
mondrian_image_added(const struct mach_header *header, intptr_t slide)
{
	Dl_info info;

	(void)slide;
	if (mondrian_metal_logging == 0) {
		return;
	}
	memset(&info, 0, sizeof(info));
	if (dladdr(header, &info) && info.dli_fname != NULL &&
	    strstr(info.dli_fname, "NanoUniverse") != NULL) {
		mondrian_metal_watch_aegir();
	}
}

static IMP mondrian_orig_buffer_len;
static IMP mondrian_orig_buffer_bytes;
static IMP mondrian_orig_texture;
static IMP mondrian_orig_function;
static IMP mondrian_orig_heap_buffer;
static IMP mondrian_orig_heap_texture;

static void
mondrian_log_made(const char *what, id self, id result)
{
	if (mondrian_metal_logging) {
		mondrian_metal_say("mondrian-metal: %s on %s -> %s\n", what,
		    class_getName(object_getClass(self)),
		    result != nil ? "made" : "NIL");
	}
}

static id
mondrian_buffer_len(id self, SEL _cmd, NSUInteger length, MTLResourceOptions options)
{
	id result = ((id (*)(id, SEL, NSUInteger, MTLResourceOptions))mondrian_orig_buffer_len)(
	    self, _cmd, length, options);

	if (mondrian_metal_logging) {
		mondrian_metal_say("mondrian-metal: buffer %lu on %s -> %s\n",
		    (unsigned long)length, class_getName(object_getClass(self)),
		    result != nil ? "made" : "NIL");
	}
	return result;
}

static id
mondrian_buffer_bytes(id self, SEL _cmd, const void *bytes, NSUInteger length,
    MTLResourceOptions options)
{
	id result = ((id (*)(id, SEL, const void *, NSUInteger, MTLResourceOptions))
	    mondrian_orig_buffer_bytes)(self, _cmd, bytes, length, options);

	if (mondrian_metal_logging) {
		mondrian_metal_say("mondrian-metal: buffer %lu%s on %s -> %s\n",
		    (unsigned long)length, bytes != NULL ? " from bytes" : " from NULL",
		    class_getName(object_getClass(self)), result != nil ? "made" : "NIL");
	}
	return result;
}

static id
mondrian_texture(id self, SEL _cmd, id descriptor)
{
	id result = ((id (*)(id, SEL, id))mondrian_orig_texture)(self, _cmd, descriptor);

	mondrian_log_made("texture", self, result);
	return result;
}

static id
mondrian_function(id self, SEL _cmd, id name)
{
	id result = ((id (*)(id, SEL, id))mondrian_orig_function)(self, _cmd, name);

	mondrian_log_made("function", self, result);
	return result;
}

static id
mondrian_heap_buffer(id self, SEL _cmd, NSUInteger length, MTLResourceOptions options)
{
	id result = ((id (*)(id, SEL, NSUInteger, MTLResourceOptions))mondrian_orig_heap_buffer)(
	    self, _cmd, length, options);

	if (mondrian_metal_logging) {
		mondrian_metal_say("mondrian-metal: heap buffer %lu on %s -> %s\n",
		    (unsigned long)length, class_getName(object_getClass(self)),
		    result != nil ? "made" : "NIL");
	}
	return result;
}

static id
mondrian_heap_texture(id self, SEL _cmd, id descriptor)
{
	id result = ((id (*)(id, SEL, id))mondrian_orig_heap_texture)(self, _cmd, descriptor);

	mondrian_log_made("heap texture", self, result);
	return result;
}

/*
 * A CAMetalLayer whose device is nil answers nil from nextDrawable, and the
 * wall paper renderer inserts that nil into its uniform array
 * ([CAMetalLayer nextDrawable] returning nil because device is nil, measured in
 * QuartzCore 2026-12-05). CoreAnimation gives the layer its own device only
 * through the IOGPU path this port lacks, so the layer takes this port's device
 * instead: -init fills an unset device and -setDevice: refuses nil.
 */
static IMP mondrian_orig_layer_next_drawable;
static unsigned mondrian_layer_drawable_calls;
static unsigned mondrian_layer_drawable_nil;

static id
mondrian_layer_next_drawable(id self, SEL _cmd)
{
	id drawable = ((id (*)(id, SEL))mondrian_orig_layer_next_drawable)(self, _cmd);

	mondrian_layer_drawable_calls++;
	if (drawable == nil) {
		mondrian_layer_drawable_nil++;
	}
	if (mondrian_layer_drawable_calls <= 12 ||
	    (mondrian_layer_drawable_calls % 100) == 0) {
		mondrian_metal_say("mondrian-metal: nextDrawable #%u -> %s (nil %u)\n",
		    mondrian_layer_drawable_calls,
		    drawable != nil ? "drawable" : "nil",
		    mondrian_layer_drawable_nil);
	}
	return drawable;
}

static IMP mondrian_orig_layer_set_bounds;
static IMP mondrian_orig_layer_set_drawable_size;
static IMP mondrian_orig_layer_set_contents_scale;

static void
mondrian_layer_set_bounds(id self, SEL _cmd, CGRect bounds)
{
	((void (*)(id, SEL, CGRect))mondrian_orig_layer_set_bounds)(self, _cmd, bounds);
	mondrian_metal_say("mondrian-metal: layer setBounds x=%.1f y=%.1f w=%.1f h=%.1f\n",
	    bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height);
}

static void
mondrian_layer_set_drawable_size(id self, SEL _cmd, CGSize size)
{
	((void (*)(id, SEL, CGSize))mondrian_orig_layer_set_drawable_size)(self, _cmd, size);
	mondrian_metal_say("mondrian-metal: layer setDrawableSize w=%.1f h=%.1f\n",
	    size.width, size.height);
}

static void
mondrian_layer_set_contents_scale(id self, SEL _cmd, CGFloat scale)
{
	((void (*)(id, SEL, CGFloat))mondrian_orig_layer_set_contents_scale)(self, _cmd, scale);
	mondrian_metal_say("mondrian-metal: layer setContentsScale %.2f\n", (double)scale);
}

static IMP mondrian_orig_layer_init;
static IMP mondrian_orig_layer_init_with;
static IMP mondrian_orig_layer_set_device;

static id
mondrian_layer_device(void)
{
	if (mondrian_metal_device != nil) {
		return mondrian_metal_device;
	}
	return mondrian_metal_default_device();
}

static id
mondrian_layer_init(id self, SEL _cmd)
{
	id result = ((id (*)(id, SEL))mondrian_orig_layer_init)(self, _cmd);

	if (result != nil) {
		id device = ((id (*)(id, SEL))objc_msgSend)(result, @selector(device));

		if (device == nil) {
			mondrian_metal_say("mondrian-metal: CAMetalLayer device filled\n");
			((void (*)(id, SEL, id))objc_msgSend)(result,
			    @selector(setDevice:), mondrian_layer_device());
		}
	}
	return result;
}

static id
mondrian_layer_init_with(id self, SEL _cmd, id layer)
{
	id result = ((id (*)(id, SEL, id))mondrian_orig_layer_init_with)(self, _cmd, layer);

	if (result != nil) {
		id device = ((id (*)(id, SEL))objc_msgSend)(result, @selector(device));

		if (device == nil) {
			mondrian_metal_say("mondrian-metal: CAMetalLayer device filled (copy)\n");
			((void (*)(id, SEL, id))objc_msgSend)(result,
			    @selector(setDevice:), mondrian_layer_device());
		}
	}
	return result;
}

static void
mondrian_layer_set_device(id self, SEL _cmd, id device)
{
	if (device == nil) {
		device = mondrian_layer_device();
	}
	((void (*)(id, SEL, id))mondrian_orig_layer_set_device)(self, _cmd, device);
}

static void
mondrian_metal_watch_layers(void)
{
	Class cls = objc_getClass("CAMetalLayer");
	Method method;

	if (cls == Nil) {
		return;
	}
	if ((method = class_getInstanceMethod(cls, @selector(init))) != NULL) {
		mondrian_orig_layer_init = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_layer_init);
	}
	if ((method = class_getInstanceMethod(cls, @selector(initWithLayer:))) != NULL) {
		mondrian_orig_layer_init_with = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_layer_init_with);
	}
	if ((method = class_getInstanceMethod(cls, @selector(setDevice:))) != NULL) {
		mondrian_orig_layer_set_device = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_layer_set_device);
	}
	if (getprogname() != NULL && strstr(getprogname(), "AegirPoster") != NULL) {
		if ((method = class_getInstanceMethod(cls, @selector(setBounds:))) != NULL) {
			mondrian_orig_layer_set_bounds = method_getImplementation(method);
			method_setImplementation(method, (IMP)mondrian_layer_set_bounds);
		}
		if ((method = class_getInstanceMethod(cls, @selector(setDrawableSize:))) != NULL) {
			mondrian_orig_layer_set_drawable_size = method_getImplementation(method);
			method_setImplementation(method, (IMP)mondrian_layer_set_drawable_size);
		}
		if ((method = class_getInstanceMethod(cls, @selector(setContentsScale:))) != NULL) {
			mondrian_orig_layer_set_contents_scale = method_getImplementation(method);
			method_setImplementation(method, (IMP)mondrian_layer_set_contents_scale);
		}
	}
	if ((method = class_getInstanceMethod(cls, @selector(nextDrawable))) != NULL) {
		mondrian_orig_layer_next_drawable = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_layer_next_drawable);
	}
}

static void
mondrian_metal_watch_buffers(id device)
{
	Class cls = object_getClass(device);
	Method method;

	if ((method = class_getInstanceMethod(cls, @selector(newBufferWithLength:options:))) != NULL) {
		mondrian_orig_buffer_len = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_buffer_len);
	}
	if ((method = class_getInstanceMethod(cls, @selector(newBufferWithBytes:length:options:))) != NULL) {
		mondrian_orig_buffer_bytes = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_buffer_bytes);
	}
	if ((method = class_getInstanceMethod(cls, @selector(newTextureWithDescriptor:))) != NULL) {
		mondrian_orig_texture = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_texture);
	}
	if ((method = class_getInstanceMethod(cls, @selector(newFunctionWithName:))) != NULL) {
		mondrian_orig_function = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_function);
	}
	/* A renderer usually takes its uniforms from a heap, another class. */
	cls = objc_getClass("NBHeap");
	if (cls != Nil &&
	    (method = class_getInstanceMethod(cls, @selector(newBufferWithLength:options:))) != NULL) {
		mondrian_orig_heap_buffer = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_heap_buffer);
	}
	if (cls != Nil &&
	    (method = class_getInstanceMethod(cls, @selector(newTextureWithDescriptor:))) != NULL) {
		mondrian_orig_heap_texture = method_getImplementation(method);
		method_setImplementation(method, (IMP)mondrian_heap_texture);
	}
}

static void *
mondrian_metal_telemetry_thread(void *unused)
{
	static char table[16384];
	char *save;

	(void)unused;
	for (;;) {
		size_t n;

		sleep(2);
		if (mondrian_metal_device == nil) {
			continue;
		}
		n = native_bridge_metal_telemetry(table, sizeof table);
		if (n == 0) {
			continue;
		}
		save = NULL;
		for (char *row = strtok_r(table, "\n", &save); row != NULL;
		    row = strtok_r(NULL, "\n", &save)) {
			if (row[0] != 0) {
				mondrian_metal_say("M2V %s\n", row);
			}
		}
	}
	return NULL;
}

static void
mondrian_metal_make(void)
{
	/*
	 * The frontend's telemetry is otherwise printed by the CA bundle only at
	 * device status time (once, at boot). With this trigger the provider
	 * prints the same rows every two seconds, so a dump minutes later still
	 * carries the fusion counters the 120 work needs.
	 */
	if (access("/private/var/vm/mondrian-phase1", F_OK) == 0) {
		pthread_t thread;

		if (pthread_create(&thread, NULL,
		    mondrian_metal_telemetry_thread, NULL) == 0) {
			(void)pthread_detach(thread);
		}
	}
	/*
	 * The runtime's and Turnip's diagnostics go to stderr, and stderr in a
	 * WebKit process is discarded: the ring is /dev/console. Without this,
	 * a refused command buffer inside the GPU process says nothing.
	 */
	(void)freopen("/dev/console", "w", stderr);
	/*
	 * The frontend keeps a per-process journal of every pipeline it built,
	 * with the reason it refused one, but only when SHENG_LOG_GPU is set, and
	 * it writes it under the device's cache. A trigger file turns it on for
	 * one boot without changing the boot arguments: the poster extensions are
	 * where a nil pipeline hides.
	 */
	if (access("/private/var/vm/mondrian-gpu-log", F_OK) == 0) {
		setenv("SHENG_LOG_GPU", "1", 1);
		setenv("NMB_LOG_STDERR", "1", 1);
		mondrian_metal_logging = 1;
		mondrian_metal_watch_nil_inserts();
	}
	/*
	 * Pass fusion: the newer runtime fuses adjacent compatible render encoders
	 * of one command buffer (`AdrenoMetal/bridge/patches/0006-...-pass-fusion`),
	 * and it is off unless the environment says otherwise. The newer plugin
	 * sets it from `m2v-pass-fusion`; this provider does not read that argument,
	 * so it is set here, with a trigger file holding its own A/B.
	 */
	if (access("/private/var/vm/mondrian-nopassfusion", F_OK) != 0) {
		setenv("METAL2VULKAN_PASS_FUSION", "1", 1);
	}
	/*
	 * The runtime's PF report - fused pairs, deferred parks and flushes - is
	 * what says whether a render chain is refused at the defer (its end
	 * conditions) or at the fuse (the next encoder's begin conditions). The
	 * frontend writes it to /private/var/tmp/NativeAdrenoMetal.trace and only
	 * when it sees SHENG_PHASE1_OBS; a trigger file arms it for one boot
	 * because the diagnostics cost frames.
	 */
	if (access("/private/var/vm/mondrian-phase1", F_OK) == 0) {
		setenv("SHENG_PHASE1_OBS", "1", 1);
	}
	mondrian_metal_device = nil;
	mondrian_metal_say("mondrian-metal: device open for %s\n", getprogname());
	mondrian_metal_device = native_bridge_metal_open(TURNIP, CACHE, 0, mondrian_metal_missing);
	if (mondrian_metal_device != nil) {
		mondrian_metal_say("mondrian-metal: device \"%s\" for %s\n",
		    [[mondrian_metal_device name] UTF8String], getprogname());
		mondrian_metal_hook_class(mondrian_metal_device,
		    @selector(newCommandQueue), (IMP)mondrian_metal_new_queue,
		    &mondrian_orig_new_queue);
		if (mondrian_metal_logging) {
			mondrian_metal_watch_buffers(mondrian_metal_device);
			mondrian_metal_watch_layers();
		}
	} else {
		mondrian_metal_say("mondrian-metal: no device for %s\n", getprogname());
	}
}

static id
mondrian_metal_default_device(void)
{
	pthread_once(&mondrian_metal_once, mondrian_metal_make);
	return mondrian_metal_device;
}

/*
 * WallpaperKit's poster renderer keeps its uniforms in an array and inserts
 * the frame's buffer without checking it: a creation that answers nil throws
 * -[__NSArrayM insertObject:atIndex:] and the extension dies, with the
 * reason lost (measured 2026-12-05). This logs the nil insert from inside the
 * process, with a backtrace whose image-relative offsets name the caller in
 * the extension; it only runs while the GPU log trigger exists.
 */
static IMP mondrian_orig_nil_insert;

static void
mondrian_nil_insert(id self, SEL _cmd, id object, NSUInteger index)
{
	if (object == nil && mondrian_orig_nil_insert != NULL) {
		void *frames[20];
		int count = backtrace(frames, 20);
		Class cls = object_getClass(self);

		mondrian_metal_say("mondrian-metal: nil inserted into %s at %lu\n",
		    cls != Nil ? class_getName(cls) : "?", (unsigned long)index);
		/* What the array already holds names the object the caller wanted. */
		if ([(NSArray *)self count] > 0) {
			id first = [(NSArray *)self objectAtIndex:0];

			mondrian_metal_say("mondrian-metal:   array holds %lu, first %s\n",
			    (unsigned long)[(NSArray *)self count],
			    class_getName(object_getClass(first)));
		} else {
			mondrian_metal_say("mondrian-metal:   array is empty\n");
		}
		for (int i = 0; i < count; i++) {
			Dl_info info;

			memset(&info, 0, sizeof(info));
			if (dladdr(frames[i], &info) && info.dli_fname != NULL) {
				mondrian_metal_say("  %2d %p %s+0x%lx\n", i, frames[i],
				    info.dli_fname,
				    (unsigned long)((uintptr_t)frames[i] - (uintptr_t)info.dli_fbase));
			} else {
				mondrian_metal_say("  %2d %p ?\n", i, frames[i]);
			}
		}
	}
	((void (*)(id, SEL, id, NSUInteger))mondrian_orig_nil_insert)(self, _cmd, object, index);
}

static void
mondrian_metal_watch_nil_inserts(void)
{
	Class cls = objc_getClass("__NSArrayM");
	Method method;

	if (cls == Nil ||
	    (method = class_getInstanceMethod(cls, @selector(insertObject:atIndex:))) == NULL) {
		return;
	}
	mondrian_orig_nil_insert = method_getImplementation(method);
	method_setImplementation(method, (IMP)mondrian_nil_insert);
}


__attribute__((used, section("__DATA,__interpose")))
static const struct {
	const void *replacement;
	const void *replaced;
} mondrian_metal_interpose[] = {
	{ (const void *)mondrian_metal_default_device, (const void *)MTLCreateSystemDefaultDevice },
};
