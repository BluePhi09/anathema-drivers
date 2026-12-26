// host test: g++ -std=gnu++17 -Wall -o t sleep_guard_test.cpp && ./t
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "../sleep_guard.h"
int main() {
    { SleepGuard g; for (int i = 0; i < 9; i++) { assert(!g.tried(false)); assert(!g.tried(true)); } }     // never twice in a row
    { SleepGuard g; assert(!g.tried(false)); assert(g.tried(false)); assert(!g.tried(false)); assert(g.gaveUp); }   // once only
    puts("sleep_guard: ok");
}
