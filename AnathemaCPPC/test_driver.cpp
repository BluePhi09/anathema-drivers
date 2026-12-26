// The driver itself on a made-up IOKit with made-up registers: see test_driver.sh
#include "../shared/test_iokit.h"
typedef int32_t SInt32;
#define OSIncrementAtomic(p) (++*(p))
#define mp_rendezvous_no_intrs mp_rendezvous_no_intrs_
#define rdmsr_carefully rdmsr_carefully_
#include "driver.inc"

static int bad, rounds, dead = -1, odd = -1;            // the processor whose registers fault, or say 0
static void ok(bool yes, const char *what) { printf("%-70s %s\n", what, yes ? "ok" : "FAILED"); bad += !yes; }
static int cpu;
extern "C" void mp_rendezvous_no_intrs_(void (*f)(void *), void *arg) { rounds++; for (cpu = 0; cpu < 4; cpu++) f(arg); }
extern "C" int rdmsr_carefully_(uint32_t, uint32_t *lo, uint32_t *hi) { *lo = cpu == odd ? 0 : 0xd04d1818; *hi = 0; return cpu == dead; }
static AnathemaCPPC *make(IOService *on) {
    auto *d = new AnathemaCPPC; d->attach(on);
    if (d->start(on)) return d;
    d->detach(on); d->release(); return nullptr;
}
int main() {
    auto *on = new IOService; const int before = objects;
    for (int i = 0; i < 5; i++) {
        AnathemaCPPC *d = make(on);
        ok(d && d->pm, "it starts");
        for (int k = 0; k < 5; k++) { d->setPowerState(0, d); d->setPowerState(1, d); }
        ok(rounds == 7, "and sets the registers again at each wake"); rounds = 0;
        d->stop(on);
        ok(!d->pm, "unloaded: out of the power tree, no sleep calls it any more");
        d->detach(on); d->release();
    }
    dead = 2; ok(!make(on), "one processor without the registers: left alone"); dead = -1;
    odd = 3; ok(!make(on) && rounds == 2, "one that says 0: left alone too");
    ok(objects == before, "nothing left behind");
    printf("cppc driver: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
