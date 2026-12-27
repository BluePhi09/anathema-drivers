// host test of laptop_glue.h on a pretended laptop; test_policy.sh builds and breaks it
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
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
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = true; l.run(g, 0, 5); IS(l, "oC"); l.ok = false; l.run(g, 1, 5); IS(l, "");   // closed, then no answer
      l.ext = false; l.run(g, 1, 1); IS(l, "D"); }
    { Lid l; LidGlue g; g.begin(l); l.ext = true; l.run(g, 0, 50); IS(l, "c"); l.ext = false; l.run(g, 0, 1); IS(l, "D"); }          // on since the start with the lid closed
}

struct Edid {
    uint8_t b[256] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0}; size_t length = 128;
    void sum() { for (int k = 0; k < 256; k += 128) { b[k + 127] = 0; for (int i = 0; i < 127; i++) b[k + 127] -= b[k + i]; } }
    Edid(int w, int h) { b[18] = 1; b[19] = 4; b[20] = 0xa5; b[21] = (uint8_t)w; b[22] = (uint8_t)h; sum(); }
    // an extension with these data blocks after a sound block that has HDMI's number inside, at a place where it says nothing
    Edid &cta(std::initializer_list<int> blocks) {
        uint8_t *x = b + 128; int n = 4; length = 256; b[126] = 1; x[0] = 2; x[1] = 3;
        for (int v : {0x25, 0x63, 0x03, 0x0c, 0x00, 0x07}) x[n++] = (uint8_t)v;
        for (int v : blocks) x[n++] = (uint8_t)v;
        x[2] = (uint8_t)n; sum(); return *this;
    }
    bool external() const { return edid_external(b, length); }
};
// a laptop with these screens, its lid closed for ten minutes: is its panel dark, and its session locked?
static bool dark(std::initializer_list<Screen> s) {
    Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = other_screen(s.begin(), (int)s.size()); l.run(g, 0, 600); return l.dark;
}
static void screens() {
    Edid panel(34, 19), big(41, 23), monitor(60, 34), portable(34, 19), projector(0, 0), shape(79, 0), limit(30, 40), below(30, 39);
    assert(!panel.external() && !big.external() && !below.external() && limit.external() && monitor.external());
    assert(!projector.external() && !shape.external() && !Edid(0, 90).external());
    assert(!edid_external(nullptr, 0) && !edid_external(monitor.b, 127));
    { Edid e = monitor; e.b[30]++; assert(!e.external()); }                                 // misread
    { Edid e = monitor; e.b[0] = 1; e.sum(); assert(!e.external()); }
    assert(Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}).external());                // a small or sizeless screen over HDMI
    assert(!Edid(34, 19).cta({0xe3, 0x05, 0x80, 0x00}).external());                         // a panel with colours and HDR in its extension
    assert(!Edid(34, 19).cta({0x65, 0x1a, 0x00, 0x00, 0x03, 0x0c}).external());             // another maker's block
    for (int k = 0; k < 3; k++) { int n[3] = {0x03, 0x0c, 0x00}; n[k]++; assert(!Edid(34, 19).cta({0x65, n[0], n[1], n[2], 0x10, 0x00}).external()); }
    assert(!Edid(34, 19).cta({0x23, 0x03, 0x0c, 0x00}).external());                         // sound formats, no maker's block
    assert(!Edid(34, 19).cta({0x62, 0x03, 0x0c}).external());                               // too short for the number
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[200]++; assert(!e.external()); e.b[200]--; e.length = 128; assert(!e.external()); }
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[128] = 0x70; e.sum(); assert(!e.external()); }
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00}); assert(!e.external()); }           // cut off by the end of the blocks
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[130] = 200; e.sum(); assert(!e.external()); }

    // builtIn, firmware, external, unplug: these drivers all report a pulled monitor (none does yet, see below). NVClean calls no screen built in; AnathemaFB all on the panel's chip; the firmware's has no EDID.
    Screen intelPanel = {true, false, panel.external(), true}, intelMonitor = {true, false, monitor.external(), true};
    Screen nvPanel = {false, false, panel.external(), true}, nvMonitor = {false, false, monitor.external(), true}, nvUnknown = {false, false, false, true};
    Screen firmware = {false, true, false, true}, firmwareMonitor = {false, true, monitor.external(), true};
    assert(dark({}) && dark({intelPanel}) && dark({firmware}));
    assert(dark({nvPanel}));                            // the panel on the NVIDIA chip, alone or switched there beside an Intel one
    assert(dark({nvUnknown}));                          // the same without an EDID
    assert(!dark({nvMonitor}));                         // only the monitor in use, whichever chip the panel hangs on
    assert(!dark({nvPanel, nvMonitor}) && !dark({nvMonitor, nvPanel}) && !dark({intelPanel, nvMonitor}));
    assert(!dark({intelPanel, intelMonitor}) && !dark({firmware, nvMonitor}));
    assert(dark({nvPanel, nvPanel}) && dark({intelPanel, nvPanel}));    // two panels, or two chips that show the same one
    assert(dark({nvPanel, {false, false, portable.external(), true}}));       // could be a second panel
    assert(dark({intelMonitor}) && dark({firmwareMonitor}) && dark({nvPanel, firmwareMonitor}));    // may be on the panel too
    // A driver that says nothing of a pulled monitor: it would count as in use for ever, so the lid counts, as if there were none.
    Screen mute = {false, false, monitor.external(), false};
    assert(monitor_seen(100, 100) && monitor_seen(100, 108) && !monitor_seen(100, 109));        // the driver stopped looking
    assert(!monitor_seen(0, 3) && !monitor_seen(101, 100) && !monitor_seen(~0ull, 100));
    assert(!dark({{false, false, monitor.external(), true}}));      // AnathemaFB with the panel's pipe off: the monitor alone
    assert(dark({mute}) && dark({nvPanel, mute}) && dark({intelPanel, mute}) && !dark({mute, nvMonitor}));
}
int main() { battery(); lid(); screens(); puts("laptop_glue: ok"); }
