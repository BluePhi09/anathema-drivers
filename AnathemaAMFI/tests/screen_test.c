/* screen.h: who may open which connection of a framebuffer, who may map what through the shared one, and the function table that asks */
#include <stdio.h>
#include <string.h>
#include "../screen.h"

int main(void)
{
    static const struct { unsigned int uid, type; int may; } o[] = {
        {501, 0, 0}, {502, 0, 0}, {4294967294u, 0, 0}, {88, 0, 1}, {0, 0, 1},
        {501, 1, 1}, {502, 1, 1}, {88, 1, 1}, {0, 1, 1},       /* the pointer's memory: every program's */
        {501, 4, 1},                                         /* no such connection in IOFramebuffer: a driver's own business */
    };
    static const struct { unsigned int uid; int all; } who[] = {{501, 0}, {502, 0}, {89, 0}, {4294967294u, 0}, {4294967295u, 0}, {88, 1}, {0, 1}};
    static const unsigned int far[] = {256, 100 + 256, 100 + 65536, 0x80000000u | 100, 4294967295u};      /* numbers whose low bits say 100 */
    int bad = 0, maps = 0;
    for (unsigned i = 0; i < sizeof o / sizeof *o; i++)
        if (anx_screen_may_open(o[i].type, o[i].uid) != o[i].may) bad++, printf("FAIL open type %u uid %u\n", o[i].type, o[i].uid);
    for (unsigned i = 0; i < sizeof who / sizeof *who; i++)
        for (unsigned t = 0; t < 256 + sizeof far / sizeof *far; t++) {
            const unsigned int memory = t < 256 ? t : far[t - 256];
            maps++;
            if (anx_screen_may_map(memory, who[i].uid) != (who[i].all || memory == 100)) bad++, printf("FAIL memory %u uid %u\n", memory, who[i].uid);
        }

    /* without the policy: neither connection, but for the owner */
    for (unsigned i = 0; i < sizeof who / sizeof *who; i++)
        for (unsigned t = 0; t < 5; t++)
            if (anx_screen_may_open_unguarded(t, who[i].uid) != (who[i].all || t > 1)) bad++, printf("FAIL without the policy: type %u uid %u\n", t, who[i].uid);

    uintptr_t cls[2 + 6] = {7, 8, 11, 12, 13, 14, 0, 99}, to[2 + 8], was = 0;      /* four functions, the end, the next class */
    memset(to, 0x55, sizeof to);
    if (anx_table_copy(cls + 2, to, 7, 2, 77, &was) != 4 || was != 13) bad++, puts("FAIL table: size or old function");
    const uintptr_t want[] = {7, 8, 11, 12, 77, 14, 0};
    if (memcmp(to, want, sizeof want) || cls[4] != 13) bad++, puts("FAIL table: contents, or the class's own table changed");
    if (to[7] == 99) bad++, puts("FAIL table: read behind its end");
    was = 5;
    if (anx_table_copy(cls + 2, to, 7, 4, 77, &was) || anx_table_copy(cls + 2, to, 4, 2, 77, &was) || was != 5) bad++, puts("FAIL table: a slot behind the end, or no room, must be refused");
    if (!bad) printf("screen: %zu cases ok, %d of them memory numbers\n", sizeof o / sizeof *o + maps + 4, maps);
    return bad != 0;
}
