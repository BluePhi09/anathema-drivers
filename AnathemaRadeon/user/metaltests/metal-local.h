#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#include <dlfcn.h>

@protocol ZenLocalDevice
+ (BOOL)instancesRespondToSelector:(SEL)selector;
+ (instancetype)alloc;
- (instancetype)initWithAcceleratorPort:(io_connect_t)port;
@end

static bool matchID(io_service_t service, CFStringRef key, unsigned expected) {
    CFTypeRef v=IORegistryEntryCreateCFProperty(service,key,NULL,0);
    if (!v) return false;
    unsigned value=0;
    if (CFGetTypeID(v)==CFDataGetTypeID() && CFDataGetLength(v)==4)
        memcpy(&value,CFDataGetBytePtr(v),4);
    CFRelease(v);
    return value==expected;
}

static id<MTLDevice> zenDevice(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    io_iterator_t it=0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault,IOServiceMatching("IOPCIDevice"),&it)) return nil;
    io_service_t gpu=0, entry;
    while ((entry=IOIteratorNext(it))) {
        if (matchID(entry,CFSTR("vendor-id"),0x1002) && matchID(entry,CFSTR("device-id"),0x150e)) {
            if (gpu) { IOObjectRelease(gpu); IOObjectRelease(entry); gpu=0; break; }
            gpu=entry;
        } else IOObjectRelease(entry);
    }
    IOObjectRelease(it);
    if (!gpu) { puts("No unique 1002:150e PCI device"); return nil; }
    // Process-local only. The project initializer uses the registry port for identity.
    setenv("ANATHEMA_METAL_VK","RADV STRIX1",1);
    setenv("VK_DRIVER_FILES","/Library/Anathema/Compare13/radv.json",1);
    if (!dlopen("/Library/Anathema/Compare13/libanametal.dylib",RTLD_NOW|RTLD_LOCAL)) {
        fprintf(stderr,"runtime: %s\n",dlerror()); IOObjectRelease(gpu); return nil;
    }
    Class<ZenLocalDevice> cls=(Class<ZenLocalDevice>)NSClassFromString(@"AnaDevice");
    if (![cls instancesRespondToSelector:@selector(initWithAcceleratorPort:)]) {
        IOObjectRelease(gpu); return nil;
    }
    id<MTLDevice> device=(id<MTLDevice>)[[cls alloc] initWithAcceleratorPort:gpu];
    printf("local runtime: %s\n",device.name.UTF8String ?: "unavailable");
    if (!device || ![device.name.lowercaseString containsString:@"radv"]) return nil;
    if (!dlopen("/Library/Anathema/Compare13/libvulkan_radeon.dylib",RTLD_NOLOAD | RTLD_NOW)) {
        puts("FAIL private RADV is not loaded");
        return nil;
    }
    puts("private RADV loaded");
    return device;
}
