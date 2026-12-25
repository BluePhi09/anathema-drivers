// bootpic.cpp: no black screen between the firmware's picture and WindowServer's first one.
//
// Lighting the display starts with an empty surface, and WindowServer may take half a minute to open it and more to draw: a user
// takes that for a dead machine. So the last picture before the start is kept in memory and put on the new surface, and again
// after IOFramebuffer's open, which wipes the screen when macOS was started with -v. A failed card is said in one plain line under
// it. What the start is at is said only under -v's text: Apple's logo stands alone, as on a Mac. The picture goes away with
// WindowServer's first one.
// The kernel gives up its thin bar when the console moves to the new surface (kPEReleaseScreen), and a bar that stands still looks
// like a hang: so it is drawn on from here.
//
// SPDX-License-Identifier: MIT
#include "kext.h"
#include "bootpic.h"

extern "C" {
extern const unsigned char iso_font[256 * 16];      // xnu's console font
}

static const uint64_t kKeepNs = 1500000000ULL;      // reading the card's memory is slow: rather a part of the picture than a longer start
static uint32_t *kept;
static uint32_t keptPitch, keptW, keptH;
static size_t keptSize;
static IOLock *picLock;
static PicScreen now;           // the surface that is shown
static void *bootVa;            // the firmware's, mapped by us
static char line[80];
// A line about a start that goes well.
static const char *progress(const char *text) { return mk_boot_arg("-v", 0) ? text : ""; }
static PicBar bar;              // w 0: the picture has none
static uint32_t barAt;          // in 1/256 pixel
static bool barRuns;            // under picLock
static bool over;               // WindowServer has drawn: nothing of ours is put over it any more

// 4 KiB from write-combined memory of the card. Plain loads there cost a trip over the bus for every 8 bytes; movntdqa (SSE4.1,
// which macOS 27 needs anyway) fetches 64 at once. The kernel may not use the vector registers unasked: they may hold a
// program's values, or be switched off (CR0.TS). So interrupts are off for this long, and everything is put back.
static void readPage(void *to, const void *from)
{
    uint8_t save[4 * 16];
    uint64_t flags, cr0, n = 64;
    __asm__ volatile("pushfq; popq %0; cli; movq %%cr0, %1" : "=r"(flags), "=r"(cr0) :: "memory");
    if (cr0 & 8) __asm__ volatile("clts");
    __asm__ volatile("movups %%xmm0, (%3); movups %%xmm1, 16(%3); movups %%xmm2, 32(%3); movups %%xmm3, 48(%3); mfence\n"
                     "1: movntdqa (%1), %%xmm0; movntdqa 16(%1), %%xmm1; movntdqa 32(%1), %%xmm2; movntdqa 48(%1), %%xmm3\n"
                     "movups %%xmm0, (%0); movups %%xmm1, 16(%0); movups %%xmm2, 32(%0); movups %%xmm3, 48(%0)\n"
                     "addq $64, %0; addq $64, %1; decq %2; jnz 1b\n"
                     "movups (%3), %%xmm0; movups 16(%3), %%xmm1; movups 32(%3), %%xmm2; movups 48(%3), %%xmm3"
                     : "+&r"(to), "+&r"(from), "+&r"(n) : "r"(save) : "memory", "cc");
    if (cr0 & 8) __asm__ volatile("movq %0, %%cr0" :: "r"(cr0));
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
}

// Nothing draws on the firmware's screen any more, and its memory can still be read (mk_screen_hold).
void picture_keep(void)
{
    mk_screen sc;
    if (kept || !mk_boot_arg("nvc_picture", 1) || !mk_boot_screen(&sc) || sc.depth != 32 || !sc.width || !sc.height) return;
    if (!picLock) picLock = IOLockAlloc();
    const size_t size = ((size_t)sc.pitch * sc.height + 4095) & ~(size_t)4095;
    if (!picLock || (sc.base & 4095) || size > 80u << 20) return;
    bootVa = mk_map_phys(sc.base, size, MK_CACHE_WC);
    if (!bootVa) return;
    now = { (volatile uint32_t *)bootVa, sc.pitch, sc.width, sc.height };
    uint32_t *to = (uint32_t *)mk_alloc(size);
    if (!to) return;
    const uint64_t t0 = mk_now_ns();        // what is not read in time stays black
    size_t at = 0;
    for (; at < size && ((at & 0xffff) || mk_now_ns() - t0 < kKeepNs); at += 4096) readPage((uint8_t *)to + at, (const uint8_t *)bootVa + at);
    keptPitch = sc.pitch; keptW = sc.width; keptH = sc.height; keptSize = size;
    kept = to;
    if (!picBar(kept, keptPitch, keptW, keptH, &bar)) bar.w = 0;
    barAt = bar.done << 8;
    mk_log("boot picture: %ux%u, %llu of %llu KiB kept in %llu ms", sc.width, sc.height, (uint64_t)at >> 10, (uint64_t)size >> 10,
                 (mk_now_ns() - t0) / 1000000);
    picture_line(progress("Starting the graphics card..."), true);
}

static void forget(void)
{
    if (kept) mk_free(kept, keptSize);
    kept = nullptr;
}

static void put(bool picture)
{
    if (!now.va || over) return;
    if (picture && kept && !picDraw(now, kept, keptPitch, keptW, keptH))
        mk_trace("boot picture: %ux%u does not fit on %ux%u", keptW, keptH, now.w, now.h);
    if (line[0]) picLine(now, iso_font, line);
    __asm__ volatile("sfence" ::: "memory");
}

// On by a hundredth of what is left to nine tenths every half second: quick at first, never at the end. The kernel's own does it by
// the clock as well. Ten minutes at most.
static void barThread(void *)
{
    for (int i = 0; i < 1200; i++) {
        mk_sleep_ms(500);
        IOLockLock(picLock);
        const bool go = kept && !over;
        if (go && now.va) {
            const uint32_t end = (bar.w * 9 / 10) << 8, next = barAt < end ? barAt + (end - barAt) / 100 : barAt;
            if (picBarGrow(now, kept, keptPitch, keptW, keptH, &bar, next >> 8)) barAt = next;
            __asm__ volatile("sfence" ::: "memory");
        }
        if (!go) barRuns = false;
        IOLockUnlock(picLock);
        if (!go) return;
    }
}

// A new surface, just cleared, is about to be shown (va null: the firmware's again, just cleared), with this line on it; text null:
// all is well.
void mk_picture_on(void *va, uint32_t pitch, uint32_t w, uint32_t h, const char *text)
{
    mk_screen sc;
    if (!picLock) return;
    IOLockLock(picLock);
    if (va) now = { (volatile uint32_t *)va, pitch, w, h };
    else if (bootVa && mk_boot_screen(&sc)) now = { (volatile uint32_t *)bootVa, sc.pitch, sc.width, sc.height };
    strlcpy(line, text ? text : progress("Starting macOS..."), sizeof(line));
    put(true);
    if (kept && bar.w && !barRuns && !over) {
        barRuns = true;
        if (mk_thread_start(barThread, nullptr)) barRuns = false;
        mk_log("boot picture: macOS' bar at %u of %u goes on from here", bar.done, bar.w);
    }
    IOLockUnlock(picLock);
}

// Before the surface goes away: nothing is drawn until the next one.
void mk_picture_off(void)
{
    if (!picLock) return;
    IOLockLock(picLock);
    now.va = nullptr;
    IOLockUnlock(picLock);
}

void picture_line(const char *text, bool draw)
{
    if (!picLock) return;
    IOLockLock(picLock);
    strlcpy(line, text, sizeof(line));
    if (draw) put(false);
    IOLockUnlock(picLock);
}

// The console took the new screen and wiped it, or IOFramebuffer did at WindowServer's open. Not over anything else: Apple's own
// logo, or kernel text when that goes to the screen.
// last: nobody will say when WindowServer has drawn (picture_over), so the picture goes now.
void picture_again(const char *when, bool last)
{
    if (!picLock) return;
    IOLockLock(picLock);
    over = false;
    if (now.va) {
        const bool dark = picDark(now);
        put(dark);
        mk_log("boot picture: %s the screen was %s%s", when, dark ? "black: picture put back" : "not black: left as it is", line[0] ? ", with a line" : "");
    }
    if (last) forget();
    IOLockUnlock(picLock);
}

// WindowServer has drawn.
void picture_over(void)
{
    if (!picLock) return;
    IOLockLock(picLock);
    over = true;
    line[0] = 0;
    forget();
    IOLockUnlock(picLock);
}
