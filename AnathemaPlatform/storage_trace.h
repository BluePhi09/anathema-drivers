#pragma once
// Opt-in, read-only boot diagnostics. No I/O submission, matching override,
// storage property writes, published resource, hook, or kernel patch.
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>

class AnathemaStorageTrace : public IOService {
    OSDeclareDefaultStructors(AnathemaStorageTrace)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    unsigned tick = 0, seen = 0;
    uint64_t startMS = 0, previousMS = 0;
    uint64_t lastReads = 0, lastTotal = 0, lastID = 0, lastSampleMS = 0;
    unsigned batches = 0, lastMedia = 0, lastUAS = ~0u;
    static uint64_t nowMS() {
        uint64_t t, ns;
        clock_get_uptime(&t);
        absolutetime_to_nanoseconds(t, &ns);
        return ns / 1000000;
    }

    struct Binding {
        unsigned devices = 0, bot = 0, uas = 0, other = 0, nubs = 0, botDriver = 0, uasDriver = 0;
        bool same(const Binding &b) const {
            return devices == b.devices && bot == b.bot && uas == b.uas && other == b.other &&
                   nubs == b.nubs && botDriver == b.botDriver && uasDriver == b.uasDriver;
        }
    } priorBinding;

    static unsigned property(IORegistryEntry *e, const char *key) {
        auto object = e->copyProperty(key);
        auto number = OSDynamicCast(OSNumber, object);
        const auto value = number ? number->unsigned32BitValue() : ~0u;
        OSSafeReleaseNULL(object);
        return value;
    }
    static bool usbOrigin(IORegistryEntry *entry, bool *target = nullptr) {
        if (target) *target = false;
        if (!entry) return false;
        entry->retain();
        bool usb = false;
        for (unsigned depth = 0; entry && depth < 24; ++depth) {
            if (entry->metaCast("IOUSBHostDevice")) {
                usb = true;
                if (target) {
                    const unsigned vid = property(entry, "idVendor"), pid = property(entry, "idProduct");
                    // Only this Seagate model and the synthetic QEMU reference devices.
                    *target = (vid == 0x0bc2 && pid == 0x231a) || vid == 0x46f4;
                }
                break;
            }
            auto parents = entry->getParentIterator(gIOServicePlane);
            auto parent = parents ? OSDynamicCast(IORegistryEntry, parents->getNextObject()) : nullptr;
            if (parent) parent->retain();
            OSSafeReleaseNULL(parents);
            entry->release();
            entry = parent;
        }
        OSSafeReleaseNULL(entry);
        return usb;
    }
    void inspectBinding(IORegistryEntry *e, Binding &binding) {
        const bool device = e->metaCast("IOUSBHostDevice") != nullptr;
        const bool interface = e->metaCast("IOUSBHostInterface") != nullptr;
        const bool nub = e->metaCast("IOUSBMassStorageDriverNub") != nullptr;
        const bool bot = e->metaCast("IOUSBMassStorageDriver") != nullptr;
        const bool uas = e->metaCast("IOUSBMassStorageUASDriver") != nullptr;
        if (!device && !interface && !nub && !bot && !uas) return;
        bool target;
        if (!usbOrigin(e, &target) || !target) return;
        if (device) ++binding.devices;
        if (interface && property(e, "bInterfaceClass") == 8) {
            const unsigned protocol = property(e, "bInterfaceProtocol");
            if (protocol == 0x50) ++binding.bot;
            else if (protocol == 0x62) ++binding.uas;
            else ++binding.other;
        }
        if (nub) ++binding.nubs;
        if (bot && !uas) ++binding.botDriver;
        if (uas) {
            ++binding.uasDriver;
            auto obj = e->copyProperty("UAS Debug Data");
            auto data = OSDynamicCast(OSDictionary, obj);
            auto count = data ? OSDynamicCast(OSNumber, data->getObject("Outstanding Commands Count")) : nullptr;
            const unsigned active = count ? count->unsigned32BitValue() : ~0u;
            if (active != lastUAS || !priorBinding.uasDriver) {
                IOLog("ANST uas at_ms=%llu valid=%u outstanding=%u\n",
                      (unsigned long long)(nowMS() - startMS), count ? 1u : 0u, count ? active : 0u);
                lastUAS = active;
            }
            OSSafeReleaseNULL(obj);
        }
    }
    static uint64_t counter(OSDictionary *dict, const char *name) {
        auto n = OSDynamicCast(OSNumber, dict->getObject(name));
        return n ? n->unsigned64BitValue() : 0;
    }
    static void fired(OSObject *owner, IOTimerEventSource *source) {
        auto self = static_cast<AnathemaStorageTrace *>(owner);
        self->sample();
        ++self->tick;
        if (self->previousMS < 285000 && self->tick < 1200)
            source->setTimeoutMS(self->seen == 15 ? 3000 : 500);
        else
            IOLog("ANST done\n");
    }
    void sample() {
        unsigned usbDisk = 0, counters = 0, allDisk = 0, apfs = 0, media = 0;
        Binding binding;
        uint64_t ops = 0, bytes = 0, errors = 0, retries = 0;
        auto it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);
        if (it) {
            for (unsigned scanned = 0; scanned < 4096; ++scanned) {
                auto e = it->getNextObject();
                if (!e) break;
                inspectBinding(e, binding);
                if (e->metaCast("AppleAPFSVolume")) ++apfs;
                if (e->metaCast("IOMedia")) {
                    bool selected;
                    if (usbOrigin(e, &selected) && selected) ++media;
                }
                if (!e->metaCast("IOBlockStorageDriver")) continue;
                ++allDisk;
                bool target;
                if (!usbOrigin(e, &target) || !target) continue;
                ++usbDisk;
                auto object = e->copyProperty(kIOBlockStorageDriverStatisticsKey);
                if (auto stats = OSDynamicCast(OSDictionary, object)) {
                    ++counters;
                    const auto reads = counter(stats, kIOBlockStorageDriverStatisticsReadsKey);
                    const auto total = counter(stats, kIOBlockStorageDriverStatisticsTotalReadTimeKey);
                    const auto id = e->getRegistryEntryID();
                    const auto sampled = nowMS() - startMS;
                    // Keep batch deltas on the first target only. Other target
                    // disks still contribute to the aggregate counters below.
                    if (!lastID) lastID = id;
                    if (id == lastID && (reads < lastReads || total < lastTotal)) {
                        lastReads = lastTotal = lastSampleMS = 0;
                    }
                    // Aggregate service time only. A single completed operation
                    // gives its own duration, never a USB submission timestamp.
                    if (id == lastID && reads > lastReads && batches < 32 && !(seen & 8)) {
                        IOLog("ANST batch from_ms=%llu to_ms=%llu n=%llu service_ns=%llu\n",
                              (unsigned long long)lastSampleMS, (unsigned long long)sampled,
                              (unsigned long long)(reads - lastReads), (unsigned long long)(total - lastTotal));
                        ++batches;
                    }
                    if (id == lastID) {
                        lastReads = reads;
                        lastTotal = total;
                        lastSampleMS = sampled;
                    }
                    if (reads && !(seen & 2)) {
                        IOLog("ANST first-batch reads=%llu total_ns=%llu at_ms=%llu\n",
                              (unsigned long long)reads, (unsigned long long)total,
                              (unsigned long long)(nowMS() - startMS));
                    }
                    ops += counter(stats, kIOBlockStorageDriverStatisticsReadsKey);
                    bytes += counter(stats, kIOBlockStorageDriverStatisticsBytesReadKey);
                    errors += counter(stats, kIOBlockStorageDriverStatisticsReadErrorsKey);
                    retries += counter(stats, kIOBlockStorageDriverStatisticsReadRetriesKey);
                }
                OSSafeReleaseNULL(object);
            }
            it->release();
        }
        auto resources = IOService::getResourceService();
        auto root = resources ? resources->copyProperty("boot-uuid-media") : nullptr;
        const auto ms = nowMS() - startMS;
        if (media != lastMedia) {
            IOLog("ANST target-media at_ms=%llu count=%u\n", (unsigned long long)ms, media);
            lastMedia = media;
        }
        const unsigned flags = (usbDisk ? 1 : 0) | (ops ? 2 : 0) | (apfs ? 4 : 0) | (root ? 8 : 0);
        if (flags & ~seen) {
            IOLog("ANST first mask=%u from_ms=%llu to_ms=%llu disk=%u reads=%llu apfs=%u root=%u\n",
                  flags & ~seen, (unsigned long long)previousMS, (unsigned long long)ms,
                  usbDisk, (unsigned long long)ops, apfs, root ? 1u : 0u);
            seen |= flags;
        }
        previousMS = ms;
        if (tick % 6 == 0 || (ops < 10 && ops > 0 && tick < 12))
            IOLog("ANST t=%us disks=%u usb=%u stats=%u read=%llu bytes=%llu err=%llu retry=%llu apfs=%u root=%u\n",
              (unsigned)(ms / 1000), allDisk, usbDisk, counters, (unsigned long long)ops, (unsigned long long)bytes,
              (unsigned long long)errors, (unsigned long long)retries, apfs, root ? 1u : 0u);
        OSSafeReleaseNULL(root);
        if (!binding.same(priorBinding) || tick % 30 == 0) {
            IOLog("ANST bind t=%us dev=%u if50=%u if62=%u other=%u nub=%u bot=%u uas=%u\n",
                  (unsigned)(ms / 1000), binding.devices, binding.bot, binding.uas, binding.other,
                  binding.nubs, binding.botDriver, binding.uasDriver);
            priorBinding = binding;
        }
    }
    void releaseTimer() {
        if (timer) {
            timer->cancelTimeout();
            if (loop) loop->removeEventSource(timer);
        }
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(loop);
    }

public:
    bool start(IOService *provider) override {
        unsigned enabled = 0;
        if (!PE_parse_boot_argn("anstoretrace", &enabled, sizeof(enabled)) || enabled != 1)
            return false;
        if (!IOService::start(provider))
            return false;
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) {
            releaseTimer();
            IOService::stop(provider);
            return false;
        }
        startMS = nowMS();
        IOLog("ANST enabled: target USB reads and global APFS/root, 500ms until published\n");
        timer->setTimeoutMS(100);
        return true;
    }
    void stop(IOService *provider) override {
        releaseTimer();
        IOService::stop(provider);
    }
};
OSDefineMetaClassAndStructors(AnathemaStorageTrace, IOService)
