// AnathemaUSBConsole: no console, the adapter closed again, and the next adapter may have the log
#include "../test_nomem.h"
typedef int32_t SInt32; typedef uint8_t UInt8; typedef unsigned long vm_size_t;
static const int kIOReturnAborted = 99, kernel_task = 0;
#define kIODirectionOut 2
#define OSCompareAndSwap(a, b, p) (*(p) == (a) ? (*(p) = (b), true) : false)
#define OSSynchronizeIO()
#define OSSwapLittleToHostInt16(x) (x)
#define panic(...) abort()
#define PE_parse_boot_argn(name, p, n) (!strcmp(name, "anusbcon") && (*(uint32_t *)(p) = 1))
template <class T, class F> static T plain(F f) { T t; memcpy(&t, &f, sizeof(t)); return t; }
#define OSMemberFunctionCast(T, o, f) plain<T>(f)
namespace StandardUSB {
struct DeviceDescriptor { uint16_t bcdDevice, idVendor, idProduct; }; struct InterfaceDescriptor { uint8_t bInterfaceNumber; }; struct ConfigurationDescriptor {}; struct Descriptor {};
struct EndpointDescriptor { uint8_t bmAttributes, bEndpointAddress; }; struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
static const EndpointDescriptor out = {2, 2};
static const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *, const InterfaceDescriptor *, const Descriptor *d) { return d ? nullptr : &out; }
}
struct IOUSBHostCompletion { void *owner, *parameter; void (*action)(void *, void *, IOReturn, uint32_t); };
static int opened, requests; static std::string heard;
struct IOUSBHostPipe : OSObject { int io(IOMemoryDescriptor *m, uint32_t n, IOUSBHostCompletion *c, uint32_t) { if (!opened) abort(); if (refused()) return kIOReturnNoMemory; heard.append((char *)m->b.data(), n); c->action(c->owner, c->parameter, 0, n); return 0; } void clearStall(bool) {} };
struct IOUSBHostDevice : IOService { StandardUSB::DeviceDescriptor d = {0x100, 0x10c4, 0xea60}; const StandardUSB::DeviceDescriptor *getDeviceDescriptor() { return &d; } };
struct IOUSBHostInterface : IOService {
    IOUSBHostDevice *dev; StandardUSB::InterfaceDescriptor i; StandardUSB::ConfigurationDescriptor c;
    IOUSBHostDevice *getDevice() { return dev; } const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { return &i; } const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { return &c; }
    bool open(IOService *) { if (refused()) return false; opened++; return true; } void close(IOService *) { opened--; }
    int deviceRequest(StandardUSB::DeviceRequest &, void *, uint32_t &, int) { requests++; return refused() ? kIOReturnNoMemory : 0; }
    IOUSBHostPipe *copyPipe(uint8_t) { return refused() ? nullptr : new IOUSBHostPipe; }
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
        auto *dev = new IOUSBHostDevice; auto *in = new IOUSBHostInterface; in->dev = dev;
        auto *d = new AnathemaUSBConsole; opened = 0; heard.clear();
        asked = 0;
        const bool up = d->start(in);
        const bool all = !failAt || asked < failAt;
        CHECK(up || !all, "no start with memory");
        CHECK(opened == up, "started %d, the adapter opened %d times", up, opened);
        CHECK(up || (logLines && !strstr(lastLog, "8N1")), "it gives up without a word");
        if (up) { for (int i = 0; i < 200; i++) { clockNs += 100000000ull; d->tick(d->timer); } msgbufp->msg_bufx += 64; for (int i = 0; i < 600; i++) { clockNs += 100000000ull; d->tick(d->timer); }
            CHECK((failOn && failAt) || heard.size() > 900 || heard.find("bytes of the kernel log dropped") != heard.npos, "text is missing, and nothing says so: %zu bytes heard", heard.size()); d->stop(in); }
        CHECK(!opened, "the adapter stays open");
        d->release(); CHECK(!gActive, "no other adapter may have the log any more");
        CHECK(in->refs == 1, "%d holders of the interface", (int)in->refs);
        in->release(); dev->release();
    });
    return bad != 0;
}
