// scanq.h: which frame the copy thread (scanpipe.cpp) shows next, and when a frame counts as done. No locks and no IOKit
// here: tools/scancheck.cpp tests it on the build machine. The caller holds scanpipe.cpp's lock.
//
// One frame is being copied at most and one waits. A newer frame takes the place of the waiting one, which is then
// never shown and done at once: its IOSurface may be drawn into again. A frame that is neither being copied nor waiting
// is done, so none can stay pending for ever; after kScanGiveUpNs even one whose copy hangs is called done
// (AnaScanout.h: the accelerator's transaction has to complete).
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_SCANQ_H
#define NVCLEAN_SCANQ_H
#include <stdint.h>

static const uint64_t kScanGiveUpNs = 500000000ULL;

template <class F> struct ScanQ {
    uint64_t last;              // the last number given to a frame; they start at 1
    bool waiting, copying;
    F next;
    uint64_t nextSeq, nextAt, copySeq, copyAt;

    // Takes f and returns its number. *dropped: the frame it replaced, number *droppedSeq (0: none).
    uint64_t put(const F &f, uint64_t now, F *dropped, uint64_t *droppedSeq)
    {
        *droppedSeq = clear(dropped);
        next = f;
        nextSeq = ++last;
        nextAt = now;
        waiting = true;
        return nextSeq;
    }
    // The copy thread takes the waiting frame; finish() when it has been copied, or could not be.
    bool take(F *f)
    {
        if (copying || !waiting) return false;
        *f = next;
        copySeq = nextSeq;
        copyAt = nextAt;
        copying = true;
        waiting = false;
        return true;
    }
    uint64_t finish() { copying = false; return copySeq; }
    // Drops the waiting frame. The one being copied ends by itself.
    uint64_t clear(F *dropped)
    {
        if (!waiting) return 0;
        *dropped = next;
        waiting = false;
        return nextSeq;
    }
    bool done(uint64_t seq, uint64_t now, bool *late) const
    {
        const bool wait = waiting && seq == nextSeq, copy = copying && seq == copySeq;
        *late = (wait && now - nextAt >= kScanGiveUpNs) || (copy && now - copyAt >= kScanGiveUpNs);
        return *late || (!wait && !copy);
    }
};

// The frames that were late, each counted once: the accelerator asks about one again and again. For the log, which gets the first kSay of
// them one by one and after that one a minute.
struct ScanLate {
    static const uint64_t kSay = 100, kEvery = 60000000000ULL;
    uint64_t seq, givenUp, shown, worstNs, saidAt;
    bool say(uint64_t now)
    {
        if (givenUp + shown > 2 * kSay && now - saidAt < kEvery) return false;
        saidAt = now;
        return true;
    }
    // frame s was called done before it was on the screen. true: the first time it is said
    bool giveUp(uint64_t s)
    {
        if (s <= seq) return false;
        seq = s;
        givenUp++;
        return true;
    }
    // a frame is on the screen ns after it came. true: that was late
    bool show(uint64_t ns)
    {
        if (ns < kScanGiveUpNs) return false;
        shown++;
        if (ns > worstNs) worstNs = ns;
        return true;
    }
};

// 'BGRA', 'BGRX' and 0 (CoreDisplay's unnamed 32-bit format) as they are; 'l10r' and 'w30r' (ARGB2101010) cut to 8 bits
static inline bool scan_ten(uint32_t fmt) { return fmt == 0x6c313072u || fmt == 0x77333072u; }
static inline bool scan_format(uint32_t fmt) { return fmt == 0x42475241u || fmt == 0x42475258u || !fmt || scan_ten(fmt); }

// Rows of a w x h source with stride bytes a row that may be read when avail bytes are there.
static inline uint32_t scan_rows(uint32_t w, uint32_t h, uint32_t stride, uint64_t avail)
{
    const uint64_t line = (uint64_t)w * 4;
    if (!w || !h || stride < line || avail < line) return 0;
    const uint64_t n = (avail - line) / stride + 1;
    return n < h ? (uint32_t)n : h;
}

// The rows that fit into one window of at most max bytes, starting at row y whose first byte is at off in the surface's
// memory. The window starts at the page before off (*start) and is *len bytes long. At least one row.
static inline uint32_t scan_window(uint64_t off, uint32_t px, uint32_t stride, uint32_t left, uint64_t max, uint64_t *start,
                                   uint64_t *len)
{
    const uint64_t page = 4096, skip = off & (page - 1), line = (uint64_t)px * 4;
    uint64_t n = skip + line < max ? (max - skip - line) / stride + 1 : 1;
    if (n > left) n = left;
    *start = off - skip;
    *len = skip + (n - 1) * stride + line;
    return (uint32_t)n;
}

static inline void scan_line(uint32_t *out, const uint32_t *in, uint32_t px, bool ten)
{
    if (!ten) { __builtin_memcpy(out, in, (uint64_t)px * 4); return; }
    for (uint32_t x = 0; x < px; x++) {
        const uint32_t v = in[x];
        out[x] = 0xff000000u | ((v >> 22) & 0xff) << 16 | ((v >> 12) & 0xff) << 8 | ((v >> 2) & 0xff);
    }
}
#endif
