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
enum { kNobody = 0xff };            // the status when no controller answers: power off, or not back yet after sleep
enum { kAgainMs = 250, kAgainMostMs = 8000 };       // the pauses between tries to get a lost controller back
enum { kFullMost = 8 };             // full reads in a row. A device sends 2 bytes a ms at most, a read of 32 takes none

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

static bool waitInput() {
    for (int i = 0; i < 200; i++) {
        uint8_t s = inb_(kStatus);
        if (s == kNobody) return false;
        if (!(s & kInputFull)) return true;
        if (i < 100) IODelay(10); else IOSleep(1);              // a stuck controller must not cost a processor
    }
    return false;
}
/* left, if given: what is left of the ms after this wait */
static int waitData(int ms = 50, uint8_t *status = nullptr, int *left = nullptr) {
    uint8_t s;
    if (!status) status = &s;
    for (int i = 0; i < 100 + ms; i++) {
        *status = inb_(kStatus);
        if (*status == kNobody) return -1;
        if (left) *left = i < 100 ? ms : ms + 99 - i;
        if (*status & kOutputFull) return inb_(kData);
        if (i < 100) IODelay(10); else IOSleep(1);              // nor may a device that isn't there
    }
    return -1;
}
static bool command(uint8_t c) { if (!waitInput()) return false; outb_(kStatus, c); return true; }
static bool data(uint8_t d) { if (!waitInput()) return false; outb_(kData, d); return true; }
static void flush() { for (int i = 0; i < 64; i++) {
    uint8_t s = inb_(kStatus);
    if (s == kNobody || !(s & kOutputFull)) return;
    (void)inb_(kData); IODelay(50);
} }
/* the poll and the led write share the data port: without this the poll can take the led write's acknowledge */
static IOLock *portLock;
/* what the devices sent while one was being written to (a key going up, the pointer moving), for the next poll */
static PS2Kept kept;

/* sends a byte to the keyboard or (mouse) the auxiliary device and waits for its acknowledge */
static bool device(bool mouse, uint8_t byte, int left = 500) {     // left: ms, for all of it
    return ps2_acknowledged([=] { return (!mouse || command(0xd4)) && data(byte); }, [&] {
        for (int i = 0; i < 16; i++) {
            uint8_t status;
            int b = waitData(left, &status, &left);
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
    0x15, 0x00, 0x25, 0x01, 0x09, 0xe2, 0x09, 0xea, 0x09, 0xe9,         // the order of ps2_consumer[]
    0x09, 0xcd, 0x09, 0xb7, 0x09, 0xb5, 0x09, 0xb6, 0x09, 0x30, 0x09, 0x32,
    0x75, 0x01, 0x95, 0x09, 0x81, 0x02, 0x75, 0x07, 0x95, 0x01, 0x81, 0x01,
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
    class AnathemaPS2 *owner;   // retained until this is freed: somebody may still ask when the driver has gone
    bool reach();               // the controller can be written to. Holds portLock then
    void leave();
    bool later();               // it can't now, but is set up again
    enum { kSaid = 0x100 };
    volatile int lights;        // as last asked for, with kSaid
    int refused;                // light settings in a row the keyboard did not take
    void free() override;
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
        lights = leds | kSaid;
        // Asleep or looked for: light() sets them when it is back. macOS says them only when they change
        if (!reach()) return later() ? kIOReturnSuccess : kIOReturnNotResponding;
        return write(leds);
    }
    // a keyboard that has just got power (sleep, plugged in, set up again) has them all off
    void light() {
        refused = 0;
        if (lights && reach()) write((uint8_t)lights);
    }
    // whoever sets them waits for it: a keyboard that never takes them is not asked again until the next start or wake
    IOReturn write(uint8_t leds) {          // with reach(); leaves
        bool ok = refused < 3 && device(false, 0xed, 200) && device(false, leds, 200);
        refused = ok ? 0 : refused + (refused < 3);
        leave();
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
    bool polled, asleep, forced;
    bool ready;             // the devices are published
    bool down;              // the controller is to be set up (first start, wake, or it was lost)
    bool over;              // the driver goes: nothing touches the ports any more
    uint32_t pause, tries;  // until the next try, and how many failed
    uint32_t losses;
    uint32_t again;         // when a silent device is looked for once more; 0: not
    uint32_t lastLoss;
    int full;               // full reads in a row
    uint8_t config;         // the controller's configuration byte, without
    uint8_t lines;          // the interrupts to have on, as bits of it
    IOACPIPlatformDevice *node[2];          // the keyboard's and the mouse's in ACPI, if it has them
    IOInterruptEventSource *source[2];
    InputWatch watch[2];
    const char *why;                        // it is polled, or did not start
    uint32_t bytes[2];
    uint16_t stretched;                     // Power, Sleep: still down for macOS, until
    uint32_t stretchEnd;

    AnathemaPS2HID *publish(bool mouse) {
        AnathemaPS2HID *h = OSTypeAlloc(AnathemaPS2HID);
        if (!h) return nullptr;
        h->mouse = mouse;
        h->owner = this;
        retain();
        if (!h->init()) { h->release(); return nullptr; }
        // 27's IOHIDEventDriver matches this property, which IOHIDInterface takes from the device: without it nothing
        // turns the reports into events
        h->setProperty("HIDDefaultBehavior", "");
        if (!h->attach(this)) { h->release(); return nullptr; }
        if (!h->start(this)) { h->detach(this); h->release(); return nullptr; }
        h->registerService();
        return h;
    }
    static uint32_t uptime() {                  // ms, never 0
        uint64_t t, ns;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &ns);
        return (uint32_t)(ns / 1000000) | 1;
    }
    static uint32_t longer(uint32_t ms) { return ms * 2 > kAgainMostMs ? (uint32_t)kAgainMostMs : ms * 2; }
    /* nothing is held any more: what goes up while nobody listens is never heard of */
    void letGo() {
        bzero(&packets.packet, sizeof(packets.packet));
        packets.have = packets.sideButtons = 0;
        bzero(&keys, sizeof(keys));
        stretched = 0;
        const uint8_t none[9] = {1}, no[3] = {2}, still[4] = {};
        if (keyboard) { keyboard->send(none, sizeof(none)); keyboard->send(no, sizeof(no)); }
        if (pointer) pointer->send(still, sizeof(still));
    }
    void listen(bool on) {
        for (IOInterruptEventSource *s : source) if (s && !polled) { if (on) s->enable(); else s->disable(); }
    }
    /* The controller is to be set up again, after a pause */
    void lost(const char *reason) {
        const uint32_t now = uptime();
        pause = losses && now - lastLoss < 10000 + pause ? longer(pause) : (uint32_t)kAgainMs;
        lastLoss = now;
        down = true;
        tries = again = 0;
        full = 0;
        listen(false);                          // a line that stays up would fire for ever
        letGo();
        if (losses++ < 8) IOLog("AnathemaPS2: %s, set up again%s\n", reason, losses == 8 ? " (not said again)" : "");
        timer->setTimeoutMS(pause);
    }
    /* what arrived, by the device it came from: bit 0 the keyboard, bit 1 the mouse */
    int poll() {
        uint8_t got[32], status[32];
        int n = 0, from = 0;
        bool nobody = false, same = true, plugged = false;
        if (down || over) return 0;
        IOLockLock(portLock);
        if (asleep) { IOLockUnlock(portLock); return 0; }
        for (; n < kept.n; n++) { got[n] = kept.byte[n]; status[n] = kept.status[n]; }
        int before = kept.n;
        kept.n = 0;
        for (; n < 32 && ((status[n] = inb_(kStatus)) & kOutputFull); n++) {
            if ((nobody = status[n] == kNobody)) break;
            got[n] = inb_(kData);
            same &= got[n] == got[0];
        }
        IOLockUnlock(portLock);
        if (nobody) { lost("the controller is gone"); return 0; }
        full = n == 32 ? full + 1 : 0;
        if (full >= kFullMost) { lost("the controller never runs empty"); return 0; }
        if (full && same) n = 0;                // no device sends that: not keys, not movement
        for (int i = 0; i < n; i++) {
            uint8_t b = got[i];
            int mouse = (status[i] & kFromMouse) != 0;
            if (i >= before) from |= 1 << mouse;            // the kept ones say nothing about the interrupt
            bytes[mouse]++;
            if (mouse) {
                uint8_t r[4];
                if (ps2_mouse_plugged(&packets, b)) { lost("a mouse was plugged in"); return 0; }
                if (pointer && ps2_mouse_byte(&packets, b, r)) pointer->send(r, sizeof(r));
                continue;
            }
            int what = ps2_key_byte(&keys, b);
            if (what & PS2_PLUGGED) plugged = true;
            if (what & PS2_KEYS && keyboard) {
                uint8_t r[9] = {1, keys.modifiers, 0};
                memcpy(r + 3, keys.keys, 6);
                keyboard->send(r, sizeof(r));
            }
            if (what & PS2_CONSUMER && keyboard) {
                if (const uint16_t fresh = keys.consumer & PS2_HELD_KEYS & ~stretched) {
                    stretched |= fresh;
                    stretchEnd = uptime() + PS2_HELD_MS;
                    if (!polled) timer->setTimeoutMS(PS2_HELD_MS);      // tick() goes on from there
                }
                consumer();
            }
        }
        if (plugged && keyboard) keyboard->light();
        // an edge interrupt does not come again for what is left
        if (full) timer->setTimeoutMS(1);
        return from;
    }
    void consumer() {
        const uint16_t down = keys.consumer | stretched;
        const uint8_t r[3] = {2, (uint8_t)down, (uint8_t)(down >> 8)};
        keyboard->send(r, sizeof(r));
    }
    /* the timer: every 8 ms when polled, else to watch the interrupts */
    void tick() {
        if (over || asleep) return;             // setPowerState starts it again
        if (down) { setUp(); return; }
        int from = poll();
        if (down) return;
        int32_t left = stretched ? (int32_t)(stretchEnd - uptime()) : 0;
        if (stretched && left <= 0) { stretched = 0; if (keyboard) consumer(); }
        if (!polled) {
            uint32_t next = left > 0 && left < kWatchMs ? left : kWatchMs;
            for (int i = 0; i < 2; i++) {
                if (!source[i]) continue;
                if (watch_clock(&watch[i], from >> i & 1)) { giveUp(i, "its interrupt does not come"); break; }
                if (watch_ms(&watch[i]) < next) next = watch_ms(&watch[i]);
            }
            if (!polled) timer->setTimeoutMS(full ? 1 : next);
        }
        if (polled) timer->setTimeoutMS(kPollMs);
        if (again) {
            if ((int32_t)(uptime() - again) >= 0) { again = 0; down = true; listen(false); letGo(); timer->setTimeoutMS(1); }
        }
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
        if (self->asleep || self->polled || self->down) return;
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
    void dropSources() {
        for (IOInterruptEventSource *&s : source) if (s) { s->disable(); loop->removeEventSource(s); OSSafeReleaseNULL(s); }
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
            dropSources();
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
        return true;
    }

    /* The controller set up, for the first time or again. Here on the work loop and not in start or setPowerState: it takes
     * seconds when nobody answers, and after sleep the controller may need some until it does */
    void setUp() {
        bool kbd = ready ? keyboard != nullptr : node[0] || forced, mouse = ready ? pointer != nullptr : node[1] || forced;
        const bool wanted[2] = {kbd, mouse};
        IOLockLock(portLock);
        bool ok = configure(&kbd, &mouse);
        IOLockUnlock(portLock);
        if (over) return;
        if (!ready) {
            if (ok) { if (kbd || mouse) publishAll(kbd, mouse); else idle("nothing plugged in"); return; }
            if (++tries >= 6) { idle("the controller does not answer"); return; }
        } else if (ok && (kbd || mouse)) {
            // a device that was there and is silent: a few more tries, while the other one works
            bool missing = (wanted[0] && !kbd) || (wanted[1] && !mouse);
            again = missing && tries < 5 ? (uptime() + (kAgainMs << tries)) | 1 : 0;
            if (!again && losses <= 8)
                IOLog("AnathemaPS2: set up again: keyboard %d, mouse %d (id %d), try %u\n", kbd, mouse, packets.id, tries + 1);
            down = false;
            full = 0;
            listen(true);
            if (keyboard) keyboard->light();
            if (again) tries++; else tries = 0;
            timer->setTimeoutMS(kPollMs);
            return;
        } else {
            tries++;
        }
        timer->setTimeoutMS(pause);
        pause = longer(pause);
    }

public:
    bool reach() {
        if (over || down || asleep) return false;           // not waiting for a controller that is being looked for
        IOLockLock(portLock);
        if (!over && !down && !asleep) return true;
        IOLockUnlock(portLock);
        return false;
    }
    bool later() const { return !over && (down || asleep); }
    void leave() {
        const bool more = kept.n != 0;                      // what came meanwhile: no interrupt will tell of it
        if (more && !over && !asleep) timer->setTimeoutMS(1);
        IOLockUnlock(portLock);
    }
    bool serializeProperties(OSSerialize *s) const override {      // the counts as they are now
        if (ready) const_cast<AnathemaPS2 *>(this)->report();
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
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) return idle("no memory");
        // The rest not here: a port with nothing on it takes a second to say so, and matching on IOResources waits for this
        // start, the root disk with it (10 s later in QEMU, when IOKit also tried again and again)
        down = true;
        pause = kAgainMs;
        timer->setTimeoutMS(1);
        return true;
    }
    void publishAll(bool kbd, bool mouse) {
        if (kbd) kbd = (keyboard = publish(false)) != nullptr;
        if (mouse) mouse = (pointer = publish(true)) != nullptr;
        if (!kbd && !mouse) { idle("no memory"); return; }
        polled = !interrupts(kbd, mouse);
        down = false;
        tries = 0;
        timer->setTimeoutMS(kPollMs);       // also with interrupts: for what came while they were off, then to watch them
        ready = true;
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
    }

    /* Nothing reads from here on. On the work loop, so what is under way ends first */
    void quiet() {
        loop->runAction([](OSObject *me, void *, void *, void *, void *) -> IOReturn {
            AnathemaPS2 *self = (AnathemaPS2 *)me;
            self->timer->cancelTimeout();
            self->listen(false);
            return kIOReturnSuccess;
        }, this);
    }
    /* before the two devices are stopped: no report may reach one that is */
    bool willTerminate(IOService *provider, IOOptionBits options) override {
        over = true;
        if (timer) quiet();
        return IOService::willTerminate(provider, options);
    }
    void stop(IOService *provider) override {
        over = true;
        if (timer) quiet();
        if (ready) PMstop();
        ready = false;
        OSSafeReleaseNULL(keyboard);            // they hold this driver until they are freed
        OSSafeReleaseNULL(pointer);
        IOService::stop(provider);
    }
    void free() override {
        if (timer) { dropSources(); timer->cancelTimeout(); loop->removeEventSource(timer); }
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(loop);
        for (IOACPIPlatformDevice *&d : node) OSSafeReleaseNULL(d);
        if (portLock) { IOLockFree(portLock); portLock = nullptr; }
        IOService::free();
    }

    /* the keyboard keeps scanning while the machine sleeps: a key may be what wakes it */
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (over) return IOPMAckImplied;
        loop->runAction([](OSObject *me, void *on, void *, void *, void *) -> IOReturn {
            AnathemaPS2 *self = (AnathemaPS2 *)me;
            if (self->over || self->asleep == !on) return kIOReturnSuccess;
            self->asleep = !on;
            if (!on) {
                self->timer->cancelTimeout();
                self->listen(false);
                return kIOReturnSuccess;
            }
            self->letGo();                      // a key held into the sleep was never seen going up
            self->down = true;
            self->tries = self->again = 0;
            self->pause = kAgainMs;
            self->timer->setTimeoutMS(1);
            return kIOReturnSuccess;
        }, this, (void *)(uintptr_t)state);
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaPS2, IOService)

bool AnathemaPS2HID::reach() { return owner->reach(); }
bool AnathemaPS2HID::later() { return owner->later(); }
void AnathemaPS2HID::leave() { owner->leave(); }
void AnathemaPS2HID::free() { OSSafeReleaseNULL(owner); IOHIDDevice::free(); }
