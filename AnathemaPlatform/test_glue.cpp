// host test of laptop_glue.h on a pretended laptop; test_policy.sh builds and breaks it
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "laptop_glue.h"

struct Laptop {
    uint64_t t = 1000, sta = 0x1f, online = 0, bif[5] = {1, 5000, 4500, 1, 11400}, bst[4] = {1, 1500, 2000, 11300};
    bool bad = false, badInfo = false, noAdapter = false;       // the controller doesn't answer
    int up = 0, ups = 0, removals = 0, shown = -1, in = -1, told = 0; unsigned ms = 0; uint32_t arg = 1;
    bool value(const char *m, uint64_t *v) { if (bad || strcmp(m, "_STA")) return false; *v = sta; return true; }
    size_t package(const char *m, uint64_t *n, size_t) {
        if (bad) return 0;
        if (!strcmp(m, "_BST")) { memcpy(n, bst, sizeof bst); return 4; }
        if (strcmp(m, "_BIF") || badInfo) return 0;
        memcpy(n, bif, sizeof bif); return 5;
    }
    bool adapter(uint64_t *o) { if (noAdapter) return false; *o = online; return true; }
    uint64_t seconds() { return t; }
    void publish(const BatteryInfo &, const BatteryState &s, bool) { shown = (int)s.percent; }
    void removed(bool) { removals++; shown = -1; }
    void notice(bool u) { assert(u != (bool)up); up = u; ups += u; }
    void pace(unsigned m) { ms = m; }
    void charger(bool i) { in = i; told++; }
    void bootArg(const char *name, uint32_t *v) { if (!strcmp(name, "anbat_empty")) *v = arg; }
    void percent(int p) { bst[2] = (uint64_t)(4500 * p / 100); }
    // polls as the driver does for so long; seconds until the notice, -1: none
    int run(BatteryGlue &g, Charges &c, int secs) {
        for (uint64_t s = t; t - s < (uint64_t)secs; t += (ms ? ms : 10000) / 1000) { g.poll(*this, c); if (up) return (int)(t - s); }
        return -1;
    }
};
static void battery() {
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); assert(h.run(g, c, 100) == -1 && h.shown == 44);
      for (int p = 40; p > 3; p--) { h.percent(p); assert(h.run(g, c, 20) == -1); }
      h.percent(3); int s = h.run(g, c, 600); assert(s >= 20 && s <= 40 && h.ms == 2000);
      h.online = 1; g.poll(h, c); assert(!h.up && h.ms != 2000); }                          // the charger calls it off at the next look
    // the root domain hears of the charger once for every change, also where only the battery knows of it
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.run(g, c, 50); assert(h.in == 0 && h.told == 1);
      h.online = 1; h.run(g, c, 50); assert(h.in == 1 && h.told == 2); h.online = 0; g.poll(h, c); assert(h.in == 0 && h.told == 3);
      h.online = 1; h.sta = 0x0f; g.poll(h, c); assert(h.in == 1 && h.told == 4); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.noAdapter = true; g.poll(h, c); assert(h.in == 0); h.bst[0] = 2; g.poll(h, c); assert(h.in == 1); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.noAdapter = true; g.poll(h, c); h.sta = 0x0f; g.poll(h, c); assert(h.in == 1); }   // it runs: on something
    // a full charge of 0xFFFF, right after unplugging
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.online = 1; h.bst[0] = 2; h.run(g, c, 50); h.online = 0; h.bst[0] = 1; h.bif[2] = 0xffff;
      assert(h.run(g, c, 2000) == -1 && h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[2] = 0xffff; assert(h.run(g, c, 600) == -1 && h.shown == 40);     // from the start: by design
      h.online = 1; h.bif[2] = 4500; h.run(g, c, 30); assert(h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[2] = 0; assert(h.run(g, c, 600) == -1 && h.shown == 40);
      h.bif[2] = ACPI_UNKNOWN; h.sta = 0; g.poll(h, c); h.sta = 0x1f; assert(h.run(g, c, 600) == -1 && h.shown == 40); }
    // a wrong full charge that the bound lets pass is read again before it counts
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[1] = 100000; h.bif[2] = 100000; g.poll(h, c); assert(h.shown == 2);
      h.bif[1] = 5000; h.bif[2] = 4500; assert(h.run(g, c, 600) == -1 && h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); assert(h.run(g, c, 900) >= 120);        // removed during the minute
      h.sta = 0x0f; g.poll(h, c); assert(!h.up && h.removals == 1); g.poll(h, c); assert(h.removals == 1); }
    // the controller falls silent: one missed answer is none, three take the notice back, the charger at once
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); h.run(g, c, 900); assert(h.up);
      h.bad = true; g.poll(h, c); assert(h.up); g.poll(h, c); assert(h.up); g.poll(h, c); assert(!h.up);
      h.bad = false; assert(h.run(g, c, 900) >= 120);
      h.bad = true; h.online = 1; g.poll(h, c); assert(!h.up); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); h.run(g, c, 900);                        // misses now and then
      h.noAdapter = true; for (int i = 0; i < 99; i++) { h.bad = i % 3; g.poll(h, c); assert(h.up); } }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.badInfo = true; assert(h.run(g, c, 900) == -1 && h.shown == -1); }
    // no voltage, no reading; and zeros after it are as doubtful as before
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.run(g, c, 30); h.percent(0); h.bst[3] = ACPI_UNKNOWN; assert(h.run(g, c, 900) == -1);
      h.bst[3] = 0; assert(h.run(g, c, 900) == -1); h.bst[3] = 11000; assert(h.run(g, c, 900) >= 120); }
    // asleep with the notice up, or at 10 % and awake at 2 %: two minutes to find the charger
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(10); h.run(g, c, 60); g.sleeps(h); h.percent(2); assert(h.run(g, c, 900) >= 120);
      g.sleeps(h); assert(!h.up); assert(h.run(g, c, 900) >= 120 && h.ups == 2); }
    { Laptop h; Charges c; BatteryGlue g; h.arg = 0; g.begin(h, 0); h.percent(0); assert(h.run(g, c, 9000) == -1); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(8); h.run(g, c, 30); h.percent(6); h.bst[0] |= 4;     // critical: its own charge is no other's
      int s = h.run(g, c, 600); assert(s >= 20 && s <= 40); }
    { Charges c; c.read(0, 1, 5); c.read(1, 80, 5); c.read(2, 5, 5); assert(c.other(0, 5) == 80 && c.other(1, 5) == 5 && c.other(1, 200) == -1); }
    // two batteries, by every pair of slots
    for (int a = 0; a < Charges::kSlots; a++) for (int b = 0; b < Charges::kSlots; b++) if (a != b) {
        Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, a); f.begin(k, b); k.percent(50); h.percent(2);
        for (int i = 0; i < 60; i++) { f.poll(k, c); g.poll(h, c); h.t = k.t += 10; assert(!h.up); }        // the other is half full
        k.percent(1); for (int i = 0; i < 30; i++) { f.poll(k, c); g.poll(h, c); h.t = k.t += 10; }
        assert(h.up && k.up);
    }
    { Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, 0); f.begin(k, 1); h.percent(2); k.bad = true;      // the other never answers:
      int first = -1; for (int i = 0; i < 60; i++) { f.poll(k, c); g.poll(h, c); if (h.up && first < 0) first = i * 10; h.t = k.t += 10; }
      assert(first > 120 && first <= 260); }                                                                    // waited for, not for ever
    { Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, 0); f.begin(k, 1); f.poll(k, c); h.percent(2); g.poll(h, c); k.sta = 0; f.poll(k, c);
      h.t += 10; assert(h.run(g, c, 900) <= 140 && h.up); }                                                     // taken out: no longer counts
}

struct Lid {
    uint64_t t = 1000, open = 1; bool ok = true, ext = false, empty = false, dark = false; unsigned long power = 4; uint32_t arg = 1;
    char log[4000] = "";                 // D dark, L light, o open, O opened by somebody, C closed, c/n closed/open but not told
    void add(char c) { size_t n = strlen(log); assert(n < sizeof log - 1); log[n] = c; log[n + 1] = 0; }
    bool lid(uint64_t *o) { *o = open; return ok; }
    uint64_t seconds() { return t; }
    unsigned long screenPower() { return power; }
    bool external() { return ext; }
    bool batteryEmpty() { return empty; }
    void bootArg(const char *name, uint32_t *v) { if (!strcmp(name, "anlid_sleep")) *v = arg; }
    void darken(bool d) { dark = d; power = d ? 1 : 4; add(d ? 'D' : 'L'); }
    void root(RootWord w, bool closed) { add(w == kRootOpen ? 'o' : w == kRootOpened ? 'O' : w == kRootClosed ? 'C' : closed ? 'c' : 'n'); }
    const char *run(LidGlue &g, uint64_t o, int secs) { open = o; for (int i = 0; i < secs; i++, t++) g.poll(*this); return log; }
};
#define IS(l, s) (strcmp((l).log, s) ? (printf("line %d: %s, not %s\n", __LINE__, (l).log, s), assert(0)) : (void)0, (l).log[0] = 0)
static void lid() {
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); IS(l, "o"); l.run(g, 0, 300); IS(l, "DC"); l.run(g, 1, 5); IS(l, "OL"); l.run(g, 0, 5); IS(l, "DC"); }
    { Lid l; LidGlue g; l.arg = 0; g.begin(l); l.run(g, 1, 5); IS(l, "n"); l.run(g, 0, 300); IS(l, "Dc"); l.run(g, 1, 5); IS(l, "nL"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 0, 300); IS(l, "c"); l.run(g, 1, 5); IS(l, "OL"); l.run(g, 0, 5); IS(l, "DC"); }       // closed at the start
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = true; l.run(g, 0, 300); IS(l, "oC");                                    // another screen
      l.ext = false; l.run(g, 0, 5); IS(l, "D"); }                                                                                 // unplugged
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 5); IS(l, "oDC"); l.power = 4; l.run(g, 0, 50); IS(l, "");          // lit by a key
      l.run(g, 0, 10); IS(l, "D"); for (int i = 0; i < 5; i++) { l.power = 4; l.run(g, 0, 70); } IS(l, "D");
      g.woke(); l.power = 4; l.run(g, 0, 50); IS(l, "C"); l.run(g, 0, 20); IS(l, "D"); }                                            // slept since, still closed
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 5); g.woke(); l.run(g, 1, 5); IS(l, "oDCOL"); }                      // woken by the lid
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 5); l.run(g, 1, 1); IS(l, "oDCOL"); l.power = 1; l.run(g, 1, 5); IS(l, "L");   // dark just after opening
      l.run(g, 1, 9); l.power = 1; l.run(g, 1, 50); IS(l, ""); }                                                                  // and later: as wanted
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); g.woke(); l.run(g, 1, 5); IS(l, "oo"); }                                       // slept and woke open
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.empty = true; l.run(g, 0, 50); IS(l, "oDc"); l.empty = false; l.run(g, 0, 5); IS(l, "C"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 5); l.empty = true; l.run(g, 0, 50); IS(l, "oDC"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); IS(l, "o"); l.ok = false; l.run(g, 0, 50); IS(l, ""); }                         // no answer
    Screen panel = {true, false, true}, firmware = {false, true, false}, tv = {false, false, false}, chip = {false, false, true};
    assert(!other_screen(&panel, 1, true) && !other_screen(&firmware, 1, true) && !other_screen(&chip, 1, true) && !other_screen(&panel, 0, true));
    assert(other_screen(&tv, 1, true) && !other_screen(&tv, 1, false) && other_screen(&panel, 2, true));
    Screen odd = {true, false, false}; assert(!other_screen(&odd, 1, true));
}
int main() { battery(); lid(); puts("laptop_glue: ok"); }
