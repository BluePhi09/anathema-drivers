// NVRAM kept in RAM. Copyright Anathema.
//
// macOS 27 has no x86 NVRAM driver: on Intel Macs Apple's EFI runtime kext supplied it, and 27 ships only the Apple
// Silicon way (iBoot hands the kernel an image in /chosen). Without one nothing publishes the IONVRAM resource, so
// bsd_init waits 30 s for it in IOKitInitializeTime on every boot, other waiters hang (platform uuid, lockdown mode:
// the loader patches those) and `nvram` fails with "unsupported function".
//
// This does what iBoot and the platform do on Apple Silicon: an empty image of the format the kernel reads (CHRP,
// v1) in /chosen, the kernel's own IODTNVRAM on /options, and registerNVRAMController, which on x86 publishes IONVRAM.
// There is no IONVRAMController (the class is not in the x86 kernel), so the kernel's sync() answers "not ready" and
// the variables live only in kernel memory: nothing is written to the firmware or kept across a restart. With the
// boot-arg anvlog=1 every read and write is logged ("anathema-nvram:" on the kernel console).
#include "anacpi.h"
#include <IOKit/IONVRAM.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
extern "C" void kprintf(const char *, ...);

class AnathemaNVRAM : public IODTNVRAM {
    OSDeclareDefaultStructors(AnathemaNVRAM);
public:
    virtual OSPtr<OSObject> copyProperty(const OSSymbol *aKey) const APPLE_KEXT_OVERRIDE;
    virtual bool setProperty(const OSSymbol *aKey, OSObject *anObject) APPLE_KEXT_OVERRIDE;
    virtual void removeProperty(const OSSymbol *aKey) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
    virtual OSPtr<OSDictionary> dictionaryWithProperties(void) const APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AnathemaNVRAM, IODTNVRAM);

// an Intel Mac's NVRAM is 64 KiB; the kernel keeps variables in two partitions of it (system: Apple's own GUID,
// common: everything else)
static const uint32_t kBankSize = 0x10000;
static const uint32_t kHeaderLen = 0x20;
static const uint32_t kSystemLen = 0x4000;

// the log is for finding out what is read; a busy reader must not flood the console
static bool gLog;
static volatile SInt32 gLogLines;
static const SInt32 kLogMax = 3000;

static void note(const char *op, const char *key, OSObject *val, bool showMissing) {
    if (!gLog) return;
    // IOKit asks every registry entry for these; they are not variables
    if (!strcmp(key, "IOUserServiceProperties") || !strcmp(key, "IOBusyInterest")) return;
    if (OSIncrementAtomic(&gLogLines) >= kLogMax) return;
    char who[32];
    proc_selfname(who, sizeof(who));
    if (!val) {
        if (showMissing) kprintf("anathema-nvram: %s %s by %s: not set\n", op, key, who);
        return;
    }
    if (OSData *d = OSDynamicCast(OSData, val)) {
        kprintf("anathema-nvram: %s %s by %s: %u bytes\n", op, key, who, d->getLength());
    } else if (OSString *s = OSDynamicCast(OSString, val)) {
        kprintf("anathema-nvram: %s %s by %s: \"%s\"\n", op, key, who, s->getCStringNoCopy());
    } else {
        kprintf("anathema-nvram: %s %s by %s: %s\n", op, key, who, val->getMetaClass()->getClassName());
    }
}

OSPtr<OSObject> AnathemaNVRAM::copyProperty(const OSSymbol *aKey) const {
    OSPtr<OSObject> o = IODTNVRAM::copyProperty(aKey);
    note("get", aKey ? aKey->getCStringNoCopy() : "(null)", o, true);
    return o;
}

bool AnathemaNVRAM::setProperty(const OSSymbol *aKey, OSObject *anObject) {
    bool ok = IODTNVRAM::setProperty(aKey, anObject);
    note(ok ? "set" : "set (refused)", aKey ? aKey->getCStringNoCopy() : "(null)", anObject, true);
    return ok;
}

void AnathemaNVRAM::removeProperty(const OSSymbol *aKey) {
    note("delete", aKey ? aKey->getCStringNoCopy() : "(null)", NULL, true);
    IODTNVRAM::removeProperty(aKey);
}

// userspace writes (`nvram name=value`, IORegistryEntrySetCFProperty) arrive here as a dictionary, not through
// setProperty
IOReturn AnathemaNVRAM::setProperties(OSObject *properties) {
    IOReturn r = IODTNVRAM::setProperties(properties);
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (dict) {
        OSCollectionIterator *it = OSCollectionIterator::withCollection(dict);
        if (it) {
            while (const OSSymbol *k = OSDynamicCast(OSSymbol, it->getNextObject())) {
                note(r == kIOReturnSuccess ? "set" : "set (refused)", k->getCStringNoCopy(), dict->getObject(k), true);
            }
            it->release();
        }
    }
    return r;
}

OSPtr<OSDictionary> AnathemaNVRAM::dictionaryWithProperties(void) const {
    OSPtr<OSDictionary> d = IODTNVRAM::dictionaryWithProperties();
    if (gLog && OSIncrementAtomic(&gLogLines) < kLogMax) {
        char who[32];
        proc_selfname(who, sizeof(who));
        kprintf("anathema-nvram: list by %s: %u variables\n", who, d ? d->getCount() : 0);
    }
    return d;
}

static uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t lo = 1, hi = 0;
    for (size_t i = 0; i < n; i++) {
        lo = (lo + p[i]) % 65521;
        hi = (hi + lo) % 65521;
    }
    return (hi << 16) | lo;
}

// CHRP partition header: sig, checksum over sig/len/name, length in 16-byte blocks including the header, name
static void chrpHeader(uint8_t *h, uint8_t sig, uint32_t len, const char *name) {
    h[0] = sig;
    h[2] = (uint8_t)(len / 16);
    h[3] = (uint8_t)((len / 16) >> 8);
    strlcpy((char *)h + 4, name, 12);
    uint16_t sum = h[0];
    for (int i = 2; i < 16; i++) sum += h[i];
    while (sum > 0xff) sum = (sum & 0xff) + (sum >> 8);
    h[1] = (uint8_t)sum;
}

// an empty v1 image: the "nvram" bank header (adler32 from the generation field to the end), then the system and
// common partitions with no variables (a zero byte where the first name would start)
static OSData *emptyImage(void) {
    uint8_t *img = (uint8_t *)IOMallocZeroData(kBankSize);
    if (!img) return NULL;
    chrpHeader(img, 0x5a, kHeaderLen, "nvram");
    chrpHeader(img + kHeaderLen, 0x70, kSystemLen, "system");
    chrpHeader(img + kHeaderLen + kSystemLen, 0x70, kBankSize - kHeaderLen - kSystemLen, "common");
    uint32_t generation = 1;
    memcpy(img + 20, &generation, 4);
    uint32_t adler = adler32(img + 20, kBankSize - 20);
    memcpy(img + 16, &adler, 4);
    OSData *d = OSData::withBytes(img, kBankSize);
    IOFreeData(img, kBankSize);
    return d;
}

static void setChosen(IORegistryEntry *chosen, const char *key, uint32_t v) {
    OSData *d = OSData::withBytes(&v, sizeof(v));
    if (d) { chosen->setProperty(key, d); d->release(); }
}

void AnathemaPlatform::startNVRAM(void) {
    int on = 0;
    gLog = PE_parse_boot_argn("anvlog", &on, sizeof(on)) && on;
    if (IORegistryEntry *existing = IORegistryEntry::fromPath("/options", gIODTPlane)) {
        bool already = OSDynamicCast(IODTNVRAM, existing) != NULL;
        if (already) { existing->release(); IOLog("AnathemaACPI: nvram: already there\n"); return; }
        existing->release();
    }
    IORegistryEntry *options = IORegistryEntry::fromPath("/options", gIODTPlane);
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *image = emptyImage();
    if (!options || !chosen || !image) {
        IOLog("AnathemaACPI: nvram: no /options, /chosen or memory; IONVRAM stays unpublished\n");
        if (options) options->release();
        if (chosen) chosen->release();
        if (image) image->release();
        return;
    }
    // the platform uuid lives in /options today (the loader puts it there); IODTNVRAM::init clears the node's
    // properties, so it is carried over as a variable
    OSData *uuid = OSDynamicCast(OSData, options->getProperty("platform-uuid"));
    if (uuid) uuid->retain();
    // the generated identity's MLB and ROM, only there when the installer was asked for one (\anathema\xmacid). The
    // loader cannot name them in /options itself: their names are longer than a device tree property name.
    OSData *mlb = OSDynamicCast(OSData, chosen->getProperty("anathema-mlb"));
    OSData *rom = OSDynamicCast(OSData, chosen->getProperty("anathema-rom"));
    if (mlb) mlb->retain();
    if (rom) rom->retain();
    chosen->removeProperty("anathema-mlb");
    chosen->removeProperty("anathema-rom");

    setChosen(chosen, "nvram-bank-size", kBankSize);
    setChosen(chosen, "nvram-bank-count", 1);
    setChosen(chosen, "nvram-current-bank", 0);
    chosen->setProperty("nvram-proxy-data", image);
    image->release();
    chosen->release();

    AnathemaNVRAM *nv = new AnathemaNVRAM;
    IOService *dev = getProvider();
    if (!nv || !nv->init(options, gIODTPlane) || !nv->attach(dev) || !nv->start(dev)) {
        IOLog("AnathemaACPI: nvram: IODTNVRAM did not start; IONVRAM stays unpublished\n");
        if (nv) nv->release();
        options->release();
        if (uuid) uuid->release();
        if (mlb) mlb->release();
        if (rom) rom->release();
        return;
    }
    options->release();
    if (uuid) {
        const OSSymbol *k = OSSymbol::withCString("platform-uuid");
        if (k) { nv->setProperty(k, uuid); k->release(); }
        uuid->release();
    }
    if (mlb && rom) {
        // as an Intel Mac's firmware keeps them: the board serial as text, the ROM as its 6 bytes
        const OSSymbol *km = OSSymbol::withCString("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB");
        const OSSymbol *kr = OSSymbol::withCString("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM");
        bool ok = km && kr && nv->setProperty(km, mlb) && nv->setProperty(kr, rom);
        IOLog("AnathemaACPI: nvram: generated identity: MLB and ROM %s\n", ok ? "set" : "NOT set");
        if (km) km->release();
        if (kr) kr->release();
    }
    if (mlb) mlb->release();
    if (rom) rom->release();
    // the kernel's store starts with boot-args empty; on a Mac the variable holds what the kernel booted with
    // (airportd and others read it), here the loader's arguments
    const OSSymbol *bk = OSSymbol::withCString("boot-args");
    OSString *bv = OSString::withCString(PE_boot_args());
    if (bk && bv) nv->setProperty(bk, bv);
    if (bk) bk->release();
    if (bv) bv->release();
    nv->registerService();
    // on x86 this publishes the platform uuid (if not yet) and the IONVRAM resource; the controller is not used
    registerNVRAMController(NULL);
    IOLog("AnathemaACPI: nvram: %u KiB in RAM, IONVRAM published (nothing is saved)\n", kBankSize / 1024);
}
