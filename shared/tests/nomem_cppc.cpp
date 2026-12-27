// AnathemaCPPC asks for nothing itself; what is left is IOService refusing its start
#include "../test_nomem.h"
typedef int32_t SInt32;
#define OSIncrementAtomic(p) (++*(p))
#define mp_rendezvous_no_intrs mp_rendezvous_no_intrs_
#define rdmsr_carefully rdmsr_carefully_
#include "driver.inc"
static int written;
extern "C" void mp_rendezvous_no_intrs_(void (*f)(void *), void *arg) { f(arg); }
extern "C" int rdmsr_carefully_(uint32_t, uint32_t *lo, uint32_t *hi) { *lo = 0xd04d1818; *hi = 0; return 0; }
int main() {
    everyPlace("cppc", [](bool) {
        auto *on = new IOService; auto *d = new AnathemaCPPC;
        const bool a = d->attach(on), up = a && d->start(on);
        CHECK(up == (failAt == 0 || asked < failAt), "started %d", up);
        CHECK(d->pm == up, "in the power tree: %d, started: %d", d->pm, up);
        if (up) d->stop(on);
        CHECK(!d->pm, "in the power tree at the end");
        d->detach(on); d->release(); on->release();
    });
    return bad != 0;
}
