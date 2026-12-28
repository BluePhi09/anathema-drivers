// fb.cpp: NVCleanFB, the IOFramebuffer of the NVIDIA card.
//
// It takes the card from IONDRVFramebuffer (higher probe score, same match category) and starts at once on the
// firmware's framebuffer, as IONDRV would. The GPU starts on NVCleanGPU's thread; when the monitor's native mode is lit
// on a new surface the framebuffer moves to it and tells IOFramebuffer
// the connection changed. Anything that fails leaves it on the boot framebuffer: never a black screen from us.
//
// Boot arguments: nvc=0 turns the driver off (IONDRV keeps the card); nvc_anykernel=1 skips the kernel version check;
// nvc_force=1 starts the card although the last boots did not finish starting it; nvc_dbg, nvc_kmsdbg, nvc_gsplog,
// nvc_reg: NVIDIA's logging and registry options.
//
// The display is offered to the accelerator AnathemaGA, so that WindowServer draws with Metal and hands over whole frames
// (scanpipe.cpp): by itself on the chips nvc_desktop_by_default names, nvc_accel=0 never, nvc_accel=1 on every chip and whatever
// the record says (nvc_pipe=1: the same without the record's say, for tests). When it does not work out, accelOff takes it back in the
// same start: the card or its display did not come up, the Metal layer's gate found no working device, no picture came, or
// WindowServer ended twice within seconds.
// SPDX-License-Identifier: MIT
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <libkern/version.h>
#include <pexpert/pexpert.h>
#include "kext.h"
#include "scanpipe.h"
#include "surffence.h"
#include "accelstate.h"
#include "cardlost.h"
#include "cardsleep.h"
#include "../../../shared/pci_back.h"
#include "colour.h"
#include "../accel.h"
#include "../uapi/AnathemaGPU.h"
#include "../../../shared/screen_rights.h"
#include "../../../shared/mirror_end.h"

// The instance sizes of the classes we subclass or call, from the 27.3 kernel debug kit. Headers that disagree would
// put our members over the superclass's: refuse to build, and check the running kernel's again in probe().
static_assert(sizeof(IOService) == 0x88, "IOService size differs from the 27.3 KDK");
static_assert(sizeof(IOFramebuffer) == 0x1d0, "IOFramebuffer size differs from the 27.3 KDK");
static_assert(sizeof(IOPCIDevice) == 0xb8, "IOPCIDevice size differs from the 27.3 KDK");

enum { kBootMode = 1, kNativeMode = 2 };
static volatile bool desktopOffered;     // offerPipe, until accelOff
class NVCleanFB;
struct SleepIo;                 // cardsleep.h
static NVCleanFB *theFB;                 // the one whose card is being started, retained until that is over (ranLate)
static volatile bool lateSeen;           // the card's start ran into its time limit
static bool cardLeft;                    // it was not started at all
static bool desktopCard;                 // offerPipe, for the whole start
int mk_desktop_offered(void) { return desktopOffered; }
bool nvc_desktop_card(void) { return desktopCard; }
static IOPCIDevice *desktopPci;         // retained for good: a connection may ask at any time
void nvc_link_now(uint32_t *gen, uint32_t *lanes)
{
    *gen = *lanes = 0;
    IOByteCount at = 0;
    if (!desktopPci || !desktopPci->extendedFindPCICapability(kIOPCICapabilityIDPCIExpress, &at) || !at) return;
    const uint16_t s = desktopPci->configRead16((IOByteCount)at + 0x12);      // Link Status
    if (s == 0xffff) return;                                    // it doesn't answer
    *gen = s & 15;
    *lanes = s >> 4 & 63;
}
extern "C" int nvc_fw_needs_files(int family);
extern "C" int nvc_fw_preload(int family);
extern "C" int nvc_desktop_by_default(int family);

struct Mode {
    uint32_t w, h, pitch, refreshMilliHz, pclkKHz;
    uint16_t hActive, hBlank, hSyncOff, hSyncW, vActive, vBlank, vSyncOff, vSyncW;
    bool hSyncPos, vSyncPos;
    uint64_t phys;
};

class NVCleanFB : public IOFramebuffer {
    OSDeclareDefaultStructors(NVCleanFB)
    friend struct SleepIo;
    friend struct PlugIo;
    struct Card {                       // the card, once: shared by the framebuffers of its screens, freed with the last one
        volatile SInt32 users;
        NVCleanFB *fbs[NVC_SCREENS];    // one framebuffer per screen: [0] isn't retained, the others are until it is freed
        int heads;                      // how many there are
        MirrorEnd mirror;
        UInt32 powered, resting;        // bit n: framebuffer n takes part in sleep; it has been told to sleep
        IOPCIDevice *pci;
        nvc_gpu_desc desc;
        NVCleanGPU *gpu;
        bool offerPipe;                 // the desktop is to be drawn on the card
        bool forced;                    // asked for by hand: nvc_accel=1 or nvc_pipe=1
        volatile UInt32 accelIsOff;     // taken back in this start (accelOff)
        volatile bool stopped;
        volatile bool drawnPlain;       // WindowServer draws into the lit surface itself (accelDrawnPlain)
        uint32_t atOpen[SCAN_POINTS], points[SCAN_POINTS];      // the surface when it opened the display, and later
        volatile bool accelGood;        // this start's verdict is written
        int serverPid;                  // the last WindowServer's, and when it opened the display
        uint64_t serverAt;
        volatile uint64_t serverHere;   // the same time while it has the display, 0 when it is gone (accelWatch)
        uint32_t shortLives, pipesAtOpen;
        uint32_t serversLost;           // WindowServers whose work on the card RM ended, and the last one ended for it
        int serverEnded;
        volatile UInt32 restarting;     // cardLost
        bool offered;                   // the accelerator has been asked for (offerCard)
        bool sleeps;                    // it may sleep with the machine: nvc_sleep=1 and nobody draws on it, or nvc_sleep=2
        bool powerOff;                  // all its framebuffers have been told to sleep
        uint32_t sleepBoot0;            // what the card said it is before the sleep
        volatile bool startOver;        // the start-up thread is through with the display
        CardSleep<struct SleepIo> sleep;
        AnaPCIBack back;                // the card's addresses, from before the sleep
        volatile bool looking;          // comeBack runs
        uint64_t shown() const          // frames, on any screen
        {
            uint64_t n = 0;
            for (int i = 0; i < heads; i++) n += scan_shown(fbs[i]->s->pipe);
            return n;
        }
        bool begun() const
        {
            for (int i = 0; i < heads; i++) if (scan_begun(fbs[i]->s->pipe)) return true;
            return false;
        }
    } *card;
    struct Head {                       // one screen
        int n;                          // macOS's nth screen of this card (kms.c, heads[n])
        bool told;                      // macOS has been told that there is a monitor (kConnectionEnable)
        Mode boot, native;              // native: what is lit now
        IODisplayModeID cur;            // kBootMode until then
        uint64_t sleptAt;               // where its picture was before the sleep
        uint64_t memAt, memSize;        // screens 1 to 3: the card's memory macOS has been told of. It asks only once
        nvc_modelist *list;             // what may be chosen, and every number given; changed as cur is
        nvc_display now;
        uint8_t edid[512];
        uint32_t edidLen;
        IOBufferMemoryDescriptor *noScreen;     // no picture from the firmware: what macOS draws into until the card is up
        CardColours colours;
        ScanPipe *pipe;                 // set once, before anybody can open this framebuffer; NULL: it shows no frames
    } *s;
    static void fill(Mode &n, const nvc_mode &m, uint32_t pitch, uint64_t phys);
    const nvc_listed *listed(IODisplayModeID id) const { return s->cur == kBootMode ? nullptr : modes_find(s->list, id); }
    Mode mode(IODisplayModeID id) const;
    bool validMode(IODisplayModeID id) const { return id == s->cur || listed(id); }
    // The monitor before this one had it: macOS asks until it has read the new list, and WindowServer ends itself when it gets no answer
    const nvc_listed *past(IODisplayModeID id) const { return s->cur == kBootMode || id == s->cur ? nullptr : modes_past(s->list, id); }
    bool toldMode(IODisplayModeID id) const { return validMode(id) || past(id); }
    struct Shown { uint32_t w, h, mhz, monitor; bool on; };     // monitor: its EDID's sum
    Shown shownNow() const { return { s->native.w, s->native.h, s->now.shown.mhz, crc32(0, s->edid, s->edidLen), s->cur != kBootMode }; }
    void modeAgain(const Shown &was);
    // IOFramebuffer's connection-change handler, which it hands us through registerForInterruptType
    IOFBInterruptProc connectProc;
    OSObject *connectTarget;
    void *connectRef;
    bool connectOn;
    static void gpuUp(void *ctx, bool up);
    bool several() const { return card->heads > 1; }
    bool standIn(uint32_t w, uint32_t h, mk_screen *sc);
    void bootMode(const mk_screen &sc);
    bool startHead(IOService *provider);
    void startHeads(IOService *provider);
    void named();
    static void lightOthers(Card *card, nvc_display *d);
    static void tellScreens(Card *card);
    static void mirrorEnds(Card *card);
    void displayUp(const nvc_display &d);
    void displayChanged();
    void tellFamily(IOIndex event, bool there);
    void monitorCame(const nvc_display &d);
    void offerDisplay(const nvc_display &d);
    void offerCard(const char *when);
    void nameAccelerator();
    static bool recordRead(void *ctx, bool mayStart);
    void accelOff(const char *why, bool failed, bool slow = false);
    void cardLost(const char *why);
    uint32_t pipeOpens();
    void serverOpens();
    static void accelWatch(void *ctx);
    static void crcWatch(void *ctx);
    static void plugWatch(void *ctx);
    static void comeBack(void *ctx);
    static const AnaScanoutOps scanoutOps;
    static NVCleanFB *self(IOService *fb) { return OSDynamicCast(NVCleanFB, fb); }
    static IOReturn opScanoutMemory(IOService *fb, IOMemoryDescriptor **md);
    static IOReturn opShow(IOService *fb, AnaScanoutFrame *f);
    static bool opDone(IOService *fb, uint64_t seq);
    static void opRelease(IOService *fb);
    static IOReturn opAnnounceMode(IOService *fb);
    static IOReturn opTiming(IOService *fb, AnaScanoutTiming *t);
    static IOReturn opSetEvents(IOService *fb, AnaScanoutEventFn *fn, void *arg);

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client) override;
    static void ranLate();
    void systemWillShutdown(IOOptionBits spec) override;
    IOReturn enableController() override;
    void close() override;
    IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
    IODeviceMemory *getVRAMRange() override;
    const char *getPixelFormats() override { return IO32BitDirectPixels "\0"; }
    IOItemCount getDisplayModeCount() override;
    IOReturn getDisplayModes(IODisplayModeID *ids) override;
    IOReturn getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info) override;
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
    IOReturn getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
                                 IOPixelInformation *info) override;
    IOReturn getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) override;
    IOReturn setDisplayMode(IODisplayModeID id, IOIndex depth) override;
    IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
    IOReturn getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth) override { return getCurrentDisplayMode(id, depth); }
    IOReturn requestProbe(IOOptionBits options) override;
    IOReturn getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info) override;
    IOItemCount getConnectionCount() override { return 1; }
    IOReturn getAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t *value) override;
    IOReturn setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value) override;
    IOReturn setPowerState(unsigned long state, IOService *who) override;
    IOReturn setAttribute(IOSelect attribute, uintptr_t value) override;
    bool hasDDCConnect(IOIndex) override { return s->told && s->edidLen >= 128; }
    IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data) override;
    bool drawsPlain() const { return !card->offerPipe || card->accelIsOff || card->drawnPlain; }
    IOReturn getDDCBlock(IOIndex index, UInt32 block, IOSelect type, IOOptionBits options, UInt8 *data,
                         IOByteCount *length) override;
    bool isConsoleDevice() override;
    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
                                      void **interruptRef) override;
    IOReturn unregisterInterrupt(void *interruptRef) override;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) override;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
};

OSDefineMetaClassAndStructors(NVCleanFB, IOFramebuffer)

static bool classSizesMatch()
{
    struct { const OSMetaClass *m; unsigned built; } c[] = {
        { IOService::metaClass, sizeof(IOService) },
        { IOFramebuffer::metaClass, sizeof(IOFramebuffer) },
        { IOPCIDevice::metaClass, sizeof(IOPCIDevice) },
    };
    bool ok = true;
    for (auto &k : c) {
        if (k.m->getClassSize() == k.built) continue;
        mk_log("%s is 0x%x bytes in this kernel, 0x%x in the headers we were built with", k.m->getClassName(),
               k.m->getClassSize(), k.built);
        ok = false;
    }
    return ok;
}

IOService *NVCleanFB::probe(IOService *provider, SInt32 *score)
{
    mk_init();
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return nullptr;
    keep_card(pci, false);
    if (!mk_boot_arg("nvc", 1)) { mk_log("off (boot-arg nvc=0): the firmware framebuffer driver keeps the card"); return nullptr; }

    if (!nvc_kernel_ok()) return nullptr;
    if (!classSizesMatch()) { mk_log("not taking the card"); return nullptr; }

    nvc_gpu_desc d;
    uint16_t device = pci->configRead16(kIOPCIConfigDeviceID);
    // Turing (TU102..TU117) by device ID; Ampere, Ada and Blackwell are told apart by PMC_BOOT_42 in nvc_check_device
    // (src/nvos/family.c), which takes only Turing, Ampere GA104 and GA107, and Blackwell GB20x unless nvc_untested=1
    if (device < 0x1e00 || device > 0x2fff) {
        mk_log("10de:%04x is not a Turing or Blackwell GPU: not taking it", device);
        return nullptr;
    }
    mk_log("10de:%04x at %02x:%02x.%x, kernel %s", device, pci->getBusNumber(), pci->getDeviceNumber(),
           pci->getFunctionNumber(), version);
    pci->setMemoryEnable(true);
    if (!nvc_check_device(pci, &d)) return nullptr;

    // The firmware's framebuffer must be this card's (in BAR1): it is what we show until the native mode is lit.
    mk_screen sc;
    if (!mk_boot_screen(&sc)) {
        // A PC started with its monitor off or unplugged. Another graphics device may be the one with the monitor: then as before.
        if (mk_other_display(pci)) {
            mk_log("no usable boot screen (no linear framebuffer from the firmware), and there is another graphics device: not taking the card");
            return nullptr;
        }
        mk_log("no picture from the firmware: the card is taken, a monitor that comes later is lit then");
        return IOFramebuffer::probe(provider, score) ? this : nullptr;
    }
    if (sc.base < d.bar[1].phys || sc.base >= d.bar[1].phys + d.bar[1].size || sc.depth != 32) {
        mk_log("the boot screen (0x%llx, %u bpp) is not in this card's BAR1: not taking it", sc.base, sc.depth);
        return nullptr;
    }
    // WindowServer gets all of it mapped (getApertureRange): what lies behind BAR1 belongs to another device
    if ((uint64_t)sc.pitch * sc.height > d.bar[1].phys + d.bar[1].size - sc.base) {
        mk_log("the boot screen (0x%llx, %u lines of %u bytes) runs over the end of this card's BAR1: not taking it", sc.base, sc.height, sc.pitch);
        return nullptr;
    }
    if (!IOFramebuffer::probe(provider, score)) return nullptr;
    return this;
}

// The three properties that lead from a framebuffer to its accelerator (IOGraphicsInterfaceTypes.h). The accelerator's
// family sets them when the accelerator starts, which on a card is seconds after WindowServer has found this framebuffer;
// WindowServer then takes the display for one without an accelerator and draws on the processor for good. So they are here
// from the start: where AnathemaGA, matched on the same PCI device, is going to be. By the time the open is let through
// (newUserClient) it is there.
void NVCleanFB::nameAccelerator()
{
    char path[512];
    int len = sizeof(path) - 12;
    if (!card->pci->getPath(path, &len, gIOServicePlane)) return;
    strlcat(path, "/AnathemaGA", sizeof(path));
    setProperty("IOAccelTypes", path);
    setProperty("IOAccelIndex", (unsigned long long)s->n, 32);
    setProperty("IOAccelRevision", 2ULL, 32);
    mk_log("display pipe: accelerator named in advance: %s", path);
}

// Ordinary memory for macOS to draw into while there is nothing better. A framebuffer without any memory at its start is never
// asked for it again and stays unusable until the next start (seen in 26C62 on virtio-gpu, 12-28).
bool NVCleanFB::standIn(uint32_t w, uint32_t h, mk_screen *sc)
{
    *sc = { 0, w, h, 32, w * 4 };
    s->noScreen = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
                                                                   (vm_size_t)sc->pitch * h, 0xfffffffffffff000ULL);
    if (!s->noScreen) return false;
    bzero(s->noScreen->getBytesNoCopy(), (size_t)sc->pitch * h);
    sc->base = s->noScreen->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    return true;
}

void NVCleanFB::bootMode(const mk_screen &sc)
{
    Mode &b = s->boot;
    b.w = sc.width; b.h = sc.height; b.pitch = sc.pitch; b.phys = sc.base;
    // the firmware does not say its timing: a plausible 60 Hz one for the boot mode
    b.hActive = (uint16_t)b.w; b.hBlank = 160; b.hSyncOff = 48; b.hSyncW = 32;
    b.vActive = (uint16_t)b.h; b.vBlank = 45; b.vSyncOff = 3; b.vSyncW = 5;
    b.refreshMilliHz = 60000;
    b.pclkKHz = (uint32_t)((uint64_t)(b.w + b.hBlank) * (b.h + b.vBlank) * 60 / 1000);
    s->cur = kBootMode;
}

// IOGraphics groups the framebuffers of one card by the first two (before IOFramebuffer::start).
void NVCleanFB::named()
{
    char at[8];
    setProperty("IOFBDependentID", card->pci->getRegistryEntryID(), 64);
    setProperty("IOFBDependentIndex", (unsigned long long)s->n, 32);
    setProperty("IOAccelIndex", (unsigned long long)s->n, 32);
    snprintf(at, sizeof(at), "%x", s->n);
    setLocation(at);
}

// Screens 1 to 3: a framebuffer each from the start, with a monitor or without. startHeads has given it the card.
bool NVCleanFB::startHead(IOService *provider)
{
    mk_screen sc;
    if (!standIn(1920, 1080, &sc)) { mk_log("screen %d: no memory", s->n); return false; }
    bootMode(sc);
    named();
    if (card->offerPipe) nameAccelerator();
    return IOFramebuffer::start(provider);
}

void NVCleanFB::startHeads(IOService *provider)
{
    const int n = nvc_heads();
    for (int i = 1; i < n; i++) {
        NVCleanFB *fb = OSTypeAlloc(NVCleanFB);
        if (!fb) break;
        if (fb->init() && (fb->s = (Head *)IOMallocZero(sizeof(Head))) && (fb->s->list = (nvc_modelist *)IOMallocZero(sizeof(nvc_modelist))) &&
            fb->s->colours.init(fb, i)) {
            fb->s->n = i;
            fb->card = card;
            OSIncrementAtomic(&card->users);
            if (fb->attach(provider)) {
                if (fb->start(provider)) { card->fbs[i] = fb; card->heads = i + 1; continue; }      // the reference stays with the card
                fb->detach(provider);
            }
        }
        fb->release();
        break;                          // the screens are counted without a gap
    }
    mk_log("%d of %d screens have a framebuffer", card->heads, n);
}

static void sleepBegin(void);

bool NVCleanFB::start(IOService *provider)
{
    if (card) return startHead(provider);
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    card = (Card *)IOMallocZero(sizeof(Card));
    if (!card) return false;
    card->users = card->heads = 1;
    card->fbs[0] = this;
    s = (Head *)IOMallocZero(sizeof(Head));
    if (!s) return false;
    s->list = (nvc_modelist *)IOMallocZero(sizeof(nvc_modelist));
    if (!s->list) return false;
    s->told = true;
    if (!s->colours.init(this, 0)) return false;
    card->pci = pci;
    if (!nvc_check_device(pci, &card->desc)) return false;
    keep_card(pci, true);
    // The driver never moves a BAR: where macOS's PCI layer put them is where they stay. A BAR outside the host
    // bridge's windows or on PCI configuration space (MCFG) means the GPU is not started (the framebuffer still is).
    mk_console("nvclean: framebuffer starting; GPU start %s", card->desc.bars_ok ? "follows" : "skipped (BARs not usable)");

    mk_screen sc;
    if (!mk_boot_screen(&sc) && !standIn(1920, 1080, &sc)) { mk_log("no memory for a screen without a monitor: not taking the card"); return false; }
    bootMode(sc);
    const Mode &b = s->boot;
    // here, before the GPU's service can have clients: their first connection sets the registry up too
    const uint64_t accel = mk_boot_arg("nvc_accel", nvc_desktop_by_default(card->desc.family) ? 2 : 0);
    card->forced = accel == 1 || mk_boot_arg("nvc_pipe", 0) == 1;
    card->offerPipe = (accel || card->forced) && mk_boot_arg("nvc_accel", 1) && mk_boot_arg("nvc_pipe", 1) && mk_boot_arg("anametal", 1) &&
                   card->desc.bars_ok && !mk_boot_arg("nvc_gsponly", 0) && sfr_init();
    mk_log("desktop on the card: %s", card->offerPipe ? "yes, if it works out (nvc_accel=0 turns it off)" : "no");
    card->sleeps = sleepAllowed({mk_boot_arg("nvc_sleep", 0) == 1 || nvc_pm_on(), card->offerPipe, mk_boot_arg("nvc_gputest", 0) || mk_boot_arg("nvc_gsponly", 0), nvc_pm_on() != 0});
    if (card->sleeps) {        // for a card that is already gone at the first sleep
        card->sleepBoot0 = nvc_card_look(&card->desc);
        anaPCIBack(&card->back, card->pci, kIOPCIConfigBaseAddress0, card->sleepBoot0 != 0xffffffff);
    }
    // read by the start-up job that greys Sleep out where the display refuses it (anathema-sleep-switch)
    setProperty("AnathemaSystemSleep", card->sleeps ? kOSBooleanTrue : kOSBooleanFalse);
    if (card->sleeps) mk_log("nvc_sleep=%d: the machine may sleep; the card %s (never tried on a real card)", nvc_pm_on() ? 2 : 1,
                             nvc_pm_on() ? "and everybody's work on it are kept" : "is stopped before and started again after it");
    persist_init(this);
    desktopOffered = desktopCard = card->offerPipe;
    if (card->offerPipe) nameAccelerator();

    // before IOFramebuffer::start publishes us: an open from then on waits for the GPU start
    screen_start_pending(true);
    if (nvc_heads() > 1) named();
    const bool failed = nvc_mock_injected("fb_start");
    if (failed) mk_thread_start([](void *) { for (;;) IOSleep(250); }, nullptr);        // and a thread nobody ends: only keep_unload is in an unload's way then
    if (failed || !IOFramebuffer::start(provider)) {
        screen_start_pending(false);
        mk_log("IOFramebuffer::start failed");
        return false;
    }
    if (nvc_heads() > 1) startHeads(provider);
    // Several screens: always at once. An accelerator that starts once their framebuffers are up finds none of them, and no screen has a display pipe.
    if (card->offerPipe && (nvc_heads() > 1 || mk_boot_arg("nvc_early", 1))) offerCard("before the card's start");
    mk_log("showing the boot framebuffer %ux%u at 0x%llx", b.w, b.h, b.phys);

    card->gpu = NVCleanGPU::create(pci, &card->desc);
    if (card->gpu && card->sleeps && !nvc_pm_on()) card->gpu->keepClientsOut();
    if (card->gpu && card->sleeps && nvc_pm_on()) sleepBegin();
    if (!card->gpu || !card->gpu->attach(pci)) {
        accelOff("the driver has no service for the card", true);
        screen_start_pending(false);
        mk_log("no GPU service: staying on the boot framebuffer");
        OSSafeReleaseNULL(card->gpu);
        return true;
    }
    retain();       // for gpuUp
    if (!theFB) { retain(); theFB = this; }
    if (!card->gpu->begin(gpuUp, this, recordRead)) {
        accelOff("the start of the card did not begin", true);
        screen_start_pending(false);
        release();
        mk_log("the GPU start did not begin: staying on the boot framebuffer");
    }
    return true;
}

// nvc_pattern=S: for S seconds after the display is lit, something to judge it by from the chair (a guest whose console
// is the serial port shows only black): eight colour bars, a grey ramp, a white one-pixel edge, and a white square that
// walks along the bottom while the CPU's writes keep reaching the screen. Draws over whatever else is there.
static void show_pattern(const nvc_display &d, uint32_t seconds)
{
    static const uint32_t bar[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x202020 };
    const uint32_t w = d.mode.width, h = d.mode.height, sq = h / 12, y0 = h - 2 * sq, steps = seconds * 10;
    if (!d.va || w < 64 || h < 64) return;
    for (uint32_t y = 0; y < h; y++) {
        volatile uint32_t *p = (volatile uint32_t *)((uint8_t *)d.va + (uint64_t)y * d.pitch);
        for (uint32_t x = 0; x < w; x++)
            p[x] = !x || !y || x == w - 1 || y == h - 1 ? 0xffffff : y < h * 2 / 3 ? bar[x * 8 / w] :
                   y < y0 - sq / 2 ? (x * 256 / w) * 0x010101u : 0;
    }
    for (uint32_t i = 0; i < steps; i++) {
        uint32_t at = 1 + (i * sq / 4) % (w - sq - 2);
        for (int on = 1; on >= 0; on--) {
            for (uint32_t y = y0; y < y0 + sq; y++) {
                volatile uint32_t *p = (volatile uint32_t *)((uint8_t *)d.va + (uint64_t)y * d.pitch);
                for (uint32_t x = at; x < at + sq; x++) p[x] = on ? 0xffffff : 0;
            }
            __asm__ volatile("sfence" ::: "memory");
            if (on) mk_sleep_ms(100);
        }
    }
}

// On NVCleanGPU's start-up thread.
void NVCleanFB::gpuUp(void *ctx, bool up)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    nvc_display d;
    bool lit = false;
    // The card has not hung: said when the display's part, which can hang as well, is over too. ranLate says the other thing.
    const auto over = [fb](bool ok) { if (!lateSeen && !cardLeft) persist_accel_card(false, ok || !fb->card->offerPipe); };   // !ok: accelOff writes it
    if (!up) {
        over(false);
        fb->accelOff("the card did not start", true);
        screen_start_pending(false);    // nvc_gpu_start put the boot screen back
    } else if (mk_boot_arg("nvc_gsponly", 0)) {
        // the GPU core alone: GSP up and checked, no modesetting core; the boot screen stays
        screen_start_pending(false);
        mk_console("nvclean: nvc_gsponly: the card is up with GSP; the display is not started (boot screen stays)");
        persist_result("gsp-only");
        over(true);
    } else if (nvc_display_start(&d) == 0) {
        persist_lit(d.mode.width, d.mode.height, d.mode.refresh_mhz);
        // The order matters: the framebuffer and the console point at the lit surface before anything may draw, and
        // a waiting open goes on only then.
        bool wasOpen = screen_is_open();
        fb->displayUp(d);
        fb->offerDisplay(d);
        if (fb->several()) {
            if (nvc_display *more = (nvc_display *)IOMallocZero(sizeof(nvc_display))) {
                lightOthers(fb->card, more);
                IOFree(more, sizeof(nvc_display));
            }
            for (int i = 0; i < fb->card->heads; i++) fb->card->fbs[i]->s->told = i ? nvc_head_seen(i) : true;
        }
        for (int i = 0; i < fb->card->heads && mk_boot_arg("nvc_crc", 0); i++) {
            NVCleanFB *one = fb->card->fbs[i];
            one->retain();
            if (mk_thread_start(crcWatch, one)) one->release();
        }
        mk_screen_release();
        if (!wasOpen) picture_again("with the display lit", false);     // before a waiting open goes on
        screen_start_pending(false);
        mk_breadcrumb("display up");
        fb->card->startOver = true;        // before displayChanged, which needs the gate that a sleep under way holds (SleepIo::lit)
        if (wasOpen) for (int i = 0; i < fb->card->heads; i++) fb->card->fbs[i]->displayChanged();
        if (d.dark) mk_console("nvclean: the NVIDIA card is up at %ux%u; no monitor yet", d.mode.width, d.mode.height);
        else mk_console("nvclean: %ux%u lit on the NVIDIA card", d.mode.width, d.mode.height);
        lit = true;
        persist_result("ok");
        over(true);
        nvc_gputest_start();        // nothing without nvc_gputest=1; waits by itself until the desktop is there
        if (uint32_t s = (uint32_t)mk_boot_arg("nvc_pattern", 0)) {
            mk_trace_watch(0);      // the start is over: no progress lines meanwhile
            show_pattern(d, s > 600 ? 600 : s);
        }
    } else {
        over(false);
        fb->accelOff("the card's display did not start", true);
        screen_start_pending(false);    // nvc_display_start put the boot screen back
        mk_console("nvclean: the card started but no display could be lit; going on with the firmware's display (its picture may be cleared)");
        persist_result("failed");
    }
    fb->card->startOver = true;
    if (lit) {
        fb->retain();
        if (mk_thread_start(plugWatch, fb)) { fb->release(); mk_log("no thread to look for monitors that come later"); }
    }
    if (!lateSeen && theFB == fb) { theFB = nullptr; fb->release(); }   // the start is over in time: the timer is off, ranLate can't come any more
    fb->release();
}

struct PlugIo {
    NVCleanFB *fb;
    nvc_display *d;
    uint64_t worst;                 // the longest look so far, ns
    bool look()
    {
        const uint64_t t0 = mk_now_ns();
        if (fb->s->n && fb->s->cur == kBootMode) return false;             // it has no memory in this start
        const int found = nvc_head_look(fb->s->n, d, fb->several() && !fb->s->told, fb->s->now.shown.mhz);     // a monitor that comes back keeps the rate that was chosen
        const uint64_t took = mk_now_ns() - t0;
        if (took > worst + worst / 2) { worst = took; mk_log("looking at the monitors took %llu us", took / 1000); }
        return found == 1;
    }
    template <class Do> bool gated(Do go)
    {
        const auto run = [](OSObject *, void *a, void *, void *, void *) -> IOReturn { return (*(Do *)a)() ? kIOReturnSuccess : kIOReturnNotReady; };
        IOWorkLoop *gate = fb->getControllerWorkLoop();         // none: not opened yet
        return (gate ? gate->runAction(run, fb, &go) : run(fb, &go, nullptr, nullptr, nullptr)) == kIOReturnSuccess;
    }
    bool leaving() { return fb->card->stopped || fb->card->resting; }
    // Another size than the pipe's: only while that rests
    bool light()
    {
        ScanPipe *pipe = fb->s->pipe;
        if (!pipe) return nvc_head_light(fb->s->n, d) == 0;
        const bool rests = scan_rest(pipe);
        const bool lit = rests && nvc_head_light(fb->s->n, d) == 0;
        if (!rests) mk_log("screen %d: not lit: its display pipe does not stop", fb->s->n);
        if (lit) scan_resize(pipe, d->mode.width, d->mode.height, d->pitch);
        scan_resume(pipe);
        return lit;
    }
    void tell() { fb->monitorCame(*d); }
};

// The screens that have a monitor by now, but for the first: called while nobody can open them, or with the gate held.
void NVCleanFB::lightOthers(Card *card, nvc_display *d)
{
    for (int i = 1; i < card->heads; i++) {
        NVCleanFB *fb = card->fbs[i];
        Head *s = fb->s;
        bool ok = !nvc_head_start(i, d);
        if (ok && !s->memAt && s->cur == kBootMode && !screen_is_open()) { s->memAt = d->phys; s->memSize = d->size; }
        if (ok && (d->phys != s->memAt || d->size < s->memSize)) {
            mk_log("screen %d: its memory is at 0x%llx, macOS knows 0x%llx: not used until the next start", i, d->phys, s->memAt);
            ok = false;
        }
        if (ok) fb->displayUp(*d);
        else s->cur = kBootMode;        // its own memory, and no monitor (tellScreens)
        if (!ok || !card->offerPipe || card->accelIsOff || s->pipe) continue;
        if (!(s->pipe = scan_create(i, d->va, d->mode.width, d->mode.height, d->pitch))) mk_log("screen %d: no memory for its display pipe: it shows no picture", i);
    }
}

// Which screens have a monitor, after every look and every wake, with the gate held: a screen for which that has changed asks macOS to read
// it again. macOS needs one screen to draw on: without any monitor at all the first says it has one, as it does when it is the only one.
void NVCleanFB::tellScreens(Card *card)
{
    bool others = false;
    for (int i = card->heads - 1; i >= 0; i--) {
        NVCleanFB *fb = card->fbs[i];
        const bool there = i ? fb->s->cur != kBootMode && nvc_head_seen(i) : nvc_head_seen(0) || !others;
        others |= there;
        if (there == fb->s->told) continue;
        fb->s->told = there;
        mk_log("screen %d: macOS is told that its monitor is %s", i, there ? "there" : "gone");
        fb->displayChanged();
    }
}

// mirror_end.h: once a second.
void NVCleanFB::mirrorEnds(Card *card)
{
    for (int i = 0; i < card->heads; i++)
        if (card->mirror.due((uint32_t)i, mk_now_ns())) { mk_log("screen %d: mirroring has ended: macOS looks at the screens again", i); card->fbs[i]->displayChanged(); }
}

// Monitors that are switched on or plugged in later, and one that was pulled and comes back: another one than the last gets its own size (kms.c, next_mode),
// and macOS reads the list of modes again.
// NVKMS reports a change (nvc_display_wait: once it is quiet again). In case it does not there is a look now and then: every 2 s while nobody sees the picture, else only while
// nothing moves, as reading a monitor's EDID holds up the flips.
void NVCleanFB::plugWatch(void *ctx)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    Card *card = fb->card;
    nvc_display *d = (nvc_display *)IOMallocZero(sizeof(nvc_display));
    uint64_t worst = 0, looked = 0;
    while (d && !card->stopped) {
        bool seen = false;
        for (int i = 0; i < card->heads; i++) seen |= nvc_head_seen(i) != 0;
        const uint64_t every = seen ? 10000000 : 2000000;
        const bool reported = nvc_display_wait(fb->several() ? 1000000 : every);
        if (card->stopped) break;
        if (fb->several()) {
            mirrorEnds(card);
            if (!reported && mk_now_ns() - looked < every * 1000) continue;
        }
        if (!reported && seen) {
            uint64_t n = 0, m = 0;
            n = card->shown();
            IOSleep(500);
            m = card->shown();
            if (n != m) { looked = mk_now_ns(); continue; }
        }
        if (card->stopped) break;
        looked = mk_now_ns();
        for (int i = 0; i < card->heads && !card->stopped; i++) {
            PlugIo io = { card->fbs[i], d, worst };
            const bool lit = card->sleep.monitors(io);
            worst = io.worst;
            if (!lit) continue;
            if (!i) persist_lit(d->mode.width, d->mode.height, d->mode.refresh_mhz);
            mk_console("nvclean: a monitor came: %ux%u lit on the NVIDIA card", d->mode.width, d->mode.height);
        }
        if (fb->several()) {
            PlugIo io = { fb, d, worst };
            io.gated([card] { if (!card->stopped && !card->resting && card->sleep.state == kCardAwake) tellScreens(card); return true; });
        }
    }
    if (d) IOFree(d, sizeof(nvc_display));
    fb->release();
}

// With the gate held, like the lighting before it (CardSleep::monitors).
void NVCleanFB::monitorCame(const nvc_display &d)
{
    const bool other = d.edid_len != s->edidLen || memcmp(d.edid, s->edid, d.edid_len);
    const bool wasGone = !s->told, sized = d.mode.width != s->native.w || d.mode.height != s->native.h;
    displayUp(d);
    s->told = true;
    if (other || wasGone || sized) displayChanged();
}

void NVCleanFB::fill(Mode &n, const nvc_mode &m, uint32_t pitch, uint64_t phys)
{
    n.w = m.width; n.h = m.height; n.pitch = pitch; n.phys = phys;
    n.refreshMilliHz = m.refresh_mhz; n.pclkKHz = m.pclk_khz;
    n.hActive = m.h_active; n.hBlank = (uint16_t)(m.h_total - m.h_active);
    n.hSyncOff = (uint16_t)(m.h_sync_start - m.h_active);
    n.hSyncW = (uint16_t)(m.h_sync_end - m.h_sync_start);
    n.vActive = m.v_active; n.vBlank = (uint16_t)(m.v_total - m.v_active);
    n.vSyncOff = (uint16_t)(m.v_sync_start - m.v_active);
    n.vSyncW = (uint16_t)(m.v_sync_end - m.v_sync_start);
    n.hSyncPos = m.h_sync_pos; n.vSyncPos = m.v_sync_pos;
}

// Every mode's picture lies at the start of the same memory.
Mode NVCleanFB::mode(IODisplayModeID id) const
{
    if (id == kBootMode) return s->boot;
    const nvc_listed *l = id == s->cur ? nullptr : listed(id);
    if (!l) l = past(id);
    if (!l) return s->native;
    Mode m = {};
    nvc_mode told = {};
    modes_tell(&told, l->w, l->h, &l->t);
    fill(m, told, l->pitch, s->native.phys);
    return m;
}

// After a sleep the card starts with the monitor's own choice. The one it had goes on with what it showed, another one with what was chosen for it.
void NVCleanFB::modeAgain(const Shown &was)
{
    uint32_t w = was.w, h = was.h, mhz = was.mhz;
    if (was.monitor != shownNow().monitor && !nvc_head_chosen(s->n, &w, &h, &mhz)) return;
    const nvc_listed *l = modes_lit(s->list, w, h, mhz);
    if (l && l->id != s->cur) setDisplayMode(l->id, 0);
}

void NVCleanFB::displayUp(const nvc_display &d)
{
    fill(s->native, d.mode, d.pitch, d.phys);
    const Mode &n = s->native;
    s->now = d;
    const uint64_t t0 = mk_now_ns();
    const int count = nvc_head_modes(s->n, s->list, &d);
    const nvc_listed *lit = modes_lit(s->list, n.w, n.h, d.shown.mhz);
    mk_log("display: %d modes to choose from (%llu us)", count, (mk_now_ns() - t0) / 1000);
    for (uint32_t i = 0; i < s->list->n; i++) {
        const nvc_listed &l = s->list->m[i];
        mk_log("display: mode %d: %ux%u, %u.%03u Hz%s%s", (int)l.id, l.w, l.h, l.t.mhz / 1000, l.t.mhz % 1000, l.preferred ? ", the monitor's own" : "", &l == lit ? ", lit" : "");
    }

    memcpy(s->edid, d.edid, d.edid_len);
    s->edidLen = d.edid_len;
    // Last, and without the graphics family's gate: normally nobody has opened the framebuffer yet. An open that is
    // waiting in enableController holds that gate, and reads the mode only after it goes on.
    __sync_synchronize();
    s->cur = lit ? lit->id : kNativeMode;
    setProperty("NVCleanNativeMode", n.w << 16 | n.h, 32);

    // The kernel's console follows at the release, at the surface's kernel mapping. If the framebuffer is open,
    // IOFramebuffer moves the console itself when it reads the new mode (displayChanged).
    PE_Video v = {};
    mk_screen sc;
    if (!s->n && !screen_is_open() && mk_boot_screen(&sc) && getPlatform()->getConsoleInfo(&v) == kIOReturnSuccess) {
        v.v_baseAddr = (unsigned long)d.va;
        v.v_rowBytes = n.pitch;
        v.v_width = n.w;
        v.v_height = n.h;
        v.v_depth = 32;
        v.v_offset = v.v_length = 0;
        v.v_rotate = 0;
        screen_move(&v);
    }
}

// ---- the display pipe (AnaScanout.h): AnathemaGA hands WindowServer's frames to this framebuffer ----

// The accelerator matches the card by "AnathemaHeads". WindowServer asks the GPU wrangler for the graphics cards before it
// opens the framebuffer, and keeps that answer: an accelerator that comes only when the display is lit, seconds later,
// is missing from it. So the card is offered at once (nvc_early=0, one screen: only when lit). Nobody uses the accelerator before the
// display is lit: the opens of the framebuffer and of the GPU's user client wait for that, and the display pipe is made
// at the framebuffer's open.
void NVCleanFB::offerCard(const char *when)
{
    if (card->offered) return;
    card->offered = true;
    for (int i = 0; i < card->heads; i++) card->fbs[i]->setProperty(kAnaScanoutVersionKey, (unsigned long long)kAnaScanoutVersion, 32);
    __sync_synchronize();
    card->pci->setProperty("AnathemaGPU3D", true);         // metal_policy.h: Metal and the display pipes, without a boot argument
    card->pci->setProperty("AnathemaPipes", true);
    card->pci->retain();
    desktopPci = card->pci;
    card->pci->setProperty("AnathemaHeads", (unsigned long long)card->heads, 32);      // AnathemaGA waits for as many framebuffers
    card->pci->registerService();          // matched again, now with the property
    mk_log("display pipe: offered to the accelerator %s", when);
}

// ---- taking it back ----

static void accel_names_off(IOPCIDevice *pci)
{
    if (OSIterator *it = pci->getChildIterator(gIOServicePlane)) {
        while (IORegistryEntry *e = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
            if (!e->metaCast("AnathemaGA") || e->getProperty("AnathemaMetalApps")) continue;   // metal_switch.h: only for programs
            e->removeProperty("MetalPluginName");
            e->removeProperty("MetalPluginClassName");
            e->removeProperty("IOAccelDisplayPipeCapabilities");
        }
        it->release();
    }
}

bool nvc_accel_mark_off(IOPCIDevice *pci, const char *failed)
{
    // Two may come at once (the watch here, the gate through a connection): whoever sets the mark does the rest
    static volatile UInt32 marked;
    if (!OSCompareAndSwap(0, 1, &marked)) return false;
    if (failed) pci->setProperty("AnathemaMetalOffWhy", failed);
    __sync_synchronize();
    // Already marked: AnathemaGA did it and has taken its names away itself. By now they can be back, for programs drawn by the processor
    if (pci->getProperty("AnathemaMetalOff")) return true;
    accel_names_off(pci);                               // before the mark: once AnathemaGA sees it, it may name the layer again for those programs
    pci->setProperty("AnathemaMetalOff", true);         // AnathemaGA looks at it at every open and at the end of its start
    pci->setProperty("AnathemaMetal", false);
    accel_names_off(pci);                               // an AnathemaGA that was starting in between
    return true;
}

IOReturn nvc_metal_off(bool noAnswer, bool *did)
{
    if (!desktopPci) return kIOReturnNotAttached;
    *did = nvc_accel_mark_off(desktopPci, noAnswer ? "the card did not do a small job for the Metal layer" : nullptr);
    return kIOReturnSuccess;
}

// failed: it was tried and did not work, which counts against the next start; slow: tried, and the PC did not get to a picture in time, which
// doesn't; else it was not tried.
void NVCleanFB::accelOff(const char *why, bool failed, bool slow)
{
    if (!card->offerPipe || !OSCompareAndSwap(0, 1, &card->accelIsOff)) return;
    desktopOffered = false;
    nvc_accel_mark_off(card->pci, failed ? why : nullptr);
    setProperty("NVCleanAcceleration", why);
    mk_console("nvclean: the desktop is drawn without the card in this start: %s", why);
    mk_trace_pin("acceleration off: %s", why);
    if (failed) picture_line(card->shortLives >= kAccelShortLives ? "The graphics card stopped working. Continuing without it."
                                                               : "The graphics card didn't start. Continuing without it.", true);
    else if (slow) picture_line("The desktop took too long to start. Continuing without the graphics card.", true);
    if (!card->forced) {
        if (failed) persist_accel_result(false, why);
        else if (slow) persist_accel_slow(why);
        else persist_accel_server(false, false);    // not tried after all: a start that is cut off from here on says nothing about the card
    }
    // a plain desktop is drawn into the first surface: it has to be the one that is shown
    bool home = true;
    for (int i = 0; i < card->heads; i++) home &= scan_home(card->fbs[i]->s->pipe);
    if (!home) cardLost("the card's display stopped answering");
}

// The card is gone from under the desktop. RM refuses it for the rest of this start, and what the display engine shows is out of reach, so
// that not even a plain desktop could be seen: the picture stands still. The PC starts again, and the next start is a plain one (accelLost).
void NVCleanFB::cardLost(const char *why)
{
    if (!OSCompareAndSwap(0, 1, &card->restarting)) return;
    if (OSCompareAndSwap(0, 1, &card->accelIsOff)) {
        desktopOffered = false;
        nvc_accel_mark_off(card->pci, why);
        setProperty("NVCleanAcceleration", why);
    }
    const int how = (int)mk_boot_arg("anxcardrestart", 1);
    mk_console("nvclean: %s: %s, the next start draws the desktop without the card", why, how ? "the PC starts again" : "no restart (anxcardrestart=0)");
    mk_trace_pin_error("the card was lost: %s", why);
    if (!card->forced) persist_accel_lost(why, card->begun());
    if (!how) return;
    if (mk_thread_start([](void *) { nvc_restart(); }, nullptr)) nvc_restart();
}

// The time limit of the card's start fired (src/nvos/gpu.c, on a timer's thread); the start itself may never come back. First the
// marks, which WindowServer finds when it goes on; the record may wait for the disk and gets a thread.
void mk_start_ran_late(void)
{
    if (!theFB || lateSeen) return;
    lateSeen = true;
    NVCleanFB::ranLate();
}

void NVCleanFB::ranLate()
{
    if (theFB->card->offerPipe) nvc_accel_mark_off(theFB->card->pci, "the card did not finish starting");
    mk_thread_start([](void *) {
        persist_accel_card(true, !theFB->card->offerPipe || theFB->card->forced);
        theFB->accelOff("the card did not finish starting", true);
    }, nullptr);
}

// On NVCleanGPU's start-up thread, before the card is touched. WindowServer waits for the end of the start (newUserClient).
bool NVCleanFB::recordRead(void *ctx, bool mayStart)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    Card *card = fb->card;
    char why[128] = {}, text[200], id[32];
    int start = kCardStart;
    snprintf(id, sizeof(id), "%04x:%04x/%04x:%04x", card->desc.vendor, card->desc.device, card->desc.subvendor, card->desc.subdevice);
    // before anything else is looked at: a card that hangs in its start is the machine's trouble whoever draws the desktop.
    // The time limit begins after this and after the firmware files are read, so a slow disk does not use it up.
    const int use = persist_accel_start(card->offerPipe, card->forced, id, &start, why, sizeof(why));
    cardLeft = !mayStart;
    if (start == kCardLeave && !mk_boot_arg("nvc_force", 0)) {
        cardLeft = true;
        fb->accelOff(why, false);
        mk_console("nvclean: the card did not finish starting twice in a row: it is left alone, the firmware's picture stays (nvc_accel=1 tries it again)");
        return false;
    }
    if (start == kCardShort) mk_start_limit(kAccelShortS);
    if (!card->offerPipe) return true;
    if (!mk_boot_arg("nvc_mock", 0) && nvc_fw_needs_files(card->desc.family) && !nvc_fw_preload(card->desc.family)) {
        fb->accelOff("NVIDIA's firmware files are not installed", false);
        return true;                                    // the start says which, and ends
    }
    if (card->forced) return true;
    if (use == kAccelUse) {
        if (!mayStart) fb->accelOff("the card is left alone", false);
        return true;
    }
    if (use == kAccelNoRecord) {                        // a loop could not be told from a first try
        fb->accelOff("no record of it can be kept on the disk", false);
        return true;
    }
    snprintf(text, sizeof(text), use == kAccelRests ? "%s; the next start tries once more" : "%s; it stays off", why);
    fb->accelOff(text, false);
    cardLeft = cardLeft || mk_boot_died();              // it hung in the card's own start: not even that
    return !mk_boot_died();
}

// How often a display pipe of this card has been opened: AnathemaGA counts its clients, type 4 are the pipes.
uint32_t NVCleanFB::pipeOpens()
{
    uint32_t n = 0;
    if (OSIterator *it = card->pci->getChildIterator(gIOServicePlane)) {
        while (OSObject *o = it->getNextObject()) {
            IOService *a = o->metaCast("AnathemaGA") ? OSDynamicCast(IOService, o) : nullptr;
            OSObject *p = a ? a->copyProperty("AnathemaGAClientOpens") : nullptr;
            OSDictionary *d = OSDynamicCast(OSDictionary, p);
            if (OSNumber *c = d ? OSDynamicCast(OSNumber, d->getObject("type 4")) : nullptr) n += c->unsigned32BitValue();
            OSSafeReleaseNULL(p);
        }
        it->release();
    }
    return n;
}

// In WindowServer's call, before it has the display: one that comes back too soon for the second time gets a plain one.
void NVCleanFB::serverOpens()
{
    const int pid = proc_selfpid();
    const uint64_t now = mk_now_ns();
    if (pid == card->serverPid) return;
    // Plain from here on: it looks for display pipes for 30 s (CoreDisplay is set to use them, "no display pipes are present"), then it draws
    // by the processor. The picture stands that long, with our line on it (seen on the mock card, 12-24).
    if (card->serverPid && !card->accelIsOff && accelServerGone(card->shortLives, now - card->serverAt))
        accelOff("WindowServer ended twice within seconds", true);
    card->pipesAtOpen = pipeOpens();
    if (s->pipe) scan_look(s->pipe, card->atOpen);
    card->serverPid = pid;
    card->serverAt = now;
    __sync_synchronize();
    card->serverHere = now;
    if (!card->accelIsOff && !card->forced && !card->accelGood && !card->drawnPlain) persist_accel_server(true, false);
}

void NVCleanFB::systemWillShutdown(IOOptionBits spec)
{
    if (s) card->stopped = true;       // the watch must not take a card that is being switched off for a lost one
    if (s && !s->n && s->cur != kBootMode) nvc_display_leave();
    IOFramebuffer::systemWillShutdown(spec);
}

// IOFramebuffer's: WindowServer's connection is closed, by itself or because it ended.
void NVCleanFB::close()
{
    if (s && !s->n) card->serverHere = 0;       // the watch writes it down: the caller may be a program that is being taken down
    // The family may paint the screen black here, with the gate held. After a wake without the card that held a restart up for
    // 44 to 84 s (QEMU). As in tellFamily: without the pointer it leaves it out.
    volatile unsigned char *const picture = fFrameBuffer;
    const bool there = !s || (card->sleep.state == kCardAwake && nvc_card_look(&card->desc) != 0xffffffff);
    if (!there) { mk_log("closed: no card, the screen is not painted black"); fFrameBuffer = nullptr; }
    IOFramebuffer::close();
    if (!there && !fFrameBuffer) fFrameBuffer = picture;
}

static void endServer(int pid)
{
    char name[MAXCOMLEN + 1] = {};
    proc_name(pid, name, sizeof(name));
    if (!strcmp(name, "WindowServer")) proc_signal(pid, SIGKILL);
}

// Its own thread, from the lit display on.
void NVCleanFB::accelWatch(void *ctx)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    Card *card = fb->card;
    Head *s = fb->s;
    uint64_t seen = 0, base = 0, waits = 0, first = 0, firstOpen = 0;
    bool here = false, unused = false;
    unsigned plain = 0;
    CardWatch watch;
    while (!card->stopped && !card->accelIsOff) {
        IOSleep(card->accelGood ? 1000 : 200);
        if (card->pci->getProperty("AnathemaMetalOff")) {  // the gate, or AnathemaGA without a Metal layer on the disk
            char why[128] = {};
            OSObject *p = card->pci->copyProperty("AnathemaMetalOffWhy");
            if (OSString *t = OSDynamicCast(OSString, p)) strlcpy(why, t->getCStringNoCopy(), sizeof(why));
            OSSafeReleaseNULL(p);
            fb->accelOff(why[0] ? why : "no Metal layer or no Vulkan driver for the card is installed", why[0] != 0);
            break;
        }
        const uint64_t at = card->serverHere, now = mk_now_ns(), frames = card->shown();
        // only under a WindowServer: without one nothing stands still, and at a shutdown the card may be switched off after it has gone
        const CardWord word = !at || card->stopped ? kCardAnswers : cardWatch(watch, now, nvc_card_given_up(), [card] { return nvc_card_look(&card->desc); });
        if (word != kCardAnswers) {
            fb->cardLost(word == kCardGivenUp ? "the card stopped answering (Xid 79)" : "the card stopped answering");
            break;
        }
        if (const ServerWord w = at ? serverLost(card->serversLost, nvc_server_lost(), card->serverPid, card->serverEnded) : kServerWell) {
            const int pid = card->serverPid;
            mk_console("nvclean: WindowServer's work on the card was ended: it stands still, so it is started again");
            if (w == kServerPlain) fb->accelOff("WindowServer lost its work on the card twice", true);
            endServer(pid);                             // a new one gets a working device, or a plain display
            continue;
        }
        if (!at) {
            if (here && !card->forced && !card->accelGood) persist_accel_server(false, first && now - first >= kAccelSomeNs);
            here = false;
            continue;
        }
        here = true;
        if (!firstOpen) firstOpen = at;
        if (at != seen) { seen = at; base = frames; waits = first = 0; unused = false; plain = 0; }
        if (frames != base) {
            if (card->drawnPlain) {
                card->drawnPlain = false;
                for (int i = 0; i < card->heads; i++) card->fbs[i]->s->colours.leave();
            }
            if (!first) {
                first = now;
                mk_log("desktop on the card: first picture %llu ms after WindowServer's open", (now - at) / 1000000);
            }
            if (!card->accelGood && now - first >= kAccelGoodNs) {
                card->accelGood = true;
                if (!card->forced) persist_accel_result(true, "");
                mk_log("desktop on the card: good");
            }
        } else if (!card->drawnPlain && fb->pipeOpens() > card->pipesAtOpen) {
            if (!waits) waits = now;
            scan_look(s->pipe, card->points);
            // three times in a row: the first picture that does come through the pipe is in the surface before it is counted
            plain = accelDrawnPlain(card->atOpen, card->points, SCAN_POINTS) ? plain + 1 : 0;
            if (plain >= 3) {
                card->drawnPlain = true;
                picture_over();
                if (!card->forced && !card->accelGood) persist_accel_server(false, false);        // nothing to say about the card
                mk_log("desktop on the card: WindowServer has a display pipe but draws without the card (the shared cache and "
                       "com.apple.CoreDisplay.plist decide that)");
                continue;
            }
            const AccelJobs jobs = accelJobsUnpack(nvc_server_jobs());
            const uint64_t limit = accelPictureLimitNs(firstOpen);
            const AccelWait verdict = accelNoPicture(now - waits, kAccelFirstPictureNs, limit, jobs, nvc_accel_limit_ms());
            if (verdict == kAccelWaits) continue;
            const int pid = card->serverPid;
            accel_no_picture_log(verdict, now - waits, limit, firstOpen, jobs);
            if (verdict == kAccelStuck) fb->accelOff("no picture came from the card", true);
            else fb->accelOff("no picture came in time, the PC is slow", false, true);
            endServer(pid);                             // macOS starts another, which finds a plain display
        } else if (!unused && !card->drawnPlain && !card->accelGood && now - at >= kAccelNoPipeNs) {
            unused = true;                              // an older shared cache, or useIOP=false: nothing to say about the card
            if (!card->forced) persist_accel_server(false, false);
            mk_log("desktop on the card: WindowServer opened no display pipe and draws without the card (the shared cache and "
                   "com.apple.CoreDisplay.plist decide that)");
        }
    }
    fb->release();
}

// nvc_crc=1, for tests: what the head sends, a line whenever it changes. Only while macOS draws without Metal: each look holds flips up.
void NVCleanFB::crcWatch(void *ctx)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    Card *card = fb->card;
    Head *s = fb->s;
    uint32_t was[6] = {}, v[6] = {};        // three checksums, then the table they were sent with: place, name, known
    unsigned looks = 0;
    for (unsigned said = 0; !card->stopped && said < 4000;) {
        const bool plain = fb->drawsPlain() && !(card->resting & 1u << s->n);
        IOSleep(plain ? 30 : 500);
        if (!plain) continue;
        const int has = nvc_head_crc(s->n, v, v + 3);
        looks++;
        if (!has || (!memcmp(v, was, 12) && (!v[5] || !memcmp(v, was, sizeof(v))))) continue;
        char with[48];
        if (!v[5]) snprintf(with, sizeof(with), "tables changing");
        else if (v[3]) snprintf(with, sizeof(with), "table %08x in place %u", v[4], v[3]);
        else snprintf(with, sizeof(with), "no table");
        mk_log("crc: screen %d: %08x %08x %08x (%x) after %u looks, %s", s->n, v[0], v[1], v[2], has, looks, with);
        memcpy(was, v, sizeof(v));
        looks = 0;
        said++;
    }
    fb->release();
}

// The native mode is lit, frames can be shown from now on.
void NVCleanFB::offerDisplay(const nvc_display &d)
{
    if (!card->offerPipe || card->accelIsOff) return;
    s->pipe = scan_create(0, d.va, d.mode.width, d.mode.height, d.pitch);
    retain();
    if (!s->pipe || mk_thread_start(accelWatch, this)) {
        release();
        accelOff("no memory or thread for the display pipe", true);
        return;
    }
    nvc_accel_conn *c = nullptr;
    agpu_device_info *info = (agpu_device_info *)IOMallocZero(sizeof(agpu_device_info));
    if (info && nvc_accel_ready() && nvc_accel_open(&c) == 0) {
        if (nvc_accel_device_info(c, info) == 0 && info->vram_size) {
            card->pci->setProperty("AnathemaVRAMBytes", (unsigned long long)info->vram_size, 64);
            // an accelerator that is there already could not know it when it started
            if (OSIterator *it = card->pci->getChildIterator(gIOServicePlane)) {
                while (OSObject *o = it->getNextObject())
                    if (IOService *a = o->metaCast("AnathemaGA") ? OSDynamicCast(IOService, o) : nullptr)
                        a->setProperty("VRAM,totalMB", (unsigned long long)(info->vram_size >> 20), 32);
                it->release();
            }
        }
        nvc_accel_close(c);
    }
    if (info) IOFree(info, sizeof(agpu_device_info));
    __sync_synchronize();
    card->pci->setProperty("AnathemaDisplayReady", true);
    offerCard("with the display lit");
}

IOReturn NVCleanFB::opScanoutMemory(IOService *fb, IOMemoryDescriptor **md)
{
    NVCleanFB *f = self(fb);
    if (!f || !md) return kIOReturnBadArgument;
    *md = f->getApertureRange(kIOFBSystemAperture);
    return *md ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn NVCleanFB::opShow(IOService *fb, AnaScanoutFrame *f)
{
    NVCleanFB *t = self(fb);
    return t && f ? scan_show(t->s->pipe, f) : kIOReturnBadArgument;
}

bool NVCleanFB::opDone(IOService *fb, uint64_t seq)
{
    NVCleanFB *f = self(fb);
    return !f || scan_done(f->s->pipe, seq);
}

// Console and frames share the one surface, so there is nothing to switch back to.
void NVCleanFB::opRelease(IOService *fb)
{
    if (NVCleanFB *f = self(fb)) scan_release(f->s->pipe);
}

// As IOFramebuffer's own mode set does it: both notices on its work loop.
IOReturn NVCleanFB::opAnnounceMode(IOService *fb)
{
    NVCleanFB *f = self(fb);
    IOWorkLoop *wl = f ? f->getWorkLoop() : nullptr;
    if (!wl) return kIOReturnNotReady;          // not opened yet
    return wl->runAction([](OSObject *o, void *, void *, void *, void *) -> IOReturn {
        NVCleanFB *me = (NVCleanFB *)o;
        IOReturn a = me->deliverFramebufferNotification(kIOFBNotifyDisplayModeWillChange);
        IOReturn b = me->deliverFramebufferNotification(kIOFBNotifyDisplayModeDidChange);
        mk_log("display pipe: mode announced (0x%x, 0x%x)", a, b);
        return kIOReturnSuccess;
    }, f);
}

IOReturn NVCleanFB::opTiming(IOService *fb, AnaScanoutTiming *t)
{
    NVCleanFB *f = self(fb);
    if (!f || !t) return kIOReturnBadArgument;
    const Mode m = f->mode(f->s->cur);
    *t = AnaScanoutTiming();
    t->width = m.w; t->height = m.h;
    t->pixelClock = (uint64_t)m.pclkKHz * 1000;
    t->hBlank = m.hBlank; t->hSyncOffset = m.hSyncOff; t->hSyncWidth = m.hSyncW;
    t->vBlank = m.vBlank; t->vSyncOffset = m.vSyncOff; t->vSyncWidth = m.vSyncW;
    t->refreshMilliHz = m.refreshMilliHz;
    t->flags = kAnaTimingOnline;
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::opSetEvents(IOService *fb, AnaScanoutEventFn *fn, void *arg)
{
    NVCleanFB *f = self(fb);
    return f ? scan_events(f->s->pipe, fn, arg) : kIOReturnBadArgument;
}

// No hardware vertical blank yet: the accelerator runs its timer at the mode's refresh rate.
const AnaScanoutOps NVCleanFB::scanoutOps = {
    kAnaScanoutMagic, kAnaScanoutVersion, sizeof(AnaScanoutOps),
    kAnaScanoutShowCopies | kAnaScanoutDoneEvents | kAnaScanoutDeviceMemory,
    opScanoutMemory, opShow, opDone, opRelease, opAnnounceMode, opTiming, nullptr, nullptr, nullptr, opSetEvents,
};

IOReturn NVCleanFB::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (s && card->offerPipe && name && name->isEqualTo(kAnaScanoutGetOps)) {
        if (!p1) return kIOReturnBadArgument;
        *(const AnaScanoutOps **)p1 = &scanoutOps;
        if (p2) *(uint32_t *)p2 = kAnaScanoutVersion;
        return kIOReturnSuccess;
    }
    if (s && name && name->isEqualTo("AnathemaFBSurfaceBusy")) {        // the accelerator, before it shows a frame (as AnathemaFB)
        if (!p1 || !p2) return kIOReturnBadArgument;
        return scan_surface_busy(s->pipe, *(uint32_t *)p1, (uint64_t *)p2) ? kIOReturnBusy : kIOReturnSuccess;
    }
    return IOFramebuffer::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

// After the hand-over: an already open framebuffer (opened before the start, or after its time limit) reads the modes
// again, and WindowServer follows. One that opens later finds the native mode.
void NVCleanFB::displayChanged()
{
    if (connectProc && connectOn) connectProc(connectTarget, connectRef);
}

void NVCleanFB::stop(IOService *provider)
{
    if (s) s->colours.stop();
    if (s && s->n) { IOFramebuffer::stop(provider); return; }
    if (s) card->stopped = true;
    if (s && s->cur != kBootMode) nvc_display_leave();    // plugWatch lets go of this object at once, or the kext could not be unloaded for a while
    if (s && card->gpu) { card->gpu->end(); card->gpu->detach(provider); OSSafeReleaseNULL(card->gpu); }
    IOFramebuffer::stop(provider);
}

void NVCleanFB::free()
{
    if (s) { s->colours.destroy(); scan_destroy(s->pipe); OSSafeReleaseNULL(s->noScreen); if (s->list) IOFree(s->list, sizeof(nvc_modelist)); IOFree(s, sizeof(Head)); s = nullptr; }
    if (card && card->fbs[0] == this) {
        OSSafeReleaseNULL(card->gpu);
        card->fbs[0] = nullptr;
        for (int i = 1; i < card->heads; i++) OSSafeReleaseNULL(card->fbs[i]);
    }
    if (card && OSDecrementAtomic(&card->users) == 1) IOFree(card, sizeof(Card));
    card = nullptr;
    IOFramebuffer::free();
}

// IOFramebuffer::open tells the accelerator to look for its framebuffers (probeAccelerator), once per controller and
// before enableController. The accelerator starts only when the display is lit, so a WindowServer that is faster than the
// card has to wait here, before the open: waiting inside it, as enableController does, is too late, and the accelerator
// then never makes a display pipe. The family's own newUserClient waits first until matching on the card is over
// (waitQuietController): offerDisplay has started that matching before the wait here ends.
IOReturn NVCleanFB::newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client)
{
    if (type == kIOFBServerConnectType && !anaScreenAllowed("framebuffer")) return kIOReturnNotPrivileged;
    if (s && card->offerPipe && type == kIOFBServerConnectType) {
        screen_client_wait();
        // nvc_settle=MS, to look for what else has to be ready: a pause after the display is lit, before the first open
        static bool settled;
        const uint32_t ms = settled ? 0 : (uint32_t)mk_boot_arg("nvc_settle", 0);
        settled = true;
        if (ms && ms <= 10000) { IOSleep(ms); mk_log("framebuffer client: %u ms pause before the open (nvc_settle)", ms); }
    }
    if (s && type == kIOFBServerConnectType && drawsPlain()) {      // macOS asks before its first table
        setProperty(kIOFBGammaWidthKey, 16, 32);
        setProperty(kIOFBGammaCountKey, 256, 32);
    }
    if (s && !s->n && card->offerPipe && type == kIOFBServerConnectType) serverOpens();
    const IOReturn rc = IOFramebuffer::newUserClient(task, security, type, client);
    if (s && !s->n && rc != kIOReturnSuccess && type == kIOFBServerConnectType) card->serverHere = 0;
    if (rc == kIOReturnSuccess && type == kIOFBServerConnectType) {
        scan_server(task);
        if (s && !s->n) picture_again("after WindowServer's open", !card->offerPipe || card->accelIsOff);
    }
    return rc;
}

IOReturn NVCleanFB::enableController()
{
    // IOFramebuffer::open calls this before anyone gets a mapping of the framebuffer. Nothing may write through BAR1
    // while the GPU starts (mk_screen_hold), so the open waits for it.
    screen_opening();
    // As IONDRVFramebuffer does for a boot display: off, doze, on. The card keeps the machine from sleeping, because
    // bringing it back has never been tried on a real one: nvc_sleep=1 and 2 (cardsleep.h) take that flag away.
    static IOPMPowerState canSleep[3] = {
        { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, 0, 0, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
    };
    static IOPMPowerState states[3] = {
        { kIOPMPowerStateVersion1, kIOPMPreventSystemSleep, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMPreventSystemSleep, 0, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMDeviceUsable | kIOPMPreventSystemSleep, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0,
          0, 0, 0 },
    };
    if (s) OSBitOrAtomic(1u << s->n, &card->powered);
    registerPowerDriver(this, s && card->sleeps ? canSleep : states, 3);
    temporaryPowerClampOn();
    changePowerStateTo(1);
    return kIOReturnSuccess;
}

IODeviceMemory *NVCleanFB::getApertureRange(IOPixelAperture aperture)
{
    if (aperture != kIOFBSystemAperture) return nullptr;
    const Mode m = mode(s->cur);
    return IODeviceMemory::withRange(m.phys, round_page((uint64_t)m.pitch * m.h));
}

// Asked for once, at the first open: it says how much there is for a larger monitor that comes later.
IODeviceMemory *NVCleanFB::getVRAMRange()
{
    if (s->cur == kBootMode) return getApertureRange(kIOFBSystemAperture);
    return IODeviceMemory::withRange(s->n ? s->memAt : s->native.phys, round_page(s->n ? s->memSize : s->now.size));
}

IOReturn NVCleanFB::getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info)
{
    if (!toldMode(id) || !info) return kIOReturnBadArgument;
    const Mode m = mode(id);
    bzero(info, sizeof(*info));
    info->nominalWidth = m.w;
    info->nominalHeight = m.h;
    info->refreshRate = (IOFixed1616)(((uint64_t)m.refreshMilliHz << 16) / 1000);
    info->maxDepthIndex = 0;
    const nvc_listed *l = listed(id);
    info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | ((!l && !past(id)) || (l && l->preferred) ? kDisplayModeDefaultFlag : 0);
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture aperture,
                                        IOPixelInformation *info)
{
    if (!toldMode(id) || depth || aperture != kIOFBSystemAperture || !info) return kIOReturnUnsupportedMode;
    const Mode m = mode(id);
    bzero(info, sizeof(*info));
    info->bytesPerRow = m.pitch;
    info->bytesPerPlane = m.pitch * m.h;
    info->bitsPerPixel = 32;
    info->pixelType = kIORGBDirectPixels;
    info->componentCount = 3;
    info->bitsPerComponent = 8;
    info->componentMasks[0] = 0x00ff0000;
    info->componentMasks[1] = 0x0000ff00;
    info->componentMasks[2] = 0x000000ff;
    strlcpy(info->pixelFormat, IO32BitDirectPixels, sizeof(info->pixelFormat));
    info->activeWidth = m.w;
    info->activeHeight = m.h;
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth)
{
    if (id) *id = s->cur;
    if (depth) *depth = 0;
    return kIOReturnSuccess;
}

// The boot mode alone until the monitor's own is lit, then what NVKMS finds good for this monitor.
IOItemCount NVCleanFB::getDisplayModeCount() { return s->cur != kBootMode && s->list->n ? s->list->n : 1; }

IOReturn NVCleanFB::getDisplayModes(IODisplayModeID *ids)
{
    if (!ids) return kIOReturnBadArgument;
    ids[0] = s->cur;
    if (s->cur != kBootMode) for (uint32_t i = 0; i < s->list->n; i++) ids[i] = s->list->m[i].id;
    return kIOReturnSuccess;
}

// IOFramebuffer has told everybody and hidden the pointer, and reads the mode again afterwards, also when this fails: then the one before is still there.
IOReturn NVCleanFB::setDisplayMode(IODisplayModeID id, IOIndex depth)
{
    if (depth || !validMode(id)) return kIOReturnUnsupportedMode;
    if (id == s->cur) return kIOReturnSuccess;
    const nvc_listed *l = listed(id);
    if (!l) return kIOReturnUnsupportedMode;
    if (!card->sleep.asks([] { return true; })) {      // it sleeps, or it is away: nothing is asked of it
        mk_log("display: mode %d not set: the card is not awake", (int)id);
        return kIOReturnNotReady;
    }
    // Another size: nothing may be drawn with the old one while the memory changes hands
    const bool sized = l->w != s->native.w || l->h != s->native.h;
    if (sized && !scan_rest(s->pipe)) {
        scan_resume(s->pipe);
        mk_log("display: mode %d not set: the display pipe does not stop", (int)id);
        return kIOReturnIOError;
    }
    const int rc = nvc_head_set(s->n, &s->now, s->list, l);
    if (sized && !rc) scan_resize(s->pipe, s->now.mode.width, s->now.mode.height, s->now.pitch);
    if (sized) scan_resume(s->pipe);
    if (rc) {
        mk_log("display: mode %d not set (%d), mode %d stays", (int)id, rc, (int)s->cur);
        return rc == -1 ? kIOReturnUnsupportedMode : rc == -3 ? kIOReturnTimeout : kIOReturnIOError;
    }
    fill(s->native, s->now.mode, s->now.pitch, s->native.phys);
    s->cur = id;
    if (several()) card->mirror.newMode((uint32_t)s->n, mk_now_ns());
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info)
{
    if (!toldMode(id) || !info) return kIOReturnBadArgument;
    const Mode m = mode(id);
    bzero(info, sizeof(*info));
    info->appleTimingID = kIOTimingIDInvalid;
    info->flags = kIODetailedTimingValid;
    IODetailedTimingInformationV2 &t = info->detailedInfo.v2;
    t.pixelClock = t.minPixelClock = t.maxPixelClock = (UInt64)m.pclkKHz * 1000;
    t.horizontalActive = m.hActive;
    t.horizontalBlanking = m.hBlank;
    t.horizontalSyncOffset = m.hSyncOff;
    t.horizontalSyncPulseWidth = m.hSyncW;
    t.verticalActive = m.vActive;
    t.verticalBlanking = m.vBlank;
    t.verticalSyncOffset = m.vSyncOff;
    t.verticalSyncPulseWidth = m.vSyncW;
    t.horizontalSyncConfig = m.hSyncPos ? kIOSyncPositivePolarity : 0;
    t.verticalSyncConfig = m.vSyncPos ? kIOSyncPositivePolarity : 0;
    return kIOReturnSuccess;
}

// IOServiceRequestProbe can also ask to turn the picture. The family would say yes and report a turned size, while our surface stays as it is.
// We cannot turn it, so we say so; the picture as it is (0 degrees) stays allowed.
static constexpr IOOptionBits kSetTransform = 0x400, kRotateFlags = 0xf;    // kIOFBSetTransform, kIOFBRotateFlags: not in the SDK's headers
static constexpr bool asksToTurn(IOOptionBits o) { return (o & kSetTransform) && ((o >> 16) & (kRotateFlags | kIOScaleRotateFlags)); }
static_assert(asksToTurn(0x300400) && asksToTurn(0x600400) && asksToTurn(0x500400), "90, 180 and 270 degrees are refused");
static_assert(asksToTurn(0x100400) && asksToTurn(0x200400) && asksToTurn(0x400400), "so are a swap of the axes and mirrored pictures");
static_assert(asksToTurn(0x30400) && asksToTurn(0x50400) && asksToTurn(0x60400), "and the same in the framebuffer family's own numbers");
static_assert(!asksToTurn(kSetTransform) && !asksToTurn(0) && !asksToTurn(0x300000), "0 degrees and a mere probe go on");

IOReturn NVCleanFB::requestProbe(IOOptionBits options)
{
    return asksToTurn(options) ? kIOReturnUnsupported : IOFramebuffer::requestProbe(options);
}

IOReturn NVCleanFB::getAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t *value)
{
    switch (attribute) {
    case kConnectionEnable:
    case kConnectionCheckEnable:
        if (value) *value = s->told;
        return kIOReturnSuccess;
    case kConnectionFlags:
        if (value) *value = 0;
        return kIOReturnSuccess;
    case kConnectionSupportsHLDDCSense:
        return s->told && s->edidLen ? kIOReturnSuccess : kIOReturnUnsupported;
    default:
        return IOFramebuffer::getAttributeForConnection(index, attribute, value);
    }
}

IOReturn NVCleanFB::setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value)
{
    if (attribute == kConnectionProbe) {        // "Detect Displays", IOServiceRequestProbe. Only an awake card is asked: a start looks by itself
        if (s && card->sleep.asks([] { return true; })) nvc_display_ask();
        return kIOReturnSuccess;
    }
    return IOFramebuffer::setAttributeForConnection(index, attribute, value);
}

// nvc_sleep=2 needs room in the computer's memory for what is in the card's, and gets it while everything still runs: told as a priority
// client, macOS sleeps for certain, and waits for the answer.
static IOReturn sleepHeard(void *, void *, UInt32 type, IOService *, void *arg, vm_size_t)
{
    if (type == kIOMessageSystemWillSleep && arg) {
        IOPowerStateChangeNotification *note = (IOPowerStateChangeNotification *)arg;
        note->returnValue = 25 * 1000000;           // us, at most; the reservation itself gives up after 20 s
        if (mk_thread_start([](void *ref) { nvc_pm_prepare(); acknowledgeSleepWakeNotification(ref); }, note->powerRef)) note->returnValue = 0;
        return kIOReturnSuccess;
    }
    if (type != kIOMessageSystemWillNotSleep && type != kIOMessageSystemHasPoweredOn) return kIOReturnUnsupported;
    nvc_pm_unprepare();
    return kIOReturnSuccess;
}

// Nobody can say no when macOS sleeps, so it is said before: as long as more is in the card's memory than fits, the machine doesn't.
static void sleepRoom(void *)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    IOPMDriverAssertionID no = kIOPMUndefinedDriverAssertionID;
    bool fits = true;
    for (;; IOSleep(10000)) {
        const bool now = nvc_pm_fits() != 0;
        if (now == fits || !root) continue;
        if (no == kIOPMUndefinedDriverAssertionID)
            no = root->createPMAssertion(kIOPMDriverAssertionCPUBit, kIOPMDriverAssertionLevelOff, nullptr, "NVClean: the card's memory does not fit");
        if (no == kIOPMUndefinedDriverAssertionID) continue;
        root->setPMAssertionLevel(no, now ? kIOPMDriverAssertionLevelOff : kIOPMDriverAssertionLevelOn);
        fits = now;
        mk_log("sleep: what is in the card's memory %s", now ? "fits again" : "does not fit into the computer's: the machine does not sleep");
    }
}

static void sleepBegin(void)
{
    static IONotifier *heard;
    if (heard) return;
    heard = registerPrioritySleepWakeInterest(sleepHeard, nullptr);
    if (!heard || mk_thread_start(sleepRoom, nullptr)) mk_log("nvc_sleep=2: no word from macOS before a sleep: the card would be lost in one");
}

struct SleepIo {
    NVCleanFB *fb;
    NVCleanFB::Card *card;
    NVCleanFB::Head *s;
    nvc_display d;
    uint32_t boot0;
    bool lit()
    {
        for (unsigned i = 0; !card->startOver && i < 1200; i++) IOSleep(100);     // the start has a time limit of its own
        if (keeps()) return card->startOver && card->gpu && card->gpu->isUp();     // a call that hangs in it: pm.c
        return card->startOver && s->cur != kBootMode && card->gpu && card->gpu->isUp() && nvc_display_free();
    }
    bool keeps() { return nvc_pm_on(); }
    void rest() { card->gpu->pause(); }
    bool again(bool there) { return card->gpu->goOn(there); }
    void hold() { mk_screen_hold_asleep(); }
    void release() { mk_screen_release(); }
    void displayOff() { nvc_display_stop(); }
    void cardStop() { card->gpu->rest(); }
    bool looks() { if (nvc_mock_injected("pm_answer")) return false; const uint32_t v = keeps() ? nvc_card_peek(&card->desc) : nvc_card_look(&card->desc); return v != 0xffffffff && v == boot0; }
    // macOS gives a card up that was away when it wanted to write the addresses back, at this wake and all later ones
    bool answers() { return looks() || (anaPCIBack(&card->back, card->pci, kIOPCIConfigBaseAddress0, false) && looks()); }
    bool cardStart() { return card->gpu->startAgain(); }
    bool displayOn() { return nvc_display_start(&d) == 0; }
    bool mayRetry() { return !nvc_start_late(); }
    void redraw()
    {
        const NVCleanFB::Shown first = fb->shownNow();
        fb->displayUp(d);
        fb->modeAgain(first);
        fb->displayChanged();
        if (!fb->several()) return;
        NVCleanFB::Shown was[NVC_SCREENS] = {};
        for (int i = 1; i < card->heads; i++) was[i] = card->fbs[i]->shownNow();
        NVCleanFB::lightOthers(card, &d);
        for (int i = 1; i < card->heads; i++) {
            NVCleanFB *o = card->fbs[i];
            if (o->s->cur == kBootMode) continue;
            if (was[i].on) o->modeAgain(was[i]);
            if (o->s->told) o->displayChanged();
        }
        NVCleanFB::tellScreens(card);
    }
    void away()
    {
        mk_log("wake: the card does not answer; the screen stays dark until it does");
        persist_result("away after a sleep");
        if (card->looking) return;
        card->looking = true;
        fb->retain();
        if (mk_thread_start(NVCleanFB::comeBack, fb)) { card->looking = false; fb->release(); }
    }
    void lost() { mk_log("wake: the card did not come back; the screen stays dark until the next start"); persist_result("lost after a sleep"); }
    void ms(unsigned n) { IOSleep(n); }
};

// A card that was away at the wake is asked once a second, with the controller's gate held: no sleep begins in between.
void NVCleanFB::comeBack(void *ctx)
{
    NVCleanFB *fb = (NVCleanFB *)ctx;
    Card *card = fb->card;
    Head *s = fb->s;
    IOWorkLoop *gate = fb->getControllerWorkLoop();
    SleepIo *io = gate ? (SleepIo *)IOMallocZero(sizeof(SleepIo)) : nullptr;
    if (!io) { card->looking = false; fb->release(); return; }
    io->fb = fb; io->card = card; io->s = s; io->boot0 = card->sleepBoot0;
    do IOSleep(1000);
    while (gate->runAction([](OSObject *, void *a, void *, void *, void *) -> IOReturn {
        SleepIo *io = (SleepIo *)a;
        Card *card = io->card;
        if (!card->stopped && !card->powerOff && card->sleep.state == kCardAway && io->answers() && card->sleep.up(*io))
            mk_log("the card answers again: it is started and lit");
        if (!card->stopped && card->sleep.state == kCardAway) return kIOReturnNotReady;
        card->looking = false;     // with the gate held: the next wake that misses the card starts a new one
        return kIOReturnSuccess;
    }, fb, io) == kIOReturnNotReady);
    IOFree(io, sizeof(SleepIo));
    fb->release();
}

// Only passes it on, but it has to lie in this kext: a change of power that takes longer than 45 s is a panic when the function
// belongs to Apple's IOGraphicsFamily, and a line in the log when it belongs to anyone else (IOServicePM.cpp).
IOReturn NVCleanFB::setPowerState(unsigned long state, IOService *who) { return IOFramebuffer::setPowerState(state, who); }

// The family copies the whole picture out of the card's memory before a sleep and back into it after one, with the gate held.
// Where no card answers, every word of that is a bus time-out, or in a VM a trip to the host: 40 s for one screen.
// Without the pointer it leaves the picture out; everybody else asks for null first and waits for the gate.
void NVCleanFB::tellFamily(IOIndex event, bool there)
{
    volatile unsigned char *const picture = fFrameBuffer;
    if (!there) { mk_log("%s: no card, no picture copied", event == kIOFBNotifyWillSleep ? "sleep" : "wake"); fFrameBuffer = nullptr; }
    handleEvent(event, (void *)true);
    if (!there && !fFrameBuffer) fFrameBuffer = picture;
}

// Power states from enableController's table: the head stays lit, but over a system sleep with nvc_sleep=1. 0 is the system's
// sleep, 1 and 2 are the doze and on.
IOReturn NVCleanFB::setAttribute(IOSelect attribute, uintptr_t value)
{
    if (attribute == kIOPowerAttribute) {
        const UInt32 me = s ? 1u << s->n : 0;
        const bool changes = s && card->sleeps && (value == 0) != ((card->resting & me) != 0);
        if (s && (!value || !changes)) s->colours.power(value);
        if (!changes) return kIOReturnSuccess;
        NVCleanFB *first = card->fbs[0];
        SleepIo *io = first ? (SleepIo *)IOMallocZero(sizeof(SleepIo)) : nullptr;
        if (!io) return kIOReturnNoMemory;
        io->fb = first; io->card = card; io->s = first->s;
        if (value == 0) {
            card->resting |= me;
            const uint32_t v = nvc_card_look(&card->desc);
            const bool there = card->sleep.state == kCardAwake && v != 0xffffffff;
            if (there) {
                card->sleepBoot0 = v;
                anaPCIBackForget(&card->back);
                anaPCIBack(&card->back, card->pci, kIOPCIConfigBaseAddress0, true);
            }
            s->sleptAt = s->native.phys;
            tellFamily(kIOFBNotifyWillSleep, there || (s->n && s->cur == kBootMode));
            if ((card->resting & card->powered) == card->powered) {
                card->powerOff = true;
                if (card->sleep.down(*io)) mk_log("sleep: the card is stopped");
            }
            handleEvent(kIOFBNotifyDidSleep);
        } else {
            io->boot0 = card->sleepBoot0;
            const uint64_t t0 = mk_now_ns();
            handleEvent(kIOFBNotifyWillWake);
            if (card->powerOff) {
                card->powerOff = false;
                if (card->sleep.up(*io)) mk_log("wake: the card is started and lit again after %llu ms", (unsigned long long)((mk_now_ns() - t0) / 1000000));
            }
            card->resting &= ~me;
            s->colours.power(value);        // not before: a table is for a head that is lit
            // the family has the old address: a further screen may have got other memory, or none
            const bool own = s->n && s->cur == kBootMode && !s->sleptAt;
            tellFamily(kIOFBNotifyDidWake, own || (card->sleep.state == kCardAwake && io->answers() &&
                                                   (!s->n || (s->cur != kBootMode && s->native.phys == s->sleptAt))));
        }
        IOFree(io, sizeof(SleepIo));
        return kIOReturnSuccess;
    }
    if (attribute == kIOMirrorAttribute && s && several()) card->mirror.inMirror((uint32_t)s->n);
    return IOFramebuffer::setAttribute(attribute, value);
}

IOReturn NVCleanFB::setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data)
{
    if (!s || !drawsPlain()) {
        static unsigned said;
        if (said < 3) { said++; mk_log("colours: a table of %u x %u, %u bits while the desktop is drawn on the card: not used", channels, count, width); }
        return IOFramebuffer::setGammaTable(channels, count, width, data);
    }
    return s->colours.table(channels, count, width, data) ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn NVCleanFB::getDDCBlock(IOIndex, UInt32 block, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length)
{
    // block numbers start at 1
    if (!data || !length || block < 1 || block > s->edidLen / 128) return kIOReturnBadArgument;
    IOByteCount n = *length < 128 ? *length : 128;
    memcpy(data, s->edid + (block - 1) * 128, n);
    *length = n;
    return kIOReturnSuccess;
}

bool NVCleanFB::isConsoleDevice()
{
    PE_Video v = {};
    if (getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess) return false;
    // a physical address with bit 0 set from the booter, or the kernel mapping displayUp gave it
    uint64_t base = (uint64_t)v.v_baseAddr & ~1ULL, phys = mk_mapped_phys((const void *)v.v_baseAddr);
    if (phys) base = phys;
    return base >= card->desc.bar[1].phys && base < card->desc.bar[1].phys + card->desc.bar[1].size;
}

IOReturn NVCleanFB::registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
                                             void **interruptRef)
{
    if (type != kIOFBConnectInterruptType) return IOFramebuffer::registerForInterruptType(type, proc, target, ref, interruptRef);
    connectProc = proc;
    connectTarget = target;
    connectRef = ref;
    connectOn = true;
    if (interruptRef) *interruptRef = &connectProc;
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::unregisterInterrupt(void *interruptRef)
{
    if (interruptRef != &connectProc) return IOFramebuffer::unregisterInterrupt(interruptRef);
    connectProc = nullptr;
    connectOn = false;
    return kIOReturnSuccess;
}

IOReturn NVCleanFB::setInterruptState(void *interruptRef, UInt32 state)
{
    if (interruptRef != &connectProc) return IOFramebuffer::setInterruptState(interruptRef, state);
    connectOn = state != 0;
    return kIOReturnSuccess;
}
