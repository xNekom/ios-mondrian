/*
 * Minimal WebContent probe, installed at the path patch 0513 already uses
 * (/private/var/vm/mondrian-webkit-color.dylib). The old MobileGestalt
 * interposer at that path made WebContent abort at startup (measured
 * 2026-11-29), so this one only logs layer contents. CoreFoundation and
 * libobjc only: no Foundation call and no C-function interposing.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>

/* WebContent's syslog does not reach the console ring; fd 2 does. */
#define WKPROBE_LOG "/private/var/tmp/wkprobe.log"

static void
wkprobe_line(const char *text)
{
	unsigned n = 0;
	FILE *f;

	while (text[n] != 0) {
		n++;
	}
	(void)write(STDERR_FILENO, text, n);
	f = fopen(WKPROBE_LOG, "a");
	if (f != NULL) {
		(void)fwrite(text, 1, n, f);
		(void)fclose(f);
	}
}


#import <objc/objc.h>
#import <objc/runtime.h>

static void (*wkprobe_setContents_orig)(id, SEL, id);

static void
wkprobe_setContents(id self, SEL cmd, id contents)
{
	const char *name = contents != nil ? object_getClassName(contents) : "nil";
	char line[160];

	snprintf(line, sizeof(line), "MONDRIAN WKPROBE: setContents %s\n",
	    name != NULL ? name : "?");
	wkprobe_line(line);
	if (wkprobe_setContents_orig != NULL) {
		wkprobe_setContents_orig(self, cmd, contents);
	}
}

__attribute__((constructor))
static void
wkprobe_init(void)
{
	Class layer = objc_getClass("CALayer");
	Method method = layer != Nil ? class_getInstanceMethod(layer,
	    sel_registerName("setContents:")) : NULL;

	if (method != NULL) {
		wkprobe_setContents_orig = (void (*)(id, SEL, id))
		    method_setImplementation(method, (IMP)wkprobe_setContents);
	}
	char line[160];

	snprintf(line, sizeof(line), "MONDRIAN WKPROBE: loaded layer=%d method=%d\n",
	    layer != Nil, method != NULL);
	wkprobe_line(line);
}
