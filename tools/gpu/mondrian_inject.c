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
 * TEMPORARY (2026-12-16): AegirPoster NanoUniverse probe. The Astronomy
 * preview crashes with SIGTRAP in NanoUniverse's teardown right after
 * the renderer device is replaced; log the VistaView dealloc and allow
 * skipping it with /private/var/vm/mondrian-wp-skip-dealloc. Remove
 * after the test.
 */
#include <mach-o/loader.h>
extern void _dyld_register_func_for_add_image(void (*)(const struct mach_header *, intptr_t));

static void (*wpprobe_orig_dealloc)(id, SEL);
static int wpprobe_hooked;

static void
wpprobe_log(const char *line)
{
	if (console_fd >= 0) {
		(void)write(console_fd, line, strlen(line));
	}
	(void)write(STDERR_FILENO, line, strlen(line));
}

static void
wpprobe_dealloc(id self, SEL _cmd)
{
	char line[256];

	snprintf(line, sizeof(line), "MONDRIAN WP: vista dealloc enter self=%p\n", self);
	wpprobe_log(line);
	if (access("/private/var/vm/mondrian-wp-skip-dealloc", F_OK) == 0) {
		wpprobe_log("MONDRIAN WP: vista dealloc skipped\n");
		return;
	}
	wpprobe_orig_dealloc(self, _cmd);
	wpprobe_log("MONDRIAN WP: vista dealloc done\n");
}

/* TEMPORARY (2026-12-16): ClockKitUI CLKUIQuadView probe. The poster's
 * Astronomy vista never reaches -[CAMetalLayer nextDrawable]; log whether
 * its quad view is paused / has no drawable / never receives a render call. */
static void wpck_logf(const char *format, ...)
{
	char line[600];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n <= 0) {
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

static Ivar
wpck_ivar(Class cls, const char *name)
{
	while (cls != Nil) {
		Ivar iv = class_getInstanceVariable(cls, name);

		if (iv != NULL) {
			return iv;
		}
		cls = class_getSuperclass(cls);
	}
	return NULL;
}

static void
wpck_state(id self, const char *what)
{
	char line[700];
	int n = 0;
	Class cls;

	if (self == nil) {
		wpck_logf("MONDRIAN CK: %s self=nil\n", what);
		return;
	}
	cls = object_getClass(self);
	n += snprintf(line + n, sizeof(line) - (size_t)n, "MONDRIAN CK: %s self=%p class=%s",
	    what, self, class_getName(cls));
	if (n > (int)sizeof(line) - 120) {
		n = (int)sizeof(line) - 120;
	}
	{
		static const char *const names[] = {
			"_paused", "_disabledRenderingReasons", "_metalLayer",
			"_displayLink", "_preferredFramesPerSecond", "_frameNum",
			"_isDrawableSizeNeedsUpdate", "_expectedCountPerFrame",
			"_layer", "_animationsPaused", "_legibilityEnabled",
		};
		for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			Ivar iv = wpck_ivar(cls, names[i]);
			const char *type;
			ptrdiff_t off;
			char *p;
			unsigned long long val = 0;
			int room = (int)sizeof(line) - n - 24;

			if (iv == NULL || room < 8) {
				continue;
			}
			type = ivar_getTypeEncoding(iv);
			off = ivar_getOffset(iv);
			p = (char *)self + off;
			if (type == NULL) {
				continue;
			}
			if (type[0] == 'c' || type[0] == 'C' || type[0] == 'B') {
				val = *(unsigned char *)p;
			} else if (type[0] == 'i' || type[0] == 'I') {
				val = *(unsigned int *)p;
			} else if (type[0] == 's' || type[0] == 'S') {
				val = *(unsigned short *)p;
			} else if (type[0] == 'q' || type[0] == 'Q' || type[0] == 'd') {
				val = *(unsigned long long *)p;
			} else if (type[0] == '@' || type[0] == '#' || type[0] == '*') {
				val = *(unsigned long long *)p;
			} else {
				continue;
			}
			n += snprintf(line + n, sizeof(line) - (size_t)n, " %s=0x%llx",
			    names[i], val);
			if (strcmp(names[i], "_disabledRenderingReasons") == 0 &&
			    type[0] == '@' && val != 0) {
				id object = (id)(uintptr_t)val;
				id description = ((id (*)(id, SEL))objc_msgSend)(object,
				    sel_registerName("description"));
				const char *desc = description != nil ?
				    ((const char *(*)(id, SEL))objc_msgSend)(description,
				    sel_registerName("UTF8String")) : NULL;
				if (desc != NULL) {
					snprintf(line + n, sizeof(line) - (size_t)n,
					    "(%s)", desc);
					n = (int)strlen(line);
				}
			}
		}
	}
	{
		SEL sel_paused = sel_registerName("isPaused");
		SEL sel_hidden = sel_registerName("isHidden");
		SEL sel_window = sel_registerName("window");
		SEL sel_resp = sel_registerName("respondsToSelector:");

		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(self, sel_resp, sel_paused)) {
			BOOL paused = ((BOOL (*)(id, SEL))objc_msgSend)(self, sel_paused);
			n += snprintf(line + n, sizeof(line) - (size_t)n,
			    " isPaused=%d", paused);
		}
		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(self, sel_resp, sel_hidden)) {
			BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(self, sel_hidden);
			n += snprintf(line + n, sizeof(line) - (size_t)n,
			    " hidden=%d", hidden);
		}
		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(self, sel_resp, sel_window)) {
			id window = ((id (*)(id, SEL))objc_msgSend)(self, sel_window);
			n += snprintf(line + n, sizeof(line) - (size_t)n,
			    " window=%p", window);
		}
	}
	if (n < (int)sizeof(line) - 2) {
		line[n++] = '\n';
		line[n] = 0;
	}
	wpck_logf("%s", line);
}

static void wpck_hook_in(const char *clsname, const char *selname, IMP replacement,
    IMP *original, const char *image_filter)
{
	Class cls = objc_getClass(clsname);
	SEL sel;
	Method method;
	IMP imp;
	Dl_info info;
	const char *image = "?";
	const char *type = "?";

	if (original != NULL && *original != NULL) {
		return;
	}
	if (cls == Nil) {
		wpck_logf("MONDRIAN CK: no class %s for %s\n", clsname, selname);
		return;
	}
	sel = sel_registerName(selname);
	method = class_getInstanceMethod(cls, sel);
	if (method == NULL) {
		wpck_logf("MONDRIAN CK: %s has no %s\n", clsname, selname);
		return;
	}
	imp = method_getImplementation(method);
	memset(&info, 0, sizeof(info));
	if (dladdr((void *)imp, &info) && info.dli_fname != NULL) {
		image = info.dli_fname;
	}
	type = method_getTypeEncoding(method);
	if (image_filter != NULL && strstr(image, image_filter) == NULL) {
		wpck_logf("MONDRIAN CK: leave %s %s in %s\n", clsname, selname, image);
		return;
	}
	*original = imp;
	method_setImplementation(method, replacement);
	wpck_logf("MONDRIAN CK: hooked %s %s type=%s imp=%s+0x%lx\n", clsname,
	    selname, type != NULL ? type : "?", image,
	    (unsigned long)((uintptr_t)imp - (uintptr_t)info.dli_fbase));
}

static void wpck_hook(const char *clsname, const char *selname, IMP replacement,
    IMP *original, int allow_quartz)
{
	wpck_hook_in(clsname, selname, replacement, original, "ClockKitUI");
	if (allow_quartz && objc_getClass(clsname) != Nil) {
		SEL sel = sel_registerName(selname);
		Method method = class_getInstanceMethod(objc_getClass(clsname), sel);

		if (method != NULL && original != NULL && *original == NULL) {
			Dl_info info;

			memset(&info, 0, sizeof(info));
			if (dladdr((void *)method_getImplementation(method), &info) &&
			    info.dli_fname != NULL && strstr(info.dli_fname, "QuartzCore") != NULL) {
				wpck_hook_in(clsname, selname, replacement, original, "QuartzCore");
			}
		}
	}
}

static unsigned wpck_calls[16];
static IMP wpck_orig_add_reason, wpck_orig_remove_reason, wpck_orig_set_paused;
static IMP wpck_orig_set_paused_reason, wpck_orig_is_drawable, wpck_orig_render_sync;
static IMP wpck_orig_update_size, wpck_orig_display_check;
static IMP wpck_orig_layer_is_drawable;

static void
wpck_add_reason(id self, SEL _cmd, uintptr_t reason)
{
	unsigned call = ++wpck_calls[0];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: addReason #%u arg=0x%lx\n", call,
		    (unsigned long)reason);
		wpck_state(self, "addReason");
	}
	((void (*)(id, SEL, uintptr_t))wpck_orig_add_reason)(self, _cmd, reason);
}

static void
wpck_remove_reason(id self, SEL _cmd, uintptr_t reason)
{
	unsigned call = ++wpck_calls[1];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: removeReason #%u arg=0x%lx\n", call,
		    (unsigned long)reason);
		wpck_state(self, "removeReason");
	}
	((void (*)(id, SEL, uintptr_t))wpck_orig_remove_reason)(self, _cmd, reason);
}


static void
wpck_bt(const char *what)
{
	void *frames[14];
	int count = backtrace(frames, 14);
	int i;

	for (i = 1; i < count && i < 10; i++) {
		Dl_info info;

		memset(&info, 0, sizeof(info));
		if (dladdr(frames[i], &info) && info.dli_fname != NULL) {
			const char *base = strrchr(info.dli_fname, '/');

			wpck_logf("MONDRIAN CK: bt %s %d %s+0x%lx %s\n", what, i,
			    base != NULL ? base + 1 : info.dli_fname,
			    (unsigned long)((uintptr_t)frames[i] -
			    (uintptr_t)info.dli_fbase),
			    info.dli_sname != NULL ? info.dli_sname : "?");
		}
	}
}

static id
wpck_ivobj(id self, const char *name)
{
	Class cls;

	if (self == nil) {
		return nil;
	}
	cls = object_getClass(self);
	while (cls != Nil) {
		Ivar iv = class_getInstanceVariable(cls, name);

		if (iv != NULL) {
			const char *type = ivar_getTypeEncoding(iv);

			if (type != NULL && type[0] == '@') {
				return object_getIvar(self, iv);
			}
			return nil;
		}
		cls = class_getSuperclass(cls);
	}
	return nil;
}

static void
wpck_obj_info(id object, const char *what)
{
	SEL sel_name = sel_registerName("name");

	if (object == nil) {
		wpck_logf("MONDRIAN CK: %s nil\n", what);
		return;
	}
	{
		Class cls = object_getClass(object);
		const char *cname = cls != Nil ? class_getName(cls) : "?";

		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(object,
		    sel_registerName("respondsToSelector:"), sel_name)) {
			id name = ((id (*)(id, SEL))objc_msgSend)(object, sel_name);
			const char *utf8 = name != nil ?
			    ((const char *(*)(id, SEL))objc_msgSend)(name,
			    sel_registerName("UTF8String")) : NULL;

			wpck_logf("MONDRIAN CK: %s %s name=%s\n", what, cname,
			    utf8 != NULL ? utf8 : "?");
		} else {
			wpck_logf("MONDRIAN CK: %s %s (no name)\n", what, cname);
		}
	}
}

typedef struct {
	double width, height;
} wpck_size;

static void
wpck_quad_dump(id quad, const char *what)
{
	id layer;
	id reasons;

	if (quad == nil) {
		wpck_logf("MONDRIAN CK: %s quad=nil\n", what);
		return;
	}
	layer = wpck_ivobj(quad, "_metalLayer");
	wpck_logf("MONDRIAN CK: %s quad=%p layer=%p\n", what, quad, layer);
	if (layer != nil) {
		SEL sel_device = sel_registerName("device");
		SEL sel_size = sel_registerName("drawableSize");
		SEL sel_resp = sel_registerName("respondsToSelector:");

		wpck_obj_info(layer, "layerClass");
		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(layer, sel_resp, sel_device)) {
			id device = ((id (*)(id, SEL))objc_msgSend)(layer, sel_device);

			wpck_obj_info(device, "layerDevice");
		}
		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(layer, sel_resp, sel_size)) {
			wpck_size sz = ((wpck_size (*)(id, SEL))objc_msgSend)(
			    layer, sel_size);

			wpck_logf("MONDRIAN CK: %s drawableSize %.1f x %.1f\n",
			    what, sz.width, sz.height);
		}
	}
	reasons = wpck_ivobj(quad, "_disabledRenderingReasons");
	if (reasons != nil) {
		SEL sel_count = sel_registerName("count");

		if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(reasons,
		    sel_registerName("respondsToSelector:"), sel_count)) {
			unsigned long n = ((unsigned long (*)(id, SEL))objc_msgSend)(
			    reasons, sel_count);

			wpck_logf("MONDRIAN CK: %s disabledReasons count=%lu\n",
			    what, n);
		}
	}
}

static void
wpck_set_paused(id self, SEL _cmd, BOOL paused)
{
	unsigned call = ++wpck_calls[2];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: setPaused #%u %d\n", call, paused);
		wpck_state(self, "setPaused");
		if (paused && call <= 4) {
			wpck_bt("setPausedYES");
		}
	}
	if (paused && access("/private/var/vm/mondrian-wp-unpause", F_OK) == 0) {
		wpck_logf("MONDRIAN CK: setPaused #%u forcing NO (trigger)\n", call);
		((void (*)(id, SEL, BOOL))wpck_orig_set_paused)(self, _cmd, NO);
		return;
	}
	((void (*)(id, SEL, BOOL))wpck_orig_set_paused)(self, _cmd, paused);
}

static void
wpck_set_paused_reason(id self, SEL _cmd, BOOL paused, uintptr_t reason)
{
	unsigned call = ++wpck_calls[3];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: setPausedReason #%u %d arg=0x%lx\n", call,
		    paused, (unsigned long)reason);
		wpck_state(self, "setPausedReason");
	}
	((void (*)(id, SEL, BOOL, uintptr_t))wpck_orig_set_paused_reason)(
	    self, _cmd, paused, reason);
}

static BOOL
wpck_is_drawable(id self, SEL _cmd)
{
	BOOL result = ((BOOL (*)(id, SEL))wpck_orig_is_drawable)(self, _cmd);
	unsigned call = ++wpck_calls[4];
	if (call <= 16 || (call % 100) == 0) {
		wpck_logf("MONDRIAN CK: isDrawableAvailable #%u -> %d\n", call,
		    result);
		if (!result) {
			wpck_state(self, "isDrawableNO");
		}
	}
	return result;
}

static void
wpck_render_sync(id self, SEL _cmd, uintptr_t first, uintptr_t second)
{
	unsigned call = ++wpck_calls[5];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: renderSynchronously #%u a=0x%lx b=0x%lx\n",
		    call, (unsigned long)first, (unsigned long)second);
		wpck_state(self, "renderSynchronously");
	}
	((void (*)(id, SEL, uintptr_t, uintptr_t))wpck_orig_render_sync)(
	    self, _cmd, first, second);
}

static void
wpck_update_size(id self, SEL _cmd)
{
	unsigned call = ++wpck_calls[6];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: updateDrawableSize #%u\n", call);
		wpck_state(self, "updateDrawableSize");
	}
	((void (*)(id, SEL))wpck_orig_update_size)(self, _cmd);
}

static void
wpck_display_check(id self, SEL _cmd, uintptr_t first, uintptr_t second)
{
	unsigned call = ++wpck_calls[7];
	if (call <= 12) {
		wpck_logf("MONDRIAN CK: displayAndCheck #%u a=0x%lx b=0x%lx\n", call,
		    (unsigned long)first, (unsigned long)second);
	}
	((void (*)(id, SEL, uintptr_t, uintptr_t))wpck_orig_display_check)(
	    self, _cmd, first, second);
}

static BOOL
wpck_layer_is_drawable(id self, SEL _cmd)
{
	BOOL result = ((BOOL (*)(id, SEL))wpck_orig_layer_is_drawable)(self, _cmd);
	unsigned call = ++wpck_calls[8];
	if (call <= 16) {
		wpck_logf("MONDRIAN CK: CAMetalLayer isDrawableAvailable #%u -> %d\n",
		    call, result);
	}
	return result;
}

/* ---- NanoUniverse vista / quad and UIKit window hooks ---- */
static unsigned wpck_ncalls[12];
static IMP wpck_orig_v_start, wpck_orig_v_start2, wpck_orig_v_stop;
static IMP wpck_orig_v_quad_display, wpck_orig_v_layout, wpck_orig_v_render_sync;
static IMP wpck_orig_v_snapshot, wpck_orig_quad_prepare, wpck_orig_quad_render;
static IMP wpck_orig_quad_setup, wpck_orig_did_move, wpck_orig_set_hidden;
static IMP wpck_orig_render_link;

static void
wpck_v_start(id self, SEL _cmd)
{
	unsigned call = ++wpck_ncalls[0];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista startAnimation #%u self=%p\n", call, self);
	}
	((void (*)(id, SEL))wpck_orig_v_start)(self, _cmd);
}

static void
wpck_v_start2(id self, SEL _cmd)
{
	unsigned call = ++wpck_ncalls[0];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista _startAnimation #%u self=%p\n", call, self);
	}
	((void (*)(id, SEL))wpck_orig_v_start2)(self, _cmd);
}

static void
wpck_v_stop(id self, SEL _cmd)
{
	unsigned call = ++wpck_ncalls[1];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista stopAnimation #%u self=%p\n", call, self);
	}
	((void (*)(id, SEL))wpck_orig_v_stop)(self, _cmd);
}

static void
wpck_v_quad_display(id self, SEL _cmd, uintptr_t quad, double time)
{
	unsigned call = ++wpck_ncalls[2];

	if (call <= 12 || (call % 100) == 0) {
		wpck_logf("MONDRIAN CK: vista quadViewWillDisplay #%u self=%p quad=0x%lx\n",
		    call, self, (unsigned long)quad);
		wpck_quad_dump((id)(uintptr_t)quad, "willDisplay");
	}
	((void (*)(id, SEL, uintptr_t, double))wpck_orig_v_quad_display)(
	    self, _cmd, quad, time);
}

static void
wpck_v_layout(id self, SEL _cmd)
{
	unsigned call = ++wpck_ncalls[3];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista layoutSubviews #%u self=%p\n", call, self);
	}
	((void (*)(id, SEL))wpck_orig_v_layout)(self, _cmd);
}

static uintptr_t
wpck_v_render_sync(id self, SEL _cmd, uintptr_t first, uintptr_t second)
{
	unsigned call = ++wpck_ncalls[4];
	uintptr_t result;

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista renderSynchronously #%u self=%p a=0x%lx b=0x%lx\n",
		    call, self, (unsigned long)first, (unsigned long)second);
		wpck_state(self, "vista renderSync");
	}
	result = ((uintptr_t (*)(id, SEL, uintptr_t, uintptr_t))wpck_orig_v_render_sync)(
	    self, _cmd, first, second);
	return result;
}

static id
wpck_v_snapshot(id self, SEL _cmd)
{
	id result = ((id (*)(id, SEL))wpck_orig_v_snapshot)(self, _cmd);
	unsigned call = ++wpck_ncalls[5];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: vista snapshotImage #%u self=%p -> %p %s\n",
		    call, self, result,
		    result != nil ? class_getName(object_getClass(result)) : "nil");
	}
	return result;
}

static uintptr_t
wpck_quad_prepare(id self, SEL _cmd, double time)
{
	uintptr_t result = ((uintptr_t (*)(id, SEL, double))wpck_orig_quad_prepare)(
	    self, _cmd, time);
	unsigned call = ++wpck_ncalls[6];

	if (call <= 12 || (call % 100) == 0) {
		wpck_logf("MONDRIAN CK: NUNIQuad prepareForTime #%u self=%p -> 0x%lx\n",
		    call, self, (unsigned long)result);
	}
	return result;
}

static uintptr_t
wpck_quad_render(id self, SEL _cmd, uintptr_t buffer, uintptr_t descriptor)
{
	unsigned call = ++wpck_ncalls[7];
	uintptr_t result;

	if (call <= 12 || (call % 100) == 0) {
		wpck_logf("MONDRIAN CK: NUNIQuad render #%u self=%p cb=0x%lx pd=0x%lx\n",
		    call, self, (unsigned long)buffer, (unsigned long)descriptor);
		{
			id renderer = wpck_ivobj(self, "_renderer");
			id rdevice = renderer != nil ? wpck_ivobj(renderer, "_device") : nil;

			wpck_logf("MONDRIAN CK: quad render #%u renderer=%p rdevice=%p\n",
			    call, renderer, rdevice);
			wpck_obj_info(rdevice, "rendererDevice");
		}
	}
	result = ((uintptr_t (*)(id, SEL, uintptr_t, uintptr_t))wpck_orig_quad_render)(
	    self, _cmd, buffer, descriptor);
	return result;
}

static void
wpck_quad_setup(id self, SEL _cmd, uintptr_t quad)
{
	unsigned call = ++wpck_ncalls[8];

	if (call <= 12) {
		wpck_logf("MONDRIAN CK: NUNIQuad setupForQuadView #%u self=%p quad=0x%lx\n",
		    call, self, (unsigned long)quad);
	}
	((void (*)(id, SEL, uintptr_t))wpck_orig_quad_setup)(self, _cmd, quad);
}

static void
wpck_did_move(id self, SEL _cmd)
{
	((void (*)(id, SEL))wpck_orig_did_move)(self, _cmd);
	{
		Class quad = objc_getClass("CLKUIMetalQuadView");

		if (quad != Nil && object_getClass(self) == quad) {
			wpck_logf("MONDRIAN CK: didMoveToWindow self=%p\n", self);
			wpck_state(self, "didMoveToWindow");
		}
	}
}

static void
wpck_set_hidden(id self, SEL _cmd, BOOL hidden)
{
	((void (*)(id, SEL, BOOL))wpck_orig_set_hidden)(self, _cmd, hidden);
	{
		Class quad = objc_getClass("CLKUIMetalQuadView");

		if (quad != Nil && object_getClass(self) == quad) {
			wpck_logf("MONDRIAN CK: setHidden %d self=%p\n", hidden, self);
			wpck_state(self, "setHidden");
		}
	}
}

static void
wpck_render_link_fired(id self, SEL _cmd, uintptr_t arg)
{
	unsigned call = ++wpck_ncalls[9];

	if (call <= 12 || (call % 100) == 0) {
		wpck_logf("MONDRIAN CK: renderLinkFired #%u self=%p class=%s arg=0x%lx\n",
		    call, self, class_getName(object_getClass(self)),
		    (unsigned long)arg);
	}
	((void (*)(id, SEL, uintptr_t))wpck_orig_render_link)(self, _cmd, arg);
}


typedef struct {
	double x, y, width, height;
} wpck_rect;

static IMP wpck_orig_set_frame;

static void
wpck_set_frame(id self, SEL _cmd, wpck_rect frame)
{
	Class quad = objc_getClass("CLKUIMetalQuadView");

	if (quad != Nil && object_getClass(self) == quad) {
		wpck_logf("MONDRIAN CK: quad setFrame x=%.1f y=%.1f w=%.1f h=%.1f self=%p\n",
		    frame.x, frame.y, frame.width, frame.height, self);
	}
	((void (*)(id, SEL, wpck_rect))wpck_orig_set_frame)(self, _cmd, frame);
}

static void
wpck_arm(void)
{
	Class quad = objc_getClass("CLKUIMetalQuadView");

	if (quad == Nil) {
		quad = objc_getClass("CLKUIQuadView");
	}
	wpck_logf("MONDRIAN CK: arm metal=%p base=%p metalLayer=%p\n",
	    objc_getClass("CLKUIMetalQuadView"), objc_getClass("CLKUIQuadView"),
	    objc_getClass("CAMetalLayer"));
	wpck_hook("CLKUIMetalQuadView", "addDisabledRenderingReason:", (IMP)wpck_add_reason,
	    &wpck_orig_add_reason, 0);
	wpck_hook("CLKUIMetalQuadView", "removeDisabledRenderingReason:", (IMP)wpck_remove_reason,
	    &wpck_orig_remove_reason, 0);
	wpck_hook("CLKUIMetalQuadView", "setPaused:", (IMP)wpck_set_paused,
	    &wpck_orig_set_paused, 0);
	wpck_hook("CLKUIMetalQuadView", "setPaused:forReason:", (IMP)wpck_set_paused_reason,
	    &wpck_orig_set_paused_reason, 0);
	wpck_hook("CLKUIMetalQuadView", "isDrawableAvailable", (IMP)wpck_is_drawable,
	    &wpck_orig_is_drawable, 0);
	wpck_hook("CLKUIMetalQuadView", "renderSynchronouslyWithImageQueueDiscard:inGroup:",
	    (IMP)wpck_render_sync, &wpck_orig_render_sync, 0);
	wpck_hook("CLKUIMetalQuadView", "_updateDrawableSizeIfNecessary", (IMP)wpck_update_size,
	    &wpck_orig_update_size, 0);
	wpck_hook("CLKUIMetalQuadView", "_displayAndCheckForDrawable:withCompletion:",
	    (IMP)wpck_display_check, &wpck_orig_display_check, 0);
	wpck_hook("CAMetalLayer", "isDrawableAvailable", (IMP)wpck_layer_is_drawable,
	    &wpck_orig_layer_is_drawable, 1);
	wpck_hook("CLKUIMetalQuadView", "_renderLinkFired:", (IMP)wpck_render_link_fired,
	    &wpck_orig_render_link, 0);
	wpck_hook("CLKUIQuadView", "_renderLinkFired:", (IMP)wpck_render_link_fired,
	    &wpck_orig_render_link, 0);
	wpck_hook("CLKUIQuadViewRenderCoordinator", "_renderLinkFired:",
	    (IMP)wpck_render_link_fired, &wpck_orig_render_link, 0);
	wpck_hook_in("UIView", "didMoveToWindow", (IMP)wpck_did_move,
	    &wpck_orig_did_move, "UIKit");
	wpck_hook_in("UIView", "setFrame:", (IMP)wpck_set_frame,
	    &wpck_orig_set_frame, "UIKit");
	wpck_hook_in("UIView", "setHidden:", (IMP)wpck_set_hidden,
	    &wpck_orig_set_hidden, "UIKit");
	wpck_hook_in("NUNIAstronomyVistaView", "startAnimation", (IMP)wpck_v_start,
	    &wpck_orig_v_start, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "_startAnimation", (IMP)wpck_v_start2,
	    &wpck_orig_v_start2, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "stopAnimation", (IMP)wpck_v_stop,
	    &wpck_orig_v_stop, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "quadViewWillDisplay:forTime:",
	    (IMP)wpck_v_quad_display, &wpck_orig_v_quad_display, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "layoutSubviews", (IMP)wpck_v_layout,
	    &wpck_orig_v_layout, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "renderSynchronouslyWithImageQueueDiscard:inGroup:",
	    (IMP)wpck_v_render_sync, &wpck_orig_v_render_sync, "NanoUniverse");
	wpck_hook_in("NUNIAstronomyVistaView", "snapshotImage", (IMP)wpck_v_snapshot,
	    &wpck_orig_v_snapshot, "NanoUniverse");
	wpck_hook_in("NUNIQuad", "prepareForTime:", (IMP)wpck_quad_prepare,
	    &wpck_orig_quad_prepare, "NanoUniverse");
	wpck_hook_in("NUNIQuad", "renderWithCommandBuffer:passDescriptor:",
	    (IMP)wpck_quad_render, &wpck_orig_quad_render, "NanoUniverse");
	wpck_hook_in("NUNIQuad", "setupForQuadView:", (IMP)wpck_quad_setup,
	    &wpck_orig_quad_setup, "NanoUniverse");
	if (quad == Nil) {
		wpck_logf("MONDRIAN CK: no quad view class\n");
	}
}

static void
wpprobe_image_added(const struct mach_header *header, intptr_t slide)
{
	Class cls;
	Method *methods;
	unsigned int count = 0, i;

	(void)header;
	(void)slide;
	if (wpprobe_hooked) {
		return;
	}
	cls = objc_getClass("NUNIAstronomyVistaView");
	if (cls == Nil) {
		return;
	}
	methods = class_copyMethodList(cls, &count);
	for (i = 0; i < count; i++) {
		const char *name = sel_getName(method_getName(methods[i]));

		if (strcmp(name, "dealloc") == 0) {
			wpprobe_orig_dealloc = (void *)method_getImplementation(methods[i]);
			method_setImplementation(methods[i], (IMP)wpprobe_dealloc);
			wpprobe_hooked = 1;
			wpprobe_log("MONDRIAN WP: hooked dealloc\n");
			break;
		}
	}
	free(methods);
}

__attribute__((constructor)) static void
mondrian_inject(void)
{
	const char *name = getprogname();
	io_service_t gpu;
	void *library;

	console_fd = open("/dev/console", O_WRONLY | O_NOCTTY);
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
		/* NanoUniverse is already loaded here; do not register an
		 * add-image callback (that alone causes check-in timeouts). */
		wpprobe_image_added(NULL, 0);
		wpck_arm();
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
