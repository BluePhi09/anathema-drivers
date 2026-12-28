// faultcheck.cpp: what the IOKit side does when it is unloaded, refused or handed odd values (run.sh takes the functions
// out of the driver's sources). SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mk.h"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("faultcheck: FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

// ---- the kernel --------------------------------------------------------------------------------------------------
typedef int IOReturn, OSReturn;
typedef uint32_t UInt32, IOSelect, IOOptionBits;
typedef int32_t SInt32, IOIndex;
typedef uint8_t UInt8;
typedef uint64_t IOByteCount;
typedef void *thread_call_t;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = -1, kIOPCIConfigDeviceID = 2 };
static const char *version = "test";

static bool freeRefused;                // thread_call_free: the call is pending again
static int timersFreed;
static bool thread_call_cancel(thread_call_t) { return false; }
static bool thread_call_free(thread_call_t) { return !freeRefused; }
static void IOFree(void *p, size_t) { timersFreed++; free(p); }

static int kextHeld;
static uint32_t OSKextGetCurrentLoadTag(void) { return 7; }
static OSReturn OSKextRetainKextWithLoadTag(uint32_t tag) { kextHeld += tag == 7; return 0; }
static OSReturn OSKextReleaseKextWithLoadTag(uint32_t tag) { kextHeld -= tag == 7; return 0; }

struct IOService {
    int refs = 1;
    void retain() { refs++; }
    void release() { refs--; }
};
struct IOPCIDevice : IOService {
    uint16_t configRead16(int) { return 0x2484; }
    int getBusNumber() { return 1; }
    int getDeviceNumber() { return 0; }
    int getFunctionNumber() { return 0; }
    void setMemoryEnable(bool) {}
    void setBusMasterEnable(bool) {}
};
#define OSDynamicCast(type, x) static_cast<type *>(x)
struct IOFramebuffer : IOService { static IOService *probe(IOService *p, SInt32 *) { return p; } };

// ---- the driver's other parts --------------------------------------------------------------------------------------
struct mk_timer { thread_call_t tc; mk_thread_fn *fn; void *arg; };
static mk_screen screen;
static bool noThread;
static int threadHeld;                  // whether the kext was held when its thread began
void mk_init(void) {}
void mk_log(const char *, ...) {}
static bool otherDisplay;
int mk_boot_screen(mk_screen *s) { *s = screen; return screen.width != 0; }
static bool mk_other_display(IOPCIDevice *) { return otherDisplay; }
uint64_t mk_boot_arg(const char *, uint64_t def) { return def; }
int mk_thread_start(mk_thread_fn *, void *) { threadHeld = kextHeld; return noThread; }
static bool nvc_kernel_ok() { return true; }
static void keep_card(IOPCIDevice *, bool) {}
static const char *notStartedAt;
void persist_not_started(const char *at) { notStartedAt = at; }
static bool classSizesMatch() { return true; }
static bool nvc_check_device(IOPCIDevice *, nvc_gpu_desc *d)
{
    memset(d, 0, sizeof(*d));
    d->bar[1].phys = 0x6000000000ULL; d->bar[1].size = 256ULL << 20;
    return true;
}

struct NVCleanFB : IOFramebuffer {
    struct State { uint8_t edid[512]; uint32_t edidLen; } *s;
    IOService *probe(IOService *provider, SInt32 *score);
    IOReturn getDDCBlock(IOIndex, UInt32 block, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length);
};
typedef void (*UpFn)(void *, bool);
typedef void (*RecordFn)(void *);
struct NVCleanGPU : IOService {
    IOPCIDevice *pci; UpFn upFn; RecordFn recordFn; void *upCtx;
    bool interruptMade = true;
    bool setUpInterrupt() { return interruptMade; }
    static void thread(void *) {}
    bool begin(UpFn fn, void *ctx, RecordFn record);
};

#include "parts.inc"

// ---- the checks ----------------------------------------------------------------------------------------------------
static void timers(void)
{
    mk_timer *t = (mk_timer *)calloc(1, sizeof(*t));
    freeRefused = true; timersFreed = 0;
    mk_timer_free(t);
    CHECK(!timersFreed, "a timer that is pending again was freed: its callback will use it");
    freeRefused = false;
    if (!timersFreed) mk_timer_free(t);
    CHECK(timersFreed == 1, "a timer at rest was not freed");
}

static bool takes(uint64_t base, uint32_t pitch, uint32_t height, uint32_t width = 1920)
{
    IOPCIDevice pci;
    NVCleanFB fb;
    SInt32 score = 0;
    screen = {};
    screen.base = base; screen.width = width; screen.height = height; screen.depth = 32; screen.pitch = pitch;
    return fb.probe(&pci, &score) != nullptr;
}

static void bootScreen(void)
{
    const uint64_t bar = 0x6000000000ULL, size = 256ULL << 20;
    CHECK(takes(bar, 7680, 1080), "an ordinary boot screen was refused");
    CHECK(takes(bar + size - 65536ULL * 16, 65536, 16), "a boot screen that ends with BAR1 was refused");
    CHECK(!takes(bar - 4096, 7680, 1080), "a boot screen below BAR1 was taken");
    CHECK(!takes(bar + size, 7680, 1080), "a boot screen above BAR1 was taken");
    CHECK(!takes(bar, 65536, 16384), "a boot screen of 1 GB in a BAR1 of 256 MB was taken");
    CHECK(!takes(bar + size - 4096, 7680, 1080), "a boot screen that runs over BAR1's end was taken");
    CHECK(takes(0, 0, 0, 0), "a card whose monitor was off at the start was refused");
    otherDisplay = true;
    CHECK(!takes(0, 0, 0, 0), "a card without a boot screen was taken beside another graphics device");
    CHECK(takes(bar, 7680, 1080), "the card with the boot screen was refused because of another graphics device");
    otherDisplay = false;
}

static void edid(void)
{
    NVCleanFB::State st = {};
    NVCleanFB fb;
    UInt8 data[128];
    IOByteCount n = 128;
    fb.s = &st;
    st.edidLen = 256;
    for (unsigned i = 0; i < sizeof(st.edid); i++) st.edid[i] = (uint8_t)(i / 128 + 1);
    CHECK(fb.getDDCBlock(0, 2, 0, 0, data, &n) == 0 && n == 128 && data[0] == 2, "EDID block 2 of 2 was not read");
    CHECK(fb.getDDCBlock(0, 0, 0, 0, data, &n) != 0, "EDID block 0 was read");
    CHECK(fb.getDDCBlock(0, 3, 0, 0, data, &n) != 0, "EDID block 3 of 2 was read");
    // times 128 this is 0 in 32 bits; the copy would read 4 GB further on. No place for the data: 0 bytes are copied
    n = 0;
    CHECK(fb.getDDCBlock(0, 0x02000000, 0, 0, data, &n) != 0, "EDID block 0x02000000 of 2 was read");
}

static void unload(void)
{
    IOPCIDevice pci;
    NVCleanGPU g;
    g.pci = &pci;
    kextHeld = threadHeld = 0; noThread = false;
    CHECK(g.begin(nullptr, nullptr, nullptr), "the start did not begin");
    CHECK(threadHeld == 1 && kextHeld == 1, "the kext can be unloaded under the start's thread and RM's");
    kextHeld = 0; noThread = true;
    CHECK(!g.begin(nullptr, nullptr, nullptr) && !kextHeld, "a start without a thread keeps the kext loaded");
    noThread = false; g.interruptMade = false;
    CHECK(!g.begin(nullptr, nullptr, nullptr) && !kextHeld, "a start without an interrupt keeps the kext loaded");
    CHECK(notStartedAt && !strcmp(notStartedAt, "interrupt"), "a start without an interrupt leaves no record");
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } all[] = {
        { "timers", timers }, { "boot screen", bootScreen }, { "edid", edid }, { "unload", unload } };
    (void)argc; (void)argv;
    for (auto &a : all) { const int was = bad; a.run(); printf("faultcheck: %s: %s\n", a.name, bad == was ? "ok" : "FAILED"); }
    return bad != 0;
}
