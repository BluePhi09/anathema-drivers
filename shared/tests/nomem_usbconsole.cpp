// AnathemaUSBConsole: no console, the adapter closed again, and the next adapter may have the log
#include "../test_nomem.h"
typedef int32_t SInt32; typedef uint8_t UInt8; typedef unsigned long vm_size_t;
static const int kIOReturnAborted = 99, kIOReturnNoResources = 98, kernel_task = 0, gIOServicePlane = 0;
#define kIODirectionOut 2
#define OSCompareAndSwap(a, b, p) (*(p) == (a) ? (*(p) = (b), true) : false)
#define OSSynchronizeIO()
#define OSSwapLittleToHostInt16(x) (x)
#define panic(...) abort()
#define PE_parse_boot_argn(name, p, n) (!strcmp(name, "anusbcon") && (*(uint32_t *)(p) = 1))
template <class T, class F> static T plain(F f) { T t; memcpy(&t, &f, sizeof(t)); return t; }
#define OSMemberFunctionCast(T, o, f) plain<T>(f)
namespace StandardUSB {
struct DeviceDescriptor { uint16_t bcdDevice, idVendor, idProduct; }; struct InterfaceDescriptor { uint8_t bInterfaceNumber; }; struct ConfigurationDescriptor { uint8_t bConfigurationValue = 1; }; struct Descriptor {};
struct EndpointDescriptor { uint8_t bmAttributes, bEndpointAddress; }; struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
static const EndpointDescriptor out = {2, 2};
static const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *, const InterfaceDescriptor *, const Descriptor *d) { return d ? nullptr : &out; }
}
struct IOUSBHostCompletion { void *owner, *parameter; void (*action)(void *, void *, IOReturn, uint32_t); };
static int opened, requests; static std::string heard;
struct IOUSBHostPipe : OSObject { int io(IOMemoryDescriptor *m, uint32_t n, IOUSBHostCompletion *c, uint32_t) { if (!opened) abort(); if (refused()) return kIOReturnNoMemory; if (held) abort();    /* two transfers at a time */
        if (mode == 1) { c->action(c->owner, c->parameter, kIOReturnNotResponding, 0); return 0; }      /* silent: its time ran out */
        if (mode == 2) { held = c; return 0; }                                                          /* no end at all */
        heard.append((char *)m->b.data(), n);
        if (mode == 3) { c->action(c->owner, c->parameter, 0, odd); return 0; }                         /* an odd count */
        c->action(c->owner, c->parameter, 0, n); if (mode == 4) c->action(c->owner, c->parameter, 0, n);        /* its end twice */
        return 0; } void clearStall(bool) { stalls++; }
    static inline IOUSBHostCompletion *held; static inline int mode, stalls; static inline uint32_t odd;
    static void aborted() { if (auto *c = held) { held = nullptr; c->action(c->owner, c->parameter, kIOReturnAborted, 0); } } };
struct IOUSBHostDevice; static int offered;
struct IOUSBHostInterface : IOService {
    StandardUSB::InterfaceDescriptor i{}; StandardUSB::ConfigurationDescriptor c;
    const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { return &i; } const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { return &c; }
    bool open(IOService *) { if (refused()) return false; opened++; return true; } void close(IOService *) { IOUSBHostPipe::aborted(); opened--; }
    int deviceRequest(StandardUSB::DeviceRequest &, void *, uint32_t &, int) { requests++; return refused() ? kIOReturnNoMemory : 0; }
    IOUSBHostPipe *copyPipe(uint8_t) { return refused() ? nullptr : new IOUSBHostPipe; }
};
struct IOUSBHostDevice : IOService {
    StandardUSB::DeviceDescriptor d = {0x100, 0x10c4, 0xea60}; StandardUSB::ConfigurationDescriptor c; IOUSBHostInterface *in; int devOpened = 0, configured = 0;
    const StandardUSB::DeviceDescriptor *getDeviceDescriptor() { return &d; }
    const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor(int) { return refused() ? nullptr : &c; }
    bool open(IOService *) { if (refused()) return false; devOpened++; return true; }
    void close(IOService *) { if (opened) abort(); devOpened--; }
    int setConfiguration(uint8_t n, bool match) { if (!devOpened || opened) abort(); offered += match; if (n && refused()) return kIOReturnNoMemory; configured = n; return 0; }
    OSIterator *getChildIterator(int) { if (refused()) return nullptr; auto *i = new OSIterator; if (configured) i->a.push_back(in); return i; }
};
struct Buffer : IOBufferMemoryDescriptor { static Buffer *inTaskWithOptions(int, int, size_t n, int) { return (Buffer *)IOBufferMemoryDescriptor::withCapacity(n, 0); } };
#define IOBufferMemoryDescriptor Buffer
#define private public
#include "driver.inc"
#undef private
#undef IOBufferMemoryDescriptor
XnuMsgBuf *msgbufp;
int main() {
    static char text[4096]; static XnuMsgBuf log;
    for (unsigned i = 0; i < sizeof(text); i++) text[i] = i % 64 == 63 ? '\n' : 'a' + i % 26;
    log.msg_magic = XNU_MSG_MAGIC; log.msg_size = sizeof(text); log.msg_bufx = 1000; log.msg_bufc = text; msgbufp = &log;
    everyPlace("usbconsole", [](bool) {
        auto *dev = new IOUSBHostDevice; auto *in = new IOUSBHostInterface; dev->in = in;
        auto *d = new AnathemaUSBConsole; opened = 0; heard.clear();
        asked = 0;
        const bool up = d->start(dev);
        const bool all = !failAt || asked < failAt;
        CHECK(up || !all, "no start with memory");
        CHECK(opened == up, "started %d, the adapter opened %d times", up, opened);
        CHECK(up || (logLines && !strstr(lastLog, "8N1")), "it gives up without a word");
        if (up) { for (int i = 0; i < 200; i++) { clockNs += 100000000ull; d->tick(d->timer); } msgbufp->msg_bufx += 64; for (int i = 0; i < 600; i++) { clockNs += 100000000ull; d->tick(d->timer); }
            CHECK((failOn && failAt) || heard.size() > 900 || heard.find("bytes of the kernel log dropped") != heard.npos, "text is missing, and nothing says so: %zu bytes heard", heard.size()); d->stop(dev); }
        CHECK(!opened && !dev->devOpened && !dev->configured && !offered, "the adapter does not come back as it was: open %d %d, configuration %d, offered %d", opened, dev->devOpened, dev->configured, offered);
        CHECK(!gActive, "the log is not free for the next adapter while somebody still holds this driver");
        d->release(); CHECK(!gActive, "no other adapter may have the log any more");
        CHECK(in->refs == 1 && dev->refs == 1, "%d holders of the interface, %d of the adapter", (int)in->refs, (int)dev->refs);
        in->release(); dev->release();
    });
    /* 4, 5, 6, 7: the adapter goes silent, answers oddly, ends a transfer twice or never; then it is well again, or pulled */
    failAt = 0; typedef IOUSBHostPipe P;
    for (int mode = 1; mode <= 4; mode++) for (uint32_t odd : {0u, 1u, 100000u, ~0u}) for (int pull = 0; pull < 2; pull++) {
        auto *dev = new IOUSBHostDevice; auto *in = new IOUSBHostInterface; dev->in = in; auto *d = new AnathemaUSBConsole; opened = 0; heard.clear(); P::mode = P::stalls = 0; P::odd = odd;
        auto ticks = [&](int n) { while (n--) { clockNs += 100000000ull; msgbufp->msg_bufx = (msgbufp->msg_bufx + 7) % msgbufp->msg_size; d->tick(d->timer); } };
        CHECK(d->start(dev), "no start"); ticks(50); P::mode = mode; const int lines = logLines; ticks(6000);        /* ten minutes */
        CHECK(logLines - lines < 40, "mode %d: %d lines in ten minutes", mode, (int)(logLines - lines));
        if (mode == 1) CHECK(P::stalls > 5 && P::stalls < 1500, "asked %d times in ten minutes", P::stalls);
        if (pull) { d->willTerminate(dev, 0); CHECK(!opened && !dev->devOpened, "pulled: still open"); d->tick(d->timer); }
        else { P::mode = 0; P::aborted(); heard.clear(); ticks(1200); CHECK(heard.size() > 1000, "mode %d: well again, %zu bytes", mode, heard.size()); }
        d->stop(dev); CHECK(!opened && !dev->devOpened && !gActive, "mode %d: something stays open", mode);
        d->release(); CHECK(in->refs == 1 && dev->refs == 1, "mode %d: holders left", mode); in->release(); dev->release();
    }
    return bad != 0;
}
