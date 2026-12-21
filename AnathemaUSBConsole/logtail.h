/* Following the kernel's message buffer into a ring of our own. No kernel dependencies, so test.cpp checks it on the
 * host against a simulated writer.
 *
 * The message buffer is xnu's `struct msgbuf` (bsd/sys/msgbuf.h in Apple's published xnu source): a ring of msg_size
 * bytes that the kernel fills at msg_bufx under its log lock, NUL where it was never written. printf() and IOLog()
 * reach it through os_log (libkern/os/log.c, _os_log_to_msgbuf_internal); it is what `dmesg` shows. We read it
 * without the lock: each byte below msg_bufx is complete before msg_bufx moves past it, a torn read costs at most a
 * garbled byte at the edge, and we never write to it.
 *
 * The ring we copy into is what the USB side drains, at the adapter's speed. When the log grows faster than the
 * adapter sends (or the adapter stalls), new text is dropped and counted, and a marker line says how much went
 * missing once there is room again: the kernel itself never waits for us. Line ends go out as CR LF. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* xnu's struct msgbuf, as bsd/sys/msgbuf.h lays it out */
struct XnuMsgBuf {
    int msg_magic;
    int msg_size;
    int msg_bufx;   /* write position */
    int msg_bufr;   /* read position of /dev/klog: not ours */
    char *msg_bufc;
};
enum { XNU_MSG_MAGIC = 0x063061 };

struct LogRing {
    char *buf;
    uint32_t cap;       /* bytes in buf */
    uint32_t head;      /* next byte to send */
    uint32_t len;       /* bytes waiting */
    uint64_t dropped;   /* log bytes dropped since the last marker */
    uint64_t droppedTotal;
};

static inline uint32_t logring_free(const LogRing *r) { return r->cap - r->len; }

static inline void logring_byte(LogRing *r, char c) {
    r->buf[(r->head + r->len) % r->cap] = c;
    r->len++;
}

static inline uint32_t logring_decimal(char *out, uint64_t v) {
    char t[24];
    uint32_t n = 0, k = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) out[k++] = t[--n];
    return k;
}

/* Appends a line of our own (no translation), if it fits whole. */
static inline bool logring_note(LogRing *r, const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    if (logring_free(r) < n) return false;
    for (uint32_t i = 0; i < n; i++) logring_byte(r, s[i]);
    return true;
}

/* Says how much was dropped, once there is room for the line and for some text after it. */
static inline void logring_flush_marker(LogRing *r) {
    if (!r->dropped) return;
    char line[96];
    const char *a = "\r\n[anusbcon] ";
    const char *b = " bytes of the kernel log dropped (the adapter is slower than the log)\r\n";
    uint32_t k = 0;
    for (const char *p = a; *p; p++) line[k++] = *p;
    k += logring_decimal(line + k, r->dropped);
    for (const char *p = b; *p && k < sizeof(line) - 1; p++) line[k++] = *p;
    line[k] = 0;
    if (logring_free(r) < k + 256) return;
    logring_note(r, line);
    r->dropped = 0;
}

/* Appends log text: NULs skipped, LF sent as CR LF, whatever does not fit dropped and counted. */
static inline void logring_put(LogRing *r, const char *s, uint32_t n) {
    logring_flush_marker(r);
    for (uint32_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == 0) continue;
        uint32_t need = c == '\n' ? 2 : 1;
        if (r->dropped || logring_free(r) < need) {
            /* once dropping, keep dropping until the marker fits: no half lines glued to the marker */
            r->dropped++;
            r->droppedTotal++;
            continue;
        }
        if (c == '\n') logring_byte(r, '\r');
        logring_byte(r, c);
    }
}

/* Copies up to `max` waiting bytes to `out` and removes them from the ring. */
static inline uint32_t logring_take(LogRing *r, char *out, uint32_t max) {
    uint32_t n = r->len < max ? r->len : max;
    for (uint32_t i = 0; i < n; i++) out[i] = r->buf[(r->head + i) % r->cap];
    r->head = (r->head + n) % r->cap;
    r->len -= n;
    if (!r->len) logring_flush_marker(r);
    return n;
}

struct MsgTail {
    const char *bufc;   /* the buffer and size we follow; a change means the kernel resized the log */
    uint32_t size;
    uint32_t rd;        /* our read position in it */
    bool on;
};

/* A message buffer we can follow: right magic, sane size and position. */
static inline bool msgtail_valid(const volatile XnuMsgBuf *mb) {
    if (!mb || mb->msg_magic != XNU_MSG_MAGIC || !mb->msg_bufc) return false;
    int size = mb->msg_size, x = mb->msg_bufx;
    return size > 0 && size <= 64 * 1024 * 1024 && x >= 0 && x < size;
}

/* Bytes `bufc` holds from `from` up to (not including) `to`, going round the ring of `size`. */
static inline void msgtail_copy(LogRing *r, const char *bufc, uint32_t size, uint32_t from, uint32_t to) {
    if (from <= to) {
        logring_put(r, bufc + from, to - from);
    } else {
        logring_put(r, bufc + from, size - from);
        logring_put(r, bufc, to);
    }
}

/* Starts following. With `replay`, the whole buffer goes to the ring first, oldest byte first (the byte at the write
 * position is the oldest, or NUL if the ring has not wrapped yet); at most `replayMax` bytes of it, the newest. */
static inline void msgtail_start(MsgTail *t, const volatile XnuMsgBuf *mb, LogRing *r, bool replay, uint32_t replayMax) {
    t->on = false;
    if (!msgtail_valid(mb)) return;
    t->bufc = mb->msg_bufc;
    t->size = (uint32_t)mb->msg_size;
    uint32_t x = (uint32_t)mb->msg_bufx;
    if (replay) {
        uint32_t skip = t->size > replayMax ? t->size - replayMax : 0;
        if (skip == 0) {
            /* all of it: from the write position to the end, then from the start up to it */
            logring_put(r, t->bufc + x, t->size - x);
            logring_put(r, t->bufc, x);
        } else {
            msgtail_copy(r, t->bufc, t->size, (x + skip) % t->size, x);
        }
    }
    t->rd = x;
    t->on = true;
}

/* Moves what the kernel wrote since the last call into the ring. Returns the bytes taken from the message buffer. */
static inline uint32_t msgtail_poll(MsgTail *t, const volatile XnuMsgBuf *mb, LogRing *r) {
    if (!t->on || !msgtail_valid(mb)) return 0;
    if (mb->msg_bufc != t->bufc || (uint32_t)mb->msg_size != t->size) {
        /* log_setsize() moved the buffer: carry on from its current end */
        t->bufc = mb->msg_bufc;
        t->size = (uint32_t)mb->msg_size;
        t->rd = (uint32_t)mb->msg_bufx;
        logring_note(r, "\r\n[anusbcon] the kernel resized its log buffer; following the new one\r\n");
        return 0;
    }
    uint32_t x = (uint32_t)mb->msg_bufx;
    if (x == t->rd) return 0;
    uint32_t n = x > t->rd ? x - t->rd : t->size - t->rd + x;
    msgtail_copy(r, t->bufc, t->size, t->rd, x);
    t->rd = x;
    return n;
}
