// host test for ps2_decode.h: clang++ -o /tmp/t test.cpp && /tmp/t
#include "ps2_decode.h"
#include "../shared/input_watch.h"
#include <assert.h>
#include <vector>
#include <stdio.h>

static void checkProbe(int first, int second, PS2MouseID expected, int nack = -1) {
    const uint8_t commands[] = {0xf3, 200, 0xf3, 100, 0xf3, 80, 0xf2,
                                0xf3, 200, 0xf3, 200, 0xf3, 80, 0xf2};
    int sent = 0, reads = 0;
    auto send = [&](uint8_t byte) {
        assert(sent < 14 && byte == commands[sent]);
        return sent++ != nack;
    };
    auto read = [&] {
        assert(sent == 7 * (reads + 1));
        return reads++ ? second : first;
    };
    assert(ps2_mouse_probe(send, read) == expected);
    assert(sent == (nack >= 0 ? nack + 1 : first == 3 ? 14 : 7));
    assert(reads == (nack >= 0 ? nack / 7 : sent / 7));
}

static void checkExplorer() {
    PS2Mouse m = {};
    m.id = PS2_EXPLORER;
    auto packet = [&](uint8_t last, int buttons, int wheel) {
        uint8_t r[4];
        assert(!ps2_mouse_byte(&m, 0x0d, r));     // left and middle held
        assert(!ps2_mouse_byte(&m, 2, r));
        assert(!ps2_mouse_byte(&m, 1, r));
        assert(ps2_mouse_byte(&m, last, r));
        assert(r[0] == (5 | buttons) && r[1] == 2 && (int8_t)r[2] == -1 && (int8_t)r[3] == wheel);
    };
    for (int side = 0; side < 4; side++)
        for (int delta = -8; delta <= 7; delta++)
            packet((side << 4) | (delta & 15), side << 3, -delta);
    packet(0x40 | 1, 24, 0);                      // horizontal scroll keeps both buttons down
    packet(0x80 | 31, 24, -31);
    packet(0x80 | 32, 24, 32);
    packet(0, 0, 0);                              // both released
}

static PS2Kept kept;
static bool acknowledged(std::vector<int> answers, int *sent) {
    size_t at = 0;
    *sent = kept.n = 0;
    return ps2_acknowledged([&] { ++*sent; return true; }, [&] { return at < answers.size() ? answers[at++] : -1; },
                            [](uint8_t b) { ps2_keep(&kept, b, 0); });
}
static void checkAcknowledge() {
    int sent;
    assert(acknowledged({0xfa}, &sent) && sent == 1);
    assert(acknowledged({0x1e, 0xba, 0xfa}, &sent) && sent == 1);              // keys were on their way: caps lock goes up
    assert(kept.n == 2 && kept.byte[0] == 0x1e && kept.byte[1] == 0xba);       // while its led is being switched
    assert(acknowledged({0xfe, 0xfa}, &sent) && sent == 2);                    // once more, please
    assert(!acknowledged({0xfe, 0xfe, 0xfe, 0xfa}, &sent) && sent == 3);
    assert(!acknowledged({}, &sent) && sent == 1);                             // nobody there: one wait, not three
}

/* a line whose interrupt is what the firmware says, never comes, comes for ever, or comes at the wrong edge */
static void checkWatch() {
    InputWatch right = {};
    assert(watch_ms(&right) == kWatchNewMs && !watch_clock(&right, false) && !watch_interrupt(&right, true));
    assert(right.proven && watch_ms(&right) == kWatchMs);
    for (int i = 0; i < 1000; i++)                                             // now and then the clock is first, or one is lost
        assert(!watch_clock(&right, true) && !watch_clock(&right, true) && !watch_interrupt(&right, true));
    for (int i = 0; i < 5000; i++) assert(!watch_interrupt(&right, i % 2));    // two lines, one buffer: every other finds nothing

    InputWatch dead = {};
    int reads = 0;
    for (int i = 0; i < 100; i++) assert(!watch_clock(&dead, false));          // nobody types
    while (!watch_clock(&dead, true)) reads++;
    assert(reads == kWatchLate - 1);

    InputWatch dies = {};                                                       // worked, and stops
    for (int i = 0; i < 50; i++) assert(!watch_interrupt(&dies, true));
    assert(!watch_clock(&dies, true) && !watch_clock(&dies, false) && !watch_clock(&dies, true) && watch_clock(&dies, true));

    InputWatch storm = {};
    int n = 1;
    while (!watch_interrupt(&storm, false)) n++;
    assert(n == kWatchEmpty);

    InputWatch falling = {};                                                    // the edge comes when the clock has read
    bool polled = false;
    for (int i = 0; i < kWatchLate; i++) { polled = watch_clock(&falling, true); if (!polled) assert(!watch_interrupt(&falling, false)); }
    assert(polled);
}

// the keys the table had not: every one down and up, and none answers to another's code
static void checkMoreKeys() {
    const struct { uint8_t code, usage; } more[] = {{0x59, 0x67}, {0x64, 0x68}, {0x65, 0x69}, {0x66, 0x6a}, {0x67, 0x6b}, {0x68, 0x6c},
        {0x69, 0x6d}, {0x6a, 0x6e}, {0x6b, 0x6f}, {0x6c, 0x70}, {0x6d, 0x71}, {0x6e, 0x72}, {0x76, 0x73}, {0x73, 0x87}, {0x70, 0x88},
        {0x7d, 0x89}, {0x79, 0x8a}, {0x7b, 0x8b}, {0x7e, 0x85}};
    for (auto &m : more) {
        PS2Keyboard k = {};
        assert(ps2_key_byte(&k, m.code) == PS2_KEYS && k.keys[0] == m.usage);
        assert(ps2_key_byte(&k, m.code | 0x80) == PS2_KEYS && !k.keys[0]);
    }
    const struct { uint8_t code, usage; } media[] = {{0x20, 0xe2}, {0x2e, 0xea}, {0x30, 0xe9}, {0x22, 0xcd}, {0x24, 0xb7}, {0x19, 0xb5},
        {0x10, 0xb6}, {0x5e, 0x30}, {0x5f, 0x32}};
    PS2Keyboard k = {};
    for (auto &m : media) {
        assert(ps2_key_byte(&k, 0xe0) == PS2_NOTHING && ps2_key_byte(&k, m.code) == PS2_CONSUMER && k.consumer);
        assert(!(k.consumer & (k.consumer - 1)) && ps2_consumer[__builtin_ctz(k.consumer)].usage == m.usage);
        assert(ps2_key_byte(&k, 0xe0) == PS2_NOTHING && ps2_key_byte(&k, m.code | 0x80) == PS2_CONSUMER && !k.consumer);
    }
    ps2_key_byte(&k, 0xe0); ps2_key_byte(&k, 0x30);
    assert(ps2_key_byte(&k, 0xaa) == (PS2_PLUGGED | PS2_CONSUMER) && !k.consumer);     // pulled out with volume up held
}

int main() {
    checkAcknowledge();
    checkWatch();
    PS2Keyboard k = {};
    assert(ps2_key_byte(&k, 0x1e) == PS2_KEYS && k.keys[0] == 0x04);          // A down
    assert(ps2_key_byte(&k, 0x1e) == PS2_NOTHING);                            // repeat
    assert(ps2_key_byte(&k, 0x2a) == PS2_KEYS && k.modifiers == 0x02);        // left shift
    assert(ps2_key_byte(&k, 0x9e) == PS2_KEYS && k.keys[0] == 0);             // A up
    assert(ps2_key_byte(&k, 0xaa) == PS2_KEYS && k.modifiers == 0);
    assert(ps2_key_byte(&k, 0xe0) == PS2_NOTHING);
    assert(ps2_key_byte(&k, 0x5b) == PS2_KEYS && k.modifiers == 0x08);        // left windows = command
    ps2_key_byte(&k, 0xe0); ps2_key_byte(&k, 0xdb);
    assert(k.modifiers == 0);
    ps2_key_byte(&k, 0xe0);
    assert(ps2_key_byte(&k, 0x48) == PS2_KEYS && k.keys[0] == 0x52);          // up arrow, not keypad 8
    ps2_key_byte(&k, 0xe0); ps2_key_byte(&k, 0xc8);
    const uint8_t pause[] = {0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5};
    for (uint8_t b : pause) assert(ps2_key_byte(&k, b) == PS2_NOTHING);
    assert(k.modifiers == 0 && k.keys[0] == 0);
    ps2_key_byte(&k, 0xe0);
    assert(ps2_key_byte(&k, 0x30) == PS2_CONSUMER && k.consumer == 4);        // volume up
    checkMoreKeys();

    checkProbe(0, -1, PS2_BASIC);
    checkProbe(-1, -1, PS2_BASIC);
    checkProbe(3, 3, PS2_WHEEL);
    checkProbe(3, -1, PS2_WHEEL);
    checkProbe(3, 0, PS2_BASIC);
    checkProbe(3, 4, PS2_EXPLORER);
    checkProbe(4, -1, PS2_EXPLORER);
    for (int i = 0; i < 14; i++)
        checkProbe(3, 4, i < 7 ? PS2_BASIC : PS2_WHEEL, i);
    checkExplorer();

    PS2Mouse m = {};
    uint8_t r[4];
    assert(!ps2_mouse_byte(&m, 0x00, r) && m.have == 0);                      // not a first byte
    assert(!ps2_mouse_byte(&m, 0x19, r) && !ps2_mouse_byte(&m, 0xf6, r));
    assert(ps2_mouse_byte(&m, 0x05, r));                                      // left button, x -10, y +5
    assert(r[0] == 1 && (int8_t)r[1] == -10 && (int8_t)r[2] == -5 && r[3] == 0);
    m.id = PS2_WHEEL;
    ps2_mouse_byte(&m, 0x08, r); ps2_mouse_byte(&m, 0, r); ps2_mouse_byte(&m, 0, r);
    assert(ps2_mouse_byte(&m, 0xff, r) && (int8_t)r[3] == 1);                 // wheel up
    puts("ps2: ok");
}
