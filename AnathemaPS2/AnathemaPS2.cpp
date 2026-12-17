// AnathemaPS2: the i8042 PS/2 controller of PC laptops (built-in keyboard, touchpad in its mouse emulation) and old
// desktops, published as two HID devices so IOHIDFamily's event driver handles them like USB ones. Interrupts come
// from the firmware's keyboard and mouse nodes (PNP0303, PNP0F13 and their kin); without those it polls every 8 ms.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include "ps2_decode.h"

enum { kData = 0x60, kStatus = 0x64, kOutputFull = 1, kInputFull = 2, kFromMouse = 0x20 };
enum { kPollMs = 8 };

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

static bool waitInput() {
    for (int i = 0; i < 10000; i++, IODelay(10))
        if (!(inb_(kStatus) & kInputFull)) return true;
    return false;
}
static int waitData(int ms = 50) {
    for (int i = 0; i < ms * 100; i++, IODelay(10))
        if (inb_(kStatus) & kOutputFull) return inb_(kData);
    return -1;
}
static bool command(uint8_t c) { if (!waitInput()) return false; outb_(kStatus, c); return true; }
static bool data(uint8_t d) { if (!waitInput()) return false; outb_(kData, d); return true; }
static void flush() { for (int i = 0; i < 64 && (inb_(kStatus) & kOutputFull); i++) { (void)inb_(kData); IODelay(50); } }
/* sends a byte to the keyboard or (mouse) the auxiliary device and waits for its acknowledge */
static bool device(bool mouse, uint8_t byte) {
    if (mouse && !command(0xd4)) return false;
    if (!data(byte)) return false;
    return waitData(500) == 0xfa;
}

/* the poll and the led write share the data port: without this the poll can take the led write's acknowledge */
static IOLock *portLock;

static const uint8_t kKeyboardDescriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,                     // generic desktop, keyboard, report 1
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01,         // 8 modifier bits
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x01,                                 // reserved byte
    0x05, 0x08, 0x19, 0x01, 0x29, 0x03, 0x75, 0x01, 0x95, 0x03, 0x91, 0x02, // led outputs: num, caps, scroll
    0x75, 0x05, 0x95, 0x01, 0x91, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x29, 0xdd, 0x15, 0x00, 0x26, 0xdd, 0x00,   // 6 key slots
    0x75, 0x08, 0x95, 0x06, 0x81, 0x00,
    0xc0,
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02,                     // consumer control, report 2
    0x15, 0x00, 0x25, 0x01, 0x09, 0xe2, 0x09, 0xea, 0x09, 0xe9,         // mute, volume down, volume up
    0x75, 0x01, 0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x01,
    0xc0,
};
static const uint8_t kMouseDescriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02,
    0x75, 0x03, 0x95, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xc0, 0xc0,
};

class AnathemaPS2HID : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaPS2HID)
public:
    bool mouse;
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        const uint8_t *bytes = mouse ? kMouseDescriptor : kKeyboardDescriptor;
        size_t n = mouse ? sizeof(kMouseDescriptor) : sizeof(kKeyboardDescriptor);
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(bytes, n, kIODirectionOut);
        if (!d) return kIOReturnNoMemory;
        *descriptor = d;
        return kIOReturnSuccess;
    }
    OSString *newTransportString() const override { return OSString::withCString("PS2"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override {
        return OSString::withCString(mouse ? "PS/2 Mouse" : "PS/2 Keyboard");
    }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x1209, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(mouse ? 0xa702 : 0xa701, 32); }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(1, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(mouse ? 2 : 6, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(mouse ? 0x50530002 : 0x50530001, 32); }

    // keyboard leds
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits) override {
        uint8_t b[2] = {0, 0};
        if (mouse || type != kIOHIDReportTypeOutput || report->getLength() < 2) return kIOReturnUnsupported;
        report->readBytes(0, b, 2);
        // hid: num, caps, scroll; ps/2: scroll, num, caps
        uint8_t leds = (uint8_t)(((b[1] & 1) << 1) | ((b[1] & 2) << 1) | ((b[1] & 4) >> 2));
        IOLockLock(portLock);
        bool ok = device(false, 0xed) && device(false, leds);
        IOLockUnlock(portLock);
        return ok ? kIOReturnSuccess : kIOReturnIOError;
    }
    void send(const void *bytes, size_t n) {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(bytes, n, kIODirectionOut);
        if (!d) return;
        handleReport(d, kIOHIDReportTypeInput, 0);
        d->release();
    }
};
OSDefineMetaClassAndStructors(AnathemaPS2HID, IOHIDDevice)

class AnathemaPS2 : public IOService {
    OSDeclareDefaultStructors(AnathemaPS2)
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    AnathemaPS2HID *keyboard, *pointer;
    PS2Keyboard keys;
    PS2Mouse packets;
    bool polled, asleep;
    uint8_t config;         // the controller's configuration byte, without
    uint8_t lines;          // the interrupts to have on, as bits of it

    AnathemaPS2HID *publish(bool mouse) {
        AnathemaPS2HID *h = OSTypeAlloc(AnathemaPS2HID);
        if (!h) return nullptr;
        h->mouse = mouse;
        if (!h->init()) { h->release(); return nullptr; }
        // 27's IOHIDEventDriver matches this property, which IOHIDInterface takes from the device: without it nothing
        // turns the reports into events
        h->setProperty("HIDDefaultBehavior", "");
        if (!h->attach(this)) { h->release(); return nullptr; }
        if (!h->start(this)) { h->detach(this); h->release(); return nullptr; }
        h->registerService();
        return h;
    }
    void poll() {
        uint8_t bytes[32], status[32];
        int n = 0;
        IOLockLock(portLock);
        if (asleep) { IOLockUnlock(portLock); return; }
        for (; n < 32 && ((status[n] = inb_(kStatus)) & kOutputFull); n++) bytes[n] = inb_(kData);
        IOLockUnlock(portLock);
        for (int i = 0; i < n; i++) {
            uint8_t b = bytes[i];
            if (status[i] & kFromMouse) {
                uint8_t r[4];
                if (pointer && ps2_mouse_byte(&packets, b, r)) pointer->send(r, sizeof(r));
                continue;
            }
            int what = ps2_key_byte(&keys, b);
            if (what == PS2_KEYS && keyboard) {
                uint8_t r[9] = {1, keys.modifiers, 0};
                memcpy(r + 3, keys.keys, 6);
                keyboard->send(r, sizeof(r));
            } else if (what == PS2_CONSUMER && keyboard) {
                uint8_t r[2] = {2, keys.consumer};
                keyboard->send(r, sizeof(r));
            }
        }
        if (n == 32) timer->setTimeoutMS(1);    // an edge interrupt does not come again for what is left
    }
    static void fired(OSObject *owner, IOTimerEventSource *) {
        ((AnathemaPS2 *)owner)->poll();
        AnathemaPS2 *self = (AnathemaPS2 *)owner;
        if (self->polled && !self->asleep) self->timer->setTimeoutMS(kPollMs);      // setPowerState starts it again
    }
    static void raised(OSObject *owner, IOInterruptEventSource *, int) { ((AnathemaPS2 *)owner)->poll(); }

    // the interrupt of the first device in the ACPI plane with one of these ids, on our work loop
    IOInterruptEventSource *listen(const char *const *ids, int n) {
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        IORegistryIterator *it = plane ? IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively) : nullptr;
        IOInterruptEventSource *source = nullptr;
        while (IORegistryEntry *e = it && !source ? it->getNextObject() : nullptr) {
            IOACPIPlatformDevice *d = OSDynamicCast(IOACPIPlatformDevice, e);
            if (!d || !d->getProperty(gIOInterruptSpecifiersKey)) continue;
            for (int i = 0; i < n && !source; i++) {
                OSString *id = OSString::withCString(ids[i]), *matched = nullptr;
                if (id && d->compareName(id, &matched)) {
                    source = IOInterruptEventSource::interruptEventSource(this, raised, d, 0);
                    if (source && loop->addEventSource(source) != kIOReturnSuccess) OSSafeReleaseNULL(source);
                }
                OSSafeReleaseNULL(id);
            }
        }
        OSSafeReleaseNULL(it);
        return source;
    }
    // both or neither: the two share one data port
    bool interrupts(bool kbd, bool mouse) {
        static const char *const keyboards[] = {"PNP0303", "PNP030B", "PNP0309", "PNP0300", "PNP0301", "PNP0302", "PNP0304"};
        static const char *const mice[] = {"PNP0F13", "PNP0F03", "PNP0F0E", "PNP0F0B", "PNP0F12"};
        IOInterruptEventSource *k = kbd ? listen(keyboards, 7) : nullptr, *m = mouse ? listen(mice, 5) : nullptr;
        lines = (uint8_t)((kbd ? 1 : 0) | (mouse ? 2 : 0));
        if ((kbd && !k) || (mouse && !m) || !enableLines()) {
            if (k) loop->removeEventSource(k);
            if (m) loop->removeEventSource(m);
            lines = 0;
            return false;
        }
        if (k) k->enable();
        if (m) m->enable();
        return true;
    }

    bool enableLines() { return command(0x60) && data(config | lines); }
    /* the controller and both devices, from any state */
    bool configure(bool *kbd, bool *pointing) {
        bzero(&packets, sizeof(packets));
        bzero(&keys, sizeof(keys));
        command(0xad); command(0xa7); flush();                // both devices quiet while configuring
        if (!command(0x20)) return false;
        int found = waitData();
        if (found < 0) return false;
        // scancode translation on, both clocks on, no interrupts while the two answer
        config = (uint8_t)((found | 0x40) & ~0x33);
        if (!command(0x60) || !data(config)) return false;
        command(0xae); command(0xa8); flush();
        *kbd = device(false, 0xf4);
        bool mouse = device(true, 0xf6);
        if (mouse) {
            packets.id = ps2_mouse_probe([](uint8_t cmd) { return device(true, cmd); },
                                         [] { return waitData(); });
            device(true, 0xf3); device(true, 100);
            mouse = device(true, 0xf4);
        }
        *pointing = mouse;
        return !lines || enableLines();
    }

public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        if (inb_(kStatus) == 0xff) return false;              // no controller: the port reads as all ones
        if (!portLock && !(portLock = IOLockAlloc())) return false;
        bool kbd, mouse;
        if (!configure(&kbd, &mouse)) return false;
        if (!kbd && !mouse) return false;
        if (kbd) keyboard = publish(false);
        if (mouse) pointer = publish(true);
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
        bool driven = interrupts(kbd, mouse);
        timer->setTimeoutMS(kPollMs);       // also with interrupts: once, for what came while they were off
        polled = !driven;
        IOLog("AnathemaPS2: keyboard %d, mouse %d (id %d, %d byte packets), %s\n", kbd, mouse, packets.id, packets.size(),
              driven ? "interrupts" : "polled");
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        provider->joinPMtree(this);
        registerPowerDriver(this, states, 2);
        makeUsable();
        registerService();
        return true;
    }

    /* the keyboard keeps scanning while the machine sleeps: a key may be what wakes it */
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (asleep == (state == 0)) return IOPMAckImplied;
        IOLockLock(portLock);
        bool kbd = false, mouse = false, ok = true;
        if (state) ok = configure(&kbd, &mouse);
        asleep = state == 0;
        IOLockUnlock(portLock);
        if (asleep) { timer->cancelTimeout(); return IOPMAckImplied; }
        IOLog("AnathemaPS2: wake: controller %d, keyboard %d, mouse %d (id %d)\n", ok, kbd, mouse, packets.id);
        if (keyboard) {                                        // a key held into the sleep was never seen going up
            uint8_t r[9] = {1};
            keyboard->send(r, sizeof(r));
        }
        if (pointer) {
            uint8_t r[4] = {};
            pointer->send(r, sizeof(r));
        }
        timer->setTimeoutMS(kPollMs);
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaPS2, IOService)
