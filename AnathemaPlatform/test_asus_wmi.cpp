// host test for asus_wmi.h: g++ -std=gnu++17 -o /tmp/ta test_asus_wmi.cpp && /tmp/ta
#include "asus_wmi.h"
#include <assert.h>
#include <stdio.h>

int main() {
    // the method names are the ASCII bytes of the names, first letter lowest
    assert(ASUS_METHOD_INIT == ('I' | 'N' << 8 | 'I' << 16 | 'T' << 24));
    assert(ASUS_METHOD_DSTS == ('D' | 'S' << 8 | 'T' << 16 | 'S' << 24));
    assert(ASUS_METHOD_DEVS == ('D' | 'E' << 8 | 'V' << 16 | 'S' << 24));
    uint8_t b[ASUS_ARGS_LEN];
    assert(asus_args(b, ASUS_DEVID_KBD_BACKLIGHT, 0) == 20 && b[0] == 0x21 && b[1] == 0x00 && b[2] == 0x05 && b[3] == 0);
    assert(asus_args(b, ASUS_DEVID_KBD_BACKLIGHT, asus_kbd_value(2)) == 20 && b[4] == 0x82 && b[5] == 0 && b[7] == 0);
    for (int i = 8; i < 20; i++) assert(b[i] == 0);              // the rest is zero, whatever was there before

    assert(asus_key(0xC4) == ASUS_KEY_KBD_UP && asus_key(0xC5) == ASUS_KEY_KBD_DOWN && asus_key(0xC7) == ASUS_KEY_KBD_TOGGLE);
    assert(asus_key(0x57) == ASUS_KEY_AC_OUT && asus_key(0x58) == ASUS_KEY_AC_IN && asus_key(0x7B) == ASUS_KEY_OTHER);
    assert(asus_key(0x00) == ASUS_KEY_NONE && asus_key(ASUS_NO_EVENT) == ASUS_KEY_NONE);   // no event is not a key
    assert(asus_key(0x1c4) == ASUS_KEY_KBD_UP);                 // only the low byte names a key

    assert(!asus_kbd_present(ASUS_NO_EVENT) && !asus_kbd_present(0x2) && asus_kbd_present(0x10002));
    assert(asus_kbd_level(0x10002) == 2 && asus_kbd_level(0x1007f) == 3 && asus_kbd_level(0x10080) == 0);
    assert(asus_kbd_value(0) == 0x80 && asus_kbd_value(3) == 0x83 && asus_kbd_value(9) == 0x83);
    assert(asus_kbd_next(0, ASUS_KEY_KBD_UP, 1) == 1 && asus_kbd_next(3, ASUS_KEY_KBD_UP, 1) == 3);
    assert(asus_kbd_next(0, ASUS_KEY_KBD_DOWN, 1) == 0 && asus_kbd_next(3, ASUS_KEY_KBD_DOWN, 1) == 2);
    assert(asus_kbd_next(2, ASUS_KEY_KBD_TOGGLE, 2) == 0 && asus_kbd_next(0, ASUS_KEY_KBD_TOGGLE, 2) == 2);
    assert(asus_kbd_next(0, ASUS_KEY_KBD_TOGGLE, 0) == 1 && asus_kbd_next(0, ASUS_KEY_KBD_TOGGLE, 9) == 3);
    assert(asus_kbd_next(2, ASUS_KEY_MIC_MUTE, 1) == 2);
    puts("asus_wmi: ok");
}
