// AnathemaPS2: the i8042 PS/2 controller of PC laptops (built-in keyboard, touchpad in its mouse emulation) and old
// desktops, published as two HID devices so IOHIDFamily's event driver handles them like USB ones. Interrupts come
// from the firmware's keyboard and mouse nodes (PNP0303, PNP0F13 and their kin); when they don't come, or come for ever,
// it polls every 8 ms (input_watch.h).
//
// The ports are touched only when ACPI declares such a node as present, so a PC without PS/2 never sees this driver.
// The FADT's "8042" flag says nothing: ASUS' AMD Vivobooks have it clear and their keyboard is an i8042 one. Boot-arg
// anps2=1 looks at the ports without a node, anps2=0 keeps the driver away.
// "AnathemaPS2 state" in the registry (on the driver and on the ACPI node) says what was found.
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
#include <pexpert/pexpert.h>
#include "ps2_decode.h"
#include "../shared/input_watch.h"

enum { kData = 0x60, kStatus = 0x64, kOutputFull = 1, kInputFull = 2, kFromMouse = 0x20 };
enum { kPollMs = 8 };

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

static bool waitInput() {
    for (int i = 0; i < 10000; i++, IODelay(10))
        if (!(inb_(kStatus) & kInputFull)) return true;
    return false;
}
static int waitData(int ms = 50, uint8_t *status = nullptr) {
    uint8_t s;
    if (!status) status = &s;
    for (int i = 0; i < 100; i++, IODelay(10))
        if ((*status = inb_(kStatus)) & kOutputFull) return inb_(kData);
    for (int i = 0; i < ms; i++, IOSleep(1))                    // a device that isn't there must not cost a processor
        if ((*status = inb_(kStatus)) & kOutputFull) return inb_(kData);
    return -1;
}
static bool command(uint8_t c) { if (!waitInput()) return false; outb_(kStatus, c); return true; }
static bool data(uint8_t d) { if (!waitInput()) return false; outb_(kData, d); return true; }
static void flush() { for (int i = 0; i < 64 && (inb_(kStatus) & kOutputFull); i++) { (void)inb_(kData); IODelay(50); } }
/* the poll and the led write share the data port: without this the poll can take the led write's acknowledge */
static IOLock *portLock;
/* what the devices sent while one was being written to (a key going up, the pointer moving), for the next poll */
static PS2Kept kept;

/* sends a byte to the keyboard or (mouse) the auxiliary device and waits for its acknowledge */
static bool device(bool mouse, uint8_t byte) {
    return ps2_acknowledged([=] { return (!mouse || command(0xd4)) && data(byte); }, [=] {
        for (int i = 0; i < 16; i++) {
            uint8_t status;
            int b = waitData(500, &status);
            if (b < 0 || ((status & kFromMouse) != 0) == mouse) return b;
            ps2_keep(&kept, (uint8_t)b, status);                // of the other device
        }
        return -1;
    }, [=](uint8_t b) { ps2_keep(&kept, b, mouse ? kFromMouse : 0); });
}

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
    void wake();                // there is something to read that no interrupt will tell of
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
        bool more = kept.n != 0;
        IOLockUnlock(portLock);
        if (more) wake();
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
    bool polled, asleep, full, forced;
    uint8_t config;         // the controller's configuration byte, without
    uint8_t lines;          // the interrupts to have on, as bits of it
    IOACPIPlatformDevice *node[2];          // the keyboard's and the mouse's in ACPI, if it has them
    IOInterruptEventSource *source[2];
    InputWatch watch[2];
    const char *why;                        // it is polled, or did not start
    uint32_t bytes[2];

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
    /* what arrived, by the device it came from: bit 0 the keyboard, bit 1 the mouse */
    int poll() {
        uint8_t got[32], status[32];
        int n = 0, from = 0;
        IOLockLock(portLock);
        if (asleep) { IOLockUnlock(portLock); return 0; }
        for (; n < kept.n; n++) { got[n] = kept.byte[n]; status[n] = kept.status[n]; }
        int before = kept.n;
        kept.n = 0;
        for (; n < 32 && ((status[n] = inb_(kStatus)) & kOutputFull); n++) got[n] = inb_(kData);
        IOLockUnlock(portLock);
        for (int i = 0; i < n; i++) {
            uint8_t b = got[i];
            int mouse = (status[i] & kFromMouse) != 0;
            if (i >= before) from |= 1 << mouse;            // the kept ones say nothing about the interrupt
            bytes[mouse]++;
            if (mouse) {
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
        full = n == 32;                         // an edge interrupt does not come again for what is left
        if (full) timer->setTimeoutMS(1);
        return from;
    }
    /* the timer: every 8 ms when polled, else to watch the interrupts */
    void tick() {
        int from = poll();
        if (asleep) return;                     // setPowerState starts it again
        if (!polled) {
            uint32_t next = kWatchMs;
            for (int i = 0; i < 2; i++) {
                if (!source[i]) continue;
                if (watch_clock(&watch[i], from >> i & 1)) { giveUp(i, "its interrupt does not come"); break; }
                if (watch_ms(&watch[i]) < next) next = watch_ms(&watch[i]);
            }
            if (!polled) timer->setTimeoutMS(full ? 1 : next);
        }
        if (polled) timer->setTimeoutMS(kPollMs);
    }
    /* both or neither: the two share one data port */
    void giveUp(int which, const char *reason) {
        polled = true;
        why = reason;
        lines = 0;
        IOLockLock(portLock);
        enableLines();
        IOLockUnlock(portLock);
        // not released: this can run in the handler of one of them. A source switched off here stays off
        for (IOInterruptEventSource *s : source) if (s) s->disable();
        report();
        IOLog("AnathemaPS2: %s: %s, polled from now on\n", which ? "mouse" : "keyboard", reason);
    }
    static void fired(OSObject *owner, IOTimerEventSource *) { ((AnathemaPS2 *)owner)->tick(); }
    static void raised(OSObject *owner, IOInterruptEventSource *from, int) {
        AnathemaPS2 *self = (AnathemaPS2 *)owner;
        int which = from == self->source[1];
        bool first = !self->watch[which].proven;
        bool data = self->poll() != 0;
        if (self->asleep || self->polled) return;
        if (watch_interrupt(&self->watch[which], data)) {
            self->giveUp(which, "its interrupt does not stop");
            self->timer->setTimeoutMS(kPollMs);
        } else if (first && data) {
            self->report();
        }
    }

    /* the first present device in the ACPI plane with one of these ids, one with an interrupt before others; retained */
    static IOACPIPlatformDevice *find(const char *const *ids, int n) {
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        IORegistryIterator *it = plane ? IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively) : nullptr;
        IOACPIPlatformDevice *found = nullptr;
        while (IORegistryEntry *e = it ? it->getNextObject() : nullptr) {
            IOACPIPlatformDevice *d = OSDynamicCast(IOACPIPlatformDevice, e);
            bool match = false;
            for (int i = 0; d && i < n && !match; i++) {
                OSString *id = OSString::withCString(ids[i]);
                match = id && d->compareName(id, nullptr);
                OSSafeReleaseNULL(id);
            }
            bool irq = match && d->getProperty(gIOInterruptSpecifiersKey);
            if (!match || (found && !irq)) continue;
            OSSafeReleaseNULL(found);
            d->retain();
            found = d;
            if (irq) break;
        }
        OSSafeReleaseNULL(it);
        return found;
    }
    // both or neither: the two share one data port
    bool interrupts(bool kbd, bool mouse) {
        bool want[2] = {kbd, mouse}, ok = true;
        lines = (uint8_t)((kbd ? 1 : 0) | (mouse ? 2 : 0));
        for (int i = 0; i < 2; i++) {
            if (!want[i]) continue;
            if (node[i] && node[i]->getProperty(gIOInterruptSpecifiersKey))
                source[i] = IOInterruptEventSource::interruptEventSource(this, raised, node[i], 0);
            if (source[i] && loop->addEventSource(source[i]) != kIOReturnSuccess) OSSafeReleaseNULL(source[i]);
            ok &= source[i] != nullptr;
        }
        if (!ok || !enableLines()) {
            why = ok ? "the controller did not take its settings" : "no interrupt in ACPI";
            for (IOInterruptEventSource *&s : source) if (s) { loop->removeEventSource(s); OSSafeReleaseNULL(s); }
            lines = 0;
            return false;
        }
        for (IOInterruptEventSource *s : source) if (s) s->enable();
        return true;
    }

    bool enableLines() { return command(0x60) && data(config | lines); }
    /* The controller and its devices, from any state. In: which devices to look for, out: which are there. The mouse is
     * not looked for without its ACPI node: laptops without one have the second port switched off. */
    bool configure(bool *kbd, bool *mouse) {
        bool aux = *mouse;
        bzero(&packets, sizeof(packets));
        bzero(&keys, sizeof(keys));
        command(0xad);                                        // the devices quiet while configuring
        if (aux) command(0xa7);
        flush();
        if (!command(0x20)) return false;
        int found = waitData();
        if (found < 0) return false;
        // scancode translation on, the clocks on, no interrupts while the devices answer
        config = (uint8_t)((found | 0x40) & (aux ? ~0x33 : ~0x13));
        kept.n = 0;
        if (!command(0x60) || !data(config)) return false;
        command(0xae);
        if (aux) command(0xa8);
        flush();
        if (*kbd) *kbd = device(false, 0xf4);
        if (aux) {
            bool there = device(true, 0xf6);
            if (there) {
                packets.id = ps2_mouse_probe([](uint8_t cmd) { return device(true, cmd); },
                                             [] { return waitData(); });
                device(true, 0xf3); device(true, 100);
                there = device(true, 0xf4);
            }
            *mouse = there;
        }
        if (!*kbd && !*mouse) {                                // nothing plugged in: as the firmware had it
            if (command(0x60)) data((uint8_t)found);
            return true;
        }
        kept.n = 0;                                           // nothing typed before now means anything
        return !lines || enableLines();
    }

    void describe(char *out, size_t n, int which) {
        static const char *const what[2] = {"keyboard", "mouse"};
        IOACPIPlatformDevice *d = node[which];
        OSArray *specs = d ? OSDynamicCast(OSArray, d->getProperty(gIOInterruptSpecifiersKey)) : nullptr;
        OSData *spec = specs ? OSDynamicCast(OSData, specs->getObject(0)) : nullptr;
        OSString *hid = d ? OSDynamicCast(OSString, d->getProperty("_HID")) : nullptr;
        const uint32_t *w = spec && spec->getLength() >= 8 ? (const uint32_t *)spec->getBytesNoCopy() : nullptr;
        char irq[48] = "no interrupt in ACPI";
        if (w) snprintf(irq, sizeof(irq), "irq %u %s %s", (unsigned)w[0], w[1] & 1 ? "level" : "edge",
                        w[1] & 2 ? "low" : "high");
        snprintf(out, n, "%s: ACPI %s (%s), %s, %u bytes, %u interrupts%s", what[which],
                 d ? hid ? hid->getCStringNoCopy() : d->getName() : "none", irq,
                 (which ? pointer : keyboard) ? "answers" : "no answer", (unsigned)bytes[which],
                 (unsigned)watch[which].interrupts, watch[which].proven ? " (work)" : "");
    }
    void report() {
        char k[160], m[160], s[420];
        describe(k, sizeof(k), 0);
        describe(m, sizeof(m), 1);
        snprintf(s, sizeof(s), "%s%s%s; %s; %s", !timer ? "not started" : polled ? "polled" : "interrupts",
                 why ? ": " : "", why ? why : "", k, m);
        setProperty("AnathemaPS2 state", s);
        for (IOACPIPlatformDevice *d : node) if (d) d->setProperty("AnathemaPS2 state", s);
    }
    /* Nothing to drive. The driver stays attached all the same, doing nothing: when a start on IOResources fails, IOKit
     * tries it again with every resource somebody publishes, a dozen times in one boot, and would look at the ports each time. */
    bool idle(const char *reason) {
        why = reason;
        report();
        IOLog("AnathemaPS2: %s\n", reason);
        for (IOACPIPlatformDevice *&d : node) OSSafeReleaseNULL(d);
        return true;
    }

public:
    void look() { if (timer) timer->setTimeoutMS(1); }
    bool serializeProperties(OSSerialize *s) const override {      // the counts as they are now
        if (timer) const_cast<AnathemaPS2 *>(this)->report();
        return IOService::serializeProperties(s);
    }
    bool start(IOService *provider) override {
        int32_t arg = -1;
        PE_parse_boot_argn("anps2", &arg, sizeof(arg));
        if (!IOService::start(provider)) return false;
        if (!arg) return idle("switched off (anps2=0)");
        node[0] = find(ps2_keyboard_ids, PS2_KEYBOARD_IDS);
        node[1] = find(ps2_mouse_ids, PS2_MOUSE_IDS);
        if (!node[0] && !node[1] && arg != 1) return idle("no PS/2 keyboard or mouse in ACPI, ports not touched");
        if (inb_(kStatus) == 0xff) return idle("no controller at port 0x64");       // reads as all ones
        if (!portLock && !(portLock = IOLockAlloc())) return false;
        forced = arg == 1;
        // Not here: a port with nothing on it takes a second to say so, and matching on IOResources waits for this start,
        // the root disk with it (10 s later in QEMU, when IOKit also tried again and again)
        thread_t t;
        retain();
        if (kernel_thread_start(looking, this, &t) != KERN_SUCCESS) { release(); return idle("no thread"); }
        thread_deallocate(t);
        return true;
    }
    static void looking(void *self, wait_result_t) {
        ((AnathemaPS2 *)self)->lookForDevices();
        ((AnathemaPS2 *)self)->release();
        thread_terminate(current_thread());
    }
    bool lookForDevices() {
        bool kbd = node[0] || forced, mouse = node[1] || forced;
        if (!configure(&kbd, &mouse)) return idle("the controller does not answer");
        if (!kbd && !mouse) return idle("nothing plugged in");
        if (kbd) keyboard = publish(false);
        if (mouse) pointer = publish(true);
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
        polled = !interrupts(kbd, mouse);
        timer->setTimeoutMS(kPollMs);       // also with interrupts: for what came while they were off, then to watch them
        report();
        IOLog("AnathemaPS2: keyboard %d, mouse %d (id %d, %d byte packets), %s%s%s\n", kbd, mouse, packets.id, packets.size(),
              polled ? "polled" : "interrupts", why ? ": " : "", why ? why : "");
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        getProvider()->joinPMtree(this);
        registerPowerDriver(this, states, 2);
        makeUsable();
        registerService();
        return true;
    }

    /* the keyboard keeps scanning while the machine sleeps: a key may be what wakes it */
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (asleep == (state == 0)) return IOPMAckImplied;
        IOLockLock(portLock);
        bool kbd = keyboard != nullptr, mouse = pointer != nullptr, ok = true;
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

void AnathemaPS2HID::wake() { ((AnathemaPS2 *)getProvider())->look(); }
