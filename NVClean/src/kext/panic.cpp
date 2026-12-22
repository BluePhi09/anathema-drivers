// panic.cpp: what a crash during the start, or while the record is still open after it, leaves to see.
//
// With this machine's boot line a panic restarts it after a few seconds (SIP restricts kernel debugging, so xnu does
// not stop and wait), and while the GPU starts the kernel draws nothing: a panic then looks exactly like a hardware
// reset. The kernel's console cannot simply be switched on again: when WindowServer opens the framebuffer IOFramebuffer
// first gives the console up (kPEReleaseScreen), then waits for us in enableController. From then on kPEEnableScreen
// does nothing (xnu, initialize_screen: only while the console is 'acquired'), and acquiring it again allocates memory
// and takes locks a stopped CPU may hold.
//
// So the text is drawn here, with the kernel's font, into mappings made before the start. The kernel calls every
// service with the property IOPlatformPanicAction: at the panic's begin this draws one line with what it found, at its
// end the kernel's whole panic log, and holds the restart for nvc_panicwait seconds (default 60). Where: the boot
// screen, with BAR1 back in physical mode, and the new surface once there is one, since from the mode set on the
// monitor shows that. Two services: the kernel calls them in the order of the property's value, and Apple's AHCI driver
// also has a panic action, which can hang (seen in QEMU). One runs before everything else and draws; the other runs
// last, after the disk drivers, and restarts the machine with CF9=E, which the chipset remembers as such: the next boot's record
// tells a panic that came this far from any other restart.
//
// And at the next boot the AMD chipset says why it restarted: FCH::PM::S5_RESET_STATUS.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include "kext.h"

OSDefineMetaClassAndStructors(NVCleanPanic, IOService)

// xnu: the console's font (16 bytes a character, bit 0 leftmost) and the panic log
extern "C" {
extern const unsigned char iso_font[256 * 16];
extern char *debug_buf_base, *debug_buf_ptr;
}

struct Screen { volatile uint32_t *va; uint32_t pitch, cols, rows; };

// The property's value, an int32 to the kernel's sort; it hands back the absolute value.
static const uint32_t kFirst = 0xffffffff, kFirstSeen = 1, kLast = 0x7fffffff;

static NVCleanPanic *watcher[2];
static volatile bool active;
static volatile bool begun, waited;
static uint32_t waitSeconds;
static Screen boot;
static uint64_t bootPhys;
static int state;
static volatile uint64_t overNs;         // when the start was over, since the driver loaded; 0: not yet
static volatile bool overOk;
static nvc_panic_state regs;
static char head[2][200];
static char steps[13][200];             // the stage and the last trace lines, from memory
static unsigned nSteps;

// Panic context from here to callPlatformFunction: one CPU, interrupts off. No locks, no allocation, no tracing.
static void drawCell(const Screen &s, uint32_t col, uint32_t row, unsigned char ch, uint32_t fg)
{
    const unsigned char *g = iso_font + ch * 16;
    for (uint32_t y = 0; y < 16; y++) {
        volatile uint32_t *p = (volatile uint32_t *)((volatile uint8_t *)s.va + (row * 16 + y) * (uint64_t)s.pitch) + col * 8;
        for (uint32_t x = 0; x < 8; x++) p[x] = g[y] >> x & 1 ? fg : 0;
    }
}

// Text from row on, long lines wrapped, each row blanked to its end. Returns the next free row.
static uint32_t drawText(const Screen &s, uint32_t row, const char *t, const char *end, uint32_t fg)
{
    uint32_t col = 0;
    for (; t < end && *t && row < s.rows; t++) {
        unsigned char c = (unsigned char)*t;
        if (c != '\n') {
            drawCell(s, col++, row, c < 0x20 || c > 0x7e ? ' ' : c, fg);
            if (col < s.cols) continue;
        }
        while (col < s.cols) drawCell(s, col++, row, ' ', fg);
        col = 0;
        row++;
    }
    if (col && row < s.rows) {
        while (col < s.cols) drawCell(s, col++, row, ' ', fg);
        row++;
    }
    return row;
}

static void drawAll(const Screen &s, bool all)
{
    static const char blank[] = "\n";
    uint32_t row = drawText(s, 0, blank, blank + 1, 0);
    for (auto &h : head) row = drawText(s, row, h, h + sizeof(h), 0x00ffff00);
    for (unsigned i = 0; i < nSteps; i++) row = drawText(s, row, steps[i], steps[i] + sizeof(steps[i]), 0x00a0c0ff);
    row = drawText(s, row, blank, blank + 1, 0);
    if (all) {
        const char *b = debug_buf_base, *e = debug_buf_ptr;
        if (b && e > b && e - b <= 0x100000) drawText(s, row, b, e, 0x00ffffff);
        else drawText(s, row, "(the kernel's panic log is empty)", (const char *)~0ULL, 0x00ffffff);
    }
    __asm__ volatile("sfence" ::: "memory");
}

// What the card was doing: a panic long after the start must not read as if the start had caused it.
static void headline(char *out, size_t size)
{
    const uint64_t over = overNs, now = mk_load_ns();
    if (over && now >= over)
        snprintf(out, size, "nvclean: PANIC, %llu s after the NVIDIA card %s. Please photograph this; restart in %u s.",
                 (now - over) / 1000000000ULL, overOk ? "had finished starting" : "was given up", waitSeconds);
    else snprintf(out, size, "nvclean: PANIC %s. Please photograph this; restart in %u s.",
                  state == NVC_PANIC_LATE ? "after the NVIDIA card's start ran out of time" : "while the NVIDIA card was starting", waitSeconds);
}

static void show(bool all)
{
    uint32_t pitch, w, h;
    void *va = nvc_panic_surface(&pitch, &w, &h);
    if (va && regs.virt) {
        Screen s = { (volatile uint32_t *)va, pitch, w / 8, h / 16 };
        nvc_panic_bar1(0, &regs);
        drawAll(s, all);
    }
    if (state == NVC_PANIC_DONE && va) return;      // lit and handed over: the boot screen is gone
    nvc_panic_bar1(1, &regs);
    int lands = boot.va ? nvc_panic_lands(boot.va, bootPhys) : -1;
    snprintf(head[1], sizeof(head[1]), "BAR1 mode: vf 0x%08x -> 0x%08x, bus 0x%08x -> 0x%08x; boot screen write reaches its "
             "video memory: %s; new surface: %s", regs.vf, regs.vf_now, regs.bus, regs.bus_now,
             lands < 0 ? "unknown" : lands ? "yes" : "NO", va ? "mapped" : "none");
    if (boot.va) drawAll(boot, all);
}

IOReturn NVCleanPanic::callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (fn != gIOPlatformPanicActionKey) return IOService::callPlatformFunction(fn, wait, p1, p2, p3, p4);
    uint32_t type = (uint32_t)(uintptr_t)p2;
    if (!active) return kIOReturnSuccess;
    if ((uint32_t)(uintptr_t)p1 != kFirstSeen) {
        if (type != kPEPanicRestartCPU || !waited) return kIOReturnSuccess;
        // the kernel would now write CF9=6 itself; E (a full power cycle) is the sign for reset_reason_note
        mk_outb(0xcf9, 0x0a);
        IODelay(50);
        mk_outb(0xcf9, 0x0e);
        IODelay(500000);        // still here: the kernel goes on with its own restart
        return kIOReturnSuccess;
    }
    if (!begun) {
        begun = true;
        state = nvc_panic(&regs);
        headline(head[0], sizeof(head[0]));
        nSteps = trace_panic_lines(steps, sizeof(steps) / sizeof(steps[0]));
        show(false);
        printf("%s\n%s\n", head[0], head[1]);
        for (unsigned i = 0; i < nSteps; i++) printf("%s\n", steps[i]);
    }
    if ((type == kPEPanicEnd || type == kPEPanicRestartCPU) && !waited) {
        waited = true;
        show(true);
        printf("nvclean: panic text drawn; restarting in %u s\n", waitSeconds);
        for (uint32_t ms = 0; ms < waitSeconds * 1000; ms++) IODelay(1000);
    }
    return kIOReturnSuccess;
}

void panic_watch_start(IOService *owner)
{
    waitSeconds = (uint32_t)mk_boot_arg("nvc_panicwait", 60);
    if (waitSeconds > 600) waitSeconds = 600;
    for (int i = 0; i < 2; i++) {
        if (watcher[i]) continue;
        NVCleanPanic *w = new NVCleanPanic;
        if (!w || !w->init() || !w->attach(owner)) { if (w) w->release(); mk_trace_pin_error("panic watch: not installed"); return; }
        w->setProperty("IOPlatformPanicAction", i ? kLast : kFirst, 32);
        w->registerService();
        watcher[i] = w;         // kept: the kernel's list has no way to take it out again
    }
    mk_screen sc;
    if (!boot.va && mk_boot_screen(&sc) && sc.depth == 32 && sc.pitch && sc.height) {
        boot.va = (volatile uint32_t *)mk_map_phys(sc.base, (uint64_t)sc.pitch * sc.height, MK_CACHE_WC);
        boot.pitch = sc.pitch; boot.cols = sc.width / 8; boot.rows = sc.height / 16;
        bootPhys = sc.base;
    }
    if (!boot.va) mk_trace_pin_error("panic watch: the boot screen is not mapped: a panic's text will not show there");
    active = true;
    mk_trace_pin("panic watch: on; a panic's text is shown and stays %u s", waitSeconds);
}

void panic_watch_over(bool ok)
{
    overOk = ok;
    __asm__ volatile("" ::: "memory");
    overNs = mk_load_ns();
}

void panic_watch_end(void) { active = false; }

// ---- the last restart's reason ---------------------------------------------------------------------------------
// As Linux reads it (arch/x86/kernel/cpu/amd.c, print_s5_reset_status_mmio): 0xFED80300 + 0xC0 on Zen, bits cleared by
// writing them back, so that the next boot shows only what happened since.
void reset_reason_note(void)
{
    static const struct { uint8_t bit; const char *what; } why[] = {
        { 0, "thermal trip" }, { 1, "power button held 4 s" }, { 2, "shutdown pin" }, { 4, "remote power off" },
        { 9, "CPU thermal limit" }, { 16, "reset button or pin" }, { 17, "software PCI reset" },
        { 18, "software, CF9=4" }, { 19, "software, CF9=6" }, { 20, "CF9=E, as our panic handler does" }, { 21, "ACPI power state change" },
        { 22, "keyboard reset pin" }, { 23, "CPU SHUTDOWN (triple fault)" }, { 24, "failed boot timer" },
        { 25, "HARDWARE WATCHDOG" }, { 26, "remote reset" }, { 27, "SYNC FLOOD, uncorrected hardware error" },
        { 29, "failed warm reset handshake" }, { 30, "PARITY ERROR" }, { 31, "SOFTWARE SYNC FLOOD" },
    };
    uint32_t a = 0, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (b != 0x68747541 || d != 0x69746e65 || c != 0x444d4163) return;      // AuthenticAMD
    a = 1;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    uint32_t family = ((a >> 8) & 0xf) + ((a >> 20) & 0xff);
    if (family < 0x17) return;
    volatile uint32_t *r = (volatile uint32_t *)mk_map_phys(0xFED803C0, 4, MK_CACHE_UNCACHED);
    if (!r) return;
    uint32_t v = *r;
    if (v == 0xffffffff || !v) {
        mk_trace_pin("last restart: the chipset gives no reason (0x%08x)%s", v, (c & 0x80000000u) ? ", hypervisor" : "");
        persist_restart_reason("no reason given");
    } else {
        *r = v;
        for (unsigned i = 0; i < sizeof(why) / sizeof(why[0]); i++)
            if (v & (1u << why[i].bit)) {
                mk_trace_pin("last restart (0x%08x): %s", v, why[i].what);
                persist_restart_reason(why[i].what);
            }
    }
    mk_unmap((void *)r);
}
