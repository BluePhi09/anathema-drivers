// SPDX-License-Identifier: MIT
// btfront: shows macOS the Bluetooth adapter of this PC once more, under a model number that macOS' own Bluetooth service takes.
// Lower side: the real adapter through IOUSBHost.framework. Upper side: a made-up USB controller with one device, IOUSBHostControllerInterface. Between them: front.c.
// Runs as root, started before login. Firmware: AnathemaBTFirmware's own C part. Never logs names, addresses or keys.
#import <Foundation/Foundation.h>
#import <IOUSBHost/IOUSBHost.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <mach/mach_time.h>
#include "btfw.h"
#include "front.h"
static uint64_t ms(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000; }
#define LOG(...) do { printf("%.3f ", ms() / 1e3); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static dispatch_queue_t q; static struct front F; static const char *fwdir = "/Library/Application Support/Anathema/btfirmware", *product;
static uint16_t showVendor = 0x0a12, showProduct = 0x0001;

// ---- the real adapter ----
@interface Real : NSObject { @public io_service_t service; uint64_t entry; IOUSBHostDevice *dev; IOUSBHostInterface *itf; IOUSBHostPipe *evt, *in, *out; bool dead, loading; int outs, errors; uint16_t vendor, product, release;
	NSMutableArray<NSData *> *fifo[2]; dispatch_semaphore_t sem[2]; int parked[2]; NSMutableArray<NSData *> *files; } @end
@implementation Real @end
static Real *real; static NSData *devDesc, *cfgDesc; static NSMutableArray<NSData *> *toHost[2]; static uint64_t retryAt, starts[8]; static int nstart;
static void pumpAll(void); static void showDevice(void); static void look(void);

static void gone(Real *r, const char *why) {            // on q
	if (r->dead) return; r->dead = true; LOG("adapter gone: %s", why);
	if (real == r) { real = nil; front_lost(&F, ms()); }
	dispatch_semaphore_signal(r->sem[0]); dispatch_semaphore_signal(r->sem[1]);
	dispatch_async(dispatch_get_global_queue(0, 0), ^{ [r->itf destroy]; [r->dev destroy]; IOObjectRelease(r->service); }); pumpAll();
}
static void again(Real *r, const char *why) {           // reset the port: macOS then finds the adapter anew
	if (r->dead) return; retryAt = ms() + 3000;
	LOG("starting the adapter anew: %s", why); dispatch_async(dispatch_get_global_queue(0, 0), ^{ NSError *e = nil; if (![r->dev resetWithError:&e]) LOG("reset: %#lx", (long)e.code);
		dispatch_async(q, ^{ gone(r, "reset by us"); retryAt = ms() + 1500; }); });
}
static void arm(Real *r, int k) {                       // on q. k: 0 events, 1 data
	if (r->dead) return; IOUSBHostPipe *p = k ? r->in : r->evt; NSError *e = nil; NSMutableData *d = [NSMutableData dataWithLength:p.descriptors->descriptor.wMaxPacketSize & 0x7ff];
	if (![p enqueueIORequestWithData:d completionTimeout:0 error:&e completionHandler:^(IOReturn st, NSUInteger n) { dispatch_async(q, ^{
		if (r->dead || st == kIOReturnAborted) return;
		if (st == kIOReturnNoDevice || st == kIOReturnNotResponding || st == kIOReturnNotAttached) { gone(r, "no answer from the port"); return; }
		if (st) { if (++r->errors > 20) { again(r, "too many failed transfers"); return; } [p clearStallWithError:nil]; dispatch_after(dispatch_time(0, 50 * NSEC_PER_MSEC), q, ^{ arm(r, k); }); return; }
		r->errors = 0;
		if (n) { if (r->loading) { @synchronized(r) { [r->fifo[k] addObject:[d subdataWithRange:NSMakeRange(0, n)]]; } dispatch_semaphore_signal(r->sem[k]); } else if (k) front_acl(&F, d.bytes, n, ms()); else front_event(&F, d.bytes, n, ms()); }
		if (toHost[k].count > 256) r->parked[k]++; else arm(r, k); }); }]) { if (e.code == kIOReturnNoDevice) gone(r, "pipe closed"); else LOG("read refused: %#lx", (long)e.code); }
}
static void toChip(void *x, const uint8_t *c, size_t l) {
	Real *r = real; if (!r) return; NSError *e = nil; IOUSBDeviceRequest q0 = { 0x20, 0, 0, 0, (uint16_t)l };
	if (![r->dev enqueueDeviceRequest:q0 data:[NSMutableData dataWithBytes:c length:l] completionTimeout:4 error:&e completionHandler:^(IOReturn st, NSUInteger n) { if (st) dispatch_async(q, ^{ if (!r->dead) { LOG("command not taken: %#x", st); if (st != kUSBHostReturnPipeStalled) again(r, "command not taken"); } }); }]) LOG("command refused: %#lx", (long)e.code);
}
static void toMac(void *x, bool acl, const uint8_t *p, size_t l) { [toHost[acl] addObject:[NSData dataWithBytes:p length:l]]; dispatch_async(q, ^{ pumpAll(); }); }

// firmware: btfw's view of the adapter, on a thread of its own
#define R ((__bridge Real *)x)
static int o_setup(void *x, uint8_t t, uint8_t rq, uint16_t v, uint16_t i, uint8_t *b, uint32_t l, uint32_t to) { if (R->dead) return -1; IOUSBDeviceRequest q0 = { t, rq, v, i, (uint16_t)l }; NSUInteger n = 0; NSError *e = nil;
	NSMutableData *d = l ? [NSMutableData dataWithBytes:b length:l] : nil; if (![R->dev sendDeviceRequest:q0 data:d bytesTransferred:&n completionTimeout:to / 1e3 error:&e]) return e.code == kIOReturnTimeout ? BTFW_TIMEOUT : -1; if (t & 0x80 && l) memcpy(b, d.bytes, MIN(n, l)); return (int)n; }
static int o_control(void *x, const uint8_t *c, uint32_t l, uint32_t to) { return o_setup(x, 0x20, 0, 0, 0, (uint8_t *)c, l, to); }
static int take(Real *r, int k, uint8_t *b, uint32_t s, uint32_t to) { if (dispatch_semaphore_wait(r->sem[k], dispatch_time(0, to * NSEC_PER_MSEC))) return BTFW_TIMEOUT; @synchronized(r) { NSData *d = r->fifo[k].firstObject; if (!d) return -1; [r->fifo[k] removeObjectAtIndex:0]; uint32_t n = MIN(s, (uint32_t)d.length); memcpy(b, d.bytes, n); return (int)n; } }
static int o_event(void *x, uint8_t *b, uint32_t s, uint32_t to) { return take(R, 0, b, s, to); }
static int o_in(void *x, uint8_t *b, uint32_t s, uint32_t to) { return take(R, 1, b, s, to); }
static int o_out(void *x, const uint8_t *b, uint32_t l, uint32_t to) { NSUInteger n = 0; NSError *e = nil; return [R->out sendIORequestWithData:[NSMutableData dataWithBytes:b length:l] bytesTransferred:&n completionTimeout:to / 1e3 error:&e] ? (int)n : e.code == kIOReturnTimeout ? BTFW_TIMEOUT : -1; }
static uint64_t o_now(void *x) { return ms(); } static void o_sleep(void *x, uint32_t t) { usleep(t * 1000); }
static NSString *path(const char *f) { return strchr(f, '/') && strstr(f, "..") ? nil : [NSString stringWithFormat:@"%s/%s", fwdir, f]; }
static bool o_known(void *x, const char *f) { NSString *p = path(f); return p && access(p.fileSystemRepresentation, R_OK) == 0; }
static bool o_file(void *x, const char *f, const uint8_t **b, size_t *l) { NSString *p = path(f); NSData *d = p ? [NSData dataWithContentsOfFile:p] : nil; if (!d) return false; [R->files addObject:d]; *b = d.bytes; *l = d.length; return true; }
static void *o_alloc(size_t l) { return malloc(l); } static void o_free(void *p, size_t l) { free(p); } static void o_say(void *x, const char *t) { LOG("firmware: %s", t); }
static const struct btfw_ops ops = { o_control, o_event, o_out, o_in, o_setup, o_now, o_sleep, o_known, o_file, o_alloc, o_free, o_say };
static int maker(uint16_t v) { return v == 0x8087 ? BTFW_INTEL : v == 0x0e8d ? BTFW_MEDIATEK : v == 0x0cf3 ? BTFW_QUALCOMM : v == 0x0bda || v == 0x2357 ? BTFW_REALTEK : -1; }

static void ready(Real *r) { real = r; r->loading = false; [r->fifo[0] removeAllObjects]; [r->fifo[1] removeAllObjects]; LOG("adapter ready"); front_back(&F, ms()); showDevice(); }
static void begin(io_service_t s, uint64_t id) {         // on a thread of its own; owns s
	Real *r = [Real new]; NSError *e = nil; r->service = s; r->entry = id; r->files = [NSMutableArray new]; for (int k = 0; k < 2; k++) { r->fifo[k] = [NSMutableArray new]; r->sem[k] = dispatch_semaphore_create(0); } r->loading = true;
	#define FAIL(w) do { LOG("adapter not taken: %s (%#lx)", w, (long)e.code); [r->itf destroy]; [r->dev destroy]; IOObjectRelease(s); dispatch_async(q, ^{ real = nil; retryAt = ms() + 5000; }); return; } while (0)
	r->dev = [[IOUSBHostDevice alloc] initWithIOService:s options:IOUSBHostObjectInitOptionsNone queue:nil error:&e interestHandler:^(IOUSBHostObject *o, uint32_t t, void *a) { if (t == kIOMessageServiceIsTerminated) dispatch_async(q, ^{ gone(r, "unplugged"); }); }];
	if (!r->dev) FAIL("open"); if (![r->dev configureWithValue:1 matchInterfaces:YES error:&e]) FAIL("configuration");
	io_service_t i0 = 0; for (int t = 0; t < 40 && !i0; t++) { io_iterator_t it = 0; io_service_t c; IORegistryEntryGetChildIterator(s, kIOServicePlane, &it); while ((c = IOIteratorNext(it))) { NSNumber *n = CFBridgingRelease(IORegistryEntryCreateCFProperty(c, CFSTR("bInterfaceNumber"), 0, 0)); if (!i0 && n && !n.intValue) i0 = c; else IOObjectRelease(c); } IOObjectRelease(it); if (!i0) usleep(50000); }
	if (!i0) FAIL("no interface 0"); r->itf = [[IOUSBHostInterface alloc] initWithIOService:i0 options:IOUSBHostObjectInitOptionsNone queue:nil error:&e interestHandler:nil]; IOObjectRelease(i0); if (!r->itf) FAIL("interface");
	r->evt = [r->itf copyPipeWithAddress:0x81 error:&e]; r->in = [r->itf copyPipeWithAddress:0x82 error:&e]; r->out = [r->itf copyPipeWithAddress:0x02 error:&e]; if (!r->evt || !r->in || !r->out) FAIL("pipes");
	uint8_t d[18], c[1024]; void *x = (__bridge void *)r; if (o_setup(x, 0x80, 6, 0x100, 0, d, 18, 2000) != 18) FAIL("device descriptor"); int n = o_setup(x, 0x80, 6, 0x200, 0, c, sizeof c, 2000); if (n < 9) FAIL("configuration descriptor");
	r->vendor = btfw_le16(d + 8); r->product = btfw_le16(d + 10); r->release = btfw_le16(d + 12); NSData *dd = [NSData dataWithBytes:d length:18], *cc = [NSData dataWithBytes:c length:n];
	dispatch_sync(q, ^{ if (!devDesc) { devDesc = dd; cfgDesc = cc; } for (int k = 0; k < 8; k++) arm(r, 0); for (int k = 0; k < 16; k++) arm(r, 1); });
	int m = maker(r->vendor); enum btfw_state st = BTFW_RUNNING; struct btfw b;
	if (m >= 0) { btfw_init(&b, &ops, x, m, r->product); b.release = r->release; st = btfw_identify(&b); LOG("firmware: state %d", st);
		if (st == BTFW_NEEDS) { int l = btfw_load(&b); LOG("firmware: load says %d", l); if (!l && m == BTFW_MEDIATEK) st = BTFW_RUNNING; else if (l == BTFW_NOT_NEEDED) st = BTFW_RUNNING; else { dispatch_async(q, ^{ if (!l) again(r, "firmware is in"); else { gone(r, "firmware not loaded"); retryAt = ms() + 20000; } }); return; } } }
	dispatch_async(q, ^{ if (r->dead) return; if (st != BTFW_RUNNING) { gone(r, "it does not answer"); retryAt = ms() + 20000; return; } ready(r); });
}
static bool busy;
static void look(void) {                                 // on q: is there an adapter that macOS' service would not take?
	if (real || busy || ms() < retryAt) return; int n = 0; for (int i = 0; i < 8; i++) n += starts[i] && ms() - starts[i] < 60000; if (n >= 8) return;      // 8 starts in a minute: wait
	io_iterator_t it = 0; IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOUSBHostDevice"), &it); io_service_t s, f = 0;
	while ((s = IOIteratorNext(it))) { int (^g)(CFStringRef) = ^int(CFStringRef k) { NSNumber *v = CFBridgingRelease(IORegistryEntryCreateCFProperty(s, k, 0, 0)); return [v isKindOfClass:NSNumber.class] ? v.intValue : -1; };
		bool bt = g(CFSTR("bDeviceClass")) == 0xe0 && g(CFSTR("bDeviceSubClass")) == 1 && g(CFSTR("bDeviceProtocol")) == 1, listed = g(CFSTR("idVendor")) == 0x0a12 && g(CFSTR("idProduct")) == 1;
		if (bt && !listed && !f) f = s; else IOObjectRelease(s); }
	IOObjectRelease(it); if (!f) return; starts[nstart++ % 8] = ms(); busy = true; uint64_t id = 0; IORegistryEntryGetRegistryEntryID(f, &id); LOG("adapter found");
	// `real` is set first: the firmware part talks to it, front.c does not yet
	dispatch_async(dispatch_get_global_queue(0, 0), ^{ begin(f, id); dispatch_async(q, ^{ busy = false; }); });
}
#include "upper.m"
