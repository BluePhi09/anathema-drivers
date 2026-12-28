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
};
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
int main() {
    uint8_t t[244] = {};
    put(t + 56, 0x600); t[88] = 4; put(t + 112, 1 << 5);          // as QEMU's: power button fixed, no Sleep button
    FixedButtons b;
    ok(b.take(t, 244) && b.has == kButtonPower && b.status[0] == 0x600 && b.enable[0] == 0x602 && !b.status[1], "QEMU's table");
    Chip c; c.r = {{0x600, 0}, {0x602, 0x21}};
    ok(!b.poll(c) && !c.writes, "nothing pressed: nothing written");
    c.r[0x600] = 0x0531;
    ok(b.poll(c) == kButtonPower && c.r[0x600] == 0x0431, "a press, and only its own bit is cleared");
    ok(!b.poll(c), "heard once");
    c.r[0x600] |= 0x300;
    ok(b.poll(c) == kButtonPower, "a Sleep button the table denies is not one");
    c.hung = 0x100; c.r[0x600] |= 0x100;
    ok(b.poll(c) == kButtonPower && !b.poll(c) && !b.poll(c), "a bit that can't be cleared is one press, not one after the other");
    c.hung = 0; c.r[0x600] = 0; b.poll(c); c.r[0x600] = 0x100;
    ok(b.poll(c) == kButtonPower, "and works again once it was clear");
    c.r[0x600] = 0x100; c.r[0x602] = 0x121; b.woke(c);
    ok(!b.poll(c) && c.r[0x602] == 0x21, "the press that woke it isn't another one, and the event is off");
    c.r.clear();
    ok(!b.poll(c), "registers that don't answer: no press");
    FixedButtons two; put(t + 60, 0x700); put(t + 112, 0);
    ok(two.take(t, 244) && two.has == (kButtonPower | kButtonSleep) && two.status[1] == 0x700, "two blocks, both buttons");
    c.r = {{0x600, 0}, {0x602, 0}, {0x700, 0x200}, {0x702, 0}};
    ok(two.poll(c) == kButtonSleep && c.r[0x700] == 0, "a press in block b");
    FixedButtons no;
    put(t + 112, 3 << 4); ok(!no.take(t, 244), "both are devices of their own: left alone");
    put(t + 112, 1 << 20); ok(!no.take(t, 244), "reduced hardware: left alone");
    put(t + 112, 0); ok(!no.take(t, 100) && !no.take(nullptr, 0), "a table cut short");
    t[88] = 2; ok(!no.take(t, 244), "a register block too short for both registers"); t[88] = 4;
    FixedButtons x; t[148] = 1; put(t + 152, 0x1800);
    ok(x.take(t, 244) && x.status[0] == 0x1800, "the wide address counts before the old one");
    FixedButtons m; memset(t + 56, 0, 8); t[148] = 0; ok(!m.take(t, 244), "registers in memory: left alone");
    puts(bad ? "buttons: FAILED" : "buttons: ok");
    return bad != 0;
}
