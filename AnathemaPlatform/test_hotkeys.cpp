// hotkeys.h: the key tables and the HID report bytes.
#include "hotkeys.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main() {
    // the descriptor lists exactly the usages the report bits are numbered after, in that order
    {
        size_t n = 0;
        const uint8_t *d = hk_descriptor;
        size_t at = 0;
        while (at + 1 < sizeof(hk_descriptor) && !(d[at] == 0x85 && d[at + 1] == 0x01)) at++;
        for (size_t i = at; i + 1 < sizeof(hk_descriptor) && !(d[i] == 0x85 && d[i + 1] == 0x02); i++)
            if (d[i] == 0x09 && n < 9) assert(d[i + 1] == hk_consumer_usages[n++]);
        assert(n == 9);
        // 9 one-bit fields, 7 padding: two bytes; report 2: F17..F19 are usages 0x6c..0x6e, bit order = usage order
        assert(HK_KEYBOARD_FIRST == 0x6c && hk_descriptor[sizeof(hk_descriptor) - 1] == 0xc0);
    }
    // every key has exactly one home, in the order of its bit
    for (int k = HK_BRIGHT_UP; k < HK_COUNT; k++) assert((hk_consumer_bit((HotKey)k) >= 0) != (hk_keyboard_bit((HotKey)k) >= 0));
    assert(hk_consumer_bit(HK_BRIGHT_UP) == 0 && hk_consumer_usages[hk_consumer_bit(HK_BRIGHT_DOWN)] == 0x70);
    assert(hk_consumer_usages[hk_consumer_bit(HK_MUTE)] == 0xE2 && hk_consumer_usages[hk_consumer_bit(HK_VOL_UP)] == 0xE9);
    assert(hk_consumer_usages[hk_consumer_bit(HK_VOL_DOWN)] == 0xEA && hk_consumer_usages[hk_consumer_bit(HK_PLAY_PAUSE)] == 0xCD);
    assert(hk_keyboard_bit(HK_AIRPLAY) == 0 && hk_keyboard_bit(HK_MIC) == 1 && hk_keyboard_bit(HK_CAMERA) == 2);
    assert(hk_keyboard_bit(HK_NONE) < 0 && hk_consumer_bit(HK_NONE) < 0);

    // reports: press and release, two keys down at once
    HotKeyState s = {};
    uint8_t r[3];
    assert(hk_report(&s, HK_BRIGHT_DOWN, 1, r) == 3 && r[0] == 1 && r[1] == 0x02 && r[2] == 0);
    assert(hk_report(&s, HK_VOL_UP, 1, r) == 3 && r[1] == 0x02 && r[2] == 0x01);   // bit 8: second byte
    assert(hk_report(&s, HK_BRIGHT_DOWN, 0, r) == 3 && r[1] == 0 && r[2] == 0x01);
    assert(hk_report(&s, HK_VOL_UP, 0, r) == 3 && r[1] == 0 && r[2] == 0);
    assert(hk_report(&s, HK_CAMERA, 1, r) == 2 && r[0] == 2 && r[1] == 0x04);
    assert(hk_report(&s, HK_MIC, 1, r) == 2 && r[1] == 0x06);
    assert(hk_report(&s, HK_CAMERA, 0, r) == 2 && r[1] == 0x02);
    assert(hk_report(&s, HK_NONE, 1, r) == 0);

    // firmware events
    assert(hk_from_ec_query(0x11) == HK_AIRPLAY && hk_ec_skips_aml(0x11));
    for (int q = 0; q < 256; q++) if (q != 0x11) assert(hk_from_ec_query((uint8_t)q) == HK_NONE && !hk_ec_skips_aml((uint8_t)q));
    assert(hk_from_atk(0x7C) == HK_MIC && hk_from_atk(0x82) == HK_CAMERA);
    assert(hk_from_atk(0x32) == HK_MUTE && hk_from_atk(0x31) == HK_VOL_DOWN && hk_from_atk(0x30) == HK_VOL_UP);
    assert(hk_from_atk(0x45) == HK_PLAY_PAUSE && hk_from_atk(0x41) == HK_NEXT && hk_from_atk(0x40) == HK_PREV && hk_from_atk(0x43) == HK_STOP);
    assert(hk_from_atk(0xC7) == HK_NONE && hk_from_atk(0x7B) == HK_NONE);   // keyboard backlight and "noted" codes are not keys here
    assert(hk_from_atk(0x17C) == HK_MIC);                                   // only the low byte counts, as in asus_key
    puts("hotkeys ok");
    return 0;
}