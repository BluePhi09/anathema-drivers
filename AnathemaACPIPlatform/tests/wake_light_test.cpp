// host test: c++ -std=c++17 tests/wake_light_test.cpp -o OUT && OUT
#include "../wake_light.h"
#include <cstdio>
static int bad;
static void is(bool got, bool want, const char *what) { if (got != want) { printf("WRONG: %s\n", what); bad = 1; } }
int main() {
    is(WakeLight::endsDarkTime(2, 0x0, 0xf, false), true, "full wake from sleep");
    is(WakeLight::endsDarkTime(2, 0x9, 0xf, false), true, "dark wake that becomes a full one");
    is(WakeLight::endsDarkTime(1, 0x0, 0xf, false), false, "still about to change");
    is(WakeLight::endsDarkTime(2, 0x0, 0x9, false), false, "dark wake");
    is(WakeLight::endsDarkTime(2, 0xf, 0x9, false), false, "going to sleep");
    is(WakeLight::endsDarkTime(2, 0xf, 0xf, false), false, "awake already");
    is(WakeLight::endsDarkTime(2, 0x0, 0xf, true), false, "lid closed");
    puts(bad ? "FAILED" : "ok"); return bad;
}
