// gpu.cpp: NVCleanGPU, the GPU core apart from the display, and the checks made before the card is taken.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <libkern/version.h>
#include <libkern/OSKextLib.h>
#include "kext.h"
#include "../accel.h"

OSDefineMetaClassAndStructors(NVCleanGPU, IOService)

// ---- the host bridge's windows (_CRS) ----------------------------------------------------------------------------
struct Win { uint64_t lo, hi; };

// The memory windows in an ACPI resource template (DWord, QWord and Extended address space descriptors of memory
// type, and 32-bit fixed memory ranges).
static unsigned crsWindows(const uint8_t *p, size_t n, Win *w, unsigned max)
{
    unsigned k = 0;
    size_t i = 0;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, p + o, 4); return (uint64_t)v; };
    auto u64 = [&](size_t o) { uint64_t v; memcpy(&v, p + o, 8); return v; };
    while (i < n && k < max) {
        uint8_t tag = p[i];
        if (!(tag & 0x80)) {                        // small item
            if ((tag >> 3) == 0x0f) break;          // end tag
            i += 1 + (tag & 7);
            continue;
        }
        if (i + 3 > n) break;
        size_t len = p[i + 1] | (size_t)p[i + 2] << 8, d = i + 3;
        if (d + len > n) break;
        switch (tag) {
        case 0x86: if (len >= 9) w[k++] = { u32(d + 1), u32(d + 1) + u32(d + 5) - 1 }; break;
        case 0x87: if (len >= 23 && p[d] == 0) w[k++] = { u32(i + 10), u32(i + 14) }; break;
        case 0x8a: if (len >= 43 && p[d] == 0) w[k++] = { u64(i + 14), u64(i + 22) }; break;
        case 0x8b: if (len >= 53 && p[d] == 0) w[k++] = { u64(i + 16), u64(i + 24) }; break;
        }
        i = d + len;
    }
    return k;
}

// The first ACPI device above the card in the service plane is the host bridge (PNP0A08/PNP0A03).
static IOACPIPlatformDevice *hostBridge(IOService *s)
{
    for (IOService *p = s->getProvider(); p; p = p->getProvider())
        if (IOACPIPlatformDevice *a = OSDynamicCast(IOACPIPlatformDevice, p)) return a;
    return nullptr;
}

static const char *const kBarName[3] = { "BAR0 (registers)", "BAR1 (framebuffer window)", "BAR3 (instance memory)" };
static const uint8_t kBarReg[3] = { kIOPCIConfigBaseAddress0, kIOPCIConfigBaseAddress1, kIOPCIConfigBaseAddress3 };

static bool checkBars(IOPCIDevice *pci, nvc_gpu_desc *d);

bool nvc_check_device(IOPCIDevice *pci, nvc_gpu_desc *d)
{
    bzero(d, sizeof(*d));
    d->pci = (mk_pci *)pci;
    d->bus = pci->getBusNumber();
    d->dev = pci->getDeviceNumber();
    d->fn = pci->getFunctionNumber();
    d->vendor = pci->configRead16(kIOPCIConfigVendorID);
    d->device = pci->configRead16(kIOPCIConfigDeviceID);
    d->subvendor = pci->configRead16(kIOPCIConfigSubSystemVendorID);
    d->subdevice = pci->configRead16(kIOPCIConfigSubSystemID);

    for (int b = 0; b < 3; b++) {
        IODeviceMemory *m = pci->getDeviceMemoryWithRegister(kBarReg[b]);
        if (!m || !m->getLength()) {
            mk_log("%02x:%02x.%x: %s has no address assigned: leaving the card to the firmware framebuffer", d->bus,
                   d->dev, d->fn, kBarName[b]);
            return false;
        }
        // The address the card decodes, from its own registers: BAR1 and BAR3 are 64-bit, their upper half is in the
        // next register. getPhysicalAddress() is the old 32-bit interface and cuts an address above 4 GB to its low
        // half; the 64-bit segment query is compared against the registers.
        uint32_t lo = pci->configRead32(kBarReg[b]);
        bool is64 = (lo & 1) == 0 && ((lo >> 1) & 3) == 2;
        uint32_t hi = is64 ? pci->configRead32(kBarReg[b] + 4) : 0;
        uint64_t cfg = ((uint64_t)hi << 32) | (lo & ~0xfULL);
        uint64_t iokit = m->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        d->bar[b].phys = cfg;
        d->bar[b].size = m->getLength();
        mk_log("%s: 0x%llx, %llu MiB (%s, %sprefetchable; IOKit says 0x%llx)", kBarName[b], cfg, d->bar[b].size >> 20,
               is64 ? "64-bit" : "32-bit", (lo & 8) ? "" : "not ", iokit);
        mk_trace_pin("%s: 0x%llx +%lluM %s%s, IOKit 0x%llx", kBarName[b], cfg, d->bar[b].size >> 20, is64 ? "64-bit" : "32-bit",
                 (lo & 8) ? " pref" : "", iokit);
        if (iokit != cfg)
            mk_trace_pin_error("%s: config registers say 0x%llx, IOKit 0x%llx: using the registers", kBarName[b], cfg, iokit);
        if (!cfg) {
            mk_log("%s reads as address 0: leaving the card to the firmware framebuffer", kBarName[b]);
            return false;
        }
    }
    // The boot screen address from the platform may be cut to 32 bits the same way. Not looked for on a card without
    // outputs: another card's boot screen below 4 GB can equal the low half of this BAR1.
    d->headless = pci->configRead16(kIOPCIConfigClassCode + 1) == 0x0302;
    if (!d->headless) mk_boot_screen_rebase(pci, d->bar[1].phys, d->bar[1].size);

    if (!checkBars(pci, d)) return false;
    return nvc_gpu_family(d) != 0;
}

// ---- where the BARs may be ---------------------------------------------------------------------------------------
// The host bridge's memory windows (_CRS) and the ranges the board uses for memory-mapped PCI configuration (ACPI
// MCFG). A BAR must lie inside a window and clear of every MCFG range: on this AMD board MCFG is 0xf0000000-0xf7ffffff
// and lies inside the 32-bit _CRS window, so a BAR placed there passes the _CRS test while every CPU access to it
// goes to PCI configuration space instead of the card.
static Win gWin[32], gEcam[8];
static unsigned gNWin, gNEcam;
static bool gHaveCrs;

static void loadWindows(IOPCIDevice *pci)
{
    gNWin = gNEcam = 0;
    gHaveCrs = false;
    IOACPIPlatformDevice *hb = hostBridge(pci);
    OSObject *crs = nullptr;
    if (hb && hb->evaluateObject("_CRS", &crs) == kIOReturnSuccess && OSDynamicCast(OSData, crs)) {
        OSData *data = (OSData *)crs;
        gNWin = crsWindows((const uint8_t *)data->getBytesNoCopy(), data->getLength(), gWin, 32);
        gHaveCrs = true;
    } else {
        mk_trace_pin_error("host bridge %s: no _CRS", hb ? hb->getName() : "(none above the card)");
    }
    OSSafeReleaseNULL(crs);
    for (unsigned k = 0; k < gNWin; k++) mk_trace_pin("_CRS window %u: 0x%llx-0x%llx", k, gWin[k].lo, gWin[k].hi);

    OSDictionary *tables = OSDynamicCast(OSDictionary, IOService::getPlatform()->getProperty("ACPI Tables"));
    OSData *mcfg = tables ? OSDynamicCast(OSData, tables->getObject("MCFG")) : nullptr;
    if (mcfg) {
        const uint8_t *p = (const uint8_t *)mcfg->getBytesNoCopy();
        size_t n = mcfg->getLength();
        for (size_t o = 44; o + 16 <= n && gNEcam < 8; o += 16) {
            uint64_t base;
            memcpy(&base, p + o, 8);
            uint8_t b0 = p[o + 10], b1 = p[o + 11];
            gEcam[gNEcam] = { base + ((uint64_t)b0 << 20), base + (((uint64_t)b1 + 1) << 20) - 1 };
            mk_trace_pin("MCFG (PCI config space) 0x%llx-0x%llx, buses %u-%u", gEcam[gNEcam].lo, gEcam[gNEcam].hi, b0, b1);
            gNEcam++;
        }
    } else {
        mk_trace_pin_error("no ACPI MCFG table found: cannot check the BARs against PCI configuration space");
    }
}

static bool insideWindow(uint64_t lo, uint64_t hi)
{
    if (!gHaveCrs) return true;
    for (unsigned k = 0; k < gNWin; k++) if (lo >= gWin[k].lo && hi <= gWin[k].hi) return true;
    return false;
}

static bool overlapsEcam(uint64_t lo, uint64_t hi)
{
    for (unsigned k = 0; k < gNEcam; k++) if (lo <= gEcam[k].hi && hi >= gEcam[k].lo) return true;
    return false;
}

static bool barUsable(const nvc_gpu_desc *d, int b, bool quiet)
{
    uint64_t lo = d->bar[b].phys, hi = lo + d->bar[b].size - 1;
    bool in = insideWindow(lo, hi), ecam = overlapsEcam(lo, hi);
    if (!quiet && !in) mk_trace_pin_error("%s 0x%llx-0x%llx is outside every host bridge window", kBarName[b], lo, hi);
    if (!quiet && ecam) mk_trace_pin_error("%s 0x%llx-0x%llx overlaps PCI configuration space (MCFG)", kBarName[b], lo, hi);
    return in && !ecam;
}

// How much of BAR1, from its start, the CPU can reach: the part inside the root port's window (PCI-to-PCI bridge
// spec: memory window 0x20, prefetchable window 0x24 with its upper halves at 0x28/0x2c) and below the CPU's physical
// address width (CPUID 0x80000008) and XNU's 16 TiB limit. Cards with a large or resizable BAR1 can be placed partly outside either, and
// CPU writes there go nowhere; RM is then told to use only the part reached (src/nvos/gpu.c, bar1_window).
static uint64_t bar1Reach(IOPCIDevice *rp, const nvc_gpu_desc *d)
{
    uint64_t lo = d->bar[1].phys, size = d->bar[1].size, reach = size;
    if (rp) {
        uint32_t m = rp->configRead32(0x20), p = rp->configRead32(0x24);
        bool p64 = (p & 0xf) == 1;
        uint64_t mlo = (uint64_t)(m & 0xfff0) << 16, mhi = ((uint64_t)((m >> 16) & 0xfff0) << 16) | 0xfffff;
        uint64_t plo = ((uint64_t)(p & 0xfff0) << 16) | (p64 ? (uint64_t)rp->configRead32(0x28) << 32 : 0);
        uint64_t phi = ((uint64_t)((p >> 16) & 0xfff0) << 16) | 0xfffff | (p64 ? (uint64_t)rp->configRead32(0x2c) << 32 : 0);
        uint64_t in = 0;
        if (phi > plo && lo >= plo && lo <= phi) in = phi - lo + 1;
        else if (mhi > mlo && lo >= mlo && lo <= mhi) in = mhi - lo + 1;
        if (!in) {
            // the boot screen in BAR1 works, so the port does forward it: these registers were not read as meant
            mk_trace_pin_error("BAR1 0x%llx is in neither root port window as read: not cut", lo);
        } else if (in < reach) {
            reach = in;
            mk_trace_pin_error("BAR1 0x%llx +%llu MB: the root port forwards only %llu MB of it", lo, size >> 20, in >> 20);
        }
    }
    uint32_t a = 0x80000000, b, c, dd;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(dd));
    if (a >= 0x80000008) {
        a = 0x80000008;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(dd));
        uint32_t bits = a & 0xff;
        // and below 2^44: XNU's 32-bit page numbers cannot describe a physical page above 16 TiB
        uint64_t top = bits >= 44 ? (1ULL << 44) : (1ULL << bits);
        if (bits && lo + reach > top) {
            reach = lo < top ? top - lo : 0;
            mk_trace_pin_error("BAR1 0x%llx +%llu MB: the CPU addresses %u bits, it reaches %llu MB of it", lo, size >> 20,
                               bits, reach >> 20);
        }
    }
    return reach;
}

// true when the card may be taken as a framebuffer (BAR0 and BAR1 usable); d->bars_ok when the GPU may be started
static bool checkBars(IOPCIDevice *pci, nvc_gpu_desc *d)
{
    loadWindows(pci);
    bool ok[3];
    for (int b = 0; b < 3; b++) ok[b] = barUsable(d, b, false);
    d->bars_ok = ok[0] && ok[1] && ok[2];
    // the root port above the card: its windows, read only (secondary bus must be the card's)
    IOService *bridge = pci->getProvider();
    IOPCIDevice *rp = bridge ? OSDynamicCast(IOPCIDevice, bridge->getProvider()) : nullptr;
    if (rp && rp->configRead8(0x19) == d->bus)
        mk_trace_pin("root port %02x:%02x.%x: memory window reg 0x%08x, prefetchable 0x%08x upper 0x%08x/0x%08x",
                     rp->getBusNumber(), rp->getDeviceNumber(), rp->getFunctionNumber(), rp->configRead32(0x20),
                     rp->configRead32(0x24), rp->configRead32(0x28), rp->configRead32(0x2c));
    d->bar1_reach = bar1Reach(rp && rp->configRead8(0x19) == d->bus ? rp : nullptr, d);
    mk_trace_pin("BARs usable: BAR0 %s, BAR1 %s, BAR3 %s", ok[0] ? "yes" : "NO", ok[1] ? "yes" : "NO", ok[2] ? "yes" : "NO");
    mk_console("nvclean: BAR0 0x%llx %s, BAR1 0x%llx %s, BAR3 0x%llx %s (%u bridge windows, %u MCFG ranges)",
               d->bar[0].phys, ok[0] ? "ok" : "NOT usable", d->bar[1].phys, ok[1] ? "ok" : "NOT usable",
               d->bar[2].phys, ok[2] ? "ok" : "NOT usable", gNWin, gNEcam);
    if (!ok[0]) {
        mk_console("nvclean: the card's registers (BAR0 0x%llx) are not reachable; leaving the boot screen. "
                   "Check Above 4G Decoding.", d->bar[0].phys);
        return false;
    }
    return true;
}

// ---- NVCleanGPU ---------------------------------------------------------------------------------------------------
NVCleanGPU *NVCleanGPU::create(IOPCIDevice *pci, const nvc_gpu_desc *desc)
{
    NVCleanGPU *g = OSTypeAlloc(NVCleanGPU);
    if (!g) return nullptr;
    if (!g->init()) { g->release(); return nullptr; }
    g->pci = pci;
    g->desc = *desc;
    g->setName("NVCleanGPU");
    return g;
}

bool NVCleanGPU::setUpInterrupt()
{
    int index = 0, msi = -1, type = 0;
    for (int i = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
        if (type & kIOInterruptTypePCIMessaged) { msi = i; break; }
    if (msi >= 0) index = msi;
    irqLoop = IOWorkLoop::workLoop();
    if (!irqLoop) return false;
    irqBack = IOTimerEventSource::timerEventSource(this, interruptBack);
    if (!irqBack || irqLoop->addEventSource(irqBack) != kIOReturnSuccess) { OSSafeReleaseNULL(irqBack); return false; }
    irq = IOInterruptEventSource::interruptEventSource(this, interrupt, pci, index);
    if (!irq || irqLoop->addEventSource(irq) != kIOReturnSuccess) { OSSafeReleaseNULL(irq); return false; }
    desc.msi = msi >= 0;
    irq->enable();
    mk_log("interrupts: %s (index %d), delivered on a thread", msi >= 0 ? "MSI" : "INTx", index);
    mk_trace("interrupts: %s (index %d)", msi >= 0 ? "MSI" : "INTx", index);
    return true;
}

// On the event source's work loop thread, never in the primary interrupt: the resource manager's handler takes
// sleeping locks. An interrupt that never stops (irqguard.h) is left alone for a while and RM goes on by polling (its
// GSP message queue does not need the interrupt).
void NVCleanGPU::interrupt(OSObject *owner, IOInterruptEventSource *src, int)
{
    NVCleanGPU *g = (NVCleanGPU *)owner;
    mk_stack_probe("interrupt");
    const int what = nvc_irq_message(&g->irqGuard, g->desc.msi, nvc_gpu_interrupt, mk_now_ns);
    if (what == NVC_IRQ_PAUSED) return;
    const uint64_t now = mk_now_ns();
    if (now - g->irqTraceNs >= 100000000ULL) {
        g->irqTraceNs = now;
        mk_trace("irq: %u from the GPU, %u not", g->irqGuard.all_ours, g->irqGuard.all_not_ours);
    }
    if (what == NVC_IRQ_STUCK) {
        src->disable();                 // the pause itself is kept by irqguard.h
        mk_trace_error("irq: %u unclaimed interrupts in one second, %u claimed: off for %u ms", g->irqGuard.not_ours, g->irqGuard.ours, g->irqGuard.pause_ms);
        mk_console("nvclean: interrupt storm from the card (%u unclaimed, %u claimed in a second); its interrupt is off for %u s",
                   g->irqGuard.not_ours, g->irqGuard.ours, g->irqGuard.pause_ms / 1000);
        g->irqBack->setTimeoutMS(g->irqGuard.pause_ms);
    } else if (what == NVC_IRQ_BUSY) {
        mk_log("irq: busy: %u unclaimed among %u claimed interrupts within a second (messages of events cleared already)",
               g->irqGuard.not_ours, g->irqGuard.ours);
    }
}

// Messages that came meanwhile are lost, and the card sends none for what is pending already: RM looks once.
void NVCleanGPU::interruptBack(OSObject *owner, IOTimerEventSource *)
{
    NVCleanGPU *g = (NVCleanGPU *)owner;
    if (!nvc_irq_resume(&g->irqGuard, mk_now_ns())) return;
    g->irq->enable();
    nvc_gpu_interrupt();
    mk_console("nvclean: the card's interrupt is on again after %u ms", g->irqGuard.pause_ms);
}

void NVCleanGPU::progress(void *ctx, const char *stage, int done, int ok)
{
    if (done && !ok) mk_log("stage failed: %s", stage);
}

bool NVCleanGPU::begin(UpFn fn, void *ctx, RecordFn record)
{
    upFn = fn;
    recordFn = record;
    upCtx = ctx;
    pci->retain();      // never given back: RM reads the card's config space through it and is not stopped once it runs
    pci->setMemoryEnable(true);
    pci->setBusMasterEnable(true);
    if (!setUpInterrupt()) { mk_log("no interrupt source"); persist_not_started("interrupt"); return false; }
    retain();
    // Never given back once the thread runs: RM's threads, timers and the card's writes into memory go on without this object, and
    // an unload would take the code away under them. It is refused instead ("outstanding references").
    OSKextRetainKextWithLoadTag(OSKextGetCurrentLoadTag());
    if (mk_thread_start(thread, this)) {
        OSKextReleaseKextWithLoadTag(OSKextGetCurrentLoadTag());
        release();
        mk_log("no start-up thread");
        return false;
    }
    return true;
}

void NVCleanGPU::thread(void *arg)
{
    NVCleanGPU *g = (NVCleanGPU *)arg;
    uint64_t t0 = mk_now_ns();
    bool ok = false;
    // the record across resets needs the Data volume; the boot screen shows meanwhile
    const int opened = persist_open(30000);
    mk_stack_report("state file");     // the Data volume's open and read on this thread
    reset_reason_note();
    const bool rests = g->recordFn && !g->recordFn(g->upCtx, opened == 0) && opened == 0;
    if (rests) {
        mk_console("nvclean: the last start stopped while starting the card: leaving it alone for this one");
        mk_trace_pin("the last start stopped while starting the card: left alone for this one");
        persist_result("skipped");
    } else if (opened != 0) {
        mk_console("nvclean: the card did not finish starting in the last boots: leaving it alone for this boot. The next "
                   "boot tries once more; nvc_force=1 always starts it, nvc=0 never.");
        mk_trace_pin("the card did not finish starting in the last boots: left alone for this boot");
    } else if (!g->desc.bars_ok) {
        mk_console("nvclean: the card's memory windows are not usable where they are; not starting the GPU");
        mk_breadcrumb("BAR check");
        persist_result("failed");
    } else {
        mk_trace_watch(1);
        if (!g->desc.headless) panic_watch_start(g);      // it draws on this card's boot screen
        ok = nvc_gpu_start(&g->desc, progress, g) == 0;
        if (!ok) persist_result("failed");
    }
    const bool clients = ok && !g->noClients && gpuclient_init();
    g->up = ok;
    if (ok) {
        if (!g->noClients) nvc_power_watch();   // it asks RM from a thread of its own, which a sleep would not stop
        g->setProperty("NVCleanGPUUp", true);
        // user space finds the GPU interface by this property (AnathemaGPU.h): only when RM can take its clients
        if (clients && (nvc_accel_ready() || nvc_accel_mock())) g->setProperty(AGPU_SERVICE_PROPERTY, (unsigned long long)AGPU_ABI_MAJOR, 32);
        // a card without outputs: Metal reaches it through an accelerator of its own (AnathemaAccel, metal_policy.h),
        // which matches the PCI device by "AnathemaRender"
        const bool metal = g->desc.headless && clients && nvc_accel_ready();
        if (metal) g->setProperty("AnathemaGPU3D", true);
        g->registerService();
        if (metal) {
            if (uint64_t vram = nvc_accel_vram()) g->pci->setProperty("AnathemaVRAMBytes", vram, 64);
            g->pci->setProperty("AnathemaRender", true);
            g->pci->registerService();
            nvc_perf_log();
        }
    }
    mk_stack_report(ok ? "GPU up" : "GPU not started");
    mk_log("GPU %s after %llu ms", ok ? "up" : "not started", (unsigned long long)((mk_now_ns() - t0) / 1000000));
    if (ok) nvc_stack_report("at the start");
    if (g->upFn) g->upFn(g->upCtx, ok);
    panic_watch_over(ok);
    mk_trace_watch(0);
    // the record stays open a while: what RM reports after the start (watchdog, Xid errors) is still written
    uint64_t linger = mk_boot_arg("nvc_linger", 120);
    if (ok && linger) {
        mk_trace("start finished; the record stays open for %llu s", linger);
        // in 5 s steps: the deepest stack use of the display, interrupt and client threads meanwhile
        for (uint64_t s = 0; s < (linger > 3600 ? 3600 : linger); s += 5) { IOSleep(5000); mk_stack_report("open"); }
        nvc_stack_report("after that");
    }
    for (unsigned s = 0; nvc_gputest_busy() && s < 1200; s++) IOSleep(1000);     // its file needs the record's context
    mk_trace_sync(MK_SYNC_NONE, 0);
    panic_watch_end();
    persist_close();
    g->release();
}

// nvc_sleep=1 only. There are no clients (noClients), so nothing but the display used the card, and that is off.
void NVCleanGPU::rest()
{
    up = false;
    nvc_gpu_stop();         // RM still takes interrupts while it stops the card
    if (irqBack) irqBack->cancelTimeout();
    if (irq) irq->disable();
}

bool NVCleanGPU::startAgain()
{
    // IOPCIFamily has put the config space back, MSI included; these two are ours
    pci->setMemoryEnable(true);
    pci->setBusMasterEnable(true);
    if (irq) irq->enable();
    up = nvc_gpu_start(&desc, progress, this) == 0;
    if (!up) {
        if (irqBack) irqBack->cancelTimeout();
        if (irq) irq->disable();
    }
    return up;
}

// nvc_sleep=2. up stays: a program that connects now waits at the driver's gate, as those do that are there.
void NVCleanGPU::pause()
{
    nvc_pm_down();
    if (irqBack) irqBack->cancelTimeout();
    if (irq) irq->disable();
}

bool NVCleanGPU::goOn(bool there)
{
    if (there) {
        pci->setMemoryEnable(true);
        pci->setBusMasterEnable(true);
        if (irq) irq->enable();
    }
    if (nvc_pm_up(there) == 0) return true;
    up = false;
    if (irqBack) irqBack->cancelTimeout();
    if (there && irq) irq->disable();
    if (there) pci->setBusMasterEnable(false);      // what it may still be at does not reach the memory
    return false;
}

// No new connections. Those there are hold nothing of this object, and what they do hold, RM, goes on (nvc_gpu_start).
void NVCleanGPU::end()
{
    ended = true;
    if (irqBack) { irqBack->cancelTimeout(); if (irqLoop) irqLoop->removeEventSource(irqBack); }     // first: it switches irq on
    if (irq) { irq->disable(); if (irqLoop) irqLoop->removeEventSource(irq); }
}

void NVCleanGPU::free()
{
    OSSafeReleaseNULL(irqBack);
    OSSafeReleaseNULL(irq);
    OSSafeReleaseNULL(irqLoop);
    IOService::free();
}

// ---- NVCleanRender ------------------------------------------------------------------------------------------------
OSDefineMetaClassAndStructors(NVCleanRender, IOService)

// The driver is built for one kernel: macOS 27.3 (Darwin 27.3, xnu-13432.61.2).
bool nvc_kernel_ok(void)
{
    if ((version_major == 27 && version_minor == 3) || mk_boot_arg("nvc_anykernel", 0)) return true;
    mk_log("built for macOS 27.3 (Darwin 27.3), running on Darwin %d.%d (%s): not taking the card", version_major,
           version_minor, version);
    return false;
}

IOService *NVCleanRender::probe(IOService *provider, SInt32 *score)
{
    mk_init();
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return nullptr;
    keep_card(pci, false);
    if (!mk_boot_arg("nvc", 1) || !nvc_kernel_ok()) return nullptr;
    nvc_gpu_desc d;
    pci->setMemoryEnable(true);
    if (!nvc_check_device(pci, &d) || !d.headless) return nullptr;
    // Turing and Blackwell cards without outputs were always left alone, and none has been tried. Ada laptops come here only
    // with nvc_untested=1 (family.c)
    if (d.family != NVC_FAMILY_GA10X_AD10X && d.family != NVC_FAMILY_AD10X && !mk_boot_arg("nvc_render", 0)) {
        mk_log("10de:%04x has no outputs, and that has only been tried on Ampere: not taking it (nvc_render=1 tries it)", d.device);
        return nullptr;
    }
    return IOService::probe(provider, score);
}

bool NVCleanRender::start(IOService *provider)
{
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    nvc_gpu_desc d;
    if (!pci || !IOService::start(provider) || !nvc_check_device(pci, &d)) return false;
    keep_card(pci, true);
    mk_console("nvclean: 10de:%04x without outputs; GPU start %s", d.device, d.bars_ok ? "follows" : "skipped (BARs not usable)");
    persist_init(this);
    gpu = NVCleanGPU::create(pci, &d);
    if (!gpu || !gpu->attach(pci)) { mk_log("no GPU service"); OSSafeReleaseNULL(gpu); return false; }
    retain();       // for gpuUp
    if (!gpu->begin(gpuUp, this)) { release(); mk_log("the GPU start did not begin"); }
    return true;
}

// On NVCleanGPU's start-up thread.
void NVCleanRender::gpuUp(void *ctx, bool up)
{
    if (up) {
        mk_breadcrumb("GPU up");
        mk_console("nvclean: the NVIDIA card is up, for GPU work only");
        persist_result("ok");
    }
    ((NVCleanRender *)ctx)->release();
}

void NVCleanRender::stop(IOService *provider)
{
    if (gpu) { gpu->end(); gpu->detach(provider); }
    IOService::stop(provider);
}

void NVCleanRender::free()
{
    OSSafeReleaseNULL(gpu);
    IOService::free();
}

// cardLost: launchd takes a SIGTERM from the kernel as a shutdown "initiated by kernel", ends the programs and the disks in order and starts the PC
// again (27.3: 10 s to the restart in a headless one; no program can send it that signal). Nobody can be asked first, for nothing can be
// seen any more. A program that waits for the card may hold it up: the picture has been gone for some seconds already, and it must not
// stand still for more than a minute. anxcardrestart=2, a test: only the reset at the end of that time.
void nvc_restart(void)
{
    if (mk_boot_arg("anxcardrestart", 1) != 2) proc_signal(1, SIGTERM);
    IOSleep(45000);
    mk_console("nvclean: macOS did not restart within 45 s: the machine is reset");
    PEHaltRestart(kPERestartCPU);
}
