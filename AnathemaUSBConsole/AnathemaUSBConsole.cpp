/* AnathemaUSBConsole: the kernel log on a USB serial adapter (FTDI or Silicon Labs CP210x), for PCs without a COM
 * port. Off unless the boot-arg anusbcon=1 is set (docs/usb-console.md).
 *
 * Once IOUSBHost has enumerated the adapter, this driver configures it (8N1, no flow control, anusbcon_baud= or
 * 115200), sends the kernel's message buffer from the start of the boot, then follows it: a timer on our own work
 * loop copies what the kernel wrote since the last tick (logtail.h) into a ring of our own, and one asynchronous
 * bulk-out transfer at a time drains that ring at the adapter's speed. The kernel never waits for the adapter: when
 * the adapter is slower than the log, or stalls, or is pulled out, text is dropped and counted (a marker line says
 * how much), and a failing adapter is retried with growing pauses.
 *
 * - Matching (Info.plist): the whole adapter by vendor and product; take() says why not its interface. It has all
 *   its ports then, also those which are not used. probe() declines unless anusbcon=1, so with the boot-arg unset
 *   the adapter is left alone.
 * - Control requests (usbser_proto.h) are synchronous, issued once from start().
 * - The message buffer is xnu's `msgbufp` (bsd/sys/msgbuf.h, bsd/kern/subr_log.c). It is not in a KPI symbol set,
 *   but the kernel's symbol table has it and anathema-kc resolves kext imports against that table. It is checked
 *   (kernel address, MSG_MAGIC, sane size) before it is read, and it is only ever read.
 * - Only the first adapter found mirrors the log; a second one is left alone.
 *
 * Panics: there is no way to get the panic text out through IOUSBHost. On a PC without a coprocessor xnu calls the
 * IOPlatformPanicAction callouts only right before it restarts (kPEPanicRestartCPU), with interrupts off and the
 * other CPUs stopped; USB transfers complete through the xHCI driver's interrupt and work loop, which no longer run,
 * and the panic text goes to the paniclog buffer and the console, not to the message buffer. What is sent is
 * everything the kernel logged up to the panic. The boot report (docs/boot-report.md, \anathema\xreport) recovers
 * the panic text after a warm restart.
 *
 * Test only: anusbcon_testpanic=N panics N seconds after the replay has gone out, once the ring is empty, so the
 * lines up to the panic can be checked on the other side. */

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
/* RootDomain.h (pulled in by IOUSBHostDevice.h) uses these without declaring them in this SDK; as in AnathemaAXEN */
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <libkern/OSByteOrder.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include "usbser_proto.h"
#include "logtail.h"

#define LOG(fmt, ...) IOLog("AnathemaUSBConsole: " fmt "\n", ##__VA_ARGS__)

extern "C" XnuMsgBuf *msgbufp;      /* bsd/kern/subr_log.c */

enum {
    kTxMax = 4096,          /* bytes per bulk-out transfer */
    kTickBusyMs = 20,       /* while there is text to send */
    kTickIdleMs = 100,      /* while the log is quiet */
    kCtrlTimeoutMs = 1000,
    kRingMin = 256 * 1024,
    kRingMax = 4 * 1024 * 1024,
    kMaxBackoffMs = 30000,
};

static volatile SInt32 gActive;     /* one adapter mirrors the log */

class AnathemaUSBConsole : public IOService {
    OSDeclareDefaultStructors(AnathemaUSBConsole)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;

private:
    IOUSBHostDevice *dev;
    IOUSBHostInterface *intf;
    IOUSBHostPipe *pipeOut;
    bool devOpen, intfOpen, active;
    IOWorkLoop *workLoop;
    IOTimerEventSource *timer;
    IOBufferMemoryDescriptor *txMd;
    char *txVa;
    IOUSBHostCompletion txDone;
    volatile UInt32 inflight;       /* a bulk-out transfer is outstanding; cleared by its completion */
    volatile IOReturn txStatus;
    volatile UInt32 txBytes;
    uint32_t txLen;                 /* what the outstanding transfer was to send */
    volatile bool running;
    bool pending;                   /* a submitted transfer's result is still to be looked at */

    LogRing ring;
    MsgTail tail;
    const volatile XnuMsgBuf *mb;

    UsbSerChip kind;
    uint32_t baud;
    uint32_t txTimeoutMs;
    uint32_t errors, errorsLogged, backoffMs;
    uint64_t backoffUntil;
    uint64_t sentTotal;

    uint32_t testPanicS;
    uint64_t testPanicAt;
    bool testPanicSaid;

    bool configure(uint16_t vid, uint16_t pid, uint8_t ifnum);
    void tick(IOTimerEventSource *src);
    void handleCompletion();
    IOReturn shutDownGated();
    bool take();
    void giveBack();
    static void txComplete(void *owner, void *param, IOReturn status, uint32_t bytes);
};

OSDefineMetaClassAndStructors(AnathemaUSBConsole, IOService)
#define super IOService

static uint64_t nowMs() {
    uint64_t abs, ns;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns / 1000000;
}

/* the kernel's message buffer, if msgbufp resolved to something that is one */
static const volatile XnuMsgBuf *kernelMsgBuf() {
    uintptr_t p = (uintptr_t)msgbufp;
    if (p < 0xffffff8000000000ull) return NULL;     /* not a kernel address: the symbol did not resolve */
    const volatile XnuMsgBuf *m = (const volatile XnuMsgBuf *)p;
    if ((uintptr_t)m->msg_bufc < 0xffffff8000000000ull) return NULL;
    return msgtail_valid(m) ? m : NULL;
}

IOService *AnathemaUSBConsole::probe(IOService *provider, SInt32 *score) {
    uint32_t on = 0;
    if (!PE_parse_boot_argn("anusbcon", &on, sizeof(on)) || !on) return NULL;
    return super::probe(provider, score);
}

bool AnathemaUSBConsole::configure(uint16_t vid, uint16_t pid, uint8_t ifnum) {
    const StandardUSB::DeviceDescriptor *dd = dev->getDeviceDescriptor();
    uint16_t bcd = dd ? OSSwapLittleToHostInt16(dd->bcdDevice) : 0;
    kind = vid == 0x10c4 ? USBSER_CP210X : vid == 0x0403 ? usbser_ftdi_kind(bcd) : USBSER_NONE;
    if (kind == USBSER_NONE) {
        LOG("%04x:%04x (bcdDevice %04x) is not an adapter this driver knows", vid, pid, bcd);
        return false;
    }
    baud = USBSER_DEFAULT_BAUD;
    uint32_t want = 0;
    if (PE_parse_boot_argn("anusbcon_baud", &want, sizeof(want)) && want) baud = want;
    UsbSerReq reqs[USBSER_MAX_REQS];
    int n = usbser_setup(kind, ifnum, baud, reqs);
    if (n < 0) {
        LOG("the adapter cannot do %u baud, using %u", baud, (unsigned)USBSER_DEFAULT_BAUD);
        baud = USBSER_DEFAULT_BAUD;
        n = usbser_setup(kind, ifnum, baud, reqs);
        if (n < 0) return false;
    }
    for (int i = 0; i < n; i++) {
        StandardUSB::DeviceRequest req;
        req.bmRequestType = reqs[i].bmRequestType;
        req.bRequest = reqs[i].bRequest;
        req.wValue = reqs[i].wValue;
        req.wIndex = reqs[i].wIndex;
        req.wLength = reqs[i].wLength;
        uint8_t data[16];
        memcpy(data, reqs[i].data, sizeof(data));
        uint32_t done = 0;
        IOReturn r = intf->deviceRequest(req, reqs[i].wLength ? data : NULL, done, kCtrlTimeoutMs);
        if (r != kIOReturnSuccess) {
            LOG("setup request %d (type 0x%02x request 0x%02x value 0x%04x index 0x%04x) failed: 0x%x", i,
                req.bmRequestType, req.bRequest, req.wValue, req.wIndex, r);
            return false;
        }
    }
    /* a transfer may take as long as its bytes need on the wire (10 bits each), and then some */
    txTimeoutMs = (uint32_t)((uint64_t)kTxMax * 10 * 1000 / baud) * 2 + 1000;
    const char *name = kind == USBSER_CP210X ? "CP210x" : "FTDI";
    LOG("%s %04x:%04x (bcdDevice %04x) interface %u at %u 8N1", name, vid, pid, bcd, ifnum, baud);
    return true;
}

/* The whole adapter is ours, not only its interface. On an interface macOS prefers its own USB serial driver as soon as
 * it knows it (from about 20 s after the start, so for every adapter plugged in later and after each sleep), asks for a
 * kext which 27.3 does not have for PCs (com.apple.driver.driverkit.serial), and offers the interface to nobody else. */
bool AnathemaUSBConsole::take() {
    if (!dev->open(this)) { LOG("the adapter is taken already"); return false; }
    devOpen = true;
    const StandardUSB::ConfigurationDescriptor *cd = dev->getConfigurationDescriptor(0);
    /* false: nobody is offered the interfaces */
    IOReturn r = cd ? dev->setConfiguration(cd->bConfigurationValue, false) : kIOReturnNoResources;
    if (r != kIOReturnSuccess) { LOG("the adapter does not take its configuration: 0x%x", r); return false; }
    OSIterator *it = dev->getChildIterator(gIOServicePlane);
    while (OSObject *o = it ? it->getNextObject() : NULL) {
        IOUSBHostInterface *i = OSDynamicCast(IOUSBHostInterface, o);
        const StandardUSB::InterfaceDescriptor *id = i ? i->getInterfaceDescriptor() : NULL;
        if (id && id->bInterfaceNumber == 0) { i->retain(); intf = i; break; }
    }
    OSSafeReleaseNULL(it);
    if (!intf) { LOG("the adapter has no first interface"); return false; }
    if (!intf->open(this)) { LOG("cannot open the USB interface"); return false; }
    intfOpen = true;
    return true;
}

/* Unloaded, or a start that failed: the adapter goes back unconfigured, as it came, for whoever is next. If it was
 * pulled, shutDownGated() has closed it and there is nothing to set. */
void AnathemaUSBConsole::giveBack() {
    if (intfOpen) { intf->close(this); intfOpen = false; }      /* aborts the transfer in flight */
    OSSafeReleaseNULL(pipeOut);
    OSSafeReleaseNULL(intf);
    if (devOpen) { dev->setConfiguration(0, false); dev->close(this); devOpen = false; }
}

bool AnathemaUSBConsole::start(IOService *provider) {
    IOUSBHostDevice *d = OSDynamicCast(IOUSBHostDevice, provider);
    if (!d) return false;
    if (!OSCompareAndSwap(0, 1, &gActive)) {
        LOG("another adapter already carries the kernel log; leaving this one alone");
        return false;
    }
    active = true;
    d->retain();
    dev = d;
    if (!super::start(provider)) { LOG("the start was refused"); goto fail; }
    if (!take()) goto fail;

    mb = kernelMsgBuf();
    if (!mb) { LOG("the kernel's message buffer is not where xnu keeps it; not mirroring"); goto fail; }

    {
        const StandardUSB::DeviceDescriptor *dd = dev->getDeviceDescriptor();
        const StandardUSB::InterfaceDescriptor *id = intf->getInterfaceDescriptor();
        const StandardUSB::ConfigurationDescriptor *cd = intf->getConfigurationDescriptor();
        if (!dd || !id || !cd) { LOG("no descriptors"); goto fail; }
        const StandardUSB::EndpointDescriptor *ed = NULL;
        uint8_t addrOut = 0;
        while ((ed = StandardUSB::getNextEndpointDescriptor(cd, id, (const StandardUSB::Descriptor *)ed)))
            if ((ed->bmAttributes & 3) == 2 && !(ed->bEndpointAddress & 0x80)) { addrOut = ed->bEndpointAddress; break; }
        if (!addrOut) { LOG("no bulk-out endpoint"); goto fail; }
        if (!configure(OSSwapLittleToHostInt16(dd->idVendor), OSSwapLittleToHostInt16(dd->idProduct),
                       id->bInterfaceNumber)) goto fail;
        pipeOut = intf->copyPipe(addrOut);
        if (!pipeOut) { LOG("cannot open the bulk-out pipe"); goto fail; }
    }

    txMd = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionOut, kTxMax, 64);
    if (!txMd) { LOG("no memory for the transfers"); goto fail; }
    txVa = (char *)txMd->getBytesNoCopy();
    txDone.owner = this;
    txDone.action = txComplete;
    txDone.parameter = NULL;

    {
        /* room for the replay twice over (CR LF and the live text behind it) */
        uint64_t cap = (uint64_t)mb->msg_size * 2 + 64 * 1024;
        cap = cap < kRingMin ? kRingMin : cap > kRingMax ? kRingMax : cap;
        ring.buf = (char *)IOMallocData((vm_size_t)cap);
        if (!ring.buf) { LOG("no memory for the text"); goto fail; }
        ring.cap = (uint32_t)cap;
    }

    {
        uint32_t replay = 1;
        PE_parse_boot_argn("anusbcon_replay", &replay, sizeof(replay));
        logring_note(&ring, "\r\n\r\n[anusbcon] AnathemaUSBConsole: the macOS kernel log");
        logring_note(&ring, replay ? " from the start of this boot, then live\r\n" : ", live\r\n");
        msgtail_start(&tail, mb, &ring, replay != 0, ring.cap / 2);
        if (replay) logring_note(&ring, "[anusbcon] ---- end of the replay, live from here ----\r\n");
    }

    if (PE_parse_boot_argn("anusbcon_testpanic", &testPanicS, sizeof(testPanicS)) && testPanicS)
        LOG("test panic %u s after the replay (anusbcon_testpanic)", testPanicS);

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) { LOG("no memory for the work loop"); goto fail; }
    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaUSBConsole::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }
    running = true;
    timer->setTimeoutMS(1);
    registerService();
    LOG("mirroring the kernel log (%u bytes to replay, message buffer %d bytes)", ring.len, mb->msg_size);
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaUSBConsole::txComplete(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaUSBConsole *me = (AnathemaUSBConsole *)owner;
    me->txStatus = status;
    me->txBytes = bytes;
    OSSynchronizeIO();
    me->inflight = 0;
}

void AnathemaUSBConsole::handleCompletion() {
    if (txStatus == kIOReturnSuccess) {
        sentTotal += txBytes;
        if (errors) {
            LOG("the adapter takes data again after %u failed transfers", errors);
            errors = 0;
            errorsLogged = 0;
            backoffMs = 0;
        }
        return;
    }
    if (txStatus == kIOReturnAborted && !running) return;
    errors++;
    /* what did not go out is gone: into the marker line's count with it */
    if (txBytes < txLen) { ring.dropped += txLen - txBytes; ring.droppedTotal += txLen - txBytes; }
    /* our own log lines come back to us through the message buffer: keep them few */
    if (errorsLogged < 5 || (errors & (errors - 1)) == 0) {
        errorsLogged++;
        LOG("bulk-out transfer failed: 0x%x (%u in a row); text is dropped while the adapter does not take it",
            txStatus, errors);
    }
    backoffMs = backoffMs ? backoffMs * 2 : 250;
    if (backoffMs > kMaxBackoffMs) backoffMs = kMaxBackoffMs;
    backoffUntil = nowMs() + backoffMs;
    /* a stalled endpoint stays stalled until it is cleared */
    if (pipeOut) pipeOut->clearStall(true);
}

void AnathemaUSBConsole::tick(IOTimerEventSource *src) {
    if (!running) return;
    msgtail_poll(&tail, mb, &ring);

    uint64_t now = nowMs();
    if (!inflight && pending) {
        pending = false;
        handleCompletion();
    }
    if (!inflight && ring.len && now >= backoffUntil) {
        uint32_t n = logring_take(&ring, txVa, kTxMax);
        txLen = n;
        pending = true;
        inflight = 1;
        IOReturn r = pipeOut->io(txMd, n, &txDone, txTimeoutMs);
        if (r != kIOReturnSuccess) {
            txStatus = r;       /* handled on the next tick, as a failed completion */
            txBytes = 0;
            inflight = 0;
        }
    }

    if (testPanicS && !inflight && !ring.len) {
        if (!testPanicAt) testPanicAt = now + (uint64_t)testPanicS * 1000;
        else if (now >= testPanicAt && !testPanicSaid) {
            testPanicSaid = true;
            testPanicAt = now + 1000;
            LOG("test panic in 1 s (anusbcon_testpanic=%u); %llu bytes sent so far", testPanicS, sentTotal);
        } else if (now >= testPanicAt && testPanicSaid) {
            panic("AnathemaUSBConsole: test panic (anusbcon_testpanic=%u)", testPanicS);
        }
    }

    timer->setTimeoutMS(inflight || ring.len ? kTickBusyMs : kTickIdleMs);
}

/* the adapter is going away (unplugged, or its device reset): IOUSBHostDevice.h asks for close() here, which aborts
 * our transfer; termination of the device, and matching of the next one on that port, wait until we have closed */
IOReturn AnathemaUSBConsole::shutDownGated() {
    running = false;
    if (timer) timer->cancelTimeout();
    if (intfOpen) { intf->close(this); intfOpen = false; }
    if (devOpen) { dev->close(this); devOpen = false; }
    return kIOReturnSuccess;
}

bool AnathemaUSBConsole::willTerminate(IOService *provider, IOOptionBits options) {
    /* on our work loop, so a tick is never half way through submitting a transfer */
    if (workLoop) workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaUSBConsole::shutDownGated), this);
    else shutDownGated();
    return super::willTerminate(provider, options);
}

void AnathemaUSBConsole::stop(IOService *provider) {
    running = false;
    if (timer) {
        timer->cancelTimeout();
        if (workLoop) workLoop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);
    }
    giveBack();
    if (sentTotal || ring.droppedTotal)
        LOG("stopped: %llu bytes sent, %llu dropped", sentTotal, ring.droppedTotal);
    /* here and not in free(): something may hold this object until the adapter is gone */
    if (active) { active = false; OSCompareAndSwap(1, 0, &gActive); }
    super::stop(provider);
}

void AnathemaUSBConsole::free() {
    OSSafeReleaseNULL(timer);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(txMd);
    if (ring.buf) { IOFreeData(ring.buf, ring.cap); ring.buf = NULL; }
    OSSafeReleaseNULL(intf);
    OSSafeReleaseNULL(dev);
    super::free();
}
