// SPDX-License-Identifier: MIT
// SD card slots behind a standard SD host controller (PCI class 08/05) or one of Realtek's PCI Express readers. src/sdhc.cpp and
// src/rtsx.cpp drive the controllers and src/sdcard.cpp the card, all from OpenBSD; here is what macOS needs: a disk without a medium per slot, one thread per slot that alone
// touches the slot's registers, sleep, shutdown and removal.
//
// Nothing is written to a card unless macOS hands us a write. An unknown or broken card is left without power.
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <kern/thread.h>
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"
#include "src/pci_kept.h"
#include "../shared/pci_again.h"
#include "../shared/pci_d3.h"
#include "../shared/pci_quiet.h"
#include "src/rtsx.h"
#include "src/sdhc.h"
#include "src/witness.h"

#define LOG(fmt, ...) IOLog("AnathemaSD: " fmt "\n", ##__VA_ARGS__)

struct sd_os {
    IOPCIDevice *pci;
    volatile uint8_t *regs;
    IOLock *lock;
    bool woken;                 // by the interrupt, a request or the controller; under `lock`
    uint32_t misses;            // waits in a row that no interrupt ended
    uint32_t irqs, waits, late; // for ioreg: interrupts of ours, waits for one while working, those that ran out
    uint64_t waited;            // microseconds in them
    volatile uint64_t hurry;    // sleep, shutdown or removal waits for the slot: from here on no command starts and no wait goes on; 0 = never
};

uint32_t sdRead(sd_os *os, uint32_t reg, int n) {
    volatile uint8_t *p = os->regs + reg;
    return n == 1 ? *p : n == 2 ? *(volatile uint16_t *)p : *(volatile uint32_t *)p;
}
void sdWrite(sd_os *os, uint32_t reg, int n, uint32_t v) {
    volatile uint8_t *p = os->regs + reg;
    if (n == 1) *p = (uint8_t)v; else if (n == 2) *(volatile uint16_t *)p = (uint16_t)v; else *(volatile uint32_t *)p = v;
}
uint32_t sdCfgRead(sd_os *os, uint32_t reg, int n) { return n == 1 ? os->pci->extendedConfigRead8(reg) : os->pci->extendedConfigRead32(reg); }
void sdCfgWrite(sd_os *os, uint32_t reg, int n, uint32_t v) {
    if (n == 1) os->pci->extendedConfigWrite8(reg, (uint8_t)v); else os->pci->extendedConfigWrite32(reg, v);
}
void sdDelay(uint32_t us) { IODelay(us); }
void sdSleep(uint32_t ms) { IOSleep(ms); }
bool sdHurry(sd_os *os) { uint64_t h = os->hurry; return h && sdNow() > h; }
uint64_t sdNow() { uint64_t t, ns; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns); return ns / 1000; }
void sdLog(const char *fmt, ...) {
    char s[160];
    va_list a;
    va_start(a, fmt); vsnprintf(s, sizeof(s), fmt, a); va_end(a);
    LOG("%s", s);
}
void sdWaitIrq(sd_os *os, uint32_t ms) {
    // Interrupts that never come (some laptops route them wrongly) would cost 10 ms a step: look every millisecond then.
    if (ms == 10 && os->misses > 16) ms = 1;
    uint64_t t0 = sdNow();
    AbsoluteTime end;
    clock_interval_to_deadline(ms, kMillisecondScale, &end);
    IOLockLock(os->lock);
    bool late = !os->woken && IOLockSleepDeadline(os->lock, &os->woken, end, THREAD_UNINT) == THREAD_TIMED_OUT;
    os->woken = false;
    if (ms <= 10) {                                     // the long ones are for a card to come
        os->misses = late ? os->misses + 1 : 0;
        os->waits++; os->late += late; os->waited += sdNow() - t0;
    }
    IOLockUnlock(os->lock);
}

// macOS gives setPowerState() 10 seconds at most. A card that doesn't answer costs up to 30 for one transfer with all its second
// tries: so long for what is running, then for the blocks read before sleep.
#define HURRY_REQUEST   6000000
#define HURRY_WITNESS   1500000

struct SDRequest {
    SDRequest *next;
    IOMemoryDescriptor *buffer;
    uint64_t block, count;
    IOStorageCompletion completion;
};

class AnathemaSDSlot : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(AnathemaSDSlot)
public:
    // the controller's side
    bool setUp(IOPCIDevice *pci, IOMemoryMap *map, uint32_t flags, const RTSXChip *reader, int number);
    bool run();
    bool interrupted();                                 // primary interrupt: only masks and says whether it was ours
    void wake();
    void pause(bool sleep, bool d3);                    // returns with the slot quiet: no power, no transfer; requests wait
    void resume();
    void end();                                         // the thread is gone when this returns
    void free() override;
    bool serializeProperties(OSSerialize *s) const override;

    // the disk
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes, IOStorageCompletion *completion) override;
    IOReturn doEjectMedia() override;
    IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
    UInt32   doGetFormatCapacities(UInt64 *capacities, UInt32 max) const override {
        if (capacities && max) *capacities = blocks * SDCARD_BLOCK;
        return 1;
    }
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override { return dead ? kIOReturnNotAttached : kIOReturnSuccess; }  // a write is answered when the card has it
    char *getVendorString() override { return (char *)"Built-in"; }
    char *getProductString() override { return (char *)"SD Card Reader"; }
    char *getRevisionString() override { return (char *)"1.0"; }
    char *getAdditionalDeviceInfoString() override { return (char *)""; }
    IOReturn reportBlockSize(UInt64 *size) override { *size = SDCARD_BLOCK; return kIOReturnSuccess; }
    IOReturn reportEjectability(bool *yes) override { *yes = true; return kIOReturnSuccess; }
    IOReturn reportRemovability(bool *yes) override { *yes = true; return kIOReturnSuccess; }
    IOReturn reportMaxValidBlock(UInt64 *max) override {
        if (!online || !blocks) return kIOReturnNoMedia;
        *max = blocks - 1;
        return kIOReturnSuccess;
    }
    IOReturn reportMediaState(bool *present, bool *changed) override { *present = online; if (changed) *changed = false; return kIOReturnSuccess; }
    IOReturn reportWriteProtection(bool *yes) override { *yes = readOnly; return kIOReturnSuccess; }
    IOReturn getWriteCacheState(bool *on) override { *on = false; return kIOReturnSuccess; }
    IOReturn setWriteCacheState(bool) override { return kIOReturnUnsupported; }

private:
    static void entry(void *self, wait_result_t) { ((AnathemaSDSlot *)self)->loop(); }
    void loop();
    void look();
    void goOnline();
    void goOffline(const char *why);
    void afterSleep();
    bool serve(SDRequest *r);
    void configBack();

    sd_os os;
    SDHost *host;                                       // one of the next two
    SDHCHost sdhc;
    RTSXHost rtsx;
    SDCard card;
    SDAlive alive;                                      // the controller
    SDFlap flap;                                       // a card that comes and goes
    SDRetry again;                                      // a card that failed
    AnaPCIKept kept;
    uint32_t pciFlags;                                  // SDHC_F_...
    bool standard;                                      // no Realtek chip
    SDWitness *witness;                                 // was the card written elsewhere while we slept?
    IOMemoryMap *map;
    IOBufferMemoryDescriptor *memory;
    int number;
    uint64_t blocks;
    SDRequest *first, *last;                            // under os.lock, like the next two lines
    bool stopping() const { return wantPause || wantEnd; }
    bool wantPause, forSleep, forD3, paused, wantEnd, ended, running, registered;
    bool ejectWanted;
    uint32_t witnessed, takeTime, checkTime, changedAsleep;     // for ioreg: blocks, microseconds before and after sleep, cards written elsewhere
    uint64_t busy, moved;                               // for ioreg: microseconds in transfers, bytes
    volatile bool online, readOnly, dead;
    bool ejected, failed;                               // the thread's own
};
OSDefineMetaClassAndStructors(AnathemaSDSlot, IOBlockStorageDevice)

bool AnathemaSDSlot::setUp(IOPCIDevice *pci, IOMemoryMap *m, uint32_t flags, const RTSXChip *reader, int n) {
    if (!IOBlockStorageDevice::init(NULL)) return false;
    map = m; map->retain();
    number = n;
    os.pci = pci;
    os.regs = (volatile uint8_t *)map->getVirtualAddress();
    os.lock = IOLockAlloc();
    memory = anaDmaBelow(ANA_DMA_4G, SDCARD_CHUNK + PAGE_SIZE);
    witness = (SDWitness *)IOMalloc(sizeof(*witness));
    if (!os.lock || !memory || !witness) return false;
    witness->forget();
    uint64_t pa = memory->getPhysicalAddress();
    uint8_t *va = (uint8_t *)memory->getBytesNoCopy();
    if (!anaDmaIsBelow(ANA_DMA_4G, pa, SDCARD_CHUNK + PAGE_SIZE)) {
        LOG("slot %d: no memory below 4 GB%s", n, reader ? "" : ", copying by hand");
        if (reader) return false;                       // Realtek's chips have no other way
        flags |= SDHC_F_NODMA;
    }
    // The page after the data is for the controller's own list.
    uint32_t *list = (uint32_t *)(va + SDCARD_CHUNK);
    if (reader) { rtsx.init(&os, reader->flags, va, pa, list, pa + SDCARD_CHUNK); host = &rtsx; }
    else { sdhc.init(&os, flags, va, pa, list, pa + SDCARD_CHUNK); host = &sdhc; }
    card.init(host);
    alive.init();
    flap.init();
    again.init();
    pciFlags = flags; standard = !reader;
    if (host->attach() || host->start()) return false;
    if (reader) LOG("slot %d: Realtek %s", n, reader->name);
    else LOG("slot %d: version %u, capabilities 0x%08x, base clock %u MHz, %s", n, sdhc.version() + 1, sdhc.caps(), sdhc.baseKHz() / 1000,
             sdhc.usesDMA() ? "ADMA2" : "no DMA");

    OSDictionary *d = OSDictionary::withCapacity(2);
    const OSSymbol *sd = OSSymbol::withCString(kIOPropertyPhysicalInterconnectTypeSecureDigital), *in = OSSymbol::withCString(kIOPropertyInternalKey);
    if (d && sd && in) {
        d->setObject(kIOPropertyPhysicalInterconnectTypeKey, sd);
        d->setObject(kIOPropertyPhysicalInterconnectLocationKey, in);
        setProperty(kIOPropertyProtocolCharacteristicsKey, d);
    }
    OSSafeReleaseNULL(d); OSSafeReleaseNULL(sd); OSSafeReleaseNULL(in);
    if ((d = OSDictionary::withCapacity(3))) {
        OSString *s;
        if ((s = OSString::withCString(getVendorString()))) { d->setObject(kIOPropertyVendorNameKey, s); s->release(); }
        if ((s = OSString::withCString(getProductString()))) { d->setObject(kIOPropertyProductNameKey, s); s->release(); }
        if ((s = OSString::withCString(getRevisionString()))) { d->setObject(kIOPropertyProductRevisionLevelKey, s); s->release(); }
        setProperty(kIOPropertyDeviceCharacteristicsKey, d);
        d->release();
    }
    setProperty("IOMaximumBlockCountRead", 2048, 64);
    setProperty("IOMaximumBlockCountWrite", 2048, 64);
    return true;
}

bool AnathemaSDSlot::run() {
    thread_t t;
    retain();                                           // the thread's
    anaPCIKeep(os.pci, &kept);
    running = true;                                     // before the thread can look at it
    if (kernel_thread_start(entry, this, &t) != KERN_SUCCESS) { running = false; release(); return false; }
    thread_deallocate(t);
    return true;
}

bool AnathemaSDSlot::interrupted() {
    if (!host->interrupted()) return false;             // the thread asks for the next one itself
    os.irqs++;
    return true;
}

void AnathemaSDSlot::wake() {
    IOLockLock(os.lock);
    os.woken = true;
    IOLockWakeup(os.lock, &os.woken, true);
    IOLockUnlock(os.lock);
}

void AnathemaSDSlot::pause(bool sleep, bool d3) {
    IOLockLock(os.lock);
    if (running && !wantEnd) {
        forSleep = sleep;
        forD3 = d3;
        wantPause = true;
        os.hurry = sdNow() + HURRY_REQUEST;
        os.woken = true;
        IOLockWakeup(os.lock, &os.woken, true);
        while (!paused && !ended) IOLockSleep(os.lock, &paused, THREAD_UNINT);
    }
    IOLockUnlock(os.lock);
}

void AnathemaSDSlot::resume() {
    IOLockLock(os.lock);
    wantPause = false;
    IOLockWakeup(os.lock, &wantPause, false);
    IOLockUnlock(os.lock);
}

void AnathemaSDSlot::end() {
    if (!os.lock) return;
    dead = true;
    IOLockLock(os.lock);
    wantEnd = true;
    wantPause = false;
    os.hurry = sdNow() + HURRY_REQUEST;
    os.woken = true;
    IOLockWakeup(os.lock, &os.woken, true);
    IOLockWakeup(os.lock, &wantPause, false);
    while (running && !ended) IOLockSleep(os.lock, &paused, THREAD_UNINT);
    IOLockUnlock(os.lock);
}

void AnathemaSDSlot::free() {
    if (witness) { IOFree(witness, sizeof(*witness)); witness = NULL; }
    OSSafeReleaseNULL(memory);
    OSSafeReleaseNULL(map);
    if (os.lock) { IOLockFree(os.lock); os.lock = NULL; }
    IOBlockStorageDevice::free();
}

bool AnathemaSDSlot::serializeProperties(OSSerialize *s) const {
    AnathemaSDSlot *me = const_cast<AnathemaSDSlot *>(this);
    me->setProperty("Interrupts", os.irqs, 32);
    me->setProperty("Waits", os.waits, 32);
    me->setProperty("Waits Without Interrupt", os.late, 32);
    me->setProperty("Wait Time (us)", os.waited, 64);
    me->setProperty("Transfer Time (us)", busy, 64);
    me->setProperty("Bytes Moved", moved, 64);
    me->setProperty("Retries", card.retries(), 32);
    me->setProperty("Sleep Check Blocks", witnessed, 32);
    me->setProperty("Sleep Check Before (us)", takeTime, 32);
    me->setProperty("Sleep Check After (us)", checkTime, 32);
    me->setProperty("Changed Asleep", changedAsleep, 32);
    return IOBlockStorageDevice::serializeProperties(s);
}

void AnathemaSDSlot::loop() {
    bool inD3 = false;                                  // unloaded in the middle of a sleep
    IOLockLock(os.lock);
    while (!wantEnd) {
        if (wantPause) {
            bool sleep = forSleep;
            IOLockUnlock(os.lock);
            anaPCIKeep(os.pci, &kept);
            if (sleep && online) {
                uint64_t t0 = sdNow();
                os.hurry = t0 + HURRY_WITNESS;
                int e = witness->take(&card, host, 1000);
                takeTime = (uint32_t)(sdNow() - t0); witnessed = witness->blocks();
                if (e) LOG("slot %d: can't read the card before sleep (%d)", number, e);
            }
            host->quiet();
            IOLockLock(os.lock);
            paused = true;
            IOLockWakeup(os.lock, &paused, false);
            while (wantPause) IOLockSleep(os.lock, &wantPause, THREAD_UNINT);
            paused = false;
            if (wantEnd) { inD3 = forD3; break; }
            os.hurry = 0;
            IOLockUnlock(os.lock);
            afterSleep();
            IOLockLock(os.lock);
            continue;
        }
        SDRequest *r = first;
        if (r) { first = r->next; if (!first) last = NULL; }
        bool eject = !r && ejectWanted;
        if (eject) ejectWanted = false;
        IOLockUnlock(os.lock);
        // As long as macOS has more requests nobody would look, and each would wait for a controller that isn't there any more.
        if (r) { if (!serve(r)) look(); }
        else if (eject) {
            online = false; ejected = true;
            card.forget();
            host->power(false);
        } else {
            look();
            // First the card, then the disk: a card that is in at the start is there from the beginning.
            // Not when the driver was unloaded while the card was being found: the slot is out of the registry then.
            if (!registered && !stopping() && !isInactive()) { registered = true; registerService(); }
            host->idleWait(500);                         // cards are also found when the interrupt isn't
        }
        IOLockLock(os.lock);
    }
    IOLockUnlock(os.lock);
    if (!inD3) host->quiet();                           // in D3 it is quiet already, and no register answers
    online = false;
    for (;;) {
        IOLockLock(os.lock);
        SDRequest *r = first;
        if (r) first = r->next; else { last = NULL; ended = true; IOLockWakeup(os.lock, &paused, false); }
        IOLockUnlock(os.lock);
        if (!r) break;
        serve(r);                                       // answers "no medium"
    }
    release();
    (void)thread_terminate(current_thread());
}

void AnathemaSDSlot::goOnline() {
    blocks = card.blocks();
    readOnly = card.readOnly();
    witness->forget();
    online = true;
    flap.online(sdNow());
    LOG("slot %d: %s, %llu MB, %u bit at %u MHz%s", number, card.name(), blocks >> 11, card.wide() ? 4 : 1, card.khz() / 1000, readOnly ? ", read only" : "");
    setProperty("Card", card.name());
    setProperty("Card Clock (kHz)", card.khz(), 32);
    if (registered) messageClients(kIOMessageMediaStateHasChanged, (void *)(uintptr_t)kIOMediaStateOnline);
}

void AnathemaSDSlot::goOffline(const char *why) {
    if (online) {
        online = false;
        flap.offline(sdNow());
        LOG("slot %d: %s", number, why);
        messageClients(kIOMessageMediaStateHasChanged, (void *)(uintptr_t)kIOMediaStateOffline);
    }
    card.forget();
    removeProperty("Card");
    removeProperty("Card Clock (kHz)");
}

// Until the controller works: see src/pci_kept.h.
void AnathemaSDSlot::configBack() {
    // Without its addresses it isn't asked at all, and then a bus gives ones or, in some virtual machines, zeros.
    if (!alive.fit(host) && anaPCIBack(os.pci, &kept) && standard) SDHCHost::pciQuirks(&os, pciFlags);
}

void AnathemaSDSlot::look() {
    bool was = alive.up();
    configBack();
    SDAlive::State s = alive.look(host);
    if (s != SDAlive::UP) {
        if (was) {
            LOG("slot %d: the controller %s", number, s == SDAlive::DOWN ? "doesn't answer, trying again from time to time" : "had lost its state and is started again");
            goOffline("card removed");
        } else if (s == SDAlive::AGAIN) LOG("slot %d: the controller answers again", number);
        if (s == SDAlive::DOWN) return;
        failed = false;
    }
    bool changed = host->cardChanged(), here = host->present();
    if (changed || !here) {
        if (online) goOffline("card removed");
        if (failed || ejected || !here) host->power(false);
        ejected = failed = false;
        again.init();
    }
    if (failed && again.due()) failed = false;
    if (!here || online || ejected || failed || !flap.ready(sdNow())) return;
    int e = SD_OK;
    for (int i = 0; i < 2; i++) {
        e = card.identify();
        if (!e) { again.init(); goOnline(); return; }
        if (e == SD_ENXIO || stopping()) return;        // out again already: look() is back in half a second
        // Perhaps it isn't the card: a controller that has lost its power unseen finds none.
        if (!i && host->start()) { alive.lost(); return; }
    }
    failed = true;
    again.failed();
    host->power(false);
    LOG("slot %d: this card can't be used (%d)", number, e);
}

void AnathemaSDSlot::afterSleep() {
    // Some are slower than macOS. Longer than this no request waits for it; look() goes on trying.
    configBack();
    for (int i = 0; i < 40 && !host->answers() && !stopping(); i++) { IOSleep(50); configBack(); }
    if (host->start()) {
        LOG("slot %d: the controller doesn't answer after sleep, trying again from time to time", number);
        alive.lost();
        goOffline("card removed");
        return;
    }
    if (!online) return;
    // The same card goes on where it was, also under a mounted volume. Any other one is a new medium, and so is ours if somebody wrote to it
    // meanwhile: macOS still has the old tables in memory and would write them over the other PC's files. Requests wait until this is known.
    uint32_t cid[4];
    uint64_t was = blocks;
    bool ro = readOnly;
    memcpy(cid, card.cid(), sizeof(cid));
    for (int i = 0; i < 20 && !host->present(); i++) IOSleep(50);
    for (int i = 0; i < 2; i++) {
        if (!host->present() || card.identify() || !card.sameCard(cid) || card.blocks() != was || card.readOnly() != ro) continue;
        bool same;
        uint64_t where, t0 = sdNow();
        int e = witness->check(&card, host, 5000, &same, &where);
        checkTime = (uint32_t)(sdNow() - t0);
        LOG("slot %d: %u blocks read before sleep in %u ms, compared in %u ms: %s (%d, block %llu)", number, witnessed, takeTime / 1000, checkTime / 1000,
            same ? "unchanged" : e ? "can't tell" : "changed", e, where);
        if (same) return;
        changedAsleep++;
        goOffline("the card was written elsewhere during sleep, or can't be compared: it counts as a new one");
        return;
    }
    goOffline("not the same card after sleep");
}

// False when the reason may be the slot or the controller.
bool AnathemaSDSlot::serve(SDRequest *r) {
    uint64_t done = 0, bytes = r->count * SDCARD_BLOCK;
    bool write = r->buffer->getDirection() == kIODirectionOut;
    IOReturn ret = online ? r->buffer->prepare() : kIOReturnNoMedia;
    if (ret == kIOReturnSuccess) {
        while (done < bytes && ret == kIOReturnSuccess) {
            uint32_t n = (uint32_t)(bytes - done < host->maxBytes() ? bytes - done : host->maxBytes());
            if (write && r->buffer->readBytes(done, host->buffer(), n) != n) { ret = kIOReturnVMError; break; }
            uint64_t t0 = sdNow();
            int e = card.transfer(write, r->block + done / SDCARD_BLOCK, n / SDCARD_BLOCK);
            busy += sdNow() - t0; moved += n;
            if (!e && !write && r->buffer->writeBytes(done, host->buffer(), n) != n) { ret = kIOReturnVMError; break; }
            switch (e) {
            case SD_OK:     done += n; break;
            case SD_ENXIO:  ret = kIOReturnNoMedia; break;
            case SD_EROFS:  ret = kIOReturnNotWritable; break;
            case SD_EINVAL: ret = kIOReturnBadArgument; break;
            default:        ret = kIOReturnIOError; LOG("slot %d: %s of %u blocks at %llu failed (%d)", number, write ? "write" : "read", n / SDCARD_BLOCK, r->block + done / SDCARD_BLOCK, e);
            }
        }
        r->buffer->complete();
        witness->used(r->block, done / SDCARD_BLOCK);
    }
    IOStorage::complete(&r->completion, ret, done);
    IOFree(r, sizeof(*r));
    return ret != kIOReturnIOError && (ret != kIOReturnNoMedia || !online);
}

IOReturn AnathemaSDSlot::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *, IOStorageCompletion *completion) {
    if (dead) return kIOReturnNotAttached;
    if (!online) return kIOReturnNoMedia;
    if (!buffer || !nblks || block >= blocks || nblks > blocks - block || buffer->getLength() < nblks * SDCARD_BLOCK) return kIOReturnBadArgument;
    if (readOnly && buffer->getDirection() == kIODirectionOut) return kIOReturnNotWritable;
    SDRequest *r = (SDRequest *)IOMalloc(sizeof(*r));
    if (!r) return kIOReturnNoMemory;
    r->next = NULL; r->buffer = buffer; r->block = block; r->count = nblks; r->completion = *completion;
    IOLockLock(os.lock);
    if (wantEnd) { IOLockUnlock(os.lock); IOFree(r, sizeof(*r)); return kIOReturnNotAttached; }
    if (last) last->next = r; else first = r;
    last = r;
    os.woken = true;
    IOLockWakeup(os.lock, &os.woken, true);
    IOLockUnlock(os.lock);
    return kIOReturnSuccess;
}

IOReturn AnathemaSDSlot::doEjectMedia() {
    IOLockLock(os.lock);
    ejectWanted = true;
    os.woken = true;
    IOLockWakeup(os.lock, &os.woken, true);
    IOLockUnlock(os.lock);
    return kIOReturnSuccess;
}

#define MAX_SLOTS 6

class AnathemaSD : public IOService {
    OSDeclareDefaultStructors(AnathemaSD)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void detach(IOService *provider) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;
    void free() override;
    IOReturn setPowerState(unsigned long state, IOService *) override;
    void systemWillShutdown(IOOptionBits specifier) override;

private:
    bool setupInterrupt();
    bool filter(IOFilterInterruptEventSource *);
    void interrupt(IOInterruptEventSource *, int);
    void tearDown();
    void pauseAll(bool sleep);
    void resumeAll();
    void addSlot(uint32_t reg);

    IOPCIDevice *pci;
    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    AnathemaSDSlot *slot[MAX_SLOTS];
    int slots;
    uint32_t flags;
    const RTSXChip *reader;                             // NULL: a standard controller
    bool pm, asleep, down, sleepsD3;
};
OSDefineMetaClassAndStructors(AnathemaSD, IOService)

IOService *AnathemaSD::probe(IOService *provider, SInt32 *score) {
    IOPCIDevice *p = OSDynamicCast(IOPCIDevice, provider);
    if (!p) return NULL;
    // Realtek's readers speak a language of their own, also those that claim to be standard ones: only class ff is ours.
    if (p->configRead16(kIOPCIConfigVendorID) == 0x10ec &&
        (p->configRead32(kIOPCIConfigRevisionID) >> 8 != 0xff0000 || !RTSXHost::find(p->configRead16(kIOPCIConfigDeviceID)))) return NULL;
    return IOService::probe(provider, score);
}

bool AnathemaSD::start(IOService *provider) {
    if (anxOff("sd") || !IOService::start(provider)) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci || !pci->open(this)) { pci = NULL; IOService::stop(provider); return false; }
    pci->retain();
    uint32_t id = pci->configRead32(kIOPCIConfigVendorID);
    sleepsD3 = anaPCISleepD3(pci);
    pci->setMemoryEnable(true);
    anaPCIQuiet(pci);

    uint8_t rev = pci->configRead8(kIOPCIConfigRevisionID);
    if ((id & 0xffff) == 0x10ec && (reader = RTSXHost::find(id >> 16))) {
        LOG("%04x:%04x revision %02x", id & 0xffff, id >> 16, rev);
        addSlot(reader->bar);
    } else {
        if (id == 0x05501524) flags |= SDHC_F_NOPWR0;                   // ENE
        if (id == 0xe8221180 || id == 0xe8231180) flags |= SDHC_F_RICOH;
        if (id == 0x975517a0) flags |= SDHC_F_GL9755;
        if ((pci->configRead32(kIOPCIConfigRevisionID) >> 8 & 0xff) != 1) flags |= SDHC_F_NODMA;
        sd_os cfg = {};
        cfg.pci = pci;
        SDHCHost::pciQuirks(&cfg, flags);

        uint8_t info = pci->configRead8(0x40);                          // slot information register: how many, first BAR
        int want = (info >> 4 & 7) + 1, bar = info & 7;
        LOG("%04x:%04x revision %02x, %d slot%s", id & 0xffff, id >> 16, rev, want, want > 1 ? "s" : "");
        for (; want > 0 && bar < 6; want--, bar++) {
            uint32_t reg = kIOPCIConfigBaseAddress0 + 4 * bar, v = pci->configRead32(reg);
            if (!v || (v & 1)) break;
            addSlot(reg);
            if ((v & 6) == 4) bar++;                                    // 64-bit BARs take two
        }
    }
    if (!slots) { tearDown(); IOService::stop(provider); return false; }

    // Every slot has been reset and has our memory: now the interrupt, which switches bus mastering on by itself.
    if (!setupInterrupt()) LOG("no interrupt, looking by the clock");
    anaPCIMaster(pci, true);
    int running = 0;
    for (int i = 0; i < slots; i++) {
        if (slot[i]->attach(this)) {
            if (slot[i]->run()) { running++; continue; }
            slot[i]->detach(this);
        }
        LOG("slot %d doesn't start", i);
    }
    if (!running) { tearDown(); IOService::stop(provider); return false; }

    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    PMinit();
    provider->joinPMtree(this);
    registerPowerDriver(this, states, 2);
    pm = true;
    registerService();
    return true;
}

void AnathemaSD::addSlot(uint32_t reg) {
    IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(reg);
    if (map && map->getLength() >= 0x100) {
        AnathemaSDSlot *s = OSTypeAlloc(AnathemaSDSlot);
        if (s && s->setUp(pci, map, flags, reader, slots)) slot[slots++] = s;
        else { LOG("BAR 0x%x: no card slot for us", reg); OSSafeReleaseNULL(s); }
    }
    OSSafeReleaseNULL(map);
}

bool AnathemaSD::setupInterrupt() {
    int type = 0, index = 0;
    const char *kind = "line";
    if (pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess)
        for (int i = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
            if (type & kIOInterruptTypePCIMessaged) { index = i; kind = "message"; break; }
    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) return false;
    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this, OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaSD::interrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaSD::filter), pci, index);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { OSSafeReleaseNULL(irq); return false; }
    irq->enable();
    setProperty("Interrupt", kind);
    return true;
}

bool AnathemaSD::filter(IOFilterInterruptEventSource *) {
    bool ours = false;
    for (int i = 0; i < slots; i++) if (slot[i]->interrupted()) ours = true;
    return ours;
}

void AnathemaSD::interrupt(IOInterruptEventSource *, int) { for (int i = 0; i < slots; i++) slot[i]->wake(); }

void AnathemaSD::pauseAll(bool sleep) {
    if (asleep) return;
    asleep = true;
    for (int i = 0; i < slots; i++) slot[i]->pause(sleep, sleep && sleepsD3);
    if (irq) irq->disable();
    anaPCIQuiet(pci);
}

void AnathemaSD::resumeAll() {
    if (!asleep || down) return;
    asleep = false;
    sleepsD3 = anaPCISleepD3(pci);
    pci->setMemoryEnable(true);
    if (!reader) {
        sd_os cfg = {};
        cfg.pci = pci;
        SDHCHost::pciQuirks(&cfg, flags);
    }
    if (irq) irq->enable();
    anaPCIMaster(pci, true);
    for (int i = 0; i < slots; i++) slot[i]->resume();
}

IOReturn AnathemaSD::setPowerState(unsigned long state, IOService *) {
    if (!pci || down) return IOPMAckImplied;
    if (state) resumeAll(); else pauseAll(true);
    return IOPMAckImplied;
}

void AnathemaSD::systemWillShutdown(IOOptionBits specifier) {
    if (pci && !down && (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart)) {
        pauseAll(false);
        down = true;
        LOG("quiet for shutdown");
    }
    IOService::systemWillShutdown(specifier);
}

// Threads, then the chip, then its memory; the device is still open. Also after a start that failed half way.
void AnathemaSD::tearDown() {
    down = true;
    for (int i = 0; i < slots; i++) slot[i]->end();
    if (irq) { irq->disable(); if (workLoop) workLoop->removeEventSource(irq); }
    if (pci) {
        anaPCIQuiet(pci);
        if (pci->isOpen(this)) pci->close(this);
    }
}

bool AnathemaSD::didTerminate(IOService *provider, IOOptionBits options, bool *defer) {
    if (provider == pci) {                              // IOKit calls stop() only once nobody holds the device open any more
        tearDown();
        if (pci->isOpen(this)) pci->close(this);
    }
    return IOService::didTerminate(provider, options, defer);
}

void AnathemaSD::stop(IOService *provider) {
    if (pm) { pm = false; PMstop(); }
    tearDown();
    IOService::stop(provider);
}

void AnathemaSD::detach(IOService *provider) {
    IOService::detach(provider);
    anaPCIAgain(this, provider);
}

void AnathemaSD::free() {
    for (int i = 0; i < slots; i++) OSSafeReleaseNULL(slot[i]);
    OSSafeReleaseNULL(irq);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    IOService::free();
}
