#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

/* The Metal device this macOS gives every program. The name says who draws ("RADV ..." or "llvmpipe"): NEED_DEVICE=RADV
 * in the environment makes a test fail when it isn't the wanted one. */
static id<MTLDevice> testDevice(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
	const char *need = getenv("NEED_DEVICE");
	printf("device: %s\n", dev.name.UTF8String ?: "none");
	if (dev && need && !strstr(dev.name.UTF8String, need)) {
		printf("FAIL the device isn't %s\n", need);
		return nil;
	}
	return dev;
}
