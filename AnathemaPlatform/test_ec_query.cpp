// host test for ec_query.h against a model of an ACPI embedded controller:
//   clang++ -std=gnu++17 -o /tmp/tq test_ec_query.cpp && /tmp/tq
#include "ec_query.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <deque>

// The controller takes a byte some status reads after it was written (IBF set until then), keeps 256 bytes of RAM and a
// queue of events. SCI_EVT stays up while the queue is not empty.
struct FakeEC {
    uint8_t ram[256] = {};
    std::deque<uint8_t> events;
    int latency = 3;            // status reads until a written byte is taken
    bool stuck = false;         // never takes a byte
    bool mute = false;          // takes bytes but never answers a read or query
    bool absent = false;        // nothing behind the ports
    unsigned late = 0;          // the answer needs this many microseconds more
    unsigned readyAt = 0;
    int busy = 0;               // status reads left before IBF clears
    uint8_t out = 0;
    bool obf = false;
    enum { IDLE, READ_ADDR, WRITE_ADDR, WRITE_VALUE } state = IDLE;
    uint8_t address = 0;
    int pendingPort = -1, pendingValue = 0;
    unsigned waitedUs = 0, sleptUs = 0, statusReads = 0, queries = 0;

    uint8_t status() const {
        if (absent) return 0xff;
        bool obf = this->obf && waitedUs >= readyAt;
        return (obf ? EC_OBF : 0) | (busy || stuck ? EC_IBF : 0) | (events.empty() ? 0 : EC_SCI_EVT);
    }
    void answer(uint8_t v) { out = v; obf = true; readyAt = late ? waitedUs + late : 0; }
    void take() {               // the controller handles the byte that was written
        int port = pendingPort;
        uint8_t v = (uint8_t)pendingValue;
        pendingPort = -1;
        if (port == 0x66) {
            if (v == EC_READ) state = READ_ADDR;
            else if (v == EC_WRITE) state = WRITE_ADDR;
            else if (v == EC_QUERY) {
                queries++;
                uint8_t q = 0;
                if (!events.empty()) { q = events.front(); events.pop_front(); }
                if (!mute) answer(q);
                state = IDLE;
            }
        } else if (port == 0x62) {
            if (state == READ_ADDR) { if (!mute) answer(ram[v]); state = IDLE; }
            else if (state == WRITE_ADDR) { address = v; state = WRITE_VALUE; }
            else if (state == WRITE_VALUE) { ram[address] = v; state = IDLE; }
        }
    }
    uint8_t in(uint16_t port) {
        if (absent) { statusReads++; return 0xff; }
        if (port == 0x62) { assert(obf && waitedUs >= readyAt); obf = false; return out; }
        statusReads++;
        uint8_t s = status();
        if (busy && !stuck && --busy == 0) take();
        return s;
    }
    void out_(uint16_t port, uint8_t v) {
        assert(!absent);
        assert(!(obf && port == 0x66));      // an old answer is still there: it would be taken for the new one's
        assert(!busy);          // the host must wait for IBF to clear before it writes
        pendingPort = port;
        pendingValue = v;
        busy = latency;
        if (!busy) take();
    }
    static uint8_t In(void *c, uint16_t p) { return ((FakeEC *)c)->in(p); }
    static void Out(void *c, uint16_t p, uint8_t v) { ((FakeEC *)c)->out_(p, v); }
    static void Delay(void *c, unsigned us) { ((FakeEC *)c)->waitedUs += us; if (us >= 1000) ((FakeEC *)c)->sleptUs += us; }
    EcPorts ports() { return EcPorts{this, In, Out, Delay, 0x62, 0x66}; }
};

int main() {
    char name[5];
    ec_query_method(0x0e, name); assert(!strcmp(name, "_Q0E"));
    ec_query_method(0xa0, name); assert(!strcmp(name, "_QA0"));
    ec_query_method(0x80, name); assert(!strcmp(name, "_Q80"));
    ec_query_method(0xff, name); assert(!strcmp(name, "_QFF"));

    assert(ec_query_period(0, 0, 1) == 100);    // no boot-arg, ASUS firmware
    assert(ec_query_period(0, 0, 0) == 0);      // no boot-arg, another maker's: off
    for (int asus : {0, 1}) {
        assert(ec_query_period(1, 0, asus) == 0);   // anec_query=0: off
        assert(ec_query_period(1, 1, asus) == 10 && ec_query_period(1, 50, asus) == 50 && ec_query_period(1, 99999, asus) == 1000);
    }

    {   // reads and writes of the address space, also when the controller is slow
        for (int latency : {0, 1, 3, 40, 150}) {
            FakeEC ec; ec.latency = latency;
            EcPorts p = ec.ports();
            ec.ram[0x42] = 0x5a;
            uint8_t v = 0;
            assert(ec_access(&p, 0x42, &v, 0) && v == 0x5a);
            v = 0x99;
            assert(ec_access(&p, 0x10, &v, 1) && ec.ram[0x10] == 0x99);
            assert(ec_access(&p, 0x10, &v, 0) && v == 0x99);
        }
    }
    {   // no event: the status register is read and nothing is written
        FakeEC ec; EcPorts p = ec.ports();
        uint8_t q = 0xee;
        assert(ec_query(&p, &q) == 0 && q == 0 && ec.queries == 0);
    }
    {   // events come off in order, SCI_EVT goes down after the last one
        FakeEC ec; EcPorts p = ec.ports();
        for (uint8_t e : {0x80, 0xa0, 0x0e, 0x0f}) ec.events.push_back(e);
        uint8_t q, seen[8]; int n = 0, r;
        while ((r = ec_query(&p, &q)) == 1) seen[n++] = q;
        assert(r == 0 && n == 4 && seen[0] == 0x80 && seen[1] == 0xa0 && seen[2] == 0x0e && seen[3] == 0x0f);
        assert(!ec_event_pending(&p) && ec.queries == 4);
    }
    {   // an event that arrives between an address-space read and the next query is not lost, and the read is right
        FakeEC ec; EcPorts p = ec.ports();
        ec.ram[3] = 7;
        uint8_t v = 0, q = 0;
        assert(ec_query(&p, &q) == 0);
        ec.events.push_back(0x80);
        assert(ec_access(&p, 3, &v, 0) && v == 7);
        assert(ec_query(&p, &q) == 1 && q == 0x80);
    }
    {   // SCI_EVT up but the controller answers 0 (it had nothing after all): no method to run
        FakeEC ec; EcPorts p = ec.ports();
        ec.events.push_back(0);
        uint8_t q = 0xee;
        assert(ec_query(&p, &q) == 0 && q == 0 && ec.queries == 1);
    }
    {   // a controller that never takes the byte: -1, a quarter of a second, nearly all of it asleep
        FakeEC ec; EcPorts p = ec.ports();
        ec.events.push_back(0x80);
        ec.stuck = true;
        uint8_t q;
        assert(ec_query(&p, &q) == -1);
        assert(ec.waitedUs == 251000 && ec.sleptUs == 250000);
        uint8_t v;
        ec.waitedUs = 0;
        assert(!ec_access(&p, 0, &v, 0) && ec.waitedUs == 251000);
    }
    {   // one that takes the query and never answers it
        FakeEC ec; EcPorts p = ec.ports();
        ec.events.push_back(0x80);
        ec.mute = true;
        uint8_t q;
        assert(ec_query(&p, &q) == -1 && q == 0);
    }
    {   // no controller at all: nothing written, 1 ms, no event though SCI_EVT reads as set
        FakeEC ec; EcPorts p = ec.ports();
        ec.absent = true;
        uint8_t q = 1, v = 0;
        assert(!ec_event_pending(&p) && ec_query(&p, &q) == 0 && ec.waitedUs == 0);
        assert(!ec_access(&p, 0, &v, 0) && ec.waitedUs <= 1000);
        assert(!ec_ready(&p));
    }
    {   // an answer after 150 ms counts; one that comes after we gave up is thrown away, not taken for the next one
        FakeEC ec; EcPorts p = ec.ports();
        ec.ram[1] = 11; ec.ram[2] = 22; ec.late = 150000;
        uint8_t v = 0, q = 0;
        assert(ec_access(&p, 1, &v, 0) && v == 11);
        ec.late = 400000;
        assert(!ec_access(&p, 1, &v, 0));
        ec.late = 0; ec.waitedUs += 400000;
        assert(ec_access(&p, 2, &v, 0) && v == 22);
        ec.late = 400000; assert(!ec_access(&p, 1, &v, 0));
        ec.late = 0; ec.waitedUs += 400000;
        ec.events.push_back(0x80);
        assert(ec_query(&p, &q) == 1 && q == 0x80);
    }
    {   // given up after ten in a row, tried again after 5, 10, 20, 40, 60, 60 s, back with the first answer
        EcHealth h = {};
        uint64_t now = 1000;
        for (int i = 0; i < 9; i++) assert(!ec_result(&h, now, 0) && !ec_quiet(&h, now));
        assert(!ec_result(&h, now, 1));                     // one answer in between: from the start
        for (int i = 0; i < 9; i++) assert(!ec_result(&h, now, 0) && !ec_quiet(&h, now));
        assert(ec_result(&h, now, 0) == 1);
        for (unsigned pause : {5000, 10000, 20000, 40000, 60000, 60000}) {
            assert(ec_quiet(&h, now) && ec_quiet(&h, now + pause - 1) && !ec_quiet(&h, now + pause));
            now += pause;
            assert(ec_result(&h, now, 0) == 0);
        }
        now += 60000;
        assert(ec_result(&h, now, 1) == 2 && !ec_quiet(&h, now) && ec_result(&h, now, 0) == 0 && !ec_quiet(&h, now));
    }
    {   // a storm: 32 at once, then 20 a second; ordinary events are never held back
        EcBudget b = {};
        int ran = 0;
        for (uint64_t ms = 5000; ms < 15000; ms++) ran += ec_may_query(&b, ms);
        assert(ran >= 230 && ran <= 233);
        uint64_t ms = 100000;
        for (int i = 0; i < 1000; i++, ms += 50) assert(ec_may_query(&b, ms));
        ms += 10000;
        for (int i = 0; i < 32; i++) assert(ec_may_query(&b, ms));
        assert(!ec_may_query(&b, ms) && !ec_may_query(&b, ms + 49) && ec_may_query(&b, ms + 50) && !ec_may_query(&b, ms + 50));
    }
    assert(ec_skipped(0x7fa0, 0x7f) && ec_skipped(0x7fa0, 0xa0) && !ec_skipped(0x7fa0, 0x50) && !ec_skipped(0, 0x50) && !ec_skipped(0x100, 0));
    puts("ec_query: ok");
}
