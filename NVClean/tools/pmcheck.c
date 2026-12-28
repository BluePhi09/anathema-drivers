/* pmcheck.c: host check of src/nvos/pmseq.h and tmpfile.h (build.sh runs it): the order of a sleep that keeps the resource manager, with every step failing,
 * on a made-up card that refuses what a real one or NVIDIA's code would not survive; and the file for the video memory.
 * SPDX-License-Identifier: MIT */
#include "../src/nvos/pmseq.h"
#include "../src/nvos/tmpfile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
static const char *now = "";
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "pmcheck: FAILED %s (line %d, %s)\n", #c, __LINE__, now); fails++; } } while (0)

/* what holds at each moment */
static struct { int shut, jobs, screens, standby, irq, lost, opens, loses; const char *why; } c;
static const char *bad;
static int step(const char *name) { return bad && !strcmp(bad, name); }
static int shut(void) { CHECK(!c.shut && c.jobs && c.screens && c.irq); c.shut = 1; return step("shut"); }
static void drain(void) { CHECK(c.shut && c.jobs && c.irq); }
static int jobs_off(void) { CHECK(c.shut && c.jobs && c.screens && c.irq); if (step("jobs_off")) return 1; c.jobs = 0; return 0; }
static int screens_off(void) { CHECK(c.shut && !c.jobs && c.screens && c.irq); if (step("screens_off")) return 1; c.screens = 0; return 0; }
static int save(void) { CHECK(c.shut && !c.jobs && !c.screens && c.irq && !c.standby); if (step("save")) return 1; c.standby = 1; return 0; }
static void quiet(void) { c.irq = 0; }
static void listen_(void) { CHECK(!c.irq && c.standby); c.irq = 1; }
static int restore(void) { CHECK(c.shut && c.standby && c.irq && !c.jobs && !c.screens); c.standby = 0; return step("restore"); }
static int screens_on(void) { CHECK(c.shut && !c.standby && !c.screens && !c.jobs); if (step("screens_on")) return 1; c.screens = 1; return 0; }
static int jobs_on(void) { CHECK(c.shut && !c.standby && c.screens && !c.jobs); if (step("jobs_on")) return 1; c.jobs = 1; return 0; }
static void open_(void) { CHECK(c.shut && c.jobs && c.screens && c.irq && !c.lost); c.shut = 0; c.opens++; }
static void lose(const char *why) { CHECK(c.shut && !c.irq); c.shut = 0; c.lost = 1; c.loses++; c.why = why; }

static struct nvc_pm_steps steps = { shut, drain, jobs_off, screens_off, save, quiet, listen_, restore, screens_on, jobs_on, open_, lose };

static void naps(void)
{
    static const char *const each[] = { 0, "shut", "jobs_off", "screens_off", "save", "restore", "screens_on", "jobs_on" };
    unsigned i, n;
    for (i = 0; i < sizeof(each) / sizeof(*each); i++) {
        struct nvc_pm p = { 0, 0 };
        const int down = i >= 1 && i <= 4;
        now = each[i] ? each[i] : "well";
        memset(&c, 0, sizeof(c));
        c.jobs = c.screens = c.irq = 1;
        bad = each[i];
        for (n = 0; n < (i ? 1u : 5u); n++) {
            CHECK(nvc_pm_seq_down(&p, &steps) == (down ? -1 : 0));
            CHECK(!c.irq && c.shut && !c.opens == !n);          /* nothing reaches the card when its power goes, whatever failed */
            CHECK(nvc_pm_seq_up(&p, &steps) == (i ? -1 : 0));
        }
        CHECK(i ? c.loses == 1 && !c.opens && c.why && !c.irq : c.opens == 5 && !c.loses && c.irq);
    }
    /* the card does not answer: pm.c says so by taking `saved` back */
    {
        struct nvc_pm p = { 0, 0 };
        now = "gone";
        memset(&c, 0, sizeof(c));
        c.jobs = c.screens = c.irq = 1;
        bad = 0;
        CHECK(!nvc_pm_seq_down(&p, &steps));
        p.saved = 0;
        p.failed = "gone";
        CHECK(nvc_pm_seq_up(&p, &steps) && c.loses == 1 && !strcmp(c.why, "gone") && c.standby);
    }
}

static long out, until = -1;
static void *get(unsigned long long n) { if (!until) return 0; if (until > 0) until--; out++; return calloc(1, n); }
static void put(void *p, unsigned long long n) { (void)n; out--; free(p); }
static int never(void) { return 0; }
static int late_n;
static int late(void) { return --late_n < 0; }

static void file(void)
{
    static unsigned char a[3 << 20], b[3 << 20];
    struct nvc_file f = { 0, 0, 0, 0 };
    unsigned i;
    long k;
    now = "file";
    for (i = 0; i < sizeof(a); i++) a[i] = (unsigned char)(i * 2654435761u >> 13);
    CHECK(!nvc_file_make(&f, sizeof(a) - 5, get, put, never) && nvc_file_size(&f) == sizeof(a));
    CHECK(nvc_file_copy(&f, a, 16, 0, 1));                      /* not opened */
    f.open = 1;
    for (i = 0; i < sizeof(a);) { unsigned n = 1 + (i * 7919u) % 300000u; if (n > sizeof(a) - i) n = sizeof(a) - i; CHECK(!nvc_file_copy(&f, a + i, n, i, 1)); i += n; }
    CHECK(!nvc_file_copy(&f, b, sizeof(b), 0, 0) && !memcmp(a, b, sizeof(a)));
    CHECK(!nvc_file_copy(&f, b, 100, NVC_FILE_PIECE - 50, 0) && !memcmp(b, a + NVC_FILE_PIECE - 50, 100));
    CHECK(nvc_file_copy(&f, b, 1, sizeof(a), 0) && nvc_file_copy(&f, b, 2, sizeof(a) - 1, 0) && nvc_file_copy(&f, b, ~0ull, 1, 0) && nvc_file_copy(&f, b, 1, ~0ull, 0));
    CHECK(!nvc_file_copy(&f, b, 0, sizeof(a), 0));
    nvc_file_drop(&f, put);
    CHECK(!out && !nvc_file_size(&f) && !f.open);
    for (k = 0; k < 4; k++) { until = k; CHECK(nvc_file_make(&f, sizeof(a), get, put, never) && !out && !f.piece); }        /* no memory at the kth */
    until = -1;
    for (k = 0; k < 3; k++) { late_n = (int)k; CHECK(nvc_file_make(&f, sizeof(a), get, put, late) && !out); }
    CHECK(!nvc_file_make(&f, 1, get, put, never) && !nvc_file_make(&f, 0, get, put, never) && !out);
}

int main(void)
{
    naps();
    file();
    if (fails) return 1;
    printf("pmcheck: all ok\n");
    return 0;
}
