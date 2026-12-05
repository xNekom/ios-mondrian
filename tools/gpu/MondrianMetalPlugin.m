/*
 * MondrianMetal: the Metal driver plugin CoreAnimation loads from
 * IOAcceleratorES.
 *
 * CoreAnimation does not call MTLCreateSystemDefaultDevice; it asks the
 * registry for IOAcceleratorES and, when that service carries MetalPluginName
 * and MetalPluginClassName, loads <name>.bundle from the driver directory and
 * instantiates the class with -initWithAcceleratorPort:. This port's kernel
 * publishes that service (`0114`) and this port interposes the factory only in
 * the processes it injects (`mondrian-metal-provider.m`), which is why the
 * poster extensions get Metal while the window server does not.
 *
 * The principal class answers with the same device the provider makes: it
 * opens libmondrianmetal.dylib and calls the bridge's factory directly, rather
 * than MTLCreateSystemDefaultDevice, so Metal asking for its driver cannot
 * recurse.
 *
 * Every call is logged to /dev/console: the process that loads this is
 * backboardd, whose stderr is not the ring, and which selector Metal uses to
 * make the device is the first thing to learn. Build and install with
 * tools/make-metal-plugin-bundle.sh.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef id (*MondrianOpen)(const char *, const char *, uint64_t,
    void (*)(const char *, const char *));

static void
mondrian_plugin_say(const char *format, ...)
{
	char line[512];
	va_list args;
	int fd;

	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);

	fd = open("/dev/console", O_WRONLY | O_APPEND);
	if (fd >= 0) {
		(void)write(fd, line, strlen(line));
		close(fd);
	}
}

static id
mondrian_plugin_device(void)
{
	static id device;
	void *library;
	MondrianOpen open_device;

	if (device != nil) {
		return device;
	}
	library = dlopen("/private/var/vm/libmondrianmetal.dylib", RTLD_NOW | RTLD_GLOBAL);
	if (library == NULL) {
		mondrian_plugin_say("mondrian-metal-plugin: no libmondrianmetal (%s)\n", dlerror());
		return nil;
	}
	open_device = (MondrianOpen)dlsym(library, "native_bridge_metal_open");
	if (open_device == NULL) {
		mondrian_plugin_say("mondrian-metal-plugin: no native_bridge_metal_open\n");
		return nil;
	}
	device = open_device("/private/var/vm/libvulkan_freedreno.dylib",
	    "/private/var/tmp/m2v", 0, NULL);
	if (device == nil) {
		mondrian_plugin_say("mondrian-metal-plugin: the bridge made no device\n");
	}
	return device;
}

@interface MondrianMetalDevice : NSObject
@end

@implementation MondrianMetalDevice

- (instancetype)init
{
	id device = mondrian_plugin_device();

	mondrian_plugin_say("mondrian-metal-plugin: init%s asked for a device -> %p\n",
	    device != nil ? " (made)" : "", device);
	[self release];
	return [device retain];
}

- (instancetype)initWithAcceleratorPort:(io_service_t)port
{
	id device;

	mondrian_plugin_say("mondrian-metal-plugin: initWithAcceleratorPort %#x\n", port);
	device = mondrian_plugin_device();
	[self release];
	return [device retain];
}

@end
