// AnathemaI2CHID: laptop touchpads and keyboards that sit on an I2C bus (ACPI PNP0C50, "HID over I2C").
//   AnathemaI2CHID     drives one DesignWare controller: Intel LPSS (PCI, or ACPI INT33C2/3 on Haswell, INT3432/3 on
//                      Broadwell and INT3442 to 7 on 6th and 7th generation laptops whose firmware hides the PCI
//                      function) or AMD FCH (ACPI AMDI0010)
//   AnathemaI2CDevice  an IOHIDDevice for each HID device the firmware declares on that bus
// A device whose _CRS names an I/O APIC interrupt is read when it raises it. One with a GPIO interrupt (GpioInt) is
// read when the pin asks, if a driver for its GPIO controller publishes an interrupt controller (AnathemaAMDGPIO);
// else it is polled every 8 ms, as is one whose interrupt does not come or does not stop, until a later try finds that it
// works again (InputRetry). A device that repeats its last
// report when it has none does not move the pointer with it (input_watch.h, for both). One that does not answer is
// tried again after pauses that grow (pause_read in i2chid.h), its interrupt switched off meanwhile.
//   AnathemaTrackpad   beside a precision touchpad, what Apple's multitouch drivers take for a trackpad (apple_trackpad.h).
// The pad starts as a mouse. When Apple's driver switches multitouch on it is asked for fingers, and they go there; without
// that driver in the kext collection (M27_TRACKPAD), or with boot-arg anpadgesture=0, it stays a mouse. A controller without
// a PNP0C50 device below it in ACPI is left alone: desktops have
// these controllers too. "AnathemaI2CHID state" in the registry, on the controller's nub, says how far it came.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "i2chid.h"
#include "../shared/pci_again.h"
#include "apple_trackpad.h"
#include "touch_track.h"
#include "touch_again.h"
#include "../shared/input_watch.h"

enum { kMaxDevices = 4, kMaxInput = 1024, kOthers = 8 };

static OSObject *evaluate(IORegistryEntry *e, const char *name, OSObject **args = nullptr, IOItemCount count = 0) {
    if (!e || !e->metaCast("IOACPIPlatformDevice")) return nullptr;
    OSObject *result = nullptr;
    IOACPIPlatformDevice *d = static_cast<IOACPIPlatformDevice *>(e);
    if (d->evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess) return nullptr;
    return result;
}
static void run(IORegistryEntry *e, const char *method) { OSObject *o = evaluate(e, method); OSSafeReleaseNULL(o); }

/* where the HID descriptor is: _DSM {3CDFF6F7-4267-4555-AD05-B30A3D8938DE} revision 1 function 1 */
static bool descriptorRegister(IORegistryEntry *e, uint16_t *reg) {
    static const uint8_t uuid[16] = {0xf7, 0xf6, 0xdf, 0x3c, 0x67, 0x42, 0x55, 0x45,
                                     0xad, 0x05, 0xb3, 0x0a, 0x3d, 0x89, 0x38, 0xde};
    OSObject *args[4] = {OSData::withBytes(uuid, 16), OSNumber::withNumber(1, 32), OSNumber::withNumber(1, 32),
                         OSArray::withCapacity(1)};
    OSObject *o = args[0] && args[1] && args[2] && args[3] ? evaluate(e, "_DSM", args, 4) : nullptr;
    OSNumber *n = OSDynamicCast(OSNumber, o);
    if (n) *reg = (uint16_t)n->unsigned32BitValue();
    OSSafeReleaseNULL(o);
    for (OSObject *a : args) OSSafeReleaseNULL(a);
    return n != nullptr;
}

struct Controller {
    DWBus bus;
    bool lpss;
    volatile uint8_t *base;
    IOLock *lock;
    DWTiming timing;
};
static uint32_t mmioRead(void *c, uint32_t r) { return *(volatile uint32_t *)(((Controller *)c)->base + r); }
static void mmioWrite(void *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(((Controller *)c)->base + r) = v; }
static void mmioDelay(void *, uint32_t us) { if (us < DW_NAP_US) IODelay(us); else IOSleep(us / 1000); }

static bool transfer(Controller *c, uint8_t address, const uint8_t *w, size_t wn, uint8_t *r, size_t rn,
                     bool patient = false, bool *stuck = nullptr) {
    IOLockLock(c->lock);
    c->bus.patient = patient;
    bool ok = dw_init(&c->bus, address) && dw_transfer(&c->bus, w, wn, r, rn);
    if (stuck) *stuck = c->bus.stuck;
    IOLockUnlock(c->lock);
    return ok;
}
static bool readRegister(Controller *c, uint8_t address, uint16_t reg, uint8_t *out, size_t n) {
    uint8_t w[2] = {(uint8_t)reg, (uint8_t)(reg >> 8)};
    return transfer(c, address, w, 2, out, n);
}

// ---------------------------------------------------------------- a precision touchpad as an Apple trackpad

static uint32_t nowTicks() {            // 100 us
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return (uint32_t)(ns / 100000);
}

class AnathemaTrackpad : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaTrackpad)
public:
    AppleTrackpad mt;
    TouchTrack track = {};
    TouchAssembler assembler;
    uint32_t location;
    uint8_t asked;                          // what feature report 1 was last asked about
    uint32_t refused;                       // reports already said no to, one log line each
    volatile bool on;                       // Apple's driver has switched multitouch on
    volatile bool switched;                 // and that is news to the thread that reads: what was down before is over
    void (*fingers)(IOHIDDevice *pad);      // asks the pad for fingers or for a mouse, as "on" says
    IOHIDDevice *device;                    // the pad, retained: Apple's driver may still ask when it is gone

    void free() override { OSSafeReleaseNULL(device); IOHIDDevice::free(); }

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        *descriptor = IOBufferMemoryDescriptor::withBytes(AppleTrackpad::kDescriptor, sizeof(AppleTrackpad::kDescriptor), kIODirectionOut);
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Apple Inc."); }
    OSString *newProductString() const override { return OSString::withCString("Trackpad"); }
    OSString *newSerialNumberString() const override { return OSString::withCString("Anathema"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(AppleTrackpad::kVendor, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(AppleTrackpad::kProduct, 32); }
    OSNumber *newVersionNumber() const override { return OSNumber::withNumber(0x804, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(location, 32); }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(kHIDPage_GenericDesktop, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(kHIDUsage_GD_Mouse, 32); }

    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options = 0) override {
        const uint8_t id = options & 0xff;
        uint8_t b[2] = {};
        if (!report || report->prepare() != kIOReturnSuccess) return kIOReturnBadArgument;
        const bool whole = report->readBytes(0, b, 2) == 2;
        report->complete();
        if (id == 1 || (id == 2 && type == kIOHIDReportTypeFeature)) {
            if (!whole) return kIOReturnBadArgument;
            if (id == 1) { asked = b[1]; return kIOReturnSuccess; }
            if (on != (b[1] != 0)) {
                on = b[1] != 0;
                switched = true;
                IOLog("AnathemaI2CHID: trackpad: multitouch %s\n", b[1] ? "on" : "off");
                fingers(device);
            }
            return kIOReturnSuccess;
        }
        // click strength and the like: this pad has none of it, and "yes" would be a lie
        const uint32_t bit = 1u << (id & 31);
        if (!(refused & bit)) { refused |= bit; IOLog("AnathemaI2CHID: trackpad: report %u (type %d) refused, no such setting here\n", id, (int)type); }
        return kIOReturnUnsupported;
    }
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType, IOOptionBits options = 0) override {
        const uint8_t id = options & 0xff;
        uint8_t out[AppleTrackpad::kFeatureMax];
        const size_t n = id == 1 ? mt.answer(asked, out) : mt.feature(id, out);
        if (!n || !report) return kIOReturnUnsupported;
        report->writeBytes(0, out, n);
        return kIOReturnSuccess;
    }
    void emit(const AppleTrackpad::Reports &r) {
        for (unsigned i = 0; on && i < r.count; ++i) {
            IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(r.bytes[i], r.length[i], kIODirectionOut);
            if (d) { handleReport(d, kIOHIDReportTypeInput, 0); d->release(); }
        }
    }
    // with multitouch off nobody hears of a lift: without this the finger is there again when it comes back on
    void news() { if (on && switched) { switched = false; reset(); } }
    void feed(const uint8_t *p, size_t n) {
        news();
        if (assembler.take(mt.pad, p, n, nowTicks())) track.take(assembler.frame, tell());
    }
    // it was read, and had nothing new (repeats: only what it said last). Only then may a rest or a lost lift be guessed at:
    // a report that waits behind a late interrupt is no lost one
    void nothing(bool repeats, bool gone) { news(); track.nothing(nowTicks(), repeats, gone, tell()); }
    void reset() { assembler.missing = 0; track.reset(tell()); }
    struct Tell {
        AnathemaTrackpad *to;
        void operator()(const TouchFrame &f) const {
            AppleTrackpad::Reports r;
            to->mt.convert(f, r);
            to->emit(r);
        }
    };
    Tell tell() { return {this}; }
};
OSDefineMetaClassAndStructors(AnathemaTrackpad, IOHIDDevice)

// ---------------------------------------------------------------- one HID device

class AnathemaI2CDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaI2CDevice)
public:
    Controller *controller;
    I2CHIDDescriptor hid;
    IORegistryEntry *node;          // in the ACPI plane
    uint8_t address;
    uint8_t buffer[kMaxInput];
    IOInterruptEventSource *interrupt;      // none: polled
    bool polled;
    bool brought;                           // the last read did
    bool paused;                    // its interrupt is off until it answers again
    BusPause pause;
    InputWatch watch;
    InputRepeat repeat;
    uint64_t lastRead;              // when the last read ended, in absolute time
    uint32_t due;                   // the next read by the clock
    uint32_t reports, empty, bad;   // handed on, "nothing to report", failed or senseless
    char wired[112];                // its interrupt in words
    AnathemaTrackpad *trackpad;     // a precision touchpad's second face
    uint32_t others, askAt;         // reports in a row that were not the pad's fingers, and after how many it is asked again
    uint32_t askedAgain;
    IOLock *mode;                   // for what the pad is asked to be: Apple's driver, waking and the work loop all ask
    bool over;                      // the driver goes: nothing more to the pad
    InputRetry retry;               // an interrupt that was given up, while `polled`
    uint32_t retryMs, since;        // its next try after so long, 0: none before a wake; its reports when it was last found to work
    uint64_t lost, lastNews;        // when it was given up, and when anything last came
    const char *why;
    mutable uint8_t mice[4];        // the report ids of its mice
    mutable unsigned miceCount;
    uint16_t held[4];               // the size of the last report of each, if anything was set in it
    uint64_t answered;              // when it last did
    mutable touch_panel::TouchAgain again;       // a touch screen's fingers, as macOS heard them last

    void free() override { if (mode) IOLockFree(mode); IOHIDDevice::free(); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withCapacity(hid.report_desc_length, kIODirectionOut);
        if (!d) return kIOReturnNoMemory;
        if (!readRegister(controller, address, hid.report_desc_register, (uint8_t *)d->getBytesNoCopy(),
                          hid.report_desc_length)) {
            d->release();
            return kIOReturnIOError;
        }
        size_t n = hid_mouse_only((uint8_t *)d->getBytesNoCopy(), hid.report_desc_length);
        if (n != hid.report_desc_length) d->setLength(n);
        miceCount = hid_mice((const uint8_t *)d->getBytesNoCopy(), n, mice, 4);
        if (IOBufferMemoryDescriptor *copy = IOBufferMemoryDescriptor::withBytes(d->getBytesNoCopy(), n, kIODirectionOut)) {
            touch_panel::touch_again_learn(&again, (uint8_t *)copy->getBytesNoCopy(), n);
            copy->release();
        }
        *descriptor = d;
        return kIOReturnSuccess;
    }
    OSString *newTransportString() const override { return OSString::withCString("I2C"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override { return OSString::withCString("I2C HID Device"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(hid.vendor, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(hid.product, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x49320000u | address, 32); }

    void command(uint8_t value, uint8_t opcode) {
        uint8_t w[4] = {(uint8_t)hid.command_register, (uint8_t)(hid.command_register >> 8), value, opcode};
        transfer(controller, address, w, 4, nullptr, 0);
    }
    void hand(const uint8_t *p, size_t n) {
        if (IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(p, n, kIODirectionOut)) {
            handleReport(d, kIOHIDReportTypeInput, 0);
            d->release();
        }
    }
    void hear(const uint8_t *p, size_t n) {
        for (unsigned k = 0; k < miceCount; k++) {
            if (mice[k] && p[0] != mice[k]) continue;
            uint8_t any = 0;
            for (size_t i = mice[k] ? 1 : 0; i < n; i++) any |= p[i];
            held[k] = any ? (uint16_t)n : 0;
            break;
        }
        hand(p, n);
    }
    // It was reset, does not answer or goes: that a button it held is up nobody else will ever say
    void letGo() {
        for (unsigned k = 0; k < miceCount; k++) {
            if (!held[k]) continue;
            uint8_t none[64] = {mice[k]};
            hand(none, held[k] < sizeof(none) ? held[k] : sizeof(none));
            held[k] = 0;
            repeat.size = 0;                // the same report again presses it again
        }
    }
    void startUp() {
        command(0, 0x08);           // set power: on
        command(0, 0x01);           // reset
        letGo();
        repeat_reset(&repeat);
        IOSleep(100);
        uint8_t ack[2];
        transfer(controller, address, nullptr, 0, ack, 2);
        if (trackpad) {             // it is a mouse again, with nothing on it
            trackpad->reset();
            if (trackpad->on) fingers(this);
        }
    }
    // "on" is read with the lock held, so whoever asks last asks for what holds
    static void fingers(IOHIDDevice *device) {
        AnathemaI2CDevice *d = (AnathemaI2CDevice *)device;
        IOLockLock(d->mode);
        const bool on = !d->over && d->trackpad->on;
        for (unsigned i = 0; i < Touchpad::kSettings && !d->over; i++) {
            uint8_t w[32];
            const size_t n = touchpad_command(&d->trackpad->mt.pad, i, on, d->hid.command_register, d->hid.data_register, w, sizeof(w));
            bool took = !n;
            for (int k = 0; k < 3 && !took; k++) {              // a sleeping pad may refuse the first access and wakes up on it
                if (k) IOSleep(20);
                took = transfer(d->controller, d->address, w, n, nullptr, 0);
            }
            if (!took)
                IOLog("AnathemaI2CHID: %04x:%04x: did not take feature report %u\n", d->hid.vendor, d->hid.product, w[2] & 15);
        }
        IOLockUnlock(d->mode);
    }
    /* beside the pad's own device, a trackpad for Apple's drivers, if it is a precision touchpad */
    void addTrackpad() {
        uint32_t want = 1;
        PE_parse_boot_argn("anpadgesture", &want, sizeof(want));
        const size_t n = hid.report_desc_length;
        uint8_t *d = want ? (uint8_t *)IOMallocData(n) : nullptr;
        if (!d) return;
        Touchpad pad;
        const bool is = readRegister(controller, address, hid.report_desc_register, d, n) && touchpad_parse(d, n, &pad);
        IOFreeData(d, n);
        if (is && !mode) mode = IOLockAlloc();
        AnathemaTrackpad *t = is && mode ? OSTypeAlloc(AnathemaTrackpad) : nullptr;
        if (!t) return;
        t->mt.pad = t->track.pad = pad;
        t->location = 0x49330000u | address;
        t->fingers = fingers;
        t->device = this;
        retain();
        askAt = kOthers;
        trackpad = t;                   // before it is there for Apple's driver
        if (t->init() && t->attach(this)) {
            if (t->start(this)) {
                IOLog("AnathemaI2CHID: %04x:%04x: a touchpad of %u x %u mm, %u fingers a report\n", hid.vendor, hid.product,
                      pad.width / 100, pad.height / 100, pad.slots);
                t->registerService();
                return;
            }
            t->detach(this);
        }
        trackpad = nullptr;
        t->release();
    }
    /* A pad that resets by itself (static, a dip of its power) is a mouse from then on and says so in no other way. The mouse may
     * as well be a stick beside the pad, so it is asked for fingers again more and more rarely until one comes. Not with a
     * button down (the first byte of any mouse report): once it gives fingers nobody would hear of the lift */
    void mouseAgain(int n) {
        others++;
        if (others < askAt || n < 2 || buffer[3]) return;
        others = 0;
        if (askAt < 1u << 20) askAt *= 2;
        askedAgain++;
        trackpad->reset();
        fingers(this);
    }
    /* kInputGiveUp: its interrupt does not work. told: what pause_read says of the answer */
    int poll(InputHow how, int *told) {
        size_t max = hid.max_input_length < kMaxInput ? hid.max_input_length : kMaxInput;
        uint64_t quiet, now;
        clock_get_uptime(&now);
        absolutetime_to_nanoseconds(now - lastRead, &quiet);
        bool stuck = false, ok = transfer(controller, address, nullptr, 0, buffer, max, polled || paused, &stuck);
        int n = ok ? hid_input(buffer, max) : (int)kInputBad;
        *told = pause_read(&pause, n >= 0 ? kBusAnswers : stuck ? kBusStuck : ok ? kBusNonsense : kBusRefuses);
        clock_get_uptime(&lastRead);
        if (!n) empty++; else if (n < 0) bad++;
        if (n >= 0) answered = lastRead;
        absolutetime_to_nanoseconds(lastRead - answered, &now);
        // not at the first refusals: a pad that dozes refuses too, and a drag must not end there
        if (n < 0 && pause.run >= kPauseTries && now > 1000000000ull) letGo();
        int what = input_read(&repeat, polled || paused ? nullptr : &watch, buffer + 2, n, how, quiet / 1000);
        brought = what & kInputPass;
        if (news()) lastNews = lastRead;
        if (brought) {
            reports++;
            const bool touch = trackpad && buffer[2] == trackpad->mt.pad.report;
            if (touch) {
                others = 0;
                askAt = kOthers;
                trackpad->feed(buffer + 2, (size_t)n);
            } else {
                touch_panel::touch_again(&again, buffer + 2, (size_t)n);
                hear(buffer + 2, (size_t)n);
            }
            if (!touch && trackpad && trackpad->on) mouseAgain(n);
        } else if (trackpad && n > 0) {
            if (buffer[2] == trackpad->mt.pad.report) trackpad->nothing(true, false);
        } else if (trackpad) {
            trackpad->nothing(false, n < 0 && pause.run >= kPauseTries);
        }
        return what & kInputGiveUp;
    }
    // it brought something that is not just the last report once more, from a device that gives that at rest too
    bool news() const { return brought && (!repeat.same || repeat.honest); }
    // the time for another try has come, and nobody touches it
    bool retryNow() const {
        if (!polled || !interrupt || retry.on || !retryMs || paused || pause.run || brought) return false;
        uint64_t gone, rest;
        absolutetime_to_nanoseconds(lastRead - lost, &gone);
        absolutetime_to_nanoseconds(lastRead - lastNews, &rest);
        return gone / 1000000 >= retryMs && rest / 1000000 >= kRetryRestMs;
    }
    /* until the next read by the clock */
    uint32_t next() const {
        if (polled || paused) return pause.ms > kPollMs ? pause.ms : (uint32_t)kPollMs;
        if (pause.run && !pause.ms) return kPollMs;
        uint32_t ms = watch_ms(&watch);
        // with a finger down a lost interrupt or a lost lift is felt at once: look more often
        if (trackpad && trackpad->track.down() && ms > kWatchNewMs) ms = kWatchNewMs;
        return pause.ms > ms ? pause.ms : ms;
    }
};
OSDefineMetaClassAndStructors(AnathemaI2CDevice, IOHIDDevice)

// ---------------------------------------------------------------- the controller

class AnathemaI2CHID : public IOService {
    OSDeclareDefaultStructors(AnathemaI2CHID)
    Controller c;
    IOMemoryMap *map;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    AnathemaI2CDevice *devices[kMaxDevices];
    int count;
    bool asleep;
    bool waking;                    // the controller and its devices are to be set up again, by the next poll
    bool gone;                      // no registers there
    bool over;                      // it goes: see quiet
    uint32_t now, slept;            // the timer's own clock, in ms
    IOPCIDevice *pci;
    char stage[200];                // how far start came, for a report
    IORegistryEntry *node;          // the controller in the ACPI plane

    static uint32_t cfgRead(void *d, int r) { return ((IOPCIDevice *)d)->configRead32((UInt8)r); }
    static void cfgWrite(void *d, int r, uint32_t v) { ((IOPCIDevice *)d)->configWrite32((UInt8)r, v); }
    static void cfgWait(void *, uint32_t us) { IOSleep(us / 1000); }

    void enablePCI() {
        UInt8 pm = 0;
        if (pci->findPCICapability(kIOPCICapabilityIDPowerManagement, &pm) && lpss_wake(cfgRead, cfgWrite, cfgWait, pci, pm))
            IOLog("AnathemaI2CHID: %s was asleep (D3)\n", pci->getName());
        pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
        pci->setMemoryEnable(true);
        pci->setBusMasterEnable(true);
    }
    // intel lpss private registers: take the function out of reset
    void leaveReset() {
        if (!c.lpss) return;
        mmioWrite(&c, 0x204, 0);
        IODelay(10);
        mmioWrite(&c, 0x204, 7);
    }

    static bool named(IORegistryEntry *e, const char *const *ids, int n) {
        bool match = false;
        for (int i = 0; i < n && !match; i++) {
            OSString *s = OSString::withCString(ids[i]);
            match = s && e->compareName(s);
            OSSafeReleaseNULL(s);
        }
        return match;
    }

    /* The clock gate in the private registers at 0x800, of Haswell's and Broadwell's LPSS in ACPI mode: OpenBSD's
     * dwiic_acpi opens it on Broadwell, where it can be shut after boot or S3; Linux's LPSS code does so on Haswell
     * too, so here on all four. */
    bool mapRegisters(IOService *provider) {
        if ((pci = OSDynamicCast(IOPCIDevice, provider))) {
            enablePCI();
            map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
            if (!map) return false;
            c.lpss = map->getLength() >= 0x208;
            c.base = (volatile uint8_t *)map->getVirtualAddress();
            leaveReset();
            return true;
        }
        uint32_t phys = 0;
        OSObject *o = evaluate(provider, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            phys = crs_memory32((const uint8_t *)crs->getBytesNoCopy(), crs->getLength());
        OSSafeReleaseNULL(o);
        if (!phys) return false;
        IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(phys, 0x1000, kIODirectionInOut);
        if (!d) return false;
        map = d->map(kIOMapInhibitCache);
        d->release();
        if (!map) return false;
        c.base = (volatile uint8_t *)map->getVirtualAddress();
        static const char *const gated[] = {"INT33C2", "INT33C3", "INT3432", "INT3433"};
        static const char *const lpss[] = {"INT3442", "INT3443", "INT3444", "INT3445", "INT3446", "INT3447"};
        if (named(provider, gated, 4)) mmioWrite(&c, 0x800, 1);
        c.lpss = named(provider, lpss, 6);      // the same private registers as the PCI function's
        leaveReset();
        return true;
    }

    /* Bus timing from the firmware's SSCN and FMCN (high count, low count, SDA hold), as OpenBSD's dwiic_acpi, and
     * standard mode if a device on the bus is no faster than 100 kHz in its _CRS, as Linux does. */
    void readTiming(IORegistryEntry *node, OSIterator *children) {
        static const char *const methods[2] = {"SSCN", "FMCN"};
        uint32_t slowest = 0, nodes = 0;
        for (int i = 0; i < 2; i++) {
            OSObject *o = evaluate(node, methods[i]);
            OSArray *a = OSDynamicCast(OSArray, o);
            OSNumber *n[3] = {};
            for (unsigned k = 0; a && k < 3 && k < a->getCount(); k++) n[k] = OSDynamicCast(OSNumber, a->getObject(k));
            if (n[0] && n[1]) {
                (i ? c.timing.fs_hcnt : c.timing.ss_hcnt) = (uint16_t)n[0]->unsigned32BitValue();
                (i ? c.timing.fs_lcnt : c.timing.ss_lcnt) = (uint16_t)n[1]->unsigned32BitValue();
                if (i && n[2]) c.timing.sda_hold = n[2]->unsigned32BitValue();
            }
            OSSafeReleaseNULL(o);
        }
        while (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, children->getNextObject())) {
            OSObject *o = evaluate(child, "_CRS");
            OSData *crs = OSDynamicCast(OSData, o);
            uint32_t hz = crs ? crs_i2c_speed((const uint8_t *)crs->getBytesNoCopy(), crs->getLength()) : 0;
            if (hz && (!slowest || hz < slowest)) slowest = hz;
            nodes++;
            OSSafeReleaseNULL(o);
        }
        children->reset();
        c.timing.standard = slowest && slowest <= 100000;
        c.bus.timing = &c.timing;
        IOLog("AnathemaI2CHID: %u device%s in ACPI, %s mode%s%s\n", (unsigned)nodes, nodes == 1 ? "" : "s",
              c.timing.standard ? "standard" : "fast", c.timing.ss_hcnt ? ", SSCN" : "", c.timing.fs_hcnt ? ", FMCN" : "");
    }

    void addDevice(IORegistryEntry *child) {
        uint8_t address = 0, raw[30];
        uint16_t reg = 0;
        OSObject *o = evaluate(child, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            address = crs_i2c_address((const uint8_t *)crs->getBytesNoCopy(), crs->getLength());
        OSSafeReleaseNULL(o);
        if (!address || count >= kMaxDevices) return;
        if (!descriptorRegister(child, &reg)) {
            say("%s at 0x%x: no HID descriptor register (_DSM)", child->getName(), address);
            IOLog("AnathemaI2CHID: %s\n", stage);
            return;
        }
        run(child, "_PS0");
        IOSleep(60);
        say("%s at 0x%x, register 0x%x: no HID descriptor", child->getName(), address, reg);
        AnathemaI2CDevice *h = OSTypeAlloc(AnathemaI2CDevice);
        if (!h) return;
        h->controller = &c;
        h->address = address;
        // a sleeping pad may refuse the first access and wakes up on it
        bool read = false;
        for (int i = 0; i < 3 && !read; i++) {
            if (i) IOSleep(20);
            read = readRegister(&c, address, reg, raw, sizeof(raw)) && hid_descriptor(raw, &h->hid);
        }
        if (!read) {
            IOLog("AnathemaI2CHID: no HID descriptor at address 0x%x register 0x%x\n", address, reg);
            h->release();
            return;
        }
        h->startUp();
        if (!h->init()) { h->release(); return; }
        const char *failed = nullptr;
        // 27's IOHIDEventDriver matches this property, which IOHIDInterface takes from the device: without it nothing
        // turns the reports into events
        h->setProperty("HIDDefaultBehavior", "");
        if (!h->attach(this)) failed = "attach";
        else if (!h->start(this)) { h->detach(this); failed = "start (report descriptor)"; }
        if (failed) {
            say("%s at 0x%x: %04x:%04x: %s failed", child->getName(), address, h->hid.vendor, h->hid.product, failed);
            IOLog("AnathemaI2CHID: %04x:%04x at 0x%x: %s failed\n", h->hid.vendor, h->hid.product, address, failed);
            h->release();
            return;
        }
        h->registerService();
        h->addTrackpad();
        devices[count++] = h;
        child->retain();
        h->node = child;
        strlcpy(h->wired, "no interrupt in ACPI", sizeof(h->wired));
        IOService *nub = OSDynamicCast(IOService, child);
        OSArray *specs = nub ? OSDynamicCast(OSArray, nub->getProperty(gIOInterruptSpecifiersKey)) : nullptr;
        if (specs) {
            OSData *spec = OSDynamicCast(OSData, specs->getObject(0));
            const uint32_t *w = spec && spec->getLength() >= 8 ? (const uint32_t *)spec->getBytesNoCopy() : nullptr;
            if (w) snprintf(h->wired, sizeof(h->wired), "irq %u %s %s", (unsigned)w[0], w[1] & 1 ? "level" : "edge",
                            w[1] & 2 ? "low" : "high");
            h->interrupt = IOInterruptEventSource::interruptEventSource(this, raised, nub, 0);
        }
        if (!h->interrupt) h->interrupt = gpioInterrupt(h, child);
        if (h->interrupt && loop->addEventSource(h->interrupt) != kIOReturnSuccess) OSSafeReleaseNULL(h->interrupt);
        if (h->interrupt) h->interrupt->enable(); else h->polled = true;
        IOLog("AnathemaI2CHID: %04x:%04x at 0x%x, %s\n", h->hid.vendor, h->hid.product, address,
              h->interrupt ? "interrupt" : "polled");
    }

    /* a child of @scope in the ACPI plane by its 4-character name (nubs drop the trailing underscores); retained */
    static IORegistryEntry *acpiChild(IORegistryEntry *scope, const char want[4], const IORegistryPlane *plane) {
        IORegistryEntry *found = nullptr;
        OSIterator *it = scope->getChildIterator(plane);
        while (IORegistryEntry *e = it && !found ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) {
            char have[4] = {'_', '_', '_', '_'};
            const char *name = e->getName(plane);
            for (int k = 0; k < 4 && name && name[k]; k++) have[k] = name[k];
            if (!memcmp(have, want, 4)) { e->retain(); found = e; }
        }
        OSSafeReleaseNULL(it);
        return found;
    }

    /* The node a namespace path in a _CRS names: absolute (\_SB.GPIO), with ^ for a parent scope, or relative to
     * the device, a single name searched upwards as ACPI does. Retained, or none. */
    static IORegistryEntry *acpiLookup(IORegistryEntry *device, const char *path) {
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!plane) return nullptr;
        bool search = path[0] != '\\' && path[0] != '^' && !strchr(path, '.');
        IORegistryEntry *at = path[0] == '\\' ? IORegistryEntry::getRegistryRoot() : device;
        if (path[0] == '\\') path++;
        at->retain();
        for (; *path == '^'; path++) {
            IORegistryEntry *up = at->copyParentEntry(plane);
            at->release();
            if (!(at = up)) return nullptr;
        }
        while (*path) {
            char want[4] = {'_', '_', '_', '_'};
            for (int k = 0; k < 4 && *path && *path != '.'; k++) want[k] = *path++;
            if (*path && *path != '.') { at->release(); return nullptr; }       // longer than a name
            if (*path == '.') path++;
            IORegistryEntry *found = acpiChild(at, want, plane);
            while (!found && search) {
                IORegistryEntry *up = at->copyParentEntry(plane);
                if (!up) break;
                at->release();
                at = up;
                found = acpiChild(at, want, plane);
            }
            at->release();
            if (!(at = found)) return nullptr;
        }
        return at;
    }

    /* The interrupt controller the GPIO controller's driver published (InterruptControllerName on it). Waits until
     * matching on that node is over: the controller may start after this one. */
    static const OSSymbol *gpioController(IOService *gpio) {
        for (int ms = 0; ms < 10000; ms += 20) {
            const OSSymbol *name = nullptr;
            if (OSIterator *it = gpio->getClientIterator()) {
                while (OSObject *o = it->getNextObject()) {
                    IOService *s = OSDynamicCast(IOService, o);
                    OSSymbol *n = s && s->metaCast("IOInterruptController") ?
                        OSDynamicCast(OSSymbol, s->getProperty("InterruptControllerName")) : nullptr;
                    if (n) { n->retain(); name = n; break; }
                }
                it->release();
            }
            if (name || ((gpio->getState() & kIOServiceRegisteredState) && !gpio->getBusyState())) return name;
            IOSleep(20);
        }
        return nullptr;
    }

    /* A GpioInt in the device's _CRS, made an ordinary interrupt source of the HID device: its pin and flags are the
     * specifier the GPIO controller's driver reads. None if no driver took that controller. */
    IOInterruptEventSource *gpioInterrupt(AnathemaI2CDevice *h, IORegistryEntry *child) {
        uint16_t pin = 0, flags = 0;
        char path[64];
        OSObject *o = evaluate(child, "_CRS");
        OSData *crs = OSDynamicCast(OSData, o);
        bool has = crs && crs_gpio_int((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &pin, &flags, path,
                                       sizeof(path));
        OSSafeReleaseNULL(o);
        if (!has) return nullptr;
        IORegistryEntry *node = acpiLookup(child, path);
        IOService *gpio = OSDynamicCast(IOService, node);
        const OSSymbol *name = gpio ? gpioController(gpio) : nullptr;
        OSSafeReleaseNULL(node);
        snprintf(h->wired, sizeof(h->wired), "GPIO %u of %s %s %s%s", pin, path, (flags & GPIO_INT_EDGE) ? "edge" : "level",
                 (flags & GPIO_INT_POLARITY) == GPIO_INT_ACTIVE_LOW ? "low" : "high", name ? "" : ", which has no driver");
        if (!name) {
            IOLog("AnathemaI2CHID: GPIO %u of %s has no driver: polled\n", pin, path);
            return nullptr;
        }
        uint32_t spec[2] = {pin, flags};
        OSData *d = OSData::withBytes(spec, sizeof(spec));
        OSArray *specs = d ? OSArray::withObjects((const OSObject **)&d, 1) : nullptr;
        OSArray *names = OSArray::withObjects((const OSObject **)&name, 1);
        if (specs && names) {
            h->setProperty(gIOInterruptSpecifiersKey, specs);
            h->setProperty(gIOInterruptControllersKey, names);
        }
        OSSafeReleaseNULL(d);
        OSSafeReleaseNULL(specs);
        OSSafeReleaseNULL(names);
        IOInterruptEventSource *source = IOInterruptEventSource::interruptEventSource(this, raised, h, 0);
        IOLog("AnathemaI2CHID: %04x:%04x uses GPIO %u of %s (%s, %s)%s\n", h->hid.vendor, h->hid.product, pin, path,
              (flags & GPIO_INT_EDGE) ? "edge" : "level", (flags & GPIO_INT_POLARITY) == GPIO_INT_ACTIVE_LOW ?
              "active low" : "active high", source ? "" : ": could not register it");
        name->release();
        return source;
    }

    /* AnathemaACPIPlatform registers a device's nub before it makes the nubs below it, so this can start before the
     * touchpad's node exists (seen on two of seven boots in QEMU: the bus found empty). The platform publishes the
     * resource "ACPI" once the whole namespace is there. */
    static void waitForNamespace() {
        OSDictionary *m = resourceMatching("ACPI");
        IOService *acpi = m ? waitForMatchingService(m, 10ULL * 1000 * 1000 * 1000) : nullptr;
        if (!acpi) IOLog("AnathemaI2CHID: the ACPI platform did not finish within 10 s\n");
        OSSafeReleaseNULL(acpi);
        OSSafeReleaseNULL(m);
    }

    /* the controller's node in the ACPI plane: the provider itself, or a PCI device's: the child of the PCI root with
     * its _ADR. (Apple's ACPI platform names it in "acpi-path"; AnathemaACPIPlatform sets no such property.) */
    IORegistryEntry *acpiNode(IOService *provider) {
        if (provider->metaCast("IOACPIPlatformDevice")) { provider->retain(); return provider; }
        IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!pci || !plane || pci->getBusNumber()) return nullptr;         // these sit on bus 0
        uint64_t address = (uint64_t)pci->getDeviceNumber() << 16 | pci->getFunctionNumber();
        IORegistryIterator *it = IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively);
        IORegistryEntry *found = nullptr;
        while (IORegistryEntry *e = it && !found ? it->getNextObject() : nullptr) {
            IORegistryEntry *parent = e->copyParentEntry(plane);
            IOACPIPlatformDevice *root = OSDynamicCast(IOACPIPlatformDevice, parent);
            OSString *hid = root ? OSDynamicCast(OSString, root->getProperty("_HID")) : nullptr;
            if (hid && (hid->isEqualTo("PNP0A08") || hid->isEqualTo("PNP0A03"))) {
                // 11th gen Intel and later have _ADR as a method. An HP with Raptor Lake had no such property on the
                // node (found by Knaphixis), so it is asked for then. In QEMU the platform driver sets it from a method too
                OSObject *o = e->getProperty("_ADR") ? nullptr : evaluate(e, "_ADR");
                OSNumber *adr = OSDynamicCast(OSNumber, o ? o : e->getProperty("_ADR"));
                if (adr && adr->unsigned64BitValue() == address) { e->retain(); found = e; }
                OSSafeReleaseNULL(o);
            }
            OSSafeReleaseNULL(parent);
        }
        OSSafeReleaseNULL(it);
        return found;
    }

    /* polled devices every 8 ms, the others now and then to watch their interrupts */
    void poll() {
        if (asleep || over) return; // setPowerState starts the timer again
        if (waking) wake();
        uint32_t next = kWatchMs;
        now += slept;
        for (int i = 0; i < count; i++) {
            AnathemaI2CDevice *d = devices[i];
            if ((int32_t)(now - d->due) >= 0) {
                int told, broken = d->poll(kInputClock, &told);
                if (broken) giveUp(d, "its interrupt does not come");
                if (d->retry.on) tried(d, retry_look(&d->retry, kInputClock, d->news()));
                else if (d->retryNow()) tryAgain(d);
                for (int reads = 1; d->polled && !told && poll_on(d->brought, reads); reads++) d->poll(kInputClock, &told);
                if (gone || d->pause.run >= kPauseTries) lookAtController(d->pause.run);
                if (d->paused && !d->pause.run) { d->paused = false; if (!d->polled || d->retry.on) d->interrupt->enable(); }
                tell(d, told);
                d->due = now + d->next();
            }
            if (d->due - now < next) next = d->due - now;
        }
        timer->setTimeoutMS(slept = next);
    }
    // on the work loop's thread; a device with more to say keeps the line up and this runs again
    static void raised(OSObject *owner, IOInterruptEventSource *source, int) {
        AnathemaI2CHID *self = (AnathemaI2CHID *)owner;
        if (self->asleep || self->over || self->waking) return;
        for (int i = 0; i < self->count; i++) {
            AnathemaI2CDevice *d = self->devices[i];
            if (d->interrupt != source || (d->polled && !d->retry.on) || d->paused) continue;
            int told, broken = d->poll(kInputInterrupt, &told);
            if (broken) self->giveUp(d, "its interrupt does not stop");
            else if (d->pause.ms) self->hold(d);
            else if (d->retry.on) self->tried(d, retry_look(&d->retry, kInputInterrupt, d->news()));
            else if (d->trackpad && d->trackpad->track.down() && (int32_t)(d->due - self->now) > kWatchNewMs)
                self->wakeIn(d, kWatchNewMs);           // a finger came down: next() has it so from the next look on
            self->tell(d, told);
        }
    }
    /* the interrupt asks for reads that fail: a line that stays up would ask again at once, so the clock does from here */
    void hold(AnathemaI2CDevice *d) {
        d->interrupt->disable();
        d->paused = true;
        wakeIn(d, d->pause.ms);
    }
    void wakeIn(AnathemaI2CDevice *d, uint32_t ms) {
        d->due = now + ms;
        if (ms < slept) slept = ms;
        timer->setTimeoutMS(slept);
    }
    void tell(AnathemaI2CDevice *d, int told) {
        if (told & kPauseSay) {
            const char *last = !d->pause.run && d->pause.silences == kPauseSays ? " (the last time this is said, \"AnathemaI2CHID state\" counts on)" : "";
            if (d->pause.run)
                IOLog("AnathemaI2CHID: %04x:%04x does not answer (%s), tried again more and more slowly%s\n", d->hid.vendor,
                      d->hid.product, d->pause.lost ? "bus stuck or senseless answers" : "refuses", last);
            else
                IOLog("AnathemaI2CHID: %04x:%04x answers again%s\n", d->hid.vendor, d->hid.product, last);
        }
        if (told & kPauseSetUp) d->startUp();
    }
    void giveUp(AnathemaI2CDevice *d, const char *reason) {
        d->interrupt->disable();            // not released: this can run in its handler. Switched off here it stays off
        d->polled = true;
        d->why = reason;
        d->retryMs = retry_lost(&d->retry, d->watch.interrupts - d->since);
        d->lost = d->lastRead;
        wakeIn(d, kPollMs);
        report();
        // three tries in a row say it: a line that comes and goes must not fill the log
        if (d->retry.tries <= 3)
            IOLog("AnathemaI2CHID: %04x:%04x: %s, polled from now on, tried again after %u s\n", d->hid.vendor, d->hid.product,
                  reason, (unsigned)(d->retryMs / 1000));
    }
    void tryAgain(AnathemaI2CDevice *d) {
        retry_start(&d->retry);
        d->interrupt->enable();
    }
    void tried(AnathemaI2CDevice *d, RetrySays says) {
        if (says == kRetryGoesOn) return;
        if (says == kRetryFails) {
            d->interrupt->disable();
            d->retryMs = retry_lost(&d->retry, 0);
            d->lost = d->lastRead;
            if (!d->retryMs && d->retry.tries == kRetryMost + 1)
                IOLog("AnathemaI2CHID: %04x:%04x: %s, tried %u times: polled until the next wake or start\n", d->hid.vendor,
                      d->hid.product, d->why, (unsigned)kRetryMost);
            return;
        }
        d->retry.on = d->polled = false;
        d->since = d->watch.interrupts;
        d->watch.late = d->watch.empty = 0;
        report();
        if (d->retry.tries <= 3) IOLog("AnathemaI2CHID: %04x:%04x: its interrupt works again\n", d->hid.vendor, d->hid.product);
    }

    void say(const char *format, ...) __attribute__((format(printf, 2, 3))) {
        va_list a;
        va_start(a, format);
        vsnprintf(stage, sizeof(stage), format, a);
        va_end(a);
    }
    void report() {
        char s[1400];
        size_t n = strlcpy(s, count ? "working" : stage, sizeof(s));
        for (int i = 0; i < count && n < sizeof(s) - 480; i++) {
            AnathemaI2CDevice *d = devices[i];
            // what it does at rest: two looks some seconds apart, hands off, and the counts tell who moves the pointer
            n += snprintf(s + n, sizeof(s) - n, "; %s %04x:%04x at 0x%x, %s%s%s%s, %s, %u reports, %u interrupts, %u repeats "
                          "dropped, %u empty, %u bad, %s, %u not answered (%u timed out) in %u silences, pause %u ms, "
                          "asked for fingers again %u times",
                          d->node->getName(), d->hid.vendor, d->hid.product, d->address, d->wired,
                          d->polled && d->why ? " (" : "", d->polled && d->why ? d->why : "", d->polled && d->why ? ")" : "",
                          d->retry.on ? "polled, its interrupt is tried again" : d->polled ? "polled" : "interrupt", (unsigned)d->reports, (unsigned)d->watch.interrupts,
                          (unsigned)d->repeat.dropped, (unsigned)d->empty, (unsigned)d->bad,
                          d->repeat.honest ? "silent at rest" : d->repeat.dropped ? "repeats at rest" : "at rest not known",
                          (unsigned)d->pause.failed, (unsigned)d->pause.stuck, (unsigned)d->pause.silences,
                          (unsigned)d->pause.ms, (unsigned)d->askedAgain);
        }
        setProperty("AnathemaI2CHID state", s);
        if (IOService *p = getProvider()) p->setProperty("AnathemaI2CHID state", s);
    }
    bool fail() {
        report();
        IOLog("AnathemaI2CHID: %s: %s\n", getProvider() ? getProvider()->getName() : "?", stage);
        return false;
    }

    /* a HID-over-I2C device: its _HID is the maker's, the id of the protocol is among the compatible ones */
    static bool isHID(IORegistryEntry *e) {
        static const char *const ids[] = {"PNP0C50", "ACPI0C50"};
        return e->metaCast("IOACPIPlatformDevice") && named(e, ids, 2);
    }
    static void fired(OSObject *owner, IOTimerEventSource *) { ((AnathemaI2CHID *)owner)->poll(); }

    /* Nothing reads from here on. On the work loop: a read under way ends first, else it would switch the interrupt or the
     * timer on again behind this */
    void quiet() {
        loop->runAction([](OSObject *me, void *, void *, void *, void *) -> IOReturn {
            AnathemaI2CHID *self = (AnathemaI2CHID *)me;
            self->asleep = true;
            for (int i = 0; i < self->count; i++)
                if (self->devices[i]->interrupt && (!self->devices[i]->polled || self->devices[i]->retry.on)) self->devices[i]->interrupt->disable();
            self->timer->cancelTimeout();
            for (int i = 0; self->over && i < self->count; i++) {       // after a sleep startUp does it
                self->devices[i]->letGo();
                if (self->devices[i]->trackpad) self->devices[i]->trackpad->reset();
            }
            return kIOReturnSuccess;
        }, this);
    }
    /* No device answers without its controller: that lost its power, or came back late. It is switched on again after 4 s, 8 s,
     * 16 s ..., and once it is there everything is set up as after a reset */
    void lookAtController(uint32_t run) {
        bool there = mmioRead(&c, DW_COMP_TYPE) == DW_MAGIC;
        if (!there) {
            gone = true;
            if (run < 64 || (run & (run - 1))) return;
            there = powerUp();
        } else if (gone) {
            powerUp();
        }
        if (!gone || !there) return;
        gone = false;
        for (int i = 0; i < count; i++) devices[i]->startUp();
    }
    bool powerUp() {
        run(node, "_PS0");
        if (pci) enablePCI();
        leaveReset();
        return mmioRead(&c, DW_COMP_TYPE) == DW_MAGIC;
    }
    void wake() {
        const bool back = powerUp();
        gone = !back;
        for (int i = 0; i < count; i++) run(devices[i]->node, "_PS0");
        IOSleep(60);
        for (int i = 0; i < count; i++) {
            AnathemaI2CDevice *d = devices[i];
            d->startUp();
            d->paused = false;              // a new start for one that did not answer
            d->pause.run = d->pause.ms = 0;
            d->due = now;
            if (d->polled && d->interrupt) tryAgain(d);     // the line was set up anew as well
            else if (d->interrupt) d->interrupt->enable();
        }
        waking = false;
        slept = 0;
        IOLog("AnathemaI2CHID: wake: controller %s, %d device%s set up again\n", back ? "back" : "NOT back", count,
              count == 1 ? "" : "s");
    }

public:
    bool serializeProperties(OSSerialize *s) const override {      // the counts as they are now
        if (count) const_cast<AnathemaI2CHID *>(this)->report();
        return IOService::serializeProperties(s);
    }
    bool start(IOService *provider) override {
        waitForNamespace();
        if (!IOService::start(provider)) return false;
        node = acpiNode(provider);
        const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
        if (!node || !plane) { say("this controller is not in ACPI"); return fail(); }
        // nothing of the hardware is touched before this
        unsigned pads = 0;
        OSIterator *it = node->getChildIterator(plane);
        while (IORegistryEntry *e = it ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) pads += isHID(e);
        if (!pads) { OSSafeReleaseNULL(it); say("%s: no HID device in ACPI, left alone", node->getName()); return fail(); }
        it->reset();
        run(node, "_PS0");
        c.bus = {mmioRead, mmioWrite, mmioDelay, &c};
        c.lock = IOLockAlloc();
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        say("%s: its registers can't be mapped", node->getName());
        bool ready = c.lock && timer && loop->addEventSource(timer) == kIOReturnSuccess && mapRegisters(provider);
        uint32_t type = ready ? mmioRead(&c, DW_COMP_TYPE) : 0;
        if (ready && type != DW_MAGIC) say("%s: no DesignWare controller there, it reads 0x%08x", node->getName(), (unsigned)type);
        if (type == DW_MAGIC) {
            readTiming(node, it);
            say("%s: %u HID device%s in ACPI, none with an address on this bus", node->getName(), pads, pads == 1 ? "" : "s");
            while (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, it->getNextObject()))
                if (isHID(child)) addDevice(child);
        }
        OSSafeReleaseNULL(it);
        if (!count) return fail();
        report();
        timer->setTimeoutMS(kPollMs);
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

    /* Before the devices above are stopped, so that no report reaches one that is */
    bool willTerminate(IOService *provider, IOOptionBits options) override {
        over = true;
        if (timer) quiet();
        for (int i = 0; i < count; i++) {
            AnathemaI2CDevice *d = devices[i];
            if (d->mode) IOLockLock(d->mode);
            d->over = true;                 // Apple's driver switches the pad off as it goes, maybe after us
            if (d->mode) IOLockUnlock(d->mode);
        }
        return IOService::willTerminate(provider, options);
    }
    void stop(IOService *provider) override {
        PMstop();
        IOService::stop(provider);
    }
    void detach(IOService *provider) override {
        IOService::detach(provider);
        anaPCIAgain(this, provider);        // else every second load by hand finds no Intel controller
    }
    // here and not in stop: a start that failed comes only here, and until now somebody may read the counts
    void free() override {
        for (int i = 0; i < count; i++) {
            AnathemaI2CDevice *d = devices[i];
            if (d->interrupt) loop->removeEventSource(d->interrupt);
            OSSafeReleaseNULL(d->interrupt);
            OSSafeReleaseNULL(d->trackpad);
            OSSafeReleaseNULL(d->node);
            d->release();
        }
        if (timer) {
            timer->cancelTimeout();
            loop->removeEventSource(timer);
        }
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(loop);
        OSSafeReleaseNULL(node);
        OSSafeReleaseNULL(map);
        if (c.lock) IOLockFree(c.lock);
        IOService::free();
    }

    /* a system sleep takes the power of the controller and of what is on its bus */
    IOReturn setPowerState(unsigned long state, IOService *) override {
        if (over) return IOPMAckImplied;
        if (!state) { quiet(); return IOPMAckImplied; }
        loop->runAction([](OSObject *me, void *, void *, void *, void *) -> IOReturn {
            AnathemaI2CHID *self = (AnathemaI2CHID *)me;
            if (self->over || !self->asleep) return kIOReturnSuccess;
            self->asleep = false;
            self->waking = true;            // not here: a bus that hangs would hold up the whole wake
            self->timer->setTimeoutMS(1);
            return kIOReturnSuccess;
        }, this);
        return IOPMAckImplied;
    }
};
OSDefineMetaClassAndStructors(AnathemaI2CHID, IOService)
