/*
 * Ask iOS 16 for a haptic the way an app does, with no touch at all: read
 * UIDevice's feedback support level and drive UIImpactFeedbackGenerator,
 * UISelectionFeedbackGenerator and UINotificationFeedbackGenerator through
 * the Objective-C runtime.
 *
 * The level is the gate the port's documentation records (ButtonResolver
 * decides in userland; the UI bridge answers 2): if it reads 0 here, the
 * generators return without asking anything, and a ring with no
 * "MONDRIAN HAPTIC: actuator node opened" after this process is that gate and
 * not a broken generator path.
 *
 * Installed as /private/var/vm/mondrian-haptic-feedback and run through the UI
 * hook's /private/var/vm/mondrian-run.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

typedef void *id;
typedef void *Class;
typedef void *SEL;

typedef id (*send0_fn)(id, SEL);
typedef id (*send_long_fn)(id, SEL, long);

static send0_fn send0;
static send_long_fn send_long;
static Class (*get_class)(const char *);
static SEL (*sel_of)(const char *);

static id
send_named(id obj, const char *name)
{
	return send0(obj, sel_of(name));
}

static id
new_with(id cls_obj, const char *init, long arg)
{
	id obj = send0(cls_obj, sel_of("alloc"));

	if (init != NULL) {
		return send_long(obj, sel_of(init), arg);
	}
	return send0(obj, sel_of("init"));
}

int
main(void)
{
	void *objc, *uikit;
	Class dev_cls, imp_cls, sel_cls, notif_cls;
	id dev, gen;
	long level;

	objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
	if (objc == NULL) {
		printf("feedback: no libobjc: %s\n", dlerror());
		return 1;
	}
	send0 = (send0_fn)dlsym(objc, "objc_msgSend");
	get_class = (Class (*)(const char *))dlsym(objc, "objc_getClass");
	sel_of = (SEL (*)(const char *))dlsym(objc, "sel_registerName");
	if (send0 == NULL || get_class == NULL || sel_of == NULL) {
		printf("feedback: no objc runtime symbols\n");
		return 1;
	}
	send_long = (send_long_fn)send0;

	uikit = dlopen("/System/Library/Frameworks/UIKit.framework/UIKit", RTLD_LAZY);
	if (uikit == NULL) {
		printf("feedback: no UIKit: %s\n", dlerror());
		return 1;
	}

	dev_cls = get_class("UIDevice");
	if (dev_cls == NULL) {
		printf("feedback: no UIDevice\n");
		return 1;
	}
	dev = send_named((id)dev_cls, "currentDevice");
	level = (long)send0(dev, sel_of("_feedbackSupportLevel"));
	printf("feedback: support level %ld\n", level);
	fflush(stdout);

	imp_cls = get_class("UIImpactFeedbackGenerator");
	sel_cls = get_class("UISelectionFeedbackGenerator");
	notif_cls = get_class("UINotificationFeedbackGenerator");
	printf("feedback: classes impact %p selection %p notification %p\n",
	    (void *)imp_cls, (void *)sel_cls, (void *)notif_cls);
	fflush(stdout);

	if (imp_cls != NULL) {
		gen = new_with((id)imp_cls, "initWithStyle:", 1);
		send_named(gen, "prepare");
		send_named(gen, "impactOccurred");
		printf("feedback: impact sent\n");
		fflush(stdout);
		sleep(1);
	}
	if (sel_cls != NULL) {
		gen = new_with((id)sel_cls, NULL, 0);
		send_named(gen, "prepare");
		send_named(gen, "selectionChanged");
		printf("feedback: selection sent\n");
		fflush(stdout);
		sleep(1);
	}
	if (notif_cls != NULL) {
		gen = new_with((id)notif_cls, NULL, 0);
		send_named(gen, "prepare");
		send_long(gen, sel_of("notificationOccurred:"), 0);
		printf("feedback: notification sent\n");
		fflush(stdout);
		sleep(1);
	}
	printf("feedback: done\n");
	fflush(stdout);
	return 0;
}
