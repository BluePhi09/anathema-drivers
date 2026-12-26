// AnathemaCPPC: turns on AMD's hardware P-states (CPPC). Apple's XCPM drives Intel's registers only, and without CPPC
// the processor takes a few hundred milliseconds of load before it leaves its base clock. Written from AMD's register
// description. Boot-arg anxcppc=0 leaves the processor as the firmware set it up.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <pexpert/pexpert.h>
#include "cppc.h"

extern "C" {    // com.apple.kpi.unsupported, in no public header
void mp_rendezvous_no_intrs(void (*action)(void *), void *arg);
int cpu_number(void);
int rdmsr_carefully(uint32_t msr, uint32_t *lo, uint32_t *hi);    // 0, or 1 when the MSR faults
}

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
static void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

struct Count { SInt32 cpus, bad; };

static uint32_t myRequest() {
    uint32_t cap, enable, hi;
    if (rdmsr_carefully(kMsrCppcCap, &cap, &hi) || rdmsr_carefully(kMsrCppcEnable, &enable, &hi)) return 0;
    return cppcRequest(cap);
}
static void check(void *arg) {
    Count *c = (Count *)arg;
    OSIncrementAtomic(&c->cpus);
    if (!myRequest()) OSIncrementAtomic(&c->bad);
}
static void apply(void *) {
    if (uint32_t request = myRequest()) {
        wrmsr(kMsrCppcEnable, 1);
        wrmsr(kMsrCppcRequest, request);
    }
}

class AnathemaCPPC : public IOService {
    OSDeclareDefaultStructors(AnathemaCPPC)
    bool asleep;
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn setPowerState(unsigned long state, IOService *) override;
};
OSDefineMetaClassAndStructors(AnathemaCPPC, IOService)

// Info.plist waits for IOBSD: matched earlier, only the boot processor runs yet. The enable bit holds for the whole
// package, so the others would be left with an empty request.
bool AnathemaCPPC::start(IOService *provider) {
    uint32_t r[4], on = 1;
    PE_parse_boot_argn("anxcppc", &on, sizeof(on));
    cpuid(0, r);
    if (!on || r[1] != 0x68747541) return false;    // "Auth"enticAMD
    cpuid(0x80000000, r);
    if (r[0] < 0x80000008) return false;
    cpuid(0x80000008, r);
    if (!(r[1] & 1u << 27) || !IOService::start(provider)) return false;

    Count c = { 0, 0 };
    mp_rendezvous_no_intrs(check, &c);
    if (c.bad) {
        IOLog("AnathemaCPPC: %d of %d processors have no usable CPPC registers, left alone\n", (int)c.bad, (int)c.cpus);
        return false;
    }
    mp_rendezvous_no_intrs(apply, nullptr);
    IOLog("AnathemaCPPC: on for %d processors, energy preference 0x%x\n", (int)c.cpus, kCppcEpp);

    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    PMinit();
    provider->joinPMtree(this);
    registerPowerDriver(this, states, 2);
    makeUsable();
    return true;
}

// unloaded by hand: the processor keeps its P-states, but nobody may call us for the next sleep any more
void AnathemaCPPC::stop(IOService *provider) {
    PMstop();
    IOService::stop(provider);
}

// S3 resets the registers
IOReturn AnathemaCPPC::setPowerState(unsigned long state, IOService *) {
    if (state && asleep) mp_rendezvous_no_intrs(apply, nullptr);
    asleep = !state;
    return IOPMAckImplied;
}
