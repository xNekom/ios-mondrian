/*
 * /usr/libexec/mondrian-inject.dylib: the library that puts CoreAnimation's OpenGL ES renderer
 * on the Adreno 730.
 *
 * WHO LOADS IT AND WHERE
 *
 *   launchd -> /usr/libexec/backboardd
 *     + DYLD_INSERT_LIBRARIES=/usr/libexec/mondrian-ui-hook.dylib   (kernel patch 0112,
 *       boot-arg mondrian_ui_hook=2, tools/mondrian-ui-hook.m)
 *       + that dylib's constructor dlopen()s this file (see docs/COREANIMATION_GLES.md for the one
 *         line that points it here; today it loads the GPU smoke test from the same function)
 *           + this constructor: wait for MondrianGPU, dlopen(MONDIAN_GL_LIBRARY), hook
 *
 * Everything therefore runs inside backboardd, which is where the window server draws. This file
 * changes nothing outside its own address space.
 *
 * WHAT IT DOES
 *
 *   1. (glslots=1 only) prints the function table iOS's own OpenGL ES builds -- offsets and
 *      names -- and returns without hooking anything. That dump is what completes
 *      tools/gpu/eagl_slots.txt for this userland: see docs/COREANIMATION_GLES.md.
 *   2. Otherwise: waits for the kernel's GPU service (MondrianGPU, xnu patch 0182), loads
 *      /usr/libexec/mondrian-gl.dylib (eagl.c + gl_osmesa.c + Mesa behind them) and replaces two
 *      entries of CA::OGL::GLESContext's vtable:
 *
 *        function_supported()  -- which of its ninety shader "functions" the renderer has; the
 *                                 ones it says no to are ones our library draws with programs of
 *                                 its own (eagl.c), and it has to be told.
 *        function_uniform()    -- the numbers those functions are given (a colour matrix, ...),
 *                                 which eagl.c keeps (mondrian_gl_function_values()).
 *
 *      Without the second hook the lock screen's vibrantColorMatrix layer is a red veil; without
 *      the first, the layer is not drawn at all.
 *
 * Addresses and slots are in tools/gpu/mondrian_offsets.h and are properties of the iOS build
 * (iPhone X 16.7.16, 20H392). Each replacement checks that the slot still holds the function it
 * expects and leaves the vtable alone when it does not, printing what it found: a wrong number is
 * a missing feature, not a crash.
 *
 * NOT YET RUN ON HARDWARE. It compiles for iOS 16 arm64. The scheme is the one a working Adreno
 * 610 port of the same userland uses; the service name, the library path and the numbers differ.
 * The container-manager (personas) workaround that port's injector also carried lives in
 * tools/mondrian-ui-hook.m on this port and is not repeated here: this file is only the GPU.
 *
 * Log lines go to stderr (which launchd sends to /dev/null) and to /dev/console, which on this
 * port is the kernel's log ring: tools/mondrian-boot-log.sh and the console photo show them.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <sys/ucontext.h>
#include <mach-o/dyld.h>

/* The kernel rewrites this one at boot (glblob=1); the root itself is mounted
 * read-only, /private/var is not. */
#define MONDIAN_GL_LIBRARY_WRITABLE "/private/var/vm/mondrian-gl.dylib"

#include <unistd.h>

#include "mondrian_offsets.h"

#define GPU_SERVICE     "MondrianGPU"

extern const void *_dyld_get_shared_cache_range(size_t *length);

static int console_fd = -1;

static void
say(const char *format, ...)
{
	char line[900];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n < 0) {
		return;
	}
	if (n > (int)sizeof(line) - 1) {
		n = (int)sizeof(line) - 1;
	}
	(void)write(STDERR_FILENO, line, (size_t)n);
	if (console_fd >= 0) {
		(void)write(console_fd, line, (size_t)n);
	}
}

/* Is this word in the kernel's boot-args? The whole word, not a prefix of a longer one. */
static int
has_boot_argument(const char *argument)
{
	char arguments[1024] = "";
	size_t length = sizeof(arguments) - 1;
	const char *found;
	size_t used = strlen(argument);

	if (sysctlbyname("kern.bootargs", arguments, &length, NULL, 0) != 0) {
		return 0;
	}
	for (found = strstr(arguments, argument); found != NULL; found = strstr(found + 1, argument)) {
		if ((found == arguments || found[-1] == ' ') &&
		    (found[used] == 0 || found[used] == ' ')) {
			return 1;
		}
	}
	return 0;
}

/* ---- the table iOS's own OpenGL ES hands CoreAnimation (glslots=1) ------------------------- */

/*
 * The offsets in mondrian_offsets.h and eagl_slots.txt were taken from this table. Asking the
 * build itself is the only way to be sure of it: -getMacroContextPrivate returns an array of
 * function pointers, every one of them in OpenGLES, and the cache keeps their names -- the
 * offset of an entry divided by 8 is the index CoreAnimation uses.
 *
 * iOS's context is made here with iOS's own -initWithAPI:properties: (nothing has been replaced
 * yet: the GL library is not loaded in this mode). If it cannot be made -- no GPU behind Apple's
 * GLES -- the dump is empty and the log says so.
 */
static void
dump_slots(void)
{
	Class context_class = objc_getClass("EAGLContext");
	id (*alloc_object)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
	id (*init_context)(id, SEL, unsigned long, id) = (id (*)(id, SEL, unsigned long, id))objc_msgSend;
	void *(*get_table)(id, SEL) = (void *(*)(id, SEL))objc_msgSend;
	id object;
	void **table;
	unsigned named = 0, empty = 0;

	if (context_class == Nil) {
		say("mondrian-gl: glslots: this program has no EAGLContext\n");
		return;
	}
	object = alloc_object((id)context_class, sel_registerName("alloc"));
	object = init_context(object, sel_registerName("initWithAPI:properties:"), 3, nil);
	if (object == nil) {
		say("mondrian-gl: glslots: no context of API 3 from iOS's GLES: nothing to dump\n");
		return;
	}
	table = get_table(object, sel_registerName("getMacroContextPrivate"));
	if (table == NULL) {
		say("mondrian-gl: glslots: -getMacroContextPrivate is NULL\n");
		return;
	}
	for (unsigned slot = 1; slot < MONDIAN_GL_TABLE_SLOTS; slot++) {
		Dl_info info;

		if (table[slot] == NULL) {
			/* the table is shorter than the space eagl.c keeps for it: stop at its end */
			if (++empty > 32) {
				break;
			}
			continue;
		}
		empty = 0;
		if (dladdr(table[slot], &info) && info.dli_sname != NULL && info.dli_sname[0] == 'g') {
			say("mondrian-gl: slot %#06x %s\n", slot * 8, info.dli_sname);
			named++;
		} else {
			say("mondrian-gl: slot %#06x (not named)\n", slot * 8);
		}
	}
	say("mondrian-gl: glslots: %u entries named; tools/gpu/mkeagl.py --from-log completes "
	    "eagl_slots.txt\n", named);
}

/* ---- replacing a vtable entry -------------------------------------------------------------- */

static uintptr_t slide;

static void *
replace_virtual(const char *what, uintptr_t slot, uintptr_t expected, void *replacement)
{
	uintptr_t *entry = (uintptr_t *)(slot + slide);
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);
	void *original;

	if (*entry != expected + slide) {
		say("mondrian-gl: %s: slot holds %#lx, expected %#lx: left alone\n", what, *entry - slide,
		    (unsigned long)expected);
		return NULL;
	}
	if (vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
		say("mondrian-gl: %s: table not writable\n", what);
		return NULL;
	}
	original = (void *)*entry;
	*entry = (uintptr_t)replacement;
	(void)vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ);
	return original;
}

/*
 * The "function" the context is drawing with lives at a fixed place inside it: see
 * mondrian_offsets.h, where both offsets are named.
 */
static unsigned
context_function(void *context)
{
	void *state = *(void **)((char *)context + MONDIAN_CA_CONTEXT_STATE);

	return state != NULL ? *(unsigned *)((char *)state + MONDIAN_CA_FUNCTION_FIELD) : 0;
}

static int (*orig_function_supported)(void *context);
static void (*orig_function_uniform)(void *context, unsigned index, size_t components, size_t count,
    const float *values);
static void (*gl_function_refused)(unsigned function);
static void (*gl_function_values)(void *context, unsigned function, unsigned index, size_t components,
    size_t count, const float *values);

static int
my_function_supported(void *context)
{
	static uint8_t said[256];
	int supported = orig_function_supported(context);
	unsigned function = context_function(context);

	if (!supported) {
		if (gl_function_refused != NULL) {
			gl_function_refused(function);
		}
		if (!said[function & 255]) {
			said[function & 255] = 1;
			say("mondrian-gl: CoreAnimation's GL renderer has no function %u\n", function);
		}
	}
	return supported;
}

static void
my_function_uniform(void *context, unsigned index, size_t components, size_t count, const float *values)
{
	gl_function_values(context, context_function(context), index, components, count, values);
	orig_function_uniform(context, index, components, count, values);
}

static void
gl_hooks(void *library)
{
	size_t length = 0;
	const void *cache = _dyld_get_shared_cache_range(&length);

	if (cache == NULL || library == NULL) {
		say("mondrian-gl: no shared cache or no library: nothing hooked\n");
		return;
	}
	slide = (uintptr_t)cache - MONDIAN_CACHE_BASE;
	gl_function_refused = (void (*)(unsigned))dlsym(library, "mondrian_gl_function_refused");
	gl_function_values = (void (*)(void *, unsigned, unsigned, size_t, size_t, const float *))dlsym(library,
	    "mondrian_gl_function_values");
	orig_function_supported = replace_virtual("function_supported",
	    MONDIAN_CA_GLESCONTEXT_VTABLE + 0x10 + MONDIAN_CA_VSLOT_FUNCTION_SUPPORTED,
	    MONDIAN_CA_FN_FUNCTION_SUPPORTED, my_function_supported);
	if (gl_function_values != NULL) {
		orig_function_uniform = replace_virtual("function_uniform",
		    MONDIAN_CA_GLESCONTEXT_VTABLE + 0x10 + MONDIAN_CA_VSLOT_FUNCTION_UNIFORM,
		    MONDIAN_CA_FN_FUNCTION_UNIFORM, my_function_uniform);
	}
	say("mondrian-gl: GLESContext hooks: function_supported %s, function_uniform %s\n",
	    orig_function_supported ? "on" : "OFF", orig_function_uniform ? "on" : "OFF");
}

/* ---- where a crash happened, in the console ------------------------------------------------- */

static void
where(const char *what, void *address)
{
	Dl_info info;

	if (dladdr(address, &info) && info.dli_fname != NULL) {
		say("mondrian-crash: %s %p = %s+0x%lx (%s)\n", what, address, info.dli_fname,
		    (unsigned long)((char *)address - (char *)info.dli_fbase), info.dli_sname ? info.dli_sname : "?");
	} else {
		say("mondrian-crash: %s %p (no image)\n", what, address);
	}
}

static void
crash(int signal_number, siginfo_t *info, void *context)
{
	ucontext_t *state = (ucontext_t *)context;
	void *frames[16];
	int count;

	say("mondrian-crash: signal %d at address %p\n", signal_number, info ? info->si_addr : NULL);
	if (state != NULL && state->uc_mcontext != NULL) {
		where("pc", (void *)state->uc_mcontext->__ss.__pc);
		where("lr", (void *)state->uc_mcontext->__ss.__lr);
	}
	count = backtrace(frames, 16);
	for (int i = 0; i < count; i++) {
		where("bt", frames[i]);
	}
	signal(signal_number, SIG_DFL);
	raise(signal_number);
}

static void
crash_handlers(void)
{
	struct sigaction action;
	int signals[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGTRAP, SIGFPE };

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = crash;
	action.sa_flags = SA_SIGINFO;
	for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
		(void)sigaction(signals[i], &action, NULL);
	}
}

/*
 * The boot screen. iOS's ProgressUI (loaded in backboardd on this root, not
 * SpringBoard) draws the Apple logo and a progress-bar layer while the system
 * boots. PUIProgressWindow's `initWithOptions:contextLevel:appearance:` stores
 * options bit 0 in `_showsProgressBar`; `_layoutScreen` then creates the
 * progress layer only when that ivar is set and adds the Apple logo layer
 * separately. Clear bit 0 so the bar layer is never created; the logo stays.
 * `_drawProgressLayerInContext:` is also made a no-op in case another path
 * still draws the progress layer. Measured 2026-12-17: both backboardd
 * instances already arrive with options 0 and no progress layer, the logo
 * layer is their only sublayer, and hiding them removes the logo while the
 * small pill below the logo stays -- so that pill is not this window's bar
 * (the framebuffer scrub in xnu 0638 handles it). The visibility and layout
 * hooks below are logging/pass-through only; they must not hide the logo.
 */
static id (*pui_init_orig)(id, SEL, unsigned long, long, float);
static void (*pui_layout_orig)(id, SEL);
static void (*pui_visible_orig)(id, SEL, BOOL);
static int pui_hooked;
static int pui_init_hooked;
static int pui_layout_hooked;
static int pui_visible_hooked;
static int pui_init_calls;
static int pui_layout_calls;
static int pui_visible_calls;

static void *
pui_ivar(id obj, const char *name)
{
	Ivar iv = class_getInstanceVariable(object_getClass(obj), name);

	if (iv == NULL) {
		return NULL;
	}
	return (char *)obj + ivar_getOffset(iv);
}

typedef struct {
	double x, y, width, height;
} PuiRect;

static void
pui_dump_layer(id layer, int depth)
{
	unsigned n = 0, i;
	id kids;

	if (layer == nil || depth > 2) {
		return;
	}
	kids = ((id (*)(id, SEL))objc_msgSend)(layer,
	    sel_registerName("sublayers"));
	n = kids != nil ? (unsigned)((unsigned long (*)(id, SEL))objc_msgSend)(
	    kids, sel_registerName("count")) : 0;
	{
		PuiRect fr = ((PuiRect (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("frame"));
		id cont = ((id (*)(id, SEL))objc_msgSend)(layer,
		    sel_registerName("contents"));

		say("mondrian-gl: PUI L%d %s %.1fx%.1f at %.1f,%.1f cont %s sub %u\n",
		    depth, object_getClassName(layer), fr.width, fr.height,
		    fr.x, fr.y, cont != nil ? object_getClassName(cont) : "nil",
		    n);
	}
	for (i = 0; i < n && i < 6; i++) {
		id sub = ((id (*)(id, SEL, unsigned long))objc_msgSend)(kids,
		    sel_registerName("objectAtIndex:"), i);

		pui_dump_layer(sub, depth + 1);
	}
}

static void
pui_layout_force(id self, SEL cmd)
{
	unsigned char *shows = pui_ivar(self, "_showsProgressBar");
	unsigned char *render = pui_ivar(self, "_renderWithIOSurface");
	int *dev = pui_ivar(self, "_deviceClass");
	id *logo = pui_ivar(self, "_appleLogo");
	id *root = pui_ivar(self, "_layer");
	id *prog = pui_ivar(self, "_progressLayer");
	id *ios = pui_ivar(self, "_ioSurfaceLayer");
	int n = ++pui_layout_calls;

	if (n <= 8) {
		say("mondrian-gl: PUI layout#%d self=%p before shows=%d render=%d dev=%d logo=%p root=%p prog=%p ios=%p\n",
		    n, (void *)self, shows ? (int)*shows : -1,
		    render ? (int)*render : -1, dev ? *dev : -1,
		    logo ? (void *)*logo : NULL, root ? (void *)*root : NULL,
		    prog ? (void *)*prog : NULL, ios ? (void *)*ios : NULL);
	}
	if (shows != NULL) {
		*shows = 0;
	}
	if (pui_layout_orig != NULL) {
		pui_layout_orig(self, cmd);
	}
	if (n <= 8) {
		double *pw = pui_ivar(self, "_progressWidth");
		double *ph = pui_ivar(self, "_progressHeight");
		double *px = pui_ivar(self, "_progressXDelta");
		double *py = pui_ivar(self, "_progressYDelta");
		float *cur = pui_ivar(self, "_currentProgress");

		say("mondrian-gl: PUI layout#%d after shows=%d logo=%p prog=%p ios=%p pw=%.1f ph=%.1f px=%.1f py=%.1f cur=%.3f\n",
		    n, shows ? (int)*shows : -1, logo ? (void *)*logo : NULL,
		    prog ? (void *)*prog : NULL, ios ? (void *)*ios : NULL,
		    pw ? *pw : -1.0, ph ? *ph : -1.0, px ? *px : -1.0,
		    py ? *py : -1.0, cur ? (double)*cur : -1.0);
		if (root != NULL && *root != nil) {
			pui_dump_layer(*root, 0);
		}
	}
	/*
	 * The logo is the Apple logo layer of this window and must stay
	 * visible. Do not hide the root here: hiding it removed the logo in
	 * the 10:26 boot (measured 2026-12-17) while the sliver on the black
	 * screen still appeared, so the sliver is not this window's progress
	 * layer. Only the progress bar itself is suppressed.
	 */
	(void)prog;
	(void)ios;
	(void)root;
}

static id
pui_init_no_bar(id self, SEL cmd, unsigned long options, long level,
    float appearance)
{
	int n = ++pui_init_calls;

	if (n <= 8) {
		say("mondrian-gl: PUI init#%d self=%p options=0x%lx level=%ld appearance=%.2f in %s\n",
		    n, (void *)self, options, level, (double)appearance,
		    getprogname() != NULL ? getprogname() : "?");
	}
	if (pui_init_orig == NULL) {
		return nil;
	}
	return pui_init_orig(self, cmd, options & ~1UL, level, appearance);
}

static void
pui_set_visible_no(id self, SEL cmd, BOOL visible)
{
	int n = ++pui_visible_calls;

	if (n <= 8) {
		say("mondrian-gl: PUI setVisible#%d self=%p visible=%d passed through\n",
		    n, (void *)self, (int)visible);
	}
	if (pui_visible_orig != NULL) {
		pui_visible_orig(self, cmd, visible);
	}
}

static void
pui_no_progress(__unused id self, __unused SEL cmd, __unused void *ctx)
{
	static int said;

	if (!said) {
		said = 1;
		say("mondrian-gl: PUI draw-progress called\n");
	}
}

static void
pui_try_hook(void)
{
	Class cls;
	Method m;

	if (pui_hooked && pui_init_hooked && pui_layout_hooked &&
	    pui_visible_hooked) {
		return;
	}
	cls = objc_getClass("PUIProgressWindow");
	if (cls == Nil) {
		return;
	}
	if (!pui_init_hooked) {
		m = class_getInstanceMethod(cls,
		    sel_registerName("initWithOptions:contextLevel:appearance:"));
		if (m != NULL) {
			pui_init_orig = (void *)method_setImplementation(m,
			    (IMP)pui_init_no_bar);
			pui_init_hooked = 1;
		}
	}
	if (!pui_layout_hooked) {
		m = class_getInstanceMethod(cls, sel_registerName("_layoutScreen"));
		if (m != NULL) {
			pui_layout_orig = (void *)method_setImplementation(m,
			    (IMP)pui_layout_force);
			pui_layout_hooked = 1;
		}
	}
	if (!pui_visible_hooked) {
		m = class_getInstanceMethod(cls, sel_registerName("setVisible:"));
		if (m != NULL) {
			pui_visible_orig = (void *)method_setImplementation(m,
			    (IMP)pui_set_visible_no);
			pui_visible_hooked = 1;
		}
	}
	if (!pui_hooked) {
		m = class_getInstanceMethod(cls,
		    sel_registerName("_drawProgressLayerInContext:"));
		if (m != NULL) {
			(void)method_setImplementation(m, (IMP)pui_no_progress);
			pui_hooked = 1;
		}
	}
	if (pui_init_hooked || pui_hooked || pui_layout_hooked ||
	    pui_visible_hooked) {
		say("mondrian-gl: ProgressUI hooked (init %d layout %d visible %d draw %d) in %s\n",
		    pui_init_hooked, pui_layout_hooked, pui_visible_hooked,
		    pui_hooked, getprogname() != NULL ? getprogname() : "?");
	}
}

static void
pui_image_added(__unused const struct mach_header *mh,
    __unused intptr_t slide)
{
	pui_try_hook();
}

static void
pui_install(void)
{
	pui_try_hook();
	if (!pui_hooked || !pui_init_hooked || !pui_layout_hooked ||
	    !pui_visible_hooked) {
		_dyld_register_func_for_add_image(pui_image_added);
	}
}

/*
 * AegirPoster's Astronomy poster view traps in -[NUNIAstronomyVistaView
 * dealloc] once its renderer's device is replaced (measured 2026-12-16: a
 * SIGTRAP in NanoUniverse's teardown, and the extension then loops on
 * check-in timeouts). Skipping that dealloc lets the poster check in and stay
 * up; /private/var/vm/mondrian-wp-keep-dealloc restores the original for an
 * A/B. Hook the class when NanoUniverse loads, silently (no per-dealloc log).
 */
static void (*wp_orig_dealloc)(id, SEL);
static int wp_dealloc_hooked;

static void
wp_dealloc(id self, SEL _cmd)
{
	if (access("/private/var/vm/mondrian-wp-keep-dealloc", F_OK) == 0) {
		wp_orig_dealloc(self, _cmd);
	}
}

static void
wp_image_added(const struct mach_header *header, intptr_t slide)
{
	Method *methods;
	unsigned int count = 0, i;
	Class cls;

	(void)header;
	(void)slide;
	if (wp_dealloc_hooked) {
		return;
	}
	cls = objc_getClass("NUNIAstronomyVistaView");
	if (cls == Nil) {
		return;
	}
	methods = class_copyMethodList(cls, &count);
	for (i = 0; i < count; i++) {
		if (strcmp(sel_getName(method_getName(methods[i])), "dealloc") == 0) {
			wp_orig_dealloc = (void *)method_getImplementation(methods[i]);
			method_setImplementation(methods[i], (IMP)wp_dealloc);
			wp_dealloc_hooked = 1;
			break;
		}
	}
	free(methods);
}

/*
 * ClockKitUI's CLKUIResourceManager takes its Metal device in -init and
 * returns it from +sharedDevice. In AegirPoster that ivar is nil (measured
 * 2026-12-19): -[CLKUIMetalAtlas bind:slot:] runs with a nil encoder, falls
 * back to +sharedDevice, gets nil, so it never creates or stores its texture
 * and retries on every call. Each retry grows the process footprint until it
 * reaches its jetsam limit; then CLKUIResourceManager's eviction runs every
 * frame and pins AegirPoster at ~80% CPU while the screen is on (56-65 C).
 * Restore the device the resource manager was meant to hold: +sharedDevice
 * keeps its original result when non-nil and otherwise returns this port's
 * bridged device (MTLCreateSystemDefaultDevice is interposed by the
 * provider). Hooking the class method works whether the manager was already
 * built without a device or the device is requested before its first bind.
 */
static id (*rm_orig_shared_device)(id, SEL);
static id rm_fallback_device;
static int rm_shared_device_hooked;
static int rm_fallback_reported;

static id
rm_shared_device(id self, SEL _cmd)
{
	id device = nil;

	if (rm_orig_shared_device != NULL) {
		device = rm_orig_shared_device(self, _cmd);
	}
	if (device == nil) {
		if (rm_fallback_device == nil) {
			void *sym = dlsym(RTLD_DEFAULT,
			    "MTLCreateSystemDefaultDevice");

			if (sym != NULL) {
				rm_fallback_device =
				    ((id (*)(void))sym)();
			}
		}
		device = rm_fallback_device;
		if (device != nil && !rm_fallback_reported) {
			rm_fallback_reported = 1;
			say("mondrian-gl: CLKUI sharedDevice was nil, using %s\n",
			    class_getName(object_getClass(device)));
		}
	}
	return device;
}

static void
rm_shared_device_hook(void)
{
	Class cls;
	Method method;

	if (rm_shared_device_hooked) {
		return;
	}
	cls = objc_getClass("CLKUIMetalResourceManager");
	if (cls == Nil) {
		return;
	}
	method = class_getClassMethod(cls, sel_registerName("sharedDevice"));
	if (method == NULL) {
		return;
	}
	rm_orig_shared_device = (void *)method_getImplementation(method);
	method_setImplementation(method, (IMP)rm_shared_device);
	rm_shared_device_hooked = 1;
}

static void
poster_image_added(const struct mach_header *header, intptr_t slide)
{
	wp_image_added(header, slide);
	rm_shared_device_hook();
}

static void
poster_retry(void *unused)
{
	static const int delays_ms[] = { 100, 300, 800, 1500 };
	static unsigned next;
	unsigned k;

	(void)unused;
	rm_shared_device_hook();
	if (rm_shared_device_hooked ||
	    next >= sizeof(delays_ms) / sizeof(delays_ms[0])) {
		return;
	}
	k = next++;
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,
	    (int64_t)delays_ms[k] * NSEC_PER_MSEC),
	    dispatch_get_main_queue(), NULL, poster_retry);
}

__attribute__((constructor)) static void
mondrian_inject(void)
{
	const char *name = getprogname();
	io_service_t gpu;
	void *library;

	console_fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (name != NULL && strcmp(name, "backboardd") == 0) {
		pui_install();
	}
	/*
	 * The window server, and the wallpaper's poster extensions: those render
	 * the lock screen's picture into L008 surfaces of their own, and measured
	 * without this they stay entirely zero (the compositor then reads 0 of
	 * 5304 bytes non-zero) and libxpc kills each extension with "extension
	 * check-in timeout". The kernel hands the extensions this library from its
	 * writable path (/private/var/vm), so one build covers both.
	 */
	if (name == NULL || (strcmp(name, "backboardd") != 0 && strstr(name, "Poster") == NULL &&
	    !(strcmp(name, "SpringBoard") == 0 && has_boot_argument("glsb=1")))) {
		return;
	}
	say("mondrian-gl: interposer armed in %s\n", name);
	if (strstr(name, "Poster") != NULL) {
		_dyld_register_func_for_add_image(poster_image_added);
		wp_image_added(NULL, 0);
		rm_shared_device_hook();
		if (!rm_shared_device_hooked) {
			poster_retry(NULL);
		}
	}
	/*
	 * What a poster extension can actually reach in its own address space.
	 * The interposer only renders for a process that asks for an
	 * EAGLContext (the class has to be loaded there) and only helps a
	 * process that renders with CoreAnimation's own renderer (it hooks
	 * CA::OGL::GLESContext, which lives in QuartzCore). Measured: no
	 * process other than backboardd has ever created a context, so say
	 * which of the two is missing instead of arming and hoping.
	 */
	if (strstr(name, "Poster") != NULL) {
		say("mondrian-gl: %s sees EAGLContext %s, CAContext %s, CARenderer %s\n",
		    name, objc_getClass("EAGLContext") != Nil ? "yes" : "no",
		    objc_getClass("CAContext") != Nil ? "yes" : "no",
		    objc_getClass("CARenderer") != Nil ? "yes" : "no");
	}
	if (has_boot_argument("glslots=1")) {
		dump_slots();
		return;
	}
	if (access(MONDIAN_GL_LIBRARY, R_OK) != 0 &&
	    access(MONDIAN_GL_LIBRARY_WRITABLE, R_OK) != 0) {
		say("mondrian-gl: no %s: the window server keeps its renderer\n", MONDIAN_GL_LIBRARY);
		return;
	}
	/*
	 * The kernel publishes the service once the root filesystem is there:
	 * give it a moment, but not five seconds. Measured: an extension has
	 * roughly a second of check-in budget before libxpc kills it with
	 * "extension check-in timeout", so a constructor that can block for
	 * 50 x 100 ms eats the budget before it arms anything.
	 */
	for (int i = 0; i < 3; i++) {
		gpu = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(GPU_SERVICE));
		if (gpu != 0) {
			break;
		}
		usleep(100000);
	}
	if (gpu == 0) {
		say("mondrian-gl: %s: no %s after 300 ms, the renderer stays iOS's\n", name, GPU_SERVICE);
		return;
	}
	IOObjectRelease(gpu);
	crash_handlers();
	library = dlopen(access(MONDIAN_GL_LIBRARY_WRITABLE, R_OK) == 0 ?
	    MONDIAN_GL_LIBRARY_WRITABLE : MONDIAN_GL_LIBRARY, RTLD_NOW);
	gl_hooks(library);
	say("mondrian-crash: handlers set, GL %s\n", library != NULL ? "loaded" : dlerror());
	/*
	 * CoreAnimation only asks for a Metal device when the accelerator can
	 * give it one. With this port's provider in the window server, a factory
	 * call answers Turnip's device; the trigger file gates it because the
	 * compositor's Metal renderer is the experiment, not the stable path.
	 */
	if (access("/private/var/vm/mondrian-metal-ca", F_OK) == 0 &&
	    access("/private/var/vm/libmondrianmetal.dylib", F_OK) == 0) {
		void *metal = dlopen("/private/var/vm/libmondrianmetal.dylib",
		    RTLD_NOW | RTLD_GLOBAL);

		say("mondrian-crash: Metal provider %s\n",
		    metal != NULL ? "loaded" : dlerror());
	}
	/*
	 * No syslog() here, ever: this runs from an image initializer, and
	 * syslog -> libsystem_asl -> os_log_shim_enabled -> dispatch blocks in
	 * mach_msg until the process is dead. Measured on the phone
	 * (2026-11-15): every injected daemon stopped inside this call, so
	 * backboardd's window server never started and SpringBoard's main
	 * queue never drained -- no presents, no display link, black panel.
	 * The line above is the log.
	 */
}
