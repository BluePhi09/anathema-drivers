// host test: g++ -std=gnu++17 -Wall -o /tmp/t test_policy.cpp && /tmp/t      (test_policy.sh also breaks each rule once)
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "laptop_policy.h"

static void lid() {
    { LidPolicy p; assert(p.step(false, true, false, 1) == kLidNothing);           // open at the start
      assert(p.step(true, true, false, 5) == kLidDark);
      assert(p.step(true, true, false, 6) == kLidNothing);                          // still going dark
      assert(p.step(true, false, false, 300) == kLidNothing);                       // dark, stays so
      assert(p.step(false, false, false, 301) == kLidLight);
      assert(p.step(false, true, false, 302) == kLidNothing);
      assert(p.step(true, true, false, 303) == kLidDark); }                         // again, without waiting
    { LidPolicy p; p.step(true, false, false, 90); assert(p.step(false, false, false, 100) == kLidLight);     // dark again right after opening
      assert(p.step(false, false, false, 101) == kLidLight && p.step(false, true, false, 102) == kLidNothing);
      assert(p.step(false, false, false, 108) == kLidLight && p.step(false, false, false, 109) == kLidNothing);     // later somebody wants it dark
      p.step(true, true, false, 110); assert(p.step(true, false, false, 111) == kLidNothing); }
    { LidPolicy p; assert(p.step(false, false, false, 1) == kLidNothing && p.step(false, false, false, 2) == kLidNothing); }    // never closed
    { LidPolicy p; assert(p.step(true, true, false, 1) == kLidNothing);            // closed at the start: a dock
      for (int s = 2; s < 1000; s++) assert(p.step(true, true, false, s) == kLidNothing);
      assert(p.step(false, true, false, 1000) == kLidLight); }
    { LidPolicy p; p.step(false, true, true, 1);                                   // another display
      for (int s = 2; s < 1000; s++) assert(p.step(true, true, true, s) == kLidNothing);
      assert(p.step(true, true, false, 1000) == kLidDark);                          // unplugged
      assert(p.step(false, true, true, 1001) == kLidLight); }
    { LidPolicy p; int n = 0; p.step(false, true, false, 0); p.step(true, true, false, 1); p.step(false, true, false, 2);
      p.step(true, true, true, 3); for (int s = 4; s < 1000; s++) n += p.step(true, true, false, s) == kLidDark;
      assert(n == 8 + LidPolicy::kMostAsks - 1); }                              // each closing counts anew: every 8 s for a minute, then as below
    { LidPolicy p; int n = 0; p.step(true, true, false, 0); p.step(false, true, false, 1); p.step(true, true, false, 2);
      for (int s = 3; s < 1000; s++) n += p.step(true, true, false, s) == kLidDark;
      p.step(false, true, false, 1000); p.step(true, true, false, 1001);
      for (int s = 1002; s < 2000; s++) n += p.step(true, true, false, s) == kLidDark;
      assert(n == 2 * (LidPolicy::kMostAsks - 1)); }
    { LidPolicy p; p.step(false, true, false, 0); int n = 0, first = 0, third = 0;            // something keeps lighting it
      for (int s = 1; s < 10000; s++) if (p.step(true, true, false, s) == kLidDark && ++n) (n == 2 ? first : third) = s;
      assert(n == LidPolicy::kMostAsks && first == 61 && third == 121);
      p.step(false, true, false, 10000); assert(p.step(true, true, false, 10001) == kLidDark); }
    { LidPolicy p; p.step(false, true, false, 0); p.step(true, true, false, 1);    // a display plugged in while closed
      for (int s = 2; s < 1000; s++) assert(p.step(true, true, true, s) == kLidNothing); }
    // the other display is pulled while the lid is closed: dark at the next look, whatever was before
    { LidPolicy p; p.step(false, true, true, 1); assert(p.step(true, true, true, 2) == kLidNothing && p.step(true, true, false, 3) == kLidDark);
      assert(p.step(true, true, false, 4) == kLidNothing && p.step(true, true, false, 63) == kLidDark); }
    // WindowServer starts anew at the pull and lights the screen each time: dark again within 8 s for a minute, then as ever
    { LidPolicy p; p.step(false, true, true, 1); p.step(true, true, true, 2); int n = 0, late = 0, prev = 100;
      for (int s = 100; s < 160; s++) if (p.step(true, true, false, s) == kLidDark) { assert(s - prev <= 8); prev = s; n++; }
      assert(n == 8 && prev == 156);
      for (int s = 160; s < 2000; s++) if (p.step(true, true, false, s) == kLidDark) { assert(s - prev >= 60); prev = s; late++; }
      assert(late == 2); }
    { LidPolicy p; assert(p.step(true, true, true, 1) == kLidNothing && p.step(true, true, true, 2) == kLidNothing);     // closed at the start
      assert(p.step(true, true, false, 3) == kLidDark); }
    { LidPolicy p; assert(p.step(true, true, true, 1) == kLidNothing && p.step(true, true, false, 2) == kLidDark); }
    { LidPolicy p; assert(p.step(true, true, false, 1) == kLidNothing && p.step(true, true, true, 9) == kLidNothing);    // the display came later
      assert(p.step(true, true, false, 10) == kLidDark); }
    { LidPolicy p; p.step(false, true, true, 0); int n = 0;                         // in and out: no last time
      for (int s = 1; s < 100; s++) n += p.step(true, true, s % 2 != 0, s) == kLidDark;
      assert(n == 49); }
    { LidPolicy p; p.step(false, true, true, 0); p.step(true, true, true, 1);       // pulled while the display is off: dark once it is lit
      for (int s = 2; s < 50; s++) assert(p.step(true, false, false, s) == kLidNothing);
      assert(p.step(true, true, false, 50) == kLidDark); }
    { LidPolicy p; p.step(false, true, true, 0); p.step(true, true, true, 1); p.woke(100);      // a wake: the display is found again, or it was pulled
      for (int s = 100; s < 110; s++) assert(p.step(true, true, false, s) == kLidNothing);
      assert(p.step(true, true, true, 110) == kLidNothing && p.step(true, true, true, 200) == kLidNothing);
      p.woke(300); for (int s = 300; s < 315; s++) assert(p.step(true, true, false, s) == kLidNothing);
      assert(p.step(true, true, false, 315) == kLidDark); }
    { LidPolicy p; p.step(true, true, true, 1); p.step(false, true, true, 2); p.step(true, true, false, 3);     // of this closing only
      assert(p.step(true, true, false, 4) == kLidNothing); }
}
static uint64_t now = 1000;
static bool read(EmptyPolicy &p, int percent, bool critical = false, int other = -1, uint32_t mv = 11000, bool discharging = true, bool online = false) {
    now += 10;
    return p.step(discharging, online, critical, percent, mv, other, now);
}
// seconds from the first such reading until it counts as empty, -1: never
static int until(EmptyPolicy &p, int percent, bool critical = false) {
    for (int n = 0; n < 1000; n++) if (read(p, percent, critical)) return n * 10;
    return -1;
}
static void known(EmptyPolicy &p, int percent) { read(p, percent, false, 80); read(p, percent, false, 80); }     // two readings agree
static void battery() {
    { EmptyPolicy p; for (int c = 100; c > 3; c--) assert(!read(p, c));
      assert(until(p, 3) == 20);
      assert(!p.step(true, true, false, 3, 11000, -1, now));                        // charger in: over at once
      assert(until(p, 3) == 20); }
    { EmptyPolicy p; assert(until(p, 2) == 120); }                                  // switched on with an empty one
    { EmptyPolicy p; known(p, 60); assert(until(p, 0) == 120); }                     // 60 % to 0
    { EmptyPolicy p; read(p, 18); assert(until(p, 3) == 120); }                     // one reading confirms nothing
    { EmptyPolicy p; known(p, 60); read(p, 0); read(p, 0, false, -1, 0); assert(until(p, 0) == 120); }   // still doubtful after a gap
    { EmptyPolicy p; known(p, 60); read(p, 0, false, -1, 0); assert(until(p, 0) == 120); }               // what came without a voltage is no reading
    { EmptyPolicy p; known(p, 60); read(p, 0, false, 80); assert(until(p, 0) == 120); }                  // and after a reading that did not count
    { EmptyPolicy p; known(p, 60); read(p, 0); read(p, 12); assert(until(p, 3) == 20); }                 // fell far, then went on falling as batteries do
    { EmptyPolicy p; known(p, 18); assert(until(p, 3) == 20); }                      // an old battery's drop
    { EmptyPolicy p; known(p, 60); for (int n = 0; n < 200; n++) assert(!read(p, n % 12 ? 0 : 60)); }     // wrong readings now and then
    { EmptyPolicy p; known(p, 4); for (int n = 0; n < 99; n++) assert(!p.step(true, false, false, 3, 11000, -1, now)); }   // a storm of events
    { EmptyPolicy p; known(p, 4); now += 10; assert(!p.step(true, false, false, 3, 11000, -1, now)); now += 60;
      assert(!p.step(true, false, false, 3, 11000, -1, now)); }                     // two readings are too few, however far apart
    { EmptyPolicy p; known(p, 9); assert(until(p, 8, true) == -1); assert(until(p, 7, true) == 20); }     // the firmware says critical
    { EmptyPolicy p; known(p, 9); assert(until(p, 7) == -1); }
    { EmptyPolicy p; known(p, 5); for (int n = 0; n < 99; n++) assert(!read(p, 0, false, 80)); // the second battery is still full
      assert(until(p, 0) == 20); }
    { EmptyPolicy p; known(p, 5); for (int n = 0; n < 99; n++) assert(!read(p, 0, false, -1, 0)); }       // no voltage: no reading
    { EmptyPolicy p; known(p, 5); for (int n = 0; n < 99; n++) assert(!read(p, 0, false, -1, 11000, false)); }     // not discharging
    { EmptyPolicy p; known(p, 5); for (int n = 0; n < 99; n++) assert(!read(p, 0, false, -1, 11000, true, true)); }
    { EmptyPolicy p; known(p, 4); assert(until(p, 3) == 20); p.unknown(); assert(!p.empty && until(p, 3) == 120); }
}
static void woken() {
    { LidPolicy p; p.step(false, true, false, 0); int n = 0; for (int s = 1; s < 1000; s++) n += p.step(true, true, false, s) == kLidDark;
      assert(n == LidPolicy::kMostAsks); p.woke(1000);
      for (int s = 1000; s < 1060; s++) assert(p.step(true, true, false, s) == kLidNothing);
      assert(p.step(true, true, false, 1060) == kLidDark); }
    { LidPolicy p; p.step(true, true, false, 0); p.woke(1); for (int s = 2; s < 999; s++) assert(p.step(true, true, false, s) == kLidNothing); }     // a dock that slept
    { LidPolicy p; p.step(false, true, false, 0); p.woke(1); assert(p.step(true, true, false, 2) == kLidDark); }
}
int main() { woken(); lid(); battery(); puts("laptop_policy: ok"); }
