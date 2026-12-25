/* AnathemaSandbox: the unimplemented-call log (unimpl.h). Freestanding C: built into the kext and, unchanged, into
 * tests/unimpl_test.c on the host. */
#include "unimpl.h"

size_t anx_strlcpy(char *dst, const char *src, size_t cap) {
    size_t n = 0;
    if (!cap) return 0;
    if (src)
        while (src[n] && n + 1 < cap) {
            dst[n] = src[n];
            n++;
        }
    dst[n] = 0;
    return n;
}

static size_t put(char *dst, size_t cap, size_t at, const char *s) {
    while (*s && at + 1 < cap) dst[at++] = *s++;
    if (at < cap) dst[at] = 0;
    return at;
}

size_t anx_fmt_u(char *dst, size_t cap, uint64_t v) {
    char t[24];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    size_t i = 0;
    while (n && i + 1 < cap) dst[i++] = t[--n];
    if (cap) dst[i] = 0;
    return i;
}

size_t anx_fmt_i(char *dst, size_t cap, int64_t v) {
    if (v >= 0) return anx_fmt_u(dst, cap, (uint64_t)v);
    if (cap < 2) return anx_fmt_u(dst, cap, 0);
    dst[0] = '-';
    return 1 + anx_fmt_u(dst + 1, cap - 1, (uint64_t)0 - (uint64_t)v);
}

size_t anx_fmt_x(char *dst, size_t cap, uint64_t v) {
    char t[20];
    int n = 0;
    do {
        t[n++] = "0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v);
    size_t i = put(dst, cap, 0, "0x");
    while (n && i + 1 < cap) dst[i++] = t[--n];
    if (cap) dst[i < cap ? i : cap - 1] = 0;
    return i;
}

const char *anx_kind_name(int kind) {
    switch (kind) {
    case ANX_SYSCALL: return "syscall";
    case ANX_HOOK: return "hook";
    case ANX_EXPORT: return "export";
    case ANX_EXTENSION: return "extension";
    case ANX_EVAL: return "eval";
    default: return "?";
    }
}

uint64_t anx_log_key(const char *who, int kind, int id, uint64_t sub) {
    uint64_t h = 0xcbf29ce484222325ull; /* FNV-1a */
    for (const char *p = who ? who : ""; *p; p++) h = (h ^ (unsigned char)*p) * 0x100000001b3ull;
    h = (h ^ (uint64_t)kind) * 0x100000001b3ull;
    h = (h ^ (uint64_t)(uint32_t)id) * 0x100000001b3ull;
    h = (h ^ sub) * 0x100000001b3ull;
    return h ? h : 1;
}

int anx_log_seen(struct anx_log *l, uint64_t key) {
    uint32_t i = (uint32_t)(key % ANX_LOG_SLOTS);
    for (int n = 0; n < ANX_LOG_PROBE; n++, i = (i + 1) % ANX_LOG_SLOTS) {
        uint64_t k = __atomic_load_n(&l->ent[i].key, __ATOMIC_ACQUIRE);
        if (k == key) {
            __atomic_fetch_add(&l->ent[i].count, 1, __ATOMIC_RELAXED);
            return 1;
        }
        if (!k) return 0;
    }
    return 0;
}

int anx_log_full(struct anx_log *l, int kind) {
    if (__atomic_load_n(&l->used, __ATOMIC_RELAXED) < (kind == ANX_HOOK ? ANX_LOG_HOOK_MAX : ANX_LOG_SLOTS)) return 0;
    __atomic_fetch_add(&l->overflow, 1, __ATOMIC_RELAXED);
    return 1;
}

int anx_log_add(struct anx_log *l, uint64_t key, int kind, int id, const char *who, int pid, const char *what,
                const char *args, int answer, const char *ans, uint64_t now) {
    uint32_t i = (uint32_t)(key % ANX_LOG_SLOTS);
    struct anx_log_ent *e = 0;
    /* hooks (about 100 per process name) filled the whole table in one boot, and the syscalls of processes started
     * later (CoreServicesUIAgent) went unnamed: a quarter of the table is kept for everything but hooks */
    if (anx_log_full(l, kind)) return 0;
    for (int n = 0; n < ANX_LOG_PROBE; n++, i = (i + 1) % ANX_LOG_SLOTS) {
        uint64_t k = __atomic_load_n(&l->ent[i].key, __ATOMIC_ACQUIRE);
        if (k == key) {
            /* another CPU added it between our lock-free look and the lock */
            __atomic_fetch_add(&l->ent[i].count, 1, __ATOMIC_RELAXED);
            return 0;
        }
        if (!k) {
            e = &l->ent[i];
            break;
        }
    }
    if (!e) {
        /* full around this key: the call is still counted, only not by name */
        __atomic_fetch_add(&l->overflow, 1, __ATOMIC_RELAXED);
        return 0;
    }
    e->count = 1;
    e->pid = pid;
    e->answer = answer;
    e->kind = (uint16_t)kind;
    e->id = (uint16_t)id;
    anx_strlcpy(e->who, who, sizeof e->who);
    anx_strlcpy(e->what, what, sizeof e->what);
    anx_strlcpy(e->args, args, sizeof e->args);
    anx_strlcpy(e->ans, ans, sizeof e->ans);
    __atomic_store_n(&e->key, key, __ATOMIC_RELEASE);
    __atomic_store_n(&l->used, l->used + 1, __ATOMIC_RELAXED);
    if (!l->serial) return 0;
    if (now != l->window) {
        l->window = now;
        l->in_window = 0;
    }
    if (l->in_window >= ANX_LOG_LINES_PER_SEC) {
        l->suppressed++;
        return 0;
    }
    l->in_window++;
    l->printed++;
    return 1;
}

size_t anx_log_line(const struct anx_log_ent *e, char *buf, size_t cap) {
    char n[24];
    size_t at = 0;
    anx_fmt_u(n, sizeof n, __atomic_load_n(&e->count, __ATOMIC_RELAXED));
    at = put(buf, cap, at, n);
    at = put(buf, cap, at, " ");
    at = put(buf, cap, at, anx_kind_name(e->kind));
    at = put(buf, cap, at, " ");
    at = put(buf, cap, at, e->what);
    at = put(buf, cap, at, " ");
    at = put(buf, cap, at, e->who);
    at = put(buf, cap, at, "(");
    anx_fmt_i(n, sizeof n, e->pid);
    at = put(buf, cap, at, n);
    at = put(buf, cap, at, ") -> ");
    at = put(buf, cap, at, e->ans);
    if (e->args[0]) {
        at = put(buf, cap, at, " | ");
        at = put(buf, cap, at, e->args);
    }
    at = put(buf, cap, at, "\n");
    return at;
}

size_t anx_log_header(const struct anx_log *l, char *buf, size_t cap) {
    char n[24];
    size_t len = put(buf, cap, 0, "# AnathemaSandbox unimplemented calls: entries ");
    anx_fmt_u(n, sizeof n, l->used);
    len = put(buf, cap, len, n);
    len = put(buf, cap, len, ", not named (table full) ");
    anx_fmt_u(n, sizeof n, l->overflow);
    len = put(buf, cap, len, n);
    len = put(buf, cap, len, ", printed ");
    anx_fmt_u(n, sizeof n, l->printed);
    len = put(buf, cap, len, n);
    len = put(buf, cap, len, ", prints suppressed ");
    anx_fmt_u(n, sizeof n, l->suppressed);
    len = put(buf, cap, len, n);
    return put(buf, cap, len, "\n# count kind what caller(first pid) -> answer | first call's arguments\n");
}

size_t anx_log_dump(const struct anx_log *l, char *buf, size_t cap) {
    char line[320];
    size_t need = 0, len = anx_log_header(l, line, sizeof line);
    for (int pass = 0; pass <= ANX_LOG_SLOTS; pass++) {
        if (pass) {
            const struct anx_log_ent *e = &l->ent[pass - 1];
            if (!__atomic_load_n(&e->key, __ATOMIC_ACQUIRE)) continue;
            len = anx_log_line(e, line, sizeof line);
        }
        for (size_t i = 0; i < len; i++, need++)
            if (need + 1 < cap) buf[need] = line[i];
    }
    if (cap) buf[need < cap ? need : cap - 1] = 0;
    return need;
}
