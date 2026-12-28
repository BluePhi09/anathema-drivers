/* Embedded controller transactions and queries (ACPI 6.5, 12.2 and 12.3). No kernel dependencies: test_ec_query.cpp.
 * Began as goldenarmyrebel's, pull request 349 of summythq/anathema, and so did its test.
 *
 * The controller raises SCI_EVT in its status register when it has an event for the OS. The OS answers with the query
 * command (QR_EC, 0x84) and reads one byte back: the number of the firmware's method that handles it, _Qxx. Until the
 * OS does that, nothing the firmware sends from its query methods arrives: the lid (UM5606WA: _Q80), the AC adapter and
 * the battery (_QA0, _QA1, _QA3, _QA5), the brightness keys (_Q0E, _Q0F) and so on. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    EC_OBF = 0x01,          /* output buffer full: a byte for the host in the data port */
    EC_IBF = 0x02,          /* input buffer full: the controller has not taken the last byte yet */
    EC_CMD = 0x08,          /* the last byte written went to the command port */
    EC_BURST = 0x10,
    EC_SCI_EVT = 0x20,      /* an event is pending: query it */
    EC_SMI_EVT = 0x40,
};
enum { EC_READ = 0x80, EC_WRITE = 0x81, EC_BURST_ENABLE = 0x82, EC_BURST_DISABLE = 0x83, EC_QUERY = 0x84 };

struct EcPorts {
    void *context;
    uint8_t (*in)(void *context, uint16_t port);
    void (*out)(void *context, uint16_t port, uint8_t value);
    void (*delay)(void *context, unsigned microseconds);        /* 1000 and more may sleep */
    uint16_t data, command;
};

/* All ones is what ports without a controller read (or one that has crashed): no controller sets the reserved bit 7. */
static inline int ec_absent(uint8_t status) { return status == 0xff; }

/* Waits until (status & mask) == want: 100 checks 2 us apart, 16 of 50 us, then about 250 of a millisecond, which sleep. A
 * controller in the middle of its own work can take more than 100 ms; the waiting must not cost a processor all that time.
 * Where nothing answers at all it ends after 1 ms. */
static inline int ec_wait(const EcPorts *p, uint8_t mask, uint8_t want) {
    for (int i = 0; i < 366; i++) {
        uint8_t status = p->in(p->context, p->command);
        if (!ec_absent(status) && (status & mask) == want) return 1;
        if (ec_absent(status) && i >= 116) return 0;
        p->delay(p->context, i < 100 ? 2 : i < 116 ? 50 : 1000);
    }
    return 0;
}

/* Before a command: free to take it, and nothing left in the output buffer. The answer to a command that was given up on can
 * still come in, and would be taken for this one's: a wrong battery value, or a query nobody asked for. */
static inline int ec_ready(const EcPorts *p) {
    if (!ec_wait(p, EC_IBF, 0)) return 0;
    for (int i = 0; i < 16; i++) {
        uint8_t status = p->in(p->context, p->command);
        if (ec_absent(status)) return 0;
        if (!(status & EC_OBF)) return 1;
        (void)p->in(p->context, p->data);
        p->delay(p->context, 2);
    }
    return 0;
}

/* One byte of the controller's address space (EC_READ or EC_WRITE). 0: it did not answer in time. */
static inline int ec_access(const EcPorts *p, uint8_t address, uint8_t *value, int write) {
    if (!ec_ready(p)) return 0;
    p->out(p->context, p->command, write ? EC_WRITE : EC_READ);
    if (!ec_wait(p, EC_IBF, 0)) return 0;
    p->out(p->context, p->data, address);
    if (write) {
        if (!ec_wait(p, EC_IBF, 0)) return 0;
        p->out(p->context, p->data, *value);
        return ec_wait(p, EC_IBF, 0);
    }
    if (!ec_wait(p, EC_OBF, EC_OBF)) return 0;
    *value = p->in(p->context, p->data);
    return 1;
}

/* Is an event pending? Reads the status register only. */
static inline int ec_event_pending(const EcPorts *p) {
    uint8_t status = p->in(p->context, p->command);
    return !ec_absent(status) && (status & EC_SCI_EVT) != 0;
}

/* Takes one event off the controller: 1 and its number in *query, 0 when there is none (no SCI_EVT, or the controller
 * answered 0: nothing left), -1 when it did not answer in time. */
static inline int ec_query(const EcPorts *p, uint8_t *query) {
    *query = 0;
    if (!ec_event_pending(p)) return 0;
    if (!ec_ready(p)) return -1;
    p->out(p->context, p->command, EC_QUERY);
    if (!ec_wait(p, EC_OBF, EC_OBF)) return -1;
    *query = p->in(p->context, p->data);
    return *query ? 1 : 0;
}

/* "_Qxx" for a query number, upper-case hex as AML names it. out: 5 bytes. */
static inline void ec_query_method(uint8_t query, char out[5]) {
    static const char hex[] = "0123456789ABCDEF";
    out[0] = '_'; out[1] = 'Q'; out[2] = hex[query >> 4]; out[3] = hex[query & 15]; out[4] = 0;
}

/* How often to look for events: boot-arg anec_query=<ms>, 0 turns it off, 10 at least, 1000 at most. Without it every 100 ms
 * where the caller knows the firmware (asus), and not at all on another maker's until a log from such a laptop says it is safe.
 * The battery, the adapter and the lid are read by the clock anyway. */
static inline uint32_t ec_query_period(int given, uint32_t ms, int asus) {
    if (!given) return asus ? 100 : 0;
    if (!ms) return 0;
    return ms < 10 ? 10 : ms > 1000 ? 1000 : ms;
}

/* A controller that has stopped answering costs a quarter of a second for every byte, and a battery's methods read dozens.
 * After EC_MISSES time-outs in a row it is left alone, first for 5 s, then for twice as long each time up to a minute; after
 * each pause one transaction is tried, and an answer puts everything back. now: milliseconds, any start. */
enum { EC_MISSES = 10, EC_PAUSE = 5000, EC_PAUSE_MAX = 60000 };
struct EcHealth { uint32_t misses, pause; uint64_t until; };
static inline int ec_quiet(const EcHealth *h, uint64_t now) { return h->pause && now < h->until; }
/* 1: it is given up just now, 2: it is back, 0: nothing new */
static inline int ec_result(EcHealth *h, uint64_t now, int ok) {
    if (ok) {
        int back = h->pause != 0;
        h->misses = h->pause = 0;
        return back ? 2 : 0;
    }
    if (!h->pause && ++h->misses < EC_MISSES) return 0;
    int first = !h->pause;
    h->pause = first ? EC_PAUSE : h->pause * 2 > EC_PAUSE_MAX ? EC_PAUSE_MAX : h->pause * 2;
    h->until = now + h->pause;
    return first;
}

/* How many queries may run: 32 at once (a lid, an adapter and a battery together queue a handful), then 20 a second, more
 * than a brightness key held down makes. A controller that never lets SCI_EVT go would run firmware methods without end. */
enum { EC_BURST_QUERIES = 32, EC_QUERIES_PER_SECOND = 20 };
struct EcBudget { uint32_t used; uint64_t last; };
static inline int ec_may_query(EcBudget *b, uint64_t now) {
    const uint32_t each = 1000 / EC_QUERIES_PER_SECOND;
    uint64_t back = (now - b->last) / each;
    b->used = back >= b->used ? 0 : b->used - (uint32_t)back;
    b->last = b->used ? b->last + back * each : now;
    if (b->used >= EC_BURST_QUERIES) return 0;
    b->used++;
    return 1;
}

/* Boot-arg anec_skip=0x7fa0: queries whose methods are not run (here 0x7f and 0xa0), up to four, for firmware whose method does harm. */
static inline int ec_skipped(uint32_t skip, uint8_t query) {
    for (; query && skip; skip >>= 8)
        if ((skip & 0xff) == query) return 1;
    return 0;
}
