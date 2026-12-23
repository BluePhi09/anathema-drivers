/* AnathemaSandbox: the log of everything we answer without implementing it (spec/DECISIONS.md: never answer silently).
 *
 * One entry per (caller process name, kind, call or hook, sub-key) with a count, the first caller's pid, a short
 * summary of the first call's arguments and what we answered. New entries also go to the kernel log (serial on test
 * machines), rate-limited; the whole table is read with `sysctl security.mac.sandbox.unimpl`. */
#ifndef ANX_UNIMPL_H
#define ANX_UNIMPL_H
#ifdef KERNEL
#include <stdint.h>
#include <sys/types.h>
#else
#include <stdint.h>
#include <stddef.h>
#endif

enum anx_kind { ANX_SYSCALL = 1, ANX_HOOK = 2, ANX_EXPORT = 3, ANX_EXTENSION = 4, ANX_EVAL = 5 };

#define ANX_LOG_SLOTS 4096 /* 1024 filled in one boot: about 100 hooks times every process name */
#define ANX_LOG_HOOK_MAX (ANX_LOG_SLOTS / 4 * 3) /* hooks never take the last quarter */
#define ANX_LOG_PROBE 64
#define ANX_LOG_LINES_PER_SEC 40

struct anx_log_ent {
    uint64_t key; /* 0 = free; stored last, so a reader that sees it sees the rest */
    uint32_t count;
    int32_t pid;
    int32_t answer;
    uint16_t kind, id;
    char who[20], what[40], args[72], ans[32];
};

struct anx_log {
    struct anx_log_ent ent[ANX_LOG_SLOTS];
    uint32_t used, overflow, printed, suppressed;
    uint64_t window; /* second of the current rate window */
    uint32_t in_window;
    int serial; /* print new entries */
};

/* The key of one (caller, kind, id, sub): never 0. */
uint64_t anx_log_key(const char *who, int kind, int id, uint64_t sub);
/* Counts one more call under key. 1 if the entry existed (counted), 0 if the caller has to add it. Lock-free. */
int anx_log_seen(struct anx_log *l, uint64_t key);
/* No room for another entry of this kind: the call was counted in `overflow`, and the caller spares itself making the
 * entry's texts (a path lookup) and the insertion lock. Lock-free. */
int anx_log_full(struct anx_log *l, int kind);
/* Adds (or, if another CPU won the race, counts) the entry. Returns 1 when the entry is new and should be printed,
 * which the rate limit may have turned into 0 (then `suppressed` grew). `now` is in seconds. Call with the
 * insertion lock held. */
int anx_log_add(struct anx_log *l, uint64_t key, int kind, int id, const char *who, int pid, const char *what,
                const char *args, int answer, const char *ans, uint64_t now);
/* Formats one entry as a line ("count kind what caller(pid) -> ans | args\n"); returns the length written. */
size_t anx_log_line(const struct anx_log_ent *e, char *buf, size_t cap);
/* The dump's first two lines (counters and column names). */
size_t anx_log_header(const struct anx_log *l, char *buf, size_t cap);
/* Formats the whole table: a header line, then one line per entry. Returns the length the full text needs (may be
 * more than cap; buf then holds what fits). */
size_t anx_log_dump(const struct anx_log *l, char *buf, size_t cap);
const char *anx_kind_name(int kind);

/* small formatting helpers, freestanding (no libc in the kernel build) */
size_t anx_strlcpy(char *dst, const char *src, size_t cap);
size_t anx_fmt_u(char *dst, size_t cap, uint64_t v);
size_t anx_fmt_i(char *dst, size_t cap, int64_t v);
size_t anx_fmt_x(char *dst, size_t cap, uint64_t v);
#endif
