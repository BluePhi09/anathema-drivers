// host test for ps2_decode.h: clang++ -o /tmp/t test.cpp && /tmp/t
#include "ps2_decode.h"
#include <assert.h>
#include <stdio.h>

int main() {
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

    PS2Mouse m = {{0}, 0, 3};
    uint8_t r[4];
    assert(!ps2_mouse_byte(&m, 0x00, r) && m.have == 0);                      // not a first byte
    assert(!ps2_mouse_byte(&m, 0x19, r) && !ps2_mouse_byte(&m, 0xf6, r));
    assert(ps2_mouse_byte(&m, 0x05, r));                                      // left button, x -10, y +5
    assert(r[0] == 1 && (int8_t)r[1] == -10 && (int8_t)r[2] == -5 && r[3] == 0);
    m.size = 4;
    ps2_mouse_byte(&m, 0x08, r); ps2_mouse_byte(&m, 0, r); ps2_mouse_byte(&m, 0, r);
    assert(ps2_mouse_byte(&m, 0xff, r) && (int8_t)r[3] == 1);                 // wheel up
    puts("ps2: ok");
}
