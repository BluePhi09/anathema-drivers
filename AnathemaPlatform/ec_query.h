/* Embedded controller transactions and queries (ACPI 6.5, 12.2 and 12.3). No kernel dependencies: test.cpp.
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
    void (*delay)(void *context, unsigned microseconds);
    uint16_t data, command;
};

/* Waits until (status & mask) == want: 100 checks 2 us apart, then 50 us apart, 2000 in all (about 0.1 s). */
static inline int ec_wait(const EcPorts *p, uint8_t mask, uint8_t want) {
    for (int i = 0; i < 2000; i++) {
        if ((p->in(p->context, p->command) & mask) == want) return 1;
        p->delay(p->context, i < 100 ? 2 : 50);
    }
    return 0;
}

/* One byte of the controller's address space (EC_READ or EC_WRITE). 0: it did not answer in time. */
static inline int ec_access(const EcPorts *p, uint8_t address, uint8_t *value, int write) {
    if (!ec_wait(p, EC_IBF, 0)) return 0;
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
static inline int ec_event_pending(const EcPorts *p) { return (p->in(p->context, p->command) & EC_SCI_EVT) != 0; }

/* Takes one event off the controller: 1 and its number in *query, 0 when there is none (no SCI_EVT, or the controller
 * answered 0: nothing left), -1 when it did not answer in time. */
static inline int ec_query(const EcPorts *p, uint8_t *query) {
    *query = 0;
    if (!ec_event_pending(p)) return 0;
    if (!ec_wait(p, EC_IBF, 0)) return -1;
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

/* How often to look for events: boot-arg anec_query=<ms>, 0 turns it off, 10 at least, 1000 at most. Without it every 100 ms on
 * ASUS firmware, the only one this has run on, and not at all on another maker's until a log from such a laptop says it is safe. */
static inline uint32_t ec_query_period(int given, uint32_t ms, int asus) {
    if (!given) return asus ? 100 : 0;
    if (!ms) return 0;
    return ms < 10 ? 10 : ms > 1000 ? 1000 : ms;
}
