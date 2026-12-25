/* host test of unimpl.c: counting, dedup, the print rate limit, a full table and the dump format */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../unimpl.c"

static struct anx_log L;

/* what sandbox.c does for one call: count it, or add it */
static int note(const char *who, int kind, int id, uint64_t sub, const char *what, uint64_t now) {
    uint64_t k = anx_log_key(who, kind, id, sub);
    if (anx_log_seen(&L, k)) return 0;
    return anx_log_add(&L, k, kind, id, who, 42, what, "pid 7 op file-read-data", 0, "0 allow (no profile)", now);
}

int main(void) {
    char buf[1 << 16];
    L.serial = 1;
    assert(anx_log_key("", 0, 0, 0) != 0);
    assert(anx_log_key("cfprefsd", ANX_SYSCALL, 2, 0) != anx_log_key("cfprefsd", ANX_SYSCALL, 2, 1));
    assert(anx_log_key("cfprefsd", ANX_SYSCALL, 2, 0) != anx_log_key("cfprefsd", ANX_HOOK, 2, 0));

    /* one entry per (caller, call): the first prints, the rest count */
    assert(note("cfprefsd", ANX_SYSCALL, 2, 0, "check", 100) == 1);
    for (int i = 0; i < 9; i++) assert(note("cfprefsd", ANX_SYSCALL, 2, 0, "check", 100) == 0);
    assert(L.used == 1);
    size_t n = anx_log_dump(&L, buf, sizeof buf);
    assert(n == strlen(buf));
    assert(strstr(buf, "\n10 syscall check cfprefsd(42) -> 0 allow (no profile) | pid 7 op file-read-data\n"));
    assert(strstr(buf, "entries 1,"));

    /* a busy second prints at most ANX_LOG_LINES_PER_SEC new entries; the rest are still recorded */
    int printed = 0;
    for (int i = 0; i < 100; i++) {
        char who[20];
        snprintf(who, sizeof who, "p%d", i);
        printed += note(who, ANX_HOOK, 267, 0, "vnode_check_open", 200);
    }
    assert(printed == ANX_LOG_LINES_PER_SEC);
    assert(L.suppressed == 100 - ANX_LOG_LINES_PER_SEC && L.used == 101);
    assert(note("next-second", ANX_HOOK, 267, 0, "vnode_check_open", 201) == 1);

    /* serial off: recorded, never printed */
    L.serial = 0;
    assert(note("quiet", ANX_EXPORT, 4, 0, "sandbox_responsibility_label_alloc", 300) == 0);
    assert(anx_log_seen(&L, anx_log_key("quiet", ANX_EXPORT, 4, 0)) == 1);

    /* fill the table: later new keys go to the overflow counter instead of being lost silently */
    for (int i = 0; i < 4 * ANX_LOG_SLOTS; i++) {
        char who[20];
        snprintf(who, sizeof who, "f%d", i);
        note(who, ANX_HOOK, 1, 0, "x", 400);
    }
    assert(L.overflow > 0 && L.used <= ANX_LOG_SLOTS);
    /* hooks stop at three quarters, so a syscall from a process started late still gets its own entry */
    assert(L.used <= ANX_LOG_HOOK_MAX);
    assert(note("CoreServicesUIAgent", ANX_SYSCALL, 32, 0, "call", 500) >= 0);
    assert(anx_log_seen(&L, anx_log_key("CoreServicesUIAgent", ANX_SYSCALL, 32, 0)) == 1);
    n = anx_log_dump(&L, buf, 64);
    assert(n > 64 && strlen(buf) == 63);

    /* formatting helpers */
    anx_fmt_i(buf, sizeof buf, -22);
    assert(!strcmp(buf, "-22"));
    anx_fmt_x(buf, sizeof buf, 0x3ff0);
    assert(!strcmp(buf, "0x3ff0"));
    assert(anx_strlcpy(buf, "abcdef", 4) == 3 && !strcmp(buf, "abc"));
    printf("unimpl_test: ok (%u entries, %u overflow, %u suppressed)\n", L.used, L.overflow, L.suppressed);
    return 0;
}
