// SPEED(c): like CHECK, for a bound that a busy computer can break without a fault in the driver: pictures a second, how long another
// program's job holds the card up. It fails the test, except with NVC_SPEED=warn (build.sh sets it, so that a build beside other work goes
// through): then it says so and goes on. What must hold however slow the computer is stays a CHECK.
// What only has to come at all (within(), turn()) gets ten times its time there: it still fails when it never comes.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int patience() { const char *v = getenv("NVC_SPEED"); return v && !strcmp(v, "warn") ? 10 : 1; }
static bool speedOnlyWarns(const char *what, int line)
{
    if (patience() == 1) return false;
    printf("speed: WARNING: %s (line %d) did not hold. A busy computer? tools/clientcheck/run.sh on a quiet one tells\n", what, line);
    fflush(stdout);
    return true;
}
#define SPEED(c) do { if (!(c) && !speedOnlyWarns(#c, __LINE__)) CHECK(!"too slow: " #c); } while (0)
