// host test of buttons.h: test_buttons.sh
#include "buttons.h"
#include <map>
#include <stdio.h>
#include <string.h>
static int bad;
static void ok(bool yes, const char *what) { printf("%-72s %s\n", what, yes ? "ok" : "FAILED"); bad += !yes; }
struct Chip {
    std::map<uint16_t, uint16_t> r; uint16_t hung = 0; int writes = 0;
    uint16_t in(uint16_t p) { return r.count(p) ? r[p] : 0xffff; }
    void out(uint16_t p, uint16_t v) { writes++; if (p == 0x600 || p == 0x700) r[p] &= ~v | hung; else r[p] = v; }
    // the three ways a press can go: a real chip always latches, QEMU only with the event on; with ACPI events running
    // ACPICA clears it and switches the event off (at once, or after our look at the status: late)
    void press(uint16_t bit, bool qemu, bool acpica) {
        if (qemu && !(r[0x602] & bit)) return;
        r[0x600] |= bit;
        if (acpica && r[0x602] & bit) { r[0x600] &= ~bit | hung; r[0x602] &= ~bit; }
    }
};
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
int main() {
    uint8_t t[244] = {};
    put(t + 56, 0x600); t[88] = 4; put(t + 112, 1 << 5);          // as QEMU's: power button fixed, no Sleep button
    FixedButtons b;
    ok(b.take(t, 244) && b.has == kButtonPower && b.status[0] == 0x600 && b.enable[0] == 0x602 && !b.status[1], "QEMU's table");
    Chip c; c.r = {{0x600, 0x100}, {0x602, 0x21}};
    b.woke(c);
    ok(c.r[0x602] == 0x121 && c.r[0x600] == 0, "the start: event on, the others as they were, an old press gone");
    c.writes = 0;
    ok(!b.poll(c) && !c.writes, "nothing pressed: nothing written");
    for (int way = 0; way < 4; way++) {
        int n = 0;
        for (int i = 0; i < 3; i++) { c.press(0x100, way & 1, way & 2); n += b.poll(c) == kButtonPower; n += 10 * !!b.poll(c); }
        char what[80]; snprintf(what, sizeof what, "three presses are three: %s, ACPI events %s", way & 1 ? "QEMU" : "real chip", way & 2 ? "on" : "off");
        ok(n == 3 && c.r[0x602] == 0x121, what);
    }
    c.r[0x600] |= 0x100; { const bool one = b.poll(c) == kButtonPower; c.r[0x602] &= ~0x100; ok(one && !b.poll(c) && c.r[0x602] == 0x121, "ACPICA slower than us: still one press, and the event is on again"); }
    c.r[0x600] = 0x0531;
    ok(b.poll(c) == kButtonPower && c.r[0x600] == 0x0431, "a press, and only its own bit is cleared");
    ok(!b.poll(c), "heard once");
    c.r[0x600] |= 0x300;
    ok(b.poll(c) == kButtonPower, "a Sleep button the table denies is not one");
    c.hung = 0x100; c.r[0x600] |= 0x100;
    ok(b.poll(c) == kButtonPower && !b.poll(c) && !b.poll(c), "a bit that can't be cleared is one press, not one after the other");
    c.r[0x602] &= ~0x100;
    ok(!b.poll(c) && !b.poll(c) && c.r[0x602] == 0x21, "nor when ACPICA switches its event off: it stays off");
    c.hung = 0; c.r[0x600] = 0; ok(!b.poll(c) && c.r[0x602] == 0x121, "clear again: the event is on, no press"); c.r[0x600] = 0x100;
    ok(b.poll(c) == kButtonPower, "and works again once it was clear");
    c.r[0x600] = 0x100; c.r[0x602] = 0x20; b.woke(c);
    ok(!b.poll(c) && c.r[0x602] == 0x120, "the press that woke it isn't another one, the event is on again");
    c.press(0x100, true, true); ok(b.poll(c) == kButtonPower, "and the first press after the sleep counts");
    c.r.clear();
    ok(!b.poll(c) && !b.poll(c), "registers that don't answer: no press");
    c.r = {{0x600, 0}, {0x602, 0x120}}; ok(!b.poll(c), "nor when they answer again");
    FixedButtons two; put(t + 60, 0x700); put(t + 112, 0);
    ok(two.take(t, 244) && two.has == (kButtonPower | kButtonSleep) && two.status[1] == 0x700, "two blocks, both buttons");
    c.r = {{0x600, 0}, {0x602, 0}, {0x700, 0x200}, {0x702, 0}};
    ok(two.poll(c) == kButtonSleep && c.r[0x602] == 0x300 && c.r[0x700] == 0, "a press in block b");
    FixedButtons no;
    put(t + 112, 3 << 4); ok(!no.take(t, 244), "both are devices of their own: left alone");
    put(t + 112, 1 << 20); ok(!no.take(t, 244), "reduced hardware: left alone");
    put(t + 112, 0); ok(!no.take(t, 100) && !no.take(nullptr, 0), "a table cut short");
    t[88] = 2; ok(!no.take(t, 244), "a register block too short for both registers"); t[88] = 4;
    FixedButtons x; t[148] = 1; put(t + 152, 0x1800);
    ok(x.take(t, 244) && x.status[0] == 0x1800, "the wide address counts before the old one");
    FixedButtons m; memset(t + 56, 0, 8); t[148] = 0; ok(!m.take(t, 244), "registers in memory: left alone");
    for (int sleeps = 0; sleeps < 2; sleeps++) {        // how long macOS sees a press: under 350 ms is none, over 1500 ms the dialog
        ButtonHold h; int ms = 0, changes = h.tick(kButtonPower, 250, sleeps) && h.down == kButtonPower;
        while (ms < 5000 && h.down) { ms += 250; changes += h.tick(ms == 250 ? kButtonPower : 0, 250, sleeps); }
        ok(changes == 2 && (sleeps ? ms > 500 && ms < 1250 : ms >= 1750 && ms < 3000), sleeps ? "held as long as it takes to sleep" : "a PC that can't sleep: as long as it takes to be asked");
        ok(!h.tick(0, 250, sleeps) && h.tick(kButtonSleep, 250, sleeps) && h.down == kButtonSleep, "and the next press counts");
        ok(h.letGo() && !h.down && !h.letGo() && !h.tick(0, 250, sleeps), "let go at once, and once");
    }
    puts(bad ? "buttons: FAILED" : "buttons: ok");
    return bad != 0;
}
