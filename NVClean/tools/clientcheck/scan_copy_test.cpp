// SPDX-License-Identifier: MIT
// Included by pipecheck.cpp so the check uses the real copy() and its existing
// host memory model. Each destination has a padded pitch and an unused row.
static void check_scan_copy()
{
    const uint32_t guard = 0x5a5a5a5a;
    uint32_t input[] = { guard, 1, 2, guard, 3, 4 };
    IOMemoryDescriptor md;
    md.bytes = (uint8_t *)input;
    AnaScanoutFrame frame = {};
    frame.md = &md;
    frame.mdOffset = 4;
    frame.w = frame.h = 2;
    frame.stride = 12;
    uint32_t screens[32];
    ScanPipe pipe = {};
    pipe.va = (uint8_t *)screens;
    pipe.w = pipe.h = 3;
    pipe.pitch = 16;
    pipe.second = sizeof(screens) / 2;

    for (unsigned side = 0; side < 2; ++side) {
        // copy() also fills the hidden surface, so its offset wins over atSecond.
        pipe.atSecond = !side;
        for (unsigned rows = 0; rows <= 2; ++rows) {
            // A single missing byte makes the entire last row unavailable.
            md.length = rows == 0 ? 11 : sizeof(input) - (rows == 1);
            memset(screens, 0x5a, sizeof(screens));
            CHECK(copy(&pipe, frame, side * pipe.second) == (rows != 0));
            CHECK(md.prepared == 0);
            for (unsigned i = 0; i < 32; ++i) {
                const unsigned x = i % 4, y = (i % 16) / 4;
                uint32_t want = guard;
                if (rows && i / 16 == side && y < 3 && x < 3)
                    want = y < rows && x < 2 ? input[1 + y * 3 + x] : 0;
                CHECK(screens[i] == want);
            }
        }
    }
}
